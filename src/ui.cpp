#include "ui.h"
#include "gpu.h"
#include "kinetic.h"
#include "media.h"
#include "sync.h"
#include <shellapi.h>
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include <dwmapi.h>
#include <wincodec.h>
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
bool g_handEdit = false;   // a weather value or viewability was changed by hand this frame
void (*g_tick)() = nullptr;
float g_sc = 1;                       // DPI scale
ImFont *g_fText{}, *g_fMono{}, *g_fTitle{};
int g_envPage = -1;            // test aid OVERCAST_UI_TAB=n: open the window on that page
bool g_snap = false, g_snapUser = false;   // --ui-snapshot: offscreen; saved presets only with --ui-load
char g_query[64] = "";
constexpr int kPages = 6;

// one calm, dark palette with a single muted red accent
constexpr ImU32 kBg = IM_COL32(13, 14, 17, 255);
constexpr ImU32 kPanel = IM_COL32(21, 23, 28, 255);
constexpr ImU32 kLine = IM_COL32(38, 41, 49, 255);
constexpr ImU32 kText = IM_COL32(224, 226, 232, 255);
constexpr ImU32 kDim = IM_COL32(126, 132, 144, 255);
constexpr ImU32 kFaint = IM_COL32(106, 112, 126, 255);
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
        mm->ptMinTrackSize.x = (LONG)S(700);
        mm->ptMinTrackSize.y = (LONG)S(520);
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
    c[ImGuiCol_NavCursor] = V4(Alpha(kAccent, 0.8f));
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
// Every setting is one row: label | control | value | reset. A row that does not match the search, or sits behind a closed
// Advanced switch, draws nothing (see Vis), so the page code simply lists its settings in order.

Settings g_def;                // defaults: a default-constructed Settings, never typed in twice
Settings* g_cur = nullptr;
ImGuiID g_holdId = 0;          // slider that must ignore the mouse until it is released
bool g_dragOk = false;
bool g_searching = false;      // the search box has words: every page is listed, filtered
bool g_advOn = false;          // Advanced is on for the page being drawn
bool g_inAdv = false;          // the section being drawn is an Advanced one
bool g_resetAll = false;       // "Reset page": controls reset themselves instead of drawing
int g_hidden = 0;              // controls left out of this page because Advanced is closed
int g_shown = 0;               // controls drawn (search result count)
const char* g_pageName = "";
const char* g_pageShown = nullptr;
const char* g_secTitle = nullptr;
bool g_secShown = false;
float g_labelFrac = 0.38f;     // where the control column starts, as a share of the row
std::vector<std::string> g_words;

constexpr float kRowH = 28, kRst = 24;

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

// label text up to "##" (the rest is only there to keep ids apart)
std::string Bare(const char* label) { const char* e = strstr(label, "##"); return e ? std::string(label, e) : std::string(label); }
std::string Lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }

bool Match(const char* label, const char* tip) {
    std::string hay = Lower(Bare(label) + " " + (tip ? tip : "") + " " + (g_secTitle ? g_secTitle : ""));
    for (auto& w : g_words) if (hay.find(w) == std::string::npos) return false;
    return true;
}

void SectionHeader() {
    g_secShown = true;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (g_searching && g_pageShown != g_pageName) {          // search lists every page: say which one a result belongs to
        g_pageShown = g_pageName;
        ImGui::Dummy(ImVec2(0, S(10)));
        ImVec2 p = ImGui::GetCursorScreenPos();
        TextAt(dl, g_fTitle, p, kText, g_pageName);
        ImGui::Dummy(ImVec2(0, g_fTitle->FontSize + S(2)));
    }
    if (!g_secTitle) return;
    ImGui::Dummy(ImVec2(0, S(8)));
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    ImVec2 ts = Measure(g_fMono, g_secTitle);
    TextAt(dl, g_fMono, p, g_inAdv && !g_searching ? kDim : kAccent, g_secTitle);
    dl->AddRectFilled(ImVec2(p.x + ts.x + S(10), p.y + ts.y * 0.5f), ImVec2(p.x + w, p.y + ts.y * 0.5f + S(1)), kLine);
    ImGui::Dummy(ImVec2(w, ts.y + S(3)));
}

// A group of settings. Its heading appears with its first visible row. adv: the whole group is Advanced.
void Section(const char* title, bool adv = false) {
    if (g_secTitle && !strcmp(g_secTitle, title)) { g_inAdv = adv; return; }   // the same group continues with its Advanced rows
    g_secTitle = title; g_secShown = false; g_inAdv = adv;
}

// Should this row draw? (search match, or not hidden behind Advanced); also prints the pending headings
bool Vis(const char* label, const char* tip) {
    if (g_searching) { if (!Match(label, tip)) return false; }
    else if (g_inAdv && !g_advOn) { g_hidden++; return false; }
    if (!g_secShown) SectionHeader();
    g_shown++;
    return true;
}

// A short explanation when the pointer rests on the control just drawn.
void Tip(const char* text) {
    if (text && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_NoSharedDelay)) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(10), S(8)));
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(S(300));
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
        ImGui::PopStyleVar();
    }
}

// keyboard focus ring for the custom-drawn rows (the stock widgets draw their own)
void FocusRing(ImVec2 a, ImVec2 b) {
    if (ImGui::IsItemFocused() && GImGui->NavCursorVisible)
        ImGui::GetWindowDrawList()->AddRect(ImVec2(a.x - S(3), a.y), ImVec2(b.x + S(1), b.y), Alpha(kAccent, 0.75f), S(6), 0, S(1.4f));
}

// label on the left, cut with ".." when it would run into the control
void RowLabel(ImDrawList* dl, ImVec2 p, float h, const char* label, float maxW, ImU32 col) {
    std::string t = Bare(label);
    if (Measure(g_fText, t.c_str()).x > maxW) {
        while (t.size() > 2 && Measure(g_fText, (t + "..").c_str()).x > maxW) t.pop_back();
        t += "..";
    }
    TextAt(dl, g_fText, ImVec2(p.x, p.y + h * 0.5f - g_fText->FontSize * 0.5f - S(1)), col, t.c_str());
}

// The small reset arrow at the end of a row that differs from its default. Returns true when clicked.
bool ResetGlyph(ImVec2 p, float h, const char* defText) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::SetCursorScreenPos(ImVec2(p.x + S(2), p.y));
    bool clicked = ImGui::InvisibleButton("##reset", ImVec2(S(kRst) - S(2), h));
    const bool hov = ImGui::IsItemHovered();
    const ImVec2 c(p.x + S(2) + (S(kRst) - S(2)) * 0.5f, p.y + h * 0.5f);
    const float r = S(5.0f);
    ImU32 col = hov ? kText : kDim;
    dl->PathArcTo(c, r, -0.5f, 4.4f, 16);
    dl->PathStroke(col, 0, S(1.5f));
    const ImVec2 e(c.x + std::cos(-0.5f) * r, c.y + std::sin(-0.5f) * r);       // arrow head where the arc starts
    dl->AddTriangleFilled(ImVec2(e.x - S(3.6f), e.y - S(0.6f)), ImVec2(e.x + S(2.2f), e.y - S(2.6f)), ImVec2(e.x + S(1.6f), e.y + S(3.2f)), col);
    if (hov) { ImGui::SetMouseCursor(ImGuiMouseCursor_Hand); ImGui::SetTooltip("Reset to default (%s)", defText); }
    return clicked;
}

enum Unit { U_PCT, U_NUM, U_X, U_S, U_WIND };
void FmtVal(char* b, size_t n, float v, Unit u) {
    switch (u) {
    case U_PCT: snprintf(b, n, "%d%%", (int)std::lround(v * 100)); break;
    case U_X: snprintf(b, n, "%.2fx", v); break;
    case U_S: snprintf(b, n, "%+.2f s", v); break;
    case U_WIND: { int p = (int)std::lround(std::fabs(v) * 100); if (!p) snprintf(b, n, "calm"); else snprintf(b, n, "%d%% %s", p, v < 0 ? "left" : "right"); break; }
    default: snprintf(b, n, "%.2f", v);
    }
}
float ToTyped(float v, Unit u) { return u == U_PCT || u == U_WIND ? v * 100 : v; }
float FromTyped(float t, Unit u) { return u == U_PCT || u == U_WIND ? t / 100 : t; }

