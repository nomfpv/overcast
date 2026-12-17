#include "fontmatch.h"
#include <wincodec.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Storage.Streams.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwctype>
#include <filesystem>
#include <mutex>
#include <thread>

namespace fontmatch {
namespace {

ComPtr<IDWriteFactory3> g_dw;
ComPtr<IDWriteFontCollection> g_coll;
std::vector<Entry> g_cat;
std::atomic<bool> g_ready{false};
std::once_flag g_once;
std::thread g_thread;

float C01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
std::wstring Lower(std::wstring s) { for (auto& c : s) c = (wchar_t)std::towlower(c); return s; }

// ------------------------------------------------------------------ the bundled fonts' character
struct TagRule { const wchar_t* name; uint32_t tags; };
const TagRule kTags[] = {
    // longer names first: the first rule whose name is in the family wins
    {L"bungee inline", TPoster | TRetro | TFun}, {L"chonburi", TRetro | TElegant}, {L"lobster", TScript | TRetro},
    {L"rye", TRetro | TDeco}, {L"sacramento", TScript | TElegant}, {L"yellowtail", TScript | TRetro},
    {L"eb garamond", TElegant | TText}, {L"josefin slab", TText | TType},
    {L"caveat", THand | TFun}, {L"permanent marker", THand | TGrunge | TPoster}, {L"pacifico", TScript | TRetro | TFun},
    {L"dancing script", TScript | TElegant}, {L"rock salt", THand | TGrunge}, {L"gloria hallelujah", THand | TFun},
    {L"unifraktur", TBlack}, {L"pirata", TBlack}, {L"metal mania", TBlack | THorror | TGrunge}, {L"nosifer", THorror},
    {L"rubik glitch", TGlitch | TGrunge}, {L"special elite", TType | TGrunge}, {L"space mono", TTech | TType},
    {L"jetbrains", TTech | TText}, {L"major mono", TTech | TDeco}, {L"orbitron", TTech | TNeon}, {L"audiowide", TTech | TNeon | TRetro},
    {L"monoton", TNeon | TRetro | TDeco}, {L"righteous", TRetro | TFun}, {L"bungee", TPoster | TFun | TRetro}, {L"shrikhand", TRetro | TFun},
    {L"abril", TElegant | TPoster}, {L"poiret", TDeco | TElegant}, {L"italiana", TElegant | TDeco}, {L"six caps", TPoster},
    {L"staatliches", TPoster}, {L"black ops", TPoster | TGrunge | TTech}, {L"chakra petch", TTech}, {L"anton", TPoster},
    {L"bebas", TPoster}, {L"league gothic", TPoster}, {L"oswald", TPoster | TText}, {L"big shoulders", TPoster}, {L"barlow", TPoster | TText},
    {L"inter", TText}, {L"montserrat", TText}, {L"outfit", TText}, {L"archivo", TText | TPoster}, {L"space grotesk", TText | TTech},
    {L"josefin", TText | TElegant}, {L"syne", TDeco}, {L"unbounded", TPoster | TTech}, {L"playfair", TElegant}, {L"bodoni", TElegant},
    {L"cormorant", TElegant | TText}, {L"dm serif", TElegant}, {L"instrument serif", TElegant}, {L"fraunces", TElegant | TRetro},
    {L"zilla", TText}, {L"roboto slab", TText}, {L"rubik mono", TPoster | TFun},
};
constexpr uint32_t kDecor = TScript | THand | TGrunge | TBlack | THorror | TNeon | TRetro | TDeco | TGlitch | TFun | TType;

// ------------------------------------------------------------------ outlines and measurements
ComPtr<ID2D1Factory> D2D() {
    static ComPtr<ID2D1Factory> f;
    static std::once_flag o;
    std::call_once(o, [] { D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory), nullptr, (void**)f.GetAddressOf()); });
    return f;
}

// the outline of a run of text (no shaping: one glyph per character, design advances) at em 100, baseline y = 0
ComPtr<ID2D1PathGeometry> Outline(IDWriteFontFace* face, const std::wstring& text, float* advance = nullptr, bool* missing = nullptr) {
    ComPtr<ID2D1PathGeometry> g;
    std::vector<UINT32> cps;
    for (size_t i = 0; i < text.size(); i++) {
        UINT32 c = text[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < text.size()) { c = 0x10000 + ((c - 0xD800) << 10) + (text[i + 1] - 0xDC00); i++; }
        cps.push_back(c);
    }
    if (cps.empty()) return g;
    std::vector<UINT16> gi(cps.size());
    if (FAILED(face->GetGlyphIndices(cps.data(), (UINT32)cps.size(), gi.data()))) return g;
    if (missing) { *missing = false; for (auto x : gi) if (!x) *missing = true; }
    std::vector<DWRITE_GLYPH_METRICS> gm(gi.size());
    face->GetDesignGlyphMetrics(gi.data(), (UINT32)gi.size(), gm.data(), FALSE);
    DWRITE_FONT_METRICS fm; face->GetMetrics(&fm);
    std::vector<float> adv(gi.size());
    float total = 0;
    for (size_t i = 0; i < gi.size(); i++) { adv[i] = gm[i].advanceWidth * 100.0f / fm.designUnitsPerEm; total += adv[i]; }
    if (advance) *advance = total;
    ComPtr<ID2D1GeometrySink> s;
    if (FAILED(D2D()->CreatePathGeometry(&g)) || FAILED(g->Open(&s))) { g.Reset(); return g; }
    s->SetFillMode(D2D1_FILL_MODE_WINDING);
    face->GetGlyphRunOutline(100.0f, gi.data(), adv.data(), nullptr, (UINT32)gi.size(), FALSE, FALSE, s.Get());
    s->Close();
    return g;
}

bool Inside(ID2D1Geometry* g, float x, float y) { BOOL c = FALSE; g->FillContainsPoint({x, y}, nullptr, 0.05f, &c); return c != FALSE; }
// total inside length along a line, and the length of the first inside run
void Scan(ID2D1Geometry* g, D2D1_POINT_2F a, D2D1_POINT_2F b, float& total, float& first) {
    const int n = 300;
    total = first = 0;
    float step = std::hypot(b.x - a.x, b.y - a.y) / n;
    bool in = false, firstDone = false;
    for (int i = 0; i <= n; i++) {
        float t = (float)i / n;
        bool c = Inside(g, a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t);
        if (c) { total += step; if (!firstDone) first += step; }
        if (in && !c) firstDone = true;
        in = c;
    }
}

