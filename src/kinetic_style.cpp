// The song director (see kinetic_style.h). Directions are written as coherent bundles, the profile scores how well
// each fits the song, and a seed from artist + title varies the winner within its own bounds (pairing, palette
// treatment, motion subset, camera amount), so outcomes are many but each one is designed.
#include "kinetic_style.h"
#include <cwctype>
#include <algorithm>
#include <cmath>
#include <set>

namespace kstyle {
namespace {

uint32_t Hash(const std::wstring& s) { uint32_t h = 2166136261u; for (wchar_t c : s) { h ^= (uint32_t)towlower(c); h *= 16777619u; } return h; }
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
    { Style s; s.name = "Neon Night";
      s.hero = Face::Heavy; s.chorus = Face::Black; s.support = Face::Light; s.thin = Face::Thin; s.soft = Face::Serif;
      s.pal = PalDuo; s.sat = 1.05f; s.hot = 1.1f; s.sweep = SwGlow; s.cam = CamPunch; s.glow = 1.1f;
      add(s, {Face::Heavy, Face::Cond, Face::Impact}, {ERise, EDrop}); }
    { Style s; s.name = "Editorial";
      s.hero = Face::SerifBlack; s.chorus = Face::SerifItal; s.support = Face::Light; s.thin = Face::SansThin; s.soft = Face::SerifItal;
      s.outlineUnlit = false; s.pal = PalWarm; s.sat = 0.55f; s.hot = 0.8f;
      s.enterVerse = EFade; s.enterSupport = EFade; s.enterHero = EFade; s.enterBridge = ETrack; s.dropGlitch = false;
      s.sweep = SwBleed; s.spring = 0.7f; s.blur = 0.6f; s.cam = CamDrift; s.camAmt = 0.6f;
      float w[7] = {1.3f, 0.15f, 1, 0.3f, 0, 1.2f, 0.8f}; std::copy(w, w + 7, s.w);
      s.align = AlLeft; s.size = 0.9f; s.chorusSize = 0.88f; s.glow = 0.35f; s.threshold = 1.2f; s.chroma = 0; s.grain = 0.008f; s.shadow = 0.55f; s.echoes = false;
      add(s, {Face::SerifBlack, Face::SerifItal}, {EFade, ERise}); }
    { Style s; s.name = "Brutalist";
      s.hero = Face::Impact; s.chorus = Face::Black; s.support = Face::MonoLight; s.thin = Face::MonoLight; s.soft = Face::MonoBold;
      s.outlineUnlit = false; s.pal = PalRed; s.sat = 1; s.hot = 1.2f;
      s.enterVerse = EDrop; s.enterSupport = EDrop; s.enterHero = ESlam; s.enterBridge = ERise;
      s.sweep = SwWipe; s.spring = 1.4f; s.blur = 0.6f; s.cam = CamWhip;
      float w[7] = {0.8f, 1.4f, 0.6f, 0.8f, 1.3f, 0.3f, 1}; std::copy(w, w + 7, s.w);
      s.align = AlLeft; s.size = 1.12f; s.chorusSize = 1.1f; s.glow = 0.4f; s.threshold = 1.3f; s.chroma = 0.4f; s.grain = 0.03f; s.shadow = 0.6f;
      s.echoes = false; s.labels = false; s.counter = true; s.brackets = true;
      add(s, {Face::Impact, Face::Black, Face::Tall}, {EDrop, ESlam}); }
    { Style s; s.name = "Cold Minimal";
      s.hero = Face::SansThin; s.chorus = Face::SansBlack; s.support = Face::Light; s.thin = Face::SansThin; s.soft = Face::SansThin;
      s.outlineUnlit = false; s.pal = PalCold; s.sat = 0.5f; s.hot = 0.8f;
      s.enterVerse = EFade; s.enterSupport = EFade; s.enterHero = EFade; s.enterBridge = EFade; s.dropGlitch = false;
      s.sweep = SwWipe; s.spring = 0.8f; s.blur = 0.5f; s.cam = CamLocked; s.camAmt = 0.4f;
      float w[7] = {1.3f, 0.4f, 1, 0.3f, 0, 0.8f, 1}; std::copy(w, w + 7, s.w);
      s.align = AlCentre; s.size = 0.85f; s.glow = 0.45f; s.threshold = 1.1f; s.chroma = 0; s.grain = 0; s.shadow = 0.45f; s.echoes = false; s.labels = false;
      add(s, {Face::SansThin, Face::GeoLight}, {EFade, ETrack}); }
    { Style s; s.name = "Warm Analogue";
      s.hero = Face::Slab; s.chorus = Face::Slab; s.support = Face::GeoLight; s.thin = Face::TallLight; s.soft = Face::SerifItal;
      s.outlineUnlit = false; s.pal = PalWarm; s.sat = 0.85f; s.hot = 0.9f;
      s.enterVerse = ERise; s.enterSupport = ERise; s.enterHero = EFade; s.enterBridge = ETrack; s.dropGlitch = false;
      s.sweep = SwPop; s.spring = 0.9f; s.cam = CamHandheld; s.camAmt = 0.7f;
      float w[7] = {1, 0.5f, 1.3f, 0.7f, 0.2f, 0.8f, 1}; std::copy(w, w + 7, s.w);
      s.glow = 0.7f; s.chroma = 0.25f; s.grain = 0.04f; s.echoes = false;
      add(s, {Face::Slab, Face::SerifBlack}, {ERise, EFade}); }
    { Style s; s.name = "Dream";
      s.hero = Face::GeoLight; s.chorus = Face::SerifItal; s.support = Face::GeoLight; s.thin = Face::GeoLight; s.soft = Face::SerifItal;
      s.supportMode = 1; s.outlineUnlit = false; s.pal = PalPastel; s.sat = 0.6f; s.hot = 1.0f;
      s.enterVerse = ETrack; s.enterSupport = ETrack; s.enterHero = EFade; s.enterBridge = ETrack; s.dropGlitch = false;
      s.sweep = SwBleed; s.spring = 0.6f; s.blur = 1.2f; s.cam = CamDrift; s.camAmt = 0.8f;
      float w[7] = {1, 0.2f, 0.8f, 0.3f, 0, 1.7f, 1}; std::copy(w, w + 7, s.w);
      s.align = AlCentre; s.size = 0.95f; s.glow = 1.4f; s.threshold = 0.8f; s.chroma = 0.2f; s.grain = 0.01f; s.shadow = 0.3f;
      add(s, {Face::GeoLight, Face::SerifItal}, {ETrack, EFade}); }
    { Style s; s.name = "Hyper";
      s.hero = Face::Wide; s.chorus = Face::Wide; s.support = Face::MonoBold; s.thin = Face::MonoLight; s.soft = Face::Wide;
      s.pal = PalDuo; s.sat = 1.3f; s.hot = 1.4f;
      s.enterVerse = EDrop; s.enterSupport = EGlitch; s.enterHero = ESlam; s.enterBridge = EDrop;
      s.sweep = SwPop; s.spring = 1.5f; s.blur = 1.2f; s.cam = CamPunch; s.camAmt = 1.3f;
      float w[7] = {0.6f, 1.2f, 0.8f, 1.2f, 1.2f, 0.2f, 1}; std::copy(w, w + 7, s.w);
      s.align = AlLoose; s.tilt = 4; s.glow = 1.3f; s.chroma = 1.6f; s.grain = 0.015f; s.brackets = true;
      add(s, {Face::Wide, Face::GeoBlack}, {EDrop, EGlitch}); }
    { Style s; s.name = "Terminal";
      s.hero = Face::MonoBold; s.chorus = Face::MonoBold; s.support = Face::MonoLight; s.thin = Face::MonoLight; s.soft = Face::MonoLight;
      s.outlineUnlit = false; s.pal = PalPhosphor; s.sat = 0.9f; s.hot = 1.0f;
      s.enterVerse = EFade; s.enterSupport = EFade; s.enterHero = EFade; s.enterBridge = EFade; s.dropGlitch = true;
      s.sweep = SwType; s.cam = CamLocked; s.camAmt = 0.5f;
      float w[7] = {1.4f, 0.3f, 0.6f, 0.3f, 0, 0.6f, 1.2f}; std::copy(w, w + 7, s.w);
      s.align = AlLeft; s.size = 0.8f; s.glow = 0.9f; s.threshold = 0.9f; s.chroma = 0.3f; s.grain = 0.02f; s.scan = 0.6f;
      s.echoes = false; s.counter = true; s.brackets = true;
      add(s, {Face::MonoBold}, {EFade}); }
    { Style s; s.name = "Handwritten";
      s.hero = Face::Script; s.chorus = Face::Script; s.support = Face::Type; s.thin = Face::Type; s.soft = Face::Script;
      s.outlineUnlit = false; s.pal = PalWarm; s.sat = 0.6f; s.hot = 0.8f;
      s.enterVerse = ERise; s.enterSupport = ERise; s.enterHero = EFade; s.enterBridge = ETrack; s.dropGlitch = false;
      s.sweep = SwBleed; s.spring = 0.8f; s.cam = CamHandheld; s.camAmt = 0.6f;
      float w[7] = {1.2f, 0.2f, 1.3f, 0.4f, 0, 1, 1}; std::copy(w, w + 7, s.w);
      s.align = AlLoose; s.tilt = 3; s.glow = 0.4f; s.chroma = 0; s.grain = 0.02f; s.shadow = 0.55f; s.echoes = false; s.labels = false;
      add(s, {Face::Script}, {ERise, EFade}); }
    { Style s; s.name = "Mono Punk";
      s.hero = Face::Tall; s.chorus = Face::Tall; s.support = Face::TallLight; s.thin = Face::TallLight; s.soft = Face::MonoLight;
      s.supportMode = 2; s.pal = PalMono; s.sat = 0; s.hot = 1.2f;
      s.enterVerse = EGlitch; s.enterSupport = ERise; s.enterHero = ESlam; s.enterBridge = ERise;
      s.sweep = SwFlicker; s.spring = 1.3f; s.blur = 0.7f; s.cam = CamWhip; s.camAmt = 1.1f;
      float w[7] = {0.8f, 1.2f, 0.6f, 0.8f, 1.4f, 0.3f, 1}; std::copy(w, w + 7, s.w);
      s.glow = 0.6f; s.threshold = 1.1f; s.chroma = 0.6f; s.grain = 0.035f; s.echoes = false; s.counter = true;
      add(s, {Face::Tall, Face::Cond}, {EGlitch, ERise}); }
    { Style s; s.name = "Sunset Pop";
      s.hero = Face::GeoBlack; s.chorus = Face::GeoBlack; s.support = Face::GeoLight; s.thin = Face::GeoLight; s.soft = Face::SerifItal;
      s.outlineUnlit = false; s.pal = PalSunset; s.sat = 1.1f; s.hot = 1.15f;
      s.sweep = SwPop; s.spring = 1.2f; s.cam = CamPunch;
      float w[7] = {1, 0.8f, 1.3f, 1, 0.3f, 0.6f, 1}; std::copy(w, w + 7, s.w);
      s.glow = 1.0f; s.chroma = 0.5f; s.dropGlitch = false;
      add(s, {Face::GeoBlack, Face::SansBlack}, {ERise, EDrop}); }
    { Style s; s.name = "Velvet";
      s.hero = Face::SerifBlack; s.chorus = Face::SerifBlack; s.support = Face::Light; s.thin = Face::SansThin; s.soft = Face::SerifItal;
      s.supportMode = 1; s.outlineUnlit = false; s.pal = PalDeep; s.sat = 0.85f; s.hot = 1.1f;
      s.enterVerse = EFade; s.enterSupport = ERise; s.enterHero = EFade; s.enterBridge = ETrack; s.dropGlitch = false;
      s.sweep = SwGlow; s.spring = 0.8f; s.cam = CamDrift; s.camAmt = 0.7f;
      float w[7] = {1.2f, 0.4f, 1.3f, 0.5f, 0.2f, 1.2f, 1}; std::copy(w, w + 7, s.w);
      s.align = AlCentre; s.glow = 1.2f; s.threshold = 0.9f; s.chroma = 0.2f; s.grain = 0.015f; s.labels = false;
      add(s, {Face::SerifBlack, Face::SerifItal}, {EFade, ERise}); }
    return d;
}
const std::vector<Dir>& Dirs() { static std::vector<Dir> d = MakeDirs(); return d; }

// small theme lexicon, English and German (plus a few Russian and Japanese words for the demo set)
struct Lex { float Text::* field; std::vector<const wchar_t*> words; };
const std::vector<Lex>& Lexicon() {
    static std::vector<Lex> l = {
        {&Text::love, {L"love", L"heart", L"kiss", L"baby", L"darling", L"hold", L"lover", L"together", L"promise", L"liebe", L"herz", L"kuss", L"zusammen", L"schatz", L"dich", L"恋", L"愛", L"любовь"}},
        {&Text::loss, {L"lost", L"gone", L"alone", L"miss", L"goodbye", L"cry", L"tears", L"empty", L"broken", L"lose", L"verloren", L"allein", L"weinen", L"tränen", L"leer", L"vorbei", L"пустом", L"молчим"}},
        {&Text::night, {L"night", L"dark", L"darkness", L"moon", L"midnight", L"stars", L"neon", L"electric", L"lights", L"glass", L"nacht", L"dunkel", L"dunkelheit", L"mond", L"sterne", L"neonlicht", L"ночь", L"полночь", L"тьме", L"夜", L"星"}},
        {&Text::city, {L"city", L"street", L"streetlights", L"lights", L"block", L"train", L"highway", L"stadt", L"straße", L"zug", L"gleise", L"bahnhof", L"город", L"бетонные", L"街", L"シティライト"}},
        {&Text::money, {L"money", L"cash", L"paper", L"rich", L"diamonds", L"gold", L"geld", L"деньги"}},
        {&Text::violence, {L"gun", L"blood", L"fight", L"kill", L"war", L"smoke", L"pressure", L"sirens", L"waffe", L"blut", L"krieg", L"concrete"}},
        {&Text::faith, {L"lord", L"god", L"pray", L"prayer", L"heaven", L"soul", L"gott", L"beten", L"himmel", L"seele"}},
        {&Text::party, {L"dance", L"party", L"tonight", L"club", L"rush", L"sugar", L"glitter", L"pop", L"tanz", L"tanzen", L"танцуй", L"踊ろう", L"go"}},
        {&Text::nature, {L"river", L"rain", L"sea", L"tree", L"pine", L"fields", L"wheat", L"wildflowers", L"garden", L"roses", L"road", L"fluss", L"wald", L"meer", L"regen", L"feld", L"海"}},
        {&Text::cold, {L"cold", L"winter", L"ice", L"snow", L"frozen", L"kalt", L"eis", L"schnee", L"холодный", L"зимы", L"лёд", L"ветер"}},
        {&Text::heat, {L"fire", L"burn", L"burning", L"summer", L"sun", L"heat", L"feuer", L"sommer", L"sonne", L"огне", L"夏", L"サマーナイト"}},
        {&Text::dream, {L"dream", L"dreaming", L"float", L"floating", L"haze", L"sleep", L"drift", L"feathers", L"static", L"traum", L"schweben", L"skies"}},
        {&Text::tech, {L"signal", L"code", L"system", L"data", L"packet", L"booting", L"compile", L"error", L"access", L"connection", L"sync", L"loading", L"override", L"digital", L"online", L"pixel", L"memory", L"zeros", L"ones"}},
    };
    return l;
}
std::wstring Clean(const std::wstring& w) { std::wstring s; for (wchar_t c : w) if (iswalnum(c) || c > 0x2E80) s += (wchar_t)towlower(c); return s; }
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
    if (tot > 0.5f) { a.h1 = (b1 + 0.5f) / 24; a.s1 = std::min(1.0f, satB[b1] / bins[b1] * 1.1f); a.h2 = b2 >= 0 ? (b2 + 0.5f) / 24 : a.h1 + 0.42f; }
    else { a.h1 = 0.93f; a.s1 = 0.3f; a.h2 = 0.55f; }
    return a;
}

