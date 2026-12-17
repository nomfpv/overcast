#pragma once
#include "common.h"
#include "kinetic_style.h"
#include <dwrite_3.h>
#include <d2d1_3.h>
#include <string>
#include <vector>

// Font matching: every font overcast ships (fonts\ next to the exe) is measured from its own outlines once at start
// (stroke weight, width, contrast, serifs, roundness, slant, x-height) and tagged with its character (script, grunge,
// neon, ...). A song's profile (audio, cover, lyrics) is turned into the type it calls for and the nearest fonts win.
// Lettering on the cover is the strongest hint: the cover is read with Windows OCR, the words it finds are drawn in
// every candidate font and compared with the cover's own letters, and a clear match takes the hero slot.
namespace fontmatch {

enum Feat { FWeight, FWidth, FContrast, FSerif, FSlab, FRound, FXh, FSlant, FMono, FCount };
enum Tag : uint32_t {
    TScript = 1, THand = 2, TGrunge = 4, TBlack = 8, THorror = 16, TNeon = 32, TTech = 64, TRetro = 128, TDeco = 256,
    TType = 512, TGlitch = 1024, TPoster = 2048, TElegant = 4096, TText = 8192, TFun = 16384,
};

struct Entry {
    std::wstring family;            // family name in the private collection
    DWRITE_FONT_WEIGHT weight; DWRITE_FONT_STYLE style; DWRITE_FONT_STRETCH stretch;
    float f[FCount] = {};
    uint32_t tags = 0;
    bool latin = true, cyrillic = false;
    ComPtr<IDWriteFont> font;
};

// what the cover's lettering looks like: a similarity 0..1 per catalog entry (empty when no words were read)
struct CoverType {
    std::vector<float> sim;
    std::wstring words;             // what was read, for the log
    float conf = 0;                 // how clearly the best font stands out, and how well it really fits
    float fit = 0, iou = 0;         // the best font's raw fit and letter overlap, for the log
};

struct Pick {
    int hero = -1, chorus = -1, support = -1, thin = -1, soft = -1;
    std::string why;
};

// Loads and measures the bundled fonts on a worker thread; Ready() turns true when done. Safe to call once.
void Init(IDWriteFactory3* dw);
bool Ready();
IDWriteFontCollection* Collection();            // the private collection (also used for the fixed faces)
const std::vector<Entry>& Catalog();

// Worker thread (COM initialised MTA): read the cover and compare its letters with the catalog.
CoverType ReadCover(const uint8_t* bgra, int w, int h, int stride);

// Choose the song's fonts. dirHero is the direction's own hero face, measured, as a soft prior (may be null).
Pick Choose(const kstyle::Art& art, const kstyle::Text& tx, const kstyle::Audio& au, const CoverType* cover,
            const kstyle::Style& dir, uint32_t seed, float variety, uint32_t songId = 0);
// remember the hero family a song ended up with (recent families of other songs are avoided)
void Remember(uint32_t songId, const std::wstring& family);

// --font-test [--cover image ...] [--out file]: the catalog's measurements, cover readings and picks for sample songs
int RunTest(int argc, wchar_t** argv);
}
