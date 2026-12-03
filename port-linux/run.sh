#!/usr/bin/env bash
# UOS / deepin 上启动 Linux 移植原型。
#
# 桌面快捷方式的 Exec 指向本脚本，而不是直接写 python3 main.py：
#   - 桌面会话的 PATH 未必指向装了 tkinter + Pillow 的那个解释器，
#     所以从新到旧试一遍，取第一个两个模块都能 import 的；
#   - 顺带做单例保护，双击多次不会叠出好几只猫（叠实例在透明窗口下看起来很像渲染残影）。
set -e
cd "$(dirname "$0")"

LOG_DIR="${XDG_CACHE_HOME:-$HOME/.cache}/window-gardener"
mkdir -p "$LOG_DIR"
LOG="$LOG_DIR/launch.log"

pick_python() {
    # $WINDOW_GARDENER_PYTHON 优先（发行版打包或自建 python 时用）
    for cand in "${WINDOW_GARDENER_PYTHON:-}" \
                /usr/bin/python3 \
                python3.13 python3.12 python3.11 python3.10 \
                python3; do
        [ -n "$cand" ] || continue
        command -v "$cand" >/dev/null 2>&1 || continue
        if "$cand" -c "import tkinter, PIL" >/dev/null 2>&1; then
            printf '%s\n' "$cand"
            return 0
        fi
    done
    return 1
}

if ! PY=$(pick_python); then
    echo "$(date '+%F %T') 找不到带 tkinter + Pillow 的 python3，可设 WINDOW_GARDENER_PYTHON 指定" >>"$LOG"
    command -v notify-send >/dev/null 2>&1 &&
        notify-send "窗口园丁" "找不到带 tkinter + Pillow 的 python3"
    exit 1
fi

# 单例：锁随 python 进程存活，退出自动释放
if command -v flock >/dev/null 2>&1; then
    exec 9>"$LOG_DIR/instance.lock"
    if ! flock -n 9; then
        echo "$(date '+%F %T') 已有实例在运行，本次启动跳过" >>"$LOG"
        exit 0
    fi
fi

exec "$PY" main.py "$@" 2>>"$LOG"
