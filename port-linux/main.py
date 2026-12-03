#!/usr/bin/env python3
"""窗口园丁 · UOS/Linux 移植原型。

运行（在本目录下）：
    python3 main.py

调试日志：`WG_DEBUG=1 python3 main.py`，默认写
`~/.cache/window-gardener/debug.log`（可用 `WG_DEBUG_LOG` 改路径）。

linux 侧替代关系：
    Win32 分层透明窗 (UpdateLayeredWindow) -> depth=32 的 ARGB 窗口 + 预乘 alpha
    GetForegroundWindow / Z 序             -> _NET_CLIENT_LIST_STACKING + _NET_ACTIVE_WINDOW
    DWM 外框 / cloaked                     -> xdotool 几何 + _NET_WM_WINDOW_TYPE 过滤
    %APPDATA%/ini                          -> ~/.config/window-gardener/config.ini
    Shell_NotifyIcon                       -> 右键菜单 + 全局热键（不占状态栏）
"""

from __future__ import annotations

import configparser
import os
import queue
import random
import threading
import time
import tkinter as tk
from pathlib import Path
from types import SimpleNamespace

from pet_core import (
    FLOWER_NAMES, SPECIES, ArtStore, Butterfly, Garden, Pet, species_for_class,
)
from x11_argb import ArgbWindow, EventPump
from x11_events import XK_P, XK_Q, XMonitor
import wg_debug
from x11_layer import WindowInfo, display_geometry, front_window, workarea

CONFIG_DIR = Path(os.path.expanduser("~/.config/window-gardener"))
CONFIG_FILE = CONFIG_DIR / "config.ini"

# 最前置窗口稳定这么久之后，草坪才跟着换位置。
# 切窗口 / 拖窗口时 Z 序会连着跳好几次，不设门槛的话草坪会一路乱窜。
SETTLE_SECONDS = 3.0

# 甩出去的判定：松手时指针速度超过这个值就走“飞出去 + 弹一下”
THROW_SPEED = 700.0


def load_config() -> configparser.ConfigParser:
    cfg = configparser.ConfigParser()
    cfg.read_dict({"size": {"cat": "1.0", "lawn": "100", "plant": "100"},
                   "flowers": {"plan": ""}})
    if CONFIG_FILE.exists():
        cfg.read(CONFIG_FILE)
    return cfg


def save_config(cfg: configparser.ConfigParser) -> None:
    CONFIG_DIR.mkdir(parents=True, exist_ok=True)
    # 写之前先留一份上一版（config.ini.bak）：哪次写坏了还能从这儿捞回来
    if CONFIG_FILE.exists():
        try:
            bak = CONFIG_FILE.with_suffix(".ini.bak")
            bak.write_bytes(CONFIG_FILE.read_bytes())
        except OSError:
            pass
    with CONFIG_FILE.open("w", encoding="utf-8") as fh:
        cfg.write(fh)


class Target:
    """把窗口几何和花园状态绑在一起，对应原版的“某扇窗的窗台”。

    kind == "window" 时 x/y/width/height 是那扇窗的外框；
    kind == "floor" 时是一块铺在屏幕最底部的假窗台（桌面没有窗口可站）。
    """

    def __init__(self, info: object, garden: Garden, kind: str = "window") -> None:
        self.kind = kind
        self.wid = getattr(info, "wid", 0)
        self.x = info.x
        self.y = info.y
        self.width = info.width
        self.height = info.height
        self.title = getattr(info, "title", "演示窗口")
        self.wm_class = getattr(info, "wm_class", "")
        self._garden = garden

    @property
    def plants(self) -> list:
        """始终取花园当前的植株列表。

        不能在这里缓存 `garden.plants`：`Garden.layout()` 换宽度时是重新赋值一个新列表，
        缓存下来的还是旧的那个（首次就是空列表），猫会一直以为草坪上没有植物、从不浇水。
        """
        return self._garden.plants

    @property
    def signature(self) -> tuple:
        """决定草坪长什么样的那几个量；只变高度不影响草地位置。"""
        return (self.kind, self.wid, self.x, self.y, self.width)

    def water(self, plant: object) -> None:
        self._garden.water(plant)

    def thirsty(self) -> list:
        """按“先照顾没长成的苗、再照顾最渴的”排出该浇的几株。"""
        return self._garden.thirsty()


