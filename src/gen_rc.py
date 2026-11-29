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
}

lines = ['#include <windows.h>', '',
         '1 ICON "app.ico"', '']
count = 0
for act, base in BASES.items():
    d = os.path.join(BASE, act)
    if not os.path.isdir(d):
        continue
    files = sorted(f for f in os.listdir(d) if f.lower().endswith(".png"))
    for i, fn in enumerate(files):
        rel = (BASE + "/" + act + "/" + fn).replace("\\", "/")
        lines.append('%d RCDATA "%s"' % (base + i + 1, rel))
        count += 1

open(OUT, "w", encoding="utf-8").write("\n".join(lines) + "\n")
print("wrote", OUT, count, "resources")
