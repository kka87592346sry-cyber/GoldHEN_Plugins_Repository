// turbo (連打) plugin + 通知メニュー v2.01
// L3+R3 : メニューの開閉
// メニュー中 : 上下=項目選択 / 左右=値変更 (ゲームには入力が届かない)
// L1+R1+L3 : 連打オン/オフ (メニュー外)
// 起動後の最初の入力時に "loaded" 通知が出ます (出なければ通知かフックの問題)
// L3を単独でクリック: ループ開始/停止 = 四角を押しっぱなし + 10分ごとにスティックを 前 → 後ろ → 前 ...
// 毎時マクロ(メニュー5/5 または turbo.ini の hourly=1 でオン):
//   1時間に1回 OPTIONS → 30秒後 L1 → 上5秒押し → 2秒後 下 → 丸 → 2分後 三角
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
attr_public const char* g_pluginDesc = "Turbo (rapid fire) with notification menu";
attr_public const char* g_pluginAuth = "turbo";
attr_public u32 g_pluginVersion = 0x00000201;

HOOK_INIT(scePadRead);
HOOK_INIT(scePadReadState);

Patcher* scePadReadExtPatcher;
Patcher* scePadReadStateExtPatcher;

// ===== 設定 =====
#define MENU_COMBO   (SCE_PAD_BUTTON_L3 | SCE_PAD_BUTTON_R3)
#define LOOP_INTERVAL_US 600000000ULL   // 10分
#define LOOP_NUDGE_US    500000ULL      // スティックを倒す長さ 0.5秒
#define HOUR_INTERVAL_US 3600000000ULL  // 1時間
#define TOGGLE_COMBO (SCE_PAD_BUTTON_L1 | SCE_PAD_BUTTON_R1 | SCE_PAD_BUTTON_L3)
// ================

typedef struct {
    int type; int reqId; int priority; int msgId; int targetId; int userId;
    int unk1; int unk2; int appId; int errorNum; int unk3;
    uint8_t useIconImageUri;
    char message[1024];
    char iconImageUri[1024];
    char unk[1024];
} TurboNotifyReq;

