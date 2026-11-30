// overlay_imgui.cpp — ImGui を CPU(ソフトウェア)で描いて、PS4の画面バッファにコピーする
// plugin_src/gamepad_helper/source/ に imgui の .cpp / .h と一緒に置く
// ※未コンパイル・未テスト

#include "imgui.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// ImGui が localtime_r を参照するが、PS4の libc には無いので、空の代わりを用意する
extern "C" struct tm* localtime_r(const time_t* t, struct tm* out) {
    (void)t;
    if (out) memset(out, 0, sizeof(*out));
    return out;
}

#define PANEL_W 560
#define PANEL_H 420

static bool      g_inited = false;
static uint32_t* g_buf = 0;                 // パネル用の描画バッファ (ImGuiの色の並び: R が下位バイト)
static int       g_W = PANEL_W, g_H = PANEL_H;
static unsigned char* g_tex = 0;            // フォント画像 (アルファのみ)
static int       g_texW = 0, g_texH = 0;
static int       g_texBpp = 1;              // 1=アルファのみ 4=RGBA

static inline int   imin(int a, int b) { return a < b ? a : b; }
static inline int   imax(int a, int b) { return a > b ? a : b; }
static inline float fmin3(float a, float b, float c) { float m = a < b ? a : b; return m < c ? m : c; }
static inline float fmax3(float a, float b, float c) { float m = a > b ? a : b; return m > c ? m : c; }

static void overlay_init(void) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = NULL;
    io.LogFilename = NULL;
    io.DeltaTime = 1.0f / 60.0f;
#if IMGUI_VERSION_NUM >= 19200
    // ImGui 1.92 以降: フォント画像はバックエンドが受け取る方式
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
    ImGui::GetStyle().FontScaleMain = 2.0f;            // 小さい文字を2倍にする
#else
    io.FontGlobalScale = 2.0f;                         // 小さい文字を2倍にする
    io.Fonts->GetTexDataAsAlpha8(&g_tex, &g_texW, &g_texH);
    g_texBpp = 1;
#endif

    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 0.0f;
    st.AntiAliasedFill = false;
    st.AntiAliasedLines = false;
    st.Colors[ImGuiCol_WindowBg].w = 1.0f;             // 背景は不透明 (画面バッファは書き込み専用で使う)

    g_buf = (uint32_t*)malloc((size_t)PANEL_W * PANEL_H * 4);
    g_inited = (g_buf != 0);
}

// 三角形を1つ描く (頂点色 × フォント画像のアルファ)
static void draw_tri(const ImDrawVert* a, const ImDrawVert* b, const ImDrawVert* c, const ImVec4& clip) {
    float x0 = a->pos.x, y0 = a->pos.y, x1 = b->pos.x, y1 = b->pos.y, x2 = c->pos.x, y2 = c->pos.y;
    float area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    if (area == 0.0f) return;
    float inv = 1.0f / area;

    int ix0 = imax(imax((int)fmin3(x0, x1, x2), (int)clip.x), 0);
    int ix1 = imin(imin((int)fmax3(x0, x1, x2) + 1, (int)clip.z), g_W);
    int iy0 = imax(imax((int)fmin3(y0, y1, y2), (int)clip.y), 0);
    int iy1 = imin(imin((int)fmax3(y0, y1, y2) + 1, (int)clip.w), g_H);

    for (int y = iy0; y < iy1; y++) {
        float py = y + 0.5f;
        for (int x = ix0; x < ix1; x++) {
            float px = x + 0.5f;
            float w0 = ((x1 - px) * (y2 - py) - (x2 - px) * (y1 - py)) * inv;
            float w1 = ((x2 - px) * (y0 - py) - (x0 - px) * (y2 - py)) * inv;
            float w2 = 1.0f - w0 - w1;
            if (w0 < -0.0001f || w1 < -0.0001f || w2 < -0.0001f) continue;

            float r  = ((a->col >> 0) & 255) * w0 + ((b->col >> 0) & 255) * w1 + ((c->col >> 0) & 255) * w2;
            float g  = ((a->col >> 8) & 255) * w0 + ((b->col >> 8) & 255) * w1 + ((c->col >> 8) & 255) * w2;
            float bl = ((a->col >> 16) & 255) * w0 + ((b->col >> 16) & 255) * w1 + ((c->col >> 16) & 255) * w2;
            float al = ((a->col >> 24) & 255) * w0 + ((b->col >> 24) & 255) * w1 + ((c->col >> 24) & 255) * w2;

            float u = a->uv.x * w0 + b->uv.x * w1 + c->uv.x * w2;
            float v = a->uv.y * w0 + b->uv.y * w1 + c->uv.y * w2;
            int tx = imin(imax((int)(u * g_texW), 0), g_texW - 1);
            int ty = imin(imax((int)(v * g_texH), 0), g_texH - 1);
            float ta = g_tex[(ty * g_texW + tx) * g_texBpp + (g_texBpp == 4 ? 3 : 0)] / 255.0f;

            float sa = (al / 255.0f) * ta;
            if (sa <= 0.0f) continue;

            uint32_t d = g_buf[y * g_W + x];
            float dr = (float)((d >> 0) & 255), dg = (float)((d >> 8) & 255), db = (float)((d >> 16) & 255), da = (float)((d >> 24) & 255);
            float or_ = r * sa + dr * (1.0f - sa);
            float og  = g * sa + dg * (1.0f - sa);
            float ob  = bl * sa + db * (1.0f - sa);
            float oa  = 255.0f * sa + da * (1.0f - sa);
            g_buf[y * g_W + x] = ((uint32_t)oa << 24) | ((uint32_t)ob << 16) | ((uint32_t)og << 8) | (uint32_t)or_;
        }
    }
}

