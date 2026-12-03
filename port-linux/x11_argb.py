"""X11 真·逐像素透明窗口层。

为什么不用 Tk + XShape：
    XWayland 只把 XShape 翻译成 Wayland 的输入区域，合成器并不会裁剪画面，
    于是透明区域依然显示 Canvas 的黑底 —— 这就是桌面上那个“大黑框”的来源。

改用 depth=32 的 ARGB 窗口后：
    - 像素自带 alpha，合成器直接按 alpha 混合，边缘是真正的透明；
    - 再用 SHAPE_INPUT 单独设置输入区域，透明处点击照样穿透到下面的窗口。
"""

from __future__ import annotations

import ctypes
import queue
import threading
import time

from PIL import Image, ImageChops

# --- Xlib 常量 ---
Z_PIXMAP = 2
TRUE_COLOR = 4
CW_BACK_PIXEL = 1 << 1
CW_BORDER_PIXEL = 1 << 3
CW_COLORMAP = 1 << 13
CW_OVERRIDE_REDIRECT = 1 << 9
CW_EVENT_MASK = 1 << 11

SHAPE_INPUT = 2
SHAPE_SET = 0
SHAPE_SKIP = 1

EXPOSURE_MASK = 1 << 15
BUTTON_PRESS_MASK = 1 << 2
BUTTON_RELEASE_MASK = 1 << 3
POINTER_MOTION_MASK = 1 << 6
STRUCTURE_NOTIFY_MASK = 1 << 17

BUTTON_PRESS = 4
BUTTON_RELEASE = 5
MOTION_NOTIFY = 6


class XVisualInfo(ctypes.Structure):
    _fields_ = [
        ("visual", ctypes.c_void_p), ("visualid", ctypes.c_ulong),
        ("screen", ctypes.c_int), ("depth", ctypes.c_int),
        ("c_class", ctypes.c_int), ("red_mask", ctypes.c_ulong),
        ("green_mask", ctypes.c_ulong), ("blue_mask", ctypes.c_ulong),
        ("colormap_size", ctypes.c_int), ("bits_per_rgb", ctypes.c_int),
    ]


class XSetWindowAttributes(ctypes.Structure):
    _fields_ = [
        ("background_pixmap", ctypes.c_ulong), ("background_pixel", ctypes.c_ulong),
        ("border_pixmap", ctypes.c_ulong), ("border_pixel", ctypes.c_ulong),
        ("bit_gravity", ctypes.c_int), ("win_gravity", ctypes.c_int),
        ("backing_store", ctypes.c_int), ("backing_planes", ctypes.c_ulong),
        ("backing_pixel", ctypes.c_ulong), ("save_under", ctypes.c_int),
        ("event_mask", ctypes.c_long), ("do_not_propagate_mask", ctypes.c_long),
        ("override_redirect", ctypes.c_int), ("colormap", ctypes.c_ulong),
        ("cursor", ctypes.c_ulong),
    ]


class XButtonEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int), ("serial", ctypes.c_ulong),
        ("send_event", ctypes.c_int), ("display", ctypes.c_void_p),
        ("window", ctypes.c_ulong), ("root", ctypes.c_ulong),
        ("subwindow", ctypes.c_ulong), ("time", ctypes.c_ulong),
        ("x", ctypes.c_int), ("y", ctypes.c_int),
        ("x_root", ctypes.c_int), ("y_root", ctypes.c_int),
        ("state", ctypes.c_uint), ("button", ctypes.c_uint),
        ("same_screen", ctypes.c_int),
    ]


