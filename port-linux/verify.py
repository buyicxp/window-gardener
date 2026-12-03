#!/usr/bin/env python3
"""不进入主循环的快速自检：ARGB 窗口、透明/穿透、花园布局、攀爬链、目标窗口选择。"""

from __future__ import annotations

import ctypes
from types import SimpleNamespace

import main
from pet_core import GARDEN_H, Pet
from x11_argb import SHAPE_INPUT
from x11_layer import WindowInfo, XRectangle, _usable, stacking_order

app = main.App()
app.root.update()
app.watcher.ready.wait(1.5)
app.poll_target(0.0, force=True)
app.update_cat()
app.update_garden()
app.root.update()

dpy = __import__("x11_argb").shared().dpy

xext = ctypes.CDLL("libXext.so.6")
xext.XShapeQueryExtents.argtypes = [
    ctypes.c_void_p, ctypes.c_ulong,
    ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int),
    ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_uint),
    ctypes.POINTER(ctypes.c_uint), ctypes.POINTER(ctypes.c_int),
    ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int),
    ctypes.POINTER(ctypes.c_uint), ctypes.POINTER(ctypes.c_uint),
]
xext.XShapeGetRectangles.restype = ctypes.POINTER(XRectangle)
xext.XShapeGetRectangles.argtypes = [
    ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int,
    ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int),
]


def extents(wid: int) -> list[int]:
    vals = ([ctypes.c_int() for _ in range(3)] + [ctypes.c_uint() for _ in range(2)]
            + [ctypes.c_int() for _ in range(3)] + [ctypes.c_uint() for _ in range(2)])
    xext.XShapeQueryExtents(dpy, wid, *[ctypes.byref(v) for v in vals])
    return [v.value for v in vals[:5]]


def input_area(wid: int) -> tuple[int, int]:
    """返回 (输入区域总面积, 矩形个数)。"""
    count = ctypes.c_int()
    ordering = ctypes.c_int()
    rects = xext.XShapeGetRectangles(
        dpy, wid, SHAPE_INPUT, ctypes.byref(count), ctypes.byref(ordering)
    )
    area = sum(rects[i].width * rects[i].height for i in range(count.value))
    return area, count.value


cat_area = app.cat_win.width * app.cat_win.height
lawn_area = app.garden_win.width * app.garden_win.height
cat_input, cat_rects = input_area(app.cat_win.wid)
lawn_input, lawn_rects = input_area(app.garden_win.wid)

assert extents(app.cat_win.wid)[0] == 0, "猫窗口不应再有 bounding 裁剪（应走 ARGB alpha）"
assert 0 < cat_input < cat_area * 0.75, (
    f"猫窗口输入区域异常：{cat_input}/{cat_area}，透明处应穿透"
)
# v1.1：花要能右键（拔花/换品种），输入区域只给花朵本身，草皮照样穿透
assert 0 < lawn_input < lawn_area * 0.62, (
    f"草坪输入区域异常：{lawn_input}/{lawn_area}，应只有花朵可点、草皮穿透"
)
assert app.garden_win.height == app.art.garden_h, "草坪画布高度不对，植物会被截断"

# —— 甩飞翻滚：画布上下对称留白，整只猫转到任何角度都不该被窗口裁掉 ——
assert app.cat_win.height == app.art.cat_win_h, "猫窗口没给翻滚留出竖直余量"
assert app.art.cat_pad * 2 + app.art.cat_h == app.art.cat_win_h, "留白与画布高度对不上"
assert app.art.cat_pad >= 12, f"翻滚余量太小：{app.art.cat_pad}px，转起来会被裁"
_clip = []
for _deg in range(0, 360, 15):
    app.pet.spin = float(_deg)
    _bb = app.pet.composite()[1].getchannel("A").getbbox()
    if _bb[0] <= 0 or _bb[1] <= 0 or _bb[2] >= app.art.cat_w or _bb[3] >= app.art.cat_win_h:
        _clip.append(_deg)
app.pet.spin = 0.0
assert not _clip, f"这些角度翻滚时被裁掉了：{_clip}"

print("目标窗口 :", app.target.kind, app.target.title,
      f"{app.target.width}x{app.target.height}@{app.target.x},{app.target.y}")
print(f"猫窗口   : {app.cat_win.width}x{app.cat_win.height}"
      f"@{app.pet.x - app.art.cat_w // 2},{app.pet.y - app.art.cat_pad}"
      f"  输入区域 {cat_input}/{cat_area} ({cat_input / cat_area:.0%}, {cat_rects} 段)"
      f"  翻滚留白 {app.art.cat_pad}px")
