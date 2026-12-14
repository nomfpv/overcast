#include "textfx.h"
#include "gpu.h"
#include <cwctype>

TextFx g_text;

namespace {
struct FaceDef { const wchar_t* families[3]; DWRITE_FONT_WEIGHT weight; DWRITE_FONT_STYLE style; DWRITE_FONT_STRETCH stretch; bool upper; float tracking; };
// Display faces chosen from the fonts installed on this PC, each with a fallback.
const FaceDef kFaces[(int)Face::Count] = {
    {{L"League Gothic", L"Bebas Neue", L"Bahnschrift"}, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, true, 0.0f},      // Cond
    {{L"Druk Cyr Super", L"Anton", L"Segoe UI Black"}, DWRITE_FONT_WEIGHT_HEAVY, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, true, 0.01f},    // Black
    {{L"Anton", L"Impact", L"Segoe UI Black"}, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, true, 0.0f},            // Impact
    {{L"Instrument Serif", L"Editorial New", L"Georgia"}, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_ITALIC, DWRITE_FONT_STRETCH_NORMAL, false, -0.02f}, // Serif
    {{L"Cascadia Mono", L"Consolas", L"Courier New"}, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, true, 0.35f},     // Mono
    {{L"Caveat", L"Segoe Print", L"Segoe Script"}, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, false, 0.0f},          // Script
    {{L"Special Elite", L"Courier New", L"Consolas"}, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, false, 0.02f},    // Type
    {{L"Segoe UI Variable Text", L"Segoe UI", L"Arial"}, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, false, 0.0f}, // Ui
    {{L"Barlow", L"Barlow Condensed Black", L"Anton"}, DWRITE_FONT_WEIGHT_BLACK, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_CONDENSED, true, -0.005f},     // Heavy
    {{L"Barlow", L"Barlow Condensed ExtraLight", L"Bahnschrift"}, DWRITE_FONT_WEIGHT_EXTRA_LIGHT, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_CONDENSED, true, 0.01f}, // Thin
    {{L"Inter", L"Segoe UI", L"Arial"}, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, true, 0.24f},                    // Light
    {{L"Unbounded", L"Segoe UI Black", L"Arial Black"}, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, true, -0.01f},    // Wide
    {{L"Playfair Display", L"Georgia", L"Times New Roman"}, DWRITE_FONT_WEIGHT_BLACK, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, false, -0.01f}, // SerifBlack
    {{L"Playfair Display", L"Georgia", L"Times New Roman"}, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_ITALIC, DWRITE_FONT_STRETCH_NORMAL, false, 0.0f},  // SerifItal
    {{L"Roboto Slab", L"Rockwell", L"Georgia"}, DWRITE_FONT_WEIGHT_BLACK, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, true, 0.0f},               // Slab
    {{L"Oswald", L"Bahnschrift", L"Arial Narrow"}, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, true, 0.01f},            // Tall
    {{L"Oswald", L"Bahnschrift", L"Arial Narrow"}, DWRITE_FONT_WEIGHT_LIGHT, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, true, 0.05f},           // TallLight
    {{L"JetBrainsMono NF", L"Cascadia Mono", L"Consolas"}, DWRITE_FONT_WEIGHT_EXTRA_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, false, -0.02f}, // MonoBold
    {{L"JetBrainsMono NF", L"Cascadia Mono", L"Consolas"}, DWRITE_FONT_WEIGHT_LIGHT, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, true, 0.12f},   // MonoLight
    {{L"Montserrat", L"Segoe UI Black", L"Arial Black"}, DWRITE_FONT_WEIGHT_BLACK, DWRITE_FONT_STYLE_ITALIC, DWRITE_FONT_STRETCH_NORMAL, true, -0.02f},   // GeoBlack
    {{L"Montserrat", L"Segoe UI Light", L"Arial"}, DWRITE_FONT_WEIGHT_EXTRA_LIGHT, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, true, 0.28f},     // GeoLight
    {{L"Inter", L"Segoe UI Light", L"Arial"}, DWRITE_FONT_WEIGHT_THIN, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, false, -0.02f},               // SansThin
    {{L"Inter", L"Segoe UI Black", L"Arial Black"}, DWRITE_FONT_WEIGHT_BLACK, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, false, -0.04f},        // SansBlack
    {{L"Yu Gothic UI", L"Meiryo UI", L"Microsoft YaHei UI"}, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, false, 0.0f},  // CJK
    {{L"Yu Gothic UI", L"Meiryo UI", L"Microsoft YaHei UI"}, DWRITE_FONT_WEIGHT_LIGHT, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, false, 0.08f}, // CJKLight
};

// Collects glyph runs of a text layout into one path geometry.
class OutlineSink : public IDWriteTextRenderer {
public:
    OutlineSink(ID2D1Factory* f, ID2D1GeometrySink* sink) : factory_(f), sink_(sink) {}
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE, const DWRITE_GLYPH_RUN* run,
                                           const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override {
        // Glyph outlines come relative to the baseline origin; shift them into place.
        ComPtr<ID2D1PathGeometry> g;
        ComPtr<ID2D1GeometrySink> s;
        factory_->CreatePathGeometry(&g);
        g->Open(&s);
        run->fontFace->GetGlyphRunOutline(run->fontEmSize, run->glyphIndices, run->glyphAdvances, run->glyphOffsets,
                                          run->glyphCount, run->isSideways, run->bidiLevel % 2, s.Get());
        s->Close();
        D2D1_MATRIX_3X2_F m = D2D1::Matrix3x2F::Translation(x, y);
        g->Simplify(D2D1_GEOMETRY_SIMPLIFICATION_OPTION_CUBICS_AND_LINES, &m, sink_);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* v) override { *v = TRUE; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* m) override { *m = {1, 0, 0, 1, 0, 0}; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* p) override { *p = 1; return S_OK; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** p) override {
        if (id == __uuidof(IDWriteTextRenderer) || id == __uuidof(IDWritePixelSnapping) || id == __uuidof(IUnknown)) { *p = this; return S_OK; }
        *p = nullptr;
        return E_NOINTERFACE;
    }
private:
    ID2D1Factory* factory_;
    ID2D1GeometrySink* sink_;
};
}

