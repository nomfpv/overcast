#include "weather.h"
#include "audio.h"
#include "gpu.h"
#include "capture.h"
#include "analyzer.h"
#include "kinetic.h"
#include "song_weather.h"
#include <shellapi.h>

Sky g_sky;
extern bool g_snapshotMode;

float TestArg(const wchar_t* name, float def) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    float v = def;
    for (int i = 1; i < argc; i++) {
        if (wcscmp(argv[i], name) != 0) continue;
        v = (i + 1 < argc && argv[i + 1][0] != L'-') ? (float)_wtof(argv[i + 1]) : 1.0f;
        break;
    }
    LocalFree(argv);
    return v;
}

// ---------------------------------------------------------------- sky

// The sun's height in degrees, from the latitude, the time of year and the solar hour (no network: the longitude comes
// from the time zone). solarHour 0..24, 12 = the sun is highest. Returns the height, and whether it is before noon.
static float SunElevation(float latDeg, float solarHour, int dayOfYear) {
    const float rad = 3.14159265f / 180.0f;
    float decl = 23.44f * std::sin(2 * 3.14159265f * (284 + dayOfYear) / 365.0f) * rad;
    float ha = (solarHour - 12.0f) * 15.0f * rad;
    float lat = latDeg * rad;
    return std::asin(std::clamp(std::sin(lat) * std::sin(decl) + std::cos(lat) * std::cos(decl) * std::cos(ha), -1.0f, 1.0f)) / rad;
}

