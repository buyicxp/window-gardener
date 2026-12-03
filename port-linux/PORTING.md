# 窗口园丁 · Linux 桌面移植说明

> 面向想把这套玩法搬到 Linux（尤其是统信 UOS / deepin 这类国产化办公终端）的人。
> 上游基线：**v1.1.0**（`a9a7476`）。本目录是**可运行原型**，不是逐像素等价重写：
> 目标是把渲染、窗口枚举、交互这三件平台相关的事换掉，玩法、素材与数值尽量原样保留。

---

## 1. 背景与目标

### 1.1 为什么不能直接编译

原项目是 Windows x64 + Win32/GDI 的单文件 exe，平台耦合点分布在整个渲染与交互层，无法靠条件编译剥开：

| 能力 | Windows 实现 | 依赖 |
|---|---|---|
| 逐像素透明窗口 | `WS_EX_LAYERED` + `UpdateLayeredWindow` | 桌面合成器（DWM） |
| 点击穿透 | `WM_NCHITTEST` 返回 `HTTRANSPARENT` | 窗口消息 |
| 前台窗口 / Z 序 | `GetForegroundWindow` + `EnumWindows` | USER32 |
| 可见外框 | `DwmGetWindowAttribute(EXTENDED_FRAME_BOUNDS)` | DWM |
| 托盘 | `Shell_NotifyIcon` + `Shell_TrayWnd` | 资源管理器 |
| 全局热键 | `RegisterHotKey` | USER32 |
| 配置 / 单实例 | `GetPrivateProfileStringW` / `CreateMutexW` | Win32 |

目标环境则是：aarch64、**没有 g++/cmake、也没有 GTK/Qt 开发包**、桌面会话跑在 Wayland 上（只有 XWayland 可用），可用的运行时是系统自带的 python3 + Tk + Pillow。在这种机器上装一套 C++ 图形工具链的代价，远大于用脚本重写一层薄薄的平台适配。

### 1.2 目标与非目标

**目标**

1. 玩法与观感对齐上游：同一套 PNG 素材、同一套动作帧时长、同一套生长/渴水/扑抓参数。
2. 不引入编译期依赖：只要有 python3 + Tk + Pillow，加三个系统命令（`xdotool`/`xprop`/`xinput`）就能跑。
3. 不写系统目录：配置只在 `~/.config/`，日志只在 `~/.cache/`，退出后不留后台进程。
4. 每处平台替换都能被脚本断言，而不是"看着像对的"。

**非目标**

- 与 Windows 版逐像素一致（字体渲染、圆角、阴影都不追求）。
- 系统托盘、开机自启、自动更新（见 §7.2）。
- 纯 Wayland 原生（需要 layer-shell 与 wayland-client，工作量另算）。

---

## 2. 适配思路

### 2.1 一条主线：换平台层，不换状态机

原版 `main.cpp` 虽然是一个大文件，但职责其实分得很清楚：**状态机**（`Tick()` 里根据 `A_*` 动作决定下一步）、**几何**（窗口矩形、窗台、攀爬路径）、**绘制**（合成帧 → 送显）。移植时按这三层切开：

```
main.py        调度与胶水：目标窗口跟随、主循环、菜单、配置
  ├─ pet_core.py   状态机 + 素材加载 + 花圃 + 蝴蝶（纯计算，不碰 X）
  ├─ climb.py      攀爬链（纯几何，只吃"目标矩形"）
  └─ x11_*.py      平台层：ARGB 窗口 / 输入形状 / 窗口枚举 / 事件
```

`pet_core` 与 `climb` 不 import 任何 X 相关模块，只依赖两个抽象：**目标矩形**（`x/y/width/height/kind`）和**植株列表**。这样状态机可以脱离图形界面单独跑（`verify.py` 就是这么做的）。

### 2.2 三条原则

**① 素材与数值原样复用。** 不重画、不调参：帧率表照抄 `kDefs`，生长间隔、渴线、扑抓距离系数照抄原版常量。视觉差异只应来自缩放与抗锯齿。

**② 平台 API 一一对位，不做"大概能用"的替代。** 每个 Win32 调用都先找到 EWMH/X11 的对应语义，再决定实现方式；找不到对应的（如 DWM 可见外框、`HTTRANSPARENT`）就在文档里标成已知差异，而不是用效果相近但语义不同的东西糊过去。