bool TextFx::Init() {
    D2D1_FACTORY_OPTIONS fo{};
    HR_CHECK(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory6), &fo, &factory_));
    ComPtr<IDXGIDevice> dxgi;
    g_gpu.device.As(&dxgi);
    HR_CHECK(factory_->CreateDevice(dxgi.Get(), &device_));
    HR_CHECK(device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &ctx_));
    ctx_->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
    ctx_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    HR_CHECK(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory3), &dw_));
    ComPtr<IDWriteFontCollection> sys;
    dw_->GetSystemFontCollection(&sys);
    // Some display faces sit in the font folders without being registered (copied in by hand); load those
    // files straight into a private collection so the weight extremes (Black / ExtraLight) are really there.
    ComPtr<IDWriteFontCollection> priv;
    {
        ComPtr<IDWriteFactory6> dw6; dw_.As(&dw6);
        ComPtr<IDWriteFontSetBuilder2> b;
        if (dw6 && SUCCEEDED(dw6->CreateFontSetBuilder(&b))) {
            wchar_t local[MAX_PATH] = L""; GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
            const wchar_t* files[] = {L"BarlowCondensed-Black.ttf", L"BarlowCondensed-ExtraLight.ttf",
                L"PlayfairDisplay-Black.ttf", L"PlayfairDisplay-Italic.ttf", L"RobotoSlab-Black.ttf", L"Oswald-Bold.ttf", L"Oswald-Light.ttf",
                L"JetBrainsMonoNerdFont-ExtraBold.ttf", L"JetBrainsMonoNerdFont-Light.ttf", L"Montserrat-BlackItalic.ttf", L"Montserrat-ExtraLight.ttf",
                L"Inter-Thin.ttf", L"Inter-Black.ttf", L"Inter-Medium.ttf"};
            int added = 0;
            for (auto f : files)
                for (std::wstring dir : {std::wstring(L"C:\\Windows\\Fonts\\"), std::wstring(local) + L"\\Microsoft\\Windows\\Fonts\\", ExeDir() + L"\\fonts\\"})
                    if (GetFileAttributesW((dir + f).c_str()) != INVALID_FILE_ATTRIBUTES && SUCCEEDED(b->AddFontFile((dir + f).c_str()))) { added++; break; }
            ComPtr<IDWriteFontSet> set; ComPtr<IDWriteFontCollection2> c2;
            if (added && SUCCEEDED(b->CreateFontSet(&set))) {
                ComPtr<IDWriteFontSet1> set1; set.As(&set1);
                if (set1 && SUCCEEDED(dw6->CreateFontCollectionFromFontSet(set1.Get(), DWRITE_FONT_FAMILY_MODEL_WEIGHT_STRETCH_STYLE, &c2))) priv = c2;
            }
            if (priv) for (UINT32 i = 0; i < priv->GetFontFamilyCount(); i++) {
                ComPtr<IDWriteFontFamily> ff; ComPtr<IDWriteLocalizedStrings> nm; wchar_t n[128] = L"";
                if (SUCCEEDED(priv->GetFontFamily(i, &ff)) && SUCCEEDED(ff->GetFamilyNames(&nm))) nm->GetString(0, n, 128);
                LOG("private font family: %s", Narrow(n).c_str());
            }
            LOG("private fonts: %d files", added);
        }
    }
    for (int i = 0; i < (int)Face::Count; i++) {
        const FaceDef& d = kFaces[i];
        const wchar_t* fam = d.families[2];
        IDWriteFontCollection* coll = nullptr;
        for (auto f : d.families) {
            UINT32 idx; BOOL exists = FALSE;
            if (f && priv && SUCCEEDED(priv->FindFamilyName(f, &idx, &exists)) && exists) { fam = f; coll = priv.Get(); break; }
            if (f && SUCCEEDED(sys->FindFamilyName(f, &idx, &exists)) && exists) { fam = f; break; }
        }
        dw_->CreateTextFormat(fam, coll, d.weight, d.style, d.stretch, 100.0f, L"en-us", &formats_[i]);
        formats_[i]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        tracking_[i] = d.tracking;
        // log the weight that really matched: a missing weight silently falls back to the nearest one
        int got = 0; UINT32 idx; BOOL exists = FALSE; ComPtr<IDWriteFontFamily> ff; ComPtr<IDWriteFont> font;
        IDWriteFontCollection* lc = coll ? coll : sys.Get();
        if (SUCCEEDED(lc->FindFamilyName(fam, &idx, &exists)) && exists && SUCCEEDED(lc->GetFontFamily(idx, &ff)) &&
            SUCCEEDED(ff->GetFirstMatchingFont(d.weight, d.stretch, d.style, &font))) { got = font->GetWeight(); fonts_[i] = font; }
        LOG("face %d: %s (weight %d of %d)", i, Narrow(fam).c_str(), got, (int)d.weight);
    }
    ctx_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush_);
    return true;
}