class _X:
    """共享一个 display 连接，避免多连接带来的竞态。"""

    def __init__(self) -> None:
        x11 = ctypes.CDLL("libX11.so.6")
        xext = ctypes.CDLL("libXext.so.6")

        # 事件线程与主线程共用一条 display 连接，必须先开线程安全模式
        x11.XInitThreads()
        x11.XOpenDisplay.restype = ctypes.c_void_p
        x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
        x11.XDefaultScreen.restype = ctypes.c_int
        x11.XDefaultScreen.argtypes = [ctypes.c_void_p]
        x11.XDefaultRootWindow.restype = ctypes.c_ulong
        x11.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
        x11.XMatchVisualInfo.argtypes = [
            ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_int,
            ctypes.POINTER(XVisualInfo),
        ]
        x11.XCreateColormap.restype = ctypes.c_ulong
        x11.XCreateColormap.argtypes = [
            ctypes.c_void_p, ctypes.c_ulong, ctypes.c_void_p, ctypes.c_int
        ]
        x11.XCreateWindow.restype = ctypes.c_ulong
        x11.XCreateWindow.argtypes = [
            ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_int,
            ctypes.c_uint, ctypes.c_uint, ctypes.c_uint, ctypes.c_int,
            ctypes.c_uint, ctypes.c_void_p, ctypes.c_ulong,
            ctypes.POINTER(XSetWindowAttributes),
        ]
        x11.XCreateGC.restype = ctypes.c_void_p
        x11.XCreateGC.argtypes = [
            ctypes.c_void_p, ctypes.c_ulong, ctypes.c_ulong, ctypes.c_void_p
        ]
        x11.XCreateImage.restype = ctypes.c_void_p
        x11.XCreateImage.argtypes = [
            ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint, ctypes.c_int,
            ctypes.c_int, ctypes.c_char_p, ctypes.c_uint, ctypes.c_uint,
            ctypes.c_int, ctypes.c_int,
        ]
        x11.XPutImage.argtypes = [
            ctypes.c_void_p, ctypes.c_ulong, ctypes.c_void_p, ctypes.c_void_p,
            ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
            ctypes.c_uint, ctypes.c_uint,
        ]
        x11.XMoveWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_int]
        x11.XResizeWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_uint, ctypes.c_uint]
        x11.XMapRaised.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
        x11.XUnmapWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
        x11.XRaiseWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
        x11.XDestroyWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
        x11.XFlush.argtypes = [ctypes.c_void_p]
        x11.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
        x11.XPending.argtypes = [ctypes.c_void_p]
        x11.XNextEvent.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        x11.XCreateBitmapFromData.restype = ctypes.c_ulong
        x11.XCreateBitmapFromData.argtypes = [
            ctypes.c_void_p, ctypes.c_ulong, ctypes.c_char_p, ctypes.c_uint, ctypes.c_uint
        ]
        x11.XFreePixmap.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
        xext.XShapeCombineMask.argtypes = [
            ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int,
            ctypes.c_int, ctypes.c_int, ctypes.c_ulong, ctypes.c_int,
        ]

        self.x11 = x11
        self.xext = xext
        self.dpy = x11.XOpenDisplay(None)
        if not self.dpy:
            raise RuntimeError("无法连接 X11；Wayland 会话需要 XWayland")
        self.screen = x11.XDefaultScreen(self.dpy)
        self.root = x11.XDefaultRootWindow(self.dpy)
        info = XVisualInfo()
        if not x11.XMatchVisualInfo(self.dpy, self.screen, 32, TRUE_COLOR, ctypes.byref(info)):
            raise RuntimeError("X server 不提供 32 位 ARGB visual")
        self.visual = info.visual
        self.depth = 32
        self.colormap = x11.XCreateColormap(self.dpy, self.root, self.visual, 0)


_X_INSTANCE: _X | None = None


def shared() -> _X:
    global _X_INSTANCE
    if _X_INSTANCE is None:
        _X_INSTANCE = _X()
    return _X_INSTANCE


def _premultiplied_bgra(rgba: Image.Image) -> bytes:
    """RGB 预乘 alpha 后转成 BGRA（X 的 depth=32 窗口要求预乘）。"""
    r, g, b, a = rgba.split()
    alpha_rgb = Image.merge("RGB", (a, a, a))
    pre = ImageChops.multiply(Image.merge("RGB", (r, g, b)), alpha_rgb)
    return Image.merge("RGBA", (*pre.split(), a)).tobytes("raw", "BGRA")