print(f"草坪窗口 : {app.garden_win.width}x{app.garden_win.height}"
      f"@{app.target.x},{max(0, app.target.y + 6 - GARDEN_H)}  输入区域 {lawn_input}")
print("配置文件 :", main.CONFIG_FILE)

# —— 花园布局：植物必须完整落在画布内 ——
_rgb, lawn = app.garden.image(min(1280, app.target.width))
alpha = lawn.getchannel("A")
assert alpha.getbbox() is not None, "草坪画布全透明"
assert alpha.getbbox()[1] >= 0, "植物顶部被裁掉"
print("花园     :", lawn.size, "内容 bbox", alpha.getbbox())

# —— 攀爬链自检：不进入主循环，直接驱动控制器 ——
sim = SimpleNamespace(x=300, y=200, width=900, height=600, plants=[])
pet = Pet(app.art)
pet.x, pet.y = 310, 1030          # 模拟落在屏幕底部
pet.climb.begin_return(0.0)
phases: dict[str, list[float]] = {}
wall_frames: set[int] = set()
wall_feet: list[float] = []
for i in range(1000):
    now = i * 0.02
    pet.climb.tick(0.02, pet, sim, now, 1920)
    phases.setdefault(pet.climb.phase, []).append(pet.y + app.art.cat_h)
    if pet.climb.phase == "wall":
        wall_frames.add(int(pet.climb.frame))
        wall_feet.append(pet.y + app.art.cat_h)

for phase in ("wait", "walk", "leap", "wall", "ledge", "land", "idle"):
    assert phase in phases, f"攀爬链缺少阶段 {phase}"
assert wall_frames == set(range(12)), f"12 帧未播全: {sorted(wall_frames)}"
assert all(wall_feet[i + 1] <= wall_feet[i] + 6 for i in range(len(wall_feet) - 1)), \
    "攀爬过程中脚底没有连续上升"
assert pet.action == "idle" and not pet.climb.busy, "攀爬结束后未回到 idle"
assert abs(pet.y - (sim.y - app.art.cat_h + 6)) < 8, "翻上沿后落点偏离窗台"

print("攀爬链   :", " -> ".join(k for k in phases if k != "idle") + " -> idle")
print("12 帧覆盖:", sorted(wall_frames))
print("脚底高度 :", round(wall_feet[0]), "->", round(wall_feet[-1]))

# —— 地面模式：一个窗口都没有时，草坪浮在任务栏上沿、占满可用宽度 ——
app.watcher.latest = None
app.poll_target(1000.0, force=True)
app.update_garden()
app.update_cat()
app.root.update()
ground = app.ground
wa_x, wa_y, wa_w, wa_h = app.workarea
assert app.target.kind == "floor", "没有窗口时目标应为桌面地面"
assert ground <= app.screen_h, f"地面线跑出屏幕了: ground={ground} screen_h={app.screen_h}"
assert app.target.y + 6 == ground, "草地底边没落在任务栏上沿"
geom = app._garden_last_geom
assert geom is not None and geom[0] == wa_w, f"草坪宽度不是可用区宽度: {geom} != {wa_w}"
assert geom[1] == wa_x, f"草坪没与可用区左对齐: x={geom[1]} != {wa_x}"
assert geom[2] + GARDEN_H == ground, f"草坪窗口没落到任务栏上沿: y={geom[2]}"
assert abs(app.pet.y + app.art.cat_h - ground) <= 1, "猫的脚没落在草地上"
print("地面模式 :", f"草坪 {geom[0]}x{GARDEN_H}@{geom[1]},{geom[2]}",
      f"猫脚 {round(app.pet.y + app.art.cat_h)}")
print("任务栏   :", f"屏幕 {app.screen_w}x{app.screen_h} "
      f"可用区 {wa_w}x{wa_h}@{wa_x},{wa_y} -> 被占 {app.screen_h - ground}px")

