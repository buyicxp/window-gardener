# 生成 assets.rc：把 PNG 以 RCDATA 内嵌。路径用相对路径，避免非 ASCII 路径问题
import os
import sys

BASE = sys.argv[1] if len(sys.argv) > 1 else "assets"      # 相对当前目录
OUT = sys.argv[2] if len(sys.argv) > 2 else "assets.rc"

BASES = {
    "idle": 1000, "crawl": 1100, "climb": 1200, "tend": 1300,
    "water": 1400, "drop": 1500, "dangle": 1600, "hold": 1700,
    "fall": 1800, "rest": 1900,
    "plants": 2000,   # 窗台植物：p1..p9（薄荷/雏菊/多肉 各 3 阶段）
    "wall": 2100,     # 贴墙攀爬（4 帧，可镜像）
    "sleep": 2200,    # 趴着睡（4 帧呼吸）
    "pet1": 2300,     # 被摸：坐着蹭头（3 帧）
    "pet2": 2400,     # 被摸：站着眯眼（3 帧）
    "ledge": 2500,    # 翻上窗沿：挂住 → 撑肘 → 勾腿 → 翻上去（6 帧）
    "leap": 2600,     # 起跳：蹲伏 → 蹬出 → 抓住窗下角（3 帧）
    "swat": 2700,     # 抓蝴蝶：挥爪（4 帧）
    "pounce": 2800,   # 抓蝴蝶：双爪前扑+抱（5 帧）
    "reach": 2900,    # 抓蝴蝶：立起双爪上抓（5 帧）
    "jump": 3000,     # 抓蝴蝶：跳起来抓（6 帧，播放时按抛物线抬升）
    "stalk": 3100,    # 抓蝴蝶：压低身子盯住飞虫（4 帧循环）
    "tailcan": 3400,  # 浇水2：尾巴卷着水壶倒水（5 帧）
    "pee": 3500,      # 浇水3：侧面抬后腿（4 帧）
    "swing": 3600,    # 被拎着甩：悬垂→轻荡→偏出→四肢甩平（4 帧，按角速度选帧）
    "flung": 3700,    # 甩出去：离手→张开→蜷身→下坠（4 帧循环）
    "bfly": 3300,     # 真蝴蝶：帝王橘/奶黄/天蓝/珊瑚粉（4 种花纹，各 1 张）
}

def natural(fn):
    import re
    m = re.search(r'(\d+)', fn)
    return (int(m.group(1)) if m else 0, fn)

lines = ['#include <windows.h>', '',
         '1 ICON "app.ico"', '']
count = 0
for act, base in BASES.items():
    d = os.path.join(BASE, act)
    if not os.path.isdir(d):
        continue
    files = sorted((f for f in os.listdir(d) if f.lower().endswith(".png")), key=natural)
    for i, fn in enumerate(files):
        rel = (BASE + "/" + act + "/" + fn).replace("\\", "/")
        lines.append('%d RCDATA "%s"' % (base + i + 1, rel))
        count += 1

open(OUT, "w", encoding="utf-8").write("\n".join(lines) + "\n")
print("wrote", OUT, count, "resources")