**③ 每处替换都可断言。** `verify.py` 不进主循环，直接驱动控制器，然后向 X 服务器查询真实状态（`XShapeGetRectangles`、窗口几何），避免"代码说它透明了"这种自证。

### 2.3 关键取舍

| 取舍 | 选择 | 理由 |
|---|---|---|
| 透明窗口 | depth=32 ARGB 窗口 + 预乘 alpha | Tk 的 Canvas 在 XWayland 下透明像素仍画黑底，`XShape` 只被当作输入区域，合成器不裁画面 |
| 点击穿透 | `SHAPE_INPUT` 单独设形状 | 与画面解耦：显示靠 alpha，命中靠 shape |
| 窗口枚举 | `xprop` 读 EWMH + `xdotool` 读几何 | 直接写 Xlib 要维护十几个 `XGetWindowProperty` 的封送，维护成本高于收益 |
| 阻塞调用 | 后台线程 + 事件唤醒 | 一次探测 60~100ms，放主线程会让动画抖 |
| 贴图 | Pillow 合成 RGBA，自己转预乘 BGRA | 不引入 cairo/SDL，减少依赖面 |

---

## 3. 关键实现

### 3.1 透明窗口与输入穿透（`x11_argb.py`）

先匹配 32 位 TrueColor visual，建 `override_redirect` 窗口（不受 WM 管理，不会被加边框或改大小），每帧把 RGBA 预乘 alpha 后按 BGRA 送 `XPutImage`：

```python
if not x11.XMatchVisualInfo(self.dpy, self.screen, 32, TRUE_COLOR, ctypes.byref(info)):
    raise RuntimeError("X server 不提供 32 位 ARGB visual")
```

```python
def _premultiplied_bgra(rgba):
    r, g, b, a = rgba.split()
    alpha_rgb = Image.merge("RGB", (a, a, a))
    pre = ImageChops.multiply(Image.merge("RGB", (r, g, b)), alpha_rgb)
    return Image.merge("RGBA", (*pre.split(), a)).tobytes("raw", "BGRA")
```

输入区域单独用 `SHAPE_INPUT`：把 alpha 二值化成 1 位位图。X11 位图要求**行宽按 32 位补齐、字节内 LSBFirst**，所以先用 Pillow 的 `"1"` 模式在行内打包，再整字节反转位序——比逐像素循环快一个数量级，而这个函数每换一帧都要跑：

```python
packed = alpha.point(lambda v: 255 if v > threshold else 0).convert("1").tobytes()
for i, byte in enumerate(src):
    bits[base + i] = _REVERSED[byte]      # 预生成的 256 项位序表
```

三个派生能力：

- `clear_input()`：形状置空 → 整窗穿透（草坪条、蝴蝶窗用）。
- `hide()`：`XUnmapWindow`，画面与输入一起消失但资源保留（暂停/隐藏用）。
- `set_input_from_alpha(rgba, threshold)`：阈值可调，蝴蝶窗用 200 让整块穿透，猫用 24 让轮廓可点。

### 3.2 "最前置窗口"的判定（`x11_layer.py`）

EWMH 提供了自下而上的堆叠顺序 `_NET_CLIENT_LIST_STACKING`，栈顶就是最前面的窗口。从栈顶往下找第一扇"像正常应用窗口"的：

```python
if "_NET_WM_STATE_HIDDEN" in info.wm_state:      # 最小化：仍在栈里，Map State 还是 IsViewable
    return False
if "_NET_WM_STATE_SKIP_TASKBAR" in info.wm_state: # 桌面挂件（便签之类）
    return False
if any(kind in info.wm_type for kind in _SKIP_TYPES):  # 桌面/面板/菜单/通知…
    return False
```

几个必须处理的坑：

- **最小化窗口不会离开栈**，而且 `Map State` 仍是 `IsViewable`（合成器只是不再画它），只能靠 `_NET_WM_STATE_HIDDEN` 认出来。不判这一条，最小化一个窗口后草坪会贴到它"原来"的位置上。
- **桌面挂件不占任务栏**，如果把它当"打开的窗口"，桌面上只留一张便签时草坪会去贴便签。
- **栈顶可能是面板或输入法候选窗**，全都不合格时退回 `_NET_ACTIVE_WINDOW`。