bool Measure(IDWriteFont* font, Entry& e) {
    ComPtr<IDWriteFontFace> face;
    if (FAILED(font->CreateFontFace(&face))) return false;
    ComPtr<IDWriteFontFace1> f1; face.As(&f1);
    DWRITE_FONT_METRICS1 fm{};
    if (f1) f1->GetMetrics(&fm); else face->GetMetrics((DWRITE_FONT_METRICS*)&fm);
    float du = std::max<float>(1, fm.designUnitsPerEm);
    auto H = Outline(face.Get(), L"H");
    auto O = Outline(face.Get(), L"O");
    auto I = Outline(face.Get(), L"I");
    float adv = 0;
    auto W = Outline(face.Get(), L"HOno", &adv);
    if (!H || !O || !I || !W) return false;
    D2D1_RECT_F hb, ob, ib; H->GetBounds(nullptr, &hb); O->GetBounds(nullptr, &ob); I->GetBounds(nullptr, &ib);
    float cap = fm.capHeight > 0 ? fm.capHeight * 100 / du : hb.bottom - hb.top;
    float xh = fm.xHeight > 0 ? fm.xHeight * 100 / du : cap * 0.68f;
    if (cap < 5) return false;
    // mean stroke thickness = 2 * area / perimeter
    float area = 0, len = 0;
    W->ComputeArea(nullptr, 0.05f, &area); W->ComputeLength(nullptr, 0.05f, &len);
    float T = len > 0 ? 2 * area / len : 0;
    e.f[FWeight] = C01((T / cap - 0.03f) / 0.30f);
    e.f[FWidth] = C01((adv / (4 * cap) - 0.4f) / 0.9f);
    // contrast: the O's side stem against its top bowl
    float cy = (ob.top + ob.bottom) / 2, cx = (ob.left + ob.right) / 2, tot, tv, th;
    Scan(O.Get(), {ob.left - 1, cy}, {ob.right + 1, cy}, tot, tv);
    Scan(O.Get(), {cx, ob.top - 1}, {cx, ob.bottom + 1}, tot, th);
    e.f[FContrast] = tv > 0.5f ? C01((1 - th / tv) / 0.85f) : 0;
    // roundness: how far in from the O's bounding corner the outline starts (circle ~0.29 of the half diagonal, square ~0)
    {
        float d = 0, D = std::hypot(cx - ob.left, cy - ob.top);
        for (int i = 0; i <= 200; i++) {
            float t = i / 200.0f;
            if (Inside(O.Get(), ob.left + (cx - ob.left) * t, ob.top + (cy - ob.top) * t)) { d = t * D; break; }
        }
        float square = D > 0 ? 1 - d / D : 0.7f;
        e.f[FRound] = C01((0.95f - square) / 0.25f);
    }
    // serifs: the I's foot and head against its stem; slab = thick serifs
    {
        float hgt = ib.bottom - ib.top, stem, foot, head, x;
        Scan(I.Get(), {ib.left - 1, ib.top + hgt * 0.5f}, {ib.right + 1, ib.top + hgt * 0.5f}, stem, x);
        Scan(I.Get(), {ib.left - 1, ib.bottom - hgt * 0.035f}, {ib.right + 1, ib.bottom - hgt * 0.035f}, foot, x);
        Scan(I.Get(), {ib.left - 1, ib.top + hgt * 0.035f}, {ib.right + 1, ib.top + hgt * 0.035f}, head, x);
        float ratio = stem > 0.5f ? std::max(foot, head) / stem : 1;
        e.f[FSerif] = C01((ratio - 1.2f) / 1.0f);
        float sh = 0;
        if (e.f[FSerif] > 0.2f) {
            float sx = ib.left + (ib.right - ib.left) * 0.08f, tmp;
            Scan(I.Get(), {sx, ib.bottom + 1}, {sx, ib.bottom - hgt * 0.4f}, tmp, sh);
        }
        e.f[FSlab] = T > 0 ? C01((sh / T - 0.35f) / 0.5f) * e.f[FSerif] : 0;
    }
    e.f[FXh] = C01((xh / cap - 0.55f) / 0.3f);
    float slant = e.style != DWRITE_FONT_STYLE_NORMAL ? 0.2f : 0;
    if (f1) { DWRITE_CARET_METRICS cm{}; f1->GetCaretMetrics(&cm); if (cm.slopeRise > 0) slant = std::max(slant, std::abs((float)cm.slopeRun / cm.slopeRise)); }
    e.f[FSlant] = C01(slant / 0.3f);
    e.f[FMono] = f1 && f1->IsMonospacedFont() ? 1.0f : 0.0f;
    BOOL has = FALSE;
    font->HasCharacter(0x0436, &has); e.cyrillic = has != FALSE;   // ж
    font->HasCharacter(L'a', &has); e.latin = has != FALSE;
    return true;
}

std::wstring FamilyName(IDWriteFontFamily* ff) {
    ComPtr<IDWriteLocalizedStrings> nm; wchar_t n[128] = L"";
    if (SUCCEEDED(ff->GetFamilyNames(&nm))) { UINT32 i = 0; BOOL ex = FALSE; nm->FindLocaleName(L"en-us", &i, &ex); nm->GetString(ex ? i : 0, n, 128); }
    return n;
}