# —— 目标切换：必须稳定 3 秒以上才换位 ——
wids = stacking_order()
if wids:
    wid = wids[-1]
    a = WindowInfo(wid, 100, 100, 600, 400, "A")
    b = WindowInfo(wid, 300, 200, 900, 500, "B")
    app.watcher.latest = a
    app.poll_target(100.0, force=True)
    assert app.target.kind == "window" and app.target.x == 100, "首个目标未立即生效"
    app.watcher.latest = b
    app.poll_target(100.2)
    app.poll_target(102.9)
    assert app.target.x == 100, f"未满 3 秒就换位了: x={app.target.x}"
    app.poll_target(103.3)
    assert app.target.x == 300, "稳定 3 秒后没有换位"

    # 窗口全关：同样要等 3 秒才回到任务栏上沿
    app.watcher.latest = None
    app.poll_target(200.0)
    assert app.target.kind == "window", "关窗后立刻跳回桌面地面了"
    app.poll_target(203.2)
    assert app.target.kind == "floor", "关窗 3 秒后没有回到桌面地面"
    print("切换门槛 : 100.2s 切窗 -> 103.3s 生效；200.0s 关窗 -> 203.2s 回地面")
else:
    print("切换门槛 : 跳过（当前没有可用的普通窗口）")

# —— 植株列表必须是“活的”：猫靠 target.plants 找渴的植株，缓存成副本就会永远为空 ——
assert app.target.plants is app.garden.plants, "Target.plants 不是 garden 的实时列表"
assert len(app.target.plants) > 0, "地面模式下 target.plants 是空的，猫不会去浇水"
print("植株引用 :", f"target.plants is garden.plants，共 {len(app.target.plants)} 株")

# —— 花坛密度：株数随宽度线性增长，别退回到“宽屏只有 2 株” ——
from pet_core import ArtStore, Garden

_g = Garden(ArtStore())
counts = []
for _w in (400, 800, 1280, 1920):
    _g.width = 0
    _g.layout(_w)
    counts.append((_w, len(_g.plants)))
assert counts[-1][1] >= 10, f"1920 宽的草坪只有 {counts[-1][1]} 株，太少"
assert [c for _, c in counts] == sorted(c for _, c in counts), f"株数没随宽度增长: {counts}"
print("花坛密度 :", "  ".join(f"{w}px={c}株" for w, c in counts))
assert all(p.stage in (0, 1) for p in _g.plants), "初始就有完全开花的植株"
assert min(p.water for p in _g.plants) >= 0.6, "初始水分太低，一上来就整片打蔫"
print("初始状态 :", "阶段", [p.stage for p in _g.plants][:8],
      " 最低水分 %.2f" % min(p.water for p in _g.plants))

# —— 窗口过滤：最小化的、桌面挂件都不该被当成“打开着的窗口” ——
_base = dict(wid=1, x=10, y=10, width=800, height=600, title="t", wm_class="app")
assert _usable(WindowInfo(**_base), set(), 120, 60), "正常窗口被误判成不可用"
for state, why in (("_NET_WM_STATE_HIDDEN", "最小化窗口"),
                   ("_NET_WM_STATE_SKIP_TASKBAR", "桌面挂件")):
    assert not _usable(WindowInfo(wm_state=state, **_base), set(), 120, 60), \
        f"{why}没被跳过（KWin 最小化后 Map State 仍是 IsViewable）"
print("窗口过滤 :", "正常窗口可用；HIDDEN / SKIP_TASKBAR 跳过")

# —— 从空中摔下来：要停在地面线上，不能压住任务栏 ——
app.watcher.latest = None
app.poll_target(300.0, force=True)
ground = app.ground
app.pet.falling = True
app.pet.fall_v = 0.0
app.pet.y = ground - app.art.cat_h - 240
app.last = __import__("time").monotonic()
app.root.after(0, app.tick)          # verify 不跑 run()，手动把主循环点起来
app.root.after(900, app.root.quit)
app.root.mainloop()
assert not app.pet.falling, "落地检测没生效"
feet = app.pet.y + app.art.cat_h
assert abs(feet - ground) <= 1, f"猫脚没落在地面线上: {feet} != {ground}"
print("掉落     :", f"猫脚落在 {round(feet)}（地面线 {ground}）")

# —— v1.1：8 种植物 × 3 阶段 ——
from pet_core import ACTIONS, ART, GROW_SECONDS, SPECIES, STAGES, Butterfly, species_for_class

# 动作表里每个目录都必须真的有帧：写错目录不会报错，只会在播这个动作时整只猫变透明
_missing = [n for n, (rel, _ms) in ACTIONS.items() if not (ART / rel).is_dir()]
assert not _missing, f"动作目录不存在（猫会在这个动作里消失）：{_missing}"