// A row: label, a thin track with a round knob, the value. Drag, double-click or right-click to reset, Ctrl+click or
// Enter to type, Left/Right to nudge (Shift = bigger steps), Delete to reset.
bool Slider(const char* label, float* v, float lo = 0, float hi = 1, Unit u = U_PCT, const char* tip = nullptr) {
    float def = 0;
    const bool hasDef = DefaultOf(v, def);
    if (g_resetAll) { if (hasDef && *v != def) { *v = def; return true; } return false; }
    if (!Vis(label, tip)) return false;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();
    const float w = ImGui::GetContentRegionAvail().x, h = S(kRowH), cw = w - S(kRst);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    ImGui::InvisibleButton("##s", ImVec2(cw, h));
    const ImGuiID id = ImGui::GetItemID();
    const bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive(), foc = ImGui::IsItemFocused();
    Tip(tip);
    const float x0 = p.x + w * g_labelFrac, x1 = p.x + cw - S(u == U_WIND ? 92 : u == U_S ? 76 : 62), cy = p.y + h * 0.5f;
    const bool differs = hasDef && std::fabs(*v - def) > 5e-4f;
    bool changed = false, openType = false;
    if (ImGui::IsItemActivated()) {
        g_dragOk = io.MouseDown[0] && !io.KeyCtrl && io.MousePos.x >= x0 - S(10);
        if (io.MouseDown[0] && io.KeyCtrl) openType = true;
    }
    if (!act && g_holdId == id) g_holdId = 0;
    if (hov && ImGui::IsMouseDoubleClicked(0) && hasDef) {
        if (differs) { *v = def; changed = true; }
        g_holdId = id;
    } else if (act && io.MouseDown[0] && g_dragOk && g_holdId != id) {
        float t = Clamp01((io.MousePos.x - x0) / (x1 - x0));
        float nv = lo + t * (hi - lo);
        if (lo < 0 && std::fabs(nv) < 0.025f * (hi - lo)) nv = 0;      // signed sliders catch at zero
        if (nv != *v) { *v = nv; changed = true; }
    }
    if (hov && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) openType = true;
    if (foc && !io.WantTextInput) {
        const int dir = (ImGui::IsKeyPressed(ImGuiKey_RightArrow) ? 1 : 0) - (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ? 1 : 0);
        if (dir) {
            const float step = (u == U_S ? 0.05f : (hi - lo) / 50) * (io.KeyShift ? 5.0f : 1.0f);
            const float nv = std::clamp(*v + dir * step, lo, hi);
            *v = (lo < 0 && std::fabs(nv) < step * 0.5f) ? 0 : nv;
            changed = true;
            ImGui::NavMoveRequestCancel();                              // the arrow adjusts the value, it must not also move the focus
        }
        if (hasDef && differs && (ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false))) { *v = def; changed = true; }
        if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) openType = true;
    }
    if (hov && !act) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);

    RowLabel(dl, p, h, label, x0 - p.x - S(10), hov || act || foc ? kText : kDim);
    const float t = Clamp01((*v - lo) / (hi - lo));
    const float kx = x0 + (x1 - x0) * t, ox = lo < 0 ? x0 + (x1 - x0) * Clamp01(-lo / (hi - lo)) : x0;
    dl->AddRectFilled(ImVec2(x0, cy - S(1.5f)), ImVec2(x1, cy + S(1.5f)), kLine, S(2));
    dl->AddRectFilled(ImVec2(std::min(ox, kx), cy - S(1.5f)), ImVec2(std::max(ox, kx), cy + S(1.5f)), act ? kAccent : Alpha(kAccent, hov ? 0.95f : 0.8f), S(2));
    if (lo < 0) dl->AddRectFilled(ImVec2(ox - S(0.5f), cy - S(4)), ImVec2(ox + S(0.5f), cy + S(4)), kFaint);
    dl->AddCircleFilled(ImVec2(kx, cy), S(act ? 6.5f : hov ? 6.0f : 5.0f), kBg, 24);
    dl->AddCircleFilled(ImVec2(kx, cy), S(act ? 5.0f : hov ? 4.5f : 3.6f), act || hov ? IM_COL32(244, 238, 236, 255) : IM_COL32(206, 204, 208, 255), 24);
    char val[24];
    FmtVal(val, sizeof val, *v, u);
    ImVec2 ts = Measure(g_fMono, val);
    TextAt(dl, g_fMono, ImVec2(p.x + cw - ts.x, cy - ts.y * 0.5f), hov || act || foc ? kText : kDim, val);
    FocusRing(p, ImVec2(p.x + cw, p.y + h));

    if (openType) ImGui::OpenPopup("##type");
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(12), S(10)));
    if (ImGui::BeginPopup("##type")) {
        static float buf;
        if (ImGui::IsWindowAppearing()) { buf = ToTyped(*v, u); ImGui::SetKeyboardFocusHere(); }
        ImGui::TextColored(V4(kDim), "%s", Bare(label).c_str());
        ImGui::SetNextItemWidth(S(110));
        const bool pct = u == U_PCT || u == U_WIND;
        if (ImGui::InputFloat("##in", &buf, 0, 0, pct ? "%.0f" : "%.2f", ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
            *v = std::clamp(FromTyped(buf, u), lo, hi);
            changed = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        ImGui::TextColored(V4(kDim), "%s", pct ? "%" : u == U_S ? "s" : u == U_X ? "x" : "");
        char lim[48];
        snprintf(lim, sizeof lim, "%g to %g, Enter to apply", ToTyped(lo, u), ToTyped(hi, u));
        ImGui::TextColored(V4(kFaint), "%s", lim);
        if (differs) {
            char dt[24], line[48];
            FmtVal(dt, sizeof dt, def, u);
            snprintf(line, sizeof line, "Reset to default (%s)", dt);
            if (ImGui::Selectable(line)) { *v = def; changed = true; ImGui::CloseCurrentPopup(); }
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();

    if (differs) {
        char dt[24];
        FmtVal(dt, sizeof dt, def, u);
        if (ResetGlyph(ImVec2(p.x + cw, p.y), h, dt)) { *v = def; changed = true; }
    }
    ImGui::PopID();
    return changed;
}

// A switch, with its label on the left and the switch at the right edge of the value column.
bool Toggle(const char* label, bool* v, const char* tip = nullptr) {
    bool def = false;
    const bool hasDef = DefaultOf(v, def);
    if (g_resetAll) { if (hasDef && *v != def) { *v = def; return true; } return false; }
    if (!Vis(label, tip)) return false;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x, h = S(kRowH), cw = w - S(kRst);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    bool clicked = ImGui::InvisibleButton("##t", ImVec2(cw, h));
    const ImGuiID id = ImGui::GetItemID();
    const bool hov = ImGui::IsItemHovered(), foc = ImGui::IsItemFocused();
    Tip(tip);
    const bool differs = hasDef && *v != def;
    bool changed = false;
    if (clicked) { *v = !*v; changed = true; }
    if (differs && !changed && ((hov && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) ||
                                (foc && (ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false))))) { *v = def; changed = true; }
    // the knob glides
    ImGuiStorage* st = ImGui::GetStateStorage();
    float a = st->GetFloat(id, *v ? 1.0f : 0.0f);
    a = Approach(a, *v ? 1.0f : 0.0f, 18.0f, ImGui::GetIO().DeltaTime);
    st->SetFloat(id, a);
    const float cy = p.y + h * 0.5f, sw = S(32), sh = S(17), sx = p.x + cw - sw;
    RowLabel(dl, p, h, label, sx - p.x - S(14), hov || *v || foc ? kText : kDim);
    ImVec4 off = V4(IM_COL32(40, 43, 52, 255)), on = V4(kAccent);
    ImU32 track = ImGui::ColorConvertFloat4ToU32(ImVec4(Lerp(off.x, on.x, a), Lerp(off.y, on.y, a), Lerp(off.z, on.z, a), 1));
    dl->AddRectFilled(ImVec2(sx, cy - sh * 0.5f), ImVec2(sx + sw, cy + sh * 0.5f), track, sh * 0.5f);
    dl->AddCircleFilled(ImVec2(sx + sh * 0.5f + (sw - sh) * a, cy), sh * 0.5f - S(2.5f), IM_COL32(244, 240, 238, 255), 20);
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    FocusRing(p, ImVec2(p.x + cw, p.y + h));
    if (differs && !changed && ResetGlyph(ImVec2(p.x + cw, p.y), h, def ? "on" : "off")) { *v = def; changed = true; }
    ImGui::PopID();
    return changed;
}

// A drop-down. values (optional) maps list entries to the stored numbers (otherwise the entry index is stored).
bool Choice(const char* label, int* v, const char* const* items, int count, const int* values = nullptr, const char* tip = nullptr) {
    int def = 0;
    const bool hasDef = DefaultOf(v, def);
    if (g_resetAll) { if (hasDef && *v != def) { *v = def; return true; } return false; }
    if (!Vis(label, tip)) return false;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x, h = S(kRowH), cw = w - S(kRst);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float x0 = p.x + w * g_labelFrac;
    auto indexOf = [&](int val) { if (!values) return std::clamp(val, 0, count - 1); for (int i = 0; i < count; i++) if (values[i] == val) return i; return 0; };
    const int cur = indexOf(*v);
    const bool differs = hasDef && *v != def;
    bool changed = false;
    ImGui::PushID(label);
    RowLabel(dl, p, h, label, x0 - p.x - S(10), kDim);
    ImGui::SetCursorScreenPos(ImVec2(x0, p.y));
    ImGui::SetNextItemWidth(p.x + cw - x0);
    if (ImGui::BeginCombo("##c", items[cur], ImGuiComboFlags_HeightLarge)) {
        for (int i = 0; i < count; i++) {
            if (ImGui::Selectable(items[i], i == cur)) { *v = values ? values[i] : i; changed = true; }
            if (i == cur) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    Tip(tip);
    if (differs && !changed && ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) { *v = def; changed = true; }
    if (differs && !changed && ResetGlyph(ImVec2(p.x + cw, p.y), h, items[indexOf(def)])) { *v = def; changed = true; }
    ImGui::PopID();
    return changed;
}

// An accent colour row (three floats in a row inside Settings)
bool ColorRow(const char* label, float* rgb, const char* tip = nullptr) {
    float def[3] = {};
    bool hasDef = DefaultOf(&rgb[0], def[0]) && DefaultOf(&rgb[1], def[1]) && DefaultOf(&rgb[2], def[2]);
    if (g_resetAll) { if (hasDef && memcmp(rgb, def, sizeof def)) { memcpy(rgb, def, sizeof def); return true; } return false; }
    if (!Vis(label, tip)) return false;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x, h = S(kRowH), cw = w - S(kRst);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool differs = hasDef && memcmp(rgb, def, sizeof def) != 0;
    bool changed = false;
    ImGui::PushID(label);
    RowLabel(dl, p, h, label, w * g_labelFrac - S(10), kDim);
    ImGui::SetCursorScreenPos(ImVec2(p.x + w * g_labelFrac, p.y + S(1)));
    changed |= ImGui::ColorEdit3("##col", rgb, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel);
    Tip(tip);
    if (differs && !changed && ResetGlyph(ImVec2(p.x + cw, p.y), h, "pink")) { memcpy(rgb, def, sizeof def); changed = true; }
    ImGui::PopID();
    return changed;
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
        FocusRing(a, b);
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

// short formatted text for summaries (a few rotating buffers, enough for one line of UI)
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
// Explanatory text under a group. Not part of search; follows the group's Advanced rule.
void Note(const char* text) {
    if (g_searching || g_resetAll || (g_inAdv && !g_advOn)) return;
    if (!g_secShown) SectionHeader();
    ImGui::PushStyleColor(ImGuiCol_Text, V4(kDim));
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

int g_hoverTile = -1;          // built-in preset tile under the pointer (the caption describes it)
int g_basedKind = -1;          // what the weather was last set from: 0 built-in preset, 1 saved preset
int g_basedIdx = -1;
std::string g_basedUser;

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

TileResult Tile(const char* id, const char* name, const Settings& look, bool active, bool edited, ImVec2 size, uint32_t seed, float time) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + size.x, p0.y + size.y);
    TileResult res;
    res.clicked = ImGui::InvisibleButton(id, size);
    res.rightClicked = ImGui::IsItemClicked(ImGuiMouseButton_Right);
    bool hov = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    FocusRing(p0, p1);
    ImGuiStorage* st = ImGui::GetStateStorage();
    ImGuiID gid = ImGui::GetItemID();
    float g = Approach(st->GetFloat(gid, 0), hov || active ? 1.0f : 0.0f, 12.0f, ImGui::GetIO().DeltaTime);
    st->SetFloat(gid, g);
    // idle tiles hold still; the one you point at (and the one in use) comes alive
    float tt = st->GetFloat(gid + 1, seed * 0.37f) + ImGui::GetIO().DeltaTime * (0.12f + 0.88f * g);
    st->SetFloat(gid + 1, tt);
    PaintWeather(dl, p0, p1, look, seed, tt, g);
    if (held) dl->AddRectFilled(p0, p1, IM_COL32(0, 0, 0, 50), S(8));
    ImU32 border = active ? kAccent : edited ? Alpha(kAccent, 0.55f) : Alpha(IM_COL32(255, 255, 255, 255), 0.07f + 0.16f * g);
    dl->AddRect(p0, p1, border, S(8), 0, S(active ? 1.6f : 1.0f));
    if (active) dl->AddCircleFilled(ImVec2(p1.x - S(10), p0.y + S(10)), S(3), kAccent, 12);
    else if (edited) dl->AddCircle(ImVec2(p1.x - S(10), p0.y + S(10)), S(3), kAccent, 12, S(1.3f));   // hollow: changed since this preset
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
    if (g_snap && !g_snapUser) { g_userDirty = false; return; }   // a picture shows no personal presets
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
    const int cols = std::clamp((int)((w + gap) / (S(118) + gap)), 3, 6);
    const ImVec2 size(std::floor((w - gap * (cols - 1)) / cols), S(48));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, gap));
    static float time = 0;
    time += ImGui::GetIO().DeltaTime;
    int n = 0;
    auto place = [&]() { if (n % cols) ImGui::SameLine(); n++; };
    for (int i = 0; i < kPresetCount; i++) {
        place();
        char id[16]; snprintf(id, sizeof id, "##p%d", i);
        const bool active = s.preset == i && s.userPreset.empty();
        const bool edited = s.preset < 0 && s.userPreset.empty() && g_basedKind == 0 && g_basedIdx == i;
        if (Tile(id, kPresetNames[i], g_builtin[i], active, edited, size, 11u + i * 7u, time).clicked) {
            s.ApplyPreset(i);
            changed = true;
        }
        if (ImGui::IsItemHovered()) g_hoverTile = i;
        Tip("Sets the weather only. Lyrics, sound and behaviour stay as they are.");
    }
    for (size_t i = 0; i < g_user.size(); i++) {
        place();
        ImGui::PushID((int)i + 1000);
        auto r = Tile("##u", g_user[i].first.c_str(), g_user[i].second, s.userPreset == g_user[i].first, s.userPreset.empty() && s.preset < 0 && g_basedKind == 1 && g_basedUser == g_user[i].first, size, 101u + (uint32_t)i * 13u, time);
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
        int col = n % cols;
        ImVec2 ssize = col == 0 ? ImVec2(w, S(34)) : ImVec2(w - (size.x + gap) * col, size.y);
        place();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + ssize.x, p0.y + ssize.y);
        bool click = ImGui::InvisibleButton("##save", ssize);
        bool hov = ImGui::IsItemHovered();
        FocusRing(p0, p1);
        Tip("Saves the weather as it is now under a name you choose. Saved presets appear here; right-click one to overwrite or delete it.");
        dl->AddRectFilled(p0, p1, hov ? IM_COL32(28, 30, 37, 255) : IM_COL32(19, 21, 26, 255), S(8));
        dl->AddRect(p0, p1, hov ? Alpha(kAccent, 0.8f) : kLine, S(8), 0, S(1));
        const char* t = "save current weather as a preset";
        ImVec2 ts = Measure(g_fMono, t);
        if (ts.x > ssize.x - S(40)) { t = "save current"; ts = Measure(g_fMono, t); }
        if (ts.x > ssize.x - S(40)) { t = "save"; ts = Measure(g_fMono, t); }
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
    const float w = ImGui::GetContentRegionAvail().x, h = S(54);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##view", ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive(), foc = ImGui::IsItemFocused();
    Tip("How much the weather may get in the way. Left: full cinematic weather. Right: the desktop stays easy to read. Applies at once.");
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kPanel, S(10));
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), hov || act ? IM_COL32(56, 60, 71, 255) : kLine, S(10));
    const float x0 = p.x + S(16), x1 = p.x + w - S(16), ty = p.y + S(36);
    bool changed = false;
    if (hov && ImGui::IsMouseDoubleClicked(0)) { *v = g_def.clarity; changed = true; g_holdId = ImGui::GetItemID(); }
    else if (act && g_holdId != ImGui::GetItemID()) {
        float nv = Clamp01((io.MousePos.x - x0) / (x1 - x0));
        if (nv != *v) { *v = nv; changed = true; }
    }
    if (!act && g_holdId == ImGui::GetItemID()) g_holdId = 0;
    if (hov && io.MouseWheel != 0) { *v = Clamp01(*v + io.MouseWheel * 0.05f); changed = true; }
    if (hov && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && *v != g_def.clarity) { *v = g_def.clarity; changed = true; }
    if (foc && !io.WantTextInput) {
        const int dir = (ImGui::IsKeyPressed(ImGuiKey_RightArrow) ? 1 : 0) - (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ? 1 : 0);
        if (dir) { *v = Clamp01(*v + dir * 0.02f * (io.KeyShift ? 5.0f : 1.0f)); changed = true; ImGui::NavMoveRequestCancel(); }
        if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && *v != g_def.clarity) { *v = g_def.clarity; changed = true; }
    }

    FocusRing(p, ImVec2(p.x + w, p.y + h));
    TextAt(dl, g_fText, ImVec2(x0, p.y + S(7)), kText, "Viewability");
    const char* word = *v < 0.12f ? "full weather" : *v < 0.4f ? "cinematic" : *v < 0.7f ? "balanced" : *v < 0.92f ? "easy to read" : "barely there";
    char val[48]; snprintf(val, sizeof val, "%s  %d", word, (int)std::lround(*v * 100));
    ImVec2 ts = Measure(g_fMono, val);
    TextAt(dl, g_fMono, ImVec2(x1 - ts.x, p.y + S(11)), kDim, val);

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

// ---------------------------------------------------------------- chrome: header, sidebar, page header

bool g_focusSearch = false;
float g_footTip = 0;

