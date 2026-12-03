"""完整贴墙攀爬链：落地 -> 走向窗边 -> leap(3) -> wall(12) -> ledge(6) -> land。

对应原版 main.cpp 的 A_LEAP / A_WALL / A_LEDGE / A_LAND 状态机：
  - wall 的 12 帧循环倒手，脚的位移连续，随帧相位起伏（不“窜一大截再歇”）；
  - 抓框那只爪尖贴住窗口竖边线，右侧用镜像帧；
  - ledge 按 6 段 drop 插值，挂住 -> 撑肘 -> 勾腿 -> 趴上沿 -> 蹲好。
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from typing import Optional

# 6 帧翻沿时“身体压着窗沿的那条线”距图底的比例（原版 kDrop）
K_DROP = (0.72, 0.55, 0.40, 0.21, 0.08, 0.01)

WALL_FRAMES = 12
WALL_MS = 80          # 每帧毫秒，与原版 A_WALL def 一致
LEAP_MS = 190
LEDGE_MS = 160
LAND_MS = 110

LEDGE_DUR = 0.92      # 翻上沿总时长（原版）
WAIT_BEFORE_HOME = 2.2  # 落地后多久开始自己回家（原版 2.5s）


@dataclass
class ClimbPlan:
    side_x: float          # 贴哪条竖线（爪尖所在的绝对 x）
    on_left: bool          # True = 贴窗口左边框
    foot_y0: float         # 起爬时脚的高度
    foot_y1: float         # 爪尖够到窗角时的脚高度
    grab_y: float          # 抓住窗口下角的高度
    leap_dur: float        # 0 = 本来就在框线边，不用起跳
    wall_dur: float
    land_x: float          # 翻上沿后站的 x
    ledge_y: float         # 窗口上沿 y


class ClimbController:
    """接管猫从落地到回到窗台的完整流程。"""

    def __init__(self, art) -> None:
        self.art = art
        self.phase = "idle"   # idle / wait / walk / leap / wall / ledge / land
        self.t = 0.0
        self.plan: Optional[ClimbPlan] = None
        self.mirror = False
        self.frame = 0.0      # 浮点帧相位，保证位移和倒手同步
        self.go_home_at = 0.0
        self.walk_x = 0.0
        self.ledge_x0 = 0.0
        self.paw_align: Optional[str] = None   # "left" / "right" / None

    # ---- 对外状态 ----
    @property
    def busy(self) -> bool:
        return self.phase != "idle"

    @property
    def active(self) -> bool:
        return self.phase in ("leap", "wall", "ledge", "land")

    def cancel(self) -> None:
        self.phase = "idle"
        self.plan = None
        self.paw_align = None
        self.frame = 0.0

    def begin_return(self, now: float) -> None:
        """落地后调用：等一会儿再自己走向窗口爬回去。"""
        if self.phase == "idle" or self.phase == "wait":
            self.phase = "wait"
            self.go_home_at = now + WAIT_BEFORE_HOME

    def _paw_offset(self, frame, align: str) -> float:
        """帧居中显示时，爪尖相对画布中心的 x 偏移。

        leap / ledge 素材是整幅居中画的，爪侧留白和贴边画的 wall 不同；
        换动作时按这个值补偿，爪子才不会横向蹦一下。
        """
        ox = (self.art.cat_w - frame.width) // 2
        paw_x = 0 if align == "left" else frame.width - 1
        return ox + paw_x - self.art.cat_w / 2

    def image(self):
        """当前帧：wall 用 12 帧，leap/ledge 用镜像版，land 不镜像。"""
        if self.phase == "wall":
            frames = self.art.frames_mirror["wall"] if self.mirror else self.art.frames["wall"]
        elif self.phase in ("leap", "ledge"):
            frames = self.art.frames_mirror[self.phase] if self.mirror else self.art.frames[self.phase]
        elif self.phase == "land":
            frames = self.art.frames["land"]
        elif self.phase == "walk":
            frames = self.art.frames["crawl"]
        else:
            frames = self.art.frames["idle"]
        return frames[min(len(frames) - 1, int(self.frame) % len(frames))]

    # ---- 主循环 ----
    def tick(self, dt: float, pet, target, now: float, screen_w: int) -> None:
        if self.phase == "idle":
            return
        if self.phase == "wait":
            if now >= self.go_home_at and target is not None:
                self._plan_walk(pet, target, screen_w)
            return
        if self.phase == "walk":
            self._tick_walk(dt, pet, target)
            return
        if target is None:
            self.cancel()
            return
        if self.phase == "leap":
            self._tick_leap(dt, pet)
        elif self.phase == "wall":
            self._tick_wall(dt, pet)
        elif self.phase == "ledge":
            self._tick_ledge(dt, pet)
        elif self.phase == "land":
            self._tick_land(dt, pet, target)

    # ---- 阶段实现 ----
    def _plan_walk(self, pet, target, screen_w: int) -> None:
        """选离猫最近、且放得下猫的一条竖边。"""
        if getattr(target, "kind", "window") == "floor":
            # 站在桌面地面上：没有竖边可爬，溜达到中间趴下就好
            self.on_left = True
            self.walk_x = target.x + target.width / 2
            self.phase = "walk"
            self.frame = 0.0
            pet.action = "crawl"
            return
        cat_half = self.art.cat_w / 2
        inset = 26
        left_ok = target.x + inset - cat_half > 4
        right_ok = target.x + target.width - inset + cat_half < screen_w - 4
        d_left = abs(pet.x - (target.x + inset))
        d_right = abs(pet.x - (target.x + target.width - inset))
        if left_ok and (not right_ok or d_left <= d_right):
            self.on_left = True
        elif right_ok:
            self.on_left = False
        else:
            self.on_left = d_left <= d_right
        self.walk_x = target.x + inset if self.on_left else target.x + target.width - inset
        self.phase = "walk"
        self.frame = 0.0
        pet.action = "crawl"

    def _tick_walk(self, dt: float, pet, target) -> None:
        dx = self.walk_x - pet.x
        if abs(dx) <= 9.0:
            if getattr(target, "kind", "window") == "floor":
                pet.x = self.walk_x
                pet.action = "idle"
                self.cancel()
                return
            self._start_climb(pet, target)
            return
        pet.x += (1.0 if dx > 0 else -1.0) * 72.0 * dt
        # 贴地走到窗边，不瞬移到窗口顶；起跳/攀爬阶段才抬升
        pet.action = "crawl"
        self.frame = (self.frame + dt * 1000 / 150.0) % 3

    def _start_climb(self, pet, target) -> None:
        # pet.y 是猫窗口顶部；这里统一用“脚底 y”做攀爬几何
        foot_y0 = pet.y + self.art.cat_h
        grab_y = min(float(target.y + target.height), foot_y0)
        foot_y1 = float(target.y) + self.art.wall_top_paw_drop
        leap_dur = 0.58 if foot_y0 - grab_y > 18 else 0.0
        wall_dur = 0.55 + abs(foot_y1 - grab_y) / 150.0
        land_x = target.x + 26 if self.on_left else target.x + target.width - 26
        self.plan = ClimbPlan(
            side_x=self.walk_x,
            on_left=self.on_left,
            foot_y0=foot_y0,
            foot_y1=foot_y1,
            grab_y=grab_y,
            leap_dur=leap_dur,
            wall_dur=max(0.35, wall_dur),
            land_x=float(land_x),
            ledge_y=float(target.y),
        )
        self.mirror = not self.on_left
        self._leap_x0 = pet.x
        self.t = 0.0
        self.frame = 0.0
        self.paw_align = None
        self.phase = "leap" if leap_dur > 0 else "wall"
        pet.action = self.phase

    def _tick_leap(self, dt: float, pet) -> None:
        plan = self.plan
        assert plan is not None
        self.t += dt
        if self.t >= plan.leap_dur:
            self.phase = "wall"
            self.t = 0.0
            self.frame = 0.0
            pet.action = "wall"
            return
        # 前 0.12s 蹲住，然后 easeOutCubic 蹬上去抓住窗口下角
        u = 0.0 if self.t < 0.12 else (self.t - 0.12) / max(0.05, plan.leap_dur - 0.12)
        u = min(1.0, max(0.0, u))
        e = 1.0 - (1.0 - u) ** 3
        foot = plan.foot_y0 + (plan.grab_y - plan.foot_y0) * e
        pet.y = foot - self.art.cat_h
        # 起跳帧整幅居中画，按爪侧留白补回来，蹬到最高那一下正好抓在框线上。
        # 前 0.12s 保持出发时的 x，之后平滑贴向框线，别横向瞬移。
        align = "left" if self.mirror else "right"
        frame = self.image()
        side_x = plan.side_x - self._paw_offset(frame, align)
        k = min(1.0, max(0.0, (self.t - 0.12) / max(0.05, plan.leap_dur - 0.12)))
        pet.x = self._leap_x0 + (side_x - self._leap_x0) * k
        self.frame = min(2.99, self.t / plan.leap_dur * 3.0)
        pet.action = "leap"

    def _tick_wall(self, dt: float, pet) -> None:
        plan = self.plan
        assert plan is not None
        self.t += dt
        p = min(1.0, self.t / plan.wall_dur)
        foot = plan.grab_y + (plan.foot_y1 - plan.grab_y) * p

        fph = self.frame / WALL_FRAMES
        bob = 3.4 * math.sin(2 * math.pi * fph * 2.0)
        sway = 0.5 * math.sin(2 * math.pi * fph * 2.0 - 1.2)
        pet.y = foot + bob - self.art.cat_h
        pet.x = plan.side_x + sway
        # 爪尖（爬墙帧贴右边缘，镜像后贴左边缘）对准窗口竖线
        self.paw_align = "left" if self.mirror else "right"
        pet.action = "wall"
        self.frame = (self.frame + dt * 1000 / WALL_MS) % WALL_FRAMES

        if p >= 1.0:
            # 手已经够到窗角：换成翻上沿。把“挂住”那帧的爪侧与爬墙帧接上，
            # 避免切换瞬间整只猫横向蹦一下。
            align = "left" if self.mirror else "right"
            ledge_frame = (
                self.art.frames_mirror["ledge"][0] if self.mirror
                else self.art.frames["ledge"][0]
            )
            self.ledge_x0 = plan.side_x - self._paw_offset(ledge_frame, align)
            self.paw_align = None
            self.phase = "ledge"
            self.t = 0.0
            self.frame = 0.0
            pet.action = "ledge"

    def _tick_ledge(self, dt: float, pet) -> None:
        plan = self.plan
        assert plan is not None
        self.t += dt
        t = min(1.0, self.t / LEDGE_DUR)
        fi = t * (len(K_DROP) - 1)
        i0 = min(len(K_DROP) - 2, int(fi))
        du = fi - i0
        drop = K_DROP[i0] + (K_DROP[i0 + 1] - K_DROP[i0]) * du
        pet.y = plan.ledge_y + self.art.cat_h * drop - self.art.cat_h
        xt = min(1.0, max(0.0, (t - 0.30) / 0.70))
        xt = xt * xt * (3.0 - 2.0 * xt)   # 前 1/3 挂在角上，后 2/3 滚进窗内
        pet.x = self.ledge_x0 + (plan.land_x - self.ledge_x0) * xt
        self.frame = min(5.99, t * 6.0)
        pet.action = "ledge"
        if t >= 1.0:
            self.phase = "land"
            self.t = 0.0
            self.frame = 0.0
            pet.action = "land"

    def _tick_land(self, dt: float, pet, target) -> None:
        self.t += dt
        self.frame = min(2.99, self.t / LAND_MS * 3.0)
        pet.action = "land"
        if self.t >= 0.30:
            land_x = self.plan.land_x if self.plan else pet.x
            self.cancel()
            pet.action = "idle"
            pet.x = land_x
            pet.y = max(4.0, target.y - self.art.cat_h + 6)
