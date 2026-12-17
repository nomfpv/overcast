// The song director (see kinetic_style.h). Directions are written as coherent bundles, the profile scores how well
// each fits the song, and a seed from artist + title varies the winner within its own bounds (pairing, palette
// treatment, motion subset, camera amount), so outcomes are many but each one is designed.
#include "kinetic_style.h"
#include <windows.h>
#include <cwctype>
#include <algorithm>
#include <cmath>
#include <set>

namespace kstyle {
namespace {

std::wstring LowerUni(const std::wstring& s) {
    if (s.empty()) return {};
    int n = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr, 0);
    if (n <= 0) return s;
    std::wstring o(n, 0);
    LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, s.c_str(), (int)s.size(), o.data(), n, nullptr, nullptr, 0);
    return o;
}
bool IsUniAlpha(wchar_t c) { WORD t = 0; return GetStringTypeW(CT_CTYPE1, &c, 1, &t) && (t & C1_ALPHA); }
bool IsUniUpper(wchar_t c) { WORD t = 0; return GetStringTypeW(CT_CTYPE1, &c, 1, &t) && (t & C1_UPPER); }
bool IsUniAlnum(wchar_t c) { WORD t = 0; return GetStringTypeW(CT_CTYPE1, &c, 1, &t) && (t & (C1_ALPHA | C1_DIGIT)); }
bool IsCJKChar(wchar_t c) { return (c >= 0x3040 && c <= 0x30FF) || (c >= 0x3400 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7AF); }

std::wstring Clean(const std::wstring& w) {
    std::wstring low = LowerUni(w), s;
    s.reserve(low.size());
    for (wchar_t c : low) if (IsUniAlnum(c) || c > 0x2E80) s += c;
    return s;
}
uint32_t Hash(const std::wstring& s) {
    std::wstring low = LowerUni(s);
    uint32_t h = 2166136261u;
    for (wchar_t c : low) { h ^= (uint32_t)c; h *= 16777619u; }
    return h;
}
float Rand(uint32_t& s) { s += 0x6D2B79F5u; uint32_t t = s; t = (t ^ (t >> 15)) * (1u | t); t = (t + ((t ^ (t >> 7)) * (61u | t))) ^ t; return ((t ^ (t >> 14)) & 0xffffff) / 16777216.0f; }
float C01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

// enter values mirror kinetic.cpp: Rise, Slam, Track, Drop, Glitch, Fade
enum { ERise, ESlam, ETrack, EDrop, EGlitch, EFade };

struct Dir {
    Style st;
    std::vector<Face> heroAlt;       // pairing variants for the hero
    std::vector<int> verseAlt;       // alternative verse entrances
};