// The app icon as a texture for the header: the PNG built into the exe as resource 2. Made on the device the UI
// draws with (the app's, or the offscreen snapshot's own).
ID3D11Device* g_uiDevice = nullptr;
// An encoded picture (png, jpeg...) as a texture on the given device; null if it cannot be read.
ComPtr<ID3D11ShaderResourceView> DecodeImage(const BYTE* data, size_t size, ID3D11Device* dev) {
    ComPtr<ID3D11ShaderResourceView> srv;
    if (!data || !size || !dev) return srv;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICStream> st;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> fr;
    ComPtr<IWICFormatConverter> cv;
    UINT w = 0, h = 0;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateStream(&st)) || FAILED(st->InitializeFromMemory((BYTE*)data, (DWORD)size)) ||
        FAILED(wic->CreateDecoderFromStream(st.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &dec)) || FAILED(dec->GetFrame(0, &fr)) ||
        FAILED(wic->CreateFormatConverter(&cv)) ||
        FAILED(cv->Initialize(fr.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(cv->GetSize(&w, &h)) || w == 0 || h == 0 || w > 8192 || h > 8192)
        return srv;
    std::vector<BYTE> px((size_t)w * h * 4);
    if (FAILED(cv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data()))) return srv;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{px.data(), w * 4, 0};
    ComPtr<ID3D11Texture2D> tex;
    if (SUCCEEDED(dev->CreateTexture2D(&d, &sd, &tex))) dev->CreateShaderResourceView(tex.Get(), nullptr, &srv);
    return srv;
}

ID3D11ShaderResourceView* LogoSrv() {
    static ComPtr<ID3D11ShaderResourceView> srv;
    static bool tried = false;
    if (tried || !g_uiDevice) return srv.Get();
    tried = true;
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(2), RT_RCDATA);
    HGLOBAL g = r ? LoadResource(nullptr, r) : nullptr;
    if (const BYTE* data = g ? (const BYTE*)LockResource(g) : nullptr) srv = DecodeImage(data, SizeofResource(nullptr, r), g_uiDevice);
    return srv.Get();
}

// The pixel-art logo, pixel-sharp: whole multiples of its 32 px, sampled nearest (ImGui samples smoothly otherwise).
// Returns the size it was drawn at.
float DrawLogo(ImDrawList* dl, ImVec2 centre) {
    ID3D11ShaderResourceView* logo = LogoSrv();
    if (!logo) return 0;
    const float k = (float)std::max(1, (int)std::floor(g_sc + 0.25f)), sz = 32 * k;
    ImVec2 a(std::round(centre.x - sz * 0.5f), std::round(centre.y - sz * 0.5f));
    dl->AddCallback([](const ImDrawList*, const ImDrawCmd*) {
        auto* rs = (ImGui_ImplDX11_RenderState*)ImGui::GetPlatformIO().Renderer_RenderState;
        static ComPtr<ID3D11SamplerState> point;
        static ID3D11Device* made = nullptr;
        if (!rs) return;
        if (made != rs->Device) {
            D3D11_SAMPLER_DESC d{};
            d.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
            d.AddressU = d.AddressV = d.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            d.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
            point.Reset();
            rs->Device->CreateSamplerState(&d, &point);
            made = rs->Device;
        }
        rs->DeviceContext->PSSetSamplers(0, 1, point.GetAddressOf());
    }, nullptr);
    dl->AddImage((ImTextureID)logo, a, ImVec2(a.x + sz, a.y + sz));
    dl->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
    return sz;
}

void Header(float fps, bool& paused) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x, h = S(44);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    // the app icon itself (res/overcast_32.png, built into the exe)
    float lw = DrawLogo(dl, ImVec2(p.x + S(15), p.y + S(15)));
    TextAt(dl, g_fTitle, ImVec2(p.x + std::max(S(38), S(15) + lw * 0.5f + S(8)), p.y + S(15) - g_fTitle->FontSize * 0.5f - S(1)), kText, "overcast");

    // live / paused pill on the right
    const char* label = paused ? "paused" : "live";
    ImVec2 ts = Measure(g_fMono, label);
    float bw = ts.x + S(34), bh = S(24);
    ImVec2 b0(p.x + w - bw, p.y + S(15) - bh * 0.5f), b1(p.x + w, p.y + S(15) + bh * 0.5f);
    ImGui::SetCursorScreenPos(b0);
    if (ImGui::InvisibleButton("##pause", ImVec2(bw, bh))) paused = !paused;
    bool hov = ImGui::IsItemHovered();
    FocusRing(b0, b1);
    dl->AddRectFilled(b0, b1, hov ? IM_COL32(34, 37, 45, 255) : kPanel, bh * 0.5f);
    dl->AddRect(b0, b1, kLine, bh * 0.5f);
    float pulse = paused ? 0.5f : 0.65f + 0.35f * std::sin((float)ImGui::GetTime() * 2.4f);
    dl->AddCircleFilled(ImVec2(b0.x + S(13), (b0.y + b1.y) * 0.5f), S(3.2f), paused ? kFaint : Alpha(IM_COL32(112, 196, 138, 255), pulse), 12);
    TextAt(dl, g_fMono, ImVec2(b0.x + S(23), (b0.y + b1.y) * 0.5f - ts.y * 0.5f), paused ? kDim : kText, label);
    if (hov) { ImGui::SetMouseCursor(ImGuiMouseCursor_Hand); ImGui::SetTooltip(paused ? "Resume the weather (Ctrl + Alt + W)" : "Pause the weather (Ctrl + Alt + W)"); }
    char f[24]; snprintf(f, sizeof f, "%.0f fps", fps);
    ImVec2 fs = Measure(g_fMono, f);
    const float fx = b0.x - fs.x - S(12);
    TextAt(dl, g_fMono, ImVec2(fx, (b0.y + b1.y) * 0.5f - fs.y * 0.5f), kDim, f);

    // search box: filters every setting on every page by name
    const float sw = std::clamp(fx - S(16) - (p.x + S(190)), S(120), S(300)), sh = S(28);
    ImGui::SetCursorScreenPos(ImVec2(fx - S(16) - sw, p.y + S(15) - sh * 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, sh * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(S(14), S(5)));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, V4(kPanel));
    ImGui::SetNextItemWidth(sw);
    if (g_focusSearch) { ImGui::SetKeyboardFocusHere(); g_focusSearch = false; }
    ImGui::InputTextWithHint("##search", "Search settings  (Ctrl+F)", g_query, sizeof g_query);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    const ImVec2 q0 = ImGui::GetItemRectMin(), q1 = ImGui::GetItemRectMax();
    if (ImGui::IsItemActive()) dl->AddRect(q0, q1, Alpha(kAccent, 0.6f), sh * 0.5f);
    else dl->AddRect(q0, q1, kLine, sh * 0.5f);
    if (ImGui::IsItemFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape)) { g_query[0] = 0; ImGui::ClearActiveID(); }
    if (g_query[0]) {                                                   // a small x that clears it
        ImGui::SetCursorScreenPos(ImVec2(q1.x - S(26), q0.y));
        if (ImGui::InvisibleButton("##clearq", ImVec2(S(26), sh))) { g_query[0] = 0; ImGui::ClearActiveID(); }
        const bool ch = ImGui::IsItemHovered();
        const ImVec2 m(q1.x - S(15), (q0.y + q1.y) * 0.5f);
        const ImU32 xc = ch ? kText : kDim;
        dl->AddLine(ImVec2(m.x - S(3.5f), m.y - S(3.5f)), ImVec2(m.x + S(3.5f), m.y + S(3.5f)), xc, S(1.4f));
        dl->AddLine(ImVec2(m.x - S(3.5f), m.y + S(3.5f)), ImVec2(m.x + S(3.5f), m.y - S(3.5f)), xc, S(1.4f));
        if (ch) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h));
    ImGui::Dummy(ImVec2(w, 0));
}

const char* kPageNames[kPages] = {"Overview", "Weather", "Glass", "Lyrics", "Music & sound", "System"};
const char* kMusicModes[] = {"off", "subtle", "musical", "full show"};

// which music-reaction preset the per-effect amounts match (by the two most telling values): 0 off, 1..3 presets, -1 custom
int MusicMode(const Settings& s) {
    if (s.musicWeather <= 0.001f) return 0;
    static const float rainAt[3] = {0.3f, 0.6f, 1.0f}, snowAt[3] = {0.35f, 0.65f, 1.0f};
    for (int i = 0; i < 3; i++) if (std::fabs(s.mwRain - rainAt[i]) < 0.01f && std::fabs(s.mwSnow - snowAt[i]) < 0.01f) return i + 1;
    return -1;
}

void Sidebar(Settings& s, bool& changed) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x, h = S(36);
    const ImU32 green = IM_COL32(112, 196, 138, 255);
    for (int i = 0; i < kPages; i++) {
        const ImVec2 a = ImGui::GetCursorScreenPos(), b(a.x + w, a.y + h);
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##page", ImVec2(w, h))) { s.uiPage = i; g_query[0] = 0; changed = true; }
        const bool hov = ImGui::IsItemHovered(), foc = ImGui::IsItemFocused(), sel = !g_searching && s.uiPage == i;
        ImGui::PopID();
        if (sel) dl->AddRectFilled(a, b, kPanel, S(8));
        else if (hov) dl->AddRectFilled(a, b, IM_COL32(19, 21, 26, 255), S(8));
        if (sel) dl->AddRectFilled(ImVec2(a.x + S(1), a.y + S(9)), ImVec2(a.x + S(4), b.y - S(9)), kAccent, S(2));
        if (foc && GImGui->NavCursorVisible) dl->AddRect(a, b, Alpha(kAccent, 0.75f), S(8), 0, S(1.4f));
        TextAt(dl, g_fText, ImVec2(a.x + S(16), a.y + (h - g_fText->FontSize) * 0.5f - S(1)), sel ? kText : hov ? IM_COL32(190, 194, 204, 255) : kDim, kPageNames[i]);
        // one-glance state on the pages that can be switched off
        const char* st = nullptr;
        bool on = false;
        if (i == 3) { st = s.ly.enabled ? "on" : "off"; on = s.ly.enabled; }
        if (i == 4) { int m = MusicMode(s); st = m < 0 ? "custom" : kMusicModes[m]; on = m != 0; }
        if (st) {
            ImVec2 ts = Measure(g_fMono, st);
            TextAt(dl, g_fMono, ImVec2(b.x - ts.x - S(10), a.y + (h - ts.y) * 0.5f), on ? green : kFaint, st);
        }
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
}

// The title of the page, and its two page-wide controls: Advanced and Reset page.
void PageHeader(Settings& s, int page, bool& changed) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x, h = S(40);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    TextAt(dl, g_fTitle, ImVec2(p.x, p.y + S(4)), kText, g_searching ? "Search" : kPageNames[page]);
    if (g_searching) {
        const char* t = "Searching every page. Esc clears.";
        ImVec2 ts = Measure(g_fMono, t);
        TextAt(dl, g_fMono, ImVec2(p.x + w - ts.x, p.y + S(10)), kDim, t);
    } else if (page > 0) {
        const bool adv = (s.uiAdv >> page) & 1;
        const float tw = Measure(g_fText, "Advanced").x, sw = S(32), sh = S(17), tot = tw + S(10) + sw;
        const float x = p.x + w - tot;
        ImGui::SetCursorScreenPos(ImVec2(x - S(6), p.y + S(1)));
        ImGui::PushID("adv");
        if (ImGui::InvisibleButton("##adv", ImVec2(tot + S(6), S(30)))) { s.uiAdv ^= 1 << page; changed = true; }
        const bool hov = ImGui::IsItemHovered();
        Tip("Show the fine-tuning controls on this page. Remembered per page.");
        ImGuiStorage* st = ImGui::GetStateStorage();
        const ImGuiID id = ImGui::GetItemID();
        float a = Approach(st->GetFloat(id, adv ? 1.0f : 0.0f), adv ? 1.0f : 0.0f, 18.0f, ImGui::GetIO().DeltaTime);
        st->SetFloat(id, a);
        const float cy = p.y + S(16);
        TextAt(dl, g_fText, ImVec2(x, cy - g_fText->FontSize * 0.5f - S(1)), adv || hov ? kText : kDim, "Advanced");
        ImVec4 off = V4(IM_COL32(40, 43, 52, 255)), on = V4(kAccent);
        ImU32 track = ImGui::ColorConvertFloat4ToU32(ImVec4(Lerp(off.x, on.x, a), Lerp(off.y, on.y, a), Lerp(off.z, on.z, a), 1));
        const float sx = x + tw + S(10);
        dl->AddRectFilled(ImVec2(sx, cy - sh * 0.5f), ImVec2(sx + sw, cy + sh * 0.5f), track, sh * 0.5f);
        dl->AddCircleFilled(ImVec2(sx + sh * 0.5f + (sw - sh) * a, cy), sh * 0.5f - S(2.5f), IM_COL32(244, 240, 238, 255), 20);
        FocusRing(ImVec2(x - S(6), p.y + S(1)), ImVec2(x + tot, p.y + S(31)));
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::PopID();

        // Reset page: asks twice (the second click within three seconds does it)
        static double armed = -10;
        const bool isArmed = ImGui::GetTime() - armed < 3.0;
        const char* rl = isArmed ? "Click again to reset this page" : "Reset page";
        const float rw = Measure(g_fText, rl).x;
        ImGui::SetCursorScreenPos(ImVec2(x - S(24) - rw - S(6), p.y + S(1)));
        ImGui::PushID("reset");
        if (ImGui::InvisibleButton("##rp", ImVec2(rw + S(12), S(30)))) {
            if (isArmed) { g_resetAll = true; armed = -10; changed = true; } else armed = ImGui::GetTime();
        }
        const bool rh = ImGui::IsItemHovered();
        Tip("Puts every setting on this page, including the Advanced ones, back to its default. Other pages stay as they are.");
        TextAt(dl, g_fText, ImVec2(x - S(24) - rw, cy - g_fText->FontSize * 0.5f - S(1)), isArmed ? kAccent : rh ? kText : kDim, rl);
        FocusRing(ImVec2(x - S(24) - rw - S(6), p.y + S(1)), ImVec2(x - S(24) + S(6), p.y + S(31)));
        if (rh) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::PopID();
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h));
    ImGui::Dummy(ImVec2(w, 0));
}