class TargetWatcher(threading.Thread):
    """后台探测“最前置窗口”。

    xdotool / xprop 每次都要起进程（几十毫秒），放主线程里跑会让动画一顿一顿的，
    所以单独开线程轮询，主线程只读最近一次结果，全程不阻塞。
    """

    INTERVAL = 2.0      # 兜底轮询周期；正常切换/拖动靠 EWMH 事件即时唤醒，不用等这么久
    MIN_GAP = 0.4       # 硬下限：拖窗口/动画会刷一堆事件，别把探测打成忙轮询

    def __init__(self, exclude_pids: tuple = (), exclude_wids: tuple = ()) -> None:
        super().__init__(daemon=True, name="target-watcher")
        self.latest: WindowInfo | None = None
        self.latest_workarea: tuple[int, int, int, int] | None = None
        self.ready = threading.Event()      # 第一轮探测完成（可能是“没有窗口”）
        self._exclude_pids = tuple(p for p in exclude_pids if p)
        self._exclude_wids = tuple(w for w in exclude_wids if w)
        self._wake = threading.Event()
        self._running = True

    def poll_now(self) -> None:
        """窗口事件来了：别等下一个轮询周期。"""
        self._wake.set()

    def stop(self) -> None:
        self._running = False
        self._wake.set()

    def run(self) -> None:
        while self._running:
            started = time.monotonic()
            try:
                info = front_window(
                    exclude_pids=self._exclude_pids,
                    exclude_wids=self._exclude_wids,
                )
            except Exception:
                info = None
            # 工作区 = 整屏扣掉任务栏。首轮必须读（免得切到地面时先按整屏摆一次再跳），
            # 之后只在“无窗口”时需要——那时本来就在起进程，顺手跟着刷新任务栏高度。
            if info is None or self.latest_workarea is None:
                try:
                    self.latest_workarea = workarea()
                except Exception:
                    pass
            self.latest = info
            self.ready.set()
            elapsed = time.monotonic() - started
            if elapsed < self.MIN_GAP:
                time.sleep(self.MIN_GAP - elapsed)
            self._wake.wait(self.INTERVAL)
            self._wake.clear()