std::vector<Dir> MakeDirs() {
    std::vector<Dir> d;
    auto add = [&](Style s, std::vector<Face> heroAlt, std::vector<int> verseAlt) { d.push_back({s, heroAlt, verseAlt}); };
    { Style s; s.name = "Neon Night"; s.depth = 0.45f; s.streak = 0.55f; s.chromaBase = 0.25f;
      s.hero = Face::Heavy; s.chorus = Face::Black; s.support = Face::Light; s.thin = Face::Thin; s.soft = Face::Serif;
      s.pal = PalDuo; s.sat = 1.05f; s.hot = 1.1f; s.sweep = SwGlow; s.cam = CamPunch; s.glow = 1.1f;
      add(s, {Face::Heavy, Face::Cond, Face::Impact}, {ERise, EDrop}); }
    { Style s; s.name = "Editorial"; s.depth = 0.00f; s.streak = 0.20f; s.chromaBase = 0.12f;
      s.hero = Face::SerifBlack; s.chorus = Face::SerifItal; s.support = Face::Light; s.thin = Face::SansThin; s.soft = Face::SerifItal;
      s.outlineUnlit = false; s.pal = PalWarm; s.sat = 0.55f; s.hot = 0.8f;
      s.enterVerse = EFade; s.enterSupport = EFade; s.enterHero = EFade; s.enterBridge = ETrack; s.dropGlitch = false;
      s.sweep = SwBleed; s.spring = 0.7f; s.blur = 0.6f; s.cam = CamDrift; s.camAmt = 0.6f;
      float w[7] = {1.3f, 0.15f, 1, 0.3f, 0, 1.2f, 0.8f}; std::copy(w, w + 7, s.w);
      s.align = AlLeft; s.size = 0.9f; s.chorusSize = 0.88f; s.glow = 0.35f; s.threshold = 1.2f; s.chroma = 0; s.grain = 0.008f; s.shadow = 0.55f; s.echoes = false;
      add(s, {Face::SerifBlack, Face::SerifItal}, {EFade, ERise}); }
    { Style s; s.name = "Brutalist"; s.depth = 0.75f; s.streak = 0.25f; s.chromaBase = 0.15f;
      s.hero = Face::Impact; s.chorus = Face::Black; s.support = Face::MonoLight; s.thin = Face::MonoLight; s.soft = Face::MonoBold;
      s.outlineUnlit = false; s.pal = PalRed; s.sat = 1; s.hot = 1.2f;
      s.enterVerse = EDrop; s.enterSupport = EDrop; s.enterHero = ESlam; s.enterBridge = ERise;
      s.sweep = SwWipe; s.spring = 1.4f; s.blur = 0.6f; s.cam = CamWhip;
      float w[7] = {0.8f, 1.4f, 0.6f, 0.8f, 1.3f, 0.3f, 1}; std::copy(w, w + 7, s.w);
      s.align = AlLeft; s.size = 1.12f; s.chorusSize = 1.1f; s.glow = 0.4f; s.threshold = 1.3f; s.chroma = 0.4f; s.grain = 0.03f; s.shadow = 0.6f;
      s.echoes = false; s.labels = false; s.counter = true; s.brackets = true;
      add(s, {Face::Impact, Face::Black, Face::Tall}, {EDrop, ESlam}); }
    { Style s; s.name = "Cold Minimal"; s.depth = 0.00f; s.streak = 0.15f; s.chromaBase = 0.08f;
      s.hero = Face::SansThin; s.chorus = Face::SansBlack; s.support = Face::Light; s.thin = Face::SansThin; s.soft = Face::SansThin;
      s.outlineUnlit = false; s.pal = PalCold; s.sat = 0.5f; s.hot = 0.8f;
      s.enterVerse = EFade; s.enterSupport = EFade; s.enterHero = EFade; s.enterBridge = EFade; s.dropGlitch = false;
      s.sweep = SwWipe; s.spring = 0.8f; s.blur = 0.5f; s.cam = CamLocked; s.camAmt = 0.4f;
      float w[7] = {1.3f, 0.4f, 1, 0.3f, 0, 0.8f, 1}; std::copy(w, w + 7, s.w);
      s.align = AlCentre; s.size = 0.85f; s.glow = 0.45f; s.threshold = 1.1f; s.chroma = 0; s.grain = 0; s.shadow = 0.45f; s.echoes = false; s.labels = false;
      add(s, {Face::SansThin, Face::GeoLight}, {EFade, ETrack}); }
    { Style s; s.name = "Warm Analogue"; s.depth = 0.25f; s.streak = 0.25f; s.chromaBase = 0.15f;
      s.hero = Face::Slab; s.chorus = Face::Slab; s.support = Face::GeoLight; s.thin = Face::TallLight; s.soft = Face::SerifItal;
      s.outlineUnlit = false; s.pal = PalWarm; s.sat = 0.85f; s.hot = 0.9f;
      s.enterVerse = ERise; s.enterSupport = ERise; s.enterHero = EFade; s.enterBridge = ETrack; s.dropGlitch = false;
      s.sweep = SwPop; s.spring = 0.9f; s.cam = CamHandheld; s.camAmt = 0.7f;
      float w[7] = {1, 0.5f, 1.3f, 0.7f, 0.2f, 0.8f, 1}; std::copy(w, w + 7, s.w);
      s.glow = 0.7f; s.chroma = 0.25f; s.grain = 0.04f; s.echoes = false;
      add(s, {Face::Slab, Face::SerifBlack}, {ERise, EFade}); }
    { Style s; s.name = "Dream"; s.depth = 0.20f; s.streak = 0.40f; s.chromaBase = 0.30f;
      s.hero = Face::GeoLight; s.chorus = Face::SerifItal; s.support = Face::GeoLight; s.thin = Face::GeoLight; s.soft = Face::SerifItal;
      s.supportMode = 1; s.outlineUnlit = false; s.pal = PalPastel; s.sat = 0.6f; s.hot = 1.0f;
      s.enterVerse = ETrack; s.enterSupport = ETrack; s.enterHero = EFade; s.enterBridge = ETrack; s.dropGlitch = false;
      s.sweep = SwBleed; s.spring = 0.6f; s.blur = 1.2f; s.cam = CamDrift; s.camAmt = 0.8f;
      float w[7] = {1, 0.2f, 0.8f, 0.3f, 0, 1.7f, 1}; std::copy(w, w + 7, s.w);
      s.align = AlCentre; s.size = 0.95f; s.glow = 1.4f; s.threshold = 0.8f; s.chroma = 0.2f; s.grain = 0.01f; s.shadow = 0.3f;
      add(s, {Face::GeoLight, Face::SerifItal}, {ETrack, EFade}); }
    { Style s; s.name = "Hyper"; s.depth = 0.65f; s.streak = 0.70f; s.chromaBase = 0.50f;
      s.hero = Face::Wide; s.chorus = Face::Wide; s.support = Face::MonoBold; s.thin = Face::MonoLight; s.soft = Face::Wide;
      s.pal = PalDuo; s.sat = 1.3f; s.hot = 1.4f;
      s.enterVerse = EDrop; s.enterSupport = EGlitch; s.enterHero = ESlam; s.enterBridge = EDrop;
      s.sweep = SwPop; s.spring = 1.5f; s.blur = 1.2f; s.cam = CamPunch; s.camAmt = 1.3f;
      float w[7] = {0.6f, 1.2f, 0.8f, 1.2f, 1.2f, 0.2f, 1}; std::copy(w, w + 7, s.w);
      s.align = AlLoose; s.tilt = 4; s.glow = 1.3f; s.chroma = 1.6f; s.grain = 0.015f; s.brackets = true;
      add(s, {Face::Wide, Face::GeoBlack}, {EDrop, EGlitch}); }
    { Style s; s.name = "Terminal"; s.depth = 0.00f; s.streak = 0.35f; s.chromaBase = 0.30f;
      s.hero = Face::MonoBold; s.chorus = Face::MonoBold; s.support = Face::MonoLight; s.thin = Face::MonoLight; s.soft = Face::MonoLight;
      s.outlineUnlit = false; s.pal = PalPhosphor; s.sat = 0.9f; s.hot = 1.0f;
      s.enterVerse = EFade; s.enterSupport = EFade; s.enterHero = EFade; s.enterBridge = EFade; s.dropGlitch = true;
      s.sweep = SwType; s.cam = CamLocked; s.camAmt = 0.5f;
      float w[7] = {1.4f, 0.3f, 0.6f, 0.3f, 0, 0.6f, 1.2f}; std::copy(w, w + 7, s.w);
      s.align = AlLeft; s.size = 0.8f; s.glow = 0.9f; s.threshold = 0.9f; s.chroma = 0.3f; s.grain = 0.02f; s.scan = 0.6f;
      s.echoes = false; s.counter = true; s.brackets = true;
      add(s, {Face::MonoBold}, {EFade}); }
    { Style s; s.name = "Handwritten"; s.depth = 0.00f; s.streak = 0.10f; s.chromaBase = 0.00f;
      s.hero = Face::Script; s.chorus = Face::Script; s.support = Face::Type; s.thin = Face::Type; s.soft = Face::Script;
      s.outlineUnlit = false; s.pal = PalWarm; s.sat = 0.6f; s.hot = 0.8f;
      s.enterVerse = ERise; s.enterSupport = ERise; s.enterHero = EFade; s.enterBridge = ETrack; s.dropGlitch = false;
      s.sweep = SwBleed; s.spring = 0.8f; s.cam = CamHandheld; s.camAmt = 0.6f;
      float w[7] = {1.2f, 0.2f, 1.3f, 0.4f, 0, 1, 1}; std::copy(w, w + 7, s.w);
      s.align = AlLoose; s.tilt = 3; s.glow = 0.4f; s.chroma = 0; s.grain = 0.02f; s.shadow = 0.55f; s.echoes = false; s.labels = false;
      add(s, {Face::Script}, {ERise, EFade}); }
    { Style s; s.name = "Mono Punk"; s.depth = 0.55f; s.streak = 0.35f; s.chromaBase = 0.35f;
      s.hero = Face::Tall; s.chorus = Face::Tall; s.support = Face::TallLight; s.thin = Face::TallLight; s.soft = Face::MonoLight;
      s.supportMode = 2; s.pal = PalMono; s.sat = 0; s.hot = 1.2f;
      s.enterVerse = EGlitch; s.enterSupport = ERise; s.enterHero = ESlam; s.enterBridge = ERise;
      s.sweep = SwFlicker; s.spring = 1.3f; s.blur = 0.7f; s.cam = CamWhip; s.camAmt = 1.1f;
      float w[7] = {0.8f, 1.2f, 0.6f, 0.8f, 1.4f, 0.3f, 1}; std::copy(w, w + 7, s.w);
      s.glow = 0.6f; s.threshold = 1.1f; s.chroma = 0.6f; s.grain = 0.035f; s.echoes = false; s.counter = true;
      add(s, {Face::Tall, Face::Cond}, {EGlitch, ERise}); }
    { Style s; s.name = "Sunset Pop"; s.depth = 0.45f; s.streak = 0.50f; s.chromaBase = 0.25f;
      s.hero = Face::GeoBlack; s.chorus = Face::GeoBlack; s.support = Face::GeoLight; s.thin = Face::GeoLight; s.soft = Face::SerifItal;
      s.outlineUnlit = false; s.pal = PalSunset; s.sat = 1.1f; s.hot = 1.15f;
      s.sweep = SwPop; s.spring = 1.2f; s.cam = CamPunch;
      float w[7] = {1, 0.8f, 1.3f, 1, 0.3f, 0.6f, 1}; std::copy(w, w + 7, s.w);
      s.glow = 1.0f; s.chroma = 0.5f; s.dropGlitch = false;
      add(s, {Face::GeoBlack, Face::SansBlack}, {ERise, EDrop}); }
    { Style s; s.name = "Velvet"; s.depth = 0.30f; s.streak = 0.45f; s.chromaBase = 0.15f;
      s.hero = Face::SerifBlack; s.chorus = Face::SerifBlack; s.support = Face::Light; s.thin = Face::SansThin; s.soft = Face::SerifItal;
      s.supportMode = 1; s.outlineUnlit = false; s.pal = PalDeep; s.sat = 0.85f; s.hot = 1.1f;
      s.enterVerse = EFade; s.enterSupport = ERise; s.enterHero = EFade; s.enterBridge = ETrack; s.dropGlitch = false;
      s.sweep = SwGlow; s.spring = 0.8f; s.cam = CamDrift; s.camAmt = 0.7f;
      float w[7] = {1.2f, 0.4f, 1.3f, 0.5f, 0.2f, 1.2f, 1}; std::copy(w, w + 7, s.w);
      s.align = AlCentre; s.glow = 1.2f; s.threshold = 0.9f; s.chroma = 0.2f; s.grain = 0.015f; s.labels = false;
      add(s, {Face::SerifBlack, Face::SerifItal}, {EFade, ERise}); }
    { Style s; s.name = "Fogged Glass"; s.depth = 0.00f; s.streak = 0.25f; s.chromaBase = 0.08f;
      s.hero = Face::Script; s.chorus = Face::SerifItal; s.support = Face::SansThin; s.thin = Face::SansThin; s.soft = Face::SerifItal;
      s.supportMode = 1; s.outlineUnlit = false; s.pal = PalPastel; s.sat = 0.42f; s.hot = 0.85f;
      s.enterVerse = EFade; s.enterSupport = EFade; s.enterHero = EFade; s.enterBridge = ETrack; s.dropGlitch = false;
      s.sweep = SwBleed; s.spring = 0.65f; s.blur = 0.9f; s.cam = CamDrift; s.camAmt = 0.45f;
      float w[7] = {1.3f, 0.15f, 1.1f, 0.35f, 0, 1.5f, 0.9f}; std::copy(w, w + 7, s.w);
      s.align = AlCentre; s.size = 0.94f; s.chorusSize = 0.96f; s.tilt = 1.5f; s.glow = 0.85f; s.threshold = 1.0f; s.chroma = 0.08f; s.grain = 0.014f; s.shadow = 0.25f; s.echoes = false; s.labels = false;
      add(s, {Face::Script, Face::SerifItal}, {EFade, ETrack}); }
    return d;
}
const std::vector<Dir>& Dirs() { static std::vector<Dir> d = MakeDirs(); return d; }

