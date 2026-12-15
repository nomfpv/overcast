// --demo: a built-in song with word-timed lyrics, a simulated clock and a synthetic MusicState, so the kinetic
// lyrics can be rendered and judged deterministically without music playing.
#include "kinetic.h"
#include <map>
#include <algorithm>
#include <cwctype>

namespace kinetic::demo {
namespace {

double kBpm = 120, kBeat = 60.0 / kBpm;
constexpr double kLength = 152;   // the song loops after kLength seconds

// One sung line: start (s), sung span (s), section, text. A trailing '~' on a word holds it longer,
// text in parentheses at the end is an ad-lib. Empty text = instrumental break.
struct Src { double t, span; SectionType sec; int num; const wchar_t* text; };
const Src kSong[] = {
    {0.6, 0, SectionType::Verse, 0, L""},
    {8, 3.2, SectionType::Verse, 1, L"city lights are bleeding through the glass"},
    {12, 3.0, SectionType::Verse, 1, L"every window holds a different past"},
    {16, 3.2, SectionType::Verse, 1, L"I keep your number like a secret flame"},
    {20, 3.4, SectionType::Verse, 1, L"the rain keeps falling and it calls your name~"},
    {24, 1.2, SectionType::Pre, 1, L"hold on~"},
    {26, 1.6, SectionType::Pre, 1, L"hold on to the static"},
    {28, 1.2, SectionType::Pre, 1, L"turn it up~"},
    {30, 1.8, SectionType::Pre, 1, L"until the silence breaks~"},
    {32, 2.6, SectionType::Chorus, 1, L"we are electric~ (electric)"},
    {36, 2.8, SectionType::Chorus, 1, L"burning in the overcast~"},
    {40, 2.4, SectionType::Chorus, 1, L"say it like you mean it"},
    {44, 3.0, SectionType::Chorus, 1, L"light me up and make it last~ (make it last)"},
    {48.5, 0, SectionType::Verse, 0, L""},
    {52, 3.2, SectionType::Verse, 2, L"streetlights humming in a minor key"},
    {56, 3.0, SectionType::Verse, 2, L"shadows dancing where you used to be"},
    {60, 3.2, SectionType::Verse, 2, L"I trace your outline on the frozen pane"},
    {64, 3.4, SectionType::Verse, 2, L"every heartbeat echoes like the rain~"},
    {68, 1.2, SectionType::Pre, 2, L"hold on~"},
    {70, 1.6, SectionType::Pre, 2, L"hold on to the static"},
    {72, 1.2, SectionType::Pre, 2, L"turn it up~"},
    {74, 1.8, SectionType::Pre, 2, L"until the silence breaks~"},
    {76, 2.6, SectionType::Chorus, 2, L"we are electric~ (oh-oh)"},
    {80, 2.8, SectionType::Chorus, 2, L"burning in the overcast~"},
    {84, 2.4, SectionType::Chorus, 2, L"say it like you mean it"},
    {88, 3.0, SectionType::Chorus, 2, L"light me up and make it last~"},
    {92, 0, SectionType::Verse, 0, L""},
    {104, 5.0, SectionType::Bridge, 1, L"and if the sky falls down tonight~"},
    {110, 5.0, SectionType::Bridge, 1, L"I'll catch the pieces in the light~"},
    {116, 1.6, SectionType::Bridge, 1, L"(hold on)"},
    {120, 2.6, SectionType::Chorus, 3, L"we are electric~ (electric)"},
    {124, 2.8, SectionType::Chorus, 3, L"burning in the overcast~"},
    {128, 2.4, SectionType::Chorus, 3, L"say it like you mean it"},
    {132, 3.0, SectionType::Chorus, 3, L"light me up and make it last~"},
    {136, 2.4, SectionType::Chorus, 3, L"make it last~"},
    {140, 0, SectionType::Verse, 0, L""},
};
// energy per section; the final chorus starts with a drop
struct Span { double a, b; float energy; bool kicks4, hats, drop; };
const Span kSpans[] = {
    {0, 8, 0.25f, false, false, false},     {8, 24, 0.38f, false, true, false},   {24, 32, 0.55f, true, true, false},
    {32, 48, 0.85f, true, true, false},     {48, 52, 0.3f, false, false, false},  {52, 68, 0.42f, false, true, false},
    {68, 76, 0.6f, true, true, false},      {76, 92, 0.9f, true, true, false},    {92, 104, 0.5f, true, false, false},
    {104, 120, 0.3f, false, false, false},  {120, 140, 1.0f, true, true, true},   {140, 152, 0.3f, false, false, false},
};

// More demo songs on the same timeline, so the same moments (verse, build, chorus, drop) can be compared across
// very different songs. Each one has its own words (slots map onto kSong), tempo, energy and a synthetic cover.
// Slots: 0-3 verse 1, 4-7 pre-chorus, 8-11 chorus, 12-15 verse 2, 16-17 bridge, 18 bridge ad-lib, 19 last tag.
const int kSlot[] = {-1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, -1, 12, 13, 14, 15, 4, 5, 6, 7, 8, 9, 10, 11, -1, 16, 17, 18, 8, 9, 10, 11, 19, -1};
struct DemoSong { const wchar_t* title; const wchar_t* artist; double bpm; float energy; int art; const wchar_t* lines[20]; };
const DemoSong kSongs[] = {
    {L"Overcast Electric", L"the demo band", 120, 1.0f, 0, {}},
    {L"Glass Cathedral", L"Mara Lune", 70, 0.55f, 1, {
        L"your coat still hangs by the door", L"I leave the hallway light on", L"the kettle sings for no one", L"and I still set two cups~",
        L"stay~", L"stay a little longer", L"the morning~", L"can wait for us~",
        L"I loved you in the quiet~ (quiet)", L"I lost you in the light~", L"hold me like a promise", L"hold me through the night~",
        L"the garden kept your roses", L"the mirror keeps your face", L"I talk to you in winter", L"and the snow forgives the place~",
        L"if love is only borrowed~", L"I'd borrow it again~", L"(stay)", L"through the night~"}},
    {L"CONCRETE", L"Kxng Brick", 142, 1.15f, 2, {
        L"came up from the block where the streetlights never work", L"cold hands counting paper every night until it hurts", L"they said I wouldn't make it now they watching what I do", L"money on my mind and I ain't sharing it with you~",
        L"BACK UP", L"back up off me now", L"NO LOVE~", L"nothing for the clowns~",
        L"CONCRETE~ (yeah)", L"built it from the concrete~", L"TOP FLOOR never coming down", L"STILL STANDING on the concrete~",
        L"sirens in the distance and the city never sleeps", L"every brick I stacked up was a promise I could keep", L"watch the way they move when the money start to talk", L"I was born in the cold and I learned how to walk~",
        L"pressure makes diamonds~", L"pressure made me~", L"(yeah)", L"CONCRETE~"}},
    {L"Pale Static", L"Soft Weather", 96, 0.7f, 3, {
        L"floating under paper skies", L"the radio hums your name", L"we drift through the slow parade", L"dissolving in the haze~",
        L"fade~", L"fade into the static", L"drift~", L"we're drifting out of frame~",
        L"pale static~ (ahh)", L"dreaming in the overcast~", L"soft as falling feathers", L"nothing here will last~",
        L"the ceiling turns to water", L"your voice a distant bell", L"we sleep inside the echo", L"where the quiet swells~",
        L"wake me when the sky turns gold~", L"or never wake at all~", L"(ahh)", L"nothing here will last~"}},
    {L"SUGAR RUSH!!", L"glitterbomb", 165, 1.2f, 4, {
        L"bubblegum heart on a loop loop loop", L"pixel tears and a candy coupe", L"I'm so online I forgot my name", L"turn it up turn it up again~",
        L"GO GO~", L"go go go faster", L"SPIN~", L"spin until we break~",
        L"SUGAR RUSH!! (rush)", L"crash into the glitter~", L"boom boom boom pop", L"never ever stop~",
        L"glitter on the dashboard and a heart-shaped phone", L"party in the cloud and we never go home", L"sparkle sparkle crash and burn", L"it's my turn it's my turn~",
        L"is this real or a dream~", L"I don't care just scream~", L"(rush)", L"never ever stop~"}},
    {L"Nachtzug", L"Neonlicht", 112, 0.9f, 5, {
        L"die Stadt schläft unter Neonlicht", L"ich fahre durch die Nacht zu dir", L"die Lichter ziehen still vorbei", L"und keiner hält mich hier~",
        L"weiter~", L"immer weiter durch die Nacht", L"näher~", L"näher an dein Herz~",
        L"Nachtzug~ (Nachtzug)", L"fahr mich durch die Dunkelheit~", L"Herz aus Licht und Eisen", L"bis ans Ende dieser Zeit~",
        L"die Gleise glänzen nass vom Regen", L"dein Name steht in jedem Fenster", L"die Uhr am Bahnhof bleibt nicht stehen", L"ich bin schon fast bei dir~",
        L"wenn der Morgen kommt~", L"bin ich endlich da~", L"(weiter)", L"bis ans Ende dieser Zeit~"}},
    {L"Полночь", L"Холодный Свет", 152, 1.05f, 6, {
        L"холодный ветер в пустом дворе", L"мы снова молчим до утра", L"бетонные стены и серый рассвет", L"и в окнах ни одного огня~",
        L"беги~", L"беги от этой зимы", L"крик~", L"никто не услышит нас~",
        L"полночь~ (полночь)", L"город спит в огне~", L"холодный свет", L"танцуй со мной во тьме~",
        L"трамвай уходит в последний раз", L"на стенах тени чужих имён", L"мы курим молча у старых ворот", L"и снег ложится на нас~",
        L"всё пройдёт~", L"останется лёд~", L"(беги)", L"танцуй со мной во тьме~"}},
    {L"夜の街", L"Sakura Drive", 118, 0.85f, 7, {
        L"夜の 街に 光る 星", L"君と 歩いた 海の 道", L"ラジオから 流れる 夏の 歌", L"まだ 忘れられない~",
        L"ずっと~", L"ずっと そばに いたい", L"今夜~", L"今夜 だけは~",
        L"夜の 街~ (oh)", L"恋は シティライト~", L"踊ろう 朝まで", L"二人の サマーナイト~",
        L"ネオンの 雨が 降る 夜", L"君の 笑顔 思い出す", L"カセットの 中の 夏", L"巻き戻して~",
        L"時が 止まれば~", L"いいのに~", L"(oh)", L"二人の サマーナイト~"}},
    {L"Dust Road", L"Hollow Pines", 86, 0.6f, 8, {
        L"the river knows my mother's name", L"the wheat bows down before the rain", L"I carved a prayer into the pine", L"and walked the dust road home~",
        L"carry~", L"carry me home", L"Lord~", L"the fields are calling~",
        L"dust road~ (oh)", L"lead me back to the river~", L"under open skies", L"where the wild light shivers~",
        L"my father's hands were made of oak", L"my brother sings where the willows grow", L"the chapel bell across the field", L"rings the evening slow~",
        L"when my bones are in the ground~", L"let the wildflowers grow~", L"(oh)", L"under open skies~"}},
    {L"root@heart", L"NULLPTR", 128, 1.0f, 9, {
        L"booting up the signal in the dark", L"every packet carries out my heart", L"the system knows the code to make me feel", L"connection lost but you are still real~",
        L"load~", L"loading what you said", L"sync~", L"sync me to your head~",
        L"root access~ (access)", L"compile me into you~", L"ones and zeros", L"override the truth~",
        L"I wrote you in a function that could never return", L"a loop inside a loop where the processors burn", L"the cursor blinking slowly like a heartbeat on a screen", L"you are the only data that I need~",
        L"error in the memory~", L"I can't delete you~", L"(access)", L"override the truth~"}},
};
int g_songIdx = 0;
float g_songEnergy = 1;

int g_level = -1;          // -1 off, 0 calm, 1 mid, 2 hard
double g_clock = 0, g_start = 0;
Lyrics g_song;

const Span& SpanAt(double p) { for (auto& s : kSpans) if (p >= s.a && p < s.b) return s; return kSpans[0]; }

void BuildSong() {
    g_song = Lyrics{};
    g_song.source = L"built-in demo";
    g_song.wordSynced = true;
    g_song.duration = kLength;
    std::map<std::wstring, int> seen;
    int si = 0;
    for (auto& s0 : kSong) {
        Src s = s0; int slot = kSlot[si++];
        if (g_songIdx > 0 && slot >= 0) s.text = kSongs[g_songIdx].lines[slot];
        Line L; L.t = s.t; L.sec.type = s.sec; L.sec.num = std::max(1, s.num);
        std::wstring text = s.text;
        if (text.empty()) { L.inst = true; g_song.lines.push_back(L); continue; }
        auto lp = text.find(L'('), rp = text.find(L')');
        if (lp != std::wstring::npos && rp != std::wstring::npos && rp > lp) {
            L.adlib = text.substr(lp + 1, rp - lp - 1);
            text = text.substr(0, lp);
            while (!text.empty() && text.back() == L' ') text.pop_back();
            if (text.empty()) { L.adlibOnly = true; text = L.adlib; L.adlib.clear(); }
        }
        // words share the sung span by length; held words take more; quantised to sixteenth notes
        std::vector<std::wstring> toks; std::vector<float> wt;
        size_t i = 0;
        while (i < text.size()) {
            while (i < text.size() && text[i] == L' ') i++;
            size_t j = i; while (j < text.size() && text[j] != L' ') j++;
            if (j > i) { std::wstring w = text.substr(i, j - i); bool hold = w.back() == L'~'; if (hold) w.pop_back(); toks.push_back(w); wt.push_back((w.size() + 1.5f) * (hold ? 2.2f : 1.0f)); }
            i = j;
        }
        float tot = 0; for (float w : wt) tot += w;
        double acc = 0, q = kBeat / 4;
        std::wstring clean;
        for (size_t k = 0; k < toks.size(); k++) {
            double wtm = s.t + std::round(acc / tot * s.span / q) * q;
            if (!L.words.empty() && wtm <= L.words.back().t) wtm = L.words.back().t + q;
            L.words.push_back({toks[k], wtm, true});
            acc += wt[k];
            if (!clean.empty()) clean += L' ';
            clean += toks[k];
        }
        L.text = clean;
        std::wstring key = clean; for (auto& c : key) c = (wchar_t)towlower(c);
        L.rep = seen[key]++;
        g_song.lines.push_back(L);
    }
    for (auto& L : g_song.lines) {
        std::wstring key = L.text; for (auto& c : key) c = (wchar_t)towlower(c);
        L.chorus = !L.text.empty() && seen[key] > 1;
    }
    // section blocks: index/count/start/end
    for (size_t a = 0; a < g_song.lines.size();) {
        size_t b = a;
        while (b < g_song.lines.size() && g_song.lines[b].sec.type == g_song.lines[a].sec.type && g_song.lines[b].sec.num == g_song.lines[a].sec.num && g_song.lines[b].inst == g_song.lines[a].inst) b++;
        double end = b < g_song.lines.size() ? g_song.lines[b].t : kLength;
        for (size_t k = a; k < b; k++) { auto& s = g_song.lines[k].sec; s.index = (int)(k - a); s.count = (int)(b - a); s.start = g_song.lines[a].t; s.end = end; }
        a = b;
    }
}
}

void Set(int level, double startAt) {
    g_level = level; g_start = startAt; g_clock = 0;
    if (level >= 0) { BuildSong(); LOG("demo: level %d, start %.1f s, %zu lines", level, startAt, g_song.lines.size()); }
}
bool Active() { return g_level >= 0; }
int SongCount() { return (int)(sizeof kSongs / sizeof kSongs[0]); }
void SetSong(int index) {
    g_songIdx = std::clamp(index, 0, SongCount() - 1);
    kBpm = kSongs[g_songIdx].bpm; kBeat = 60.0 / kBpm; g_songEnergy = kSongs[g_songIdx].energy;
    if (g_level >= 0) BuildSong();
    LOG("demo song %d: %s (%.0f bpm)", g_songIdx, Narrow(kSongs[g_songIdx].title).c_str(), kBpm);
}

// Synthetic covers, 64x64: each says something different about light, colour and texture, the way real covers do
bool ArtPixels(std::vector<uint8_t>& px, int& w, int& h) {
    w = h = 64; px.assign(64 * 64 * 4, 255);
    uint32_t seed = 0x1234567u + g_songIdx * 7919u;
    auto rnd = [&]() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return (seed >> 8) / 16777216.0f; };
    auto put = [&](int x, int y, float r, float g, float b) {
        uint8_t* p = &px[(y * 64 + x) * 4];
        p[2] = (uint8_t)(std::clamp(r, 0.f, 1.f) * 255); p[1] = (uint8_t)(std::clamp(g, 0.f, 1.f) * 255); p[0] = (uint8_t)(std::clamp(b, 0.f, 1.f) * 255); p[3] = 255;
    };
    int kind = kSongs[g_songIdx].art;
    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) {
        float u = x / 63.f, v = y / 63.f, n = rnd() - 0.5f, r = 0, g = 0, b = 0;
        float d = std::hypot(u - 0.5f, v - 0.45f);
        switch (kind) {
        case 1:   // warm photograph: amber window light falling off into brown, film noise
            r = 0.85f - d * 0.9f + n * 0.12f; g = 0.55f - d * 0.7f + n * 0.1f; b = 0.25f - d * 0.3f + n * 0.08f; break;
        case 2: { // hard grey graphic: flat concrete blocks, one white slab, nearly no colour
            float blk = ((x / 16 + y / 21) % 2) ? 0.18f : 0.3f; if (x > 40 && y > 10 && y < 30) blk = 0.95f;
            r = g = b = blk; break; }
        case 3:   // pale haze: lilac, peach and powder blue melting together, low contrast
            r = 0.82f + 0.08f * std::sin(u * 3 + v); g = 0.76f + 0.06f * std::sin(v * 4); b = 0.86f + 0.06f * std::cos(u * 2.5f) + n * 0.02f; break;
        case 4: { // candy stripes: flat, saturated, many hues
            int band = (x + y / 2) / 9 % 4;
            float c[4][3] = {{1, 0.15f, 0.65f}, {0.1f, 0.95f, 1}, {1, 0.95f, 0.1f}, {0.55f, 0.2f, 1}};
            r = c[band][0]; g = c[band][1]; b = c[band][2]; break; }
        case 5: { // neon night: deep violet with a cyan and a magenta glow
            float c1 = std::exp(-std::hypot(u - 0.3f, v - 0.6f) * 6), c2 = std::exp(-std::hypot(u - 0.72f, v - 0.35f) * 6);
            r = 0.08f + c2 * 0.9f; g = 0.03f + c1 * 0.8f; b = 0.18f + c1 * 0.9f + c2 * 0.6f; break; }
        case 6:   // cold grey-blue photo with a dark vertical bar
            r = 0.45f - v * 0.25f + n * 0.1f; g = 0.52f - v * 0.25f + n * 0.1f; b = 0.62f - v * 0.2f + n * 0.1f; if (x > 26 && x < 34) { r *= 0.2f; g *= 0.2f; b *= 0.2f; } break;
        case 7: { // sunset: orange to pink to purple with a sun disc
            r = 1.0f - v * 0.35f; g = 0.55f - v * 0.45f; b = 0.25f + v * 0.45f; if (std::hypot(u - 0.5f, v - 0.55f) < 0.16f) { r = 1; g = 0.85f; b = 0.4f; } break; }
        case 8:   // sepia field photograph: dusty, warm, flat light
            r = 0.72f - v * 0.25f + n * 0.14f; g = 0.6f - v * 0.25f + n * 0.12f; b = 0.42f - v * 0.2f + n * 0.1f; break;
        case 9: { // terminal: black with a green grid and a few lit cells, flat
            bool grid = x % 8 == 0 || y % 8 == 0; bool cell = ((x / 8) * 7 + (y / 8) * 3) % 11 == 0;
            r = 0.02f; g = grid ? 0.35f : cell ? 0.85f : 0.03f; b = grid ? 0.12f : 0.04f; break; }
        default: { // the original: magenta and cyan glows on near black
            float c1 = std::exp(-std::hypot(u - 0.35f, v - 0.5f) * 5), c2 = std::exp(-std::hypot(u - 0.7f, v - 0.5f) * 5);
            r = 0.05f + c1; g = 0.04f + c2 * 0.75f; b = 0.08f + c1 * 0.5f + c2; break; }
        }
        put(x, y, r, g, b);
    }
    return true;
}
int Level() { return g_level; }
void Advance(float dt) { g_clock += dt; }
double Clock() { return 1000 + g_clock; }   // simulated "now", never near zero
double Position() { return std::fmod(g_start + g_clock, kLength); }
const Lyrics& Song() { return g_song; }

