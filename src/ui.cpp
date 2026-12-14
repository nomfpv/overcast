#include "ui.h"
#include "gpu.h"
#include "kinetic.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include <dwmapi.h>
#include <map>
#include <cstdarg>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace ui {
namespace {
HWND g_hwnd{};
ComPtr<IDXGISwapChain1> g_swap;
ComPtr<ID3D11RenderTargetView> g_rtv;
bool g_visible = false;
UINT g_resizeW = 0, g_resizeH = 0;
void (*g_tick)() = nullptr;
float g_sc = 1;                       // DPI scale
ImFont *g_fText{}, *g_fMono{}, *g_fTitle{};
int g_tab = 0;

// one calm, dark palette with a single muted red accent
constexpr ImU32 kBg = IM_COL32(13, 14, 17, 255);
constexpr ImU32 kPanel = IM_COL32(21, 23, 28, 255);
constexpr ImU32 kLine = IM_COL32(38, 41, 49, 255);
constexpr ImU32 kText = IM_COL32(224, 226, 232, 255);
constexpr ImU32 kDim = IM_COL32(126, 132, 144, 255);
constexpr ImU32 kFaint = IM_COL32(84, 89, 100, 255);
constexpr ImU32 kAccent = IM_COL32(204, 88, 90, 255);
constexpr ImU32 kAccentDeep = IM_COL32(132, 56, 60, 255);
ImVec4 V4(ImU32 c) { return ImGui::ColorConvertU32ToFloat4(c); }
ImU32 Alpha(ImU32 c, float a) { return (c & 0x00ffffff) | ((ImU32)(Clamp01(a) * 255.0f) << 24); }
float S(float v) { return v * g_sc; }

LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (ImGui_ImplWin32_WndProcHandler(h, m, w, l)) return 1;
    switch (m) {
    case WM_SIZE:
        if (w != SIZE_MINIMIZED) { g_resizeW = LOWORD(l); g_resizeH = HIWORD(l); }
        return 0;
    case WM_GETMINMAXINFO: {
        auto* mm = (MINMAXINFO*)l;
        mm->ptMinTrackSize.x = (LONG)S(440);
        mm->ptMinTrackSize.y = (LONG)S(560);
        return 0;
    }
    case WM_ENTERSIZEMOVE:
        SetTimer(h, 1, 1, nullptr);
        return 0;
    case WM_EXITSIZEMOVE:
        KillTimer(h, 1);
        return 0;
    case WM_TIMER:
        if (w == 1 && g_tick) g_tick();
        return 0;
    case WM_CLOSE:
        ShowWindow(h, SW_HIDE);
        g_visible = false;
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

void CreateRT() {
    ComPtr<ID3D11Texture2D> back;
    g_swap->GetBuffer(0, IID_PPV_ARGS(&back));
    g_gpu.device->CreateRenderTargetView(back.Get(), nullptr, &g_rtv);
}

void Style() {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 0; s.FrameRounding = 6; s.GrabRounding = 6; s.PopupRounding = 8; s.ChildRounding = 8; s.ScrollbarRounding = 8;
    s.FramePadding = ImVec2(10, 6); s.ItemSpacing = ImVec2(8, 6); s.WindowPadding = ImVec2(18, 14);
    s.GrabMinSize = 9; s.WindowBorderSize = 0; s.FrameBorderSize = 0; s.PopupBorderSize = 1; s.ScrollbarSize = 9;
    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = V4(kBg);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = V4(IM_COL32(24, 26, 32, 252));
    c[ImGuiCol_Border] = V4(kLine);
    c[ImGuiCol_Text] = V4(kText);
    c[ImGuiCol_TextDisabled] = V4(kDim);
    c[ImGuiCol_FrameBg] = V4(IM_COL32(27, 29, 35, 255));
    c[ImGuiCol_FrameBgHovered] = V4(IM_COL32(35, 38, 46, 255));
    c[ImGuiCol_FrameBgActive] = V4(IM_COL32(42, 45, 54, 255));
    c[ImGuiCol_SliderGrab] = V4(kAccent);
    c[ImGuiCol_SliderGrabActive] = V4(kAccent);
    c[ImGuiCol_CheckMark] = V4(kAccent);
    c[ImGuiCol_Button] = V4(IM_COL32(30, 32, 39, 255));
    c[ImGuiCol_ButtonHovered] = V4(IM_COL32(42, 45, 54, 255));
    c[ImGuiCol_ButtonActive] = V4(kAccentDeep);
    c[ImGuiCol_Header] = V4(IM_COL32(34, 37, 45, 255));
    c[ImGuiCol_HeaderHovered] = V4(IM_COL32(44, 47, 57, 255));
    c[ImGuiCol_HeaderActive] = V4(kAccentDeep);
    c[ImGuiCol_Separator] = V4(kLine);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = V4(IM_COL32(44, 47, 56, 255));
    c[ImGuiCol_ScrollbarGrabHovered] = V4(IM_COL32(60, 64, 75, 255));
    c[ImGuiCol_ScrollbarGrabActive] = V4(IM_COL32(74, 78, 90, 255));
    c[ImGuiCol_TextSelectedBg] = V4(Alpha(kAccent, 0.35f));
    c[ImGuiCol_NavHighlight] = ImVec4(0, 0, 0, 0);
    s.ScaleAllSizes(g_sc);
}

// ---------------------------------------------------------------- start with Windows

const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

bool AutoStartGet() {
    wchar_t buf[MAX_PATH + 8];
    DWORD size = sizeof buf;
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"overcast", RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS;
}

void AutoStartSet(bool on) {
    if (on) {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring v = L"\"" + std::wstring(exe) + L"\"";
        RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, L"overcast", REG_SZ, v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, L"overcast");
    }
}

// ---------------------------------------------------------------- widgets

Settings g_def;                // defaults, for double-click reset
Settings* g_cur = nullptr;
ImGuiID g_holdId = 0;          // slider that must ignore the mouse until it is released
bool g_dragOk = false;

template <class T> bool DefaultOf(T* v, T& out) {
    auto off = (const char*)v - (const char*)g_cur;
    if (!g_cur || off < 0 || off + (ptrdiff_t)sizeof(T) > (ptrdiff_t)sizeof(Settings)) return false;
    out = *(const T*)((const char*)&g_def + off);
    return true;
}

void TextAt(ImDrawList* dl, ImFont* f, ImVec2 p, ImU32 col, const char* text, const char* end = nullptr) {
    dl->AddText(f, f->FontSize, p, col, text, end);
}
ImVec2 Measure(ImFont* f, const char* text, const char* end = nullptr) { return f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, text, end); }

