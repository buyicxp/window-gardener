# Linux 移植 · 代码变更材料

配套文档：[`PORTING.md`](PORTING.md)（背景、思路、实现说明）。本文件面向 review：变更范围、文件清单、接口与常量、关键片段、资源与配置、回滚方式。

---

## 1. 变更范围

| 项 | 内容 |
|---|---|
| 变更性质 | **纯新增**：新增 `port-linux/` 目录；`src/`、`art/`、`docs/`、根 `README.md`、`LICENSE` 未改动，删除 0 个文件 |
| 既有文件改动 | 仅根 `.gitignore` 追加两条：`__pycache__/`、`*.pyc`（避免把带本机绝对路径的 `.pyc` 提交进来） |
| 新增文件 | 10 个代码/脚本 + 3 个文档 + 1 个可选图标（见 §2） |
| 代码量 | 3607 行（含自检与构建脚本），其中运行时代码约 3100 行 |
| 第三方库 | **无新增**。只用 Pillow（上游素材本就是 PNG，Windows 版用 `stb_image` 解码）与标准库 |
| 系统命令 | `xdotool`、`xprop`、`xinput`（发行版自带包，缺失时降级见 §7） |
| 网络 / 权限 | 无网络请求、无遥测、不请求 root；运行时只写 `~/.config/window-gardener/` 与 `~/.cache/window-gardener/` |

---

## 2. 文件清单

| 文件 | 行数 | 提交 | 说明 |
|---|---:|---|---|
| `main.py` | 759 | ✓ | 入口。`App` 负责主循环、目标跟随、右键菜单、配置读写、蝴蝶调度 |
| `pet_core.py` | 1097 | ✓ | 素材加载与状态机。`ArtStore` / `Plant` / `Garden` / `Butterfly` / `Pet` |
| `climb.py` | 282 | ✓ | 攀爬链。`ClimbController`，7 阶段几何，不依赖 X |
| `x11_argb.py` | 357 | ✓ | ARGB 窗口、输入形状、事件泵 |
| `x11_layer.py` | 307 | ✓ | 窗口枚举、工作区、几何查询 |
| `x11_events.py` | 247 | ✓ | EWMH 事件监听、全局热键、X 错误兜底 |
| `wg_debug.py` | 39 | ✓ | `WG_DEBUG` 开关的调试日志（XDG 缓存目录） |
| `verify.py` | 377 | ✓ | 76 条断言的自检，不进入主循环 |
| `build_icon.py` | 95 | ✓ | 生成 256×256 图标，一次性脚本 |
| `run.sh` | 47 | ✓ | 解释器探测 + `flock` 单实例 + 启动 |
| `README.md` | — | ✓ | 使用说明与限制（面向使用者） |
| `PORTING.md` | — | ✓ | 移植说明（面向移植者） |
| `assets/window-gardener.png` | — | ✗ | 图标产物。**注意**：根 `.gitignore` 的 `assets/` 会忽略它；可加 `!port-linux/assets/` 或运行时用 `build_icon.py` 重新生成 |

---

## 3. 模块接口

### 3.1 `x11_argb.ArgbWindow` —— 逐像素透明窗口

| 成员 | 签名 | 说明 |
|---|---|---|
| `__init__` | `(width, height, x=0, y=0, name="argb", interactive=True)` | `override_redirect` 窗口，depth=32 |
| `show` / `hide` | `()` | `XMapRaised` / `XUnmapWindow`（隐藏保留资源） |
| `paint` | `(rgba: Image)` | 预乘 alpha → BGRA → `XPutImage`；尺寸变化时自动 `XResizeWindow` |
| `set_input_from_alpha` | `(rgba, threshold=24)` | 按 alpha 设 `SHAPE_INPUT`，透明处点击穿透 |
| `clear_input` | `()` | 输入形状置空 = 整窗穿透（草坪、蝴蝶窗） |
| `move` / `raise_` / `destroy` | `(x, y)` / `()` / `()` | 几何与生命周期 |

### 3.2 `x11_layer` —— 窗口与环境

