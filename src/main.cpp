// 窗口园丁 —— 桌面小黑猫园丁
// 单文件 C++ / Win32 实现：分层透明窗口 + 内嵌 PNG 素材 + DPI 自适应 + 拖拽
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <dwmapi.h>

#include <cmath>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <vector>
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
};
static const int kActionCount = sizeof(kDefs) / sizeof(kDefs[0]);
enum { A_IDLE = 0, A_CRAWL, A_CLIMB, A_TEND, A_WATER, A_DROP, A_DANGLE, A_HOLD, A_FALL, A_REST, A_LAND,
       A_WALL, A_SLEEP, A_PET1, A_PET2, A_LEDGE, A_LEAP };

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

static const double kHatSpec = 200.0;   // 素材里帽檐固定 200px
static double g_scale = 0.5;            // 帽檐像素 / 200
static int    g_dpi = 96;

// 用户可调的尺寸（右键小猫打开设置面板改）
static double kCatMin = 0.85, kCatMax = 2.10;    // 小猫大小：连续滑块
static double kPlantMin = 0.70, kPlantMax = 1.70; // 花朵（植物）大小：连续滑块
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
static ULONGLONG g_lastRaise = 0;

// —— 落到桌面/任务栏后，几秒钟自己找回窗口 ——
static ULONGLONG g_goHomeAt = 0;          // 0 表示没在等
static HWND   g_homeWin = nullptr;
static HWND   g_gardenWin = nullptr;      // 花园挂着的窗口（猫被丢到桌面时也不变）
static bool   g_walkHome = false;
static double g_sideX = 0;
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

// ---- 窗台花园 ----
static const double kPlantSpec = 200.0;   // 素材里最高一株 = 200px
static double g_plantScale = 0.07;

struct PlantSprite { Bitmap raw; Bitmap s; Bitmap w; };
static std::vector<PlantSprite> g_plantArt;   // 9 张：物种 × 3 阶段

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

// 把植物层压在目标窗口上方，再把猫压在植物层上方
static void RaiseStack() {
    HWND base = (g_dragging || !g_target) ? HWND_TOPMOST : g_target;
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
    g_lastRaise = GetTickCount64();
}

static void SetPourFront(bool on) {
    if (g_pourFront == on) return;
    g_pourFront = on;
    RaiseStack();
}

static int  g_job = 0;                     // 0 无 1 去浇水 2 浇水中 3 去松土 4 松土中
static int  g_jobPlant = -1;
static HWND g_jobWin = nullptr;            // 干活时锁住的窗口：中途别换窗台，不然活儿老被打断
static ULONGLONG g_jobEnd = 0;
static ULONGLONG g_nextJobTime = 0;
static ULONGLONG g_rushUntil = 0;          // 刚重置完新苗都缺水：这段时间干完一趟马上接着下一趟
static bool g_forceLayout = false;

typedef void* DpiCtx;   // 不用 SDK 里的 DPI_AWARENESS_CONTEXT，避免不同工具链定义差异
typedef DpiCtx(WINAPI* PFN_SetProcessDpiAwarenessContext)(DpiCtx);
typedef UINT(WINAPI* PFN_GetDpiForWindow)(HWND);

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
    stbi_image_free(data);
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
    g_actions.resize(kActionCount);
    for (int i = 0; i < kActionCount; ++i) {
        Action& a = g_actions[i];
        a.def = kDefs[i];
        a.raw.clear();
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
}

static std::vector<Bitmap> g_crawlFlip;
static std::vector<Bitmap> g_wallFlip;      // 趴墙爬：右边窗沿用镜像帧
static std::vector<Bitmap> g_leapFlip;      // 起跳 / 翻上沿同样跟着左右镜像
static std::vector<Bitmap> g_ledgeFlip;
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
    g_plantArt.resize(9);
    for (int i = 0; i < 9; ++i) {
        Bitmap b = DecodeResource(2001 + i);
        if (b.w == 0) { b.w = 4; b.h = 4; b.px.assign(16, 0); }
        g_plantArt[i].raw = b;
        Log("plant %d %dx%d", i + 1, b.w, b.h);
    }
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
    Log("config cat=%.3f lawn=%.3f plant=%.3f", g_catMul, g_lawn, g_plantMul);
}