static void turbo_notify(const char* fmt, ...) {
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

typedef struct { uint32_t bit; const char* name; } BtnEntry;
static const BtnEntry k_buttons[] = {
    {SCE_PAD_BUTTON_CROSS, "CROSS"},   {SCE_PAD_BUTTON_CIRCLE, "CIRCLE"},
    {SCE_PAD_BUTTON_SQUARE, "SQUARE"}, {SCE_PAD_BUTTON_TRIANGLE, "TRIANGLE"},
    {SCE_PAD_BUTTON_L1, "L1"},         {SCE_PAD_BUTTON_R1, "R1"},
    {SCE_PAD_BUTTON_L2, "L2"},         {SCE_PAD_BUTTON_R2, "R2"},
};
#define BTN_COUNT ((int)(sizeof(k_buttons) / sizeof(k_buttons[0])))

static int  g_btnIndex = 5;      // 5 = R1 (連打するボタン)
static int  g_frames = 2;       // 1〜6 (小さいほど速い)
static bool g_turboOn = false;

static bool g_greeted = false;
static bool g_menuOpen = false;
static int  g_menuSel = 0;      // 0=ボタン 1=速さ 2=オン/オフ
static bool g_menuComboHeld = false;
static bool g_toggleHeld = false;
static bool g_loopOn = false;        // ループ (四角長押し + 10分ごとに前/後ろ)
static uint64_t g_loopNext = 0;
static uint64_t g_loopNudgeEnd = 0;
static bool g_loopForward = true;    // 次に倒す向き
static bool g_l3Down = false;
static bool g_l3Tainted = false;

// ---- 毎時マクロ ----
#define TAP_US 200000ULL                 // ボタン1回押す長さ 0.2秒
#define SEC_US 1000000ULL
typedef struct { uint32_t buttons; uint64_t us; } MacroStep;
static const MacroStep k_macro[] = {
    {SCE_PAD_BUTTON_OPTIONS,  TAP_US},        // オプションボタン
    {0,                       30 * SEC_US},   // 30秒待つ
    {SCE_PAD_BUTTON_L1,       TAP_US},        // L1
    {SCE_PAD_BUTTON_UP,       5 * SEC_US},    // 十字キー上を5秒押す
    {0,                       2 * SEC_US},    // 2秒待つ
    {SCE_PAD_BUTTON_DOWN,     TAP_US},        // 十字キー下を1回
    {0,                       TAP_US},
    {SCE_PAD_BUTTON_CIRCLE,   TAP_US},        // 丸
    {0,                       120 * SEC_US},  // 2分待つ
    {SCE_PAD_BUTTON_TRIANGLE, TAP_US},        // 三角
};
#define MACRO_COUNT ((int)(sizeof(k_macro) / sizeof(k_macro[0])))
static bool     g_hourOn = false;
static int      g_mStep = -1;            // -1 = 待機中
static uint64_t g_mStepEnd = 0;
static uint64_t g_mNext = 0;

uint64_t sceKernelGetProcessTime(void);

static void loop_set(bool on) {
    g_loopOn = on;
    g_loopNudgeEnd = 0;
    g_loopForward = true;
    g_loopNext = on ? sceKernelGetProcessTime() + LOOP_INTERVAL_US : 0;
    turbo_notify("[Turbo] loop %s", on ? "START (SQUARE hold, stick every 10min)" : "STOP");
}

static void macro_set(bool on) {
    g_hourOn = on;
    g_mStep = -1;
    g_mNext = 0;   // 最初の入力時から1時間後に初回実行
    turbo_notify("[Turbo] hourly macro %s", on ? "ON (every 1h)" : "OFF");
}

static uint32_t g_prev = 0;
static uint32_t g_frame = 0;


// ---- /data/GoldHEN/turbo.ini の読み込み (turbo_config.html で作成) ----
static void load_config(void) {
    FILE* f = fopen("/data/GoldHEN/turbo.ini", "r");
    if (!f) return;
    char line[64];
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "button=", 7) == 0) {
            for (int i = 0; i < BTN_COUNT; i++) {
                if (strncmp(line + 7, k_buttons[i].name, strlen(k_buttons[i].name)) == 0) {
                    g_btnIndex = i;
                    break;
                }
            }
        } else if (strncmp(line, "speed=", 6) == 0) {
            int v = atoi(line + 6);
            if (v >= 1 && v <= 6) g_frames = v;
        } else if (strncmp(line, "loop=", 5) == 0) {
            g_loopOn = (atoi(line + 5) != 0);
            if (g_loopOn) g_loopNext = 0;   // 最初の入力時に開始
        } else if (strncmp(line, "turbo=", 6) == 0) {
            g_turboOn = (atoi(line + 6) != 0);
        } else if (strncmp(line, "hourly=", 7) == 0) {
            g_hourOn = (atoi(line + 7) != 0);
        }
    }
    fclose(f);
}

static void show_item(void) {
    if (g_menuSel == 0) {
        turbo_notify("[Turbo menu] 1/5 Button: %s  (Up/Down=item Left/Right=change)", k_buttons[g_btnIndex].name);
    } else if (g_menuSel == 1) {
        turbo_notify("[Turbo menu] 2/5 Speed: %d  (1=fast 6=slow)", g_frames);
    } else if (g_menuSel == 2) {
        turbo_notify("[Turbo menu] 3/5 Turbo: %s", g_turboOn ? "ON" : "OFF");
    } else if (g_menuSel == 3) {
        turbo_notify("[Turbo menu] 4/5 Loop (L3 click): %s", g_loopOn ? "ON" : "OFF");
    } else {
        turbo_notify("[Turbo menu] 5/5 Hourly macro: %s", g_hourOn ? "ON" : "OFF");
    }
}

static void menu_input(uint32_t pressed) {
    if (pressed & SCE_PAD_BUTTON_UP)   { g_menuSel = (g_menuSel + 4) % 5; show_item(); }
    if (pressed & SCE_PAD_BUTTON_DOWN) { g_menuSel = (g_menuSel + 1) % 5; show_item(); }

    int dir = 0;
    if (pressed & SCE_PAD_BUTTON_RIGHT) dir = 1;
    if (pressed & SCE_PAD_BUTTON_LEFT)  dir = -1;
    if (dir == 0) return;

    if (g_menuSel == 0) {
        g_btnIndex = (g_btnIndex + dir + BTN_COUNT) % BTN_COUNT;
    } else if (g_menuSel == 1) {
        g_frames += dir;
        if (g_frames < 1) g_frames = 1;
        if (g_frames > 6) g_frames = 6;
    } else if (g_menuSel == 2) {
        g_turboOn = !g_turboOn;
        g_frame = 0;
    } else if (g_menuSel == 3) {
        loop_set(!g_loopOn);
    } else {
        macro_set(!g_hourOn);
    }
    show_item();
}


