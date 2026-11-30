// MOD MENU テンプレート版 — gamepad_helper (turbo) v3.00
//
// 操作
//   L3+R3        : メニューの開閉
//   メニュー中   : 上下=項目 / 左右=値の変更 (ゲームには入力が届かない)
//   L3 単独クリック : ループ開始/停止 (四角を押しっぱなし + 10分ごとにスティックを 前→後ろ)
//   L1+R1+L3     : 連打のオン/オフ
//
// 項目を増やすには:
//   1. 下の「メニュー項目の値」に int を1つ足す
//   2. g_items[] に1行足す (MI_TOGGLE / MI_INT / MI_LIST)
//   3. 動きは pad_apply() の中に書く
//
// ImGui 版: メニューを開くと左上に ImGui のパネルを描く。必要な追加ファイルは imgui_files/ を参照
// ※未コンパイル・未テスト

#include "plugin_common.h"
#include "Common.h"
#include <Patcher.h>
#include "config.h"
#include "pad.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

attr_public const char* g_pluginName = "turbo";
attr_public const char* g_pluginDesc = "Turbo / loop mod menu";
attr_public const char* g_pluginAuth = "turbo";
attr_public u32 g_pluginVersion = 0x00000300;

HOOK_INIT(scePadRead);
HOOK_INIT(scePadReadState);
HOOK_INIT(sceVideoOutRegisterBuffers);
HOOK_INIT(sceVideoOutSubmitFlip);

Patcher* scePadReadExtPatcher;
Patcher* scePadReadStateExtPatcher;

// ===== 設定 =====
#define MENU_COMBO       (SCE_PAD_BUTTON_L3 | SCE_PAD_BUTTON_R3)
#define TURBO_COMBO      (SCE_PAD_BUTTON_L1 | SCE_PAD_BUTTON_R1 | SCE_PAD_BUTTON_L3)
#define LOOP_INTERVAL_US 600000000ULL   // 10分
#define LOOP_NUDGE_US    500000ULL      // スティックを倒す長さ 0.5秒
// ================

uint64_t sceKernelGetProcessTime(void);

// ---------------------------------------------------------------
// 通知
// ---------------------------------------------------------------
typedef struct {
    int type; int reqId; int priority; int msgId; int targetId; int userId;
    int unk1; int unk2; int appId; int errorNum; int unk3;
    uint8_t useIconImageUri;
    char message[1024];
    char iconImageUri[1024];
    char unk[1024];
} TurboNotifyReq;

static void notify_raw(const char* fmt, ...) {
    TurboNotifyReq req;
    memset(&req, 0, sizeof(req));
    req.type = 0;
    req.unk3 = 0;
    req.useIconImageUri = 0;
    req.targetId = -1;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(req.message, sizeof(req.message), fmt, ap);
    va_end(ap);
    sceKernelSendNotificationRequest(0, (void*)&req, sizeof(req), 0);
}

// 状態通知 (loop START/STOP, turbo ON/OFF など) を出すか。メニュー項目 "Status notices" で切り替え
static int v_notice = 1;

// 状態通知用: 0.2秒以内の連続は出さない (出しすぎ防止)
static void notify_info(const char* msg) {
    if (!v_notice) return;
    static uint64_t last = 0;
    uint64_t now = sceKernelGetProcessTime();
    if (last != 0 && now - last < 200000ULL) return;
    last = now;
    notify_raw("%s", msg);
}

// ---------------------------------------------------------------
// 機能の状態 (メニュー項目の値)
// ---------------------------------------------------------------
typedef struct { uint32_t bit; const char* name; } BtnEntry;
static const BtnEntry k_buttons[] = {
    {SCE_PAD_BUTTON_CROSS, "CROSS"},   {SCE_PAD_BUTTON_CIRCLE, "CIRCLE"},
    {SCE_PAD_BUTTON_SQUARE, "SQUARE"}, {SCE_PAD_BUTTON_TRIANGLE, "TRIANGLE"},
    {SCE_PAD_BUTTON_L1, "L1"},         {SCE_PAD_BUTTON_R1, "R1"},
    {SCE_PAD_BUTTON_L2, "L2"},         {SCE_PAD_BUTTON_R2, "R2"},
};
#define BTN_COUNT ((int)(sizeof(k_buttons) / sizeof(k_buttons[0])))