// A row: label on the left, a thin track with a round knob, the value on the right. Double-click resets.
bool Slider(const char* label, float* v, float lo = 0, float hi = 1) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();
    const float w = ImGui::GetContentRegionAvail().x, h = S(27);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    ImGui::InvisibleButton("##s", ImVec2(w, h));
    const ImGuiID id = ImGui::GetItemID();
    const bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
    const float x0 = p.x + w * 0.41f, x1 = p.x + w - S(44), cy = p.y + h * 0.5f;
    bool changed = false;
    if (ImGui::IsItemActivated()) g_dragOk = io.MousePos.x >= x0 - S(10);
    if (!act && g_holdId == id) g_holdId = 0;
    float def;
    if (hov && ImGui::IsMouseDoubleClicked(0) && DefaultOf(v, def)) {
        if (*v != def) { *v = def; changed = true; }
        g_holdId = id;
    } else if (act && g_dragOk && g_holdId != id) {
        float t = Clamp01((io.MousePos.x - x0) / (x1 - x0));
        float nv = lo + t * (hi - lo);
        if (lo < 0 && std::fabs(nv) < 0.025f * (hi - lo)) nv = 0;      // signed sliders catch at zero
        if (nv != *v) { *v = nv; changed = true; }
    }
    if (hov && !act) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);

    const char* end = strstr(label, "##");
    TextAt(dl, g_fText, ImVec2(p.x, cy - g_fText->FontSize * 0.5f - S(1)), hov || act ? kText : kDim, label, end);
    const float t = Clamp01((*v - lo) / (hi - lo));
    const float kx = x0 + (x1 - x0) * t, ox = lo < 0 ? x0 + (x1 - x0) * Clamp01(-lo / (hi - lo)) : x0;
    dl->AddRectFilled(ImVec2(x0, cy - S(1.5f)), ImVec2(x1, cy + S(1.5f)), kLine, S(2));
    dl->AddRectFilled(ImVec2(std::min(ox, kx), cy - S(1.5f)), ImVec2(std::max(ox, kx), cy + S(1.5f)), act ? kAccent : Alpha(kAccent, hov ? 0.95f : 0.8f), S(2));
    if (lo < 0) dl->AddRectFilled(ImVec2(ox - S(0.5f), cy - S(4)), ImVec2(ox + S(0.5f), cy + S(4)), kFaint);
    dl->AddCircleFilled(ImVec2(kx, cy), S(act ? 6.5f : hov ? 6.0f : 5.0f), kBg, 24);
    dl->AddCircleFilled(ImVec2(kx, cy), S(act ? 5.0f : hov ? 4.5f : 3.6f), act || hov ? IM_COL32(244, 238, 236, 255) : IM_COL32(206, 204, 208, 255), 24);
    char val[16];
    if (lo == 0 && hi == 1) snprintf(val, sizeof val, "%d", (int)std::lround(*v * 100));
    else snprintf(val, sizeof val, "%.2f", *v);
    ImVec2 ts = Measure(g_fMono, val);
    TextAt(dl, g_fMono, ImVec2(p.x + w - ts.x, cy - ts.y * 0.5f), hov || act ? kText : kFaint, val);
    ImGui::PopID();
    return changed;
}

// A switch, with its label on the left.
bool Toggle(const char* label, bool* v) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x, h = S(29);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    bool clicked = ImGui::InvisibleButton("##t", ImVec2(w, h));
    const ImGuiID id = ImGui::GetItemID();
    const bool hov = ImGui::IsItemHovered();
    if (clicked) *v = !*v;
    // the knob glides
    ImGuiStorage* st = ImGui::GetStateStorage();
    float a = st->GetFloat(id, *v ? 1.0f : 0.0f);
    a = Approach(a, *v ? 1.0f : 0.0f, 18.0f, ImGui::GetIO().DeltaTime);
    st->SetFloat(id, a);
    const float cy = p.y + h * 0.5f, sw = S(32), sh = S(17), sx = p.x + w - sw;
    TextAt(dl, g_fText, ImVec2(p.x, cy - g_fText->FontSize * 0.5f - S(1)), hov || *v ? kText : kDim, label, strstr(label, "##"));
    ImVec4 off = V4(IM_COL32(40, 43, 52, 255)), on = V4(kAccent);
    ImU32 track = ImGui::ColorConvertFloat4ToU32(ImVec4(Lerp(off.x, on.x, a), Lerp(off.y, on.y, a), Lerp(off.z, on.z, a), 1));
    dl->AddRectFilled(ImVec2(sx, cy - sh * 0.5f), ImVec2(sx + sw, cy + sh * 0.5f), track, sh * 0.5f);
    dl->AddCircleFilled(ImVec2(sx + sh * 0.5f + (sw - sh) * a, cy), sh * 0.5f - S(2.5f), IM_COL32(244, 240, 238, 255), 20);
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::PopID();
    return clicked;
}

bool Choice(const char* label, int* v, const char* const* items, int count) {
    const float w = ImGui::GetContentRegionAvail().x;
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(V4(kDim), "%s", label);
    ImGui::SameLine(w * 0.41f);
    ImGui::SetNextItemWidth(-1);
    ImGui::PushID(label);
    int cur = std::clamp(*v, 0, count - 1);
    bool changed = false;
    if (ImGui::BeginCombo("##c", items[cur], ImGuiComboFlags_HeightLarge)) {
        for (int i = 0; i < count; i++) {
            if (ImGui::Selectable(items[i], i == cur)) { *v = i; changed = true; }
            if (i == cur) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
    return changed;
}

void Section(const char* title) {
    ImGui::Dummy(ImVec2(0, S(8)));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    ImVec2 ts = Measure(g_fMono, title);
    TextAt(dl, g_fMono, p, kAccent, title);
    dl->AddRectFilled(ImVec2(p.x + ts.x + S(10), p.y + ts.y * 0.5f), ImVec2(p.x + w, p.y + ts.y * 0.5f + S(1)), kLine);
    ImGui::Dummy(ImVec2(w, ts.y + S(3)));
}

// A section that folds: the essentials start open, the fine-tuning starts closed, so a tab reads at a glance.
// The header shows a short summary on the right while it is folded. Open state is remembered for the session.
bool Fold(const char* title, bool defaultOpen, const char* summary = nullptr) {
    ImGui::Dummy(ImVec2(0, S(6)));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    ImVec2 ts = Measure(g_fMono, title);
    ImGui::PushID(title);
    ImGuiStorage* st = ImGui::GetStateStorage();
    ImGuiID id = ImGui::GetID("##fold");
    bool open = st->GetBool(id, defaultOpen);
    if (ImGui::InvisibleButton("##fold", ImVec2(w, ts.y + S(8)))) { open = !open; st->SetBool(id, open); }
    bool hov = ImGui::IsItemHovered();
    ImGui::PopID();
    float cy = p.y + ts.y * 0.5f + S(2);
    // chevron: right when folded, down when open
    ImU32 cc = hov ? kText : kAccent;
    float cx = p.x + S(4), r = S(3.2f);
    if (open) dl->AddTriangleFilled(ImVec2(cx - r, cy - r * 0.6f), ImVec2(cx + r, cy - r * 0.6f), ImVec2(cx, cy + r * 0.7f), cc);
    else dl->AddTriangleFilled(ImVec2(cx - r * 0.6f, cy - r), ImVec2(cx - r * 0.6f, cy + r), ImVec2(cx + r * 0.7f, cy), cc);
    TextAt(dl, g_fMono, ImVec2(p.x + S(14), p.y + S(2)), hov ? kText : kAccent, title);
    float lineEnd = p.x + w;
    if (!open && summary && *summary) {
        ImVec2 ss = Measure(g_fMono, summary);
        TextAt(dl, g_fMono, ImVec2(p.x + w - ss.x, p.y + S(2)), kFaint, summary);
        lineEnd = p.x + w - ss.x - S(10);
    }
    float x0 = p.x + S(14) + ts.x + S(10);
    if (lineEnd > x0) dl->AddRectFilled(ImVec2(x0, cy), ImVec2(lineEnd, cy + S(1)), kLine);
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (open) ImGui::Dummy(ImVec2(0, S(1)));
    return open;
}

// A short explanation when the pointer rests on the control just drawn.
void Tip(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_NoSharedDelay)) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(10), S(8)));
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(S(280));
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
        ImGui::PopStyleVar();
    }
}

