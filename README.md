[**⬇ 下载免安装版 v1.1（约 9.8 MB，解压都不用，双击就跑）**](https://github.com/buyicxp/window-gardener/releases/latest)

# 窗口园丁 · 小猫园丁

一只戴草帽的黑猫住在你窗口的上沿，顺手替你照看一排窗台小花。

纯平涂 2D 卡通（不要 3D、不写实），**单个 exe 约 9.8 MB，静态链接、免安装、免运行库、普通权限即可**，双击就跑。

> 不在 Windows 上？有 **Linux / 统信 UOS 移植**（Python + X11，不需要编译），见 [port-linux/](port-linux/README.md)。

![爬墙](screenshots/02-climb.png)

## 它会做什么

- **吸附窗口**：贴到任意窗口的顶沿，多显示器、高 DPI 自适应；窗口被拖动、放大、最小化都会跟着走
- **窗台花园**：按窗口宽度自动长出一排花，分三阶段（嫩芽 → 半高 → 开花）
- **自己当花匠**：判断哪株渴了，走过去浇水（有浇水/水花动画）；顺手松土、偶尔坐下歇一会
- **只有浇过水才长**：水位掉到渴线以下就停住等你家长来浇，不会"种下去自己齐刷刷长"
- **一整条攀爬链**：摔落 → 落地 → 走回家 → 贴着窗边爬 → 翻上上沿，窗口一边动它一边跟，不会半路悬空
- **互动**：鼠标拎起来会蹬腿挣扎，放下会摔一跤，摸头会害羞；闲久了会趴下睡
- **没窗口时**待在任务栏托盘左边（右下角），不占桌面中间
- **点 × 只是藏起来的窗口**不会留下一片悬空的草坪

| 站在上沿 | 浇水 |
|---|---|
| ![上沿](screenshots/03-ledge.png) | ![浇水](screenshots/04-water.png) |

| 重置整片重新种 | 右键设置面板 |
|---|---|
| ![重置](screenshots/05-reset.png) | ![面板](screenshots/06-panel.png) |

![没有窗口时蹲在右下角](screenshots/07-tray.png)

## 编译

需要 [w64devkit](https://github.com/skeeto/w64devkit)（自带 g++ / windres，免安装）：

```powershell
pwsh -File src\build.ps1 -DevKit D:\tools\w64devkit\w64devkit
```

产物：`dist\窗口园丁.exe`。脚本会自动把 `art\` 里的原始帧铺成程序需要的动作目录、生成资源脚本、用 windres 把 144 个资源（植物三阶段 24 张 + 各动作帧 + 蝴蝶 + 图标）全部嵌进 exe，最后静态链接成一个文件。

## 用法

- 双击 `窗口园丁.exe`。首次运行会长在前台窗口的上沿；拖动它就能换窗台
- 右键小猫 → 设置面板：小猫大小 / 草坪浓密 / 花朵大小 / 重置当前窗口的花朵
- 配置文件：`%APPDATA%\窗口园丁\config.ini`（`cat` / `lawn` / `plant` 三个比例）
- 不接受开机自启（作者要的就是"想让它出来再双击"）

## 更新

**自动更新**：每次启动后台静默查一次 GitHub 最新版，有新版本就下好，托盘提示一句；**退出桌宠时自动换新，下次打开就是新版**。没网、连不上 GitHub、或者已经是最新版，就什么都不做，不弹窗不打扰。

更新不会碰你的存档：花圃位置、物种、尺寸都在 `%APPDATA%\窗口园丁\config.ini`，和 exe 不在一个目录。旧的 exe 会先留成 `窗口园丁.exe.old`，等新版跑满一分钟再删，出了问题还有得退。

> v1.0 的老版本本身没有更新器，需要手动下载一次 v1.1；从 v1.1 起才是自动更新。

## 目录

```
src/          程序本体（main.cpp 单文件 + 打包脚本）
art/          原始素材帧：sprites/(动作) plants/(三种植物) moves/(摔落 爬墙 翻沿 起跳 睡 被摸)
docs/         使用说明 · 技术接入说明（含每一处动作/几何/时序的踩坑记录）
screenshots/  README 用图
```

## 技术要点

- C++17 + Win32 + GDI，手写分层窗口（`WS_EX_LAYERED` + `UpdateLayeredWindow`），无任何 UI 框架
- PNG 解码只用头文件 `stb_image.h`，素材编译期用 `windres` 嵌进 exe，所以是真正的单文件
- 窗口几何用 `DwmGetWindowAttribute(DWMWA_EXTENDED_FRAME_BOUNDS)` 取"看得见的外框"，不用 `GetWindowRect`（后者带一圈不可见的阴影边距）
- 窗口"藏起来"（缩托盘 / `ShowWindow(SW_HIDE)` / 被 DWM cloak）都判定为没有窗台，不留悬空草坪
- 攀爬是"计划一次贴哪侧 → 走路中复核 → 爬升中每 200 ms 重新贴合"的三段式，避免边走边判导致镜像打架

更多踩坑细节见 `docs/技术接入说明.md`。

## 许可

MIT，见 `LICENSE`。素材随项目一起使用即可。