static const char* const k_btnLabels[] = {"CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "L1", "R1", "L2", "R2"};
static const char* const k_onOff[]     = {"OFF", "ON"};

static int v_btn   = 5;   // 連打するボタン (5 = R1)
static int v_speed = 2;   // 1(速い)〜6(遅い)
static int v_turbo = 0;   // 連打 ON/OFF
static int v_loop  = 0;   // ループ ON/OFF

static uint32_t g_turboFrame = 0;

// ループの内部状態
static uint64_t g_loopNext = 0;
static uint64_t g_loopNudgeEnd = 0;
static bool     g_loopForward = true;

static void loop_set(int on) {
    v_loop = on ? 1 : 0;
    g_loopNudgeEnd = 0;
    g_loopForward = true;
    g_loopNext = on ? sceKernelGetProcessTime() + LOOP_INTERVAL_US : 0;
    notify_info(on ? "[MOD] loop START (SQUARE hold, stick every 10min)" : "[MOD] loop STOP");
}

// 値が変わったときに呼ばれる
static void on_turbo(void) { g_turboFrame = 0; }
static void on_loop(void)  { loop_set(v_loop); }

// ---------------------------------------------------------------
// メニュー (テンプレート)
// ---------------------------------------------------------------
typedef enum { MI_TOGGLE, MI_INT, MI_LIST } MenuType;

typedef struct {
    const char*          name;
    MenuType             type;
    int*                 value;
    int                  min;
    int                  max;
    const char* const*   labels;      // MI_TOGGLE / MI_LIST 用
    void               (*onChange)(void);
} MenuItem;

static const MenuItem g_items[] = {
    // 名前            種類       値        最小 最大  ラベル        変更時
    {"Turbo button",   MI_LIST,   &v_btn,   0,   7,    k_btnLabels,  0},
    {"Turbo speed",    MI_INT,    &v_speed, 1,   6,    0,            0},
    {"Turbo",          MI_TOGGLE, &v_turbo, 0,   1,    k_onOff,      on_turbo},
    {"Loop (L3 click)",MI_TOGGLE, &v_loop,  0,   1,    k_onOff,      on_loop},
    {"Status notices", MI_TOGGLE, &v_notice,0,   1,    k_onOff,      0},
};
#define ITEM_COUNT ((int)(sizeof(g_items) / sizeof(g_items[0])))

static bool g_menuOpen = false;
static int  g_menuSel = 0;

static bool     g_menuDirty = false;
static uint64_t g_menuLastDraw = 0;

static void menu_draw(void) {
    const MenuItem* it = &g_items[g_menuSel];
    char val[32];
    if (it->type == MI_INT) {
        snprintf(val, sizeof(val), "%d", *it->value);
    } else {
        snprintf(val, sizeof(val), "%s", it->labels[*it->value]);
    }
    notify_raw("[MOD] %d/%d %s: %s  (Up/Down=item Left/Right=change)",
               g_menuSel + 1, ITEM_COUNT, it->name, val);
}

// 表示の予約。実際の表示は menu_flush() が 0.25秒に1回までにまとめて出す
static void menu_show(void) { g_menuDirty = true; }

static void menu_flush(void) {
    if (!g_menuDirty) return;
    uint64_t now = sceKernelGetProcessTime();
    if (g_menuLastDraw != 0 && now - g_menuLastDraw < 250000ULL) return;
    g_menuDirty = false;
    g_menuLastDraw = now;
    menu_draw();
}

static void menu_input(uint32_t pressed) {
    if (pressed & SCE_PAD_BUTTON_UP) {
        g_menuSel = (g_menuSel + ITEM_COUNT - 1) % ITEM_COUNT;
        menu_show();
    }
    if (pressed & SCE_PAD_BUTTON_DOWN) {
        g_menuSel = (g_menuSel + 1) % ITEM_COUNT;
        menu_show();
    }

    int dir = 0;
    if (pressed & SCE_PAD_BUTTON_RIGHT) dir = 1;
    if (pressed & SCE_PAD_BUTTON_LEFT)  dir = -1;
    if (dir == 0) return;

    const MenuItem* it = &g_items[g_menuSel];
    int range = it->max - it->min + 1;
    int v = *it->value + dir;
    if (it->type == MI_INT) {
        if (v < it->min) v = it->min;
        if (v > it->max) v = it->max;
    } else {
        v = it->min + ((v - it->min + range) % range);   // ぐるっと一周
    }
    *it->value = v;
    if (it->onChange) it->onChange();
    menu_show();
}

// ---------------------------------------------------------------
// 設定ファイル /data/GoldHEN/turbo.ini
// ---------------------------------------------------------------
static void load_config(void) {
    FILE* f = fopen("/data/GoldHEN/turbo.ini", "r");
    if (!f) return;
    char line[64];
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "button=", 7) == 0) {
            for (int i = 0; i < BTN_COUNT; i++) {
                if (strncmp(line + 7, k_buttons[i].name, strlen(k_buttons[i].name)) == 0) {
                    v_btn = i;
                    break;
                }
            }
        } else if (strncmp(line, "speed=", 6) == 0) {
            int v = atoi(line + 6);
            if (v >= 1 && v <= 6) v_speed = v;
        } else if (strncmp(line, "turbo=", 6) == 0) {
            v_turbo = (atoi(line + 6) != 0);
        } else if (strncmp(line, "notice=", 7) == 0) {
            v_notice = (atoi(line + 7) != 0);
        } else if (strncmp(line, "loop=", 5) == 0) {
            v_loop = (atoi(line + 5) != 0);   // 最初の入力時に開始
        }
    }
    fclose(f);
}