void Sky::Update(const Settings& s, double dt, int monitorCount) {
    time += dt;
    // Crossfade every parameter so preset changes roll in like real weather.
    songweather::Undo(eff);   // take off the song's blend before easing toward the user's settings
    Settings target = s;
    if (s.stormFronts) {
        // Organic ~4.5-minute storm-front cycle: calm lull -> building squall -> peak storm -> clearing sun break
        frontPhase_ = std::fmod(frontPhase_ + dt / 270.0, 1.0);
        float p = (float)frontPhase_;
        float wave = 0.5f - 0.5f * std::cos(p * 6.2831853f);                  // 0 calm .. 1 peak at p=0.5 .. 0 calm
        float squall = std::pow(Clamp01(std::sin(Clamp01((p - 0.25f) / 0.55f) * 3.14159265f)), 1.4f);
        float clearing = Clamp01(std::sin(Clamp01((p - 0.72f) / 0.26f) * 3.14159265f));
        if (target.snow > target.rain && target.snow > 0.05f) {
            target.snow = Clamp01(target.snow * Lerp(0.35f, 1.35f, wave) + squall * 0.25f);
        } else {
            target.rain = Clamp01(target.rain * Lerp(0.25f, 1.35f, wave) + squall * 0.35f);
            target.glass = Clamp01(target.glass * Lerp(0.45f, 1.25f, wave) + squall * 0.2f);
        }
        target.wind = std::clamp(target.wind * Lerp(0.4f, 1.5f, wave) + (target.wind >= 0 ? 1.0f : -1.0f) * squall * 0.35f, -1.0f, 1.0f);
        target.gusts = Clamp01(std::max(target.gusts, 0.25f + 0.7f * squall));
        target.storm = Clamp01(target.storm * Lerp(0.15f, 1.3f, squall) + squall * 0.45f * (target.snow < 0.2f ? 1.0f : 0.0f));
        target.stormClouds = Clamp01(std::max(target.stormClouds, 0.25f + 0.7f * squall));
        target.darkness = Clamp01(target.darkness * Lerp(0.6f, 1.35f, wave) + squall * 0.16f);
        target.sun = Clamp01(std::max(target.sun, clearing * 0.75f));
    }
    eff.EaseWeather(target, (float)dt);
    eff.snowmen = s.snowmen; eff.windowsAreRoofs = s.windowsAreRoofs; eff.iconSnow = s.iconSnow; eff.keepFocusClear = s.keepFocusClear;
    eff.cursorInteracts = s.cursorInteracts; eff.cursorAttract = s.cursorAttract; eff.breath = s.breath; eff.parallax = s.parallax;
    eff.lyricWeather = s.lyricWeather; eff.lyricScrim = s.lyricScrim; eff.musicWeather = s.musicWeather;
    eff.windowShadows = s.windowShadows; eff.windowDepth = s.windowDepth; eff.thunderShake = s.thunderShake;
    eff.sunAuto = s.sunAuto; eff.stormFronts = s.stormFronts; eff.sunSide = s.sunSide; eff.dayNight = s.dayNight; eff.latitude = s.latitude;
    eff.season = s.season; eff.halfResAtmo = s.halfResAtmo;
    // snapshot test overrides
    static const float lwArg = TestArg(L"--lyric-weather", -1), scArg = TestArg(L"--lyric-scrim", -1);
    static const bool fakeMusic = TestArg(L"--fake-music", 0) > 0;
    static const float mwArg = TestArg(L"--music-weather", fakeMusic ? 1.0f : -1.0f);
    if (lwArg >= 0) eff.lyricWeather = lwArg;
    if (scArg >= 0) eff.lyricScrim = scArg;
    if (mwArg >= 0) eff.musicWeather = mwArg;
    static const float hailArg = TestArg(L"--hail", -1), sunArg = TestArg(L"--sun", -1), gfogArg = TestArg(L"--ground-fog", -1);
    if (hailArg >= 0) eff.hail = hailArg;
    if (sunArg >= 0) eff.sun = sunArg;
    if (gfogArg >= 0) eff.groundFog = gfogArg;

    // The music. Everything is a small, smoothed modulation of what the weather already does, scaled by the
    // master, each effect's own amount and viewability, and it is still when nothing plays (silence -> 0).
    // Loud parts are judged in absolute terms (the song's level and its ~3 s section energy together), so a
    // calm song stays nearly still and a hard chorus is clearly alive.
    eff.mwRain = s.mwRain; eff.mwWind = s.mwWind; eff.mwLightning = s.mwLightning; eff.mwSnow = s.mwSnow;
    eff.mwDrops = s.mwDrops; eff.mwFog = s.mwFog; eff.mwSill = s.mwSill; eff.mwLight = s.mwLight;
    eff.dropQuality = s.dropQuality; eff.mwLook = s.mwLook;
    static const float lkArg = TestArg(L"--song-look", -1);
    if (lkArg >= 0) eff.mwLook = lkArg;
    static const float dqArg = TestArg(L"--drop-quality", -1);
    if (dqArg >= 0) eff.dropQuality = (int)dqArg;
    static const float mpArg = TestArg(L"--music-preset", -1);
    if (mpArg >= 0) eff.MusicPreset((int)mpArg);
    const float fdt = (float)dt;
    musicSwirl *= std::exp(-fdt * 2.5f);
    musicSill *= std::exp(-fdt * 5.0f);
    musicBass *= std::exp(-fdt * 3.0f);
    beat *= std::exp(-fdt * 7.0f);
    MusicState ms;
    bool have = false;
    // Always read audio state when music reaction, song colours, or snowmen are active (so snowmen nod to any music).
    if (eff.musicWeather > 0.01f || eff.mwLook > 0.01f || eff.snowmen) {
        if (fakeMusic) {   // a steady 120 bpm beat, an energy wave and a drop every 12 s, for snapshot tests
            float ft = (float)time;
            ms.kicks = (int)(ft * 2); ms.kick = std::exp(-(ft * 2 - std::floor(ft * 2)) * 7);
            ms.sectionEnergy = 0.5f + 0.45f * std::sin(ft * 0.5f); ms.total = 0.6f + 0.3f * std::sin(ft * 0.5f); ms.silence = 0;
            ms.low = ms.kick; ms.vocal = 0.5f + 0.5f * std::sin(ft * 3.1f); ms.drops = (int)(ft / 12);
        } else if (kinetic::demo::Active()) {
            ms = kinetic::demo::Music();
        } else {
            ms = analyzer::State(NowSeconds());
        }
        have = true;
    }
    const float m = have ? eff.musicWeather * (1 - ms.silence) * (1 - 0.8f * Clamp01(eff.clarity)) : 0.0f;
    // loudness on an absolute-ish scale: 0 in a quiet verse, ~1 in a full chorus
    float level = Clamp01(ms.total * 0.6f + ms.sectionEnergy * 0.6f - 0.35f);
    musicLevel_ = Approach(musicLevel_, have ? level : 0.0f, 1.0f, fdt);          // ~1 s: swells, not beats
    musicSlow_ = Approach(musicSlow_, have ? level : 0.0f, 0.25f, fdt);           // ~4 s: fog breathing
    {   // song picks the weather (opt-in): blends the weather toward the song's mood; section / drop moments
        static const bool swArg = TestArg(L"--song-weather", 0) > 0;
        const auto mo = songweather::Apply(eff, s.songWeather || swArg, have, ms, level, m, s.ly.choreo, fdt);
        musicGust_ += mo.gust;
        if (mo.strike > 0 && eff.storm > 0.02f && time > musicStrikeAfter_) { musicStrikeAt_ = time; musicStrikeStrength_ = mo.strike; }
    }
    // a touch drier in a quiet verse and heavier in the chorus at low amounts; at full show a breakdown almost
    // stops the rain and a chorus pours
    const float rw = m * eff.mwRain;
    musicRain = 1 + rw * (musicLevel_ - 0.25f) * Lerp(1.0f, 2.6f, Clamp01(eff.mwRain));
    musicRain = std::clamp(musicRain, Lerp(0.85f, 0.3f, Clamp01(rw)), Lerp(1.6f, 2.4f, Clamp01(rw)));
    musicGust_ = Approach(musicGust_, m * eff.mwWind * (musicLevel_ * 1.5f + ms.drop * 1.2f), 1.5f, fdt);
    musicFog = std::clamp(1 + m * eff.mwFog * (musicSlow_ - 0.15f) * 1.2f, 0.85f, 1.8f);
    musicVocal_ = Approach(musicVocal_, have ? ms.vocal * level : 0.0f, 6.0f, fdt);
    musicLight = 1 + m * eff.mwLight * musicVocal_ * 0.9f;                         // the sung word brightens its own light
    if (have && ms.kicks != lastKicks_) {
        if (lastKicks_ >= 0) {
            float hit = ms.kick * (0.3f + 0.7f * level);                             // a soft kick in a calm song barely counts
            beat = std::max(beat, Clamp01(ms.kick * (0.5f + 0.5f * level)) * (1 - ms.silence));
            beatCount++;
            musicSwirl = std::max(musicSwirl, hit * m * eff.mwSnow);
            musicSill = std::max(musicSill, hit * m * eff.mwSill);
            musicBass = std::max(musicBass, hit * m * eff.mwDrops);
            // a hard kick in a loud part sends a small wave through the pane (musical and up, never faster than ~2/s)
            if (hit > 0.7f && level > 0.6f && eff.mwDrops >= 0.45f && time - pulseAt > 0.45) {
                pulseAt = time; pulseStr = hit * m * (eff.mwDrops - 0.35f) * 0.7f;
            }
            // a hard hit in a loud part can bring a strike, but never closer than the minimum spacing
            if (hit > 0.8f && level > 0.75f && eff.mwLightning > 0.5f && eff.storm > 0.02f && time > musicStrikeAfter_) {
                musicStrikeAt_ = time; musicStrikeStrength_ = hit;
            }
        }
        lastKicks_ = ms.kicks;
    }
    if (have && lastDrops_ >= 0 && ms.drops > lastDrops_) {
        // the drop: a big pressure wave, the pane shudders, a gust drives the rain sideways
        float dropFx = m * std::max(eff.mwDrops, eff.mwSill);
        if (dropFx > 0.05f) {
            pulseAt = time; pulseStr = std::min(1.0f, dropFx * 1.2f);
            shake = dropFx; shakeSerial++;
            musicGust_ += m * eff.mwWind * 1.6f;
            LOG("music: drop wave %.2f", pulseStr);
        }
    }
    if (have && ms.drops != lastDrops_) {
        if (lastDrops_ >= 0 && eff.storm > 0.02f && eff.mwLightning > 0.01f && time > musicStrikeAfter_ && m > 0.05f) {
            musicStrikeAt_ = time; musicStrikeStrength_ = 0.6f + 0.4f * level;
        }
        lastDrops_ = ms.drops;
    }
    if (musicStrikeAt_ >= 0 && m * eff.mwLightning > 0.01f) {
        forceStrikeAt = musicStrikeAt_;
        forcedStrength_ = musicStrikeStrength_ * Clamp01(0.4f + eff.mwLightning);
        musicStrikeAfter_ = time + Lerp(25.0f, 6.0f, eff.mwLightning);   // never a strobe: at least 6 s apart
        LOG("music: strike at %.2f s, strength %.2f", time, forcedStrength_);
    }
    musicStrikeAt_ = -1;
    // The song's look: its palette, warmth and darkness grade the weather's own light (lightning, the glow in
    // fog banks, the sky in the sill, rim light on rain and snow). Only weather light is tinted, never the
    // desktop; it eases over seconds at a song change and fades out when nothing plays.
    {
        kinetic::SongLook lk = kinetic::CurrentLook();
        float playing = have ? (1 - ms.silence) : 0.0f;
        // Turning "weather follows the music" off also turns off song colours cleanly
        float a = (eff.musicWeather > 0.01f ? 1.0f : 0.0f) * Clamp01(eff.mwLook) * playing * (1 - 0.8f * Clamp01(eff.clarity));
        // the accent at equal brightness, its saturation held back so it reads as a grade, not a gel
        float ac[3] = {lk.accent[0], lk.accent[1], lk.accent[2]};
        float lum = std::max(0.2126f * ac[0] + 0.7152f * ac[1] + 0.0722f * ac[2], 1e-3f);
        float warm = (lk.warmth - 0.5f) * 2;   // -1 cool .. 1 warm
        float temp[3] = {1 + 0.08f * warm, 1.0f, 1 - 0.10f * warm};
        float k = 1 - std::exp(-fdt * 0.6f);  // a song change rolls in over a few seconds
        for (int i = 0; i < 3; i++) {
            float hue = std::clamp(ac[i] / lum, 0.3f, 2.0f);
            float t = Lerp(1.0f, Lerp(1.0f, hue, 0.3f) * temp[i], a);
            float b = Lerp(1.0f, Lerp(1.0f, hue, 0.55f) * temp[i], a);
            lookTint[i] += (t - lookTint[i]) * k;
            boltTint[i] += (b - boltTint[i]) * k;
        }
        float dark = (lk.darkness - 0.5f) * 2;  // -1 bright cover .. 1 dark cover
        lookHaze += (1 + 0.35f * dark * a - lookHaze) * k;
        lookDark += (1 + 0.30f * dark * a - lookDark) * k;
    }
    static double logAt = 0;
    if (g_snapshotMode && have && time >= logAt) {
        logAt = time + 0.5;
        LOG("music: level %.2f slow %.2f | rain x%.2f gust %.2f fog x%.2f swirl %.2f sill %.2f bass %.2f light x%.2f | m %.2f",
            musicLevel_, musicSlow_, musicRain, musicGust_, musicFog, musicSwirl, musicSill, musicBass, musicLight, m);
        LOG("look: tint %.2f %.2f %.2f bolt %.2f %.2f %.2f haze x%.2f dark x%.2f (%s)", lookTint[0], lookTint[1], lookTint[2], boltTint[0], boltTint[1], boltTint[2], lookHaze, lookDark, kinetic::CurrentLook().direction);
    }
    // Gusts: layered slow noise, stronger with the gust setting. Music gusts still blow gently even when base wind == 0.
    auto n = [](float x) { return std::sin(x) * 0.5f + std::sin(x * 2.31f + 1.7f) * 0.3f + std::sin(x * 5.13f + 0.3f) * 0.2f; };
    float ft = (float)time;
    float gust = std::max(0.0f, n(ft * 0.23f)) * eff.gusts;
    float musicDir = std::fabs(eff.wind) > 0.04f ? eff.wind : 0.35f;
    windNow = eff.wind * (1.0f + gust * 1.6f) + musicDir * musicGust_ + n(ft * 0.7f + 11) * 0.08f * eff.gusts;

    // Snow wetness (0 = dry fluffy snow, 1 = rain-soaked slush) + smooth rain/haze phases + frost-thaw runner burst
    float rainNowSky = Clamp01(eff.rain * musicRain);
    float wetTarget = Clamp01(rainNowSky * 2.4f + (eff.snow < 0.02f ? 0.22f : 0.0f) - eff.snow * 0.85f);
    snowWet = Approach(snowWet, wetTarget, wetTarget > snowWet ? 0.55f : 0.25f, fdt);
    rainPhase += dt * (0.45 + rainNowSky);
    hazeOff += dt * (0.011 * (std::fabs(windNow) > 0.02f ? windNow : (windNow >= 0 ? 0.15f : -0.15f)) * 2.5);
    float curFrost = Clamp01((eff.snow - 0.02f) * 4.0f) * Clamp01(0.3f + eff.fog * 2.5f);
    float frostDrop = std::max(0.0f, frostPrev - curFrost);
    frostPrev = curFrost;
    frostMelt = Approach(frostMelt, frostDrop > 1e-4f ? Clamp01(frostDrop / std::max(fdt, 1e-3f) * 2.5f) : (rainNowSky > 0.1f && curFrost > 0.02f ? 0.6f : 0.0f), 1.5f, fdt);

    // Lightning: random strikes, more frequent with the storm setting. Raising storm reschedules long waits promptly.
    bool forced = forceStrikeAt > 0 && time >= forceStrikeAt;
    if (forced) { forceStrikeAt = -1; nextStrike_ = time; }
    float mean = Lerp(45.0f, 5.0f, eff.storm);
    if (eff.storm > 0.02f && nextStrike_ > time + mean * 1.65) nextStrike_ = time + mean * (0.25f + rng_.F() * 0.9f);
    if ((eff.storm > 0.02f || forced) && time >= nextStrike_) {
        strike.time = time;
        strike.monitor = monitorCount > 0 ? (int)(rng_.Next() % (uint32_t)monitorCount) : 0;
        strike.x = rng_.Range(0.1f, 0.9f);
        strike.distance = forced ? 0.15f : std::pow(rng_.F(), 0.8f);
        if (forced && forcedStrength_ <= 0) strike.monitor = 0;   // CLI --strike-at targets monitor 0; music strikes spread across monitors
        strike.seed = rng_.Next();
        strike.strength = 1;
        if (forced && forcedStrength_ > 0) { strike.strength = forcedStrength_; strike.distance = Lerp(0.6f, 0.1f, forcedStrength_); }
        forcedStrength_ = 0;
        if (onStrike) onStrike(strike);
        nextStrike_ = time + mean * (0.35f + rng_.F() * 1.3f);
    } else if (eff.storm <= 0.02f) {
        nextStrike_ = std::max(nextStrike_, time + 2.0);
    }

    // After the storm: once a steady rain has stopped, the sun breaks through by itself and stays a few minutes (opt-in)
    {
        const float rn = Clamp01(eff.rain);
        wetMemory_ = std::max(wetMemory_ * std::exp(-fdt / 150.0f), rn);
        const bool dry = rn < 0.04f && eff.snow < 0.05f;
        const float breakTo = (s.sunAuto && dry && wetMemory_ > 0.12f) ? 1.0f : 0.0f;
        sunBreak = Approach(sunBreak, breakTo, breakTo > sunBreak ? 0.06f : 0.4f, fdt);
    }
    // Fog that burns off: only the ground fog preset or slider; starts again whenever the fog is brought back
    {
        static const float liftArg = TestArg(L"--fog-lift", -1);
        if (s.groundFog < 0.02f) fogLift = 0;
        else fogLift = std::min(1.0f, fogLift + fdt * eff.fogClearing / 240.0f);
        if (liftArg >= 0) fogLift = liftArg;
    }
    // Time of day: the sun's height from the clock, the date and the latitude; sunrise and sunset warm, night blue and darker
    {
        static const float solArg = TestArg(L"--solar-hour", -1), latArg = TestArg(L"--latitude", -999);
        const bool dn = s.dayNight || solArg >= 0;
        if (dn && time >= nextSolar_) {
            nextSolar_ = time + 1.0;
            SYSTEMTIME st; GetSystemTime(&st);
            static const int cum[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
            int doy = cum[std::clamp((int)st.wMonth - 1, 0, 11)] + st.wDay;
            TIME_ZONE_INFORMATION tz{}; GetTimeZoneInformation(&tz);
            float lon = -(float)tz.Bias / 4.0f;                                     // degrees east: 4 minutes of time per degree
            float utc = st.wHour + st.wMinute / 60.0f + st.wSecond / 3600.0f;
            float B = 2 * 3.14159265f * (doy - 81) / 364.0f;
            float eqt = 9.87f * std::sin(2 * B) - 7.53f * std::cos(B) - 1.5f * std::sin(B);   // minutes
            float solar = std::fmod(utc + lon / 15.0f + eqt / 60.0f + 48.0f, 24.0f);
            if (solArg >= 0) solar = solArg;
            solarElev_ = SunElevation(latArg > -900 ? latArg : s.latitude, solar, doy);
            solarMorning_ = solar < 12.0f;
        }
        const float elev = dn ? solarElev_ : 45.0f;
        dayElev = elev; morning = dn ? solarMorning_ : true;
        auto ss = [](float a, float b, float x) { float t = Clamp01((x - a) / (b - a)); return t * t * (3 - 2 * t); };
        const float dayK = dn ? ss(-6.0f, 8.0f, elev) : 1.0f;
        const float tw = dn ? std::exp(-std::pow((elev - 1.0f) / 6.5f, 2.0f)) : 0.0f;
        daylight = Approach(daylight, ss(-3.0f, 8.0f, elev), 1.0f, fdt);
        if (!dn) daylight = 1;
        nightK = Approach(nightK, 1 - dayK, 1.0f, fdt);
        twilightK = Approach(twilightK, tw, 1.0f, fdt);
        static const float nightTint[3] = {0.55f, 0.68f, 1.0f}, warmTint[3] = {1.0f, 0.78f, 0.6f};
        // Optional subtle seasonal light colour tint (0 off, 1 spring, 2 summer, 3 autumn, 4 winter, 5 auto from date)
        int sea = s.season;
        if (sea == 5) {
            SYSTEMTIME lst; GetLocalTime(&lst);
            int mo = lst.wMonth;
            sea = (mo >= 3 && mo <= 5) ? 1 : (mo >= 6 && mo <= 8) ? 2 : (mo >= 9 && mo <= 11) ? 3 : 4;
        }
        static const float kSeasonTint[5][3] = {
            {1.00f, 1.00f, 1.00f},   // off
            {0.95f, 1.03f, 0.97f},   // spring: fresh green-cool air
            {1.05f, 1.00f, 0.90f},   // summer: warm golden light
            {1.08f, 0.90f, 0.76f},   // autumn: amber dusk warmth
            {0.86f, 0.94f, 1.08f},   // winter: crisp ice-blue tint
        };
        const float* st = kSeasonTint[std::clamp(sea, 0, 4)];
        for (int i = 0; i < 3; i++) {
            float t = Lerp(1.0f, nightTint[i], nightK);
            t = Lerp(t, warmTint[i], twilightK * 0.65f);
            t *= st[i];
            dayTint[i] = Approach(dayTint[i], t, 1.0f, fdt);
        }
    }
}

float Sky::Flash(double now) const {
    float t = (float)(now - strike.time);
    if (t < 0 || t > 2.0f) return 0;
    // A real strike flickers: a main flash, then return strokes.
    uint32_t s = strike.seed;
    auto pulse = [](float t, float at, float len) { float x = (t - at) / len; return x < 0 || x > 1 ? 0.0f : std::exp(-x * 5.0f) * (1 - x); };
    float f = pulse(t, 0.0f, 0.35f) + 0.7f * pulse(t, 0.09f + (s & 7) * 0.012f, 0.25f) +
              0.5f * pulse(t, 0.25f + ((s >> 3) & 7) * 0.03f, 0.5f) + ((s >> 6) & 1) * 0.35f * pulse(t, 0.6f, 0.8f);
    float closeness = 1.0f - strike.distance * 0.75f;
    return f * closeness * strike.strength * eff.lightning * Lerp(1.0f, 0.45f, eff.clarity);
}

// ---------------------------------------------------------------- per monitor

bool Weather::Init(int width, int height, RECT mon, RECT work, float dpiScale, int idx) {
    w_ = width; h_ = height; monitorRect = mon; workRect = work; dpi_ = dpiScale; index = idx;
    rng_.s = 0x1234567u + idx * 7919u;
    cols_ = (width + 1) / 2;
    qw_ = std::max(1, width / 4); qh_ = std::max(1, height / 4);
    if (!MakeConstant(sizeof(FrameCB), cb_)) return false;
    if (!MakeConstant(sizeof(FxCB), fxCb_)) return false;
    if (!MakeConstant(sizeof(WinCB), winCb_)) return false;
    if (!MakeConstant(sizeof(SplatCB), splatCb_)) return false;
    if (!MakeConstant(16, shedCb_)) return false;

    std::vector<GpuParticle> init(std::max(kMaxRain, kMaxSnow));
    for (auto& p : init) { p.p[1] = -100000; p.v[2] = -1; }
    if (!MakeStructured(sizeof(GpuParticle), kMaxRain, true, rainBuf_, &rainSrv_, &rainUav_, init.data())) return false;
    if (!MakeStructured(sizeof(GpuParticle), kMaxSnow, true, snowBuf_, &snowSrv_, &snowUav_, init.data())) return false;
    if (!MakeStructured(sizeof(GpuParticle), kMaxDebris, true, debrisBuf_, &debrisSrv_, &debrisUav_, init.data())) return false;
    {
        std::vector<GpuParticle> hinit(kMaxHail);
        for (auto& p : hinit) { p.p[1] = -100000; p.v[2] = -1; }
        if (!MakeStructured(sizeof(GpuParticle), kMaxHail, true, hailBuf_, &hailSrv_, &hailUav_, hinit.data())) return false;
        if (!MakeConstant(sizeof(SkyCB), skyCb_)) return false;
    }
    std::vector<uint32_t> zeros((size_t)kMaxSlots * cols_, 0);
    if (!MakeStructured(4, kMaxSlots * cols_, true, heightBuf_, &heightSrv_, &heightUav_, zeros.data())) return false;
    std::vector<float> smoothZeros((size_t)kMaxSlots * cols_ * 2, 0.0f);
    if (!MakeStructured(8, kMaxSlots * cols_, true, pileSmoothBuf_, &pileSmoothSrv_, &pileSmoothUav_, smoothZeros.data())) return false;
    if (!MakeStructured(sizeof(GpuSpan), kMaxSpans + 1, false, spanBuf_, &spanSrv_, nullptr, nullptr, true)) return false;
    if (!MakeStructured(sizeof(DropInstance), kMaxDropInst, false, dropBuf_, &dropSrv_, nullptr, nullptr, true)) return false;
    if (!MakeStructured(sizeof(StampInstance), kMaxStamps, false, stampBuf_, &stampSrv_, nullptr, nullptr, true)) return false;
    if (!MakeStructured(sizeof(GpuSegment), kMaxBolt, false, boltBuf_, &boltSrv_, nullptr, nullptr, true)) return false;
    if (!MakeConstant(sizeof(GlassCB), glassCb_)) return false;
    if (!MakeConstant(sizeof(IceCB), iceCb_)) return false;
    if (!MakeStructured(sizeof(SnowEdit), kMaxSnowEdits, false, editBuf_, &editSrv_, nullptr, nullptr, true)) return false;
    if (!MakeStructured(sizeof(SnowBurst), kMaxSnowBursts, false, burstBuf_, &burstSrv_, nullptr, nullptr, true)) return false;
    if (!MakeStructured(sizeof(GpuSnowman), kMaxSnowmen, false, smBuf_, &smSrv_, nullptr, nullptr, true)) return false;

    const UINT rt = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    fieldQuality_ = 0;
    if (!MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, rt, fieldTex_, &fieldSrv_, nullptr, &fieldRtv_)) return false;
    float zero[4] = {};
    for (int i = 0; i < 2; i++) {
        if (!MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, std::max(1, width / 2), std::max(1, height / 2), rt, fogTex_[i], &fogSrv_[i], nullptr, &fogRtv_[i])) return false;
        g_gpu.ctx->ClearRenderTargetView(fogRtv_[i].Get(), zero);
    }
    {
        int cell = std::max(2, (int)std::lround(3.0f * std::max(dpiScale, 1.0f)));
        iceW_ = std::max(16, width / cell); iceH_ = std::max(16, height / cell);
        for (int i = 0; i < 2; i++) {
            if (!MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, iceW_, iceH_, rt, iceTex_[i], &iceSrv_[i], nullptr, &iceRtv_[i])) return false;
            g_gpu.ctx->ClearRenderTargetView(iceRtv_[i].Get(), zero);
        }
    }
    if (!MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, qw_, qh_, rt, boltTex_, &boltTexSrv_, nullptr, &boltRtv_)) return false;
    g_gpu.ctx->ClearRenderTargetView(boltRtv_.Get(), zero);
    glass_.Init(width, height, 0xC0FFEEu + idx * 977u);
    ComPtr<ID3D11RenderTargetView> blackRtv;
    if (MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, 4, 4, rt, blackTex_, &blackSrv_, nullptr, &blackRtv))
        g_gpu.ctx->ClearRenderTargetView(blackRtv.Get(), zero);

    D3D11_BLEND_DESC bd{};
    auto& r = bd.RenderTarget[0];
    r.BlendEnable = TRUE; r.SrcBlend = r.DestBlend = D3D11_BLEND_ONE; r.BlendOp = D3D11_BLEND_OP_MIN;
    r.SrcBlendAlpha = r.DestBlendAlpha = D3D11_BLEND_ONE; r.BlendOpAlpha = D3D11_BLEND_OP_MIN;
    r.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    g_gpu.device->CreateBlendState(&bd, &blendMin_);
    return true;
}

