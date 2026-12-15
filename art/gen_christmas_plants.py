# -*- coding: utf-8 -*-
"""生成圣诞系列植物素材：
   p25/p26/p27  圣诞树 嫩芽 / 小株 / 成株（重画：去黑边、加灯串与彩球）
   p28..p36     一品红 / 冬青果 / 檞寄生 各三阶段

画法与现有素材一致：纯平涂、厚深褐描边。
所有图形按 4 倍超采样绘制，缩小时走"预乘 alpha"，边缘不会发黑
（上一版圣诞树背后那一圈黑，就是透明像素 RGB=0 参与插值闹的）。
"""
import math
import os

import numpy as np
from PIL import Image, ImageDraw

S = 4                       # 超采样倍数
OUT = (74, 45, 30)          # 描边（和现有植物同一支深褐）
ART = os.path.dirname(os.path.abspath(__file__))


# --------------------------------------------------------------------------
# 画布
# --------------------------------------------------------------------------
class Pen:
    def __init__(self, w, h):
        self.w, self.h = w, h
        self.img = Image.new("RGBA", (w * S, h * S), (0, 0, 0, 0))
        self.d = ImageDraw.Draw(self.img)

    def _p(self, pts):
        return [(x * S, y * S) for x, y in pts]

    def poly(self, pts, fill, out=OUT, ow=2.2):
        q = self._p(pts)
        if out is not None and ow > 0:
            self.d.line(q + [q[0]], fill=out + (255,), width=max(1, int(ow * 2 * S)), joint="curve")
        self.d.polygon(q, fill=fill + (255,))

    def ell(self, cx, cy, rx, ry, fill, out=OUT, ow=2.2):
        b = [(cx - rx) * S, (cy - ry) * S, (cx + rx) * S, (cy + ry) * S]
        if out is not None and ow > 0:
            e = ow * S
            self.d.ellipse([b[0] - e, b[1] - e, b[2] + e, b[3] + e], fill=out + (255,))
        self.d.ellipse(b, fill=fill + (255,))

    def line(self, pts, color, w, alpha=255, joint=True):
        q = self._p(pts)
        self.d.line(q, fill=color + (alpha,), width=max(1, int(w * S)), joint="curve" if joint else None)

    def dot(self, cx, cy, r, color, alpha=255):
        self.d.ellipse([(cx - r) * S, (cy - r) * S, (cx + r) * S, (cy + r) * S], fill=color + (alpha,))

    # 光晕：暖色径向渐变（绝不会画成黑边）
    def glow(self, cx, cy, r, color, a0=70):
        x0, x1 = int(max(0, cx - r)), int(min(self.w, cx + r + 1))
        y0, y1 = int(max(0, cy - r)), int(min(self.h, cy + r + 1))
        if x1 <= x0 or y1 <= y0:
            return
        for y in range(y0, y1):
            for x in range(x0, x1):
                d = math.hypot(x + 0.5 - cx, y + 0.5 - cy) / r
                if d >= 1.0:
                    continue
                a = int(a0 * (1.0 - d) ** 2.2)
                if a <= 2:
                    continue
                layer = Image.new("RGBA", (S, S), color + (a,))
                self.img.alpha_composite(layer, (x * S, y * S))

    def save(self, path, w, h):
        img = resize_premul(self.img, w, h)
        img = trim(img)
        img.save(path)
        return img.size


def resize_premul(img, w, h):
    a = np.asarray(img).astype(np.float32) / 255.0
    prem = np.concatenate([a[..., :3] * a[..., 3:4], a[..., 3:4]], axis=2)
    small = Image.fromarray((prem * 255.0 + 0.5).astype(np.uint8), "RGBA").resize((w, h), Image.LANCZOS)
    b = np.asarray(small).astype(np.float32) / 255.0
    al = b[..., 3:4]
    rgb = np.where(al > 1e-4, b[..., :3] / np.maximum(al, 1e-4), 0.0)
    out = np.concatenate([np.clip(rgb, 0, 1), al], axis=2)
    out = (out * 255.0 + 0.5).astype(np.uint8)
    out[out[..., 3] < 3] = 0
    return Image.fromarray(out, "RGBA")


