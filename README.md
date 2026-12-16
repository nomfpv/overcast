<p align="center">
  <img src="docs/media/icon.png" alt="overcast icon" width="84">
</p>

<h1 align="center">overcast</h1>

<p align="center">
  <strong>Live weather on the glass of your Windows desktop, paired with kinetic song lyrics synced to the beat.</strong>
</p>

<p align="center">
  <a href="https://github.com/nomfpv/overcast/releases/latest">Download latest release</a> &nbsp;&middot;&nbsp;
  Windows 10/11 &nbsp;&middot;&nbsp; C++20 &amp; Direct3D 11 &nbsp;&middot;&nbsp; HDR &amp; Multi-Monitor
</p>

<p align="center">
  <img src="docs/media/lyrics-effect.gif" alt="Kinetic lyrics glowing behind rain on glass with wet sill reflections" width="100%">
</p>

---

## Highlights

- **Physics-based weather & glass:** Rain streaks, hail, drifting snow, lightning with window shadows, storm clouds, sunbeams with rainbows, ground fog, and a real-time water pane where drops merge, run, refract the desktop, and clear condensation under your cursor.
- **Interactive desktop:** Rain splashes on window tops and the taskbar; snow builds caps on windows and desktop icons, ploughs when you drag windows, and rolls into snowmen or snowballs you can flick onto the glass.
- **16 built-in presets + live weather:** From *Drizzle*, *Study rain*, and *Blizzard* to *Hail*, *After the storm*, *Misty sunrise*, *Midnight rain*, *Neon drizzle*, and *Winter night* — plus saved presets, share codes, schedules, seasonal/time-of-day tinting, and optional city-only Open-Meteo weather.
- **Kinetic lyrics & audio reaction:** Works with any Windows media player (Spotify, browsers, etc.). Fetches word-synced lyrics, auto-syncs to vocals via loopback audio, tracks beats and drops, and chooses from **13 art directions** (including *Fogged Glass*) while the weather reacts to the music.
- **Built to stay out of your way:** One *Viewability* slider thins obstruction while keeping motion; supports *Wallpaper mode* (behind windows), per-monitor presets, per-app rules, fullscreen auto-pause, HDR highlights, and custom global hotkeys.

---

## Interface

<table>
  <tr>
    <td width="71%" align="center">
      <img src="docs/media/settings-ui.png" alt="overcast settings window"><br>
      <sub>Settings window — presets, viewability, quick sidebar controls, search</sub>
    </td>
    <td width="29%" align="center">
      <img src="docs/media/flyout.png" alt="overcast tray flyout"><br>
      <sub>Tray flyout — now playing, sync nudge, presets</sub>
    </td>
  </tr>
</table>

---

## Gallery

All visuals below were rendered offscreen by overcast itself over synthetic backdrops and the built-in demo song.

<p align="center">
  <img src="docs/media/hero.jpg" alt="Rain on glass with kinetic lyrics over a neon backdrop" width="100%">
</p>

<table>
  <tr>
    <td><img src="docs/media/weather-drizzle.jpg" alt="Drizzle"><br><sub>Drizzle</sub></td>
    <td><img src="docs/media/weather-downpour.jpg" alt="Downpour"><br><sub>Downpour</sub></td>
    <td><img src="docs/media/weather-storm.jpg" alt="Thunderstorm"><br><sub>Thunderstorm</sub></td>
  </tr>
  <tr>
    <td><img src="docs/media/weather-fog.jpg" alt="Foggy morning"><br><sub>Foggy morning</sub></td>
    <td><img src="docs/media/weather-snow.jpg" alt="Snowfall"><br><sub>Snowfall</sub></td>
    <td><img src="docs/media/weather-blizzard.jpg" alt="Blizzard with frost"><br><sub>Blizzard</sub></td>
  </tr>
</table>

