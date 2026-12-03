"""从 C++ main.cpp 移植的状态机与素材加载（去掉 Win32/GDI 依赖）。

v1.1 同步：8 种植物（24 张立绘）、抓蝴蝶、三套浇水动作、甩飞/摆动帧。
"""

from __future__ import annotations

import io
import math
import random
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Tuple

from PIL import Image, ImageDraw, ImageFilter

from climb import ClimbController

# Pillow 9.1 起把重采样/翻转常量收进了枚举，老版本（如发行版自带的 5.4）只有模块级常量。
# 两种都要能跑：桌面快捷方式走的是系统 python3。
_RESAMPLING = getattr(Image, "Resampling", Image)
_TRANSPOSE = getattr(Image, "Transpose", Image)
LANCZOS = _RESAMPLING.LANCZOS
BICUBIC = _RESAMPLING.BICUBIC
FLIP_LEFT_RIGHT = _TRANSPOSE.FLIP_LEFT_RIGHT

ART = Path(__file__).resolve().parents[1] / "art"

CAT_H = 64          # 屏幕像素：与原版默认“大”档接近
PLANT_H = 28
GRASS_H = 26
GARDEN_H = PLANT_H + 12   # 默认画布高；花朵调大后由 ArtStore.garden_h 给出实际值

# 8 种花（与原版 kFlowerName 一致），每种 3 个阶段：嫩芽 / 半高 / 开花
FLOWER_NAMES = ("薄荷", "雏菊", "多肉", "玫瑰", "满天星", "向日葵", "郁金香", "绣球")
SPECIES = len(FLOWER_NAMES)
STAGES = 3

# 与 main.cpp 的 kDefs 对应（v1.1 新增 swat/pounce/reach/jump/stalk/tailcan/pee/swing/flung）
ACTIONS: Dict[str, Tuple[str, float]] = {
    "idle":  ("sprites/idle", 0.20),
    "crawl": ("sprites/crawl", 0.15),
    "water": ("sprites/water", 0.25),
    "tend":  ("sprites/tend", 0.19),
    "rest":  ("moves/rest", 0.34),
    "sleep": ("moves/sleep", 0.42),
    "pet1":  ("moves/pet1", 0.17),
    "pet2":  ("moves/pet2", 0.17),
    "fall":  ("moves/fall", 0.095),
    "land":  ("moves/land", 0.11),
    "wall":  ("moves/climb", 0.08),   # 12 帧贴框倒手
    "ledge": ("moves/ledge", 0.16),
    "leap":  ("moves/leap", 0.20),
    "swat":  ("moves/swat", 0.15),    # 抓蝴蝶：站着挥爪
    "pounce": ("moves/pounce", 0.165),  # 抓蝴蝶：前扑合抱
    "reach": ("moves/reach", 0.18),   # 抓蝴蝶：立起上抓
    "jump":  ("moves/jump", 0.135),   # 抓蝴蝶：蹬地跳到跟前
    "stalk": ("moves/stalk", 0.20),   # 盯梢：压低身子扭屁股
    "tailcan": ("moves/tailcan", 0.30),  # 浇水2：尾巴卷壶
    "pee":   ("moves/pee", 0.375),    # 浇水3：抬后腿
    "swing": ("moves/swing", 0.13),   # 被拎着甩
    "flung": ("moves/flung", 0.09),   # 甩出去
}

# 这些动作有镜像帧（原版 g_*Flip）：朝左边时整幅翻转
MIRRORED = ("leap", "wall", "ledge", "swat", "pounce", "reach", "jump",
            "stalk", "tend", "swing", "flung")

CATCH_ACTIONS = ("swat", "pounce", "reach", "jump")
WATER_ACTIONS = ("water", "tailcan", "pee")
# 各套浇水动作“出水点”在图里的位置（宽占比, 离上沿的高占比），都朝画面右侧出水
WATER_SPOUT = {"water": (0.89, 0.28), "tailcan": (0.91, 0.17), "pee": (0.87, 0.16)}
# 一次扑能挪多远（猫宽的倍数），与原版 capFactor 一致
CATCH_CAP = {"swat": 0.50, "pounce": 1.10, "reach": 0.60, "jump": 2.10}
# 爪尖大概伸出多远（猫宽倍数），量不出来时的保守值
CATCH_REACH = {"swat": 0.30, "pounce": 0.42, "reach": 0.16, "jump": 0.55}

# 花圃：左右留白 / 最小株距 / 打蔫与渴线
PAD = 24
MIN_GAP = 46.0
THIRST = 0.30
WILT = 0.18
DRY_SECONDS = 150.0     # 一株从浇满到喝干
GROW_SECONDS = 95.0     # 水够时，长一级要多久


def _load_frames(rel: str, height: int) -> List[Image.Image]:
    folder = ART / rel
    files = sorted(folder.glob("f*.png")) if folder.is_dir() else []
    out: List[Image.Image] = []
    for file in files:
        im = Image.open(file).convert("RGBA")
        bbox = im.getbbox()
        if bbox:
            im = im.crop(bbox)
        scale = height / im.height
        im = im.resize(
            (max(1, round(im.width * scale)), height), LANCZOS
        )
        out.append(im)
    return out or [Image.new("RGBA", (height, height), (0, 0, 0, 0))]