def trim(img, pad=0):
    bb = img.split()[3].getbbox()
    if not bb:
        return img
    x0, y0, x1, y1 = bb
    x0 = max(0, x0 - pad); y0 = max(0, y0 - pad)
    x1 = min(img.width, x1 + pad); y1 = min(img.height, y1 + pad)
    return img.crop((x0, y0, x1, y1))


# --------------------------------------------------------------------------
# 圣诞树
# --------------------------------------------------------------------------
G1 = (33, 90, 63)      # 暗松针
G2 = (44, 118, 80)     # 中间调
G3 = (62, 148, 100)    # 受光
G4 = (96, 186, 128)    # 高光
SNOW = (247, 251, 255)
GOLD = (255, 205, 84)
GOLD_D = (220, 150, 40)
GOLD_L = (255, 240, 170)
TRUNK = (140, 92, 62)
TRUNK_D = (106, 66, 42)
RED = (214, 62, 48)
RED_L = (242, 116, 92)
BLUE = (84, 156, 216)
BLUE_L = (168, 212, 246)
PINK = (230, 118, 156)
PINK_L = (250, 182, 208)
CREAM = (250, 243, 224)


def scallop_bottom(cx_left, cx_right, y, n):
    """底边的扇贝弧（从右往左采样）"""
    span = cx_right - cx_left
    r = span / (2.0 * n)
    pts = []
    for i in range(n - 1, -1, -1):
        xc = cx_left + r * (2 * i + 1)
        for k in range(0, 13):
            th = math.pi * k / 12.0          # 0 → pi：右 → 左，经过最低点
            pts.append((xc + r * math.cos(th), y + r * math.sin(th)))
    return pts


def tier_shape(cx, ytop, ybot, htop, hbot, n):
    left, right = cx - hbot, cx + hbot
    pts = [(cx - htop, ytop), (cx + htop, ytop), (cx + hbot, ybot)]
    pts += scallop_bottom(left, right, ybot, n)[1:]
    return pts


def draw_tier(p, cx, ytop, ybot, htop, hbot, n, c_base, c_lit, snow=0.0, ow=2.2):
    shape = tier_shape(cx, ytop, ybot, htop, hbot, n)
    p.poly(shape, c_base, ow=ow)
    # 受光的芯：同样是扇贝形，往里收一圈，不会有"横向硬切一道"的感觉
    if c_lit != c_base:
        hi = tier_shape(cx, ytop + (ybot - ytop) * 0.16, ybot - max(2.6, snow * 0.85),
                        htop * 0.50, hbot * 0.84, n)
        p.poly(hi, c_lit, out=None, ow=0)
    if snow > 0:
        left, right = cx - hbot, cx + hbot
        edge = scallop_bottom(left, right, ybot, n)
        band = list(edge)
        band += [(x, y - snow * (0.62 + 0.38 * math.sin(i * 0.85))) for i, (x, y) in enumerate(reversed(edge))]
        p.poly(band, SNOW, out=None, ow=0)


def draw_ornament(p, cx, cy, r, col, hi):
    p.ell(cx, cy, r * 0.92, r, col, OUT, 1.4)
    p.dot(cx - r * 0.30, cy - r * 0.34, max(0.7, r * 0.30), hi)      # 高光
    p.line([(cx, cy - r - 0.2), (cx, cy - r - 2.0)], GOLD_D, 0.9)     # 挂绳
    p.dot(cx, cy - r - 2.2, max(0.6, r * 0.22), GOLD)                # 小铜帽


def draw_garland(p, x0, x1, y, sag, bulbs=5, bulb_cols=None):
    """一段下垂的金灯串：电线 + 小灯泡"""
    pts = []
    n = 18
    for i in range(n + 1):
        t = i / float(n)
        pts.append((x0 + (x1 - x0) * t, y + sag * math.sin(math.pi * t)))
    p.line(pts, GOLD_D, 1.0)
    for i in range(bulbs):
        t = (i + 0.5) / bulbs
        x = x0 + (x1 - x0) * t
        yy = y + sag * math.sin(math.pi * t) + 1.3
        c = bulb_cols[i % len(bulb_cols)] if bulb_cols else GOLD_L
        p.glow(x, yy, 4.4, c, 55)
        p.dot(x, yy, 1.3, c)