每次探测固定 3 次子进程：读栈顶、读几何（`xdotool getwindowgeometry --shell` 与 `getwindowname` 合并成一次调用）、读属性（一次 `xprop` 读 `WM_CLASS`/`_NET_WM_WINDOW_TYPE`/`_NET_WM_STATE`/`_NET_WM_PID`）。

### 3.3 稳定 3 秒才换位（`main.py`）

切窗口时 Z 序会连着跳好几次：桌面被短暂置顶、目标窗 `ConfigureNotify`、面板重排……如果每次变化都立刻搬草坪，屏幕上就是"草坪到处弹"。

做法是把候选目标记账，不立刻执行：

```python
sig = cand.signature            # (kind, wid, x, y, width)
if sig != self._pending_sig:
    self._pending_sig = sig
    self._pending = cand
    self._pending_since = now   # 重新计时，草坪保持原位
    return
...
if force or now - self._pending_since >= SETTLE_SECONDS:
    self.commit_target(cand)
```

另外两条约束：**猫正在攀爬时不换目标**（不然窗台会从它脚下被抽走），爬完重新计时；**启动与自检走 `force`**，避免开场先等 3 秒。

### 3.4 没有窗口时：地面模式

原版在"桌面没有窗口"时按屏幕工作区底部处理。Linux 的对应物是 `_NET_WORKAREA`（每个虚拟桌面一组四元组），一次 `xprop` 同时读它和 `_NET_CURRENT_DESKTOP`：

```python
@property
def ground(self) -> int:
    return self.workarea[1] + self.workarea[3]     # 可用区底边 = 任务栏上沿
```

地面被当成一条"假窗台"（`kind="floor"`，高度 6px，宽度等于可用区宽度），几何计算与真窗台完全一致，不需要另一套分支；区别只在攀爬链里——地上没有竖边可爬，走到中间就趴下。

以下几件事会退化成地面模式：

- 一扇普通窗口都没有；
- 目标窗顶边贴到屏幕上沿（最大化 / 全屏 / 贴边）——上面已经站不下猫和 40px 高的草坪；
- 从窗口模式切到地面且落差超过 120px 时，**播掉落动画**而不是把猫瞬移过去，落点还是同一条地面线。

### 3.5 攀爬链（`climb.py`）

七个阶段：`wait → walk → leap → wall → ledge → land → idle`，对应原版 `A_LEAP/A_WALL/A_LEDGE/A_LAND`。三个细节决定"像不像"：

**① 爪尖必须贴住窗口竖线。** `leap`/`ledge` 帧是整幅居中画的，`wall` 帧是贴边画的，两套素材的爪侧留白不同，直接切换会横向蹦一下。所以按帧内留白补偿：

```python
def _paw_offset(self, frame, align):
    ox = (self.art.cat_w - frame.width) // 2
    paw_x = 0 if align == "left" else frame.width - 1
    return ox + paw_x - self.art.cat_w / 2
```

**② 爬到哪算够到窗角。** 从 `wall` 帧里量"抓框那只爪子的最高点"，只认右侧 1/8 范围内连续 8 个深色像素（避开草帽帽檐那种细描边），取 12 帧的中位数——复刻原版 `g_wallTopPawDrop`。

**③ 爬升位移跟帧相位走。** 12 帧循环倒手时，脚底高度按正弦轻微起伏，而不是匀速直线：

```python
bob = 3.4 * math.sin(2 * math.pi * fph * 2.0)      # fph = frame / 12
pet.y = foot + bob - self.art.cat_h
```

### 3.6 花圃（`pet_core.Garden`）

**布局。** 植株位置存的是**比例** `u ∈ [0,1]` 而不是像素，所以窗口变宽变窄时花不会重排：

```python
band = max(60.0, width - PAD * 2)
count = max(1, int(width / 160.0 * density + 0.5))   # 400→3、800→5、1280→8、1920→12
p.x = PAD + p.u * band
```

物种先按 `i % 8` 铺开再打乱（纯随机在 8 株这种小样本里常出现"某种一株不剩"），并按窗口的 `WM_CLASS` 选招牌物种（微信→薄荷、文件管理器→多肉、浏览器→雏菊，其余用 djb2 散列）。

