#pragma once
#include <string>
#include <vector>

// Kinetic lyrics options
struct LyricSettings {
    bool enabled = true;
    int layout = 0;            // 0 = auto, else index into the layout list + 1
    int themeSet = 0;          // 0 mixed, 1 energetic, 2 smooth, 3 letters
    float chaos = 0.5f;
    float react = 0.85f;       // beat reactivity
    float camera = 0.75f;      // camera movement amount
    int background = 0;        // 0 none (overlay), 1 dim, 2 album art, 3 colour gradient, 4 flowing colours
    float bgOpacity = 0.85f;
    float dim = 0.55f;
    bool autoAccent = true;
    float accent[3] = {1.0f, 0.3f, 0.43f};
    float offset = 0;          // seconds, + = earlier
    bool showInfo = true;
    bool idleClock = true;
    bool autoSync = true;      // correct the lyric clock by listening to the vocals
    float glow = 1.0f;
    float hdrBoost = 2.4f;     // sung word brightness above paper white on HDR screens
    float scale = 1.0f;        // overall text size
    int area = 0;              // 0 full screen, 1 centre band, 2 lower third
    bool carry = true;         // shared words travel to the next line
    bool choreo = true;        // verse/chorus choreography
    bool fontMatch = true;     // fonts matched to the song (its sound, cover, words, and the lettering on the cover)
    bool translation = false;  // show the translation / romanisation of bilingual lyrics as a small line under the main one
    int monitor = 0;
    int look = 0;              // 0 auto (a direction chosen to fit each song), else a direction by hand (kinetic::StyleName(look - 1))
    float variety = 0.6f;      // how far auto may stray from the best-fitting direction
    bool sfx = false;          // sound effects that move with the words (experimental)
    float sfxVolume = 0.7f;
    float letterBlur = 0.9f;   // blur along each letter's own velocity on fast moves (0 = off)
    float depth3d = 0.2f;        // 3D letters: extrusion depth with a lit bevel (0 = flat)
    float shatter = 0.6f;      // letters dissolve into a few fine particles on real drops and strong exits (0 = off)
    bool lightSpill = true;    // the bloom of bright words lights the rain, flakes and fog around them
    int sfxLook = 0;           // sound character: 0 follows the song's direction, else a direction by hand (kinetic::StyleName(sfxLook - 1))
};

// App features: global hotkeys, battery saver, time-of-day schedule, focus timer. Kept by every preset.
struct AppFeatures {
    // global hotkeys: modifiers (Win32 MOD_*) << 16 | virtual key, 0 = none. Order: next preset, previous preset,
    // clear the glass, toggle lyrics, pause the weather (Ctrl+Alt+W, as before), save a PNG snapshot
    bool hotkeys = true;
    int hotkey[8] = {0, 0, 0, 0, (3 << 16) | 'W', 0, 0, 0};
    // battery saver: 0 never, 1 whenever on battery, 2 only on low charge or Windows battery saver
    int batteryMode = 2;
    int batteryFps = 60;
    bool batteryQuality = true;     // standard drops and fewer particles while saving
    // schedule: up to four times of day (minutes after midnight), each with a built-in preset (-1 = slot unused)
    bool schedule = false;
    int schedTime[4] = {7 * 60, 18 * 60, 23 * 60, 12 * 60};
    int schedPreset[4] = {6, 2, 4, -1};
    // focus timer: how dense the rain gets (percent)
    int focusRain = 75;
    // per-app rules: match foreground .exe name (lowercase) -> 0 pause, 1 set clarity, 2 switch preset
    struct AppRule {
        std::string exe;
        int action = 0;         // 0 pause, 1 clarity, 2 preset
        float clarity = 0.85f;
        int preset = 0;
    };
    std::vector<AppRule> appRules;
};