// ---------------------------------------------------------------- pages

const char* kPresetInfo[] = {
    "a few thin streaks and a lightly speckled pane",
    "steady, calm rain with a little condensation",
    "little rain in the air, a pane full of fat drops",
    "heavy rain, spray and wind, a darker sky",
    "heavy rain, lightning, strong wind, dark sky",
    "a soft, wet pane with the desktop slightly out of focus",
    "thick fog and condensation, almost no rain",
    "soft snow drifting in a light wind",
    "dense snow, strong wind, deep piles",
    "no weather at all, just the lyrics over a clear desktop",
};

// One line under the preset tiles: what the chosen preset is, or what you are pointing at, and whether the weather
// has been changed from it since.
void PresetCaption(Settings& s, bool& changed) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x, h = S(24);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool builtin = s.userPreset.empty() && s.preset >= 0, user = !s.userPreset.empty(), custom = !builtin && !user;
    std::string name, desc;
    if (g_hoverTile >= 0) { name = kPresetNames[g_hoverTile]; desc = kPresetInfo[g_hoverTile]; }
    else if (builtin) { name = kPresetNames[s.preset]; desc = kPresetInfo[s.preset]; }
    else if (user) { name = s.userPreset; desc = "your saved preset"; }
    else {
        name = "Custom weather";
        desc = g_basedKind == 0 ? Fmt("changed from %s", kPresetNames[g_basedIdx]) : g_basedKind == 1 ? Fmt("changed from %s", g_basedUser.c_str()) : "set by hand";
    }
    float x = p.x;
    if (g_hoverTile < 0 && custom && g_basedKind >= 0) {      // hollow dot: edited
        dl->AddCircle(ImVec2(x + S(4), p.y + h * 0.5f - S(1)), S(3.2f), kAccent, 12, S(1.3f));
        x += S(14);
    }
    TextAt(dl, g_fText, ImVec2(x, p.y + (h - g_fText->FontSize) * 0.5f - S(1)), kText, name.c_str());
    x += Measure(g_fText, name.c_str()).x;
    std::string d = std::string("  -  ") + desc;
    TextAt(dl, g_fText, ImVec2(x, p.y + (h - g_fText->FontSize) * 0.5f - S(1)), kDim, d.c_str());
    if (g_hoverTile < 0 && custom && g_basedKind >= 0) {      // way back to the preset it was edited from
        const char* t = "back to preset";
        ImVec2 ts = Measure(g_fMono, t);
        ImGui::SetCursorScreenPos(ImVec2(p.x + w - ts.x - S(12), p.y));
        if (ImGui::InvisibleButton("##revert", ImVec2(ts.x + S(12), h))) {
            if (g_basedKind == 0) s.ApplyPreset(g_basedIdx); else s.ApplyUserPreset(g_basedUser);
            changed = true;
        }
        const bool hov = ImGui::IsItemHovered();
        FocusRing(ImVec2(p.x + w - ts.x - S(12), p.y), ImVec2(p.x + w, p.y + h));
        TextAt(dl, g_fMono, ImVec2(p.x + w - ts.x - S(6), p.y + (h - ts.y) * 0.5f), hov ? kText : kAccent, t);
        if (hov) { ImGui::SetMouseCursor(ImGuiMouseCursor_Hand); ImGui::SetTooltip("Put the weather back to how this preset made it."); }
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h));
    ImGui::Dummy(ImVec2(w, 0));
}

// pill "dot + text" for the Overview state line; returns its width
float Chip(ImDrawList* dl, ImVec2 p, const char* text, bool on) {
    ImVec2 ts = Measure(g_fMono, text);
    const float wd = ts.x + S(30), hh = S(24);
    dl->AddRectFilled(p, ImVec2(p.x + wd, p.y + hh), kPanel, hh * 0.5f);
    dl->AddRect(p, ImVec2(p.x + wd, p.y + hh), kLine, hh * 0.5f);
    dl->AddCircleFilled(ImVec2(p.x + S(12), p.y + hh * 0.5f), S(3.2f), on ? IM_COL32(112, 196, 138, 255) : kFaint, 12);
    TextAt(dl, g_fMono, ImVec2(p.x + S(22), p.y + (hh - ts.y) * 0.5f), on ? kText : kDim, text);
    return wd;
}

// The Overview's title row: what is on, at a glance.
void OverviewHeader(Settings& s) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x, h = S(40);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    TextAt(dl, g_fTitle, ImVec2(p.x, p.y + S(4)), kText, "Overview");
    struct C { std::string t; bool on; } chips[4];
    const bool builtin = s.userPreset.empty() && s.preset >= 0;
    chips[0] = {builtin ? kPresetNames[s.preset] : !s.userPreset.empty() ? s.userPreset : "custom weather", true};
    chips[1] = {s.ly.enabled ? "lyrics on" : "lyrics off", s.ly.enabled};
    const int m = MusicMode(s);
    chips[2] = {m == 0 ? "music: off" : m < 0 ? "music: custom" : std::string("music: ") + kMusicModes[m], m != 0};
    chips[3] = {s.sound ? Fmt("sound %d%%", P(s.volume)) : "sound off", s.sound};
    float tot = 0;
    for (auto& c : chips) tot += Measure(g_fMono, c.t.c_str()).x + S(30) + S(6);
    float x = p.x + w - tot + S(6);
    const float titleEnd = p.x + Measure(g_fTitle, "Overview").x + S(20);
    if (x < titleEnd) x = titleEnd;                                   // narrow: the first chips are simply cut off by the edge
    for (auto& c : chips) {
        if (x + Measure(g_fMono, c.t.c_str()).x + S(30) > p.x + w + 1) break;
        x += Chip(dl, ImVec2(x, p.y + S(5)), c.t.c_str(), c.on) + S(6);
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h));
    ImGui::Dummy(ImVec2(w, 0));
}

void MusicModeRow(Settings& s, bool& changed) {
    const int active = MusicMode(s);
    int c = Segments(kMusicModes, 4, active);
    if (c == 0) { s.musicWeather = 0; changed = true; }
    else if (c > 0) { s.MusicPreset(c - 1); if (s.musicWeather <= 0.001f) s.musicWeather = 1; changed = true; }
}

void PageOverview(Settings& s, bool& changed, bool& weather) {
    g_hoverTile = -1;
    PresetGrid(s, changed);
    PresetCaption(s, changed);
    ImGui::Dummy(ImVec2(0, S(4)));
    if (Viewability(&s.clarity)) { changed = true; g_handEdit = true; }
    const bool two = ImGui::GetContentRegionAvail().x >= S(560);
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(S(14), 0));
    if (ImGui::BeginTable("##ov", two ? 2 : 1, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX)) {
        ImGui::TableNextColumn();
        g_labelFrac = two ? 0.42f : 0.38f;
        Section("WEATHER");
        weather |= Slider("rain", &s.rain, 0, 1, U_PCT, "How much rain falls through the air.");
        weather |= Slider("water on glass", &s.glass, 0, 1, U_PCT, "How much of the pane is covered in drops.");
        weather |= Slider("snow", &s.snow, 0, 1, U_PCT, "How much snow falls.");
        weather |= Slider("lightning", &s.storm, 0, 1, U_PCT, "How often lightning strikes. 0 = never.");
        weather |= Slider("wind", &s.wind, -1, 1, U_WIND, "Pushes rain and snow sideways. Left of the middle blows to the left.");
        weather |= Slider("overcast", &s.darkness, 0, 0.8f, U_PCT, "Dims the desktop like a grey day.");
        weather |= Slider("fog banks", &s.haze, 0, 1, U_PCT, "Slow drifting fog in the air behind the glass.");
        if (two) ImGui::TableNextColumn(); else ImGui::Dummy(ImVec2(0, S(4)));
        Section("LYRICS");
        changed |= Toggle("show lyrics", &s.ly.enabled, "Shows the words of the song that is playing, animated over your desktop.");
        changed |= Slider("text size", &s.ly.scale, 0.5f, 1.6f, U_PCT, "How big the lyrics are. 100% is the normal size.");
        changed |= Toggle("auto-sync", &s.ly.autoSync, "Listens to the song and shifts the lyrics until the words land on the singing.");
        changed |= Slider("sync offset", &s.ly.offset, -2.0f, 2.0f, U_S, "Shifts the lyrics by hand. Plus = earlier, minus = later.");
        Section("WEATHER FOLLOWS THE MUSIC");
        SectionHeader();
        MusicModeRow(s, changed);
        Section("SOUND");
        changed |= Toggle("weather sound", &s.sound, "Rain, wind and thunder you can hear.");
        changed |= Slider("volume", &s.volume, 0, 1, U_PCT, "Loudness of the weather sound.");
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();
    g_labelFrac = 0.38f;
}

void PageWeather(Settings& s, bool& ch, bool& wt) {
    Section("RAIN");
    wt |= Slider("amount", &s.rain, 0, 1, U_PCT, "How much rain falls through the air.");
    wt |= Slider("speed", &s.rainSpeed, 0, 1, U_PCT, "How fast the raindrops fall.");
    Section("RAIN", true);
    wt |= Slider("streak length", &s.rainLength, 0, 1, U_PCT, "How long each falling streak looks.");
    wt |= Slider("splashes", &s.splashes, 0, 1, U_PCT, "Drops bursting where rain hits window tops, the taskbar and the lyrics.");
    Section("STORM");
    wt |= Slider("lightning", &s.storm, 0, 1, U_PCT, "How often lightning strikes. 0 = never.");
    Section("STORM", true);
    wt |= Slider("flash brightness", &s.lightning, 0, 1, U_PCT, "How bright a lightning flash is. On HDR screens it goes above normal white.");
    Section("SNOW");
    wt |= Slider("amount##snow", &s.snow, 0, 1, U_PCT, "How much snow falls.");
    wt |= Slider("flake size", &s.snowSize, 0, 1, U_PCT, "How big the snowflakes are.");
    Section("SNOW", true);
    wt |= Slider("piles", &s.snowPile, 0, 1, U_PCT, "How high snow builds up on window tops and the taskbar.");
    wt |= Slider("depth of field", &s.bokeh, 0, 1, U_PCT, "Flakes close to you turn into soft out-of-focus discs.");
    Section("AIR AND LIGHT");
    wt |= Slider("wind", &s.wind, -1, 1, U_WIND, "Pushes rain and snow sideways. Left of the middle blows to the left.");
    wt |= Slider("overcast", &s.darkness, 0, 0.8f, U_PCT, "Dims the desktop like a grey day.");
    wt |= Slider("fog banks", &s.haze, 0, 1, U_PCT, "Slow drifting fog in the air behind the glass.");
    Section("AIR AND LIGHT", true);
    wt |= Slider("gusts", &s.gusts, 0, 1, U_PCT, "How much the wind comes and goes in bursts.");
    wt |= Slider("vignette", &s.vignette, 0, 1, U_PCT, "Darkens the edges of the screen.");
}

void PageGlass(Settings& s, bool& ch, bool& wt) {
    Section("WATER");
    wt |= Slider("water on glass", &s.glass, 0, 1, U_PCT, "How much of the pane is covered in drops.");
    wt |= Slider("drop size", &s.dropSize, 0, 1, U_PCT, "How big the drops are.");
    wt |= Slider("condensation", &s.fog, 0, 1, U_PCT, "Fog on the inside of the pane. Your cursor wipes it, and it slowly comes back.");
    wt |= Slider("background blur", &s.focus, 0, 1, U_PCT, "Puts the desktop out of focus behind the glass.");
    Section("WATER", true);
    static const char* q[] = {"standard", "high"};
    ch |= Choice("drop quality", &s.dropQuality, q, 2, nullptr, "High uses a finer water simulation and smoother drop edges. Standard is lighter on the graphics card.");
    Section("LIGHT IN THE DROPS");
    wt |= Slider("refraction", &s.refraction, 0, 1.5f, U_PCT, "How strongly drops bend what is behind them.");
    wt |= Slider("wet sill reflections", &s.reflect, 0, 1, U_PCT, "The wet ledge along the bottom of the screen that mirrors the desktop.");
    Section("LIGHT IN THE DROPS", true);
    wt |= Slider("roundness", &s.roundness, 0, 1, U_PCT, "From a flat film of water to a round bead.");
    wt |= Slider("depth shading", &s.shading, 0, 1, U_PCT, "Shadows and focused light that give drops their depth.");
    wt |= Slider("glints", &s.specular, 0, 1, U_PCT, "Bright highlights on the drops.");
    wt |= Slider("dark rims", &s.rimDark, 0, 1.5f, U_PCT, "The dark edge around a drop where light bounces back inside.");
    wt |= Slider("colour fringes", &s.dispersion, 0, 1, U_PCT, "Rainbow edges inside big drops.");
    wt |= Slider("softness in drops", &s.dropBlur, 0, 1, U_PCT, "Softens the picture inside each drop.");
    Section("HOW DROPS MOVE", true);
    wt |= Slider("stickiness", &s.stickiness, 0.4f, 2.5f, U_X, "How long drops cling to the glass before they run.");
    wt |= Slider("run speed", &s.slideSpeed, 0.2f, 3.0f, U_X, "How fast drops run down once they let go.");
    wt |= Slider("trail beads", &s.beads, 0, 2, U_X, "Small beads a running drop leaves behind.");
    Section("MIST AND SPOTS");
    wt |= Slider("spray mist", &s.mist, 0, 1, U_PCT, "Fine spray on the outside of the pane; running drops clear paths through it.");
    Section("MIST AND SPOTS", true);
    wt |= Slider("fog returns", &s.fogRegrow, 0, 1, U_PCT, "How fast wiped condensation grows back.");
    wt |= Slider("fog glow", &s.fogGlow, 0, 1, U_PCT, "How much the condensation lights up with the weather's light.");
    wt |= Slider("water spots", &s.dirt, 0, 1, U_PCT, "Dried water spots and smudges on the pane.");
}