**生长。** 只有"水够"才长，掉到渴线以下就停住等猫来浇：

```python
plant.water = max(0.0, plant.water - dt / 150.0)     # 150s 从满到干
if plant.water > 0.30 and plant.stage < 2:           # 渴线 0.30
    plant.grow += dt / 95.0                          # 95s 长一级
```

**浇水。** 三套动作（水壶 / 尾巴卷壶 / 抬后腿）随机但同一种不连着出；每套的"出水点"在图里位置不同，站位按出水点反算，否则水会浇到花旁边：

```python
WATER_SPOUT = {"water": (0.89, 0.28), "tailcan": (0.91, 0.17), "pee": (0.87, 0.16)}
```

选哪株去浇用的是**离自己最近**的渴株，不是"最渴"的——按最渴选会在几株之间来回横跳，宽屏上一趟就是二三十秒。

**手动种/拔。** 一旦手动改过，这一排就转成"花单"模式（`[flowers] plan`，存 `u:物种:长势`）：

- 拔一朵只删一个条目，其余原位不动（重排会让旁边藏着的花全换一遍）；
- 窗口缩窄时放不下的先藏起来，宽回来再出现，花单不变；
- 写盘前把上一版留成 `config.ini.bak`。

### 3.7 花开引蝶与抓蝴蝶

蝴蝶是独立的一个 40×34 ARGB 小窗（只有一小块，重绘便宜，也不会把整条草坪刷新）。有花盛开时 4~10 秒后飞来一只，绕花头画圈扇翅膀；待够 12 秒或被猫贴近就往上飘走。

猫这边是"注意力 → 选动作 → 位移 → 判定"四步：

- **注意力**：一个椭圆圈（`rx = max(cat_w*1.9+34, 200)`、`ry = max(cat_h*1.75+34, 150)`），猫是趴着的，横向够得着的地方比纵向多。已经在盯的时候圈放大 12% 做滞回，避免在边界抖。
- **选动作**：虫子很高 → `reach`；在上方 → `jump`/`pounce`；平着 → `swat`/`pounce`；距离超过 60% 圈半径强制 `jump`；同一种不连着出。
- **位移**：每种动作有位移上限（`CATCH_CAP`，猫宽的 0.5/1.1/0.6/2.1 倍），位移用 smoothstep 插值，跳跃高度按"爪子刚好够到虫子"反算再取抛物线。
- **判定**：只有 `jump`/`pounce` 的 50%~96% 帧，且爪尖与虫心距离 ≤34px 才算抓到。

鼠标也会被当成飞虫：光标在圈里移动过、且不压在猫身上（压着算抚摸）、停住不超过 2.6 秒。

### 3.8 拖拽与甩飞翻滚

拖动时用 0.6/0.4 的指数平滑算速度：横向速度过 180 px/s 切到 8 档摆姿（`swing`，朝甩的方向镜像），松手时合速度过 700 就甩出去。

甩飞的翻滚是**轻量版**：只绕重心转，不做角动量与钟摆二次运动。

```python
k = max(-1.0, min(1.0, vx / 1000.0))
self.spin_v = 0.0 if abs(k) < 0.12 else k * 430.0   # 轻推不转，免得变风车
...
self.spin_v *= max(0.0, 1.0 - 1.4 * dt)             # 空中逐渐失去转速
```

要点是**画布必须留出旋转余量且上下对称**：猫画布从 64 高加高到 100（上下各 18px，`cat_pad`），18 是按 `flung` 帧 45° 时的外接框 `(w+h)/√2` 反推的；上下对称才能让画布中心等于猫的重心，否则会"绕着脚踝转"。旋转方向还要取反——PIL 的 `rotate` 正角是逆时针：

```python
canvas = canvas.rotate(-self.spin, resample=BICUBIC, center=(w/2, win_h/2))
```

### 3.9 性能与线程

三处改动把空闲 CPU 从 14.8% 压到 3.9%（同一台机器、同一套素材）：