// A row of pill buttons; the active one is filled. Returns the clicked index or -1.
int Segments(const char* const* names, int n, int active) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x, h = S(28), gap = S(6);
    const float bw = (w - gap * (n - 1)) / n;
    ImVec2 p = ImGui::GetCursorScreenPos();
    int clicked = -1;
    for (int i = 0; i < n; i++) {
        ImVec2 a(p.x + i * (bw + gap), p.y), b(a.x + bw, a.y + h);
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##seg", ImVec2(bw, h))) clicked = i;
        bool hov = ImGui::IsItemHovered();
        ImGui::PopID();
        bool on = i == active;
        dl->AddRectFilled(a, b, on ? kAccentDeep : hov ? IM_COL32(36, 39, 47, 255) : kPanel, h * 0.5f);
        dl->AddRect(a, b, on ? kAccent : kLine, h * 0.5f);
        ImVec2 ts = Measure(g_fText, names[i]);
        TextAt(dl, g_fText, ImVec2(a.x + (bw - ts.x) * 0.5f, a.y + (h - ts.y) * 0.5f - S(1)), on || hov ? kText : kDim, names[i]);
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + S(4)));
    ImGui::Dummy(ImVec2(w, 0));
    return clicked;
}

// short formatted text for fold summaries (a few rotating buffers, enough for one line of UI)
const char* Fmt(const char* fmt, ...) {
    static char buf[8][96];
    static int k = 0;
    char* b = buf[k++ & 7];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, 96, fmt, ap);
    va_end(ap);
    return b;
}
int P(float v) { return (int)std::lround(v * 100); }
void Note(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, V4(kFaint));
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

// ---------------------------------------------------------------- preset tiles

// Every tile paints a small live picture of its own weather, straight from the preset's values.
struct TileRng {
    uint32_t s;
    float F() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return (s >> 8) * (1.0f / 16777216.0f); }
};

void PaintWeather(ImDrawList* dl, ImVec2 p0, ImVec2 p1, const Settings& k, uint32_t seed, float time, float glow) {
    const float w = p1.x - p0.x, h = p1.y - p0.y, r = S(8);
    // sky: darker when overcast, colder with snow, greyer with fog
    float dark = Clamp01(k.darkness * 1.6f), cold = Clamp01(k.snow), grey = Clamp01(k.haze + k.fog * 0.6f);
    auto mix = [](ImVec4 a, ImVec4 b, float t) { return ImVec4(Lerp(a.x, b.x, t), Lerp(a.y, b.y, t), Lerp(a.z, b.z, t), 1); };
    ImVec4 top = mix(ImVec4(0.27f, 0.34f, 0.45f, 1), ImVec4(0.10f, 0.11f, 0.17f, 1), dark);
    ImVec4 bot = mix(ImVec4(0.17f, 0.21f, 0.28f, 1), ImVec4(0.06f, 0.065f, 0.09f, 1), dark);
    top = mix(top, ImVec4(0.36f, 0.42f, 0.52f, 1), cold * 0.55f); bot = mix(bot, ImVec4(0.22f, 0.26f, 0.34f, 1), cold * 0.55f);
    top = mix(top, ImVec4(0.38f, 0.40f, 0.43f, 1), grey * 0.6f); bot = mix(bot, ImVec4(0.30f, 0.32f, 0.35f, 1), grey * 0.6f);
    top.x += glow * 0.04f; top.y += glow * 0.04f; top.z += glow * 0.05f;
    int v0 = dl->VtxBuffer.Size;
    dl->AddRectFilled(p0, p1, IM_COL32_WHITE, r);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, v0, dl->VtxBuffer.Size, p0, ImVec2(p0.x, p1.y), ImGui::ColorConvertFloat4ToU32(top), ImGui::ColorConvertFloat4ToU32(bot));

    dl->PushClipRect(ImVec2(p0.x + S(1), p0.y + S(1)), ImVec2(p1.x - S(1), p1.y - S(1)), true);
    TileRng rng{seed * 2654435761u | 1u};
    // banks of fog
    for (int i = 0; i < 4 && grey > 0.05f; i++) {
        float y = p0.y + h * (0.2f + 0.22f * i) + std::sin(time * 0.3f + i * 1.7f) * S(2);
        float x = p0.x - w * 0.3f + std::fmod(rng.F() * w + time * S(3 + i), w * 1.3f);
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w * (0.6f + 0.3f * rng.F()), y + S(7)), IM_COL32(230, 235, 245, (int)(34 * grey)), S(4));
    }
    // lightning
    if (k.storm > 0.4f) {
        float flick = 0.55f + 0.45f * std::pow(std::max(0.0f, std::sin(time * 2.3f + seed)), 12.0f) * glow;
        ImVec2 b[5] = {{p0.x + w * 0.70f, p0.y - 2}, {p0.x + w * 0.62f, p0.y + h * 0.26f}, {p0.x + w * 0.69f, p0.y + h * 0.30f},
                       {p0.x + w * 0.58f, p0.y + h * 0.58f}, {p0.x + w * 0.63f, p0.y + h * 0.60f}};
        dl->AddPolyline(b, 5, IM_COL32(190, 205, 255, (int)(60 * flick)), 0, S(4));
        dl->AddPolyline(b, 5, IM_COL32(245, 240, 225, (int)(235 * flick)), 0, S(1.3f));
    }
    // rain in the air
    int nRain = (int)(k.rain * 34);
    float slant = k.wind * 0.55f, speed = S(60 + 140 * k.rainSpeed);
    for (int i = 0; i < nRain; i++) {
        float len = S(5 + 9 * k.rainLength) * (0.6f + 0.8f * rng.F());
        float x = p0.x + rng.F() * (w + S(20)) - S(10);
        float y = p0.y + std::fmod(rng.F() * (h + len) + time * speed * (0.7f + 0.6f * rng.F()), h + len) - len;
        x += (y - p0.y) * slant;
        dl->AddLine(ImVec2(x, y), ImVec2(x + len * slant, y + len), IM_COL32(215, 230, 250, 95 + (int)(90 * rng.F())), S(1));
    }
    // drops on the pane
    int nDrops = (int)(k.glass * 11);
    for (int i = 0; i < nDrops; i++) {
        float rad = S(1.4f + 3.4f * k.dropSize * rng.F() * rng.F() + 0.6f);
        ImVec2 c(p0.x + S(6) + rng.F() * (w - S(12)), p0.y + S(5) + rng.F() * (h - S(24)));
        dl->AddCircleFilled(c, rad, IM_COL32(255, 255, 255, 16), 14);
        dl->AddCircle(c, rad, IM_COL32(215, 228, 245, 120), 14, S(1));
        dl->AddCircleFilled(ImVec2(c.x - rad * 0.35f, c.y - rad * 0.38f), std::max(S(0.7f), rad * 0.24f), IM_COL32(255, 255, 255, 215), 8);
    }
    // snow
    int nSnow = (int)(k.snow * 46);
    for (int i = 0; i < nSnow; i++) {
        float z = rng.F();
        float rad = S(0.7f + 1.7f * z * (0.6f + 0.8f * k.snowSize));
        float fall = S(10 + 22 * z) * (1 + std::fabs(k.wind) * 1.5f);
        float y = p0.y + std::fmod(rng.F() * (h + 8) + time * fall, h + 8) - 4;
        float x = p0.x + std::fmod(rng.F() * w + time * k.wind * S(70) * (0.5f + z) + std::sin(time * (0.8f + z) + i) * S(2.5f) + w * 8, w);
        dl->AddCircleFilled(ImVec2(x, y), rad, IM_COL32(248, 250, 255, 120 + (int)(120 * z)), 8);
    }
    if (k.snow > 0.3f) dl->AddRectFilled(ImVec2(p0.x, p1.y - S(3) - S(3) * k.snowPile), p1, IM_COL32(240, 244, 252, 235));
    // soft focus and darkness at the bottom, so the name always reads
    dl->AddRectFilledMultiColor(ImVec2(p0.x, p1.y - h * 0.5f), p1, IM_COL32(8, 9, 12, 0), IM_COL32(8, 9, 12, 0), IM_COL32(8, 9, 12, 165), IM_COL32(8, 9, 12, 165));
    dl->PopClipRect();
}

struct TileResult { bool clicked = false, rightClicked = false; };