void PageLyrics(Settings& s, bool& ch, bool& wt) {
    Section("LYRICS");
    ch |= Toggle("show lyrics", &s.ly.enabled, "Shows the words of the song that is playing, animated over your desktop.");
    {
        static std::vector<std::string> lookNames;
        static std::vector<const char*> looks;
        if (looks.empty()) {
            lookNames.push_back("auto (follows the song)");
            for (int i = 0; i < kinetic::StyleCount(); i++) lookNames.push_back(kinetic::StyleName(i));
            for (auto& n : lookNames) looks.push_back(n.c_str());
        }
        ch |= Choice("style", &s.ly.look, looks.data(), (int)looks.size(), nullptr, "The art direction of the lyrics. Auto picks one that fits each song.");
        if (s.ly.look == 0 || g_resetAll) ch |= Slider("variety", &s.ly.variety, 0, 1, U_PCT, "How far the automatic style may stray from a safe look.");
    }
    ch |= Slider("text size", &s.ly.scale, 0.5f, 1.6f, U_PCT, "How big the lyrics are. 100% is the normal size.");
    int count = g_snap ? 1 : std::min(std::max(1, GetSystemMetrics(SM_CMONITORS)), 8);
    static char names[8][16];
    static const char* ptr[8];
    for (int i = 0; i < count; i++) { snprintf(names[i], sizeof names[i], "screen %d", i + 1); ptr[i] = names[i]; }
    if (count > 1) ch |= Choice("screen", &s.ly.monitor, ptr, count, nullptr, "Which screen shows the lyrics.");
    static const char* areas[] = {"full screen", "centre band", "lower third"};
    ch |= Choice("area", &s.ly.area, areas, 3, nullptr, "Where on the screen the lyrics may appear.");
    if (!g_snap) { std::string st = Narrow(kinetic::Status()); if (!st.empty()) Note(st.c_str()); }
    Section("TIMING");
    ch |= Toggle("auto-sync", &s.ly.autoSync, "Listens to the song and shifts the lyrics until the words land on the singing.");
    ch |= Slider("sync offset", &s.ly.offset, -2.0f, 2.0f, U_S, "Shifts the lyrics by hand. Plus = earlier, minus = later. Use it when the words come too late or too early.");
    Section("ON SCREEN");
    ch |= Toggle("song card", &s.ly.showInfo, "Shows the song title and artist for a moment when a song starts.");
    ch |= Toggle("clock while nothing plays", &s.ly.idleClock, "Shows a clock where the lyrics would be while no music is playing.");

    Section("LOOK", true);
    static std::vector<const char*> layouts;
    if (layouts.empty()) { layouts.push_back("auto"); for (int i = 0; i < kinetic::LayoutCount(); i++) layouts.push_back(kinetic::LayoutName(i)); }
    ch |= Choice("layout", &s.ly.layout, layouts.data(), (int)layouts.size(), nullptr, "How the words of a line are arranged. Auto lets the song decide.");
    static const char* themes[] = {"mixed", "energetic", "smooth", "letters"};
    ch |= Choice("motion", &s.ly.themeSet, themes, 4, nullptr, "The kind of movement the words use.");
    static const char* bgs[] = {"none (over the desktop)", "dim", "album art", "colour gradient", "flowing colours"};
    ch |= Choice("background", &s.ly.background, bgs, 5, nullptr, "What sits behind the words. None keeps your desktop visible.");
    if (s.ly.background > 0 || g_resetAll) {
        ch |= Slider("background opacity", &s.ly.bgOpacity, 0, 1, U_PCT);
        ch |= Slider("background dim", &s.ly.dim, 0, 1, U_PCT);
    }
    ch |= Slider("glow", &s.ly.glow, 0, 1, U_PCT, "A soft light around the sung words.");
    ch |= Slider("HDR punch", &s.ly.hdrBoost, 1.0f, 3.0f, U_X, "How far sung words glow above normal white on HDR screens.");
    ch |= Toggle("accent from album art", &s.ly.autoAccent, "Takes the highlight colour from the cover of the playing song.");
    if (!s.ly.autoAccent || g_resetAll) ch |= ColorRow("accent colour", s.ly.accent, "The highlight colour used when it is not taken from the album art.");
    Section("MOTION", true);
    ch |= Slider("chaos", &s.ly.chaos, 0, 1, U_PCT, "How wild and unpredictable the movement gets.");
    ch |= Slider("beat reaction", &s.ly.react, 0, 1, U_PCT, "How much the words jump to the beat.");
    ch |= Slider("camera", &s.ly.camera, 0, 1, U_PCT, "How much the view swings, zooms and tilts.");
    ch |= Toggle("shared words travel", &s.ly.carry, "A word that appears in the next line slides over instead of disappearing and returning.");
    ch |= Toggle("verse and chorus moves", &s.ly.choreo, "Verses and choruses get their own staging.");
    Section("IN THE WEATHER", true);
    ch |= Toggle("behind the glass", &s.lyricsBehindGlass, "The weather sits in front of the words, so drops bend them.");
    ch |= Slider("weather on the words", &s.lyricWeather, 0, 1, U_PCT, "Rain splashing on the letters, snow caps, drips, frost the words melt through.");
    ch |= Slider("shade on bright desktops", &s.lyricScrim, 0, 1, U_PCT, "A soft, invisible shade behind the words so they stay readable over white pages.");
    Section("SOUND EFFECTS (EXPERIMENTAL)", true);
    ch |= Toggle("sound effects", &s.ly.sfx, "Sound effects that move with the words.");
    if (s.ly.sfx || g_resetAll) {
        ch |= Slider("effects volume", &s.ly.sfxVolume, 0, 1, U_PCT);
        static std::vector<const char*> chars;   // follow the lyric style, or one direction's sound by hand
        if (chars.empty()) { chars.push_back("follow the lyric style"); for (int i = 0; i < kinetic::StyleCount(); i++) chars.push_back(kinetic::StyleName(i)); }
        ch |= Choice("character", &s.ly.sfxLook, chars.data(), (int)chars.size(), nullptr, "Which sound character the effects use.");
    }
}

void PageMusic(Settings& s, bool& ch, bool& wt) {
    Section("WEATHER FOLLOWS THE MUSIC");
    if (!g_resetAll && Vis("music reaction", "off subtle musical full show")) { MusicModeRow(s, ch); g_shown--; }
    const int mode = MusicMode(s);
    if (mode != 0 || g_resetAll) {
        ch |= Slider("amount##musicmaster", &s.musicWeather, 0, 1, U_PCT, "Scales every reaction below at once.");
        ch |= Slider("song's colours", &s.mwLook, 0, 1, U_PCT, "Lightning, fog glow and reflections take on the colours of the song's look.");
    }
    Note("Works with any audio. Everything goes still when nothing plays; lightning needs the lightning slider on the Weather page above zero.");
    if (mode != 0 || g_resetAll) {
        Section("PER EFFECT", true);
        ch |= Slider("rain swells", &s.mwRain, 0, 1, U_PCT, "Rain gets heavier with the music.");
        ch |= Slider("gusts##music", &s.mwWind, 0, 1, U_PCT, "Wind gusts follow the music.");
        ch |= Slider("lightning on drops", &s.mwLightning, 0, 1, U_PCT, "Lightning strikes on the big drops of a song.");
        ch |= Slider("snow swirls on kicks", &s.mwSnow, 0, 1, U_PCT, "Snow swirls with each kick drum.");
        ch |= Slider("drops run on bass", &s.mwDrops, 0, 1, U_PCT, "Drops on the glass start running with the bass.");
        ch |= Slider("fog breathes", &s.mwFog, 0, 1, U_PCT, "Condensation swells and fades with the music.");
        ch |= Slider("sill ripples on kicks", &s.mwSill, 0, 1, U_PCT, "The wet sill at the bottom ripples with each kick.");
        ch |= Slider("words pulse their light", &s.mwLight, 0, 1, U_PCT, "The lyrics' glow pulses with the music.");
    }
    Section("WEATHER SOUND");
    ch |= Toggle("weather sound", &s.sound, "Rain, wind and thunder you can hear.");
    ch |= Slider("volume", &s.volume, 0, 1, U_PCT, "Loudness of the weather sound.");
    Section("MIX", true);
    ch |= Slider("rain", &s.rainVolume, 0, 1, U_PCT, "Loudness of the rain.");
    ch |= Slider("wind##vol", &s.windVolume, 0, 1, U_PCT, "Loudness of the wind.");
    ch |= Slider("thunder", &s.thunderVolume, 0, 1, U_PCT, "Loudness of the thunder.");
    Note("Soft rain, rain on the window, a downpour, wind and blizzard fade into each other with the weather; thunder arrives later the further away the strike was.");
}

void PageSystem(Settings& s, bool& ch, bool& wt) {
    Section("BEHAVIOUR");
    ch |= Toggle("windows are roofs", &s.windowsAreRoofs, "Rain and snow land on window edges and pile up there.");
    ch |= Toggle("cursor plays with the weather", &s.cursorInteracts, "Your cursor wipes fog off the glass and disturbs drops.");
    ch |= Toggle("keep focused window clear", &s.keepFocusClear, "The window you are working in stays free of weather.");
    ch |= Toggle("hide in fullscreen apps", &s.pauseFullscreen, "Pauses the weather while a game or video fills the screen.");
    ch |= Toggle("show in screen sharing", &s.showInCapture, "Discord, OBS and screenshots will show the weather too. Off hides it from them.");
    static bool autoStart = g_snap ? false : AutoStartGet();
    if (Toggle("start with Windows", &autoStart, "Starts overcast when you sign in.") && !g_snap) AutoStartSet(autoStart);
    Section("PERFORMANCE", true);
    static const char* caps[] = {"monitor refresh rate", "120 fps", "60 fps", "30 fps"};
    static const int values[] = {0, 120, 60, 30};
    ch |= Choice("frame rate", &s.fpsCap, caps, 4, values, "Lower it to save power and graphics card time.");
    if (!g_searching && !g_resetAll) {
        Section("GOOD TO KNOW");
        Note("Ctrl + Alt + W pauses and resumes the weather.\nRight-click or double-click a setting to reset it; Ctrl + click a slider to type a number.\nWith the keyboard: arrows move between rows, Left and Right change a slider, Delete resets it.\nCtrl + PageUp and Ctrl + PageDown switch pages, Ctrl + F searches.\nRight-click a saved preset to overwrite or delete it. The tray icon opens this window; right-click it for presets.");
        ImGui::Dummy(ImVec2(0, S(8)));
        if (ImGui::Button("Reset all weather values to defaults")) {
            s.ApplyPreset(-1);                 // behaviour, sound, lyrics and the window's own state stay; the weather goes back to defaults
            s.clarity = g_def.clarity;
            ch = true;
        }
    }
}

typedef void (*PageFn)(Settings&, bool&, bool&);
PageFn kPageFns[kPages] = {nullptr, PageWeather, PageGlass, PageLyrics, PageMusic, PageSystem};

// Context, fonts and style; shared by the real window and the offscreen --ui-snapshot.
// ---------------------------------------------------------------- tray flyout
// Left-click on the tray icon opens this small panel above the icon: what is playing, how the lyrics are doing, the
// weather presets and viewability, pause and the way to the full settings. It has its own window and ImGui context
// (sharing the settings window's fonts) and closes when it loses focus, like the Windows 11 quick settings.

HWND g_fly{};
ComPtr<IDXGISwapChain1> g_flySwap;
ComPtr<ID3D11RenderTargetView> g_flyRtv;
ImGuiContext *g_flyCtx = nullptr, *g_mainCtx = nullptr;
bool g_flyVisible = false;
double g_flyHiddenAt = -1;
int g_flyW = 0, g_flyH = 0;
ComPtr<ID3D11ShaderResourceView> g_cover;
uint32_t g_coverArt = 0, g_coverTrack = 0;
bool g_flyOpenSettings = false;
constexpr float kFlyW = 360, kFlyH = 548;

void FlyHide() {
    if (!g_flyVisible) return;
    ShowWindow(g_fly, SW_HIDE);
    g_flyVisible = false;
    g_flyHiddenAt = NowSeconds();
}

LRESULT CALLBACK FlyProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (g_flyCtx) {
        ImGuiContext* prev = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(g_flyCtx);
        LRESULT r = ImGui_ImplWin32_WndProcHandler(h, m, w, l);
        ImGui::SetCurrentContext(prev);
        if (r) return r;
    }
    switch (m) {
    case WM_ACTIVATE:
        if (LOWORD(w) == WA_INACTIVE) FlyHide();
        return 0;
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) { FlyHide(); return 0; }
        break;
    case WM_CLOSE:
        FlyHide();
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