| 函数 | 返回 | 说明 |
|---|---|---|
| `front_window(exclude_pids, exclude_wids, min_width=120, min_height=60)` | `WindowInfo \| None` | 栈顶向下找第一扇普通窗口；无则 `None`（→ 地面模式） |
| `window_detail(wid)` | `WindowInfo \| None` | 几何 + 标题 + `WM_CLASS` + 类型 + `_NET_WM_STATE` + pid（2 次子进程） |
| `workarea()` | `(x, y, w, h)` | `_NET_WORKAREA` 按当前虚拟桌面取四元组；失败退回整屏 |
| `display_geometry()` | `(w, h)` | `xdotool getdisplaygeometry` |
| `stacking_order()` / `active_window()` | `list[int]` / `int` | EWMH 栈序 / 聚焦窗 |

`WindowInfo` 字段：`wid, x, y, width, height, title, wm_class="", wm_type="", pid=0, wm_state=""`。

### 3.3 `x11_events.XMonitor` —— 事件与热键

| 成员 | 说明 |
|---|---|
| `__init__(dispatch)` | 订阅 root 的 `PropertyChange/SubstructureNotify/StructureNotify` |
| `watch_window(wid)` | 对目标窗追加 `PropertyChange/StructureNotify`（拖动、改大小即时感知） |
| `grab_hotkey(keysym, name)` | 只登记名字，实际匹配走 xinput `RawKeyPress` |
| `start` / `stop` | 两条后台线程（事件 / 按键） |

`dispatch(kind, payload)` 的 `kind`：`"windows_changed"` / `"hotkey"`（payload 为 `"pause"` / `"quit"`）。

### 3.4 `pet_core` —— 状态机与花圃

| 对象 | 关键成员 | 说明 |
|---|---|---|
| `ArtStore` | `frames`, `frames_mirror`, `plants`, `butterflies`, `cat_w/cat_h`, `cat_pad`, `plant_h`, `garden_h` | 素材只在启动时加载与缩放一次 |
| `Garden` | `layout(width, species=None)`、`tick(dt)`、`image(width)`、`hit_mask(width)`、`plant_at_point()`、`plant_at()` / `remove_at()`、`plan_text()` / `load_plan()` | 植株位置存比例 `u`，不存像素 |
| `Butterfly` | `tick(dt, now, cat_cx, cat_top)`、`image(art)` | 绕花悬停、受惊窜、被抓淡出 |
| `Pet` | `tick(dt, target, pointer, paused, bug=None, now=None, bug_real=False)`、`set_action()`、`composite()`、`start_throw()` / `tick_throw()` | 状态机主入口；`composite()` 返回 `(RGB, RGBA)` |
| `ClimbController` | `begin_return(now)`、`tick(dt, pet, target, now, screen_w)`、`busy` / `active` | 攀爬期间由 `main` 优先驱动，状态机让位 |

`Pet.composite()` 返回的 RGBA 同时用于显示（alpha 混合）与输入形状（`set_input_from_alpha`），两者同源，不会出现"看得见但点不到"。

---

## 4. 数据结构与常量

### 4.1 动作表（对应 `main.cpp` 的 `kDefs`）

22 组 / 103 帧。v1.1 新增的 9 组用 **粗体**：