void Build() {
    if (!g_coll) return;
    std::vector<Entry> cat;
    for (UINT32 i = 0; i < g_coll->GetFontFamilyCount(); i++) {
        ComPtr<IDWriteFontFamily> ff;
        if (FAILED(g_coll->GetFontFamily(i, &ff))) continue;
        std::wstring fam = FamilyName(ff.Get());
        uint32_t tags = 0;
        std::wstring lf = Lower(fam);
        for (auto& r : kTags) if (lf.find(r.name) != std::wstring::npos) { tags = r.tags; break; }
        // a few weights of each family: the extremes and the middle, upright and italic
        std::vector<ComPtr<IDWriteFont>> fonts;
        for (UINT32 k = 0; k < ff->GetFontCount(); k++) { ComPtr<IDWriteFont> f; if (SUCCEEDED(ff->GetFont(k, &f)) && f->GetSimulations() == DWRITE_FONT_SIMULATIONS_NONE) fonts.push_back(f); }
        for (auto style : {DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STYLE_ITALIC}) {
            std::vector<int> taken;
            for (int want : {100, 300, 400, 700, 900}) {
                int best = -1, bd = 1 << 30;
                for (int k = 0; k < (int)fonts.size(); k++) {
                    auto st = fonts[k]->GetStyle();
                    if ((st == DWRITE_FONT_STYLE_NORMAL) != (style == DWRITE_FONT_STYLE_NORMAL)) continue;
                    if (fonts[k]->GetStretch() != DWRITE_FONT_STRETCH_NORMAL && fonts.size() > 1) {
                        bool anyNormal = false; for (auto& o : fonts) anyNormal |= o->GetStretch() == DWRITE_FONT_STRETCH_NORMAL;
                        if (anyNormal) continue;
                    }
                    int d = std::abs((int)fonts[k]->GetWeight() - want);
                    if (d < bd) { bd = d; best = k; }
                }
                if (best < 0 || bd > 150 || std::find(taken.begin(), taken.end(), best) != taken.end()) continue;
                taken.push_back(best);
                Entry e;
                e.family = fam; e.font = fonts[best]; e.tags = tags;
                e.weight = fonts[best]->GetWeight(); e.style = fonts[best]->GetStyle(); e.stretch = fonts[best]->GetStretch();
                if (Measure(fonts[best].Get(), e)) cat.push_back(std::move(e));
            }
        }
    }
    g_cat = std::move(cat);
    LOG("fontmatch: %d fonts from %u families measured", (int)g_cat.size(), g_coll->GetFontFamilyCount());
    g_ready = true;
}

// ------------------------------------------------------------------ the song's type
struct Want { float t[FCount]; float w[FCount]; float tag[16]; };
int Bit(uint32_t t) { int b = 0; while (t > 1) { t >>= 1; b++; } return b; }

Want Target(const kstyle::Art& art, const kstyle::Text& tx, const kstyle::Audio& au) {
    Want W{};
    const bool heard = au.seconds > 3;
    float e = heard ? au.energy : 0.5f, d = heard ? au.dist : 0.2f, perc = heard ? au.perc : 0.5f, bright = heard ? au.bright : 0.5f;
    float tempo = au.bpm > 0 ? C01((au.bpm - 70) / 100) : 0.5f;
    float lum = art.valid ? art.lum : 0.35f, sat = art.valid ? art.sat : 0.45f, warm = art.valid ? art.warm : 0, flat = art.valid ? art.flat : 0.3f;
    float soft = C01(tx.love + tx.dream + tx.loss * 0.5f), hard = C01(tx.violence + d + tx.shout * 0.5f);
    float elegant = C01((tx.love + tx.faith + tx.loss) * 0.7f + (1 - e) * 0.4f - d * 0.6f);
    float vintage = C01(warm * 2) * C01(1 - sat * 1.5f);
    float pastel = C01((lum - 0.5f) * 3) * C01(1 - std::abs(sat - 0.4f) * 3);
    float rap = C01((tx.density - 2.2f) / 1.5f);   // many words a second
    float electronic = heard ? C01(au.bass * 0.6f + perc * 0.4f + bright * 0.3f - d * 0.5f - au.vocal * 0.3f) : 0.3f;

    W.t[FWeight] = C01(0.35f + 0.5f * (e - 0.5f) + 0.3f * d + 0.15f * tx.shout + 0.15f * tx.violence + 0.15f * rap - 0.25f * soft);
    W.t[FWidth] = C01(0.4f - 0.15f * rap - 0.12f * (tx.city + tx.money + tx.violence) + 0.25f * (tx.tech + electronic * 0.5f) + 0.15f * flat);
    W.t[FContrast] = C01(0.15f + 0.55f * elegant + 0.2f * vintage - 0.2f * hard);
    W.t[FSerif] = C01(0.1f + 0.6f * elegant + 0.3f * vintage - 0.3f * tx.tech - 0.2f * electronic - 0.2f * rap);
    W.t[FSlab] = C01(0.05f + 0.3f * vintage * (1 - elegant) + 0.2f * tx.money);
    W.t[FRound] = C01(0.4f + 0.3f * tx.party + 0.3f * pastel + 0.2f * tx.dream - 0.4f * hard);
    W.t[FXh] = 0.5f;
    W.t[FSlant] = C01(0.05f + 0.4f * soft * (1 - e) + 0.15f * tempo * e);
    W.t[FMono] = C01(0.7f * tx.tech + 0.2f * flat * C01(-warm * 2));
    const float wt[FCount] = {3.0f, 1.5f, 1.5f, 2.0f, 0.6f, 1.0f, 0.3f, 1.0f, 1.2f};
    for (int i = 0; i < FCount; i++) W.w[i] = wt[i];

    float night = tx.night, city = tx.city;
    W.tag[Bit(TScript)] = C01(soft * (1 - e) * 1.6f + vintage * 0.3f);
    W.tag[Bit(THand)] = C01((1 - e) * (1 - d) * (heard ? au.vocal : 0.5f) * 0.8f + tx.party * 0.3f + tx.nature * 0.3f);
    W.tag[Bit(TGrunge)] = C01(d * 0.9f + tx.violence * 0.5f + (1 - lum) * 0.15f - soft * 0.3f);
    W.tag[Bit(TBlack)] = C01(d * tx.violence * 2 + d * (1 - lum) * (1 - sat) * 1.2f + d * tx.faith);
    W.tag[Bit(THorror)] = C01(tx.violence * night * 2 + tx.violence * (1 - lum) * d);
    W.tag[Bit(TNeon)] = C01(night * city + (1 - lum) * sat * 0.9f + electronic * 0.4f + tx.party * night);
    W.tag[Bit(TTech)] = C01(tx.tech * 1.2f + electronic * 0.4f + flat * C01(-warm * 2) * 0.4f);
    W.tag[Bit(TRetro)] = C01(vintage * 0.8f + C01(warm * 2) * sat * 0.6f + tx.party * 0.3f);
    W.tag[Bit(TDeco)] = C01(elegant * tx.party + tx.money * 0.4f + flat * 0.2f);
    W.tag[Bit(TType)] = C01(rap * (1 - e) + (tx.lineLen > 9 ? 0.3f : 0) * (1 - e));
    W.tag[Bit(TGlitch)] = C01(tx.tech * d * 2 + electronic * d);
    W.tag[Bit(TPoster)] = C01(e * perc + tx.shout * 0.5f + rap * 0.4f);
    W.tag[Bit(TElegant)] = elegant;
    W.tag[Bit(TText)] = 0.3f;
    W.tag[Bit(TFun)] = C01(tx.party * (1 - tx.violence) + pastel * 0.4f);
    return W;
}