void FlyCreateRT() {
    ComPtr<ID3D11Texture2D> back;
    g_flySwap->GetBuffer(0, IID_PPV_ARGS(&back));
    g_gpu.device->CreateRenderTargetView(back.Get(), nullptr, &g_flyRtv);
}

bool FlyInit() {
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = FlyProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"overcast.flyout";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    g_flyW = (int)S(kFlyW); g_flyH = (int)S(kFlyH);
    g_fly = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, wc.lpszClassName, L"overcast", WS_POPUP, 0, 0, g_flyW, g_flyH,
                            nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_fly) return false;
    // Windows 11: rounded corners and the system shadow, a dark hairline border
    DWORD corner = 2;   // DWMWCP_ROUND
    DwmSetWindowAttribute(g_fly, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &corner, sizeof corner);
    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_fly, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    COLORREF border = RGB(46, 49, 58);
    DwmSetWindowAttribute(g_fly, 34 /*DWMWA_BORDER_COLOR*/, &border, sizeof border);
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (FAILED(g_gpu.factory->CreateSwapChainForHwnd(g_gpu.device.Get(), g_fly, &sd, nullptr, nullptr, &g_flySwap))) return false;
    FlyCreateRT();
    g_mainCtx = ImGui::GetCurrentContext();
    g_flyCtx = ImGui::CreateContext(ImGui::GetIO().Fonts);   // same fonts as the settings window
    ImGui::SetCurrentContext(g_flyCtx);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    Style();
    ImGui_ImplWin32_Init(g_fly);
    ImGui_ImplDX11_Init(g_gpu.device.Get(), g_gpu.ctx.Get());
    ImGui::SetCurrentContext(g_mainCtx);
    return true;
}

// Above the tray icon, inside the work area, on whichever edge the taskbar is.
void FlyPlace(HWND trayWnd, UINT trayId) {
    NOTIFYICONIDENTIFIER ni{sizeof ni};
    ni.hWnd = trayWnd; ni.uID = trayId;
    RECT ir{};
    POINT a;
    if (SUCCEEDED(Shell_NotifyIconGetRect(&ni, &ir))) a = {(ir.left + ir.right) / 2, (ir.top + ir.bottom) / 2};
    else GetCursorPos(&a);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromPoint(a, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT wa = mi.rcWork, mr = mi.rcMonitor;
    const int W = g_flyW, H = g_flyH, gap = (int)S(12);
    int x = a.x - W / 2, y;
    if (wa.bottom < mr.bottom) y = wa.bottom - H - gap;                     // taskbar at the bottom
    else if (wa.top > mr.top) y = wa.top + gap;                             // at the top
    else if (wa.left > mr.left) { x = wa.left + gap; y = a.y - H / 2; }     // left
    else if (wa.right < mr.right) { x = wa.right - W - gap; y = a.y - H / 2; }
    else y = a.y > (mr.top + mr.bottom) / 2 ? a.y - H - gap * 2 : a.y + gap * 2;   // auto-hidden taskbar
    x = std::clamp(x, (int)wa.left + gap, (int)wa.right - W - gap);
    y = std::clamp(y, (int)wa.top + gap, (int)wa.bottom - H - gap);
    SetWindowPos(g_fly, HWND_TOPMOST, x, y, W, H, SWP_SHOWWINDOW);
}

// The playing song's cover, decoded once per change.
ID3D11ShaderResourceView* Cover(const NowPlaying& np, ID3D11Device* dev) {
    if (np.art.empty()) { g_cover.Reset(); g_coverArt = 0; return nullptr; }
    if (np.artId != g_coverArt || np.trackId != g_coverTrack) {
        g_coverArt = np.artId; g_coverTrack = np.trackId;
        g_cover = DecodeImage(np.art.data(), np.art.size(), dev);
    }
    return g_cover.Get();
}

std::string Clock(double t) {
    if (t < 0 || t > 359999) t = 0;
    int s = (int)t;
    return Fmt("%d:%02d", s / 60, s % 60);
}

// text cut to a width with an ellipsis
void TextFit(ImDrawList* dl, ImFont* f, ImVec2 p, ImU32 col, const std::string& t, float maxW) {
    if (Measure(f, t.c_str()).x <= maxW) { TextAt(dl, f, p, col, t.c_str()); return; }
    std::string s = t;
    while (!s.empty() && Measure(f, (s + "...").c_str()).x > maxW) {
        s.pop_back();
        while (!s.empty() && (s.back() & 0xC0) == 0x80) s.pop_back();   // never cut a UTF-8 character in half
    }
    TextAt(dl, f, p, col, (s + "...").c_str());
}

// a small round icon button; draw(dl, centre, colour) paints the glyph
template <class F> bool IconButton(const char* id, float d, F draw, const char* tip = nullptr) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool c = ImGui::InvisibleButton(id, ImVec2(d, d));
    bool hov = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 ctr(p.x + d * 0.5f, p.y + d * 0.5f);
    dl->AddCircleFilled(ctr, d * 0.5f, held ? kAccentDeep : hov ? IM_COL32(44, 47, 57, 255) : IM_COL32(31, 33, 41, 255), 24);
    draw(dl, ctr, hov ? kText : IM_COL32(200, 203, 212, 255));
    FocusRing(p, ImVec2(p.x + d, p.y + d));
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (tip) Tip(tip);
    return c;
}

// a pill-shaped text button
bool PillButton(const char* label, ImVec2 size, bool primary = false) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool c = ImGui::InvisibleButton(label, size);
    bool hov = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImU32 bg = primary ? (held ? kAccentDeep : hov ? IM_COL32(222, 100, 102, 255) : kAccent)
                       : (held ? kAccentDeep : hov ? IM_COL32(44, 47, 57, 255) : IM_COL32(31, 33, 41, 255));
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), bg, size.y * 0.5f);
    std::string bare = Bare(label);
    ImVec2 ts = Measure(g_fText, bare.c_str());
    TextAt(dl, g_fText, ImVec2(p.x + (size.x - ts.x) * 0.5f, p.y + (size.y - ts.y) * 0.5f - S(1)), primary || hov ? IM_COL32(255, 255, 255, 255) : kText, bare.c_str());
    FocusRing(p, ImVec2(p.x + size.x, p.y + size.y));
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return c;
}

void FlyLabel(const char* t) {
    ImGui::Dummy(ImVec2(0, S(6)));
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    ImVec2 ts = Measure(g_fMono, t);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    TextAt(dl, g_fMono, p, kDim, t);
    dl->AddRectFilled(ImVec2(p.x + ts.x + S(10), p.y + ts.y * 0.5f), ImVec2(p.x + w, p.y + ts.y * 0.5f + S(1)), kLine);
    ImGui::Dummy(ImVec2(w, ts.y + S(4)));
}

