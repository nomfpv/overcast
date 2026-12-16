<img src="docs/media/icon.png" alt="overcast icon: a pixel-art rain cloud with the Triforce, a music note and falling rupees" width="96" align="right">

# overcast

**Rain, snow and storms on the glass of your desktop, and song lyrics that move with the music.**

overcast is a Windows desktop overlay written in C++20 and Direct3D 11. It draws weather over everything you are doing: rain falling past your windows, drops running down a pane of glass that bends the desktop behind it, lightning, snow settling on window edges. When music plays it adds animated "kinetic" lyrics for the song, timed to the words and to the beat, and the weather reacts to the music too.

<p align="center">
  <img src="docs/media/hero.jpg" alt="Rain on glass over a neon city, with the lyric line 'burning in the overcast' set across the pane" width="100%">
</p>

All pictures and animations in this README were rendered by overcast itself, offscreen, over wallpapers made for this page and over the app's built-in demo song (original words written for the app). Nothing in them comes from a real desktop or a real song.

---

## Contents

- [Features](#features) - [Gallery](#gallery) - [Requirements](#requirements) - [Install](#install) - [Using it](#using-it) - [Sounds](#sounds) - [Privacy](#privacy) - [Building from source](#building-from-source) - [Command-line and test modes](#command-line-and-test-modes) - [Known limits](#known-limits) - [Credits](#credits) - [Licence](#licence)

---

## Features

### Weather

- **Rain, snow, lightning and wind**, each with its own sliders (amount, speed, streak length, splashes, flake size, gusts, fog banks, overcast dimming, vignette).
- **Rain on glass.** A pane of water sits between you and the desktop. Drops cling, merge, run and leave trails of beads; they refract the desktop behind them, with dark rims, glints, colour fringes and depth shading. Condensation can fog the pane, and your cursor wipes it clear (it slowly grows back).
- **Ten built-in presets:** Drizzle, Study rain, Rain on glass, Downpour, Thunderstorm, Window seat, Foggy morning, Snowfall, Blizzard, and Lyrics only (no weather at all, just the lyrics over a clear desktop). Your own settings can be saved as named presets.
- **Windows as roofs.** Rain splashes on the tops of your windows and the taskbar, and snow piles up on them. Optional, and the focused window can be kept clear.
- **Viewability.** One control, from "Full weather" to "Barely there", that thins everything that hides the desktop (dimming, fog, blur, distortion) and keeps the motion.
- **Sound.** Rain, wind, thunder, hail and blizzard loops with volume sliders, if you provide the recordings (see [Sounds](#sounds)).
- **Multi-monitor aware,** hides itself in fullscreen apps and games (optional), can be shown or hidden in screen sharing and screenshots (Discord, OBS), and can start with Windows.

### Lyrics

- **Works with any player that reports to the Windows media controls** (Spotify, browsers, anything with media keys). overcast reads the title, artist, album, cover and position from the Windows media session.
- **Time-synced lyrics from several sources,** with word timing where a source has it (LRC, enhanced LRC, YRC, KRC and LRCLIB lyricsfile formats are understood). Sections (verse, pre-chorus, chorus, bridge), repeated choruses, ad-libs and instrumental breaks are detected from the text.
- **Follows seeks at once** for players that report their position. The song clock is learned per player, because players differ a lot in how often and how accurately they report.
- **Listening-based fine sync.** overcast listens to the audio that is playing (every app except itself) and nudges the lyric clock until the words land on the singing. Learned corrections are remembered per song; "Re-sync lyrics" forgets them for the playing song and listens again. There is also a manual offset, which the tray flyout nudges in 0.1 s steps.
- **Beat and tempo tracking,** with detection of build-ups, breakdowns and the moment the kick comes back (the "drop"). The lyric layer and the weather both react to it.
- **Slowed and sped-up versions** (titles such as "slowed", "sped up", "nightcore") are recognised and the original song's lyrics are rescaled in time to match.
- **Styles chosen from the song.** There are 12 art directions (Neon Night, Editorial, Brutalist, Cold Minimal, Warm Analogue, Dream, Hyper, Terminal, Handwritten, Mono Punk, Sunset Pop, Velvet). In automatic mode one is picked to fit each song from its lyrics and character; a "variety" slider decides how far it may stray, or you can pin one by hand. The accent colour can be taken from the album art.
- **Layouts, camera moves and choreography:** words are set in several compositions (stack, wall, inline, crescendo, vertical, whisper, stream), shared words travel from one line to the next, and verses and choruses are staged differently.
- **Lyrics sit behind the glass,** so drops bend the words, rain splashes on the letters and snow caps them (each can be turned down).
- **Music reacts the other way too:** rain swells in a chorus, drops run on bass, fog breathes, the sill ripples on kicks, lightning can answer a drop, and the weather's light takes the colours of the song. This works with any audio, with or without lyrics.
- Experimental: sound effects that move with the words.

### Performance

These are facts from the code and from offscreen test runs, not benchmarks on your machine:

- The glass simulation runs on a worker thread beside the GPU work.
- The window tracker does not scan every frame: it rescans when Windows reports that a window moved, opened, closed or changed focus, with a 100 ms safety scan.
- Frames are paced to the refresh rate of the fastest monitor; a frame-rate cap (120, 60 or 30 fps) is available.
- The overlay pauses itself while a fullscreen app has the focus (optional), and always while the PC is locked, asleep or the display is off.
- In an offscreen 2560x1440 test render of the "Rain on glass" preset the frame loop averaged about 3 ms of CPU time per frame. The app logs its own per-stage frame timing to `%APPDATA%\overcast\log.txt`, so you can check on your own hardware.

---

## Gallery

Rendered by overcast at 2560x1440 with the settings viewability turned all the way to "Full weather".

<table>
  <tr>
    <td><img src="docs/media/weather-drizzle.jpg" alt="Drizzle over a dusk lake"><br><sub>Drizzle</sub></td>
    <td><img src="docs/media/weather-downpour.jpg" alt="Downpour over a neon street"><br><sub>Downpour</sub></td>
  </tr>
  <tr>
    <td><img src="docs/media/weather-storm.jpg" alt="Thunderstorm with a lightning strike over a city"><br><sub>Thunderstorm, with a strike</sub></td>
    <td><img src="docs/media/weather-fog.jpg" alt="Foggy morning on the glass"><br><sub>Foggy morning</sub></td>
  </tr>
  <tr>
    <td><img src="docs/media/weather-snow.jpg" alt="Snowfall over mountains"><br><sub>Snowfall</sub></td>
    <td><img src="docs/media/weather-blizzard.jpg" alt="Blizzard with frost on the glass"><br><sub>Blizzard</sub></td>
  </tr>
</table>

### In motion

<table>
  <tr>
    <td colspan="2"><img src="docs/media/lyrics-chorus.webp" alt="A chorus of the built-in demo song, with the words animated on the glass"><br><sub>A chorus: the words land on the beat and the drops bend them</sub></td>
  </tr>
  <tr>
    <td><img src="docs/media/rain-glass.webp" alt="Rain running down the glass"><br><sub>Rain running down the glass</sub></td>
    <td><img src="docs/media/lightning.webp" alt="A lightning strike"><br><sub>A lightning strike</sub></td>
  </tr>
  <tr>
    <td><img src="docs/media/build-drop.webp" alt="A build-up and the drop of a song"><br><sub>Build-up and drop: the pane shudders, a gust drives the rain, lightning answers</sub></td>
    <td><img src="docs/media/beat-visuals.webp" alt="Beat visuals during an instrumental break"><br><sub>An instrumental break: beat visuals instead of words</sub></td>
  </tr>
</table>

The animations are short clips that loop with a jump. They are webp files; if your browser shows a still image, open them in a current browser.

---

## Requirements

- Windows 10 version 2004 or later, or Windows 11.
- A GPU with DirectX 11 support.
- For lyrics: a player that reports to the Windows media controls, and an internet connection (see [Privacy](#privacy)).

## Install

1. Download `overcast-<version>-setup.exe` from the [Releases page](https://github.com/nomfpv/overcast/releases).
2. Run it. It installs for your user account only (no administrator prompt) into `%LOCALAPPDATA%\Programs\overcast`, adds overcast to the Start menu, and can add a desktop shortcut and start overcast when you sign in.
3. The setup is not code-signed, so Windows SmartScreen may warn about an unknown publisher. If you trust the download, choose "More info", then "Run anyway".

Settings open on the first run. To remove overcast, use Settings > Apps > Installed apps; it asks whether to keep your settings too. overcast keeps its data in `%APPDATA%\overcast`; the only other thing it can change is the "start with Windows" entry, if you switch that on.

No installer wanted? `overcast-<version>-portable.zip` holds the same files: unzip it anywhere and run `overcast.exe`.

## Using it

overcast lives in the system tray.

- **Left-click the tray icon** for the quick panel: the song that is playing (cover, title, artist, progress), how the lyrics are doing, a switch to show or hide them, lyric timing earlier or later, Re-sync, the ten weather presets, viewability, pause and the way to all settings. It closes when you click elsewhere or press Esc.
- **Right-click** for a short menu: Settings, Pause weather, Show lyrics, Re-sync lyrics, Quit.
- **Double-click** the tray icon to open the settings window.
- **Ctrl + Alt + W** pauses and resumes the weather.
- Running the exe a second time opens the settings of the running copy instead of starting another.


The settings window has a preset grid and the viewability control at the top, and six tabs:

| Tab | What is in it |
| --- | --- |
| Weather | Rain, lightning, snow, and air (wind, gusts, fog banks, overcast, vignette) |
| Glass | Water on the glass, drop size, condensation, background blur, drop behaviour (stickiness, run speed, trail beads), optics (roundness, refraction, depth shading, wet sill reflections, glints, dark rims, colour fringes), mist and water spots |
| Lyrics | Show or hide lyrics, style (automatic or one of the 12), text size, screen, timing (auto-sync, offset), how the weather touches the words, background (none, dim, album art, colour gradient, flowing colours), glow, HDR punch, accent colour, layout, chaos, beat reaction, camera, the song card, the idle clock, experimental lyric sound effects |
| Music | Master amount for the music reaction, the song's colours on the weather, and per-effect amounts (rain, gusts, lightning, snow, drops, fog, sill, words) |
| Sound | Weather sound on or off, volumes (master, rain, wind, thunder) |
| System | Windows as roofs, cursor plays with the weather, keep the focused window clear, hide in fullscreen apps and games, show in screen sharing, start with Windows, frame rate |

Double-click any slider to put it back to its default. Right-click a saved preset to overwrite or delete it.

## Sounds

The weather sound recordings come from the BBC Sound Effects archive. Its licence (BBC RemArc: personal, educational and research use only) forbids publishing or redistributing the recordings, so **they are not included in this repository or in the releases.** overcast runs without them, silently.

[`sounds/README.txt`](sounds/README.txt) lists all 42 recordings by category (rain on a window, soft rain, rain on a roof, heavy rain, storm, thunder near / roll / far, wind, blizzard, hail), their BBC ids and descriptions. To get sound, download those recordings from the archive yourself (`sound-effects.bbcrewind.co.uk`), convert them to FLAC if you like, name them as in the list (for example `rain_window_07043376.flac`) and put them in a `sounds` folder next to `overcast.exe`. `.flac`, `.wav`, `.mp3` and `.ogg` files in that folder are picked up. Check the archive's own terms before you use them.

## Privacy

The code contains no telemetry and no update check; the only network code is the lyric lookup:

- **What is sent:** the title and artist of the playing song (and, to some services, its duration, to pick the right version) as search queries to the lyric services. Nothing else is sent.
- **To whom:** LRCLIB (`lrclib.net`), NetEase Cloud Music (`music.163.com`), Kugou (`lyrics.kugou.com`), QQ Music (`c.y.qq.com`), Genius (`genius.com`, plain text only) and lyrics.ovh (`api.lyrics.ovh`, plain text only). Lookups start when a player reports a song; connections to the services may be opened ahead of time so the first lookup is fast.
- **Stored locally** under `%APPDATA%\overcast`: `settings.ini`, your saved presets (`presets\`), a cache of fetched lyrics (`lyrics\`), learned lyric timing corrections per player and song (`sync2.tsv`, `sync.tsv`), and a log (`log.txt`).
- The desktop is read through the Windows desktop duplication API to draw the glass over it. It stays on your GPU and is never saved or sent. Whether the weather itself shows up in screen sharing, recordings and screenshots is a setting ("show in screen sharing").
- Audio: overcast listens to the system audio output (loopback) to find the beat and vocals. It analyses it in memory and does not record it.

## Building from source

Requirements: Windows 10/11, Visual Studio with the "Desktop development with C++" tools (MSVC), CMake 3.24 or newer, and Ninja. The libraries are vendored or submodules.

```powershell
git clone --recursive https://github.com/nomfpv/overcast.git
cd overcast
.\build.ps1            # Release, or: .\build.ps1 -Config Debug
```

`build.ps1` finds the newest Visual Studio with `vswhere`, configures with CMake and Ninja, and builds `build\Release\overcast.exe`. The shaders are copied next to the exe after the build. A development build also looks for shaders and `sounds` in the source tree, so shaders can be edited live. For a build that carries no local paths use `-DOVERCAST_DIST=ON` when configuring.

`tools/make-installer.ps1` makes such a build and packs it into `build\package\overcast-<version>-setup.exe` (with [Inno Setup 6](https://jrsoftware.org/isinfo.php): `winget install JRSoftware.InnoSetup`) and a portable zip. The version comes from `project()` in `CMakeLists.txt`. The app icon is pixel art made by `tools/icon/make-icon-pixel.py` (Pillow).

Display faces for the lyric styles are picked from the fonts installed on the PC, each with a fallback; no fonts are shipped.

## Command-line and test modes

The normal start takes no arguments. These modes render offscreen or run a check and then exit; they are how the pictures above were made.

| Option | What it does |
| --- | --- |
| `--snapshot out.png` | Render the weather to a PNG and exit. Takes `--seconds N`, `--preset N` (0-9), `--frames N --every S`, `--viewability V`, `--strike-at S`, `--fixed-step`, `--no-lyrics`. |
| `--ui-snapshot out.png` | Draw the settings window offscreen to a PNG and exit. Takes `--ui-tab N`, `--ui-width W --ui-height H`, `--ui-scale S`, `--ui-search text`, `--ui-adv`, and `--ui-flyout` for the tray panel instead. |
| `--background img` | With `--snapshot`: use a picture instead of the desktop as the backdrop. |
| `--demo [calm\|mid\|hard]` | Drive the lyric layer from a built-in song. `--demo-start S` picks the moment, `--demo-song N` one of 10 built-in songs in different genres and languages. |
| `--lyrics-test "artist" "title"` | Fetch lyrics and log what was found. |
| `--style-test "artist" "title"` | Log which style the song would get and why. |
| `--sync-test`, `--beat-test`, `--media-test`, `--loopback-test` | Offline checks of the sync, beat tracker, media clock and audio capture. |

Test runs log to `%APPDATA%\overcast\log-test.txt`. `tools\render-clip.ps1` renders a clip of the lyric layer of the demo song to mp4 and a contact sheet.

## Known limits

- Windows only (Direct3D 11, DirectComposition, the Windows media session).
- Players that report no playback position cannot have seeks followed; the lyric clock then runs on extrapolation and the listening-based sync has to do the work. Browsers often report a position only once.
- Lyrics depend on what the lyric services have. Small or new releases may have none, or only plain text (timing is then estimated). Word timing exists only where a source provides it.
- HDR screens are supported (highlights and sung words can glow above paper white), but the demo images here are SDR.
- The unsigned exe will trigger SmartScreen.
- Weather sounds are not included (see [Sounds](#sounds)).

## Licence

overcast is **source-available**, under the MIT License with the Commons Clause License Condition v1.0 (see [`LICENSE`](LICENSE)).

You may use, change and share it, as long as the copyright notice and the licence text are kept; that notice is the credit. A visible link back to [nomfpv/overcast](https://github.com/nomfpv/overcast) is appreciated when you reuse the project or parts of it.

You may **not sell** it: the Commons Clause excludes offering the software, or a product or service whose value comes entirely or substantially from it, for a fee or other consideration.