// rough measurements of the fixed faces (the direction's own choice, used as a weak prior)
void FaceFeat(Face f, float* o) {
    for (int i = 0; i < FCount; i++) o[i] = 0.3f;
    auto set = [&](float w, float wd, float c, float s, float r, float sl, float m) { o[FWeight] = w; o[FWidth] = wd; o[FContrast] = c; o[FSerif] = s; o[FRound] = r; o[FSlant] = sl; o[FMono] = m; o[FSlab] = 0; o[FXh] = 0.5f; };
    switch (f) {
    case Face::Cond: case Face::Impact: case Face::Black: case Face::Heavy: case Face::Tall: set(0.75f, 0.1f, 0.1f, 0, 0.3f, 0, 0); break;
    case Face::Thin: case Face::TallLight: set(0.1f, 0.15f, 0.05f, 0, 0.3f, 0, 0); break;
    case Face::Serif: case Face::SerifItal: set(0.3f, 0.35f, 0.6f, 0.8f, 0.5f, 0.6f, 0); break;
    case Face::SerifBlack: set(0.8f, 0.45f, 0.7f, 0.8f, 0.5f, 0, 0); break;
    case Face::Slab: set(0.8f, 0.45f, 0.1f, 0.8f, 0.4f, 0, 0); o[FSlab] = 0.8f; break;
    case Face::Mono: case Face::MonoBold: case Face::MonoLight: case Face::Type: set(0.4f, 0.5f, 0.1f, 0.3f, 0.4f, 0, 1); break;
    case Face::Script: set(0.4f, 0.4f, 0.3f, 0, 0.6f, 0.7f, 0); break;
    case Face::Wide: case Face::GeoBlack: set(0.8f, 0.8f, 0.05f, 0, 0.8f, 0, 0); break;
    case Face::GeoLight: case Face::SansThin: set(0.1f, 0.6f, 0.05f, 0, 0.8f, 0, 0); break;
    default: set(0.5f, 0.45f, 0.1f, 0, 0.5f, 0, 0); break;
    }
}

bool Covers(const Entry& e, const std::wstring& sample) {
    if (sample.empty()) return true;
    int checked = 0;
    for (size_t i = 0; i < sample.size() && checked < 400; i++) {
        wchar_t c = sample[i];
        if (!std::iswalpha(c)) continue;
        checked++;
        BOOL has = FALSE;
        if (FAILED(e.font->HasCharacter(c, &has)) || !has) return false;
    }
    return true;
}

float Dist(const float* a, const float* b, const float* w) { float s = 0; for (int i = 0; i < FCount; i++) s += w[i] * (a[i] - b[i]) * (a[i] - b[i]); return s; }
float TagFit(const Entry& e, const Want& W, float* decorPenalty, float* decorFitOut = nullptr) {
    float best = 0;
    bool decor = (e.tags & kDecor) != 0;
    float decorFit = 0;
    for (int b = 0; b < 16; b++) if (e.tags & (1u << b)) { best = std::max(best, W.tag[b]); if ((1u << b) & kDecor) decorFit = std::max(decorFit, W.tag[b]); }
    // a decorative face has to be called for: it is a statement, not a default
    *decorPenalty = decor ? 0.9f * (1 - C01(decorFit * 1.4f)) : 0;
    if (decorFitOut) *decorFitOut = decorFit;
    return best;
}

// ------------------------------------------------------------------ what the last songs used
struct Used { uint32_t song; std::wstring family; };
std::vector<Used> g_hist;   // newest last
std::mutex g_histMu;
bool g_histLoaded = false;
bool g_histNoSave = false;   // --font-test: keep the user's history file as it is
std::wstring HistPath() { return AppDataDir() + L"\\font_history.txt"; }
void LoadHist() {
    if (g_histLoaded) return;
    g_histLoaded = true;
    FILE* f = _wfopen(HistPath().c_str(), L"r, ccs=UTF-8");
    if (!f) return;
    wchar_t line[256];
    while (fgetws(line, 256, f)) {
        unsigned id = 0; wchar_t fam[200] = L"";
        if (swscanf(line, L"%u %199[^\n]", &id, fam) == 2) g_hist.push_back({id, fam});
    }
    fclose(f);
}
// how much a family was used lately by other songs: the newest use counts most
float Recent(const std::wstring& family, uint32_t songId) {
    float pen = 0; int age = 0;
    for (auto it = g_hist.rbegin(); it != g_hist.rend() && age < 12; ++it, ++age)
        if (it->song != songId && it->family == family) pen += 0.55f * (1 - age / 12.0f);
    return pen;
}

uint32_t Mix(uint32_t s) { s ^= s >> 16; s *= 0x7feb352d; s ^= s >> 15; s *= 0x846ca68b; s ^= s >> 16; return s; }
float Rnd(uint32_t& s) { s = Mix(s + 0x9E3779B9u); return (s & 0xffffff) / 16777216.0f; }
}

// ------------------------------------------------------------------ public

void Init(IDWriteFactory3* dw) {
    std::call_once(g_once, [dw] {
        g_dw = dw;
        ComPtr<IDWriteFactory6> dw6; g_dw.As(&dw6);
        ComPtr<IDWriteFontSetBuilder2> b;
        if (!dw6 || FAILED(dw6->CreateFontSetBuilder(&b))) return;
        std::vector<std::wstring> dirs = {ExeDir() + L"\\fonts"};
        if (std::string src = OVERCAST_SOURCE_DIR; src != "?") dirs.push_back(std::filesystem::path(src).wstring() + L"\\fonts");
        int added = 0;
        for (auto& dir : dirs) {
            std::error_code ec;
            if (!std::filesystem::is_directory(dir, ec)) continue;
            for (auto& it : std::filesystem::directory_iterator(dir, ec)) {
                auto ext = Lower(it.path().extension().wstring());
                if ((ext == L".ttf" || ext == L".otf") && SUCCEEDED(b->AddFontFile(it.path().c_str()))) added++;
            }
            if (added) break;   // the exe's own copy wins; the source tree is only for development builds
        }
        ComPtr<IDWriteFontSet> set; ComPtr<IDWriteFontCollection2> c2;
        if (added && SUCCEEDED(b->CreateFontSet(&set))) {
            ComPtr<IDWriteFontSet1> set1; set.As(&set1);
            if (set1 && SUCCEEDED(dw6->CreateFontCollectionFromFontSet(set1.Get(), DWRITE_FONT_FAMILY_MODEL_WEIGHT_STRETCH_STYLE, &c2))) g_coll = c2;
        }
        LOG("fontmatch: %d font files", added);
        if (g_coll) { g_thread = std::thread(Build); g_thread.detach(); }
    });
}