static void render_draw_data(ImDrawData* dd) {
#if IMGUI_VERSION_NUM >= 19200
    // フォント画像の作成・更新の依頼に答える (CPU描画なので、画像はそのまま読む)
    if (dd->Textures) {
        for (int i = 0; i < dd->Textures->Size; i++) {
            ImTextureData* t = (*dd->Textures)[i];
            if (t->Status == ImTextureStatus_WantCreate) {
                t->SetTexID((ImTextureID)(intptr_t)t);
                t->SetStatus(ImTextureStatus_OK);
            } else if (t->Status == ImTextureStatus_WantUpdates) {
                t->SetStatus(ImTextureStatus_OK);
            } else if (t->Status == ImTextureStatus_WantDestroy && t->UnusedFrames > 0) {
                t->SetTexID(ImTextureID_Invalid);
                t->SetStatus(ImTextureStatus_Destroyed);
            }
        }
    }
    const int listCount = dd->CmdLists.Size;
#else
    const int listCount = dd->CmdListsCount;
#endif
    for (int n = 0; n < listCount; n++) {
        const ImDrawList* list = dd->CmdLists[n];
        for (int ci = 0; ci < list->CmdBuffer.Size; ci++) {
            const ImDrawCmd* cmd = &list->CmdBuffer[ci];
            if (cmd->UserCallback) continue;
#if IMGUI_VERSION_NUM >= 19200
            ImTextureData* t = (ImTextureData*)(intptr_t)cmd->GetTexID();
            if (!t || !t->Pixels) continue;
            g_tex = (unsigned char*)t->Pixels;
            g_texW = t->Width;
            g_texH = t->Height;
            g_texBpp = t->BytesPerPixel;
#endif
            const ImDrawVert* vtx = list->VtxBuffer.Data + cmd->VtxOffset;
            const ImDrawIdx*  idx = list->IdxBuffer.Data + cmd->IdxOffset;
            for (unsigned int i = 0; i + 2 < cmd->ElemCount; i += 3) {
                draw_tri(&vtx[idx[i]], &vtx[idx[i + 1]], &vtx[idx[i + 2]], cmd->ClipRect);
            }
        }
    }
}

extern "C" void overlay_draw(void* fb, uint32_t pitch, int format, int x0, int y0, int count,
                             const char* const* names, const char* const* vals, const int* frac, int sel) {
    if (!fb) return;
    if (!g_inited) {
        overlay_init();
        if (!g_inited) return;
    }

    g_W = PANEL_W;
    g_H = count * 44 + 24;
    if (g_H > PANEL_H) g_H = PANEL_H;
    memset(g_buf, 0, (size_t)g_W * g_H * 4);

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)g_W, (float)g_H);

    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2((float)g_W, (float)g_H));
    ImGui::Begin("##turbo", NULL,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav);
    for (int i = 0; i < count; i++) {
        ImGui::Selectable(names[i], i == sel, 0, ImVec2(300, 0));
        ImGui::SameLine();
        if (frac[i] >= 0) {
            ImGui::ProgressBar(frac[i] / 100.0f, ImVec2(160, 0), vals[i]);
        } else {
            ImGui::Text("%s", vals[i]);
        }
    }
    ImGui::End();
    ImGui::Render();
    render_draw_data(ImGui::GetDrawData());

    // 画面バッファへコピー (不透明な点だけ。バッファは読まない)
    uint32_t* dst = (uint32_t*)fb;
    bool swap = (format != (int)0x80002200);     // A8R8G8B8 のときは R と B を入れ替える
    for (int y = 0; y < g_H; y++) {
        for (int x = 0; x < g_W; x++) {
            uint32_t c = g_buf[y * g_W + x];
            if ((c >> 24) != 0xFF) continue;
            if (swap) {
                c = (c & 0xFF00FF00u) | ((c & 0xFFu) << 16) | ((c >> 16) & 0xFFu);
            }
            dst[(uint32_t)(y0 + y) * pitch + (uint32_t)(x0 + x)] = c;
        }
    }
}