TileResult Tile(const char* id, const char* name, const Settings& look, bool active, ImVec2 size, uint32_t seed, float time) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + size.x, p0.y + size.y);
    TileResult res;
    res.clicked = ImGui::InvisibleButton(id, size);
    res.rightClicked = ImGui::IsItemClicked(ImGuiMouseButton_Right);
    bool hov = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    ImGuiStorage* st = ImGui::GetStateStorage();
    ImGuiID gid = ImGui::GetItemID();
    float g = Approach(st->GetFloat(gid, 0), hov || active ? 1.0f : 0.0f, 12.0f, ImGui::GetIO().DeltaTime);
    st->SetFloat(gid, g);
    // idle tiles hold still; the one you point at (and the one in use) comes alive
    float tt = st->GetFloat(gid + 1, seed * 0.37f) + ImGui::GetIO().DeltaTime * (0.12f + 0.88f * g);
    st->SetFloat(gid + 1, tt);
    PaintWeather(dl, p0, p1, look, seed, tt, g);
    if (held) dl->AddRectFilled(p0, p1, IM_COL32(0, 0, 0, 50), S(8));
    ImU32 border = active ? kAccent : Alpha(IM_COL32(255, 255, 255, 255), 0.07f + 0.16f * g);
    dl->AddRect(p0, p1, border, S(8), 0, S(active ? 1.6f : 1.0f));
    if (active) dl->AddCircleFilled(ImVec2(p1.x - S(10), p0.y + S(10)), S(3), kAccent, 12);
    ImVec2 ts = Measure(g_fText, name);
    float maxW = size.x - S(16);
    const char* end = name + strlen(name);
    if (ts.x > maxW) end = g_fText->CalcWordWrapPositionA(1.0f, name, end, maxW);
    TextAt(dl, g_fText, ImVec2(p0.x + S(9), p1.y - g_fText->FontSize - S(7)), active || hov ? IM_COL32(255, 255, 255, 255) : IM_COL32(226, 228, 234, 235), name, end);
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return res;
}

std::vector<Settings> g_builtin;                  // looks of the built-in presets
std::vector<std::pair<std::string, Settings>> g_user;
bool g_userDirty = true;
char g_saveName[48] = "";
std::string g_deleteTarget;

void RefreshUser() {
    g_user.clear();
    for (auto& n : Settings::UserPresets()) {
        Settings s;
        if (s.ApplyUserPreset(n)) g_user.push_back({n, s});
    }
    g_userDirty = false;
}

void PresetGrid(Settings& s, bool& changed) {
    if (g_builtin.empty())
        for (int i = 0; i < kPresetCount; i++) { Settings k; k.ApplyPreset(i); g_builtin.push_back(k); }
    if (g_userDirty) RefreshUser();
    const float gap = S(8), w = ImGui::GetContentRegionAvail().x;
    const ImVec2 size(std::floor((w - gap * 2) / 3), S(62));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, gap));
    static float time = 0;
    time += ImGui::GetIO().DeltaTime;
    int n = 0;
    auto place = [&]() { if (n % 3) ImGui::SameLine(); n++; };
    for (int i = 0; i < kPresetCount; i++) {
        place();
        char id[16]; snprintf(id, sizeof id, "##p%d", i);
        if (Tile(id, kPresetNames[i], g_builtin[i], s.preset == i && s.userPreset.empty(), size, 11u + i * 7u, time).clicked) {
            s.ApplyPreset(i);
            changed = true;
        }
    }
    for (size_t i = 0; i < g_user.size(); i++) {
        place();
        ImGui::PushID((int)i + 1000);
        auto r = Tile("##u", g_user[i].first.c_str(), g_user[i].second, s.userPreset == g_user[i].first, size, 101u + (uint32_t)i * 13u, time);
        if (r.clicked && s.ApplyUserPreset(g_user[i].first)) changed = true;
        if (r.rightClicked) { g_deleteTarget = g_user[i].first; ImGui::OpenPopup("preset-menu"); }
        if (ImGui::BeginPopup("preset-menu")) {
            ImGui::TextColored(V4(kDim), "%s", g_deleteTarget.c_str());
            ImGui::Separator();
            if (ImGui::Selectable("Overwrite with current weather")) { s.SaveUserPreset(g_deleteTarget); s.userPreset = g_deleteTarget; s.preset = -1; g_userDirty = true; changed = true; }
            if (ImGui::Selectable("Delete")) {
                Settings::DeleteUserPreset(g_deleteTarget);
                if (s.userPreset == g_deleteTarget) { s.userPreset.clear(); changed = true; }
                g_userDirty = true;
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    // the last tile saves what you see now: it fills the rest of the row, or sits below as a slim bar
    {
        int col = n % 3;
        ImVec2 ssize = col == 0 ? ImVec2(w, S(34)) : ImVec2(w - (size.x + gap) * col, size.y);
        place();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + ssize.x, p0.y + ssize.y);
        bool click = ImGui::InvisibleButton("##save", ssize);
        bool hov = ImGui::IsItemHovered();
        dl->AddRectFilled(p0, p1, hov ? IM_COL32(28, 30, 37, 255) : IM_COL32(19, 21, 26, 255), S(8));
        dl->AddRect(p0, p1, hov ? Alpha(kAccent, 0.8f) : kLine, S(8), 0, S(1));
        const char* t = "save current weather as a preset";
        ImVec2 ts = Measure(g_fMono, t);
        if (ts.x > ssize.x - S(40)) { t = "save current"; ts = Measure(g_fMono, t); }
        ImVec2 c((p0.x + p1.x) * 0.5f - ts.x * 0.5f - S(8), (p0.y + p1.y) * 0.5f);
        ImU32 pc = hov ? kAccent : kDim;
        dl->AddLine(ImVec2(c.x - S(5), c.y), ImVec2(c.x + S(5), c.y), pc, S(1.5f));
        dl->AddLine(ImVec2(c.x, c.y - S(5)), ImVec2(c.x, c.y + S(5)), pc, S(1.5f));
        TextAt(dl, g_fMono, ImVec2(c.x + S(14), c.y - ts.y * 0.5f), hov ? kText : kDim, t);
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (click) { strncpy_s(g_saveName, s.userPreset.c_str(), _TRUNCATE); ImGui::OpenPopup("save-preset"); }
    }
    ImGui::PopStyleVar();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(14), S(12)));
    if (ImGui::BeginPopup("save-preset")) {
        ImGui::TextColored(V4(kDim), "Save this weather as");
        ImGui::SetNextItemWidth(S(220));
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        bool enter = ImGui::InputTextWithHint("##name", "name", g_saveName, sizeof g_saveName, ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if ((ImGui::Button("Save") || enter) && g_saveName[0]) {
            if (s.SaveUserPreset(g_saveName)) {
                Settings probe;
                auto names = Settings::UserPresets();
                // the stored name is the cleaned one; pick it up from disk
                for (auto& nm : names) if (_stricmp(nm.c_str(), g_saveName) == 0) s.userPreset = nm;
                if (s.userPreset.empty() && !names.empty()) s.userPreset = g_saveName;
                s.preset = -1;
                g_userDirty = true;
                changed = true;
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
}

// The one control that matters most: how much the weather is allowed to get in the way.
bool Viewability(float* v) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();
    const float w = ImGui::GetContentRegionAvail().x, h = S(66);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##view", ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kPanel, S(10));
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), hov || act ? IM_COL32(56, 60, 71, 255) : kLine, S(10));
    const float x0 = p.x + S(16), x1 = p.x + w - S(16), ty = p.y + S(43);
    bool changed = false;
    if (hov && ImGui::IsMouseDoubleClicked(0)) { *v = g_def.clarity; changed = true; g_holdId = ImGui::GetItemID(); }
    else if (act && g_holdId != ImGui::GetItemID()) {
        float nv = Clamp01((io.MousePos.x - x0) / (x1 - x0));
        if (nv != *v) { *v = nv; changed = true; }
    }
    if (!act && g_holdId == ImGui::GetItemID()) g_holdId = 0;
    if (hov && io.MouseWheel != 0) { *v = Clamp01(*v + io.MouseWheel * 0.05f); changed = true; }

    TextAt(dl, g_fText, ImVec2(x0, p.y + S(10)), kText, "Viewability");
    const char* word = *v < 0.12f ? "full weather" : *v < 0.4f ? "cinematic" : *v < 0.7f ? "balanced" : *v < 0.92f ? "easy to read" : "barely there";
    char val[48]; snprintf(val, sizeof val, "%s  %d", word, (int)std::lround(*v * 100));
    ImVec2 ts = Measure(g_fMono, val);
    TextAt(dl, g_fMono, ImVec2(x1 - ts.x, p.y + S(13)), kDim, val);

    // the track itself shows what the control does: a dense, dark veil on the left that thins out to clear
    const float th = S(8), kx = x0 + (x1 - x0) * *v;
    dl->AddRectFilled(ImVec2(x0, ty - th * 0.5f), ImVec2(x1, ty + th * 0.5f), IM_COL32(30, 32, 39, 255), th * 0.5f);
    int v0 = dl->VtxBuffer.Size;
    dl->AddRectFilled(ImVec2(x0, ty - th * 0.5f), ImVec2(std::max(kx, x0 + th), ty + th * 0.5f), IM_COL32_WHITE, th * 0.5f);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, v0, dl->VtxBuffer.Size, ImVec2(x0, ty), ImVec2(x1, ty), kAccentDeep, IM_COL32(236, 150, 140, 255));
    for (int i = 1; i < 4; i++) {
        float x = x0 + (x1 - x0) * i / 4.0f;
        dl->AddRectFilled(ImVec2(x - S(0.5f), ty + th * 0.5f + S(3)), ImVec2(x + S(0.5f), ty + th * 0.5f + S(6)), kFaint);
    }
    dl->AddCircleFilled(ImVec2(kx, ty), S(act ? 9.5f : 8.5f), kBg, 28);
    dl->AddCircleFilled(ImVec2(kx, ty), S(act ? 7.5f : hov ? 7.0f : 6.2f), IM_COL32(246, 242, 240, 255), 28);
    if (hov && !act) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    return changed;
}