1. **事件不跨线程调 Tk。** 后台线程只往 `queue.Queue` 里放事件，主线程每帧 `drain_events()` 消费。Tcl 不是线程安全的，之前直接调 `after()` 会把主循环卡死。
2. **子进程批量调用。** 窗口枚举原来每扇窗起 4 个 xdotool，单次 330ms；合并成"一次读栈 + 一次读几何 + 一次读属性"后约 100ms，且放到后台线程。
3. **先算 key 再合成。** `composite()` 是一次全画布 paste，每 50ms 做一次纯属浪费。用 `(动作, 帧号, 镜像, 攀爬相位, 翻滚角度/3°)` 做 key，不变就不重绘；草坪再降到每 4 帧（200ms）刷一次。

### 3.10 配置与启动

配置在 `~/.config/window-gardener/config.ini`（原版是 `%APPDATA%\窗口园丁\config.ini`）：

```ini
[size]
cat   = 1.0     ; 猫的缩放
lawn  = 100     ; 草坪密度（百分比）
plant = 100     ; 花朵大小（百分比，70~260）

[flowers]
plan  = 62:0:2 188:1:2   ; 自己种的花圃：u(千分比):物种:长势，空 = 按宽度自动铺
```

`run.sh` 做两件事：按 `$WINDOW_GARDENER_PYTHON` → `/usr/bin/python3` → `python3.13…python3` 的顺序找第一个能 `import tkinter, PIL` 的解释器；用 `flock` 做单实例（叠实例在透明窗口下看起来很像渲染残影）。启动失败原因写 `~/.cache/window-gardener/launch.log`。

---

## 4. 涉及文件

新增目录 `port-linux/`，**不改动 `src/`、`art/`、`docs/` 与根 `README.md`**（仅根 `.gitignore` 追加了 `__pycache__/`、`*.pyc` 两条）。

| 文件 | 行数 | 职责 | 与上游对应 |
|---|---:|---|---|
| `main.py` | 759 | 主循环、目标跟随、菜单、配置读写、蝴蝶调度 | `WinMain` + `Tick()` 的调度部分 |
| `pet_core.py` | 1097 | 素材加载、动作表、猫的状态机、花圃、蝴蝶 | `kDefs`、`A_*` 状态、`Garden`、`RealBfly` |
| `climb.py` | 282 | 攀爬链（7 阶段，纯几何） | `A_LEAP/A_WALL/A_LEDGE/A_LAND` |
| `x11_argb.py` | 357 | ARGB 窗口、输入形状、事件泵 | `UpdateLayeredWindow` + `WM_NCHITTEST` |
| `x11_layer.py` | 307 | 窗口枚举、工作区、几何 | `EnumWindows` + `GetWindowRect` + `SPI_GETWORKAREA` |
| `x11_events.py` | 247 | EWMH 事件监听、全局热键 | `SetWinEventHook` + `RegisterHotKey` |
| `wg_debug.py` | 39 | 按需调试日志（`WG_DEBUG`） | 无（平台无关的小工具） |
| `verify.py` | 377 | 76 条断言的不进入主循环自检 | 无 |
| `build_icon.py` | 95 | 生成 256×256 应用图标（可选，只跑一次） | `windres` 里的图标资源 |
| `run.sh` | 47 | 解释器探测 + 单实例 + 启动 | 无（双击 exe 的等价物） |
| `README.md` | — | 使用说明与限制 | `docs/使用说明.md` |

素材不复制：`pet_core.ART` 指向仓库根的 `art/`，与上游共用同一份 PNG（22 组动作 103 帧、8 种植物 × 3 阶段 24 张、4 种蝴蝶）。

---

## 5. 核心代码变更点

按"改了哪一层、为什么必须改"排列。完整片段见 `CHANGES.md`。