| 动作 | 目录 | 帧时长 | 帧数 | 用途 |
|---|---|---:|---:|---|
| `idle` | `sprites/idle` | 0.20 | 4 | 待机 |
| `crawl` | `sprites/crawl` | 0.15 | 4 | 走动 / 小跑 |
| `water` | `sprites/water` | 0.25 | 6 | 浇水 1（水壶） |
| `tend` | `sprites/tend` | 0.19 | 4 | 松土 / 摸花 |
| `rest` | `moves/rest` | 0.34 | 2 | 休息 |
| `sleep` | `moves/sleep` | 0.42 | 4 | 睡觉 |
| `pet1` / `pet2` | `moves/pet1` / `moves/pet2` | 0.17 | 3 / 3 | 被抚摸（两组轮换） |
| `fall` | `moves/fall` | 0.095 | 3 | 摔落 |
| `land` | `moves/land` | 0.11 | 3 | 落地 |
| `wall` | `moves/climb` | 0.08 | 12 | 贴框倒手爬升 |
| `ledge` | `moves/ledge` | 0.16 | 6 | 挂角翻上沿 |
| `leap` | `moves/leap` | 0.20 | 3 | 起跳抓下角 |
| **`swat`** | `moves/swat` | 0.15 | 4 | 抓蝴蝶：站着挥爪 |
| **`pounce`** | `moves/pounce` | 0.165 | 5 | 抓蝴蝶：前扑合抱 |
| **`reach`** | `moves/reach` | 0.18 | 5 | 抓蝴蝶：立起上抓 |
| **`jump`** | `moves/jump` | 0.135 | 7 | 抓蝴蝶：蹬地跳 |
| **`stalk`** | `moves/stalk` | 0.20 | 4 | 盯梢：压低身子 |
| **`tailcan`** | `moves/tailcan` | 0.30 | 5 | 浇水 2（尾巴卷壶） |
| **`pee`** | `moves/pee` | 0.375 | 4 | 浇水 3（抬后腿） |
| **`swing`** | `moves/swing` | 0.13 | 8 | 被拎着快速晃 |
| **`flung`** | `moves/flung` | 0.09 | 4 | 甩飞 |

镜像帧集合 `MIRRORED`：`leap, wall, ledge, swat, pounce, reach, jump, stalk, tend, swing, flung`（朝左时整幅翻转）。

### 4.2 玩法常量

```python
THIRST, WILT = 0.30, 0.18      # 渴线 / 打蔫线
DRY_SECONDS = 150.0            # 一株从浇满到喝干
GROW_SECONDS = 95.0            # 水够时，长一级要多久
PAD, MIN_GAP = 24, 46.0        # 花圃左右留白 / 最小株距
CATCH_CAP   = {"swat": 0.50, "pounce": 1.10, "reach": 0.60, "jump": 2.10}  # 猫宽倍数
CATCH_REACH = {"swat": 0.30, "pounce": 0.42, "reach": 0.16, "jump": 0.55}
WATER_SPOUT = {"water": (0.89, 0.28), "tailcan": (0.91, 0.17), "pee": (0.87, 0.16)}
```

### 4.3 配置

```ini
[size]
cat = 1.0        ; 猫的缩放
lawn = 100       ; 草坪密度（百分比）
plant = 100      ; 花朵大小（百分比，夹在 70~260）

[flowers]
plan = 62:0:2 188:1:2    ; u(千分比):物种(0~7):长势(0~2)；空 = 按宽度自动铺
```

写盘前把上一版复制成 `config.ini.bak`（`main.save_config`）。

---

## 5. 关键实现片段

### 5.1 预乘 alpha 与位图打包（`x11_argb.py`）

```python
def _premultiplied_bgra(rgba: Image.Image) -> bytes:
    r, g, b, a = rgba.split()
    alpha_rgb = Image.merge("RGB", (a, a, a))
    pre = ImageChops.multiply(Image.merge("RGB", (r, g, b)), alpha_rgb)
    return Image.merge("RGBA", (*pre.split(), a)).tobytes("raw", "BGRA")
```

```python
_REVERSED = bytes(int(f"{byte:08b}"[::-1], 2) for byte in range(256))

padded = ((w + 31) // 32) * 32
packed = alpha.point(lambda v: 255 if v > threshold else 0).convert("1").tobytes()
bits = bytearray((padded // 8) * h)
for y in range(h):
    src = packed[y * row_bytes:(y + 1) * row_bytes]
    for i, byte in enumerate(src):
        bits[y * stride + i] = _REVERSED[byte]
```

### 5.2 窗口过滤（`x11_layer._usable`）

```python
if info.pid and info.pid in skip_pids:      return False
if "_NET_WM_STATE_HIDDEN" in info.wm_state: return False   # 最小化仍在栈里
if "_NET_WM_STATE_SKIP_TASKBAR" in info.wm_state: return False  # 桌面挂件
if info.width < min_width or info.height < min_height: return False
if any(kind in info.wm_type for kind in _SKIP_TYPES): return False
return not any(hint in info.wm_class.lower() for hint in _SKIP_CLASS)
```

