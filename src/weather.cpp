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
    const bool lyricsOnly = s.preset == kLyricsOnlyPreset;
    if (s.stormFronts && !lyricsOnly) {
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
        if (target.stormClouds > 0.01f) target.stormClouds = Clamp01(std::max(target.stormClouds, 0.25f + 0.7f * squall));   // clouds only where the weather has them (Thunderstorm)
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
        static const bool noLive = TestArg(L"--no-windows", 0) > 0;   // test runs: whatever music plays must not stir the weather
        if (noLive && !fakeMusic && !kinetic::demo::Active()) ms = MusicState{};
        have = true;
    }
    const float m = have ? eff.musicWeather * (1 - ms.silence) * (1 - 0.8f * Clamp01(eff.clarity)) : 0.0f;
    // loudness on an absolute-ish scale: 0 in a quiet verse, ~1 in a full chorus
    float level = Clamp01(ms.total * 0.6f + ms.sectionEnergy * 0.6f - 0.35f);
    musicLevel_ = Approach(musicLevel_, have ? level : 0.0f, 1.0f, fdt);          // ~1 s: swells, not beats
    musicSlow_ = Approach(musicSlow_, have ? level : 0.0f, 0.25f, fdt);           // ~4 s: fog breathing
    {   // song picks the weather (opt-in): blends the weather toward the song's mood; section / drop moments
        static const bool swArg = TestArg(L"--song-weather", 0) > 0;
        const auto mo = songweather::Apply(eff, (s.songWeather || swArg) && !lyricsOnly, have, ms, level, m, s.ly.choreo, fdt);
        musicGust_ += mo.gust;
        if (mo.strike > 0 && eff.storm > 0.02f && time > musicStrikeAfter_) { musicStrikeAt_ = time; musicStrikeStrength_ = mo.strike; }
    }
    // a touch drier in a quiet verse and heavier in the chorus at low amounts; at full show a breakdown almost
    // stops the rain and a chorus pours
    const float rw = m * eff.mwRain;
    musicRain = 1 + rw * (musicLevel_ - 0.25f) * Lerp(1.0f, 2.6f, Clamp01(eff.mwRain));
    musicRain = std::clamp(musicRain, Lerp(0.85f, 0.3f, Clamp01(rw)), Lerp(1.6f, 2.4f, Clamp01(rw)));
    // a breakdown holds its breath: up to 40 % less rain and wind, so the drop after it lands harder
    const float lull = 1 - 0.4f * Clamp01(ms.breakdown) * Clamp01(m * 1.5f);
    musicRain *= lull;
    musicGust_ = Approach(musicGust_, m * eff.mwWind * (musicLevel_ * 1.5f + ms.drop * 1.2f) * lull, 1.5f, fdt);
    musicFog = 1.0f;   // fog no longer pulses with the music: it read as a throbbing smear over the screen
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
        // the drop can strike even in plain rain when music lightning is turned up (not just in a thunderstorm)
        const bool canStrike = eff.storm > 0.02f || (eff.mwLightning > 0.25f && eff.rain > 0.1f);
        if (lastDrops_ >= 0 && canStrike && eff.mwLightning > 0.01f && time > musicStrikeAfter_ && m > 0.05f) {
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
    // snow can lie on the ledges: it is snowing, or it snowed recently enough that the piles have not melted yet
    if (eff.snow > 0.01f) lastSnowAt_ = time;
    hasSnowLedges = eff.snow > 0.01f || time - lastSnowAt_ < (rainNowSky > 0.1f ? 600.0 : 1500.0);
    rainPhase += dt * (0.45 + rainNowSky);
    hazeOff += dt * (0.011 * (std::fabs(windNow) > 0.02f ? windNow : (windNow >= 0 ? 0.15f : -0.15f)) * 2.5);
    float curFrost = Clamp01((eff.snow - 0.02f) * 4.0f) * Clamp01(0.3f + eff.fog * 2.5f) * (1.0f - Clamp01((eff.rain - 0.05f) * 5.0f));   // no frost in the rain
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
        if (forced) {   // test runs: --strike-dist / --strike-seed pick the kind of bolt
            static const float fd = TestArg(L"--strike-dist", -1), fs = TestArg(L"--strike-seed", -1);
            if (fd >= 0) strike.distance = fd;
            if (fs >= 0) strike.seed = (uint32_t)fs;
        }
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
    // the stepped leader glows faintly while it grows (45 ms), then the return stroke, then 2-5 dart-leader restrikes
    // down the same channel 40-130 ms apart, each a little weaker (the order the shader draws them in, too)
    const float lead = 0.045f;
    float f = t < lead ? 0.05f * (t / lead) : 0;
    f += pulse(t, lead, 0.32f);
    int n = 2 + (int)((s >> 4) % 4);
    float at = lead, amp = 1;
    for (int i = 0; i < n; i++) {
        at += 0.04f + ((s >> (8 + i * 3)) & 7) * 0.013f;
        amp *= 0.62f + ((s >> (20 + i)) & 1) * 0.18f;
        f += amp * pulse(t, at, 0.2f);
    }
    float closeness = 1.0f - strike.distance * 0.75f;
    return f * closeness * strike.strength * eff.lightning * Lerp(1.0f, 0.45f, eff.clarity);
}

// ---------------------------------------------------------------- per monitor