ComPtr<ID2D1Bitmap1> TextFx::TargetFor(ID3D11Texture2D* tex) {
    ComPtr<ID2D1Bitmap1> bmp;
    ComPtr<IDXGISurface> surf;
    if (FAILED(tex->QueryInterface(IID_PPV_ARGS(&surf)))) return bmp;
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                         D2D1::PixelFormat(DXGI_FORMAT_R16G16B16A16_FLOAT, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(ctx_->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &bmp))) LOG("D2D target bitmap failed");
    return bmp;
}

bool TextFx::BindTarget(ID3D11Texture2D* tex) {
    // the lyrics draw into their own layers and a post pass writes the result into this texture;
    // it stays a valid D2D target too in case the post pass is unavailable
    out_ = tex;
    target_ = TargetFor(tex);
    if (!target_) return false;
    ctx_->SetTarget(target_.Get());
    return true;
}

std::wstring TextFx::Shape(const std::wstring& text, Face f) const {
    if (!kFaces[(int)f].upper) return text;
    std::wstring s = text;
    LCMapStringEx(LOCALE_NAME_USER_DEFAULT, LCMAP_UPPERCASE, text.c_str(), (int)text.size(), s.data(), (int)s.size(), nullptr, nullptr, 0);
    return s;
}

Glyphs TextFx::Build(const std::wstring& text0, Face f) {
    Glyphs out;
    std::wstring text = Shape(text0, f);
    ComPtr<IDWriteTextLayout> lay;
    if (FAILED(dw_->CreateTextLayout(text.c_str(), (UINT32)text.size(), formats_[(int)f].Get(), 100000.0f, 1000.0f, &lay))) return out;
    ComPtr<IDWriteTextLayout1> lay1;
    if (tracking_[(int)f] != 0 && SUCCEEDED(lay.As(&lay1)))
        lay1->SetCharacterSpacing(0, tracking_[(int)f] * 100.0f, 0, {0, (UINT32)text.size()});
    DWRITE_TEXT_METRICS tm{};
    lay->GetMetrics(&tm);
    DWRITE_LINE_METRICS lm{};
    UINT32 lines = 0;
    lay->GetLineMetrics(&lm, 1, &lines);
    // CSS line-height .9: the content box is centred in a .9 em line box
    out.w = std::max(1.0f, tm.widthIncludingTrailingWhitespace - (tracking_[(int)f] > 0 ? tracking_[(int)f] * 100.0f : 0));
    out.h = 90.0f;
    float content = lm.height;                 // ascent + descent (+ gap)
    float top = (out.h - content) * 0.5f;      // half-leading, may be negative
    // shift so the geometry is centred on the line box: origin of layout at (-w/2, top - h/2)
    float ox = -out.w * 0.5f, oy = top - out.h * 0.5f;
    factory_->CreatePathGeometry(&out.geo);
    ComPtr<ID2D1GeometrySink> sink;
    out.geo->Open(&sink);
    sink->SetFillMode(D2D1_FILL_MODE_WINDING);
    OutlineSink r(factory_.Get(), sink.Get());
    lay->Draw(nullptr, &r, ox, oy);
    sink->Close();
    out.geo->GetBounds(nullptr, &out.ink);
    if (out.ink.right < out.ink.left) out.ink = {-out.w / 2, -out.h / 2, out.w / 2, out.h / 2};   // blank text
    out.base = oy + lm.baseline;
    // cluster positions, so words can move letter by letter with the real kerning
    UINT32 nc = 0;
    lay->GetClusterMetrics(nullptr, 0, &nc);
    if (nc > 0 && nc < 256) {
        std::vector<DWRITE_CLUSTER_METRICS> cm(nc);
        if (SUCCEEDED(lay->GetClusterMetrics(cm.data(), nc, &nc))) {
            float x = ox; UINT32 pos = 0;
            for (auto& c : cm) {
                std::wstring ch = text.substr(pos, c.length);
                float adv = c.width - tracking_[(int)f] * 100.0f;
                if (!c.isWhitespace) out.letters.push_back({ch, x + adv * 0.5f});
                x += c.width; pos += c.length;
            }
        }
    }
    return out;
}