bool Ready() { return g_ready.load(); }
IDWriteFontCollection* Collection() { return g_coll.Get(); }
const std::vector<Entry>& Catalog() { static const std::vector<Entry> none; return g_ready ? g_cat : none; }

// ------------------------------------------------------------------ cover lettering

namespace {
struct Mask { int w = 0, h = 0; std::vector<uint8_t> m; };

// crop of the cover word, binarised (Otsu), ink = the class that does not own the border, trimmed to the ink
bool CoverWord(const uint8_t* bgra, int W, int H, int stride, int x0, int y0, int x1, int y1, Mask& out) {
    int pad = std::max(2, (y1 - y0) / 6);
    x0 = std::max(0, x0 - pad); y0 = std::max(0, y0 - pad); x1 = std::min(W, x1 + pad); y1 = std::min(H, y1 + pad);
    int w = x1 - x0, h = y1 - y0;
    if (w < 8 || h < 8) return false;
    std::vector<uint8_t> g((size_t)w * h);
    int hist[256] = {};
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        const uint8_t* p = bgra + (size_t)(y0 + y) * stride + (x0 + x) * 4;
        uint8_t v = (uint8_t)((p[2] * 54 + p[1] * 183 + p[0] * 19) >> 8);
        g[(size_t)y * w + x] = v; hist[v]++;
    }
    // Otsu
    double sum = 0; for (int i = 0; i < 256; i++) sum += (double)i * hist[i];
    double sb = 0, wb = 0, best = -1; int th = 128; int n = w * h;
    for (int t = 0; t < 256; t++) {
        wb += hist[t]; if (wb == 0) continue;
        double wf = n - wb; if (wf == 0) break;
        sb += (double)t * hist[t];
        double mb = sb / wb, mf = (sum - sb) / wf, v = wb * wf * (mb - mf) * (mb - mf);
        if (v > best) { best = v; th = t; }
    }
    int borderHi = 0, border = 0;
    for (int x = 0; x < w; x++) { borderHi += g[x] > th; borderHi += g[(size_t)(h - 1) * w + x] > th; border += 2; }
    for (int y = 0; y < h; y++) { borderHi += g[(size_t)y * w] > th; borderHi += g[(size_t)y * w + w - 1] > th; border += 2; }
    bool inkHi = borderHi * 2 < border;
    int ix0 = w, iy0 = h, ix1 = -1, iy1 = -1;
    std::vector<uint8_t> m((size_t)w * h);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        bool ink = (g[(size_t)y * w + x] > th) == inkHi;
        m[(size_t)y * w + x] = ink;
        if (ink) { ix0 = std::min(ix0, x); ix1 = std::max(ix1, x); iy0 = std::min(iy0, y); iy1 = std::max(iy1, y); }
    }
    if (ix1 - ix0 < 6 || iy1 - iy0 < 8) return false;
    out.w = ix1 - ix0 + 1; out.h = iy1 - iy0 + 1; out.m.resize((size_t)out.w * out.h);
    for (int y = 0; y < out.h; y++) for (int x = 0; x < out.w; x++) out.m[(size_t)y * out.w + x] = m[(size_t)(iy0 + y) * w + ix0 + x];
    return true;
}

// a font's version of the word, rasterised so its ink box is h pixels tall
bool Render(IWICImagingFactory* wic, const Entry& e, const std::wstring& word, int h, Mask& out) {
    ComPtr<IDWriteFontFace> face;
    if (FAILED(e.font->CreateFontFace(&face))) return false;
    bool missing = false;
    auto geo = Outline(face.Get(), word, nullptr, &missing);
    if (!geo || missing) return false;
    D2D1_RECT_F b; geo->GetBounds(nullptr, &b);
    float gh = b.bottom - b.top, gw = b.right - b.left;
    if (gh < 1 || gw < 1) return false;
    float k = h / gh;
    int w = std::max(4, (int)std::ceil(gw * k));
    if (w > 4000) return false;
    ComPtr<IWICBitmap> bmp;
    if (FAILED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp))) return false;
    ComPtr<ID2D1RenderTarget> rt;
    auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(D2D()->CreateWicBitmapRenderTarget(bmp.Get(), props, &rt))) return false;
    ComPtr<ID2D1SolidColorBrush> br; rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &br);
    rt->BeginDraw(); rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    rt->SetTransform(D2D1::Matrix3x2F::Translation(-b.left, -b.top) * D2D1::Matrix3x2F::Scale(k, k));
    rt->FillGeometry(geo.Get(), br.Get());
    if (FAILED(rt->EndDraw())) return false;
    std::vector<uint8_t> px((size_t)w * h * 4);
    if (FAILED(bmp->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data()))) return false;
    out.w = w; out.h = h; out.m.resize((size_t)w * h);
    for (size_t i = 0; i < out.m.size(); i++) out.m[i] = px[i * 4 + 3] > 127;
    return true;
}

float Density(const Mask& m) { size_t n = 0; for (auto v : m.m) n += v; return m.m.empty() ? 0 : (float)n / m.m.size(); }
// overlap of a (stretched to b's size) and b
float IoU(const Mask& a, const Mask& b) {
    size_t in = 0, un = 0;
    for (int y = 0; y < b.h; y++) {
        int ay = std::min(a.h - 1, y * a.h / b.h);
        for (int x = 0; x < b.w; x++) {
            int ax = std::min(a.w - 1, x * a.w / b.w);
            bool p = a.m[(size_t)ay * a.w + ax], q = b.m[(size_t)y * b.w + x];
            in += p && q; un += p || q;
        }
    }
    return un ? (float)in / un : 0;
}
}

