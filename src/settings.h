#pragma once
#include <string>
#include <vector>

// Kinetic lyrics options
struct LyricSettings {
    bool enabled = true;
    int layout = 0;            // 0 = auto, else index into the layout list + 1
    int themeSet = 0;          // 0 mixed, 1 energetic, 2 smooth, 3 letters
    float chaos = 0.35f;
    float react = 0.6f;        // beat reactivity
    float camera = 0.5f;       // camera movement amount
    int background = 0;        // 0 none (overlay), 1 dim, 2 album art, 3 colour gradient, 4 flowing colours
    float bgOpacity = 0.85f;
    float dim = 0.55f;
    bool autoAccent = true;
    float accent[3] = {1.0f, 0.3f, 0.43f};
    float offset = 0;          // seconds, + = earlier
    bool showInfo = true;
    bool idleClock = true;
    bool autoSync = true;      // correct the lyric clock by listening to the vocals
    float glow = 0.6f;
    float hdrBoost = 1.6f;     // sung word brightness above paper white on HDR screens
    float scale = 1.0f;        // overall text size
    int area = 0;              // 0 full screen, 1 centre band, 2 lower third
    bool carry = true;         // shared words travel to the next line
    bool choreo = true;        // verse/chorus choreography
    int monitor = 0;
    int look = 0;              // 0 auto (a direction chosen to fit each song), else a direction by hand (kinetic::StyleName(look - 1))
    float variety = 0.4f;      // how far auto may stray from the best-fitting direction
    bool sfx = false;          // sound effects that move with the words (experimental)
    float sfxVolume = 0.7f;
    int sfxLook = 0;           // sound character: 0 follows the song's direction, else a direction by hand (kinetic::StyleName(sfxLook - 1))
};


// Every visual and audio parameter of the weather. All "amount" values are 0..1.
struct Settings {
    // rain falling through the air
    float rain = 0.55f;
    float rainSpeed = 0.6f;
    float rainLength = 0.5f;
    float splashes = 0.7f;
    // water on the glass between you and the desktop
    float glass = 0.6f;
    float dropSize = 0.5f;
    float refraction = 0.7f;
    // drop behaviour
    float stickiness = 1.0f;     // how long drops cling before they run
    float slideSpeed = 1.0f;
    float beads = 1.0f;          // beads runners leave behind
    // optics
    float roundness = 0.2f;      // contact angle: flat film .. round bead
    float specular = 0.5f;       // glints
    float rimDark = 0.35f;       // dark total-reflection rim
    float dispersion = 0.5f;     // colour fringes in big drops
    float dropBlur = 0.0f;       // softness of the image inside drops
    // mist and condensation
    float mist = 0.25f;          // outer spray mist that runners clear
    float fog = 0.15f;           // inner condensation your cursor wipes
    float fogRegrow = 0.4f;
    float fogGlow = 0.6f;
    float dirt = 0.25f;          // water spots and smudges on the pane
    float focus = 0.0f;          // 0 = desktop sharp, 1 = desktop out of focus behind the glass
    // thunderstorm
    float storm = 0.3f;          // lightning frequency
    float lightning = 0.8f;      // flash brightness (goes above SDR white on HDR screens)
    // snow
    float snow = 0.0f;
    float snowSize = 0.5f;
    float snowPile = 0.6f;       // how high snow builds up on window tops and the taskbar
    float bokeh = 0.6f;          // depth of field on near flakes
    // air
    float wind = 0.25f;          // -1..1, sign is direction
    float gusts = 0.5f;
    float darkness = 0.18f;      // overcast dimming of the desktop
    float vignette = 0.35f;
    float haze = 0.0f;           // drifting fog in the air behind the glass
    float shading = 0.6f;        // depth of the drops: cast shadows and caustic light
    float reflect = 0.4f;        // wet sill along the bottom of the screen that mirrors the desktop
    // master control: 0 = full cinematic weather, 1 = the desktop stays easy to read
    float clarity = 0.25f;
    int preset = -1;             // built-in preset last applied, -1 = custom
    std::string userPreset;      // saved preset last applied, empty = none
    // behaviour
    bool windowsAreRoofs = true;
    bool keepFocusClear = false;
    bool cursorInteracts = true;
    bool pauseFullscreen = true;
    bool showInCapture = true;   // visible to screen sharing, recording and screenshots (Discord, OBS)
    int fpsCap = 0;              // 0 = monitor refresh rate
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
    // how much each part of the weather follows the music (defaults = the "subtle" preset)
    float mwRain = 0.3f, mwWind = 0.3f, mwLightning = 0.15f, mwSnow = 0.35f;
    float mwDrops = 0.25f, mwFog = 0.3f, mwSill = 0.35f, mwLight = 0.35f;
    void MusicPreset(int level);     // 0 subtle, 1 musical, 2 full show
    float mwLook = 0.5f;             // the weather's light takes the playing song's colours (palette, warmth, darkness)
    int uiPage = 0;                  // settings window: last open page, and which pages show their Advanced controls (bit per page)
    int uiAdv = 0;
    int dropQuality = 1;             // 0 standard, 1 high (32-bit water field, supersampled drop edges, sharper image inside)

    void Load();
    void Save() const;
    void ApplyPreset(int index);
    // every weather value moves towards the target at its own pace (presets roll in like real weather)
    void EaseWeather(const Settings& target, float dt);
    // saved presets: %APPDATA%\overcast\presets\<name>.ini, weather values only
    bool SaveUserPreset(const std::string& name) const;
    bool ApplyUserPreset(const std::string& name);
    static void DeleteUserPreset(const std::string& name);
    static std::vector<std::string> UserPresets();
    static bool Exists();        // false on the very first run
};

extern const char* kPresetNames[];
extern const int kPresetCount;