def star_poly(cx, cy, r, inner=0.42):
    pts = []
    for i in range(10):
        ang = -math.pi / 2 + i * math.pi / 5
        rr = r if i % 2 == 0 else r * inner
        pts.append((cx + rr * math.cos(ang), cy + rr * math.sin(ang)))
    return pts


def sparkle(p, cx, cy, r, col=(255, 255, 255), a=235):
    p.line([(cx - r, cy), (cx + r, cy)], col, 0.9, a)
    p.line([(cx, cy - r), (cx, cy + r)], col, 0.9, a)
    p.dot(cx, cy, max(0.5, r * 0.26), col, a)


def draw_star(p, cx, cy, r, glow_r):
    p.glow(cx, cy, glow_r, GOLD, 105)
    p.poly(star_poly(cx, cy, r), GOLD, OUT, r * 0.14)
    p.poly(star_poly(cx, cy, r * 0.55), GOLD_L, None, 0)
    p.dot(cx - r * 0.18, cy - r * 0.22, max(0.6, r * 0.12), (255, 255, 255), 230)


def draw_tree(level):
    if level == 0:
        W, H = 54, 82
        p = Pen(W, H)
        p.poly([(22, 56), (31, 56), (32, 81), (21, 81)], TRUNK, OUT, 1.6)
        p.poly([(24, 56), (26, 56), (26, 81), (24, 81)], TRUNK_D, None, 0)
        draw_tier(p, 26, 28, 62, 4, 18, 3, G1, G2, snow=2.6, ow=1.8)
        draw_tier(p, 26, 19, 42, 3, 12, 3, G2, G3, snow=2.0, ow=1.8)
        draw_star(p, 26, 13, 7.0, 9.0)
        draw_ornament(p, 19, 55, 2.6, RED, RED_L)
        draw_ornament(p, 33, 58, 2.4, GOLD, GOLD_L)
        return p, W, H
    if level == 1:
        W, H = 96, 148
        p = Pen(W, H)
        p.poly([(42, 110), (54, 110), (55, 147), (41, 147)], TRUNK, OUT, 2.0)
        p.poly([(45, 110), (48, 110), (48, 147), (45, 147)], TRUNK_D, None, 0)
        draw_tier(p, 48, 82, 118, 7, 36, 4, G1, G2, snow=3.2, ow=2.0)
        draw_tier(p, 48, 62, 94, 6, 26, 4, G2, G3, snow=2.8, ow=2.0)
        draw_tier(p, 48, 44, 70, 4, 15, 3, G3, G4, snow=2.2, ow=1.9)
        draw_star(p, 48, 30, 9.5, 12.0)
        draw_garland(p, 25, 71, 100, 3.2, 5)
        draw_garland(p, 32, 64, 74, 2.8, 4)
        draw_ornament(p, 30, 108, 4.0, RED, RED_L)
        draw_ornament(p, 63, 112, 3.8, CREAM, (255, 255, 255))
        draw_ornament(p, 40, 84, 3.2, BLUE, BLUE_L)
        draw_ornament(p, 57, 80, 3.0, PINK, PINK_L)
        sparkle(p, 74, 46, 3.2)
        sparkle(p, 24, 58, 2.8)
        return p, W, H
    W, H = 162, 232
    p = Pen(W, H)
    # 树干（先画，被松枝盖住上半截）
    p.poly([(68, 190), (92, 190), (94, 231), (66, 231)], TRUNK, OUT, 2.4)
    p.poly([(72, 190), (77, 190), (77, 231), (71, 231)], TRUNK_D, None, 0)
    # 四层松枝（下往上）
    draw_tier(p, 80, 150, 210, 15, 74, 7, G1, G2, snow=4.4, ow=2.6)
    draw_tier(p, 80, 112, 168, 12, 58, 6, G1, G2, snow=3.8, ow=2.5)
    draw_tier(p, 80, 76, 130, 9, 42, 5, G2, G3, snow=3.2, ow=2.4)
    draw_tier(p, 80, 46, 96, 6, 26, 4, G3, G4, snow=2.6, ow=2.2)
    # 金灯串
    draw_garland(p, 22, 138, 188, 7.5, 10, bulb_cols=[GOLD_L, (255, 244, 205)])
    draw_garland(p, 30, 130, 148, 6.5, 8, bulb_cols=[GOLD_L, (255, 238, 186)])
    draw_garland(p, 44, 116, 112, 5.2, 7, bulb_cols=[GOLD_L, (255, 246, 214)])
    draw_garland(p, 58, 102, 80, 3.6, 5, bulb_cols=[GOLD_L])
    # 彩球
    for cx, cy, r, c, hi in (
        (40, 196, 5.6, RED, RED_L), (118, 200, 5.4, GOLD, GOLD_L),
        (78, 182, 5.8, BLUE, BLUE_L), (26, 176, 4.6, PINK, PINK_L),
        (134, 178, 4.6, CREAM, (255, 255, 255)), (56, 158, 5.0, RED, RED_L),
        (104, 154, 4.8, PINK, PINK_L), (78, 138, 4.6, GOLD, GOLD_L),
        (40, 138, 4.2, BLUE, BLUE_L), (114, 130, 4.0, RED, RED_L),
        (66, 112, 4.0, CREAM, (255, 255, 255)), (94, 104, 3.6, PINK, PINK_L),
    ):
        draw_ornament(p, cx, cy, r, c, hi)
    # 顶星
    draw_star(p, 80, 36, 15.5, 21.0)
    # 亮闪闪
    for x, y, r in ((124, 62, 5.0), (32, 82, 4.2), (134, 116, 3.4),
                    (46, 118, 3.2), (98, 202, 3.2), (18, 148, 2.8)):
        sparkle(p, x, y, r)
    return p, W, H