// ---------------------------------------------------------------
// 入力の書き換え
// ---------------------------------------------------------------
static bool     g_greeted = false;
static bool     g_menuComboHeld = false;
static bool     g_turboComboHeld = false;
static bool     g_l3Down = false;
static bool     g_l3Tainted = false;
static uint32_t g_prev = 0;

// 毎回の入力に対して動かす機能 (ここに追加していく)
static void pad_apply(ScePadData* pData) {
    uint64_t t = sceKernelGetProcessTime();

    // ループ: 四角を押しっぱなし + 10分ごとに スティックを 前 → 後ろ → 前 ...
    if (v_loop) {
        if (g_loopNext == 0) g_loopNext = t + LOOP_INTERVAL_US;
        pData->buttons |= SCE_PAD_BUTTON_SQUARE;
        if (g_loopNudgeEnd == 0 && t >= g_loopNext) {
            g_loopNudgeEnd = t + LOOP_NUDGE_US;
        }
        if (g_loopNudgeEnd != 0) {
            if (t < g_loopNudgeEnd) {
                pData->leftStick.y = g_loopForward ? 0 : 255;   // 0=前 255=後ろ
            } else {
                g_loopNudgeEnd = 0;
                g_loopForward = !g_loopForward;
                g_loopNext = t + LOOP_INTERVAL_US;
            }
        }
    }

    // 連打
    if (v_turbo) {
        uint32_t frames = (uint32_t)v_speed;
        uint32_t phase = g_turboFrame % (frames * 2);
        g_turboFrame++;
        if (phase < frames) {
            pData->buttons |= k_buttons[v_btn].bit;
        } else {
            pData->buttons &= ~k_buttons[v_btn].bit;
        }
    }
}