// ---- ループ: 四角を押しっぱなし + 10分ごとに スティックを 前 → 後ろ → 前 ... ----
static void loop_apply(ScePadData* pData) {
    if (!g_loopOn) return;
    uint64_t t = sceKernelGetProcessTime();
    if (g_loopNext == 0) g_loopNext = t + LOOP_INTERVAL_US;

    pData->buttons |= SCE_PAD_BUTTON_SQUARE;

    if (g_loopNudgeEnd == 0 && t >= g_loopNext) {
        g_loopNudgeEnd = t + LOOP_NUDGE_US;
    }
    if (g_loopNudgeEnd != 0) {
        if (t < g_loopNudgeEnd) {
            pData->leftStick.y = g_loopForward ? 0 : 255;   // 0=前(上) 255=後ろ(下)
        } else {
            g_loopNudgeEnd = 0;
            g_loopForward = !g_loopForward;
            g_loopNext = t + LOOP_INTERVAL_US;
        }
    }
}

// ---- 毎時マクロ: OPTIONS → 30秒後 L1 → 上5秒 → 2秒後 下 → 丸 → 2分後 三角 ----
static void macro_apply(ScePadData* pData) {
    if (!g_hourOn) return;
    uint64_t t = sceKernelGetProcessTime();
    if (g_mNext == 0) g_mNext = t + HOUR_INTERVAL_US;

    if (g_mStep < 0) {
        if (t < g_mNext) return;
        g_mStep = 0;
        g_mStepEnd = t + k_macro[0].us;
        g_mNext = t + HOUR_INTERVAL_US;   // 次回は開始から1時間後
    }
    while (g_mStep >= 0 && t >= g_mStepEnd) {
        g_mStep++;
        if (g_mStep >= MACRO_COUNT) { g_mStep = -1; break; }
        g_mStepEnd += k_macro[g_mStep].us;
    }
    if (g_mStep >= 0) pData->buttons |= k_macro[g_mStep].buttons;
}

static void turbo_apply(ScePadData* pData) {
    uint32_t b = pData->buttons;
    uint32_t pressed = b & ~g_prev;
    g_prev = b;

    if (!g_greeted) {
        g_greeted = true;
        turbo_notify("[Turbo] loaded  L3+R3=menu  L1+R1+L3=turbo");
    }

    bool menuCombo = (b & MENU_COMBO) == MENU_COMBO;
    if (menuCombo && !g_menuComboHeld) {
        g_menuOpen = !g_menuOpen;
        if (g_menuOpen) {
            turbo_notify("[Turbo menu] OPEN");
            show_item();
        } else {
            turbo_notify("[Turbo menu] CLOSED");
        }
    }
    g_menuComboHeld = menuCombo;

    // 開閉コマンド自体はゲームに渡さない
    if (menuCombo) {
        pData->buttons &= ~MENU_COMBO;
    }

    // L3を単独でクリック(離したとき)でループのオン/オフ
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
            if (!g_l3Tainted && !g_menuOpen) loop_set(!g_loopOn);
        }
    }

    if (g_menuOpen) {
        if (!menuCombo) menu_input(pressed);
        pData->buttons = 0;
        return;
    }

    bool toggle = (b & TOGGLE_COMBO) == TOGGLE_COMBO;
    if (toggle && !g_toggleHeld) {
        g_turboOn = !g_turboOn;
        g_frame = 0;
        turbo_notify("[Turbo] %s (%s)", g_turboOn ? "ON" : "OFF", k_buttons[g_btnIndex].name);
    }
    g_toggleHeld = toggle;

    loop_apply(pData);
    macro_apply(pData);

    if (!g_turboOn) return;

    uint32_t phase = g_frame % (uint32_t)(g_frames * 2);
    g_frame++;
    if (phase < (uint32_t)g_frames) {
        pData->buttons |= k_buttons[g_btnIndex].bit;
    } else {
        pData->buttons &= ~k_buttons[g_btnIndex].bit;
    }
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

    return 0;
}

s32 attr_public plugin_unload(s32 argc, const char* argv[]) {
    final_printf("[GoldHEN] <%s\\Ver.0x%08x> %s\n", g_pluginName, g_pluginVersion, __func__);
    UNHOOK(scePadRead);
    UNHOOK(scePadReadState);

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