### 5.3 稳定门槛（`main.App.poll_target`）

```python
sig = cand.signature                       # (kind, wid, x, y, width)
if sig != self._pending_sig:
    self._pending_sig, self._pending, self._pending_since = sig, cand, now
    if cand.wid:
        self.monitor.watch_window(cand.wid)
    if force:
        self.commit_target(cand, animate=False)
    return
if self.target is not None and sig == self.target.signature:
    return
if self.pet.climb.busy:                    # 猫正在爬，别抽走窗台
    self._pending_since = now
    return
if force or now - self._pending_since >= SETTLE_SECONDS:
    self.commit_target(cand, animate=not force)
```

### 5.4 地面几何（`main.App`）

```python
@property
def ground(self) -> int:
    return self.workarea[1] + self.workarea[3]      # 可用区底边 = 任务栏上沿

def floor_target(self) -> Target:
    wx, _wy, ww, _wh = self.workarea
    info = SimpleNamespace(wid=0, x=wx, y=self.ground - 6, width=ww, height=6,
                           title="桌面", wm_class="desktop")
    return Target(info, self.garden, kind="floor")
```

### 5.5 爪尖量测（`pet_core.ArtStore._top_paw_drop`）

```python
x0 = max(0, w - max(6, w // 8))          # 只看右侧 1/8
for x in range(x0, w):
    run = 0
    for y in range(h):
        r, g, b, a = px[x, y]
        dark = a > 8 and r <= 96 and g <= 96 and b <= 96
        run = run + 1 if dark else 0
        if run >= 8:                      # 连续 8px 才算"爪子"，排除帽檐细描边
            top = min(top, y - 7)
            break
```

### 5.6 生长与浇水（`pet_core.Garden.tick`）

```python
plant.water = max(0.0, plant.water - dt / DRY_SECONDS)
plant.wilted = plant.water < WILT
if plant.water > THIRST and plant.stage < STAGES - 1:
    plant.grow += dt / GROW_SECONDS
    if plant.grow >= 1.0:
        plant.grow = 0.0
        plant.stage += 1
        plant.pop = 1.0                   # 长出来时弹一下
```

### 5.7 命中遮罩（`pet_core.Garden`）

```python
solid = art.getchannel("A").point(lambda v: 255 if v > 40 else 0)
mask = solid.filter(ImageFilter.MaxFilter(5))      # 5×5 方核 = 向外涨 2px，嫩芽细茎也点得中
```

`hit_mask()` 用它拼 `SHAPE_INPUT`，`plant_at_point()` 用同一份遮罩判像素——"能点到"和"算点中"口径一致。

### 5.8 翻滚（`pet_core.Pet`）

```python
k = max(-1.0, min(1.0, vx / 1000.0))
self.spin_v = 0.0 if abs(k) < 0.12 else k * 430.0     # 度/秒
...
self.spin += self.spin_v * dt
self.spin_v *= max(0.0, 1.0 - 1.4 * dt)
```

```python
# composite()：画布比猫高 cat_pad*2 且上下对称，旋转围绕画布中心（= 猫的重心）
canvas = canvas.rotate(-self.spin, resample=BICUBIC,
                       center=(self.art.cat_w / 2.0, self.art.cat_win_h / 2.0))
```

`cat_pad` 由 `flung` 帧 45° 外接框反推：

```python
_diag = max((im.width + im.height) / 1.4142 for im in self.frames["flung"])
self.cat_pad = max(6, int(math.ceil((_diag - CAT_H) / 2.0)) + 2)   # → 18
```

---

## 6. 资源与配置变更

### 6.1 素材读取范围

只读仓库根的 `art/`，不复制、不改名：

| 目录 | 被读取 | 说明 |
|---|---|---|
| `art/sprites/{idle,crawl,water,tend}` | ✓ | 4 组 18 帧 |
| `art/moves/{rest,sleep,pet1,pet2,fall,land,climb,ledge,leap,swat,pounce,reach,jump,stalk,tailcan,pee,swing,flung}` | ✓ | 18 组 85 帧 |
| `art/plants/p1..p24` | ✓ | 8 种 × 3 阶段 |
| `art/bfly/f01..f04` | ✓ | 4 种花纹 |
| `art/sprites/{climb,dangle,drop,hold}`、`moves/{climb_old4,climb_wall5}` | ✗ | 上游历史素材，本移植未使用 |