// Resources for the lyric layer as a physical object; made the first time lyrics show on this monitor.
bool Weather::FxInit() {
    UINT mips = 1;
    for (int sz = std::max(qw_, qh_); sz > 1; sz >>= 1) mips++;
    const UINT rt = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (!MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, qw_, qh_, rt, maskTex_, &maskSrv_, nullptr, &maskRtv_, mips, D3D11_RESOURCE_MISC_GENERATE_MIPS)) return false;
    float zero[4] = {};
    for (int i = 0; i < 2; i++) {
        if (!MakeTexture(DXGI_FORMAT_R16G16_FLOAT, qw_, qh_, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, capTex_[i], &capSrv_[i], &capUav_[i], nullptr)) return false;
        g_gpu.ctx->ClearUnorderedAccessViewFloat(capUav_[i].Get(), zero);
    }
    std::vector<int> z((size_t)qw_ * qh_, 0);
    if (!MakeStructured(4, qw_ * qh_, true, depositBuf_, &depositSrv_, &depositUav_, z.data())) return false;
    float c0[4] = {w_ * 0.5f, h_ * 0.5f, 0, 0};
    if (!MakeStructured(16, 1, true, centroidBuf_, &centroidSrv_, &centroidUav_, c0)) return false;
    if (!MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, qw_, qh_, rt, shaftTex_, &shaftSrv_, nullptr, &shaftRtv_)) return false;
    g_gpu.ctx->ClearRenderTargetView(shaftRtv_.Get(), zero);
    std::vector<float> fz((size_t)kMaxFrag * 12, 0.0f);
    if (!MakeStructured(48, kMaxFrag, true, fragBuf_, &fragSrv_, &fragUav_, fz.data())) return false;
    if (!MakeConstant(16 + 16 * 16, fragCb_)) return false;
    LOG("lyric weather: %dx%d grid ready", qw_, qh_);
    return true;
}

static void BoltRecurse(std::vector<GpuSegment>& out, Rng& rng, float ax, float ay, float bx, float by, float width, float glow, int depth) {
    if (out.size() >= (size_t)kMaxBolt - 1) return;
    float len = std::hypot(bx - ax, by - ay);
    if (depth == 0 || len < 6) { out.push_back({ax, ay, bx, by, width, glow, 0, 0}); return; }
    float mx = (ax + bx) * 0.5f + rng.Range(-0.5f, 0.5f) * len * 0.35f;
    float my = (ay + by) * 0.5f + rng.Range(-0.5f, 0.5f) * len * 0.08f;
    BoltRecurse(out, rng, ax, ay, mx, my, width, glow, depth - 1);
    BoltRecurse(out, rng, mx, my, bx, by, width, glow, depth - 1);
    if (depth >= 3 && rng.F() < 0.32f) {
        float ang = std::atan2(by - ay, bx - ax) + rng.Range(-0.9f, 0.9f);
        float bl = len * rng.Range(0.4f, 0.9f);
        BoltRecurse(out, rng, mx, my, mx + std::cos(ang) * bl, my + std::sin(ang) * bl, width * 0.55f, glow * 0.6f, depth - 2);
    }
}

void Weather::BuildBolt() {
    bolt_.clear();
    const Strike& s = g_sky.strike;
    if (s.monitor != index || s.distance > 0.7f) return;
    Rng r; r.s = s.seed | 1;
    float x0 = s.x * w_, x1 = x0 + r.Range(-0.25f, 0.25f) * w_;
    float y1 = h_ * r.Range(0.55f, 1.0f);
    float width = Lerp(2.6f, 1.0f, s.distance) * dpi_;
    BoltRecurse(bolt_, r, x0, -20, x1, y1, width, 1.0f, 9);
    // the light comes from the whole channel; shadows point away from its weighted middle
    double sx = 0, sy = 0, sw = 0;
    for (auto& g : bolt_) { double wgt = g.width * g.glow * std::hypot(g.bx - g.ax, g.by - g.ay); sx += (g.ax + g.bx) * 0.5 * wgt; sy += (g.ay + g.by) * 0.5 * wgt; sw += wgt; }
    if (sw > 0) { boltLight_[0] = (float)(sx / sw); boltLight_[1] = (float)(sy / sw); }
    if (!bolt_.empty() && boltBuf_) Upload(boltBuf_.Get(), bolt_.data(), bolt_.size() * sizeof(GpuSegment));
}

static double g_wfStart = 0;
// GPU time per pass: timestamps at the pass borders, read back four frames late (the queries are cheap)
void Weather::ProfBegin() {
    auto* ctx = g_gpu.ctx.Get();
    tk_ = tFrame_ % kProfRing;
    if (!tDisjoint_[0]) {
        D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, qt{D3D11_QUERY_TIMESTAMP, 0};
        for (int i = 0; i < kProfRing; i++) { g_gpu.device->CreateQuery(&qd, &tDisjoint_[i]); for (auto& q : tStamp_[i]) g_gpu.device->CreateQuery(&qt, &q); }
    }
    ctx->Begin(tDisjoint_[tk_].Get());
    ctx->End(tStamp_[tk_][0].Get());
}
void Weather::ProfMark(int pass) { g_gpu.ctx->End(tStamp_[tk_][pass + 1].Get()); }

void Weather::AddSplat(float x, float y, float r) {
    if (splats_.size() >= 8) splats_.erase(splats_.begin());
    SnowSplat sp{};
    sp.x = std::clamp(x, 8.0f, (float)w_ - 8.0f);
    sp.y = std::clamp(y, 8.0f, (float)h_ - 8.0f);
    sp.r = std::clamp(r * 1.18f, 16.0f * dpi_, 110.0f * dpi_);
    sp.age = 0;
    sp.life = 11.0f + rng_.Range(0.0f, 5.0f);
    sp.aspect = rng_.Range(0.85f, 1.15f);
    sp.angle = rng_.Range(0.0f, 6.2831853f);
    sp.seed = rng_.Next();
    splats_.push_back(sp);
    // Wet slush splash droplets on the glass around the impact
    glass_.Splash(sp.x, sp.y, 0.85f, sp.r * 0.55f);
    bursts.push_back({sp.x, sp.y, 0, -40.0f * dpi_, 14.0f, sp.r * 0.5f, 260.0f * dpi_, 0});
    audio::SnowSplat((sp.x / std::max((float)w_, 1.0f) - 0.5f) * 1.4f);
}