| # | 变更点 | 原来的做法 | 现在 |
|---|---|---|---|
| 1 | 透明窗口 | `WS_EX_LAYERED` + `UpdateLayeredWindow` | depth=32 ARGB + 预乘 BGRA + `XPutImage` |
| 2 | 点击穿透 | `WM_NCHITTEST → HTTRANSPARENT` | `SHAPE_INPUT` 1 位掩码（LSBFirst、32 位对齐） |
| 3 | 前台窗口 | `EnumWindows` 遍历 Z 序 | `_NET_CLIENT_LIST_STACKING` 栈顶向下筛，退回 `_NET_ACTIVE_WINDOW` |
| 4 | 桌面可用区 | `SPI_GETWORKAREA` | `_NET_WORKAREA` + `_NET_CURRENT_DESKTOP` |
| 5 | 托盘 / 状态栏 | `Shell_NotifyIcon` | **删除**，只留右键菜单 + 热键（无可见入口可点回来） |
| 6 | 全局热键 | `RegisterHotKey` | xinput `RawKeyPress` + Tk 绑定兜底 |
| 7 | 配置 / 单实例 | ini + `CreateMutexW` | `configparser` + XDG 路径；`flock` |
| 8 | 甩飞旋转 | 角速度整合 + 钟摆（`g_rotMode`） | 单一角速度 + 指数衰减 + 绕重心旋转（轻量版） |
| 9 | 花朵命中 | 低级鼠标钩子像素判定 | `SHAPE_INPUT` 轮廓 + 2px 膨胀，命中与形状同源 |
| 10 | 植物物种判定 | 进程名 | `WM_CLASS` + 同样的 djb2 散列 |

---

## 6. 验证结果

### 6.1 自检（`verify.py`）

76 条断言，不进主循环；除纯计算外，还向 X 服务器查询真实状态（`XShapeGetExtents` / `XShapeGetRectangles` / 窗口几何）。系统 python3 + Pillow 5.4 与 python3.13 + Pillow 13 双双通过。

| 检查项 | 判据 | 实测 |
|---|---|---|
| ARGB 与输入穿透 | 猫窗无 bounding 裁剪，输入面积 < 画布 75% | 输入 2352/14200 = 17%，74 段矩形 |
| 草坪穿透/可点 | 只有花朵可点，面积 < 画布 62% | 通过（输入区只覆盖植株轮廓） |
| 翻滚不裁切 | 0°~345° 每 15° 采样，内容不触边 | 0 个角度触边（留白 18px） |
| 攀爬链 | 7 阶段齐全、`wall` 12 帧播全、脚底单调上升 | `wait→walk→leap→wall→ledge→land→idle`，脚底连续上升 |
| 地面模式 | 草坪底边 = 可用区底边、宽度 = 可用区宽度、猫脚同线 | 通过（任务栏完整露出） |
| 切换门槛 | 2.7s 不换位、3.3s 换位；关窗同样要等满 | 100.2s→103.3s / 200.0s→203.2s |
| 生长规则 | 水够 95s 长一级；渴线以下完全不长 | 通过 |
| 三套浇水 | 30 次抽样三种都用上、且不连续重复 | `pee / tailcan / water` |
| 花圃计划 | 拔一朵只少一朵（旁边不动）、种一朵插进去、存取一致、窄窗隐藏宽窗复原 | 8→7→8，420 宽剩 7 株 |
| 花朵命中 | 花根可点、花旁 8px 与两株之间返回 -1、面积 < 方框 70% | 5380px = 48% |
| 抓蝴蝶 | 蝴蝶绕花不飞走、到点飞走、动作收尾、位移朝虫子 | 扑出 40px 后重新盯梢 |
| 甩飞 | 落地弹一次、脚踩地面线、右甩顺时针 / 左甩逆时针、轻推不转 | 翻滚 244°（≈0.7 圈） |
| 动作素材完整性 | `ACTIONS` 里每个目录必须真的有帧 | 22 组 / 103 帧 |

最后一条是这次加上的：`rest` 曾经指向不存在的 `sprites/rest`，而 `_load_frames` 对缺失目录会静默返回一张全透明图——不报错，只是猫在休息时整只消失。加断言比加日志更省事。

### 6.2 实机观察

- 草坪贴在最前置窗口上沿，宽度随窗口变化；切换窗口后约 3 秒才搬过去，中途不闪。
- 关掉所有窗口后草坪铺到任务栏上沿，任务栏与图标不被遮挡；再开窗口 3 秒后爬回去。
- 猫从窗沿掉下 → 落地 → 自己走到窗边 → `leap/wall/ledge` 爬回，全程无横向跳动。
- 花开后 4~10 秒有蝴蝶停在花头；猫会小跑靠近、压低身子、挥爪/前扑，扑空会重新盯。
- 拖起来快速晃动切到 `swing` 摆姿，松手甩出去会翻滚、撞墙反弹、落地弹一下。