bool Weather::Init(int width, int height, RECT mon, RECT work, float dpiScale, int idx) {
    w_ = width; h_ = height; monitorRect = mon; workRect = work; dpi_ = dpiScale; index = idx;
    sunOccTex_.Reset(); sunOccSrv_.Reset(); sunOccRtv_.Reset(); sunOccW_ = sunOccH_ = 0;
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
        if (!MakeStructured(sizeof(GpuParticle), kMaxLeaves, true, leafBuf_, &leafSrv_, &leafUav_, hinit.data())) return false;
        if (!MakeConstant(16, leafCb_)) return false;
        // the stirred air (FluidWind), uploaded each frame it moves; particles read it on top of the global wind
        fluid_.Resize(w_, h_);
        D3D11_TEXTURE2D_DESC fd{};
        fd.Width = FluidWind::W; fd.Height = FluidWind::H; fd.MipLevels = 1; fd.ArraySize = 1; fd.Format = DXGI_FORMAT_R32G32_FLOAT;
        fd.SampleDesc.Count = 1; fd.Usage = D3D11_USAGE_DYNAMIC; fd.BindFlags = D3D11_BIND_SHADER_RESOURCE; fd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        std::vector<float> zeros(FluidWind::W * FluidWind::H * 2, 0.0f);
        D3D11_SUBRESOURCE_DATA zd{zeros.data(), FluidWind::W * 8, 0};
        if (FAILED(g_gpu.device->CreateTexture2D(&fd, &zd, &fluidTex_)) || FAILED(g_gpu.device->CreateShaderResourceView(fluidTex_.Get(), nullptr, &fluidSrv_))) return false;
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

// ---- lightning: a stepped-leader race
// Several leader tips step down from the cloud in 30-60 px jumps, each at a random angle off its course, now and then
// forking. They race: the first tip to reach the ground (or a window's top edge) wins, its path back to the cloud
// becomes the bright main channel, and every other fork is frozen where it was at that instant. Each node keeps its
// arrival time, so the shader can grow the dim leader over kBoltLead seconds before the return stroke.
// pad0 = arrival time at b, pad1 = arrival time at a + flags * 10 (1 main channel, 2 inside the cloud, 4 spark)
namespace {
constexpr float kBoltLead = 0.045f;   // mirrors kLead in lightning.hlsl
struct LNode { float x, y, t, w; int parent; bool main; };
struct LTip { int node; float dir, speed; int life; int level; };
float Gauss(Rng& r) { float u = std::max(r.F(), 1e-6f), v = r.F(); return std::sqrt(-2 * std::log(u)) * std::cos(6.2831853f * v); }

struct RaceGoal {
    float x, y;            // where the channel heads for
    bool horizontal;       // cloud-to-cloud / in-cloud: reaching x ends it; else reaching y does
    float bandLo, bandHi;  // in-cloud: tips stay between these heights
};

// Returns the winning node (or the one that got furthest).
int LeaderRace(std::vector<LNode>& nodes, Rng& r, float x0, float y0, const RaceGoal& g, float step, float sigma, float pBranch,
               float width, int startTips, float w, float h) {
    nodes.clear();
    nodes.push_back({x0, y0, 0, width, -1, false});
    std::vector<LTip> tips;
    float course = std::atan2(g.y - y0, g.x - x0);
    for (int i = 0; i < startTips; i++) tips.push_back({0, course + Gauss(r) * 0.25f, r.Range(0.8f, 1.2f), 1 << 30, 0});
    int winner = -1, best = 0;
    float bestProg = -1e9f;
    for (int it = 0; it < 900 && !tips.empty() && winner < 0 && nodes.size() < 700; it++) {
        // the tip that is furthest behind in time moves next: a race in time, not in steps
        size_t k = 0;
        for (size_t j = 1; j < tips.size(); j++) if (nodes[tips[j].node].t < nodes[tips[k].node].t) k = j;
        LTip tp = tips[k];
        const LNode& from = nodes[tp.node];
        float toGoal = std::atan2(g.y - from.y, g.x - from.x);
        // steer gently toward the goal (forks less), then step at a random angle off the course
        float dd = std::remainder(toGoal - tp.dir, 6.2831853f);
        tp.dir += dd * (tp.level == 0 ? 0.18f : 0.04f);
        float ang = tp.dir + Gauss(r) * sigma;
        float L = step * r.Range(0.6f, 1.2f) * (tp.level ? 0.8f : 1.0f);
        LNode n{from.x + std::cos(ang) * L, from.y + std::sin(ang) * L, from.t + L / (tp.speed * r.Range(0.7f, 1.3f)), from.w, tp.node, false};
        if (g.horizontal) n.y = std::clamp(n.y, g.bandLo, g.bandHi);
        nodes.push_back(n);
        int ni = (int)nodes.size() - 1;
        tips[k].node = ni; tips[k].dir = tp.dir;
        float prog = g.horizontal ? -std::abs(g.x - n.x) : n.y;
        if (prog > bestProg) { bestProg = prog; best = ni; }
        bool reached = g.horizontal ? std::abs(g.x - n.x) < L * 0.6f : n.y >= g.y;
        if (reached) {
            if (!g.horizontal) { nodes[ni].y = g.y; if (std::abs(n.x - g.x) < step * 1.5f) nodes[ni].x = g.x; }
            winner = ni;
            break;
        }
        bool gone = n.x < -60 || n.x > w + 60 || n.y < -80 || n.y > h + 40 || --tips[k].life <= 0;
        if (gone) { tips.erase(tips.begin() + k); continue; }
        if (r.F() < pBranch && tips.size() < 14) {
            float side = r.F() < 0.5f ? -1.0f : 1.0f;
            int lv = tp.level + 1;
            nodes[ni].w = from.w;
            tips.push_back({ni, tp.dir + side * r.Range(0.35f, 0.95f), tp.speed * r.Range(0.75f, 1.05f), (int)r.Range(3, 13) / lv + 2, lv});
        }
    }
    return winner >= 0 ? winner : best;
}

// Node list -> segments, with a little fractal wiggle inside each step (two midpoints displaced across the step).
void EmitSegments(std::vector<GpuSegment>& out, Rng& r, const std::vector<LNode>& nodes, const std::vector<int>& level,
                  float tEnd, float tScale, float width, float glow, float extraFlags, float dpi) {
    for (size_t i = 1; i < nodes.size() && out.size() < (size_t)kMaxBolt - 1; i++) {
        const LNode& b = nodes[i];
        const LNode& a = nodes[b.parent];
        if (b.t > tEnd + 1e-6f) continue;   // still on its way when the main stroke struck: never seen
        float ta = a.t * tScale, tb = b.t * tScale;
        bool main = b.main;
        int lv = level[i];
        float wd = width * (main ? 1.0f : std::pow(0.58f, (float)std::max(lv, 1))) * (main ? 1.0f : 0.8f);
        float gl = glow * (main ? 1.0f : std::pow(0.7f, (float)std::max(lv, 1)));
        float flags = (main ? 1.0f : 0.0f) + extraFlags;
        float dx = b.x - a.x, dy = b.y - a.y, L = std::hypot(dx, dy);
        float px = -dy / std::max(L, 1e-3f), py = dx / std::max(L, 1e-3f);
        float m1 = Gauss(r) * 0.09f * L, m2 = Gauss(r) * 0.09f * L;
        float xs[4] = {a.x, a.x + dx / 3 + px * m1, a.x + dx * 2 / 3 + px * m2, b.x};
        float ys[4] = {a.y, a.y + dy / 3 + py * m1, a.y + dy * 2 / 3 + py * m2, b.y};
        for (int k = 0; k < 3; k++) {
            float t0 = ta + (tb - ta) * k / 3.0f, t1 = ta + (tb - ta) * (k + 1) / 3.0f;
            out.push_back({xs[k], ys[k], xs[k + 1], ys[k + 1], std::max(wd, 0.35f * dpi), gl, t1, t0 + flags * 10.0f});
        }
    }
}
}

void Weather::BuildBolt() {
    bolt_.clear();
    const Strike& s = g_sky.strike;
    if (s.monitor != index) return;
    Rng r; r.s = s.seed | 1;
    std::vector<LNode> nodes;
    float x0 = s.x * w_;
    float dist = s.distance;
    const float step = 44.0f * dpi_ * Lerp(1.0f, 0.6f, dist);
    if (dist > 0.7f) {
        // dist away: the bolt stays inside the cloud. Spider lightning crawls sideways along the cloud base and lights it
        // from within; one in three is a cloud-to-cloud channel that shows as a dim, bright-edged arc.
        bool c2c = (s.seed >> 9) % 3 == 0;
        float y0 = h_ * r.Range(0.04f, 0.16f);
        float dir = r.F() < 0.5f ? -1.0f : 1.0f;
        float xT = std::clamp(x0 + dir * w_ * r.Range(0.25f, 0.5f), 0.05f * w_, 0.95f * w_);
        RaceGoal g{xT, y0 + h_ * r.Range(-0.03f, 0.06f), true, h_ * 0.02f, h_ * (c2c ? 0.3f : 0.24f)};
        int win = LeaderRace(nodes, r, x0, y0, g, step * 0.9f, c2c ? 0.30f : 0.45f, c2c ? 0.09f : 0.22f, 1.0f, c2c ? 1 : 3, (float)w_, (float)h_);
        for (int i = win; i >= 0; i = nodes[i].parent) nodes[i].main = c2c;
        std::vector<int> level(nodes.size(), 0);
        for (size_t i = 1; i < nodes.size(); i++) level[i] = nodes[i].main ? 0 : (nodes[nodes[i].parent].main ? 1 : level[nodes[i].parent] + (i % 3 == 0));
        float tEnd = nodes[win].t, tScale = kBoltLead * 1.8f / std::max(tEnd, 1e-4f);   // in-cloud leaders crawl a little slower
        EmitSegments(bolt_, r, nodes, level, tEnd, tScale, Lerp(1.6f, 1.0f, (dist - 0.7f) / 0.3f) * dpi_, c2c ? 0.75f : 0.55f, 2.0f, dpi_);
    } else {
        // to the ground (an invisible horizon low on the screen), or now and then onto the top edge of a real window
        float x1 = x0 + r.Range(-0.18f, 0.18f) * w_;
        float y1 = h_ * r.Range(0.62f, 1.0f);
        bool ledge = false;
        if (dist < 0.45f && r.F() < 0.4f) {
            const GpuSpan* bestSp = nullptr; float bestD = 1e9f;
            for (auto& sp : spans_) {
                if (sp.slot == 0 || sp.slot >= 56 || sp.y < h_ * 0.3f || sp.y > h_ * 0.95f || sp.x1 - sp.x0 < 120 * dpi_) continue;
                float cx = std::clamp(x0, sp.x0 + 30 * dpi_, sp.x1 - 30 * dpi_), d = std::abs(cx - x0) + std::abs(sp.y - h_ * 0.6f) * 0.3f;
                if (d < bestD && d < w_ * 0.3f) { bestD = d; bestSp = &sp; }
            }
            if (bestSp) { x1 = std::clamp(x0 + r.Range(-0.1f, 0.1f) * w_, bestSp->x0 + 30 * dpi_, bestSp->x1 - 30 * dpi_); y1 = bestSp->y; ledge = true; }
        }
        RaceGoal g{x1, y1, false, 0, 0};
        int win = LeaderRace(nodes, r, x0, -20.0f, g, step, 0.28f, Lerp(0.14f, 0.09f, dist), 1.0f, 3, (float)w_, (float)h_);
        for (int i = win; i >= 0; i = nodes[i].parent) nodes[i].main = true;
        std::vector<int> level(nodes.size(), 0);
        for (size_t i = 1; i < nodes.size(); i++) {
            if (nodes[i].main) continue;
            int p = nodes[i].parent;
            level[i] = nodes[p].main ? 1 : level[p];
            // a fork of a fork is thinner again
            if (!nodes[p].main && p > 0 && nodes[nodes[p].parent].main == false && (i ^ s.seed) % 5 == 0) level[i]++;
        }
        float tEnd = nodes[win].t, tScale = kBoltLead / std::max(tEnd, 1e-4f);
        float width = Lerp(2.8f, 1.1f, dist / 0.7f) * dpi_;
        // middle distance: the cloud base hides the top of the channel (dimmed in the shader by height)
        EmitSegments(bolt_, r, nodes, level, tEnd, tScale, width, Lerp(1.0f, 0.75f, dist / 0.7f), dist > 0.35f ? 8.0f : 0.0f, dpi_);
        if (ledge && bolt_.size() + 14 < (size_t)kMaxBolt) {
            // sparks fly where it hits the window edge
            float hx = nodes[win].x, hy = nodes[win].y;
            for (int k = 0; k < 12; k++) {
                float ang = -3.14159f * r.Range(0.05f, 0.95f);
                float L = r.Range(14, 46) * dpi_;
                bolt_.push_back({hx, hy, hx + std::cos(ang) * L, hy + std::sin(ang) * L, 0.9f * dpi_, r.Range(0.6f, 1.0f), kBoltLead, kBoltLead + 40.0f});
            }
        }
    }
    // the light comes from the bright channel; shadows point away from its weighted middle
    double sx = 0, sy = 0, sw = 0;
    for (auto& g : bolt_) {
        int fl = (int)(g.pad1 / 10.0f);
        double wgt = g.width * g.glow * std::hypot(g.bx - g.ax, g.by - g.ay) * ((fl & 1) ? 4.0 : 1.0);
        sx += (g.ax + g.bx) * 0.5 * wgt; sy += (g.ay + g.by) * 0.5 * wgt; sw += wgt;
    }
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
    // the glass step may be running on its worker right now: the splash lands after the join in Frame
    pendingSplash_.push_back({sp.x, sp.y, 0.85f, sp.r * 0.55f});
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
    gp.gust = Clamp01((std::fabs(g_sky.windNow) - std::fabs(s.wind)) * 1.5f);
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
    for (auto& ps : pendingSplash_) glass_.Splash(ps[0], ps[1], ps[2], ps[3]);
    pendingSplash_.clear();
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
        if (thunderStr_ > 0.28f && g_sky.hasSnowLedges) {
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
    if (s.windowsAreRoofs || g_sky.hasSnowLedges) {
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
    // frost needs dry cold: a wintry song blended into a rain preset, or sleet, must not ice the pane over a downpour
    const float frostVal = Clamp01((s.snow - 0.02f) * 4.0f) * Clamp01(0.3f + s.fog * 2.5f) * (1.0f - Clamp01((s.rain - 0.05f) * 5.0f)) * (1.0f - v) * (1.0f - v);
    // breathing on the glass: middle mouse held
    const bool breathHeld = s.breath && s.cursorInteracts && onThis && (GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0;
    breathT_ = breathHeld ? 10.0f : std::max(0.0f, breathT_ - fdt);
    // frost outlives a short dip in the snow (live weather flickers) by 4 s, then thaws over 10 s (rain or sun: faster);
    // a thawed pane starts the next frost from scratch
    if (frostVal > 0.01f) { iceTail_ = 14.0f; coldTime_ += fdt; }
    else if (iceTail_ > 0) {
        float thaw = 1.0f + 2.0f * Clamp01(s.rain * 2.0f) + 1.5f * Clamp01(s.sun * 1.5f);
        iceTail_ = std::max(0.0f, iceTail_ - fdt * (iceTail_ > 10.0f ? 1.0f : thaw));
        if (iceTail_ <= 0) { coldTime_ = 0; iceFresh_ = true; frostBakedReach_ = -1; }
    }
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
    // the stirred air: the cursor drags it along, a strike throws up a hot updraft, a music drop blasts it outward
    if (s.fluidWind > 0.001f && fluidTex_) {
        if (onThis && std::abs(cvx) + std::abs(cvy) > 60.0f * dpi_) fluid_.Push((float)cur.x, (float)cur.y, cvx * 0.7f, cvy * 0.7f, 70.0f * dpi_);
        if (g_sky.strike.monitor == index && g_sky.strike.time != fluidBolt_ && g_sky.time - g_sky.strike.time < 0.2) {
            fluidBolt_ = g_sky.strike.time;
            float k = (1.0f - g_sky.strike.distance) * g_sky.strike.strength;
            fluid_.Push(g_sky.strike.x * w_, h_ * 0.55f, 0, -700.0f * dpi_ * k, 160.0f * dpi_);
            fluid_.Blast(g_sky.strike.x * w_, h_ * 0.8f, 380.0f * dpi_ * k, 0.25f * w_);
        }
        // a window being dragged shoves a bow wave ahead of it and leaves a wake (same size, new place = a move)
        {
            const RECT& f = tracker.foreground;
            bool sameSize = fluidFgInit_ && (f.right - f.left) == (fluidFg_.right - fluidFg_.left) && (f.bottom - f.top) == (fluidFg_.bottom - fluidFg_.top);
            float dx = (float)(f.left - fluidFg_.left), dy = (float)(f.top - fluidFg_.top);
            if (sameSize && (dx != 0 || dy != 0) && std::abs(dx) + std::abs(dy) < 400 * dpi_ && fdt > 0) {
                float vx = dx / fdt, vy = dy / fdt;
                float cx = (f.left + f.right) * 0.5f - monitorRect.left, cy = (f.top + f.bottom) * 0.5f - monitorRect.top;
                float hw = (f.right - f.left) * 0.5f, hh = (f.bottom - f.top) * 0.5f;
                float sp = std::hypot(vx, vy), ux = vx / sp, uy = vy / sp;
                // the leading edge, at three points along it
                for (int k = -1; k <= 1; k++) {
                    float ex = cx + ux * hw + (-uy) * hw * 0.6f * k, ey = cy + uy * hh + ux * hh * 0.6f * k;
                    fluid_.Push(ex, ey, vx * 0.8f, vy * 0.8f, 90.0f * dpi_);
                }
            }
            fluidFg_ = f; fluidFgInit_ = true;
        }
        if (g_sky.pulseAt != fluidPulse_ && g_sky.time - g_sky.pulseAt < 0.2) {
            fluidPulse_ = g_sky.pulseAt;
            fluid_.Blast(w_ * 0.5f, h_ * 0.62f, 520.0f * dpi_ * g_sky.pulseStr, 0.3f * w_);
        }
        fluid_.Step(fdt);
    }
    {
        bool live = s.fluidWind > 0.001f && fluid_.Active();
        if (fluidTex_ && (live || !fluidZeroed_)) {
            D3D11_MAPPED_SUBRESOURCE m{};
            if (SUCCEEDED(g_gpu.ctx->Map(fluidTex_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                const float* src = fluid_.Data();
                const float k = live ? Clamp01(s.fluidWind) : 0.0f;
                for (int y = 0; y < FluidWind::H; y++) {
                    float* row = (float*)((uint8_t*)m.pData + y * m.RowPitch);
                    for (int x = 0; x < FluidWind::W * 2; x++) row[x] = src[y * FluidWind::W * 2 + x] * k;
                }
                g_gpu.ctx->Unmap(fluidTex_.Get(), 0);
            }
            fluidZeroed_ = !live;
        }
        g_gpu.ctx->CSSetShaderResources(12, 1, fluidSrv_.GetAddressOf());
    }
    // squeegee: a blade sweeps from left to right in 0.9 s, taking drops and fog with it
    if (g_sky.squeegeeSerial != squeegeeSeen_) { squeegeeSeen_ = g_sky.squeegeeSerial; squeegeeAt_ = g_sky.time; squeegeeX_ = -60.0f * dpi_; }
    if (squeegeeAt_ >= 0) {
        float u = Clamp01((float)(g_sky.time - squeegeeAt_) / 0.9f);
        float x = Lerp(-60.0f * dpi_, (float)w_ + 60.0f * dpi_, u * u * (3 - 2 * u));
        const float stepX = 18.0f * dpi_;
        for (float xx = squeegeeX_; xx < x; xx += stepX) {
            float tilt = 0.06f * h_;   // a slightly slanted blade
            glass_.Finger(xx + tilt, -20.0f, xx - tilt, (float)h_ + 20.0f, 46.0f * dpi_);
        }
        if (x > squeegeeX_) glass_.Sweep(squeegeeX_, x, 0.06f * h_);
        squeegeeX_ = std::max(squeegeeX_, x);
        if (u >= 1) squeegeeAt_ = -1;
    }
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
    // highlight headroom over paper white: from the panel's own peak when it reports one (a Peak 1000 QD-OLED at
    // 240 nits white has ~4x), else a cautious guess
    if (hdrActive && panelPeakNits_ > 0) gc.hdrPeak = std::clamp(panelPeakNits_ / (80.0f * std::max(paperWhite, 0.5f)), 1.2f, 8.0f);
    else gc.hdrPeak = hdrActive ? std::clamp(3.2f / std::max(paperWhite, 0.8f), 1.4f, 3.0f) : 1.0f;
    gc.hdrPeakAbs = hdrActive && panelPeakNits_ > 0 ? panelPeakNits_ / 80.0f : 0.0f;
    gc.hdrFullAbs = hdrActive && panelFullNits_ > 0 ? panelFullNits_ / 80.0f : 0.0f;
    gc.hdrOn = hdrActive ? 1.0f : 0.0f;
    gc.oled = panelOled_ ? 1.0f : 0.0f;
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
    sk.clouds = Clamp01(s.stormClouds) * (1.0f - 0.85f * v);   // only the storm-clouds setting (Thunderstorm, a summoned storm): lightning alone brings none
    sk.aurora = Clamp01(s.aurora) * (1.0f - 0.8f * v) * (1.0f - 0.7f * Clamp01(sk.clouds * 1.5f));
    sk.ambilight = Clamp01(s.ambilight);
    sk.monX = (float)(monitorRect.left - GetSystemMetrics(SM_XVIRTUALSCREEN)); sk.monY = (float)(monitorRect.top - GetSystemMetrics(SM_YVIRTUALSCREEN));
    sk.ambiRect[0] = (float)(tracker.foreground.left - monitorRect.left); sk.ambiRect[1] = (float)(tracker.foreground.top - monitorRect.top);
    sk.ambiRect[2] = (float)(tracker.foreground.right - monitorRect.left); sk.ambiRect[3] = (float)(tracker.foreground.bottom - monitorRect.top);
    {   // god rays: the occlusion map spans the screen and the way to the (usually off-screen) sun
        float sx = sk.sunPx[0], sy = sk.sunPx[1];
        sk.occRect[0] = std::min(0.0f, sx - 0.06f * w_); sk.occRect[1] = std::min(0.0f, sy - 0.06f * h_);
        sk.occRect[2] = std::max((float)w_, sx + 0.06f * w_); sk.occRect[3] = std::max((float)h_, sy + 0.06f * h_);
        sk.rayDark = 1.0f; sk.motes = 0.7f; sk.burst = 0.3f; sk.antisolar = 0.4f;
        // the music in the light: the beams breathe with the bass and brighten with the sung word
        sk.sunPulse = 1.0f + 0.55f * Clamp01(g_sky.musicBass) * s.mwLight * s.musicWeather + 0.35f * std::max(0.0f, g_sky.musicLight - 1.0f);
        // polar transmittance sector covering the 4 screen corners (or 360 deg if the sun is on-screen)
        constexpr float kPi = 3.14159265f;
        float corners[4][2] = {{0.0f, 0.0f}, {(float)w_, 0.0f}, {0.0f, (float)h_}, {(float)w_, (float)h_}};
        float rMax = 1.0f;
        for (int c = 0; c < 4; c++) rMax = std::max(rMax, std::hypot(corners[c][0] - sx, corners[c][1] - sy));
        sk.sunRMax = rMax * 1.06f;
        if (sx >= -4.0f && sx <= w_ + 4.0f && sy >= -4.0f && sy <= h_ + 4.0f) {
            sk.sunThetaCenter = 0.0f; sk.sunHalfSpan = kPi;
        } else {
            float tc = std::atan2(h_ * 0.5f - sy, w_ * 0.5f - sx);
            float minA = kPi, maxA = -kPi;
            for (int c = 0; c < 4; c++) {
                float a = std::atan2(corners[c][1] - sy, corners[c][0] - sx) - tc;
                a = std::atan2(std::sin(a), std::cos(a));
                minA = std::min(minA, a); maxA = std::max(maxA, a);
            }
            float midA = tc + 0.5f * (minA + maxA);
            sk.sunThetaCenter = std::atan2(std::sin(midA), std::cos(midA));
            sk.sunHalfSpan = std::min(kPi, 0.5f * (maxA - minA) + 0.06f);
        }
        sk.penumbraScale = Lerp(1.10f, 0.68f, ss01(0.05f, 0.55f, sunH));
        sk.cloudSigma = Lerp(28.0f, 14.0f, Clamp01(sk.clouds));
        sk.nearSigma = 26.0f;
        sk.nearDecay = 2.6f;
        sk.sunBreak = Clamp01(sk.clouds * 1.2f) * 0.78f;
    }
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
    if (fx.boltOn > 0.5f) { g_sky.strike.vx = monitorRect.left + boltLight_[0]; g_sky.strike.vy = monitorRect.top + boltLight_[1]; g_sky.strike.vAt = g_sky.strike.time; }
    else if (g_sky.strike.vAt == g_sky.strike.time) {
        // a bolt on the neighbouring screen: its sheet of light spills over from that side
        fx.boltPos[0] = (float)(g_sky.strike.vx - monitorRect.left); fx.boltPos[1] = (float)(g_sky.strike.vy - monitorRect.top);
        fx.boltOn = 0.25f;
    } else { fx.boltPos[0] = w_ * 0.5f; fx.boltPos[1] = h_ * 0.3f; }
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
    // the Fogged Glass look used to breathe its own fog around the words whatever the weather was set to; it keeps
    // its type style, but never puts fog on the screen the user did not ask for
    wc.foggedLyrics = 0.0f;
    {
        // living Fogged Glass: each sung word leaves a little water on the pane under it, now and then enough to run
        float sung[8 * 3];
        int n = kinetic::SungSince(sungSeen_, sung, 8);
        if (wc.foggedLyrics > 0.5f) breathT_ = std::max(breathT_, 12.0f);   // keeps the breath layer (and its ghosts) alive
        if (wc.foggedLyrics > 0.5f)
            for (int k = 0; k < n; k++) {
                float x = sung[k * 3] * w_, y = sung[k * 3 + 1] * h_ + 26.0f * dpi_;
                glass_.Splash(x + rng_.Range(-30.0f, 30.0f) * dpi_, y, 0.25f + 0.35f * sung[k * 3 + 2], 18.0f * dpi_);
            }
    }
    // the front window only counts when it is a real one on this monitor (not the desktop or a fullscreen game)
    wc.sandwich = (s.stormDepth > 0.001f && !s.wallpaperMode) ? Clamp01(s.stormDepth) : 0.0f;
    if (wc.sandwich > 0 || s.windowShadows > 0.001f || s.windowDepth > 0.001f || s.sun > 0.003f || g_sky.sunBreak > 0.003f || (rainNow > 0.08f && s.windowsAreRoofs)) {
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
    ID3D11SamplerState* samps[] = {g_gpu.linearClamp.Get(), g_gpu.pointClamp.Get(), g_gpu.linearWrap.Get(), g_gpu.linearClamp.Get(), g_gpu.linearClamp.Get()};
    ctx->PSSetSamplers(0, 5, samps);
    ctx->VSSetSamplers(0, 5, samps);
    ctx->CSSetSamplers(0, 5, samps);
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
    if (g_sky.hasSnowLedges) for (auto& e : tracker.Sheds()) pendingSheds_.push_back(e);   // no snow: nothing to shake off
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
            if (e.slot > 0 && e.slot < kWindowSlots && g_sky.hasSnowLedges)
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
    if (s.windowsAreRoofs && !tracker.Ploughs().empty() && g_sky.hasSnowLedges) {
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
        debrisUntil_ = g_sky.time + 12.0;   // keep the debris pass running until these clumps have landed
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

        // autumn leaves
        uint32_t leafActive = s.leaves > 0.003f ? (uint32_t)(std::pow(Clamp01(s.leaves), 1.3f) * kMaxLeaves * std::min(1.0f, (float)w_ * h_ / (2560.0f * 1440.0f) + 0.3f)) : 0u;
        if (leafActive > 0) leafDrain_ = 1200; else if (leafDrain_ > 0) leafDrain_--;
        if (leafActive > 0 || leafDrain_ > 0) {
            struct { uint32_t active; float amount, pad[2]; } lc{leafActive, s.leaves, {0, 0}};
            Upload(leafCb_.Get(), &lc, sizeof lc);
            ctx->CSSetConstantBuffers(8, 1, leafCb_.GetAddressOf());
            ctx->CSSetShaderResources(0, 1, spanSrv_.GetAddressOf());
            ctx->CSSetUnorderedAccessViews(0, 1, leafUav_.GetAddressOf(), nullptr);
            ctx->CSSetShader(g_gpu.CS("leaves.hlsl", "CS_Leaves"), nullptr, 0);
            ctx->Dispatch(kMaxLeaves / 64, 1, 1);
            ctx->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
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

        // no snow anywhere and nothing flying: the pile and debris passes have nothing to do
        pileWork_ = g_sky.hasSnowLedges || c.snowActive > 0 || snowDrain_ > 0;
        const bool debrisWork = pileWork_ || fxOn || g_sky.time < debrisUntil_;
        if (debrisWork) {
            ID3D11UnorderedAccessView* ud[] = {heightUav_.Get(), debrisUav_.Get()};
            ctx->CSSetUnorderedAccessViews(1, 2, ud, nullptr);
            ctx->CSSetShader(g_gpu.CS("snow.hlsl", "CS_Debris"), nullptr, 0);
            ctx->Dispatch((kMaxDebris + 255) / 256, 1, 1);
            if (pileWork_) {
                ctx->CSSetShader(g_gpu.CS("snow.hlsl", "CS_Settle"), nullptr, 0);
                ctx->Dispatch((cols_ + 63) / 64, kMaxSlots, 1);
            }
            ctx->CSSetUnorderedAccessViews(1, 2, nullUav, nullptr);
        }

        // 1D pre-smooth of snow heights -> (h, dh/dx) once per column instead of 63 taps per pixel in PS_Pile!
        if (pileWork_) {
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
            // bake the frost pattern when it has grown visibly (see PS_FrostBake)
            if (ic.vis > 0.003f && std::abs(ic.reach - frostBakedReach_) > 0.0015f) {
                int fw = std::max(1, w_ / 2), fh = std::max(1, h_ / 2);
                if (!frostTex_[0]) {
                    const UINT rt = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
                    MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, fw, fh, rt, frostTex_[0], &frostSrv_[0], nullptr, &frostRtv_[0]);
                    MakeTexture(DXGI_FORMAT_R8_UNORM, fw, fh, rt, frostTex_[1], &frostSrv_[1], nullptr, &frostRtv_[1]);
                }
                if (frostRtv_[0] && frostRtv_[1]) {
                    frostBakedReach_ = ic.reach;
                    D3D11_VIEWPORT fv{0, 0, (float)fw, (float)fh, 0, 1};
                    ctx->RSSetViewports(1, &fv);
                    ID3D11RenderTargetView* rts[2] = {frostRtv_[0].Get(), frostRtv_[1].Get()};
                    ctx->OMSetRenderTargets(2, rts, nullptr);
                    ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
                    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
                    ctx->PSSetShader(g_gpu.PS("composite.hlsl", "PS_FrostBake"), nullptr, 0);
                    ctx->Draw(3, 0);
                    ctx->OMSetRenderTargets(0, nullptr, nullptr);
                }
            }
        } else {
            Upload(iceCb_.Get(), &ic, sizeof ic);
        }
    }

    ProfMark(3);
    // --- lyrics: flatten them (with their snow and water) onto the desktop copy, so the glass refracts them,
    // and build their bloom
    ID3D11ShaderResourceView* scene = cap && cap->srv ? cap->srv.Get() : blackSrv_.Get();
    if (cap && !(lyrics && behindGlass)) cap->EnsureMips();   // otherwise the lyric scene copy below makes its own mips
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
        ID3D11ShaderResourceView* fr[2] = {frostSrv_[0] ? frostSrv_[0].Get() : blackSrv_.Get(), frostSrv_[1] ? frostSrv_[1].Get() : blackSrv_.Get()};
        ctx->PSSetShaderResources(13, 2, fr);
        ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("composite.hlsl", "PS_Composite"), nullptr, 0);
        ctx->Draw(3, 0);
        ctx->PSSetShaderResources(0, 7, nullSrv);
        ctx->PSSetShaderResources(11, 1, nullSrv);
        ctx->PSSetShaderResources(13, 2, nullSrv);
    }

    ProfMark(6);
    // --- sun polar transmittance (runs before particles, clouds, fog, and sun so every consumer shares gSunPolar on t15)
    if (sunOn) {
        const UINT rt = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        const UINT csBind = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        int wantOccW = std::max(8, (int)(w_ * 1.45f / 2)), wantOccH = std::max(8, (int)(h_ * 1.65f / 2));
        if (!sunOccTex_ || sunOccW_ != wantOccW || sunOccH_ != wantOccH) {
            sunOccW_ = wantOccW; sunOccH_ = wantOccH;
            MakeTexture(DXGI_FORMAT_R8G8_UNORM, sunOccW_, sunOccH_, rt, sunOccTex_, &sunOccSrv_, nullptr, &sunOccRtv_);
        }
        if (!sunPolarRaw_) MakeTexture(DXGI_FORMAT_R16G16_FLOAT, 1024, 128, csBind, sunPolarRaw_, &sunPolarRawSrv_, &sunPolarRawUav_, nullptr);
        if (!sunPolarTex_) MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, 1024, 128, csBind, sunPolarTex_, &sunPolarSrv_, &sunPolarUav_, nullptr);
        if (sunOccRtv_ && sunPolarRawUav_ && sunPolarUav_) {
            ctx->PSSetShaderResources(15, 1, nullSrv);
            // Pass 1: half-res 2-channel occlusion (R: real clouds + off-screen gobo, G: lyrics + leaves)
            D3D11_VIEWPORT ov{0, 0, (float)sunOccW_, (float)sunOccH_, 0, 1};
            ctx->RSSetViewports(1, &ov);
            ctx->OMSetRenderTargets(1, sunOccRtv_.GetAddressOf(), nullptr);
            ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
            ctx->PSSetShader(g_gpu.PS("sky.hlsl", "PS_SunOcc"), nullptr, 0);
            ctx->Draw(3, 0);
            if (leafDrain_ > 0) {
                ctx->OMSetBlendState(g_gpu.blendMax.Get(), nullptr, 0xffffffff);
                ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
                ctx->VSSetShaderResources(0, 1, leafSrv_.GetAddressOf());
                ctx->VSSetShader(g_gpu.VS("leaves.hlsl", "VS_LeafOcc"), nullptr, 0);
                ctx->PSSetShader(g_gpu.PS("leaves.hlsl", "PS_LeafOcc"), nullptr, 0);
                ctx->DrawInstanced(4, kMaxLeaves, 0, 0);
                ctx->VSSetShaderResources(0, 1, nullSrv);
            }
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            // Pass 2: polar Beer-Lambert prefix scan (1024 angles x 128 radial steps)
            ctx->CSSetShaderResources(4, 1, sunOccSrv_.GetAddressOf());
            ctx->CSSetUnorderedAccessViews(0, 1, sunPolarRawUav_.GetAddressOf(), nullptr);
            ctx->CSSetShader(g_gpu.CS("sky.hlsl", "CS_SunPolar"), nullptr, 0);
            ctx->Dispatch(16, 1, 1);
            ctx->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
            ctx->CSSetShaderResources(4, 1, nullSrv);
            // Pass 3: 1D angular blur along theta (R sharp, G mid, B wide, A blocker rOcc)
            ctx->CSSetShaderResources(5, 1, sunPolarRawSrv_.GetAddressOf());
            ctx->CSSetUnorderedAccessViews(0, 1, sunPolarUav_.GetAddressOf(), nullptr);
            ctx->CSSetShader(g_gpu.CS("sky.hlsl", "CS_PolarBlurX"), nullptr, 0);
            ctx->Dispatch(8, 128, 1);
            ctx->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
            ctx->CSSetShaderResources(5, 1, nullSrv);
            // restore main render target and bind gSunPolar globally on t15
            ctx->OMSetRenderTargets(1, &target, nullptr);
            ctx->RSSetViewports(1, &vp);
            ctx->PSSetShaderResources(15, 1, sunPolarSrv_.GetAddressOf());
        } else {
            ctx->PSSetShaderResources(15, 1, blackSrv_.GetAddressOf());
        }
    } else {
        ctx->PSSetShaderResources(15, 1, blackSrv_.GetAddressOf());
    }
    // --- particles and lightning, blended over the composite
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11ShaderResourceView* desk = scene;
    if (boltLive) {
        ctx->VSSetShaderResources(0, 1, boltSrv_.GetAddressOf());
        ctx->OMSetBlendState(g_gpu.blendAdd.Get(), nullptr, 0xffffffff);
        ctx->VSSetShader(g_gpu.VS("lightning.hlsl", "VS_Bolt"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("lightning.hlsl", "PS_BoltGlow"), nullptr, 0);
        ctx->DrawInstanced(4, (UINT)bolt_.size(), 0, 0);
        ctx->OMSetBlendState(g_gpu.blendMax.Get(), nullptr, 0xffffffff);
        ctx->PSSetShader(g_gpu.PS("lightning.hlsl", "PS_BoltCore"), nullptr, 0);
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
        if (pileWork_) ctx->DrawInstanced(4, (UINT)spans_.size(), 0, 0);
        ctx->PSSetShaderResources(0, 3, nullSrv);
    }
    ProfMark(7);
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
    ProfMark(8);
    if (c.rainActive > 0 || rainDrain_ > 0) {
        ID3D11ShaderResourceView* v[] = {rainSrv_.Get()};
        ctx->VSSetShaderResources(0, 1, v);
        ctx->PSSetShaderResources(1, 1, &desk);
        ctx->VSSetShader(g_gpu.VS("rain.hlsl", "VS_Rain"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("rain.hlsl", "PS_Rain"), nullptr, 0);
        uint32_t nRain = (rainDrain_ > 0 && c.rainActive == 0) ? kMaxRain : std::min<uint32_t>(kMaxRain, c.rainActive + 256);
        ctx->DrawInstanced(4, nRain, 0, 0);
    }
    ProfMark(9);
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
    ProfMark(10);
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
    if (leafDrain_ > 0) {
        ctx->VSSetShaderResources(0, 1, leafSrv_.GetAddressOf());
        ctx->PSSetShaderResources(1, 1, &desk);
        ctx->VSSetShader(g_gpu.VS("leaves.hlsl", "VS_Leaf"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("leaves.hlsl", "PS_Leaf"), nullptr, 0);
        ctx->DrawInstanced(4, kMaxLeaves, 0, 0);
        ctx->VSSetShaderResources(0, 1, nullSrv);
    }
    ProfMark(11);
    // --- the sky: storm cloud band, ground fog, the sun (shafts, rainbow, glints, flare, window edges) and the time-of-day grade
    // northern lights and ambilight, under the clouds
    {
        const bool auroraOn = s.aurora > 0.003f, ambiOn = s.ambilight > 0.003f && cap && cap->available && tracker.foreground.right > tracker.foreground.left;
        if (auroraOn || ambiOn) {
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
            ctx->VSSetConstantBuffers(4, 1, winCb_.GetAddressOf());
            ctx->OMSetBlendState(g_gpu.blendAdd.Get(), nullptr, 0xffffffff);
            ctx->PSSetShaderResources(0, 1, &desk);
            ctx->PSSetShader(g_gpu.PS("aurora.hlsl", "PS_Aurora"), nullptr, 0);
            ctx->Draw(3, 0);
            ctx->PSSetShaderResources(0, 1, nullSrv);
        }
    }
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
            ctx->OMSetBlendState(g_gpu.blendPremul.Get(), nullptr, 0xffffffff);   // light added, the gaps between the beams shaded
            ctx->PSSetShaderResources(1, 1, fieldSrv_.GetAddressOf());
            ctx->PSSetShaderResources(4, 1, sunOccSrv_ ? sunOccSrv_.GetAddressOf() : blackSrv_.GetAddressOf());
            ctx->PSSetShader(g_gpu.PS("sky.hlsl", "PS_Sun"), nullptr, 0);
            ctx->Draw(3, 0);
            ctx->PSSetShaderResources(4, 1, nullSrv);
            if (wc.count > 0) {
                ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
                ctx->VSSetShader(g_gpu.VS("sky.hlsl", "VS_Edge"), nullptr, 0);
                ctx->PSSetShader(g_gpu.PS("sky.hlsl", "PS_Edge"), nullptr, 0);
                ctx->DrawInstanced(4, wc.count * 2, 0, 0);
            }
            ctx->PSSetShaderResources(1, 1, nullSrv);
        }
    }
    ProfMark(12);
    ctx->VSSetShaderResources(0, 2, nullSrv);
    ctx->PSSetShaderResources(0, 11, nullSrv);
    ctx->PSSetShaderResources(15, 1, nullSrv);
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
    ProfMark(13);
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
                static const char* nm[kProf] = {"capture", "lyrics", "sim", "field+fog", "lyric scene", "shafts+bolt", "composite", "piles", "snowmen", "rain", "snow+debris", "hail", "sky", "ring copy"};
                char line[300]; int n = snprintf(line, sizeof line, "gpu passes %d:", index);
                for (int i = 0; i < kProf; i++) { n += snprintf(line + n, sizeof line - n, " %s %.3f", nm[i], tPass_[i] / tCount_); tPass_[i] = 0; }
                LOG("%s", line);
                tSum_ = 0; tCount_ = 0;
            }
        }
    }
}