assert len(app.art.plants) == SPECIES * STAGES == 24, f"植物立绘应为 24 张，实际 {len(app.art.plants)}"
for sp in range(SPECIES):
    for st in range(STAGES):
        im = app.art.plant_image(sp, st)
        assert im.height == app.art.plant_h and im.width > 0, f"物种 {sp} 阶段 {st} 立绘异常"
assert species_for_class("wechat.exe") == 0 and species_for_class("explorer") == 2
assert species_for_class("google-chrome") == 1
print("植物素材 :", f"{SPECIES} 种 × {STAGES} 阶段 = {len(app.art.plants)} 张，"
      f"单株 {app.art.plant_h}px，草坪画布 {app.art.garden_h}px")

# —— v1.1：只有浇过水才长，长一级 GROW_SECONDS ——
_g2 = Garden(ArtStore())
_g2.width = 0
_g2.layout(1280)
for _p in _g2.plants:
    _p.stage = 0
    _p.water = 1.0
    _p.grow = 0.0
for _ in range(int(GROW_SECONDS * 2 / 0.5) + 4):
    _g2.tick(0.5)
assert all(p.stage >= 1 for p in _g2.plants), "水够时没有随时间长一级"
_dry = Garden(ArtStore())
_dry.width = 0
_dry.layout(1280)
for _p in _dry.plants:
    _p.stage = 0
    _p.water = 0.1     # 渴线以下：不浇就不许长
    _p.grow = 0.0
for _ in range(400):
    _dry.tick(0.5)
assert all(p.stage == 0 for p in _dry.plants), "没浇水却自己长起来了"
print("生长规则 :", f"水>{0.30:.2f} 时 {GROW_SECONDS:.0f}s 长一级；渴线以下完全停住")

# —— v1.1：三套浇水动作轮换，同一种不连着出 ——
seq = [pet._pick_water() for _ in range(30)]
assert len(set(seq)) == 3, f"三套浇水动作没都用上: {set(seq)}"
assert all(seq[i] != seq[i + 1] for i in range(len(seq) - 1)), f"同一套浇水连着出了: {seq}"
print("浇水动作 :", " / ".join(sorted(set(seq))), "（同一种不连着出）")

# —— v1.1：花圃计划（拔一朵只少一朵、种一朵插进去、能存能读） ——
_g3 = Garden(ArtStore())
_g3.width = 0
_g3.layout(1280)
_n0 = len(_g3.plants)
_keep = [(round(p.u, 3), p.species) for p in _g3.plants]
assert _g3.remove_at(3), "拔花失败"
_n1 = len(_g3.plants)
assert _n1 == _n0 - 1, "拔一朵之后株数不对"
assert [(round(p.u, 3), p.species) for p in _g3.plants] == \
    _keep[:3] + _keep[4:], "拔一朵把旁边几朵也挪了（整排重排）"
assert _g3.plan_mode and len(_g3.plan) == _n0 - 1, "拔花没有转成计划模式"
assert _g3.plant_at(0.5, 7), "种花失败"
assert any(p.species == 7 for p in _g3.plants), "种下去的品种不对"
text = _g3.plan_text()
_g4 = Garden(ArtStore())
_g4.load_plan(text)
_g4.width = 0
_g4.layout(1280)
assert _g4.plan_mode and len(_g4.plan) == len(_g3.plan), "花圃计划读回来条目对不上"
assert _g4.plan_text().split()[0] == text.split()[0], "花圃计划位置/品种没有原样存回"
# 窗口缩窄：放不下的先藏起来，宽回来再出现（不改花单）
_g4.width = 0
_g4.layout(420)
narrow = len(_g4.plants)
assert narrow <= len(_g3.plan), "窄窗口摆出了比花单更多的花"
_g4.width = 0
_g4.layout(1280)
assert len(_g4.plants) == len(_g3.plan), "窗口变宽后花没有回来"
print("花圃计划 :", f"{_n0} 株 -> 拔 1 剩 {_n1} -> 种 1 共 {len(_g3.plants)}；"
      f"1280 宽摆满、420 宽只留 {narrow} 株，宽回来复原")

# —— 花朵命中：贴着植株轮廓，不再是整块方框 ——
_hg = Garden(ArtStore())
_hg.width = 0
_hg.layout(1280)
_base = app.art.garden_h - 6
_hp0, _hp1 = _hg.plants[0], _hg.plants[1]
assert _hg.plant_at_point(1280, round(_hp0.x), _base - 4) == 0, "点在花根上却没选中这一株"
assert _hg.plant_at_point(1280, round(_hp0.x) + 8, _base - 6) == -1, \
    "花旁边 8px 的空白仍算命中（还是方框）"
