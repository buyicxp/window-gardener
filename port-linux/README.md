# 窗口园丁 · UOS/Linux 移植原型（试验版）

> 已同步上游 **v1.1.0**（提交 `a9a7476`）的玩法与素材：8 种植物、花开引蝶、抓蝴蝶、
> 三套浇水动作、自己种/拔花圃、甩飞、最大化窗口退化为“地面”。同步清单见文末
> [「v1.1 同步明细」](#v11-同步明细)，仍未移植的部分见 [「已知限制」](#已知限制与-windows-原版的差距)。
>
> 想了解为什么这么移植、每一层换了什么：见 [`PORTING.md`](PORTING.md)（背景与实现）
> 和 [`CHANGES.md`](CHANGES.md)（文件清单与关键代码片段）。

## 验证环境

移植与自检在下面这套环境里完成，供复现参考（不是硬性要求）：

| 项目 | 值 |
|---|---|
| 系统 | UOS Desktop 20 Professional（eagle） |
| 架构 | aarch64 |
| 会话 | Wayland，`DISPLAY` 指向 XWayland |
| 运行环境 | 无 g++ / cmake / GTK / Qt 开发包；系统自带 python3 + Tk 8.6 + Pillow 5.4 |
| 依赖的命令 | `xdotool`、`xprop`、`xinput`（均为发行版自带包） |

原项目是 Windows x64 + Win32/GDI 单文件 exe，无法在 Linux 上直接运行；本目录是从 `src/main.cpp` 移植出来的**可运行原型**，不是完整等价实现。

## 已移植的部分

- 复用原仓库全部 PNG 素材（v1.1 后共 26 组动作帧、**8 种 × 3 阶段 = 24 张**植物立绘、4 种蝴蝶花纹），不再依赖 `windres/rcdata`。
- 猫的待机、走路、浇水、松土、休息、睡觉、被摸、摔落等状态机（来自 `main.cpp` 的 `kDefs` 与 `Tick()`）。
- **完整贴墙攀爬链**（`climb.py`）：落地后贴地走向最近窗口侧边 → `leap` 3 帧起跳抓下角 → **`wall` 12 帧贴框倒手连续爬升** → `ledge` 6 帧挂角/撑肘/勾腿/翻上沿 → `land` 3 帧蹲稳。爪尖按帧内留白对齐窗口竖线，右侧用镜像帧；爬升位移随帧相位起伏，不瞬移。对应原版 `A_LEAP/A_WALL/A_LEDGE/A_LAND`。
- 窗台花园：按窗口宽度线性排布植株（每 160px 一株：1280 宽 8 株、1920 宽 12 株，`lawn` 配置项按百分比缩放）；**8 种花**（薄荷/雏菊/多肉/玫瑰/满天星/向日葵/郁金香/绣球），按窗口的 `WM_CLASS` 挑招牌物种（微信→薄荷、文件管理器→多肉、浏览器→雏菊，其余散列）；初始为嫩芽或半高（不会直接开花）。
- **只有浇过水才长**：水位高于渴线 0.30 时每 95 秒长一级，掉到渴线以下就停住等猫来浇；猫挑**离自己最近**的缺水植株去浇，三套浇水动作（水壶 / 尾巴卷壶 / 抬后腿）轮着来、同一种不连着出；缺水打蔫（只变色不遮背景）。
- **花开引蝶 + 抓蝴蝶**：有花盛开时 4~10 秒后飞来一只蝴蝶，绕花头画圈扇翅膀；猫先小跑靠近，再压低身子盯梢（`stalk`），然后按虫子高低选挥爪 `swat` / 前扑 `pounce` / 立起 `reach` / 蹬地跳 `jump`，扑出去是真位移 + 抛物线，爪尖搭到才算抓到。鼠标在猫身边那一圈里也会被当成飞虫（停着不动 2.6 秒就失去兴趣）。
- **自己种花 / 拔花**：右键某朵花 → 换品种 / 拔掉这朵花（只少这一朵，其余原位不动）；右键菜单「种一朵花」→ 在空得最开的地方插一株。一旦手动种/拔过，这一排就按 `[flowers] plan` 存的花单摆，窗口变宽变窄时放不下的先藏起来、宽回来再出现。
- 目标窗口跟随（`x11_layer.front_window`）：取 EWMH 堆叠顺序 `_NET_CLIENT_LIST_STACKING` 里最上面的**普通窗口**，排除桌面/面板/通知/自己的窗口，以及**已最小化**（`_NET_WM_STATE_HIDDEN`）和**桌面挂件**（`_NET_WM_STATE_SKIP_TASKBAR`，便签之类不占任务栏的）的窗口；探测在后台线程里跑，主线程不阻塞。
- **窗口顶到屏幕上沿（最大化/全屏）时按“没有窗台”处理**：草坪铺回任务栏上沿，猫从旧窗沿自由落体掉下去，落地再自己找路。
- **稳定 3 秒才换位**：切窗口、拖窗口、开关窗口都会让候选目标连变好几次，候选只记账不搬动，连续稳定 `SETTLE_SECONDS`（默认 3s）才把草坪挪过去；猫正在攀爬时不换目标，爬完重新计时。
- **没有窗口时铺在任务栏上沿**：目标退化成一条假窗台（`kind="floor"`），地面线取 `_NET_WORKAREA`（整屏扣掉任务栏）的底边 —— 草坪浮在任务栏上面、把任务栏完整让出来，宽度等于可用区宽度，猫在草地中间活动；此时不进入攀爬链（地上没有竖边可爬）。
- 窗口吸附在目标窗口上沿；猫可被鼠标拎起、放下、摔落并回到窗台。**拎着快速晃**会切到 8 档摆姿（`swing`，朝甩的方向镜像），**松手够快就甩出去**（`flung`）：自由飞行、撞墙反弹、**整只猫绕重心翻滚**（角速度随出手横向速度、约 0.7 圈/次，落地摆正），落地弹一下再站稳。

## 配置文件

`~/.config/window-gardener/config.ini`（原版是 `%APPDATA%\窗口园丁\config.ini`）：

```ini
[size]
cat   = 1.0     ; 猫的缩放
lawn  = 100     ; 草坪密度（百分比）
plant = 100     ; 花朵大小（百分比，70~260）

[flowers]
plan  = 62:0:2 188:1:2   ; 自己种的花圃：u(千分比):物种:长势，空=按宽度自动铺
```

- 每次写配置前会把上一版拷成 `config.ini.bak`（原版 §“保存留 .bak”）。
- 花单里的 `u` 是“占草坪宽度的比例”，所以窗口变宽变窄花不会乱跑；`物种` 是 0~7，`长势` 0~2。
- 拔光之后这一段自动清空，回到按宽度自动铺。

## 交互

- 右键**猫**：暂停 / 继续、重置当前窗口的花朵、种一朵花（8 个品种）、退出；**桌面不再有任何常驻工具条**。
- 右键**花**：显示这是第几朵、什么品种、什么长势，可换品种或拔掉；再往下是“在草坪中间种一株…”。
- 左键拖猫：拎起来；快速晃动是甩；松手丢下会摔一跤再自己爬回窗台。
- 热键：`Ctrl+Alt+P` 暂停、`Ctrl+Alt+Q` 退出；xinput 原始按键 + Tk 绑定双路。热键注册受 WM 影响，部分组合可能被系统占用，必要时换用 `Ctrl+Alt+Shift+` 前缀。
- 可选桌面快捷方式：见下节。

## 桌面快捷方式（可选）

`run.sh` 本身就能启动；想从桌面或应用菜单点开，可以自己建一个 `.desktop`：

```ini
[Desktop Entry]
Type=Application
Name=窗口园丁
Exec=/绝对路径/port-linux/run.sh
Path=/绝对路径/port-linux
Icon=/绝对路径/port-linux/assets/window-gardener.png
Terminal=false
Categories=Utility;
```

放到 `~/Desktop/` 时，GNOME 系桌面还要标一下“可信”才会当程序运行：

```bash
chmod +x ~/Desktop/窗口园丁.desktop
gio set ~/Desktop/窗口园丁.desktop metadata::trusted true
```

放到 `~/.local/share/applications/` 则直接进应用菜单，不用额外授权。

**为什么 Exec 不直接写 `python3 main.py`**：桌面会话的 `PATH` 未必指向装了 tkinter + Pillow 的那个解释器。`run.sh` 会依次试 `$WINDOW_GARDENER_PYTHON` → `/usr/bin/python3` → `python3.13…python3`，取第一个能 `import tkinter, PIL` 的。启动失败的原因写在 `~/.cache/window-gardener/launch.log`（`Terminal=false`，没有终端可看）。

图标由 `build_icon.py` 生成（`assets/window-gardener.png`，256×256，猫取自 `art/sprites/idle`），需要 Pillow ≥ 8.2（用到 `rounded_rectangle`）；生成一次即可，运行时不需要。

### 老版本 Pillow 的兼容点

Pillow 9.1 起把 `Image.LANCZOS`、`Image.FLIP_LEFT_RIGHT` 收进了 `Resampling` / `Transpose` 枚举，系统自带的 5.4 只有模块级常量。`pet_core.py` 开头做了探测：

```python
_RESAMPLING = getattr(Image, "Resampling", Image)
_TRANSPOSE = getattr(Image, "Transpose", Image)
LANCZOS = _RESAMPLING.LANCZOS
FLIP_LEFT_RIGHT = _TRANSPOSE.FLIP_LEFT_RIGHT
```

## 平台替换对照

| Windows 原实现 | 本移植 |
|---|---|
| `WS_EX_LAYERED` + `UpdateLayeredWindow` | **depth=32 的 ARGB 窗口**（`x11_argb.py`）：预乘 alpha + `XPutImage` |
| `WM_NCHITTEST` 返回 `HTTRANSPARENT` | `SHAPE_INPUT` 按 alpha 设输入区域；草坪窗输入区域置空 |
| `EnumWindows` + `GetWindowRect` | `_NET_CLIENT_LIST_STACKING` 取栈顶 + `xdotool getwindowgeometry` 取矩形 |
| `DwmGetWindowAttribute(EXTENDED_FRAME_BOUNDS)` | 无等价实现，直接用 xdotool 外框 |
| `Shell_TrayWnd` 定位托盘 | 不做托盘、不做状态栏：只有右键菜单 + 全局热键 |
| 托盘「显示/隐藏宠物」 | 未移植：没有可见的工具栏之后，隐藏了就没有地方点回来（详见限制 1） |
| `RegisterHotKey` | `xinput test-xi2` 原始按键 + Tk 绑定兜底 |
| `GetPrivateProfileStringW` | `configparser` + XDG 路径 |
| `CreateMutexW` 单实例 | `run.sh` 里的 `flock` 文件锁（普通终端直接 `python3 main.py` 不受限） |
| `stb_image` + `windres` | Pillow 解码，直接换算成预乘 BGRA 送 ARGB 窗口 |

> **为什么不用 Tk + XShape**：XWayland 只把 `XShape` 翻译成 Wayland 的输入区域，
> 合成器并不会裁剪画面。透明像素依然显示 Canvas 的黑底，桌面上就是一个大黑框。
> 换成 depth=32 的 ARGB 窗口后，alpha 由合成器直接混合，黑框消失；
> 输入穿透改由 `SHAPE_INPUT` 单独负责，两者互不干扰。

## 三个体验问题的根因与修法

| 现象 | 根因 | 修法 |
|---|---|---|
| 猫周围一大块黑框 | XWayland 只把 `XShape` 当输入区域，合成器不裁剪画面 | 改用 depth=32 ARGB 窗口，黑框像素从 83% 降到 0.3% |
| 完全看不到草坪/花 | `input_transparent()` 把窗台 window 的 bounding 形状整体移到 (-10000,-10000)，窗口连显示都没了；`GARDEN_H` 又只有 26px，比 28px 的植物还矮，花被裁掉 | 删掉移屏逻辑，改 `SHAPE_INPUT` 置空；画布加高到 40px，草地画在底部 6px、植物立在草地线上 |
| 跳帧 / 重影 | 后台事件线程直接调 Tk 的 `after()`（Tcl 非线程安全），主循环被卡死；窗口枚举每个窗口起 4 个 xdotool 进程，单次 330ms 阻塞；`composite()` 每 tick 重合成 | 事件改线程安全队列由主线程消费；xdotool 合并成两次批量调用（330ms→100ms）；先算帧 key 再合成。空闲 CPU 14.8% → 3.9% |

## 草坪摆在哪：三条规则

| 情形 | 草坪位置 |
|---|---|
| 桌面上有窗口 | 贴着**最前置窗口**的上沿，宽度与那扇窗等宽，左边缘对齐窗口左边 |
| 桌面上没有窗口 | **浮在任务栏上沿**，横贯可用区；任务栏与上面一排图标完全不被遮挡 |
| 目标刚变过 | 原地不动，等候选目标连续稳定 3 秒才搬过去 |

“最前置”取的是 EWMH 堆叠顺序栈顶那扇可用的普通窗口，桌面（`_NET_WM_WINDOW_TYPE_DESKTOP`）、
面板/Dock、通知、菜单、小于 120×60 的窗口，以及本程序自己的窗口都跳过。

3 秒门槛是为了解决“切窗口时草坪乱窜”：`windowactivate` 一次会触发好几轮堆叠变化，
中间还会路过桌面和目标窗的 `ConfigureNotify`，不设门槛就会看到草坪在屏幕上弹来弹去。
时间在 `main.py` 顶部：

```python
SETTLE_SECONDS = 3.0
```

想让跟随更灵敏就调小，想更稳就调大。攀爬期间不换目标（避免窗台从猫脚下被抽走），
爬完重新计时。

## 运行

```bash
cd port-linux
bash run.sh
```

也可以直接 `python3 main.py`（跳过单例保护和解释器探测）。

排障时打开调试日志（目标切换、鼠标事件、热键、X 错误）：

```bash
WG_DEBUG=1 python3 main.py        # 写 ~/.cache/window-gardener/debug.log
```

没有窗口可站时草坪会铺到桌面最下方，猫继续在草地上活动。

自检（ARGB 窗口与输入穿透、花园布局与 8 物种、攀爬链、地面模式与任务栏上沿、摔落落地、
3 秒切换门槛、生长规则、三套浇水、花圃计划、抓蝴蝶、甩飞）：

```bash
python3 verify.py
```

## 已知限制（与 Windows 原版的差距）

1. **无系统托盘图标，也没有状态栏**：托盘要接 StatusNotifierItem，Python 侧需要 `python3-dbus`/`pydbus` 绑定（多数国产化终端默认没装），因此改成只有右键菜单 + 热键，桌面上不留任何常驻控件。原来的「最小化（隐藏猫与草坪）」随之取消——隐藏之后没有任何可见入口能点回来，属于单向陷阱；需要的话可以只留 `Ctrl+Alt+M` 热键版本。
2. **热键不稳定**：`XGrabKey` 在 XWayland 下收不到事件；xinput 原始按键流时有时无（部分组合被 WM 占用），Tk 绑定作为兜底。换组合键即可，逻辑不用改。
3. **窗口几何较粗糙**：xdotool 给的是 X11 外框，没有 DWM 那种“可见外框”，也没有 cloak 判定。
4. **渲染**：已改用 ARGB 窗口，屏幕上的像素就是合成结果（猫/草坪周围黑框实测 < 1% 像素）。
5. **攀爬中窗口移动不重规划**：原版每 200ms 用最新矩形复核贴边位置（`g_climbReplanAt`），本原型攀爬期间锁定目标窗口，窗口被拖动时不会中途换边。
6. **自动更新未移植**：原版 v1.1 用 WinHTTP 拉 GitHub Release、退出后换件；Linux 这边没有“单个 exe 换件”这回事（Python 目录 + 系统解释器），硬做只会把用户目录写坏。需要更新时按 `git`/压缩包手动替换本目录即可。
7. **甩飞的旋转只做了“轻量版”**：原版按角速度整合、带钟摆/角动量（`g_rotMode`/`BuildRotCanvas`）；这里是按出手横向速度给一个 ±430°/s 的角速度、随时间衰减，整只猫绕**重心**转，落地立刻摆正。一次满速甩飞大约转 0.7~0.8 圈，够“被甩出去”的观感，但没有原版那种边转边摆的二次运动。猫的画布因此从 142×64 加高到 142×100（上下各 18px 留白，`ArtStore.cat_pad`），旋转到任何角度都不会被窗口裁掉。
8. **眼神跟随未移植**：原版把眼白/瞳孔按几何重画一遍、让瞳孔盯着鼠标（`DrawGaze`，含逐帧眼睛坐标表），代价是一整套手工标定的帧数据；移植版瞳孔固定。
9. **花朵命中是“轮廓 + 2px 膨胀”，不是全局钩子**：原版用低级鼠标钩子做像素级命中（`PlantHitScreen`），哪里都能截；这里靠 `SHAPE_INPUT` 把输入区域裁成植株轮廓（alpha 抠形后 `MaxFilter(5)` 外扩 2px，嫩芽细茎也点得中），花与花之间、花旁边的空白会真正穿透到下层窗口，点到才算点到。差别在于：鼠标必须先落在轮廓上窗口才收得到消息，原版那种“先截获再判定”在这里做不到。
10. **未做 DPI 自适应**：固定 96 DPI 基准；高缩放屏需要手工调整 `CAT_H`。
11. **Wayland 原生不支持**：本原型走 XWayland；纯 Wayland 需要 GTK4/wayland-client 重写窗口层。

## v1.1 同步明细

上游 `buyicxp/window-gardener` 从 v1.0（`0f70990`，本原型移植时用的那一版）到
v1.1.0（`a9a7476`）的增量，按下表落到本目录：

| 上游改动 | 落地位置 | 状态 |
|---|---|---|
| 新增 8 种植物（`plants/p10..p24`，共 24 张） | `art/plants/` + `pet_core.ArtStore` | 已同步 |
| 新增动作素材：`swat/pounce/reach/jump/stalk`（抓蝴蝶）、`tailcan/pee`（浇水 2/3）、`swing/flung`（拎着甩/甩飞）、`bfly/`（4 种蝴蝶） | `art/` + `pet_core.ACTIONS` | 已同步 |
| 花园：8 物种表、`kStartStage`、按进程/窗口挑招牌物种 | `species_for_class()` + `Garden.layout()` | 已同步（进程名→`WM_CLASS`） |
| 生长改成“水够才长、95 秒一级”，渴线 0.30 / 蔫线 0.15 | `Garden.tick()` / `DRY_SECONDS` / `GROW_SECONDS` | 已同步 |
| 三套浇水动作轮换 | `Pet._pick_water()` + `WATER_SPOUT` 站位 | 已同步 |
| 花开引蝶、蝴蝶绕花飞、被猫吓到窜一下、待够飞走 | `Butterfly` + `App.update_butterfly()`（独立 ARGB 小窗） | 已同步 |
| 鼠标当飞虫：盯梢→挥爪/前扑/立起/跳抓，扑出去是真位移，停住 2.6 秒失去兴趣 | `Pet._bug_zone/_start_catch/_tick_catch` + `App.butterfly_bug()` | 已同步 |
| 自己种花/拔花 + 花单 `[flowers] plan` 持久化 + 拔一朵不重排 + 写前留 `.bak` | `Garden.plant_at/remove_at/load_plan` + 右键菜单 | 已同步（`slots` 12 槽手选未做，用 plan 里的物种代替） |
| 花朵大小上限 1.7→2.6 倍 | `[size] plant` 70~260，`ArtStore(plant_scale=)` | 已同步 |
| 窗口顶到屏幕上沿 → 按“地面没了”处理，猫掉下去 | `App.probe_target()` + `commit_target(animate=)` | 已同步 |
| 花园模式切换淡入、`g_gardenFadeK` | — | 未移植（纯视觉过渡） |
| 自动更新（Release 检查 + 退出换件） | — | 未移植（见限制 6） |
| 瞳孔跟随鼠标（`DrawGaze`） | — | 未移植（见限制 8） |
| 拖拽旋转物理（`g_rotMode`） | `Pet.start_throw/tick_throw/composite`（抛物线 + 弹跳 + 绕重心翻滚） | 轻量移植（见限制 7） |

## 继续改造建议

- 若要做正式交付：用 GTK3/Qt 重写窗口层，接 ARGB visual 或 layer shell；EWMH 监听已完成，可进一步去掉兜底轮询。
- 托盘改 StatusNotifierItem（需装 `python3-dbus` 或用 C/Vala 实现），热键改 `keybinder`/portal 全局快捷键。
- 攀爬链加回每 200ms 窗口矩形复核，并处理窗口在攀爬途中被拖走/关闭的情况。
- 把 `pet_core.py` 剩余动作（如独立 `climb`/`dangle`/`hold`）补齐。
- 用 CMake/ Meson 打包；若保留 C++ 路线则需先解决 aarch64 上的 g++ 与 GTK 开发包安装。