static void SaveConfig() {
    WCHAR path[MAX_PATH]; ConfigPath(path, MAX_PATH);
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
    HWND found = nullptr;
    EnumWindows(EnumProcPick, (LPARAM)&found);
    return found;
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

static void UpdateEdge() {

    RECT r;
    // 目标窗口"没了"的三种样子都要认：句柄失效、被最小化、被藏掉/尺寸塌成 0（DWM 会给个 0,0 的假矩形）
    bool hadTarget = g_target != nullptr;
    bool hasTarget = g_target && IsWindow(g_target) && IsWindowVisible(g_target) && !IsIconic(g_target)
                     && GetVisualRect(g_target, &r) && r.right - r.left >= 120 && r.bottom - r.top >= 40;
    if (!hasTarget) {
        // 兜底：坐在任务栏上沿，默认待在右下角
        RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        r = wa;
        g_edgeY = wa.bottom;
        g_edgeX0 = wa.left + 40;
        g_edgeX1 = wa.right - 40;
        g_targetRect = wa;
        g_target = nullptr;
        if (hadTarget) {                       // 刚丢了窗台：直接去右下角待着，别留在窗口原来的位置
            g_x = (double)HomeX();
            g_dir = -1;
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
// 绘制
// ---------------------------------------------------------------------------
static Bitmap& CurrentBitmap() {
    Action& a = g_actions[g_state];
    int idx = std::min(g_frame, (int)a.scaled.size() - 1);
    if (idx < 0) idx = 0;
    if (g_state == A_CRAWL && g_dir < 0 && (int)g_crawlFlip.size() > idx)
        return g_crawlFlip[idx];
    if (g_state == A_WALL && g_climbMirror && (int)g_wallFlip.size() > idx)
        return g_wallFlip[idx];
    if (g_state == A_LEAP && g_climbMirror && (int)g_leapFlip.size() > idx)
        return g_leapFlip[idx];
    if (g_state == A_LEDGE && g_climbMirror && (int)g_ledgeFlip.size() > idx)
        return g_ledgeFlip[idx];
    return a.scaled[idx];
}

static void Present(int x, int y) {
    Bitmap& b = CurrentBitmap();
    if (b.w <= 0) return;

    // 交叉淡化：把上一帧和当前帧按 alpha 叠在同一个画布上（都按"底边居中"对齐）
    const Bitmap* src = &b;
    int offX = 0, offY = 0;
    if (g_xfT < 1.0 && g_xfPrev.w > 0 && g_xfPrev.h > 0 && g_xfPrev.px.size() > 0) {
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

    POINT ptDst = { x + offX, y + offY };
    SIZE sz = { bb.w, bb.h };
    POINT ptSrc = { 0, 0 };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    if (!UpdateLayeredWindow(g_sprite, g_screenDC, &ptDst, &sz, g_memDC, &ptSrc, 0, &bf, ULW_ALPHA)) {
        DWORD e = GetLastError();
        if (e) Log("UpdateLayeredWindow fail err=%lu at %d,%d %dx%d", e, x, y, bb.w, bb.h);
    } else {
        static int once = 0;
        if (once++ < 3) Log("present ok %d,%d %dx%d", x, y, bb.w, bb.h);
    }
}

// ---------------------------------------------------------------------------
// 窗台花园（植物层）
// ---------------------------------------------------------------------------
static bool IsCovered(const RECT& cat, HWND win);      // 前置声明（定义在下方）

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
    int n = PlantCount(wDip);
    int oldN = (int)g->plants.size();
    bool first = (g->widthDip == 0);
    g->plants.resize(n);
    static const int kStartStage[6] = { 2, 1, 0, 1, 2, 0 };   // 首次打开时的长势：有花有芽，不至于空荡荡
    for (int i = 0; i < n; ++i) {
        PlantInst& p = g->plants[i];
        double base = (i + 1.0) / (n + 1.0);
        double jit = ((rand() % 1000) / 1000.0 - 0.5) * 0.05;
        p.u = std::max(0.04, std::min(0.96, base + jit));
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
            // 软件专属植物表打底：头一株一定是这家的"招牌植物"，其余七成同种、三成点缀
            if (i == 0 || (rand() % 100) < 70) p.sp = g->species;
            else {
                int other = rand() % 2;
                p.sp = (g->species + 1 + other) % 3;
            }
            if (g_debug && !g->freshStart) {   // 开发机预览：阶段错开（手动重置时听用户的，全嫩芽）
                p.stage = i % 3;
                p.water = (i % 4 == 3) ? 0.10 : 1.0;
            }
        }
    }
    g->widthDip = wDip;
    g->freshStart = false;
    Log("garden layout %p n=%d wDip=%d spec=%d", (void*)g->hwnd, n, wDip, g->species);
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
                Log("grow stage=%d", p.stage);
            }
        }
        if (p.pop > 0.0) p.pop = std::max(0.0, p.pop - dt / 0.4);
        if (p.wet > 0.0) p.wet = std::max(0.0, p.wet - dt / 2.4);
    }
}

