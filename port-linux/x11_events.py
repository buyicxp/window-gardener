"""X11 事件监控：EWMH 窗口变化 + 全局热键。

窗口变化用 libX11 的 PropertyNotify/ConfigureNotify；
全局热键用 xinput test-xi2 的 RawKeyPress（在 XWayland 下实测可用，
比 XGrabKey 更少受 WM 抢占影响）。
"""

from __future__ import annotations

import ctypes
import re
import subprocess
import threading
import time
from typing import Callable, Dict

import wg_debug

PropertyNotify = 33
ConfigureNotify = 22
DestroyNotify = 17
PropertyChangeMask = 1 << 22
StructureNotifyMask = 1 << 17
SubstructureNotifyMask = 1 << 19

XK_Control_L = 0xFFE3
XK_Control_R = 0xFFE4
XK_Alt_L = 0xFFE9
XK_Alt_R = 0xFFEA
XK_M = 0x6D
XK_P = 0x70
XK_Q = 0x71


class XAnyEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int), ("serial", ctypes.c_ulong),
        ("send_event", ctypes.c_int), ("display", ctypes.c_void_p),
        ("window", ctypes.c_ulong),
    ]


class XPropertyEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int), ("serial", ctypes.c_ulong),
        ("send_event", ctypes.c_int), ("display", ctypes.c_void_p),
        ("window", ctypes.c_ulong), ("atom", ctypes.c_ulong),
        ("time", ctypes.c_ulong), ("state", ctypes.c_int),
    ]


class XConfigureEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int), ("serial", ctypes.c_ulong),
        ("send_event", ctypes.c_int), ("display", ctypes.c_void_p),
        ("event", ctypes.c_ulong), ("window", ctypes.c_ulong),
        ("x", ctypes.c_int), ("y", ctypes.c_int),
        ("width", ctypes.c_int), ("height", ctypes.c_int),
        ("border_width", ctypes.c_int), ("above", ctypes.c_ulong),
        ("override_redirect", ctypes.c_int),
    ]


class XErrorEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int), ("display", ctypes.c_void_p),
        ("resourceid", ctypes.c_ulong), ("serial", ctypes.c_ulong),
        ("error_code", ctypes.c_ubyte), ("request_code", ctypes.c_ubyte),
        ("minor_code", ctypes.c_ubyte),
    ]


# 目标窗口随时可能被关掉，watch 之后对它 XSelectInput 会报 BadWindow；
# Xlib 的默认错误处理是直接 exit(1)，那样窗口一关整个宠物就没了。
_ERROR_HANDLER = None
_IGNORED_ERRORS = {3, 4, 9, 11}   # BadWindow / BadPixmap / BadDrawable / BadAlloc


def install_error_handler() -> None:
    global _ERROR_HANDLER
    if _ERROR_HANDLER is not None:
        return
    x11 = ctypes.CDLL("libX11.so.6")

    def handler(_dpy, event):
        try:
            ev = ctypes.cast(event, ctypes.POINTER(XErrorEvent)).contents
            if ev.error_code not in _IGNORED_ERRORS:
                wg_debug.log(f"X error {ev.error_code} (request {ev.request_code})")
        except Exception:
            pass
        return 0

    _ERROR_HANDLER = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p)(handler)
    x11.XSetErrorHandler(_ERROR_HANDLER)


def _keyboard_device() -> int:
    try:
        out = subprocess.run(
            ["xinput", "list", "--short"], capture_output=True,
            text=True, timeout=2, check=False,
        ).stdout
        for line in out.splitlines():
            if "Virtual core keyboard" in line:
                match = re.search(r"id=(\d+)", line)
                if match:
                    return int(match.group(1))
    except OSError:
        pass
    return 3