class App:
    def __init__(self) -> None:
        self.cfg = load_config()
        plant_pct = float(self.cfg.get("size", "plant", fallback="100") or 100)
        self.art = ArtStore(plant_scale=max(70.0, min(260.0, plant_pct)) / 100.0)
        self.garden = Garden(self.art)
        self.garden.density = float(self.cfg.get("size", "lawn", fallback="100")) / 100
        # 自己种过的那一排（[flowers] plan = "120:0:2 300:3:1"），有就按它摆
        self.garden.load_plan(self.cfg.get("flowers", "plan", fallback=""))
        self.pet = Pet(self.art)
        self.pet.scale = float(self.cfg.get("size", "cat", fallback="1.0"))

        # Tk 只负责右键菜单；猫与草坪是 ARGB 原生窗口，桌面上不再有任何工具条。
        self.root = tk.Tk()
        self.root.withdraw()
        self.screen_w, self.screen_h = display_geometry()
        # 可用工作区：整屏扣掉任务栏。启动时先用整屏兜底，探测线程拿到真实值后覆盖。
        self.workarea = (0, 0, self.screen_w, self.screen_h)

        self.cat_win = ArgbWindow(
            self.art.cat_w, self.art.cat_win_h, name="cat", interactive=True
        )
        self.cat_win.show()

        # 草坪要接右键（拔花/种花）：输入区域只给花朵本身，草皮和其余地方照样穿透
        self.garden_win = ArgbWindow(400, self.art.garden_h, name="lawn", interactive=True)
        self.garden_win.show()

        # 蝴蝶单独一个小窗：只有一小块，重画代价低，也不会把草坪整条刷新
        self.bfly_win = ArgbWindow(40, 34, name="bfly", interactive=False)
        self.bfly = None
        self.bfly_next_at = 0.0
        self._bfly_last_paint = 0.0
        self._bfly_hw = (self.art.butterflies[0].width if self.art.butterflies else 26,
                         self.art.butterflies[0].height if self.art.butterflies else 24)

        self.target: Target | None = None
        self.paused = False
        self.last = time.monotonic()
        self.last_raise = 0.0
        self.tick_count = 0
        self.drag_offset = (0.0, 0.0)
        self.drag_v = (0.0, 0.0)
        self.drag_last = (0.0, 0.0, 0.0)     # (x, y, t) 上一次拖动采样
        self._ptr_last = (0, 0)
        self._ptr_still = time.monotonic()
        self._cat_last_frame: tuple | None = None
        self._cat_last_pos: tuple | None = None
        self._garden_last_geom: tuple | None = None
        self._garden_signature: tuple | None = None
        # 候选目标（还没过“稳定 3 秒”这道门槛的那一个）
        self._pending: Target | None = None
        self._pending_sig: tuple | None = None
        self._pending_since = 0.0

        self.menu = tk.Menu(self.root, tearoff=0)
        self.menu.add_command(label="暂停 / 继续", command=self.toggle_pause)
        self.menu.add_command(label="重置当前窗口的花朵", command=self.reset_garden)
        plant_menu = tk.Menu(self.menu, tearoff=0)
        for i, name in enumerate(FLOWER_NAMES):
            plant_menu.add_command(
                label=name, command=lambda sp=i: self.plant_flower(sp))
        self.menu.add_cascade(label="种一朵花", menu=plant_menu)
        self.menu.add_separator()
        self.menu.add_command(label="退出", command=self.quit)
        self.root.bind_all("<Escape>", lambda e: self.quit())

        # 点在某朵花上弹的菜单（拔掉 / 换品种）
        self.flower_menu = tk.Menu(self.root, tearoff=0)
        self._flower_index = -1

        # 鼠标事件来自 ARGB 窗口（另一个 X 连接，后台线程只入队）
        self.pump = EventPump()
        self.pump.register(self.cat_win)
        self.pump.register(self.garden_win)
        self.pump.start()
        self.events: "queue.Queue[tuple]" = self.pump.events

        self.monitor = XMonitor(self.dispatch)
        self.monitor.grab_hotkey(XK_P, "pause")
        self.monitor.grab_hotkey(XK_Q, "quit")
        self.monitor.start()

        self.watcher = TargetWatcher(
            exclude_pids=(os.getpid(),),
            exclude_wids=(self.cat_win.wid, self.garden_win.wid, self.bfly_win.wid),
        )
        self.watcher.start()

    # --- 事件 ---
    def dispatch(self, kind: str, payload: object) -> None:
        """后台线程只入队；Tk 不是线程安全的。"""
        if wg_debug.ENABLED:
            wg_debug.log(f"{kind} {payload}")
        self.events.put((kind, payload))

    def drain_events(self) -> None:
        for _ in range(64):
            try:
                kind, payload = self.events.get_nowait()
            except queue.Empty:
                return
            if kind == "hotkey":
                if payload == "pause":
                    self.toggle_pause()
                elif payload == "quit":
                    self.quit()
                    return
            elif kind == "windows_changed":
                self.watcher.poll_now()
            elif kind == "press":
                name, button, _x, _y, xr, yr = payload
                if name == "lawn":
                    if button == 3:
                        self.open_flower_menu(int(xr), int(yr))
                    continue
                if name != "cat":
                    continue
                if button == 3:
                    self.menu.tk_popup(int(xr), int(yr))
                elif button == 1:
                    self.on_press(int(xr), int(yr))
            elif kind == "motion":
                name, xr, yr = payload
                if name == "cat":
                    self.on_drag(int(xr), int(yr))
            elif kind == "release":
                self.on_release()

    # --- 交互 ---
    def quit(self) -> None:
        self.watcher.stop()
        self.monitor.stop()
        self.pump.stop()
        self.cat_win.destroy()
        self.garden_win.destroy()
        self.bfly_win.destroy()
        try:
            self.root.destroy()
        except Exception:
            pass

    def toggle_pause(self) -> None:
        self.paused = not self.paused

    def reset_garden(self) -> None:
        self.garden.reset()
        # 自己种的那一排：位置和品种留着，长势全部打回嫩芽（原版 ResetGarden）
        if self.garden.plan_mode:
            self.save_flowers()
        self.pet.climb.cancel()
        self.pet.job = None
        self.pet.target_x = None
        self.pet.set_action("idle")
        self._garden_signature = None

    def on_press(self, xr: int, yr: int) -> None:
        self.pet.climb.cancel()   # 用户把猫拎起来，中断回家/爬墙流程
        self.pet.dragging = True
        self.pet.falling = False
        self.pet.thrown = False
        self.drag_v = (0.0, 0.0)
        self.drag_last = (float(xr), float(yr), time.monotonic())
        # 记住“鼠标相对猫窗口左上角”的偏移，拖动时保持不变
        self.drag_offset = (
            xr - (self.pet.x - self.art.cat_w / 2),
            yr - self.pet.y,
        )

    def on_drag(self, xr: int, yr: int) -> None:
        if not self.pet.dragging:
            return
        now = time.monotonic()
        lx, ly, lt = self.drag_last
        dt = max(1e-3, now - lt)
        vx, vy = (xr - lx) / dt, (yr - ly) / dt
        # 速度做一点平滑，免得单帧抖动决定“是不是在甩”
        self.drag_v = (self.drag_v[0] * 0.6 + vx * 0.4, self.drag_v[1] * 0.6 + vy * 0.4)
        self.drag_last = (float(xr), float(yr), now)
        self.pet.x = xr - self.drag_offset[0]
        self.pet.y = yr - self.drag_offset[1]
        # 被拎着甩：按横向速度在 8 档摆姿里选一帧（原版 A_SWING）
        speed = abs(self.drag_v[0])
        if speed > 180:
            self.pet.set_action("swing")
            self.pet.bfly_left = self.drag_v[0] < 0
            k = min(1.0, speed / 1400.0)
            self.pet.frame = int(round(k * (len(self.art.frames["swing"]) - 1)))
        elif self.pet.action == "swing":
            self.pet.set_action("idle")

    def on_release(self) -> None:
        if not self.pet.dragging:
            return
        self.pet.dragging = False
        vx, vy = self.drag_v
        if (vx * vx + vy * vy) ** 0.5 > THROW_SPEED:
            # 甩出去了：自由飞行 + 弹一下（原版 g_thrown / A_FLUNG）
            self.pet.start_throw(vx * 0.55, vy * 0.55)
            return
        self.pet.falling = True
        self.pet.fall_v = 0.0
        self.pet.set_action("fall")

    # --- 花圃：拔花 / 换品种 / 种花 ---
    def _garden_origin(self) -> tuple[int, int]:
        if self._garden_last_geom:
            return self._garden_last_geom[1], self._garden_last_geom[2]
        return 0, 0

    def open_flower_menu(self, xr: int, yr: int) -> None:
        gx, gy = self._garden_origin()
        width = self._garden_last_geom[0] if self._garden_last_geom else self.garden.width
        idx = self.garden.plant_at_point(width, xr - gx, yr - gy)
        menu = self.flower_menu
        menu.delete(0, "end")
        if idx < 0:
            menu.add_command(label="（这里没有花）", state="disabled")
            menu.add_separator()
            for i, name in enumerate(FLOWER_NAMES):
                menu.add_command(label=f"在草坪中间种一株{name}",
                                 command=lambda sp=i: self.plant_flower(sp))
        else:
            plant = self.garden.plants[idx]
            self._flower_index = idx
            menu.add_command(
                label=f"第 {idx + 1} 朵：{FLOWER_NAMES[plant.species]}"
                      f"（{'嫩芽' if plant.stage == 0 else '花苞' if plant.stage == 1 else '盛开'}）",
                state="disabled")
            menu.add_separator()
            for i, name in enumerate(FLOWER_NAMES):
                menu.add_command(label=f"换成{name}",
                                 command=lambda sp=i: self.set_flower_species(sp))
            menu.add_separator()
            menu.add_command(label="拔掉这朵花", command=self.remove_flower)
        try:
            menu.tk_popup(int(xr), int(yr))
        finally:
            menu.grab_release()

    def set_flower_species(self, species: int) -> None:
        idx = self._flower_index
        if not (0 <= idx < len(self.garden.plants)):
            return
        self.garden.adopt_plan()
        plant = self.garden.plants[idx]
        plant.species = species
        pi = self.garden._plan_index(plant.u)
        if pi >= 0:
            self.garden.plan[pi]["sp"] = species
        self.save_flowers()
        self._garden_signature = None

    def remove_flower(self) -> None:
        if self.garden.remove_at(self._flower_index):
            self.save_flowers()
            # 行列变了，猫手上那趟活作废，免得它还惦记被拔掉的那株
            self.pet.job = None
            self.pet.target_x = None
            self._garden_signature = None

    def plant_flower(self, species: int) -> None:
        """在空得最开的地方种一株（原版在草坪上右键点位置种，这里没有空白草皮可点）。"""
        if not self.garden.plants:
            return
        band = self.garden.band(self.garden.width)
        gaps: list[tuple[float, float]] = []
        us = sorted(p.u for p in self.garden.plants)
        prev = -0.02
        for u in us:
            gaps.append((u - prev, (u + prev) / 2))
            prev = u
        gaps.append((1.02 - prev, (1.0 + prev) / 2))
        _, u = max(gaps)
        if self.garden.plant_at(u, species):
            self.save_flowers()
            self.pet.job = None
            self._garden_signature = None

    def save_flowers(self) -> None:
        if "flowers" not in self.cfg:
            self.cfg["flowers"] = {}
        self.cfg["flowers"]["plan"] = self.garden.plan_text() if self.garden.plan_mode else ""
        self.cfg["size"]["plant"] = str(int(round(self.art.plant_h / 28.0 * 100)))
        save_config(self.cfg)

    # --- 目标窗口 ---
    @property
    def ground(self) -> int:
        """地面线的 y：任务栏上沿。

        用 `_NET_WORKAREA` 的底边而不是屏幕底边，草坪和猫就都停在任务栏上面，
        不会把任务栏盖掉一截。任务栏在顶部时这依然是“内容区的下沿”，逻辑不变。
        """
        return self.workarea[1] + self.workarea[3]

    def sync_workarea(self) -> None:
        wa = self.watcher.latest_workarea
        if wa is not None:
            self.workarea = wa

    def floor_target(self) -> Target:
        """没有窗口可站：把“桌面地面”当成一条贴底的窗台，草坪浮在任务栏上沿。

        y 取 ground - 6：草坪底边（草叶下沿）落在任务栏上沿，
        猫的脚也落在同一条线上 —— 和窗台那套几何完全一致，不用另开分支。
        """
        wx, _wy, ww, _wh = self.workarea
        info = SimpleNamespace(
            wid=0, x=wx, y=self.ground - 6, width=ww, height=6,
            title="桌面", wm_class="desktop",
        )
        return Target(info, self.garden, kind="floor")

    def probe_target(self) -> Target:
        info = self.watcher.latest
        if info is None:
            return self.floor_target()
        # 窗口顶边贴着屏幕顶（最大化 / 全屏 / 贴边）：上面根本站不下猫和草坪，
        # 原版这时按“地面没了”处理 —— 猫掉到任务栏上沿，草坪也铺在那儿。
        if info.y < self.art.garden_h + 2:
            return self.floor_target()
        return Target(info, self.garden)

    def poll_target(self, now: float, force: bool = False) -> None:
        """候选目标变了先记下、原地不动；稳定 SETTLE_SECONDS 才真正搬过去。"""
        self.sync_workarea()
        cand = self.probe_target()
        sig = cand.signature
        if sig != self._pending_sig:
            # 换了候选（切窗口、拖窗口、开关窗口）：重新计时，草坪保持原位
            self._pending_sig = sig
            self._pending = cand
            self._pending_since = now
            if cand.wid:
                # 候选窗也盯上：它被拖动/改大小时能立刻感知，不必等下一轮兜底轮询
                self.monitor.watch_window(cand.wid)
            if wg_debug.ENABLED:
                wg_debug.log(f"candidate {cand.kind} {cand.wid:#x} "
                             f"{cand.x},{cand.y} {cand.width}")
            if force:
                self.commit_target(cand, animate=False)
            return
        if self.target is not None and sig == self.target.signature:
            return
        if self.pet.climb.busy:
            # 猫正在爬这扇窗，别把窗台从它脚下抽走；爬完再重新计时
            self._pending_since = now
            return
        if force or now - self._pending_since >= SETTLE_SECONDS:
            self.commit_target(cand, animate=not force)

    def commit_target(self, cand: Target, animate: bool = True) -> None:
        old = self.target
        self.target = cand
        # 招牌植物按这扇窗的 wm_class 定（微信→薄荷、文件管理器→多肉、浏览器→雏菊…）
        self.garden.layout(cand.width, species_for_class(cand.wm_class))
        if cand.wid:
            self.monitor.watch_window(cand.wid)

        switched = old is None or old.wid != cand.wid or old.kind != cand.kind
        if switched:
            self.pet.climb.cancel()
            self.pet.set_action("idle")
            # 窗口被最大化 / 贴到屏幕顶：脚下那块“地”没了，别整只瞬移到任务栏，
            # 按重力从旧窗沿掉下去（原版 UpdateEdge 的 EnterState(A_FALL)）
            drop = (old is not None and old.kind == "window" and cand.kind == "floor"
                    and cand.y - old.y > 120)
            if drop and animate and not self.pet.dragging and not self.pet.thrown:
                self.pet.falling = True
                self.pet.fall_v = 0.0
                self.pet.set_action("fall")
                self.pet.x = min(max(self.pet.x, cand.x + 20), cand.x + cand.width - 20)
            else:
                self.pet.x = cand.x + cand.width / 2
                self.pet.y = max(4, cand.y - self.art.cat_h + 6)
            # 窗台换了：旧花头上那只蝴蝶自己飞走
            self.despawn_butterfly()
        else:
            # 同一扇窗只是挪了位置 / 改了宽度：把猫夹回窗沿上，别留在窗外
            self.pet.x = min(
                max(self.pet.x, cand.x + 20), cand.x + cand.width - 20
            )
        self._garden_last_geom = None
        if wg_debug.ENABLED:
            wg_debug.log(
                f"target {cand.kind} {cand.wid:#x} "
                f"{cand.x},{cand.y} {cand.width}x{cand.height}"
            )

    # --- 渲染 ---
    def update_cat(self) -> None:
        # 先算 key 再合成：合成一次要 paste 一整帧，每 tick 都做会白烧 CPU
        frame_key = (
            self.pet.action, int(self.pet.frame), self.pet.climb.paw_align,
            self.pet.climb.mirror, self.pet.climb.busy,
            self.pet.climb.phase, int(self.pet.climb.frame),
            self.pet.mirrored(),
            # 扑蝴蝶时整只猫是滑过去的：位移变了就得重画，不然看着像贴纸原地不动
            round(self.pet.grab_dx), round(self.pet.grab_dy),
            # 甩飞翻滚：每转 3° 才重画一帧，按 20fps 也就 2~3 帧一刷
            round(self.pet.spin / 3.0),
        )
        if frame_key != self._cat_last_frame:
            _rgb, rgba = self.pet.composite()
            self.cat_win.paint(rgba)
            self.cat_win.set_input_from_alpha(rgba)
            self._cat_last_frame = frame_key

        # 窗口比猫高两圈 pad：pet.y 仍是“猫顶边”，窗口顶边要往上让出 pad
        pos = (
            round(self.pet.x - self.art.cat_w / 2),
            round(self.pet.y) - self.art.cat_pad,
        )
        if pos != self._cat_last_pos:
            self.cat_win.move(*pos)
            self._cat_last_pos = pos

    def update_garden(self) -> None:
        if self.target is None:
            return
        width = max(64, self.target.width)
        # 草地底边与猫的脚底对齐：草坪条压在窗台上沿；桌面地面同理贴屏幕底边
        gx = self.target.x
        gy = max(0, self.target.y + 6 - self.art.garden_h)
        geom = (width, gx, gy)
        if geom != self._garden_last_geom:
            self.garden_win.move(gx, gy)
            self._garden_last_geom = geom
            self._garden_signature = None

        signature = (
            width,
            tuple((p.species, p.stage, p.wilted, round(p.x), round(p.pop, 1))
                  for p in self.garden.plants),
        )
        if signature == self._garden_signature:
            return
        self._garden_signature = signature
        _rgb, rgba = self.garden.image(width)
        self.garden_win.paint(rgba)
        # 输入区域只给花朵本身：点花能弹菜单，草皮和其余地方照样穿透
        mask = self.garden.hit_mask(width)
        self.garden_win.set_input_from_alpha(mask)

    # --- 主循环 ---
    def tick(self) -> None:
        now = time.monotonic()
        dt = min(0.1, now - self.last)
        self.last = now
        self.tick_count += 1

        self.drain_events()
        self.poll_target(now)

        # override-redirect 窗口不受 WM 管理，定期抬一下保持置顶
        if now - self.last_raise > 2.0:
            self.last_raise = now
            # 顺序：草坪 < 蝴蝶 < 猫（猫跳起来抓的时候，爪子正好盖住蝴蝶）
            self.garden_win.raise_()
            if self.bfly is not None:
                self.bfly_win.raise_()
            self.cat_win.raise_()

        pointer = (self.root.winfo_pointerx(), self.root.winfo_pointery())

        if self.pet.thrown and not self.paused:
            if self.pet.tick_throw(dt, self.ground, self.screen_w):
                self.after_landing(now)
        elif self.pet.falling and not self.paused:
            ground = self.ground
            rest = ground - self.art.cat_h      # 落地后猫顶边的位置：脚正好踩在地面线上
            self.pet.fall_v += 1400 * dt
            self.pet.y += self.pet.fall_v * dt
            if self.pet.y >= rest:
                self.pet.falling = False
                self.pet.y = rest
                self.pet.set_action("land")
                self.after_landing(now)

        self.garden.tick(dt)
        self.update_butterfly(dt, now)
        bug = self.butterfly_bug(pointer)
        if self.target:
            if self.pet.climb.busy:
                if not self.paused:
                    self.pet.climb.tick(dt, self.pet, self.target, now, self.screen_w)
            else:
                self.pet.tick(dt, self.target, pointer, self.paused, bug=bug, now=now,
                              bug_real=self.bfly is not None and not self.bfly.caught)
                if self.pet.caught_bug:
                    self.pet.caught_bug = False
                    self.catch_butterfly()

        self.update_cat()
        if self.tick_count % 4 == 0:
            self.update_garden()
        self.root.after(50, self.tick)

    def after_landing(self, now: float) -> None:
        """落地之后：有窗台就走回家爬上去，没窗台就趴回草地。"""
        if self.target is not None and self.target.kind == "floor":
            self.pet.climb.cancel()
        else:
            self.pet.climb.begin_return(now)

    # --- 蝴蝶 ---
    def update_butterfly(self, dt: float, now: float) -> None:
        """花开引蝶：一朵盛开的花停一阵，蝴蝶就从花头上飞过来。"""
        if self.target is None or self.paused:
            self.despawn_butterfly()
            return
        blooming = [p for p in self.garden.plants if p.stage >= 2]
        if not blooming:
            self.despawn_butterfly()
            self.bfly_next_at = 0.0
            return
        if self.bfly is None:
            if self.bfly_next_at == 0.0:
                self.bfly_next_at = now + 4.0 + random.random() * 6.0
            if now >= self.bfly_next_at:
                plant = random.choice(blooming)
                hx = self.target.x + plant.x
                base = self.target.y + 6 - 6
                hy = base - self.art.plant_h - 10
                self.bfly = Butterfly(
                    random.randrange(max(1, len(self.art.butterflies))),
                    hx, hy, now, random.random() * 6.0,
                )
                self.bfly_next_at = now + 600.0      # 占位：等这只走了再排下一只
            return

        b = self.bfly
        cat_cx = self.pet.x
        cat_top = self.pet.y
        b.tick(dt, now, cat_cx, cat_top)
        if not b.alive:
            self.bfly = None
            self.bfly_win.hide()
            self.bfly_next_at = now + 13.0 + random.random() * 19.0
            return
        if now - self._bfly_last_paint < 0.07:
            return
        self._bfly_last_paint = now
        img = b.image(self.art)
        self.bfly_win.paint(img)
        self.bfly_win.set_input_from_alpha(img, 200)   # 蝴蝶不接收点击，整块穿透
        self.bfly_win.move(round(b.px - img.width / 2), round(b.py - img.height / 2))
        self.bfly_win.show()

    def despawn_butterfly(self) -> None:
        if self.bfly is not None:
            self.bfly = None
            self.bfly_win.hide()

    def butterfly_bug(self, pointer: tuple[int, int]) -> tuple[float, float] | None:
        """猫眼里的“飞虫”：优先真蝴蝶，其次把鼠标当虫子（停着不动的不算）。"""
        if self.bfly is not None and not self.bfly.caught and self.bfly.flee <= 0.0:
            return (self.bfly.px, self.bfly.py)
        px, py = pointer
        # 光标停着不动超过 2.6 秒：失去兴趣，别一直杵着盯
        if abs(px - self._ptr_last[0]) > 6 or abs(py - self._ptr_last[1]) > 6:
            self._ptr_last = (px, py)
            self._ptr_still = time.monotonic()
        if time.monotonic() - self._ptr_still > 2.6:
            return None
        # 光标压在身上那是“抚摸”，不是飞虫
        if self.pet.hit_test(px - (self.pet.x - self.art.cat_w / 2), py - self.pet.y):
            return None
        return (float(px), float(py))

    def catch_butterfly(self) -> None:
        b = self.bfly
        if b is None or b.caught:
            return
        cx, cy = self.pet.catch_xy
        if (b.px - cx) ** 2 + (b.py - cy) ** 2 <= 46 ** 2:
            b.caught = True
            b.grab = 1.0
            self.bfly_next_at = time.monotonic() + 14.0 + random.random() * 18.0

    def run(self) -> None:
        self.root.update()
        # 等第一轮探测出结果，免得启动瞬间先闪一下屏幕底部的草坪
        self.watcher.ready.wait(1.5)
        self.sync_workarea()
        self.poll_target(time.monotonic(), force=True)
        self.update_garden()
        self.update_cat()
        self.root.after(50, self.tick)
        self.root.mainloop()


if __name__ == "__main__":
    App().run()