void Weather::Frame(ID3D11RenderTargetView* target, DesktopCapture* cap, WindowTracker& tracker,
                    float paperWhite, double dt, POINT cursor, ID3D11ShaderResourceView* lyrics, float glow, bool behindGlass,
                    ID3D11ShaderResourceView* letters, const Settings* overrideSettings, bool hdrActive) {
    if (lyrics && !letters) letters = lyrics;   // older layer without a separate letters target
    auto* ctx = g_gpu.ctx.Get();
    const Settings& s = overrideSettings ? *overrideSettings : g_sky.eff;
    frame_++;
    float fdt = (float)std::min(dt, 0.05);

    const float rainNow = Clamp01(s.rain * g_sky.musicRain);
    POINT cur{cursor.x - monitorRect.left, cursor.y - monitorRect.top};
    bool onThis = cur.x >= 0 && cur.y >= 0 && cur.x < w_ && cur.y < h_;
    GlassParams gp;
    gp.rain = rainNow; gp.amount = s.glass; gp.dropSize = Lerp(0.5f, 1.8f, s.dropSize);
    gp.stickiness = s.stickiness * (1 - 0.6f * g_sky.musicBass); gp.slideSpeed = s.slideSpeed * (1 + g_sky.musicBass);   // bass shakes drops loose
    gp.beads = s.beads; gp.wind = g_sky.windNow;
    gp.snow = s.snow; gp.frostMelt = g_sky.frostMelt;
    gp.cursorAttract = s.cursorInteracts && s.cursorAttract && onThis;
    gp.cursorX = onThis ? (float)cur.x : -1e5f;
    gp.cursorY = onThis ? (float)cur.y : -1e5f;
    if (frame_ == 1 && s.glass > 0.01f)
        for (int i = 0; i < 240; i++) glass_.Step(0.05f, gp);   // 12 s of rain: a pane that has been wet a while (Step clamps dt to 0.05)
    // --fixed-step: the glass sim advances in fixed 1/60 s steps locked to sky time with a constant wind, so two
    // snapshot runs show the very same drops (before/after comparisons)
    static const bool fixedStep = TestArg(L"--fixed-step", 0) > 0;
    if (fixedStep) {
        gp.wind = s.wind;
        while (simTime_ + 1.0 / 60 <= g_sky.time) { glass_.Step(1.0f / 60, gp); simTime_ += 1.0 / 60; }
    } else if (stepJob_.valid()) {
        double w0 = NowSeconds();
        stepJob_.get();               // the step started at the end of the last frame ran beside the GPU work
        double waited = (NowSeconds() - w0) * 1000;
        if (waited > 3) LOG("weather %d: waited %.1f ms for the glass step (%zu drops)", index, waited, glass_.Count());
    } else {
        glass_.Step(fdt, gp);
    }
    if (g_sky.shakeSerial != shakeSeen_) { shakeSeen_ = g_sky.shakeSerial; glass_.Shake(g_sky.shake); }
    // thunder rattles the pane when its sound arrives (as in audio.cpp): only close, strong strikes
    if (g_sky.strike.time != thunderFor_) {
        thunderFor_ = g_sky.strike.time;
        const Strike& st = g_sky.strike;
        float close = Clamp01(1.0f - st.distance / 0.55f);
        thunderStr_ = Clamp01(close * std::sqrt(close) * st.strength * s.thunderShake * (st.monitor == index ? 1.0f : 0.6f));
        thunderAt_ = thunderStr_ > 0.03f ? st.time + 0.08 + (double)st.distance * st.distance * 7.0 : -1;
    }
    if (thunderAt_ >= 0 && g_sky.time >= thunderAt_) {
        glass_.Shake(thunderStr_);
        thunderKick_ = thunderStr_;
        thunderAt_ = -1;
        // Loud close thunder snaps hanging icicles off snow-covered window ledges
        if (thunderStr_ > 0.28f && (s.snow > 0.01f || g_sky.snowWet > 0.01f || !pileCpu_.empty())) {
            for (const auto& sp : spans_) {
                if (sp.slot == 0 || sp.slot >= (uint32_t)kWindowSlots || sp.x1 - sp.x0 < 40.0f * dpi_) continue;
                float midX = 0.5f * (sp.x0 + sp.x1);
                bursts.push_back({midX, sp.y + 6.0f * dpi_, rng_.Range(-40.0f, 40.0f) * dpi_, 40.0f * dpi_,
                                  std::clamp((sp.x1 - sp.x0) / (90.0f * dpi_), 2.0f, 8.0f), (sp.x1 - sp.x0) * 0.42f, 65.0f * dpi_, 5.0f});
                audio::IcicleSnap((midX / std::max((float)w_, 1.0f) - 0.5f) * 1.4f);
                if (bursts.size() >= kMaxSnowBursts) break;
            }
        }
    }
    thunderKick_ *= std::exp(-fdt * 1.6f);
    if (lastWater_ > 0.01f && gp.amount < lastWater_ - 0.001f) glass_.Thin(gp.amount / lastWater_);
    lastWater_ = gp.amount;

    // window ledges on this monitor, plus the ground (top of the taskbar)
    spans_.clear();
    spans_.push_back({0, (float)w_, (float)(workRect.bottom - monitorRect.top), 0, 0});
    if (s.windowsAreRoofs || s.snow > 0.001f || g_sky.snowWet > 0.01f) {
        for (auto& sp : tracker.Spans()) {
            float x0 = (float)(sp.x0 - monitorRect.left), x1 = (float)(sp.x1 - monitorRect.left), y = (float)(sp.y - monitorRect.top);
            if (x1 <= 0 || x0 >= w_ || y <= 0 || y >= h_) continue;
            spans_.push_back({std::max(x0, 0.0f), std::min(x1, (float)w_), y, (uint32_t)sp.slot, (float)(sp.originX - monitorRect.left)});
            if (spans_.size() >= kMaxSpans) break;
        }
    }
    Upload(spanBuf_.Get(), spans_.data(), spans_.size() * sizeof(GpuSpan));

    double now = g_sky.time;
    float flash = g_sky.Flash(now);
    if (g_sky.strike.time != boltBuiltFor_) { boltBuiltFor_ = g_sky.strike.time; BuildBolt(); }

    if (!onThis) lastCursorInit_ = false;
    {   // Smooth damped cursor depth parallax (subtle shift across rain/snow/haze/clouds)
        float tx = (onThis && s.parallax > 0.001f) ? (((float)cur.x / std::max(w_, 1) - 0.5f) * 2.0f) * s.parallax * 26.0f * dpi_ : 0.0f;
        float ty = (onThis && s.parallax > 0.001f) ? (((float)cur.y / std::max(h_, 1) - 0.5f) * 2.0f) * s.parallax * 18.0f * dpi_ : 0.0f;
        parallax_[0] = Approach(parallax_[0], tx, 5.5f, fdt);
        parallax_[1] = Approach(parallax_[1], ty, 5.5f, fdt);
    }
    float cvx = 0, cvy = 0;
    const float v = Clamp01(s.clarity);
    const float frostVal = Clamp01((s.snow - 0.02f) * 4.0f) * Clamp01(0.3f + s.fog * 2.5f) * (1.0f - v) * (1.0f - v);
    // breathing on the glass: middle mouse held
    const bool breathHeld = s.breath && s.cursorInteracts && onThis && (GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0;
    breathT_ = breathHeld ? 10.0f : std::max(0.0f, breathT_ - fdt);
    if (frostVal > 0.01f) { iceTail_ = 90.0f; coldTime_ += fdt; }
    else { iceTail_ = std::max(0.0f, iceTail_ - fdt); coldTime_ = std::max(0.0f, coldTime_ - fdt * 0.5f); }
    bool wiped = false;
    float wipeSeg[4] = {};
    if (onThis && lastCursorInit_) {
        cvx = (float)(cur.x - lastCursor_.x) / std::max(fdt, 1e-3f);
        cvy = (float)(cur.y - lastCursor_.y) / std::max(fdt, 1e-3f);
        if (s.cursorInteracts && (cur.x != lastCursor_.x || cur.y != lastCursor_.y) && (s.fog > 0.01f || frostVal > 0.01f || breathT_ > 0 || iceTail_ > 0)) {
            // wiping condensation, breath or frost leaves water along the edges of the path
            float water = std::max(std::max(Clamp01(s.fog * 3.0f) * (1.0f - 0.9f * v), frostVal * 0.8f), breathT_ > 0 ? 0.6f : 0.0f);
            glass_.Finger((float)lastCursor_.x, (float)lastCursor_.y, (float)cur.x, (float)cur.y, 34.0f * dpi_, water);
            wiped = true; wipeSeg[0] = (float)lastCursor_.x; wipeSeg[1] = (float)lastCursor_.y; wipeSeg[2] = (float)cur.x; wipeSeg[3] = (float)cur.y;
        }
    }
    if (onThis) { lastCursor_ = cur; lastCursorInit_ = true; }
    if (g_sky.clearSerial != clearSeen_) {   // "clear the glass": no drops, and a wipe across the whole pane for the fog
        clearSeen_ = g_sky.clearSerial;
        glass_.Clear();
        glass_.drops.clear();
        const float step = 40.0f * dpi_;
        for (float y = 0; y < (float)h_ + step; y += step) glass_.Finger(-step, y, (float)w_ + step, y, 50.0f * dpi_);
    }

    FrameCB c{};
    c.screen[0] = (float)w_; c.screen[1] = (float)h_; c.time = (float)std::fmod(g_sky.time, 36000.0); c.dt = fdt;
    c.cursor[0] = (float)cur.x; c.cursor[1] = (float)cur.y; c.cursorVel[0] = cvx; c.cursorVel[1] = cvy;
    const float veil = 1.0f - 0.92f * v;                 // fog, mist, haze
    c.paperWhite = paperWhite; c.wind = g_sky.windNow; c.flash = flash; c.darkness = s.darkness * (1.0f - 0.85f * v) * g_sky.lookDark;
    if (g_sky.nightK > 0.003f) c.darkness = std::min(0.92f, c.darkness + g_sky.nightK * 0.42f * (1.0f - 0.7f * v));   // night
    c.rainAmount = rainNow; c.rainSpeed = s.rainSpeed; c.rainLength = s.rainLength; c.splashes = s.splashes;
    c.snowAmount = s.snow; c.snowSize = s.snowSize; c.bokeh = s.bokeh;
    c.pileMax = s.snowPile <= 0.001f ? 0.0f : Lerp(6.0f, 46.0f, s.snowPile) * dpi_;
    c.glassAmount = s.glass; c.refraction = s.refraction * Lerp(1.0f, 0.4f, v) * (1 + 0.2f * g_sky.musicBass);
    c.snowWet = g_sky.snowWet; c.rainPhase = (float)std::fmod(g_sky.rainPhase, 10000.0);
    c.vignette = s.vignette * (1.0f - 0.75f * v); c.spanCount = (uint32_t)spans_.size();
    c.rainActive = (uint32_t)(std::pow(rainNow, 1.3f) * kMaxRain * std::min(1.0f, (float)w_ * h_ / (2560.0f * 1440.0f) + 0.25f));
    c.snowActive = (uint32_t)(std::pow(s.snow, 1.2f) * kMaxSnow * std::min(1.0f, (float)w_ * h_ / (2560.0f * 1440.0f) + 0.25f));
    if (s.keepFocusClear && tracker.foreground.right > tracker.foreground.left) {
        c.focusRect[0] = (float)(tracker.foreground.left - monitorRect.left); c.focusRect[1] = (float)(tracker.foreground.top - monitorRect.top);
        c.focusRect[2] = (float)(tracker.foreground.right - monitorRect.left); c.focusRect[3] = (float)(tracker.foreground.bottom - monitorRect.top);
    }
    c.cursorActive = (s.cursorInteracts && onThis) ? 1.0f : 0.0f;
    c.roofs = s.windowsAreRoofs ? 1.0f : 0.0f;
    c.boltAge = (float)(now - g_sky.strike.time);
    c.boltDist = g_sky.strike.distance;
    c.frame = frame_; c.cols = (uint32_t)cols_;
    c.captureValid = (cap && cap->available) ? 1.0f : 0.0f;
    c.dpi = dpi_;
    Upload(cb_.Get(), &c, sizeof c);
    GlassCB gc{};
    gc.contact = Lerp(0.35f, 1.2f, s.roundness); gc.ior = 1.26f; gc.lensK = 0.9f; gc.specular = s.specular * 2;
    gc.rimDark = s.rimDark * (1.0f - 0.5f * v); gc.dispersion = s.dispersion; gc.dropLod = s.dropBlur * 3 * (1.0f - v); gc.mist = s.mist * veil;
    gc.innerFog = Clamp01(s.fog * veil * g_sky.musicFog); gc.fogGlow = s.fogGlow; gc.dirt = s.dirt * (1.0f - 0.8f * v); gc.focus = s.focus * (1.0f - v) * (1.0f - v);
    gc.opacity = Lerp(1.0f, 0.4f, v); gc.shade = s.shading; gc.haze = s.haze * veil * g_sky.musicFog * g_sky.lookHaze; gc.dropAlpha = Lerp(1.0f, 0.62f, v * v);
    gc.groundY = (float)(workRect.bottom - monitorRect.top); gc.reflect = s.reflect * (1.0f - v) * (1.0f - 0.6f * v) * (1.0f - Clamp01(s.snow * 2.5f));
    gc.refog = Lerp(0.05f, 1.6f, s.fogRegrow); gc.edgeGlow = 1.0f; gc.support = 1.35f; gc.irregular = 1.0f;
    { float hx, hy; gc.scoopHover = snowman::HoverGlow(monitorRect, hx, hy); }
    gc.lyricsMode = lyrics ? (behindGlass ? 1.0f : 2.0f) : 0.0f; gc.glow = glow; gc.quality = s.dropQuality > 0 ? 1.0f : 0.0f;
    gc.hazeOff = (float)std::fmod(g_sky.hazeOff, 1000.0);
    gc.showInCap = (cap && cap->compensate) ? 1.0f : 0.0f;
    gc.reflectK = s.reflectStrength;
    gc.parallax[0] = parallax_[0]; gc.parallax[1] = parallax_[1];
    gc.hdrPeak = hdrActive ? std::clamp(3.2f / std::max(paperWhite, 0.8f), 1.4f, 3.0f) : 1.0f;
    Upload(glassCb_.Get(), &gc, sizeof gc);

    // hail, the sun after a storm, ground fog, time of day: everything here is zero (and its passes are skipped) unless asked for
    auto ss01 = [](float a0, float b0, float x) { float t = Clamp01((x - a0) / (b0 - a0)); return t * t * (3 - 2 * t); };
    SkyCB sk{};
    const bool dayOn = s.dayNight || g_sky.nightK > 0.003f || g_sky.twilightK > 0.003f;
    const float areaK = std::min(1.0f, (float)w_ * h_ / (2560.0f * 1440.0f) + 0.25f);
    const float fogDens = s.groundFog * (1.0f - 0.85f * g_sky.fogLift) * (1.0f - 0.9f * v);
    float sunAmt = std::max(s.sun, 0.9f * g_sky.sunBreak) * (1.0f - 0.9f * v);
    if (s.groundFog > 0.02f) sunAmt *= 0.75f + 0.5f * g_sky.fogLift;                  // the sun gets stronger as the fog burns off
    sunAmt = Clamp01(sunAmt) * g_sky.daylight;
    float sunH = s.sunHeight;
    float sunSide = s.sunSide;
    if (dayOn) { sunH = Clamp01(g_sky.dayElev / 55.0f); sunSide = g_sky.morning ? -1.0f : 1.0f; }
    sk.sunPx[0] = sunSide < 0 ? -0.16f * w_ : 1.16f * w_; sk.sunPx[1] = Lerp(0.82f, -0.28f, sunH) * h_;
    sk.sun = sunAmt; sk.sunHeight = sunH;
    sk.rainbow = sunAmt * (1.0f - ss01(0.45f, 0.8f, sunH)) * ss01(0.25f, 0.6f, s.glass);
    sk.glint = sunAmt; sk.flare = sunAmt * 0.8f;
    sk.fog = fogDens; sk.fogWarm = Clamp01(sunAmt * 1.3f); sk.fogOff = (float)std::fmod(g_sky.hazeOff, 1000.0);
    sk.night = dayOn ? g_sky.nightK : 0.0f; sk.twilight = dayOn ? g_sky.twilightK : 0.0f; sk.morning = sunSide < 0 ? 1.0f : 0.0f;
    sk.nightCol[0] = 0.03f; sk.nightCol[1] = 0.06f; sk.nightCol[2] = 0.2f;
    {   // the colour of the sun: low is orange, high is pale
        float k = ss01(0.0f, 0.7f, sunH);
        sk.sunCol[0] = 1.0f; sk.sunCol[1] = Lerp(0.55f, 0.9f, k); sk.sunCol[2] = Lerp(0.25f, 0.74f, k);
    }
    sk.hailAmt = s.hail; sk.hailSize = s.hailSize;
    sk.hailActive = s.hail > 0.003f ? (uint32_t)(std::pow(Clamp01(s.hail), 1.2f) * kMaxHail * areaK) : 0u;
    sk.clouds = Clamp01(std::max(s.stormClouds, s.storm * 0.45f)) * (1.0f - 0.85f * v);
    Upload(skyCb_.Get(), &sk, sizeof sk);
    if (sk.hailActive > 0) hailDrain_ = 3.0f; else hailDrain_ = std::max(0.0f, hailDrain_ - fdt);
    const bool hailOn = sk.hailActive > 0 || hailDrain_ > 0;
    const bool fogOn = sk.fog > 0.003f, sunOn = sk.sun > 0.003f, gradeOn = sk.night > 0.003f || sk.twilight > 0.003f, cloudsOn = sk.clouds > 0.003f;
    {
        ID3D11Buffer* skb[] = {skyCb_.Get()};
        ctx->VSSetConstantBuffers(6, 1, skb);
        ctx->PSSetConstantBuffers(6, 1, skb);
        ctx->CSSetConstantBuffers(6, 1, skb);
    }

    // the words in the weather: everything here is scaled by "weather on the words" and thinned by viewability
    if (lyrics && !fxReady_) fxReady_ = FxInit();
    const bool fxOn = lyrics && fxReady_;
    const float lw = Clamp01(s.lyricWeather);
    FxCB fx{};
    fx.boltOn = (g_sky.strike.monitor == index && !bolt_.empty()) ? 1.0f : 0.0f;
    fx.boltPos[0] = boltLight_[0]; fx.boltPos[1] = boltLight_[1];
    fx.fx = fxOn ? lw : 0.0f;
    fx.hasLyrics = fxOn ? 1.0f : 0.0f;
    fx.scrim = fxOn ? Clamp01(s.lyricScrim) * (1.0f - 0.3f * v) : 0.0f;
    fx.swirl = g_sky.musicSwirl;
    fx.capMax = s.snowPile <= 0.001f ? 0.0f : Lerp(4.0f, 11.0f, s.snowPile) * dpi_ * (1.0f - 0.5f * v);
    fx.frost = frostVal;
    fx.sparkle = 1.0f - 0.6f * v;
    fx.ghost = lw * (1.0f - v);
    fx.wetBeads = fxOn ? lw * Clamp01(rainNow * 2.5f) * 0.6f : 0.0f;
    fx.melt = fxOn ? 1.6f * lw : 0.0f;
    fx.maskSize[0] = (float)qw_; fx.maskSize[1] = (float)qh_;
    fx.lyricLight = lw * (1.0f - 0.4f * v) * g_sky.musicLight;
    fx.musicSill = std::max(g_sky.musicSill, thunderKick_ * 1.5f);   // thunder ripples the sill too
    fx.keepPiles = g_sky.eff.snowmen ? 1.0f : 0.0f;   // snow you want to scoop must not fly off as the cursor comes near
    fx.pulse[0] = w_ * 0.5f; fx.pulse[1] = h_ * 0.45f;
    fx.pulse[2] = (float)(g_sky.time - g_sky.pulseAt); fx.pulse[3] = g_sky.pulseStr;
    for (int i = 0; i < 3; i++) { fx.lookTint[i] = g_sky.lookTint[i] * g_sky.dayTint[i]; fx.boltTint[i] = g_sky.boltTint[i]; }
    Upload(fxCb_.Get(), &fx, sizeof fx);

    // visible windows on this monitor, front to back: shadows, depth layers, sunlit & wet bezels
    WinCB wc{};
    wc.shadow = s.windowShadows; wc.depth = s.windowDepth;
    wc.foggedLyrics = (lyrics && strcmp(kinetic::CurrentLook().direction, "Fogged Glass") == 0) ? 1.0f : 0.0f;
    if (s.windowShadows > 0.001f || s.windowDepth > 0.001f || s.sun > 0.003f || g_sky.sunBreak > 0.003f || (rainNow > 0.08f && s.windowsAreRoofs)) {
        for (const RECT& r : tracker.Windows()) {
            if (r.right <= monitorRect.left || r.left >= monitorRect.right || r.bottom <= monitorRect.top || r.top >= monitorRect.bottom) continue;
            if (wc.count >= (uint32_t)kMaxWinRects) break;
            float* d = wc.rect[wc.count++];
            d[0] = (float)(r.left - monitorRect.left); d[1] = (float)(r.top - monitorRect.top);
            d[2] = (float)(r.right - monitorRect.left); d[3] = (float)(r.bottom - monitorRect.top);
        }
    }
    Upload(winCb_.Get(), &wc, sizeof wc);
    ctx->PSSetConstantBuffers(4, 1, winCb_.GetAddressOf());

    ID3D11Buffer* cbs[] = {cb_.Get()};
    ID3D11Buffer* glassCbs[] = {glassCb_.Get()};
    ID3D11Buffer* fxCbs[] = {fxCb_.Get()};
    ctx->VSSetConstantBuffers(2, 1, glassCbs);
    ctx->PSSetConstantBuffers(2, 1, glassCbs);
    ctx->CSSetConstantBuffers(3, 1, fxCbs);
    ctx->VSSetConstantBuffers(3, 1, fxCbs);
    ctx->PSSetConstantBuffers(3, 1, fxCbs);
    ID3D11ShaderResourceView* nullSrv[16] = {};
    ID3D11UnorderedAccessView* nullUav[4] = {};
    ctx->CSSetConstantBuffers(0, 1, cbs);
    ctx->VSSetConstantBuffers(0, 1, cbs);
    ctx->PSSetConstantBuffers(0, 1, cbs);
    ID3D11SamplerState* samps[] = {g_gpu.linearClamp.Get(), g_gpu.pointClamp.Get(), g_gpu.linearWrap.Get(), g_gpu.linearClamp.Get()};
    ctx->PSSetSamplers(0, 4, samps);
    ctx->VSSetSamplers(0, 4, samps);
    ctx->CSSetSamplers(0, 4, samps);
    D3D11_VIEWPORT vp{0, 0, (float)w_, (float)h_, 0, 1};
    D3D11_VIEWPORT qv{0, 0, (float)qw_, (float)qh_, 0, 1};
    ctx->RSSetState(g_gpu.raster.Get());
    ctx->IASetInputLayout(nullptr);

    // --- the lyric layer at quarter resolution: light (mipped, for lighting and shafts) and occupancy
    // (for collisions), then where its light comes from on average
    if (fxOn) {
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->RSSetViewports(1, &qv);
        ctx->OMSetRenderTargets(1, maskRtv_.GetAddressOf(), nullptr);
        ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
        ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("lyricfx.hlsl", "PS_Mask"), nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &letters);   // occupancy from the sharp letters, not the bloomed layer
        ID3D11ShaderResourceView* bloomQ = kinetic::BloomSrv();   // its glow lights the weather too (null: off)
        ctx->PSSetShaderResources(1, 1, bloomQ ? &bloomQ : &nullSrv[0]);
        ctx->Draw(3, 0);
        ctx->PSSetShaderResources(0, 2, nullSrv);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ctx->GenerateMips(maskSrv_.Get());
        ctx->CSSetShaderResources(9, 1, maskSrv_.GetAddressOf());
        ctx->CSSetUnorderedAccessViews(0, 1, centroidUav_.GetAddressOf(), nullptr);
        ctx->CSSetShader(g_gpu.CS("lyricfx.hlsl", "CS_Centroid"), nullptr, 0);
        ctx->Dispatch(1, 1, 1);
        ctx->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
    }
    // t8..t10 for every weather shader: lyric layer, mask, snow caps (black when there are no lyrics)
    auto bindFx = [&]() {
        ID3D11ShaderResourceView* f[3] = {lyrics ? letters : blackSrv_.Get(), fxOn ? maskSrv_.Get() : blackSrv_.Get(),
                                          fxOn ? capSrv_[capCur_].Get() : blackSrv_.Get()};
        ctx->CSSetShaderResources(8, 3, f);
        ctx->PSSetShaderResources(8, 3, f);
    };
    bindFx();

    // --- snow shed from windows that moved fast, closed or resized: turn their pile into falling clumps
    for (auto& e : tracker.Sheds()) pendingSheds_.push_back(e);
    if (!pendingSheds_.empty()) {
        // handled by one compute dispatch per slot; the shader reads the slot's heights, spawns debris, clears them
        for (auto& e : pendingSheds_) {
            struct { uint32_t slot; float originX; float y; float vx; } shed{(uint32_t)e.slot, (float)(e.rect.left - monitorRect.left),
                                                                          (float)(e.rect.top - monitorRect.top), e.vx};
            Upload(shedCb_.Get(), &shed, sizeof shed);
            ID3D11Buffer* both[] = {cb_.Get(), shedCb_.Get()};
            ctx->CSSetConstantBuffers(0, 2, both);
            ID3D11UnorderedAccessView* u[] = {heightUav_.Get(), debrisUav_.Get()};
            ctx->CSSetUnorderedAccessViews(1, 2, u, nullptr);   // gHeights u1, gDebrisRW u2 (snow.hlsl)
            ctx->CSSetShader(g_gpu.CS("snow.hlsl", "CS_Shed"), nullptr, 0);
            ctx->Dispatch((cols_ + 63) / 64, 1, 1);
            if (e.slot > 0 && e.slot < kWindowSlots && (s.snow > 0.01f || s.snowPile > 0.1f))
                audio::IcicleSnap(((0.5f * (e.rect.left + e.rect.right) - monitorRect.left) / std::max((float)w_, 1.0f) - 0.5f) * 1.4f);
        }
        pendingSheds_.clear();
        ctx->CSSetUnorderedAccessViews(1, 2, nullUav, nullptr);
        ctx->CSSetConstantBuffers(0, 1, cbs);
    }

    // --- letters to dust: spawn from this frame's events, then move what is alive (skipped when there is nothing)
    if (fxOn) {
        kinetic::Shatter ev[8];
        int nev = kinetic::TakeShatters(ev, 8);
        if (nev > 0 && fragUav_) {
            struct { uint32_t base, max, pad[2]; float e[16][4]; } fc{};
            fc.base = fragCursor_; fc.max = (uint32_t)kMaxFrag;
            for (int i = 0; i < nev; i++) {
                fc.e[i * 2][0] = ev[i].x0; fc.e[i * 2][1] = ev[i].y0; fc.e[i * 2][2] = ev[i].x1; fc.e[i * 2][3] = ev[i].y1;
                fc.e[i * 2 + 1][0] = ev[i].count; fc.e[i * 2 + 1][1] = ev[i].u0; fc.e[i * 2 + 1][2] = ev[i].u1;
            }
            Upload(fragCb_.Get(), &fc, sizeof fc);
            ID3D11Buffer* both[] = {cb_.Get(), fragCb_.Get()};
            ctx->CSSetConstantBuffers(0, 2, both);
            ctx->CSSetUnorderedAccessViews(0, 1, fragUav_.GetAddressOf(), nullptr);
            ctx->CSSetShader(g_gpu.CS("lyricfx.hlsl", "CS_FragSpawn"), nullptr, 0);
            ctx->Dispatch(1, (UINT)nev, 1);
            ctx->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
            ctx->CSSetConstantBuffers(0, 1, cbs);
            fragCursor_ = (fragCursor_ + (uint32_t)nev * 64u) % (uint32_t)kMaxFrag;
            fragLive_ = 90;
        }
        if (fragLive_ > 0) {
            fragLive_--;
            ID3D11Buffer* both2[] = {cb_.Get(), fragCb_.Get()};
            ctx->CSSetConstantBuffers(0, 2, both2);
            ctx->CSSetUnorderedAccessViews(0, 1, fragUav_.GetAddressOf(), nullptr);
            ctx->CSSetShader(g_gpu.CS("lyricfx.hlsl", "CS_FragSim"), nullptr, 0);
            ctx->Dispatch((kMaxFrag + 255) / 256, 1, 1);
            ctx->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
            ctx->CSSetConstantBuffers(0, 1, cbs);
        }
    } else kinetic::TakeShatters(nullptr, 0);

    // --- windows ploughing through snow on taskbar/other ledges as they drag across
    if (s.windowsAreRoofs && !tracker.Ploughs().empty() && (s.snow > 0.01f || g_sky.snowWet > 0.01f || s.snowPile > 0.01f)) {
        for (const auto& pl : tracker.Ploughs()) {
            float pL = (float)(pl.prev.left - monitorRect.left), pR = (float)(pl.prev.right - monitorRect.left);
            float cL = (float)(pl.cur.left - monitorRect.left), cR = (float)(pl.cur.right - monitorRect.left);
            float cT = (float)(pl.cur.top - monitorRect.top), cB = (float)(pl.cur.bottom - monitorRect.top);
            if (cR <= 0 || cL >= w_ || cB <= 0 || cT >= h_) continue;
            float dxL = cL - pL, dxR = cR - pR;
            for (const auto& sp : spans_) {
                // Only plough ledges vertically overlapped by this moving window (not its own top edge)
                if (sp.y < cT + 14.0f * dpi_ || sp.y > cB + 12.0f * dpi_) continue;
                if (cR <= sp.x0 || cL >= sp.x1) continue;
                float sweep0 = 0, sweep1 = 0, ridgeX = 0, pushDir = 0;
                if (dxR > 2.0f) { sweep0 = std::max(sp.x0, pR - 6.0f * dpi_); sweep1 = std::min(sp.x1, cR); ridgeX = cR; pushDir = 1.0f; }
                else if (dxL < -2.0f) { sweep0 = std::max(sp.x0, cL); sweep1 = std::min(sp.x1, pL + 6.0f * dpi_); ridgeX = cL; pushDir = -1.0f; }
                if (sweep1 - sweep0 > 1.5f) {
                    if (edits.size() + 2 <= kMaxSnowEdits) {
                        edits.push_back({sp.slot, sp.originX, sweep0, sweep1, 12.0f * dpi_, {}});
                        float r0 = std::clamp(ridgeX + (pushDir > 0 ? 0.0f : -18.0f * dpi_), sp.x0, sp.x1);
                        float r1 = std::clamp(ridgeX + (pushDir > 0 ? 18.0f * dpi_ : 0.0f), sp.x0, sp.x1);
                        if (r1 - r0 > 2.0f) edits.push_back({sp.slot, sp.originX, r0, r1, -4.5f * dpi_, {}});
                    }
                    if (bursts.size() < kMaxSnowBursts && std::fabs(pl.vx) > 120.0f * dpi_)
                        bursts.push_back({ridgeX, sp.y - 4.0f * dpi_, pushDir * std::min(std::fabs(pl.vx) * 0.45f, 360.0f * dpi_), -60.0f * dpi_,
                                          4.0f, 10.0f * dpi_, 130.0f * dpi_, 0});
                }
            }
        }
    }

    // --- snowball splats on the glass pane: age, melt, and occasionally drip meltwater down the glass
    {
        SplatCB spCb{};
        for (size_t si = 0; si < splats_.size();) {
            auto& sp = splats_[si];
            sp.age += fdt * (1.0f + s.rain * 2.2f);
            if (sp.age >= sp.life) { splats_.erase(splats_.begin() + si); continue; }
            if (sp.age > 1.2f && rng_.F() < fdt * (1.2f + s.rain * 2.5f)) {
                float dx = rng_.Range(-sp.r * 0.55f, sp.r * 0.55f);
                glass_.Splash(sp.x + dx, sp.y + sp.r * 0.45f, 0.25f, 4.0f * dpi_);
            }
            if (spCb.count < 8) {
                uint32_t k = spCb.count++;
                spCb.pos[k][0] = sp.x; spCb.pos[k][1] = sp.y; spCb.pos[k][2] = sp.r; spCb.pos[k][3] = sp.age;
                spCb.meta[k][0] = (float)(sp.seed & 1023u) * 0.061f;
                spCb.meta[k][1] = sp.life; spCb.meta[k][2] = sp.aspect; spCb.meta[k][3] = sp.angle;
            }
            si++;
        }
        Upload(splatCb_.Get(), &spCb, sizeof spCb);
        ctx->PSSetConstantBuffers(7, 1, splatCb_.GetAddressOf());
    }

    // --- the snowmen's work on the piles: snow scooped up or thrown back, clumps flung out
    if (!edits.empty() || !bursts.empty()) {
        size_t ne = std::min(edits.size(), (size_t)kMaxSnowEdits), nb = std::min(bursts.size(), (size_t)kMaxSnowBursts);
        if (ne) Upload(editBuf_.Get(), edits.data(), ne * sizeof(SnowEdit));
        if (nb) Upload(burstBuf_.Get(), bursts.data(), nb * sizeof(SnowBurst));
        ID3D11ShaderResourceView* srvs[] = {editSrv_.Get(), burstSrv_.Get()};
        ctx->CSSetShaderResources(2, 2, srvs);
        ID3D11UnorderedAccessView* u[] = {heightUav_.Get(), debrisUav_.Get()};
        ctx->CSSetUnorderedAccessViews(1, 2, u, nullptr);
        if (ne) {
            ctx->CSSetShader(g_gpu.CS("snow.hlsl", "CS_Carve"), nullptr, 0);
            ctx->Dispatch((cols_ + 63) / 64, (UINT)ne, 1);
            for (size_t k = 0; k < ne; k++) { ApplyEditCpu(edits[k]); recentEdits_.push_back({frame_, edits[k]}); }
        }
        if (nb) {
            ctx->CSSetShader(g_gpu.CS("snow.hlsl", "CS_Burst"), nullptr, 0);
            ctx->Dispatch(1, (UINT)nb, 1);
        }
        ctx->CSSetUnorderedAccessViews(1, 2, nullUav, nullptr);
        ctx->CSSetShaderResources(2, 2, nullSrv);
    }
    edits.clear();
    bursts.clear();

    // --- simulation (compute) â€” skip idle dispatches when weather is off!
    if (c.rainActive > 0) rainDrain_ = 180; else if (rainDrain_ > 0) rainDrain_--;
    if (c.snowActive > 0) snowDrain_ = 360; else if (snowDrain_ > 0) snowDrain_--;
    {
        ID3D11ShaderResourceView* srvs[] = {spanSrv_.Get()};
        ctx->CSSetShaderResources(0, 1, srvs);
        if (c.rainActive > 0 || rainDrain_ > 0) {
            ID3D11UnorderedAccessView* u[] = {rainUav_.Get(), heightUav_.Get()};
            ctx->CSSetUnorderedAccessViews(0, 2, u, nullptr);
            ctx->CSSetShader(g_gpu.CS("rain.hlsl", "CS_Rain"), nullptr, 0);
            uint32_t nRain = rainDrain_ > 0 && c.rainActive == 0 ? kMaxRain : std::min<uint32_t>(kMaxRain, std::max(c.rainActive + 256, 256u));
            ctx->Dispatch((nRain + 255) / 256, 1, 1);
            ctx->CSSetUnorderedAccessViews(0, 2, nullUav, nullptr);
        }

        if (hailOn) {
            ID3D11ShaderResourceView* hs[] = {spanSrv_.Get(), heightSrv_.Get()};
            ctx->CSSetShaderResources(0, 2, hs);                       // ledges and the snow on them (read only)
            ctx->CSSetUnorderedAccessViews(0, 1, hailUav_.GetAddressOf(), nullptr);
            ctx->CSSetShader(g_gpu.CS("hail.hlsl", "CS_Hail"), nullptr, 0);
            ctx->Dispatch(kMaxHail / 256, 1, 1);
            ctx->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
            ctx->CSSetShaderResources(1, 1, nullSrv);
        }

        if (c.snowActive > 0 || snowDrain_ > 0) {
            ID3D11UnorderedAccessView* u2[] = {snowUav_.Get(), heightUav_.Get(), debrisUav_.Get(), fxOn ? depositUav_.Get() : nullptr};
            ctx->CSSetUnorderedAccessViews(0, 4, u2, nullptr);
            ctx->CSSetShader(g_gpu.CS("snow.hlsl", "CS_Snow"), nullptr, 0);
            uint32_t nSnow = snowDrain_ > 0 && c.snowActive == 0 ? kMaxSnow : std::min<uint32_t>(kMaxSnow, std::max(c.snowActive + 256, 256u));
            ctx->Dispatch((nSnow + 255) / 256, 1, 1);
            ctx->CSSetUnorderedAccessViews(0, 4, nullUav, nullptr);
        }

        {
            ID3D11UnorderedAccessView* ud[] = {heightUav_.Get(), debrisUav_.Get()};
            ctx->CSSetUnorderedAccessViews(1, 2, ud, nullptr);
            ctx->CSSetShader(g_gpu.CS("snow.hlsl", "CS_Debris"), nullptr, 0);
            ctx->Dispatch((kMaxDebris + 255) / 256, 1, 1);
            ctx->CSSetShader(g_gpu.CS("snow.hlsl", "CS_Settle"), nullptr, 0);
            ctx->Dispatch((cols_ + 63) / 64, kMaxSlots, 1);
            ctx->CSSetUnorderedAccessViews(1, 2, nullUav, nullptr);
        }

        // 1D pre-smooth of snow heights -> (h, dh/dx) once per column instead of 63 taps per pixel in PS_Pile!
        {
            ID3D11ShaderResourceView* hs[] = {heightSrv_.Get()};
            ctx->CSSetShaderResources(0, 1, hs);
            ctx->CSSetUnorderedAccessViews(0, 1, pileSmoothUav_.GetAddressOf(), nullptr);
            ctx->CSSetShader(g_gpu.CS("snow.hlsl", "CS_PileSmooth"), nullptr, 0);
            ctx->Dispatch((cols_ + 63) / 64, kMaxSlots, 1);
            ctx->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
            ctx->CSSetShaderResources(0, 1, nullSrv);
        }

        if (fxOn) {
            ID3D11UnorderedAccessView* u4[] = {capUav_[1 - capCur_].Get(), depositUav_.Get(), debrisUav_.Get()};
            ctx->CSSetUnorderedAccessViews(0, 3, u4, nullptr);
            ctx->CSSetShader(g_gpu.CS("lyricfx.hlsl", "CS_Caps"), nullptr, 0);
            ctx->Dispatch((qw_ + 7) / 8, (qh_ + 7) / 8, 1);
            ctx->CSSetUnorderedAccessViews(0, 3, nullUav, nullptr);
            capCur_ = 1 - capCur_;
            bindFx();
        }
    }

    ProfMark(2);
    // high drop quality keeps the water field in 32-bit floats: smooth normals on big drops, no banding
    if (s.dropQuality != fieldQuality_) {
        fieldQuality_ = s.dropQuality;
        MakeTexture(fieldQuality_ > 0 ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT, w_, h_,
                    D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, fieldTex_, &fieldSrv_, nullptr, &fieldRtv_);
    }
    // --- water on the glass: metaball field, then the mist/condensation state
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    {
        size_t nd = std::min(glass_.drops.size(), (size_t)kMaxDropInst);
        size_t ns = std::min(glass_.stamps.size(), (size_t)kMaxStamps);
        if (nd) Upload(dropBuf_.Get(), glass_.drops.data(), nd * sizeof(DropInstance));
        if (ns) Upload(stampBuf_.Get(), glass_.stamps.data(), ns * sizeof(StampInstance));

        float zero[4] = {};
        ctx->ClearRenderTargetView(fieldRtv_.Get(), zero);
        ctx->RSSetViewports(1, &vp);
        ctx->OMSetRenderTargets(1, fieldRtv_.GetAddressOf(), nullptr);
        ctx->OMSetBlendState(g_gpu.blendAdd.Get(), nullptr, 0xffffffff);
        ctx->VSSetShaderResources(0, 1, dropSrv_.GetAddressOf());
        ctx->VSSetShader(g_gpu.VS("glass.hlsl", "VS_Field"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("glass.hlsl", "PS_Field"), nullptr, 0);
        if (nd) ctx->DrawInstanced(4, (UINT)nd, 0, 0);

        // fog state: creep back over cleared areas, then stamp this frame's trails and wipes
        int nxt = 1 - fogCur_;
        D3D11_VIEWPORT hv{0, 0, (float)(w_ / 2), (float)(h_ / 2), 0, 1};
        ctx->RSSetViewports(1, &hv);
        ctx->OMSetRenderTargets(1, fogRtv_[nxt].GetAddressOf(), nullptr);
        ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("glass.hlsl", "PS_FogUpdate"), nullptr, 0);
        ctx->PSSetShaderResources(0, 1, fogSrv_[fogCur_].GetAddressOf());
        ctx->Draw(3, 0);
        ctx->PSSetShaderResources(0, 1, nullSrv);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx->OMSetBlendState(g_gpu.blendMax.Get(), nullptr, 0xffffffff);
        ctx->VSSetShaderResources(0, 1, stampSrv_.GetAddressOf());
        ctx->VSSetShader(g_gpu.VS("glass.hlsl", "VS_Stamp"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("glass.hlsl", "PS_Stamp"), nullptr, 0);
        if (ns) ctx->DrawInstanced(4, (UINT)ns, 0, 0);
        ctx->VSSetShaderResources(0, 1, nullSrv);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        fogCur_ = nxt;
    }

    // --- frost growth and breath fog (a small grid; skipped while there is neither)
    {
        IceCB ic{};
        ic.radius = 34.0f * dpi_; ic.breathOn = breathHeld ? 1.0f : 0.0f; ic.frost = frostVal;
        ic.dt = fdt; ic.wipe = wiped ? 1.0f : 0.0f; ic.cursorOn = onThis ? 1.0f : 0.0f;
        ic.seg[0] = wipeSeg[0]; ic.seg[1] = wipeSeg[1]; ic.seg[2] = wiped ? wipeSeg[2] : (float)cur.x; ic.seg[3] = wiped ? wipeSeg[3] : (float)cur.y;
        if (!wiped) { ic.seg[0] = (float)cur.x; ic.seg[1] = (float)cur.y; }
        ic.reach = 0.02f + 0.045f * (1.0f - std::exp(-coldTime_ / 45.0f)) + 0.035f * (1.0f - std::exp(-coldTime_ / 240.0f));
        ic.vis = Clamp01(iceTail_ / 10.0f); ic.breathVis = breathT_ > 0 ? 1.0f : 0.0f;
        const bool iceOn = iceTail_ > 0 || breathT_ > 0;
        ID3D11Buffer* icb[] = {iceCb_.Get()};
        ctx->PSSetConstantBuffers(5, 1, icb);
        if (iceOn) {
            auto icePass = [&](float tick) {
                ic.tick = tick; ic.step = iceStep_++;
                Upload(iceCb_.Get(), &ic, sizeof ic);
                D3D11_VIEWPORT iv{0, 0, (float)iceW_, (float)iceH_, 0, 1};
                ctx->RSSetViewports(1, &iv);
                int to = 1 - iceCur_;
                ctx->OMSetRenderTargets(1, iceRtv_[to].GetAddressOf(), nullptr);
                ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
                ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
                ctx->PSSetShader(g_gpu.PS("glass.hlsl", "PS_IceUpdate"), nullptr, 0);
                ctx->PSSetShaderResources(0, 1, iceSrv_[iceCur_].GetAddressOf());
                ctx->Draw(3, 0);
                ctx->PSSetShaderResources(0, 1, nullSrv);
                ctx->OMSetRenderTargets(0, nullptr, nullptr);
                iceCur_ = to;
            };
            if (iceFresh_ && frostVal > 0.01f) {   // frost starting on a bare pane: --frost-age S lets it grow that long first (snapshots)
                iceFresh_ = false;
                float age = TestArg(L"--frost-age", 0);
                coldTime_ += age;
                ic.reach = 0.02f + 0.045f * (1.0f - std::exp(-coldTime_ / 45.0f)) + 0.035f * (1.0f - std::exp(-coldTime_ / 240.0f));
                ic.wipe = 0; ic.breathOn = 0;
                ic.wipe = wiped ? 1.0f : 0.0f; ic.breathOn = breathHeld ? 1.0f : 0.0f;
            }
            iceAcc_ += fdt;
            float tick = 0;
            if (iceAcc_ >= 1.0f / 12) { tick = iceAcc_; iceAcc_ = 0; }
            icePass(tick);
        } else {
            Upload(iceCb_.Get(), &ic, sizeof ic);
        }
    }

    ProfMark(3);
    // --- lyrics: flatten them (with their snow and water) onto the desktop copy, so the glass refracts them,
    // and build their bloom
    ID3D11ShaderResourceView* scene = cap && cap->srv ? cap->srv.Get() : blackSrv_.Get();
    ID3D11ShaderResourceView* bloom = blackSrv_.Get();
    if (lyrics) {
        if (!sceneTex_) {
            UINT mips = 1; for (int sz = std::max(w_, h_); sz > 1; sz >>= 1) mips++;
            MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, w_, h_, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, sceneTex_, &sceneSrv_, nullptr, nullptr, mips, D3D11_RESOURCE_MISC_GENERATE_MIPS);
            D3D11_RENDER_TARGET_VIEW_DESC rd{}; rd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            g_gpu.device->CreateRenderTargetView(sceneTex_.Get(), &rd, &sceneRtv_);
            for (int i = 0; i < 2; i++) MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, w_ / 4, h_ / 4, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, bloomTex_[i], &bloomSrv_[i], nullptr, &bloomRtv_[i]);
            MakeConstant(16, blurCb_);
        }
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
        if (behindGlass) {
            if (cap && cap->tex) ctx->CopySubresourceRegion(sceneTex_.Get(), 0, 0, 0, 0, cap->tex.Get(), 0, nullptr);
            else { float black[4] = {0, 0, 0, 1}; ctx->ClearRenderTargetView(sceneRtv_.Get(), black); }
            ctx->RSSetViewports(1, &vp);
            ctx->OMSetRenderTargets(1, sceneRtv_.GetAddressOf(), nullptr);
            ctx->OMSetBlendState(g_gpu.blendPremul.Get(), nullptr, 0xffffffff);
            // if the dressing shader ever fails to compile, the words must still arrive: plain copy instead
            ID3D11PixelShader* flatten = fxOn ? g_gpu.PS("lyricfx.hlsl", "PS_Flatten") : nullptr;
            if (flatten) {
                ctx->PSSetShader(flatten, nullptr, 0);
                ctx->PSSetShaderResources(0, 1, &lyrics);
            } else {
                ctx->PSSetShader(g_gpu.PS("fullscreen.hlsl", "PS_Copy"), nullptr, 0);
                ctx->PSSetShaderResources(0, 1, &lyrics);
                ctx->PSSetSamplers(0, 1, g_gpu.pointClamp.GetAddressOf());
            }
            ctx->Draw(3, 0);
            ctx->PSSetShaderResources(0, 1, nullSrv);
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ctx->GenerateMips(sceneSrv_.Get());
            scene = sceneSrv_.Get();
        }
        // bloom: quarter resolution, two blur passes
        ctx->RSSetViewports(1, &qv);
        ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
        ctx->PSSetSamplers(0, 1, g_gpu.linearClamp.GetAddressOf());
        ctx->OMSetRenderTargets(1, bloomRtv_[0].GetAddressOf(), nullptr);
        ctx->PSSetShader(g_gpu.PS("bloom.hlsl", "PS_Down"), nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &lyrics);
        ctx->Draw(3, 0);
        for (int pass = 0; pass < 2; pass++) {
            float dir[4] = {pass == 0 ? 1.0f : 0.0f, pass == 0 ? 0.0f : 1.0f, 0, 0};
            Upload(blurCb_.Get(), dir, sizeof dir);
            ctx->PSSetConstantBuffers(1, 1, blurCb_.GetAddressOf());
            ctx->PSSetShaderResources(0, 1, nullSrv);
            ctx->OMSetRenderTargets(1, bloomRtv_[1 - pass].GetAddressOf(), nullptr);
            ctx->PSSetShaderResources(0, 1, bloomSrv_[pass].GetAddressOf());
            ctx->PSSetShader(g_gpu.PS("bloom.hlsl", "PS_Blur"), nullptr, 0);
            ctx->Draw(3, 0);
        }
        ctx->PSSetShaderResources(0, 1, nullSrv);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        bloom = bloomSrv_[0].Get();
        ctx->PSSetSamplers(0, 4, samps);
    }

    ProfMark(4);
    // --- light shafts of the words through haze, mist and condensation (only when there is something to light)
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
    // (the same quarter-res pass also builds the soft field for the legibility shade, in alpha)
    const bool shafts = fxOn && (fx.fx > 0.001f || fx.scrim > 0.001f);
    if (shafts) {
        ctx->RSSetViewports(1, &qv);
        ctx->OMSetRenderTargets(1, shaftRtv_.GetAddressOf(), nullptr);
        ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
        ctx->PSSetShaderResources(0, 1, centroidSrv_.GetAddressOf());
        ctx->PSSetShader(g_gpu.PS("lyricfx.hlsl", "PS_Shafts"), nullptr, 0);
        ctx->Draw(3, 0);
        ctx->PSSetShaderResources(0, 1, nullSrv);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
    }
    // --- the bolt at quarter resolution, for everything that reflects it (uploaded once in BuildBolt)
    const bool boltLive = !bolt_.empty() && c.boltAge < 1.2f;
    if (boltLive || boltDrawn_) {
        float zero[4] = {};
        ctx->ClearRenderTargetView(boltRtv_.Get(), zero);
        boltDrawn_ = boltLive;
        if (boltLive) {
            ctx->RSSetViewports(1, &qv);
            ctx->OMSetRenderTargets(1, boltRtv_.GetAddressOf(), nullptr);
            ctx->OMSetBlendState(g_gpu.blendAdd.Get(), nullptr, 0xffffffff);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            ctx->VSSetShaderResources(0, 1, boltSrv_.GetAddressOf());
            ctx->VSSetShader(g_gpu.VS("lightning.hlsl", "VS_Bolt"), nullptr, 0);
            ctx->PSSetShader(g_gpu.PS("lightning.hlsl", "PS_BoltTex"), nullptr, 0);
            ctx->DrawInstanced(4, (UINT)bolt_.size(), 0, 0);
            ctx->VSSetShaderResources(0, 1, nullSrv);
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
        }
    }

    ProfMark(5);
    // --- composite: glass, fog, overcast light, lightning illumination
    ctx->OMSetRenderTargets(1, &target, nullptr);
    ctx->RSSetViewports(1, &vp);
    float clear[4] = {0, 0, 0, 0};
    ctx->ClearRenderTargetView(target, clear);
    {
        ID3D11ShaderResourceView* srvs[] = {scene, fieldSrv_.Get(), fogSrv_[fogCur_].Get(), lyrics ? lyrics : blackSrv_.Get(), bloom,
                                            shafts ? shaftSrv_.Get() : blackSrv_.Get(), boltTexSrv_.Get()};
        ctx->PSSetShaderResources(0, 7, srvs);
        ctx->PSSetShaderResources(11, 1, iceSrv_[iceCur_].GetAddressOf());
        ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("composite.hlsl", "PS_Composite"), nullptr, 0);
        ctx->Draw(3, 0);
        ctx->PSSetShaderResources(0, 7, nullSrv);
        ctx->PSSetShaderResources(11, 1, nullSrv);
    }

    ProfMark(6);
    // --- particles and lightning, blended over the composite
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11ShaderResourceView* desk = scene;
    if (boltLive) {
        ctx->VSSetShaderResources(0, 1, boltSrv_.GetAddressOf());
        ctx->OMSetBlendState(g_gpu.blendAdd.Get(), nullptr, 0xffffffff);
        ctx->VSSetShader(g_gpu.VS("lightning.hlsl", "VS_Bolt"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("lightning.hlsl", "PS_Bolt"), nullptr, 0);
        ctx->DrawInstanced(4, (UINT)bolt_.size(), 0, 0);
    }
    ctx->OMSetBlendState(g_gpu.blendPremul.Get(), nullptr, 0xffffffff);
    {
        // snow piles on ledges (pre-smoothed 1D buffer + desktop light/icicle refraction!)
        ID3D11ShaderResourceView* v[] = {spanSrv_.Get(), pileSmoothSrv_.Get(), desk};
        ctx->VSSetShaderResources(0, 2, v);
        ctx->PSSetShaderResources(0, 3, v);
        ctx->VSSetShader(g_gpu.VS("snow.hlsl", "VS_Pile"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("snow.hlsl", "PS_Pile"), nullptr, 0);
        ctx->DrawInstanced(4, (UINT)spans_.size(), 0, 0);
        ctx->PSSetShaderResources(0, 3, nullSrv);
    }
    // --- snowmen, ray marched, standing on the piles
    snowman::Instances(monitorRect, smInst_);
    static const bool noSnowmanDraw = TestArg(L"--no-snowman-draw", 0) > 0;   // snapshot runs: what the drawing costs
    if (!smInst_.empty() && !noSnowmanDraw) {
        size_t n = std::min(smInst_.size(), (size_t)kMaxSnowmen);
        Upload(smBuf_.Get(), smInst_.data(), n * sizeof(GpuSnowman));
        ID3D11ShaderResourceView* v[] = {smSrv_.Get(), scene};
        ctx->VSSetShaderResources(0, 1, v);
        ctx->PSSetShaderResources(0, 2, v);
        ctx->VSSetShader(g_gpu.VS("snowman.hlsl", "VS_Snowman"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("snowman.hlsl", "PS_Snowman"), nullptr, 0);
        // --snowman-time (snapshot runs): the GPU time of this one draw, fenced on both sides
        static const bool timeIt = TestArg(L"--snowman-time", 0) > 0;
        static ComPtr<ID3D11Query> fence;
        static double acc = 0; static int cnt = 0;
        auto waitGpu = [&] {
            if (!fence) { D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0}; g_gpu.device->CreateQuery(&qd, &fence); }
            ctx->End(fence.Get());
            BOOL done = FALSE;
            while (ctx->GetData(fence.Get(), &done, sizeof done, 0) != S_OK || !done) {}
        };
        double t0 = 0;
        if (timeIt) { waitGpu(); t0 = NowSeconds(); }
        ctx->DrawInstanced(4, (UINT)n, 0, 0);
        if (timeIt) {
            waitGpu();
            acc += NowSeconds() - t0;
            if (++cnt == 600) { LOG("snowmen: %.3f ms per frame on the GPU (%zu drawn)", acc / cnt * 1000, n); acc = 0; cnt = 0; }
        }
        ctx->VSSetShaderResources(0, 1, nullSrv);
        ctx->PSSetShaderResources(0, 2, nullSrv);
    }
    ProfMark(7);
    if (c.rainActive > 0 || rainDrain_ > 0) {
        ID3D11ShaderResourceView* v[] = {rainSrv_.Get()};
        ctx->VSSetShaderResources(0, 1, v);
        ctx->PSSetShaderResources(1, 1, &desk);
        ctx->VSSetShader(g_gpu.VS("rain.hlsl", "VS_Rain"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("rain.hlsl", "PS_Rain"), nullptr, 0);
        uint32_t nRain = (rainDrain_ > 0 && c.rainActive == 0) ? kMaxRain : std::min<uint32_t>(kMaxRain, c.rainActive + 256);
        ctx->DrawInstanced(4, nRain, 0, 0);
    }
    ProfMark(8);
    {
        ID3D11ShaderResourceView* v[] = {snowSrv_.Get()};
        ctx->VSSetShaderResources(0, 1, v);
        ctx->PSSetShaderResources(1, 1, &desk);   // desktop ambient lighting on snowflakes, debris & melt drips!
        ctx->VSSetShader(g_gpu.VS("snow.hlsl", "VS_Flake"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("snow.hlsl", "PS_Flake"), nullptr, 0);
        if (c.snowActive > 0 || snowDrain_ > 0) {
            uint32_t nSnow = (snowDrain_ > 0 && c.snowActive == 0) ? kMaxSnow : std::min<uint32_t>(kMaxSnow, c.snowActive + 256);
            ctx->DrawInstanced(4, nSnow, 0, 0);
        }
        ID3D11ShaderResourceView* d[] = {debrisSrv_.Get()};
        ctx->VSSetShaderResources(0, 1, d);
        ctx->DrawInstanced(4, kMaxDebris, 0, 0);
        if (fxOn && fragLive_ > 0) {
            ID3D11ShaderResourceView* fv[] = {fragSrv_.Get()};
            ctx->VSSetShaderResources(0, 1, fv);
            ctx->VSSetShader(g_gpu.VS("lyricfx.hlsl", "VS_Frag"), nullptr, 0);
            ctx->PSSetShader(g_gpu.PS("lyricfx.hlsl", "PS_Frag"), nullptr, 0);
            ctx->DrawInstanced(4, kMaxFrag, 0, 0);
        }
    }
    ProfMark(9);
    // --- hail: ice pellets and the marks the big ones leave on the glass
    if (hailOn) {
        ID3D11ShaderResourceView* hv[] = {hailSrv_.Get()};
        ctx->VSSetShaderResources(0, 1, hv);
        ctx->PSSetShaderResources(1, 1, &desk);
        ctx->VSSetShader(g_gpu.VS("hail.hlsl", "VS_Hail"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("hail.hlsl", "PS_Hail"), nullptr, 0);
        ctx->DrawInstanced(4, kMaxHail, 0, 0);
        ctx->VSSetShaderResources(0, 1, nullSrv);
    }
    ProfMark(10);
    // --- the sky: storm cloud band, ground fog, the sun (shafts, rainbow, glints, flare, window edges) and the time-of-day grade
    if (cloudsOn || fogOn || sunOn || gradeOn) {
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
        ctx->VSSetConstantBuffers(4, 1, winCb_.GetAddressOf());
        if (s.halfResAtmo && (cloudsOn || fogOn || gradeOn)) {
            if (!atmoScratchTex_) {
                int hw = std::max(1, w_ / 2), hh = std::max(1, h_ / 2);
                const UINT rt = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
                MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, hw, hh, rt, atmoScratchTex_, &atmoScratchSrv_, nullptr, &atmoScratchRtv_);
                for (int k = 0; k < 2; k++) MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, hw, hh, rt, atmoTex_[k], &atmoSrv_[k], nullptr, &atmoRtv_[k]);
                atmoWarm_ = false;
            }
            if (atmoScratchRtv_ && atmoRtv_[0] && atmoRtv_[1]) {
                D3D11_VIEWPORT hv{0, 0, (float)std::max(1, w_ / 2), (float)std::max(1, h_ / 2), 0, 1};
                float zeroA[4] = {};
                ctx->RSSetViewports(1, &hv);
                ctx->OMSetRenderTargets(1, atmoScratchRtv_.GetAddressOf(), nullptr);
                ctx->ClearRenderTargetView(atmoScratchRtv_.Get(), zeroA);
                ctx->OMSetBlendState(g_gpu.blendPremul.Get(), nullptr, 0xffffffff);
                if (cloudsOn) { ctx->PSSetShader(g_gpu.PS("sky.hlsl", "PS_Clouds"), nullptr, 0); ctx->Draw(3, 0); }
                if (fogOn) { ctx->PSSetShader(g_gpu.PS("sky.hlsl", "PS_Fog"), nullptr, 0); ctx->Draw(3, 0); }
                if (gradeOn) { ctx->PSSetShader(g_gpu.PS("sky.hlsl", "PS_Grade"), nullptr, 0); ctx->Draw(3, 0); }
                int nxt = 1 - atmoCur_;
                if (!atmoWarm_) {
                    ctx->CopyResource(atmoTex_[nxt].Get(), atmoScratchTex_.Get());
                    atmoWarm_ = true;
                } else {
                    ctx->OMSetRenderTargets(1, atmoRtv_[nxt].GetAddressOf(), nullptr);
                    ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
                    ID3D11ShaderResourceView* asrvs[2] = {atmoScratchSrv_.Get(), atmoSrv_[atmoCur_].Get()};
                    ctx->PSSetShaderResources(2, 2, asrvs);
                    ctx->PSSetShader(g_gpu.PS("sky.hlsl", "PS_AtmoTemporal"), nullptr, 0);
                    ctx->Draw(3, 0);
                    ctx->PSSetShaderResources(2, 2, nullSrv);
                }
                atmoCur_ = nxt;
                // Upsample accumulated half-res atmosphere onto main target
                ctx->RSSetViewports(1, &vp);
                ctx->OMSetRenderTargets(1, &target, nullptr);
                ctx->OMSetBlendState(g_gpu.blendPremul.Get(), nullptr, 0xffffffff);
                ctx->PSSetShaderResources(0, 1, atmoSrv_[atmoCur_].GetAddressOf());
                ctx->PSSetShader(g_gpu.PS("fullscreen.hlsl", "PS_Copy"), nullptr, 0);
                ctx->Draw(3, 0);
                ctx->PSSetShaderResources(0, 1, nullSrv);
            }
        } else {
            atmoWarm_ = false;
            if (cloudsOn) {
                ctx->OMSetBlendState(g_gpu.blendPremul.Get(), nullptr, 0xffffffff);
                ctx->PSSetShader(g_gpu.PS("sky.hlsl", "PS_Clouds"), nullptr, 0);
                ctx->Draw(3, 0);
            }
            if (fogOn) {
                ctx->OMSetBlendState(g_gpu.blendPremul.Get(), nullptr, 0xffffffff);
                ctx->PSSetShader(g_gpu.PS("sky.hlsl", "PS_Fog"), nullptr, 0);
                ctx->Draw(3, 0);
            }
            if (gradeOn) {
                ctx->OMSetBlendState(g_gpu.blendPremul.Get(), nullptr, 0xffffffff);
                ctx->PSSetShader(g_gpu.PS("sky.hlsl", "PS_Grade"), nullptr, 0);
                ctx->Draw(3, 0);
            }
        }
        if (sunOn) {
            ctx->OMSetBlendState(g_gpu.blendAdd.Get(), nullptr, 0xffffffff);
            ctx->PSSetShaderResources(1, 1, fieldSrv_.GetAddressOf());
            ctx->PSSetShader(g_gpu.PS("sky.hlsl", "PS_Sun"), nullptr, 0);
            ctx->Draw(3, 0);
            if (wc.count > 0) {
                ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
                ctx->VSSetShader(g_gpu.VS("sky.hlsl", "VS_Edge"), nullptr, 0);
                ctx->PSSetShader(g_gpu.PS("sky.hlsl", "PS_Edge"), nullptr, 0);
                ctx->DrawInstanced(4, wc.count * 2, 0, 0);
            }
            ctx->PSSetShaderResources(1, 1, nullSrv);
        }
    }
    ProfMark(11);
    ctx->VSSetShaderResources(0, 2, nullSrv);
    ctx->PSSetShaderResources(0, 11, nullSrv);
    ctx->CSSetShaderResources(8, 3, nullSrv);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);

    // the next glass step runs on a worker thread while this frame finishes and the other monitors draw;
    // the drops it computes are drawn next frame (a frame of delay is invisible on water)
    if (!fixedStep) {
        GlassParams next = gp;
        float sdt = fdt;
        stepJob_ = std::async(std::launch::async, [this, next, sdt] {
            double t0 = NowSeconds();
            glass_.Step(sdt, next);
            stepMs_ += (NowSeconds() - t0) * 1000;
            if (++stepN_ == 2400) { LOG("glass sim %d: %.3f ms per step (worker thread), %zu drops", index, stepMs_ / stepN_, glass_.Count()); stepMs_ = 0; stepN_ = 0; }
        });
    }

    profLyrics_ = lyrics != nullptr; profLw_ = lw;
    if (wantPiles) ReadPiles();
}

// ---------------------------------------------------------------- the piles on the CPU (for the snowmen)

// Same weighting as CS_Carve in snow.hlsl: flat in the middle, soft at the ends.
static float EditWeight(const SnowEdit& e, float x) {
    if (x < e.x0 || x > e.x1 || e.x1 <= e.x0) return 0;
    float u = (x - e.x0) / (e.x1 - e.x0);
    auto ss = [](float a, float b, float v) { float t = Clamp01((v - a) / (b - a)); return t * t * (3 - 2 * t); };
    return ss(0.0f, 0.2f, u) * ss(1.0f, 0.8f, u);
}

void Weather::ApplyEditCpu(const SnowEdit& e) {
    if (pileCpu_.empty() || e.slot >= (uint32_t)kMaxSlots) return;
    int c0 = std::max(0, (int)std::floor((e.x0 - e.originX) * 0.5f) - 1), c1 = std::min(cols_ - 1, (int)std::ceil((e.x1 - e.originX) * 0.5f) + 1);
    for (int c = c0; c <= c1; c++) {
        float wgt = EditWeight(e, e.originX + c * 2 + 1);
        if (wgt <= 0) continue;
        int& h = pileCpu_[(size_t)e.slot * cols_ + c];
        h = std::max(0, h - (int)(e.amount * wgt * 256));
    }
}

float Weather::PileAt(uint32_t slot, float originX, float x) const {
    if (pileCpu_.empty() || slot >= (uint32_t)kMaxSlots) return 0;
    int c = (int)std::floor((x - originX) * 0.5f);
    if (c < 0 || c >= cols_) return 0;
    // a little smoothing, like the drawn drift
    float h = 0, wsum = 0;
    for (int k = -3; k <= 3; k++) {
        int cc = std::clamp(c + k, 0, cols_ - 1);
        float wk = std::exp(-k * k / 6.0f);
        h += std::max(pileCpu_[(size_t)slot * cols_ + cc], 0) * wk; wsum += wk;
    }
    return h / wsum / 256.0f;
}

// Every third frame the heights go to one of three staging buffers; a copy is read once the GPU is done with it
// (never waiting). Edits made after the copy was taken are applied again on top.
void Weather::ReadPiles() {
    auto* ctx = g_gpu.ctx.Get();
    const UINT bytes = (UINT)(kMaxSlots * cols_ * 4);
    if (!pileStage_[0] || !pileStage_[1] || !pileStage_[2]) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = bytes; bd.Usage = D3D11_USAGE_STAGING; bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (auto& b : pileStage_) if (!b && FAILED(g_gpu.device->CreateBuffer(&bd, nullptr, &b))) { LOG("snowmen: no pile readback"); return; }
    }
    for (int k = 0; k < 3; k++) {
        if (!pileStageBusy_[k]) continue;
        D3D11_MAPPED_SUBRESOURCE m{};
        if (ctx->Map(pileStage_[k].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m) != S_OK) continue;
        pileStageBusy_[k] = false;
        if (pileStageFrame_[k] >= pileCpuFrame_ || pileCpu_.empty()) {
            pileCpu_.resize((size_t)kMaxSlots * cols_);
            memcpy(pileCpu_.data(), m.pData, bytes);
            pileCpuFrame_ = pileStageFrame_[k];
            std::erase_if(recentEdits_, [&](const AppliedEdit& a) { return a.frame <= pileCpuFrame_; });
            for (auto& a : recentEdits_) ApplyEditCpu(a.e);
        }
        ctx->Unmap(pileStage_[k].Get(), 0);
    }
    if (recentEdits_.size() > 4096) recentEdits_.erase(recentEdits_.begin(), recentEdits_.begin() + 2048);
    double nowSec = NowSeconds();
    if (nowSec >= nextPileRead_ && !pileStageBusy_[pileStageNext_]) {
        nextPileRead_ = nowSec + 0.04;   // ~25 Hz readback instead of 93x/s PCIe stall at 280 Hz
        ctx->CopyResource(pileStage_[pileStageNext_].Get(), heightBuf_.Get());
        pileStageFrame_[pileStageNext_] = frame_;
        pileStageBusy_[pileStageNext_] = true;
        pileStageNext_ = (pileStageNext_ + 1) % 3;
    }
}