assert _hg.plant_at_point(1280, round((_hp0.x + _hp1.x) / 2), _base - 20) == -1, \
    "两株之间的空隙仍算命中（还是方框）"
_harea = sum(1 for v in _hg.hit_mask(1280).getchannel("A").getdata() if v > 0)
_hbox = sum((_hg.art.plant_image(p.species, p.stage).width + 12) *
            (_hg.art.plant_image(p.species, p.stage).height + 4) for p in _hg.plants)
assert _harea < _hbox * 0.7, f"命中区域没瘦下来：{_harea}/{_hbox}"
print("花朵命中 :", f"轮廓 {_harea}px vs 旧方框 {_hbox}px（{_harea / _hbox:.0%}）；"
      f"花旁 8px、两株之间都返回 -1")

# —— v1.1：花开引蝶 + 抓蝴蝶 ——
bf = Butterfly(0, 600.0, 300.0, 0.0, 1.7)
for _ in range(40):
    bf.tick(0.05, 0.0, 0.0, 0.0)
assert bf.alive and abs(bf.px - 600.0) < 60, "蝴蝶没在花头上打转"
for _ in range(int(Butterfly.LIFE / 0.05) + 40):
    bf.tick(0.05, 0.0, 0.0, 0.0)
assert not bf.alive, "蝴蝶待够时间没有飞走"
_bf_img = app.art.butterfly_image(0, 0.6, 1.0)
assert _bf_img.width < app.art.butterflies[0].width, "扇翅膀没有横向压缩"

_hunter = Pet(app.art)
_hunter.x, _hunter.y = 500.0, 200.0
_hunter._start_catch((620.0, 150.0), 0.55, -0.30, None, 0.0)
assert _hunter.bfly_kind in ("swat", "pounce", "reach", "jump"), "没进入抓蝴蝶动作"
assert _hunter.grab_to_x > _hunter.grab_base_x, "虫子在右边却没有朝右扑"
_landed = False
for i in range(200):
    _hunter.tick(0.02, None, (5, 5), False, bug=(620.0, 150.0), now=0.02 * i)
    if _hunter.bfly_kind is None:
        _landed = True
        break
assert _landed, "抓蝴蝶动作没有收尾"
assert abs(_hunter.x - _hunter.grab_base_x) > 8, "扑了个寂寞：位置没往虫子那边挪"
print("抓蝴蝶   :", "扑到", round(_hunter.x), "（起始 500），动作收尾后重新盯梢")

# —— v1.1：甩出去要飞一段、弹一下、落在地面线上 ——
_thrown = Pet(app.art)
_thrown.x, _thrown.y = 900.0, 300.0
_thrown.start_throw(900.0, -500.0)
_bounced = False
_peak_spin = 0.0
for _ in range(600):
    if _thrown.tick_throw(0.02, 1000, 1920):
        break
    _peak_spin = max(_peak_spin, abs(_thrown.spin))
    if _thrown.bounces:
        _bounced = True
assert not _thrown.thrown and _thrown.action == "land", "甩出去的猫没有落地"
assert _bounced, "甩出去没有弹一下"
assert abs(_thrown.y + app.art.cat_h - 1000) < 2, "落地后脚没踩在地面线上"
assert _thrown.spin_v > 0 or _peak_spin > 40, "往右甩却没有翻滚"
assert _peak_spin > 40, f"翻滚幅度太小：{_peak_spin:.0f}°"
assert _thrown.spin == 0.0 and _thrown.spin_v == 0.0, "落地后没摆正，会歪着身子走路"
_soft = Pet(app.art)
_soft.start_throw(60.0, -80.0)
assert _soft.spin_v == 0.0, "轻轻放下也在转圈"
_pv = Pet(app.art)
_pv.start_throw(900.0, -500.0)
assert _pv.spin_v > 0, "往右甩应该顺时针转"
_pv.start_throw(-900.0, -500.0)
assert _pv.spin_v < 0, "往左甩应该逆时针转"
print("甩飞     :", f"落点 x={round(_thrown.x)}，弹 {_thrown.bounces} 次后站稳；"
      f"翻滚到 {round(_peak_spin)}°（≈{round(_peak_spin / 360, 1)} 圈）")

print("自检通过")
app.quit()