// below this raw fit even the winner is no match: bundled faces score 0.54-0.77 on their own lettering, a close
// stand-in (Oswald for Impact) about 0.31, unrelated lettering (Comic Sans, Segoe Script, a misread logo) 0.14-0.24
static const float FIT0 = 0.25f;
CoverType ReadCover(const uint8_t* bgra, int w, int h, int stride) {
    CoverType ct;
    for (int i = 0; i < 40 && !Ready(); i++) Sleep(100);   // the catalog may still be measuring right after start
    if (!Ready() || !bgra || w < 32 || h < 32) return ct;
    try {
        using namespace winrt::Windows::Media::Ocr;
        using namespace winrt::Windows::Graphics::Imaging;
        auto eng = OcrEngine::TryCreateFromUserProfileLanguages();
        if (!eng) return ct;
        winrt::Windows::Storage::Streams::Buffer buf((uint32_t)(w * h * 4));
        for (int y = 0; y < h; y++) memcpy(buf.data() + (size_t)y * w * 4, bgra + (size_t)y * stride, (size_t)w * 4);
        buf.Length((uint32_t)(w * h * 4));
        auto sb = SoftwareBitmap::CreateCopyFromBuffer(buf, BitmapPixelFormat::Bgra8, w, h, BitmapAlphaMode::Premultiplied);
        auto res = eng.RecognizeAsync(sb).get();
        struct Word { std::wstring t; int x0, y0, x1, y1; };
        std::vector<Word> words;
        for (auto line : res.Lines()) for (auto wd : line.Words()) {
            std::wstring t; for (wchar_t c : std::wstring(wd.Text())) if (std::iswalnum(c)) t += c;
            auto r = wd.BoundingRect();
            int letters = 0; for (wchar_t c : t) letters += std::iswalpha(c) != 0;
            if (letters < 3 || r.Height < 12) continue;
            words.push_back({t, (int)r.X, (int)r.Y, (int)(r.X + r.Width), (int)(r.Y + r.Height)});
        }
        std::sort(words.begin(), words.end(), [](const Word& a, const Word& b) { return (a.x1 - a.x0) * (a.y1 - a.y0) > (b.x1 - b.x0) * (b.y1 - b.y0); });
        if (words.size() > 3) words.resize(3);
        if (words.empty()) return ct;
        ComPtr<IWICImagingFactory> wic;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return ct;
        const auto& cat = g_cat;
        std::vector<float> score(cat.size(), 0), wsum(cat.size(), 0), iouSum(cat.size(), 0);
        for (auto& wd : words) {
            Mask cm;
            if (!CoverWord(bgra, w, h, stride, wd.x0, wd.y0, wd.x1, wd.y1, cm)) continue;
            if (!ct.words.empty()) ct.words += L" ";
            ct.words += wd.t;
            float ca = (float)cm.w / cm.h, cd = Density(cm), weight = (float)cm.h * std::sqrt((float)wd.t.size());
            int rh = std::clamp(cm.h, 24, 64);
            for (size_t i = 0; i < cat.size(); i++) {
                Mask rm;
                if (!Render(wic.Get(), cat[i], wd.t, rh, rm)) continue;
                float ra = (float)rm.w / rm.h, iou = IoU(rm, cm);
                float d = 1.6f * std::abs(std::log(ra / ca)) + 2.0f * std::abs(Density(rm) - cd) + 1.2f * (1 - iou);
                score[i] += std::exp(-2.0f * d) * weight; wsum[i] += weight;
                iouSum[i] += iou * weight;
            }
        }
        ct.sim.assign(cat.size(), 0);
        std::vector<float> v;
        for (size_t i = 0; i < cat.size(); i++) if (wsum[i] > 0) { ct.sim[i] = score[i] / wsum[i]; v.push_back(ct.sim[i]); }
        if (v.size() < 4) { ct.sim.clear(); return ct; }
        std::sort(v.begin(), v.end());
        float best = v.back(), p75 = v[v.size() * 3 / 4];
        int bi = (int)(std::max_element(ct.sim.begin(), ct.sim.end()) - ct.sim.begin());
        ct.fit = best; ct.iou = wsum[bi] > 0 ? iouSum[bi] / wsum[bi] : 0;
        // how clearly one look wins, how well the winner's own letters overlap the cover's, and how good the fit is
        // at all: a winner that only stands out from a field of bad fits (a misread word, a hand-drawn logo) is
        // no match. (The overlap used to be the best over every font, so any font that fit made the winner look sure.)
        ct.conf = C01((best - p75) / 0.12f) * C01((ct.iou - 0.45f) / 0.25f) * C01((best - FIT0) / 0.25f);
        for (auto& s : ct.sim) s = best > 0 ? s / best : 0;
        LOG("fontmatch: cover reads \"%s\", best fit %.2f, overlap %.2f, confidence %.2f", Narrow(ct.words).c_str(), best, ct.iou, ct.conf);
    } catch (...) {
        LOG("fontmatch: cover OCR failed");
        ct = {};
    }
    return ct;
}

// ------------------------------------------------------------------ the choice

void Remember(uint32_t songId, const std::wstring& family) {
    std::lock_guard<std::mutex> lk(g_histMu);
    LoadHist();
    if (!g_hist.empty() && g_hist.back().song == songId && g_hist.back().family == family) return;
    g_hist.erase(std::remove_if(g_hist.begin(), g_hist.end(), [&](const Used& u) { return u.song == songId; }), g_hist.end());
    g_hist.push_back({songId, family});
    if (g_hist.size() > 40) g_hist.erase(g_hist.begin(), g_hist.end() - 40);
    if (!g_histNoSave) if (FILE* f = _wfopen(HistPath().c_str(), L"w, ccs=UTF-8")) { for (auto& u : g_hist) fwprintf(f, L"%u %s\n", u.song, u.family.c_str()); fclose(f); }
}