v1.1 相对 v1.0 新增、且已被本移植使用的素材：`bfly/` 4 张、`moves/{swat,pounce,reach,jump,stalk,tailcan,pee,swing,flung}` 50 张、`plants/p10..p24` 15 张。

### 6.2 运行时写入点

| 路径 | 内容 | 何时 |
|---|---|---|
| `~/.config/window-gardener/config.ini` | 缩放与花单 | 种/拔花、改品种、重置 |
| `~/.config/window-gardener/config.ini.bak` | 上一版配置 | 每次写盘前 |
| `~/.cache/window-gardener/launch.log` | 启动与解释器错误 | `run.sh` |
| `~/.cache/window-gardener/instance.lock` | `flock` 锁文件 | `run.sh` |
| `~/.cache/window-gardener/debug.log` | 调试日志（默认关闭） | `WG_DEBUG=1` 时 |

---

## 7. 验证与回滚

### 7.1 验证

```bash
cd port-linux
python3 verify.py        # 76 条断言；需要 X 会话，会临时建 ARGB 窗口，跑完退出
bash run.sh              # 实机启动
```

已在两种解释器上通过：系统 python3 + Pillow 5.4、python3.13 + Pillow 13。

### 7.2 降级行为

| 缺失 | 行为 |
|---|---|
| `xdotool` | 窗口几何取不到 → 一直处于地面模式 |
| `xprop` | 读不到 EWMH → 同上 |
| `xinput` | 全局热键失效，右键菜单仍可用 |
| 32 位 ARGB visual | 启动时报 `X server 不提供 32 位 ARGB visual` 并退出（不静默降级成黑框） |
| 动作素材缺失 | `_load_frames` 返回全透明帧 → 猫在该动作里消失；`verify.py` 有断言拦截 |

### 7.3 回滚

删除 `port-linux/` 即可：没有修改运行逻辑相关的既有文件，没有注册服务、没有写注册表/系统目录，也没有后台常驻进程（`quit()` 会停止三条线程并销毁 3 个窗口）。残留只有上面 §6.2 的配置与缓存，删掉 `~/.config/window-gardener`、`~/.cache/window-gardener` 就干净了。

### 7.4 上游符号对照

| `src/main.cpp` | 本移植 |
|---|---|
| `kDefs` / `A_*` 动作表 | `pet_core.ACTIONS` / `Pet.set_action()` |
| `Tick()` 主状态机 | `Pet.tick()` + `App.tick()` |
| `A_WALL` 12 帧循环 | `climb._tick_wall()` |
| `g_wallTopPawDrop` | `ArtStore._top_paw_drop()` |
| `A_LEDGE` 的 `kDrop` 6 段 | `climb.K_DROP` + `_tick_ledge()` |
| `Garden` / `kFlowerName` | `Garden` / `FLOWER_NAMES` |
| `ThirstiestPlant` | `Garden.thirsty()` + `Pet.tick()` 的"最近优先" |
| `RealBfly` | `Butterfly` + `App.update_butterfly()` |
| `PlantHitScreen` | `Garden.hit_mask()` + `plant_at_point()` |
| `g_rotMode` / `BuildRotCanvas` | `Pet.spin/spin_v` + `composite()` 的 rotate（轻量版） |
| `DrawGaze` | 未移植 |
| `UpdateLayeredWindow` | `ArgbWindow.paint()` |
| `WM_NCHITTEST` | `ArgbWindow.set_input_from_alpha()` / `clear_input()` |
| `EnumWindows` + `GetWindowRect` | `x11_layer.front_window()` |
| `SPI_GETWORKAREA` | `x11_layer.workarea()` |
| `RegisterHotKey` | `x11_events.XMonitor` |
| `GetPrivateProfileStringW` | `main.load_config/save_config` |
| `CreateMutexW` | `run.sh` 的 `flock` |