class ArtStore:
    def __init__(self, plant_scale: float = 1.0) -> None:
        self.plant_h = max(16, int(round(PLANT_H * plant_scale)))
        self.garden_h = self.plant_h + 12
        self.frames: Dict[str, List[Image.Image]] = {
            name: _load_frames(rel, CAT_H) for name, (rel, _) in ACTIONS.items()
        }
        # 朝左时爪子要朝右，使用镜像帧（原版 g_wallFlip / g_swatFlip / g_swingFlip …）
        self.frames_mirror: Dict[str, List[Image.Image]] = {
            name: [im.transpose(FLIP_LEFT_RIGHT) for im in frames]
            for name, frames in self.frames.items()
            if name in MIRRORED
        }
        self.wall_top_paw_drop = self._top_paw_drop(self.frames["wall"])
        self.plants: List[Image.Image] = []
        for i in range(1, SPECIES * STAGES + 1):
            im = Image.open(ART / "plants" / f"p{i}.png").convert("RGBA")
            bbox = im.getbbox()
            if bbox:
                im = im.crop(bbox)
            scale = self.plant_h / im.height
            self.plants.append(
                im.resize(
                    (max(1, round(im.width * scale)), self.plant_h),
                    LANCZOS,
                )
            )
        # 蝴蝶：4 种花纹（帝王橘 / 奶黄 / 天蓝 / 珊瑚粉），翼展约 26px
        self.butterflies: List[Image.Image] = []
        for i in range(1, 5):
            path = ART / "bfly" / f"f{i:02d}.png"
            if not path.exists():
                break
            im = Image.open(path).convert("RGBA")
            bbox = im.getbbox()
            if bbox:
                im = im.crop(bbox)
            scale = 26.0 / im.width
            self.butterflies.append(
                im.resize(
                    (max(1, round(im.width * scale)), max(1, round(im.height * scale))),
                    LANCZOS,
                )
            )
        self.cat_w = max(im.width for frames in self.frames.values() for im in frames)
        self.cat_h = CAT_H
        # 甩飞时整只猫会翻滚，画布得留出旋转后的外接框，否则四角被窗口裁掉。
        # 只有 flung 帧会转，45° 时的外接框按 (w+h)/√2 估；pad 上下对称 ——
        # 这样画布中心正好是猫的重心，旋转不会让猫“绕着脚踝转”。
        _spin_frames = self.frames.get("flung") or [
            im for frames in self.frames.values() for im in frames
        ]
        _diag = max((im.width + im.height) / 1.4142 for im in _spin_frames)
        self.cat_pad = max(6, int(math.ceil((_diag - CAT_H) / 2.0)) + 2)
        self.cat_win_h = CAT_H + self.cat_pad * 2

    @staticmethod
    def _top_paw_drop(frames: List[Image.Image]) -> int:
        """抓框那只爪子在帧里的最高位置，距图底多少像素（取各帧中位数）。

        复刻原版 g_wallTopPawDrop：只认右侧 1/8 范围内成片的深色像素，
        排除草帽帽檐那种细描边。爬到这只爪子够到窗角就停止爬升。
        """
        drops: List[int] = []
        for im in frames:
            w, h = im.size
            px = im.load()
            x0 = max(0, w - max(6, w // 8))
            top = h
            for x in range(x0, w):
                run = 0
                for y in range(h):
                    r, g, b, a = px[x, y]
                    dark = a > 8 and r <= 96 and g <= 96 and b <= 96
                    run = run + 1 if dark else 0
                    if run >= 8:
                        top = min(top, y - 7)
                        break
            drops.append(h - top)
        drops.sort()
        value = drops[len(drops) // 2] if drops else CAT_H
        return max(8, min(CAT_H - 4, value))

    def plant_image(self, species: int, stage: int) -> Image.Image:
        # 每个物种 3 个阶段：嫩芽 / 半高 / 开花
        species = max(0, min(SPECIES - 1, int(species)))
        stage = max(0, min(STAGES - 1, int(stage)))
        return self.plants[species * STAGES + stage]

    def butterfly_image(self, kind: int, squash: float, alpha: float) -> Image.Image:
        """扇翅膀：横向压缩模拟俯视角度，alpha 控制淡入淡出。"""
        base = self.butterflies[kind % len(self.butterflies)] if self.butterflies \
            else Image.new("RGBA", (26, 24), (255, 180, 60, 255))
        w = max(1, int(round(base.width * max(0.18, min(1.0, squash)))))
        im = base.resize((w, base.height), LANCZOS)
        if alpha < 0.995:
            a = im.getchannel("A").point(lambda v: int(v * alpha))
            im.putalpha(a)
        return im


def png_bytes(image: Image.Image) -> bytes:
    buf = io.BytesIO()
    image.save(buf, format="PNG")
    return buf.getvalue()


def species_for_class(wm_class: str) -> int:
    """按窗口的 wm_class 挑这一排的“招牌植物”。

    原版用进程名（微信→薄荷、资源管理器→多肉、浏览器→雏菊，其余按名字散列）；
    Linux 侧能稳定拿到的是 WM_CLASS，映射关系照抄，剩下的用同样的 djb2 散列。
    """
    name = (wm_class or "").lower()
    if "wechat" in name or "weixin" in name:
        return 0
    if "explorer" in name or "dde-file" in name or "nautilus" in name or "desktop" in name:
        return 2
    if any(k in name for k in ("chrome", "chromium", "edge", "firefox", "brave", "opera", "browser")):
        return 1
    h = 5381
    for ch in name:
        h = (h * 33 + ord(ch)) & 0xFFFFFFFF
    return h % SPECIES


@dataclass
class Plant:
    u: float              # 0..1：在草坪排布带里的位置比例（窗口变宽变窄都不会跑）
    species: int
    stage: int = 0
    water: float = 0.25
    wilted: bool = False
    grow: float = 0.0     # 这一级的生长进度 0..1
    pop: float = 0.0      # 刚长出来的“弹一下”
    x: float = 0.0        # 缓存：相对窗口左边缘的像素位置
    sway: float = 0.0     # 摆动相位，纯装饰


class Garden:
    """一条挂在窗口上沿的花圃。"""

    def __init__(self, art: ArtStore) -> None:
        self.art = art
        self.plants: List[Plant] = []
        self.width = 0
        self.density = 1.0
        self.species = 0          # 这扇窗的招牌植物
        # 自己种的花圃：[{u, sp, st}]；空 = 按宽度自动铺
        self.plan: List[dict] = []
        self.plan_mode = False
        self._hit_cache: Dict[Tuple[int, int], Image.Image] = {}

    # ---- 布局 ----
    def band(self, width: int) -> float:
        return max(60.0, width - PAD * 2)

    def max_count(self, width: int) -> int:
        return max(2, int(self.band(width) / MIN_GAP) + 1)

    def layout(self, width: int, species: Optional[int] = None, force: bool = False) -> None:
        if species is not None:
            self.species = species
        if width == self.width and self.plants and not force:
            return
        prev = list(self.plants)
        self.width = width
        band = self.band(width)
        u_max = 1.0

        use: List[dict] = []
        if self.plan_mode and self.plan:
            last_u = -1.0
            for item in sorted(self.plan, key=lambda d: d["u"]):
                u = max(0.03, min(u_max, float(item["u"])))
                # 窗口缩窄后挤不下的先不种（宽回来再出现）；留 3px 余量给千分比误差
                if last_u >= 0 and (u - last_u) * band < MIN_GAP - 3.0:
                    continue
                use.append({"u": u, "sp": int(item["sp"]), "st": int(item.get("st", 0))})
                last_u = u

        if use:
            count = len(use)
        else:
            # 按宽度线性排布，每 160px 一株（再乘密度系数）：
            # 400 宽 3 株、800 宽 5 株、1280 宽 8 株、1920 宽 12 株。
            count = max(1, int(width / 160.0 * self.density + 0.5))

        rng = random.Random(width)
        # 物种先按 0..7 铺开再打乱：纯随机在 8 株这种小样本里常出现“某种一株不剩”
        pool = [i % SPECIES for i in range(count)]
        rng.shuffle(pool)
        # 招牌植物打底：头一株一定是这扇窗的招牌，其余六成同种
        pool[0] = self.species
        for i in range(1, count):
            if rng.random() < 0.62:
                pool[i] = self.species

        plants: List[Plant] = []
        for i in range(count):
            if use:
                u = use[i]["u"]
                sp = max(0, min(SPECIES - 1, use[i]["sp"]))
                st = max(0, min(STAGES - 1, use[i]["st"]))
            else:
                u = (i + 0.5) / count
                sp = pool[i]
                # 初始嫩芽或半高（带花苞），不会一上来就是盛开状态
                st = rng.randrange(2)
            plants.append(Plant(
                u=u, species=sp, stage=st,
                # 开局水分给足（0.6~1.0）：否则猫还没走到第二株，整片就已经黄了
                water=0.6 + rng.random() * 0.4,
                sway=rng.random() * math.tau,
            ))

        # 按位置把老株的水分/长势认领回来：插一朵、拔一朵、窗口改宽都不该“整排重来”
        if prev:
            tol = 12.0 / band
            for p in plants:
                best, bd = None, tol
                for old in prev:
                    d = abs(old.u - p.u)
                    if d < bd:
                        bd, best = d, old
                if best is not None:
                    p.water, p.grow, p.stage, p.wilted = (
                        best.water, best.grow, best.stage, best.wilted)

        self.plants = plants
        self._place()

    def _place(self) -> None:
        band = self.band(self.width)
        for p in self.plants:
            p.x = PAD + p.u * band

    # ---- 花圃计划（用户自己种/拔） ----
    def adopt_plan(self) -> None:
        if self.plan_mode or not self.plants:
            return
        self.plan = [
            {"u": round(p.u, 3), "sp": p.species, "st": p.stage} for p in self.plants
        ]
        self.plan.sort(key=lambda d: d["u"])
        self.plan_mode = True

    def plant_at(self, u: float, species: int) -> bool:
        """在 u 处种一朵；太挤就先往空的一边让一格，还不行就不种。"""
        if not self.plants:
            return False
        self.adopt_plan()
        band = self.band(self.width)
        if len(self.plants) >= self.max_count(self.width):
            return False
        step = (MIN_GAP + 6.0) / band
        u = max(0.03, min(1.0, u))

        def fits(c: float) -> bool:
            return all(abs(p.u - c) * band >= MIN_GAP for p in self.plants)

        if not fits(u):
            near = min((p.u for p in self.plants), key=lambda c: abs(c - u))
            cand = [near + step, near - step]
            u = min(cand, key=lambda c: abs(c - u))
            u = max(0.03, min(1.0, u))
            if not fits(u):
                return False
        species = max(0, min(SPECIES - 1, int(species)))
        self.plan.append({"u": round(u, 3), "sp": species, "st": 0})
        self.plan.sort(key=lambda d: d["u"])
        # 只插这一株，不整排重排：重排会让旁边藏着的花换一遍
        idx = 0
        while idx < len(self.plants) and self.plants[idx].u < u:
            idx += 1
        plant = Plant(u=u, species=species, stage=0, water=1.0, pop=1.0)
        self.plants.insert(idx, plant)
        self._place()
        return True

    def remove_at(self, index: int) -> bool:
        """拔掉第 index 朵：只少这一朵，其余原位不动（原版 §48 的报障修复）。"""
        if not (0 <= index < len(self.plants)):
            return False
        self.adopt_plan()
        target = self.plants[index]
        near, dist = -1, 0.05
        for i, item in enumerate(self.plan):
            d = abs(item["u"] - target.u)
            if d < dist:
                near, dist = i, d
        if near < 0:
            return False
        del self.plan[near]
        if not self.plan:
            self.plan_mode = False      # 拔光了回到自动铺
        del self.plants[index]
        return True

    def plan_text(self) -> str:
        """写成配置里的 "120:0:2 300:3:1"（u 存千分比）。"""
        return " ".join(
            f"{int(round(d['u'] * 1000))}:{d['sp']}:{d['st']}" for d in self.plan
        )

    def load_plan(self, text: str) -> None:
        plan: List[dict] = []
        for chunk in (text or "").split():
            parts = chunk.split(":")
            if not parts or not parts[0].isdigit() and not parts[0].lstrip("-").isdigit():
                continue
            try:
                u = int(parts[0]) / 1000.0
                sp = int(parts[1]) if len(parts) > 1 else -1
                st = int(parts[2]) if len(parts) > 2 else 2
            except ValueError:
                continue
            if 0.02 <= u <= 1.1 and 0 <= sp < SPECIES:
                plan.append({"u": min(1.0, u), "sp": sp, "st": max(0, min(2, st))})
        self.plan = sorted(plan, key=lambda d: d["u"])
        self.plan_mode = bool(self.plan)

    # ---- 生长 ----
    def tick(self, dt: float) -> None:
        for plant in self.plants:
            plant.water = max(0.0, plant.water - dt / DRY_SECONDS)
            plant.wilted = plant.water < WILT
            # 只有“浇过水”的才往上长：水位掉到渴线以下就停住等猫来浇
            if plant.water > THIRST and plant.stage < STAGES - 1:
                plant.grow += dt / GROW_SECONDS
                if plant.grow >= 1.0:
                    plant.grow = 0.0
                    plant.stage += 1
                    plant.pop = 1.0
                    if self.plan_mode:
                        idx = self._plan_index(plant.u)
                        if idx >= 0:
                            self.plan[idx]["st"] = plant.stage
            if plant.pop > 0.0:
                plant.pop = max(0.0, plant.pop - dt / 0.4)

    def _plan_index(self, u: float) -> int:
        best, bd = -1, 0.05
        for i, item in enumerate(self.plan):
            d = abs(item["u"] - u)
            if d < bd:
                best, bd = i, d
        return best

    def water(self, plant: Plant) -> None:
        plant.water = 1.0
        plant.wilted = False
        plant.pop = 1.0

    def reset(self) -> None:
        for plant in self.plants:
            plant.stage = 0
            plant.water = 0.55
            plant.grow = 0.0
            plant.pop = 0.0
        for item in self.plan:
            item["st"] = 0

    def thirsty(self) -> List[Plant]:
        """先照顾还没长成的苗，再照顾水最少的（原版 ThirstiestPlant 的顺序）。"""
        young = [p for p in self.plants if p.stage < 2 and p.water < 0.55]
        if young:
            return young
        return [p for p in self.plants if p.water < THIRST + 0.12]

    # ---- 绘制 ----
    def image(self, width: int) -> Tuple[Image.Image, Image.Image]:
        """返回 (RGB 供 Tk 显示, RGBA 供 XShape 裁剪)。"""
        height = self.art.garden_h
        canvas = Image.new("RGBA", (width, height), (0, 0, 0, 0))
        draw = ImageDraw.Draw(canvas)
        base = height - 6            # 草地顶线，草叶往上长
        draw.rectangle((0, base, width - 1, height - 1), fill=(86, 148, 66, 255))
        for x in range(3, width, 11):
            draw.line((x, base, x + 2, base - 5), fill=(104, 168, 78, 255))
        for plant in self.plants:
            art = self.art.plant_image(plant.species, plant.stage)
            if plant.pop > 0.0:
                # 刚长出来/刚喝饱：整株弹一下（只缩放这一株，别动别的）
                k = 1.0 + 0.16 * plant.pop
                art = art.resize(
                    (max(1, round(art.width * k)), max(1, round(art.height * k))),
                    LANCZOS,
                )
            if plant.wilted:
                # 只把 RGB 往枯黄上混，alpha 必须保留原样：
                # Image.blend 会把透明区域也混成 45% 不透明的色块，
                # 结果每株蔫掉的植物后面都顶着一块半透明矩形。
                alpha = art.getchannel("A")
                art = Image.blend(
                    art.convert("RGB"), Image.new("RGB", art.size, (150, 130, 60)), 0.45
                ).convert("RGBA")
                art.putalpha(alpha)
            canvas.paste(art, (round(plant.x - art.width / 2), base - art.height), art)
        rgb = Image.new("RGB", canvas.size, (0, 0, 0))
        rgb.paste(canvas, (0, 0), canvas)
        return rgb, canvas

    def hit_mask(self, width: int) -> Image.Image:
        """花朵的点击区域：贴着植株轮廓，再向外涨 2px。

        原来是一株一个方框，方框比花宽 6px —— 点到花旁边那块空白也会弹菜单，
        而且两株挨得近时方框重叠，“点左边那朵”会选中右边那朵。
        现在按 alpha 抠形，只对透明像素往外膨胀 2px：嫩芽那种几像素宽的茎也点得中，
        花与花之间的空隙真正穿透到下层窗口。
        """
        height = self.art.garden_h
        base = height - 6
        mask = Image.new("L", (width, height), 0)
        for plant in self.plants:
            art = self._hit_art(plant.species, plant.stage)
            mask.paste(art, (round(plant.x - art.width / 2), base - art.height))
        return Image.merge("RGBA", (mask, mask, mask, mask))

    def _hit_art(self, species: int, stage: int) -> Image.Image:
        """某品种某阶段的点击遮罩（"L"，255=可点）。24 张图各算一次，之后走缓存。"""
        key = (int(species), int(stage))
        mask = self._hit_cache.get(key)
        if mask is None:
            art = self.art.plant_image(species, stage)
            solid = art.getchannel("A").point(lambda v: 255 if v > 40 else 0)
            mask = solid.filter(ImageFilter.MaxFilter(5))   # 5x5 方核 = 向外涨 2px
            self._hit_cache[key] = mask
        return mask

    def plant_at_point(self, width: int, x: int, y: int) -> int:
        """点到了第几朵（点空白处返回 -1）；判定口径与 hit_mask 完全一致。"""
        base = self.art.garden_h - 6
        best, bd = -1, 1e9
        for i, plant in enumerate(self.plants):
            art = self._hit_art(plant.species, plant.stage)
            lx = x - round(plant.x - art.width / 2)
            ly = y - (base - art.height)
            if 0 <= lx < art.width and 0 <= ly < art.height and \
                    art.getpixel((lx, ly)) > 0:
                d = abs(x - plant.x)
                if d < bd:
                    best, bd = i, d
        return best


class Butterfly:
    """花开引蝶：一只停在花头上扇翅膀的蝴蝶（原版 RealBfly）。"""

    LIFE = 12.0
    FLEE = 1.15

    def __init__(self, kind: int, hx: float, hy: float, now: float, seed: float) -> None:
        self.kind = kind
        self.hx, self.hy = hx, hy
        self.px, self.py = hx, hy
        self.t = 0.0
        self.seed = seed
        self.flee = 0.0
        self.dodge = 0.0
        self.grab = 1.0
        self.caught = False
        self.alive = True
        self.last_dodge = 0.0
        self.born = now
        self.fade = 1.0
        self.shrink = 1.0

    def tick(self, dt: float, now: float, cat_cx: float, cat_top: float) -> None:
        if not self.alive:
            return
        self.t += dt
        up = side = 0.0
        self.fade = 1.0
        self.shrink = 1.0
        if self.caught:                       # 被抓进爪子：缩、淡出
            self.grab = max(0.0, self.grab - dt / 0.26)
            self.shrink = 0.45 + 0.55 * self.grab
            self.fade = self.grab
            if self.grab <= 0.002:
                self.alive = False
                return
        elif self.flee > 0.0:                 # 待够了：往上升、往旁边飘、淡出
            self.flee = min(1.0, self.flee + dt / self.FLEE)
            e = self.flee * self.flee
            up = 150 * e
            side = (1.0 if self.seed > 3.0 else -1.0) * 70 * e
            self.fade = 1.0 - e * 0.95
            if self.flee >= 1.0:
                self.alive = False
                return
        elif self.t >= self.LIFE:
            self.flee = 0.0001
        else:
            # 猫凑得很近：窜一下（有冷却，不然会被一直贴着抖）
            if now >= self.last_dodge + 2.4 and abs(self.px - cat_cx) < 54 \
                    and self.py > cat_top - 26:
                self.last_dodge = now
                self.dodge = max(self.dodge, 24)
        if not self.caught and self.flee <= 0.0 and self.t < 0.55:
            k = self.t / 0.55
            k = k * k * (3.0 - 2.0 * k)
            self.fade = min(self.fade, k)
            self.shrink *= 0.86 + 0.14 * k
        # 悬停轨迹：绕花画小圈 + 上下飘（别走直线，也别机械地来回摆）
        ox = 30 * math.sin(self.t * 0.85 + self.seed) + 11 * math.sin(self.t * 2.3 + self.seed * 2.7)
        oy = 9 * math.sin(self.t * 1.55 + self.seed) + 4 * math.sin(self.t * 3.4 + self.seed * 1.3)
        self.dodge *= max(0.0, 1.0 - dt * 1.6)
        self.px = self.hx + ox + side
        self.py = self.hy + oy - self.dodge - up

    def image(self, art: ArtStore) -> Image.Image:
        flap = 0.56 + 0.44 * abs(math.sin(self.t * 15.0 + self.seed * 3.0))
        if self.caught or self.flee > 0.0:
            flap = min(1.0, flap + 0.3)      # 受惊扇得更急
        return art.butterfly_image(self.kind, flap * self.shrink, max(0.0, self.fade))


class Pet:
    def __init__(self, art: ArtStore) -> None:
        self.art = art
        self.action = "idle"
        self.frame = 0
        self.elapsed = 0.0
        self.x = 0.0                 # 绝对屏幕坐标（猫中心）
        self.y = 0.0
        self.target_x: Optional[float] = None
        self.job: Optional[Plant] = None
        self.pet_variant = 0
        self.next_rest = time.monotonic() + 25
        self.dragging = False
        self.falling = False
        self.thrown = False          # 被甩出去：走自由飞行 + 弹跳
        self.fall_v = 0.0
        self.vx = 0.0
        self.vy = 0.0
        self.bounces = 0
        self.spin = 0.0              # 甩飞时的翻滚角度（度），正数顺时针
        self.spin_v = 0.0            # 角速度（度/秒）
        self.scale = 1.0
        self.climb = ClimbController(art)

        # 浇水：三套动作轮着来，同一种不连着出
        self.job_kind = "water"      # water / tend
        self.water_kind = "water"
        self.last_water_kind: Optional[str] = None
        self.job_mirror = False

        # 抓蝴蝶（光标或真蝴蝶）
        self.bug: Optional[Tuple[float, float]] = None
        self.attn = False
        self.bfly_kind: Optional[str] = None
        self.bfly_left = False
        self.bfly_target = (0.0, 0.0)
        self.next_catch = 0.0
        self.rest_until = 0.0
        self.tries = 0
        self.last_kind: Optional[str] = None
        self.grab_base_x = 0.0
        self.grab_to_x = 0.0
        self.grab_dx = 0.0
        self.grab_dy = 0.0
        self.lift_peak = 0.0
        self.caught_bug = False      # 这一帧抓到了：main 拿去结算真蝴蝶
        self.catch_until = 0.0
        self.catch_xy = (0.0, 0.0)
        self.pet_hold_until = 0.0

    def set_action(self, name: str) -> None:
        if name != self.action:
            self.action = name
            self.frame = 0
            self.elapsed = 0.0
            # 不飞了就把翻滚归零：被拎住 / 落地 / 换动作都该立刻摆正，
            # 否则猫会歪着身子走路。
            if name != "flung" and self.spin:
                self.spin = 0.0
                self.spin_v = 0.0

    def mirrored(self) -> bool:
        if self.climb.active:
            return self.climb.mirror
        if self.action in CATCH_ACTIONS or self.action == "stalk":
            return self.bfly_left
        if self.action == "tend":
            return self.job_mirror
        if self.action in ("swing", "flung"):
            return self.bfly_left
        return False

    def current_image(self) -> Image.Image:
        if self.climb.active:
            return self.climb.image()
        frames = self.art.frames[self.action]
        if self.mirrored():
            frames = self.art.frames_mirror.get(self.action, frames)
        return frames[int(self.frame) % len(frames)]

    # ---- 主循环 ----
    def tick(self, dt: float, target: Optional[object], pointer: Tuple[int, int],
             paused: bool, bug: Optional[Tuple[float, float]] = None,
             now: Optional[float] = None, bug_real: bool = False) -> None:
        now = time.monotonic() if now is None else now
        if paused or self.climb.busy:
            return
        self._advance(dt, target, now)

        if self.dragging or self.falling or self.thrown:
            return

        self.bug = bug
        px, py = pointer
        on_cat = self.hit_test(px - (self.x - self.art.cat_w / 2), py - self.y)
        if on_cat and now >= self.pet_hold_until and self.bfly_kind is None:
            if self.action not in ("pet1", "pet2"):
                self.pet_variant ^= 1
            self.set_action("pet1" if self.pet_variant else "pet2")
            return
        if self.action in ("pet1", "pet2"):
            self.set_action("idle")

        if self.bfly_kind is not None:
            self._tick_catch(target, now)
            return

        if target is None:
            self.set_action("idle")
            return

        # 最大化窗口的 y=0，猫不能跑到屏幕外：贴到窗口内侧顶边。
        top = max(target.y, self.art.cat_h - 6)
        self.y = top - self.art.cat_h + 6
        left, right = target.x + 16, target.x + target.width - 16

        # 飞虫在不在身边那一圈里（带滞回，别在边界上抖）；手上正干着活就先不管它
        in_zone, nx, ny = self._bug_zone(bug)
        if self.job is not None:
            in_zone = False
        if in_zone and not self.attn:
            self.next_catch = now + 0.7 + random.random() * 0.7   # 刚发现：先盯一会儿
            self.rest_until = 0.0
            self.tries = 0
        self.attn = in_zone

        if self.action == "crawl" and self.target_x is not None:
            direction = 1 if self.target_x > self.x else -1
            self.x += direction * 55 * dt
            self.x = max(left, min(right, self.x))
            if abs(self.x - self.target_x) < 5:
                self.target_x = None
                if self.job is not None:
                    self._start_job_action()
                else:
                    self.set_action("idle")

        if self.action in CATCH_ACTIONS:
            return

        if self.attn:
            if self.action not in ("idle", "crawl", "rest", "sleep", "stalk"):
                pass
            elif now >= self.next_catch and now >= self.rest_until:
                self._start_catch(bug, nx, ny, target, now)
                return
            else:
                # 还没轮到扑：压低身子盯住那只虫子（不许站着发呆）
                if self.action != "stalk":
                    self.set_action("stalk")
                if nx > 0.10:
                    self.bfly_left = False
                elif nx < -0.10:
                    self.bfly_left = True
            return
        if self.action == "stalk":
            self.set_action("idle")

        # 真蝴蝶落在圈外：先小跑过去，走近了再盯梢（原版 g_rbPursue）
        if bug_real and bug is not None and self.action in ("idle", "crawl"):
            dx = bug[0] - self.x
            if abs(dx) > 12:
                self.target_x = max(left, min(right, bug[0]))
                if self.action != "crawl":
                    self.set_action("crawl")
                return

        if self.action == "idle":
            if time.monotonic() >= self.next_rest:
                self.set_action("sleep" if random.random() < 0.35 else "rest")
                self.next_rest = time.monotonic() + random.uniform(20, 35)
            elif target.plants:
                thirsty = target.thirsty()
                if thirsty:
                    # 浇“离自己最近”的那株，而不是“最渴”的那株：
                    # 按最渴选会在几株之间来回横跳，1920 宽的地面上一趟就是二三十秒。
                    self.job = min(thirsty, key=lambda p: abs(target.x + p.x - self.x))
                    self.job_kind = "water"
                    self.job_mirror = False
                    self.water_kind = self._pick_water()
                    self.target_x = target.x + self.job.x - self._stand_dx()
                    self.set_action("crawl")
                elif random.randrange(100) < 18:
                    # 不渴的时候偶尔去摸摸够得着的花（原版 StartTendJob）
                    reachable = [p for p in target.plants if p.stage >= 1]
                    if reachable:
                        self.job = random.choice(reachable)
                        self.job_kind = "tend"
                        self.job_mirror = self.job.x < (self.x - target.x)
                        side = 1 if self.job_mirror else -1
                        self.target_x = target.x + self.job.x + side * 18
                        self.set_action("crawl")

    def _advance(self, dt: float, target: Optional[object], now: float) -> None:
        if self.dragging or self.thrown:
            return
        self.elapsed += dt
        duration = ACTIONS[self.action][1]
        while self.elapsed >= duration:
            self.elapsed -= duration
            self.frame += 1
            if self.frame >= len(self.art.frames[self.action]):
                self.frame = 0
                self._on_animation_end(target, now)

    def _on_animation_end(self, target: Optional[object], now: float) -> None:
        if self.action in WATER_ACTIONS and self.job is not None and target is not None:
            target.water(self.job)
            self.job = None
            self.set_action("idle")
        elif self.action == "tend" and self.job is not None:
            self.job.pop = 0.8      # 被摸到了：花跟着弹一下
            self.job = None
            self.set_action("idle")
        elif self.action in ("rest", "sleep", "fall", "ledge"):
            self.set_action("idle")
        elif self.action == "crawl" and self.target_x is None:
            self.set_action("idle")
        elif self.action in CATCH_ACTIONS:
            # 这一套扑完了：落到哪就留在哪，等下一扑自然离虫子更近
            self.x = self.grab_base_x + self.grab_dx
            self.grab_dx = 0.0
            self.grab_dy = 0.0
            self.bfly_kind = None
            self.tries += 1
            if self.tries >= 3 + random.randrange(3):      # 连扑 3~5 次都没抓到
                self.tries = 0
                self.rest_until = now + 2.2 + random.random() * 1.4
                self.next_catch = self.rest_until
            else:
                self.next_catch = now + 0.45 + random.random() * 0.75
            self.pet_hold_until = now + 1.2
            self.set_action("stalk" if self.attn else "idle")

    # ---- 抓蝴蝶 ----
    def _bug_zone(self, bug: Optional[Tuple[float, float]]) -> Tuple[bool, float, float]:
        if bug is None:
            return False, 0.0, 0.0
        bx, by = bug
        ccx = self.x
        ccy = self.y + self.art.cat_h * 0.55
        # 椭圆圈：猫是趴着的，横向够得着的地方比纵向多得多（原版 1.9 / 1.75）
        rx = self.art.cat_w * 1.90 + 34
        ry = self.art.cat_h * 1.75 + 34
        rx = max(rx, 200)
        ry = max(ry, 150)
        if self.attn:
            rx *= 1.12
            ry *= 1.12
        nx, ny = (bx - ccx) / rx, (by - ccy) / ry
        return (nx * nx + ny * ny) <= 1.0, nx, ny

    def _start_catch(self, bug: Optional[Tuple[float, float]], nx: float, ny: float,
                     target: Optional[object], now: float) -> None:
        if bug is None:
            return
        bx, by = bug
        # 很高 → 立起来够；在上方 → 多半跳起来抓；平着 → 挥爪 / 前扑
        if ny < -0.55:
            kind = "reach"
        elif ny < -0.12:
            kind = "jump" if random.randrange(100) < 58 else "pounce"
        else:
            kind = "swat" if random.randrange(100) < 52 else "pounce"
        if kind == self.last_kind:
            kind = random.choice([k for k in CATCH_ACTIONS if k != kind])
        if kind == "swat" and abs(nx) > 0.45:
            kind = "pounce"          # 虫子还远，挥手够不到
        if abs(nx) > 0.60 and kind != "jump":
            kind = "jump"            # 更远：直接蹬地跳过去

        side = 1.0 if bx >= self.x else -1.0
        self.bfly_left = side < 0
        self.bfly_kind = kind
        self.target_x = None
        self.bfly_target = (bx, by)
        self.last_kind = kind
        self.grab_base_x = self.x
        self.grab_dx = 0.0
        self.grab_dy = 0.0
        self.caught_bug = False

        w = self.art.cat_w
        reach = CATCH_REACH[kind] * w
        stop = reach + 2.0
        want = bx - side * stop
        cap = w * CATCH_CAP[kind]
        d = max(-cap, min(cap, want - self.x))
        if side * d < 0.0:
            d = 0.0                  # 已经在虫子跟前了：不往回退
        if abs(d) < 3.0:
            d = 0.0
        to = self.x + d
        if target is not None:       # 别为了追虫跳出窗台
            to = max(target.x + 20, min(target.x + target.width - 20, to))
        self.grab_to_x = to

        # 这一下跳多高：按“爪子刚好够到虫子的高度”算
        paw_rise = 0.85 * self.art.cat_h
        need = max(0.0, (self.y + self.art.cat_h) - by - paw_rise)
        arc = 0.22 * abs(d) + 8.0
        peak = max(need, arc)
        peak = min(peak, 1.40 * self.art.cat_h)
        self.lift_peak = peak
        self.pet_hold_until = now + 2.0
        self.catch_until = 0.0
        self.set_action(kind)

    def _tick_catch(self, target: Optional[object], now: float) -> None:
        kind = self.bfly_kind
        if kind is None:
            return
        frames = self.art.frames[kind]
        total = max(1e-6, len(frames) * ACTIONS[kind][1])
        u = min(1.0, (self.frame * ACTIONS[kind][1] + self.elapsed) / total)
        t = min(1.0, max(0.0, (u - 0.15) / 0.62))
        e = t * t * (3.0 - 2.0 * t)
        self.grab_dx = (self.grab_to_x - self.grab_base_x) * e
        h = self.art.cat_h
        if kind == "jump":
            # 前两帧蹲着蹬地、最后半帧落地；最高点在爪子伸开那帧
            a = (u - 0.20) / 0.66
            self.grab_dy = self.lift_peak * math.sin(math.pi * a) if 0.0 < a < 1.0 else 0.0
        elif kind == "pounce":
            a = (u - 0.18) / 0.55
            pk = max(0.30 * h, min(self.lift_peak, 0.62 * h))
            self.grab_dy = pk * math.sin(math.pi * a) if 0.0 < a < 1.0 else 0.0
        elif kind == "swat":
            a = (u - 0.18) / 0.50
            self.grab_dy = 0.12 * h * math.sin(math.pi * a) if 0.0 < a < 1.0 else 0.0
        else:
            a = (u - 0.16) / 0.62
            self.grab_dy = self.lift_peak * math.sin(math.pi * a) if 0.0 < a < 1.0 else 0.0

        self.x = self.grab_base_x + self.grab_dx
        if target is not None:
            top = max(target.y, self.art.cat_h - 6)
            self.y = top - self.art.cat_h + 6 - self.grab_dy

        # 抓到的判定：爪尖搭上虫子中心才算（跳/前扑的 50%~96% 帧）
        if not self.caught_bug and (kind == "jump" or kind == "pounce") and 0.50 <= u <= 0.96:
            side = -1.0 if self.bfly_left else 1.0
            paw_x = self.x + side * CATCH_REACH[kind] * self.art.cat_w * 0.9
            paw_y = self.y + self.art.cat_h * 0.35
            bx, by = self.bfly_target
            if (paw_x - bx) ** 2 + (paw_y - by) ** 2 <= 34 ** 2:
                self.caught_bug = True
                self.catch_until = now + 0.47
                self.catch_xy = (paw_x - side * 16, paw_y - 14)

    def _pick_water(self) -> str:
        kind = random.choice(WATER_ACTIONS)
        if kind == self.last_water_kind:
            kind = random.choice([k for k in WATER_ACTIONS if k != kind])
        self.last_water_kind = kind
        return kind

    def _stand_dx(self) -> float:
        """站到花的左边，让出水口正对花心（三套动作出水点不同）。"""
        frames = self.art.frames[self.water_kind]
        fx = WATER_SPOUT[self.water_kind][0]
        return (fx - 0.5) * frames[0].width

    def _start_job_action(self) -> None:
        if self.job is None:
            self.set_action("idle")
            return
        if self.job_kind == "tend":
            self.set_action("tend")
        else:
            self.set_action(self.water_kind)

    # ---- 拖动 / 甩飞 ----
    def swing_image(self, velocity_x: float) -> Image.Image:
        """被拎着甩：按横向速度在 8 帧摆姿里选一帧，并朝甩的方向镜像。"""
        frames = self.art.frames["swing"]
        k = min(1.0, abs(velocity_x) / 1400.0)
        idx = int(round(k * (len(frames) - 1)))
        self.bfly_left = velocity_x < 0
        if self.bfly_left:
            frames = self.art.frames_mirror.get("swing", frames)
        return frames[max(0, min(len(frames) - 1, idx))]

    def start_throw(self, vx: float, vy: float) -> None:
        self.thrown = True
        self.falling = False
        self.bounces = 0
        self.vx = vx
        self.vy = vy
        self.bfly_left = vx < 0
        # 翻滚：往哪边甩就往哪边转，越快转得越猛。轻推不转，免得变成风车。
        k = max(-1.0, min(1.0, vx / 1000.0))
        self.spin = 0.0
        self.spin_v = 0.0 if abs(k) < 0.12 else k * 430.0
        self.set_action("flung")

    def tick_throw(self, dt: float, ground: int, screen_w: int) -> bool:
        """自由飞行 + 弹跳；落地站稳后返回 True（交给回家流程）。"""
        # 飞的时候四肢乱蹬，帧要跟着走
        self.elapsed += dt
        while self.elapsed >= ACTIONS["flung"][1]:
            self.elapsed -= ACTIONS["flung"][1]
            self.frame = (self.frame + 1) % len(self.art.frames["flung"])
        # 翻滚：角速度慢慢衰减，像真的在空中失去转速
        self.spin += self.spin_v * dt
        self.spin_v *= max(0.0, 1.0 - 1.4 * dt)
        self.vy += 1600 * dt
        self.x += self.vx * dt
        self.y += self.vy * dt
        rest = ground - self.art.cat_h
        half = self.art.cat_w / 2
        if self.x < half + 2:
            self.x = half + 2
            self.vx = abs(self.vx) * 0.45
        elif self.x > screen_w - half - 2:
            self.x = screen_w - half - 2
            self.vx = -abs(self.vx) * 0.45
        if self.y >= rest:
            self.y = rest
            if abs(self.vy) > 260 and self.bounces < 1:
                self.vy = -abs(self.vy) * 0.32     # 弹一下再躺平
                self.vx *= 0.55
                self.spin_v *= 0.55
                self.bounces += 1
            else:
                self.thrown = False
                self.falling = False
                self.vx = self.vy = 0.0
                self.spin = 0.0
                self.spin_v = 0.0
                self.set_action("land")
                return True
        return False

    def hit_test(self, lx: float, ly: float) -> bool:
        if lx < 0 or ly < 0:
            return False
        im = self.current_image()
        if lx >= im.width or ly >= im.height:
            return False
        return im.getpixel((int(lx), int(ly)))[3] > 24

    def composite(self) -> Tuple[Image.Image, Image.Image]:
        """返回 (RGB 供 Tk 显示, RGBA 供 XShape 裁剪)，猫居中、脚下留白。

        画布比猫本身高 cat_pad*2（上下对称），甩飞翻滚时四角才不会被窗口裁掉；
        竖直居中让画布中心 = 猫的重心，旋转起来是“整只翻”，不是绕着脚转。
        """
        frame = self.current_image()
        canvas = Image.new(
            "RGBA", (self.art.cat_w, self.art.cat_win_h), (0, 0, 0, 0)
        )
        align = self.climb.paw_align
        if align and frame.width <= self.art.cat_w:
            # 贴框爬：爪尖对准画布中心，而 pet.x 正是窗口竖线的 x
            paw_x = 0 if align == "left" else frame.width - 1
            ox = round(self.art.cat_w / 2 - paw_x)
            ox = max(0, min(ox, self.art.cat_w - frame.width))
        else:
            ox = (self.art.cat_w - frame.width) // 2
        canvas.paste(
            frame,
            (ox, self.art.cat_pad + (self.art.cat_h - frame.height)),
            frame,
        )
        if abs(self.spin) >= 0.6:
            # spin 正数 = 顺时针（往右甩时头朝前翻）；PIL 的 rotate 正角是逆时针，取反
            canvas = canvas.rotate(
                -self.spin,
                resample=BICUBIC,
                center=(self.art.cat_w / 2.0, self.art.cat_win_h / 2.0),
            )
        rgb = Image.new("RGB", canvas.size, (0, 0, 0))
        rgb.paste(canvas, (0, 0), canvas)
        return rgb, canvas