static int ThirstiestPlant(const Garden* g) {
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

// 浇水帧里壶嘴的位置（相对猫的贴图）：素材 6 帧里壶都朝画面右侧倒，壶嘴尖在 0.89 宽、0.72 高处
static void WaterSpout(int* dx, int* up) {
    if (dx) *dx = 0;
    if (up) *up = 0;
    if (g_actions[A_WATER].scaled.empty()) return;
    const Bitmap& b = g_actions[A_WATER].scaled[0];
    if (dx) *dx = (int)std::lround((0.89 - 0.5) * b.w);
    if (up) *up = (int)std::lround(0.28 * b.h);
}

// 倒水站位：让植物正对壶嘴，水从壶嘴直着落到花上
static int WaterStandDx() {
    if (g_actions[A_WATER].scaled.empty()) return 0;
    return (int)std::lround((0.89 - 0.5) * g_actions[A_WATER].scaled[0].w);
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
    if (!UpdateLayeredWindow(g_garden, g_screenDC, &d, &s, g_gDC, &sp, 0, &bf, ULW_ALPHA))
        Log("garden UpdateLayeredWindow fail err=%lu", GetLastError());
}

static void HideGarden() {
    if (g_gardenVisible) {
        ShowWindow(g_garden, SW_HIDE);
        g_gardenVisible = false;
    }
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
    // 正在浇水：壶嘴持续往下滴，水流从壶嘴一直落到土面
    // 只有 3~5 帧是"壶嘴朝下在倒"，其余帧还没倒/收壶了，这时候出水会像水浮在壶上面
    if (g_job == 2 && g_jobPlant >= 0 && g_frame >= 2 && g_frame <= 4) {
        g_bitAcc += dt;
        Garden* gg = FindGarden(g_jobWin ? g_jobWin : g_target);
        double soilY = H - bottomInset + 1;
        double px = -1.0;
        if (gg && g_jobPlant < (int)gg->plants.size())
            px = g_leftPad + gg->plants[g_jobPlant].u * g_bandW;
        // 水源点 = 壶嘴在屏幕上的位置；落点 = 植物中心（微斜一点，像真的倒出来的）
        int spoutDx = 0, spoutUp = 0;
        WaterSpout(&spoutDx, &spoutUp);
        double sx = (g_x - g_gX0) + spoutDx;
        if (px < 0) px = sx;
        while (g_bitAcc >= 0.019) {
            g_bitAcc -= 0.019;
            WaterBit b;
            b.x = sx + (rand() % 5 - 2) * 0.9;
            // 从壶嘴那个高度往下滴（不是贴着土面），水线才拉得出来
            b.y = std::max(2, H - spoutUp) + (rand() % 3 - 1);
            double fall = b.ty - b.y;
            double tf = fall > 4.0 ? (-90.0 + std::sqrt(8100.0 + 1800.0 * fall)) / 900.0 : 0.0;
            b.vx = (tf > 0.01 ? (px - b.x) / tf : 0.0) + (rand() % 9 - 4) * 1.2;
            b.vy = 90.0;
            b.ty = soilY; b.kind = 0;
            b.max = 3.0; b.life = 3.0;
            if (b.ty - b.y > 4) g_bits.push_back(b);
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
    if (!gw || g_paused || !canHost(gw)) { HideGarden(); return; }
    RECT r;
    if (!GetVisualRect(gw, &r) || r.right - r.left < 140) { HideGarden(); return; }

    HMONITOR mon = MonitorFromWindow(gw, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi)) { HideGarden(); return; }
    int x0 = std::max((int)r.left, (int)mi.rcMonitor.left);
    int x1 = std::min((int)r.right, (int)mi.rcMonitor.right);
    if (x1 - x0 < 100) { HideGarden(); return; }

    Garden* g = EnsureGarden(gw);
    int wDip = (int)((double)(r.right - r.left) * 96 / g_dpi);
    if (g->widthDip == 0 || g_forceLayout || std::abs(g->widthDip - wDip) > 80) {
        LayoutGarden(g, wDip);
        g_forceLayout = false;
    }
    AdvanceGarden(g, dt);

    int W = x1 - x0;
    int H = g_gardenH;
    int bottomInset = (int)(1 * g_dpi / 96.0);
    // 窗口贴着屏幕顶端（最大化/全屏）时，窗台上方没有空间给植物，就别硬塞
    if (r.top - H < mi.rcMonitor.top + 2) { HideGarden(); return; }

    // 避让左边距与右上角三按钮区
    g_gX0 = x0;
    g_gStripW = W;
    g_leftPad = (int)(22 * g_dpi / 96.0);
    int btnW = (int)(118 * g_dpi / 96.0);
    g_bandW = W - g_leftPad - btnW;
    if (g_bandW < 40) { g_leftPad = (int)(10 * g_dpi / 96.0); g_bandW = std::max(10, W - g_leftPad - 10); }

    RECT gr = { x0, r.top - H, x1, r.top };
    if (!g_dragging && IsCovered(gr, gw)) { HideGarden(); return; }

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
    // 水珠/水花画在花之后：不然整条水流都被花叶和草叶盖住，只剩"倒了个寂寞"
    UpdateBits(dt, H, bottomInset);
    DrawBits(W, H);

    PushGarden(x0, r.top - H, W, H);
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
    else if (r < 60) { EnterState(A_TEND); g_nextIdleAction = now + 5000 + rand() % 6000; }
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
static void ComputePosition(int* outX, int* outY, int* outW, int* outH) {
    Bitmap& b = CurrentBitmap();
    int anchorY = g_edgeY;     // 站立时是窗口顶沿；拖拽时被设为光标 y
    int x = (int)std::lround(g_x - b.w / 2.0);
    int y;
    if (g_forceYActive) y = g_forcedFootY - b.h;
    else if (g_actions[g_state].def.anchor == ANCHOR_TOP) y = anchorY;
    else y = anchorY - b.h;
    // 保底：整只猫必须落在显示器可见范围内
    {
        HMONITOR mon = MonitorFromPoint(POINT{ x + b.w / 2, y + b.h / 2 }, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi; ZeroMemory(&mi, sizeof(mi)); mi.cbSize = sizeof(mi);
        if (mon && GetMonitorInfoW(mon, &mi)) {
            if (x + b.w > mi.rcMonitor.right) x = mi.rcMonitor.right - b.w;
            if (x < mi.rcMonitor.left) x = mi.rcMonitor.left;
            if (y + b.h > mi.rcMonitor.bottom) y = mi.rcMonitor.bottom - b.h;
            if (y < mi.rcMonitor.top) y = mi.rcMonitor.top;
        }
    }
    *outX = x; *outY = y; *outW = b.w; *outH = b.h;
}
// 光标是否落在角色不透明区域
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
    ComputePosition(&sx, &sy, &sw, &sh);
    return cx >= sx - pad && cx <= sx + sw + pad && cy >= sy - pad && cy <= sy + sh + pad;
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
    }
    *outSide = sx;
    if (outLeft) *outLeft = left;
    return true;
}

static void OpenPanel();      // 设置面板（定义在后面）
static void ClosePanel();

static void Tick() {
    ULONGLONG now = GetTickCount64();    if (!g_lastTick) g_lastTick = now;
    double dt = (double)(now - g_lastTick) / 1000.0;
    if (dt > 0.2) dt = 0.2;
    g_lastTick = now;
    if (g_xfT < 1.0) { g_xfT += dt / g_xfDur; if (g_xfT > 1.0) g_xfT = 1.0; }

    if (g_paused) { ShowWindow(g_sprite, SW_HIDE); HideGarden(); return; }

    // 目标窗口轮询（400ms）；正在自己走回家/爬墙时别来抢，否则走一半就被拽回窗口上
    if (now - g_lastTargetCheck > 400 && now >= g_targetHoldUntil && !g_walkHome && !g_climbUp) {
        g_lastTargetCheck = now;
        HWND t = PickTarget();
        if (!t) {
            UpdateEdge();
        } else if (!g_target) {
            // 猫停在任务栏/桌面：除非用户切到别的窗口，否则别自己爬回去
            if (t != g_stayWin) {
                g_stayWin = nullptr;
                g_target = t;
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
    static bool prevDown = false;
    if (!g_dragging && lbtn && !prevDown) {        bool on = CursorOnCat(cx, cy);
        Log("click at %d,%d onCat=%d", cx, cy, (int)on);
        if (on) {
            g_dragging = true;
            g_dropFalling = false;      // 半路又把它拎起来：取消正在进行的下落
            EnterState(A_HOLD);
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
        g_state = A_HOLD;
        g_edgeY = cy + (int)(10 * g_dpi / 96.0);   // 顶部锚点跟随光标
        g_x = (double)cx;
        if (!lbtn) {
            g_dragging = false;
            Log("drag end at %d,%d", cx, cy);
            // 当前悬挂姿态（脚底位置）
            int hx, hy, hw, hh;
            g_forceYActive = false;
            ComputePosition(&hx, &hy, &hw, &hh);
            g_dropCx0 = hx + hw / 2.0;
            g_dropFootY0 = hy + hh;
            // 落点：优先"下方最近的窗口顶沿"，没有就落到任务栏上沿
            int landTop = 0;
            HWND land = FindEdgeBelow(cx, cy, &landTop);
            if (land) {
                g_target = land;
                g_stayWin = nullptr;
                g_edgeY = landTop;
                UpdateEdge();
            } else {
                RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
                g_target = nullptr;
                // 回家优先回"有草坪的那个窗口"，别去追一个空前台窗口
                g_stayWin = (g_gardenWin && IsWindow(g_gardenWin) && !IsIconic(g_gardenWin))
                          ? g_gardenWin : PickTarget();   // 记住当前前台窗口，用户不换窗口就别自己爬回去
                g_edgeY = wa.bottom;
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
        else { EnterState(A_IDLE); break; }
    }
    // —— 鼠标悬停在猫身上：先定住不动，摸着摸着就给反应 ——
    bool ptrOnCat = false;
    if (!g_dragging && !g_dropFalling && !g_climbUp) {
        // 摸上之后用外接框（带外扩）判，动作换帧时会变形，用逐像素轮廓会自己松手
        if (g_hovering) ptrOnCat = CursorInCatBox(cx, cy, (int)(22 * g_dpi / 96.0));   // 摸住之后框放宽：换动作时体型会变
        else ptrOnCat = CursorOnCat(cx, cy);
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
            g_x += g_dir * g_walkSpeed * (g_dpi / 96.0) * dt;
            if (g_x >= g_edgeX1) { g_x = (double)g_edgeX1; g_dir = -1; }
            if (g_x <= g_edgeX0) { g_x = (double)g_edgeX0; g_dir = 1; }
        } else if (g_state == A_IDLE && now > g_nextIdleAction) {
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
                    Log("go home win=%p left=%d side=%.0f cat=%.0f frame=%dx%d",
                        (void*)g_homeWin, (int)g_climbWantLeft, g_sideX, g_x, g_wallW, g_wallW);
                }
            } else {
                Log("go home: no window; edgeY=%d cat=%.0f", g_edgeY, g_x);
                g_goHomeAt = now + 2500;      // 一个能爬的窗口都没有，过会儿再看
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
            if (std::fabs(d) > tol) {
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
                g_x = g_sideX;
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
    if (g_state == A_TEND || g_state == A_WATER || g_state == A_CRAWL) g_busy += dt;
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
            if (g_job == 0 && now >= g_nextJobTime && !g_hovering &&
                (g_state == A_IDLE || g_state == A_CRAWL)) {
                int th = ThirstiestPlant(ga);
                if (th >= 0) {
                    g_job = 1; g_jobPlant = th; g_jobWin = jw; SetPourFront(true);
                    Log("job water plant=%d water=%.2f", th, ga->plants[th].water);
                } else if ((rand() % 100) < 18) {
                    g_job = 3; g_jobPlant = rand() % (int)ga->plants.size(); g_jobWin = jw;
                }
            }
            if ((g_job == 1 || g_job == 3) && g_jobPlant >= 0 && g_jobPlant < (int)ga->plants.size()) {
                // 浇水动画统一朝右倒水：猫停在植物左侧；松土停在右侧
                double px = PlantWorldX(ga, g_jobPlant);
                // 倒水：猫站在植物左边一点，壶嘴对着植物，壶身和花互不遮挡；松土停在右侧
                double goal = px + (g_job == 1 ? -(double)WaterStandDx() : 13.0 * g_dpi / 96.0);
                if (goal < g_edgeX0) goal = (double)g_edgeX0;
                if (goal > g_edgeX1) goal = (double)g_edgeX1;
                double d = goal - g_x;
                int tol = (int)(6 * g_dpi / 96.0);
                if (std::fabs(d) > tol) {
                    if (g_state != A_CRAWL) EnterState(A_CRAWL);
                    g_dir = d > 0 ? 1 : -1;
                } else {
                    if (g_job == 1) { EnterState(A_WATER); g_jobEnd = now + 1480; g_job = 2; }
                    else { EnterState(A_TEND); g_jobEnd = now + 720; g_job = 4; }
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
            if (!g_target) g_goHomeAt = now + 3200 + rand() % 2200;   // 落到桌面/任务栏：等几秒自己爬回去
            Log("land tgt=%p gohome=%llu now=%llu", (void*)g_target,
                (unsigned long long)g_goHomeAt, (unsigned long long)now);
        }
    }

    int sx, sy, sw, sh;
    ComputePosition(&sx, &sy, &sw, &sh);
    RECT cat = { sx, sy, sx + sw, sy + sh };
    // 下落 / 落地 / 走回家 / 爬升：这几个动作本来就发生在别的窗口"前面"，
    // 不能按遮挡判隐藏，否则整段动作都看不见（旧版就是这样被吞掉的）
    bool inTransit = g_dragging || g_dropFalling || g_walkHome || g_climbUp ||
                     g_state == A_FALL || g_state == A_LAND;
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

// 面板内的几个可点击区域（像素坐标）：0 小猫滑块 1 草坪滑块 2 花朵滑块 3 关闭
static RECT g_pHit[5];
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
    g_pHit[3] = RECT{ W - PDIP(92), H - PDIP(44), W - PDIP(20), H - PDIP(14) };
    g_pHit[4] = RECT{ PDIP(22), PDIP(258), W - PDIP(22), PDIP(292) };   // 重置当前窗口的花朵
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

    // 分隔 + 「重置当前窗口的花朵」
    {
        HPEN pn = CreatePen(PS_SOLID, 1, RGB(0xE0, 0xD0, 0xB6));
        HGDIOBJ op = SelectObject(g_pDC, pn);
        MoveToEx(g_pDC, PDIP(22), PDIP(250), nullptr);
        LineTo(g_pDC, W - PDIP(22), PDIP(250));
        SelectObject(g_pDC, op); DeleteObject(pn);
        bool flash = (g_resetFlash != 0) && (GetTickCount64() - g_resetFlash < 1500);
        Pill(g_pDC, g_pHit[4], flash ? L"已重置 ✓" : L"重置当前窗口的花朵", true, g_pHover == 4);
    }

    // 底部提示 + 关闭键
    HFONT fs = MakeFont(PDIP(12), false);
    HGDIOBJ oh = SelectObject(g_pDC, fs);
    SetTextColor(g_pDC, C_INK2);
    RECT hint = { PDIP(20), H - PDIP(44), W - PDIP(102), H - PDIP(14) };
    DrawTextW(g_pDC, L"拖动滑块 · Esc 关闭", -1, &hint, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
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
    g_pW = PDIP(316); g_pH = PDIP(340);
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
    case WM_LBUTTONDOWN: {
        POINT p = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (p.y < PDIP(52)) { ReleaseCapture(); SendMessageW(h, WM_NCLBUTTONDOWN, HTCAPTION, 0); return 0; }
        for (int i = 0; i < 3; ++i) {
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
        for (int i = 0; i < 5; ++i) { POINT p = { x, y }; if (PtInRect(&g_pHit[i], p)) { hv = i; break; } }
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
            ResetGarden(g_panelHwnd);
            g_resetFlash = GetTickCount64();
            SetTimer(h, 1, 1500, nullptr);
            DrawPanel();
            RECT r; GetWindowRect(h, &r); PushPanel(r.left, r.top);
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
    g_target = nullptr; g_stayWin = t;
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

static LRESULT CALLBACK MsgProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_HOTKEY:
        if (w == 1) { g_paused = !g_paused; }
        if (w == 2) { DestroyWindow(h); }
        if (w == 3) { DebugForceHome(1); }
        if (w == 4) { DebugForceHome(0); }
        if (w == 5) { DebugForceHome(2); }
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
    }
    return DefWindowProcW(h, m, w, l);
}

// 角色窗口过程：只在"猫身上"拦截鼠标，透明像素继续穿透给下层窗口
static LRESULT CALLBACK SpriteProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_NCHITTEST: {
        POINT p; GetCursorPos(&p);
        int sx, sy, sw, sh;
        ComputePosition(&sx, &sy, &sw, &sh);
        int px = p.x - sx, py = p.y - sy;
        Bitmap& b = CurrentBitmap();
        if (px >= 0 && py >= 0 && px < b.w && py < b.h) {
            size_t o = ((size_t)py * b.w + px) * 4 + 3;
            if (b.px[o] > 24) return HTCLIENT;
        }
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

// 植物层窗口：纯展示，鼠标完全穿透
static LRESULT CALLBACK GardenProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// 入口
// ---------------------------------------------------------------------------
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    g_hInst = hInst;

    // 只允许一只猫：第二个实例自己退出
    CreateMutexW(nullptr, FALSE, L"YuanDingPet_SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    // DPI：优先 PerMonitorV2
    {
        HMODULE u = GetModuleHandleW(L"user32.dll");
        PFN_SetProcessDpiAwarenessContext pfn =
            (PFN_SetProcessDpiAwarenessContext)GetProcAddress(u, "SetProcessDpiAwarenessContext");
        if (pfn) pfn((DpiCtx)(-4));   // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
        else SetProcessDPIAware();
    }

    g_screenDC = GetDC(nullptr);
    g_memDC = CreateCompatibleDC(g_screenDC);

    LoadActions();
    LoadPlantArt();
    g_dpi = MonitorDpi(nullptr);
    LoadConfig();               // 读用户存档的尺寸档位
    ApplyScales();              // 按档位 + DPI 重建所有缩放图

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

    // 初始目标
    g_target = PickTarget();
    UpdateEdge();
    g_x = g_target ? (double)((g_edgeX0 + g_edgeX1) / 2) : (double)HomeX();
    EnterState(A_IDLE);
    g_nextIdleAction = GetTickCount64() + 4000;

    AddTrayIcon();
    RegisterHotKey(g_msg, 1, MOD_CONTROL | MOD_ALT, 'P');
    RegisterHotKey(g_msg, 2, MOD_CONTROL | MOD_ALT, 'Q');
    if (g_debug) {
        RegisterHotKey(g_msg, 3, MOD_CONTROL | MOD_ALT, '1');
        RegisterHotKey(g_msg, 4, MOD_CONTROL | MOD_ALT, '2');
        RegisterHotKey(g_msg, 5, MOD_CONTROL | MOD_ALT, '3');
    }
    SetTimer(g_msg, 1, 16, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_dib) DeleteObject(g_dib);
    if (g_gDib) DeleteObject(g_gDib);
    if (g_pDib) DeleteObject(g_pDib);
    if (g_pDC) DeleteDC(g_pDC);
    if (g_gDC) DeleteDC(g_gDC);
    if (g_memDC) DeleteDC(g_memDC);
    if (g_screenDC) ReleaseDC(nullptr, g_screenDC);
    return 0;
}