# --------------------------------------------------------------------------
# 通用叶片形状
# --------------------------------------------------------------------------
def leaf_points(cx, cy, ang, ln, wd, fat=0.85, skew=0.0):
    ca, sa = math.cos(ang), math.sin(ang)
    nx, ny = -sa, ca
    left, right = [], []
    steps = 12
    for i in range(steps + 1):
        t = i / float(steps)
        w = wd * math.sin(math.pi * (t ** fat)) ** 0.92
        if skew:
            w *= (1.0 + skew * (0.5 - t))
        left.append((cx + ca * ln * t - nx * w, cy + sa * ln * t - ny * w))
        right.append((cx + ca * ln * t + nx * w, cy + sa * ln * t + ny * w))
    return left + [(cx + ca * ln, cy + sa * ln)] + list(reversed(right))


def draw_leaf(p, cx, cy, ang, ln, wd, col, vein, ow=2.0, fat=0.85, skew=0.0):
    p.poly(leaf_points(cx, cy, ang, ln, wd, fat, skew), col, OUT, ow)
    ca, sa = math.cos(ang), math.sin(ang)
    p.line([(cx + ca * ln * 0.10, cy + sa * ln * 0.10),
            (cx + ca * ln * 0.92, cy + sa * ln * 0.92)], vein, 0.9)
    # 叶脉小分叉
    for t in (0.38, 0.62):
        bx, by = cx + ca * ln * t, cy + sa * ln * t
        p.line([(bx, by), (bx + ca * ln * 0.12 - sa * wd * 0.42, by + sa * ln * 0.12 + ca * wd * 0.42)], vein, 0.6, 190)
        p.line([(bx, by), (bx + ca * ln * 0.12 + sa * wd * 0.42, by + sa * ln * 0.12 - ca * wd * 0.42)], vein, 0.6, 190)


