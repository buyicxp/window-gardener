#!/usr/bin/env python3
"""生成桌面快捷方式用的应用图标（可重复运行）。

输出 assets/window-gardener.png：256x256、圆角奶油底 + 一小片草地 + 猫头。
素材取自 art/sprites/idle，与桌面上实际看到的小猫一致。
"""

from __future__ import annotations

import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

HERE = Path(__file__).resolve().parent
ART = HERE.parent / "art"
OUT = HERE / "assets" / "window-gardener.png"

SIZE = 256
RADIUS = 56
BG = (247, 240, 220, 255)
EDGE = (214, 196, 158, 255)
GRASS = (122, 168, 88, 255)
GRASS_DARK = (96, 138, 68, 255)

# Pillow 9.1+ 才把重采样常量收进枚举，这里两种版本都能用
_RESAMPLE = getattr(Image, "Resampling", Image)


def rounded_mask(size: int, radius: int, supersample: int = 4) -> Image.Image:
    """圆角矩形遮罩；先放大再缩小，避免锯齿。"""
    big = Image.new("L", (size * supersample, size * supersample), 0)
    ImageDraw.Draw(big).rounded_rectangle(
        (0, 0, size * supersample - 1, size * supersample - 1),
        radius=radius * supersample,
        fill=255,
    )
    return big.resize((size, size), _RESAMPLE.LANCZOS)


def cat_sprite(height: int) -> Image.Image:
    folder = ART / "sprites" / "idle"
    frames = sorted(folder.glob("f*.png"))
    if not frames:
        raise SystemExit(f"找不到素材：{folder}")
    im = Image.open(frames[0]).convert("RGBA")
    bbox = im.getbbox()
    if bbox:
        im = im.crop(bbox)
    width = max(1, round(im.width * height / im.height))
    return im.resize((width, height), _RESAMPLE.LANCZOS)


def main() -> None:
    canvas = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    draw = ImageDraw.Draw(canvas)

    mask = rounded_mask(SIZE, RADIUS)
    draw.rectangle((0, 0, SIZE, SIZE), fill=BG)
    # 草地：底部一段，用圆的腰部裁出弧线
    draw.rectangle((0, SIZE - 58, SIZE, SIZE), fill=GRASS)
    draw.ellipse((-70, SIZE - 74, 120, SIZE + 40), fill=BG)
    draw.ellipse((140, SIZE - 84, 340, SIZE + 36), fill=GRASS)
    for x in range(10, SIZE, 26):
        draw.line((x, SIZE - 34, x + 3, SIZE - 46), fill=GRASS_DARK, width=3)

    cat = cat_sprite(150)
    canvas.alpha_composite(cat, ((SIZE - cat.width) // 2, 58))

    # 阴影：把圆的轮廓压暗一点点，图标更有体积感
    ring = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    ImageDraw.Draw(ring).rounded_rectangle(
        (1, 1, SIZE - 2, SIZE - 2), radius=RADIUS - 1, outline=EDGE, width=2
    )
    canvas.alpha_composite(ring)

    shadow = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    ImageDraw.Draw(shadow).rounded_rectangle(
        (0, 6, SIZE, SIZE), radius=RADIUS, fill=(0, 0, 0, 60)
    )
    shadow = shadow.filter(ImageFilter.GaussianBlur(6))

    out = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    out.alpha_composite(shadow)
    body = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    body.paste(canvas, (0, 0), mask)
    out.alpha_composite(body)

    OUT.parent.mkdir(parents=True, exist_ok=True)
    out.save(OUT)
    print(f"图标已生成：{OUT} ({out.width}x{out.height})")


if __name__ == "__main__":
    sys.exit(main())