Text AnalyzeLyrics(const Lyrics& ly) {
    Text t; t.timing = ly.estimated ? 2 : ly.wordSynced ? 0 : 1;
    int words = 0, caps = 0, bangs = 0, lines = 0, rep = 0, cyr = 0, cjk = 0, arab = 0, latin = 0, de = 0, prof = 0; double sung = 0;
    static const std::set<std::wstring> deWords = {L"ich", L"und", L"nicht", L"die", L"der", L"das", L"du", L"mein", L"dein", L"ist", L"bin", L"mich", L"dich", L"wir", L"ein", L"eine", L"zu", L"bis"};
    static const std::set<std::wstring> profane = {L"fuck", L"fucking", L"shit", L"bitch", L"damn", L"scheiße", L"scheisse", L"fick"};
    std::vector<std::pair<std::wstring, float Text::*>> lex;
    for (auto& l : Lexicon()) for (auto* w : l.words) lex.push_back({w, l.field});
    for (auto& L : ly.lines) {
        if (L.inst || L.text.empty()) continue;
        lines++; if (L.rep > 0) rep++;
        if (t.sample.size() < 200) t.sample += L.text + L" ";
        for (wchar_t c : L.text) {
            if (c >= 0x400 && c <= 0x4FF) cyr++; else if ((c >= 0x3040 && c <= 0x30FF) || (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7AF)) cjk++;
            else if ((c >= 0x590 && c <= 0x6FF)) arab++; else if (iswalpha(c) && c < 0x250) latin++;
            if (c == L'!') bangs++;
        }
        auto toks = L.words.empty() ? lyrics::Tokenize(L.text) : std::vector<std::wstring>{};
        if (!L.words.empty()) for (auto& w : L.words) toks.push_back(w.text);
        for (auto& w : toks) {
            words++;
            int up = 0, al = 0; for (wchar_t c : w) if (iswalpha(c)) { al++; if (iswupper(c)) up++; }
            if (al >= 2 && up == al) caps++;
            std::wstring c = Clean(w);
            if (deWords.count(c)) de++;
            if (profane.count(c)) prof++;
            for (auto& [k, f] : lex) if (c == k || (c.size() > 3 && c.find(k) == 0 && std::wstring(k).size() >= 4)) { t.*f += 1; break; }
        }
        if (L.words.size() >= 2) sung += std::max(0.4, L.words.back().t - L.words.front().t + 0.35);
        else sung += 0.35 * std::max<size_t>(1, toks.size());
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
    for (auto& l : Lexicon()) t.*(l.field) = C01(t.*(l.field) / std::max(1.0f, words / 100.0f) / 4.0f);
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
    Decision d; d.seed = Hash(artist + L"|" + title);
    uint32_t rs = d.seed;
    // features 0..1; audio only counts once it has heard a couple of seconds
    float haveAudio = C01((au.seconds - 1.0f) / 3.0f);
    float energy = haveAudio * au.energy + (1 - haveAudio) * C01(0.3f + tx.density * 0.15f + tx.shout * 0.3f);
    float tempo = au.bpm > 0 ? C01((au.bpm - 70) / 100) : C01((tx.density - 0.8f) / 2.5f);
    float dens = C01((tx.density - 0.8f) / 2.6f);
    // without a cover every art term is zero, so a missing cover never votes for anything
    float A = art.valid ? 1.0f : 0.0f;
    float sat = A * C01(art.sat * 1.6f), lum = art.valid ? art.lum : 0.5f, warm = A * C01(art.warm * 2 + 0.5f), cool = A * (1 - C01(art.warm * 2 + 0.5f));
    float contrast = A * C01(art.contrast), flat = A * art.flat, hues = A * C01((art.hues - 1) / 4), dark = A * (1 - art.lum), soft = A * (1 - C01(art.contrast));
    float dist = haveAudio * au.dist, perc = haveAudio * C01(au.perc);
    float slow = 1 - tempo;
    struct S { float v; std::string why; };
    auto why = [](std::initializer_list<std::pair<float, const char*>> parts) {
        std::vector<std::pair<float, const char*>> v(parts); std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first > b.first; });
        std::string s; for (size_t i = 0; i < v.size() && i < 3; i++) if (v[i].first > 0.15f) { if (!s.empty()) s += ", "; s += v[i].second; }
        return s;
    };
    std::vector<S> sc;
    auto add = [&](std::initializer_list<std::pair<float, const char*>> parts) { float v = 0; for (auto& p : parts) v += p.first; sc.push_back({v, why(parts)}); };
    add({{0.5f * energy, "energetic"}, {0.7f * tx.night, "night words"}, {0.4f * tx.city, "city words"}, {0.6f * sat * dark, "saturated dark art"}, {0.2f, "default"}});                         // Neon Night
    add({{0.8f * (1 - energy) * haveAudio, "calm"}, {0.6f * (1 - dens), "sparse"}, {0.8f * tx.love, "love words"}, {0.6f * tx.loss, "loss words"}, {0.4f * (A - sat) * warm, "muted warm art"}});            // Editorial
    add({{0.8f * dens, "dense"}, {0.7f * tx.shout, "shouted caps"}, {0.6f * (tx.violence + tx.money), "street words"}, {0.5f * contrast * (A - sat), "hard grey art"}, {0.3f * tx.profanity, "explicit"}}); // Brutalist
    add({{0.7f * cool, "cold art"}, {0.4f * A * (1 - sat), "desaturated"}, {0.9f * tx.cold, "cold words"}, {0.2f * (1 - tx.shout), "restrained"}});                                               // Cold Minimal
    add({{0.8f * warm * (1 - flat), "warm photographic art"}, {0.4f * tx.love, "love words"}, {0.3f * tx.nature, "nature words"}, {0.3f * haveAudio * (1 - std::fabs(tempo - 0.45f) * 2), "mid tempo"}});      // Warm Analogue
    add({{0.7f * soft, "soft low-contrast art"}, {0.5f * A * lum * (1 - sat * 0.5f), "pale art"}, {0.9f * tx.dream, "dreamy words"}, {0.4f * (1 - perc) * haveAudio, "sustained sound"}});     // Dream
    add({{0.7f * tempo, "fast"}, {0.8f * sat * hues, "loud multi-colour art"}, {0.6f * tx.party, "party words"}, {0.3f * flat, "graphic art"}, {0.3f * tx.shout, "shouting"}});                    // Hyper
    add({{1.3f * tx.tech, "machine words"}, {0.4f * flat * dark, "dark graphic art"}, {0.2f * perc, "programmed beat"}, {0.2f * A * (1 - hues), "one colour"}});                                    // Terminal
    add({{0.5f * (1 - dist) * (1 - energy) * haveAudio, "acoustic"}, {0.8f * (tx.nature + tx.faith), "nature and faith words"}, {0.3f * warm * (1 - flat), "warm photo art"}, {0.2f * slow, "slow"}});        // Handwritten
    add({{0.6f * dist, "distorted"}, {0.5f * (A - sat) * contrast, "stark art"}, {0.4f * energy * tempo, "fast and loud"}, {0.5f * tx.cold * tempo, "cold and driving"}, {0.4f * tx.loss * energy, "angry"}, {0.7f * tempo * cool * (1 - hues * 0.5f), "fast with cold art"}}); // Mono Punk
    add({{0.7f * warm * sat, "warm saturated art"}, {0.5f * tx.party, "party words"}, {0.4f * tx.love, "love words"}, {0.4f * tx.heat, "summer words"}, {0.3f * haveAudio * (1 - std::fabs(tempo - 0.5f) * 2), "dance tempo"}}); // Sunset Pop
    add({{0.5f * tx.love, "love words"}, {0.4f * tx.night, "night words"}, {0.5f * dark * sat * (1 - flat), "deep rich art"}, {0.3f * (1 - tx.shout) * (1 - dens), "smooth"}});              // Velvet
    // variety lets the pick stray from the best fit (seeded, so the same song strays the same way)
    int best = 0; float bv = -1e9f;
    for (size_t i = 0; i < sc.size(); i++) { float v = sc[i].v + variety * 0.45f * Rand(rs); if (v > bv) { bv = v; best = (int)i; } }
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