# --------------------------------------------------------------------------
# 一品红：红色苞片 + 黄色花心 + 深绿叶子
# --------------------------------------------------------------------------
BR = (206, 54, 42)
BR_L = (234, 96, 70)
BR_D = (164, 34, 28)
LG = (56, 130, 80)
LG_L = (104, 176, 108)
LG_D = (38, 100, 60)
CORE = (246, 208, 86)
CORE_D = (216, 152, 40)


def poinsettia_bracts(p, cx, cy, ln, wd, ow):
    # 后层：深色苞片
    for ang in (-172, -120, -56, -8):
        draw_leaf(p, cx, cy + 1.0, math.radians(ang), ln * 0.80, wd * 0.84, BR_D, BR, ow * 0.9, 0.76)
    # 前层：亮色苞片
    for ang in (-168, -126, -90, -54, -12):
        draw_leaf(p, cx, cy, math.radians(ang), ln, wd, BR, BR_L, ow, 0.74)
    # 花心
    p.ell(cx, cy, wd * 0.46, wd * 0.38, CORE, OUT, ow * 0.8)
    for dx, dy in ((-0.5, -0.3), (0.45, -0.35), (0.0, 0.45), (-0.62, 0.4), (0.6, 0.35)):
        p.dot(cx + dx * wd * 0.6, cy + dy * wd * 0.6, max(0.7, wd * 0.15), CORE_D)


def draw_poinsettia(level):
    if level == 0:
        W, H = 62, 74
        p = Pen(W, H)
        p.line([(31, 73), (31, 44)], LG_D, 2.0)
        for ang in (200, -20):
            draw_leaf(p, 31, 56, math.radians(ang), 18, 6.0, LG, LG_L, 1.4, 0.9)
        poinsettia_bracts(p, 31, 40, 17, 5.2, 1.4)
        return p, W, H
    if level == 1:
        W, H = 106, 140
        p = Pen(W, H)
        p.line([(53, 138), (53, 88)], LG_D, 2.6)
        for ang, ln, yy in ((202, 30, 108), (-22, 30, 110), (226, 22, 96), (-46, 22, 98)):
            draw_leaf(p, 53, yy, math.radians(ang), ln, 9.0, LG, LG_L, 1.9, 0.9)
        poinsettia_bracts(p, 53, 76, 32, 8.2, 1.9)
        return p, W, H
    W, H = 162, 198
    p = Pen(W, H)
    p.line([(81, 196), (81, 116)], LG_D, 3.2)
    # 下层绿叶
    for ang, ln, yy in ((204, 42, 150), (-24, 42, 152), (228, 34, 132), (-48, 34, 134),
                        (178, 24, 122), (-2, 24, 124)):
        draw_leaf(p, 81, yy, math.radians(ang), ln, 12.0, LG, LG_L, 2.3, 0.92)
    # 红色苞片
    poinsettia_bracts(p, 81, 100, 56, 11.0, 2.4)
    sparkle(p, 126, 62, 4.2, (255, 255, 255), 215)
    sparkle(p, 36, 78, 3.2, (255, 255, 255), 190)
    return p, W, H


# --------------------------------------------------------------------------
# 冬青：带刺的深绿叶 + 红果
# --------------------------------------------------------------------------
HG = (44, 108, 68)
HG_L = (74, 148, 92)
HG_D = (28, 80, 52)
BERRY = (206, 48, 38)
BERRY_L = (240, 100, 78)
BERRY_D = (150, 26, 20)


def holly_leaf(p, cx, cy, ang, ln, wd, ow=1.9, col=HG, vein=HG_L):
    """尖叶，两侧各带几个小刺角"""
    ca, sa = math.cos(ang), math.sin(ang)
    nx, ny = -sa, ca
    left, right = [], []
    steps = 12
    for i in range(steps + 1):
        t = i / float(steps)
        w = wd * math.sin(math.pi * min(1.0, 0.14 + t * 0.9)) ** 0.75
        if 2 <= i <= steps - 2 and i % 2 == 0:
            w *= 1.24                      # 交替鼓出小齿
        left.append((cx + ca * ln * t - nx * w, cy + sa * ln * t - ny * w))
        right.append((cx + ca * ln * t + nx * w, cy + sa * ln * t + ny * w))
    pts = left + [(cx + ca * ln, cy + sa * ln)] + list(reversed(right))
    p.poly(pts, col, OUT, ow)
    p.line([(cx + ca * ln * 0.06, cy + sa * ln * 0.06), (cx + ca * ln * 0.94, cy + sa * ln * 0.94)], vein, 0.9)
    p.dot(cx + ca * ln * 0.18, cy + sa * ln * 0.18, max(0.7, wd * 0.2), vein, 150)