void FlyFrame(Settings& s, bool& changed, bool& paused, ID3D11Device* dev) {
    g_cur = &s;
    const bool keepSearch = g_searching;
    g_searching = false; g_advOn = true; g_inAdv = false; g_resetAll = false; g_secTitle = nullptr;
    if (g_builtin.empty())
        for (int i = 0; i < kPresetCount; i++) { Settings k; k.ApplyPreset(i); g_builtin.push_back(k); }

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(16), S(14)));
    ImGui::Begin("##fly", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float W = ImGui::GetContentRegionAvail().x;
    const double now = NowSeconds();
    float dtime = ImGui::GetIO().DeltaTime;

    // ---- header: the app, and whether the weather runs
    {
        ImVec2 p = ImGui::GetCursorScreenPos();
        float lw = DrawLogo(dl, ImVec2(p.x + S(11), p.y + S(11)));
        TextAt(dl, g_fText, ImVec2(p.x + std::max(S(30), S(11) + lw * 0.5f + S(8)), p.y + S(11) - g_fText->FontSize * 0.5f - S(1)), kText, "overcast");
        const char* st = paused ? "paused" : "live";
        ImVec2 ts = Measure(g_fMono, st);
        float pw = ts.x + S(26), ph = S(22);
        ImVec2 a(p.x + W - pw, p.y), b(p.x + W, p.y + ph);
        ImGui::SetCursorScreenPos(a);
        if (ImGui::InvisibleButton("##live", ImVec2(pw, ph))) { paused = !paused; changed = true; }
        bool hov = ImGui::IsItemHovered();
        Tip(paused ? "Weather is paused. Click to resume (Ctrl+Alt+W)." : "Weather is running. Click to pause (Ctrl+Alt+W).");
        dl->AddRectFilled(a, b, hov ? IM_COL32(40, 43, 52, 255) : IM_COL32(28, 30, 37, 255), ph * 0.5f);
        dl->AddCircleFilled(ImVec2(a.x + S(11), a.y + ph * 0.5f), S(3.2f), paused ? kDim : IM_COL32(110, 214, 140, 255), 12);
        TextAt(dl, g_fMono, ImVec2(a.x + S(19), a.y + (ph - ts.y) * 0.5f), paused ? kDim : kText, st);
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + S(30)));
    }

    // ---- now playing
    NowPlaying np = kinetic::demo::Active() ? kinetic::demo::Playing() : media::Snapshot();
    const bool song = np.valid && !np.title.empty();
    {
        ImVec2 p = ImGui::GetCursorScreenPos();
        const float ch = S(96), art = S(64), pad = S(12);
        ImVec2 q(p.x + W, p.y + ch);
        dl->AddRectFilled(p, q, kPanel, S(12));
        ImVec2 a0(p.x + pad, p.y + pad), a1(a0.x + art, a0.y + art);
        ID3D11ShaderResourceView* cov = song ? Cover(np, dev) : nullptr;
        if (cov) dl->AddImageRounded((ImTextureID)cov, a0, a1, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, S(8));
        else {
            dl->AddRectFilled(a0, a1, IM_COL32(30, 33, 41, 255), S(8));
            // a quiet note glyph
            ImVec2 c((a0.x + a1.x) * 0.5f, (a0.y + a1.y) * 0.5f);
            dl->AddCircleFilled(ImVec2(c.x - S(5), c.y + S(8)), S(6), IM_COL32(70, 75, 90, 255), 16);
            dl->AddRectFilled(ImVec2(c.x, c.y - S(14)), ImVec2(c.x + S(2.5f), c.y + S(8)), IM_COL32(70, 75, 90, 255));
            dl->AddRectFilled(ImVec2(c.x, c.y - S(14)), ImVec2(c.x + S(10), c.y - S(10)), IM_COL32(70, 75, 90, 255), S(1));
        }
        const float tx = a1.x + S(12), tw = q.x - pad - tx;
        if (song) {
            TextFit(dl, g_fText, ImVec2(tx, a0.y + S(2)), IM_COL32(255, 255, 255, 255), Narrow(np.title), tw);
            TextFit(dl, g_fText, ImVec2(tx, a0.y + S(22)), kDim, Narrow(np.artist.empty() ? std::wstring(L"Unknown artist") : np.artist), tw);
            // the player: "Spotify.exe", "dev.addenator.Swiftify.Qt", "Chrome!App" -> its readable name
            std::string app;
            {
                std::string raw = Narrow(np.app);
                if (raw.size() > 4 && _stricmp(raw.c_str() + raw.size() - 4, ".exe") == 0) raw.resize(raw.size() - 4);
                for (size_t i = 0; i <= raw.size();) {
                    size_t j = raw.find_first_of(".!_", i);
                    if (j == std::string::npos) j = raw.size();
                    std::string part = raw.substr(i, j - i), low = Lower(part);
                    if (part.size() > 2 && low != "app" && low != "desktop" && low != "exe" && low != "com" && low != "dev" && low != "org") app = part;
                    i = j + 1;
                }
                if (app.empty()) app = raw;
                if (!app.empty()) app[0] = (char)toupper((unsigned char)app[0]);
            }
            double dur = np.duration, pos = np.Position(now);
            std::string times = dur > 1 ? Clock(pos) + " / " + Clock(dur) : "";
            float timesW = times.empty() ? 0 : Measure(g_fMono, times.c_str()).x;
            TextFit(dl, g_fMono, ImVec2(tx, a0.y + S(46)), kFaint, (np.playing ? "" : "paused \xc2\xb7 ") + app, tw - timesW - S(8));
            if (!times.empty()) TextAt(dl, g_fMono, ImVec2(q.x - pad - timesW, a0.y + S(46)), kFaint, times.c_str());
            // progress
            float fr = dur > 1 ? (float)Clamp01(pos / dur) : 0;
            float by = p.y + ch - S(12);
            dl->AddRectFilled(ImVec2(p.x + pad, by), ImVec2(q.x - pad, by + S(3)), IM_COL32(40, 43, 52, 255), S(2));
            dl->AddRectFilled(ImVec2(p.x + pad, by), ImVec2(p.x + pad + (q.x - p.x - 2 * pad) * fr, by + S(3)), kAccent, S(2));
        } else {
            TextAt(dl, g_fText, ImVec2(tx, a0.y + S(6)), kText, "Nothing playing");
            ImGui::PushClipRect(ImVec2(tx, a0.y), ImVec2(q.x - pad, q.y), true);
            ImVec2 tp(tx, a0.y + S(30));
            dl->AddText(g_fText, g_fText->FontSize * 0.82f, tp, kDim, "Lyrics appear when Spotify, a browser or", nullptr, tw);
            dl->AddText(g_fText, g_fText->FontSize * 0.82f, ImVec2(tp.x, tp.y + S(16)), kDim, "any player plays music.", nullptr, tw);
            ImGui::PopClipRect();
        }
        ImGui::Dummy(ImVec2(W, ch));
    }

    // ---- lyrics
    FlyLabel("LYRICS");
    {
        // status: a dot and the source, without the style note kinetic adds
        std::string st = Narrow(kinetic::Status());
        if (auto bar = st.find(" | "); bar != std::string::npos) st.resize(bar);
        ImU32 dot = kDim;
        if (!s.ly.enabled) st = "turned off";
        else if (!song) st = "waiting for a song";
        else if (st.empty() || st.find("finding") != std::string::npos) { st = "finding lyrics..."; dot = IM_COL32(232, 186, 92, 255); }
        else if (st.find("no ") == 0) dot = IM_COL32(200, 110, 100, 255);
        else dot = IM_COL32(110, 214, 140, 255);
        ImVec2 p = ImGui::GetCursorScreenPos();
        const float rh = S(28);
        dl->AddCircleFilled(ImVec2(p.x + S(5), p.y + rh * 0.5f), S(3.5f), dot, 12);
        TextFit(dl, g_fText, ImVec2(p.x + S(16), p.y + (rh - g_fText->FontSize) * 0.5f - S(1)), kText, st, W - S(80));
        // show lyrics switch
        float sw = S(34), sh = S(18), sx = p.x + W - sw, cy = p.y + rh * 0.5f;
        ImGui::SetCursorScreenPos(ImVec2(sx - S(4), p.y));
        if (ImGui::InvisibleButton("##lyon", ImVec2(sw + S(4), rh))) { s.ly.enabled = !s.ly.enabled; changed = true; }
        bool hov = ImGui::IsItemHovered();
        Tip(s.ly.enabled ? "Lyrics are shown. Click to hide them." : "Lyrics are hidden. Click to show them.");
        ImGuiStorage* stg = ImGui::GetStateStorage();
        ImGuiID kid = ImGui::GetID("##lyknob");
        float k = Approach(stg->GetFloat(kid, s.ly.enabled ? 1.f : 0.f), s.ly.enabled ? 1.f : 0.f, 18.f, dtime);
        stg->SetFloat(kid, k);
        ImVec4 off = V4(IM_COL32(48, 51, 61, 255)), on = V4(kAccent);
        dl->AddRectFilled(ImVec2(sx, cy - sh * 0.5f), ImVec2(sx + sw, cy + sh * 0.5f),
                          ImGui::ColorConvertFloat4ToU32(ImVec4(Lerp(off.x, on.x, k), Lerp(off.y, on.y, k), Lerp(off.z, on.z, k), 1)), sh * 0.5f);
        dl->AddCircleFilled(ImVec2(sx + sh * 0.5f + (sw - sh) * k, cy), sh * 0.5f - S(2.5f), IM_COL32(244, 240, 238, 255), 20);
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rh + S(4)));

        // timing: nudge earlier / later, and start listening again
        p = ImGui::GetCursorScreenPos();
        const float bd = S(28);
        TextAt(dl, g_fText, ImVec2(p.x, p.y + (bd - g_fText->FontSize) * 0.5f - S(1)), kDim, "Timing");
        float bx = p.x + S(64);
        ImGui::SetCursorScreenPos(ImVec2(bx, p.y));
        ImGui::BeginDisabled(!s.ly.enabled);
        auto minus = [](ImDrawList* d, ImVec2 c, ImU32 col) { d->AddRectFilled(ImVec2(c.x - S(5), c.y - S(0.9f)), ImVec2(c.x + S(5), c.y + S(0.9f)), col); };
        auto plus = [](ImDrawList* d, ImVec2 c, ImU32 col) { d->AddRectFilled(ImVec2(c.x - S(5), c.y - S(0.9f)), ImVec2(c.x + S(5), c.y + S(0.9f)), col);
                                                              d->AddRectFilled(ImVec2(c.x - S(0.9f), c.y - S(5)), ImVec2(c.x + S(0.9f), c.y + S(5)), col); };
        if (IconButton("##later", bd, minus, "Lyrics 0.1 s later")) { s.ly.offset = std::round((s.ly.offset - 0.1f) * 10) / 10; changed = true; }
        const char* offTxt = Fmt("%+.1f s", s.ly.offset);
        ImVec2 os = Measure(g_fMono, offTxt);
        float vw = S(62);
        TextAt(dl, g_fMono, ImVec2(bx + bd + (vw - os.x) * 0.5f, p.y + (bd - os.y) * 0.5f), std::abs(s.ly.offset) > 0.01f ? kText : kDim, offTxt);
        ImGui::SetCursorScreenPos(ImVec2(bx + bd + vw, p.y));
        if (IconButton("##earlier", bd, plus, "Lyrics 0.1 s earlier")) { s.ly.offset = std::round((s.ly.offset + 0.1f) * 10) / 10; changed = true; }
        ImGui::SetCursorScreenPos(ImVec2(p.x + W - S(92), p.y));
        if (PillButton("Re-sync##rs", ImVec2(S(92), bd))) sync::Resync();
        Tip("Forget the timing learned for this song and listen for the vocals again.");
        ImGui::EndDisabled();
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + bd + S(4)));
        if (s.ly.enabled && song && s.ly.autoSync) {
            float c = sync::Confidence();
            const char* t = c > 0 ? Fmt("auto-sync locked, %+.2f s, %d%% sure", sync::Offset(), (int)std::lround(c * 100)) : "auto-sync is listening for the vocals";
            TextAt(dl, g_fMono, ImGui::GetCursorScreenPos(), kFaint, t);
            ImGui::Dummy(ImVec2(W, g_fMono->FontSize + S(2)));
        }
    }

    // ---- weather
    FlyLabel("WEATHER");
    {
        const int cols = 5;
        const float gap = S(6), tw = std::floor((W - gap * (cols - 1)) / cols), th = S(42);
        int hover = -1;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, gap));
        static float tick = 0;
        tick += dtime;
        for (int i = 0; i < kPresetCount; i++) {
            if (i % cols) ImGui::SameLine();
            const bool active = s.preset == i && s.userPreset.empty();
            if (Tile(Fmt("##fp%d", i), "", g_builtin[i], active, false, ImVec2(tw, th), 11u + i * 7u, tick).clicked) {
                s.ApplyPreset(i); changed = true;
            }
            if (ImGui::IsItemHovered()) hover = i;
        }
        ImGui::PopStyleVar();
        int show = hover >= 0 ? hover : (s.userPreset.empty() ? s.preset : -1);
        ImVec2 p = ImGui::GetCursorScreenPos();
        if (show >= 0) {
            TextAt(dl, g_fText, p, hover >= 0 ? kText : IM_COL32(255, 255, 255, 255), kPresetNames[show]);
            float nx = Measure(g_fText, kPresetNames[show]).x + S(8);
            ImGui::PushClipRect(ImVec2(p.x + nx, p.y), ImVec2(p.x + W, p.y + S(40)), true);
            dl->AddText(g_fText, g_fText->FontSize * 0.82f, ImVec2(p.x + nx, p.y + S(2)), kDim, kPresetInfo[show]);
            ImGui::PopClipRect();
        } else {
            TextAt(dl, g_fText, p, kText, s.userPreset.empty() ? "Custom weather" : s.userPreset.c_str());
        }
        ImGui::Dummy(ImVec2(W, g_fText->FontSize + S(6)));

        // viewability: five steps from cinematic to easy reading
        static const char* vn[5] = {"Full weather", "Cinematic", "Balanced", "Easy to read", "Barely there"};
        int cur = std::clamp((int)std::lround(s.clarity * 4), 0, 4);
        p = ImGui::GetCursorScreenPos();
        TextAt(dl, g_fText, p, kDim, "Viewability");
        ImVec2 cs = Measure(g_fText, vn[cur]);
        TextAt(dl, g_fText, ImVec2(p.x + W - cs.x, p.y), kText, vn[cur]);
        float ty = p.y + g_fText->FontSize + S(14);
        const float x0 = p.x + S(8), x1 = p.x + W - S(8);
        dl->AddRectFilled(ImVec2(x0, ty - S(1.5f)), ImVec2(x1, ty + S(1.5f)), IM_COL32(44, 47, 57, 255), S(2));
        dl->AddRectFilled(ImVec2(x0, ty - S(1.5f)), ImVec2(x0 + (x1 - x0) * cur / 4.f, ty + S(1.5f)), kAccentDeep, S(2));
        for (int i = 0; i < 5; i++) {
            float x = x0 + (x1 - x0) * i / 4.f;
            ImGui::SetCursorScreenPos(ImVec2(x - S(16), ty - S(14)));
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("##vw", ImVec2(S(32), S(28)))) { s.clarity = i / 4.0f; changed = true; g_handEdit = true; }
            bool hov = ImGui::IsItemHovered();
            if (hov) { ImGui::SetMouseCursor(ImGuiMouseCursor_Hand); Tip(vn[i]); }
            ImGui::PopID();
            dl->AddCircleFilled(ImVec2(x, ty), i == cur ? S(7.5f) : hov ? S(5.5f) : S(4.5f), i == cur ? kAccent : i < cur ? kAccentDeep : IM_COL32(64, 68, 80, 255), 20);
            if (i == cur) dl->AddCircleFilled(ImVec2(x, ty), S(2.6f), IM_COL32(255, 240, 236, 255), 12);
        }
        ImGui::SetCursorScreenPos(ImVec2(p.x, ty + S(18)));
        TextAt(dl, g_fMono, ImVec2(p.x, ty + S(10)), kFaint, "more weather");
        ImVec2 rs = Measure(g_fMono, "easier to read");
        TextAt(dl, g_fMono, ImVec2(p.x + W - rs.x, ty + S(10)), kFaint, "easier to read");
        ImGui::Dummy(ImVec2(W, S(16)));
    }

    // ---- footer
    {
        float bh = S(34);
        ImVec2 p = ImGui::GetCursorScreenPos();
        float y = ImGui::GetWindowPos().y + ImGui::GetWindowSize().y - S(14) - bh;
        dl->AddRectFilled(ImVec2(ImGui::GetWindowPos().x, y - S(12)), ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowSize().x, y - S(11)), kLine);
        ImGui::SetCursorScreenPos(ImVec2(p.x, std::max(p.y, y)));
        float half = (W - S(8)) * 0.5f;
        if (PillButton(paused ? "Resume weather##pz" : "Pause weather##pz", ImVec2(half, bh))) { paused = !paused; changed = true; }
        Tip("Ctrl+Alt+W pauses and resumes from anywhere.");
        ImGui::SameLine(0, S(8));
        if (PillButton("All settings##st", ImVec2(half, bh), true)) g_flyOpenSettings = true;
    }
    ImGui::End();
    ImGui::PopStyleVar();
    g_searching = keepSearch;
}

void SetupContext() {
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
    if (GetEnvironmentVariableW(L"OVERCAST_UI_TAB", tabEnv, 8)) g_envPage = std::clamp(_wtoi(tabEnv), 0, kPages - 1);
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
}

}

bool Init() {
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = Proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"overcast.settings";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = AppIcon(GetSystemMetrics(SM_CXICON));
    wc.hIconSm = AppIcon(GetSystemMetrics(SM_CXSMICON));
    RegisterClassExW(&wc);
    g_sc = GetDpiForSystem() / 96.0f;
    int w = (int)S(920), h = (int)S(680);
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    h = std::min(h, (int)(work.bottom - work.top) - (int)S(40));
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"overcast", WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX,
                             work.right - w - (int)S(24), work.bottom - h - (int)S(24), w, h, nullptr, nullptr, wc.hInstance, nullptr);
    // the taskbar button and Alt+Tab ask the window first: give it the icon outright, not only through its class
    SendMessageW(g_hwnd, WM_SETICON, ICON_BIG, (LPARAM)AppIcon(GetSystemMetrics(SM_CXICON)));
    SendMessageW(g_hwnd, WM_SETICON, ICON_SMALL, (LPARAM)AppIcon(GetSystemMetrics(SM_CXSMICON)));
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

    SetupContext();
    ImGui_ImplWin32_Init(g_hwnd);
    g_uiDevice = g_gpu.device.Get();
    ImGui_ImplDX11_Init(g_gpu.device.Get(), g_gpu.ctx.Get());
    return true;
}

HWND Window() { return g_hwnd; }
bool TakeHandEdit() { bool e = g_handEdit; g_handEdit = false; return e; }
void SetModalTick(void (*tick)()) { g_tick = tick; }
bool Visible() { return g_visible; }
void Show() {
    if (!g_hwnd) return;
    ShowWindow(g_hwnd, IsIconic(g_hwnd) ? SW_RESTORE : SW_SHOWNORMAL);
    SetForegroundWindow(g_hwnd);
    g_visible = true;
}
void Toggle() { if (g_visible && !IsIconic(g_hwnd)) { ShowWindow(g_hwnd, SW_HIDE); g_visible = false; } else Show(); }
void ToggleFlyout(HWND trayWnd, UINT trayId) {
    if (g_flyVisible) { FlyHide(); return; }
    if (g_flyHiddenAt >= 0 && NowSeconds() - g_flyHiddenAt < 0.25) return;   // this click is what closed it
    if (!g_fly && !FlyInit()) return;
    FlyPlace(trayWnd, trayId);
    SetForegroundWindow(g_fly);
    g_flyVisible = true;
}
bool FlyoutVisible() { return g_flyVisible; }

namespace { void Frame(Settings& s, bool& changed, float fps, bool& paused); }