_REVERSED = bytes(int(f"{byte:08b}"[::-1], 2) for byte in range(256))


def _input_bits(alpha: Image.Image, threshold: int) -> tuple[int, bytes]:
    """生成 SHAPE_INPUT 用的 1 位掩码；宽度按 32 位补齐，位序 LSBFirst。

    PIL 的 "1" 模式已经是行内打包，只差位序反转和行尾补齐，所以比逐像素
    循环快一个数量级 —— 这个函数每换一帧都要跑一次。
    """
    w, h = alpha.size
    padded = ((w + 31) // 32) * 32
    row_bytes = (w + 7) // 8
    packed = alpha.point(lambda v: 255 if v > threshold else 0).convert("1").tobytes()
    stride = padded // 8
    bits = bytearray(stride * h)
    for y in range(h):
        src = packed[y * row_bytes:(y + 1) * row_bytes]
        base = y * stride
        for i, byte in enumerate(src):
            bits[base + i] = _REVERSED[byte]
    return padded, bytes(bits)


class ArgbWindow:
    """一个 depth=32 的无边框窗口，支持逐像素透明 + 输入穿透。"""

    def __init__(
        self,
        width: int,
        height: int,
        x: int = 0,
        y: int = 0,
        name: str = "argb",
        interactive: bool = True,
    ) -> None:
        xc = shared()
        self._xc = xc
        self.name = name
        self.interactive = interactive
        attrs = XSetWindowAttributes()
        attrs.background_pixel = 0
        attrs.border_pixel = 0
        attrs.colormap = xc.colormap
        attrs.override_redirect = 1
        attrs.event_mask = (
            EXPOSURE_MASK | BUTTON_PRESS_MASK | BUTTON_RELEASE_MASK
            | POINTER_MOTION_MASK | STRUCTURE_NOTIFY_MASK
        ) if interactive else EXPOSURE_MASK
        mask = (
            CW_BACK_PIXEL | CW_BORDER_PIXEL | CW_COLORMAP
            | CW_OVERRIDE_REDIRECT | CW_EVENT_MASK
        )
        self.wid = xc.x11.XCreateWindow(
            xc.dpy, xc.root, int(x), int(y), int(width), int(height),
            0, 32, 1, xc.visual, mask, ctypes.byref(attrs),
        )
        self.gc = xc.x11.XCreateGC(xc.dpy, self.wid, 0, None)
        self.width, self.height = int(width), int(height)
        self._img = None
        self._buf = None
        self._ximage = None
        self.visible = False

    # --- 生命周期 ---
    def show(self) -> None:
        if not self.visible:
            self._xc.x11.XMapRaised(self._xc.dpy, self.wid)
            self._xc.x11.XFlush(self._xc.dpy)
            self.visible = True

    def hide(self) -> None:
        """最小化：unmap 窗口，画面与输入一起消失，但窗口资源保留。"""
        if self.visible:
            self._xc.x11.XUnmapWindow(self._xc.dpy, self.wid)
            self._xc.x11.XFlush(self._xc.dpy)
            self.visible = False

    def raise_(self) -> None:
        self._xc.x11.XRaiseWindow(self._xc.dpy, self.wid)
        self._xc.x11.XFlush(self._xc.dpy)

    def destroy(self) -> None:
        try:
            self._xc.x11.XDestroyWindow(self._xc.dpy, self.wid)
            self._xc.x11.XFlush(self._xc.dpy)
        except Exception:
            pass
        self.visible = False

    # --- 绘制 ---
    def paint(self, rgba: Image.Image) -> None:
        xc = self._xc
        w, h = rgba.size
        if (w, h) != (self.width, self.height):
            self.width, self.height = w, h
            xc.x11.XResizeWindow(xc.dpy, self.wid, w, h)
            self._ximage = None
        buf = _premultiplied_bgra(rgba)
        if self._img is None or len(self._img) != len(buf):
            # XImage 直接引用这块内存，必须常驻
            self._img = (ctypes.c_char * len(buf)).from_buffer_copy(buf)
            self._ximage = xc.x11.XCreateImage(
                xc.dpy, xc.visual, 32, Z_PIXMAP, 0, self._img, w, h, 32, 0
            )
        else:
            ctypes.memmove(self._img, buf, len(buf))
        xc.x11.XPutImage(
            xc.dpy, self.wid, self.gc, self._ximage, 0, 0, 0, 0, w, h
        )
        xc.x11.XFlush(xc.dpy)

    def set_input_from_alpha(self, rgba: Image.Image, threshold: int = 24) -> None:
        """输入区域按 alpha 裁剪；透明处鼠标穿透到下层窗口。"""
        xc = self._xc
        w, h = rgba.size
        padded, bits = _input_bits(rgba.getchannel("A"), threshold)
        pix = xc.x11.XCreateBitmapFromData(xc.dpy, xc.root, bits, padded, h)
        xc.xext.XShapeCombineMask(xc.dpy, self.wid, SHAPE_INPUT, 0, 0, pix, SHAPE_SET)
        xc.x11.XFlush(xc.dpy)
        xc.x11.XFreePixmap(xc.dpy, pix)

    def clear_input(self) -> None:
        """把输入区域设为空：整窗鼠标穿透（草坪条用）。"""
        xc = self._xc
        bits = bytes((((self.width + 31) // 32) * 4) * max(1, self.height))
        pix = xc.x11.XCreateBitmapFromData(
            xc.dpy, xc.root, bits, ((self.width + 31) // 32) * 32, max(1, self.height)
        )
        xc.xext.XShapeCombineMask(xc.dpy, self.wid, SHAPE_INPUT, 0, 0, pix, SHAPE_SET)
        xc.x11.XFlush(xc.dpy)
        xc.x11.XFreePixmap(xc.dpy, pix)

    def move(self, x: int, y: int) -> None:
        self._xc.x11.XMoveWindow(self._xc.dpy, self.wid, int(x), int(y))
        self._xc.x11.XFlush(self._xc.dpy)


class EventPump:
    """在后台线程读 X 事件，投递到队列；主线程定时消费。"""

    def __init__(self) -> None:
        self._xc = shared()
        self.events: "queue.Queue[tuple]" = queue.Queue()
        self._windows: set[int] = set()
        self._names: dict[int, str] = {}
        self._dragging = False
        self._running = True
        self._thread = threading.Thread(target=self._loop, daemon=True)

    def register(self, win: ArgbWindow) -> None:
        self._windows.add(win.wid)
        self._names[win.wid] = win.name

    def start(self) -> None:
        self._thread.start()

    def stop(self) -> None:
        self._running = False

    def _loop(self) -> None:
        xc = self._xc
        buf = (ctypes.c_byte * 192)()
        while self._running:
            if xc.x11.XPending(xc.dpy) <= 0:
                time.sleep(0.01)
                continue
            xc.x11.XNextEvent(xc.dpy, ctypes.byref(buf))
            ev = ctypes.cast(buf, ctypes.POINTER(XButtonEvent)).contents
            if ev.window not in self._windows:
                continue
            name = self._names.get(ev.window, "")
            if ev.type == BUTTON_PRESS:
                self._dragging = ev.button == 1
                self.events.put(("press", (name, ev.button, ev.x, ev.y, ev.x_root, ev.y_root)))
            elif ev.type == MOTION_NOTIFY and self._dragging:
                self.events.put(("motion", (name, ev.x_root, ev.y_root)))
            elif ev.type == BUTTON_RELEASE:
                self._dragging = False
                self.events.put(("release", (name, ev.x_root, ev.y_root)))