NowPlaying Playing() {
    NowPlaying np;
    np.title = kSongs[g_songIdx].title; np.artist = kSongs[g_songIdx].artist; np.album = L"built-in";
    np.duration = kLength; np.position = Position(); np.positionAt = Clock(); np.lastTimelineUpdate = Clock();
    np.playing = true; np.valid = true; np.trackId = 0xDE30u + g_songIdx; np.artId = 0x5000u + g_songIdx;
    return np;
}

MusicState Music() {
    MusicState m;
    double p = Position();
    const Span& sp = SpanAt(p);
    float lv = (g_level == 0 ? 0.65f : g_level == 1 ? 0.85f : 1.1f) * g_songEnergy;
    float e = std::min(1.0f, sp.energy * lv);
    // the pre-chorus builds through its span
    if (sp.energy > 0.5f && sp.energy < 0.7f) e *= 0.75f + 0.5f * (float)((p - sp.a) / (sp.b - sp.a));
    double beatPos = p / kBeat;
    int beat = (int)std::floor(beatPos);
    double since = (beatPos - beat) * kBeat;
    bool kickBeat = sp.kicks4 || (beat % 2 == 0);
    if (sp.energy < 0.3f) kickBeat = beat % 4 == 0;
    float kStr = (0.45f + 0.55f * e) * (g_level == 0 ? 0.6f : 1.0f);
    m.kick = kickBeat ? kStr * (float)std::exp(-since * 9) : 0;
    m.kicks = (int)(p / kBeat) + (int)(std::floor((g_start + g_clock) / kLength)) * 10000;
    if (!kickBeat) m.kicks--;   // only count beats that kick
    double hs = std::fmod(beatPos + 0.5, 1.0) * kBeat;
    m.hat = sp.hats ? 0.6f * e * (float)std::exp(-hs * 14) : 0;
    m.hats = (int)(beatPos + 0.5) + (int)(std::floor((g_start + g_clock) / kLength)) * 10000;
    m.low = 0.3f + 0.6f * m.kick + 0.1f * e; m.mid = 0.3f + 0.5f * e; m.high = 0.2f + 0.5f * m.hat;
    m.total = std::min(1.0f, 0.2f + 0.75f * e + 0.15f * m.kick);
    m.sectionEnergy = e;
    m.distortion = g_level == 2 && e > 0.8f ? 0.5f : 0;
    m.silence = 0; m.bpm = (float)kBpm;
    m.lastKickAt = Clock() - since;
    // the drop: a pulse at the start of its span (hard and mid only)
    // counters only ever count up (like the real analyzer's): every finished loop adds one drop
    int loops = (int)std::floor((g_start + g_clock) / kLength);
    double dropAt = 0; for (auto& s : kSpans) if (s.drop) dropAt = s.a;
    m.drops = g_level >= 1 ? loops + (p >= dropAt ? 1 : 0) : 0;
    if (sp.drop && g_level >= 1) {
        double d = p - sp.a;
        m.drop = d < 3 ? (float)std::exp(-d * 1.2) : 0;
    }
    // the beat grid (analyzer.h), on the same simulated clock as `now` in the lyric frame (Clock())
    {
        bool hasBeat = sp.kicks4 || sp.hats;
        m.beatConf = m.barConf = hasBeat ? 1.0f : 0.0f;
        m.beatPeriod = kBeat;
        m.nextBeatAt = Clock() + (kBeat - since);
        m.beatIndex = beat + 1 + loops * 10000;   // the beat at nextBeatAt; 10000 is a multiple of 4, so bars stay aligned
        m.breakdown = (sp.energy < 0.35f && !sp.kicks4) ? 1.0f : 0.0f;
        for (auto& s : kSpans)
            if (s.drop && g_level >= 1 && p >= s.a - 4 && p < s.a) m.build = (float)((p - (s.a - 4)) / 4);
    }
    // voice present while a line is being sung
    for (auto& L : g_song.lines) if (!L.inst && !L.words.empty() && p >= L.words.front().t - 0.1 && p <= L.words.back().t + 0.6) m.vocal = 0.8f;
    return m;
}
}