bool Tabs(const char* const* names, int count, int* cur) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x, h = S(34);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    bool changed = false;
    static float ux = -1, uw = 0;
    float x = p.x, tx = 0, tw = 0;
    for (int i = 0; i < count; i++) {
        ImVec2 ts = Measure(g_fText, names[i]);
        float bw = ts.x + S(18);
        ImGui::SetCursorScreenPos(ImVec2(x, p.y));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##tab", ImVec2(bw, h))) { *cur = i; changed = true; }
        bool hov = ImGui::IsItemHovered();
        ImGui::PopID();
        TextAt(dl, g_fText, ImVec2(x + S(11), p.y + (h - ts.y) * 0.5f - S(1)), i == *cur ? kText : hov ? IM_COL32(180, 184, 194, 255) : kDim, names[i]);
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (i == *cur) { tx = x + S(11); tw = ts.x; }
        x += bw;
    }
    if (ux < 0) { ux = tx; uw = tw; }
    float dt = ImGui::GetIO().DeltaTime;
    ux = Approach(ux, tx, 20.0f, dt); uw = Approach(uw, tw, 20.0f, dt);
    dl->AddRectFilled(ImVec2(p.x, p.y + h - S(1)), ImVec2(p.x + w, p.y + h), kLine);
    dl->AddRectFilled(ImVec2(ux, p.y + h - S(2)), ImVec2(ux + uw, p.y + h), kAccent, S(1));
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h));
    ImGui::Dummy(ImVec2(w, S(2)));
    return changed;
}

void Header(float fps, bool& paused) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x, h = S(40);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    // a small cloud with three drops
    ImVec2 c(p.x + S(15), p.y + S(15));
    dl->AddCircleFilled(ImVec2(c.x - S(6), c.y + S(2)), S(5.5f), kText, 20);
    dl->AddCircleFilled(ImVec2(c.x + S(1), c.y - S(2.5f)), S(7.5f), kText, 24);
    dl->AddCircleFilled(ImVec2(c.x + S(8.5f), c.y + S(2.5f)), S(5), kText, 20);
    dl->AddRectFilled(ImVec2(c.x - S(6), c.y + S(2)), ImVec2(c.x + S(8.5f), c.y + S(7.5f)), kText, S(2));
    for (int i = 0; i < 3; i++) {
        float x = c.x - S(5) + i * S(6);
        dl->AddLine(ImVec2(x, c.y + S(11.5f)), ImVec2(x - S(1.8f), c.y + S(16.5f)), kAccent, S(1.8f));
    }
    TextAt(dl, g_fTitle, ImVec2(p.x + S(38), p.y + S(15) - g_fTitle->FontSize * 0.5f - S(1)), kText, "overcast");

    // live / paused pill on the right
    const char* label = paused ? "paused" : "live";
    ImVec2 ts = Measure(g_fMono, label);
    float bw = ts.x + S(34), bh = S(24);
    ImVec2 b0(p.x + w - bw, p.y + S(15) - bh * 0.5f), b1(p.x + w, p.y + S(15) + bh * 0.5f);
    ImGui::SetCursorScreenPos(b0);
    if (ImGui::InvisibleButton("##pause", ImVec2(bw, bh))) paused = !paused;
    bool hov = ImGui::IsItemHovered();
    dl->AddRectFilled(b0, b1, hov ? IM_COL32(34, 37, 45, 255) : kPanel, bh * 0.5f);
    dl->AddRect(b0, b1, kLine, bh * 0.5f);
    float pulse = paused ? 0.5f : 0.65f + 0.35f * std::sin((float)ImGui::GetTime() * 2.4f);
    dl->AddCircleFilled(ImVec2(b0.x + S(13), (b0.y + b1.y) * 0.5f), S(3.2f), paused ? kFaint : Alpha(IM_COL32(112, 196, 138, 255), pulse), 12);
    TextAt(dl, g_fMono, ImVec2(b0.x + S(23), (b0.y + b1.y) * 0.5f - ts.y * 0.5f), paused ? kDim : kText, label);
    if (hov) { ImGui::SetMouseCursor(ImGuiMouseCursor_Hand); ImGui::SetTooltip("Ctrl + Alt + W"); }
    char f[24]; snprintf(f, sizeof f, "%.0f fps", fps);
    ImVec2 fs = Measure(g_fMono, f);
    TextAt(dl, g_fMono, ImVec2(b0.x - fs.x - S(12), (b0.y + b1.y) * 0.5f - fs.y * 0.5f), kFaint, f);
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h));
    ImGui::Dummy(ImVec2(w, 0));
}
}