// Theme lexicon: English, German, Russian, Japanese/Chinese (false-positive stopwords removed; CJK scanned on raw lines)
struct Lex { float Text::* field; std::vector<const wchar_t*> words; };
const std::vector<Lex>& Lexicon() {
    static std::vector<Lex> l = {
        {&Text::love, {L"love", L"heart", L"kiss", L"baby", L"darling", L"lover", L"together", L"promise", L"liebe", L"herz", L"kuss", L"zusammen", L"schatz", L"恋", L"愛", L"любовь", L"сердце"}},
        {&Text::loss, {L"lost", L"gone", L"alone", L"miss", L"goodbye", L"cry", L"tears", L"empty", L"broken", L"verloren", L"allein", L"weinen", L"tränen", L"leer", L"vorbei", L"пустом", L"молчим", L"боль", L"слёзы", L"涙"}},
        {&Text::night, {L"night", L"dark", L"darkness", L"moon", L"midnight", L"stars", L"neon", L"electric", L"lights", L"shadow", L"nacht", L"dunkel", L"dunkelheit", L"mond", L"sterne", L"neonlicht", L"ночь", L"полночь", L"тьме", L"темно", L"夜", L"星", L"月"}},
        {&Text::city, {L"city", L"street", L"streetlights", L"block", L"train", L"highway", L"subway", L"stadt", L"straße", L"zug", L"gleise", L"bahnhof", L"город", L"улиц", L"бетонные", L"街", L"シティライト"}},
        {&Text::money, {L"money", L"cash", L"rich", L"diamonds", L"gold", L"bands", L"racks", L"geld", L"scheine", L"деньги"}},
        {&Text::violence, {L"gun", L"blood", L"fight", L"kill", L"war", L"smoke", L"sirens", L"trigger", L"waffe", L"blut", L"krieg", L"кровь", L"война"}},
        {&Text::faith, {L"lord", L"god", L"pray", L"prayer", L"heaven", L"soul", L"angel", L"gott", L"beten", L"himmel", L"seele", L"бог", L"душа"}},
        {&Text::party, {L"dance", L"party", L"tonight", L"club", L"rush", L"sugar", L"glitter", L"bass", L"tanz", L"tanzen", L"feier", L"танцуй", L"踊ろう"}},
        {&Text::nature, {L"river", L"rain", L"sea", L"ocean", L"tree", L"forest", L"pine", L"fields", L"wheat", L"wildflowers", L"garden", L"roses", L"fluss", L"wald", L"meer", L"regen", L"feld", L"дождь", L"море", L"雨", L"海"}},
        {&Text::cold, {L"cold", L"winter", L"ice", L"snow", L"frozen", L"frost", L"kalt", L"eis", L"schnee", L"холод", L"холодный", L"зима", L"зимы", L"лёд", L"снег", L"ветер", L"冬", L"雪"}},
        {&Text::heat, {L"fire", L"burn", L"burning", L"flame", L"summer", L"sun", L"sunlight", L"heat", L"feuer", L"flammen", L"sommer", L"sonne", L"огонь", L"огне", L"лето", L"солнце", L"夏", L"サマーナイト"}},
        {&Text::dream, {L"dream", L"dreaming", L"float", L"floating", L"haze", L"sleep", L"drift", L"feathers", L"clouds", L"traum", L"träume", L"schweben", L"wolken", L"сон", L"сны", L"夢"}},
        {&Text::tech, {L"signal", L"code", L"system", L"data", L"packet", L"booting", L"compile", L"error", L"access", L"connection", L"sync", L"loading", L"override", L"digital", L"online", L"pixel", L"binary", L"matrix", L"server", L"cyber"}},
    };
    return l;
}