def berry(p, cx, cy, r):
    p.ell(cx, cy, r * 0.96, r, BERRY, OUT, 1.4)
    p.dot(cx - r * 0.32, cy - r * 0.34, max(0.7, r * 0.30), BERRY_L)
    p.dot(cx + r * 0.28, cy + r * 0.32, max(0.5, r * 0.20), BERRY_D, 180)


def draw_holly(level):
    if level == 0:
        W, H = 66, 74
        p = Pen(W, H)
        for ang, ln in ((-168, 30), (-12, 30)):
            holly_leaf(p, 33, 42, math.radians(ang), ln, ln * 0.25, 1.6)
        holly_leaf(p, 33, 42, math.radians(-90), 20, 5.4, 1.5, HG_D, HG)
        berry(p, 29, 54, 3.4)
        berry(p, 38, 55, 3.2)
        berry(p, 33, 61, 3.0)
        return p, W, H
    if level == 1:
        W, H = 104, 126
        p = Pen(W, H)
        for ang, ln in ((-170, 44), (-96, 34), (-8, 44)):
            holly_leaf(p, 52, 72, math.radians(ang), ln, ln * 0.25, 1.9)
        for ang, ln in ((-134, 30), (-46, 30)):
            holly_leaf(p, 52, 76, math.radians(ang), ln, ln * 0.24, 1.8, HG_D, HG)
        for cx, cy, r in ((46, 86, 4.4), (58, 88, 4.2), (52, 96, 4.0)):
            berry(p, cx, cy, r)
        return p, W, H
    W, H = 152, 176
    p = Pen(W, H)
    # 后层深色叶
    for ang, ln in ((-152, 44), (-28, 44)):
        holly_leaf(p, 76, 100, math.radians(ang), ln, ln * 0.23, 2.2, HG_D, HG)
    # 前层亮色叶：扇形铺开，留缝
    for ang, ln in ((-172, 64), (-122, 56), (-58, 56), (-8, 64)):
        holly_leaf(p, 76, 100, math.radians(ang), ln, ln * 0.245, 2.3)
    for cx, cy, r in ((64, 108, 7.6), (78, 104, 8.0), (90, 112, 7.0),
                      (70, 120, 7.2), (84, 122, 6.8), (56, 120, 6.0)):
        berry(p, cx, cy, r)
    sparkle(p, 118, 58, 4.2, (255, 255, 255), 210)
    sparkle(p, 40, 76, 3.2, (255, 255, 255), 185)
    return p, W, H


# --------------------------------------------------------------------------
# 檞寄生：黄绿叶串 + 珍珠白果 + 红丝带
# --------------------------------------------------------------------------
MG = (104, 168, 82)
MG_L = (150, 202, 112)
MG_D = (74, 132, 60)
PEARL = (249, 251, 238)
PEARL_D = (206, 218, 188)
RIBBON = (198, 46, 40)
RIBBON_L = (234, 104, 88)
RIBBON_D = (156, 28, 24)


def pearl(p, cx, cy, r):
    p.ell(cx, cy, r, r, PEARL, (140, 152, 120), 1.3)
    p.dot(cx - r * 0.30, cy - r * 0.32, max(0.6, r * 0.36), (255, 255, 255))
    p.dot(cx + r * 0.26, cy + r * 0.32, max(0.5, r * 0.22), PEARL_D, 210)