bool Init() {
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = Proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"overcast.settings";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = AppIcon(32);
    wc.hIconSm = AppIcon(16);
    RegisterClassExW(&wc);
    g_sc = GetDpiForSystem() / 96.0f;
    int w = (int)S(480), h = (int)S(880);
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    h = std::min(h, (int)(work.bottom - work.top) - (int)S(40));
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"overcast", WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX,
                             work.right - w - (int)S(24), work.bottom - h - (int)S(24), w, h, nullptr, nullptr, wc.hInstance, nullptr);
    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    COLORREF cap = RGB(13, 14, 17);
    DwmSetWindowAttribute(g_hwnd, DWMWA_CAPTION_COLOR, &cap, sizeof cap);
    DwmSetWindowAttribute(g_hwnd, DWMWA_BORDER_COLOR, &cap, sizeof cap);

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    HR_CHECK(g_gpu.factory->CreateSwapChainForHwnd(g_gpu.device.Get(), g_hwnd, &sd, nullptr, nullptr, &g_swap));
    CreateRT();

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    auto exists = [](const char* f) { return GetFileAttributesA(f) != INVALID_FILE_ATTRIBUTES; };
    const char* text = exists("C:\\Windows\\Fonts\\SegUIVar.ttf") ? "C:\\Windows\\Fonts\\SegUIVar.ttf" : "C:\\Windows\\Fonts\\segoeui.ttf";
    const char* mono = exists("C:\\Windows\\Fonts\\CascadiaMono.ttf") ? "C:\\Windows\\Fonts\\CascadiaMono.ttf" : "C:\\Windows\\Fonts\\consola.ttf";
    const char* title = exists("C:\\Windows\\Fonts\\seguisb.ttf") ? "C:\\Windows\\Fonts\\seguisb.ttf" : text;
    ImFontConfig cfg;
    cfg.OversampleH = 2; cfg.OversampleV = 2;
    if (exists(text)) g_fText = io.Fonts->AddFontFromFileTTF(text, std::round(16.0f * g_sc), &cfg, io.Fonts->GetGlyphRangesDefault());
    if (!g_fText) g_fText = io.Fonts->AddFontDefault();
    if (exists(mono)) g_fMono = io.Fonts->AddFontFromFileTTF(mono, std::round(12.0f * g_sc), &cfg);
    if (exists(title)) g_fTitle = io.Fonts->AddFontFromFileTTF(title, std::round(21.0f * g_sc), &cfg);
    if (!g_fMono) g_fMono = g_fText;
    if (!g_fTitle) g_fTitle = g_fText;
    Style();
    // test aid: OVERCAST_UI_TAB=n opens the settings window on that tab
    wchar_t tabEnv[8];
    if (GetEnvironmentVariableW(L"OVERCAST_UI_TAB", tabEnv, 8)) g_tab = std::clamp(_wtoi(tabEnv), 0, 5);
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_gpu.device.Get(), g_gpu.ctx.Get());
    return true;
}

HWND Window() { return g_hwnd; }
void SetModalTick(void (*tick)()) { g_tick = tick; }
bool Visible() { return g_visible; }
void Show() {
    if (!g_hwnd) return;
    ShowWindow(g_hwnd, IsIconic(g_hwnd) ? SW_RESTORE : SW_SHOWNORMAL);
    SetForegroundWindow(g_hwnd);
    g_visible = true;
}
void Toggle() { if (g_visible && !IsIconic(g_hwnd)) { ShowWindow(g_hwnd, SW_HIDE); g_visible = false; } else Show(); }