bool MatchesLex(const std::wstring& tok, const std::wstring& key) {
    if (tok == key) return true;
    // Allow simple regular English/German inflections (s, es, ed, ing, e, en, er) for >= 4-char keys
    if (key.size() < 4 || tok.size() <= key.size() || tok.rfind(key, 0) != 0) return false;
    std::wstring suf = tok.substr(key.size());
    return suf == L"s" || suf == L"es" || suf == L"ed" || suf == L"ing" || suf == L"e" || suf == L"en" || suf == L"er" || suf == L"n";
}
}

int Count() { return (int)Dirs().size(); }
const char* Name(int i) { return i >= 0 && i < Count() ? Dirs()[i].st.name : ""; }

Art AnalyzeArt(const uint8_t* px, int w, int h, int stride) {
    Art a; if (!px || w < 2 || h < 2) return a;
    a.valid = true;
    float bins[24] = {}, satB[24] = {}, sumL = 0, sumL2 = 0, sumS = 0, warm = 0, flatN = 0; int n = 0;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        const uint8_t* p = px + y * stride + x * 4;
        float b = p[0] / 255.f, g = p[1] / 255.f, r = p[2] / 255.f;
        float mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn, s = mx > 0 ? d / mx : 0, L = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        sumL += L; sumL2 += L * L; sumS += s; warm += r - b; n++;
        float hh = 0;
        if (d > 1e-4f) { if (mx == r) hh = std::fmod((g - b) / d, 6.0f); else if (mx == g) hh = (b - r) / d + 2; else hh = (r - g) / d + 4; hh /= 6; if (hh < 0) hh += 1; }
        if (s > 0.18f && mx > 0.18f) { int k = std::min(23, (int)(hh * 24)); float wt = s * s * (0.4f + mx); bins[k] += wt; satB[k] += s * wt; }
        // flat (graphic) art: most neighbours are the same colour
        if (x > 0) { const uint8_t* q = p - 4; if (std::abs(p[0] - q[0]) + std::abs(p[1] - q[1]) + std::abs(p[2] - q[2]) < 10) flatN++; }
    }
    a.lum = sumL / n; a.contrast = std::sqrt(std::max(0.0f, sumL2 / n - a.lum * a.lum)) * 2.5f; a.sat = sumS / n; a.warm = warm / n * 2;
    a.flat = flatN / (float)(n - h);
    int b1 = 0; float tot = 0; for (int i = 0; i < 24; i++) { tot += bins[i]; if (bins[i] > bins[b1]) b1 = i; }
    int hues = 0; for (int i = 0; i < 24; i++) if (tot > 0 && bins[i] > tot * 0.08f) hues++;
    a.hues = (float)hues;
    int b2 = -1; for (int i = 0; i < 24; i++) { int dd = std::abs(i - b1); dd = std::min(dd, 24 - dd); if (dd >= 4 && bins[i] > bins[b1] * 0.12f && (b2 < 0 || bins[i] > bins[b2])) b2 = i; }
    if (tot > 0.5f) { a.h1 = (b1 + 0.5f) / 24; a.s1 = std::min(1.0f, satB[b1] / bins[b1] * 1.1f); a.h2 = b2 >= 0 ? (b2 + 0.5f) / 24 : std::fmod(a.h1 + 0.42f, 1.0f); }
    else { a.h1 = 0.93f; a.s1 = 0.3f; a.h2 = 0.55f; }
    return a;
}