const Glyphs& TextFx::Get(const std::wstring& text, Face f) {
    std::wstring key = std::to_wstring((int)f) + L"|" + text;
    auto it = cache_.find(key);
    if (it == cache_.end()) it = cache_.emplace(key, Entry{Build(text, f), frame_}).first;
    it->second.used = frame_;
    return it->second.g;
}

TextMetrics TextFx::Measure(const std::wstring& text, Face f) {
    const Glyphs& g = Get(text, f);
    return {g.w, g.h};
}

bool TextFx::Covers(Face f, const std::wstring& text) {
    auto& font = fonts_[(int)f];
    if (!font) return false;
    for (wchar_t c : text) {
        if (c < 0x80 && !iswalpha(c)) continue;   // spaces, digits, punctuation: every face has them
        if (iswspace(c) || iswpunct(c)) continue;
        BOOL has = FALSE;
        if (FAILED(font->HasCharacter(c, &has)) || !has) return false;
    }
    return true;
}

float TextFx::SpaceWidth(Face f) {
    if (space_[(int)f] <= 0) {
        float a = Measure(L"x x", f).w, b = Measure(L"xx", f).w;
        space_[(int)f] = std::max(8.0f, a - b);
    }
    return space_[(int)f];
}

ID2D1SolidColorBrush* TextFx::Brush(float r, float g, float b, float a) {
    brush_->SetColor(D2D1::ColorF(r, g, b, a));
    return brush_.Get();
}