static void turbo_core(ScePadData* pData) {
    uint32_t b = pData->buttons;
    uint32_t pressed = b & ~g_prev;
    g_prev = b;

    if (!g_greeted) {
        g_greeted = true;
        notify_raw("[MOD] loaded  L3+R3=menu  L3 click=loop");
    }

    // メニュー開閉 (0.5秒以内の連続切り替えは無視)
    bool menuCombo = (b & MENU_COMBO) == MENU_COMBO;
    {
        static uint64_t lastToggle = 0;
        uint64_t now = sceKernelGetProcessTime();
        if (menuCombo && !g_menuComboHeld && (lastToggle == 0 || now - lastToggle > 500000ULL)) {
            lastToggle = now;
            g_menuOpen = !g_menuOpen;
            if (g_menuOpen) {
                menu_show();
            } else {
                notify_info("[MOD] menu CLOSED");
            }
        }
    }
    g_menuComboHeld = menuCombo;

    // L3 を単独でクリック (離したとき) でループのオン/オフ
    {
        bool l3 = (b & SCE_PAD_BUTTON_L3) != 0;
        bool other = (b & (SCE_PAD_BUTTON_R3 | SCE_PAD_BUTTON_L1 | SCE_PAD_BUTTON_R1)) != 0;
        if (l3 && !g_l3Down) {
            g_l3Down = true;
            g_l3Tainted = other;
        } else if (l3 && g_l3Down) {
            if (other) g_l3Tainted = true;
        } else if (!l3 && g_l3Down) {
            g_l3Down = false;
            if (!g_l3Tainted && !g_menuOpen) loop_set(!v_loop);
        }
    }

    // メニュー中はゲームに入力を渡さない
    if (g_menuOpen) {
        if (!menuCombo) menu_input(pressed);
        menu_flush();
        pData->buttons = 0;
        return;
    }

    // L1+R1+L3 で連打オン/オフ
    bool turboCombo = (b & TURBO_COMBO) == TURBO_COMBO;
    if (turboCombo && !g_turboComboHeld) {
        v_turbo = !v_turbo;
        g_turboFrame = 0;
        char msg[64];
        snprintf(msg, sizeof(msg), "[MOD] turbo %s (%s)", v_turbo ? "ON" : "OFF", k_buttons[v_btn].name);
        notify_info(msg);
    }
    g_turboComboHeld = turboCombo;

    pad_apply(pData);
}

// 同じ入力が2回処理されても、結果を変えない (タイムスタンプで判定)
static uint64_t g_lastTs = 0;
static uint32_t g_lastButtons = 0;
static uint8_t  g_lastLX = 128, g_lastLY = 128;

static void turbo_apply(ScePadData* pData) {
    uint64_t ts = pData->timestamp;
    if (ts != 0 && ts == g_lastTs) {
        pData->buttons = g_lastButtons;
        pData->leftStick.x = g_lastLX;
        pData->leftStick.y = g_lastLY;
        return;
    }
    turbo_core(pData);
    g_lastTs = ts;
    g_lastButtons = pData->buttons;
    g_lastLX = pData->leftStick.x;
    g_lastLY = pData->leftStick.y;
}

int32_t scePadRead_hook(int32_t handle, ScePadData* pData, int32_t num) {
    int ret = scePadReadExt(handle, pData, num);
    if (ret <= 0) {
        return ret;
    }
    for (int i = 0; i < ret; i++) {
        turbo_apply(&pData[i]);
    }
    return ret;
}

int32_t scePadReadState_hook(int32_t handle, ScePadData* pData) {
    int ret = scePadReadStateExt(handle, pData);
    if (ret) {
        return ret;
    }
    turbo_apply(pData);
    return ret;
}