Pick Choose(const kstyle::Art& art, const kstyle::Text& tx, const kstyle::Audio& au, const CoverType* cover,
            const kstyle::Style& dir, uint32_t seed, float variety, uint32_t songId) {
    Pick p;
    if (!Ready() || g_cat.empty()) return p;
    { std::lock_guard<std::mutex> lk(g_histMu); LoadHist(); }
    const auto& cat = g_cat;
    Want W = Target(art, tx, au);
    float dirF[FCount]; FaceFeat(dir.hero, dirF);
    const bool useCover = cover && cover->sim.size() == cat.size() && cover->conf > 0.05f;
    std::vector<float> sc(cat.size(), -1e9f);
    std::vector<bool> ok(cat.size(), false);
    for (size_t i = 0; i < cat.size(); i++) {
        const Entry& e = cat[i];
        if (tx.script == 2 || (tx.script == 1 && !e.cyrillic) || !Covers(e, tx.sample)) continue;
        ok[i] = true;
        float pen = 0, dfit = 0, tag = TagFit(e, W, &pen, &dfit);
        // a face whose character the song clearly calls for (blackletter for metal, neon for night drives) is judged
        // less by its proportions: its character is the point
        float s = -Dist(e.f, W.t, W.w) * (1 - 0.6f * C01(dfit)) - 0.15f * Dist(e.f, dirF, W.w) / 3 + 1.2f * tag - pen;
        if (useCover) s += 3.0f * cover->conf * cover->sim[i];
        // fonts the last songs wore are worn out for a while (a clear cover match still wins)
        { std::lock_guard<std::mutex> lk(g_histMu); s -= Recent(e.family, songId) * (useCover ? 1 - cover->conf : 1.0f); }
        sc[i] = s;
    }
    int best = -1;
    for (size_t i = 0; i < cat.size(); i++) if (ok[i] && (best < 0 || sc[i] > sc[best])) best = (int)i;
    if (best < 0) return p;
    // variety: one of the close fits, the same one every time for the same song (one entry per family)
    // variety: a weighted draw among the good fits (one entry per family, the better the likelier), the same draw
    // for the same song every time
    {
        float band = 0.12f + 0.3f * C01(variety), temp = 0.06f + 0.12f * C01(variety);
        if (useCover && cover->conf > 0.5f) { band = 0.05f; temp = 0.03f; }
        std::vector<int> fits;
        for (size_t i = 0; i < cat.size(); i++) {
            if (!ok[i] || sc[i] < sc[best] - band) continue;
            bool dup = false;
            for (auto& j : fits) if (cat[j].family == cat[i].family) { dup = true; if (sc[i] > sc[j]) j = (int)i; }
            if (!dup) fits.push_back((int)i);
        }
        float total = 0; for (int i : fits) total += std::exp((sc[i] - sc[best]) / temp);
        uint32_t s = seed ^ 0x51ED270Bu;
        float r = Rnd(s) * total;
        for (int i : fits) { r -= std::exp((sc[i] - sc[best]) / temp); if (r <= 0) { best = i; break; } }
    }
    p.hero = best;
    const Entry& H = cat[best];
    auto sameFamily = [&](auto pred) {
        int r = -1;
        for (size_t i = 0; i < cat.size(); i++) if (ok[i] && cat[i].family == H.family && pred(cat[i]) && (r < 0 || pred.score(cat[i]) > pred.score(cat[r]))) r = (int)i;
        return r;
    };
    // chorus: the same family, heavier if it can go heavier
    struct Heavier { DWRITE_FONT_WEIGHT w; DWRITE_FONT_STYLE st; bool operator()(const Entry& e) const { return e.style == st && e.weight >= w; } float score(const Entry& e) const { return (float)e.weight; } };
    p.chorus = sameFamily(Heavier{H.weight, H.style});
    // the hairline cut: the same family at least 300 lighter
    struct Lighter { DWRITE_FONT_WEIGHT w; bool operator()(const Entry& e) const { return e.style == DWRITE_FONT_STYLE_NORMAL && e.weight + 300 <= w; } float score(const Entry& e) const { return -(float)e.weight; } };
    p.thin = sameFamily(Lighter{H.weight});
    // the supporting face: plain text, about regular weight, of a different kind than a showy hero
    {
        bool heroDecor = (H.tags & kDecor) != 0, heroSerif = H.f[FSerif] > 0.35f;
        float bs = -1e9f;
        for (size_t i = 0; i < cat.size(); i++) {
            const Entry& e = cat[i];
            if (!ok[i] || e.style != DWRITE_FONT_STYLE_NORMAL || (e.tags & kDecor) || !(e.tags & (TText | TElegant))) continue;
            if (e.weight < 250 || e.weight > 550) continue;
            float s = -std::abs(e.f[FWeight] - 0.3f) * 2;
            if (e.family == H.family) s += heroDecor ? -2 : 0.6f;
            if (heroSerif && e.f[FSerif] > 0.35f && e.family != H.family) s -= 0.8f;
            if (!heroSerif && !heroDecor && e.f[FSerif] > 0.35f) s -= 0.4f;
            s -= 0.5f * std::abs(e.f[FRound] - H.f[FRound]) + 0.3f * std::abs(e.f[FWidth] - H.f[FWidth]);
            s += 0.4f * e.f[FMono] * W.t[FMono];
            if (s > bs) { bs = s; p.support = (int)i; }
        }
    }
    // the soft face: the hero family's italic, else an elegant italic, else a script when the song is tender
    {
        struct Ital { bool operator()(const Entry& e) const { return e.style != DWRITE_FONT_STYLE_NORMAL && e.weight <= 500; } float score(const Entry& e) const { return -(float)e.weight; } };
        p.soft = sameFamily(Ital{});
        if (p.soft < 0) {
            float bs = -1e9f;
            for (size_t i = 0; i < cat.size(); i++) {
                const Entry& e = cat[i];
                if (!ok[i]) continue;
                bool ital = e.style != DWRITE_FONT_STYLE_NORMAL && (e.tags & TElegant) && e.weight <= 500;
                bool script = (e.tags & TScript) && W.tag[Bit(TScript)] > 0.4f;
                if (!ital && !script) continue;
                float s = -Dist(e.f, W.t, W.w) * 0.3f + (script ? W.tag[Bit(TScript)] : 0.3f);
                if (s > bs) { bs = s; p.soft = (int)i; }
            }
        }
    }
    char buf[400];
    auto nm = [&](int i) { return i < 0 ? std::string("-") : Narrow(cat[i].family) + " " + std::to_string((int)cat[i].weight) + (cat[i].style != DWRITE_FONT_STYLE_NORMAL ? "i" : ""); };
    snprintf(buf, sizeof buf, "hero %s, chorus %s, support %s, thin %s, soft %s | wants weight %.2f width %.2f contrast %.2f serif %.2f round %.2f%s",
             nm(p.hero).c_str(), nm(p.chorus).c_str(), nm(p.support).c_str(), nm(p.thin).c_str(), nm(p.soft).c_str(),
             W.t[FWeight], W.t[FWidth], W.t[FContrast], W.t[FSerif], W.t[FRound],
             useCover ? (" | cover \"" + Narrow(cover->words) + "\" conf " + std::to_string(cover->conf).substr(0, 4)).c_str() : "");
    p.why = buf;
    return p;
}