def draw_mistletoe(level):
    if level == 0:
        W, H = 64, 78
        p = Pen(W, H)
        p.line([(32, 76), (32, 34)], MG_D, 2.0)
        for ang in (190, -10):
            draw_leaf(p, 32, 52, math.radians(ang), 20, 7.2, MG, MG_L, 1.5, 0.95)
        draw_leaf(p, 32, 40, math.radians(-90), 15, 6.0, MG, MG_L, 1.5, 0.95)
        for cx, cy, r in ((26, 64, 3.2), (34, 68, 3.4), (41, 63, 3.0)):
            pearl(p, cx, cy, r)
        return p, W, H
    if level == 1:
        W, H = 104, 140
        p = Pen(W, H)
        stem = [(52, 138), (48, 112), (56, 86), (50, 58), (54, 26)]
        p.line(stem, MG_D, 2.6)
        for (sx, sy), ang, ln in (((48, 112), 194, 28), ((48, 112), -14, 28),
                                  ((56, 86), 200, 26), ((56, 86), -20, 26),
                                  ((52, 44), 186, 22), ((52, 44), -6, 22)):
            draw_leaf(p, sx, sy, math.radians(ang), ln, 9.0, MG, MG_L, 1.9, 0.95)
        for cx, cy, r in ((40, 122, 4.4), (52, 128, 4.6), (64, 122, 4.2), (46, 134, 4.0)):
            pearl(p, cx, cy, r)
        return p, W, H
    W, H = 142, 186
    p = Pen(W, H)
    stem = [(72, 185), (66, 158), (78, 130), (64, 102), (74, 70), (66, 40), (70, 18)]
    p.line(stem, MG_D, 3.0)
    for (sx, sy), ln in (((66, 158), 36), ((78, 130), 36), ((64, 102), 34), ((74, 70), 30), ((68, 30), 22)):
        draw_leaf(p, sx, sy, math.radians(196), ln, 9.6, MG, MG_L, 2.2, 0.95)
        draw_leaf(p, sx, sy, math.radians(-12), ln, 9.6, MG, MG_L, 2.2, 0.95)
    # 珍珠果
    for cx, cy, r in ((56, 168, 6.4), (72, 174, 6.8), (88, 166, 6.0),
                      (62, 148, 5.6), (80, 146, 5.4)):
        pearl(p, cx, cy, r)
    # 红丝带：系在茎中段（横带 + 双层蝴蝶结 + 两条飘带）
    p.poly([(62, 104), (86, 100), (90, 116), (66, 120)], RIBBON, OUT, 1.8)
    p.poly([(65, 106), (70, 105), (73, 118), (68, 119)], RIBBON_L, None, 0)
    p.poly([(74, 112), (56, 96), (54, 112), (68, 116)], RIBBON, OUT, 1.8)     # 左环
    p.poly([(74, 112), (94, 96), (98, 110), (80, 118)], RIBBON, OUT, 1.8)     # 右环
    p.poly([(58, 100), (66, 102), (64, 112), (57, 110)], RIBBON_L, None, 0)
    p.poly([(76, 116), (74, 140), (86, 136), (84, 116)], RIBBON, OUT, 1.8)    # 飘带
    p.poly([(76, 116), (90, 136), (98, 130), (86, 113)], RIBBON_D, OUT, 1.8)  # 飘带
    p.ell(76, 111, 4.6, 4.4, RIBBON_L, OUT, 1.6)
    p.dot(75, 109, 1.4, (255, 255, 255), 200)
    sparkle(p, 112, 74, 4.2, (255, 255, 255), 215)
    return p, W, H


# --------------------------------------------------------------------------
def main():
    jobs = [
        ("p25", draw_tree(0)), ("p26", draw_tree(1)), ("p27", draw_tree(2)),
        ("p28", draw_poinsettia(0)), ("p29", draw_poinsettia(1)), ("p30", draw_poinsettia(2)),
        ("p31", draw_holly(0)), ("p32", draw_holly(1)), ("p33", draw_holly(2)),
        ("p34", draw_mistletoe(0)), ("p35", draw_mistletoe(1)), ("p36", draw_mistletoe(2)),
    ]
    for name, (pen, w, h) in jobs:
        path = os.path.join(ART, "plants", name + ".png")
        sz = pen.save(path, w, h)
        print(name, sz)


if __name__ == "__main__":
    main()