void Render(Settings& s, bool& changed, float fps, bool& paused) {
    if (!g_visible || !g_hwnd || IsIconic(g_hwnd)) return;
    if (g_resizeW) {
        g_rtv.Reset();
        g_swap->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
        g_resizeW = g_resizeH = 0;
        CreateRT();
    }
    g_cur = &s;
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("##main", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);

    Header(fps, paused);
    bool weather = false;       // a weather value was edited by hand: no preset matches any more
    PresetGrid(s, changed);
    ImGui::Dummy(ImVec2(0, S(4)));
    changed |= Viewability(&s.clarity);
    ImGui::Dummy(ImVec2(0, S(2)));

    static const char* tabs[] = {"Weather", "Glass", "Lyrics", "Music", "Sound", "System"};
    Tabs(tabs, 6, &g_tab);
    ImGui::BeginChild("##body", ImVec2(0, std::max(ImGui::GetContentRegionAvail().y, S(220))), 0, ImGuiWindowFlags_NoBackground);
    const float pad = S(12);
    // content is laid out in a column a little narrower than the child, so the scrollbar never covers a value
    ImGui::BeginChild("##col", ImVec2(ImGui::GetContentRegionAvail().x - pad, 0), ImGuiChildFlags_AutoResizeY, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(8), S(2)));
    if (g_tab == 0) {
        if (Fold("RAIN", true, Fmt("%d", P(s.rain)))) {
            weather |= Slider("amount", &s.rain);
            weather |= Slider("speed", &s.rainSpeed);
            weather |= Slider("streak length", &s.rainLength);
            weather |= Slider("splashes", &s.splashes); Tip("Drops bursting where rain hits window tops, the taskbar and the lyrics.");
        }
        if (Fold("STORM", true, Fmt("%d", P(s.storm)))) {
            weather |= Slider("lightning", &s.storm); Tip("How often lightning strikes. 0 = never.");
            weather |= Slider("flash brightness", &s.lightning);
        }
        if (Fold("SNOW", s.snow > 0.01f, Fmt("%d", P(s.snow)))) {
            weather |= Slider("amount##snow", &s.snow);
            weather |= Slider("flake size", &s.snowSize);
            weather |= Slider("piles", &s.snowPile); Tip("How high snow builds up on window tops and the taskbar.");
            weather |= Slider("depth of field", &s.bokeh); Tip("Flakes close to you turn into soft out-of-focus discs.");
        }
        if (Fold("AIR + LIGHT", true, Fmt("wind %d  overcast %d", P(s.wind), P(s.darkness)))) {
            weather |= Slider("wind", &s.wind, -1, 1); Tip("Left of the middle blows to the left.");
            weather |= Slider("gusts", &s.gusts);
            weather |= Slider("fog banks", &s.haze); Tip("Slow drifting fog in the air behind the glass.");
            weather |= Slider("overcast", &s.darkness, 0, 0.8f); Tip("Dims the desktop like a grey day.");
            weather |= Slider("vignette", &s.vignette);
        }
    } else if (g_tab == 1) {
        if (Fold("WATER", true, Fmt("%d", P(s.glass)))) {
            weather |= Slider("water on glass", &s.glass);
            weather |= Slider("drop size", &s.dropSize);
            weather |= Slider("condensation", &s.fog); Tip("Fog on the inside of the pane. Your cursor wipes it, and it slowly comes back.");
            weather |= Slider("background blur", &s.focus); Tip("Puts the desktop out of focus behind the glass.");
            static const char* q[] = {"standard", "high"};
            changed |= Choice("drop quality", &s.dropQuality, q, 2);
        }
        if (Fold("HOW DROPS MOVE", false, Fmt("stick %.1f  run %.1f", s.stickiness, s.slideSpeed))) {
            weather |= Slider("stickiness", &s.stickiness, 0.4f, 2.5f); Tip("How long drops cling to the glass before they run.");
            weather |= Slider("run speed", &s.slideSpeed, 0.2f, 3.0f);
            weather |= Slider("trail beads", &s.beads, 0, 2); Tip("Small beads a running drop leaves behind.");
        }
        if (Fold("OPTICS", false, Fmt("refraction %d", P(s.refraction)))) {
            weather |= Slider("roundness", &s.roundness); Tip("Flat film of water ... round bead.");
            weather |= Slider("refraction", &s.refraction, 0, 1.5f); Tip("How strongly drops bend what is behind them.");
            weather |= Slider("depth shading", &s.shading); Tip("Shadows and focused light that give drops their depth.");
            weather |= Slider("wet sill reflections", &s.reflect); Tip("The wet ledge along the bottom of the screen that mirrors the desktop.");
            weather |= Slider("glints", &s.specular);
            weather |= Slider("dark rims", &s.rimDark, 0, 1.5f);
            weather |= Slider("colour fringes", &s.dispersion);
            weather |= Slider("softness in drops", &s.dropBlur);
        }
        if (Fold("MIST", false, Fmt("spray %d", P(s.mist)))) {
            weather |= Slider("spray mist", &s.mist); Tip("Fine spray on the outside of the pane; running drops clear paths through it.");
            weather |= Slider("fog returns", &s.fogRegrow); Tip("How fast wiped condensation grows back.");
            weather |= Slider("fog glow", &s.fogGlow);
            weather |= Slider("water spots", &s.dirt);
        }
    } else if (g_tab == 2) {
        if (Fold("LYRICS", true, s.ly.enabled ? "on" : "off")) {
            changed |= Toggle("show lyrics for the playing song", &s.ly.enabled);
            {
                static std::vector<std::string> lookNames;
                static std::vector<const char*> looks;
                if (looks.empty()) {
                    lookNames.push_back("auto (follows the song)");
                    for (int i = 0; i < kinetic::StyleCount(); i++) lookNames.push_back(kinetic::StyleName(i));
                    for (auto& n : lookNames) looks.push_back(n.c_str());
                }
                changed |= Choice("style", &s.ly.look, looks.data(), (int)looks.size());
                if (s.ly.look == 0) { changed |= Slider("variety", &s.ly.variety); Tip("How far the automatic style may stray from a safe look."); }
            }
            changed |= Slider("text size", &s.ly.scale, 0.5f, 1.6f);
            int count = std::min(std::max(1, GetSystemMetrics(SM_CMONITORS)), 8);
            static char names[8][16];
            static const char* ptr[8];
            for (int i = 0; i < count; i++) { snprintf(names[i], sizeof names[i], "screen %d", i + 1); ptr[i] = names[i]; }
            if (count > 1) changed |= Choice("screen", &s.ly.monitor, ptr, count);
            std::string st = Narrow(kinetic::Status());
            if (!st.empty()) Note(st.c_str());
        }
        if (Fold("TIMING", true, s.ly.autoSync ? "auto-sync on" : "auto-sync off")) {
            changed |= Toggle("auto-sync by listening to the vocals", &s.ly.autoSync);
            Tip("Listens to the song and shifts the lyrics until the words land on the singing.");
            changed |= Slider("offset (s, + = earlier)", &s.ly.offset, -2.0f, 2.0f);
        }
        if (Fold("IN THE WEATHER", false, Fmt("weather on words %d", P(s.lyricWeather)))) {
            changed |= Toggle("behind the glass (drops bend the words)", &s.lyricsBehindGlass);
            changed |= Slider("weather on the words", &s.lyricWeather); Tip("Rain splashing on the letters, snow caps, drips, frost the words melt through.");
            changed |= Slider("shade on bright desktops", &s.lyricScrim); Tip("A soft, invisible shade behind the words so they stay readable over white pages.");
        }
        if (Fold("LOOK DETAILS", false, nullptr)) {
            static std::vector<const char*> layouts;
            if (layouts.empty()) { layouts.push_back("auto"); for (int i = 0; i < kinetic::LayoutCount(); i++) layouts.push_back(kinetic::LayoutName(i)); }
            changed |= Choice("layout", &s.ly.layout, layouts.data(), (int)layouts.size());
            static const char* themes[] = {"mixed", "energetic", "smooth", "letters"};
            changed |= Choice("motion", &s.ly.themeSet, themes, 4);
            static const char* areas[] = {"full screen", "centre band", "lower third"};
            changed |= Choice("area", &s.ly.area, areas, 3);
            static const char* bgs[] = {"none (over the desktop)", "dim", "album art", "colour gradient", "flowing colours"};
            changed |= Choice("background", &s.ly.background, bgs, 5);
            if (s.ly.background > 0) {
                changed |= Slider("background opacity", &s.ly.bgOpacity);
                changed |= Slider("background dim", &s.ly.dim);
            }
            changed |= Slider("glow", &s.ly.glow);
            changed |= Slider("HDR punch", &s.ly.hdrBoost, 1.0f, 3.0f); Tip("How far sung words glow above normal white on HDR screens.");
            changed |= Toggle("accent colour from the album art", &s.ly.autoAccent);
            if (!s.ly.autoAccent) {
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(V4(kDim), "accent");
                ImGui::SameLine(ImGui::GetContentRegionAvail().x * 0.41f);
                changed |= ImGui::ColorEdit3("##accent", s.ly.accent, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel);
            }
        }
        if (Fold("MOTION", false, Fmt("chaos %d  camera %d", P(s.ly.chaos), P(s.ly.camera)))) {
            changed |= Slider("chaos", &s.ly.chaos);
            changed |= Slider("beat reaction", &s.ly.react);
            changed |= Slider("camera", &s.ly.camera);
            changed |= Toggle("shared words travel to the next line", &s.ly.carry);
            changed |= Toggle("verse and chorus choreography", &s.ly.choreo);
        }
        if (Fold("EXTRAS", false, nullptr)) {
            changed |= Toggle("song card", &s.ly.showInfo);
            changed |= Toggle("clock while nothing plays", &s.ly.idleClock);
        }
    } else if (g_tab == 3) {
        // which preset the per-effect amounts match (by the two most telling values)
        int active = s.musicWeather <= 0.001f ? 0 : -1;
        static const float rainAt[3] = {0.3f, 0.6f, 1.0f}, snowAt[3] = {0.35f, 0.65f, 1.0f};
        if (active < 0) for (int i = 0; i < 3; i++) if (std::fabs(s.mwRain - rainAt[i]) < 0.01f && std::fabs(s.mwSnow - snowAt[i]) < 0.01f) active = i + 1;
        if (Fold("WEATHER FOLLOWS THE MUSIC", true, nullptr)) {
            static const char* names[] = {"off", "subtle", "musical", "full show"};
            int c = Segments(names, 4, active);
            if (c == 0) { s.musicWeather = 0; changed = true; }
            else if (c > 0) { s.MusicPreset(c - 1); if (s.musicWeather <= 0.001f) s.musicWeather = 1; changed = true; }
            if (active != 0) {
                changed |= Slider("amount##musicmaster", &s.musicWeather); Tip("Scales every reaction below at once.");
                changed |= Slider("song's colours on the weather", &s.mwLook); Tip("Lightning, fog glow and reflections take on the colours of the song's look.");
            }
            Note("Works with any audio. Everything goes still when nothing plays; lightning needs the storm slider above zero.");
        }
        if (active != 0 && Fold("PER EFFECT", false, nullptr)) {
            changed |= Slider("rain swells", &s.mwRain);
            changed |= Slider("gusts##music", &s.mwWind);
            changed |= Slider("lightning on drops", &s.mwLightning);
            changed |= Slider("snow swirls on kicks", &s.mwSnow);
            changed |= Slider("drops run on bass", &s.mwDrops);
            changed |= Slider("fog breathes", &s.mwFog);
            changed |= Slider("sill ripples on kicks", &s.mwSill);
            changed |= Slider("words pulse their light", &s.mwLight);
        }
    } else if (g_tab == 4) {
        if (Fold("WEATHER SOUND", true, s.sound ? Fmt("volume %d", P(s.volume)) : "off")) {
            changed |= Toggle("weather sound", &s.sound);
            changed |= Slider("volume", &s.volume);
        }
        if (Fold("MIX", false, Fmt("rain %d  wind %d  thunder %d", P(s.rainVolume), P(s.windVolume), P(s.thunderVolume)))) {
            changed |= Slider("rain", &s.rainVolume);
            changed |= Slider("wind##vol", &s.windVolume);
            changed |= Slider("thunder", &s.thunderVolume);
            Note("Soft rain, rain on the window, a downpour, wind and blizzard fade into each other with the weather; thunder arrives later the further away the strike was.");
        }
        if (Fold("LYRIC EFFECTS (EXPERIMENTAL)", false, s.ly.sfx ? "on" : "off")) {
            changed |= Toggle("sound effects for the lyrics", &s.ly.sfx);
            if (s.ly.sfx) {
                changed |= Slider("effects volume", &s.ly.sfxVolume);
                static std::vector<const char*> chars;   // follow the lyric style, or one direction's sound by hand
                if (chars.empty()) { chars.push_back("follow the lyric style"); for (int i = 0; i < kinetic::StyleCount(); i++) chars.push_back(kinetic::StyleName(i)); }
                changed |= Choice("character", &s.ly.sfxLook, chars.data(), (int)chars.size());
            }
        }
    } else {
        if (Fold("BEHAVIOUR", true, nullptr)) {
            changed |= Toggle("windows are roofs (rain and snow land on them)", &s.windowsAreRoofs);
            changed |= Toggle("cursor plays with the weather", &s.cursorInteracts);
            changed |= Toggle("keep the focused window clear", &s.keepFocusClear);
            changed |= Toggle("hide in fullscreen apps and games", &s.pauseFullscreen);
            static bool autoStart = AutoStartGet();
            if (Toggle("start with Windows", &autoStart)) AutoStartSet(autoStart);
            static const char* caps[] = {"monitor refresh rate", "120 fps", "60 fps", "30 fps"};
            static const int values[] = {0, 120, 60, 30};
            int idx = 0;
            for (int i = 0; i < 4; i++) if (values[i] == s.fpsCap) idx = i;
            if (Choice("frame rate", &idx, caps, 4)) { s.fpsCap = values[idx]; changed = true; }
        }
        if (Fold("GOOD TO KNOW", true, nullptr)) {
            Note("Ctrl + Alt + W pauses and resumes the weather.\nDouble-click any slider to put it back to its default.\nRight-click a saved preset to overwrite or delete it.\nThe tray icon opens this window; right-click it for presets.");
            ImGui::Dummy(ImVec2(0, S(8)));
            if (ImGui::Button("Reset the weather to defaults")) {
                Settings fresh;
                fresh.windowsAreRoofs = s.windowsAreRoofs; fresh.keepFocusClear = s.keepFocusClear; fresh.cursorInteracts = s.cursorInteracts;
                fresh.pauseFullscreen = s.pauseFullscreen; fresh.fpsCap = s.fpsCap; fresh.ly = s.ly; fresh.lyricsBehindGlass = s.lyricsBehindGlass;
                fresh.lyricWeather = s.lyricWeather; fresh.lyricScrim = s.lyricScrim; fresh.musicWeather = s.musicWeather;
                fresh.mwRain = s.mwRain; fresh.mwWind = s.mwWind; fresh.mwLightning = s.mwLightning; fresh.mwSnow = s.mwSnow;
                fresh.mwDrops = s.mwDrops; fresh.mwFog = s.mwFog; fresh.mwSill = s.mwSill; fresh.mwLight = s.mwLight; fresh.dropQuality = s.dropQuality; fresh.mwLook = s.mwLook;
                fresh.sound = s.sound; fresh.volume = s.volume; fresh.rainVolume = s.rainVolume; fresh.windVolume = s.windVolume; fresh.thunderVolume = s.thunderVolume;
                s = fresh;
                changed = true;
            }
        }
    }    ImGui::Dummy(ImVec2(0, S(10)));
    ImGui::PopStyleVar();
    ImGui::EndChild();
    ImGui::EndChild();
    if (weather) { s.preset = -1; s.userPreset.clear(); changed = true; }

    ImGui::End();
    ImGui::Render();
    float clear[4] = {13 / 255.f, 14 / 255.f, 17 / 255.f, 1};
    g_gpu.ctx->OMSetRenderTargets(1, g_rtv.GetAddressOf(), nullptr);
    g_gpu.ctx->ClearRenderTargetView(g_rtv.Get(), clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    g_swap->Present(0, 0);
}