Text AnalyzeLyrics(const Lyrics& ly) {
    Text t; t.timing = ly.estimated ? 2 : ly.wordSynced ? 0 : 1;
    int words = 0, caps = 0, bangs = 0, lines = 0, rep = 0, cyr = 0, cjk = 0, arab = 0, latin = 0, de = 0, prof = 0; double sung = 0;
    static const std::set<std::wstring> deWords = {L"ich", L"und", L"nicht", L"die", L"der", L"das", L"du", L"mein", L"dein", L"ist", L"bin", L"mich", L"dich", L"wir", L"ein", L"eine", L"zu", L"bis", L"über", L"für"};
    static const std::set<std::wstring> profane = {L"fuck", L"fucking", L"shit", L"bitch", L"damn", L"scheiße", L"scheisse", L"fick", L"ficken"};
    // words that point at a season, for the song-picks-the-weather mode
    static const std::set<std::wstring> winterW = {L"winter", L"snow", L"snowing", L"snowflake", L"snowflakes", L"snowman", L"christmas", L"xmas", L"santa", L"sleigh", L"mistletoe", L"blizzard", L"frost", L"frosty", L"schnee", L"winter", L"weihnachten", L"снег", L"зима", L"зимой", L"рождество"};
    static const std::set<std::wstring> sunW = {L"summer", L"sunshine", L"sunny", L"sunlight", L"sun", L"beach", L"tropical", L"paradise", L"golden", L"bright", L"sommer", L"sonne", L"лето", L"солнце"};
    int winterHits = 0, sunHits = 0;
    std::vector<std::pair<std::wstring, float Text::*>> lexWord, lexCjk;
    for (auto& l : Lexicon()) {
        for (auto* w : l.words) {
            std::wstring kw = w;
            if (std::any_of(kw.begin(), kw.end(), IsCJKChar)) lexCjk.push_back({kw, l.field});
            else lexWord.push_back({kw, l.field});
        }
    }
    for (size_t li = 0; li < ly.lines.size(); li++) {
        const Line& L = ly.lines[li];
        if (L.inst || L.text.empty()) continue;
        lines++; if (L.rep > 0) rep++;
        if (t.sample.size() < 200) t.sample += L.text + L" ";
        bool lineHasCjk = false;
        for (wchar_t c : L.text) {
            if (c >= 0x400 && c <= 0x4FF) cyr++;
            else if (IsCJKChar(c)) { cjk++; lineHasCjk = true; }
            else if (c >= 0x590 && c <= 0x6FF) arab++;
            else if (IsUniAlpha(c) && c < 0x250) latin++;
            if (c == L'!') bangs++;
        }
        // Scan CJK keywords directly as substrings on raw line text (tokenisation chunks CJK into pairs)
        if (lineHasCjk) {
            if (L.text.find(L"雪") != std::wstring::npos || L.text.find(L"冬") != std::wstring::npos) winterHits++;
            if (L.text.find(L"夏") != std::wstring::npos) sunHits++;
            for (auto& [k, f] : lexCjk) {
                size_t p = 0;
                while ((p = L.text.find(k, p)) != std::wstring::npos) { t.*f += 1.0f; p += k.size(); }
            }
        }
        auto toks = L.words.empty() ? lyrics::Tokenize(L.text) : std::vector<std::wstring>{};
        if (!L.words.empty()) for (auto& w : L.words) toks.push_back(w.text);
        for (auto& w : toks) {
            words++;
            int up = 0, al = 0;
            for (wchar_t c : w) if (IsUniAlpha(c)) { al++; if (IsUniUpper(c)) up++; }
            if (al >= 2 && up == al) caps++;
            std::wstring c = Clean(w);
            if (deWords.count(c)) de++;
            if (profane.count(c)) prof++;
            if (winterW.count(c)) winterHits++;
            if (sunW.count(c)) sunHits++;
            for (auto& [k, f] : lexWord) if (MatchesLex(c, k)) { t.*f += 1.0f; break; }
        }
        // Use word span ONLY when words actually have real timestamps; otherwise use real inter-line duration!
        bool hasRealWordSpan = L.words.size() >= 2 && L.words.front().timed && L.words.back().timed && L.words.back().t > L.words.front().t;
        if (hasRealWordSpan) {
            sung += std::clamp(L.words.back().t - L.words.front().t + 0.35, 0.4, 8.0);
        } else {
            double nextT = L.t + 3.5;
            for (size_t nj = li + 1; nj < ly.lines.size(); nj++) { nextT = ly.lines[nj].t; break; }
            double span = nextT > L.t ? std::clamp(nextT - L.t, 0.8, 7.5) : std::max(1.2, 0.45 * toks.size());
            sung += span;
        }
    }
    if (!lines) return t;
    int sc = std::max({latin, cyr, cjk, arab});
    t.script = sc == 0 ? 0 : sc == cyr ? 1 : sc == cjk ? 2 : sc == arab ? 3 : 0;
    t.lang = de > words * 0.04f ? 1 : 0;
    t.density = words / (float)std::max(1.0, sung);
    t.lineLen = words / (float)lines; t.repetition = rep / (float)lines;
    t.shout = C01(caps / (float)std::max(1, words) * 3 + bangs / (float)lines);
    t.profanity = C01(prof / (float)std::max(1, words) * 20);
    // theme scores: hits per 100 words, saturating
    for (auto& l : Lexicon()) t.*(l.field) = C01(t.*(l.field) / std::max(1.0f, words / 100.0f) / 3.5f);
    t.winter = C01(winterHits / std::max(1.0f, words / 100.0f) / 1.5f);
    t.sunny = C01(sunHits / std::max(1.0f, words / 100.0f) / 2.0f);
    return t;
}

