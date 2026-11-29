// turbo (連打) plugin + 通知メニュー v2.01
// L1+R1+OPTIONS : メニューの開閉
// メニュー中 : 上下=項目選択 / 左右=値変更 (ゲームには入力が届かない)
// L3+R3 : 連打オン/オフ (メニュー外)
// 起動後の最初の入力時に "loaded" 通知が出ます (出なければ通知かフックの問題)
// 段階1: メニューを開くと、画面左上に赤い四角を描く確認版 (linearバッファのみ)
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
HOOK_INIT(sceVideoOutRegisterBuffers);
HOOK_INIT(sceVideoOutSubmitFlip);

Patcher* scePadReadExtPatcher;
Patcher* scePadReadStateExtPatcher;

// ===== 設定 =====
#define MENU_COMBO   (SCE_PAD_BUTTON_L1 | SCE_PAD_BUTTON_R1 | SCE_PAD_BUTTON_OPTIONS)
#define TOGGLE_COMBO (SCE_PAD_BUTTON_L3 | SCE_PAD_BUTTON_R3)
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
        } else if (strncmp(line, "turbo=", 6) == 0) {
            g_turboOn = (atoi(line + 6) != 0);
        }
    }
    fclose(f);
}

static void show_item(void) {
    if (g_menuSel == 0) {
        turbo_notify("[Turbo menu] 1/3 Button: %s  (Up/Down=item Left/Right=change)", k_buttons[g_btnIndex].name);
    } else if (g_menuSel == 1) {
        turbo_notify("[Turbo menu] 2/3 Speed: %d  (1=fast 6=slow)", g_frames);
    } else {
        turbo_notify("[Turbo menu] 3/3 Turbo: %s", g_turboOn ? "ON" : "OFF");
    }
}

static void menu_input(uint32_t pressed) {
    if (pressed & SCE_PAD_BUTTON_UP)   { g_menuSel = (g_menuSel + 2) % 3; show_item(); }
    if (pressed & SCE_PAD_BUTTON_DOWN) { g_menuSel = (g_menuSel + 1) % 3; show_item(); }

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
    } else {
        g_turboOn = !g_turboOn;
        g_frame = 0;
    }
    show_item();
}

static void turbo_apply(ScePadData* pData) {
    uint32_t b = pData->buttons;
    uint32_t pressed = b & ~g_prev;
    g_prev = b;

    if (!g_greeted) {
        g_greeted = true;
        turbo_notify("[Turbo] loaded  L1+R1+OPTIONS=menu  L3+R3=turbo");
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


// ---- 画面描画 (段階1: 隅に四角を描く確認版) ----
int32_t sceVideoOutRegisterBuffers(int32_t handle, int32_t startIndex, void* const* addresses, int32_t bufferNum, const void* attribute);
int32_t sceVideoOutSubmitFlip(int32_t handle, int32_t bufferIndex, uint32_t flipMode, int64_t flipArg);

typedef struct {
    int32_t  pixelFormat;
    int32_t  tilingMode;     // 0=tile(崩れる) 1=linear(描ける)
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
        turbo_notify("[Turbo draw] buffers=%d %ux%u pitch=%u tiling=%d fmt=0x%x",
                     g_fbCount, g_fbW, g_fbH, g_fbPitch, g_fbTiling, g_fbFormat);
    }
    return ret;
}

static void draw_test_square(void* fb) {
    if (!fb || g_fbTiling != 1 || g_fbPitch == 0) return;   // linearのときだけ描く
    uint32_t* px = (uint32_t*)fb;
    for (uint32_t y = 20; y < 84 && y < g_fbH; y++) {
        for (uint32_t x = 20; x < 84 && x < g_fbW; x++) {
            px[y * g_fbPitch + x] = 0xFFFF0000;   // 赤 (形式により色は変わる)
        }
    }
}

int32_t sceVideoOutSubmitFlip_hook(int32_t handle, int32_t bufferIndex, uint32_t flipMode, int64_t flipArg) {
    if (!g_flipSeen) {
        g_flipSeen = true;
        turbo_notify("[Turbo draw] SubmitFlip is used");
    }
    if (g_menuOpen) {
        int idx = bufferIndex - g_fbStart;
        if (idx >= 0 && idx < g_fbCount) draw_test_square(g_fb[idx]);
    }
    return HOOK_CONTINUE(sceVideoOutSubmitFlip, int32_t (*)(int32_t, int32_t, uint32_t, int64_t),
                         handle, bufferIndex, flipMode, flipArg);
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