void Render(Settings& s, bool& changed, float fps, bool& paused) {
    if (g_flyVisible && g_flyCtx) {
        ImGuiContext* prev = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(g_flyCtx);
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        FlyFrame(s, changed, paused, g_gpu.device.Get());
        ImGui::Render();
        float clear[4] = {13 / 255.f, 14 / 255.f, 17 / 255.f, 1};
        g_gpu.ctx->OMSetRenderTargets(1, g_flyRtv.GetAddressOf(), nullptr);
        g_gpu.ctx->ClearRenderTargetView(g_flyRtv.Get(), clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_flySwap->Present(0, 0);
        ImGui::SetCurrentContext(prev);
        if (g_flyOpenSettings) { g_flyOpenSettings = false; FlyHide(); Show(); }
    }
    if (!g_visible || !g_hwnd || IsIconic(g_hwnd)) return;
    if (g_resizeW) {
        g_rtv.Reset();
        g_swap->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
        g_resizeW = g_resizeH = 0;
        CreateRT();
    }
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    Frame(s, changed, fps, paused);
    ImGui::Render();
    float clear[4] = {13 / 255.f, 14 / 255.f, 17 / 255.f, 1};
    g_gpu.ctx->OMSetRenderTargets(1, g_rtv.GetAddressOf(), nullptr);
    g_gpu.ctx->ClearRenderTargetView(g_rtv.Get(), clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    g_swap->Present(0, 0);
}

namespace {
// One frame of the settings UI between NewFrame and Render (the real window and --ui-snapshot both call this).
void Frame(Settings& s, bool& changed, float fps, bool& paused) {
    g_cur = &s;
    static bool first = true;
    if (first) { first = false; if (g_envPage >= 0) s.uiPage = g_envPage; }
    s.uiPage = std::clamp(s.uiPage, 0, kPages - 1);
    // the search box's words (all must match)
    g_words.clear();
    {
        std::string q = Lower(g_query);
        for (size_t i = 0; i < q.size();) {
            while (i < q.size() && q[i] == ' ') i++;
            size_t j = i;
            while (j < q.size() && q[j] != ' ') j++;
            if (j > i) g_words.push_back(q.substr(i, j - i));
            i = j;
        }
    }
    g_searching = !g_words.empty();
    // remember which preset the weather was last set from, so an edited one can say so and offer the way back
    if (s.userPreset.empty() && s.preset >= 0) { g_basedKind = 0; g_basedIdx = s.preset; }
    else if (!s.userPreset.empty()) { g_basedKind = 1; g_basedUser = s.userPreset; }

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("##main", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_F)) g_focusSearch = true;
    if (!g_searching && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_PageDown)) { s.uiPage = (s.uiPage + 1) % kPages; changed = true; }
    if (!g_searching && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_PageUp)) { s.uiPage = (s.uiPage + kPages - 1) % kPages; changed = true; }

    Header(fps, paused);
    const float foot = S(26);
    const ImGuiWindowFlags quiet = ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::BeginChild("##side", ImVec2(S(160), -foot), 0, quiet);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(8), S(3)));
    Sidebar(s, changed);
    ImGui::PopStyleVar();
    ImGui::EndChild();
    ImGui::SameLine(0, S(14));
    ImGui::BeginChild("##page", ImVec2(0, -foot), 0, quiet);
    const int page = s.uiPage;
    g_advOn = (s.uiAdv >> page) & 1;
    g_resetAll = false;
    if (page == 0 && !g_searching) OverviewHeader(s); else PageHeader(s, page, changed);
    ImGui::BeginChild("##body", ImVec2(0, 0), 0, ImGuiWindowFlags_NoBackground);
    // content sits in a column a little narrower than the child, so the scrollbar never covers a value
    ImGui::BeginChild("##col", ImVec2(ImGui::GetContentRegionAvail().x - S(14), 0), ImGuiChildFlags_AutoResizeY, quiet);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(8), S(2)));
    bool weather = false;       // a weather value was edited by hand: no preset matches any more
    g_hidden = g_shown = 0;
    g_secTitle = nullptr; g_secShown = false; g_pageShown = nullptr; g_inAdv = false;
    if (g_searching) {
        g_advOn = true;
        for (int p = 1; p < kPages; p++) {
            g_pageName = kPageNames[p]; g_secTitle = nullptr; g_secShown = false; g_inAdv = false;
            kPageFns[p](s, changed, weather);
        }
        if (!g_shown) {
            ImGui::Dummy(ImVec2(0, S(12)));
            ImGui::TextColored(V4(kDim), "Nothing matches \"%s\".", g_query);
            ImGui::TextColored(V4(kFaint), "Try a shorter word, like rain, fog, glow or volume.");
        }
    } else if (page == 0) {
        g_pageName = kPageNames[0];
        PageOverview(s, changed, weather);
    } else {
        g_pageName = kPageNames[page];
        kPageFns[page](s, changed, weather);
        if (!g_advOn && g_hidden > 0 && !g_resetAll) {            // say what is behind the Advanced switch
            ImGui::Dummy(ImVec2(0, S(10)));
            const char* t = Fmt("+ %d more setting%s under Advanced", g_hidden, g_hidden == 1 ? "" : "s");
            ImVec2 ts = Measure(g_fMono, t), p0 = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("##more", ImVec2(ts.x + S(8), ts.y + S(8)))) { s.uiAdv |= 1 << page; changed = true; }
            const bool hov = ImGui::IsItemHovered();
            FocusRing(p0, ImVec2(p0.x + ts.x + S(8), p0.y + ts.y + S(8)));
            TextAt(ImGui::GetWindowDrawList(), g_fMono, ImVec2(p0.x + S(2), p0.y + S(4)), hov ? kText : kDim, t);
            if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
    }
    g_resetAll = false;
    ImGui::Dummy(ImVec2(0, S(10)));
    ImGui::PopStyleVar();
    ImGui::EndChild();
    ImGui::EndChild();
    ImGui::EndChild();
    if (weather) { s.preset = -1; s.userPreset.clear(); changed = true; g_handEdit = true; }

    // one help line, once: the controls everybody asks about
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const char* t = "Right-click or double-click a setting to reset it     Ctrl + click a slider to type a value     Ctrl + F search";
        TextAt(dl, g_fMono, ImVec2(p.x + S(2), p.y + S(5)), kDim, t);
    }
    ImGui::End();
}
}

void Shutdown() {
    if (!ImGui::GetCurrentContext()) return;
    if (g_flyCtx) {
        ImGuiContext* main = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(g_flyCtx);
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext(g_flyCtx);
        g_flyCtx = nullptr;
        ImGui::SetCurrentContext(main);
    }
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
}


// ---------------------------------------------------------------- --ui-snapshot (offscreen, no window)

namespace {
bool SavePng(const std::wstring& path, const uint32_t* px, int w, int h, int pitch) {
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
              SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
              SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) &&
              SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(w, h));
    if (ok) {
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        frame->SetPixelFormat(&fmt);
        ok = SUCCEEDED(frame->WritePixels(h, pitch, pitch * h, (BYTE*)px)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
    }
    return ok;
}
ImGuiKey KeyByName(const std::wstring& n) {
    static const std::pair<const wchar_t*, ImGuiKey> k[] = {{L"Tab", ImGuiKey_Tab}, {L"Left", ImGuiKey_LeftArrow}, {L"Right", ImGuiKey_RightArrow},
        {L"Up", ImGuiKey_UpArrow}, {L"Down", ImGuiKey_DownArrow}, {L"Enter", ImGuiKey_Enter}, {L"Space", ImGuiKey_Space},
        {L"Delete", ImGuiKey_Delete}, {L"Escape", ImGuiKey_Escape}, {L"PageDown", ImGuiKey_PageDown}, {L"PageUp", ImGuiKey_PageUp}, {L"F", ImGuiKey_F}};
    for (auto& e : k) if (n == e.first) return e.second;
    return ImGuiKey_None;
}
}

// Renders the settings UI into an offscreen D3D11 texture and saves a PNG. No window of any kind is created, the Win32
// backend is not used, and nothing but the (read-only) settings file is touched; the overlay, capture, audio and media
// threads are never started. Extra flags: --ui-scale 1.5, --ui-adv (Advanced on for every page), --ui-load (use the real
// settings file and saved presets; otherwise a default-constructed Settings is shown), --ui-mouse x y (logical px),
// --ui-click / --ui-rclick (press at that spot), --ui-ctrl, --ui-keys Tab,Right,... (one key per frame pair).
int RunSnapshot(int argc, wchar_t** argv) {
    std::wstring out, search, keys;
    int page = -1, W = 900, H = 640, mx = -1, my = -1;
    float scale = 1;
    bool adv = false, load = false, click = false, rclick = false, ctrl = false, fly = false;
    bool any = false;
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        auto next = [&]() { return i + 1 < argc ? std::wstring(argv[++i]) : std::wstring(); };
        if (a == L"--ui-snapshot") { out = next(); any = true; }
        else if (a == L"--ui-tab") page = _wtoi(next().c_str());
        else if (a == L"--ui-width") W = _wtoi(next().c_str());
        else if (a == L"--ui-height") H = _wtoi(next().c_str());
        else if (a == L"--ui-search") search = next();
        else if (a == L"--ui-scale") scale = (float)_wtof(next().c_str());
        else if (a == L"--ui-adv") adv = true;
        else if (a == L"--ui-load") load = true;
        else if (a == L"--ui-click") click = true;
        else if (a == L"--ui-rclick") rclick = true;
        else if (a == L"--ui-ctrl") ctrl = true;
        else if (a == L"--ui-keys") keys = next();
        else if (a == L"--ui-flyout") { fly = true; W = (int)kFlyW; H = (int)kFlyH; }   // the tray flyout instead (with --demo: a song)
        else if (a == L"--ui-mouse") { mx = _wtoi(next().c_str()); my = _wtoi(next().c_str()); }
    }
    if (!any) return -1;
    LOG("ui snapshot: %s %dx%d scale %.2f tab %d search '%s'%s", Narrow(out).c_str(), W, H, scale, page, Narrow(search).c_str(), load ? " (real settings, read only)" : "");
    g_snap = true;
    g_snapUser = load;
    g_sc = scale;
    const int pw = (int)std::lround(W * scale), ph = (int)std::lround(H * scale);

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    D3D_FEATURE_LEVEL fl;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx);
    if (FAILED(hr)) hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx);
    if (FAILED(hr)) { LOG("ui snapshot: no D3D11 device (0x%08X)", (unsigned)hr); return 2; }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = pw; td.Height = ph; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> tex, staging;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex)) || FAILED(dev->CreateRenderTargetView(tex.Get(), nullptr, &rtv))) return 2;
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &staging))) return 2;

    SetupContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)pw, (float)ph);
    io.DeltaTime = 1.0f / 60;
    g_uiDevice = dev.Get();
    ImGui_ImplDX11_Init(dev.Get(), ctx.Get());
    io.AddFocusEvent(true);

    Settings s;                                  // defaults: nothing personal in a picture unless --ui-load
    if (load) s.Load(); else s.ApplyPreset(1);   // a first run starts on "Study rain"
    g_def = Settings{};
    if (page >= 0) s.uiPage = std::clamp(page, 0, kPages - 1);
    if (adv) s.uiAdv = ~0;
    snprintf(g_query, sizeof g_query, "%s", Narrow(search).c_str());
    bool paused = false;

    std::vector<ImGuiKey> seq;
    for (size_t a = 0; a < keys.size();) {
        size_t b = keys.find(L',', a);
        if (b == std::wstring::npos) b = keys.size();
        ImGuiKey k = KeyByName(keys.substr(a, b - a));
        if (k != ImGuiKey_None) seq.push_back(k);
        a = b + 1;
    }
    const int frames = 24 + (int)seq.size() * 2 + 6;
    for (int f = 0; f < frames; f++) {
        if (mx >= 0) io.AddMousePosEvent(mx * scale, my * scale);
        if (ctrl) io.AddKeyEvent(ImGuiMod_Ctrl, true);
        if (f == 8 && (click || rclick)) io.AddMouseButtonEvent(rclick ? 1 : 0, true);
        if (f == 9 && (click || rclick)) io.AddMouseButtonEvent(rclick ? 1 : 0, false);
        if (f >= 12 && f < 12 + (int)seq.size() * 2) io.AddKeyEvent(seq[(f - 12) / 2], ((f - 12) & 1) == 0);
        ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        bool changed = false;
        if (fly) FlyFrame(s, changed, paused, dev.Get()); else Frame(s, changed, 144.0f, paused);
        ImGui::Render();
        float clear[4] = {13 / 255.f, 14 / 255.f, 17 / 255.f, 1};
        ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        ctx->ClearRenderTargetView(rtv.Get(), clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    }
    ctx->CopyResource(staging.Get(), tex.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return 2;
    std::vector<uint32_t> px((size_t)pw * ph);
    for (int y = 0; y < ph; y++) memcpy(&px[(size_t)y * pw], (const char*)m.pData + (size_t)y * m.RowPitch, (size_t)pw * 4);
    ctx->Unmap(staging.Get(), 0);
    for (auto& p : px) p |= 0xff000000u;
    bool ok = SavePng(out, px.data(), pw, ph, pw * 4);
    LOG("ui snapshot %s: %s", Narrow(out).c_str(), ok ? "saved" : "FAILED");
    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext();
    return ok ? 0 : 3;
}

// The app icon: the one built into the exe (res/overcast.ico). If that cannot be loaded, a simple cloud drawn here.
HICON AppIcon(int size) {
    // the icon built into the exe (res/overcast.rc); the drawn one below is only a fallback
    if (HICON h = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, LR_DEFAULTCOLOR)) return h;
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
