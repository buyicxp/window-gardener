"""按需调试日志：只有设了 `WG_DEBUG` 才写。

日志不写死到 `/tmp` 下的固定文件名：多用户机器上固定名字既可能被别的用户
预先占住（符号链接），也会把运行痕迹留在公共目录。默认落到 XDG 缓存目录，
需要换位置时用 `WG_DEBUG_LOG` 指定完整路径。

用法：
    WG_DEBUG=1 python3 main.py              # 写到 ~/.cache/window-gardener/debug.log
    WG_DEBUG=1 WG_DEBUG_LOG=/tmp/wg.log ... # 临时指到别处
"""

from __future__ import annotations

import os
import time
from pathlib import Path

ENABLED = bool(os.environ.get("WG_DEBUG"))


def _path() -> Path:
    custom = os.environ.get("WG_DEBUG_LOG")
    if custom:
        return Path(custom).expanduser()
    base = os.environ.get("XDG_CACHE_HOME") or (Path.home() / ".cache")
    return Path(base) / "window-gardener" / "debug.log"


def log(message: str) -> None:
    if not ENABLED:
        return
    try:
        path = _path()
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("a", encoding="utf-8") as fh:
            fh.write(f"{time.monotonic():.2f} {message}\n")
    except OSError:
        # 调试日志写不进去不该影响主流程
        pass