int RunTest(int argc, wchar_t** argv) {
    bool want = false; std::wstring outp; std::vector<std::wstring> covers;
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        if (a == L"--font-test") want = true;
        else if (a == L"--out" && i + 1 < argc) outp = argv[++i];
        else if (a == L"--cover" && i + 1 < argc) covers.push_back(argv[++i]);
    }
    if (!want) return -1;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::vector<std::string> L;
    ComPtr<IDWriteFactory3> dw;
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory3), (IUnknown**)dw.GetAddressOf());
    Init(dw.Get());
    for (int i = 0; i < 600 && !Ready(); i++) Sleep(50);
    if (!Ready()) { LOG("font-test: catalog not ready"); return 1; }
    L.push_back("family\tweight\tstyle\tweightF\twidth\tcontrast\tserif\tslab\tround\txh\tslant\tmono\ttags");
    for (auto& e : g_cat) {
        char b[300];
        snprintf(b, sizeof b, "%s\t%d\t%s\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t%.2f\t%.0f\t%x", Narrow(e.family).c_str(), (int)e.weight,
                 e.style == DWRITE_FONT_STYLE_NORMAL ? "n" : "i", e.f[FWeight], e.f[FWidth], e.f[FContrast], e.f[FSerif], e.f[FSlab], e.f[FRound], e.f[FXh], e.f[FSlant], e.f[FMono], e.tags);
        L.push_back(b);
    }
    // sample songs
    struct S { const char* name; kstyle::Audio au; kstyle::Art art; kstyle::Text tx; };
    std::vector<S> songs;
    auto mk = [&](const char* n, float e, float d, float bpm, float lum, float sat, float warm, auto setTx) {
        S s; s.name = n; s.au.energy = e; s.au.dist = d; s.au.bpm = bpm; s.au.seconds = 10; s.au.perc = e; s.au.bass = e; s.au.bright = 0.5f; s.au.vocal = 0.5f;
        s.art.valid = true; s.art.lum = lum; s.art.sat = sat; s.art.warm = warm; setTx(s.tx); songs.push_back(s);
    };
    mk("metal", 0.9f, 0.9f, 160, 0.12f, 0.15f, -0.1f, [](kstyle::Text& t) { t.violence = 0.8f; t.night = 0.5f; t.shout = 0.6f; });
    mk("ballad", 0.25f, 0.0f, 72, 0.55f, 0.3f, 0.2f, [](kstyle::Text& t) { t.love = 0.9f; t.loss = 0.4f; });
    mk("rap", 0.7f, 0.2f, 95, 0.3f, 0.4f, 0.0f, [](kstyle::Text& t) { t.density = 3.8f; t.money = 0.6f; t.city = 0.6f; });
    mk("synthwave", 0.65f, 0.1f, 118, 0.15f, 0.85f, -0.1f, [](kstyle::Text& t) { t.night = 0.8f; t.city = 0.7f; t.tech = 0.3f; });
    mk("folk", 0.35f, 0.05f, 90, 0.6f, 0.35f, 0.4f, [](kstyle::Text& t) { t.nature = 0.8f; t.love = 0.3f; });
    mk("party pop", 0.8f, 0.1f, 124, 0.75f, 0.6f, 0.3f, [](kstyle::Text& t) { t.party = 0.9f; });
    mk("techno", 0.85f, 0.3f, 135, 0.2f, 0.2f, -0.3f, [](kstyle::Text& t) { t.tech = 0.8f; });
    mk("dream pop", 0.4f, 0.1f, 100, 0.65f, 0.4f, 0.1f, [](kstyle::Text& t) { t.dream = 0.9f; t.love = 0.4f; });
    kstyle::Style dir;
    for (auto& s : songs) {
        for (uint32_t seed : {1u, 2u, 3u}) {
            Pick p = Choose(s.art, s.tx, s.au, nullptr, dir, seed * 7919u, 0.6f);
            L.push_back(std::string(s.name) + " #" + std::to_string(seed) + ": " + p.why);
        }
    }
    // variety: eight songs in a row with nearly the same profile
    {
        std::lock_guard<std::mutex> lk(g_histMu); g_histNoSave = true; g_histLoaded = true; g_hist.clear();
    }
    for (const char* which : {"rap", "party pop", "ballad"}) {
        std::string line = std::string("8 x ") + which + ":";
        for (auto& sg : songs) if (!strcmp(sg.name, which))
            for (uint32_t k = 1; k <= 8; k++) {
                Pick p = Choose(sg.art, sg.tx, sg.au, nullptr, dir, Mix(k * 7919u), 0.6f, 1000 + k);
                if (p.hero >= 0) { Remember(1000 + k, g_cat[p.hero].family); line += " " + Narrow(g_cat[p.hero].family) + ","; }
            }
        L.push_back(line);
    }
    for (auto& c : covers) {
        ComPtr<IWICImagingFactory> wic; ComPtr<IWICBitmapDecoder> dec; ComPtr<IWICBitmapFrameDecode> fr; ComPtr<IWICFormatConverter> cv;
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
        if (!wic || FAILED(wic->CreateDecoderFromFilename(c.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)) || FAILED(dec->GetFrame(0, &fr)) ||
            FAILED(wic->CreateFormatConverter(&cv)) || FAILED(cv->Initialize(fr.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
            L.push_back("cover " + Narrow(c) + ": cannot read"); continue;
        }
        UINT w, h; cv->GetSize(&w, &h);
        UINT ow = w, oh = h;
        if (w > 1024 || h > 1024) { ow = w >= h ? 1024 : 1024 * w / h; oh = w >= h ? 1024 * h / w : 1024; }
        ComPtr<IWICBitmapScaler> sc; wic->CreateBitmapScaler(&sc); sc->Initialize(cv.Get(), ow, oh, WICBitmapInterpolationModeFant);
        std::vector<uint8_t> px((size_t)ow * oh * 4); sc->CopyPixels(nullptr, ow * 4, (UINT)px.size(), px.data());
        CoverType ct = ReadCover(px.data(), ow, oh, ow * 4);
        L.push_back("cover " + Narrow(c) + ": \"" + Narrow(ct.words) + "\" conf " + std::to_string(ct.conf) + " fit " + std::to_string(ct.fit) + " overlap " + std::to_string(ct.iou));
        std::vector<int> idx; for (size_t i = 0; i < ct.sim.size(); i++) idx.push_back((int)i);
        std::sort(idx.begin(), idx.end(), [&](int a, int b) { return ct.sim[a] > ct.sim[b]; });
        for (size_t k = 0; k < idx.size() && k < 6; k++)
            L.push_back("   " + Narrow(g_cat[idx[k]].family) + " " + std::to_string((int)g_cat[idx[k]].weight) + "  " + std::to_string(ct.sim[idx[k]]).substr(0, 4));
    }
    FILE* f = outp.empty() ? nullptr : _wfopen(outp.c_str(), L"w");
    for (auto& l : L) { LOG("%s", l.c_str()); if (f) fprintf(f, "%s\n", l.c_str()); }
    if (f) fclose(f);
    return 0;
}
}