### 6.3 复现

```bash
cd port-linux
python3 verify.py            # 需要 X 会话；会临时建几个 ARGB 窗口，跑完自己退出
bash run.sh                  # 真正启动
```

---

## 7. 注意事项

### 7.1 运行前提

- **X11 或 XWayland**。纯 Wayland 会话下 `XOpenDisplay` 直接失败，需要另写 wayland 层。
- 需要 `xdotool`、`xprop`、`xinput` 三个命令。缺 `xdotool`/`xprop` 时探测不到窗口，会一直停在地面模式。
- Python ≥ 3.7（`dataclasses`、`from __future__ import annotations`），Pillow ≥ 5.4。Pillow 9.1 起把重采样常量收进了 `Resampling`/`Transpose` 枚举，代码开头做了双向兼容：

```python
_RESAMPLING = getattr(Image, "Resampling", Image)
LANCZOS = _RESAMPLING.LANCZOS
```

- `build_icon.py` 需要 Pillow ≥ 8.2（`rounded_rectangle`），只在生成图标时跑一次，运行时不需要。

### 7.2 与上游的差异（未移植项及理由）

| 未移植 | 理由 |
|---|---|
| 托盘图标 / 显示隐藏宠物 | 需要 StatusNotifierItem + D-Bus 绑定，多数国产化终端默认没装 `python3-dbus`；没有常驻控件时"隐藏"会变成单向陷阱 |
| 自动更新（Release 检查 + 退出换件） | Linux 侧是"目录 + 系统解释器"，没有单文件换件的对应物，硬做只会写坏用户目录 |
| 瞳孔跟随鼠标（`DrawGaze`） | 原版是逐帧眼睛坐标表 + 逐像素重绘，素材里没有独立眼睛层，成本按天算而 64px 高的猫上看不出差别 |
| 花园模式切换淡入 | 只有"窗台/地面"两种目标，切换时本来伴随跳跃或掉落，再加淡入反而像闪一下 |
| `[flowers] slots` 12 槽手选 | 与 `[flowers] plan` 功能重叠，两套配置还要互相同步 |
| 攀爬途中重规划 | 原版每 200ms 用最新矩形复核贴边位置；这里攀爬期间锁定目标，窗口被拖走不会中途换边 |
| DPI 自适应 | 固定 96 DPI 基准，高缩放屏需要手工调 `CAT_H` |

### 7.3 合入上游时

- `.gitignore` 里有 `assets/`，会把 `port-linux/assets/window-gardener.png` 一起忽略。这个图标是可选的：`run.sh` 不依赖它，`build_icon.py` 随时能重新生成；要随仓库发布就加两行 `!port-linux/assets/` 与 `!port-linux/assets/*`。
- `__pycache__/`、`*.pyc` 已在 `.gitignore` 里补上：`.pyc` 会记下源码的绝对路径，不该进版本库。
- 素材本就在 `art/`，本目录不复制，所以 `port-linux/` 提交后只有约 230KB 代码与文档，不是 12MB。
- 根 `README.md` 里可以加一行指向 `port-linux/README.md`，方便别人发现这个移植；不加也不影响任何功能。
- 代码里没有网络访问、没有遥测；唯一的外部进程调用是 `xdotool`/`xprop`/`xinput`。
- 调试日志默认关闭；打开方式是 `WG_DEBUG=1`，写 `~/.cache/window-gardener/debug.log`（可用 `WG_DEBUG_LOG` 改路径）。

### 7.4 已知问题

1. **向上猛甩会飞出屏幕上沿**：`tick_throw` 只处理左右墙与地面，没有天花板，猫会消失一两秒再落回来。
2. **猫窗口比猫高两圈**（142×100，实际 64 高）：透明处按 alpha 穿透，不影响点击，但按窗口尺寸做判断的脚本要知道这个变化。
3. **花朵命中要求鼠标先落在轮廓上**：原版是"先全局截获再判定"，这里是"窗口先收到事件再判定"，轮廓外的像素根本到不了程序。
4. **攀爬中目标窗口被关掉**：3 秒稳定门槛过后目标切成地面，攀爬被取消、猫直接出现在地面线上，没有"抓空"再掉下来的过渡。