class XMonitor:
    def __init__(self, dispatch: Callable[[str, object], None]) -> None:
        self.dispatch = dispatch
        install_error_handler()
        x11 = ctypes.CDLL("libX11.so.6")
        x11.XOpenDisplay.restype = ctypes.c_void_p
        x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
        x11.XDefaultRootWindow.restype = ctypes.c_ulong
        x11.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
        x11.XInternAtom.restype = ctypes.c_ulong
        x11.XInternAtom.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int]
        x11.XKeysymToKeycode.restype = ctypes.c_ubyte
        x11.XKeysymToKeycode.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
        x11.XSelectInput.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_long]
        x11.XPending.argtypes = [ctypes.c_void_p]
        x11.XNextEvent.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        x11.XFlush.argtypes = [ctypes.c_void_p]

        self._x11 = x11
        self._dpy = x11.XOpenDisplay(None)
        if not self._dpy:
            raise RuntimeError("XMonitor 无法连接 X11")
        self._root = x11.XDefaultRootWindow(self._dpy)
        self._atom_client_list = x11.XInternAtom(self._dpy, b"_NET_CLIENT_LIST", 0)
        self._atom_stacking = x11.XInternAtom(self._dpy, b"_NET_CLIENT_LIST_STACKING", 0)
        self._atom_active = x11.XInternAtom(self._dpy, b"_NET_ACTIVE_WINDOW", 0)

        self._key_map: Dict[int, str] = {}
        self._ctrl_codes = {
            int(x11.XKeysymToKeycode(self._dpy, XK_Control_L)),
            int(x11.XKeysymToKeycode(self._dpy, XK_Control_R)),
        }
        self._alt_codes = {
            int(x11.XKeysymToKeycode(self._dpy, XK_Alt_L)),
            int(x11.XKeysymToKeycode(self._dpy, XK_Alt_R)),
        }

        self._watched: set[int] = set()
        self._running = True
        self._proc: subprocess.Popen | None = None
        self._event_thread = threading.Thread(target=self._event_loop, daemon=True)
        self._key_thread = threading.Thread(target=self._key_loop, daemon=True)

        x11.XSelectInput(
            self._dpy, self._root,
            PropertyChangeMask | SubstructureNotifyMask | StructureNotifyMask,
        )

    def grab_hotkey(self, keysym: int, name: str, base_mask: int = 0) -> None:
        """保留同名接口：这里只是登记 xinput 原始按键要匹配的名字。"""
        code = int(self._x11.XKeysymToKeycode(self._dpy, keysym))
        if code:
            self._key_map[code] = name

    def watch_window(self, wid: int) -> None:
        if not wid or wid in self._watched:
            return
        self._watched.add(wid)
        self._x11.XSelectInput(self._dpy, wid, PropertyChangeMask | StructureNotifyMask)
        self._x11.XFlush(self._dpy)

    def start(self) -> None:
        self._event_thread.start()
        self._key_thread.start()

    def stop(self) -> None:
        self._running = False
        if self._proc and self._proc.poll() is None:
            self._proc.terminate()

    def _event_loop(self) -> None:
        buf = (ctypes.c_byte * 192)()
        while self._running:
            if self._x11.XPending(self._dpy) <= 0:
                time.sleep(0.02)
                continue
            self._x11.XNextEvent(self._dpy, ctypes.byref(buf))
            ev = ctypes.cast(buf, ctypes.POINTER(XAnyEvent)).contents
            if ev.type == PropertyNotify:
                prop = ctypes.cast(buf, ctypes.POINTER(XPropertyEvent)).contents
                if prop.atom in (
                    self._atom_client_list, self._atom_stacking, self._atom_active
                ) or prop.window in self._watched:
                    self.dispatch("windows_changed", None)
            elif ev.type == ConfigureNotify:
                cfg = ctypes.cast(buf, ctypes.POINTER(XConfigureEvent)).contents
                if cfg.window in self._watched:
                    self.dispatch("windows_changed", None)
            elif ev.type == DestroyNotify and ev.window in self._watched:
                self._watched.discard(ev.window)
                self.dispatch("windows_changed", None)

    def _key_loop(self) -> None:
        if not self._key_map:
            return
        try:
            self._proc = subprocess.Popen(
                ["xinput", "test-xi2", "--root", str(_keyboard_device())],
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, bufsize=1,
            )
        except OSError:
            return
        event_type = 0
        pressed: set[int] = set()
        ctrl = alt = False
        while self._running and self._proc and self._proc.poll() is None:
            line = self._proc.stdout.readline()
            if not line:
                break
            stripped = line.strip()
            if stripped.startswith("EVENT type "):
                match = re.match(r"EVENT type (\d+)", stripped)
                event_type = int(match.group(1)) if match else 0
                continue
            match = re.match(r"detail:\s*(\d+)", stripped)
            if not match or event_type not in (13, 14):
                continue
            code = int(match.group(1))
            if wg_debug.ENABLED:
                wg_debug.log(f"key type={event_type} code={code}")
            if event_type == 13:  # RawKeyPress
                if code in self._ctrl_codes:
                    ctrl = True
                elif code in self._alt_codes:
                    alt = True
                elif ctrl and alt and code in self._key_map and code not in pressed:
                    self.dispatch("hotkey", self._key_map[code])
                pressed.add(code)
            else:  # RawKeyRelease
                pressed.discard(code)
                if code in self._ctrl_codes:
                    ctrl = False
                elif code in self._alt_codes:
                    alt = False