// Every visual and audio parameter of the weather. All "amount" values are 0..1.
struct Settings {
    // rain falling through the air
    float rain = 0.7f;
    float rainSpeed = 0.6f;
    float rainLength = 0.5f;
    float splashes = 0.9f;
    // water on the glass between you and the desktop
    float glass = 0.8f;
    float dropSize = 0.5f;
    float refraction = 1.0f;
    // drop behaviour
    float stickiness = 1.0f;     // how long drops cling before they run
    float slideSpeed = 1.0f;
    float beads = 1.0f;          // beads runners leave behind
    // optics
    float roundness = 0.4f;      // contact angle: flat film .. round bead
    float specular = 1.0f;       // glints
    float rimDark = 0.35f;       // dark total-reflection rim
    float dispersion = 0.9f;     // colour fringes in big drops
    float dropBlur = 0.0f;       // softness of the image inside drops
    // mist and condensation
    float mist = 0.0f;          // outer spray mist that runners clear
    float fog = 0.0f;            // inner condensation your cursor wipes
    float fogRegrow = 0.4f;
    float fogGlow = 1.0f;
    float dirt = 0.25f;          // water spots and smudges on the pane
    float focus = 0.0f;          // 0 = desktop sharp, 1 = desktop out of focus behind the glass
    // thunderstorm
    float storm = 0.45f;          // lightning frequency
    float lightning = 1.2f;      // flash brightness (goes above SDR white on HDR screens)
    // snow
    float snow = 0.0f;
    float snowSize = 0.5f;
    float snowPile = 0.6f;       // how high snow builds up on window tops and the taskbar
    float bokeh = 0.6f;          // depth of field on near flakes
    // air
    float wind = 0.35f;          // -1..1, sign is direction
    float gusts = 0.7f;
    float darkness = 0.18f;      // overcast dimming of the desktop
    float vignette = 0.35f;
    float haze = 0.0f;           // drifting fog in the air behind the glass
    float shading = 1.0f;        // depth of the drops: cast shadows and caustic light
    float reflectStrength = 2.4f; // how strongly the sill, drops and puddles mirror the room and the screen (1 = as before, 3 = extreme)
    float reflect = 0.8f;        // wet sill along the bottom of the screen that mirrors the desktop
    float stormClouds = 0.0f;    // rolling dark storm cloud bank along the top edge of the screen
    float parallax = 0.4f;       // subtle depth-based cursor parallax across rain, snow, haze and sky
    // master control: 0 = full cinematic weather, 1 = the desktop stays easy to read
    float clarity = 0.15f;
    int preset = -1;             // built-in preset last applied, -1 = custom
    std::string userPreset;      // saved preset last applied, empty = none
    // behaviour
    bool windowsAreRoofs = true;
    bool iconSnow = true;        // snow builds small caps on desktop icons
    bool wallpaperMode = false;  // place the weather behind desktop windows (on the wallpaper layer)
    bool keepFocusClear = false;
    bool cursorInteracts = true;
    bool cursorAttract = false;  // cursor gently pulls nearby glass drops toward it so they coalesce
    bool breath = false;          // hold the middle mouse button to breathe a patch of fog onto the glass
    bool pauseFullscreen = true;
    bool showInCapture = true;   // visible to screen sharing, recording and screenshots (Discord, OBS)
    bool snowmen = true;         // snow on the desktop can be rolled into snowballs and built into snowmen
    int fpsCap = 0;              // 0 = monitor refresh rate
    bool halfResAtmo = false;    // render storm clouds, ground fog & grade at half resolution with temporal blend
    // audio
    bool sound = true;
    float volume = 0.6f;
    float rainVolume = 1.0f;
    float windVolume = 0.8f;
    float thunderVolume = 0.9f;
    // lyrics
    LyricSettings ly;
    bool lyricsBehindGlass = true;   // the weather sits in front of the lyrics (drops refract them)
    float lyricWeather = 1.0f;       // how much the weather touches the lyrics: snow caps, splashes, drips, their light, shafts
    float lyricScrim = 0.5f;         // soft shade behind the lyrics where the desktop is bright and busy
    float musicWeather = 1.0f;       // master for the music reaction (0 = off); works with any audio, lyrics or not
    // how much each part of the weather follows the music (defaults = the "musical" preset)
    float mwRain = 0.6f, mwWind = 0.55f, mwLightning = 0.4f, mwSnow = 0.65f;
    float mwDrops = 0.5f, mwFog = 0.55f, mwSill = 0.65f, mwLight = 0.6f;
    void MusicPreset(int level);     // 0 subtle, 1 musical, 2 full show
    float windowShadows = 1.0f;      // lightning: windows shade what is behind them
    float windowDepth = 0.6f;        // windows as depth layers: thicker haze, dimmer lightning and more blur on the far ones
    float thunderShake = 1.0f;       // close thunder shakes the pane (drops run, the sill ripples)
    bool songWeather = false;        // the song picks the weather (sad: soft rain, drops: storm, winter words: snow, bright: clear), blended over the preset
    float mwLook = 0.8f;             // the weather's light takes the playing song's colours (palette, warmth, darkness)
    int uiPage = 0;                  // settings window: last open page, and which pages show their Advanced controls (bit per page)
    int uiAdv = 0;
    AppFeatures af;
    int dropQuality = 1;             // 0 standard, 1 high (32-bit water field, supersampled drop edges, sharper image inside)
    // hail, the sun after a storm, ground fog (weather values: part of presets)
    float fluidWind = 1.0f;          // the cursor, strikes and music drops stir the air the weather moves in
    float stormDepth = 1.0f;         // 3D storm: far rain and snow pass behind the front window, near drops in front
    float aurora = 0;                // northern lights in the upper sky
    float ambilight = 0.4f;           // the front window glows its colours onto the desktop around it
    float leaves = 0;                // autumn leaves tumbling in the wind, resting on window tops for a while
    float hail = 0;                  // ice pellets that bounce off window tops and the taskbar
    float hailSize = 0.5f;
    float sun = 0;                   // the sun breaking through: light shafts, a rainbow, glints, a faint lens flare
    float sunHeight = 0.5f;          // low (warm, long shadows of the day) .. high
    float groundFog = 0;             // low dense fog banks along the bottom of the screen
    float fogClearing = 0;           // how fast the ground fog burns off by itself
    // and the options around them (not part of presets)
    bool sunAuto = true;             // when rain stops after a steady fall, the sun breaks through by itself
    bool stormFronts = true;         // weather organically rolls through lulls, squalls, and clearing breaks
    float sunSide = -1;              // which side the sun is on: negative left, positive right
    bool dayNight = false;           // tint the light and darkness by local time (sunrise and sunset warm, night blue and darker)
    float latitude = 45;             // degrees north (south is negative), for the sun's height
    int season = 0;                  // 0 off, 1 spring, 2 summer, 3 autumn, 4 winter, 5 auto from date
    // strictly opt-in live local weather via Open-Meteo (city name only; no IP/GPS)
    bool liveWeather = false;
    std::string liveCity;
    // per-monitor overrides (up to 4 monitors; preset -1 = follow global)
    bool monEnabled[4] = {true, true, true, true};
    float monScale[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    int monPreset[4] = {-1, -1, -1, -1};

    void Load();
    void Save() const;
    void ApplyPreset(int index);
    // every weather value moves towards the target at its own pace (presets roll in like real weather)
    void EaseWeather(const Settings& target, float dt);
    void KeepEasedFrom(const Settings& prev);
    // saved presets: %APPDATA%\overcast\presets\<name>.ini, weather values only
    bool SaveUserPreset(const std::string& name) const;
    bool ApplyUserPreset(const std::string& name);
    static void DeleteUserPreset(const std::string& name);
    static std::vector<std::string> UserPresets();
    // a short text code of the weather values, to share; and the way back (err gets the reason when it fails)
    std::string ShareCode() const;
    bool ApplyShareCode(const std::string& code, std::string* err);
    static bool Exists();        // false on the very first run
};

extern const char* kPresetNames[];
extern const int kPresetCount;
constexpr int kLyricsOnlyPreset = 9;   // "Lyrics only": nothing may add weather on top of it (song, live weather, storm fronts)