// ---------------------------------------------------------------
// 画面に直接描くメニュー (段階1: 文字なしのパネル表示)
//   ・メニューを開くと、左上にパネルが出る
//   ・行ごとに、選択中は明るい色。ON/OFFは 緑/赤 の四角。数値は棒の長さ
//   ・バッファが linear のときだけ描く (tile のときは通知で知らせる)
// ---------------------------------------------------------------
int32_t sceVideoOutRegisterBuffers(int32_t handle, int32_t startIndex, void* const* addresses, int32_t bufferNum, const void* attribute);
int32_t sceVideoOutSubmitFlip(int32_t handle, int32_t bufferIndex, uint32_t flipMode, int64_t flipArg);

typedef struct {
    int32_t  pixelFormat;
    int32_t  tilingMode;     // 0=tile(描けない) 1=linear(描ける)
    int32_t  aspectRatio;
    uint32_t width;
    uint32_t height;
    uint32_t pitchInPixel;
    uint32_t option;
    uint32_t reserved0;
    uint64_t reserved1;
} TurboVideoAttr;

#define MAX_FB 16
static void*    g_fb[MAX_FB];
static int      g_fbCount = 0;
static int      g_fbStart = 0;
static uint32_t g_fbW = 0, g_fbH = 0, g_fbPitch = 0;
static int32_t  g_fbTiling = -1;
static int32_t  g_fbFormat = 0;
static bool     g_flipSeen = false;
static bool     g_tileWarned = false;

static uint32_t rgb(uint8_t r, uint8_t g, uint8_t b) {
    if (g_fbFormat == (int32_t)0x80002200) {      // A8B8G8R8
        return 0xFF000000u | ((uint32_t)b << 16) | ((uint32_t)g << 8) | r;
    }
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;   // A8R8G8B8
}

static void fill_rect(uint32_t* px, int x0, int y0, int w, int h, uint32_t c) {
    for (int y = y0; y < y0 + h; y++) {
        if (y < 0 || (uint32_t)y >= g_fbH) continue;
        for (int x = x0; x < x0 + w; x++) {
            if (x < 0 || (uint32_t)x >= g_fbW) continue;
            px[(uint32_t)y * g_fbPitch + (uint32_t)x] = c;
        }
    }
}

// ImGui で描く (overlay_imgui.cpp)。パネルを CPU で描いて画面バッファにコピーする
void overlay_draw(void* fb, uint32_t pitch, int format, int x, int y, int count,
                  const char* const* names, const char* const* vals, const int* frac, int sel);

static void draw_menu(void* fb) {
    if (!fb || g_fbPitch == 0) return;
    if (g_fbTiling != 1) {
        if (!g_tileWarned) {
            g_tileWarned = true;
            notify_raw("[MOD] screen is tiled (tiling=%d): cannot draw", g_fbTiling);
        }
        return;
    }
    const char* names[ITEM_COUNT];
    const char* vals[ITEM_COUNT];
    int frac[ITEM_COUNT];
    static char buf[ITEM_COUNT][24];
    for (int i = 0; i < ITEM_COUNT; i++) {
        const MenuItem* it = &g_items[i];
        int v = *it->value;
        names[i] = it->name;
        if (it->type == MI_INT) {
            snprintf(buf[i], sizeof(buf[i]), "%d", v);
            vals[i] = buf[i];
            frac[i] = 100 * (v - it->min + 1) / (it->max - it->min + 1);
        } else {
            vals[i] = it->labels[v];
            frac[i] = -1;
        }
    }
    overlay_draw(fb, g_fbPitch, g_fbFormat, 40, 40, ITEM_COUNT, names, vals, frac, g_menuSel);
}

