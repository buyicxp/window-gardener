"""X11 平台适配层：把 Win32 的分层窗 / 窗口枚举 / DPI 换成 X11 + xdotool 实现。

不依赖 gtk/Qt 开发包，也不依赖 wine；只用到系统自带的 libX11/libXext 和 xdotool。
"""

from __future__ import annotations

import ctypes
import re
import subprocess
from dataclasses import dataclass
from typing import Iterable

from PIL import Image


class XRectangle(ctypes.Structure):
    _fields_ = [
        ("x", ctypes.c_short),
        ("y", ctypes.c_short),
        ("width", ctypes.c_ushort),
        ("height", ctypes.c_ushort),
    ]


class XShape:
    """用 XShape 实现逐像素 alpha 的裁剪/点击穿透。"""

    SHAPE_BOUNDING = 0
    SHAPE_CLIP = 1
    SHAPE_SET = 0

    def __init__(self) -> None:
        x11 = ctypes.CDLL("libX11.so.6")
        xext = ctypes.CDLL("libXext.so.6")

        x11.XOpenDisplay.restype = ctypes.c_void_p
        x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
        x11.XDefaultRootWindow.restype = ctypes.c_ulong
        x11.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
        x11.XCreateBitmapFromData.restype = ctypes.c_ulong
        x11.XCreateBitmapFromData.argtypes = [
            ctypes.c_void_p, ctypes.c_ulong, ctypes.c_char_p,
            ctypes.c_uint, ctypes.c_uint,
        ]
        x11.XFreePixmap.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
        x11.XFlush.argtypes = [ctypes.c_void_p]

        xext.XShapeCombineMask.argtypes = [
            ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int,
            ctypes.c_int, ctypes.c_int, ctypes.c_ulong, ctypes.c_int,
        ]

        self._x11 = x11
        self._xext = xext
        self._dpy = x11.XOpenDisplay(None)
        if not self._dpy:
            raise RuntimeError("无法连接 X11 显示；Wayland 会话请使用 XWayland")
        self._root = x11.XDefaultRootWindow(self._dpy)

    @staticmethod
    def padded_width(width: int) -> int:
        # X11 位图按 32 位对齐；宽度不是 32 的整数倍时形状会错位。
        return ((width + 31) // 32) * 32

    def _bitmap(self, width: int, height: int, alpha: Image.Image, threshold: int) -> int:
        stride = width // 8
        pixels = alpha.load()
        bits = bytearray(stride * height)
        for y in range(height):
            row = y * stride
            for x in range(width):
                if pixels[x, y] > threshold:
                    # X11 位序为 LSBFirst：字节内低位对应左侧像素。
                    bits[row + (x // 8)] |= 1 << (x % 8)
        return self._x11.XCreateBitmapFromData(
            self._dpy, self._root, bytes(bits), width, height
        )

    def apply_alpha(
        self,
        window_id: int,
        rgba: Image.Image,
        threshold: int = 24,
        kind: int = SHAPE_BOUNDING,
    ) -> None:
        """按图片 alpha 裁剪窗口（kind=BOUNDING 同时裁剪输入，CLIP 仅裁剪显示）。"""
        width = self.padded_width(rgba.width)
        height = rgba.height
        if width != rgba.width:
            padded = Image.new("RGBA", (width, height), (0, 0, 0, 0))
            padded.paste(rgba, (0, 0))
            rgba = padded
        mask = self._bitmap(width, height, rgba.getchannel("A"), threshold)
        self._xext.XShapeCombineMask(
            self._dpy, window_id, kind, 0, 0, mask, self.SHAPE_SET
        )
        self._x11.XFlush(self._dpy)
        self._x11.XFreePixmap(self._dpy, mask)

    def input_transparent(self, window_id: int) -> None:
        """把整个窗口的输入区域移到屏幕外，实现鼠标完全穿透。

        注意：XShape 的 BOUNDING 同时控制显示与输入，因此调用本方法的
        窗口会连带失去显示。仅用于确实不需要显示的辅助窗口；
        需要“可见 + 点击穿透”时改用 apply_alpha(SHAPE_BOUNDING)，
        透明像素会自动既不显示也不接收输入。
        """
        mask = self._x11.XCreateBitmapFromData(
            self._dpy, self._root, bytes([1]), 1, 1
        )
        self._xext.XShapeCombineMask(
            self._dpy, window_id, self.SHAPE_BOUNDING,
            -10000, -10000, mask, self.SHAPE_SET,
        )
        self._x11.XFlush(self._dpy)
        self._x11.XFreePixmap(self._dpy, mask)


@dataclass
class WindowInfo:
    wid: int
    x: int
    y: int
    width: int
    height: int
    title: str
    wm_class: str = ""
    wm_type: str = ""
    pid: int = 0
    wm_state: str = ""


def _run(args: list[str]) -> str:
    try:
        return subprocess.run(
            args, check=False, capture_output=True, text=True, timeout=2
        ).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return ""


def display_geometry() -> tuple[int, int]:
    raw = _run(["xdotool", "getdisplaygeometry"])
    parts = raw.split()
    if len(parts) >= 2 and parts[0].isdigit() and parts[1].isdigit():
        return int(parts[0]), int(parts[1])
    return 1920, 1080


def workarea() -> tuple[int, int, int, int]:
    """当前桌面的可用工作区 (x, y, w, h)：整块屏幕扣掉任务栏 / 面板之后剩下的部分。

    原版拿 `SystemParametersInfo(SPI_GETWORKAREA)` 算“桌面可用区域”，
    EWMH 里的对应物是 `_NET_WORKAREA`（每个虚拟桌面一组四个数）。
    读不到就退回整屏，行为和改之前一致。

    一次 xprop 同时读两个属性，避免多起一个进程。
    """
    raw = _run(["xprop", "-root", "_NET_WORKAREA", "_NET_CURRENT_DESKTOP"])
    nums: list[int] = []
    desk = 0
    for line in raw.splitlines():
        if "_NET_WORKAREA" in line:
            nums = [int(n) for n in re.findall(r"-?\d+", line.split("=", 1)[-1])]
        elif "_NET_CURRENT_DESKTOP" in line:
            found = re.findall(r"\d+", line.split("=", 1)[-1])
            if found:
                desk = int(found[-1])
    if len(nums) < 4:
        w, h = display_geometry()
        return 0, 0, w, h
    base = desk * 4
    if base + 4 > len(nums):
        base = 0
    x, y, w, h = nums[base:base + 4]
    if w <= 0 or h <= 0:
        w, h = display_geometry()
        return 0, 0, w, h
    return x, y, w, h


# --- 最前置窗口 -------------------------------------------------------------
# 原版用 GetForegroundWindow / EnumWindows 的 Z 序取“当前最上面的窗口”；
# EWMH 里对应 _NET_CLIENT_LIST_STACKING（自下而上的堆叠顺序）和 _NET_ACTIVE_WINDOW。

# 这些窗口不是用户“正在用的那扇窗”：桌面、面板、通知、菜单之类。
_SKIP_TYPES = (
    "_NET_WM_WINDOW_TYPE_DESKTOP",
    "_NET_WM_WINDOW_TYPE_DOCK",
    "_NET_WM_WINDOW_TYPE_SPLASH",
    "_NET_WM_WINDOW_TYPE_TOOLTIP",
    "_NET_WM_WINDOW_TYPE_MENU",
    "_NET_WM_WINDOW_TYPE_DROPDOWN_MENU",
    "_NET_WM_WINDOW_TYPE_POPUP_MENU",
    "_NET_WM_WINDOW_TYPE_NOTIFICATION",
)
_SKIP_CLASS = ("desktop", "dde-desktop", "panel", "dock")

_GEOM_KEYS = ("WINDOW", "X", "Y", "WIDTH", "HEIGHT", "SCREEN")


def _parse_window_ids(raw: str) -> list[int]:
    return [int(token, 16) for token in re.findall(r"0x[0-9a-fA-F]+", raw)]


def active_window() -> int:
    ids = _parse_window_ids(_run(["xprop", "-root", "_NET_ACTIVE_WINDOW"]))
    return ids[0] if ids else 0


def stacking_order() -> list[int]:
    """_NET_CLIENT_LIST_STACKING：自下而上，最后一个就是最前面的窗口。"""
    return _parse_window_ids(_run(["xprop", "-root", "_NET_CLIENT_LIST_STACKING"]))


def window_detail(wid: int) -> WindowInfo | None:
    """单扇窗的几何 + 标题 + WM_CLASS + 窗口类型 + pid（两次子进程调用）。"""
    if not wid:
        return None
    raw = _run(
        ["xdotool", "getwindowgeometry", "--shell", str(wid),
         "getwindowname", str(wid)]
    )
    box: dict[str, str] = {}
    title = ""
    for line in raw.splitlines():
        line = line.strip()
        if not line:
            continue
        key = line.split("=", 1)[0]
        if "=" in line and key in _GEOM_KEYS:
            box[key] = line.split("=", 1)[1]
        else:
            title = line
    try:
        x, y = int(box["X"]), int(box["Y"])
        width, height = int(box["WIDTH"]), int(box["HEIGHT"])
    except (KeyError, ValueError):
        return None

    props = _run(
        ["xprop", "-id", str(wid),
         "WM_CLASS", "_NET_WM_WINDOW_TYPE", "_NET_WM_STATE", "_NET_WM_PID"]
    )
    wm_class = ""
    wm_type = ""
    wm_state = ""
    for line in props.splitlines():
        if line.startswith("WM_CLASS"):
            value = line.split("=", 1)[1] if "=" in line else ""
            parts = re.findall(r'"([^"]*)"', value)
            wm_class = parts[-1] if parts else value.strip().strip('"')
        elif line.startswith("_NET_WM_WINDOW_TYPE"):
            wm_type = line.split("=", 1)[1].strip() if "=" in line else ""
        elif line.startswith("_NET_WM_STATE"):
            wm_state = line.split("=", 1)[1].strip() if "=" in line else ""
    match = re.search(r"_NET_WM_PID[^=]*=\s*(\d+)", props)
    pid = int(match.group(1)) if match else 0
    return WindowInfo(wid, x, y, width, height, title, wm_class, wm_type, pid, wm_state)


def _usable(info: WindowInfo, skip_pids: set[int], min_width: int, min_height: int) -> bool:
    if info.pid and info.pid in skip_pids:
        return False
    # 最小化的窗口仍然留在 _NET_CLIENT_LIST_STACKING 里，Map State 也还是 IsViewable
    # （KWin 只是不再合成它），只能靠 _NET_WM_STATE_HIDDEN 认出来。
    if "_NET_WM_STATE_HIDDEN" in info.wm_state:
        return False
    # SKIP_TASKBAR 的是桌面挂件（便签、悬浮小工具）——不占任务栏就不算“打开的窗口”，
    # 否则桌面上只剩一张便签时草坪会跑去贴那张便签。
    if "_NET_WM_STATE_SKIP_TASKBAR" in info.wm_state:
        return False
    if info.width < min_width or info.height < min_height:
        return False
    if any(kind in info.wm_type for kind in _SKIP_TYPES):
        return False
    lower = info.wm_class.lower()
    return not any(hint in lower for hint in _SKIP_CLASS)


def front_window(
    exclude_pids: Iterable[int] = (),
    exclude_wids: Iterable[int] = (),
    min_width: int = 120,
    min_height: int = 60,
) -> WindowInfo | None:
    """当前最前面的普通窗口；一扇都没有（只剩桌面）时返回 None。

    从堆叠顺序顶端往下找第一扇“像正常应用窗口”的；都不合格再退回
    _NET_ACTIVE_WINDOW。正常情况 3 次子进程调用（读栈顶 + 取几何 + 取属性）。
    """
    skip_pids = {int(p) for p in exclude_pids if p}
    skip_wids = {int(w) for w in exclude_wids if w}
    for wid in reversed(stacking_order()):
        if wid in skip_wids:
            continue
        info = window_detail(wid)
        if info is not None and _usable(info, skip_pids, min_width, min_height):
            return info
    # 栈里一扇合格的都没有：退回“当前聚焦窗口”（某些 WM 的栈顶是面板/输入法窗）
    active = active_window()
    if active and active not in skip_wids:
        info = window_detail(active)
        if info is not None and _usable(info, skip_pids, min_width, min_height):
            return info
    return None