<table>
  <tr>
    <td><img src="docs/media/rain-glass.webp" alt="Rain running down the glass"><br><sub>Rain on glass</sub></td>
    <td><img src="docs/media/lightning.webp" alt="Lightning strike"><br><sub>Lightning strike</sub></td>
  </tr>
  <tr>
    <td><img src="docs/media/build-drop.webp" alt="Build-up and drop"><br><sub>Build-up &amp; drop reaction</sub></td>
    <td><img src="docs/media/beat-visuals.webp" alt="Instrumental beat visuals"><br><sub>Instrumental beat visuals</sub></td>
  </tr>
</table>

---

## Install

Requires **Windows 10 (2004+) or Windows 11** and a **DirectX 11 GPU**.

1. Download **`overcast-1.1.0-setup.exe`** from the [Releases page](https://github.com/nomfpv/overcast/releases/latest) (user-level install to `%LOCALAPPDATA%\Programs\overcast`, no admin prompt needed) — or grab **`overcast-1.1.0-portable.zip`** and run `overcast.exe`.
2. Because the binary is not code-signed, Windows SmartScreen may show a warning: click **More info** → **Run anyway**.

### Controls

- **Left-click tray icon:** Quick flyout (now playing, lyric toggle & timing nudge, presets, viewability, pause).
- **Double-click tray icon:** Open Settings window.
- **Right-click tray icon:** Settings, Pause, Lyrics, Re-sync, Quit.
- **Global hotkeys** (rebindable under *System*): `Ctrl+Alt+W` pause/resume, plus bindings for next/previous preset, wipe glass, toggle lyrics, and save snapshot (`%USERPROFILE%\Pictures\overcast`).

---

## Sounds

Weather audio uses recordings from the BBC Sound Effects archive (BBC RemArc licence — personal/educational use only), so audio files are **not** bundled. overcast runs silently without them, and generates procedural one-shots (snowball splats, icicle snaps) natively.

To enable full ambient rain, wind, hail, and thunder audio, see [`sounds/README.txt`](sounds/README.txt) for filenames and drop `.flac`/`.wav`/`.mp3`/`.ogg` files into a `sounds/` folder next to `overcast.exe`.

---

## Privacy

- **No telemetry, no analytics, no auto-updater.**
- **Lyrics:** Sends only the currently playing song's title, artist, and duration to public lyric providers (LRCLIB, NetEase, Kugou, QQ Music, Genius, lyrics.ovh).
- **Live weather (off by default):** When enabled, queries Open-Meteo every 15 minutes using only the city name you type. Never uses IP geolocation or GPS.
- **Screen & audio:** Desktop Duplication stays on your GPU and system loopback audio is analysed in memory only; nothing is recorded or uploaded. Settings, presets, lyric cache, and logs live locally in `%APPDATA%\overcast`.

---

## Build from source

Requires Visual Studio (MSVC C++20), CMake 3.24+, and Ninja.

```powershell
git clone --recursive https://github.com/nomfpv/overcast.git
cd overcast
.\build.ps1            # Release build -> build\Release\overcast.exe
```

To build the distribution installer and portable zip (requires Inno Setup 6 and ImageMagick):

```powershell
.\tools\make-installer.ps1
```

<details>
<summary>CLI &amp; offscreen test modes</summary>

| Option | Purpose |
| --- | --- |
| `--snapshot out.png` | Offscreen weather render (`--preset N`, `--seconds S`, `--frames N --every S`, `--viewability V`, `--frost-age S`, `--strike-at S`, `--background img`, `--no-lyrics`) |
| `--ui-snapshot out.png` | Offscreen settings render (`--ui-tab N`, `--ui-adv`, `--ui-scale S`, `--ui-search text`, `--ui-flyout`) |
| `--demo [calm\|mid\|hard]` | Drive kinetic lyrics from built-in demo tracks (`--demo-song 0..9`, `--demo-start S`) |
| `--lyrics-test "artist" "title"` | Fetch lyrics and log timing breakdown |
| `--style-test "artist" "title"` | Log selected art direction and scoring |
| `--sync-test`, `--beat-test`, `--media-test`, `--loopback-test` | Offline subsystem tests |

</details>

---

## Licence

Source-available under the **MIT License with the Commons Clause v1.0** — see [`LICENSE`](LICENSE). Free to use, modify, and share with attribution; commercial sale is not permitted.