void Weather::ProfEnd() {
    auto* ctx = g_gpu.ctx.Get();
    ProfMark(12);
    ctx->End(tDisjoint_[tk_].Get());
    extern bool g_snapshotMode;
    if (g_snapshotMode) ctx->Flush();   // offscreen runs never present, so nothing would send the queries out
    tFrame_++;
    if (tFrame_ >= kProfRing) {
        int r = tFrame_ % kProfRing;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        UINT64 st[kProf + 1];
        UINT qFlags = g_snapshotMode ? 0u : D3D11_ASYNC_GETDATA_DONOTFLUSH;
        bool ok = ctx->GetData(tDisjoint_[r].Get(), &dj, sizeof dj, qFlags) == S_OK && !dj.Disjoint;
        for (int i = 0; ok && i <= kProf; i++) ok = ctx->GetData(tStamp_[r][i].Get(), &st[i], sizeof(UINT64), qFlags) == S_OK;
        for (int i = 0; ok && i < kProf; i++) ok = st[i + 1] >= st[i];
        if (ok && double(st[kProf] - st[0]) < double(dj.Frequency) * 0.1) {
            for (int i = 0; i < kProf; i++) tPass_[i] += double(st[i + 1] - st[i]) / double(dj.Frequency) * 1000.0;
            tSum_ += double(st[kProf] - st[2]) / double(dj.Frequency) * 1000.0;   // the weather alone: without capture and lyric layer
            if (++tCount_ == 1200) {
                LOG("gpu weather %d: %.3f ms per frame (avg of %d, lyrics %s, lyric weather %.2f)", index, tSum_ / tCount_, tCount_, profLyrics_ ? "on" : "off", profLw_);
                static const char* nm[kProf] = {"capture", "lyrics", "sim", "field+fog", "lyric scene", "shafts+bolt", "composite", "piles", "rain", "snow+debris", "hail", "sky", "ring copy"};
                char line[300]; int n = snprintf(line, sizeof line, "gpu passes %d:", index);
                for (int i = 0; i < kProf; i++) { n += snprintf(line + n, sizeof line - n, " %s %.3f", nm[i], tPass_[i] / tCount_); tPass_[i] = 0; }
                LOG("%s", line);
                tSum_ = 0; tCount_ = 0;
            }
        }
    }
}