void TextFx::Draw(const Glyphs& g, float x, float y, float rot, float scale, float sx, float sy, float skewX,
                  const D2D1_COLOR_F& fill, float strokeEm, bool outlineOnly, float opacity) {
    if (!g.geo || opacity <= 0.002f || scale <= 1e-4f) return;
    D2D1_MATRIX_3X2_F m = D2D1::Matrix3x2F::Scale(scale * sx, scale * sy) * D2D1::Matrix3x2F::Skew(skewX, 0) *
                          D2D1::Matrix3x2F::Rotation(rot) * D2D1::Matrix3x2F::Translation(x, y);
    ctx_->SetTransform(m);
    brush_->SetColor(D2D1::ColorF(fill.r, fill.g, fill.b, fill.a * opacity));
    if (outlineOnly) ctx_->DrawGeometry(g.geo.Get(), brush_.Get(), std::max(strokeEm * 100.0f, 1.2f / std::max(scale, 1e-3f)));
    else {
        ctx_->FillGeometry(g.geo.Get(), brush_.Get());
        if (strokeEm > 0) ctx_->DrawGeometry(g.geo.Get(), brush_.Get(), strokeEm * 100.0f);
    }
}

void TextFx::DrawUi(const std::wstring& text, Face f, float sizePx, float x, float y, const D2D1_COLOR_F& color) {
    // Outline geometry like everything else (DirectWrite's own hinted rendering leaves colour fringes in a linear
    // layer whose colours run above 1.0), but the baseline and left edge sit on whole pixels, so the horizontal
    // strokes (cap line, baseline, crossbars) land crisp instead of straddling two pixel rows.
    if (text.empty()) return;
    const Glyphs& g = Get(text, f);
    if (!g.geo) return;
    float k = sizePx / 100;
    float ox = std::round(x - g.ink.left * k) + 0.0f;
    float baseY = std::round(y + (g.base - (g.ink.top + g.ink.bottom) / 2) * k);
    float oy = baseY - g.base * k;
    ctx_->SetTransform(D2D1::Matrix3x2F::Scale(k, k) * D2D1::Matrix3x2F::Translation(ox, oy));
    brush_->SetColor(color);
    ctx_->FillGeometry(g.geo.Get(), brush_.Get());
}

void TextFx::Begin(bool clear) {
    frame_++;
    ctx_->BeginDraw();
    ctx_->SetTransform(D2D1::Matrix3x2F::Identity());
    if (clear) ctx_->Clear(D2D1::ColorF(0, 0, 0, 0));
}

void TextFx::End() {
    ctx_->SetTransform(D2D1::Matrix3x2F::Identity());
    HRESULT hr = ctx_->EndDraw();
    if (FAILED(hr)) LOG("D2D EndDraw failed 0x%08X", (unsigned)hr);
    if ((frame_ & 255) == 0) Trim();
}

void TextFx::Trim() {
    if (cache_.size() < 2000) return;
    for (auto it = cache_.begin(); it != cache_.end();)
        it = frame_ - it->second.used > 600 ? cache_.erase(it) : std::next(it);
}