int32_t sceVideoOutRegisterBuffers_hook(int32_t handle, int32_t startIndex, void* const* addresses, int32_t bufferNum, const void* attribute) {
    int32_t ret = HOOK_CONTINUE(sceVideoOutRegisterBuffers, int32_t (*)(int32_t, int32_t, void* const*, int32_t, const void*),
                                handle, startIndex, addresses, bufferNum, attribute);
    if (ret == 0 && attribute && addresses) {
        const TurboVideoAttr* a = (const TurboVideoAttr*)attribute;
        g_fbStart = startIndex;
        g_fbCount = bufferNum > MAX_FB ? MAX_FB : bufferNum;
        for (int i = 0; i < g_fbCount; i++) g_fb[i] = addresses[i];
        g_fbW = a->width; g_fbH = a->height; g_fbPitch = a->pitchInPixel;
        g_fbTiling = a->tilingMode; g_fbFormat = a->pixelFormat;
        notify_raw("[MOD draw] buffers=%d %ux%u pitch=%u tiling=%d fmt=0x%x",
                   g_fbCount, g_fbW, g_fbH, g_fbPitch, g_fbTiling, g_fbFormat);
    }
    return ret;
}

int32_t sceVideoOutSubmitFlip_hook(int32_t handle, int32_t bufferIndex, uint32_t flipMode, int64_t flipArg) {
    if (!g_flipSeen) {
        g_flipSeen = true;
        notify_raw("[MOD draw] SubmitFlip is used");
    }
    if (g_menuOpen) {
        int idx = bufferIndex - g_fbStart;
        if (idx >= 0 && idx < g_fbCount) draw_menu(g_fb[idx]);
    }
    return HOOK_CONTINUE(sceVideoOutSubmitFlip, int32_t (*)(int32_t, int32_t, uint32_t, int64_t),
                         handle, bufferIndex, flipMode, flipArg);
}

// ---------------------------------------------------------------
// プラグインの読み込み / 解除
// ---------------------------------------------------------------
s32 attr_public plugin_load(s32 argc, const char* argv[]) {
    final_printf("[GoldHEN] <%s\\Ver.0x%08x> %s\n", g_pluginName, g_pluginVersion, __func__);
    boot_ver();
    load_config();

    char module[256];
    snprintf(module, 256, "/%s/common/lib/%s", sceKernelGetFsSandboxRandomWord(), "libScePad.sprx");
    int h = 0;
    sys_dynlib_load_prx(module, &h);

    scePadReadExtPatcher = (Patcher*)malloc(sizeof(Patcher));
    scePadReadStateExtPatcher = (Patcher*)malloc(sizeof(Patcher));
    Patcher_Construct(scePadReadExtPatcher);
    Patcher_Construct(scePadReadStateExtPatcher);

    uint8_t xor_ecx_ecx[5] = {0x31, 0xC9, 0x90, 0x90, 0x90};
    Patcher_Install_Patch(scePadReadExtPatcher, (uint64_t)scePadReadExt, xor_ecx_ecx, sizeof(xor_ecx_ecx));

    uint8_t xor_edx_edx[5] = {0x31, 0xD2, 0x90, 0x90, 0x90};
    Patcher_Install_Patch(scePadReadStateExtPatcher, (uint64_t)scePadReadStateExt, xor_edx_edx, sizeof(xor_edx_edx));

    HOOK32(scePadRead);
    HOOK32(scePadReadState);
    HOOK32(sceVideoOutRegisterBuffers);
    HOOK32(sceVideoOutSubmitFlip);

    return 0;
}

s32 attr_public plugin_unload(s32 argc, const char* argv[]) {
    final_printf("[GoldHEN] <%s\\Ver.0x%08x> %s\n", g_pluginName, g_pluginVersion, __func__);
    UNHOOK(scePadRead);
    UNHOOK(scePadReadState);
    UNHOOK(sceVideoOutRegisterBuffers);
    UNHOOK(sceVideoOutSubmitFlip);

    Patcher_Destroy(scePadReadExtPatcher);
    Patcher_Destroy(scePadReadStateExtPatcher);
    free(scePadReadExtPatcher);
    free(scePadReadStateExtPatcher);

    return 0;
}

s32 attr_module_hidden module_start(s64 argc, const void *args)
{
    return 0;
}

s32 attr_module_hidden module_stop(s64 argc, const void *args)
{
    return 0;
}
