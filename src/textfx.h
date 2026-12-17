#pragma once
#include "common.h"
#include <d2d1_3.h>
#include <dwrite_3.h>
#include <unordered_map>

// Vector text through DirectWrite + Direct2D on the shared D3D11 device, into an FP16 (HDR) layer.
// Faces: Heavy/Thin are one condensed family at two extreme weights (weight contrast), Light is a small
// tracked grotesk for supporting words, Serif an italic for the soft moments.
enum class Face { Cond, Black, Impact, Serif, Mono, Script, Type, Ui, Heavy, Thin, Light, Wide,
                  SerifBlack, SerifItal, Slab, Tall, TallLight, MonoBold, MonoLight, GeoBlack, GeoLight, SansThin, SansBlack, CJK, CJKLight,
                  // the song's own fonts, set per song by the font matcher (TextFx::SetMatch)
                  MHero, MChorus, MSupport, MThin, MSoft, Count };

struct TextMetrics { float w = 1, h = 1; };   // at a 100 px font size; h is the .9 em line box

struct Letter { std::wstring ch; float x = 0; };   // one cluster and its centre x (100 px units, from the run centre)

struct Glyphs {
    ComPtr<ID2D1PathGeometry> geo;   // outline at 100 px, origin = centre of the line box
    float w = 0, h = 0;
    D2D1_RECT_F ink{0, 0, 0, 0};     // painted bounds at 100 px, relative to the origin
    float base = 0;                  // baseline y at 100 px, relative to the origin
    std::vector<Letter> letters;
};

class TextFx {
public:
    bool Init();
    void Shutdown();
    bool BindTarget(ID3D11Texture2D* fp16Texture);   // the layer the lyrics end up in
    ID3D11Texture2D* Output() { return out_.Get(); }
    ComPtr<ID2D1Bitmap1> TargetFor(ID3D11Texture2D* tex);   // a D2D render target over a D3D texture
    void SetTarget(ID2D1Image* t) { ctx_->SetTarget(t); }
    ID2D1DeviceContext5* Ctx() { return ctx_.Get(); }
    ID2D1Factory6* Factory() { return factory_.Get(); }

    std::wstring Shape(const std::wstring& text, Face f) const;   // case transform for the face
    TextMetrics Measure(const std::wstring& text, Face f);
    const Glyphs& Get(const std::wstring& text, Face f);           // cached outline
    float SpaceWidth(Face f);
    // put one of the catalog's fonts into a match slot (MHero..MSoft); its cached outlines are dropped
    void SetMatch(Face slot, IDWriteFontCollection* coll, const wchar_t* family, DWRITE_FONT_WEIGHT w, DWRITE_FONT_STYLE st,
                  DWRITE_FONT_STRETCH sx, IDWriteFont* font, bool upper, float tracking, float gapEm);
    float MatchGap(Face f) const { return gap_[(int)f]; }   // word gap of a match slot, in em
    uint32_t Generation() const { return gen_; }             // bumps whenever a slot changes (for metric caches)
    bool IsMatch(Face f) const { return f >= Face::MHero && f < Face::Count; }
    bool Covers(Face f, const std::wstring& text);   // the face itself has glyphs for every letter (no fallback)
    ID2D1SolidColorBrush* Brush(float r, float g, float b, float a);

    // Draw one text run: centre (x, y), rotation (deg), uniform scale from the 100 px outline, extra x/y scale & skew.
    void Draw(const Glyphs& g, float x, float y, float rotDeg, float scale, float sx, float sy, float skewX,
              const D2D1_COLOR_F& fill, float strokeEm, bool outlineOnly, float opacity);

    // Small text that does not move (the song card), snapped to whole pixels at its baseline so it stays crisp.
    // Not for animated text: snapping would make slow moves step. (x = left ink edge, y = vertical centre)
    void DrawUi(const std::wstring& text, Face f, float sizePx, float x, float y, const D2D1_COLOR_F& color);

    void Begin(bool clear = true);
    void End();
    void Trim();   // drop cached outlines that were not used for a while
private:
    ComPtr<ID2D1Factory6> factory_;
    ComPtr<ID2D1Device5> device_;
    ComPtr<ID2D1DeviceContext5> ctx_;
    ComPtr<IDWriteFactory3> dw_;
    ComPtr<ID2D1Bitmap1> target_;
    ComPtr<ID3D11Texture2D> out_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<IDWriteTextFormat> formats_[(int)Face::Count];
    float tracking_[(int)Face::Count] = {};
    bool upper_[(int)Face::Count] = {};
    float gap_[(int)Face::Count] = {};
    uint32_t gen_ = 0;
    ComPtr<IDWriteFont> fonts_[(int)Face::Count];
    struct Entry { Glyphs g; uint32_t used = 0; };
    struct CacheKey { Face f; std::wstring text; };
    struct CacheKeyView { Face f; std::wstring_view text; };
    struct CacheHash {
        using is_transparent = void;
        size_t operator()(const CacheKey& k) const noexcept { return std::hash<std::wstring_view>{}(k.text) ^ ((size_t)k.f * 0x9E3779B97F4A7C15ull); }
        size_t operator()(const CacheKeyView& k) const noexcept { return std::hash<std::wstring_view>{}(k.text) ^ ((size_t)k.f * 0x9E3779B97F4A7C15ull); }
    };
    struct CacheEq {
        using is_transparent = void;
        bool operator()(const CacheKey& a, const CacheKey& b) const noexcept { return a.f == b.f && a.text == b.text; }
        bool operator()(const CacheKey& a, const CacheKeyView& b) const noexcept { return a.f == b.f && a.text == b.text; }
        bool operator()(const CacheKeyView& a, const CacheKey& b) const noexcept { return a.f == b.f && a.text == b.text; }
    };
    std::unordered_map<CacheKey, Entry, CacheHash, CacheEq> cache_;
    uint32_t frame_ = 0;
    float space_[(int)Face::Count] = {};
    Glyphs Build(const std::wstring& text, Face f);
};

extern TextFx g_text;