void Shutdown() {
    if (!ImGui::GetCurrentContext()) return;
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
}

// The app icon is drawn in code: a pale cloud with three red drops on a dark round tile.
HICON AppIcon(int size) {
    const int ss = 4, n = size * ss;                   // supersampled, then averaged down
    std::vector<float> a(n * n * 4, 0.0f);
    auto put = [&](int x, int y, float r, float g, float b) { float* p = &a[(y * n + x) * 4]; p[0] = r; p[1] = g; p[2] = b; p[3] = 1; };
    const float u = n / 32.0f;
    auto inCircle = [](float x, float y, float cx, float cy, float r) { float dx = x - cx, dy = y - cy; return dx * dx + dy * dy <= r * r; };
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) {
            float fx = (x + 0.5f) / u, fy = (y + 0.5f) / u;       // 32 x 32 design space
            // rounded square tile
            float qx = std::max(std::fabs(fx - 16) - 9.0f, 0.0f), qy = std::max(std::fabs(fy - 16) - 9.0f, 0.0f);
            if (qx * qx + qy * qy > 7.0f * 7.0f) continue;
            float t = fy / 32.0f;
            put(x, y, Lerp(0.13f, 0.06f, t), Lerp(0.15f, 0.065f, t), Lerp(0.20f, 0.085f, t));
            bool cloud = inCircle(fx, fy, 10.5f, 15.0f, 4.6f) || inCircle(fx, fy, 16.5f, 11.8f, 6.2f) || inCircle(fx, fy, 22.2f, 15.4f, 4.2f) ||
                         (fx > 10.5f && fx < 22.2f && fy > 14.5f && fy < 19.6f);
            if (cloud) put(x, y, 0.90f, 0.91f, 0.94f);
            for (int k = 0; k < 3; k++) {
                // slanted drop: distance to a short segment
                float ax = 11.5f + k * 5.2f, ay = 22.2f, bx = ax - 1.6f, by = 26.6f;
                float vx = bx - ax, vy = by - ay, wx = fx - ax, wy = fy - ay;
                float tt = Clamp01((wx * vx + wy * vy) / (vx * vx + vy * vy));
                float dx = wx - vx * tt, dy = wy - vy * tt;
                if (dx * dx + dy * dy < 1.15f * 1.15f) put(x, y, 0.84f, 0.36f, 0.37f);
            }
        }
    std::vector<uint32_t> px(size * size);
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            float r = 0, g = 0, b = 0, al = 0;
            for (int j = 0; j < ss; j++)
                for (int i = 0; i < ss; i++) {
                    const float* p = &a[((y * ss + j) * n + x * ss + i) * 4];
                    r += p[0] * p[3]; g += p[1] * p[3]; b += p[2] * p[3]; al += p[3];
                }
            float inv = 1.0f / (ss * ss);
            auto to8 = [](float v) { return (uint32_t)(std::pow(Clamp01(v), 1.0f / 2.2f) * 255.0f + 0.5f); };
            float alpha = al * inv;
            // colour was authored in display space; average premultiplied, store premultiplied BGRA
            uint32_t R = (uint32_t)(Clamp01(r * inv) * 255 + 0.5f), G = (uint32_t)(Clamp01(g * inv) * 255 + 0.5f), B = (uint32_t)(Clamp01(b * inv) * 255 + 0.5f);
            (void)to8;
            px[y * size + x] = ((uint32_t)(alpha * 255 + 0.5f) << 24) | (R << 16) | (G << 8) | B;
        }
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof bi; bi.bV5Width = size; bi.bV5Height = -size; bi.bV5Planes = 1; bi.bV5BitCount = 32; bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00ff0000; bi.bV5GreenMask = 0x0000ff00; bi.bV5BlueMask = 0x000000ff; bi.bV5AlphaMask = 0xff000000;
    HDC dc = GetDC(nullptr);
    void* bits = nullptr;
    HBITMAP color = CreateDIBSection(dc, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    if (!color || !bits) return LoadIcon(nullptr, IDI_APPLICATION);
    memcpy(bits, px.data(), px.size() * 4);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE; ii.hbmColor = color; ii.hbmMask = mask;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return icon ? icon : LoadIcon(nullptr, IDI_APPLICATION);
}
}