void Listen(Audio& a, const MusicState& m, float dt) {
    if (m.silence > 0.8f || dt <= 0) return;
    float k = std::min(1.0f, dt / std::max(0.5f, a.seconds + dt));
    a.energy += (m.total - a.energy) * k; a.peak = std::max(a.peak * (1 - dt * 0.02f), m.total);
    a.bass += (m.low - a.bass) * k; a.bright += (m.high - a.bright) * k; a.dist += (m.distortion - a.dist) * k; a.vocal += (m.vocal - a.vocal) * k;
    a.perc += ((m.kick > 0.5f ? 1.0f : 0.0f) * 4 - a.perc) * k * 0.5f;
    if (m.bpm > 0) a.bpm = m.bpm;
    a.seconds += dt;
}

Decision Direct(const Art& art, const Text& tx, const Audio& au, const std::wstring& artist, const std::wstring& title, int forced, float variety) {
    Decision d; d.seed = Hash(Clean(artist) + L"|" + Clean(title));
    uint32_t rs = d.seed;
    // features 0..1; audio only counts once it has heard a couple of seconds
    float haveAudio = C01((au.seconds - 1.0f) / 3.0f);
    float dens = C01((tx.density - 0.7f) / 2.5f);
    float textEnergy = C01(0.22f + dens * 0.45f + tx.shout * 0.35f + tx.party * 0.2f + tx.violence * 0.2f - tx.dream * 0.15f);
    float energy = haveAudio * au.energy + (1 - haveAudio) * textEnergy;
    float tempo = au.bpm > 0 ? C01((au.bpm - 70) / 100) : C01((tx.density - 0.7f) / 2.6f);
    // Cap art weight subtly (0.82) so album cover vibes steer the direction without drowning out clear lyrics/audio
    float A = art.valid ? 0.82f : 0.0f;
    float sat = A * C01(art.sat * 1.45f), lum = art.valid ? art.lum : 0.5f;
    float warm = A * C01(art.warm * 1.6f + 0.5f), cool = A * (1 - C01(art.warm * 1.6f + 0.5f));
    float contrast = A * C01(art.contrast), flat = A * art.flat, hues = A * C01((art.hues - 1) / 4);
    float dark = A * (1 - art.lum), soft = A * (1 - C01(art.contrast));
    float dist = haveAudio * au.dist, perc = haveAudio * C01(au.perc);
    float bass = haveAudio * C01(au.bass * 1.4f), bright = haveAudio * C01(au.bright * 1.5f), vocal = haveAudio * C01(au.vocal * 1.4f);
    float slow = 1 - tempo, calm = 1 - energy;
    struct S { float v; std::string why; };
    auto why = [](std::initializer_list<std::pair<float, const char*>> parts) {
        std::vector<std::pair<float, const char*>> v(parts); std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first > b.first; });
        std::string s; for (size_t i = 0; i < v.size() && i < 3; i++) if (v[i].first > 0.15f) { if (!s.empty()) s += ", "; s += v[i].second; }
        return s;
    };
    std::vector<S> sc;
    auto add = [&](std::initializer_list<std::pair<float, const char*>> parts) { float v = 0; for (auto& p : parts) v += p.first; sc.push_back({v, why(parts)}); };
    // 0 Neon Night: nocturnal/urban energy, saturated dark art, driving bass
    add({{0.45f * energy, "energetic"}, {0.75f * tx.night, "night words"}, {0.50f * tx.city, "city words"}, {0.55f * sat * dark, "saturated dark art"}, {0.25f * bass, "deep bass"}});
    // 1 Editorial: calm, sparse, lyrical love/loss, strong vocal focus
    add({{0.65f * calm, "calm"}, {0.55f * (1 - dens), "sparse"}, {0.80f * tx.love, "love words"}, {0.65f * tx.loss, "loss words"}, {0.35f * (A - sat) * warm, "muted warm art"}, {0.25f * vocal, "vocal-led"}});
    // 2 Brutalist: dense rapid flow, shouted/explicit, street/hard bass
    add({{0.85f * dens, "dense"}, {0.75f * tx.shout, "shouted caps"}, {0.65f * (tx.violence + tx.money), "street words"}, {0.45f * contrast * (A - sat), "hard grey art"}, {0.35f * tx.profanity, "explicit"}, {0.25f * bass * perc, "heavy beat"}});
    // 3 Cold Minimal: icy palette/words, restrained & sparse
    add({{0.60f * cool, "cold art"}, {0.35f * A * (1 - sat), "desaturated"}, {0.95f * tx.cold, "cold words"}, {0.35f * (1 - tx.shout) * calm, "restrained"}});
    // 4 Warm Analogue: warm photo art, organic love/nature, mid-tempo groove
    add({{0.75f * warm * (1 - flat), "warm photographic art"}, {0.45f * tx.love, "love words"}, {0.40f * tx.nature, "nature words"}, {0.35f * (1 - std::fabs(tempo - 0.45f) * 2), "mid tempo"}});
    // 5 Dream: soft/ethereal, dreamy lyrics, calm & sustained (never fast aggressive songs!)
    add({{0.60f * soft, "soft low-contrast art"}, {0.40f * A * lum * (1 - sat * 0.5f), "pale art"}, {0.95f * tx.dream, "dreamy words"}, {0.45f * calm * (1 - perc * 0.7f), "sustained calm"}});
    // 6 Hyper: high tempo + energy + colourful/party/bright
    add({{0.70f * tempo * energy, "fast and loud"}, {0.70f * sat * hues, "loud multi-colour art"}, {0.65f * tx.party, "party words"}, {0.30f * flat, "graphic art"}, {0.30f * tx.shout, "shouting"}, {0.25f * bright, "bright synths"}});
    // 7 Terminal: explicit machine/tech language + stark graphic dark art
    add({{1.35f * tx.tech, "machine words"}, {0.35f * flat * dark, "dark graphic art"}, {0.25f * perc, "programmed beat"}, {0.15f * A * (1 - hues), "monochrome"}});
    // 8 Handwritten: acoustic/un-distorted, nature/faith, intimate slow delivery
    add({{0.55f * (1 - dist) * calm, "intimate"}, {0.85f * (tx.nature + tx.faith), "nature and faith words"}, {0.30f * warm * (1 - flat), "warm photo art"}, {0.30f * slow, "slow"}, {0.20f * vocal, "vocal-led"}});
    // 9 Mono Punk: distorted/aggressive/stark/fast
    add({{0.70f * dist, "distorted"}, {0.45f * (A - sat) * contrast, "stark art"}, {0.45f * energy * tempo, "fast and loud"}, {0.50f * tx.cold * tempo, "cold and driving"}, {0.45f * tx.loss * energy, "angry"}, {0.55f * tempo * cool * (1 - hues * 0.5f), "fast with cold art"}});
    // 10 Sunset Pop: warm saturated, catchy repetition, party/love/summer
    add({{0.65f * warm * sat, "warm saturated art"}, {0.50f * tx.party, "party words"}, {0.40f * tx.love, "love words"}, {0.50f * tx.heat, "summer words"}, {0.30f * tx.repetition, "catchy hook"}, {0.25f * (1 - std::fabs(tempo - 0.55f) * 2), "dance tempo"}});
    // 11 Velvet: nocturnal romance, deep rich art, smooth un-shouted delivery
    add({{0.55f * tx.love, "love words"}, {0.45f * tx.night, "night words"}, {0.50f * dark * sat * (1 - flat), "deep rich art"}, {0.35f * (1 - tx.shout) * (1 - dens), "smooth"}, {0.25f * bass * calm, "warm low end"}});
    // 12 Fogged Glass: misty/rainy/intimate window mood, soft melancholic or dreamy acoustic ballads
    add({{0.65f * tx.loss, "melancholic words"}, {0.55f * tx.cold, "cool misty words"}, {0.45f * tx.nature, "rain and nature"}, {0.40f * calm * slow, "quiet slow pace"}, {0.35f * soft * cool, "soft cool art"}});

    // Variety explores ONLY among top-band fits (>= 65% of best score), never picking a wildly inappropriate theme
    float maxFit = -1e9f;
    for (auto& s : sc) maxFit = std::max(maxFit, s.v);
    float band = std::max(0.0f, maxFit * 0.65f);
    int best = 0; float bv = -1e9f;
    for (size_t i = 0; i < sc.size(); i++) {
        float jitter = (sc[i].v >= band) ? variety * 0.40f * Rand(rs) : 0.0f;
        float v = sc[i].v + jitter;
        if (v > bv) { bv = v; best = (int)i; }
    }
    d.dir = forced > 0 ? std::min(forced - 1, Count() - 1) : best;
    const Dir& D = Dirs()[d.dir];
    d.st = D.st;
    // variation inside the direction
    uint32_t vs = d.seed ^ 0x9E3779B9u;
    if (!D.heroAlt.empty()) d.st.hero = D.heroAlt[(size_t)(Rand(vs) * D.heroAlt.size()) % D.heroAlt.size()];
    if (!D.verseAlt.empty()) d.st.enterVerse = D.verseAlt[(size_t)(Rand(vs) * D.verseAlt.size()) % D.verseAlt.size()];
    d.st.camAmt *= 0.85f + 0.3f * Rand(vs);
    d.st.glow *= 0.9f + 0.2f * Rand(vs);
    // scripts the faces lack fall back to faces of the same character that have them (CJK to a gothic family)
    if (!tx.sample.empty()) {
        auto fix = [&](Face& f, std::initializer_list<Face> alts) {
            if (g_text.Covers(f, tx.sample)) return;
            for (Face a : alts) if (g_text.Covers(a, tx.sample)) { f = a; return; }
        };
        bool cjk = tx.script == 2;
        fix(d.st.hero, cjk ? std::initializer_list<Face>{Face::CJK} : std::initializer_list<Face>{Face::Black, Face::Tall, Face::SansBlack, Face::GeoBlack, Face::CJK});
        fix(d.st.chorus, cjk ? std::initializer_list<Face>{Face::CJK} : std::initializer_list<Face>{Face::Black, Face::Tall, Face::SansBlack, Face::CJK});
        fix(d.st.support, {Face::Light, Face::GeoLight, Face::MonoLight, Face::CJKLight});
        fix(d.st.thin, {Face::SansThin, Face::GeoLight, Face::TallLight, Face::CJKLight});
        fix(d.st.soft, cjk ? std::initializer_list<Face>{Face::CJKLight} : std::initializer_list<Face>{Face::SerifItal, Face::SansThin, Face::CJKLight});
    }
    char buf[600];
    snprintf(buf, sizeof buf, "%s%s (fit %.2f: %s) | energy %.2f tempo %.2f density %.1f w/s, art lum %.2f sat %.2f warm %.2f contrast %.2f flat %.2f hues %.0f, script %d lang %d%s",
             forced > 0 ? "chosen by hand: " : "", D.st.name, sc[d.dir].v, sc[d.dir].why.c_str(), energy, tempo, tx.density, lum, sat, warm, contrast, flat, art.hues, tx.script, tx.lang,
             haveAudio < 0.5f ? ", audio not heard yet" : "");
    d.why = buf;
    return d;
}
}
