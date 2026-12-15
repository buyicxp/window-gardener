// 窗口园丁 —— 桌面小黑猫园丁
// 单文件 C++ / Win32 实现：分层透明窗口 + 内嵌 PNG 素材 + DPI 自适应 + 拖拽
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <mmsystem.h>      // timeBeginPeriod：Win10 上把系统定时器精度提到 1ms，帧不会一跳一跳的
#include <winhttp.h>       // 自动更新：用系统自带的 WinHTTP 走 HTTPS，不额外依赖任何 DLL

#include <cmath>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <vector>
#include <string>
#include <algorithm>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"

#ifndef DWMWA_EXTENDED_FRAME_BOUNDS
#define DWMWA_EXTENDED_FRAME_BOUNDS 9
#endif
#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif

// ---------------------------------------------------------------------------
// 基础结构
// ---------------------------------------------------------------------------
struct Bitmap {
    int w = 0, h = 0;
    std::vector<unsigned char> px;   // BGRA，已预乘 alpha
};

enum Anchor { ANCHOR_BOTTOM = 0, ANCHOR_TOP = 1 };

struct ActionDef {
    const char* name;
    int baseId;        // 资源 ID 起始
    int frames;
    int frameMs;
    int anchor;
    bool loop;
};

static ActionDef kDefs[] = {
    { "idle",   1000, 4, 200, ANCHOR_BOTTOM, true  },
    { "crawl",  1100, 4, 150, ANCHOR_BOTTOM, true  },
    { "climb",  1200, 4, 110, ANCHOR_BOTTOM, false },
    { "tend",   1300, 4, 190, ANCHOR_BOTTOM, false },
    { "water",  1400, 6, 250, ANCHOR_BOTTOM, false },
    { "drop",   1500, 4, 110, ANCHOR_BOTTOM, false },
    { "dangle", 1600, 4, 120, ANCHOR_TOP,    true  },
    { "hold",   1700, 4, 120, ANCHOR_TOP,    true  },
    { "fall",   1800, 2,  95, ANCHOR_BOTTOM, true  },   // 空中下落：四肢乱蹬
    { "rest",   1900, 2, 340, ANCHOR_BOTTOM, true  },   // 坐下打盹：睁半眯 / 闭眼呼吸
    { "land",      0, 3,  95, ANCHOR_BOTTOM, false },   // 落地：压扁 → 半蹲弹起 → 站稳
    { "wall",   2100, 12, 80, ANCHOR_BOTTOM, true  },   // 把窗口外框当"绳子"抱着往上爬：6 个关键姿势 + 6 个补的动作，12 帧拉顺
    { "sleep",  2200, 4, 420, ANCHOR_BOTTOM, true  },   // 趴着睡：呼吸起伏
    { "pet1",   2300, 3, 170, ANCHOR_BOTTOM, true  },   // 被摸：坐着蹭头
    { "pet2",   2400, 3, 170, ANCHOR_BOTTOM, true  },   // 被摸：站着舒服得眯眼
    { "ledge",  2500, 6, 160, ANCHOR_BOTTOM, false },   // 翻上窗沿：挂住 → 撑起 → 撑肘 → 勾腿 → 趴上沿 → 蹲好
    { "leap",   2600, 3, 200, ANCHOR_BOTTOM, false },   // 起跳：蹲伏 → 蹬出 → 抓住窗下角
    { "swat",   2700, 4, 150, ANCHOR_BOTTOM, false },   // 抓蝴蝶：站起来抬爪 → 向侧前方一挥 → 收回
    { "pounce", 2800, 5, 165, ANCHOR_BOTTOM, false },   // 抓蝴蝶：压低蓄力 → 双爪前扑 → 胸前合抱 → 站回
    { "reach",  2900, 5, 180, ANCHOR_BOTTOM, false },   // 抓蝴蝶：抬头 → 立起 → 双爪举高扑空 → 落回
    { "jump",   3000, 7, 135, ANCHOR_BOTTOM, false },   // 抓蝴蝶：蹲伏 → 蹬地 → 蹿出伸展 → 立起 → 最高点双爪向上拍 → 合拢 → 落地（播放时整只猫走抛物线跳到虫子跟前）
    { "stalk",  3100, 4, 200, ANCHOR_BOTTOM, true  },   // 抓蝴蝶：压低身子、屁股轻扭，死死盯住那只"飞虫"
    { "tailcan",3400, 5, 300, ANCHOR_BOTTOM, false },   // 浇水2：尾巴卷着水壶把壶嘴压到花上（1500ms）
    { "pee",    3500, 4, 375, ANCHOR_BOTTOM, false },   // 浇水3：侧身抬后腿往花上浇（1500ms）
    { "swing",  3600, 4, 130, ANCHOR_TOP,    true  },   // 被拎着甩：悬垂 → 轻荡 → 偏出 35° → 四肢甩平（按角速度/摆角选帧）
    { "flung",  3700, 4,  90, ANCHOR_BOTTOM, true  },   // 甩出去：离手拉直 → 张开 → 蜷身翻 → 下坠伸腿
};
static const int kActionCount = sizeof(kDefs) / sizeof(kDefs[0]);
enum { A_IDLE = 0, A_CRAWL, A_CLIMB, A_TEND, A_WATER, A_DROP, A_DANGLE, A_HOLD, A_FALL, A_REST, A_LAND,
       A_WALL, A_SLEEP, A_PET1, A_PET2, A_LEDGE, A_LEAP, A_SWAT, A_POUNCE, A_REACH, A_JUMP, A_STALK,
       A_TCAN, A_PEE, A_SWING, A_FLUNG };

struct Action {
    ActionDef def;
    std::vector<Bitmap> raw;      // 原始（帽檐 200px）
    std::vector<Bitmap> scaled;   // 按当前 DPI 缩放后的
};

static std::vector<Action> g_actions;

// ---------------------------------------------------------------------------
// 调试日志（写 %TEMP%\yd.log，正式版可删）
// ---------------------------------------------------------------------------
static bool g_debug = false;      // 存在 %TEMP%\yd_debug 时才为 true（开发机用，交付版自动关闭）
static void Log(const char* fmt, ...) {
    char path[MAX_PATH];
    char tempPath[MAX_PATH] = { 0 };
    GetTempPathA(MAX_PATH, tempPath);
    // 只有存在 %TEMP%\yd_debug 时才写日志，正式使用不留垃圾文件
    char flag[MAX_PATH]; snprintf(flag, MAX_PATH, "%syd_debug", tempPath);
    g_debug = (GetFileAttributesA(flag) != INVALID_FILE_ATTRIBUTES);
    if (!g_debug) return;
    snprintf(path, MAX_PATH, "%syd.log", tempPath);
    FILE* f = fopen(path, "a");
    if (!f) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(f, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list ap; va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fprintf(f, "\n");
    fclose(f);
}

// ---------------------------------------------------------------------------
// 全局状态
// ---------------------------------------------------------------------------
static HINSTANCE g_hInst = nullptr;
static HWND      g_sprite = nullptr;
static HWND      g_msg = nullptr;
static HDC       g_screenDC = nullptr;
static HDC       g_memDC = nullptr;
static HBITMAP   g_dib = nullptr;
static HBITMAP   g_oldBmp = nullptr;
static void*     g_dibBits = nullptr;
static int       g_dibW = 0, g_dibH = 0;

// 屏幕 DC 会随着"换分辨率 / 插拔显示器 / 远程桌面重连"失效。拿废掉的 DC 去 UpdateLayeredWindow，
// 会一路失败——表现就是"猫和草坪突然全不见了，得重启程序"。所以失败时重拿一份再试。
static void ResetScreenDC() {
    if (g_screenDC) { ReleaseDC(nullptr, g_screenDC); g_screenDC = nullptr; }
    g_screenDC = GetDC(nullptr);
    if (!g_memDC && g_screenDC) g_memDC = CreateCompatibleDC(g_screenDC);
}

static const double kHatSpec = 200.0;   // 素材里帽檐固定 200px
static double g_scale = 0.5;            // 帽檐像素 / 200
static int    g_dpi = 96;

// 高精度时钟（秒）。GetTickCount64 只有 ~15.6ms 精度，拿它算 dt 会让动画一格一格地跳
static double QpcSec() {
    static LONGLONG freq = 0;
    if (!freq) QueryPerformanceFrequency((LARGE_INTEGER*)&freq);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return freq ? (double)c.QuadPart / (double)freq : 0.0;
}

// 用户可调的尺寸（右键小猫打开设置面板改）
static double kCatMin = 0.85, kCatMax = 2.10;    // 小猫大小：连续滑块
static double kPlantMin = 0.70, kPlantMax = 2.60; // 花朵（植物）大小：连续滑块（以前最大 1.70，用户嫌不够大）
static double g_catMul = 1.25;                  // 默认就是原来"大"那一档
static double g_lawn = 0.55;                    // 草坪：草的浓密度 / 高度 0..1
static double g_plantMul = 1.0;                 // 花朵大小（窗台上的花）

static HWND  g_target = nullptr;        // 当前停靠的窗口
static int   g_edgeY = 0;               // 停靠水平线的屏幕 y
static int   g_edgeX0 = 0, g_edgeX1 = 0;// 可走动范围
static RECT  g_targetRect = { 0, 0, 0, 0 };

static int   g_state = A_IDLE;
static int   g_frame = 0;
static double g_frameAcc = 0.0;
static double g_x = 0.0;                // 角色中心 x（屏幕坐标）
// 动作切换时的交叉淡化：从"走路"切到"攀爬"时整只猫会突然变高变竖，
// 硬切看着就是"跳上去"，所以把上一帧留 0.18s 淡过去
static Bitmap g_xfPrev;
static double g_xfT = 1.0;
static double g_xfDur = 0.18;
static Bitmap g_xfCanvas;
static int   g_dir = 1;
static double g_walkSpeed = 62.0;       // px/秒（DIP 会被 dpi 放大）——散步是慢悠悠的，不是赶路

static bool  g_dragging = false;
// 松手下落补间（避免"瞬移"到窗口边沿）
static bool   g_dropFalling = false;
static bool   g_forceYActive = false;
static int    g_forcedFootY = 0;
static double g_dropT = 0.0, g_dropDur = 0.4;
static double g_dropCx0 = 0, g_dropFootY0 = 0, g_dropCx1 = 0, g_dropFootY1 = 0;
static ULONGLONG g_targetHoldUntil = 0;   // 手动摆放后短暂不自动换窗口
static HWND g_stayWin = nullptr;          // 猫停在任务栏时，"当时"的前台窗口
static DWORD g_stayPid = 0;               // 那个窗口的进程号：句柄会被系统回收复用，
                                          // 只比句柄的话"关光所有窗口再开一个"可能撞上同一个值，
                                          // 猫就以为"还是那个窗口"不肯爬回去（草坪也跟着留在任务栏）
static RECT g_stayRect = { 0, 0, 0, 0 };  // 那个窗口的位置：换了进程之外，位置对不上也算换了窗口
static ULONGLONG g_stayUntil = 0;         // 最多认 3 秒：再像也不赖在托盘上，迟早得回到窗台
static ULONGLONG g_lastRaise = 0;

// —— 拎起来甩（旋转 + 抛出去 + 弹跳） ——
static bool   g_rotMode = false;          // 这一帧按"旋转后的贴图"画（拎着甩 / 飞出去 / 落地扶正）
static double g_rotAng = 0.0;             // 旋转角（弧度，屏幕顺时针为正）
static double g_rotOmega = 0.0;           // 角速度
static double g_rotCx = 0.0, g_rotCy = 0.0;   // 旋转画布中心（屏幕坐标）
static bool   g_thrown = false;           // 松手甩出去了：走自由飞行
static double g_thrVX = 0.0, g_thrVY = 0.0;   // 飞行速度
static HWND   g_thrHome = nullptr;        // 甩飞途中唯一能接住猫的那个窗口（它自己的窗台）
static double g_thrPrevFootY = 0.0;       // 上一帧的脚底 y（判断这一帧是不是"刚穿过顶沿"）
static int    g_bounces = 0;
static bool   g_rotSettle = false;        // 落地后把整圈转回"正的"，再交回普通绘制
static double g_ptrVX = 0.0, g_ptrVY = 0.0;   // 光标速度（甩的时候当力矩输入）
static double g_pvX = 0.0, g_pvY = 0.0;       // 上一帧的光标速度（算加速度用）
static double g_accX = 0.0, g_accY = 0.0;     // 光标加速度（钟摆的驱动力：手甩得越急，猫被拖得越开）
static double g_skidVX = 0.0;                 // 落地那一小段横着蹭的速度
static double g_rotR = 0.0;                   // 挂点到画布中心的距离（拖动那一帧算好，别处要用同一个）
static double g_swirlW = 0.0;                 // 手在"绕圈"时的转向角速度（光靠摆追不上快速转圈，这个直接带着猫转）
static double g_prevDir = -1e9;               // 上一帧的光标速度方向（算转向用）
// —— 拎着甩的姿势是连续的：两帧之间按速度插值叠在一起，不然 8 档之间会"跳格" ——
static double g_swingT = 0.0;                 // 0 安静悬垂 … 1 四肢甩平
static int    g_swFrameA = 0, g_swFrameB = 1;  // 叠的是哪两帧
static double g_swMix = 0.0;                  // 后一帧的权重 0..1
static Bitmap g_swBlend;                      // 混合后的贴图（每帧复用，不重新分配）
static ULONGLONG g_dizzyUntil = 0;        // 落地后头顶转圈晕眩到什么时候
static Bitmap g_rotCanvas;
static void RotCanvasSize(const Bitmap& b, double ang, int* outW, int* outH);   // 定义在后面
static void BuildRotCanvas(const Bitmap& b, double ang, Bitmap* out);

// —— 落到桌面/任务栏后，几秒钟自己找回窗口 ——
static ULONGLONG g_goHomeAt = 0;          // 0 表示没在等
static HWND   g_homeWin = nullptr;
static int    g_noWinTries = 0;           // 连续几次没找到能爬的窗口
static bool   g_walkTray = false;         // 桌面上没东西可爬了：走去托盘旁边待着，别在原地杵着
static double g_trayHomeX = 0.0;
static HWND   g_gardenWin = nullptr;      // 花园挂着的窗口（猫被丢到桌面时也不变）
static HWND   g_gardenHost = nullptr;     // 花园这一刻真正挂在哪个句柄上（任务栏模式 = 桌面窗口）
static int    g_gardenMode = -1;          // 0 挂窗口 1 落到任务栏（换模式时淡入）
static double g_gardenFadeK = 1.0;        // 花园整体淡入进度 0..1
static int    g_gardenTopY = 0;           // 花园条上沿的 y（蝴蝶停在花上方要用）
static bool   g_walkHome = false;
static double g_sideX = 0;
static double g_walkLastX = 0;            // 回窗走位看门狗：上一次的 x
static ULONGLONG g_walkStillSince = 0;    // 从什么时候开始原地不动（0 = 还在动）
static bool   g_walkStuck = false;        // 走不动了（到边/被拦）：就地起爬，别死等
static bool   g_climbUp = false;
static double g_climbFootY0 = 0, g_climbFootY1 = 0, g_climbT = 0, g_climbDur = 0.5;
static double g_climbX0 = 0;              // 起爬时猫的横向位置（前面 0.35s 挪到框线上，别瞬移）
static double g_climbGrabY = 0;           // 抓住窗角的那个高度（窗口下沿）
static double g_climbLeap = 0;            // 从地面蹬到窗角用的时间（0 = 不用跳，直接就在框线上）
static bool   g_climbMirror = false;      // 爬窗口右侧边时用镜像帧（爪子朝右抓）
static bool   g_climbWantLeft = false;    // 这次要贴窗口左侧（走路时就定下来，之后一直认它，别用"此刻 x"再推）
static ULONGLONG g_climbReplanAt = 0;     // 下次用最新窗口矩形复核贴边位置的时间
static int    g_climbSteps = 3;           // 分段发力的段数
static double g_climbLandX = 0;           // 翻上窗沿之后站的中心 x
static double g_climbLedgeY = 0;          // 翻上窗沿之后脚的落点（窗口上沿）
static int    g_wallTopPawDrop = 0;       // 攀爬帧里"最上面那只爪子"离图底的像素（爪子到窗角就算爬到位）
static int    g_wallNearPad = 0;          // 爬墙帧"爪侧"画布留白（缩放后）
static int    g_leapNearPad = 0;          // 起跳最后一帧"爪侧"留白：跳上去要正好抓在框线上
static int    g_ledgeNearPad = 0;         // 翻上沿第一帧"爪侧"留白：挂角那帧和爬墙帧对齐
static bool   g_ledgeUp = false;          // 正在翻上窗沿（爪子已抓住窗角，收起身体站上去）
static double g_ledgeT = 0, g_ledgeDur = 0.55, g_ledgeFootY0 = 0, g_ledgeX0 = 0;

// —— 鼠标摸猫：悬停即定住，持续摸一会儿就有反应 ——
static bool   g_hovering = false;
static ULONGLONG g_hoverStart = 0;
static int    g_petKind = 0;              // 0 没摸 / 1 坐姿蹭头 / 2 站着舒服得眯眼
static ULONGLONG g_petUntil = 0;

// —— 鼠标当蝴蝶：小猫身边的一小圈 ——
// 鼠标压在身上还是"抚摸"（走上面那套）；只在身体周围的一圈里，猫把光标当成飞虫去抓。
static int       g_bflyKind = 0;          // 0 没在抓；1 挥爪 2 扑抱 3 立起上抓
static ULONGLONG g_bflyNextAt = 0;        // 下一次允许开抓的时间
static ULONGLONG g_bflyRestUntil = 0;     // 连抓几次之后"歇一会儿"
static int       g_bflyTries = 0;         // 这一轮连抓了几次
static int       g_bflyLastKind = 0;      // 上一次用的哪套（别连着重复）
static bool      g_bflyLeft = false;      // 本次用镜像（光标在猫左边）
static bool      g_bflyNear = false;      // 光标是否在圈里（带滞回，别在边界上抖）
static bool      g_bflyAttn = false;      // 上一帧是不是已经盯上了（用来判断"刚发现虫子"）
static ULONGLONG g_bflyStillSince = 0;    // 光标当虫子时，它从什么时候开始一动不动
static bool      g_bflyBored = false;     // 同一只不动的"虫子"盯太久：没兴趣了，别一直杵着盯
static double    g_bflyCx = 0;            // 开抓瞬间的光标位置（定住目标，播的时候不再改）
static double    g_bflyCy = 0;
static double    g_ptrPrevX = -1e9, g_ptrPrevY = -1e9;
static double    g_ptrSpeed = 0;          // 光标速度 px/s：飞得快就追得勤

// —— 抓的时候整只猫朝虫子那边蹬出去（不是原地比划） ——
static double    g_grabBaseX = 0.0;       // 这一套起手时猫在哪
static double    g_grabToX = 0.0;         // 打算落到哪（朝光标那侧、但留一点"差一点"不扑满）
static double    g_grabDx = 0.0;          // 本帧加在屏幕上的水平偏移
static double    g_grabDy = 0.0;          // 本帧离地多高（小跳 / 大跳的抛物线）
static double    g_grabLiftPeak = 0.0;    // 这一下跳多高（按虫子的高度现算，不是死数）
static ULONGLONG g_petHoldUntil = 0;      // 抓到之后这段时间里，"光标压在猫身上"不算抚摸
static ULONGLONG g_catchUntil = 0;        // 抓到的那一下闪个小星光（屏幕上）
static int       g_catchX = 0, g_catchY = 0;

// —— 眼神：瞳孔实时刻往鼠标那边（只动眼睛，身体照旧） ——
static double    g_gazeX = 0.0, g_gazeY = 0.0;   // -1..1，平滑过的注视方向（屏幕坐标）

// —— 忙累了趴着睡 ——
static double g_busy = 0.0;               // 干活累计"疲劳值"
static ULONGLONG g_sleepUntil = 0;

// —— 偶尔坐下打盹 ——
static ULONGLONG g_restUntil = 0;

// 把猫压在目标窗口的正上方（目标为空时压在最上层，比如坐在任务栏上）
static bool  g_paused = false;
static bool  g_pPanelOpen = false;          // 设置面板是否弹着
static ULONGLONG g_lastTick = 0;
static ULONGLONG g_nextIdleAction = 0;
static ULONGLONG g_lastTargetCheck = 0;

static bool  g_trayAdded = false;
static const UINT WM_TRAYICON = WM_APP + 1;

static void UpdSimulateReady();   // 调试用（Ctrl+Alt+7），定义在文件后面的"自动更新"一节
static const char* kAppVer = "1.2.2";   // 当前版本：自动更新拿它跟 Release tag 比
static void Utf8ToW(const std::string& s, WCHAR* out, int n);   // 同上，定义在后面
static void TickCleanupOldBuild(ULONGLONG now);                 // 同上（更新后删旧文件的延迟清理）

// ---- 窗台花园 ----
static const double kPlantSpec = 200.0;   // 素材里最高一株 = 200px
static double g_plantScale = 0.07;
// 自己种花时两朵之间最少留多宽（dip）：比这更近就种不下，数量上限也按它算
// （最宽的花（满天星）盛开时约 41px，留 46 就有 4~5px 空隙，再密就开始互相插进去）
static const double kPlantMinGapDip = 46.0;
// 花园条两端的留白与"右下角那块"：以前为浇水按钮留了 118dip，按钮早没了，
// 那一片只剩草皮却不给种——所以种花的 u 允许越过 1.0，一直用到窗口右沿。
static const double kPlantLeftPadDip = 22.0;
static const double kPlantRightPadDip = 22.0;
static const double kPlantHalfWDip = 22.0;      // 最宽的花（满天星盛开约 41px）的半宽，留一点余量

// 这条花园（整窗宽 wDip）里，"还能种到哪"的 u 上限。u = (花心 - 左边距) / 排宽。
// 注意：u 是相对"左边距 22 + 右留 118"算出来的排宽，所以右侧那块草的 u 会大于 1。
// 右沿的余量按当前花朵大小走：花调到 2.6× 时半宽也到 2.6 倍，不然种在右沿的花会被切掉一截
static double PlantUMaxFromW(double wDip) {
    double bandDip = std::max(60.0, wDip - kPlantLeftPadDip - 118.0);
    double halfW = kPlantHalfWDip * std::max(0.7, g_plantMul);
    double lim = (wDip - kPlantRightPadDip - halfW - kPlantLeftPadDip) / bandDip;
    return std::max(0.97, lim);
}

// A_TEND（照料）第 2 帧"伸爪"那一帧的手掌位置，用来算站位（art 像素，252×296 的画面）
// 掌心最右到 x=241（猫中心在 126）→ 离开中心 115；掌心 y≈174 → 离开脚底线 296−174 = 122
static const double kTendPawOut = 115.0;
static const double kTendPawUp  = 122.0;
// 花心大概在整株图高的 85% 处（素材四边都裁紧了，花头都在顶上那一小段）
static const double kBloomCenterK = 0.85;

struct PlantSprite { Bitmap raw; Bitmap s; Bitmap w; };
static std::vector<PlantSprite> g_plantArt;   // 24 张：8 种 × 3 阶段

// 12 种花：0 薄荷 / 1 雏菊 / 2 多肉（原有）+ 3 玫瑰 / 4 满天星 / 5 向日葵 / 6 郁金香 / 7 绣球 /
// 8 圣诞树 / 9 一品红 / 10 冬青果 / 11 檞寄生（后三种是圣诞季的）
static const int   kFlowerCount = 12;
static const WCHAR* kFlowerName[kFlowerCount] = {
    L"薄荷", L"雏菊", L"多肉", L"玫瑰", L"满天星", L"向日葵", L"郁金香", L"绣球",
    L"圣诞树", L"一品红", L"冬青果", L"檞寄生"
};
// 用户在"右键某朵花"里手选过的物种，按槽位记住（第 i 朵 → 物种），-1 = 没指定、走默认
static int g_pickSlots[12] = { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };

// 用户自己种的花圃：每朵记住"在窗口宽度的哪个比例位置(u)"和物种。
// g_planMode=false 时仍按老规则自动铺满（窗口越宽越多、物种按该窗口招牌随机）；
// 用户第一次自己种花/拔花之后，这一排就由 g_flowerPlan 说了算，窗口宽窄只改缩放不改花。
struct FlowerPlan { double u; int sp; int st; };
static std::vector<FlowerPlan> g_flowerPlan;
static bool g_planMode = false;

struct PlantInst {
    int    sp;         // 物种 0 薄荷 / 1 雏菊 / 2 多肉
    int    stage;      // 0 嫩芽 / 1 小株 / 2 成株
    double u;          // 0..1 沿窗口宽度位置
    double yJit;       // 纵向抖动（px）
    double water;      // 水分 0..1
    double grow;       // 升到下一级的进度 0..1
    double pop;        // 刚长出来"弹一下"的进度 1→0
    double wet;        // 刚浇过水：叶面高光 1→0
};

struct Garden {
    HWND hwnd;
    int  species;      // 0 薄荷 / 1 雏菊 / 2 多肉
    int  widthDip;
    std::vector<PlantInst> plants;
    ULONGLONG lastSeen;
    ULONGLONG graceUntil = 0;  // 刚重置：这段时间里先不掉水分，等猫挨个浇完
    bool freshStart = false;   // 刚被"重置"：重排时全部从嫩芽开始
};

static std::vector<Garden> g_gardens;
static int  g_density = 1;                 // 0 稀疏 / 1 标准 / 2 茂密
static HWND g_garden = nullptr;
static bool g_gardenVisible = false;
static HDC  g_gDC = nullptr;
static HBITMAP g_gDib = nullptr, g_gOld = nullptr;
static void* g_gBits = nullptr;
static int  g_gW = 0, g_gH = 0;
static int  g_gardenH = 35;                // 花园条高度（DIP）：花调大时跟着长高，别把花头切掉
static bool g_pourFront = false;           // 倒水时把猫提到花前面，不然白壶+白花叠在一起就"看不到壶"

// —— 真蝴蝶（花开引蝶）：花开一阵后隔段时间会飞来一只，停在花头上面扇翅膀，猫看见了会去追 ——
// 每只蝴蝶挂一个自己的分层小窗口（复用花园窗口类，完全点透），飞的位置自己算。
struct RealBfly {
    bool   alive = false;
    int    kind = 0;                   // 0 帝王橘 / 1 奶黄 / 2 天蓝 / 3 珊瑚粉
    double hx = 0, hy = 0;             // 悬停锚点（花头正上方，屏幕坐标）
    double px = 0, py = 0;             // 这一帧的实际位置（蝴蝶中心）
    double t = 0, life = 12, seed = 0; // 出场秒数 / 待多久 / 抖动相位
    double dodge = 0;                  // 被猫凑近吓到，往上窜一点
    double flee = 0;                   // >0 正在飞走（0→1）
    double grab = 0;                   // >0 被抓进爪子（1→0）
    bool   caught = false;
    ULONGLONG lastDodge = 0;
    HWND  hwnd = nullptr;
    HDC   dc = nullptr;
    HBITMAP dib = nullptr, oldDib = nullptr;
    void* bits = nullptr;
    int   w = 0, h = 0;
};
static RealBfly g_rbs[2];
static std::vector<Bitmap> g_rbRaw, g_rbArt;   // 4 种花纹：原图 / 缩放后
static int  g_rbCW = 0, g_rbCH = 0;            // 蝴蝶窗口画布尺寸
static ULONGLONG g_rbNextAt = 0;               // 下一次飞来的时间（0 = 等着花开）
static int  g_rbTarget = -1;                   // 猫这一帧盯着的真蝴蝶（-1 没有）
static bool g_rbPursue = false;                // 正在小跑靠近（带滞回，免得在圈边上反复横跳）
static int  g_rbCaught = 0;                    // 一共抓到几只（日志用）

// 把植物层压在目标窗口上方，再把猫压在植物层上方
static void RaiseStack() {
    // 落到任务栏这条（没有窗台，比如当前窗口是最大化的）时，猫和草坪必须置顶：
    // 否则它们压不到那个铺满全屏的最大化窗口上，整只猫就藏在窗口后面（用户报的"草坪没显示"）。
    // 正常挂窗口时仍旧只是"压在目标窗口之上"，别的窗口盖过来时猫照样会被盖住，符合直觉。
    HWND base = (g_dragging || !g_target || g_gardenMode == 1) ? HWND_TOPMOST : g_target;
    if (g_garden && g_gardenVisible) {
        if (g_pourFront) {                 // 倒水：猫在最前，花在它后面
            SetWindowPos(g_sprite, base, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
            SetWindowPos(g_garden, g_sprite, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        } else {
            SetWindowPos(g_garden, base, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
            SetWindowPos(g_sprite, g_garden, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
    } else {
        SetWindowPos(g_sprite, base, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
    // 蝴蝶压在花上方、猫下方：猫跳起来抓的时候，爪子正好盖住它
    for (auto& b : g_rbs)
        if (b.alive && b.hwnd)
            SetWindowPos(b.hwnd, g_sprite, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    g_lastRaise = GetTickCount64();
}

static void SetPourFront(bool on) {
    if (g_pourFront == on) return;
    g_pourFront = on;
    RaiseStack();
}

static int  g_job = 0;                     // 0 无 1 去浇水 2 浇水中 3 去松土 4 松土中
static int  g_jobPlant = -1;
static int  g_jobSide = 1;                  // 照料时站在花的哪一边：+1 = 花在猫右边（朝右伸爪）/ -1 = 左边
static int  g_waterKind = 0;               // 这一趟浇水用哪套动作：0 水壶 1 尾巴卷壶 2 抬后腿
static int  g_lastWaterKind = -1;          // 上一趟用的哪套（同一种不连着出，三套轮着都能看到）
static HWND g_jobWin = nullptr;            // 干活时锁住的窗口：中途别换窗台，不然活儿老被打断
static ULONGLONG g_jobEnd = 0;
static ULONGLONG g_nextJobTime = 0;
static ULONGLONG g_rushUntil = 0;          // 刚重置完新苗都缺水：这段时间干完一趟马上接着下一趟
static bool g_forceLayout = false;

typedef void* DpiCtx;   // 不用 SDK 里的 DPI_AWARENESS_CONTEXT，避免不同工具链定义差异
typedef DpiCtx(WINAPI* PFN_SetProcessDpiAwarenessContext)(DpiCtx);
typedef UINT(WINAPI* PFN_GetDpiForWindow)(HWND);

// ---------------------------------------------------------------------------
// 圣诞套装：只换衣服。草帽保持原样（不再生成圣诞帽），毛衣重新上色成"圣诞红 + 白毛领"
// 做法是逐像素改色，不换素材：128 帧（含甩飞、爬墙、倒栽）全部一致，不会有贴图错位/毛边。
// 颜色按"亮度档位"重映射，原来的褶子、缝线、阴影都还在，看着还是手画的那只猫。
// ---------------------------------------------------------------------------
static bool g_santa = false;              // 设置面板里的"圣诞套装"开关（存档 [look] santa）
static bool g_gameMode = false;           // 游戏模式：全屏游戏/视频时自动躲起来（存档 [opt] game）
static bool g_autoStart = false;          // 开机自启：HKCU\...\Run 里挂自己（存档 [opt] auto）
static bool g_autoStartApplied = false;   // 这次启动有没有同步过注册表（首次只对齐一次）
static bool g_santaCtx = false;           // 正在解猫的素材（只有这时候才换衣服）
static bool g_santaNoScarf = false;       // 正在解"趴着睡"这类横躺的动作：这一套不画围巾（围巾会跑到背上）
static const int kSantaPad = 0;           // 不再画圣诞帽，帧顶不用补透明（留着常量，位置计算都走它）

struct ColorStop { double t; int r, g, b; };
// 圣诞红：从暗褶到高光
static const ColorStop kRedStops[] = {
    { 0.00, 108,  16,  18 }, { 0.16, 152,  28,  26 }, { 0.42, 192,  42,  36 },
    { 0.70, 214,  58,  48 }, { 1.00, 235, 100,  84 },
};
// 白毛：按亮度（毛衣领口用）
static const ColorStop kFurLStops[] = {
    { 0.00, 186, 181, 172 }, { 0.32, 222, 218, 210 },
    { 0.70, 243, 240, 234 }, { 1.00, 255, 255, 254 },
};
// 白毛：按位置（帽檐用，从边缘到帽冠一点点变亮，像绒毛受光）
static const ColorStop kFurVStops[] = {
    { 0.00, 191, 186, 177 }, { 0.30, 221, 217, 209 },
    { 0.68, 241, 238, 232 }, { 1.00, 252, 251, 248 },
};

template <int N>
static void RampColor(const ColorStop (&s)[N], double t, unsigned char* out) {
    if (t <= s[0].t) { out[0] = s[0].r; out[1] = s[0].g; out[2] = s[0].b; return; }
    for (int i = 1; i < N; ++i) {
        if (t <= s[i].t) {
            double k = (t - s[i - 1].t) / std::max(1e-6, s[i].t - s[i - 1].t);
            out[0] = (unsigned char)std::lround(s[i - 1].r + (s[i].r - s[i - 1].r) * k);
            out[1] = (unsigned char)std::lround(s[i - 1].g + (s[i].g - s[i - 1].g) * k);
            out[2] = (unsigned char)std::lround(s[i - 1].b + (s[i].b - s[i - 1].b) * k);
            return;
        }
    }
    out[0] = s[N - 1].r; out[1] = s[N - 1].g; out[2] = s[N - 1].b;
}

// 一组像素的亮度 3% / 97% 分位（决定"最暗褶子"和"最亮高光"落在色带两端）
static void LumRange(const unsigned char* d, const std::vector<unsigned char>& m,
                     int w, int h, double* lo, double* hi) {
    long hist[256] = { 0 };
    long n = 0;
    for (int i = 0; i < w * h; ++i) {
        if (!m[i]) continue;
        const unsigned char* p = d + (size_t)i * 4;
        int L = (int)(0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2] + 0.5);
        if (L < 0) L = 0; if (L > 255) L = 255;
        hist[L]++; n++;
    }
    if (!n) { *lo = 0; *hi = 255; return; }
    long a = 0; *lo = 0;
    for (int v = 0; v < 256; ++v) { a += hist[v]; if (a >= n * 3 / 100) { *lo = v; break; } }
    a = 0; *hi = 255;
    for (int v = 0; v < 256; ++v) { a += hist[v]; if (a >= n * 97 / 100) { *hi = v; break; } }
}

// 最大的一块绿（= 毛衣；耳朵内侧那点绿不算）
static void LargestBlob(const std::vector<unsigned char>& m, int w, int h,
                        std::vector<unsigned char>* out) {
    out->assign((size_t)w * h, 0);
    std::vector<unsigned char> seen((size_t)w * h, 0);
    std::vector<int> stack;
    int bestN = 0, bestSeed = -1;
    std::vector<int> cur;
    for (int i = 0; i < w * h; ++i) {
        if (!m[i] || seen[i]) continue;
        cur.clear();
        stack.clear();
        stack.push_back(i);
        seen[i] = 1;
        while (!stack.empty()) {
            int c = stack.back(); stack.pop_back();
            cur.push_back(c);
            int x = c % w, y = c / w;
            const int nb[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
            for (int k = 0; k < 4; ++k) {
                int xx = x + nb[k][0], yy = y + nb[k][1];
                if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
                int j = yy * w + xx;
                if (m[j] && !seen[j]) { seen[j] = 1; stack.push_back(j); }
            }
        }
        if ((int)cur.size() > bestN) { bestN = (int)cur.size(); bestSeed = i; *out = std::vector<unsigned char>((size_t)w * h, 0); for (int c : cur) (*out)[c] = 1; }
    }
    (void)bestSeed;
}

// 在直通 RGBA（stb 输出、未预乘）上改色
// 把 mask 向外长 r 像素（4 邻域迭代，够用）
static void DilateMask(const std::vector<unsigned char>& in, std::vector<unsigned char>* out,
                       int w, int h, int r) {
    *out = in;
    std::vector<unsigned char> nxt;
    for (int pass = 0; pass < r; ++pass) {
        nxt = *out;
        for (int y = 0; y < h; ++y) {
            int row = y * w;
            for (int x = 0; x < w; ++x) {
                int i = row + x;
                if ((*out)[i]) continue;
                if ((x > 0 && (*out)[i - 1]) || (x + 1 < w && (*out)[i + 1]) ||
                    (y > 0 && (*out)[i - w]) || (y + 1 < h && (*out)[i + w])) nxt[i] = 1;
            }
        }
        out->swap(nxt);
    }
}

// 圣诞帽的几何（离线原型 check_v5 的 C++ 移植）
// 帽子永远"水平佩戴"：u 轴 = 图像水平，v 轴 = 向上。坐标一律用 u/v，别和像素 x/y 混。
// 参数（乘以帽檐宽 HatW）：毛边半宽 0.33 / 毛边厚 0.16 / 帽身高 0.60 / 帽尖偏 -0.22 / 毛球 0.095
static const double kHatHW2 = 0.33;
static const double kHatBandH = 0.16;
static const double kHatConeH = 0.60;
static const double kHatTipU = -0.22;
static const double kHatPomR = 0.095;
static const double kHatBaseHW = 0.34;
static const unsigned char kSantaOutline[3] = { 62, 44, 36 };
static const unsigned char kSantaRedL[3] = { 214, 66, 58 };
static const unsigned char kSantaRedD[3] = { 158, 32, 32 };
static const unsigned char kSantaWhite[3] = { 250, 247, 241 };
static const unsigned char kSantaWhiteD[3] = { 206, 201, 192 };
static const unsigned char kSantaWhiteL[3] = { 255, 255, 252 };
static const unsigned char kSantaFur[3] = { 26, 25, 26 };
static const unsigned char kSantaSwL[3] = { 230, 96, 82 };
// 围巾（圣诞套装的一部分）：奶白 + 圣诞红条纹
static const unsigned char kScarfCream[3] = { 247, 244, 236 };
static const unsigned char kScarfCreamD[3] = { 222, 214, 200 };
static const unsigned char kScarfRed[3] = { 206, 52, 44 };
static const unsigned char kScarfRedD[3] = { 160, 32, 28 };
static const unsigned char kSantaSwD[3] = { 192, 52, 48 };

// 连通块（4 邻域），按面积从大到小
static void FindBlobs(const std::vector<unsigned char>& m, int w, int h, int minSize,
                      std::vector<std::vector<int> >* out) {
    const size_t N = (size_t)w * h;
    std::vector<unsigned char> seen(N, 0);
    std::vector<int> stack, cur;
    out->clear();
    for (size_t i = 0; i < N; ++i) {
        int ii = (int)i;
        if (!m[ii] || seen[ii]) continue;
        stack.assign(1, ii);
        seen[ii] = 1;
        cur.clear();
        while (!stack.empty()) {
            int c = stack.back(); stack.pop_back();
            cur.push_back(c);
            int x = c % w, y = c / w;
            if (x > 0)     { int j = c - 1; if (m[j] && !seen[j]) { seen[j] = 1; stack.push_back(j); } }
            if (x + 1 < w) { int j = c + 1; if (m[j] && !seen[j]) { seen[j] = 1; stack.push_back(j); } }
            if (y > 0)     { int j = c - w; if (m[j] && !seen[j]) { seen[j] = 1; stack.push_back(j); } }
            if (y + 1 < h) { int j = c + w; if (m[j] && !seen[j]) { seen[j] = 1; stack.push_back(j); } }
        }
        if ((int)cur.size() >= minSize) out->push_back(cur);
    }
    std::sort(out->begin(), out->end(),
              [](const std::vector<int>& a, const std::vector<int>& b) { return a.size() > b.size(); });
}

// 帽子的局部坐标系 + 帽檐前沿 + 眼睛上沿（v 轴向上：v = cy - y）。
// 躺姿（趴睡/落地趴）时带上草帽主轴角：帽子跟着脑袋歪，而不是横着飘在背上。
struct SantaFrame {
    bool ok;
    bool hasEye;
    bool lying;
    double cx, cy, hatW, hh, vfc, vEye;
    double th, c, s, asp, ex;
};

static SantaFrame MakeSantaFrame(const std::vector<unsigned char>& hat,
                                 const std::vector<unsigned char>& dark,
                                 const std::vector<unsigned char>& white,
                                 const std::vector<unsigned char>& alphaM, int w, int h) {
    SantaFrame f;
    f.ok = false; f.hasEye = false; f.lying = false;
    f.cx = f.cy = f.hatW = f.hh = f.vfc = f.vEye = 0.0;
    f.th = 0.0; f.c = 1.0; f.s = 0.0; f.asp = 1.0; f.ex = -1.0;

    long n = 0;
    double sx = 0, sy = 0;
    int x0 = w, x1 = -1, y0 = h, y1 = -1;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            if (hat[(size_t)y * w + x]) {
                ++n; sx += x; sy += y;
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            }
    if (n < 200) return f;
    f.ok = true;
    f.cx = sx / n; f.cy = sy / n;
    f.hatW = std::max(1.0, (double)(x1 - x0 + 1));
    f.hh = std::max(1.0, (double)(y1 - y0 + 1));

    // 1) 草帽主轴角（PCA，向上为正，折进 [-90,90)）
    double sxx = 0, syy = 0, sxy = 0;
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x)
            if (hat[(size_t)y * w + x]) {
                const double dx = x - f.cx, dy = -(y - f.cy);
                sxx += dx * dx; syy += dy * dy; sxy += dx * dy;
            }
    double ang = 0.5 * std::atan2(2.0 * sxy, sxx - syy) * 180.0 / 3.14159265358979;
    ang = std::fmod(ang + 90.0, 180.0);
    if (ang < 0) ang += 180.0;
    ang -= 90.0;

    // 2) 整只猫的外框宽高比：明显比高宽 = 躺着
    {
        int ax0 = w, ax1 = -1, ay0 = h, ay1 = -1;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                if (alphaM[(size_t)y * w + x]) {
                    if (x < ax0) ax0 = x;
                    if (x > ax1) ax1 = x;
                    if (y < ay0) ay0 = y;
                    if (y > ay1) ay1 = y;
                }
        if (ax1 >= ax0 && ay1 >= ay0)
            f.asp = (double)(ax1 - ax0 + 1) / std::max(1, ay1 - ay0 + 1);
    }

    // 3) 眼睛：白色大块 + 四周一圈被黑毛包住（排除爪垫、水壶）
    std::vector<std::vector<int> > ws, eyes;
    FindBlobs(white, w, h, 60, &ws);
    for (size_t k = 0; k < ws.size(); ++k) {
        std::vector<unsigned char> bm((size_t)w * h, 0);
        for (size_t q = 0; q < ws[k].size(); ++q) bm[ws[k][q]] = 1;
        std::vector<unsigned char> ring;
        DilateMask(bm, &ring, w, h, 6);
        long ringN = 0, darkN = 0;
        for (int i = 0; i < w * h; ++i)
            if (ring[i] && !bm[i]) { ++ringN; if (dark[i]) ++darkN; }
        if (ringN == 0 || darkN * 100 < ringN * 55) continue;
        double uMin = 1e9;
        for (size_t q = 0; q < ws[k].size(); ++q) {
            const int x = ws[k][q] % w;
            const double du = std::fabs(x - f.cx);
            if (du < uMin) uMin = du;
        }
        if (uMin > 0.55 * f.hatW) continue;
        f.hasEye = true;
        eyes.push_back(ws[k]);
    }

    // 4) 倾斜判定：只有"整只猫躺着 + 草帽明显歪 + 看不见眼珠"才跟着歪。
    //    有眼珠的帧保持水平佩戴（那时按眼睛兜底最稳，倾斜反而容易压脸）。
    if (f.asp > 1.35 && std::fabs(ang) > 8.0 && !f.hasEye) {
        f.th = std::max(-35.0, std::min(35.0, ang));
        f.lying = true;
    }
    f.c = std::cos(f.th * 3.14159265358979 / 180.0);
    f.s = std::sin(f.th * 3.14159265358979 / 180.0);

    // 5) 旋转坐标系下的 u/v 范围 + 帽檐前沿
    double umin = 1e9, umax = -1e9, vmin = 1e9, vmax = -1e9;
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x)
            if (hat[(size_t)y * w + x]) {
                const double dx = x - f.cx, dy = y - f.cy;
                const double u = dx * f.c - dy * f.s;
                const double v = -dx * f.s - dy * f.c;
                if (u < umin) umin = u;
                if (u > umax) umax = u;
                if (v < vmin) vmin = v;
                if (v > vmax) vmax = v;
            }
    if (umax <= umin) { umin = -0.5; umax = 0.5; }
    f.hh = std::max(1.0, vmax - vmin);
    const double halfW = 0.18 * (umax - umin);
    const double ucen = 0.5 * (umin + umax);
    {
        double best = 1e9;
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x)
                if (hat[(size_t)y * w + x]) {
                    const double dx = x - f.cx, dy = y - f.cy;
                    const double u = dx * f.c - dy * f.s;
                    const double v = -dx * f.s - dy * f.c;
                    if (std::fabs(u - ucen) <= halfW && v < best) best = v;
                }
        f.vfc = (best < 1e8) ? best : vmin;
    }

    // 6) 眼睛位置（旋转坐标系）：vEye = 眼睛下沿，ex = 眼睛水平中心
    if (f.hasEye) {
        double vbest = -1e9, xsum = 0; long xcnt = 0;
        for (size_t k = 0; k < eyes.size(); ++k)
            for (size_t q = 0; q < eyes[k].size(); ++q) {
                const int ii = eyes[k][q];
                const int x = ii % w, y = ii / w;
                const double dx = x - f.cx, dy = y - f.cy;
                const double u = dx * f.c - dy * f.s;
                const double v = -dx * f.s - dy * f.c;
                if (std::fabs(u - ucen) > 0.55 * (umax - umin)) continue;
                if (v > vbest) vbest = v;
                xsum += x; ++xcnt;
            }
        if (vbest > -1e8) { f.vEye = vbest; f.ex = xsum / (double)xcnt; }
        else f.hasEye = false;
    }
    return f;
}

// 结果直接写进 d（直通 RGBA、未预乘）。hat = 原草帽像素，帧顶上已经长好 kSantaPad 的透明
static void DrawSantaHat(unsigned char* d, int w, int h, const SantaFrame& fr,
                         const std::vector<unsigned char>& hat,
                         const std::vector<unsigned char>& warm,
                         const std::vector<unsigned char>& dark,
                         const std::vector<unsigned char>& straw) {
    if (!fr.ok) return;
    const int N = w * h;
    const double HatW = fr.hatW, HH = fr.hh, cy = fr.cy, cc = fr.c, ss = fr.s;
    double cx = fr.cx;

    // 黑毛本色：每帧现采（原画带噪点纹理，写死一个常数会补出比周围更深的疤）
    unsigned char furC[3] = { kSantaFur[0], kSantaFur[1], kSantaFur[2] };
    {
        long cnt = 0; double sr = 0, sg = 0, sb = 0;
        for (int i = 0; i < N; ++i) {
            const unsigned char* p = d + (size_t)i * 4;
            if (p[3] <= 200) continue;
            if ((int)p[0] + p[1] + p[2] >= 400) continue;
            sr += p[0]; sg += p[1]; sb += p[2]; ++cnt;
        }
        if (cnt > 400) {
            furC[0] = (unsigned char)std::lround(sr / cnt);
            furC[1] = (unsigned char)std::lround(sg / cnt);
            furC[2] = (unsigned char)std::lround(sb / cnt);
        }
    }
    // 补黑毛时带一点噪点，跟原画的颗粒感接得上，不会出现一块死平的补丁
    struct FurPainter {
        unsigned char* d; int w; const unsigned char* fc; bool setA;
        void operator()(const std::vector<unsigned char>& m) const {
            for (size_t i = 0; i < m.size(); ++i) {
                if (!m[i]) continue;
                unsigned char* p = d + i * 4;
                const int x = (int)(i % (size_t)w), y = (int)(i / (size_t)w);
                const int nz = ((x * 7 + y * 13 + (x * y) % 5) % 7) - 3;
                for (int c = 0; c < 3; ++c) {
                    int v = (int)fc[c] + nz;
                    p[c] = (unsigned char)(v < 0 ? 0 : (v > 255 ? 255 : v));
                }
                if (setA) p[3] = 255;
            }
        }
    };

    // 毛边下沿：帽檐前沿（额头线），绝不能压到眼睛
    double bandB = fr.vfc + HH * 0.03;
    if (fr.hasEye) bandB = std::max(bandB, fr.vEye + HH * 0.035);
    bandB = std::min(bandB, fr.vfc + HH * 0.34);

    // ★ 帽子的一切尺寸按"脑袋"算，不按草帽帽檐算。
    // 草帽帽檐比脑袋宽一大截（侧身/爬墙帧更夸张），照帽檐定尺寸必然把整个头盖掉。
    double headW = 0.72 * HatW, hxc = cx;
    if (fr.asp > 1.35) {
        // 躺姿：横着一量就是整条身子，量不出脑袋
        headW = 0.74 * HatW;
        if (fr.hasEye && fr.ex >= 0) {
            hxc = fr.ex;
            // 有眼珠的躺姿：在眼珠那一列竖着量脑袋厚度（脑袋是圆的，厚度≈宽度）
            const int xi2 = (int)std::lround(fr.ex), yi2 = (int)std::lround(cy);
            if (xi2 >= 0 && xi2 < w && yi2 >= 0 && yi2 < h &&
                d[((size_t)yi2 * w + xi2) * 4 + 3] > 120) {
                int t2 = yi2, b2 = yi2;
                while (t2 > 0 && d[((size_t)(t2 - 1) * w + xi2) * 4 + 3] > 120) --t2;
                while (b2 + 1 < h && d[((size_t)(b2 + 1) * w + xi2) * 4 + 3] > 120) ++b2;
                const double hh2 = (double)(b2 - t2 + 1);
                if (hh2 > 0.45 * HatW && hh2 < 1.0 * HatW) headW = hh2;
            }
        }
        if (fr.hasEye) bandB = fr.vEye + HH * 0.035;   // 眼珠在，帽檐就压在眼睛正上方
    } else {
        // 站立/蹲伏：在眼睛那一行横向量一段不透明连续像素 = 脑袋宽度
        const double ryv = fr.hasEye ? (fr.vEye - HH * 0.03) : (bandB - HH * 0.30);
        const int ry = (int)std::lround(cy - ryv);
        const int xi = (int)std::lround(cx);
        if (ry >= 0 && ry < h && xi >= 0 && xi < w &&
            d[((size_t)ry * w + xi) * 4 + 3] > 120) {
            int l = xi, r = xi;
            while (l > 0 && d[((size_t)ry * w + l - 1) * 4 + 3] > 120) --l;
            while (r + 1 < w && d[((size_t)ry * w + r + 1) * 4 + 3] > 120) ++r;
            headW = std::max(0.45 * HatW, std::min(1.08 * HatW, (double)(r - l + 1)));
            hxc = 0.5 * (l + r);
        }
        if (headW < 0.45 * HatW) headW = 0.72 * HatW;
    }

    const double hw2 = headW * 0.32;           // 毛边半宽
    const double bandH = headW * 0.11;         // 毛边厚度
    const double baseHW = headW * 0.29;        // 帽身底部半宽
    const double rp = headW * 0.07;            // 毛球半径
    const double tipU = -headW * 0.13;         // 帽尖往左歪
    double coneH = headW * 0.43;
    const double bandC = bandB + bandH * 0.5;
    cx = cx * 0.45 + hxc * 0.55;               // 帽子往脑袋中心靠

    // 帽尖不能顶出画布
    const double vTop = cy;
    double room = bandC - vTop - rp * 2.2;
    if (coneH > room) coneH = std::max(0.30 * headW, room);
    const double tipV = bandC + coneH;

    std::vector<unsigned char> band((size_t)N, 0), cone((size_t)N, 0), pom((size_t)N, 0);
    std::vector<double> UU((size_t)N, 0.0), VV((size_t)N, 0.0);
    for (int y = 0; y < h; ++y) {
        const double dy = y - cy;
        for (int x = 0; x < w; ++x) {
            const int i = y * w + x;
            const double dx = x - cx;
            const double U = dx * cc - dy * ss;
            const double V = -dx * ss - dy * cc;
            UU[i] = U; VV[i] = V;
            const double arc = 0.05 * HatW * std::pow(std::min(1.4, std::fabs(U) / std::max(1e-6, hw2)), 2.0);
            const double bC = bandC + arc;
            const double bu = U / std::max(1e-6, hw2);
            const double bv = (V - bC) / std::max(1e-6, bandH * 0.5);
            if (std::pow(std::fabs(bu), 4.0) + std::pow(std::fabs(bv), 4.0) <= 1.0) band[i] = 1;
            const double t = (V - bC) / std::max(1e-6, coneH);
            if (t >= 0.0 && t < 1.0) {
                const double uc = tipU * t * t;
                const double hwv = baseHW * std::sqrt(std::max(0.0, 1.0 - t * t));
                if (std::fabs(U - uc) <= hwv) cone[i] = 1;
            }
            const double dx2 = U - tipU, dy2 = V - (tipV + rp * 0.15);
            if (dx2 * dx2 + dy2 * dy2 <= rp * rp) pom[i] = 1;
        }
    }

    std::vector<unsigned char> newhat((size_t)N, 0);
    for (int i = 0; i < N; ++i) if (band[i] || cone[i] || pom[i]) newhat[i] = 1;

    // 1) 只擦草帽本体（草黄 / 暖色）。黑毛一根都不碰——以前连 dark 一起擦，
    //    耳朵尖会被啃掉，脑袋看着就"没了"。
    std::vector<unsigned char> old3;
    DilateMask(hat, &old3, w, h, 3);
    for (int i = 0; i < N; ++i) {
        if (!old3[i] || newhat[i]) continue;
        unsigned char* p = d + (size_t)i * 4;
        if (p[3] <= 30) continue;
        if (hat[i] || warm[i] || straw[i]) p[3] = 0;
    }
    // 2) 残渣清理：草帽描边、半透明抗锯齿边、帽檐投在脑袋上那道深影
    std::vector<unsigned char> far7;
    DilateMask(hat, &far7, w, h, 7);
    for (int i = 0; i < N; ++i) {
        if (!far7[i] || newhat[i]) continue;
        unsigned char* p = d + (size_t)i * 4;
        if (p[3] == 0) continue;
        if (straw[i] || warm[i]) { p[3] = 0; continue; }
        if (p[3] < 200) { p[3] = 0; continue; }
        if (dark[i] && ((int)p[0] + p[1] + p[2]) < 330) {
            p[0] = furC[0]; p[1] = furC[1]; p[2] = furC[2];
        }
    }
    // 3) 只补"新帽子边沿到黑毛之间的那点缝"。以前是从黑毛往外长 12 圈硬填黑，
    //    结果把旧帽檐的地盘整块涂成黑砖——就是"脑袋变成一块黑"的元凶。
    std::vector<unsigned char> gap((size_t)N, 0), painted;
    {
        int hx0 = w, hx1 = -1, hy0 = h, hy1 = -1;
        for (int i = 0; i < N; ++i)
            if (newhat[i]) {
                const int x = i % w, y = i / w;
                if (x < hx0) hx0 = x;
                if (x > hx1) hx1 = x;
                if (y < hy0) hy0 = y;
                if (y > hy1) hy1 = y;
            }
        for (int x = hx0; x >= 0 && x <= hx1; ++x) {
            int yb = -1;
            for (int y = hy1; y >= 0; --y) if (newhat[(size_t)y * w + x]) { yb = y; break; }
            if (yb < 0) continue;
            int yf = -1;
            for (int y = yb + 1; y < h; ++y) {
                const unsigned char* p = d + ((size_t)y * w + x) * 4;
                if (p[3] > 120 && ((int)p[0] + p[1] + p[2]) < 330) { yf = y; break; }
            }
            if (yf > yb + 1 && yf - yb <= 62)
                for (int y = yb + 1; y < yf; ++y) gap[(size_t)y * w + x] = 1;
        }
        for (int y = hy0; y >= 0 && y <= hy1; ++y) {
            int xl = -1, xr = -1;
            for (int x = 0; x < w; ++x) if (newhat[(size_t)y * w + x]) { xl = x; break; }
            if (xl < 0) continue;
            for (int x = w - 1; x >= 0; --x) if (newhat[(size_t)y * w + x]) { xr = x; break; }
            int lf = -1;
            for (int x = xl - 1; x >= 0; --x) {
                const unsigned char* p = d + ((size_t)y * w + x) * 4;
                if (p[3] > 120 && ((int)p[0] + p[1] + p[2]) < 330) { lf = x; break; }
            }
            if (lf >= 0 && xl - lf > 1 && xl - lf <= 28)
                for (int x = lf + 1; x < xl; ++x) gap[(size_t)y * w + x] = 1;
            int rf = -1;
            for (int x = xr + 1; x < w; ++x) {
                const unsigned char* p = d + ((size_t)y * w + x) * 4;
                if (p[3] > 120 && ((int)p[0] + p[1] + p[2]) < 330) { rf = x; break; }
            }
            if (rf >= 0 && rf - xr > 1 && rf - xr <= 28)
                for (int x = xr + 1; x < rf; ++x) gap[(size_t)y * w + x] = 1;
        }
        std::vector<unsigned char> nh1;
        DilateMask(newhat, &nh1, w, h, 1);
        for (int i = 0; i < N; ++i) {
            if (gap[i] && d[(size_t)i * 4 + 3] != 0) gap[i] = 0;
            if (nh1[i] && d[(size_t)i * 4 + 3] == 0) gap[i] = 1;
        }
        painted = newhat;
        {
            FurPainter fp = { d, w, furC, true };
            fp(gap);
        }
        for (int i = 0; i < N; ++i) if (gap[i]) painted[i] = 1;
    }
    // 帽身：圣诞红，底下暗、顶上亮，右侧一点点暗面
    for (int i = 0; i < N; ++i) {
        if (!cone[i]) continue;
        const double V = VV[i], U = UU[i];
        const double t = (V - bandC) / std::max(1e-6, coneH);
        const double uc = tipU * t * t;
        double g = (V - (bandC + coneH * 0.05)) / std::max(1e-6, coneH * 0.62);
        g = std::max(0.0, std::min(1.0, g));
        const double shade = std::max(0.0, std::min(1.0, (U - uc) / std::max(1e-6, 0.55 * HatW)));
        unsigned char* p = d + (size_t)i * 4;
        for (int c = 0; c < 3; ++c) {
            double v = kSantaRedD[c] + (kSantaRedL[c] - kSantaRedD[c]) * g;
            v *= (1.0 - 0.12 * shade);
            p[c] = (unsigned char)std::lround(v);
        }
        p[3] = 255;
    }
    // 白毛边 + 毛球：下沿压暗、上沿提亮（做出绒面）
    for (int i = 0; i < N; ++i) {
        if (!band[i] && !pom[i]) continue;
        const double V = VV[i], U = UU[i];
        unsigned char* p = d + (size_t)i * 4;
        const unsigned char* col = kSantaWhite;
        if (band[i]) {
            const double arc = 0.05 * HatW * std::pow(std::min(1.4, std::fabs(U) / std::max(1e-6, hw2)), 2.0);
            const double rel = V - (bandC + arc);
            if (rel < -bandH * 0.22) col = kSantaWhiteD;
            else if (rel > bandH * 0.26) col = kSantaWhiteL;
        } else if ((U - tipU) < -0.15 * rp && V < tipV) {
            col = kSantaWhiteD;
        }
        p[0] = col[0]; p[1] = col[1]; p[2] = col[2]; p[3] = 255;
    }
    // 4) 旧草帽描边残留的半透明细线（细丝）清掉
    {
        std::vector<unsigned char> d12, dp2;
        DilateMask(hat, &d12, w, h, 12);
        DilateMask(painted, &dp2, w, h, 2);
        for (int i = 0; i < N; ++i) {
            if (!d12[i] || dp2[i]) continue;
            unsigned char* p = d + (size_t)i * 4;
            if (p[3] > 0 && p[3] < 250) p[3] = 0;
        }
    }
    // 5) 总清场：旧草帽足迹范围内，凡是"不是新帽子/薄荷绿耳内/眼白/毛衣红"的不透明像素，
    //    一律抹成黑毛。阴影、AA 边、描边弧线全在这一步消失。
    {
        std::vector<unsigned char> d10;
        DilateMask(hat, &d10, w, h, 10);
        for (int i = 0; i < N; ++i) {
            if (!d10[i] || painted[i]) continue;
            unsigned char* p = d + (size_t)i * 4;
            if (p[3] == 0) continue;
            if (straw[i] || warm[i]) { p[3] = 0; continue; }
            if (p[3] <= 120) continue;
            const int r = p[0], g = p[1], b = p[2];
            const int mn = std::min(std::min(r, g), b);
            const bool greenish = (g > r + 10) && (g > 90);
            const bool whiteish = (mn > 150);
            const bool redish = (r > 110) && (r > g + 35);
            if (greenish || whiteish || redish) continue;
            p[0] = furC[0]; p[1] = furC[1]; p[2] = furC[2];
        }
    }
    // 6) 补洞：擦草帽时在脑袋上啃出的缺口，画面外灌不进来，就该是黑毛
    {
        std::vector<unsigned char> freeM((size_t)N, 0);
        std::vector<int> stk;
        for (int x = 0; x < w; ++x) {
            if (d[(size_t)x * 4 + 3] == 0 && !freeM[x]) { freeM[x] = 1; stk.push_back(x); }
            const int j = (h - 1) * w + x;
            if (d[(size_t)j * 4 + 3] == 0 && !freeM[j]) { freeM[j] = 1; stk.push_back(j); }
        }
        for (int y = 0; y < h; ++y) {
            if (d[(size_t)y * w * 4 + 3] == 0 && !freeM[(size_t)y * w]) { freeM[(size_t)y * w] = 1; stk.push_back(y * w); }
            const int j = y * w + (w - 1);
            if (d[(size_t)j * 4 + 3] == 0 && !freeM[j]) { freeM[j] = 1; stk.push_back(j); }
        }
        while (!stk.empty()) {
            const int c = stk.back(); stk.pop_back();
            const int x = c % w, y = c / w;
            const int nb[4] = { (x > 0) ? c - 1 : -1, (x + 1 < w) ? c + 1 : -1,
                                (y > 0) ? c - w : -1, (y + 1 < h) ? c + w : -1 };
            for (int k = 0; k < 4; ++k) {
                const int j = nb[k];
                if (j < 0 || freeM[j]) continue;
                if (d[(size_t)j * 4 + 3] != 0) continue;
                freeM[j] = 1; stk.push_back(j);
            }
        }
        std::vector<unsigned char> hole((size_t)N, 0);
        for (int i = 0; i < N; ++i)
            if (d[(size_t)i * 4 + 3] == 0 && !freeM[i] && !painted[i]) hole[i] = 1;
        FurPainter fp = { d, w, furC, true };
        fp(hole);
    }
    // 7) 描边：外轮廓挨着透明的地方描一圈深棕
    {
        std::vector<unsigned char> solid((size_t)N, 0);
        for (int i = 0; i < N; ++i) if (d[(size_t)i * 4 + 3] > 120) solid[i] = 1;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const int i = y * w + x;
                if (!painted[i] || !solid[i]) continue;
                const bool edge = (x == 0 || !solid[i - 1]) || (x + 1 >= w || !solid[i + 1]) ||
                                  (y == 0 || !solid[i - w]) || (y + 1 >= h || !solid[i + w]);
                if (!edge) continue;
                unsigned char* p = d + (size_t)i * 4;
                p[0] = kSantaOutline[0]; p[1] = kSantaOutline[1]; p[2] = kSantaOutline[2]; p[3] = 255;
            }
    }
}

// 圣诞套装：毛衣换红 + 草帽整个换成真·圣诞帽
static void ApplySantaRGBA(unsigned char* d, int w, int h) {
    const int N = w * h;
    std::vector<unsigned char> hat((size_t)N, 0), warm((size_t)N, 0), dark((size_t)N, 0);
    std::vector<unsigned char> straw((size_t)N, 0), green((size_t)N, 0), white((size_t)N, 0);
    std::vector<unsigned char> alphaM((size_t)N, 0);
    for (int i = 0; i < N; ++i) {
        const unsigned char* p = d + (size_t)i * 4;
        const int r = p[0], g = p[1], b = p[2], a = p[3];
        if (a > 60) alphaM[i] = 1;
        if (a <= 60) continue;
        if (r > 140 && g > 85 && g < 235 && b < 175 && r - b > 45 && (r - g) > 18 && (r - g) < 130 && b < g - 8) hat[i] = 1;
        if (r > 80 && (r - b) > 18 && g < r + 30) warm[i] = 1;
        if (a > 150 && (0.299 * r + 0.587 * g + 0.114 * b) < 70) dark[i] = 1;
        if (r > 110 && (r - b) > 28 && (r - g) > 10 && (r - g) < 150) straw[i] = 1;
        if (a > 120 && g > 60 && (g - r) > 12 && (g - b) > 8) green[i] = 1;
        if (a > 150 && r > 170 && g > 170 && b > 170) white[i] = 1;
    }
    const SantaFrame fr = MakeSantaFrame(hat, dark, white, alphaM, w, h);
    // 分开"毛衣绿"和"耳内那点绿"：耳朵一定在帽檐线之上（v 更大）。
    // 以前按"最大的两块绿"挑毛衣，猫抱着大花把毛衣挡住时，最大的绿反而成了耳朵 → 耳朵被染成红三角。
    {
        std::vector<std::vector<int> > gs;
        FindBlobs(green, w, h, 1, &gs);
        for (size_t k = 0; k < gs.size(); ++k) {
            double sv = 0;
            for (size_t q = 0; q < gs[k].size(); ++q) sv += fr.cy - (double)(gs[k][q] / w);
            sv /= (double)gs[k].size();
            if (fr.ok && sv > fr.vfc + fr.hh * 0.02) {            // 帽檐线以上 = 耳内：保持原画薄荷绿，既不染红也不抹黑
                for (size_t q = 0; q < gs[k].size(); ++q) green[gs[k][q]] = 0;
            }
        }
    }
    // 毛衣（所有留在身上的绿）→ 圣诞红，窄色阶，别放成迷彩
    {
        std::vector<unsigned char> body = green;
        long n = 0;
        for (int i = 0; i < N; ++i) if (body[i]) ++n;
        if (n > 200) {
            long hist[256] = { 0 };
            for (int i = 0; i < N; ++i) {
                if (!body[i]) continue;
                const unsigned char* p = d + (size_t)i * 4;
                int L = (int)(0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2] + 0.5);
                if (L < 0) L = 0;
                if (L > 255) L = 255;
                hist[L]++;
            }
            long a = 0;
            int lo = 0, hi = 255;
            for (int v = 0; v < 256; ++v) { a += hist[v]; if (a >= n * 3 / 100) { lo = v; break; } }
            a = 0;
            for (int v = 0; v < 256; ++v) { a += hist[v]; if (a >= n * 97 / 100) { hi = v; break; } }
            for (int i = 0; i < N; ++i) {
                if (!body[i]) continue;
                unsigned char* p = d + (size_t)i * 4;
                double L = 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2];
                double t = (L - lo) / std::max(1e-3, (double)(hi - lo));
                t = std::max(0.0, std::min(1.0, t));
                for (int c = 0; c < 3; ++c)
                    p[c] = (unsigned char)std::lround(kSantaSwD[c] + (kSantaSwL[c] - kSantaSwD[c]) * t);
            }
        }
    }
    // 围巾：奶白针织的一圈围在"领口"（毛衣上沿），上下各压一条红织边；
    // 再从中间垂下一条奶白+红边的巾尾，才有"围巾"的样子（单圈条纹在这个尺寸上会糊成一串珠子）。
    // 全部只画在毛衣像素上 → 任何姿势都不会溢出猫体；领口行取左右 5 列中位数，不会跟着毛衣起伏画成锯齿。
    {
        long n = 0;
        int bx0 = w, bx1 = -1, by0 = h, by1 = -1;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                if (green[(size_t)y * w + x]) {
                    ++n;
                    if (x < bx0) bx0 = x;
                    if (x > bx1) bx1 = x;
                    if (y < by0) by0 = y;
                    if (y > by1) by1 = y;
                }
        if (n > 300 && bx1 - bx0 > 4 && by1 - by0 > 4 && !g_santaNoScarf) {
            const int bh = by1 - by0 + 1;
            int th = (int)std::lround(bh * 0.085);          // 围巾厚度：约体高 8.5%
            th = std::max(4, std::min(12, th));
            std::vector<int> top((size_t)w, -1);
            for (int x = bx0; x <= bx1; ++x)
                for (int y = by0; y <= by1; ++y)
                    if (green[(size_t)y * w + x]) { top[x] = y; break; }
            auto bandTop = [&](int x) {
                int buf[5], m = 0;
                for (int k = std::max(bx0, x - 2); k <= std::min(bx1, x + 2); ++k)
                    if (top[k] >= 0) buf[m++] = top[k];
                if (!m) return -1;
                std::sort(buf, buf + m);
                return buf[m / 2];
            };
            // 1) 领口那一圈
            for (int x = bx0; x <= bx1; ++x) {
                const int t = bandTop(x);
                if (t < 0) continue;
                for (int y = t; y < t + th && y <= by1; ++y) {
                    if (!green[(size_t)y * w + x]) continue;
                    unsigned char* p = d + ((size_t)y * w + x) * 4;
                    const bool edge = (y == t || y == t + th - 1);
                    const unsigned char* c = edge ? kScarfRedD : kScarfCream;
                    p[0] = c[0]; p[1] = c[1]; p[2] = c[2];
                }
            }
            // 2) 巾尾：从领口中间偏一侧垂下来，宽度约 1.9 倍围巾厚，末端两行收口
            {
                const int xc = (bx0 + bx1) / 2 + (int)std::lround((bx1 - bx0) * 0.10);
                const int half = std::max(2, (int)std::lround(th * 0.95));
                const int t0 = bandTop(std::max(bx0, std::min(bx1, xc)));
                if (t0 > 0) {
                    const int tl = std::max(6, (int)std::lround(th * 2.4));
                    for (int k = 0; k < tl; ++k) {
                        const int y = t0 + th - 1 + k;
                        if (y > by1) break;
                        for (int x = xc - half; x <= xc + half; ++x) {
                            if (x < 0 || x >= w || !green[(size_t)y * w + x]) continue;
                            unsigned char* p = d + ((size_t)y * w + x) * 4;
                            const bool edge = (x == xc - half || x == xc + half || k >= tl - 2);
                            const unsigned char* c = edge ? kScarfRedD : kScarfCream;
                            p[0] = c[0]; p[1] = c[1]; p[2] = c[2];
                        }
                    }
                    // 3) 结：巾尾根部一小块红，压住两边
                    for (int k = 0; k < std::max(2, th / 2); ++k) {
                        const int y = t0 + th - 1 + k;
                        if (y > by1) break;
                        for (int x = xc - half - 1; x <= xc + half + 1; ++x) {
                            if (x < 0 || x >= w || !green[(size_t)y * w + x]) continue;
                            unsigned char* p = d + ((size_t)y * w + x) * 4;
                            const unsigned char* c = (k == 0) ? kScarfRedD : kScarfRed;
                            p[0] = c[0]; p[1] = c[1]; p[2] = c[2];
                        }
                    }
                }
            }
        }
    }
    // 圣诞套装只换衣服：草帽原样保留，不再生成圣诞帽。
    (void)hat; (void)warm; (void)dark; (void)straw;
}

// ---------------------------------------------------------------------------
// 位图
// ---------------------------------------------------------------------------
static Bitmap DecodeResource(int resId) {
    Bitmap b;
    HRSRC r = FindResourceW(g_hInst, MAKEINTRESOURCEW(resId), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    if (!r) return b;
    HGLOBAL hg = LoadResource(g_hInst, r);
    void* p = LockResource(hg);
    int sz = (int)SizeofResource(g_hInst, r);
    int w = 0, h = 0, n = 4;
    stbi_uc* data = stbi_load_from_memory((const stbi_uc*)p, sz, &w, &h, &n, 4);
    if (!data) return b;
    std::vector<stbi_uc> padBuf;
    if (g_santaCtx) {
        // 只在解猫的动作帧时换装（花别跟着变红）。顶上补 kSantaPad 的透明：圣诞帽比草帽高，
        // 原图上方只剩几个像素，不补就被裁掉。底下对齐锚点，补顶不影响猫站在窗沿的位置。
        int hh = h + kSantaPad;
        padBuf.assign((size_t)w * hh * 4, 0);
        std::memcpy(padBuf.data() + (size_t)kSantaPad * w * 4, data, (size_t)w * h * 4);
        stbi_image_free(data);
        data = padBuf.data();
        h = hh;
        ApplySantaRGBA(data, w, h);
    }
    b.w = w; b.h = h;
    b.px.assign((size_t)w * h * 4, 0);
    // stb 输出 RGBA，DIB 需要 BGRA；同时预乘 alpha（UpdateLayeredWindow 需要）
    for (int i = 0; i < w * h; ++i) {
        unsigned char A = data[i * 4 + 3];
        b.px[i * 4 + 0] = (unsigned char)(data[i * 4 + 2] * A / 255);  // B
        b.px[i * 4 + 1] = (unsigned char)(data[i * 4 + 1] * A / 255);  // G
        b.px[i * 4 + 2] = (unsigned char)(data[i * 4 + 0] * A / 255);  // R
        b.px[i * 4 + 3] = A;
    }
    if (!g_santaCtx) stbi_image_free(data);
    return b;
}

static Bitmap ResizeBilinear(const Bitmap& src, double s) {
    Bitmap out;
    out.w = std::max(1, (int)std::lround(src.w * s));
    out.h = std::max(1, (int)std::lround(src.h * s));
    out.px.assign((size_t)out.w * out.h * 4, 0);

    // 大比例缩小时用区域平均（比双线性更干净，边缘不糊）
    if (s < 0.55) {
        for (int y = 0; y < out.h; ++y) {
            int y0 = (int)((double)y * src.h / out.h);
            int y1 = (int)((double)(y + 1) * src.h / out.h);
            if (y1 <= y0) y1 = y0 + 1;
            if (y1 > src.h) y1 = src.h;
            for (int x = 0; x < out.w; ++x) {
                int x0 = (int)((double)x * src.w / out.w);
                int x1 = (int)((double)(x + 1) * src.w / out.w);
                if (x1 <= x0) x1 = x0 + 1;
                if (x1 > src.w) x1 = src.w;
                int n = (x1 - x0) * (y1 - y0);
                unsigned int acc[4] = { 0, 0, 0, 0 };
                for (int sy = y0; sy < y1; ++sy) {
                    const unsigned char* row = &src.px[((size_t)sy * src.w + x0) * 4];
                    for (int sx = 0; sx < x1 - x0; ++sx) {
                        acc[0] += row[sx * 4 + 0];
                        acc[1] += row[sx * 4 + 1];
                        acc[2] += row[sx * 4 + 2];
                        acc[3] += row[sx * 4 + 3];
                    }
                }
                size_t o = ((size_t)y * out.w + x) * 4;
                out.px[o + 0] = (unsigned char)(acc[0] / n);
                out.px[o + 1] = (unsigned char)(acc[1] / n);
                out.px[o + 2] = (unsigned char)(acc[2] / n);
                out.px[o + 3] = (unsigned char)(acc[3] / n);
            }
        }
        return out;
    }

    double sx = (double)src.w / out.w, sy = (double)src.h / out.h;
    for (int y = 0; y < out.h; ++y) {
        double fy = (y + 0.5) * sy - 0.5;
        int y0 = (int)std::floor(fy);
        double ty = fy - y0;
        int y1 = std::min(src.h - 1, y0 + 1);
        y0 = std::max(0, std::min(src.h - 1, y0));
        for (int x = 0; x < out.w; ++x) {
            double fx = (x + 0.5) * sx - 0.5;
            int x0 = (int)std::floor(fx);
            double tx = fx - x0;
            int x1 = std::min(src.w - 1, x0 + 1);
            x0 = std::max(0, std::min(src.w - 1, x0));
            size_t o = ((size_t)y * out.w + x) * 4;
            for (int c = 0; c < 4; ++c) {
                double v00 = src.px[((size_t)y0 * src.w + x0) * 4 + c];
                double v01 = src.px[((size_t)y0 * src.w + x1) * 4 + c];
                double v10 = src.px[((size_t)y1 * src.w + x0) * 4 + c];
                double v11 = src.px[((size_t)y1 * src.w + x1) * 4 + c];
                double v = (v00 * (1 - tx) + v01 * tx) * (1 - ty) +
                           (v10 * (1 - tx) + v11 * tx) * ty;
                out.px[o + c] = (unsigned char)std::max(0.0, std::min(255.0, v));
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// 素材加载 / 缩放
// ---------------------------------------------------------------------------
static void LoadActions() {
    g_santaCtx = g_santa;                 // 这一段解出来的都是猫，按套装换色
    g_actions.resize(kActionCount);
    for (int i = 0; i < kActionCount; ++i) {
        Action& a = g_actions[i];
        a.def = kDefs[i];
        a.raw.clear();
        g_santaNoScarf = (i == A_SLEEP);       // 趴睡是横躺的，围巾会落到背上，这一套不围
        for (int f = 0; f < a.def.frames; ++f) {
            Bitmap b = DecodeResource(a.def.baseId + f + 1);
            if (b.w == 0) {
                // 缺帧时用第一帧兜底，避免伸手就崩
                if (!a.raw.empty()) b = a.raw[0];
                else { b.w = 8; b.h = 8; b.px.assign(8 * 8 * 4, 0); }
            }
            a.raw.push_back(b);
        }
        Log("load %-6s frames=%d first=%dx%d", a.def.name, a.def.frames, a.raw[0].w, a.raw[0].h);
    }

    // 落地动作不单独出素材：直接复用已有的三张图（压扁贴地 / 半蹲 / 站直），保证和现有素材同一套比例
    {
        Action& land = g_actions[A_LAND];
        land.raw.clear();
        land.raw.push_back(g_actions[A_DROP].raw[1]);    // 落地瞬间被压扁
        land.raw.push_back(g_actions[A_CLIMB].raw[0]);   // 弹起半蹲
        land.raw.push_back(g_actions[A_IDLE].raw[0]);    // 站稳
        Log("load land   frames=%d built from drop/climb/idle", (int)land.raw.size());
    }
    g_santaCtx = false;                   // 后面的花 / 蝴蝶素材不受影响
}

static std::vector<Bitmap> g_crawlFlip;
static std::vector<Bitmap> g_wallFlip;      // 趴墙爬：右边窗沿用镜像帧
static std::vector<Bitmap> g_leapFlip;      // 起跳 / 翻上沿同样跟着左右镜像
static std::vector<Bitmap> g_ledgeFlip;
static std::vector<Bitmap> g_swatFlip;      // 抓蝴蝶：鼠标在左边时用镜像帧
static std::vector<Bitmap> g_pounceFlip;
static std::vector<Bitmap> g_reachFlip;
static std::vector<Bitmap> g_jumpFlip;
static std::vector<Bitmap> g_stalkFlip;
static std::vector<Bitmap> g_tendFlip;       // 照料：站在花的右边时用镜像帧（伸爪的那只手要朝向花）
static std::vector<Bitmap> g_swingFlip;      // 被拎着甩：往另一边甩时用镜像帧（四肢朝甩的反方向飘）
static std::vector<Bitmap> g_flungFlip;      // 甩飞出去：按自转方向取镜像
static bool g_swingMirror = false;           // 当前这一帧用镜像姿势
static int g_ledgeW = 0;                    // A_LEDGE 帧宽（缩放后）
static int g_wallW = 0;                     // A_WALL 帧宽（缩放后）
static int g_wallPawR = 0;                  // 原始帧里"爪子那一侧"离左边缘的像素数（原图爪子在右）

static Bitmap FlipH(const Bitmap& src) {
    Bitmap o; o.w = src.w; o.h = src.h;
    o.px.assign((size_t)src.w * src.h * 4, 0);
    for (int y = 0; y < src.h; ++y)
        for (int x = 0; x < src.w; ++x)
            for (int c = 0; c < 4; ++c)
                o.px[((size_t)y * o.w + x) * 4 + c] = src.px[((size_t)y * src.w + (src.w - 1 - x)) * 4 + c];
    return o;
}

static void RebuildScaled() {
    for (auto& a : g_actions) {
        a.scaled.clear();
        for (auto& b : a.raw) a.scaled.push_back(ResizeBilinear(b, g_scale));
    }
    g_crawlFlip.clear();
    for (auto& b : g_actions[A_CRAWL].scaled) g_crawlFlip.push_back(FlipH(b));
    g_wallFlip.clear();
    for (auto& b : g_actions[A_WALL].scaled) g_wallFlip.push_back(FlipH(b));
    g_leapFlip.clear();
    for (auto& b : g_actions[A_LEAP].scaled) g_leapFlip.push_back(FlipH(b));
    g_ledgeFlip.clear();
    for (auto& b : g_actions[A_LEDGE].scaled) g_ledgeFlip.push_back(FlipH(b));
    g_swatFlip.clear();
    for (auto& b : g_actions[A_SWAT].scaled) g_swatFlip.push_back(FlipH(b));
    g_pounceFlip.clear();
    for (auto& b : g_actions[A_POUNCE].scaled) g_pounceFlip.push_back(FlipH(b));
    g_reachFlip.clear();
    for (auto& b : g_actions[A_REACH].scaled) g_reachFlip.push_back(FlipH(b));
    g_jumpFlip.clear();
    for (auto& b : g_actions[A_JUMP].scaled) g_jumpFlip.push_back(FlipH(b));
    g_stalkFlip.clear();
    for (auto& b : g_actions[A_STALK].scaled) g_stalkFlip.push_back(FlipH(b));
    g_tendFlip.clear();
    for (auto& b : g_actions[A_TEND].scaled) g_tendFlip.push_back(FlipH(b));
    g_swingFlip.clear();
    for (auto& b : g_actions[A_SWING].scaled) g_swingFlip.push_back(FlipH(b));
    g_flungFlip.clear();
    for (auto& b : g_actions[A_FLUNG].scaled) g_flungFlip.push_back(FlipH(b));
    g_ledgeW = 0;
    for (auto& b : g_actions[A_LEDGE].scaled) g_ledgeW = std::max(g_ledgeW, b.w);
    // 爬墙帧不对称：猫爪压在图像右侧、左边留白。记下这两个尺寸，
    // 摆位置时按"爪尖"对齐窗口外框线，而不是按图宽居中，否则整只猫会偏出一截。
    g_wallW = 0; g_wallPawR = 0;
    g_wallTopPawDrop = 0;
    std::vector<int> drops;
    for (auto& b : g_actions[A_WALL].scaled) {
        if (b.w <= 0) continue;
        int right = 0;
        for (int y = 0; y < b.h; ++y)
            for (int x = b.w - 1; x >= 0; --x) {
                if (b.px[((size_t)y * b.w + x) * 4 + 3] > 8) { if (x + 1 > right) right = x + 1; break; }
            }
        g_wallW = std::max(g_wallW, b.w);
        g_wallPawR = std::max(g_wallPawR, right);
        // 抓框的那只手在图里最高的位置：爬到"这只手到窗角"就算爬到位，
        // 再往上爬就成了贴着框线往上飞（用户说的"已经爬上来了却还在爬"）。
        // 只认"成片的深色"——草帽帽檐也伸到画面右侧，但它只是 2px 的描边，不是一块实心的爪子
        int x0 = b.w - std::max(6, b.w / 8);
        int topY = b.h;
        for (int x = x0; x < b.w; ++x) {
            int run = 0, hit = -1;
            for (int y = 0; y < b.h; ++y) {
                const unsigned char* s = &b.px[((size_t)y * b.w + x) * 4];
                bool dark = s[3] > 8 && s[0] <= 96 && s[1] <= 96 && s[2] <= 96;
                run = dark ? run + 1 : 0;
                if (run >= 8) { hit = y - 7; break; }
            }
            if (hit >= 0 && hit < topY) topY = hit;
        }
        drops.push_back(b.h - topY);
    }
    if (!drops.empty()) {
        std::sort(drops.begin(), drops.end());
        g_wallTopPawDrop = drops[drops.size() / 2];
    }
    Log("wall frame w=%d pawRight=%d topPawDrop=%d", g_wallW, g_wallPawR, g_wallTopPawDrop);
    // 三套攀爬动作的"爪侧"留白不一样：爬墙那 12 帧是贴边画的（爪子压在画布右边缘），
     // 起跳 3 帧、翻上沿 6 帧是整幅居中画的（爪子离画布边还有一截）。
     // 换动作时只按画布边对齐，爪子就会横向蹦一下、或者整只猫离框线一截像悬空。
     // 把留白量出来，按"爪侧内容边缘"对齐，三套动作就接得上。
    auto NearPad = [](const std::vector<Bitmap>& v, int idx) -> int {
        if (v.empty()) return 0;
        if (idx < 0 || idx >= (int)v.size()) idx = (int)v.size() - 1;
        const Bitmap& b = v[idx];
        if (b.w <= 0 || b.h <= 0) return 0;
        int maxX = -1;
        for (int y = 0; y < b.h; ++y)
            for (int x = b.w - 1; x >= 0; --x)
                if (b.px[((size_t)y * b.w + x) * 4 + 3] > 8) { if (x > maxX) maxX = x; break; }
        return b.w - 1 - maxX;
    };
    g_wallNearPad = NearPad(g_actions[A_WALL].scaled, 0);
    g_leapNearPad = NearPad(g_actions[A_LEAP].scaled, -1);
    g_ledgeNearPad = NearPad(g_actions[A_LEDGE].scaled, 0);
    Log("near pad wall=%d leap=%d ledge=%d", g_wallNearPad, g_leapNearPad, g_ledgeNearPad);
    if (!g_actions[A_LEDGE].scaled.empty())
        Log("ledge frame w=%d h=%d n=%d", g_ledgeW, g_actions[A_LEDGE].scaled[0].h,
            (int)g_actions[A_LEDGE].scaled.size());
}

// 切换圣诞套装后重建整套素材（改色发生在解码阶段，所以要重新解一遍）
static void ReloadCatArt() {
    LoadActions();
    RebuildScaled();
    Log("cat art reloaded santa=%d", g_santa ? 1 : 0);
}

// ---------------------------------------------------------------------------
// 植物素材
// ---------------------------------------------------------------------------
static Bitmap MakeWilted(const Bitmap& src) {
    Bitmap o = src;
    for (size_t i = 0; i < o.px.size(); i += 4) {
        if (o.px[i + 3] == 0) continue;
        o.px[i + 0] = (unsigned char)(o.px[i + 0] * 0.56);   // B 压掉
        o.px[i + 1] = (unsigned char)(o.px[i + 1] * 0.82);   // G 略压
        o.px[i + 2] = (unsigned char)(o.px[i + 2] * 0.98);   // R 保留 → 偏黄蔫掉
    }
    return o;
}

static void LoadPlantArt() {
    int n = kFlowerCount * 3;
    g_plantArt.resize(n);
    for (int i = 0; i < n; ++i) {
        Bitmap b = DecodeResource(2001 + i);
        if (b.w == 0) { b.w = 4; b.h = 4; b.px.assign(16, 0); }
        g_plantArt[i].raw = b;
        Log("plant %d %dx%d", i + 1, b.w, b.h);
    }
}

// 蝴蝶素材：4 种花纹（帝王橘 / 奶黄 / 天蓝 / 珊瑚粉），俯视展翅、白底抠干净
static void LoadBflyArt() {
    g_rbRaw.resize(4);
    for (int i = 0; i < 4; ++i) {
        Bitmap b = DecodeResource(3301 + i);
        if (b.w == 0) { b.w = 4; b.h = 4; b.px.assign(16, 0); }
        g_rbRaw[i] = b;
        Log("bfly art %d %dx%d", i + 1, b.w, b.h);
    }
}

// 蝴蝶按"翼展 26 DIP"缩放（比猫身宽小一半，远看才像只真蝴蝶），仍跟花朵滑杆轻微同步
static void RebuildBflyArt() {
    g_rbArt.assign(g_rbRaw.size(), Bitmap());
    double want = 26.0 * (g_dpi / 96.0) * std::max(0.8, std::min(1.6, g_plantMul));
    int W = 8, H = 8;
    for (size_t i = 0; i < g_rbRaw.size(); ++i) {
        Bitmap& r = g_rbRaw[i];
        if (r.w <= 0) continue;
        g_rbArt[i] = ResizeBilinear(r, want / (double)r.w);
        W = std::max(W, g_rbArt[i].w);
        H = std::max(H, g_rbArt[i].h);
    }
    g_rbCW = W + 4;                 // 扇翅膀要横向压缩，画布按整只算
    g_rbCH = H + 4;
    Log("bfly scaled %dx%d canvas %dx%d", W, H, g_rbCW, g_rbCH);
}

static void RebuildPlants() {
    // 三个生长阶段的高度差不要拉太开：嫩芽给一点"补偿放大"，小屏上才看得清
    static const double kStageBoost[3] = { 1.45, 1.15, 1.00 };
    for (int i = 0; i < (int)g_plantArt.size(); ++i) {
        PlantSprite& p = g_plantArt[i];
        if (p.raw.w == 0) continue;
        double s = g_plantScale * kStageBoost[i % 3];
        p.s = ResizeBilinear(p.raw, s);
        p.w = MakeWilted(p.s);
        Log("plant scaled %dx%d (scale=%.4f)", p.s.w, p.s.h, s);
    }
    // 花园条高度跟着最高的那一株走（留 6 DIP 给叶尖/草梢），花调大时不会切掉花头
    int tallest = 0;
    for (auto& p : g_plantArt) tallest = std::max(tallest, p.s.h);
    g_gardenH = std::max((int)(35 * g_dpi / 96.0), tallest + (int)(6 * g_dpi / 96.0));
    RebuildBflyArt();
}

// ---------------------------------------------------------------------------
// 档位设置：落盘到 %APPDATA%\窗口园丁\config.ini
// ---------------------------------------------------------------------------
static void ConfigPath(WCHAR* out, int n) {
    WCHAR base[MAX_PATH] = { 0 };
    if (!GetEnvironmentVariableW(L"APPDATA", base, MAX_PATH)) lstrcpyW(base, L"."); 
    out[0] = 0;
    lstrcpynW(out, base, n);
    lstrcatW(out, L"\\窗口园丁\\config.ini");
}

// 开机自启：只动 HKCU\Software\Microsoft\Windows\CurrentVersion\Run，不需要管理员权限
static void ApplyAutoStart() {
    HKEY k = nullptr;
    const WCHAR* kRun = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRun, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr)
        != ERROR_SUCCESS) {
        Log("autostart: open reg fail %lu", GetLastError());
        return;
    }
    if (g_autoStart) {
        WCHAR exe[MAX_PATH] = { 0 };
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        WCHAR val[MAX_PATH + 8];
        _snwprintf(val, MAX_PATH + 8, L"\"%s\"", exe);      // 路径带空格也起得来
        LSTATUS st = RegSetValueExW(k, L"窗口园丁", 0, REG_SZ, (const BYTE*)val,
                                    (DWORD)((lstrlenW(val) + 1) * sizeof(WCHAR)));
        Log("autostart on -> %ld", st);
    } else {
        LSTATUS st = RegDeleteValueW(k, L"窗口园丁");
        Log("autostart off -> %ld", st);
    }
    RegCloseKey(k);
}

// 只读「圣诞套装」这一项：必须在 LoadActions() 之前调用，改色是在解码那一步做的
static void PeekSantaFlag() {
    WCHAR path[MAX_PATH]; ConfigPath(path, MAX_PATH);
    g_santa = GetPrivateProfileIntW(L"look", L"santa", 0, path) != 0;
}

// 把 "30:7:2 75:6:2 ..." 解析成 g_flowerPlan（LoadConfig 与"改动前补读磁盘"共用）
static void ParsePlanText(const WCHAR* plan) {
    g_flowerPlan.clear();
    WCHAR* p = (WCHAR*)plan;
    while (*p) {
        while (*p == L' ') ++p;
        if (!*p) break;
        int u = _wtoi(p);
        WCHAR* c = p;
        while (*c && *c != L':' && *c != L' ') ++c;
        int sp = -1, st = 2;
        if (*c == L':') {
            sp = _wtoi(c + 1);
            WCHAR* c2 = c + 1;
            while (*c2 && *c2 != L':' && *c2 != L' ') ++c2;
            if (*c2 == L':') st = _wtoi(c2 + 1);
        }
        while (*p && *p != L' ') ++p;
        // u 可以大于 1（千分比超过 1000）：那一片是花园条右侧光长草的区域
        if (sp >= 0 && sp < kFlowerCount && u >= 30 && u <= 1100)
            g_flowerPlan.push_back(FlowerPlan{ u / 1000.0, sp, std::max(0, std::min(2, st)) });
    }
    std::sort(g_flowerPlan.begin(), g_flowerPlan.end(),
              [](const FlowerPlan& a, const FlowerPlan& b) { return a.u < b.u; });
    g_planMode = !g_flowerPlan.empty();
    Log("config plan n=%d", (int)g_flowerPlan.size());
}

// 种花/拔花前先补读磁盘上的花单。内存里没有、磁盘上有（旧版本或异常把内存写丢过），
// 一律以磁盘为准；绝不能拿"当前窗口显示的那几朵"重建花单——窄窗口显示不全时，
// 那样会把显示不下、暂时藏起来的花一起抹掉（用户报的"拔一朵，附近几朵全没了"就是这个）。
static void EnsurePlanLoaded() {
    if (g_planMode && !g_flowerPlan.empty()) return;
    WCHAR path[MAX_PATH]; ConfigPath(path, MAX_PATH);
    WCHAR plan[1024] = { 0 };
    GetPrivateProfileStringW(L"flowers", L"plan", L"", plan, 1024, path);
    if (!plan[0]) return;
    ParsePlanText(plan);
    Log("plan reloaded from disk n=%d", (int)g_flowerPlan.size());
}

static void LoadConfig() {
    WCHAR path[MAX_PATH]; ConfigPath(path, MAX_PATH);
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return;
    // cat 存的是千分比（1250 = 1.25×）；老配置里是 0/1/2 三档，统一迁移到新的默认"大"
    int cat = (int)GetPrivateProfileIntW(L"size", L"cat", 1250, path);
    if (cat >= 0 && cat <= 2) cat = 1250;
    g_catMul = std::max(kCatMin, std::min(kCatMax, cat / 1000.0));
    int lawn = (int)GetPrivateProfileIntW(L"size", L"lawn", 550, path);
    if (lawn > 1000) lawn = 1000;
    g_lawn = std::max(0, std::min(1000, lawn)) / 1000.0;
    int plant = (int)GetPrivateProfileIntW(L"size", L"plant", 1000, path);
    if (plant >= 0 && plant <= 2) plant = 1000;             // 老档位 0/1/2
    g_plantMul = std::max(kPlantMin, std::min(kPlantMax, plant / 1000.0));
    // 圣诞套装：0 默认造型 / 1 圣诞红衣 + 围巾
    g_santa = GetPrivateProfileIntW(L"look", L"santa", 0, path) != 0;
    // 两个新开关：默认都关
    g_gameMode  = GetPrivateProfileIntW(L"opt", L"game", 0, path) != 0;
    g_autoStart = GetPrivateProfileIntW(L"opt", L"auto", 0, path) != 0;
    // 每朵花手选的物种：12 个槽位、空格分隔，-1 表示没指定（走默认搭配）
    WCHAR slots[160] = { 0 };
    GetPrivateProfileStringW(L"flowers", L"slots", L"", slots, 160, path);
    if (slots[0]) {
        int k = 0;
        WCHAR* p = slots;
        while (*p && k < 12) {
            while (*p == L' ') ++p;
            if (!*p) break;
            int v = _wtoi(p);
            g_pickSlots[k++] = (v >= 0 && v < kFlowerCount) ? v : -1;
            while (*p && *p != L' ') ++p;
        }
    }
    Log("config cat=%.3f lawn=%.3f plant=%.3f", g_catMul, g_lawn, g_plantMul);
    // 用户自己种的花圃：plan=120:0 300:3 ...（u 存千分比，冒号后面是物种）
    WCHAR plan[1024] = { 0 };
    GetPrivateProfileStringW(L"flowers", L"plan", L"", plan, 1024, path);
    if (plan[0]) ParsePlanText(plan);
}

static void SaveConfig() {
    WCHAR path[MAX_PATH]; ConfigPath(path, MAX_PATH);
    // 写之前先留一份上一版（config.ini.bak）：哪次写坏了还能从这儿捞回来
    {
        WCHAR bak[MAX_PATH]; lstrcpynW(bak, path, MAX_PATH);
        lstrcatW(bak, L".bak");
        CopyFileW(path, bak, FALSE);
    }
    WCHAR dir[MAX_PATH]; lstrcpyW(dir, path);
    WCHAR* last = nullptr;
    for (WCHAR* p = dir; *p; ++p) if (*p == L'\\') last = p;
    if (last) *last = 0;
    CreateDirectoryW(dir, nullptr);
    WCHAR v[16];
    _snwprintf(v, 16, L"%d", (int)std::lround(g_catMul * 1000.0));
    WritePrivateProfileStringW(L"size", L"cat", v, path);
    _snwprintf(v, 16, L"%d", (int)std::lround(g_lawn * 1000.0));
    WritePrivateProfileStringW(L"size", L"lawn", v, path);
    _snwprintf(v, 16, L"%d", (int)std::lround(g_plantMul * 1000.0));
    WritePrivateProfileStringW(L"size", L"plant", v, path);
    WritePrivateProfileStringW(L"look", L"santa", g_santa ? L"1" : L"0", path);
    WritePrivateProfileStringW(L"opt", L"game", g_gameMode ? L"1" : L"0", path);
    WritePrivateProfileStringW(L"opt", L"auto", g_autoStart ? L"1" : L"0", path);
    // 每朵花手选的物种
    WCHAR slots[160] = { 0 };
    for (int i = 0; i < 12; ++i) {
        WCHAR t[8];
        _snwprintf(t, 8, L"%d", g_pickSlots[i]);
        lstrcatW(slots, t);
        if (i < 11) lstrcatW(slots, L" ");
    }
    WritePrivateProfileStringW(L"flowers", L"slots", slots, path);
    // 自己种的花圃
    if (g_planMode && !g_flowerPlan.empty()) {
        WCHAR plan[1024] = { 0 };
        for (int i = 0; i < (int)g_flowerPlan.size(); ++i) {
            WCHAR t[24];
            _snwprintf(t, 24, L"%d:%d:%d", (int)std::lround(g_flowerPlan[i].u * 1000.0),
                       g_flowerPlan[i].sp, g_flowerPlan[i].st);
            lstrcatW(plan, t);
            if (i + 1 < (int)g_flowerPlan.size()) lstrcatW(plan, L" ");
        }
        WritePrivateProfileStringW(L"flowers", L"plan", plan, path);
        Log("config saved plan n=%d", (int)g_flowerPlan.size());
    } else {
        WritePrivateProfileStringW(L"flowers", L"plan", nullptr, path);   // 拔光了：删掉这一段，回到自动铺
    }
    Log("config saved cat=%.3f lawn=%.3f plant=%.3f", g_catMul, g_lawn, g_plantMul);
}

// 只重算比例 + 重建缩放图（拖滑块时高频调用）
static void ApplyCatScale() {
    g_scale = (41.0 * g_dpi / 96.0) / kHatSpec * g_catMul;
    RebuildScaled();
}

// 只重建植物（拖"花朵大小"滑块时高频调用）
static void ApplyPlantScale() {
    g_plantScale = (30.0 * g_dpi / 96.0) / kPlantSpec * g_plantMul;
    RebuildPlants();
}

// 启动 / DPI 变化时整体重算
static void ApplyScales() {
    g_scale = (41.0 * g_dpi / 96.0) / kHatSpec * g_catMul;
    g_plantScale = (30.0 * g_dpi / 96.0) / kPlantSpec * g_plantMul;
    RebuildScaled();
    RebuildPlants();
    Log("apply scales cat=%.2f dpi=%d", g_catMul, g_dpi);
}

// ---------------------------------------------------------------------------
// 窗口信息
// ---------------------------------------------------------------------------
static bool GetVisualRect(HWND h, RECT* out) {
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, out, sizeof(RECT))) || out->right <= out->left) {
        return GetWindowRect(h, out) ? true : false;
    }
    return true;
}

static bool IsCloaked(HWND h) {
    DWORD v = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &v, sizeof(v))) && v) return true;
    return false;
}

static bool IsOurProcessWindow(HWND h) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    return pid == GetCurrentProcessId();
}

static bool IsValidTarget(HWND h) {
    if (!h || !IsWindow(h) || !IsWindowVisible(h)) return false;
    if (h == g_sprite || IsOurProcessWindow(h)) return false;
    if (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return false;
    if ((GetWindowLongW(h, GWL_STYLE) & WS_CAPTION) != WS_CAPTION) return false;   // 无标题栏的窗口不长植物
    if (IsCloaked(h)) return false;
    if (IsIconic(h)) return false;
    RECT r; GetVisualRect(h, &r);
    if (r.right - r.left < 240 || r.bottom - r.top < 60) return false;
    return true;
}

static BOOL CALLBACK EnumProcPick(HWND h, LPARAM lp) {
    if (IsValidTarget(h)) {
        *(HWND*)lp = h;
        return FALSE;
    }
    return TRUE;
}

static HWND PickTarget() {
    HWND fg = GetForegroundWindow();
    if (IsValidTarget(fg)) return fg;
    // 前台不是"能挂牌"的窗口（桌面、任务栏、无标题栏的窗口、切窗瞬间的空白）：
    // 手里这个还好好活着就别乱换 —— 原来直接去 EnumWindows 抓 z 序第一个，
    // 结果草坪会莫名跳到后面某个窗口上（用户报的"草坪没显示在当前窗口"）。
    if (IsValidTarget(g_target)) return g_target;
    HWND found = nullptr;
    EnumWindows(EnumProcPick, (LPARAM)&found);
    return found;
}

// "猫停在任务栏时记住的那个窗口"要连进程号一起记：句柄值会被系统回收复用，
// 光比句柄的话，关光所有窗口再新开一个很可能撞上同一个值 → 猫以为"还是刚才那个窗口"，
// 就不往回爬，草坪也就一直留在任务栏上（用户报的"重开窗口草坪没回来"）
static void SetStayWin(HWND h) {
    g_stayWin = h;
    g_stayPid = 0;
    g_stayUntil = h ? GetTickCount64() + 3000 : 0;
    ZeroMemory(&g_stayRect, sizeof(g_stayRect));
    if (h) {
        GetWindowThreadProcessId(h, &g_stayPid);
        GetVisualRect(h, &g_stayRect);
    }
}

// 记住的那个窗口还是"同一个窗口"吗？句柄值 + 进程号 + 位置都得对得上。
// "关光所有窗口再重开"时，旧窗口的句柄值很可能被新窗口回收复用，
// 位置/进程只要有一项对不上就当成新窗口——草坪才会跟着猫回到新窗口上。
static bool StaySameWindow() {
    if (!g_stayWin) return false;
    if (!IsWindow(g_stayWin) || !IsWindowVisible(g_stayWin) || IsIconic(g_stayWin) || IsCloaked(g_stayWin))
        return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(g_stayWin, &pid);
    if (pid != g_stayPid) return false;
    RECT r;
    if (!GetVisualRect(g_stayWin, &r)) return false;
    const int tol = (int)(24 * g_dpi / 96.0);
    if (std::abs((int)r.left - (int)g_stayRect.left) > tol) return false;
    if (std::abs((int)r.top - (int)g_stayRect.top) > tol) return false;
    if (std::abs((int)(r.right - r.left) - (int)(g_stayRect.right - g_stayRect.left)) > tol) return false;
    return true;
}

// 没有能站的窗口时（全是最小化 / 关光了 / 纯桌面）猫的家：屏幕右下角，坐在任务栏上、托盘左边一点
static int HomeX() {
    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int lo = wa.left + (int)(40 * g_dpi / 96.0);
    int x = wa.right - (int)(90 * g_dpi / 96.0);
    // 任务栏在屏幕下半边、且托盘在右边：就贴着托盘左侧坐，别压住托盘图标和时钟
    HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (tray) {
        HWND tn = FindWindowExW(tray, nullptr, L"TrayNotifyWnd", nullptr);
        RECT tr;
        if (tn && GetWindowRect(tn, &tr) && tr.right > tr.left && tr.top > wa.top + (wa.bottom - wa.top) / 2
            && tr.left > (wa.left + wa.right) / 2) {
            x = tr.left - (int)(68 * g_dpi / 96.0);      // 大半个猫身留白，整只猫落在托盘左边
        }
    }
    if (x < lo) x = lo;
    if (x > wa.right - (int)(30 * g_dpi / 96.0)) x = wa.right - (int)(30 * g_dpi / 96.0);
    return x;
}

// 桌面"地面"别正好压在任务栏上沿：留几个像素，猫爪才整只踩在任务栏顶上。
// 不抬的话脚掌正好和任务栏/草坪那一层重合，被前头那层吃掉一截，看着就是"脚陷进任务栏、卡在那儿"
static int DeskFloorLift() {
    int v = (int)std::lround(7 * g_dpi / 96.0);
    return v < 4 ? 4 : v;
}

// 桌面地面 y：任务栏顶面再往上留几像素；花园落到任务栏上时再抬到草坪"顶上"，
// 不然猫站在草坪里、半截腿被草埋住（用户看到的就是"脚陷进去、卡在那儿"）
static int DeskFloorY(int workBottom) {
    int lift = DeskFloorLift();
    if (g_gardenMode == 1 && g_gardenVisible) {
        // 草坪条实际草尖离底边的高度（跟 DrawMoss 里 baseH/blade 同一套公式）
        int lawnH = (int)std::lround((8.0 + 6.0 * g_lawn) * g_dpi / 96.0);
        if (lawnH > lift) lift = lawnH;
    }
    return workBottom - lift;
}

static void EnterState(int s);      // 前置声明：UpdateEdge 里"地面没了"要切下落状态

static void UpdateEdge() {

    RECT r;
    // 目标窗口"没了"的三种样子都要认：句柄失效、被最小化、被藏掉/尺寸塌成 0（DWM 会给个 0,0 的假矩形）
    bool hadTarget = g_target != nullptr;
    bool hasTarget = g_target && IsWindow(g_target) && IsWindowVisible(g_target) && !IsIconic(g_target)
                     && GetVisualRect(g_target, &r) && r.right - r.left >= 120 && r.bottom - r.top >= 40;
    bool noRoom = false;                       // 窗口顶边贴着屏幕顶（最大化/全屏/贴边）：上面站不了猫
    if (hasTarget) {
        HMONITOR mon = MonitorFromWindow(g_target, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
        if (mon && GetMonitorInfoW(mon, &mi)) {
            int need = g_gardenH > 0 ? g_gardenH : (int)std::lround(34 * g_dpi / 96.0);
            if (r.top - (int)mi.rcMonitor.top < need + 2) noRoom = true;
        }
    }
    if (!hasTarget || noRoom) {
        // 兜底：坐在任务栏上沿，默认待在右下角
        RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        int newFloor = DeskFloorY(wa.bottom);
        double fromY = (double)g_edgeY;
        r = wa;
        g_edgeY = newFloor;
        g_edgeX0 = wa.left + 40;
        g_edgeX1 = wa.right - 40;
        g_targetRect = wa;
        if (!hasTarget) g_target = nullptr;
        if (hadTarget && !noRoom) {            // 刚丢了窗台：直接去右下角待着，别留在窗口原来的位置
            g_x = (double)HomeX();
            g_dir = -1;
        }
        // 原来脚下那块"地"没了（窗口被最大化/贴到屏幕顶端）：别整只瞬移到任务栏，
        // 按重力从旧窗沿掉下去，落地再走 —— 瞬移看着太假
        if (noRoom && !g_dragging && !g_dropFalling && !g_rotMode
            && g_state != A_DROP && g_state != A_FALL
            && newFloor - fromY > 120.0 * g_dpi / 96.0) {
            if (g_x < g_edgeX0) g_x = (double)g_edgeX0;
            if (g_x > g_edgeX1) g_x = (double)g_edgeX1;
            g_dropCx0 = g_x; g_dropCx1 = g_x;
            g_dropFootY0 = fromY;
            g_dropFootY1 = (double)newFloor;
            g_dropT = 0.0;
            double dist = std::fabs(g_dropFootY1 - g_dropFootY0);
            g_dropDur = std::sqrt(2.0 * dist / 9000.0);
            if (g_dropDur > 0.62) g_dropDur = 0.62;
            if (g_dropDur < 0.18) g_dropDur = 0.18;
            EnterState(A_FALL);
            g_dropFalling = true;
            Log("floor gone: fall %.0f -> %.0f", fromY, (double)newFloor);
        }
        return;
    }
    g_targetRect = r;
    g_edgeY = r.top;
    int margin = (int)(16 * g_dpi / 96.0);
    int btnZone = (int)(132 * g_dpi / 96.0);      // 右上角最小化/最大化/关闭
    g_edgeX0 = r.left + margin;
    g_edgeX1 = r.right - margin - btnZone;
    if (g_edgeX1 < g_edgeX0 + 20) g_edgeX1 = r.right - margin;
    // 窗口可能有一半在屏幕外：把活动范围裁到显示器可见区域内，别让猫走出去
    {
        HMONITOR mon = MonitorFromWindow(g_target, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
        if (mon && GetMonitorInfoW(mon, &mi)) {
            int lo = mi.rcMonitor.left + (int)(8 * g_dpi / 96.0);
            int hi = mi.rcMonitor.right - (int)(8 * g_dpi / 96.0);
            if (g_edgeX0 < lo) g_edgeX0 = lo;
            if (g_edgeX1 > hi) g_edgeX1 = hi;
            if (g_edgeX1 < g_edgeX0) g_edgeX1 = g_edgeX0;
        }
    }
    if (g_x < g_edgeX0) g_x = (double)g_edgeX0;
    if (g_x > g_edgeX1) g_x = (double)g_edgeX1;
}

static int MonitorDpi(HWND h) {
    static PFN_GetDpiForWindow pfn = nullptr;
    if (!pfn) {
        HMODULE u = GetModuleHandleW(L"user32.dll");
        pfn = (PFN_GetDpiForWindow)GetProcAddress(u, "GetDpiForWindow");
    }
    if (pfn && h) {
        UINT d = pfn(h);
        if (d >= 72) return (int)d;
    }
    HDC dc = GetDC(nullptr);
    int d = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(nullptr, dc);
    return d ? d : 96;
}

// ---------------------------------------------------------------------------
// 眼神：瞳孔跟着鼠标走
// ---------------------------------------------------------------------------
// 素材是平涂的：眼白 ≈ 一块白色椭圆，瞳孔 ≈ 一块几乎撑满它的黑斑。所以不用另出一套
// "眼珠往左/往右"的帧，直接在画面上按下面的几何把眼白重刷一遍、再把瞳孔画到偏向
// 光标的位置。数值都是各帧原始图的像素坐标（帽檐 200 那一套），运行时按缩放比换算。
struct EyeDef { float cx, cy, rx, ry, pr, ox, oy; };

static const EyeDef kEyeIdle0[] = {
    {  72.0f, 100.0f, 21.5f, 21.5f, 15.5f,  0.13f, -0.05f },
    { 142.0f,  97.5f, 21.5f, 22.0f, 16.0f, -0.08f, -0.05f },
};
static const EyeDef kEyeIdle1[] = {
    {  69.0f,  92.0f, 21.5f, 21.5f, 15.8f,  0.11f, -0.05f },
    { 139.0f,  91.5f, 22.5f, 22.0f, 16.0f, -0.08f, -0.06f },
};
static const EyeDef kEyeIdle2[] = {
    {  68.5f, 101.5f, 21.0f, 21.0f, 15.0f,  0.14f, -0.06f },
    { 138.0f, 100.0f, 21.5f, 21.5f, 15.8f, -0.07f, -0.03f },
};
// 盯梢是 3/4 侧脸：近处那只眼又大又完整，远处那只只剩一条白缝（挪不动也看不出），只记近的这只
static const EyeDef kEyeStalk0[] = { { 124.5f, 89.0f, 23.0f, 21.5f, 16.8f, -0.08f, 0.00f } };
static const EyeDef kEyeStalk1[] = { { 127.0f, 89.0f, 18.5f, 21.5f, 14.2f, -0.30f, 0.05f } };
static const EyeDef kEyeStalk2[] = { { 128.5f, 92.5f, 18.0f, 21.0f, 14.2f, -0.29f, 0.02f } };
static const EyeDef kEyeStalk3[] = { { 123.0f, 97.5f, 18.5f, 21.0f, 14.8f, -0.28f, 0.02f } };

// 这一帧能不能画眼睛（能就返回眼睛个数 + 原始帧尺寸）
static int EyeLayout(int state, int frame, const EyeDef** out, int* rawW, int* rawH) {
    if (state == A_IDLE) {
        *rawW = 219; *rawH = 230;
        switch (frame) {
        case 0: *out = kEyeIdle0; return 2;
        case 1: *out = kEyeIdle1; return 2;
        case 2: *out = kEyeIdle2; return 2;
        default: return 0;                 // 第 4 帧本来就是眨眼
        }
    }
    if (state == A_STALK) {
        *rawW = 277; *rawH = 191;
        switch (frame) {
        case 0: *out = kEyeStalk0; return 1;
        case 1: *out = kEyeStalk1; return 1;
        case 2: *out = kEyeStalk2; return 1;
        case 3: *out = kEyeStalk3; return 1;
        default: return 0;
        }
    }
    return 0;
}

// 用 4x4 超采样把"眼白 + 挪过去的瞳孔 + 高光"糊上去（dst 是预乘 alpha 的 BGRA）
static void DrawGaze(unsigned char* dst, int dw, int dh, int ox, int oy,
                     int bw, int bh, int rawW, int rawH,
                     const EyeDef* eyes, int n, bool mirrored) {
    double kx = (double)bw / rawW, ky = (double)bh / rawH;
    // 圣诞套装的帧顶上补过 kSantaPad，眼睛坐标要跟着下移
    int padY = g_santa ? kSantaPad : 0;
    double gx = mirrored ? -g_gazeX : g_gazeX;
    double gy = g_gazeY;
    for (int i = 0; i < n; ++i) {
        const EyeDef& e = eyes[i];
        double rx = e.rx * kx, ry = e.ry * ky;
        double pr = e.pr * std::min(kx, ky);
        double roomx = rx - pr, roomy = ry - pr;
        if (roomx < 1.2) continue;                      // 眼白太细，怎么挪都看不出来
        double cx = e.cx * kx, cy = (e.cy + padY) * ky;
        if (mirrored) cx = bw - cx;
        double px = cx + e.ox * rx + gx * roomx * 0.86;
        double py = cy + e.oy * ry + gy * roomy * 0.86;
        px = std::max(cx - roomx, std::min(cx + roomx, px));
        py = std::max(cy - roomy, std::min(cy + roomy, py));
        double hx = px - 0.30 * pr, hy = py - 0.36 * pr, hr = 0.22 * pr;
        int x0 = (int)std::floor(cx - rx) - 1, x1 = (int)std::ceil(cx + rx) + 1;
        int y0 = (int)std::floor(cy - ry) - 1, y1 = (int)std::ceil(cy + ry) + 1;
        for (int y = y0; y <= y1; ++y) {
            int yy = oy + y;
            if (yy < 0 || yy >= dh) continue;
            unsigned char* row = dst + (size_t)yy * dw * 4;
            for (int x = x0; x <= x1; ++x) {
                int xx = ox + x;
                if (xx < 0 || xx >= dw) continue;
                double ce = 0, cp = 0, ch = 0;
                for (int sy = 0; sy < 8; ++sy) {
                    for (int sx = 0; sx < 8; ++sx) {
                        double fx = x + (sx + 0.5) * 0.125;
                        double fy = y + (sy + 0.5) * 0.125;
                        double ex = (fx - cx) / rx, ey = (fy - cy) / ry;
                        if (ex * ex + ey * ey <= 1.0) {
                            ce += 1.0;
                            double ddx = fx - px, ddy = fy - py;
                            if (ddx * ddx + ddy * ddy <= pr * pr) cp += 1.0;
                        }
                        double hdx = fx - hx, hdy = fy - hy;
                        if (hdx * hdx + hdy * hdy <= hr * hr) ch += 1.0;
                    }
                }
                if (ce <= 0.0 && ch <= 0.0) continue;
                ce /= 64.0; cp /= 64.0; ch /= 64.0;
                unsigned char* d = row + (size_t)xx * 4;
                for (int c = 0; c < 3; ++c) d[c] = (unsigned char)(d[c] + (251.0 - d[c]) * ce + 0.5);
                d[3] = (unsigned char)(d[3] + (255.0 - d[3]) * ce + 0.5);
                if (cp > 0.0) {                            // 瞳孔
                    for (int c = 0; c < 3; ++c) d[c] = (unsigned char)(d[c] * (1.0 - cp) + 0.5);
                    d[3] = (unsigned char)(d[3] * (1.0 - cp) + 255.0 * cp + 0.5);
                }
                if (ch > 0.0) {                            // 瞳孔上的小白点
                    for (int c = 0; c < 3; ++c) d[c] = (unsigned char)(d[c] + (253.0 - d[c]) * ch + 0.5);
                    d[3] = (unsigned char)(d[3] + (255.0 - d[3]) * ch + 0.5);
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// 绘制
// ---------------------------------------------------------------------------
static Bitmap& CurrentBitmap() {
    Action& a = g_actions[g_state];
    int idx = std::min(g_frame, (int)a.scaled.size() - 1);
    if (idx < 0) idx = 0;
    if (g_state == A_CRAWL && g_dir < 0 && (int)g_crawlFlip.size() > idx)
        return g_crawlFlip[idx];
    if (g_state == A_TEND && g_jobSide < 0 && (int)g_tendFlip.size() > idx)
        return g_tendFlip[idx];
    if (g_state == A_WALL && g_climbMirror && (int)g_wallFlip.size() > idx)
        return g_wallFlip[idx];
    if (g_state == A_LEAP && g_climbMirror && (int)g_leapFlip.size() > idx)
        return g_leapFlip[idx];
    if (g_state == A_LEDGE && g_climbMirror && (int)g_ledgeFlip.size() > idx)
        return g_ledgeFlip[idx];
    if (g_state == A_SWAT && g_bflyLeft && (int)g_swatFlip.size() > idx)
        return g_swatFlip[idx];
    if (g_state == A_POUNCE && g_bflyLeft && (int)g_pounceFlip.size() > idx)
        return g_pounceFlip[idx];
    if (g_state == A_REACH && g_bflyLeft && (int)g_reachFlip.size() > idx)
        return g_reachFlip[idx];
    if (g_state == A_JUMP && g_bflyLeft && (int)g_jumpFlip.size() > idx)
        return g_jumpFlip[idx];
    if (g_state == A_STALK && g_bflyLeft && (int)g_stalkFlip.size() > idx)
        return g_stalkFlip[idx];
    if (g_state == A_SWING && g_swingMirror && (int)g_swingFlip.size() > idx)
        return g_swingFlip[idx];
    if (g_state == A_FLUNG && g_swingMirror && (int)g_flungFlip.size() > idx)
        return g_flungFlip[idx];
    return a.scaled[idx];
}

// 拎着甩的第 i 档姿势（跟 g_frame 无关，专门给"两帧混合"用）
static const Bitmap& SwingPose(int i) {
    const std::vector<Bitmap>& v = (g_swingMirror && !g_swingFlip.empty()) ? g_swingFlip : g_actions[A_SWING].scaled;
    static Bitmap dummy;
    if (v.empty()) return dummy;
    if (i < 0) i = 0;
    if (i >= (int)v.size()) i = (int)v.size() - 1;
    return v[i];
}

// 预乘 alpha 的两帧线性叠加：t=0 全是 a，t=1 全是 b。尺寸必须一样（同一张画布切出来的）
static void BlendPremul(const Bitmap& a, const Bitmap& b, double t, Bitmap* out) {
    if (a.w != b.w || a.h != b.h || a.w <= 0) return;
    size_t n = (size_t)a.w * a.h * 4;
    if (out->w != a.w || out->h != a.h || out->px.size() != n) {
        out->w = a.w; out->h = a.h; out->px.assign(n, 0);
    }
    double w0 = 1.0 - t;
    for (size_t i = 0; i < n; ++i) {
        double v = a.px[i] * w0 + b.px[i] * t;
        out->px[i] = (unsigned char)(v < 0.0 ? 0.0 : (v > 255.0 ? 255.0 : v));
    }
}

// 抓到的那一下：在光标旁边闪一颗四角小星（预乘 alpha，4×4 超采样，边缘不糊）
static void DrawStar(unsigned char* d, int W, int H, double cx, double cy, double R, double alpha) {
    if (R <= 0.5 || alpha <= 0.01) return;
    int x0 = (int)std::floor(cx - R), x1 = (int)std::ceil(cx + R);
    int y0 = (int)std::floor(cy - R), y1 = (int)std::ceil(cy + R);
    for (int py = y0; py <= y1; ++py) {
        if (py < 0 || py >= H) continue;
        for (int px = x0; px <= x1; ++px) {
            if (px < 0 || px >= W) continue;
            double cov = 0.0;
            for (int sy = 0; sy < 4; ++sy) {
                for (int sx = 0; sx < 4; ++sx) {
                    double fx = std::fabs(px + (sx + 0.5) / 4.0 - cx) / R;
                    double fy = std::fabs(py + (sy + 0.5) / 4.0 - cy) / R;
                    if (std::pow(fx, 0.62) + std::pow(fy, 0.62) <= 1.0) cov += 1.0;
                }
            }
            cov /= 16.0;
            if (cov <= 0.01) continue;
            unsigned char* p = &d[((size_t)py * W + px) * 4];
            double sa = cov * alpha;
            double da = p[3] / 255.0;
            double oa = sa + da * (1.0 - sa);
            double r = 0.80 * sa + (p[0] / 255.0) * (1.0 - sa);    // p[0]=B p[1]=G p[2]=R（DIB 是 BGRA）
            double gg = 0.97 * sa + (p[1] / 255.0) * (1.0 - sa);
            double bb = 1.00 * sa + (p[2] / 255.0) * (1.0 - sa);
            if (oa > 1.0) oa = 1.0;
            p[3] = (unsigned char)(oa * 255.0 + 0.5);
            p[0] = (unsigned char)(std::min(r, oa) * 255.0 + 0.5);
            p[1] = (unsigned char)(std::min(gg, oa) * 255.0 + 0.5);
            p[2] = (unsigned char)(std::min(bb, oa) * 255.0 + 0.5);
        }
    }
}

static void Present(int x, int y) {
    Bitmap& bBase = CurrentBitmap();
    if (bBase.w <= 0) return;

    // 被拎着甩：8 档姿势之间按速度连续混合，换档不留"啪"的一下
    const Bitmap* basePtr = &bBase;
    if (g_dragging && g_swMix > 0.02 && g_swMix < 0.98) {
        const Bitmap& f1 = SwingPose(g_swFrameA);
        const Bitmap& f2 = SwingPose(g_swFrameB);
        if (f1.w == f2.w && f1.h == f2.h && f1.w > 0) {
            BlendPremul(f1, f2, g_swMix, &g_swBlend);
            basePtr = &g_swBlend;
        }
    }

    // 被拎着甩 / 飞出去：先把它转成旋转后的一张大画布，后面按普通流程贴
    if (g_rotMode) BuildRotCanvas(*basePtr, g_rotAng, &g_rotCanvas);
    Bitmap& b = g_rotMode ? g_rotCanvas : const_cast<Bitmap&>(*basePtr);

    // 交叉淡化：把上一帧和当前帧按 alpha 叠在同一个画布上（都按"底边居中"对齐）
    const Bitmap* src = &b;
    int offX = 0, offY = 0;
    if (!g_rotMode && g_xfT < 1.0 && g_xfPrev.w > 0 && g_xfPrev.h > 0 && g_xfPrev.px.size() > 0) {
        int W = std::max(b.w, g_xfPrev.w), H = std::max(b.h, g_xfPrev.h);
        if (g_xfCanvas.w != W || g_xfCanvas.h != H || g_xfCanvas.px.size() != (size_t)W * H * 4) {
            g_xfCanvas.w = W; g_xfCanvas.h = H;
            g_xfCanvas.px.assign((size_t)W * H * 4, 0);
        }
        double t = g_xfT;
        for (int yy = 0; yy < H; ++yy) {
            for (int xx = 0; xx < W; ++xx) {
                double a0 = 0, a1 = 0, c[3] = { 0, 0, 0 };
                int p0x = xx - (W - g_xfPrev.w) / 2, p0y = yy - (H - g_xfPrev.h);
                if (p0x >= 0 && p0x < g_xfPrev.w && p0y >= 0 && p0y < g_xfPrev.h) {
                    const unsigned char* s = &g_xfPrev.px[((size_t)p0y * g_xfPrev.w + p0x) * 4];
                    a0 = s[3] / 255.0;
                    c[0] += s[0] * (1.0 - t); c[1] += s[1] * (1.0 - t); c[2] += s[2] * (1.0 - t);
                }
                int p1x = xx - (W - b.w) / 2, p1y = yy - (H - b.h);
                if (p1x >= 0 && p1x < b.w && p1y >= 0 && p1y < b.h) {
                    const unsigned char* s = &b.px[((size_t)p1y * b.w + p1x) * 4];
                    a1 = s[3] / 255.0;
                    c[0] += s[0] * t; c[1] += s[1] * t; c[2] += s[2] * t;
                }
                unsigned char* d = &g_xfCanvas.px[((size_t)yy * W + xx) * 4];
                d[3] = (unsigned char)std::min(255.0, (a0 * (1.0 - t) + a1 * t) * 255.0 + 0.5);
                for (int k = 0; k < 3; ++k) {
                    double v = c[k];
                    if (v > d[3]) v = d[3];       // 预乘 alpha，色值不能超过 alpha
                    d[k] = (unsigned char)(v + 0.5);
                }
            }
        }
        src = &g_xfCanvas;
        offX = -((W - b.w) / 2);
        offY = -(H - b.h);
    }
    Bitmap& bb = const_cast<Bitmap&>(*src);
    if (bb.w <= 0) return;

    if (bb.w != g_dibW || bb.h != g_dibH) {
        if (g_dib) {
            if (g_oldBmp) SelectObject(g_memDC, g_oldBmp);
            DeleteObject(g_dib);
            g_dib = nullptr;
        }
        BITMAPINFO bi; ZeroMemory(&bi, sizeof(bi));
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = bb.w;
        bi.bmiHeader.biHeight = -bb.h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        g_dib = CreateDIBSection(g_screenDC, &bi, DIB_RGB_COLORS, &g_dibBits, nullptr, 0);
        g_oldBmp = (HBITMAP)SelectObject(g_memDC, g_dib);
        g_dibW = bb.w; g_dibH = bb.h;
    }
    memcpy(g_dibBits, bb.px.data(), (size_t)bb.w * bb.h * 4);

    // 眼神：瞳孔实时跟着鼠标（只重画眼睛那一小块，别的地方一个像素都不动）
    if (!g_rotMode) {
        const EyeDef* eyes = nullptr; int n = 0, rw = 0, rh = 0;
        n = EyeLayout(g_state, g_frame, &eyes, &rw, &rh);
        if (n > 0) {
            bool mir = (g_state == A_STALK) && g_bflyLeft;
            int ox = (bb.w - b.w) / 2;       // 帧在画布里的位置（没在交叉淡化时就是 0）
            int oy = bb.h - b.h;
            DrawGaze((unsigned char*)g_dibBits, g_dibW, g_dibH, ox, oy, b.w, b.h, rw,
                     rh + (g_santa ? kSantaPad : 0), eyes, n, mir);
        }
    }

    // 抓到的那一下：猫头顶闪一下小星光（"抓到了！"）
    {
        ULONGLONG nowp = GetTickCount64();
        if (!g_rotMode && g_catchUntil > nowp && g_dibBits) {
            double k = 1.0 - (double)(g_catchUntil - nowp) / 470.0;
            if (k < 0) k = 0; if (k > 1) k = 1;
            double a = (k < 0.22) ? (k / 0.22) : (1.0 - (k - 0.22) / 0.78);
            double dp = g_dpi / 96.0;
            int bx = g_catchX - (x + offX), by = g_catchY - (y + offY);
            double R = (12.0 + 4.5 * k) * dp;
            DrawStar((unsigned char*)g_dibBits, g_dibW, g_dibH, bx, by, R * 1.70, a * 0.32);   // 外圈柔光
            DrawStar((unsigned char*)g_dibBits, g_dibW, g_dibH, bx, by, R, a);
            DrawStar((unsigned char*)g_dibBits, g_dibW, g_dibH, bx - 17 * dp, by + 11 * dp, 5.4 * dp, a * 0.85);
            DrawStar((unsigned char*)g_dibBits, g_dibW, g_dibH, bx + 5 * dp, by - 14 * dp, 4.6 * dp, a * 0.70);
        }
    }

    // 被甩出去摔懵了：头顶一圈小星星转啊转
    {
        ULONGLONG nowp = GetTickCount64();
        if (!g_rotMode && g_dizzyUntil > nowp && g_dibBits) {
            double k = 1.0 - (double)(g_dizzyUntil - nowp) / 1900.0;
            if (k < 0) k = 0; if (k > 1) k = 1;
            double a = (k < 0.16) ? (k / 0.16) : (k > 0.86 ? (1.0 - (k - 0.86) / 0.14) : 1.0);
            double dp = g_dpi / 96.0;
            double hx = bb.w / 2.0, hy = bb.h * 0.20;      // DrawStar 用的是画布本地坐标
            double R = 0.30 * bb.w;
            double spin = (double)nowp / 260.0;
            for (int i = 0; i < 3; ++i) {
                double th = spin + i * 2.0943951;
                double px2 = hx + std::cos(th) * R * 1.32;
                double py2 = hy + std::sin(th) * R * 0.56;
                DrawStar((unsigned char*)g_dibBits, g_dibW, g_dibH, px2, py2, (7.4 - 1.6 * (i % 2)) * dp, a * 0.95);
            }
        }
    }

    POINT ptDst = { x + offX, y + offY };
    SIZE sz = { bb.w, bb.h };
    POINT ptSrc = { 0, 0 };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    if (!UpdateLayeredWindow(g_sprite, g_screenDC, &ptDst, &sz, g_memDC, &ptSrc, 0, &bf, ULW_ALPHA)) {
        DWORD e = GetLastError();
        ResetScreenDC();                       // DC 废了就重拿一份，立刻再画一次（不然整只猫就"消失"到重启为止）
        if (!UpdateLayeredWindow(g_sprite, g_screenDC, &ptDst, &sz, g_memDC, &ptSrc, 0, &bf, ULW_ALPHA))
            Log("UpdateLayeredWindow fail err=%lu at %d,%d %dx%d", e, x, y, bb.w, bb.h);
    } else {
        static int once = 0;
        if (once++ < 3) Log("present ok %d,%d %dx%d", x, y, bb.w, bb.h);
    }
}

// ---------------------------------------------------------------------------
// 窗台花园（植物层）
// ---------------------------------------------------------------------------
static bool IsCovered(const RECT& cat, HWND win);      // 前置声明（定义在下方）
static void EnterState(int s);                          // 同上：UpdateEdge 在窗口最大化时要切"下落"状态

// 软件专属植物表：微信→薄荷，浏览器→雏菊，资源管理器→多肉，其余按进程名散列
static int SpeciesForWindow(HWND h) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    WCHAR path[MAX_PATH] = { 0 };
    DWORD sz = MAX_PATH;
    char nm[MAX_PATH] = { 0 };
    int sp = -1;
    HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (ph) {
        if (QueryFullProcessImageNameW(ph, 0, path, &sz)) {
            const WCHAR* base = path;
            for (const WCHAR* p = path; *p; ++p) if (*p == L'\\' || *p == L'/') base = p + 1;
            int n = 0;
            for (const WCHAR* p = base; *p && n < MAX_PATH - 1; ++p) {
                WCHAR c = *p;
                if (c < 128) nm[n++] = (char)tolower((unsigned char)c);
            }
            if (strstr(nm, "wechat") || strstr(nm, "weixin")) sp = 0;                 // 薄荷
            else if (!strcmp(nm, "explorer.exe")) sp = 2;                             // 多肉
            else if (strstr(nm, "chrome") || strstr(nm, "msedge") || strstr(nm, "firefox")
                     || strstr(nm, "brave") || strstr(nm, "opera") || strstr(nm, "360se")) sp = 1;  // 雏菊
            else {
                unsigned hs = 5381u;
                for (int i = 0; nm[i]; ++i) hs = hs * 33u + (unsigned char)nm[i];
                sp = (int)(hs % 3u);
            }
        }
        CloseHandle(ph);
    }
    if (sp < 0) sp = 2;
    Log("species for %p -> %d (%s)", (void*)h, sp, nm);
    return sp;
}

static Garden* FindGarden(HWND h) {
    if (!h) return nullptr;
    for (auto& g : g_gardens) if (g.hwnd == h) return &g;
    return nullptr;
}

static Garden* EnsureGarden(HWND h) {
    ULONGLONG now = GetTickCount64();
    for (size_t i = 0; i < g_gardens.size();) {
        if (!IsWindow(g_gardens[i].hwnd) || now - g_gardens[i].lastSeen > 3600000ull)
            g_gardens.erase(g_gardens.begin() + (ptrdiff_t)i);
        else ++i;
    }
    Garden* g = FindGarden(h);
    if (g) { g->lastSeen = now; return g; }
    Garden ng;
    ng.hwnd = h;
    ng.species = SpeciesForWindow(h);
    ng.widthDip = 0;
    ng.lastSeen = now;
    g_gardens.push_back(ng);
    return &g_gardens.back();
}

// 按窗口宽度自适应株数：<400 两株、400–1000 四株、1000–1600 六株、>1600 八株
static int PlantCount(int wDip) {
    int n;
    if (wDip < 400) n = 2;
    else if (wDip < 1000) n = 4;
    else if (wDip < 1600) n = 6;
    else n = 8;
    if (g_density == 0) n = std::max(1, n - 2);
    if (g_density == 2) n = std::min(10, n + 2);
    return n;
}

static void LayoutGarden(Garden* g, int wDip) {
    // 用户自己种过的花圃：按计划摆。位置存的是"占这条园子宽度的百分之几"，
    // 所以窗口变宽变窄花不会乱跑；变窄到挤不下时只留放得下的前几朵，宽回来又都出现
    std::vector<FlowerPlan> use;
    if (g_planMode && !g_flowerPlan.empty()) {
        double bandDip = std::max(60.0, (double)wDip - 22.0 - 118.0);
        double uMax = PlantUMaxFromW((double)wDip);
        double gapDip = kPlantMinGapDip;
        double lastU = -1.0;
        for (auto& it : g_flowerPlan) {
            double u = std::max(0.03, std::min(uMax, it.u));
            // 留 3px 余量：u 存的是千分比，往返一次会差不到半个像素，卡在 60 整就被误判成"挤"
            if (lastU >= 0 && (u - lastU) * bandDip < gapDip - 3.0) continue;
            use.push_back(FlowerPlan{ u, it.sp, it.st });
            lastU = u;
        }
    }
    bool planned = !use.empty();
    int n = planned ? (int)use.size() : PlantCount(wDip);
    int oldN = (int)g->plants.size();
    bool first = (g->widthDip == 0);
    // 计划模式：已有的那几株按"离它最近的旧位置"把水、长势进度、弹跳、抖动还原回去——
    // 不然在中间插一朵，整排往后错一格，看着就是"旁边的花突然变成小苗"
    std::vector<PlantInst> prevPlants;
    if (planned && !first) prevPlants = g->plants;
    g->plants.resize(n);
    static const int kStartStage[6] = { 2, 1, 0, 1, 2, 0 };   // 首次打开时的长势：有花有芽，不至于空荡荡
    for (int i = 0; i < n; ++i) {
        PlantInst& p = g->plants[i];
        if (planned) {
            p.u = use[i].u;
        } else {
            double base = (i + 1.0) / (n + 1.0);
            double jit = ((rand() % 1000) / 1000.0 - 0.5) * 0.05;
            p.u = std::max(0.04, std::min(0.96, base + jit));
        }
        p.yJit = (double)(rand() % 3);
        if (first || i >= oldN) {
            p.stage = g->freshStart ? 0 : kStartStage[i % 6];
            // 重置＝刚种下去：每株只带一点点水，全都在"渴线 0.30"下面（猫一重置就会挨个来浇），
            // 但都还在蔫线 0.15 上面——看着是精神的小嫩芽，不是一排蔫叶子。
            // 越靠后给得多一点点，猫浇到后面时前几株也不会先掉过蔫线。
            p.water = g->freshStart ? 0.16 + 0.02 * i : 1.0;
            // 长势进度错开一点，别让六株同一秒一起冒头（"统一自动生长"）
            p.grow = g->freshStart ? (double)(rand() % 30) / 100.0 : (double)(rand() % 45) / 100.0;
            p.pop = 0.75;                      // 刚长出来：弹一下
            // 用户手选过的那一朵：永远按他选的样子种
            if (i < 12 && g_pickSlots[i] >= 0) {
                p.sp = g_pickSlots[i];
            }
            // 软件专属植物表打底：头一株一定是这家的"招牌植物"，其余多数同种，
            // 剩下的从全部 8 种里随机（玫瑰/满天星/向日葵/郁金香/绣球 才会自然冒出来）
            else if (i == 0) p.sp = g->species;
            else if ((rand() % 100) < 62) p.sp = g->species;
            else p.sp = rand() % kFlowerCount;
            if (g_debug && !g->freshStart) {   // 开发机预览：花全开满（花开引蝶要看着测），水给满
                p.stage = 2;
                p.water = 1.0;
            }
        }
        // 自己种的花圃里，物种也由计划定（不随窗口随机），换窗台也是这一排
        if (planned) {
            p.sp = std::max(0, std::min(kFlowerCount - 1, use[i].sp));
            // 长势也跟着计划走：重启后嫩芽还是嫩芽，不会一觉醒来全都开满了
            if (first || i >= oldN) p.stage = std::max(0, std::min(2, use[i].st));
        }
    }
    // 计划模式：按位置把老株的运行时状态认领回来（插一朵/拔一朵/窗口改宽都走这里）
    if (planned && !prevPlants.empty()) {
        double bandDip0 = std::max(60.0, (double)wDip - 22.0 - 118.0);
        double tolU = 12.0 / bandDip0;                       // 位置差 12px 以内算同一株
        for (int i = 0; i < (int)g->plants.size(); ++i) {
            PlantInst& p = g->plants[i];
            int bi = -1; double bd = tolU;
            for (int k = 0; k < (int)prevPlants.size(); ++k) {
                double d = std::fabs(prevPlants[k].u - p.u);
                if (d < bd) { bd = d; bi = k; }
            }
            if (bi < 0) {
                // 认不出来（新种的那朵，或者宽度变太多对不上）：按计划给一份干净状态
                if (i < (int)use.size()) p.stage = std::max(0, std::min(2, use[i].st));
                p.water = 1.0; p.grow = 0.0; p.pop = 0.0;
                continue;
            }
            const PlantInst& o = prevPlants[bi];
            p.water = o.water;
            p.grow = o.grow;
            p.wet = o.wet;
            p.pop = 0.0;                                // 别让整排一起弹
            p.yJit = o.yJit;
            p.stage = o.stage;
        }
    }
    g->widthDip = wDip;
    g->freshStart = false;
    Log("garden layout %p n=%d wDip=%d spec=%d plan=%d", (void*)g->hwnd, n, wDip, g->species, planned ? 1 : 0);
}

// 重置某扇窗口的园子：清空后按当前宽度重新种一遍，全部回到嫩芽、水分满
static void ResetGarden(HWND h) {
    if (!h || !IsWindow(h)) { Log("reset: no window"); return; }
    Garden* g = FindGarden(h);
    if (!g) g = EnsureGarden(h);
    g->plants.clear();
    g->widthDip = 0;               // 下一帧按当前宽度重排
    g->freshStart = true;           // 全部从嫩芽开始，不沿用"首次打开"的混搭长势
    g->species = SpeciesForWindow(h);
    // 自己手种过的那一排（计划模式）：位置和品种留着，长势全部打回嫩芽。
    // 不把计划里的 st 清掉的话，LayoutGarden 会照计划原样种回来（多半是 st=2 开满），
    // 点"重置"屏幕上一点变化都没有 —— 用户报的"点了重置没反应"就是这个。
    if (g_planMode && !g_flowerPlan.empty()) {
        for (auto& it : g_flowerPlan) it.st = 0;
        Log("reset plan stages n=%d", (int)g_flowerPlan.size());
    }
    g->lastSeen = GetTickCount64();
    g->graceUntil = GetTickCount64() + 90000;   // 90 秒内不掉水分：猫浇完之前不会有一排蔫叶
    g_forceLayout = true;
    // 手上那趟活作废，重新按这块园子排一遍（别让它还惦记别的窗口的植物）
    g_job = 0; g_jobPlant = -1; g_jobWin = h; SetPourFront(false);
    g_nextJobTime = GetTickCount64();     // 重置完别等随机间隔，猫立刻来浇水
    g_rushUntil = GetTickCount64() + 120000;  // 两分钟内浇完一株就接着下一株（新苗都渴）
    Log("reset garden %p spec=%d density=%d", (void*)h, g->species, g_density);
}

// 植物层几何（UpdateGarden 里算好，猫浇水时复用）
static int g_gX0 = 0, g_gStripW = 0, g_leftPad = 0, g_bandW = 0;

// 像素版的"最多能种到 u 几"：用当前这条窗口的真实宽度算（右侧那块草也认）
static double PlantUMaxPx() {
    double dp = g_dpi / 96.0;
    double band = (double)std::max(1, g_bandW);
    double lim = ((double)g_gStripW - kPlantRightPadDip * dp - kPlantHalfWDip * dp
                  - (double)g_leftPad) / band;
    return std::max(0.97, lim);
}

// ---------------------------------------------------------------------------
// 自己种花：把"这一排"收成计划，种 / 拔 各一处
// ---------------------------------------------------------------------------
static int PlanIndexOf(double u) {
    int best = -1; double bd = 1e9;
    for (int i = 0; i < (int)g_flowerPlan.size(); ++i) {
        double d = std::fabs(g_flowerPlan[i].u - u);
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

// 第一次自己种/拔花：把当前这一排的样子收成计划，之后所有窗口都按它摆
static void AdoptPlanFrom(Garden* g) {
    if (g_planMode || !g) return;
    EnsurePlanLoaded();                 // 磁盘上已经有花单？那以磁盘为准，别用显示重建
    if (g_planMode) return;
    g_flowerPlan.clear();
    for (auto& p : g->plants) g_flowerPlan.push_back(FlowerPlan{ p.u, p.sp, p.stage });
    std::sort(g_flowerPlan.begin(), g_flowerPlan.end(),
              [](const FlowerPlan& a, const FlowerPlan& b) { return a.u < b.u; });
    g_planMode = true;
    Log("plant plan adopted n=%d", (int)g_flowerPlan.size());
}

// 这条园子现在最多种几朵（按最小株距算）
static int PlanMaxCount() {
    // 一整条草坪从左到右能摆几朵：跟 LayoutGarden 用的是同一个 band 和同一个株距，
    // 这样"还能种几朵"和"画出来几朵"才是一回事。以前额外乘了 PlantUMaxPx()（那是右端留白用的），
    // 结果窄窗口下算出来只有 3 朵，明明摆着 7 朵、中间还有大片空位，却一直提示"挤满了"。
    double bandDip = std::max(60.0, (double)g_bandW * 96.0 / g_dpi);
    return std::max(2, (int)std::floor(bandDip / kPlantMinGapDip) + 1);
}

static bool PlantNewFlower(double u, int sp) {
    Garden* g = g_gardenHost ? FindGarden(g_gardenHost) : nullptr;
    if (!g) return false;
    AdoptPlanFrom(g);
    // 上限按"这块草坪上真的摆着的几朵"算，不是按花单条数算：
    // 花单是宽的窗口里种的，窗口缩窄后有一半根本没显示（§48 之后拔掉也不重排），
    // 拿花单条数去卡，就会出现"明明一大片空地却说挤满了"。
    int maxN = PlanMaxCount();
    if ((int)g->plants.size() >= maxN) {
        Log("plant refused: full shown=%d max=%d plan=%d", (int)g->plants.size(), maxN, (int)g_flowerPlan.size());
        return false;
    }
    double bandDip = std::max(60.0, (double)g_bandW * 96.0 / g_dpi);
    double uMax = PlantUMaxPx();
    double gapDip = kPlantMinGapDip;
    // 同理，株距只跟"看得见的这几朵"比；花单里那些藏起来的条目不该拦着用户在空处种花
    auto fits = [&](double c) {
        for (auto& it : g->plants)
            if (std::fabs(it.u - c) * bandDip < gapDip) return false;
        return true;
    };
    double uu = std::max(0.03, std::min(uMax, u));
    if (!fits(uu)) {
        // 点得太靠邻居了：往"空的那一边"让开一株的距离再试一次，还不行就不种
        double nearU = uu, best = 1e9;
        for (auto& it : g_flowerPlan) {
            double d = std::fabs(it.u - uu);
            if (d < best) { best = d; nearU = it.u; }
        }
        double step = (gapDip + 6.0) / bandDip;
        double c1 = nearU + step, c2 = nearU - step;
        double c = (std::fabs(c1 - uu) <= std::fabs(c2 - uu)) ? c1 : c2;
        c = std::max(0.03, std::min(uMax, c));
        if (!fits(c)) { Log("plant refused: crowded u=%.3f", uu); return false; }
        uu = c;
    }
    sp = std::max(0, std::min(kFlowerCount - 1, sp));
    g_flowerPlan.push_back(FlowerPlan{ uu, sp, 0 });
    std::sort(g_flowerPlan.begin(), g_flowerPlan.end(),
              [](const FlowerPlan& a, const FlowerPlan& b) { return a.u < b.u; });
    SaveConfig();
    // 跟拔掉一样：只把这一株插进去，不整排重排——重排会让本来藏着的花换一遍，
    // 看着就是"种一朵，旁边那朵突然变成别的了"。窗口变宽变窄时再整体按花单摆。
    int ni = 0;
    while (ni < (int)g->plants.size() && g->plants[ni].u < uu) ++ni;
    PlantInst np{};
    np.u = uu; np.sp = sp;
    np.stage = 0; np.water = 1.0; np.grow = 0.0; np.pop = 1.0; np.yJit = 0.0;
    g->plants.insert(g->plants.begin() + ni, np);
    g_job = 0; g_jobPlant = -1; SetPourFront(false);   // 行列变了，手上那趟活作废
    g_nextJobTime = GetTickCount64();      // 猫一会儿就来给新苗浇水
    Log("planted u=%.3f sp=%d idx=%d shown=%d plan=%d max=%d", uu, sp, ni, (int)g->plants.size(), (int)g_flowerPlan.size(), maxN);
    return true;
}

static bool RemoveFlowerAt(int idx) {
    Garden* g = g_gardenHost ? FindGarden(g_gardenHost) : nullptr;
    if (!g || idx < 0 || idx >= (int)g->plants.size()) return false;
    AdoptPlanFrom(g);
    int n0 = (int)g_flowerPlan.size();
    int pi = PlanIndexOf(g->plants[idx].u);
    if (pi < 0) return false;
    Log("flower removed u=%.3f sp=%d plan %d -> %d", g_flowerPlan[pi].u, g_flowerPlan[pi].sp, n0, n0 - 1);
    g_flowerPlan.erase(g_flowerPlan.begin() + pi);
    if (g_flowerPlan.empty()) g_planMode = false;      // 拔光了就回到自动铺
    SaveConfig();
    g->plants.erase(g->plants.begin() + idx);
    // 关键：这里**不重排**。重排会把"窄窗口下挤不下、本来没显示的"那几株补进空出来的位置，
    // 用户看到的就是"拔掉一朵、原地又长出一朵"（报障原文）。拔一朵就该只少一朵，其余原位不动；
    // 等窗口真的变宽/变窄（g_forceLayout）时再按花单重排，那时候补位是正常的。
    g_job = 0; g_jobPlant = -1; SetPourFront(false);
    Log("flower removed done plants=%d plan=%d", (int)g->plants.size(), (int)g_flowerPlan.size());
    return true;
}

static void AdvanceGarden(Garden* g, double dt) {
    double waterLife = g_debug ? 40.0 : 150.0;    // 约 150 秒"喝干"（调试机加速）
    double growTime = g_debug ? 18.0 : 95.0;      // 浇过水 95 秒长一级
    bool soak = GetTickCount64() < g->graceUntil; // 刚种下：土是湿的，先不掉水分，等猫挨个浇
    for (auto& p : g->plants) {
        if (!soak && p.water > 0.0) p.water = std::max(0.0, p.water - dt / waterLife);
        // 只有"浇过的"才往上长：水位在渴线 0.30 以上才算有水，掉到 0.30 以下就停住等猫来浇，
        // 不再是"种下去自己统一长"。
        if (p.water > 0.30 && p.stage < 2) {
            p.grow += dt / growTime;
            if (p.grow >= 1.0) {
                p.grow = 0.0; ++p.stage; p.pop = 1.0;
                // 计划里的长势跟着一起更新（只改内存；落盘由种/拔/换品种这些动作触发，
                // 免得每长一级就整份重写一遍花单）
                if (g_planMode) {
                    int pi = PlanIndexOf(p.u);
                    if (pi >= 0) g_flowerPlan[pi].st = p.stage;
                }
                Log("grow stage=%d", p.stage);
            }
        }
        if (p.pop > 0.0) p.pop = std::max(0.0, p.pop - dt / 0.4);
        if (p.wet > 0.0) p.wet = std::max(0.0, p.wet - dt / 2.4);
    }
}

static int ThirstiestPlant(const Garden* g) {
    // 还没长成的苗优先：种下去的嫩芽要靠水一级一级往上长，要是排在"已经盛开"的花后面，
    // 一排花轮流喝一轮水，新苗就会卡在花苞上一动不动。所以"还在长、水又少于 0.55"的先浇。
    int bestGrow = -1;
    double lowGrow = 0.55;
    for (int i = 0; i < (int)g->plants.size(); ++i)
        if (g->plants[i].stage < 2 && g->plants[i].water < lowGrow) { lowGrow = g->plants[i].water; bestGrow = i; }
    if (bestGrow >= 0) return bestGrow;

    int best = -1;
    double low = 0.30;
    for (int i = 0; i < (int)g->plants.size(); ++i)
        if (g->plants[i].water < low) { low = g->plants[i].water; best = i; }
    return best;
}

static double PlantWorldX(const Garden* g, int idx) {
    if (!g || idx < 0 || idx >= (int)g->plants.size()) return g_x;
    return (double)g_gX0 + g_leftPad + g->plants[idx].u * g_bandW;
}

// 照料动作的"够得着"判定：伸爪那帧的掌心在草坪上方 kTendPawUp*g_scale 处，
// 花心在花图高的 85% 处；两个高度差太多（矮苗、贴地的多肉）猫爪子就只能悬在空气里，干脆不去摸
static double TendPawUpPx() { return kTendPawUp * g_scale; }

static int PlantBloomUp(const Garden* g, int idx) {
    if (!g || idx < 0 || idx >= (int)g->plants.size()) return 0;
    int ai = g->plants[idx].sp * 3 + g->plants[idx].stage;
    if (ai < 0 || ai >= (int)g_plantArt.size()) return 0;
    const Bitmap& bm = g_plantArt[ai].s;
    return (int)std::lround(bm.h * kBloomCenterK);
}

static bool PlantReachable(const Garden* g, int idx) {
    double d = (double)PlantBloomUp(g, idx) - TendPawUpPx();
    return std::fabs(d) <= 13.0 * g_dpi / 96.0;      // 掌心压在花朵上/上沿都行，差半只爪子就不行
}

static int PickTendPlant(const Garden* g) {
    if (!g || g->plants.empty()) return -1;
    std::vector<int> ok;
    for (int i = 0; i < (int)g->plants.size(); ++i)
        if (PlantReachable(g, i)) ok.push_back(i);
    if (ok.empty()) return -1;
    return ok[rand() % (int)ok.size()];
}

// 从"闲着"直接开一趟照料：挑一朵够得着的花走过去摸（不再原地凭空做动作）
static bool StartTendJob() {
    HWND jw = (g_jobWin && IsWindow(g_jobWin) && IsWindowVisible(g_jobWin) && !IsIconic(g_jobWin))
                  ? g_jobWin : g_target;
    Garden* ga = FindGarden(jw);
    if (!ga || ga->plants.empty()) return false;
    int ti = PickTendPlant(ga);
    if (ti < 0) return false;
    double px = PlantWorldX(ga, ti);
    g_job = 3; g_jobPlant = ti; g_jobWin = jw;
    g_jobSide = (g_x < px) ? 1 : -1;          // 就站在它现在这一侧，别跨过花去摸
    Log("tend job start plant=%d px=%.0f cat=%.0f side=%d", ti, px, g_x, g_jobSide);
    return true;
}

// 照料站位：让"伸爪那帧"的掌心正好落在花心
static double TendStandX(const Garden* g, int idx, int side) {
    return PlantWorldX(g, idx) - side * (kTendPawOut * g_scale);
}

// 三套浇水动作各自"出水点"在贴图里的位置（宽/高占比，都是朝画面右侧出水）：
//   水壶：素材 6 帧里壶都朝画面右侧倒，壶嘴尖在 0.89 宽、0.72 高处
//   尾壶：尾巴把壶压到右下，壶嘴尖在 0.91 宽、0.83 高处
//   撒尿：抬起来的那条后腿爪尖在 0.87 宽、0.84 高处
static void WaterFrac(int st, double* fx, double* fu) {
    double x = 0.89, u = 0.28;
    if (st == A_TCAN) { x = 0.91; u = 0.17; }
    else if (st == A_PEE) { x = 0.87; u = 0.16; }
    if (fx) *fx = x;
    if (fu) *fu = u;
}

static int WaterActionOf(int st) {
    return (st == A_TCAN || st == A_PEE) ? st : A_WATER;
}

static void WaterSpout(int* dx, int* up) {
    if (dx) *dx = 0;
    if (up) *up = 0;
    int st = WaterActionOf(g_state);
    if (g_actions[st].scaled.empty()) return;
    const Bitmap& b = g_actions[st].scaled[0];
    double fx = 0.89, fu = 0.28;
    WaterFrac(st, &fx, &fu);
    if (dx) *dx = (int)std::lround((fx - 0.5) * b.w);
    if (up) *up = (int)std::lround(fu * b.h);
}

// 倒水站位：让植物正对出水点，水从出水口直着落到花上
static int WaterStandDx(int st) {
    st = WaterActionOf(st);
    if (g_actions[st].scaled.empty()) return 0;
    double fx = 0.89;
    WaterFrac(st, &fx, nullptr);
    return (int)std::lround((fx - 0.5) * g_actions[st].scaled[0].w);
}

// 预乘 alpha 的贴图合成（植物盖在苔藓上）
static void BlitPremul(const Bitmap& b, int dx, int dy, int W, int H) {
    unsigned char* dst = (unsigned char*)g_gBits;
    for (int y = 0; y < b.h; ++y) {
        int ty = dy + y;
        if (ty < 0 || ty >= H) continue;
        for (int x = 0; x < b.w; ++x) {
            int tx = dx + x;
            if (tx < 0 || tx >= W) continue;
            const unsigned char* s = &b.px[((size_t)y * b.w + x) * 4];
            if (s[3] == 0) continue;
            unsigned char* d = dst + ((size_t)ty * W + tx) * 4;
            d[0] = s[0]; d[1] = s[1]; d[2] = s[2];
            d[3] = 255;
        }
    }
}

// 叶面"被浇湿"的白色高光：只在植株自身的形状上加亮
static void BlitShine(const Bitmap& b, int dx, int dy, int W, int H, double amt) {
    if (amt <= 0.01) return;
    unsigned char* dst = (unsigned char*)g_gBits;
    int a255 = (int)(255 * amt);
    for (int y = 0; y < b.h; ++y) {
        int ty = dy + y;
        if (ty < 0 || ty >= H) continue;
        for (int x = 0; x < b.w; ++x) {
            int tx = dx + x;
            if (tx < 0 || tx >= W) continue;
            const unsigned char* s = &b.px[((size_t)y * b.w + x) * 4];
            if (s[3] < 40) continue;
            unsigned char* d = dst + ((size_t)ty * W + tx) * 4;
            for (int c = 0; c < 3; ++c)
                d[c] = (unsigned char)(d[c] + (255 - d[c]) * a255 / 255);
        }
    }
}

// —— 窗沿那条草皮：实心草皮 + 锯齿顶 + 几根长草叶，随风轻摆 ——
// g_lawn（0..1）控制草的高度与浓密度：0 是刚修剪过的薄草皮，1 是没过脚踝的浓草
static double g_swayT = 0.0;

static inline unsigned HashN(unsigned v) {
    v ^= v >> 15; v *= 2246822519u;
    v ^= v >> 13; v *= 3266489917u;
    v ^= v >> 16;
    return v;
}

static void DrawMoss(int W, int H, int dpi) {
    double dp = dpi / 96.0;
    unsigned char* dst = (unsigned char*)g_gBits;
    int fade = std::max(10, (int)(38 * dp));

    // 1) 先算每一列的草皮高度：基础高度 + 缓慢起伏 + 逐列抖动 + 一根根草叶形成的锯齿顶
    static std::vector<float> hgt;
    hgt.assign((size_t)W, 0.0f);
    double baseH = (4.0 + 7.0 * g_lawn) * dp;
    for (int x = 0; x < W; ++x) {
        double wave = 1.2 * std::sin(x * 0.052) + 0.9 * std::sin(x * 0.017 + 1.3);
        unsigned s = HashN((unsigned)x * 2654435761u);
        hgt[x] = (float)(baseH + (wave * dp) + (((s % 5) / 5.0) - 0.3) * 1.9 * dp);
    }
    {
        double tsp = (2.6 - 1.2 * g_lawn) * dp;
        if (tsp < 1.6 * dp) tsp = 1.6 * dp;
        int nt = (int)(W / tsp) + 2;
        for (int i = 0; i < nt; ++i) {
            unsigned s = HashN((unsigned)i * 2246822519u + 0x7788u);
            if (((s >> 21) & 7u) == 0) continue;                 // 偶尔少一根，顶边才不平
            double c = (double)i * tsp + (((s & 0xFF) / 255.0) - 0.5) * tsp * 0.6;
            double th = (2.4 + 5.0 * g_lawn) * dp * (0.18 + 1.05 * (((s >> 8) & 0xFF) / 255.0));
            double hw = (0.55 + 0.38 * (((s >> 16) & 0xFF) / 255.0)) * dp;
            int xa = (int)std::floor(c - hw - 0.6), xb = (int)std::ceil(c + hw + 0.6);
            for (int x = xa; x <= xb; ++x) {
                if (x < 0 || x >= W) continue;
                double d = std::fabs(x - c) / hw;
                if (d >= 1.0) continue;
                hgt[x] += (float)(th * (1.0 - d) * (1.0 - d));
            }
        }
    }

    // 2) 从锯齿顶往下填实心草皮：上缘亮、中部标准、根部压深，逐列带一点色噪
    static const double kTopRGB[3] = { 126, 178, 88 };
    static const double kMidRGB[3] = { 86, 138, 62 };
    static const double kLowRGB[3] = { 44, 74, 40 };
    for (int x = 0; x < W; ++x) {
        double edge = 1.0;
        if (x < fade) edge = (double)x / fade;
        if (W - x - 1 < fade) edge = (double)(W - x - 1) / fade;
        if (edge <= 0) continue;
        int top = H - (int)std::lround(hgt[x]);
        if (top < 0) top = 0;
        unsigned s = HashN((unsigned)x * 2654435761u);
        double nr = (int)(s % 7) - 3.0, ng = (int)((s >> 4) % 7) - 3.0, nb = (int)((s >> 8) % 5) - 2.0;
        int span = H - 1 - top;
        for (int y = top; y < H; ++y) {
            double k = (span > 0) ? (double)(y - top) / (double)span : 1.0;   // 0 顶 → 1 底
            double r, g, b;
            if (k < 0.35) {                       // 顶部受光 → 中部
                double q = k / 0.35;
                r = kTopRGB[0] + (kMidRGB[0] - kTopRGB[0]) * q;
                g = kTopRGB[1] + (kMidRGB[1] - kTopRGB[1]) * q;
                b = kTopRGB[2] + (kMidRGB[2] - kTopRGB[2]) * q;
            } else {                              // 中部 → 根部
                double q = (k - 0.35) / 0.65;
                r = kMidRGB[0] + (kLowRGB[0] - kMidRGB[0]) * q;
                g = kMidRGB[1] + (kLowRGB[1] - kMidRGB[1]) * q;
                b = kMidRGB[2] + (kLowRGB[2] - kMidRGB[2]) * q;
            }
            r += nr; g += ng; b += nb;
            if (y == H - 1) { r *= 0.55; g *= 0.60; b *= 0.55; }            // 贴窗口边压暗
            unsigned char* d = dst + ((size_t)y * W + x) * 4;
            int A = (int)(255 * edge);
            int R = (int)std::max(0.0, std::min(255.0, r));
            int G = (int)std::max(0.0, std::min(255.0, g));
            int B = (int)std::max(0.0, std::min(255.0, b));
            d[0] = (unsigned char)(B * A / 255);
            d[1] = (unsigned char)(G * A / 255);
            d[2] = (unsigned char)(R * A / 255);
            d[3] = (unsigned char)A;
        }
    }

    // 3) 几根长草叶：从草皮顶上再挑出来，细、略带弯，明显是"草"
    {
        double sp = 5.5 * dp;
        if (sp < 5.0) sp = 5.0;
        int nb = (int)(W / sp) + 2;
        for (int i = 0; i < nb; ++i) {
            unsigned s = HashN((unsigned)i * 3266489917u + 0x5A5Au);
            double x0 = (double)i * sp + (((s & 0xFF) / 255.0) - 0.5) * sp * 0.5;
            if (((s >> 8) & 3u) == 0) continue;
            if (x0 < 1 || x0 >= W - 1) continue;
            double hhgt = (2.5 + 7.5 * g_lawn) * dp * (0.45 + 1.0 * (((s >> 16) & 0xFF) / 255.0));
            double lean = ((((s >> 24) & 0xFF) / 255.0) - 0.5) * (2.2 + 3.4 * g_lawn) * dp;
            int bt = H - (int)std::lround(hgt[(int)x0]);
            int jn = (int)std::lround(hhgt);
            for (int j = 0; j < jn; ++j) {
                double t = (double)j / (double)std::max(1, jn);
                int y = bt - j;
                if (y < 1) break;
                double sway = 0.5 * std::sin(g_swayT * 2.1 + i) * t * dp;
                int x = (int)std::lround(x0 + lean * std::pow(t, 1.7) + sway);
                if (x < 0 || x >= W) continue;
                double edge = 1.0;
                if (x < fade) edge = (double)x / fade;
                if (W - x - 1 < fade) edge = (double)(W - x - 1) / fade;
                if (edge <= 0) continue;
                double glow = 0.55 + 0.45 * t;
                int R = (int)(118 * glow + 20);
                int G = (int)(176 * glow + 20);
                int B = (int)(86 * glow + 12);
                unsigned char* d = dst + ((size_t)y * W + x) * 4;
                int A = (int)(255 * edge);
                d[0] = (unsigned char)(B * A / 255);
                d[1] = (unsigned char)(G * A / 255);
                d[2] = (unsigned char)(R * A / 255);
                d[3] = (unsigned char)A;
            }
        }
    }
}

// 风吹：按行水平剪切（根部不动、越往上摆幅越大），顺带把"浇湿高光"一起合成

static void BlitPlantSway(const Bitmap& b, int dx, int dy, int W, int H, double phase, double shine) {
    unsigned char* dst = (unsigned char*)g_gBits;
    int a255 = (int)(255 * shine);
    double dp = g_dpi / 96.0;
    // 阵风：摆幅本身也缓慢起伏，"风一阵一阵吹过"
    double gust = 3.2 + 1.7 * std::sin(g_swayT * 0.75 + phase * 1.9);
    for (int y = 0; y < b.h; ++y) {
        int ty = dy + y;
        if (ty < 0 || ty >= H) continue;
        double k = (b.h > 1) ? (double)(b.h - 1 - y) / (b.h - 1) : 0.0;   // 0 根 → 1 顶
        int off = (int)std::lround(gust * dp * k * k *
                                   std::sin(g_swayT * 2.2 + phase + k * 0.9) +
                                   0.55 * dp * k * std::sin(g_swayT * 6.1 + phase * 2.2 + y * 0.35));
        for (int x = 0; x < b.w; ++x) {
            int tx = dx + x + off;
            if (tx < 0 || tx >= W) continue;
            const unsigned char* s = &b.px[((size_t)y * b.w + x) * 4];
            if (s[3] == 0) continue;
            unsigned char* d = dst + ((size_t)ty * W + tx) * 4;
            d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255;
            if (a255 > 0 && s[3] >= 40) {
                for (int c = 0; c < 3; ++c)
                    d[c] = (unsigned char)(d[c] + (255 - d[c]) * a255 / 255);
            }
        }
    }
}

// 窗口顶沿的彩灯串：一条浅下垂的电线横过整条花园，灯泡红的金的绿的蓝的轮着来，
// 灯泡周围加一圈"加法光"（直接往预乘缓冲上加光，草地和花叶上就会透出一团暖光）。
static void DrawGarland(int W, int H, int dpi, int bottomInset) {
    if (!g_santa) return;
    if (W < 80 || H < 40) return;
    double dp = dpi / 96.0;
    unsigned char* dst = (unsigned char*)g_gBits;
    const int xa = std::max(2, g_leftPad - (int)std::lround(6 * dp));
    const int xb = std::min(W - 3, g_leftPad + g_bandW + (int)std::lround(6 * dp));
    if (xb - xa < 60) return;
    const double baseY = (double)(H - bottomInset) - 30.0 * dp;    // 电线基准高度（草地上方）
    const double sag = 9.0 * dp;                                   // 每段下垂
    const double segLen = std::max(70.0, 150.0 * dp);
    const int nSeg = std::max(1, (int)std::lround((xb - xa) / segLen));

    auto wireY = [&](double fx) {          // fx: 0..1 横跨全宽
        double s = fx * nSeg;
        int i = (int)std::floor(s);
        if (i >= nSeg) i = nSeg - 1;
        double t = s - (double)i;
        return baseY + sag * std::sin(t * 3.14159265358979);
    };
    auto put = [&](int x, int y, int R, int G, int B) {
        if (x < 0 || x >= W || y < 0 || y >= H) return;
        unsigned char* d = dst + ((size_t)y * W + x) * 4;
        d[0] = (unsigned char)B; d[1] = (unsigned char)G; d[2] = (unsigned char)R; d[3] = 255;
    };
    auto addLight = [&](int x, int y, double k, const int* c) {
        if (x < 0 || x >= W || y < 0 || y >= H) return;
        if (k <= 0.0) return;
        unsigned char* d = dst + ((size_t)y * W + x) * 4;
        if (d[3] > 200) {
            // 已经是不透明的草/花叶：用 screen 混合（d + (255-d)*t），叠加多少层都不会顶到纯白。
            // 早前是直接 d += c*k，灯泡一放大、光晕互相重叠，整片草地被加到 255 —— 实机是一条白带。
            for (int i = 0; i < 3; ++i) {
                double t = k * (double)c[2 - i] / 255.0;
                double v = (double)d[i] + (255.0 - (double)d[i]) * t;
                d[i] = (unsigned char)std::min(255.0, v);
            }
        } else {
            // 透明区（桌面透出来的地方）：alpha 也走 screen，颜色朝 c*alpha 收敛，
            // 并且严格满足预乘约束 color <= alpha —— 否则多个光晕叠起来会被解码成一团白。
            int na = (int)((double)d[3] + (255.0 - (double)d[3]) * (k * 0.8));
            if (na > 150) na = 150;
            for (int i = 0; i < 3; ++i) {
                double tgt = (double)c[2 - i] * (double)na / 255.0;
                double v = (double)d[i] + (tgt - (double)d[i]) * (k * 0.9);
                if (v > (double)na) v = (double)na;
                if (v < 0.0) v = 0.0;
                d[i] = (unsigned char)v;
            }
            d[3] = (unsigned char)na;
        }
    };

    // 1) 电线：1px 深橄榄色，逐列画（保证连续）
    for (int x = xa; x <= xb; ++x) {
        double fx = (double)(x - xa) / (double)(xb - xa);
        int y = (int)std::lround(wireY(fx));
        put(x, y, 62, 78, 56);
        put(x, y + 1, 50, 64, 46);
        put(x, y + 2, 40, 52, 36);          // 电线 3px：灯泡 16px 了，1px 的线看着像头发丝
    }

    // 2) 灯泡：沿线均匀排
    static const int kBulb[5][3] = {
        { 240, 62, 52 }, { 255, 190, 70 }, { 82, 206, 118 },
        { 96, 150, 250 }, { 246, 116, 176 }
    };
    const double gap = std::max(56.0, 68.0 * dp);
    const double r = std::max(6.2, 8.2 * dp);          // 灯泡半径：太小的灯泡在草地上就是几个点，看不清
    int idx = 0;
    for (double px = (double)xa + gap * 0.5; px <= (double)xb; px += gap, ++idx) {
        double fx = (px - xa) / (double)(xb - xa);
        double wy = wireY(fx);
        const int* c = kBulb[idx % 5];
        double tw = 0.88 + 0.12 * std::sin(g_swayT * 2.3 + idx * 1.7);   // 各自呼吸，别同步闪；底线抬高，暗下来也是"亮着的"
        int bx = (int)std::lround(px);
        int by = (int)std::lround(wy + 1.4 * dp + r);
        // 灯座（挂在电线上的一小截）
        int capN = std::max(3, (int)std::lround(2.4 * dp));
        for (int k = 0; k < capN; ++k)
            put(bx, (int)std::lround(wy) + 1 + k, 78, 74, 68);
        // 光晕：外圈很淡、里圈稍浓，叠成一个软光团
        int gr = (int)std::lround(r * 2.6);
        for (int dy = -gr; dy <= gr; ++dy)
            for (int dx = -gr; dx <= gr; ++dx) {
                double dd = std::sqrt((double)dx * dx + (double)dy * dy);
                if (dd > gr) continue;
                double q = 1.0 - dd / (double)gr;
                addLight(bx + dx, by + dy, q * q * 0.58 * tw, c);
            }
        // 灯泡本体：同心圆按"玻璃灯泡"来画——外圈深色描边、中间饱和色、中心一小团近乎白的灯丝光
        int br = (int)std::lround(r);
        for (int dy = -br; dy <= br; ++dy)
            for (int dx = -br; dx <= br; ++dx) {
                double dd = std::sqrt((double)dx * dx + (double)dy * dy);
                if (dd > (double)br + 0.35) continue;
                double edge = dd / (double)br;
                int R, G, B;
                if (edge > 0.82) {                                   // 描边：压暗一档，球才有体积
                    double k = 0.52 * tw;
                    R = (int)(c[0] * k + 28 * (1.0 - k));
                    G = (int)(c[1] * k + 22 * (1.0 - k));
                    B = (int)(c[2] * k + 20 * (1.0 - k));
                } else if (edge > 0.5) {                             // 球身：饱和色
                    double k = tw;
                    R = (int)(c[0] * k); G = (int)(c[1] * k); B = (int)(c[2] * k);
                } else {                                             // 芯：白热
                    double e = 0.62 * tw * (1.0 - edge / 0.5);
                    R = (int)(c[0] * tw + (255 - c[0] * tw) * e);
                    G = (int)(c[1] * tw + (255 - c[1] * tw) * e);
                    B = (int)(c[2] * tw + (255 - c[2] * tw) * e);
                }
                // 左上一点镜面高光
                if (dx >= -2 && dx <= -1 && dy >= -2 && dy <= -1) { R = 255; G = 255; B = 255; }
                put(bx + dx, by + dy, R, G, B);
            }
    }
}

static void EnsureGardenBuffer(int W, int H) {
    if (W == g_gW && H == g_gH && g_gDib) return;
    if (g_gDib) {
        if (g_gOld) SelectObject(g_gDC, g_gOld);
        DeleteObject(g_gDib);
        g_gDib = nullptr;
    }
    BITMAPINFO bi; ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    g_gDib = CreateDIBSection(g_screenDC, &bi, DIB_RGB_COLORS, &g_gBits, nullptr, 0);
    g_gOld = (HBITMAP)SelectObject(g_gDC, g_gDib);
    g_gW = W; g_gH = H;
}

static void PushGarden(int x, int y, int W, int H) {
    POINT d = { x, y };
    SIZE s = { W, H };
    POINT sp = { 0, 0 };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    if (!UpdateLayeredWindow(g_garden, g_screenDC, &d, &s, g_gDC, &sp, 0, &bf, ULW_ALPHA)) {
        DWORD e = GetLastError();
        ResetScreenDC();
        if (!UpdateLayeredWindow(g_garden, g_screenDC, &d, &s, g_gDC, &sp, 0, &bf, ULW_ALPHA))
            Log("garden UpdateLayeredWindow fail err=%lu", e);
    }
}

static void HideAllBfly();        // 定义在后面：花园一藏，蝴蝶跟着藏

static void HideGarden() {
    if (g_gardenVisible) {
        ShowWindow(g_garden, SW_HIDE);
        g_gardenVisible = false;
    }
    HideAllBfly();
}

// ---------------------------------------------------------------------------
// 浇水的水珠/水花粒子（全部画在植物层里，坐标是窗台条带本地坐标）
// ---------------------------------------------------------------------------
struct WaterBit { double x, y, vx, vy, life, max, ty; int kind; };   // kind 0 水珠 1 水花
static std::vector<WaterBit> g_bits;
static double g_bitAcc = 0.0;
static int    g_splashPlant = -1;        // 刚浇完的那一株：放一小簇水花

static void SpawnSplash(double x, double y, int n, double power) {
    for (int i = 0; i < n; ++i) {
        WaterBit b;
        b.x = x + (rand() % 9 - 4) * 0.6;
        b.y = y - (rand() % 3);
        b.vx = ((rand() % 200) - 100) * 0.35 * power;
        b.vy = -(35.0 + (rand() % 55)) * power;
        b.max = 0.34 + (rand() % 12) / 100.0;
        b.life = b.max;
        b.ty = y; b.kind = 1;
        g_bits.push_back(b);
    }
}

static void UpdateBits(double dt, int H, int bottomInset) {
    // 正在浇水：出水口持续往下滴，水流从出水口一直落到土面
    // 每套动作各有"正在倒"的那几帧（水壶 2~4、尾巴卷壶 2~3、抬后腿 1~2），其余帧还没倒/收回来了
    {
        int st = g_state;
        bool pouring = (st == A_WATER || st == A_TCAN || st == A_PEE);
        bool inFrames = (st == A_WATER) ? (g_frame >= 2 && g_frame <= 4)
                      : (st == A_TCAN)  ? (g_frame >= 2 && g_frame <= 3)
                      :                   (g_frame >= 1 && g_frame <= 2);
        if (pouring && inFrames && g_job == 2 && g_jobPlant >= 0) {
            g_bitAcc += dt;
            Garden* gg = FindGarden(g_jobWin ? g_jobWin : g_target);
            double soilY = H - bottomInset + 1;
            double px = -1.0;
            if (gg && g_jobPlant < (int)gg->plants.size())
                px = g_leftPad + gg->plants[g_jobPlant].u * g_bandW;
            // 水源点 = 出水口在屏幕上的位置；落点 = 植物中心（微斜一点，像真的倒出来的）
            int spoutDx = 0, spoutUp = 0;
            WaterSpout(&spoutDx, &spoutUp);
            double sx = (g_x - g_gX0) + spoutDx;
            if (px < 0) px = sx;
            while (g_bitAcc >= 0.019) {
                g_bitAcc -= 0.019;
                WaterBit b;
                b.x = sx + (rand() % 5 - 2) * 0.9;
                // 从出水口那个高度往下滴（不是贴着土面），水线才拉得出来
                b.y = std::max(2.0, (double)(H - spoutUp)) + (rand() % 3 - 1);
                b.ty = soilY; b.kind = 0;
                double fall = b.ty - b.y;
                double tf = fall > 4.0 ? (-90.0 + std::sqrt(8100.0 + 1800.0 * fall)) / 900.0 : 0.0;
                b.vx = (tf > 0.01 ? (px - b.x) / tf : 0.0) + (rand() % 9 - 4) * 1.2;
                b.vy = 90.0;
                b.max = 3.0; b.life = 3.0;
                if (b.ty - b.y > 4) g_bits.push_back(b);
            }
        }
    }
    // 浇完那一下：植株上一小簇水花
    if (g_splashPlant >= 0) {
        Garden* gg = FindGarden((g_jobWin && IsWindow(g_jobWin)) ? g_jobWin : g_target);
        if (gg && g_splashPlant < (int)gg->plants.size()) {
            PlantInst& p = gg->plants[g_splashPlant];
            int idx = p.sp * 3 + p.stage;
            double topY = H - bottomInset - 6;
            if (idx >= 0 && idx < (int)g_plantArt.size()) topY = (H - bottomInset) - g_plantArt[idx].s.h;
            SpawnSplash(g_leftPad + p.u * g_bandW, topY, 7, 1.0);
        }
        g_splashPlant = -1;
    }

    for (size_t i = 0; i < g_bits.size();) {
        WaterBit& b = g_bits[i];
        if (b.kind == 0) {
            b.vy += 900.0 * dt;
            b.x += b.vx * dt; b.y += b.vy * dt;
            if (b.y >= b.ty) {                       // 打到植株：溅开
                SpawnSplash(b.x, b.ty, 4, 1.0);
                g_bits.erase(g_bits.begin() + (ptrdiff_t)i);
                continue;
            }
        } else {
            b.vy += 420.0 * dt;
            b.x += b.vx * dt; b.y += b.vy * dt;
            b.life -= dt;
            if (b.life <= 0) { g_bits.erase(g_bits.begin() + (ptrdiff_t)i); continue; }
        }
        ++i;
    }
    if (g_bits.size() > 260) g_bits.erase(g_bits.begin(), g_bits.begin() + (g_bits.size() - 260));
}

// 草坪的"能点的范围"（dip，从花园条底边往上算）：草叶只有十来像素高，
// 用户老戳不到，所以草皮上方再补一条看不见的"接右键带"
static const double kLawnHitDip = 36.0;

// 分层窗口只有 alpha>0 的像素才接鼠标；草皮上方全是 alpha=0 的空气，右键会直接漏到桌面。
// 这里把底部往上 kLawnHitDip 范围里还是空气的像素写成 alpha=1（肉眼看就是透明的），
// 等于给草坪铺一层看不见的接鼠垫，右键种花不用再精准戳草尖。
static void DrawHitPad(int W, int H) {
    unsigned char* dst = (unsigned char*)g_gBits;
    int pad = (int)(kLawnHitDip * g_dpi / 96.0);
    int y0 = std::max(0, H - pad);
    for (int y = y0; y < H; ++y) {
        unsigned char* row = dst + (size_t)y * W * 4;
        for (int x = 0; x < W; ++x) {
            unsigned char* d = row + x * 4;
            if (d[3] == 0) { d[0] = 0; d[1] = 0; d[2] = 0; d[3] = 1; }
        }
    }
}

static void DrawBits(int W, int H) {
    unsigned char* dst = (unsigned char*)g_gBits;
    for (auto& b : g_bits) {
        int a = 255;
        if (b.kind == 1) a = (int)(235.0 * b.life / (b.max > 0 ? b.max : 1));
        if (a <= 0) continue;
        int sz = (b.kind == 0) ? 2 : 1;
        int cx = (int)std::lround(b.x), cy = (int)std::lround(b.y);
        int rh = sz, rv = sz;
        if (b.kind == 0) { rv = 4; rh = 2; }        // 水珠是竖长的短条
        for (int y = -rv; y <= rv; ++y) {
            int ty = cy + y;
            if (ty < 0 || ty >= H) continue;
            for (int x = -rh; x <= rh; ++x) {
                int tx = cx + x;
                if (tx < 0 || tx >= W) continue;
                // 水珠：外圈淡蓝，中心近白
                int r = 122, g = 196, bl = 236;
                if (x * x + y * y * 2 <= 3) { r = 236; g = 250; bl = 255; }
                if (b.kind == 0 && x * x * 2 + y * y <= 2) { r = 236; g = 250; bl = 255; }
                unsigned char* d = dst + ((size_t)ty * W + tx) * 4;
                d[0] = (unsigned char)(bl * a / 255);
                d[1] = (unsigned char)(g * a / 255);
                d[2] = (unsigned char)(r * a / 255);
                d[3] = (unsigned char)a;
            }
        }
    }
}

static void UpdateGarden(double dt) {
    if (!g_garden) return;
    // 草坪/花朵挂在一块"稳定的"窗口上：猫被扔到桌面时 g_target 会变成空，
    // 但窗台花园不该跟着消失（用户：丢下来之后草坪就没了）
    // 干活期间把窗口锁死：光标在窗口缝隙间来回跳时，中途换窗台会让水浇一半就断
    HWND gw = nullptr;
    // 一个窗口"还能挂牌"的完整条件：句柄在、没最小化、没被藏起来（有些软件点×只是缩进托盘、
    // 窗口其实还活着，旧版只查了 IsWindow/IsIconic，于是草坪就悬空停在它原来的位置不走了）
    auto canHost = [](HWND h) {
        return h && IsWindow(h) && IsWindowVisible(h) && !IsIconic(h) && !IsCloaked(h);
    };
    if (g_job && canHost(g_jobWin)) {
        gw = g_jobWin;
    } else {
        if (g_gardenWin && !canHost(g_gardenWin)) g_gardenWin = nullptr;   // 挂了牌的窗口没了就摘牌
        if (canHost(g_target)) g_gardenWin = g_target;
        gw = canHost(g_target) ? g_target : g_gardenWin;
    }
    if (!gw || !canHost(gw)) gw = nullptr;      // 一个能挂的窗口都没有 → 走"落到任务栏"这条
    // 窗口顶边贴着屏幕顶（最大化/全屏/贴边）时，窗台上方没有地方长草也站不了猫 ——
    // 以前这里直接 HideGarden，结果在老机器上（大家都爱把窗口最大化）整只猫和草坪一起消失，
    // 用户报的就是"草坪没显示在当前打开的窗口"。现在按"这个窗口没有窗台"处理，落到任务栏上沿。
    if (gw) {
        RECT rr;
        HMONITOR m2 = MonitorFromWindow(gw, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi2; ZeroMemory(&mi2, sizeof(mi2)); mi2.cbSize = sizeof(mi2);
        if (GetVisualRect(gw, &rr) && m2 && GetMonitorInfoW(m2, &mi2)) {
            int need = g_gardenH > 0 ? g_gardenH : (int)std::lround(34 * g_dpi / 96.0);
            if (rr.top - (int)mi2.rcMonitor.top < need + 2) {
                gw = nullptr;
                // 草坪已经判定"这个窗口没地方挂"，顺手把猫脚下的地也重算一次：
                // 不然猫要等 400ms 的目标轮询才知道地没了，中间那几百毫秒会是"草坪落到下面、猫还悬在上面"
                UpdateEdge();
            }
        }
    }
    if (g_paused) { HideGarden(); return; }
    RECT r = { 0, 0, 0, 0 };
    HMONITOR mon = nullptr;
    MONITORINFO mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
    int x0 = 0, x1 = 0, topY = 0;
    bool onTaskbar = false;
    if (gw) {
        if (!GetVisualRect(gw, &r) || r.right - r.left < 140) { HideGarden(); return; }
        mon = MonitorFromWindow(gw, MONITOR_DEFAULTTONEAREST);
        if (!mon || !GetMonitorInfoW(mon, &mi)) { HideGarden(); return; }
        x0 = std::max((int)r.left, (int)mi.rcMonitor.left);
        x1 = std::min((int)r.right, (int)mi.rcMonitor.right);
        topY = (int)r.top;
    } else {
        // 桌面上一个窗口都没有：草坪和花落到任务栏上沿（工作区底边），别整条消失
        mon = MonitorFromPoint(POINT{ (int)g_x, (int)g_edgeY }, MONITOR_DEFAULTTONEAREST);
        if (!mon) mon = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTONEAREST);
        if (!mon || !GetMonitorInfoW(mon, &mi)) { HideGarden(); return; }
        onTaskbar = true;
        x0 = mi.rcWork.left;
        x1 = mi.rcWork.right;
        topY = mi.rcWork.bottom;
        // 宿主句柄：任务栏模式下用桌面窗口（稳定、不会消失），只当花园的"挂牌窗口"用
        HWND desk = GetShellWindow();
        if (!desk) desk = GetDesktopWindow();
        gw = desk;
    }
    if (x1 - x0 < 100) { HideGarden(); return; }
    g_gardenHost = gw;

    Garden* g = EnsureGarden(gw);
    int wDip = (int)((double)(x1 - x0) * 96 / g_dpi);
    if (g->widthDip == 0 || g_forceLayout || std::abs(g->widthDip - wDip) > 80) {
        LayoutGarden(g, wDip);
        g_forceLayout = false;
    }
    AdvanceGarden(g, dt);

    int W = x1 - x0;
    int H = g_gardenH;
    int bottomInset = (int)(1 * g_dpi / 96.0);
    // 窗口贴着屏幕顶端（最大化/全屏）时，窗台上方没有空间给植物，就别硬塞
    if (!onTaskbar && topY - H < mi.rcMonitor.top + 2) { HideGarden(); return; }

    // 避让左边距与右上角三按钮区
    g_gX0 = x0;
    g_gStripW = W;
    g_leftPad = (int)(22 * g_dpi / 96.0);
    int btnW = (int)(118 * g_dpi / 96.0);
    g_bandW = W - g_leftPad - btnW;
    if (g_bandW < 40) { g_leftPad = (int)(10 * g_dpi / 96.0); g_bandW = std::max(10, W - g_leftPad - 10); }

    RECT gr = { x0, topY - H, x1, topY };
    g_gardenTopY = topY;
    if (!onTaskbar && !g_dragging && IsCovered(gr, gw)) { HideGarden(); return; }

    // 窗口→任务栏、任务栏→窗口 换宿主时淡入一下，不是"啪"地一下整条蹦出来
    int wantMode = onTaskbar ? 1 : 0;
    if (wantMode != g_gardenMode) {
        g_gardenMode = wantMode;
        g_gardenFadeK = 0.0;
        Log("garden mode -> %s", onTaskbar ? "taskbar" : "window");
    }
    if (g_gardenFadeK < 1.0) g_gardenFadeK = std::min(1.0, g_gardenFadeK + dt / 0.42);

    EnsureGardenBuffer(W, H);
    memset(g_gBits, 0, (size_t)W * H * 4);
    g_swayT += dt;
    DrawMoss(W, H, g_dpi);

    for (int i = 0; i < (int)g->plants.size(); ++i) {
        PlantInst& p = g->plants[i];
        int idx = p.sp * 3 + p.stage;
        if (idx < 0 || idx >= (int)g_plantArt.size()) idx = 0;
        PlantSprite& art = g_plantArt[idx];
        Bitmap* bm = (p.water < 0.15) ? &art.w : &art.s;
        if (bm->w <= 0 || bm->h <= 0) continue;
        int cx = g_leftPad + (int)(p.u * g_bandW);
        int bottom = H - bottomInset;
        // 每株自己的相位：风不会让一排花整齐划一地摆
        double phase = p.u * 5.4 + p.sp * 2.3;
        if (p.pop > 0.02) {
            Bitmap tmp = ResizeBilinear(*bm, 1.0 + 0.13 * p.pop);
            BlitPlantSway(tmp, cx - tmp.w / 2, bottom - tmp.h + (int)p.yJit, W, H,
                          phase, p.wet * 0.55);
        } else {
            BlitPlantSway(*bm, cx - bm->w / 2, bottom - bm->h + (int)p.yJit, W, H,
                          phase, p.wet * 0.55);
        }
    }
    // 彩灯串画在花之后：灯泡和光晕压在花前面，怎么种都看得见（圣诞套装开着才挂）
    DrawGarland(W, H, g_dpi, bottomInset);
    // 水珠/水花画在花之后：不然整条水流都被花叶和草叶盖住，只剩"倒了个寂寞"
    UpdateBits(dt, H, bottomInset);
    DrawBits(W, H);
    DrawHitPad(W, H);      // 草皮上方补一层看不见的接鼠垫（右键种花才点得到）

    // 调试：一秒一次把每朵花的屏幕位置打出来（右键选花要靠它定位）
    if (g_debug) {
        static ULONGLONG lastPlog = 0;
        ULONGLONG nowT = GetTickCount64();
        if (nowT - lastPlog > 1000) {
            lastPlog = nowT;
            for (size_t i = 0; i < g->plants.size(); ++i) {
                PlantInst& p = g->plants[i];
                int idx = p.sp * 3 + p.stage;
                if (idx < 0 || idx >= (int)g_plantArt.size()) continue;
                Bitmap& bb = (p.water < 0.15) ? g_plantArt[idx].w : g_plantArt[idx].s;
                int cx = g_leftPad + (int)(p.u * g_bandW);
                Log("plantpos i=%d sp=%d st=%d sx=%d sy=%d w=%d h=%d wtr=%.2f gw=%.2f",
                    (int)i, p.sp, p.stage,
                    (int)g_gX0 + cx - bb.w / 2, topY - (int)(1 * g_dpi / 96.0) - bb.h, bb.w, bb.h,
                    p.water, p.grow);
            }
        }
    }

    // 淡入：整条（预乘 alpha，四个通道一起乘同一个系数）
    if (g_gardenFadeK < 0.999) {
        double k = g_gardenFadeK;
        int n = W * H;
        unsigned char* p = (unsigned char*)g_gBits;
        for (int i = 0; i < n; ++i) {
            int o = i * 4;
            p[o] = (unsigned char)(p[o] * k);
            p[o + 1] = (unsigned char)(p[o + 1] * k);
            p[o + 2] = (unsigned char)(p[o + 2] * k);
            p[o + 3] = (unsigned char)(p[o + 3] * k);
        }
    }

    PushGarden(x0, topY - H, W, H);
    if (!g_gardenVisible) {
        ShowWindow(g_garden, SW_SHOWNOACTIVATE);
        g_gardenVisible = true;
        RaiseStack();          // 刚显示的窗口会跑到最前面，立刻按当前层次重排一次
    }
}

// ---------------------------------------------------------------------------
// 状态机
// ---------------------------------------------------------------------------
static void EnterState(int s) {
    if (g_state == s && g_frame == 0) return;
    if ((s == A_WALL || s == A_LEDGE || s == A_LAND || s == A_LEAP) && g_state != s) {
        // 只在"攀爬这几趟动作之间"淡化：起跳→贴框爬→翻上沿，尺寸和朝向都对得上。
        // 从走路/站立直接淡进贴框爬会把横着走的猫和竖着爬的猫叠成一坨（又宽又飘的鬼影），
        // 所以从别的动作切进来就干脆点，直接换帧。
        bool sameFamily = (g_state == A_WALL || g_state == A_LEDGE || g_state == A_LEAP);
        if (sameFamily) {
            g_xfPrev = CurrentBitmap();      // 拷贝切换前那一帧，用于 0.18s 交叉淡化
            g_xfT = 0.0;
        } else {
            g_xfPrev = Bitmap();
            g_xfT = 1.0;
        }
    }
    g_state = s;
    g_frame = 0;
    g_frameAcc = 0.0;
}

static void ChooseIdleAction() {
    if (g_job) return;                     // 正在干活就别乱跑
    if (g_hovering || g_petKind) return;   // 用户正在摸它，别乱动
    if (g_walkTray) return;                // 正在往托盘旁边走，别半路改成坐下/打理花
    ULONGLONG now = GetTickCount64();
    if (g_state == A_REST) { g_nextIdleAction = now + 4000 + rand() % 5000; return; }
    if (g_state == A_SLEEP) { g_nextIdleAction = now + 3000 + rand() % 3000; return; }
    // 忙活了半天，累了就趴下睡一觉
    // 刚重置完那阵子新苗都蔫着等水，别趴下睡，先把水挨个浇完
    if (g_busy > (g_debug ? 12.0 : 38.0) && now >= g_rushUntil) {
        g_busy = 0.0;
        EnterState(A_SLEEP);
        g_sleepUntil = now + 9000 + rand() % 11000;
        g_nextIdleAction = g_sleepUntil + 2000;
        Log("sleep start");
        return;
    }
    // 重置后的"补浇清单"期间：别闲逛、别歇脚，先把新苗挨个浇完
    if (now < g_rushUntil) {
        Garden* ga = FindGarden((g_jobWin && IsWindow(g_jobWin)) ? g_jobWin : g_target);
        if (ga) for (auto& p : ga->plants)
            if (p.water < 0.30) { g_nextIdleAction = now + 1200; return; }
    }
    int r = rand() % 100;
    if (r < 44) { EnterState(A_CRAWL); g_nextIdleAction = now + 5000 + rand() % 6000; }
    else if (r < 60) {
        // 以前这里是原地 EnterState(A_TEND)：站在空地上凭空做"照料"，爪子对着空气。
        // 现在改成真开一趟活——走过去摸一朵够得着的花；一朵都够不着（全是嫩苗/多肉）就做点别的
        if (StartTendJob()) { g_nextIdleAction = now + 6500 + rand() % 4000; }
        else { EnterState(A_IDLE); g_nextIdleAction = now + 3000 + rand() % 3000; }
    }
    else if (r < 70) { EnterState(A_WATER); g_nextIdleAction = now + 5000 + rand() % 6000; }
    else if (r < 84) {                     // 偶尔找地方坐下打盹
        EnterState(A_REST);
        g_restUntil = now + 5000 + rand() % 7000;
        g_nextIdleAction = g_restUntil + 3000;
        Log("rest start");
    }
    else { EnterState(A_IDLE); g_nextIdleAction = now + 5000 + rand() % 6000; }
}

// 角色当前贴靠点（屏幕坐标）
static double JumpLift();          // 定义在后面：跳起来抓的抛物线抬升

// 转起来之后画布要装得下整只（宽高都按旋转后的外接框算）
static void RotCanvasSize(const Bitmap& b, double ang, int* outW, int* outH) {
    double c = std::fabs(std::cos(ang)), s = std::fabs(std::sin(ang));
    *outW = (int)std::ceil(b.w * c + b.h * s) + 4;
    *outH = (int)std::ceil(b.w * s + b.h * c) + 4;
}

// 把一帧绕自身中心转 ang 弧度（双线性采样，预乘 alpha 直接插值）。猫在手里被甩、飞出去都靠这个
static void BuildRotCanvas(const Bitmap& b, double ang, Bitmap* out) {
    int W = 0, H = 0;
    RotCanvasSize(b, ang, &W, &H);
    if (W <= 0 || H <= 0) return;
    if (out->w != W || out->h != H || out->px.size() != (size_t)W * H * 4)
        out->px.assign((size_t)W * H * 4, 0);
    out->w = W; out->h = H;
    memset(out->px.data(), 0, out->px.size());
    double c = std::cos(ang), s = std::sin(ang);
    double cx = b.w / 2.0, cy = b.h / 2.0, ox = W / 2.0, oy = H / 2.0;
    for (int y = 0; y < H; ++y) {
        double dy = y + 0.5 - oy;
        unsigned char* drow = &out->px[(size_t)y * W * 4];
        for (int x = 0; x < W; ++x) {
            double dx = x + 0.5 - ox;
            double sx = cx + dx * c + dy * s;
            double sy = cy - dx * s + dy * c;
            if (sx < 0.0 || sy < 0.0 || sx >= b.w || sy >= b.h) continue;
            int i0 = (int)std::floor(sx), j0 = (int)std::floor(sy);
            double fx = sx - i0, fy = sy - j0;
            int i1 = std::min(i0 + 1, b.w - 1), j1 = std::min(j0 + 1, b.h - 1);
            const unsigned char* p00 = &b.px[((size_t)j0 * b.w + i0) * 4];
            const unsigned char* p10 = &b.px[((size_t)j0 * b.w + i1) * 4];
            const unsigned char* p01 = &b.px[((size_t)j1 * b.w + i0) * 4];
            const unsigned char* p11 = &b.px[((size_t)j1 * b.w + i1) * 4];
            unsigned char* d = drow + (size_t)x * 4;
            for (int k = 0; k < 4; ++k) {
                double v = (p00[k] * (1 - fx) + p10[k] * fx) * (1 - fy) +
                           (p01[k] * (1 - fx) + p11[k] * fx) * fy;
                d[k] = (unsigned char)(v < 0 ? 0 : (v > 255 ? 255 : std::lround(v)));
            }
        }
    }
}

static void ComputePosition(int* outX, int* outY, int* outW, int* outH) {
    Bitmap& b = CurrentBitmap();
    if (g_rotMode) {                        // 被甩着 / 飞着：位置由旋转画布决定
        int W = 0, H = 0;
        RotCanvasSize(b, g_rotAng, &W, &H);
        *outX = (int)std::lround(g_rotCx - W / 2.0);
        *outY = (int)std::lround(g_rotCy - H / 2.0);
        *outW = W; *outH = H;
        return;
    }
    int anchorY = g_edgeY;     // 站立时是窗口顶沿；拖拽时被设为光标 y
    int x = (int)std::lround(g_x - b.w / 2.0);
    int y;
    if (g_forceYActive) y = g_forcedFootY - b.h;
    else if (g_actions[g_state].def.anchor == ANCHOR_TOP) y = anchorY;
    else y = anchorY - b.h;
    x += (int)std::lround(g_grabDx);        // 抓蝴蝶：朝虫子那边蹬出去（水平位移）
    y -= (int)std::lround(g_grabDy);        // 小跳 / 大跳的抛物线，脚底跟着离开窗沿
    // 保底：整只猫必须落在显示器可见范围内
    {
        HMONITOR mon = MonitorFromPoint(POINT{ x + b.w / 2, y + b.h / 2 }, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
        if (mon && GetMonitorInfoW(mon, &mi)) {
            if (x + b.w > mi.rcMonitor.right) x = mi.rcMonitor.right - b.w;
            if (x < mi.rcMonitor.left) x = mi.rcMonitor.left;
            // 底边按"工作区"收，不按整块屏：整块屏会把猫塞进任务栏里，下半截被任务栏盖掉
            if (y + b.h > mi.rcWork.bottom) y = mi.rcWork.bottom - b.h;
            if (y < mi.rcMonitor.top) y = mi.rcMonitor.top;
        }
    }
    *outX = x; *outY = y; *outW = b.w; *outH = b.h;
}
// 光标是否落在角色不透明区域
// 猫的"视觉外框"：ComputePosition 给的是整帧画布。圣诞套装那版顶上还多出 kSantaPad 的透明，
// 直接拿画布框去算蝴蝶圈/抚摸框，框会整体往上飘一大截——光标停在猫头顶上方一大段也算"在逗它"，
// 猫就一直压低身子干盯（用户看到的"鼠标放猫正上方，猫卡着不动"）。这里按不透明像素收紧。
static void CatVisualBox(int* ox, int* oy, int* ow, int* oh) {
    int sx, sy, sw, sh;
    ComputePosition(&sx, &sy, &sw, &sh);
    *ox = sx; *oy = sy; *ow = sw; *oh = sh;
    Bitmap& b = CurrentBitmap();
    if (b.w != sw || b.h != sh || b.px.empty()) return;
    static ULONGLONG tBox = 0;
    static int vx0 = 0, vy0 = 0, vx1 = -1, vy1 = -1, vw = 0, vh = 0;
    ULONGLONG now = GetTickCount64();
    if (now - tBox > 100 || vw != b.w || vh != b.h || vx1 < 0) {   // 100ms 刷一次就够，别每帧扫全图
        tBox = now; vw = b.w; vh = b.h;
        int x0 = b.w, x1 = -1, y0 = b.h, y1 = -1;
        for (int y = 0; y < b.h; ++y) {
            const unsigned char* row = &b.px[(size_t)y * b.w * 4];
            for (int x = 0; x < b.w; ++x) {
                if (row[x * 4 + 3] < 24) continue;
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            }
        }
        if (x1 < 0) { vx0 = 0; vy0 = 0; vx1 = b.w - 1; vy1 = b.h - 1; }
        else { vx0 = x0; vy0 = y0; vx1 = x1; vy1 = y1; }
    }
    *ox = sx + vx0; *oy = sy + vy0;
    *ow = vx1 - vx0 + 1; *oh = vy1 - vy0 + 1;
}

static bool CursorOnCat(int cx, int cy) {
    int sx, sy, sw, sh;
    ComputePosition(&sx, &sy, &sw, &sh);
    int px = cx - sx, py = cy - sy;
    if (px < 0 || py < 0 || px >= sw || py >= sh) return false;
    Bitmap& b = CurrentBitmap();
    if (b.w != sw || b.h != sh) return false;
    return b.px[((size_t)py * b.w + px) * 4 + 3] > 24;
}

// 光标是否落在角色外接框里（带外扩）：摸猫动画会变形，用轮廓判定会来回抖
static bool CursorInCatBox(int cx, int cy, int pad) {
    int sx, sy, sw, sh;
    CatVisualBox(&sx, &sy, &sw, &sh);
    return cx >= sx - pad && cx <= sx + sw + pad && cy >= sy - pad && cy <= sy + sh + pad;
}

// 抓蝴蝶动作 <-> 编号（4 = 跳起来抓）
static int BflyAction(int kind) {
    return kind == 1 ? A_SWAT : (kind == 2 ? A_POUNCE : (kind == 3 ? A_REACH : A_JUMP));
}

// 一帧里"朝 side 方向伸出去最远的那只爪尖"在哪（帧内坐标）。蝴蝶/光标在猫的哪边就用哪边的爪。
// 之前是按 0.42 的固定比例猜的，AI 出的帧爪子伸得比这远，结果猫跳到位了爪子却没搭在虫身上。
static bool PawTipIn(const Bitmap& b, double side, int* outX, int* outY) {
    if (b.w <= 0 || b.h <= 0 || b.px.empty()) return false;
    int yA = (int)(b.h * 0.16), yB = (int)(b.h * 0.86);
    int bestProj = -1000000, bestX = -1;
    for (int y = yA; y < yB; ++y) {
        const unsigned char* row = &b.px[(size_t)y * b.w * 4];
        for (int x = 0; x < b.w; ++x) {
            if (row[x * 4 + 3] < 70) continue;
            int proj = (int)std::lround(side * (double)(x - b.w / 2));
            if (proj > bestProj) { bestProj = proj; bestX = x; }
        }
    }
    if (bestX < 0) return false;
    int sum = 0, n = 0;
    for (int y = yA; y < yB; ++y) {
        const unsigned char* row = &b.px[(size_t)y * b.w * 4];
        for (int x = std::max(0, bestX - 4); x <= std::min(b.w - 1, bestX + 4); ++x) {
            if (row[x * 4 + 3] < 70) continue;
            sum += y; ++n;
        }
    }
    *outX = bestX;
    *outY = (n > 0) ? (sum / n) : ((yA + yB) / 2);
    return true;
}

// 抓蝴蝶的动作里"爪子伸得最开"的是第几帧（落点和跳多高都按这一帧实测）
static int PawApexFrame(int st) {
    int n = (int)g_actions[st].scaled.size();
    if (n <= 0) return 0;
    if (st == A_JUMP) return std::min(n - 1, 4);
    if (st == A_POUNCE) return std::min(n - 1, 3);
    if (st == A_SWAT) return std::min(n - 1, 2);
    return std::min(n - 1, 3);
}

// 取某一帧（含镜像规则，和 CurrentBitmap 一致）
static const Bitmap* FrameBitmap(int st, int idx) {
    if (st < 0 || st >= kActionCount) return nullptr;
    const std::vector<Bitmap>& v = g_actions[st].scaled;
    if (v.empty()) return nullptr;
    idx = std::max(0, std::min(idx, (int)v.size() - 1));
    if (g_bflyLeft) {
        if (st == A_SWAT && idx < (int)g_swatFlip.size()) return &g_swatFlip[idx];
        if (st == A_POUNCE && idx < (int)g_pounceFlip.size()) return &g_pounceFlip[idx];
        if (st == A_REACH && idx < (int)g_reachFlip.size()) return &g_reachFlip[idx];
        if (st == A_JUMP && idx < (int)g_jumpFlip.size()) return &g_jumpFlip[idx];
        if (st == A_STALK && idx < (int)g_stalkFlip.size()) return &g_stalkFlip[idx];
    }
    return &v[idx];
}

// 当前画出来的这一帧，朝 side 方向的爪尖在屏幕上的位置
static bool CurPawTip(double side, int* outSX, int* outSY) {
    int sx, sy, sw, sh;
    ComputePosition(&sx, &sy, &sw, &sh);
    Bitmap& b = CurrentBitmap();
    if (b.w != sw || b.h != sh) return false;
    int px = 0, py = 0;
    if (!PawTipIn(b, side, &px, &py)) return false;
    *outSX = sx + px; *outSY = sy + py;
    return true;
}

// 跳起来抓：整套动作播到一半时整只猫最高抬到身高的 0.62（抛物线，起落都缓）
static double JumpLift() {
    if (g_state != A_JUMP) return 0.0;
    Action& a = g_actions[A_JUMP];
    double total = (double)a.def.frames * a.def.frameMs;
    if (total <= 0) return 0.0;
    double u = (g_frame * (double)a.def.frameMs + g_frameAcc) / total;
    double t = (u - 0.20) / 0.66;             // 前两帧蹲着蹬地、最后半帧落地；最高点在 u≈0.53（正好是爪子伸开那帧）
    if (t <= 0.0 || t >= 1.0) return 0.0;
    double h = (a.scaled.empty() || a.scaled[0].h <= 0) ? 200.0 : a.scaled[0].h;
    double peak = (g_grabLiftPeak > 0) ? g_grabLiftPeak : 0.62 * h;   // 高度按虫子在哪现算
    return peak * std::sin(3.1415926535 * t);
}

// ---------------------------------------------------------------------------
// 真蝴蝶：花开引蝶 / 停在花上扇翅膀 / 被猫盯上、被抓
// ---------------------------------------------------------------------------
static bool EnsureBflyWin(RealBfly& b) {
    int W = g_rbCW, H = g_rbCH;
    if (W <= 4 || H <= 4) return false;
    if (!b.hwnd) {
        b.hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                 L"YuanDingGarden", L"", WS_POPUP, 0, 0, W, H,
                                 nullptr, nullptr, g_hInst, nullptr);
        if (!b.hwnd) { Log("bfly window fail err=%lu", GetLastError()); return false; }
        b.dc = CreateCompatibleDC(g_screenDC);
    }
    if (b.w != W || b.h != H || !b.dib) {
        if (b.dib) {
            if (b.oldDib) SelectObject(b.dc, b.oldDib);
            DeleteObject(b.dib);
            b.dib = nullptr; b.bits = nullptr;
        }
        BITMAPINFO bi; ZeroMemory(&bi, sizeof(bi));
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = W;
        bi.bmiHeader.biHeight = -H;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        b.dib = CreateDIBSection(g_screenDC, &bi, DIB_RGB_COLORS, &b.bits, nullptr, 0);
        if (!b.dib) { Log("bfly dib fail"); return false; }
        b.oldDib = (HBITMAP)SelectObject(b.dc, b.dib);
        b.w = W; b.h = H;
    }
    return b.bits != nullptr;
}

static void HideBfly(RealBfly& b) {
    b.alive = false; b.flee = 0; b.grab = 0; b.caught = false;
    if (b.hwnd) ShowWindow(b.hwnd, SW_HIDE);
}

static void HideAllBfly() {
    for (auto& b : g_rbs) if (b.alive) HideBfly(b);
}

// 把蝴蝶按"横向压缩 kx"贴进 DIB 的中央：俯视看就是翅膀在扇，身体跟着略窄一点，远看完全像
static void DrawBflySprite(unsigned char* dst, int W, int H, const Bitmap& b, double kx, double alpha) {
    if (b.w <= 0 || b.h <= 0) return;
    double dw = b.w * kx;
    if (dw < 6.0) dw = 6.0;
    int x0 = (int)((W - dw) * 0.5);
    int y0 = (int)((H - b.h) * 0.5);
    for (int y = 0; y < b.h; ++y) {
        int ty = y0 + y;
        if (ty < 0 || ty >= H) continue;
        for (int x = 0; x < (int)dw; ++x) {
            int tx = x0 + x;
            if (tx < 0 || tx >= W) continue;
            double sx = (x + 0.5) * b.w / dw - 0.5;      // 双线性：压缩后不留锯齿
            int i0 = (int)std::floor(sx);
            double f = sx - i0;
            if (i0 < 0) { i0 = 0; f = 0.0; }
            if (i0 > b.w - 2) { i0 = (b.w > 1) ? b.w - 2 : 0; f = (b.w > 1) ? 1.0 : 0.0; }
            const unsigned char* p0 = &b.px[((size_t)y * b.w + i0) * 4];
            const unsigned char* p1 = (i0 + 1 < b.w) ? p0 + 4 : p0;
            unsigned char* d = dst + ((size_t)ty * W + tx) * 4;
            for (int c = 0; c < 4; ++c) {
                double v = p0[c] * (1.0 - f) + p1[c] * f;
                v *= alpha;
                d[c] = (unsigned char)(v < 0 ? 0 : (v > 255.0 ? 255 : (int)std::lround(v)));
            }
        }
    }
}

static void PushBflyWin(RealBfly& b, int cx, int cy) {
    POINT d = { cx - b.w / 2, cy - b.h / 2 };
    SIZE s = { b.w, b.h };
    POINT sp = { 0, 0 };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    if (!UpdateLayeredWindow(b.hwnd, g_screenDC, &d, &s, b.dc, &sp, 0, &bf, ULW_ALPHA))
        Log("bfly UpdateLayeredWindow fail err=%lu", GetLastError());
}

static void SpawnBfly(Garden* g) {
    std::vector<int> open;
    for (int i = 0; i < (int)g->plants.size(); ++i)
        if (g->plants[i].stage >= 2) open.push_back(i);
    if (open.empty()) return;
    RealBfly* b = nullptr;
    for (auto& x : g_rbs) if (!x.alive) { b = &x; break; }
    if (!b) return;
    int pi = open[rand() % open.size()];
    int ai = g->plants[pi].sp * 3 + 2;
    double top = (ai >= 0 && ai < (int)g_plantArt.size() && g_plantArt[ai].s.h > 0)
                     ? (double)g_plantArt[ai].s.h : 60.0;
    double dp = g_dpi / 96.0;
    b->alive = true;
    b->kind = rand() % 4;
    b->seed = (double)(rand() % 1000) * 0.006;
    b->t = 0;
    b->life = 12.0 + (rand() % 800) / 100.0;           // 待 12~20 秒：够猫从旁边走过去再扑
    b->dodge = 0; b->flee = 0; b->grab = 0; b->caught = false; b->lastDodge = 0;
    b->hx = PlantWorldX(g, pi);
    b->hy = (double)g_gardenTopY - top - (20 + rand() % 14) * dp;   // 花头正上方一点：像刚落了朵花
    b->px = b->hx; b->py = b->hy;
    Log("bfly arrive kind=%d at %.0f,%.0f life=%.1fs", b->kind, b->hx, b->hy, b->life);
}

// 每帧推进：来客排期、悬停轨迹、扇翅膀、被抓/飞走
static void UpdateButterflies(double dt) {
    ULONGLONG now = GetTickCount64();
    double dp = g_dpi / 96.0;
    if (!g_garden || !g_gardenVisible || g_paused) {
        HideAllBfly(); g_rbNextAt = 0; return;
    }
    // 花园这一刻挂在哪个句柄上就跟哪个（任务栏模式 = 桌面窗口，猫被丢到桌面时 g_target 会空）
    Garden* g = g_gardenHost ? FindGarden(g_gardenHost) : nullptr;
    if (!g && g_gardenWin) g = FindGarden(g_gardenWin);
    if (!g && g_target) g = FindGarden(g_target);
    if (!g) { HideAllBfly(); g_rbNextAt = 0; return; }

    bool bloom = false;
    for (auto& p : g->plants) if (p.stage >= 2) { bloom = true; break; }
    if (!bloom) {
        for (auto& b : g_rbs) if (b.alive) { HideBfly(b); Log("bfly no bloom -> gone"); }
        g_rbNextAt = 0;
        return;
    }
    if (g_rbNextAt == 0) {
        g_rbNextAt = now + 4000 + rand() % 6000;       // 刚开花：4~10 秒后第一只就来
        Log("bfly bloom -> first visit in %dms", (int)(g_rbNextAt - now));
    }

    int aliveN = 0;
    for (int i = 0; i < 2; ++i) {
        RealBfly& b = g_rbs[i];
        if (!b.alive) continue;
        ++aliveN;
        b.t += dt;

        double up = 0.0, side = 0.0, fade = 1.0, shrink = 1.0;
        if (b.caught) {                                  // 被抓进爪子里：缩、淡出
            b.grab = std::max(0.0, b.grab - dt / 0.26);
            shrink = 0.45 + 0.55 * b.grab;
            fade = b.grab;
            if (b.grab <= 0.002) { HideBfly(b); continue; }
        } else if (b.flee > 0.0) {                       // 待够了：往上升、往旁边飘、淡出
            b.flee = std::min(1.0, b.flee + dt / 1.15);
            double e = b.flee * b.flee;
            up = 150 * dp * e;
            side = ((b.seed > 3.0) ? 1.0 : -1.0) * 70 * dp * e;
            fade = 1.0 - e * 0.95;
            if (b.flee >= 1.0) {
                HideBfly(b);
                g_rbNextAt = now + (13 + rand() % 19) * 1000ull;
                Log("bfly left -> next in %dms", (int)(g_rbNextAt - now));
                continue;
            }
        } else if (b.t >= b.life) {
            b.flee = 0.0001;
        } else {
            // 猫凑得很近：窜一下（有冷却，不然会被一直贴着抖）
            int sx, sy, sw, sh;
            ComputePosition(&sx, &sy, &sw, &sh);
            double catCx = sx + sw / 2.0;
            if (now >= b.lastDodge + 2400 && std::fabs(b.px - catCx) < 54 * dp &&
                b.py > (double)sy - 26 * dp) {
                b.lastDodge = now;
                b.dodge = std::max(b.dodge, 24 * dp);
                Log("bfly dodge");
            }
        }
        // 刚飞进来的 0.55 秒：从淡到实、从 0.86 倍涨到原大 —— 别在花上方凭空跳出来
        if (!b.caught && b.flee <= 0.0 && b.t < 0.55) {
            double k = b.t / 0.55;
            k = k * k * (3.0 - 2.0 * k);
            fade = std::min(fade, k);
            shrink *= 0.86 + 0.14 * k;
        }
        // 悬停轨迹：绕花画小圈 + 上下飘（别走直线，也别机械地来回摆）
        double ox = 30 * dp * std::sin(b.t * 0.85 + b.seed) + 11 * dp * std::sin(b.t * 2.3 + b.seed * 2.7);
        double oy = 9 * dp * std::sin(b.t * 1.55 + b.seed) + 4 * dp * std::sin(b.t * 3.4 + b.seed * 1.3);
        b.dodge *= std::max(0.0, 1.0 - dt * 1.6);
        b.px = b.hx + ox + side;
        b.py = b.hy + oy - b.dodge - up;
        if (fade <= 0.03) continue;

        if (!EnsureBflyWin(b)) { HideBfly(b); continue; }
        int n = (int)g_rbArt.size();
        int bi = (n > 0) ? (b.kind % n) : 0;
        if (bi < 0 || bi >= n || g_rbArt[bi].w <= 0) continue;
        double flap = 0.56 + 0.44 * std::fabs(std::sin(b.t * 15.0 + b.seed * 3.0));
        if (b.caught || b.flee > 0.0) flap = std::min(1.0, flap + 0.3);   // 受惊扇得更急
        memset(b.bits, 0, (size_t)b.w * b.h * 4);
        DrawBflySprite((unsigned char*)b.bits, b.w, b.h, g_rbArt[bi], flap * shrink, fade);
        PushBflyWin(b, (int)std::lround(b.px), (int)std::lround(b.py));
        if (!IsWindowVisible(b.hwnd)) {
            ShowWindow(b.hwnd, SW_SHOWNOACTIVATE);
            RaiseStack();
        }
    }

    if (aliveN == 0 && now >= g_rbNextAt) {
        SpawnBfly(g);
        g_rbNextAt = now + 600000ull;      // 占位：等这只走了/被抓了再排下一次
    }
}


// 光标在不在"猫身边那一圈"里。圈按猫的实际大小算：不是整个屏幕，只是身边一小圈，
// 这样鼠标从旁边飞过才像有只虫子掠过，而不是远远地就扑。
// 返回归一化坐标（|n|<=1 在圈内），顺便把猫身体中心带出去，用来判断在左边还是右边
static bool InBflyZone(int cx, int cy, bool widen, double* nx, double* ny, double* catCx, double* catCy) {
    int sx, sy, sw, sh;
    CatVisualBox(&sx, &sy, &sw, &sh);     // 用不透明外框：圣诞套装顶上那截透明不算猫
    if (sw <= 0 || sh <= 0) return false;
    double dp = g_dpi / 96.0;
    // 椭圆圈：横向按猫宽、纵向按猫高分开算 —— 猫是趴着的，横向够得着的地方比纵向多得多，
    // 用一个正圆要么上下太松、要么左右太紧，判定不准。1.9 / 1.75 是实机试出来的手感。
    double Rx = sw * 1.90 + 34 * dp;
    double Ry = sh * 1.75 + 34 * dp;
    if (Rx < 200 * dp) Rx = 200 * dp;
    if (Ry < 150 * dp) Ry = 150 * dp;
    if (widen) { Rx *= 1.12; Ry *= 1.12; }      // 已经在圈里就把边放宽一点，别在边界上反复进出
    double ccx = sx + sw / 2.0;
    double ccy = sy + sh * 0.55;
    double dx = cx - ccx, dy = cy - ccy;
    if (catCx) *catCx = ccx;
    if (catCy) *catCy = ccy;
    if (nx) *nx = dx / Rx;
    if (ny) *ny = dy / Ry;
    double ex = dx / Rx, ey = dy / Ry;
    return (ex * ex + ey * ey) <= 1.0;
}

// 遮挡判定：只看在目标窗口"之上"的窗口是否盖住了角色
static std::vector<HWND> g_zlist;

static BOOL CALLBACK EnumProcZ(HWND h, LPARAM) {
    if (!IsWindowVisible(h)) return TRUE;
    if (IsCloaked(h)) return TRUE;
    if (h == g_sprite || IsOurProcessWindow(h)) return TRUE;
    if (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
    RECT r; GetVisualRect(h, &r);
    if (r.right <= r.left || r.bottom <= r.top) return TRUE;
    g_zlist.push_back(h);
    return TRUE;
}

static bool IsCovered(const RECT& cat, HWND win) {
    // z 序 350ms 内复用一次枚举结果：花园和猫每帧都要查，别一直 EnumWindows
    static ULONGLONG lastEnum = 0;
    static HWND lastTarget = nullptr;
    ULONGLONG now = GetTickCount64();
    bool hasT = false;
    for (auto h : g_zlist) if (h == win) { hasT = true; break; }
    if (g_zlist.empty() || !hasT || win != lastTarget || now - lastEnum > 350) {
        g_zlist.clear();
        EnumWindows(EnumProcZ, 0);
        lastEnum = now;
        lastTarget = win;
    }
    int idx = 0;
    for (size_t i = 0; i < g_zlist.size(); ++i) {
        if (g_zlist[i] == win) { idx = (int)i; break; }
    }
    long area = (long)(cat.right - cat.left) * (cat.bottom - cat.top);
    if (area <= 0) return false;
    for (int i = 0; i < idx; ++i) {
        RECT r; GetVisualRect(g_zlist[i], &r);
        RECT in;
        if (IntersectRect(&in, &r, &cat)) {
            long a = (long)(in.right - in.left) * (in.bottom - in.top);
            if (a * 100 / area >= 30) return true;
        }
    }
    return false;
}

// 找一个"顶沿在松手点下方（或紧贴松手点上方）的窗口"，作为落点
static struct EdgeQuery { int cx; int cy; HWND best; int bestTop; } g_eq;

static BOOL CALLBACK EnumProcEdge(HWND h, LPARAM) {
    if (!IsWindowVisible(h) || IsIconic(h) || IsCloaked(h)) return TRUE;
    if (h == g_sprite || IsOurProcessWindow(h)) return TRUE;
    LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return TRUE;
    RECT r; GetVisualRect(h, &r);
    if (r.right <= r.left || r.bottom <= r.top) return TRUE;
    if (g_eq.cx < r.left + 8 || g_eq.cx > r.right - 8) return TRUE;
    // 顶沿必须在松手点以下，或只在松手点上方一点点（贴边松开）
    if (r.top < g_eq.cy - 6) return TRUE;
    if (!g_eq.best || r.top < g_eq.bestTop) { g_eq.best = h; g_eq.bestTop = r.top; }
    return TRUE;
}

static HWND FindEdgeBelow(int cx, int cy, int* outTop) {
    g_eq.cx = cx; g_eq.cy = cy; g_eq.best = nullptr; g_eq.bestTop = 0;
    EnumWindows(EnumProcEdge, 0);
    *outTop = g_eq.bestTop;
    return g_eq.best;
}

// 松手点正下方压着的那个窗口（不看"顶沿在不在松手点下方"，只要人在窗口里面就算）。
// 用户报的"抓起来放到窗口上，猫却透过窗口掉到桌面"就是这里缺的：
// 松手时猫已经在窗口里侧，顶沿在它上方，EnumProcEdge 一律不收，于是整只猫穿过窗口落去任务栏。
static struct UnderQuery { int cx; int cy; HWND best; int top; } g_uq;

static BOOL CALLBACK EnumProcUnder(HWND h, LPARAM) {
    if (!IsValidTarget(h)) return TRUE;
    RECT r; GetVisualRect(h, &r);
    if (g_uq.cx < r.left + 4 || g_uq.cx > r.right - 4) return TRUE;
    if (g_uq.cy < r.top || g_uq.cy > r.bottom) return TRUE;
    g_uq.best = h; g_uq.top = (int)r.top;
    return FALSE;                      // EnumWindows 是 z 序：第一个命中的就是压在鼠标上的那个
}

static HWND FindWindowUnderPoint(int cx, int cy, int* outTop) {
    g_uq.cx = cx; g_uq.cy = cy; g_uq.best = nullptr; g_uq.top = 0;
    EnumWindows(EnumProcUnder, 0);
    *outTop = g_uq.top;
    return g_uq.best;
}

// 猫落在桌面/任务栏后，找"离它最近、且在它上方"的窗口，准备爬回去
static struct NearestQuery { int cx; int maxTop; HWND best; long bestD; } g_nq;

static BOOL CALLBACK EnumProcNearest(HWND h, LPARAM) {
    if (!IsValidTarget(h)) return TRUE;
    RECT r; GetVisualRect(h, &r);
    if (r.top >= g_nq.maxTop) return TRUE;            // 必须比猫的脚高，才值得爬
    // 按"离哪条竖边最近"来挑，而不是按窗口中心：中心近但边很远的窗口爬上去会踩空
    long dl = std::labs((long)r.left - g_nq.cx);
    long dr = std::labs((long)r.right - g_nq.cx);
    long d = dl < dr ? dl : dr;
    if (!g_nq.best || d < g_nq.bestD) { g_nq.best = h; g_nq.bestD = d; }
    return TRUE;
}

// 在猫正上方探点，取"用户眼睛真正看到"的那个窗口（z 序最前），
// 避免选到被别的大窗口盖住、只剩个看不见的边的后台窗口——那才会出现"猫在窗口里爬"
static HWND FindWindowAtColumn(int cx, int maxTop) {
    static const int kBands[] = { 110, 220, 340, 70 };
    for (int i = 0; i < 4; ++i) {
        int py = maxTop - (int)(kBands[i] * g_dpi / 96.0);
        if (py < 40) continue;
        POINT p{ cx, py };
        HWND h = WindowFromPoint(p);
        if (!h) continue;
        h = GetAncestor(h, GA_ROOT);
        if (!IsValidTarget(h)) continue;
        RECT r; GetVisualRect(h, &r);
        if (cx >= r.left - 2 && cx <= r.right + 2 && r.top < maxTop) return h;
    }
    return nullptr;
}

static HWND FindNearestWindow(int cx, int maxTop) {
    g_nq.cx = cx; g_nq.maxTop = maxTop; g_nq.best = nullptr; g_nq.bestD = 0;
    EnumWindows(EnumProcNearest, 0);
    return g_nq.best;
}

// 贴着某一扇窗口的某一侧往上爬时：猫该站在哪条竖线（中心 x）、实际用的是哪一侧。
// wantLeft = 想贴哪一侧；窗口贴着屏幕边、整只猫放不下时会翻到另一侧（翻的结果回写）。
// 单独拎出来是为了"爬之前/爬的过程中"都拿最新矩形算同一套数：
// 窗口在猫走路那几秒里淡入、放大、被挪动，用出发时的旧数硬爬，
// 就会出现整只猫偏出框线一截、甚至反着爬（爪子朝外）——用户看到的"攀爬动作不对"。
static bool PlanClimbSide(HWND hw, bool wantLeft, double* outSide, bool* outLeft) {
    RECT hr;
    if (!hw || !IsWindow(hw) || !GetVisualRect(hw, &hr)) return false;
    int ww = g_wallW;
    if (!g_actions[A_WALL].scaled.empty()) ww = std::max(ww, g_actions[A_WALL].scaled[0].w);
    if (ww <= 0) ww = (int)(64 * g_dpi / 96.0);
    bool left = wantLeft;
    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    bool roomL = (hr.left - ww - 3 >= wa.left);
    bool roomR = (hr.right + ww + 3 <= wa.right);
    if (left && !roomL && roomR) left = false;
    else if (!left && !roomR && roomL) left = true;
    else if (!roomL && !roomR) left = (hr.left - wa.left) > (wa.right - hr.right);
    double gap = 1.0 * g_dpi / 96.0;
    // 攀绳素材里那根绳子（成品里已经删掉）= 窗口外框线，它在爪尖内侧约 8.5% 宽度处。
    // 按绳中线对齐，框线才是穿过手心；按爪尖对齐会看着像"拿指尖去碰"。
    int gripIn = (int)std::lround(ww * 0.085);
    if (gripIn < 2) gripIn = 2;
    if (gripIn > ww - 2) gripIn = ww - 2;
    int off = left ? (ww - gripIn) : gripIn;        // 图像左边缘到绳中线的距离
    double pawX = left ? (double)hr.left - gap : (double)hr.right + gap;
    double sx = pawX - off + ww / 2.0;
    {
        double lo = wa.left + 3 * g_dpi / 96.0, hi = wa.right - 3 * g_dpi / 96.0;
        if (sx < lo) sx = lo;
        if (sx > hi) sx = hi;
        // 整只猫要留得下：窗口贴满整屏时（最大化）侧面没有余量，
        // 按框线算出来的竖线会跑到屏幕外，猫要么半只飘在屏外，要么就走不到那条线、在原地抽
        double catHalf = ww / 2.0;
        if (sx + catHalf > wa.right - 2) sx = (double)wa.right - 2 - catHalf;
        if (sx - catHalf < wa.left + 2) sx = (double)wa.left + 2 + catHalf;
    }
    *outSide = sx;
    if (outLeft) *outLeft = left;
    return true;
}

static void OpenPanel();      // 设置面板（定义在后面）
static void ClosePanel();

// 前台窗口是不是"独占全屏"（游戏 / 全屏视频）——游戏模式据此整个躲起来
static bool IsFullscreenForeground() {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    if (fg == g_sprite || fg == g_garden) return false;      // 自己不算
    WCHAR cls[64] = { 0 };
    GetClassNameW(fg, cls, 64);
    if (!lstrcmpW(cls, L"Progman") || !lstrcmpW(cls, L"WorkerW") || !lstrcmpW(cls, L"Shell_TrayWnd"))
        return false;                                        // 桌面 / 任务栏不算
    RECT r;
    if (!GetWindowRect(fg, &r)) return false;
    HMONITOR mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    if (!mon) return false;
    MONITORINFO mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return false;
    const RECT m = mi.rcMonitor;
    const int tol = 2;
    return r.left <= m.left + tol && r.top <= m.top + tol &&
           r.right >= m.right - tol && r.bottom >= m.bottom - tol;
}

static void Tick() {
    ULONGLONG now = GetTickCount64();
    TickCleanupOldBuild(now);
    // 帧间隔用高精度时钟算：GetTickCount64 的分辨率只有 ~15.6ms，拿它当 dt 会让走路/动作一格一格地顿
    static double lastQ = 0.0;
    double q = QpcSec();
    double dt = (lastQ > 0.0 && q > lastQ) ? (q - lastQ) : 0.016;
    lastQ = q;
    if (dt > 0.2) dt = 0.2;
    if (dt < 0.001) dt = 0.001;
    g_lastTick = now;
    if (g_xfT < 1.0) { g_xfT += dt / g_xfDur; if (g_xfT > 1.0) g_xfT = 1.0; }

    if (g_paused) { ShowWindow(g_sprite, SW_HIDE); HideGarden(); return; }

    // 游戏模式：前台全屏（游戏 / 全屏视频）时整只躲起来，不挡画面也不抢焦点；退出来自己回来
    if (g_gameMode) {
        static ULONGLONG lastFsChk = 0;
        static bool fsHide = false;
        if (now - lastFsChk > 600) {
            lastFsChk = now;
            bool fs = IsFullscreenForeground();
            if (fs != fsHide) {
                fsHide = fs;
                Log("game mode fullscreen=%d", fs ? 1 : 0);
            }
        }
        if (fsHide) { ShowWindow(g_sprite, SW_HIDE); HideGarden(); return; }
    }

    // 目标窗口轮询（400ms）；正在自己走回家/爬墙时别来抢，否则走一半就被拽回窗口上
    if (now - g_lastTargetCheck > 400 && now >= g_targetHoldUntil && !g_walkHome && !g_climbUp) {
        g_lastTargetCheck = now;
        HWND t = PickTarget();
        if (!t) {
            UpdateEdge();
        } else if (!g_target) {
            // 猫停在任务栏/桌面：除非用户切到别的窗口，否则别自己爬回去。
            // "还是那个窗口"要连进程号、位置一起认：句柄会被回收复用，新开的窗口可能拿到同一个值
            if (g_stayWin && (!StaySameWindow() || now > g_stayUntil)) {
                Log("stay cleared: %p (%s)", (void*)g_stayWin,
                    StaySameWindow() ? "timeout" : "not same window");
                g_stayWin = nullptr; g_stayPid = 0;
            }
            bool sameStay = (t == g_stayWin);
            {   // 停在托盘等窗口时留个心跳：万一又"不回来"，日志能直接看出是哪一步卡住
                static ULONGLONG lastWait = 0;
                if (now - lastWait > 2000) {
                    lastWait = now;
                    Log("tray wait t=%p sameStay=%d sit=%d goHome=%lld walkTray=%d",
                        (void*)t, (int)sameStay, (int)g_state,
                        (long long)(g_goHomeAt ? (long long)(g_goHomeAt - now) : -1), (int)g_walkTray);
                }
            }
            if (!sameStay) {
                Log("tick adopt t=%p (was stay %p)", (void*)t, (void*)g_stayWin);
                g_stayWin = nullptr; g_stayPid = 0;
                g_target = t;
                g_walkTray = false;                 // 有窗台了：别再往托盘那边走
                UpdateEdge();
                if (!g_dragging && !g_dropFalling && g_state != A_DROP) {
                    EnterState(A_CLIMB);
                    g_x = (double)((g_edgeX0 + g_edgeX1) / 2);
                }
            } else {
                UpdateEdge();
            }
        } else if (t != g_target) {
            g_target = t;
            g_walkTray = false;
            UpdateEdge();
            if (!g_dragging && !g_dropFalling && g_state != A_DROP) {
                EnterState(A_CLIMB);
                g_x = (double)((g_edgeX0 + g_edgeX1) / 2);
            }
        } else {
            UpdateEdge();
        }
        int dpi = MonitorDpi(g_target ? g_target : nullptr);
        if (dpi != g_dpi) {
            g_dpi = dpi;
            ApplyScales();
        }
    }

    // 拖拽
    int cx, cy;
    {
        POINT c; GetCursorPos(&c); cx = c.x; cy = c.y;
    }
    bool lbtn = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    // 光标速度：鼠标慢慢挪 = 虫子停在花上，快点划过去 = 蝴蝶在飞（决定追得勤不勤）
    if (g_ptrPrevX < -1e8) { g_ptrPrevX = cx; g_ptrPrevY = cy; g_ptrSpeed = 0; g_ptrVX = 0; g_ptrVY = 0; }
    else {
        double sdt = (dt > 0.001) ? dt : 0.001;
        double vxr = (cx - g_ptrPrevX) / sdt, vyr = (cy - g_ptrPrevY) / sdt;
        double d = std::sqrt((cx - g_ptrPrevX) * (cx - g_ptrPrevX) + (cy - g_ptrPrevY) * (cy - g_ptrPrevY));
        double sp = d / sdt;
        g_ptrSpeed = g_ptrSpeed * 0.7 + sp * 0.3;      // 平滑一下，别一抖就当成"飞得飞快"
        if (g_ptrSpeed > 2400) g_ptrSpeed = 2400;
        // 甩猫用的光标速度：60ms 平滑，甩得起来又不至于被手抖带偏
        double kv = 1.0 - std::exp(-sdt / 0.055);
        g_ptrVX += (vxr - g_ptrVX) * kv;
        g_ptrVY += (vyr - g_ptrVY) * kv;
        double vv = std::sqrt(g_ptrVX * g_ptrVX + g_ptrVY * g_ptrVY);
        if (vv > 1500) { g_ptrVX *= 1500 / vv; g_ptrVY *= 1500 / vv; }
        g_ptrPrevX = cx; g_ptrPrevY = cy;
    }
    static bool prevDown = false;
    if (!g_dragging && lbtn && !prevDown) {        bool on = CursorOnCat(cx, cy);
        Log("click at %d,%d onCat=%d", cx, cy, (int)on);
        if (on) {
            g_dragging = true;
            g_dropFalling = false;      // 半路又把它拎起来：取消正在进行的下落
            g_thrown = false;           // 飞着的时候又抓住：别再飞了
            g_rotSettle = false;
            g_rotAng = 0.0; g_rotOmega = 0.0;
            g_skidVX = 0.0;
            g_pvX = g_ptrVX; g_pvY = g_ptrVY;   // 接着刚才的光标速度算加速度，别在抓起那一帧炸出个尖峰
            g_accX = 0.0; g_accY = 0.0;
            g_swirlW = 0.0; g_prevDir = -1e8;
            g_walkTray = false; g_noWinTries = 0;      // 又被拎起来了：回家/回托盘那套作废
            EnterState(A_SWING);
            RaiseStack();
            Log("drag start at %d,%d", cx, cy);
        }
    }
    prevDown = lbtn;

    // 右键小猫 → 打开设置面板（分层窗口收不到 WM_RBUTTON，所以和左键一样轮询）
    bool rbtn = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
    static bool prevRight = false;
    if (!g_dragging && rbtn && !prevRight) {
        bool on = CursorOnCat(cx, cy);
        Log("rbutton at %d,%d onCat=%d", cx, cy, (int)on);
        if (on && !g_pPanelOpen) OpenPanel();
        else if (on && g_pPanelOpen) ClosePanel();
    }
    prevRight = rbtn;

    if (g_dragging) {
        g_state = A_SWING;
        // 挂点就是光标：整只猫像钟摆一样吊在这个点上荡。
        // 摆角 θ 不是"按光标速度硬转圈"，而是被光标加速度推着摆（手一甩，猫被拖在后面；手停住，它自己荡回来）
        double r = 0.52 * CurrentBitmap().h;
        if (r < 24.0) r = 24.0;
        g_rotR = r;                                          // 姿势那块也要用同一个 r，别各算各的
        double sdt = (dt > 0.001) ? dt : 0.001;
        double axr = (g_ptrVX - g_pvX) / sdt, ayr = (g_ptrVY - g_pvY) / sdt;
        g_pvX = g_ptrVX; g_pvY = g_ptrVY;
        if (axr > 1500.0) axr = 1500.0; else if (axr < -1500.0) axr = -1500.0;
        if (ayr > 1500.0) ayr = 1500.0; else if (ayr < -1500.0) ayr = -1500.0;
        double ka = 1.0 - std::exp(-sdt / 0.040);          // 加速度也滤一下，别被手抖带得乱颤
        g_accX += (axr - g_accX) * ka;
        g_accY += (ayr - g_accY) * ka;
        // 手在绕圈时，光标速度的方向本身在转：把这个转向角速度当成扭矩直接带着猫转。
        // 纯重力摆追不上 3Hz 的转圈（响应幅度会被压到几乎为零），所以必须有这一项，
        // 不然"抓着猫转圈"只见猫小幅度晃、不跟着转。
        double spd = std::sqrt(g_ptrVX * g_ptrVX + g_ptrVY * g_ptrVY);
        double dir = std::atan2(g_ptrVY, g_ptrVX);
        double ddir = 0.0;
        if (g_prevDir > -1e8 && spd > 240.0) {
            double d = dir - g_prevDir;
            while (d > 3.1415926) d -= 6.2831853;
            while (d < -3.1415926) d += 6.2831853;
            ddir = d / sdt;
        }
        g_prevDir = (spd > 240.0) ? dir : -1e8;
        double kw = 1.0 - std::exp(-sdt / 0.045);
        g_swirlW += (ddir - g_swirlW) * kw;
        if (g_swirlW > 22.0) g_swirlW = 22.0; else if (g_swirlW < -22.0) g_swirlW = -22.0;
        // 重力摆：θ'' = -(g/L)sinθ + (a·切向)/L，阻尼让它慢慢停下。
        // g 按"猫 80px 高 ≈ 30cm"折算成 2400px/s²，摆一个来回约 1.1s，跟真的拎着后颈荡一个手感
        double th = g_rotAng;
        double acc = -(2400.0 / r) * std::sin(th)
                   + (g_accX * std::cos(th) + g_accY * std::sin(th)) / r;
        g_rotOmega += acc * sdt;
        g_rotOmega *= std::exp(-sdt * 1.55);
        if (g_rotOmega > 14.0) g_rotOmega = 14.0; else if (g_rotOmega < -14.0) g_rotOmega = -14.0;
        g_rotAng += (g_rotOmega + g_swirlW) * sdt;   // 摆的角速度 + 手绕圈的转向
        if (g_rotAng > 6.0) g_rotAng -= 6.2831853;        // 绕过多圈就回卷，避免 θ 无限累加丢精度
        else if (g_rotAng < -6.0) g_rotAng += 6.2831853;
        g_rotMode = true;
        g_rotCx = cx - std::sin(g_rotAng) * r;
        g_rotCy = cy + std::cos(g_rotAng) * r;
        g_x = (double)cx;
        g_edgeY = (int)std::lround(cy + r);
        if (!lbtn) {
            g_dragging = false;
            // 松手速度 = 光标速度 + 甩出去的切向速度
            double vx = g_ptrVX - r * std::cos(g_rotAng) * g_rotOmega;
            double vy = g_ptrVY - r * std::sin(g_rotAng) * g_rotOmega;
            double sp2 = std::sqrt(vx * vx + vy * vy);
            if (sp2 > 1800) { vx *= 1800 / sp2; vy *= 1800 / sp2; sp2 = 1800; }
            Log("drag end at %d,%d ang=%.2f omega=%.2f v=%.0f,%.0f", cx, cy, g_rotAng, g_rotOmega, vx, vy);
            if (sp2 < 240) {
                // 没甩：慢慢放下，落到下面最近的窗口顶沿/任务栏（原来的补间）
                g_rotMode = false; g_rotAng = 0; g_rotOmega = 0;
                int hx, hy, hw, hh;
                g_forceYActive = false;
                ComputePosition(&hx, &hy, &hw, &hh);
                g_dropCx0 = hx + hw / 2.0;
                g_dropFootY0 = hy + hh;
                // 落点：先看松手点是不是压在某个窗口上（压着就落在那个窗口的顶沿，别穿过去），
                // 松手点在空中才去找"下方最近的窗口顶沿"；都没有就落到任务栏上沿
                int landTop = 0;
                HWND land = FindWindowUnderPoint(cx, cy, &landTop);
                if (!land) land = FindEdgeBelow(cx, cy, &landTop);
                if (land) {
                    g_target = land;
                    g_stayWin = nullptr; g_stayPid = 0;
                    g_edgeY = landTop;
                    UpdateEdge();
                    // 松手时猫已经落到窗口里面很深了：别让它从窗口里侧往上飘一大截，
                    // 直接从沿上一点点落下（看着才像"落在窗沿上"）
                    if (g_dropFootY0 > (double)landTop + 120.0 * g_dpi / 96.0)
                        g_dropFootY0 = (double)landTop - 12.0 * g_dpi / 96.0;
                    Log("drop land win=%p top=%d footY0=%.0f", (void*)land, landTop, g_dropFootY0);
                } else {
                    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
                    g_target = nullptr;
                    // 回家优先回"有草坪的那个窗口"，别去追一个空前台窗口
                    SetStayWin((g_gardenWin && IsWindow(g_gardenWin) && !IsIconic(g_gardenWin))
                              ? g_gardenWin : PickTarget());   // 记住当前前台窗口，用户不换窗口就别自己爬回去
                    g_edgeY = DeskFloorY(wa.bottom);
                    g_edgeX0 = wa.left + 40;
                    g_edgeX1 = wa.right - 40;
                }
                if (g_x < g_edgeX0) g_x = (double)g_edgeX0;
                if (g_x > g_edgeX1) g_x = (double)g_edgeX1;
                g_dropCx1 = g_x;
                g_dropFootY1 = g_edgeY;
                g_dropT = 0.0;
                double dist = std::fabs(g_dropFootY1 - g_dropFootY0);
                g_dropDur = std::sqrt(2.0 * dist / 9000.0);          // 近似重力：距离越远落得越久
                if (g_dropDur > 0.62) g_dropDur = 0.62;
                if (g_dropDur < 0.18) g_dropDur = 0.18;
                EnterState(A_FALL);                                  // 专用的下落姿势
                g_dropFalling = true;
                g_targetHoldUntil = now + 2500;
                g_goHomeAt = 0; g_walkHome = false; g_climbUp = false;
                g_walkTray = false; g_noWinTries = 0;
            } else {
                // 甩出去：交给自由飞行，撞到屏幕边/任务栏会弹，最后落地晕头转向
                g_thrVX = vx * 1.06; g_thrVY = vy * 1.06;
                g_thrown = true;
                g_bounces = 0;
                // 记住"自己那个窗口"：只有它的顶沿能接住飞回来的猫，别的窗口一律穿过去
                g_thrHome = (IsValidTarget(g_target) ? g_target :
                             (g_gardenWin && IsValidTarget(g_gardenWin) ? g_gardenWin : nullptr));
                g_thrPrevFootY = (double)g_edgeY;
                g_rotMode = true;
                g_dropFalling = false;
                g_forceYActive = false;
                g_rotSettle = false;
                g_target = nullptr;
                g_targetHoldUntil = now + 2500;
                g_goHomeAt = 0; g_walkHome = false; g_climbUp = false;
                EnterState(A_FLUNG);                                  // 甩出去有自己的动作，不跟落地共用
                g_swingMirror = (g_rotOmega < 0.0);
                Log("throw v=%.0f,%.0f ang=%.2f omega=%.2f", g_thrVX, g_thrVY, g_rotAng, g_rotOmega);
            }
        }
    }

    // 帧推进
    Action& act = g_actions[g_state];
    g_frameAcc += dt * 1000.0;
    double fr = act.def.frameMs;
    while (g_frameAcc >= fr) {
        g_frameAcc -= fr;
        if (g_frame < act.def.frames - 1) ++g_frame;
        else if (act.def.loop) g_frame = 0;
        else if (g_thrown || g_rotMode) { /* 甩着/飞着：停在最后一帧，别自己切回站着 */ }
        else { EnterState(A_IDLE); break; }
    }
    // 被拎着甩：姿势连续化。用"身体沿本地横轴的速度"决定甩得多开 —— 四肢永远拖在运动的反方向，
    // 换向那一下这个分量自然过零，姿势就平滑落回悬垂，不会在换向瞬间跳档。
    // 档数不再按阈值硬切：8 档之间按 g_swMix 混合（Present 里叠），一圈甩下来是连续的。
    if (g_dragging) {
        double ct = std::cos(g_rotAng), st = std::sin(g_rotAng);
        double lv = (g_ptrVX * ct + g_ptrVY * st) - g_rotR * (g_rotOmega + g_swirlW);   // 本地 x 速度
        double t = std::fabs(lv) / 800.0;                                  // 800px/s 就到最开：手一甩幅度就看得出来
        if (t > 1.0) t = 1.0;
        t = t * t * (3.0 - 2.0 * t);                                       // smoothstep：起步和到顶都是缓的
        g_swingT = t;
        g_swingMirror = (lv < 0.0);
        int n = act.def.frames;
        if (n < 2) n = 2;
        double f = t * (n - 1);
        int a0 = (int)f;
        if (a0 > n - 2) a0 = n - 2;
        g_swFrameA = a0; g_swFrameB = a0 + 1;
        g_swMix = f - a0;
        g_frame = (g_swMix > 0.5) ? g_swFrameB : g_swFrameA;
        if (g_debug) {
            static ULONGLONG lastPoseLog = 0;
            if (now - lastPoseLog > 120) {
                lastPoseLog = now;
                Log("pose t=%.2f lv=%.0f ang=%.2f om=%.2f a=%d mix=%.2f",
                    t, lv, g_rotAng, g_rotOmega, g_swFrameA, g_swMix);
            }
        }
    } else {
        g_swMix = 0.0;
    }
    // —— 鼠标悬停在猫身上：先定住不动，摸着摸着就给反应 ——
    bool petAllowed = (now >= g_petHoldUntil);       // 刚扑完的那两秒：光标正好落在猫身上也不算摸
    bool ptrOnCat = false;
    if (!g_dragging && !g_dropFalling && !g_climbUp && petAllowed) {
        // 摸上之后用外接框（带外扩）判，动作换帧时会变形，用逐像素轮廓会自己松手
        if (g_hovering) ptrOnCat = CursorInCatBox(cx, cy, (int)(22 * g_dpi / 96.0));   // 摸住之后框放宽：换动作时体型会变
        else ptrOnCat = (g_bflyKind == 0) && CursorOnCat(cx, cy);   // 正在抓蝴蝶那半秒不算摸到（爪子正好挥过光标时别突然变抚摸）
    }
    if (ptrOnCat) {
        if (!g_hovering) {
            g_hovering = true;
            g_hoverStart = now;
            // 一摸就停：走路的站住、干活停下、睡觉的醒过来
            if (g_state != A_PET1 && g_state != A_PET2) EnterState(A_IDLE);
            g_petKind = 0;
            g_nextIdleAction = now + 8000;
            if (g_job) { g_job = 0; g_jobPlant = -1; }
            Log("hover on state=%d", g_state);
        } else {
            // 手一直放在猫身上：不让它自作主张换动作，也不许去干活
            g_nextIdleAction = now + 8000;
            static int altPet = 0;
            if (g_petKind == 0 && now - g_hoverStart > 280) {
                g_petKind = ((altPet++ % 3) == 2) ? 2 : 1;   // 2/3 坐着蹭头，1/3 站着舒服得眯眼
                EnterState(g_petKind == 1 ? A_PET1 : A_PET2);
                g_petUntil = now + 1000 + rand() % 1500;
                Log("pet start kind=%d", g_petKind);
            } else if (g_petKind && now >= g_petUntil) {
                // 一直摸着就换下一套，别一个动作播到底
                int k = (g_petKind == 1) ? 2 : 1;
                g_petKind = k;
                EnterState(k == 1 ? A_PET1 : A_PET2);
                g_petUntil = now + 1000 + rand() % 1500;
                Log("pet switch kind=%d", k);
            }
        }
    } else if (g_hovering && !g_dragging && !g_dropFalling && !g_climbUp) {
        g_hovering = false;
        g_petKind = 0;
        EnterState(A_IDLE);
        g_nextIdleAction = now + 2000 + rand() % 2500;
        Log("hover off");
    } else if (g_hovering && !g_dragging) {
        g_hovering = false;      // 猫正在下落/爬墙，只清标记，别打断动作
        g_petKind = 0;
    }

    // —— 鼠标当蝴蝶：猫身边那一圈 ——
    // 压在猫身上算抚摸（上面那套已经接管了），只有"身子旁边一圈"里的光标才被当成飞虫。
    // 只要虫在圈里，猫的注意力就一直挂在它身上：不闲逛、不浇花、扑空就压低身子接着盯。
    {
        double nx = 0.0, ny = 0.0, catCx = 0.0, catCy = 0.0;
        bool inZone = false;

        // 这一帧"猫眼里的虫子"到底是谁：光标在猫身边 → 听用户的（那是用户在逗它）；
        // 光标不在 → 如果附近有真蝴蝶停在花上，就去追真蝴蝶。
        int tx = cx, ty = cy;
        g_rbTarget = -1;
        if (!g_dragging && !g_dropFalling && !g_climbUp && !g_pPanelOpen && !g_paused &&
            !ptrOnCat && !g_hovering) {
            bool cursorMine = InBflyZone(cx, cy, g_bflyNear, nullptr, nullptr, nullptr, nullptr);
            if (!cursorMine) {
                int sx0, sy0, sw0, sh0;
                ComputePosition(&sx0, &sy0, &sw0, &sh0);
                double ccx = sx0 + sw0 / 2.0;
                int best = -1; double bestD = 0.0;
                for (int i = 0; i < 2; ++i) {
                    RealBfly& rb = g_rbs[i];
                    if (!rb.alive || rb.flee > 0.0 || rb.caught) continue;
                    double d = std::fabs(rb.px - ccx);
                    if (d > 920 * (g_dpi / 96.0)) continue;     // 太远了：先干自己的事
                    // 纵向也得够得着：猫被扔到桌面底下时，窗口花园上的蝴蝶在它头顶一千多像素，
                    // 光按横坐标认目标的话它会一直"走"到虫子正下方、站着干瞪眼（够不到、也不走）
                    if (std::fabs(rb.py - (double)g_edgeY) > 300 * (g_dpi / 96.0)) continue;
                    if (best < 0 || d < bestD) { best = i; bestD = d; }
                }
                if (best >= 0) {
                    g_rbTarget = best;
                    tx = (int)std::lround(g_rbs[best].px);
                    ty = (int)std::lround(g_rbs[best].py);
                }
            }
        }
        // 看见蝴蝶：把还没开工的那趟活放下（正在浇的这趟浇完再说），先玩蝴蝶
        if (g_rbTarget >= 0 && (g_job == 1 || g_job == 3)) {
            g_job = 0; g_jobPlant = -1; g_jobWin = nullptr;
            SetPourFront(false);
            g_nextJobTime = now + 8000;
            Log("bfly: drop job, go chase");
        }
        // 正在走回窗口（或已经开始爬）时，蝴蝶/光标不许把注意力抢走：
        // 否则盯梢分支每帧把走路改成 A_STALK、又把 dir 掰向虫子，回窗那段就永远走不完——
        // "窗口开着把猫丢下去，它就杵在落地点不动"就是这么来的
        bool onErrand = g_walkHome || g_climbUp || g_ledgeUp;
        bool canGrab = !g_dragging && !g_dropFalling && !g_climbUp && !g_job && !g_pPanelOpen && !g_paused && !onErrand;
        if (canGrab && !ptrOnCat && !g_hovering)
            inZone = InBflyZone(tx, ty, g_bflyNear, &nx, &ny, &catCx, &catCy);
        // 真蝴蝶离得还远：猫先小跑过去，别在半路站着干盯（这就能抓到的距离再换盯梢）。
        // 走/盯用一个带滞回的开关切，否则蝴蝶上下飘一点就跨在圈边上反复横跳。
        bool realWalk = false;
        if (g_rbTarget < 0) g_rbPursue = false;
        else if (canGrab) {
            // 猫宽固定按 idle 帧算：换成走路姿势帧会变宽，距离阈值跟着抖就会在圈边上横跳
            double closeD = ((g_actions[A_IDLE].scaled.empty() ? 84.0 : (double)g_actions[A_IDLE].scaled[0].w)
                             * 1.30);
            double dCat = std::fabs((double)tx - catCx);
            if (!g_rbPursue) { if (dCat > closeD) g_rbPursue = true; }
            else if (dCat < closeD * 0.68) g_rbPursue = false;
            realWalk = g_rbPursue;
            if (realWalk) inZone = false;      // 走过去这一路先不盯，也别在圈里停下
        }
        // 光标当虫子：杵在原地不动的那只不算"在飞"。
        // 以前光标停在猫头顶（还在圈里）就一直被当成飞虫，猫压低身子盯、扑空、再盯，能盯到天荒地老，
        // 用户看到的就是"鼠标放猫正上方，猫就卡着不动"。同一个位置停够 2.6s 就失去兴趣，回去过自己的日子；
        // 光标再挪开/明显动起来（>120px/s）才重新当虫子。
        if (g_rbTarget < 0 && canGrab) {
            static double lastBx = -1e9, lastBy = -1e9;
            if (std::fabs((double)cx - lastBx) > 6.0 || std::fabs((double)cy - lastBy) > 6.0) {
                lastBx = cx; lastBy = cy;
                g_bflyStillSince = now;
                g_bflyBored = false;
            } else if (!g_bflyStillSince) {
                g_bflyStillSince = now;
            }
            if (g_ptrSpeed > 25.0) g_bflyStillSince = now;   // 还在慢慢挪（手悬着微动）：不算"停着不动"
            if (g_ptrSpeed > 120.0) g_bflyBored = false;
            if (!g_bflyBored && now - g_bflyStillSince > 2600) {
                g_bflyBored = true;
                Log("bfly bored (cursor parked at %d,%d)", cx, cy);
            }
            if (g_bflyBored) inZone = false;         // 装作没看见这个不动的"虫子"
        } else if (g_rbTarget >= 0) {
            g_bflyStillSince = 0; g_bflyBored = false;
        }
        g_bflyNear = inZone;
        bool attn = canGrab && inZone;      // 圈里有飞虫：注意力全在这儿
        bool attnPrev = g_bflyAttn;
        g_bflyAttn = attn;
        if (attn && !attnPrev) {
            // 刚发现虫子：先压低身子盯住 0.7~1.4s（屁股轻轻摆两下）再动手，别一进圈就扑
            g_bflyNextAt = now + 700 + rand() % 700;
            g_bflyRestUntil = 0;
            g_bflyTries = 0;
            Log("bfly attn on");
        } else if (!attn && attnPrev) {
            Log("bfly attn off");
        }
        bool idleish = (g_state == A_IDLE || g_state == A_CRAWL || g_state == A_REST ||
                        g_state == A_SLEEP || g_state == A_STALK);

        if (g_bflyKind) {
            if (g_state != BflyAction(g_bflyKind)) {
                // 这套动作播完（非循环动作结束会自动回 IDLE），结算下一次什么时候再扑
                ++g_bflyTries;
                if (g_bflyTries >= 3 + (rand() % 3)) {          // 连扑 3~5 次都没抓到
                    g_bflyTries = 0;
                    g_bflyRestUntil = now + 2200 + rand() % 1400;   // 歇一小口气，接着盯
                    g_bflyNextAt = g_bflyRestUntil;
                    Log("bfly rest %dms", (int)(g_bflyRestUntil - now));
                } else {
                    // 光标在飞快地划 = 蝴蝶在飞，马上再扑；慢慢挪 = 虫停在叶子上，等它动
                    int fast = (g_rbTarget >= 0) ? 1 : (g_ptrSpeed > 26);   // 真蝴蝶一直在动
                    g_bflyNextAt = now + (fast ? (420 + rand() % 320) : (900 + rand() % 750));
                }
                g_x = g_grabBaseX + g_grabDx;      // 落到哪就留在哪：下一扑自然离虫子更近
                g_grabDx = 0.0; g_grabDy = 0.0;
                if (g_petHoldUntil < now + 1200) g_petHoldUntil = now + 1200;
                g_bflyKind = 0;
                g_nextIdleAction = now + 3000;
                if (attn) EnterState(A_STALK); else EnterState(A_IDLE);   // 虫还在就立刻换成"压低盯着"
                Log("bfly done tries=%d next in %dms", g_bflyTries, (int)(g_bflyNextAt - now));
            }
        } else if (idleish && attn && now >= g_bflyNextAt && now >= g_bflyRestUntil) {
            // 选一套：很高 → 立起来够；在上方 → 多半跳起来抓；平着 → 挥爪/扑抱
            int kind;
            if (ny < -0.55) kind = 3;
            else if (ny < -0.12) kind = (rand() % 100 < 58) ? 4 : 2;
            else kind = (rand() % 100 < 52) ? 1 : 2;
            if (kind == g_bflyLastKind) {        // 同一套不连着出
                kind = (rand() % 3 == 0) ? (kind == 4 ? 1 : 4) : (kind == 1 ? 2 : 1);
            }
            if (kind == 1 && std::fabs(nx) > 0.45) kind = 2;   // 虫子还远，挥手够不到——得扑过去
            if (std::fabs(nx) > 0.60 && kind != 4) kind = 4;   // 更远：直接蹬地跳过去（一跳能到圈边）
            g_bflyLeft = (tx < catCx);       // 虫子（光标或真蝴蝶）在左边：用镜像帧朝左边抓
            g_bflyKind = kind;
            g_bflyLastKind = kind;
            g_bflyCx = tx; g_bflyCy = ty;

            // 朝虫子那边蹬多远：一次扑能挪 = 猫宽的 0.85（跳）/0.6（前扑）/0.3（挥爪）/0.18（立起），
            // 但落点不压在光标上——留出"差一点点"的距离，下一扑还能接着追。
            {
                int qx, qy, qw, qh;
                ComputePosition(&qx, &qy, &qw, &qh);
                double side = (tx >= catCx) ? 1.0 : -1.0;
                // 落点：真的扑到虫子跟前 —— 跳起来抓几乎就站在光标上，挥爪/立起差一爪
                // 落点：让"爪尖"正好压在虫子中心 —— 爪伸多远是**实测**的（量这一套动作最开的那帧），
                // 不再是拍脑袋的 0.36 个猫宽，否则爪子伸得远的那几套就会停在虫子前面抓空
                int apF = PawApexFrame(BflyAction(kind));
                const Bitmap* apB = FrameBitmap(BflyAction(kind), apF);
                int apX = (int)(qw / 2), apY = (int)(qh * 0.42);
                if (apB) PawTipIn(*apB, side, &apX, &apY);
                double reach = ((double)apX - (apB ? apB->w : qw) / 2.0) * side;   // 爪尖朝虫子方向伸出多少
                if (reach < qw * 0.14) reach = qw * 0.30;                          // 量不出来就退回保守值
                if (reach > qw * 0.62) reach = qw * 0.62;
                double stop = reach + 2.0 * g_dpi / 96.0;
                // 这一套最多能挪多远：跳/前扑要能一口气够到圈边上（圈是椭圆的，横向 1.9 个猫宽）
                double capFactor = (kind == 4) ? 2.10 : (kind == 2 ? 1.10 : (kind == 1 ? 0.50 : 0.60));
                double cap = qw * capFactor;
                double wantX = (tx - side * stop);                 // g_x 就是猫的中心：让爪尖停在虫子中心上
                double d = wantX - g_x;
                if (d > cap) d = cap;
                if (d < -cap) d = -cap;
                if (side * d < 0.0) d = 0.0;                       // 已经在虫子跟前了：不往回退，原地扑
                if (std::fabs(d) < 3.0) d = 0.0;                   // 同上，太小的位移干脆不动
                double to = g_x + d;
                if (g_edgeX1 > g_edgeX0 + 10) {                    // 别为了追虫跳出窗台
                    if (to < g_edgeX0 + 4) to = g_edgeX0 + 4;
                    if (to > g_edgeX1 - 4) to = g_edgeX1 - 4;
                }
                // 这一下跳多高：按"爪子刚好够到虫子的高度"算 —— 虫子在脸前就不用跳太高，
                // 虫子在头顶就得真跳上去；再叠一个随距离走的自然弧度，别横着滑过去。
                {
                    Action& aa = g_actions[BflyAction(kind)];
                    double ah = (aa.scaled.empty() || aa.scaled[0].h <= 0) ? (double)qh : (double)aa.scaled[0].h;
                    double pawRise = 0.85 * ah;                          // 举爪时爪尖离脚底多高
                    double needUp = ((double)g_edgeY - (double)ty) - pawRise;
                    if (needUp < 0) needUp = 0;
                    double arc = 0.22 * std::fabs(d) + 8.0 * g_dpi / 96.0;   // 扑远了自然要离地
                    double peak = (needUp > arc) ? needUp : arc;
                    if (peak > 0.55 * ah) peak = (needUp > 0.55 * ah) ? needUp : 0.55 * ah;
                    if (peak > 1.40 * ah) peak = 1.40 * ah;
                    g_grabLiftPeak = peak;
                }
                g_grabBaseX = g_x;
                g_grabToX = to;
                g_grabDx = 0.0;
                g_grabDy = 0.0;
                g_catchUntil = 0; g_catchX = 0; g_catchY = 0;
                g_petHoldUntil = now + 2000;                       // 扑的这一下 + 落地后两秒，别被"抚摸"抢走
                Log("bfly hop from=%.0f to=%.0f dx=%.0f cx=%d w=%d side=%.0f cap=%.0f lift=%.0f edge=%d..%d",
                    g_grabBaseX, g_grabToX, g_grabToX - g_grabBaseX, tx, (int)qw, side, cap, g_grabLiftPeak, g_edgeX0, g_edgeX1);
            }

            EnterState(BflyAction(kind));
            g_hovering = false;
            Log("bfly start kind=%d left=%d nx=%.2f ny=%.2f speed=%.0f", kind, (int)g_bflyLeft, nx, ny, g_ptrSpeed);
        } else if (idleish && attn && !onErrand) {
            // 还没轮到扑：压低身子、屁股轻扭，死死盯住那只虫子（不许站着发呆，也不许跑去干活）
            if (g_state != A_STALK) EnterState(A_STALK);
            if (nx > 0.10) g_bflyLeft = false;        // 老老实实面朝飞虫那边（滞回，别在中间抖）
            else if (nx < -0.10) g_bflyLeft = true;
            g_nextIdleAction = now + 3000;
        } else if (idleish && g_rbTarget >= 0 && !onErrand) {
            // 真蝴蝶落在圈外（还够不着）：自己走过去——走近了下一帧就转成"压低盯着"再扑
            if (std::fabs((double)tx - g_x) > 3.0) {
                g_dir = (tx >= g_x) ? 1 : -1;
                if (g_state != A_CRAWL) {
                    EnterState(A_CRAWL);
                    Log("bfly walk toward %.0f from %.0f", (double)tx, g_x);
                }
            }
            g_nextIdleAction = now + 3000;
        } else if (g_state == A_STALK) {
            EnterState(A_IDLE);                       // 飞虫飞走了：站起来，恢复平常
            g_nextIdleAction = now + 1200 + rand() % 900;
            Log("bfly attn lost");
        }
    }

    // —— 这一扑的位移曲线：水平平滑滑向落点，垂直再配一条起落都缓的弧线 ——
    if (g_bflyKind && g_state == BflyAction(g_bflyKind)) {
        Action& ga = g_actions[g_state];
        double total = (double)ga.def.frames * ga.def.frameMs;
        double u = (total > 0) ? (g_frame * (double)ga.def.frameMs + g_frameAcc) / total : 1.0;
        double t = (u - 0.15) / 0.62;
        if (t < 0) t = 0; if (t > 1) t = 1;
        double e = t * t * (3.0 - 2.0 * t);                 // 起步收尾都缓，不是硬滑过去
        g_grabDx = (g_grabToX - g_grabBaseX) * e;
        double hh = (ga.scaled.empty() || ga.scaled[0].h <= 0) ? 200.0 : (double)ga.scaled[0].h;
        if (g_state == A_JUMP) {
            g_grabDy = JumpLift();                          // 跳起来抓：0.62 身高的大抛物线
        } else if (g_state == A_POUNCE) {
            double a2 = (u - 0.18) / 0.55;                  // 前扑：蹬一下，前爪往前够那一下离地
            double pk = std::max(0.30 * hh, std::min(g_grabLiftPeak, 0.62 * hh));
            g_grabDy = (a2 > 0 && a2 < 1) ? pk * std::sin(3.1415926535 * a2) : 0.0;
        } else if (g_state == A_SWAT) {
            double a2 = (u - 0.18) / 0.50;                  // 挥爪：只轻轻一弹
            g_grabDy = (a2 > 0 && a2 < 1) ? 0.12 * hh * std::sin(3.1415926535 * a2) : 0.0;
        } else {
            double a2 = (u - 0.16) / 0.62;                  // 立起来够：立到最高的那一下整只猫往上够
            g_grabDy = (a2 > 0 && a2 < 1) ? g_grabLiftPeak * std::sin(3.1415926535 * a2) : 0.0;
        }

        // 抓到的判定：用"这一帧实际画出来的爪尖"去比对虫子中心 —— 爪搭上去了才算抓到，
        // 不再用一个固定比例的假爪点（那个点和画面上的爪差十几像素，看着就是扑空还闪星）
        if (g_catchUntil == 0 && (g_state == A_JUMP || (g_rbTarget >= 0 && g_state == A_POUNCE))) {
            double u0 = 0.50, u1 = 0.96;
            if (u >= u0 && u <= u1) {
                double side = g_bflyLeft ? -1.0 : 1.0;
                int pawX = 0, pawY = 0;
                if (CurPawTip(side, &pawX, &pawY)) {
                    double dxp = pawX - g_bflyCx, dyp = pawY - g_bflyCy;
                    double rr = 34.0 * g_dpi / 96.0;                 // 光标当蝴蝶：宽松一点，别太苛刻
                    if (g_rbTarget >= 0) {                          // 真蝴蝶：按它自己的大小算，真搭上才算
                        int n = (int)g_rbArt.size();
                        if (n > 0) {
                            int bi = g_rbs[g_rbTarget].kind % n;
                            double half = g_rbArt[bi].w / 2.0;
                            rr = std::max(10.0, half + 6.0);
                        }
                    }
                    if (dxp * dxp + dyp * dyp <= rr * rr) {
                        g_catchUntil = now + 470;
                        g_catchX = pawX + (int)((g_bflyLeft ? 1.0 : -1.0) * 16 * g_dpi / 96.0);   // 星光落在爪子另一侧
                        g_catchY = pawY - (int)(14 * g_dpi / 96.0);
                        Log("bfly catch dx=%.0f dy=%.0f", dxp, dyp);
                        if (g_rbTarget >= 0) {
                            RealBfly& rb = g_rbs[g_rbTarget];
                            rb.grab = 1.0;                       // 缩进爪子里 → 消失
                            rb.caught = true;
                            ++g_rbCaught;
                            Log("bfly real catch kind=%d total=%d", rb.kind, g_rbCaught);
                            g_rbTarget = -1;
                            g_rbNextAt = now + (14 + rand() % 18) * 1000ull;   // 抓完了：过一阵再来下一只
                        }
                    }
                }
            }
        }
    }

    // 行为
    if (!g_dragging) {
        if (g_state == A_SLEEP && now >= g_sleepUntil) {
            EnterState(A_IDLE);
            g_nextIdleAction = now + 3000 + rand() % 3000;
            Log("sleep end");
        }
        if (g_state == A_REST && now >= g_restUntil) {
            EnterState(A_IDLE);
            g_nextIdleAction = now + 3000 + rand() % 4000;
            Log("rest end");
        }
        if (g_state == A_CRAWL && !g_hovering && !g_climbUp) {
            double mul = (g_walkTray || g_walkHome || (g_rbTarget >= 0 && !g_bflyNear)) ? 1.9 : 1.0;   // 追蝴蝶/回窗/回托盘都是小跑，不是散步
            g_x += g_dir * g_walkSpeed * mul * (g_dpi / 96.0) * dt;
            if (g_walkHome) {
                // 走回家时不做"到边掉头"：窗口贴满整屏时侧边不在散步范围内，
                // 一掉头就在原地来回抽，永远走不到那条竖线（用户看到的"丢下去就一直卡着"）
                if (g_x > g_edgeX1 + 30) g_x = (double)g_edgeX1 + 30;
                if (g_x < g_edgeX0 - 30) g_x = (double)g_edgeX0 - 30;
            } else {
                if (g_x >= g_edgeX1) { g_x = (double)g_edgeX1; g_dir = -1; }
                if (g_x <= g_edgeX0) { g_x = (double)g_edgeX0; g_dir = 1; }
            }
        } else if (g_state == A_IDLE && now > g_nextIdleAction && !g_walkTray) {
            ChooseIdleAction();
        }
    }

    // —— 回窗：落到桌面/任务栏几秒后，自己走向最近窗口的侧边，再贴着边爬上去 ——
    if (!g_dragging && !g_dropFalling && !g_climbUp && !g_target) {
        if (g_goHomeAt && now >= g_goHomeAt) {
            g_homeWin = FindWindowAtColumn((int)g_x, g_edgeY - (int)(6 * g_dpi / 96.0));
            if (!g_homeWin) g_homeWin = FindNearestWindow((int)g_x, g_edgeY - (int)(6 * g_dpi / 96.0));
            if (g_homeWin) {
                RECT hr; GetVisualRect(g_homeWin, &hr);
                bool wantLeft = (g_x < (hr.left + hr.right) / 2.0);
                // 贴住窗口的"外框"：整只猫待在窗口外面，前爪压在窗口侧边那条竖线上
                g_climbWantLeft = wantLeft;
                if (!PlanClimbSide(g_homeWin, wantLeft, &g_sideX, &g_climbWantLeft)) {
                    Log("go home: plan failed win=%p", (void*)g_homeWin);
                    g_goHomeAt = now + 2000;
                } else {
                    g_climbReplanAt = now + 200;
                    g_walkHome = true; g_goHomeAt = 0;
                    g_walkLastX = g_x; g_walkStillSince = 0; g_walkStuck = false;
                    Log("go home win=%p left=%d side=%.0f cat=%.0f frame=%dx%d",
                        (void*)g_homeWin, (int)g_climbWantLeft, g_sideX, g_x, g_wallW, g_wallW);
                }
            } else {
                Log("go home: no window; edgeY=%d cat=%.0f try=%d", g_edgeY, g_x, g_noWinTries);
                // 桌面上真没有能爬的东西（窗口全最小化/全关掉）：再探一次，还没有就走回托盘旁边待着。
                // 以前是每 2.5s 无限重试、猫就钉在落地那一点上，看起来像"卡住了"
                if (++g_noWinTries >= 2) {
                    g_trayHomeX = (double)HomeX();
                    g_walkTray = true;
                    g_goHomeAt = 0;
                    Log("go home: no window -> tray x=%.0f", g_trayHomeX);
                } else {
                    g_goHomeAt = now + 900;
                }
            }
        }
        // 没窗口可爬时的"回家"：沿地面一路走到托盘旁边，到站坐下
        if (g_walkTray) {
            double d = g_trayHomeX - g_x;
            int tol = (int)(10 * g_dpi / 96.0);
            if (std::fabs(d) > tol) {
                if (g_state != A_CRAWL) EnterState(A_CRAWL);
                g_dir = d > 0 ? 1 : -1;
            } else {
                g_walkTray = false;
                g_noWinTries = 0;
                EnterState(A_IDLE);
                g_goHomeAt = now + 2000;      // 先在托盘旁边歇 2 秒，之后再看有没有新窗口（以前 6 秒太长，像"不回来了"）
                Log("tray home reached x=%.0f", g_x);
            }
        }
        if (g_walkHome && g_homeWin) {
            // 复核落点：猫走过来这几秒里窗口可能淡入/放大/被挪过（比如刚弹出来的登录弹窗），
            // 拿出发时的旧数硬爬，就会偏出框线一截甚至反着爬。隔 200ms 用最新矩形重算一次。
            if (now >= g_climbReplanAt) {
                g_climbReplanAt = now + 200;
                double fresh = g_sideX; bool freshLeft = g_climbWantLeft;
                if (PlanClimbSide(g_homeWin, g_climbWantLeft, &fresh, &freshLeft)) {
                    if (std::fabs(fresh - g_sideX) > 2.0)
                        Log("climb re-plan side %.0f -> %.0f left=%d", g_sideX, fresh, (int)freshLeft);
                    g_sideX = fresh;
                    g_climbWantLeft = freshLeft;
                }
            }
            double d = g_sideX - g_x;
            int tol = (int)(9 * g_dpi / 96.0);
            // 兜底：走路被"到边夹取/被摸/被蝴蝶拦住"卡住时，原地不动超过 1.8s 就直接起爬，
            // 宁可在这条竖线附近爬上去，也不要在落地点杵着（用户看到的"卡住"就是这种死等）
            if (g_hovering) {                     // 被摸着停下不算卡住，别硬拽去爬墙
                g_walkStillSince = 0;
                g_walkStuck = false;
            } else if (std::fabs(g_x - g_walkLastX) < 0.6) {
                if (!g_walkStillSince) g_walkStillSince = now;
                else if (now - g_walkStillSince > 1800) g_walkStuck = true;
            } else {
                g_walkStillSince = 0;
                g_walkStuck = false;
            }
            g_walkLastX = g_x;
            bool arrived = (std::fabs(d) <= tol) ||
                           (d > 0 && g_x >= g_edgeX1 + 26) || (d < 0 && g_x <= g_edgeX0 - 26) ||
                           g_walkStuck;
            if (!arrived) {
                if (g_state != A_CRAWL) EnterState(A_CRAWL);
                g_dir = d > 0 ? 1 : -1;
            } else {
                g_walkHome = false;
                g_climbUp = true; g_climbT = 0;
                g_climbFootY0 = (double)g_edgeY;
                RECT hr; GetVisualRect(g_homeWin, &hr);
                // 爬到"抓框那只手够到窗角"就算到位：再往上就是贴着框线往外飞，
                // 用户看到的就是"已经爬上来了却还在爬"
                g_climbFootY1 = (double)hr.top + (double)g_wallTopPawDrop;
                // 窗口下沿以下是没有框线的：猫站在地上时（比如被扔到桌面最底下），
                // 先"蹬一下抓住窗口下角"，从那个高度才开始真正贴着框线往上爬。
                // 否则它会贴着空气爬两百多像素，看着就是"先跳上去再爬"。
                g_climbGrabY = std::min((double)hr.bottom, g_climbFootY0);
                g_climbLeap = (g_climbFootY0 - g_climbGrabY) > 18 * g_dpi / 96.0 ? 0.58 : 0.0;   // 蹲 0.13s + 弹上去 0.45s
                double dy = std::fabs(g_climbFootY1 - g_climbGrabY);
                g_climbDur = 0.55 + dy / (150.0 * g_dpi / 96.0);   // 攀绳是"慢慢往上挪"，比爬墙慢一截
                // 原图是"猫爪朝右"的姿势（对应窗口左外框）；站右边就得镜像。
                // 认走路时定好的那一侧，别再用"此刻的 x"重新推：窗口挪过之后两者会打架，
                // 结果就是站在右框线边上却用了不镜像的帧——爪子朝外、整只猫像悬空在爬空气。
                bool onLeft = g_climbWantLeft;
                g_climbMirror = !onLeft;
                int inset = (int)(26 * g_dpi / 96.0);
                g_climbLandX = onLeft ? (double)(hr.left + inset) : (double)(hr.right - inset);
                g_climbLedgeY = (double)hr.top;
                g_climbSteps = std::max(2, std::min(6, (int)std::lround(g_climbDur / 0.55)));
                g_climbX0 = g_x;                     // 从当前位置起，别横向瞬移到框线上
                if (!g_walkStuck) g_x = g_sideX;     // 卡住才就地起爬：别再横着扯一大截（看着像瞬移）
                g_walkStuck = false; g_walkStillSince = 0;
                g_climbReplanAt = now + 200;
                // 有"从地面蹬上去"这一段就先播起跳（蹲伏→蹬出→抓住），落地才换成贴框爬；
                // 本来就是站在框线边上的（g_climbLeap=0）直接进攀爬，别硬塞一个起跳
                EnterState(g_climbLeap > 0.0 ? A_LEAP : A_WALL);
                g_frame = 0; g_frameAcc = 0.0;
                Log("climb up %.0f -> %.0f dur=%.2f steps=%d mirror=%d wall=%.0f edge=%d/%d land=%.0f",
                    g_climbFootY0, g_climbFootY1, g_climbDur, g_climbSteps, (int)g_climbMirror,
                    g_sideX, (int)hr.left, (int)hr.right, g_climbLandX);
            }
        }
    }
    if (g_climbUp) {
        // 爬的过程中窗口还在动（淡入/缩放/被拖）就一路跟着挪，别让猫贴着一条早就挪走的框线往上爬
        if (now >= g_climbReplanAt && g_homeWin) {
            g_climbReplanAt = now + 200;
            double fresh = g_sideX; bool freshLeft = g_climbWantLeft;
            if (PlanClimbSide(g_homeWin, g_climbWantLeft, &fresh, &freshLeft)) {
                if (freshLeft != g_climbWantLeft) {
                    // 窗口挪到贴屏幕边了，只能换一侧爬：连镜像一起换，别"贴着新框线用旧朝向"
                    g_climbWantLeft = freshLeft;
                    g_climbMirror = !freshLeft;
                    Log("climb side flip left=%d", (int)freshLeft);
                }
                RECT hr2;
                if (GetVisualRect(g_homeWin, &hr2)) {
                    g_climbFootY1 = (double)hr2.top + (double)g_wallTopPawDrop;
                    g_climbGrabY = std::min((double)hr2.bottom, g_climbFootY0);
                    g_climbLedgeY = (double)hr2.top;
                    int inset = (int)(26 * g_dpi / 96.0);
                    g_climbLandX = freshLeft ? (double)(hr2.left + inset) : (double)(hr2.right - inset);
                }
                if (std::fabs(fresh - g_sideX) > 0.6) {
                    Log("climb glue side %.0f -> %.0f", g_sideX, fresh);
                    g_sideX += (fresh - g_sideX) * 0.4;
                }
            }
        }
        g_climbT += dt;
        bool leaping = (g_climbT < g_climbLeap);
        if (leaping) {
            // 起跳：前 0.12s 蹲伏那一帧憋住不动，然后 easeOutCubic 一路蹬上去抓住窗下角。
            // 姿势是"真画的三帧"在演（蹲伏 → 蹬出 → 抓住），不是同一张图在平移
            double t0 = 0.12;
            double u = g_climbT < t0 ? 0.0 : (g_climbT - t0) / std::max(0.05, g_climbLeap - t0);
            u = u < 0 ? 0 : (u > 1 ? 1 : u);
            double e = 1.0 - (1.0 - u) * (1.0 - u) * (1.0 - u);
            double foot = g_climbFootY0 + (g_climbGrabY - g_climbFootY0) * e;
            g_forceYActive = true;
            g_forcedFootY = (int)std::lround(foot);
            // 横向：一开始就贴在框线上往上蹦，别在空中横着飘一段（那一段看着最像"悬空滑行"）。
            // 起跳那三帧是整幅居中画的，"爪侧"比爬墙帧多出一截留白，按爪子边缘补回来，
            // 蹬到最高那一下正好抓在框线上，换成贴框爬的帧时手不横向蹦。
            double lepCorr = (double)(g_leapNearPad - g_wallNearPad);
            g_x = g_sideX + (g_climbMirror ? -lepCorr : lepCorr);
        } else {
            if (g_state != A_WALL) EnterState(A_WALL);     // 抓稳了，换成贴着框线往上爬
            double ct = g_climbT - g_climbLeap;
            double p = g_climbDur > 0 ? ct / g_climbDur : 1.0;
            if (p > 1) p = 1;
            double foot = g_climbGrabY + (g_climbFootY1 - g_climbGrabY) * p;
            // 连续爬升：手脚一直在倒手（12 帧一套循环），位移只跟着帧相位轻轻起伏——
            // 起伏绑在帧上，抬手和提身才同步；绝不能"窜一大截再歇"，那样看着是往上跳
            g_forceYActive = true;
            double dp = g_dpi / 96.0;
            int ms = g_actions[A_WALL].def.frameMs > 0 ? g_actions[A_WALL].def.frameMs : 80;
            int nf = (int)g_actions[A_WALL].scaled.size();
            if (nf <= 0) nf = 12;
            double fph = ((double)g_frame + g_frameAcc / (double)ms) / (double)nf;   // 当前帧在循环里的位置
            double bob = 3.4 * dp * std::sin(6.2831853 * fph * 2.0);                 // 每套循环提两次身
            double sway = 0.5 * dp * std::sin(6.2831853 * fph * 2.0 - 1.2);          // 身体贴着那根线
            g_forcedFootY = (int)std::lround(foot + bob);
            g_x = g_sideX + sway;                     // 爬升全程就贴着框线，不再中途横着滑（那一段看着最假）
            if (p >= 1) {
                // 手已经抓住窗角了：换成"从悬崖边上爬上来"——先挂在角上，再撑肘、勾腿、翻上去
                g_climbUp = false;
                g_ledgeUp = true; g_ledgeT = 0;
                g_ledgeDur = 0.92;
                // 挂边那帧的爪子在最靠框线的那条边：让它跟贴框爬的帧对齐，
                // 换动作的瞬间爪子不横向蹦一下（两套素材画布宽度、爪侧留白都不一样）
                double ldx = ((double)g_ledgeW - (double)g_wallW) / 2.0
                           - ((double)g_ledgeNearPad - (double)g_wallNearPad);
                g_ledgeX0 = g_climbMirror ? (g_x + ldx) : (g_x - ldx);
                g_xfPrev = CurrentBitmap();
                g_xfT = 0.0;
                EnterState(A_LEDGE);
                Log("ledge up foot=%.0f dur=%.2f x %.0f -> %.0f ledgeW=%d wallW=%d",
                    (double)g_climbFootY1, g_ledgeDur, g_ledgeX0, g_climbLandX, g_ledgeW, g_wallW);
            }
        }
    }
    if (g_ledgeUp) {
        g_ledgeT += dt;
        double t = g_ledgeDur > 0 ? g_ledgeT / g_ledgeDur : 1.0;
        if (t > 1.0) t = 1.0;
        // 每一帧"身体压着场沿的那条线"离图底多远（占图高的比例）：挂住那帧爪子在上、身子全垂在下，
        // 蹲好那帧脚就踩在沿上。位移跟着帧走，猫才是"扒着沿往上翻"，而不是整张图往上飘
        static const double kDrop[6] = { 0.72, 0.55, 0.40, 0.21, 0.08, 0.01 };
        int nf = (int)g_actions[A_LEDGE].scaled.size();
        if (nf < 2) nf = 6;
        double ledgeH = g_actions[A_LEDGE].scaled.empty() ? 0.0 : g_actions[A_LEDGE].scaled[0].h;
        double fi = t * (double)(nf - 1);
        int i0 = (int)fi; if (i0 > nf - 2) i0 = nf - 2; if (i0 < 0) i0 = 0;
        double du = fi - i0;
        double d0 = kDrop[i0], d1 = kDrop[i0 + 1];
        g_forceYActive = true;
        g_forcedFootY = (int)std::lround((double)g_climbLedgeY + ledgeH * (d0 + (d1 - d0) * du));
        // 横向：前三分之一就吊在角上不动，后面再把身子滚进窗口里侧
        double xt = (t - 0.30) / 0.70; if (xt < 0) xt = 0; if (xt > 1.0) xt = 1.0;
        xt = xt * xt * (3.0 - 2.0 * xt);
        g_x = g_ledgeX0 + (g_climbLandX - g_ledgeX0) * xt;
        if (t >= 1.0) {
            g_ledgeUp = false; g_forceYActive = false;
            g_target = g_homeWin; g_homeWin = nullptr;
            UpdateEdge();
            g_x = std::max((double)g_edgeX0, std::min((double)g_edgeX1, g_climbLandX));
            // 最后一帧已经是"蹲在沿上"了，直接淡回 idle 就收得住；
            // 别再插一段"压扁落地"，那会让它从蹲着的猫啪一下摊成一张扁片（用户最烦这种突变）
            g_xfPrev = CurrentBitmap();
            g_xfT = 0.0;
            EnterState(A_IDLE);
            g_targetHoldUntil = now + 1200;
            Log("climb done target=%p", (void*)g_target);
        }
    }

    // 倒水/去倒水以外的任何情况，把猫退回花后面（被摸、被拎、爬山都会打断这趟活）
    if (g_pourFront && g_job != 1 && g_job != 2) SetPourFront(false);

    // 疲劳值：干活、走动会累，闲着慢慢恢复
    if (g_state == A_TEND || g_state == A_WATER || g_state == A_CRAWL ||
        g_state == A_TCAN || g_state == A_PEE) g_busy += dt;
    else if (g_busy > 0.0) g_busy = std::max(0.0, g_busy - dt * 0.08);

    // —— 小花匠：有植物渴了就先去浇水，没事就顺手松土 ——
    // 走回家/爬墙/翻上沿这几段是"整体位移"在演，这时候绝对不能再用 A_CRAWL 去挪猫：
    // 两套逻辑一起写 g_x/g_forcedFootY，猫就会横着（走路姿势）贴着框线往上飘——
    // 用户拍到的"攀爬动作不对、悬空在窗口边上"就是这么来的。
    if (!g_dragging && !g_dropFalling && !g_walkHome && !g_climbUp && !g_ledgeUp) {
        if (g_job && g_jobWin && (!IsWindow(g_jobWin) || !IsWindowVisible(g_jobWin) || IsIconic(g_jobWin))) {
            g_job = 0; g_jobPlant = -1; g_jobWin = nullptr; SetPourFront(false);   // 窗口没了，这趟就不干了
        }
        HWND jw = (g_jobWin && IsWindow(g_jobWin)) ? g_jobWin : g_target;
        Garden* ga = FindGarden(jw);
        if (ga && !ga->plants.empty()) {
            if (g_job == 0 && now >= g_nextJobTime && !g_hovering && g_rbTarget < 0 &&
                (g_state == A_IDLE || g_state == A_CRAWL)) {
                int th = ThirstiestPlant(ga);
                if (th >= 0) {
                    g_job = 1; g_jobPlant = th; g_jobWin = jw; SetPourFront(true);
                    Log("job water plant=%d water=%.2f", th, ga->plants[th].water);
                } else if ((rand() % 100) < 18) {
                    int ti = PickTendPlant(ga);
                    if (ti >= 0) {
                        double px0 = PlantWorldX(ga, ti);
                        g_job = 3; g_jobPlant = ti; g_jobWin = jw;
                        g_jobSide = (g_x < px0) ? 1 : -1;
                        Log("tend job start plant=%d px=%.0f cat=%.0f side=%d", ti, px0, g_x, g_jobSide);
                    }
                }
            }
            if ((g_job == 1 || g_job == 3) && g_jobPlant >= 0 && g_jobPlant < (int)ga->plants.size()) {
                // 浇水动画统一朝右倒水：猫停在植物左侧；照料则按"伸爪那帧掌心落点"算站位
                double px = PlantWorldX(ga, g_jobPlant);
                double goal = (g_job == 1)
                    ? px - (double)WaterStandDx(g_waterKind)
                    : TendStandX(ga, g_jobPlant, g_jobSide);   // 站在花的这一侧，掌心正好压在花心
                if (goal < g_edgeX0) goal = (double)g_edgeX0;
                if (goal > g_edgeX1) goal = (double)g_edgeX1;
                double d = goal - g_x;
                // 照料对位要更准：浇水差几像素无所谓，摸花差一厘米爪子就滑到花外面去了
                int tol = (int)((g_job == 3 ? 2 : 6) * g_dpi / 96.0);
                if (std::fabs(d) > tol) {
                    if (g_state != A_CRAWL) EnterState(A_CRAWL);
                    g_dir = d > 0 ? 1 : -1;
                } else {
                    if (g_job == 1) {
                        // 三套浇水动作随机（各 1/3）：水壶 / 尾巴卷壶 / 抬后腿
                        int kind = rand() % 3;
                        if (kind == g_lastWaterKind) kind = (kind + 1 + rand() % 2) % 3;
                        g_lastWaterKind = kind; g_waterKind = kind;
                        int st = (kind == 1) ? A_TCAN : (kind == 2 ? A_PEE : A_WATER);
                        EnterState(st); g_jobEnd = now + 1480; g_job = 2;
                        Log("job water kind=%d state=%d", kind, st);
                    } else {
                        EnterState(A_TEND); g_dir = g_jobSide; g_jobEnd = now + 720; g_job = 4;
                        Log("job tend plant=%d px=%.0f cat=%.0f side=%d bloomUp=%d pawUp=%.0f",
                            g_jobPlant, px, g_x, g_jobSide, PlantBloomUp(ga, g_jobPlant), TendPawUpPx());
                    }
                    Log("job do at plant=%d px=%.0f cat=%.0f", g_jobPlant, px, g_x);
                }
            } else if (g_job == 2 || g_job == 4) {
                if (now >= g_jobEnd) {
                    if (g_job == 2 && g_jobPlant >= 0 && g_jobPlant < (int)ga->plants.size()) {
                        ga->plants[g_jobPlant].water = 1.0;
                        ga->plants[g_jobPlant].pop = 1.0;      // 喝饱了：弹一下
                        g_splashPlant = g_jobPlant;             // 溅一小簇水花
                        Log("watered plant=%d", g_jobPlant);
                    }
                    if (g_job == 4 && g_jobPlant >= 0 && g_jobPlant < (int)ga->plants.size()) {
                        ga->plants[g_jobPlant].pop = 0.8;       // 被摸到了：花跟着弹一下，证明爪子确实碰到
                        Log("tended plant=%d", g_jobPlant);
                    }
                    g_job = 0; g_jobPlant = -1; g_jobWin = nullptr;
                    SetPourFront(false);
                    EnterState(A_IDLE);
                    g_nextJobTime = now + ((now < g_rushUntil) ? (700 + rand() % 900)
                                                                : (2500 + rand() % 3500));
                }
            }
        } else if (g_job) {
            g_job = 0; g_jobPlant = -1; g_jobWin = nullptr;
            SetPourFront(false);
        }
    }

    // 植物层：跟随目标窗口、推进生长、被遮挡时一起藏起来
    {
        static ULONGLONG lastGarden = 0;
        if (now - lastGarden >= 30) {
            double gdt = (double)(now - lastGarden) / 1000.0;
            if (lastGarden == 0 || gdt > 0.2) gdt = 0.03;
            lastGarden = now;
            UpdateGarden(gdt);
            UpdateButterflies(gdt);
        }
    }

    // 甩出去之后的自由飞行：重力 + 空气阻力 + 撞屏幕边/任务栏弹跳，怎么甩都甩不出桌面
    if (g_thrown) {
        double gg = 900.0;
        g_thrVY += gg * dt;
        g_thrVX *= std::exp(-dt * 0.32);          // 空气阻力
        g_thrVY *= std::exp(-dt * 0.14);
        g_rotCx += g_thrVX * dt;
        g_rotCy += g_thrVY * dt;
        g_rotAng += g_rotOmega * dt;
        g_rotOmega *= std::exp(-dt * 0.55);

        // —— 飞行途中："自己那个窗口"的顶沿能接住猫，别的窗口一律穿过去 ——
        {
            int kw = 0, kh = 0;
            RotCanvasSize(CurrentBitmap(), g_rotAng, &kw, &kh);
            double footY = g_rotCy + kh / 2.0;
            RECT hr;
            if (g_thrHome && IsValidTarget(g_thrHome) && g_thrVY > 0.0
                && GetWindowRect(g_thrHome, &hr)
                && g_thrPrevFootY < (double)hr.top && footY >= (double)hr.top
                && g_rotCx > (double)hr.left - kw * 0.35
                && g_rotCx < (double)hr.right + kw * 0.35) {
                // 落回自己的窗台：停在顶沿上，草坪还在那儿
                g_thrown = false;
                g_thrVX = 0.0; g_thrVY = 0.0; g_rotOmega = 0.0;
                g_bounces = 0;
                g_target = g_thrHome;
                g_stayWin = nullptr; g_stayPid = 0;
                g_edgeY = hr.top;
                g_x = std::max((double)hr.left, std::min((double)hr.right, g_rotCx));
                UpdateEdge();
                g_rotCx = g_x;
                g_rotCy = (double)g_edgeY - kh / 2.0;
                g_rotSettle = true;
                g_dizzyUntil = now + 1000;
                g_petHoldUntil = now + 2200;
                g_dropFalling = false;
                g_forceYActive = false;
                g_goHomeAt = 0; g_walkHome = false; g_climbUp = false; g_walkTray = false;
                EnterState(A_LAND);
                Log("throw caught by own window=%p top=%d x=%.0f", (void*)g_thrHome, hr.top, g_rotCx);
            } else {
                g_thrPrevFootY = footY;
            }
        }

        MONITORINFO mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
        HMONITOR hm = MonitorFromPoint({ (LONG)std::lround(g_rotCx), (LONG)std::lround(g_rotCy) },
                                       MONITOR_DEFAULTTONEAREST);
        GetMonitorInfoW(hm, &mi);
        int CW = 0, CH = 0;
        RotCanvasSize(CurrentBitmap(), g_rotAng, &CW, &CH);
        double L = mi.rcMonitor.left + 2, T = mi.rcMonitor.top + 2, R = mi.rcMonitor.right - 2;
        double F = mi.rcWork.bottom;              // 任务栏上沿 = 地面
        if (g_thrown && g_rotCx - CW / 2.0 < L) {
            g_rotCx = L + CW / 2.0;
            if (g_thrVX < 0) { g_thrVX = -g_thrVX * 0.52; g_rotOmega *= -0.65; Log("throw bounce left"); }
        }
        if (g_thrown && g_rotCx + CW / 2.0 > R) {
            g_rotCx = R - CW / 2.0;
            if (g_thrVX > 0) { g_thrVX = -g_thrVX * 0.52; g_rotOmega *= -0.65; Log("throw bounce right"); }
        }
        if (g_thrown && g_rotCy - CH / 2.0 < T) {
            g_rotCy = T + CH / 2.0;
            if (g_thrVY < 0) { g_thrVY = -g_thrVY * 0.48; Log("throw bounce top"); }
        }
        if (g_thrown && g_rotCy + CH / 2.0 > F) {
            g_rotCy = F - CH / 2.0;
            if (g_thrVY > 78) {                   // 还有劲：弹起来（一次比一次矮）
                g_thrVY = -g_thrVY * 0.46;
                g_thrVX *= 0.72;
                g_rotOmega *= -0.55;
                ++g_bounces;
                Log("throw bounce floor #%d", g_bounces);
            } else {                              // 停下来了：落地
                g_thrown = false;
                g_skidVX = g_thrVX * 0.55;        // 落地还带着点横劲：先蹭一小段，不是钉在原地
                g_thrVX = 0; g_thrVY = 0; g_rotOmega = 0;
                g_rotSettle = true;               // 先把整圈转回正的，再交回普通绘制
                g_dizzyUntil = now + 1900;
                g_petHoldUntil = now + 2600;      // 刚摔懵了，这两秒别摸
                g_x = g_rotCx;
                g_edgeY = DeskFloorY((int)std::lround(F));         // 站在任务栏"顶面"（或草坪顶上），不压在任务栏上沿
                g_target = nullptr;
                // 摔在桌面上：先躺一会儿（晕眩），用户不换窗口就别自己爬回去
                SetStayWin((g_gardenWin && IsWindow(g_gardenWin) && !IsIconic(g_gardenWin))
                          ? g_gardenWin : PickTarget());
                g_edgeX0 = (int)mi.rcWork.left + 40;
                g_edgeX1 = (int)mi.rcWork.right - 40;
                if (g_x < g_edgeX0) g_x = (double)g_edgeX0;
                if (g_x > g_edgeX1) g_x = (double)g_edgeX1;
                g_goHomeAt = now + 1500 + rand() % 800;   // 缓过来就赶紧找地方爬回去，别杵太久
                g_noWinTries = 0;
                g_walkTray = false;
                g_dropFalling = false;
                g_forceYActive = false;
                EnterState(A_LAND);
                Log("throw landed at %.0f,%.0f bounces=%d", g_rotCx, g_rotCy, g_bounces);
            }
        }
    }

    // 落地后扶正：整圈转回去（转到正的那一圈），再撤掉旋转绘制，避免"啪"一下跳正
    if (g_rotSettle) {
        double tgt = std::round(g_rotAng / 6.2831853) * 6.2831853;
        g_rotAng += (tgt - g_rotAng) * (1.0 - std::exp(-dt * 16.0));
        // 落地后横着蹭一小段：有摩擦，越蹭越慢，蹭完才停稳（比"落地瞬间钉住"真）
        if (std::fabs(g_skidVX) > 2.0) {
            g_rotCx += g_skidVX * dt;
            g_skidVX *= std::exp(-dt * 6.5);
            MONITORINFO si; ZeroMemory(&si, sizeof(si)); si.cbSize = sizeof(si);
            HMONITOR hm2 = MonitorFromPoint({ (LONG)std::lround(g_rotCx), (LONG)std::lround(g_rotCy) },
                                            MONITOR_DEFAULTTONEAREST);
            if (GetMonitorInfoW(hm2, &si)) {
                double lim = si.rcWork.left + 30.0, rim = si.rcWork.right - 30.0;
                if (g_rotCx < lim) { g_rotCx = lim; g_skidVX = 0.0; }
                if (g_rotCx > rim) { g_rotCx = rim; g_skidVX = 0.0; }
            }
        } else g_skidVX = 0.0;
        // 扶正的这零点几秒里姿势会换，按当前帧重新把脚底贴回地面
        int CW2 = 0, CH2 = 0;
        RotCanvasSize(CurrentBitmap(), g_rotAng, &CW2, &CH2);
        g_rotCy = (double)g_edgeY - CH2 / 2.0;
        g_frame = 0;      // 这零点几秒一直保持"砸在地上"那一帧，站稳了再演后半段（落地动作自己从头走）
        g_x = g_rotCx;
        if (std::fabs(g_rotAng - tgt) < 0.02) {
            g_rotAng = tgt;
            g_rotSettle = false;
            g_rotMode = false;
        }
    }

    // 松手下落补间：从松手点加速落到窗口边沿，落地瞬间切成"压扁→弹起→站稳"
    if (g_dropFalling) {
        g_dropT += dt;
        double p = g_dropDur > 0 ? g_dropT / g_dropDur : 1.0;
        if (p > 1) p = 1;
        double e = p * p;
        g_x = g_dropCx0 + (g_dropCx1 - g_dropCx0) * p;
        g_forceYActive = true;
        g_forcedFootY = (int)std::lround(g_dropFootY0 + (g_dropFootY1 - g_dropFootY0) * e);
        if (p >= 1) {
            g_dropFalling = false;
            g_forceYActive = false;
            EnterState(A_LAND);                    // 落地动作：压扁 → 半蹲 → 站稳
            if (!g_target) g_goHomeAt = now + 1500 + rand() % 900;   // 落到桌面/任务栏：缓一下就找地方爬回去
            Log("land tgt=%p gohome=%llu now=%llu", (void*)g_target,
                (unsigned long long)g_goHomeAt, (unsigned long long)now);
        }
    }

    // —— 眼神：瞳孔一直瞟着鼠标（只动眼珠，不影响身体动作） ——
    {
        int sx0, sy0, sw0, sh0;
        ComputePosition(&sx0, &sy0, &sw0, &sh0);
        double dim = std::max(sw0, sh0);
        if (dim > 0) {
            double faceX = sx0 + sw0 / 2.0;
            double faceY = sy0 + sh0 * 0.40;              // 眼睛大概在脸的这个高度
            double dx = cx - faceX, dy = cy - faceY;
            double d = std::sqrt(dx * dx + dy * dy);
            // 远处懒得盯：一个身位内全额追，两个半身位外回正（慢慢转回去，不是突然松开）
            double r0 = dim * 0.7, r1 = dim * 2.6;
            double wgt = (d <= r0) ? 1.0 : (d >= r1 ? 0.0 : 1.0 - (d - r0) / (r1 - r0));
            double tx = std::max(-1.0, std::min(1.0, dx / dim * 2.6)) * wgt;
            double ty = std::max(-1.0, std::min(1.0, dy / dim * 2.6)) * wgt;
            double k = 1.0 - std::exp(-dt / 0.10);        // 跟手但带一点滞后，像真的在看
            g_gazeX += (tx - g_gazeX) * k;
            g_gazeY += (ty - g_gazeY) * k;
        }
    }

    if (g_debug) {
        static ULONGLONG lastDbg = 0;
        {   // 每秒一行帧率 + 平均帧间隔：别的机器报"卡顿"时，先看这一行是不是掉到了 30 以下
            static ULONGLONG lastFps = 0;
            static int frames = 0;
            static double dtSum = 0;
            ++frames;
            dtSum += dt;
            if (now - lastFps >= 1000) {
                Log("fps %d avgdt=%.1fms", frames, frames ? dtSum * 1000.0 / frames : 0.0);
                frames = 0;
                dtSum = 0;
                lastFps = now;
            }
        }
        if (now - lastDbg > 400) {
            lastDbg = now;
            Log("dbg x=%.1f y=%d dir=%d walkHome=%d climbUp=%d hover=%d tray=%d side=%.0f edge=%d..%d state=%d tgt=%p rb=%d bflyN=%d petHold=%d",
                g_x, g_edgeY, g_dir, (int)g_walkHome, (int)g_climbUp, (int)g_hovering, (int)g_walkTray,
                g_sideX, g_edgeX0, g_edgeX1, g_state, (void*)g_target, g_rbTarget,
                (int)g_bflyNear, (int)(now < g_petHoldUntil));
        }
    }

    int sx, sy, sw, sh;
    ComputePosition(&sx, &sy, &sw, &sh);
    RECT cat = { sx, sy, sx + sw, sy + sh };
    // 下落 / 落地 / 走回家 / 爬升：这几个动作本来就发生在别的窗口"前面"，
    // 不能按遮挡判隐藏，否则整段动作都看不见（旧版就是这样被吞掉的）
    bool inTransit = g_dragging || g_dropFalling || g_walkHome || g_climbUp ||
                     g_state == A_FLUNG || g_state == A_LAND || g_rotMode;
    if (!inTransit && g_target && IsCovered(cat, g_target)) {
        static ULONGLONG lastLog = 0;
        if (now - lastLog > 1000) { lastLog = now; Log("covered -> hide cat=%d,%d %dx%d target=%p", sx, sy, sw, sh, (void*)g_target); }
        ShowWindow(g_sprite, SW_HIDE); return;
    }
    {
        static ULONGLONG lastLog = 0;
        if (now - lastLog > 1000) { lastLog = now; Log("show cat=%d,%d %dx%d state=%d tgt=%p", sx, sy, sw, sh, g_state, (void*)g_target); }
    }
    if (g_dragging) {
        if (now - g_lastRaise > 120) RaiseStack();
    } else if (now - g_lastRaise > (g_pourFront ? 200 : 1500)) {
        RaiseStack();
    }
    ShowWindow(g_sprite, SW_SHOWNOACTIVATE);
    Present(sx, sy);
}

// ---------------------------------------------------------------------------
// 设置面板（右键小猫弹出，自绘：奶油纸底 + 草黄/薄荷点缀）
// ---------------------------------------------------------------------------
static HWND g_panel = nullptr;
static HDC  g_pDC = nullptr;
static HBITMAP g_pDib = nullptr, g_pOld = nullptr;
static void* g_pBits = nullptr;
static int  g_pW = 0, g_pH = 0;
static int  g_pHover = -1;          // 0 小猫滑块 1 草坪滑块 2 花朵滑块 3 关闭键

static const COLORREF C_PAPER   = RGB(0xFF, 0xF8, 0xEA);
static const COLORREF C_PAPER2  = RGB(0xFF, 0xFD, 0xF8);
static const COLORREF C_INK     = RGB(0x3B, 0x2A, 0x1E);
static const COLORREF C_INK2    = RGB(0x8C, 0x77, 0x60);
static const COLORREF C_LINE    = RGB(0x4A, 0x35, 0x27);
static const COLORREF C_MINT    = RGB(0xA8, 0xDC, 0xBF);
static const COLORREF C_MINTDK  = RGB(0x6F, 0xAE, 0x8C);
static const COLORREF C_STRAW   = RGB(0xE8, 0xC8, 0x78);
static const COLORREF C_STRAWDK = RGB(0xC0, 0x9A, 0x4E);
static const COLORREF C_LEAFDK  = RGB(0x86, 0xB2, 0x5E);

static int PDIP(int v) { return (int)std::lround(v * g_dpi / 96.0); }

// 面板内的几个可点击区域（像素坐标）：0 小猫滑块 1 草坪滑块 2 花朵滑块 3 关闭 4 重置 5 圣诞套装
static RECT g_pHit[8];        // 0/1/2 滑轨行 · 3 关闭 · 4 重置 · 5 圣诞套装 · 6 游戏模式 · 7 自启动
static RECT g_pTrk[3];        // 三条滑轨
static int  g_pDrag = -1;     // 正在拖的滑块
static HWND g_panelHwnd = nullptr;   // 面板打开时那只猫待的窗口：重置针对它
static ULONGLONG g_resetFlash = 0;   // 刚点过重置，按钮上闪一句"已重置"

static void PanelLayout(int W, int H) {
    int l = PDIP(22), r = W - PDIP(22);
    g_pTrk[0] = RECT{ l, PDIP(92),  r, PDIP(100) };
    g_pTrk[1] = RECT{ l, PDIP(156), r, PDIP(164) };
    g_pTrk[2] = RECT{ l, PDIP(220), r, PDIP(228) };
    g_pHit[0] = RECT{ PDIP(14), PDIP(78),  W - PDIP(14), PDIP(114) };
    g_pHit[1] = RECT{ PDIP(14), PDIP(142), W - PDIP(14), PDIP(178) };
    g_pHit[2] = RECT{ PDIP(14), PDIP(206), W - PDIP(14), PDIP(242) };
    g_pHit[5] = RECT{ PDIP(16), PDIP(258), W - PDIP(16), PDIP(306) };   // 圣诞套装开关
    g_pHit[6] = RECT{ PDIP(16), PDIP(314), W - PDIP(16), PDIP(362) };   // 游戏模式
    g_pHit[7] = RECT{ PDIP(16), PDIP(370), W - PDIP(16), PDIP(418) };   // 开机自启
    g_pHit[3] = RECT{ W - PDIP(92), H - PDIP(44), W - PDIP(20), H - PDIP(14) };
    g_pHit[4] = RECT{ PDIP(22), PDIP(428), W - PDIP(22), PDIP(462) };   // 重置当前窗口的花朵
}

static HFONT MakeFont(int px, bool bold) {
    return CreateFontW(-px, 0, 0, 0, bold ? FW_SEMIBOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
}

// 圆角矩形（自带填充 + 描边）
static void RR(HDC dc, RECT r, int rad, COLORREF fill, COLORREF line, int penW) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN  pn = CreatePen(PS_SOLID, penW, line);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pn);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad, rad);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pn);
}

static void Pill(HDC dc, RECT r, const WCHAR* txt, bool on, bool hover) {
    RECT rr = r;
    int rad = r.bottom - r.top;
    if (on) RR(dc, rr, rad, hover ? RGB(0x98, 0xD2, 0xB2) : C_MINT, C_LINE, 1);
    else    RR(dc, rr, rad, hover ? RGB(0xF2, 0xE3, 0xC8) : C_PAPER2, RGB(0xCB, 0xB6, 0x9A), 1);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, C_INK);
    HFONT f = MakeFont(PDIP(14), on);
    HGDIOBJ of = SelectObject(dc, f);
    DrawTextW(dc, txt, -1, &rr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, of); DeleteObject(f);
}

// 滑块：轨道 + 已填充段 + 圆形把手
static void Slider(HDC dc, RECT tr, double v, COLORREF fill, bool hot) {
    int rad = tr.bottom - tr.top;
    RR(dc, tr, rad, RGB(0xEE, 0xE3, 0xCF), RGB(0xD3, 0xC1, 0xA4), 1);
    int kx = tr.left + (int)std::lround((double)(tr.right - tr.left) * v);
    if (kx > tr.left + 4) {
        RECT fr = { tr.left, tr.top, kx, tr.bottom };
        RR(dc, fr, rad, fill, fill, 1);
    }
    int cy = (tr.top + tr.bottom) / 2, rr = PDIP(7);
    HBRUSH br = CreateSolidBrush(hot ? RGB(0xBE, 0xE7, 0xD2) : C_MINT);
    HPEN pn = CreatePen(PS_SOLID, 1, C_LINE);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pn);
    Ellipse(dc, kx - rr, cy - rr, kx + rr, cy + rr);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pn);
    // 把手中间点一点草黄，跟帽子呼应
    HBRUSH b2 = CreateSolidBrush(C_STRAW);
    HGDIOBJ o2 = SelectObject(dc, b2);
    HGDIOBJ o3 = SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, kx - PDIP(2), cy - PDIP(2), kx + PDIP(2), cy + PDIP(2));
    SelectObject(dc, o2); SelectObject(dc, o3);
    DeleteObject(b2);
}

// 面板右上角的小草标：三片叶子 + 一根茎
static void DrawSprout(HDC dc, int cx, int cy, int s) {
    HBRUSH lb = CreateSolidBrush(C_MINT);
    HPEN lp = CreatePen(PS_SOLID, 1, C_LINE);
    HGDIOBJ ob = SelectObject(dc, lb), op = SelectObject(dc, lp);
    POINT leafL[4] = { { cx, cy }, { cx - s, cy - s / 2 }, { cx - s, cy + s / 3 }, { cx, cy + s / 1 } };
    POINT leafR[4] = { { cx, cy }, { cx + s, cy - s / 2 }, { cx + s, cy + s / 3 }, { cx, cy + s / 1 } };
    Polygon(dc, leafL, 4);
    Polygon(dc, leafR, 4);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(lb); DeleteObject(lp);
    HPEN stem = CreatePen(PS_SOLID, 2, C_MINTDK);
    HGDIOBJ os = SelectObject(dc, stem);
    MoveToEx(dc, cx, cy + s / 2, nullptr); LineTo(dc, cx, cy + s * 2);
    SelectObject(dc, os); DeleteObject(stem);
}

// 面板上的小图标：圣诞红衣（红毛衣 + 白毛领 + 两只袖子）
static void DrawSantaHat(HDC dc, int cx, int cy, int s) {
    HBRUSH rb = CreateSolidBrush(RGB(0xDC, 0x4B, 0x3D));
    HBRUSH wb = CreateSolidBrush(RGB(0xF7, 0xF4, 0xEC));
    HPEN rp = CreatePen(PS_SOLID, 1, C_LINE);
    HGDIOBJ ob = SelectObject(dc, rb), op = SelectObject(dc, rp);
    // 衣身
    Rectangle(dc, cx - s * 3 / 4, cy - s / 2, cx + s * 3 / 4, cy + s);
    // 两只袖子
    Ellipse(dc, cx - s - s / 2, cy - s / 3, cx - s * 3 / 4, cy + s / 2);
    Ellipse(dc, cx + s * 3 / 4, cy - s / 3, cx + s + s / 2, cy + s / 2);
    // 白毛领
    SelectObject(dc, wb);
    Ellipse(dc, cx - s * 3 / 4, cy - s, cx + s / 4, cy - s / 2 + s / 6);
    SelectObject(dc, ob);
    DeleteObject(rb); DeleteObject(wb); DeleteObject(rp);
}

// 面板上的小图标：游戏手柄（游戏模式）
static void DrawGameIcon(HDC dc, int cx, int cy, int s) {
    HBRUSH bb = CreateSolidBrush(RGB(0xC5, 0xE3, 0xD0));
    HPEN bp = CreatePen(PS_SOLID, 1, C_LINE);
    HGDIOBJ ob = SelectObject(dc, bb), op = SelectObject(dc, bp);
    RoundRect(dc, cx - s, cy - s * 2 / 3, cx + s, cy + s * 2 / 3, s, s);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(bb); DeleteObject(bp);
    HPEN dp = CreatePen(PS_SOLID, 2, C_INK);
    HGDIOBJ od = SelectObject(dc, dp);
    MoveToEx(dc, cx - s / 2, cy, nullptr); LineTo(dc, cx - s / 6, cy);
    MoveToEx(dc, cx - s / 3, cy - s / 5, nullptr); LineTo(dc, cx - s / 3, cy + s / 5);
    HBRUSH b2 = CreateSolidBrush(C_INK);
    HGDIOBJ o2 = SelectObject(dc, b2);
    int r2 = std::max(1, s / 5);
    Ellipse(dc, cx + s / 4 - r2, cy - s / 5 - r2, cx + s / 4 + r2, cy - s / 5 + r2);
    Ellipse(dc, cx + s / 2 - r2, cy + s / 9 - r2, cx + s / 2 + r2, cy + s / 9 + r2);
    SelectObject(dc, o2); DeleteObject(b2);
    SelectObject(dc, od); DeleteObject(dp);
}

// 面板上的小图标：电源符号（开机自启）
static void DrawPowerIcon(HDC dc, int cx, int cy, int s) {
    HPEN pn = CreatePen(PS_SOLID, 2, C_LEAFDK);
    HGDIOBJ op = SelectObject(dc, pn);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, cx - s, cy - s + s / 4, cx + s, cy + s + s / 4);
    MoveToEx(dc, cx, cy - s - s / 5, nullptr);
    LineTo(dc, cx, cy - s / 6);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(pn);
}

static void DrawPanel() {
    int W = g_pW, H = g_pH;
    if (!g_pBits) return;
    memset(g_pBits, 0, (size_t)W * H * 4);

    // 底纸
    RR(g_pDC, RECT{ 0, 0, W, H }, PDIP(16), C_PAPER, C_LINE, 1);
    // 顶部草黄细带（标题区），带圆角贴合
    {
        RECT band = { PDIP(6), PDIP(6), W - PDIP(6), PDIP(52) };
        RR(g_pDC, band, PDIP(12), RGB(0xF7, 0xE9, 0xC6), RGB(0xE3, 0xCD, 0xA2), 1);
    }
    SetBkMode(g_pDC, TRANSPARENT);

    HFONT ft = MakeFont(PDIP(17), true);
    HGDIOBJ of = SelectObject(g_pDC, ft);
    SetTextColor(g_pDC, C_INK);
    RECT tr = { PDIP(20), PDIP(14), W - PDIP(46), PDIP(46) };
    DrawTextW(g_pDC, L"窗口园丁 · 设置", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(g_pDC, of); DeleteObject(ft);

    DrawSprout(g_pDC, W - PDIP(30), PDIP(22), PDIP(6));

    // 三行滑块：左标签 + 右数值 + 滑轨
    WCHAR vs[3][32];
    _snwprintf(vs[0], 32, L"%.2f×", g_catMul);
    _snwprintf(vs[1], 32, L"%d%%", (int)std::lround(g_lawn * 100));
    _snwprintf(vs[2], 32, L"%.2f×", g_plantMul);
    auto Row = [&](int idx, const WCHAR* label, const WCHAR* val, double v, COLORREF fill) {
        int labT = g_pTrk[idx].top - PDIP(30), labB = g_pTrk[idx].top - PDIP(2);
        HFONT f = MakeFont(PDIP(13), true);
        HGDIOBJ o = SelectObject(g_pDC, f);
        SetTextColor(g_pDC, C_INK2);
        RECT lr = { PDIP(20), labT, W - PDIP(20), labB };
        DrawTextW(g_pDC, label, -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SetTextColor(g_pDC, C_INK);
        RECT vr = { W - PDIP(96), labT, W - PDIP(22), labB };
        DrawTextW(g_pDC, val, -1, &vr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(g_pDC, o); DeleteObject(f);
        Slider(g_pDC, g_pTrk[idx], v, fill, g_pDrag == idx || g_pHover == idx);
    };
    Row(0, L"小猫大小", vs[0], (g_catMul - kCatMin) / (kCatMax - kCatMin), C_MINTDK);
    Row(1, L"草坪（浓密 / 高度）", vs[1], g_lawn, C_STRAWDK);
    Row(2, L"花朵大小", vs[2], (g_plantMul - kPlantMin) / (kPlantMax - kPlantMin), C_LEAFDK);

    // 分隔 + 三张开关卡片（圣诞套装 / 游戏模式 / 开机自启）+ 「重置当前窗口的花朵」
    {
        HPEN pn = CreatePen(PS_SOLID, 1, RGB(0xE0, 0xD0, 0xB6));
        HGDIOBJ op = SelectObject(g_pDC, pn);
        MoveToEx(g_pDC, PDIP(22), PDIP(248), nullptr);
        LineTo(g_pDC, W - PDIP(22), PDIP(248));
        SelectObject(g_pDC, op); DeleteObject(pn);

        auto Card = [&](int idx, int icon, const WCHAR* title, const WCHAR* subOn,
                        const WCHAR* subOff, bool on) {
            RECT c = g_pHit[idx];
            bool hot = (g_pHover == idx);
            RR(g_pDC, c, PDIP(12),
               on ? RGB(0xFB, 0xE7, 0xE2) : (hot ? RGB(0xFF, 0xF1, 0xD6) : C_PAPER2),
               on ? RGB(0xC9, 0x54, 0x46) : RGB(0xDD, 0xC9, 0xAB), on ? 2 : 1);
            int cyi = (c.top + c.bottom) / 2;
            if (icon == 0)      DrawSantaHat(g_pDC, c.left + PDIP(20), cyi, PDIP(9));
            else if (icon == 1) DrawGameIcon(g_pDC, c.left + PDIP(20), cyi, PDIP(9));
            else                DrawPowerIcon(g_pDC, c.left + PDIP(20), cyi, PDIP(10));
            {
                HFONT f = MakeFont(PDIP(13), true);
                HGDIOBJ o = SelectObject(g_pDC, f);
                SetTextColor(g_pDC, C_INK);
                RECT tr2 = { c.left + PDIP(38), c.top + PDIP(4), c.right - PDIP(96), c.top + PDIP(26) };
                DrawTextW(g_pDC, title, -1, &tr2, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                HFONT fs2 = MakeFont(PDIP(11), false);
                HGDIOBJ o2 = SelectObject(g_pDC, fs2);
                SetTextColor(g_pDC, on ? RGB(0x9C, 0x3E, 0x34) : C_INK2);
                RECT sr2 = { c.left + PDIP(38), c.top + PDIP(24), c.right - PDIP(96), c.top + PDIP(44) };
                DrawTextW(g_pDC, on ? subOn : subOff, -1, &sr2, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                SelectObject(g_pDC, o2); DeleteObject(fs2);
                SelectObject(g_pDC, o); DeleteObject(f);
            }
            int cy = (c.top + c.bottom) / 2;
            RECT sw = { c.right - PDIP(76), cy - PDIP(13), c.right - PDIP(16), cy + PDIP(13) };
            RR(g_pDC, sw, PDIP(13),
               on ? RGB(0xE0, 0x5C, 0x4C) : RGB(0xE9, 0xDF, 0xCE),
               on ? RGB(0xC9, 0x54, 0x46) : RGB(0xCB, 0xB6, 0x9A), 1);
            int kr = PDIP(10);
            int kx = on ? (sw.right - PDIP(13)) : (sw.left + PDIP(13));
            HBRUSH br = CreateSolidBrush(RGB(0xFF, 0xFD, 0xF8));
            HPEN pn2 = CreatePen(PS_SOLID, 1, RGB(0xA8, 0x8E, 0x74));
            HGDIOBJ ob = SelectObject(g_pDC, br), op2 = SelectObject(g_pDC, pn2);
            Ellipse(g_pDC, kx - kr, cy - kr, kx + kr, cy + kr);
            SelectObject(g_pDC, ob); SelectObject(g_pDC, op2);
            DeleteObject(br); DeleteObject(pn2);
        };
        Card(5, 0, L"圣诞套装", L"红衣 + 围巾 + 窗台灯串", L"勾上才换红衣、挂灯串", g_santa);
        Card(6, 1, L"游戏模式", L"全屏游戏时自动躲起来", L"全屏也不躲（默认）", g_gameMode);
        Card(7, 2, L"开机自启", L"下次开机自动启动", L"开机不启动（默认）", g_autoStart);

        bool flash = (g_resetFlash != 0) && (GetTickCount64() - g_resetFlash < 1500);
        Pill(g_pDC, g_pHit[4], flash ? L"已重置 ✓" : L"重置当前窗口的花朵", true, g_pHover == 4);
    }

    // 底部提示 + 关闭键
    HFONT fs = MakeFont(PDIP(12), false);
    HGDIOBJ oh = SelectObject(g_pDC, fs);
    SetTextColor(g_pDC, C_INK2);
    RECT hint = { PDIP(20), H - PDIP(44), W - PDIP(102), H - PDIP(14) };
    DrawTextW(g_pDC, L"拖动滑块 / 点开关 · Esc 关闭", -1, &hint, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(g_pDC, oh); DeleteObject(fs);
    Pill(g_pDC, g_pHit[3], L"关闭", false, g_pHover == 3);

    // 圆角外裁掉：4x 超采样算 alpha，边缘平滑；其余像素补满 alpha（GDI 不写 alpha 字节）
    unsigned char* px = (unsigned char*)g_pBits;
    double rad = PDIP(16), ex = rad, ey = rad;
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            unsigned char* p = px + ((size_t)y * W + x) * 4;
            double dx = 0, dy = 0;
            double cx = x + 0.5, cy = y + 0.5;
            if (cx < ex) dx = ex - cx; else if (cx > W - ex) dx = cx - (W - ex);
            if (cy < ey) dy = ey - cy; else if (cy > H - ey) dy = cy - (H - ey);
            unsigned a;
            if (dx <= 0 && dy <= 0) {
                a = 255;
            } else {
                int cov = 0;
                for (int sy = 0; sy < 2; ++sy)
                    for (int sx = 0; sx < 2; ++sx) {
                        double px2 = x + (sx + 0.5) / 2.0, py2 = y + (sy + 0.5) / 2.0;
                        double ddx = 0, ddy = 0;
                        if (px2 < ex) ddx = ex - px2; else if (px2 > W - ex) ddx = px2 - (W - ex);
                        if (py2 < ey) ddy = ey - py2; else if (py2 > H - ey) ddy = py2 - (H - ey);
                        if (ddx * ddx + ddy * ddy <= rad * rad) ++cov;
                    }
                a = (unsigned)(255 * cov / 4);
            }
            p[3] = (unsigned char)a;
            p[0] = (unsigned char)(p[0] * a / 255);
            p[1] = (unsigned char)(p[1] * a / 255);
            p[2] = (unsigned char)(p[2] * a / 255);
        }
    }
}

static void PushPanel(int x, int y) {
    POINT d = { x, y };
    SIZE s = { g_pW, g_pH };
    POINT sp = { 0, 0 };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    if (!UpdateLayeredWindow(g_panel, g_screenDC, &d, &s, g_pDC, &sp, 0, &bf, ULW_ALPHA))
        Log("panel ULW fail %lu", GetLastError());
}

static void OpenPanel() {
    if (!g_panel) return;
    g_pW = PDIP(316); g_pH = PDIP(520);
    g_panelHwnd = (g_jobWin && IsWindow(g_jobWin)) ? g_jobWin
                 : ((g_target && IsWindow(g_target)) ? g_target : g_gardenWin);
    if (g_pDib) { if (g_pOld) SelectObject(g_pDC, g_pOld); DeleteObject(g_pDib); g_pDib = nullptr; }
    BITMAPINFO bi; ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = g_pW;
    bi.bmiHeader.biHeight = -g_pH;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    g_pDib = CreateDIBSection(g_screenDC, &bi, DIB_RGB_COLORS, &g_pBits, nullptr, 0);
    g_pOld = (HBITMAP)SelectObject(g_pDC, g_pDib);
    PanelLayout(g_pW, g_pH);
    DrawPanel();

    // 贴着猫的上方弹出来，屏幕放不下就摆到下方
    int sx, sy, sw, sh;
    ComputePosition(&sx, &sy, &sw, &sh);
    MONITORINFO mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromPoint(POINT{ sx + sw / 2, sy }, MONITOR_DEFAULTTONEAREST), &mi);
    int px = sx + sw / 2 - g_pW / 2;
    int py = sy - g_pH - PDIP(10);
    if (py < mi.rcWork.top + PDIP(6)) py = sy + sh + PDIP(10);
    px = std::max((int)mi.rcWork.left + PDIP(6), std::min((int)mi.rcWork.right - g_pW - PDIP(6), px));
    py = std::max((int)mi.rcWork.top + PDIP(6), std::min((int)mi.rcWork.bottom - g_pH - PDIP(6), py));

    PushPanel(px, py);
    ShowWindow(g_panel, SW_SHOWNOACTIVATE);
    SetForegroundWindow(g_panel);
    g_pPanelOpen = true;
    Log("panel open at %d,%d %dx%d", px, py, g_pW, g_pH);
}

static void ClosePanel() {
    if (!g_pPanelOpen) return;
    ShowWindow(g_panel, SW_HIDE);
    g_pPanelOpen = false;
    g_pHover = -1;
}

// 按滑块位置改值（拖动中高频调用）
static void SetSliderValue(int idx, int x) {
    RECT tr = g_pTrk[idx];
    double v = (double)(x - tr.left) / (double)std::max(1, (int)(tr.right - tr.left));
    v = std::max(0.0, std::min(1.0, v));
    if (idx == 0) {
        double m = kCatMin + (kCatMax - kCatMin) * v;
        m = std::lround(m * 100.0) / 100.0;
        m = std::max(kCatMin, std::min(kCatMax, m));
        if (std::fabs(m - g_catMul) < 0.004) return;
        g_catMul = m;
        ApplyCatScale();
    } else if (idx == 2) {
        double m = kPlantMin + (kPlantMax - kPlantMin) * v;
        m = std::lround(m * 100.0) / 100.0;
        m = std::max(kPlantMin, std::min(kPlantMax, m));
        if (std::fabs(m - g_plantMul) < 0.004) return;
        g_plantMul = m;
        ApplyPlantScale();
    } else {
        double l = std::lround(v * 20.0) / 20.0;      // 5% 一档，够顺滑
        if (std::fabs(l - g_lawn) < 0.02) return;
        g_lawn = l;
    }
}

static LRESULT CALLBACK PanelProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_SETCURSOR:
        // 同理：不设光标的话，鼠标移到面板上指针会消失（看着像洞里看不见鼠标）
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        return TRUE;
    case WM_LBUTTONDOWN: {
        POINT p = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (p.y < PDIP(52)) { ReleaseCapture(); SendMessageW(h, WM_NCLBUTTONDOWN, HTCAPTION, 0); return 0; }
        for (int i = 0; i < 3; ++i) {          // 3 条滑轨（猫 / 草坪 / 花大小）
            if (PtInRect(&g_pHit[i], p)) {
                g_pDrag = i;
                SetCapture(h);
                SetSliderValue(i, p.x);
                DrawPanel();
                RECT r; GetWindowRect(h, &r); PushPanel(r.left, r.top);
                Log("panel drag start idx=%d", i);
                return 0;
            }
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (!g_pPanelOpen) return 0;
        int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l);
        if (g_pDrag >= 0) {
            SetSliderValue(g_pDrag, x);
            DrawPanel();
            RECT r; GetWindowRect(h, &r); PushPanel(r.left, r.top);
            return 0;
        }
        int hv = -1;
        for (int i = 0; i < 8; ++i) { POINT p = { x, y }; if (PtInRect(&g_pHit[i], p)) { hv = i; break; } }
        if (hv != g_pHover) { g_pHover = hv; DrawPanel(); RECT r; GetWindowRect(h, &r); PushPanel(r.left, r.top); }
        return 0;
    }
    case WM_LBUTTONUP: {
        int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l);
        if (g_pDrag >= 0) {
            g_pDrag = -1;
            if (GetCapture() == h) ReleaseCapture();
            SaveConfig();
            DrawPanel();
            RECT r; GetWindowRect(h, &r); PushPanel(r.left, r.top);
            Log("panel drag end %d,%d cat=%.2f lawn=%.2f plant=%.2f", x, y, g_catMul, g_lawn, g_plantMul);
            return 0;
        }
        POINT p = { x, y };
        if (PtInRect(&g_pHit[3], p)) { Log("panel close"); ClosePanel(); return 0; }
        if (PtInRect(&g_pHit[4], p)) {
            // 重置要打"正在显示的那块园子"：猫落在任务栏时园子是挂在桌面窗口上的，
            // 拿 g_panelHwnd（手上那个普通窗口）去重置会找到另一份 Garden，屏幕还是不动
            HWND host = (g_gardenHost && IsWindow(g_gardenHost)) ? g_gardenHost : g_panelHwnd;
            ResetGarden(host);
            g_resetFlash = GetTickCount64();
            SetTimer(h, 1, 1500, nullptr);
            DrawPanel();
            RECT r; GetWindowRect(h, &r); PushPanel(r.left, r.top);
            return 0;
        }
        if (PtInRect(&g_pHit[5], p)) {
            g_santa = !g_santa;
            SaveConfig();
            ReloadCatArt();
            DrawPanel();
            RECT r; GetWindowRect(h, &r); PushPanel(r.left, r.top);
            Log("santa toggle -> %d", g_santa ? 1 : 0);
            return 0;
        }
        if (PtInRect(&g_pHit[6], p)) {
            g_gameMode = !g_gameMode;
            SaveConfig();
            DrawPanel();
            RECT r; GetWindowRect(h, &r); PushPanel(r.left, r.top);
            Log("game mode -> %d", g_gameMode ? 1 : 0);
            return 0;
        }
        if (PtInRect(&g_pHit[7], p)) {
            g_autoStart = !g_autoStart;
            SaveConfig();
            ApplyAutoStart();
            DrawPanel();
            RECT r; GetWindowRect(h, &r); PushPanel(r.left, r.top);
            Log("autostart -> %d", g_autoStart ? 1 : 0);
            return 0;
        }
        return 0;
    }
    case WM_TIMER:
        if (w == 1) {
            KillTimer(h, 1);
            g_resetFlash = 0;
            DrawPanel();
            RECT r; GetWindowRect(h, &r); PushPanel(r.left, r.top);
        }
        return 0;
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) { ClosePanel(); return 0; }
        break;
    case WM_ACTIVATE:
        if (LOWORD(w) == WA_INACTIVE) ClosePanel();
        return 0;
    case WM_NCHITTEST: {
        POINT p; GetCursorPos(&p);
        RECT r; GetWindowRect(h, &r);
        int px = p.x - r.left, py = p.y - r.top;
        if (px >= 0 && py >= 0 && px < g_pW && py < g_pH) {
            unsigned char* d = (unsigned char*)g_pBits;
            if (d && d[((size_t)py * g_pW + px) * 4 + 3] > 60) return py < PDIP(52) ? HTCAPTION : HTCLIENT;
        }
        return HTTRANSPARENT;
    }
    }
    return DefWindowProcW(h, m, w, l);
}

// ---------------------------------------------------------------------------
// 单朵花选择器：右键某一朵花弹出，8 张小卡片给它单独选样子
// ---------------------------------------------------------------------------
static HWND g_fpWin = nullptr;          // 选择器窗口
static HDC  g_fpDC = nullptr;
static HBITMAP g_fpDib = nullptr, g_fpOld = nullptr;
static void* g_fpBits = nullptr;
static int  g_fpW = 0, g_fpH = 0;
static bool g_fpOpen = false;
static int  g_fpHover = -1;             // 0..7 卡片；8 = 关闭；9 = 拔掉
// 花格子 + 末尾两个按钮（拔掉 / 关闭）
static RECT g_fpHit[kFlowerCount + 2];
static int  g_fpIdx = -1;               // 正在改的是第几朵花
static HWND g_fpHost = nullptr;         // 这块园子挂在哪扇窗口
static int  g_fpCurSp = 0;              // 这朵花现在的物种（用来高亮）
static int  g_fpMode = 0;               // 0 = 换这一朵的样子；1 = 在这里种一朵
static double g_fpNewU = 0.0;           // 种植模式下：种在窗口宽度的哪个比例位置
static bool g_fpWarn = false;           // 种植失败（这块草坪满了）时把提示改成警示
static std::vector<Bitmap> g_fpThumb;   // 8 张缩略图

// 光标底下的那朵花（屏幕坐标）→ 花的下标，-1 = 没点在花上
static int PlantHitScreen(int px, int py) {
    if (!g_gardenHost) return -1;
    Garden* g = FindGarden(g_gardenHost);
    if (!g) return -1;
    int bottom = g_gardenTopY - (int)(1 * g_dpi / 96.0);
    for (int i = (int)g->plants.size() - 1; i >= 0; --i) {
        PlantInst& p = g->plants[i];
        int idx = p.sp * 3 + p.stage;
        if (idx < 0 || idx >= (int)g_plantArt.size()) continue;
        Bitmap& b = (p.water < 0.15) ? g_plantArt[idx].w : g_plantArt[idx].s;
        if (b.w <= 0) continue;
        int cx = g_gX0 + g_leftPad + (int)(p.u * g_bandW);
        int left = cx - b.w / 2;
        int top = bottom - b.h + (int)p.yJit;
        int lx = px - left, ly = py - top;
        // 风摆会把花头左右晃几像素：取 ±4px 的九个采样点，点在叶尖上也认
        for (int dy = -4; dy <= 4; dy += 4)
            for (int dx = -4; dx <= 4; dx += 4) {
                int tx = lx + dx, ty = ly + dy;
                if (tx < 0 || ty < 0 || tx >= b.w || ty >= b.h) continue;
                if (b.px[((size_t)ty * b.w + tx) * 4 + 3] > 24) return i;
            }
    }
    return -1;
}

// 光标是不是压在草坪（草皮那十来个像素）上——空格子也要能右键种花。
// 只有草叶是不透明的，草坪上方那片空气 DWM 本来就不让点，所以只认这一条窄带
static bool GardenLawnHit(int px, int py) {
    if (!g_garden || !g_gardenVisible || !g_gardenTopY) return false;
    RECT r; GetWindowRect(g_garden, &r);
    if (px < r.left + 2 || px >= r.right - 2) return false;
    if (py < r.top || py > r.bottom) return false;
    return py >= r.bottom - (int)(kLawnHitDip * g_dpi / 96.0);
}

// 预乘 alpha 的缩略图直接叠到 32 位 DIB 上（底下已经是不透明的一块）
static void BlendToBits(unsigned char* dst, int dw, int dh, int dx, int dy, const Bitmap& src) {
    for (int y = 0; y < src.h; ++y) {
        int ty = dy + y;
        if (ty < 0 || ty >= dh) continue;
        for (int x = 0; x < src.w; ++x) {
            int tx = dx + x;
            if (tx < 0 || tx >= dw) continue;
            const unsigned char* s = &src.px[((size_t)y * src.w + x) * 4];
            int a = s[3];
            if (a <= 0) continue;
            unsigned char* d = dst + ((size_t)ty * dw + tx) * 4;
            for (int c = 0; c < 3; ++c) {
                int v = s[c] + (int)d[c] * (255 - a) / 255;
                d[c] = (unsigned char)(v > 255 ? 255 : v);
            }
        }
    }
}

static void BuildFlowerThumbs() {
    g_fpThumb.assign(kFlowerCount, Bitmap());
    int box = PDIP(50);
    for (int s = 0; s < kFlowerCount; ++s) {
        Bitmap& r = g_plantArt[s * 3 + 2].raw;      // 用盛开那一张
        if (r.w <= 0) continue;
        double k = std::min((double)box / (double)r.h, (double)box / (double)r.w);
        g_fpThumb[s] = ResizeBilinear(r, k);
    }
}

static void FlowerPickerLayout(int W, int H) {
    const int cols = 5;
    int cw = PDIP(64), ch = PDIP(78), gx = PDIP(6), gy = PDIP(8);
    int y0 = PDIP(54);
    for (int i = 0; i < kFlowerCount; ++i) {
        int c = i % cols, r = i / cols;
        int rowN = std::min(kFlowerCount - r * cols, cols);              // 这一排实际有几个
        int rowX = (W - (cw * rowN + gx * (rowN - 1))) / 2;              // 不满一排的居中
        int l = rowX + c * (cw + gx), t = y0 + r * (ch + gy);
        g_fpHit[i] = RECT{ l, t, l + cw, t + ch };
    }
    g_fpHit[kFlowerCount + 1] = RECT{ W - PDIP(78), H - PDIP(34), W - PDIP(16), H - PDIP(10) };
    g_fpHit[kFlowerCount + 0] = RECT{ PDIP(16), H - PDIP(34), PDIP(16) + PDIP(58), H - PDIP(10) };
}

static void DrawFlowerPicker() {
    int W = g_fpW, H = g_fpH;
    if (!g_fpBits) return;
    memset(g_fpBits, 0, (size_t)W * H * 4);

    RR(g_fpDC, RECT{ 0, 0, W, H }, PDIP(16), C_PAPER, C_LINE, 1);
    {
        RECT band = { PDIP(6), PDIP(6), W - PDIP(6), PDIP(44) };
        RR(g_fpDC, band, PDIP(12), RGB(0xF7, 0xE9, 0xC6), RGB(0xE3, 0xCD, 0xA2), 1);
    }
    SetBkMode(g_fpDC, TRANSPARENT);

    HFONT ft = MakeFont(PDIP(16), true);
    HGDIOBJ of = SelectObject(g_fpDC, ft);
    SetTextColor(g_fpDC, C_INK);
    RECT tr = { PDIP(20), PDIP(11), W - PDIP(46), PDIP(38) };
    DrawTextW(g_fpDC, g_fpMode ? L"在这里种一朵" : L"这一朵，换成…", -1, &tr,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(g_fpDC, of); DeleteObject(ft);
    DrawSprout(g_fpDC, W - PDIP(30), PDIP(18), PDIP(5));

    unsigned char* bits = (unsigned char*)g_fpBits;
    for (int s = 0; s < kFlowerCount; ++s) {
        RECT c = g_fpHit[s];
        bool cur = (g_fpMode == 0 && s == g_fpCurSp);
        bool hot = (g_fpHover == s);
        RR(g_fpDC, c, PDIP(10),
           cur ? RGB(0xD5, 0xEF, 0xDF) : (hot ? RGB(0xFF, 0xF1, 0xD6) : C_PAPER2),
           cur ? C_MINTDK : RGB(0xDD, 0xC9, 0xAB), cur ? 2 : 1);
        Bitmap& th = g_fpThumb[s];
        if (th.w > 0) {
            int bx = c.left + ((c.right - c.left) - th.w) / 2;
            int by = c.top + PDIP(4) + (PDIP(50) - th.h) / 2;
            BlendToBits(bits, W, H, bx, by, th);
        }
        RECT nr = { c.left, c.bottom - PDIP(22), c.right, c.bottom - PDIP(3) };
        HFONT f = MakeFont(PDIP(12), cur);
        HGDIOBJ o = SelectObject(g_fpDC, f);
        SetTextColor(g_fpDC, cur ? C_MINTDK : C_INK2);
        DrawTextW(g_fpDC, kFlowerName[s], -1, &nr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(g_fpDC, o); DeleteObject(f);
    }

    HFONT fs = MakeFont(PDIP(11), false);
    HGDIOBJ oh = SelectObject(g_fpDC, fs);
    SetTextColor(g_fpDC, C_INK2);
    RECT hint = { PDIP(18), H - PDIP(34), W - PDIP(88), H - PDIP(10) };
    if (g_fpMode) {
        Garden* g0 = g_gardenHost ? FindGarden(g_gardenHost) : nullptr;
        int now = g0 ? (int)g0->plants.size() : 0;
        int cap = PlanMaxCount();
        WCHAR t[64];
        if (g_fpWarn) {
            _snwprintf(t, 64, L"这块草坪挤满了 · 先拔一朵");
        } else {
            _snwprintf(t, 64, L"这一排 %d 朵 · 最多 %d 朵", now, cap);
        }
        DrawTextW(g_fpDC, t, -1, &hint, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    } else {
        hint.left = PDIP(84);
        DrawTextW(g_fpDC, L"右键草坪可在空处种一朵", -1, &hint, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }
    SelectObject(g_fpDC, oh); DeleteObject(fs);
    if (g_fpMode == 0) Pill(g_fpDC, g_fpHit[kFlowerCount], L"拔掉", false, g_fpHover == kFlowerCount);
    Pill(g_fpDC, g_fpHit[kFlowerCount + 1], L"关闭", false, g_fpHover == kFlowerCount + 1);

    // 圆角外裁掉：4x 超采样算 alpha，边缘平滑
    unsigned char* px = (unsigned char*)g_fpBits;
    double rad = PDIP(16), ex = rad, ey = rad;
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            unsigned char* p = px + ((size_t)y * W + x) * 4;
            double cx = x + 0.5, cy = y + 0.5;
            double dx = 0, dy = 0;
            if (cx < ex) dx = ex - cx; else if (cx > W - ex) dx = cx - (W - ex);
            if (cy < ey) dy = ey - cy; else if (cy > H - ey) dy = cy - (H - ey);
            unsigned a;
            if (dx <= 0 && dy <= 0) {
                a = 255;
            } else {
                int cov = 0;
                for (int sy = 0; sy < 2; ++sy)
                    for (int sx = 0; sx < 2; ++sx) {
                        double px2 = x + (sx + 0.5) / 2.0, py2 = y + (sy + 0.5) / 2.0;
                        double ddx = 0, ddy = 0;
                        if (px2 < ex) ddx = ex - px2; else if (px2 > W - ex) ddx = px2 - (W - ex);
                        if (py2 < ey) ddy = ey - py2; else if (py2 > H - ey) ddy = py2 - (H - ey);
                        if (ddx * ddx + ddy * ddy <= rad * rad) ++cov;
                    }
                a = (unsigned)(255 * cov / 4);
            }
            p[3] = (unsigned char)a;
            p[0] = (unsigned char)(p[0] * a / 255);
            p[1] = (unsigned char)(p[1] * a / 255);
            p[2] = (unsigned char)(p[2] * a / 255);
        }
    }
}

static void PushFlowerPicker(int x, int y) {
    POINT d = { x, y };
    SIZE s = { g_fpW, g_fpH };
    POINT sp = { 0, 0 };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    if (!UpdateLayeredWindow(g_fpWin, g_screenDC, &d, &s, g_fpDC, &sp, 0, &bf, ULW_ALPHA))
        Log("flowerpicker ULW fail %lu", GetLastError());
}

static void CloseFlowerPicker() {
    if (!g_fpOpen) return;
    ShowWindow(g_fpWin, SW_HIDE);
    g_fpOpen = false;
    g_fpHover = -1;
}

static void ApplyFlowerPick(int sp) {
    if (sp < 0 || sp >= kFlowerCount) { CloseFlowerPicker(); return; }
    if (g_fpMode == 1) {                       // 种植模式：在这块草坪上种一朵新的
        if (!PlantNewFlower(g_fpNewU, sp)) {   // 挤满了/放不下：卡片留在原地，把提示换成警示
            g_fpWarn = true;
            DrawFlowerPicker();
            RECT r; GetWindowRect(g_fpWin, &r); PushFlowerPicker(r.left, r.top);
            return;
        }
        CloseFlowerPicker();
        return;
    }
    Garden* g = (g_fpHost && IsWindow(g_fpHost)) ? FindGarden(g_fpHost) : nullptr;
    if (g && g_fpIdx >= 0 && g_fpIdx < (int)g->plants.size()) {
        PlantInst& p = g->plants[g_fpIdx];
        p.sp = sp;
        p.pop = 1.0;                     // 换完弹一下
        if (g_planMode) {                // 自己种的花圃：改计划里对应的那一朵
            int pi = PlanIndexOf(p.u);
            if (pi >= 0) g_flowerPlan[pi].sp = sp;
        } else if (g_fpIdx < 12) {
            g_pickSlots[g_fpIdx] = sp;
        }
        SaveConfig();
        Log("flower pick idx=%d sp=%d plan=%d", g_fpIdx, sp, g_planMode ? 1 : 0);
    }
    CloseFlowerPicker();
}

static void OpenFlowerPicker(int idx, int sx, int sy) {
    if (!g_fpWin) return;
    Garden* g = g_gardenHost ? FindGarden(g_gardenHost) : nullptr;
    if (!g || idx < 0 || idx >= (int)g->plants.size()) return;
    g_fpMode = 0;
    g_fpIdx = idx;
    g_fpHost = g_gardenHost;
    g_fpCurSp = g->plants[idx].sp;
    g_fpHover = -1;
    g_fpWarn = false;

    g_fpW = PDIP(360); g_fpH = PDIP(358);
    if (g_fpDib) { if (g_fpOld) SelectObject(g_fpDC, g_fpOld); DeleteObject(g_fpDib); g_fpDib = nullptr; }
    BITMAPINFO bi; ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = g_fpW;
    bi.bmiHeader.biHeight = -g_fpH;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    g_fpDib = CreateDIBSection(g_screenDC, &bi, DIB_RGB_COLORS, &g_fpBits, nullptr, 0);
    g_fpOld = (HBITMAP)SelectObject(g_fpDC, g_fpDib);

    FlowerPickerLayout(g_fpW, g_fpH);
    BuildFlowerThumbs();
    DrawFlowerPicker();

    // 弹在花的上方，上面放不下就摆到花下方
    MONITORINFO mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromPoint(POINT{ sx, sy }, MONITOR_DEFAULTTONEAREST), &mi);
    int px = sx - g_fpW / 2;
    int py = sy - g_fpH - PDIP(10);
    if (py < mi.rcWork.top + PDIP(6)) py = sy + PDIP(24);
    px = std::max((int)mi.rcWork.left + PDIP(6), std::min((int)mi.rcWork.right - g_fpW - PDIP(6), px));
    py = std::max((int)mi.rcWork.top + PDIP(6), std::min((int)mi.rcWork.bottom - g_fpH - PDIP(6), py));

    PushFlowerPicker(px, py);
    ShowWindow(g_fpWin, SW_SHOWNOACTIVATE);
    SetForegroundWindow(g_fpWin);
    g_fpOpen = true;
    Log("flower picker open idx=%d sp=%d at %d,%d", idx, g_fpCurSp, px, py);
}

// 右键草坪空地：在这块地方种一朵
static void OpenPlantPicker(double u, int sx, int sy) {
    if (!g_fpWin) return;
    ULONGLONG tOpen = GetTickCount64();
    g_fpMode = 1;
    g_fpIdx = -1;
    g_fpNewU = std::max(0.03, std::min(PlantUMaxPx(), u));
    g_fpHost = g_gardenHost;
    g_fpCurSp = -1;
    g_fpHover = -1;
    g_fpWarn = false;

    g_fpW = PDIP(360); g_fpH = PDIP(358);
    if (g_fpDib) { if (g_fpOld) SelectObject(g_fpDC, g_fpOld); DeleteObject(g_fpDib); g_fpDib = nullptr; }
    BITMAPINFO bi; ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = g_fpW;
    bi.bmiHeader.biHeight = -g_fpH;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    g_fpDib = CreateDIBSection(g_screenDC, &bi, DIB_RGB_COLORS, &g_fpBits, nullptr, 0);
    g_fpOld = (HBITMAP)SelectObject(g_fpDC, g_fpDib);

    FlowerPickerLayout(g_fpW, g_fpH);
    BuildFlowerThumbs();
    DrawFlowerPicker();

    MONITORINFO mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromPoint(POINT{ sx, sy }, MONITOR_DEFAULTTONEAREST), &mi);
    int px = sx - g_fpW / 2;
    int py = sy - g_fpH - PDIP(10);
    if (py < mi.rcWork.top + PDIP(6)) py = sy + PDIP(24);
    px = std::max((int)mi.rcWork.left + PDIP(6), std::min((int)mi.rcWork.right - g_fpW - PDIP(6), px));
    py = std::max((int)mi.rcWork.top + PDIP(6), std::min((int)mi.rcWork.bottom - g_fpH - PDIP(6), py));

    PushFlowerPicker(px, py);
    ShowWindow(g_fpWin, SW_SHOWNOACTIVATE);
    SetForegroundWindow(g_fpWin);      // 要激活：点别处 / Esc 才收得起卡片
    g_fpOpen = true;
    Log("plant picker open u=%.3f at %d,%d (%llu ms)", g_fpNewU, px, py,
        (unsigned long long)(GetTickCount64() - tOpen));
}

static LRESULT CALLBACK FlowerPickProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));   // 卡片上别把指针藏掉
        return TRUE;
    case WM_MOUSEMOVE: {
        if (!g_fpOpen) return 0;
        POINT p = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        int hv = -1;
        int nz = (g_fpMode == 0) ? (kFlowerCount + 2) : (kFlowerCount + 1);
        for (int i = 0; i < nz; ++i) if (PtInRect(&g_fpHit[i], p)) { hv = i; break; }
        if (hv != g_fpHover) {
            g_fpHover = hv;
            DrawFlowerPicker();
            RECT r; GetWindowRect(h, &r); PushFlowerPicker(r.left, r.top);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        POINT p = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        for (int i = 0; i < kFlowerCount; ++i)
            if (PtInRect(&g_fpHit[i], p)) { ApplyFlowerPick(i); return 0; }
        if (g_fpMode == 0 && PtInRect(&g_fpHit[kFlowerCount], p)) {
            RemoveFlowerAt(g_fpIdx);
            CloseFlowerPicker();
            return 0;
        }
        if (PtInRect(&g_fpHit[kFlowerCount + 1], p)) { CloseFlowerPicker(); return 0; }
        return 0;
    }
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) { CloseFlowerPicker(); return 0; }
        break;
    case WM_ACTIVATE:
        if (LOWORD(w) == WA_INACTIVE) CloseFlowerPicker();
        return 0;
    case WM_NCHITTEST: {
        POINT p; GetCursorPos(&p);
        RECT r; GetWindowRect(h, &r);
        int px = p.x - r.left, py = p.y - r.top;
        if (px >= 0 && py >= 0 && px < g_fpW && py < g_fpH) {
            unsigned char* d = (unsigned char*)g_fpBits;
            if (d && d[((size_t)py * g_fpW + px) * 4 + 3] > 60) return HTCLIENT;
        }
        return HTTRANSPARENT;
    }
    }
    return DefWindowProcW(h, m, w, l);
}

// ---------------------------------------------------------------------------
// 托盘 / 热键
// ---------------------------------------------------------------------------
static void AddTrayIcon() {
    NOTIFYICONDATAW nid; ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_msg;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAYICON;
    nid.hIcon = LoadIconW(g_hInst, MAKEINTRESOURCEW(1));
    if (!nid.hIcon) nid.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512) /* IDI_APPLICATION */);
    lstrcpynW(nid.szTip, L"窗口园丁（Ctrl+Alt+P 暂停 / Ctrl+Alt+Q 退出）", 128);
    {   // 悬停提示带上版本号：更新完一眼能确认是不是新版
        WCHAR wv[16]; Utf8ToW(kAppVer, wv, 16);
        _snwprintf(nid.szTip, 128, L"窗口园丁 v%s（Ctrl+Alt+P 暂停 / Ctrl+Alt+Q 退出）", wv);
        nid.szTip[127] = 0;
    }
    if (Shell_NotifyIconW(NIM_ADD, &nid)) g_trayAdded = true;
}

static void RemoveTrayIcon() {
    if (!g_trayAdded) return;
    NOTIFYICONDATAW nid; ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_msg;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    g_trayAdded = false;
}

// 调试专用：Ctrl+Alt+1 / Ctrl+Alt+2 把猫丢到桌面左/右侧，立刻走回窗口爬上去
// （正式版 g_debug=false，这两个热键连注册都不做）
static void DebugForceHome(int fromLeft) {
    HWND t = PickTarget();
    if (!t) { Log("dbg force home: no target"); return; }
    RECT hr; GetVisualRect(t, &hr);
    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    g_dragging = false; g_dropFalling = false; g_climbUp = false; g_walkHome = false;
    g_thrown = false; g_rotSettle = false; g_rotMode = false; g_rotAng = 0.0; g_rotOmega = 0.0;
    g_target = nullptr; SetStayWin(t);
    g_edgeY = wa.bottom;
    g_edgeX0 = wa.left + 40; g_edgeX1 = wa.right - 40;
    double x = (fromLeft == 1) ? (double)hr.left - 170.0 : (double)hr.right + 170.0;
    if (fromLeft == 2) x = (double)hr.right - 170.0;      // 2 = 站在窗口正下方偏右（复现"爬到窗口里面"）
    if (x < wa.left + 45) x = wa.left + 45;
    if (x > wa.right - 45) x = wa.right - 45;
    g_x = x;
    EnterState(A_IDLE);
    g_goHomeAt = GetTickCount64();
    Log("dbg force home from %s x=%.0f win=%p rect=%d,%d-%d,%d",
        fromLeft ? "left" : "right", g_x, (void*)t, (int)hr.left, (int)hr.top, (int)hr.right, (int)hr.bottom);
}

// 把所有分层窗口（猫、草坪、面板、选择器、蝴蝶）先藏掉。退出/注销时用。
static void HideAllLayers() {
    HWND hs[] = { g_sprite, g_garden, g_panel, g_fpWin };
    for (HWND h : hs) if (h) ShowWindow(h, SW_HIDE);
    for (auto& b : g_rbs) if (b.hwnd) ShowWindow(b.hwnd, SW_HIDE);
}

static LRESULT CALLBACK MsgProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_HOTKEY:
        if (w == 1) { g_paused = !g_paused; }
        if (w == 2) { DestroyWindow(h); }
        if (w == 3) { DebugForceHome(1); }
        if (w == 4) { DebugForceHome(0); }
        if (w == 5) { DebugForceHome(2); }
        if (w == 6) {                                  // 挨个演一遍三套浇水（纯看动作，不接花园）
            static int kk = 0;
            kk = (kk + 1) % 3;
            EnterState(kk == 1 ? A_TCAN : (kk == 2 ? A_PEE : A_WATER));
            Log("dbg water kind=%d", kk);
        }
        if (w == 7) {                                  // 调试：假装已下好新版，退出时走真实的替换流程（测更新用）
            UpdSimulateReady();
        }
        if (w == 8) {                                  // 调试：把内存里的花单清空（模拟"内存丢花单"），测补读磁盘
            g_flowerPlan.clear();
            g_planMode = false;
            Log("dbg plan cleared in memory");
        }
        if (w == 9) {                                  // 调试：直接拔第 7 朵，测"拔一朵只掉一朵"
            RemoveFlowerAt(6);
        }
        return 0;
    case WM_TRAYICON:
        if (LOWORD(l) == WM_RBUTTONUP) {
            HMENU menu = CreatePopupMenu();
            HMENU dens = CreatePopupMenu();
            AppendMenuW(dens, MF_STRING, 3, L"稀疏");
            AppendMenuW(dens, MF_STRING, 4, L"标准");
            AppendMenuW(dens, MF_STRING, 5, L"茂密");
            CheckMenuRadioItem(dens, 3, 5, 3 + g_density, MF_BYCOMMAND);
            AppendMenuW(menu, MF_STRING, 1, g_paused ? L"恢复" : L"暂停");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_POPUP, (UINT_PTR)dens, L"植物密度");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, 2, L"退出");
            POINT p; GetCursorPos(&p);
            SetForegroundWindow(h);
            UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, h, nullptr);
            DestroyMenu(menu);
            if (cmd == 1) g_paused = !g_paused;
            if (cmd == 2) DestroyWindow(h);
            if (cmd >= 3 && cmd <= 5) { g_density = (int)cmd - 3; g_forceLayout = true; }
        }
        return 0;
    case WM_TIMER:
        if (w == 1) Tick();
        return 0;
    case WM_DESTROY:
        RemoveTrayIcon();
        KillTimer(h, 1);
        PostQuitMessage(0);
        return 0;
    case WM_QUERYENDSESSION:                  // 关机/注销：先把猫藏起来再让系统继续
        HideAllLayers();
        return TRUE;
    case WM_ENDSESSION:
        if (w) HideAllLayers();
        return 0;
    case WM_DISPLAYCHANGE:                    // 换分辨率 / 插拔显示器：屏幕 DC 可能失效，重拿一份
        ResetScreenDC();
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// 角色窗口过程：只在"猫身上"拦截鼠标，透明像素继续穿透给下层窗口
static LRESULT CALLBACK SpriteProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SETCURSOR:
        // 猫身上也钉箭头：窗口类没光标，指到不透明像素上系统会把指针藏掉
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        return TRUE;
    case WM_NCHITTEST: {
        POINT p; GetCursorPos(&p);
        int sx, sy, sw, sh;
        ComputePosition(&sx, &sy, &sw, &sh);
        Bitmap& b = CurrentBitmap();
        int px = p.x - sx, py = p.y - sy;
        bool on = (px >= 0 && py >= 0 && px < b.w && py < b.h)
                  && (b.px[((size_t)py * b.w + px) * 4 + 3] > 24);
        if (g_debug) {
            static int lastOn = -1;
            if ((int)on != lastOn) Log("sprite nchit %d,%d box=%d,%d %dx%d rel=%d,%d on=%d", p.x, p.y, sx, sy, b.w, b.h, px, py, (int)on);
            lastOn = (int)on;
        }
        if (on) return HTCLIENT;
        return HTTRANSPARENT;
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_RBUTTONDOWN:
        return 0;
    case WM_RBUTTONUP: {
        POINT p; GetCursorPos(&p);
        bool on = CursorOnCat(p.x, p.y);
        Log("rbutton at %d,%d onCat=%d", p.x, p.y, (int)on);
        if (on) OpenPanel();
        return 0;
    }
    case WM_LBUTTONDOWN:
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// 植物层窗口：平时鼠标完全穿透；只有"右键按下的那一刻"点在花上才接管，
// 这样右键能选中某一朵花，左键点花照样穿透给下面的窗口（不会挡住拖窗口）
static LRESULT CALLBACK GardenProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SETCURSOR:
        // 窗口类没设光标时，DefWindowProc 在这里 SetCursor(NULL)——鼠标一进草坪
        // 指针就被系统藏起来（用户看到的就是"鼠标变成一个洞"）。显式钉一个箭头。
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        return TRUE;
    case WM_NCHITTEST: {
        // 蝴蝶那几扇小窗用的是同一个窗口类：它们永远穿透，只有主花园条接管有花瓣的位置
        if (h != g_garden) return HTTRANSPARENT;
        // 只接管"花瓣/叶子这些不透明像素"，其余位置继续穿透（草坪、空隙都不挡鼠标）
        POINT p; GetCursorPos(&p);
        int pi = PlantHitScreen(p.x, p.y);
        if (pi >= 0) {
            static int lastPi = -1;
            if (g_debug && pi != lastPi) Log("garden nchit %d,%d -> plant %d", p.x, p.y, pi);
            lastPi = pi;
            return HTCLIENT;
        }
        if (GardenLawnHit(p.x, p.y)) return HTCLIENT;   // 草皮上空着的地方：留给"右键种花"
        return HTTRANSPARENT;
    }
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_LBUTTONDOWN: if (h != g_garden) return 0; if (g_debug) Log("garden lbdown"); return 0;
    case WM_RBUTTONDOWN: if (h != g_garden) return 0; if (g_debug) Log("garden rbdown"); return 0;
    case WM_RBUTTONUP: {
        if (h != g_garden) return 0;
        POINT p; GetCursorPos(&p);
        if (g_debug) Log("garden rbup %d,%d", p.x, p.y);
        int idx = PlantHitScreen(p.x, p.y);
        if (idx >= 0) { OpenFlowerPicker(idx, p.x, p.y); return 0; }
        // 点在草坪空地上：在这块地方种一朵（位置存成"占园子宽度的比例"）
        if (GardenLawnHit(p.x, p.y)) {
            double u = ((double)p.x - (double)(g_gX0 + g_leftPad)) / (double)std::max(1, g_bandW);
            OpenPlantPicker(u, p.x, p.y);
        }
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// 自动更新（GitHub Releases）
//   启动 2.5 秒后静默查一次最新 Release；比当前版本新，就把资产里的 exe 下到
//   %TEMP%\yd_new.exe，托盘提示一句「退出后自动换新」；真正替换放在退出时做——
//   Windows 只锁"正在运行的那个文件"，等进程收完摊再改名换件，下次打开就是新版。
//   没网 / 连不上 GitHub / 版本一样：什么都不做，不弹窗、不打扰。
//   存档在 %APPDATA%\窗口园丁\config.ini，在 exe 之外，换新版不动用户的花圃和尺寸。
// ---------------------------------------------------------------------------
static const WCHAR* kUpdHost = L"api.github.com";
static const WCHAR* kUpdPath = L"/repos/buyicxp/window-gardener/releases/latest";

static WCHAR g_updNew[MAX_PATH] = { 0 };              // 下好的新版 exe
static volatile LONG g_updReady = 0;                  // 1 = 下载并校验完成，退出时可以换
static volatile LONG g_updStop = 0;
static WCHAR g_oldBuild[MAX_PATH] = { 0 };            // 上一次更新留下的 .old，新版跑 60 秒再删
static ULONGLONG g_oldBuildDelAt = 0;

// "v1.1.0" -> 1,1,0；非数字段当 0
static void VerParse(const char* s, int v[3]) {
    v[0] = v[1] = v[2] = 0;
    int i = 0;
    while (s[i] && (s[i] < '0' || s[i] > '9')) ++i;
    for (int k = 0; k < 3 && s[i]; ++k) {
        while (s[i] >= '0' && s[i] <= '9') { v[k] = v[k] * 10 + (s[i] - '0'); ++i; }
        if (s[i] == '.') ++i; else break;
    }
}

static int VerCmp(const int a[3], const int b[3]) {
    for (int i = 0; i < 3; ++i) if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

// 从 GitHub 的 JSON 里抠一个 "key":"value"
static bool JsonStr(const std::string& s, const char* key, std::string& out) {
    std::string pat = std::string("\"") + key + "\"";
    size_t p = s.find(pat);
    if (p == std::string::npos) return false;
    p = s.find(':', p + pat.size());
    if (p == std::string::npos) return false;
    p = s.find('"', p);
    if (p == std::string::npos) return false;
    size_t e = s.find('"', p + 1);
    if (e == std::string::npos) return false;
    out = s.substr(p + 1, e - p - 1);
    return true;
}

// 资产里的 exe 下载地址（文件名带版本号，所以不能写死固定 URL）
static bool JsonExeUrl(const std::string& s, std::string& out) {
    size_t p = 0;
    while ((p = s.find("\"browser_download_url\"", p)) != std::string::npos) {
        size_t c = s.find(':', p);
        if (c == std::string::npos) return false;
        size_t a = s.find('"', c);
        if (a == std::string::npos) return false;
        size_t b = s.find('"', a + 1);
        if (b == std::string::npos) return false;
        std::string u = s.substr(a + 1, b - a - 1);
        if (u.size() > 4 && u.compare(u.size() - 4, 4, ".exe") == 0) { out = u; return true; }
        p = b;
    }
    return false;
}

// URL 里万一有中文/空格，转成 %XX（已经是 %XX 的不再重复转）
static std::string UrlEsc(const std::string& s) {
    static const char* hx = "0123456789ABCDEF";
    std::string r;
    for (unsigned char c : s) {
        if (c >= 0x80 || c == ' ' || c == '"' || c == '|') { r += '%'; r += hx[c >> 4]; r += hx[c & 15]; }
        else r += (char)c;
    }
    return r;
}

static void Utf8ToW(const std::string& s, WCHAR* out, int n) {
    out[0] = 0;
    if (n < 2) return;
    int k = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), out, n - 1);
    out[k > 0 ? k : 0] = 0;
}

// HTTPS GET（WinHTTP，走系统 TLS，Win10/11 默认就是 TLS1.2；不跟随 http 降级）
static bool HttpGet(const WCHAR* host, const WCHAR* path, std::vector<unsigned char>& out,
                    const WCHAR* hdr, size_t maxBytes) {
    out.clear();
    HINTERNET hs = WinHttpOpen(L"window-gardener/updater", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hs) return false;
    WinHttpSetTimeouts(hs, 4000, 4000, 6000, 8000);
    DWORD proto = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    WinHttpSetOption(hs, WINHTTP_OPTION_SECURE_PROTOCOLS, &proto, sizeof(proto));

    bool ok = false;
    HINTERNET hc = WinHttpConnect(hs, host, 443, 0);
    if (hc) {
        HINTERNET hr = WinHttpOpenRequest(hc, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                          WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (hr) {
            DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;   // Release 资产会 302 到 CDN，必须跟
            WinHttpSetOption(hr, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));
            if (hdr) WinHttpAddRequestHeaders(hr, hdr, (ULONG)-1, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
            if (WinHttpSendRequest(hr, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                   WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(hr, nullptr)) {
                DWORD code = 0, len = sizeof(code);
                WinHttpQueryHeaders(hr, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &code, &len, WINHTTP_NO_HEADER_INDEX);
                if (code == 200) {
                    ok = true;
                    DWORD avail = 0;
                    while (WinHttpQueryDataAvailable(hr, &avail) && avail > 0) {
                        size_t base = out.size();
                        out.resize(base + avail);
                        DWORD got = 0;
                        if (!WinHttpReadData(hr, out.data() + base, avail, &got)) { out.resize(base); ok = false; break; }
                        out.resize(base + got);
                        if (got == 0) break;
                        if (out.size() > maxBytes) { ok = false; break; }
                    }
                }
                Log("upd: http %lu %s", (unsigned long)code, ok ? "ok" : "fail");
            }
            WinHttpCloseHandle(hr);
        }
        WinHttpCloseHandle(hc);
    }
    WinHttpCloseHandle(hs);
    return ok && !out.empty();
}

static bool SaveExe(const WCHAR* path, const std::vector<unsigned char>& b) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    size_t off = 0;
    while (off < b.size()) {
        DWORD chunk = (DWORD)((b.size() - off) > (1u << 20) ? (1u << 20) : (b.size() - off));
        DWORD wrote = 0;
        if (!WriteFile(h, b.data() + off, chunk, &wrote, nullptr) || wrote != chunk) { ok = false; break; }
        off += wrote;
    }
    CloseHandle(h);
    if (!ok) DeleteFileW(path);
    return ok;
}

static void TrayBalloon(const WCHAR* title, const WCHAR* text) {
    if (!g_trayAdded) return;
    NOTIFYICONDATAW nid; ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_msg;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    lstrcpynW(nid.szInfoTitle, title, 64);
    lstrcpynW(nid.szInfo, text, 256);
    nid.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

static DWORD WINAPI UpdaterThread(LPVOID) {
    Sleep(2500);                       // 先让程序把素材/窗口都起好，别跟开机抢 IO
    if (g_updStop) return 0;

    std::vector<unsigned char> json;
    if (!HttpGet(kUpdHost, kUpdPath, json,
                 L"Accept: application/vnd.github+json\r\nUser-Agent: window-gardener-updater\r\n",
                 1u << 20)) {
        Log("upd: check failed（离线或连不上 GitHub，忽略）");
        return 0;
    }
    std::string js((const char*)json.data(), json.size());
    std::string tag;
    if (!JsonStr(js, "tag_name", tag)) { Log("upd: no tag_name"); return 0; }

    int lv[3], cv[3];
    VerParse(tag.c_str(), lv);
    VerParse(kAppVer, cv);
    Log("upd: latest=%s cur=%s", tag.c_str(), kAppVer);
    if (VerCmp(lv, cv) <= 0) { Log("upd: already newest"); return 0; }

    std::string url;
    if (!JsonExeUrl(js, url)) { Log("upd: no exe asset"); return 0; }
    const std::string sche = "https://";
    if (url.compare(0, sche.size(), sche) != 0) { Log("upd: asset url not https"); return 0; }
    std::string rest = url.substr(sche.size());
    size_t sl = rest.find('/');
    if (sl == std::string::npos) { Log("upd: asset url malformed"); return 0; }
    WCHAR wHost[128], wPath[1024];
    Utf8ToW(rest.substr(0, sl), wHost, 128);
    Utf8ToW(UrlEsc(rest.substr(sl)), wPath, 1024);
    Log("upd: downloading %s", url.c_str());

    std::vector<unsigned char> body;
    if (!HttpGet(wHost, wPath, body, L"User-Agent: window-gardener-updater\r\n", 80u << 20)) {
        Log("upd: download failed");
        return 0;
    }
    if (body.size() < (3u << 20) || body[0] != 'M' || body[1] != 'Z') {
        Log("upd: downloaded file looks broken (%llu bytes)", (unsigned long long)body.size());
        return 0;
    }

    WCHAR tmp[MAX_PATH]; tmp[0] = 0;
    GetTempPathW(MAX_PATH, tmp);
    lstrcatW(tmp, L"yd_new.exe");
    if (!SaveExe(tmp, body)) { Log("upd: write temp failed"); return 0; }

    lstrcpyW(g_updNew, tmp);
    InterlockedExchange(&g_updReady, 1);
    Log("upd: ready %s %llu bytes (replace on exit)", tag.c_str(), (unsigned long long)body.size());

    WCHAR wTag[40];
    Utf8ToW(tag, wTag, 40);
    WCHAR note[160];
    _snwprintf(note, 160, L"新版本 %s 已自动下好，退出桌宠后自动换新，下次打开就是新版。", wTag);
    note[159] = 0;
    TrayBalloon(L"窗口园丁有新版本", note);
    return 0;
}

// 改名失败时的兜底：让 PowerShell 等本进程真正退出后再复制覆盖
static void SpawnReplaceHelper(const WCHAR* self, const WCHAR* newPath) {
    WCHAR cmd[1024];
    _snwprintf(cmd, 1024,
        L"powershell.exe -NoProfile -NonInteractive -WindowStyle Hidden -Command \""
        L"Start-Sleep -Milliseconds 2500; Copy-Item -LiteralPath '%s' -Destination '%s' -Force; "
        L"Remove-Item -LiteralPath '%s' -Force\"", newPath, self, newPath);
    cmd[1023] = 0;
    STARTUPINFOW si; ZeroMemory(&si, sizeof(si));
    si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi; ZeroMemory(&pi, sizeof(pi));
    if (CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        Log("upd: helper spawned");
    } else {
        Log("upd: helper failed %lu", (unsigned long)GetLastError());
    }
}

// 退出时调用。自己的 exe 此刻被 Windows 锁着（删/覆盖会被拒），但"改名"是允许的：
// 先把自己改成 xxx.exe.old，再把新版搬回原路径，下次启动就是新 exe。
// 旧文件先留着，新版正常跑满 60 秒才删——万一新版有问题，用户手里还有可回退的旧程序。
static void ApplyPendingUpdate() {
    if (InterlockedCompareExchange(&g_updReady, 0, 0) == 0) return;
    if (GetFileAttributesW(g_updNew) == INVALID_FILE_ATTRIBUTES) return;
    WCHAR self[MAX_PATH]; self[0] = 0;
    if (!GetModuleFileNameW(nullptr, self, MAX_PATH)) return;
    WCHAR old[MAX_PATH];
    _snwprintf(old, MAX_PATH, L"%s.old", self);
    old[MAX_PATH - 1] = 0;
    DeleteFileW(old);
    if (MoveFileW(self, old)) {
        if (MoveFileExW(g_updNew, self, MOVEFILE_REPLACE_EXISTING)) {
            Log("upd: swapped in place, next launch = new build");
        } else {
            MoveFileW(old, self);
            Log("upd: swap failed %lu (kept old build)", (unsigned long)GetLastError());
        }
    } else {
        Log("upd: rename self failed %lu -> helper", (unsigned long)GetLastError());
        SpawnReplaceHelper(self, g_updNew);
    }
}

// 上一次更新留下的 .old：新版先跑一分钟再删，留一点回退窗口
static void CleanupOldBuild() {
    WCHAR self[MAX_PATH]; self[0] = 0;
    if (!GetModuleFileNameW(nullptr, self, MAX_PATH)) return;
    _snwprintf(g_oldBuild, MAX_PATH, L"%s.old", self);
    g_oldBuild[MAX_PATH - 1] = 0;
    if (GetFileAttributesW(g_oldBuild) == INVALID_FILE_ATTRIBUTES) { g_oldBuild[0] = 0; return; }
    g_oldBuildDelAt = GetTickCount64() + 60000;
    Log("upd: old build kept for 60s");
}

static void TickCleanupOldBuild(ULONGLONG now) {
    if (!g_oldBuildDelAt || now < g_oldBuildDelAt) return;
    g_oldBuildDelAt = 0;
    if (DeleteFileW(g_oldBuild)) Log("upd: old build deleted");
    g_oldBuild[0] = 0;
}

// 调试用（Ctrl+Alt+7）：把 %TEMP%\yd_new.exe 当作"已经下好的新版"，
// 之后正常退出就会走真实的改名换件流程——不开网络也能验证更新链路
static void UpdSimulateReady() {
    WCHAR p[MAX_PATH]; p[0] = 0;
    GetTempPathW(MAX_PATH, p);
    lstrcatW(p, L"yd_new.exe");
    if (GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES) { Log("dbg upd: no yd_new.exe"); return; }
    lstrcpyW(g_updNew, p);
    InterlockedExchange(&g_updReady, 1);
    Log("dbg upd ready (simulate)");
}

// ---------------------------------------------------------------------------
// 入口
// ---------------------------------------------------------------------------
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    g_hInst = hInst;

    // 只允许一只猫：第二个实例自己退出
    CreateMutexW(nullptr, FALSE, L"YuanDingPet_SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    CleanupOldBuild();   // 上一次自动更新留下的 .old，跑够 60 秒后再删

    // DPI：优先 PerMonitorV2
    {
        HMODULE u = GetModuleHandleW(L"user32.dll");
        PFN_SetProcessDpiAwarenessContext pfn =
            (PFN_SetProcessDpiAwarenessContext)GetProcAddress(u, "SetProcessDpiAwarenessContext");
        if (pfn) pfn((DpiCtx)(-4));   // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
        else SetProcessDPIAware();
    }
    timeBeginPeriod(1);   // Win10/11 默认 15.6ms 定时器精度，Sleep/等待会被凑整 → 60fps 变成 30fps 的"卡顿"

    g_screenDC = GetDC(nullptr);
    g_memDC = CreateCompatibleDC(g_screenDC);

    PeekSantaFlag();            // 先知道要不要圣诞套装，LoadActions 解码时就一起改色
    LoadActions();
    LoadPlantArt();
    LoadBflyArt();
    g_dpi = MonitorDpi(nullptr);
    LoadConfig();               // 读用户存档的尺寸档位
    ApplyAutoStart();           // 开机自启：按存档把 HKCU 的 Run 项对齐（默认是删掉）
    ApplyScales();              // 按档位 + DPI 重建所有缩放图
    BuildFlowerThumbs();        // 趁还没有窗口，先把种花卡片的小图缩放好：
                                // 第一次右键草坪就不用现场算（省掉 ~100ms 卡顿）

    // 隐藏消息窗口（托盘 + 热键宿主）
    WNDCLASSW wc; ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = MsgProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"YuanDingMsg";
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    RegisterClassW(&wc);
    g_msg = CreateWindowExW(0, L"YuanDingMsg", L"", 0, 0, 0, 0, 0, nullptr, nullptr, hInst, nullptr);
    if (!g_msg) return 0;

    // 角色分层窗口
    WNDCLASSW sc; ZeroMemory(&sc, sizeof(sc));
    sc.lpfnWndProc = SpriteProc;
    sc.hInstance = hInst;
    sc.lpszClassName = L"YuanDingSprite";
    RegisterClassW(&sc);
    g_sprite = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"YuanDingSprite", L"", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, hInst, nullptr);
    ShowWindow(g_sprite, SW_SHOWNOACTIVATE);

    // 植物层分层窗口（窗台花园）
    WNDCLASSW gcw; ZeroMemory(&gcw, sizeof(gcw));
    gcw.lpfnWndProc = GardenProc;
    gcw.hInstance = hInst;
    gcw.lpszClassName = L"YuanDingGarden";
    RegisterClassW(&gcw);
    g_garden = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"YuanDingGarden", L"", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, hInst, nullptr);
    g_gDC = CreateCompatibleDC(g_screenDC);

    // 设置面板（右键小猫弹出）
    WNDCLASSW pc; ZeroMemory(&pc, sizeof(pc));
    pc.lpfnWndProc = PanelProc;
    pc.hInstance = hInst;
    pc.lpszClassName = L"YuanDingPanel";
    RegisterClassW(&pc);
    g_panel = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        L"YuanDingPanel", L"", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, hInst, nullptr);
    g_pDC = CreateCompatibleDC(g_screenDC);

    // 单朵花选择器（右键某一朵花弹出）
    WNDCLASSW fwc; ZeroMemory(&fwc, sizeof(fwc));
    fwc.lpfnWndProc = FlowerPickProc;
    fwc.hInstance = hInst;
    fwc.lpszClassName = L"YuanDingFlowerPick";
    RegisterClassW(&fwc);
    g_fpWin = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        L"YuanDingFlowerPick", L"", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, hInst, nullptr);
    g_fpDC = CreateCompatibleDC(g_screenDC);

    // 初始目标
    g_target = PickTarget();
    UpdateEdge();
    g_x = g_target ? (double)((g_edgeX0 + g_edgeX1) / 2) : (double)HomeX();
    EnterState(A_IDLE);
    g_nextIdleAction = GetTickCount64() + 4000;

    AddTrayIcon();
    // 自动更新：2.5 秒后静默查一次 GitHub，有新版本就下到 %TEMP%，退出时换件（详见文件上方说明）
    HANDLE hUpd = CreateThread(nullptr, 0, UpdaterThread, nullptr, 0, nullptr);
    RegisterHotKey(g_msg, 1, MOD_CONTROL | MOD_ALT, 'P');
    RegisterHotKey(g_msg, 2, MOD_CONTROL | MOD_ALT, 'Q');
    if (g_debug) {
        RegisterHotKey(g_msg, 3, MOD_CONTROL | MOD_ALT, '1');
        RegisterHotKey(g_msg, 4, MOD_CONTROL | MOD_ALT, '2');
        RegisterHotKey(g_msg, 5, MOD_CONTROL | MOD_ALT, '3');
        RegisterHotKey(g_msg, 6, MOD_CONTROL | MOD_ALT, '4');
        RegisterHotKey(g_msg, 7, MOD_CONTROL | MOD_ALT, '7');   // 模拟"新版已下好"，测退出换件
        RegisterHotKey(g_msg, 8, MOD_CONTROL | MOD_ALT, '8');   // 模拟"内存丢花单"，测补读磁盘
        RegisterHotKey(g_msg, 9, MOD_CONTROL | MOD_ALT, '9');   // 直接拔第 7 朵，测"只掉一朵"
    }
    MSG msg;
    bool running = true;
    double lastFrame = QpcSec();
    int dbgLoops = 0, dbgTicks = 0;
    double dbgLast = QpcSec();
    // 主循环：不用 WM_TIMER —— 它是低优先级消息、还会被合并，机器忙一点就掉帧（用户报的"卡顿"）。
    // 节奏全靠"等消息 + 到点自己跑一帧"，而且时间用高精度时钟算：等到只剩几毫秒再醒，
    // 60fps 才不会被系统 15.6ms 的定时器精度吃成 40fps（timeBeginPeriod 已把本进程精度提到 1ms）。
    while (running) {
        if (g_debug) {
            ++dbgLoops;
            double q = QpcSec();
            if (q - dbgLast >= 1.0) { Log("loop %d tick %d", dbgLoops, dbgTicks); dbgLoops = 0; dbgTicks = 0; dbgLast = q; }
        }
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { running = false; break; }
            TranslateMessage(&msg);
            if (g_debug) {
                DWORD t0 = GetTickCount();
                DispatchMessageW(&msg);
                DWORD d = GetTickCount() - t0;
                if (d >= 25) Log("slow msg 0x%04x %lu ms", (unsigned)msg.message, (unsigned long)d);
            } else {
                DispatchMessageW(&msg);
            }
        }
        if (!running) break;

        double qNow = QpcSec();
        double leftMs = 16.0 - (qNow - lastFrame) * 1000.0;     // 距下一帧还剩多少（用高精度时钟，别用 15.6ms 精度的 tick 计数）
        if (leftMs <= 0.8) {
            lastFrame = qNow;
            ++dbgTicks;
            double t0 = QpcSec();
            Tick();
            if (g_debug) {                       // 别的机器报"卡顿"：这一行能直接看出是不是某一帧算太久
                double d = QpcSec() - t0;
                if (d >= 0.020) Log("tick slow %.1f ms", d * 1000.0);
            }
            continue;
        }
        int sleepMs = (int)leftMs;
        if (sleepMs < 1) sleepMs = 1;
        MsgWaitForMultipleObjectsEx(0, nullptr, (DWORD)sleepMs, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }

    // 收摊：先把所有分层窗口藏掉再销毁，最后让 DWM 立刻合成一次。
    // Windows 收走进程时，分层窗口的像素偶尔会留在屏幕上不动（用户报的"退出后小猫还在"），
    // 先 SW_HIDE + DwmFlush 能保证桌面立刻重绘，不留残影。
    RemoveTrayIcon();
    HideAllLayers();
    DwmFlush();
    {
        HWND hs[] = { g_sprite, g_garden, g_panel, g_fpWin };
        for (HWND h : hs) if (h) DestroyWindow(h);
        for (auto& b : g_rbs) if (b.hwnd) { DestroyWindow(b.hwnd); b.hwnd = nullptr; }
    }
    DwmFlush();
    timeEndPeriod(1);

    // 有新版本已经下好：现在才是替换自己的时机（进程即将结束，文件锁马上松）
    InterlockedExchange(&g_updStop, 1);
    if (hUpd) { WaitForSingleObject(hUpd, 600); CloseHandle(hUpd); hUpd = nullptr; }
    ApplyPendingUpdate();

    if (g_dib) DeleteObject(g_dib);
    if (g_gDib) DeleteObject(g_gDib);
    if (g_pDib) DeleteObject(g_pDib);
    if (g_pDC) DeleteDC(g_pDC);
    if (g_gDC) DeleteDC(g_gDC);
    if (g_memDC) DeleteDC(g_memDC);
    if (g_screenDC) ReleaseDC(nullptr, g_screenDC);
    return 0;
}
