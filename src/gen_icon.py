# 用定稿立绘生成多尺寸 .ico（托盘/任务栏/资源管理器都用它）
import os
import sys
from PIL import Image

SRC = sys.argv[1] if len(sys.argv) > 1 else r"D:\窗口园丁\assets_v2\sprites\main.png"
OUT = sys.argv[2] if len(sys.argv) > 2 else "app.ico"

im = Image.open(SRC).convert("RGBA")
bb = im.getbbox()
im = im.crop(bb)

# 放到正方形画布，四周留 6% 内边距
side = int(max(im.size) * 1.12)
canvas = Image.new("RGBA", (side, side), (0, 0, 0, 0))
canvas.paste(im, ((side - im.width) // 2, (side - im.height) // 2), im)

sizes = [16, 24, 32, 48, 64, 128, 256]
canvas.save(OUT, format="ICO", sizes=[(s, s) for s in sizes])
print("wrote", OUT, os.path.getsize(OUT), "bytes")
