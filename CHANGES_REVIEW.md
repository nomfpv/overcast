# Overcast — Technical Change Log & Review Guide

Summary of all changes made across engine, shaders, snow/melt simulation, settings wiring, lyrics/sync/style algorithms, audio/media, and UI.

> Note: `src/snowman.h`, `src/snowman.cpp`, and `shaders/snowman.hlsl` were pre-existing untracked files in the working tree; targeted fixes made to them are documented below alongside the 45 modified tracked files.
> Both `build/dev/overcast.exe` and `build/Release/overcast.exe` compile cleanly with zero errors.

---

## 1. Snow Overhaul & Snow → Rain Melt Animation

### Constant Buffer & Shared Shader Primitives (`shaders/common.hlsli`)
- Replaced unused `gFog` / `gFogRegrow` fields in `Frame` cbuffer with `gSnowWet` (0..1 wetness state) and `gRainPhase` (CPU-integrated rainfall phase).
- Replaced `pad1` / `pad3` in `Glass` cbuffer with `gHazeOff` (CPU-integrated coherent wind-advected haze offset) and `gShowInCap` (screen-capture mode flag).
- Added shared helpers: `Lum`, `PxToNdc`, safe `SrgbToLinear`, `ValueNoise2D` (using `int2`), true analytical 2D `CurlNoise2D` (replaces broken `ValueGrad`), and soft 12 px feathered `FocusClearMask`.

### Snow Physics, Melting & Rendering (`shaders/snow.hlsl`)
- **Snow → Rain Melt Animation (`CS_Settle`)**:
  - FPS-independent stochastic melting: `(int)floor(exact + Rand(s))` so melt rate is identical at 60, 144, 240, and 280+ Hz.
  - Patchy melt islands (`Noise1`), accelerated by `gRain` and `gSnowWet`.
  - Wet snow slumps organically: angle of repose `maxStep` relaxes from `0.80` to `0.22` with `gSnowWet`.
  - Melting snow spawns glistening meltwater drips (`kind == 3`) off ledges and wet rooftop mini-slump clumps (`kind == 2`) off window tops.
  - Fast melt when `gPileMax < 0.1` or `gRoofs < 0.5` on window slots (`slot > 0`).
  - Wind-blown spindrift wisps (`kind == 4`) skimming off tall snow drifts during high wind.
- **1D Pre-Smooth Compute Pass (`CS_PileSmooth`)**:
  - Precomputes smoothed `(height, dHeight/dx)` per column into `pileSmoothBuf_` (`gSmoothRW`/`gSmoothRO`), replacing 63 buffer reads + 63 `exp()` calls per pixel in `PS_Pile`.
- **Flake Physics & Visuals (`CS_Snow`, `VS_Flake`, `PS_Flake`)**:
  - 2-octave `CurlNoise2D` wind turbulence and eddies, masked FP32 phase (no long-uptime jitter).
  - 3 physical flake classes: fine powder, 6-arm crystalline dendrites, and tumbling wet clumps, each with distinct drag/flutter/silhouettes and facet glints.
  - Desktop environment lighting (`gDeskFlake` at `t1`) sampled onto flakes so snow integrates with underlying desktop brightness/colors.
  - Gated hexagonal aperture bokeh for near flakes (`z < 0.085`), tuned to circular/soft bokeh without vertical stretch.
  - `Land()` respects `gRoofs`.
- **Snow Drift Shading (`VS_Pile`, `PS_Pile`)**:
  - Desktop environment bounce (`gDeskPile` at `t2`), overhanging organic snow lip (cornice), soft contact drop-shadow below `sp.y`.
  - Procedural refracting icicles hanging below thick window-top drifts (melt away as `gSnowWet` / `gRain` rise).
  - Wet glossy slush transition (darker albedo + Fresnel sheen) during rain, multi-hue thickness subsurface scatter, and micro-facet crystal glints.

### Rain ↔ Snow Interaction (`shaders/rain.hlsl`)
- Bound `RWStructuredBuffer<int> gHeights : register(u1)` in `CS_Rain` so raindrops collide with the snow surface (`sp.y - RainPileAt(...)`), carve organic melt dimples (`MeltSnowAt`), and spawn wet slush splashes (`kind == 3`).
- Fixed `nointerpolation uint seed`, RNG draw ordering before `continue`, dynamic wind kill-bounds, interpolated `hitX`, offscreen lyric-march gating, `FocusClearMask`, and `gCaptureValid` guard.

### Glass Thaw & Meltwater Runners (`src/glass_sim.h`, `src/glass_sim.cpp`, `src/weather.h`, `src/weather.cpp`)
- Added `Sky::snowWet`, `Sky::rainPhase`, `Sky::hazeOff`, `Sky::frostMelt`, and `double Sky::time`.
- Melting snow creates fine cold droplets on the pane (`p.snow`), and thawing edge frost releases meltwater runners (`p.frostMelt`) down the glass.
- `Weather::Render`: runs `CS_PileSmooth` pass, binds `gDesk` SRV to `PS_Flake` (`t1`) and `PS_Pile` (`t2`), binds `gHeights` UAV (`u1`) to `CS_Rain`.

---

## 2. All Other Shaders

- **`shaders/composite.hlsl`**:
  - Removed non-uniform `ddx`/`ddy`/`fwidth` inside `if (cov > 0)` (replaced with analytical derivatives).
  - Removed dead `bok` variable and duplicate `DressLyric` work in mode 1.
  - Gated 4× SSAA strictly to drop edges; gated `Desk()`, `gField`, `gBloom`, and `gShaft` fetches.
  - Clamped `gRimDark` (`saturate`, prevents negative RGB) and `causticSpot` (`saturate`, prevents `a > 1`).
  - Fixed `gFocus` + `gShowInCap` feedback freeze (`a = max(a, 0.78)` with `!cap` guard so `uncomposite.hlsl` remains invertible).
  - Applied feathered `FocusClearMask` to glass and `dim` while keeping lyrics intact.
  - Made `dirt` (water spots) visible even when `mist == 0`.
  - Replaced frost mask with domain-warped organic `FrostDensity` (corner concentration, crystalline refraction, masked phase).
  - Coherent wind-advected haze via `gHazeOff` (no jump when `wind == 0`).
  - Added Beer-Lambert drop absorption, prismatic caustics, cloud-top sheet glow on lightning, non-doubled wet-sill lightning + softer top fade, and RGB+alpha dithering.
- **`shaders/glass.hlsl`**:
  - Fast corner reject in `PS_Field`; fixed FP16 stochastic rounding (`/ 1024.0`, fixes stuck fog regrow at 240+ Hz); added capillary merge wobble + cymatic bass ripple on `lobeA/B`; organic meandering trail edges in `PS_Stamp`; DPI-scaled `sizeT`.
- **`shaders/lightning.hlsl`**:
  - Progressive 45 ms leader propagation, oriented segment quads, `max(w, 0.25)`, endcap taper (no joint dots), ionized violet afterglow, fixed quarter-res UV scaling in `PS_BoltTex`, `FocusClearMask`.
- **`shaders/lyricfx.hlsli`, `shaders/lyricfx.hlsl`**:
  - Switched rain beads to CPU-integrated `gRainPhase`; added `gFx <= 0.001` early-out in `CS_Caps` (fixes `lyricWeather == 0` spawning debris); DPI-scaled bead/cap search bounds; bounded `toll` (FPS-independent lateral cap spread); fixed phantom drip spawns (`hadSolid`); jittered `PS_Shafts` rays & gated `gScrim`; tinted caps with `gLookTint`/`gBoltTint`.
- **`shaders/lyrics_post.hlsl`**:
  - Fixed chromatic-split black ghosts on saturated letters; aspect-corrected radial CA; wired `gShadowOff`; removed duplicate `gD` texture fetch; perceptually scaled sRGB-derivative dither (quieter dark glow halos); layered letter drop shadow over `back` layer (required because `ly.background` now renders into `back`).
- **`shaders/uncomposite.hlsl`, `shaders/fullscreen.hlsl`**:
  - Safe `pow(max(..., 0), 2.4)`, `max(gStep, 1e-6)`, SDR clipped-highlight discard protection.
- **`shaders/snowman.hlsl`** *(pre-existing untracked)*:
  - Fixed `SdRoundCone` `NaN` (`a2 <= 1e-4`), HDR double-`gPaperWhite` on `FxLight`, `VN3` `fmod(289.0)` seam, guarded `normalize(nAcc)`, checked `phase < 3`, fixed top-hat brim continuity, masked sparkle phase, added lightning Fresnel rim & `FocusClearMask`.

---

## 3. Core Engine, Window Tracking, Capture, Audio, Media & Snowmen

- **`src/settings.h`, `src/settings.cpp`**:
  - Replaced per-frame heap-allocating `Fields()` vector in `EaseWeather()` with `constexpr` member-pointer tables (`kFields`, `kLyFields`).
  - Fixed `ApplyPreset()` forgetting `snowmen = keep.snowmen`.
  - Added `std::isfinite` + range clamping in `LoadIni()`.
  - Made `CleanName()` UTF-8 safe and guarded against Windows reserved filenames (`CON`, `NUL`, etc.) and trailing dots.
- **`src/gpu.h`, `src/gpu.cpp`**:
  - Made shader precompile thread stoppable/joinable via `Shutdown()`, checked `g_preGen` under `g_preMu`, erased consumed blobs in `TakePre`.
  - Replaced per-frame `std::string` shader cache keys with zero-alloc `PtrKey`.
  - Added `_DEBUG` D3D11 device creation fallback if Graphics Tools are absent; reset views on `MakeTexture`/`MakeStructured` failure.
- **`src/tracker.h`, `src/tracker.cpp`**:
  - Replaced destructive `TakeSheds()` with non-destructive `Sheds()` + `ClearSheds()` (fixes multi-monitor snow shedding where only monitor 0 saw sheds).
  - Unhooked `SetWinEventHook` handles in `~WindowTracker()`.
  - Smoothed window drag velocity (fixes false snow shedding at 240–280 Hz).
  - Fixed vertical multi-monitor top-edge check (`MonitorFromPoint` at `topMid`).
  - Filtered `Progman`, `WorkerW`, `Shell_TrayWnd`, and `ownWindows` out of `foreground` (fixes `keepFocusClear`).
  - Fixed borderless fullscreen `WS_CAPTION` detection.
- **`src/capture.cpp`**:
  - Fixed `Release()` leaking `ring[0..3]`, `ringSrv[0..3]`, `unCb_`, `sdrCb_`.
  - Checked `res.As(&frame)` and `rawSrv_`/`unCb_`; bound `RSSetState` & `pointClamp` sampler in `compensate` path; skipped feedback loop on mode/size mismatch; raised `maxA` (`0.85` SDR / `0.96` HDR) to pair with `gFocus` fix.
- **`src/overlay.h`, `src/overlay.cpp`**:
  - Changed `frameNo_` to `uint32_t`; initialized `shownInCapture_ = !excludeFromCapture` and `capture.compensate`; clamped `skippedDt_` to `0.1`.
  - Clamped `user.ly.monitor` to `[0, monitorCount - 1]` (fixes unplugged monitor softlock).
  - Moved `ctx1_` to member & removed static raw-pointer `bound`; released all textures/views in `Destroy()`; added `QueryDisplayConfig` buffer-retry loop; tracked `deviceLost` from `Present()`.
- **`src/glass_sim.h`, `src/glass_sim.cpp`**:
  - Changed `t_` and `wetT_` to `double` (fixes 18.2h float precision freeze).
  - Fixed UB `push_back` inside range-for loop.
  - Fixed `sqrt(dt)` OU noise & per-drop `nextBead` (FPS-independent meandering/pearling); fixed double `scale_` in `steer`.
  - Implemented bilinear `Wet()` & segment `MarkWet()`, `rc` min guard, wind unpinning, X-offscreen culling, member `head_`/`next_` buffers (zero per-step alloc), evaporation when `p.amount < 0.01`, top-edge eave drips.
- **`src/weather.h`, `src/weather.cpp`**:
  - Switched `Sky::time` to `double`.
  - Kept beat active for snowmen even when `musicWeather == 0`; gated `mwLook` by `musicWeather > 0.01`; allowed `mwWind` to blow when `wind == 0`; rescheduled `nextStrike_` when `storm` increases; spread music strikes across monitors.
  - Fixed `snowPile == 0` -> `0`; wired `mwFog` to both `innerFog` and `haze`; made frost wipeable even when `fog == 0`; added `lastCursorInit_` to prevent startup wipe streak; moved `shedCb_` to member.
  - Active-count GPU dispatches/draws with drain counters; uploaded `boltBuf_` once in `BuildBolt()`; cleared `blackTex_`; used `DONOTFLUSH` on GPU queries; throttled `ReadPiles()` to ~25 Hz; 3× faster frame-1 glass warmup.
- **`src/audio.cpp`**:
  - Used native sample rate via `ma_sound_get_data_format` for PCM seeks (fixes +8.8% overshoot on 44.1 kHz files).
  - Preserved distance attenuation in thunder fade-in; panned thunder spatially to `Strike::x` & scaled by `Strike::strength`.
  - Applied live mute/volume/thunderVolume updates to active `g_oneShots`; included `* mix` in `Bed::Update` `audible` check; case-insensitive extension check; full cleanup in `Shutdown()`.
- **`src/analyzer.cpp`**:
  - Made `g_lastSampleAt` `std::atomic<double>`; precomputed Hann table `g_hann[kN]` outside lock.
  - Stopped `AUDCLNT_BUFFERFLAGS_SILENT` from bumping `g_lastSampleAt` (fixes silence/gap detection).
  - Added automatic `AUDCLNT_E_DEVICE_INVALIDATED` reconnect loop; fixed `FreeLibrary(mm)` & `CoUninitialize()` guard; clamped flatness loop to Nyquist; made smoothing `dt`-independent; added stereo Mid/Side `g_centerFocus` vocal boost.
- **`src/beat.cpp`**:
  - Clamped `be[0..5]` against low sample-rate division by zero.
- **`src/media.h`, `src/media.cpp`**:
  - Changed `NowPlaying::art` to `std::shared_ptr<const std::vector<uint8_t>>` (eliminates per-frame deep copies of cover art).
  - Stopped thumbnail IPC polling once fresh cover arrives; subtracted `tl.StartTime()` from `in.pos`; fixed 64-bit `stream.Size()` check; fixed `intStreak` false +0.5 s bias & rapid-skip stale position inheritance; set `g_np.playing = false` on session exception; made `OVERCAST_FAKE` thread-safe with `std::call_once`; closed `g_evt` in `Stop()`.
- **`src/snowman.cpp`** *(pre-existing untracked)*:
  - Removed per-click & 5-second diag log spam; removed duplicate ball loop in `Grabbable`; fixed `Stop()` deadlock when `g_hookThreadId == 0`; validated `Load()` values & capped ball count; added stuck `g_leftOurs` recovery; respected `g_sky.eff.windowsAreRoofs`; fixed multi-monitor ledge lookup in `Instances()` & `mr` bounds check in `HoverGlow()`; added melt slump (`squash`) and lightning `shiver` (`g_sky.Flash(g_sky.time)`).
- **`src/main.cpp`**:
  - Added mutex to `LogLine` and `std::call_once` to `NowSeconds`/`AppDataDir`.
  - Handled `WM_QUERYENDSESSION`/`WM_ENDSESSION` & `WM_CLOSE`; added `timeBeginPeriod(1)`/`timeEndPeriod(1)` and precise `fpsCap` pacing.
  - Passed `pauseFullscreen && foregroundFullscreen` to `audio::Update` and `lyricsfx::Update`.
  - Called `kinetic::UpdateLookOnly()` when `!ly.enabled && musicWeather > 0.01 && mwLook > 0.01`.
  - Called `g_tracker.ClearSheds()` after rendering all overlays.
  - Added `DXGI_ERROR_DEVICE_REMOVED`/`deviceLost` live GPU recovery; wired full teardown (`lyrics::Stop()`, `kinetic::Shutdown()`, `g_text.Shutdown()`, `g_gpu.Shutdown()`, `UnregisterHotKey`, `DestroyWindow`, `LocalFree(argv)`, `CoUninitialize`).

---

## 4. Lyrics Selection, Parsing, Sync & Style Direction Algorithms

### Lyrics Fetching, Matching, Ranking & Cleaning (`src/lyrics.h`, `src/lyrics.cpp`)
- **Lifecycle**: Added `lyrics::Stop()` to wake/join `WarmLoop`, cancel active jobs, and close WinHTTP sessions cleanly.
- **Unicode & Normalization**:
  - Replaced C-locale `towlower`/`iswalnum`/`iswalpha` with `LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, ...)` and `GetStringTypeW(CT_CTYPE1, ...)`; folded `ß -> ss`.
  - Added `NormRaw()` (without calling `Clean()`) so `inT` artist-in-title containment actually sees parenthetical/post-dash artists.
  - Replaced `Latinish()` with `ScriptClass()` (Latin / Cyrillic / CJK / Hangul / Arabic-Hebrew / Other).
  - Fixed `Clean()` (handles full-width `（...）`, matched brackets, preserves bracketed titles like `"(Nice Dream)"`) and `MainArtist()` (preserves `"AC/DC"`, `"Tyler, The Creator"`, supports `;` and `×`).
  - Fixed `FixMeta()`: `vid` set only for actual video tags (not `(feat.)`/`(Remastered)`); never splits `L - R` when `R` is an edition/remaster/mix/year suffix.
- **Version & Provider Fixes**:
  - Split `ArrAcoustic` from `ArrLive`; excluded `(19|20)\d\d mix`, `stereo/mono/album/atmos mix` from `ArrRemix`; prevented standalone song titles (`"Nightcore"`, `"Slowed Down"`) from being mis-tagged as speed edits; added `IsKaraokeOrTributeArtist()`.
  - LRCLIB `/api/get` no longer couples `album_name` (stores `c.album` for tie-breaking instead).
  - NetEase & QQ use `HasLrcTimestamp()` (`\[\d+:\d{2}`) instead of `.find(L"[0")` (fixes songs starting past 10:00) and check `.is_array()`/`.is_object()`.
  - Kugou omits `&duration=` on speed-modified tracks, verifies `"krc1"` magic header, and caps decompressed output at 2 MB.
  - Genius: fixed `JsSingleQuoteToJson` (no raw `\n` injected into JSON), nested `<div>` depth matching, and rejection of Genius Translations/Romanizations.
  - `lyrics.ovh`: marked `unverifiedMeta = true` and capped below verified matches (Genius/LRCLIB).
- **Scoring, Ranking & Caching**:
  - **Hard title floor**: `st >= 0.45` (with artist) / `st >= 0.80` (title-only) so wrong songs by the same artist cannot win.
  - Token-boundary containment (`ContainsTokenSeq`) with length-ratio scaling + CJK character-bigram Dice + symmetric token Jaccard in `SimN`.
  - Continuous wrong-artist penalty (up to `-2.2`), karaoke/tribute artist penalty (`-2.5`), album tie-breaker (`+0.35`), gated positive `VerTerm` bonus, video-gated `DurTerm`, truncated/preview LRC penalty (`+2.5`).
  - Prevented duration-less QQ entries from beating tier-1 stretched lyrics when `j.ver.speed != 0`.
  - Added semitone pitch-shift ratios `2^(k/12)` to `SpeedRatio()` and relaxed tail floor to `0.35` on speed-marked tracks.
  - Replaced 0.5-point `Rank()` quantization cliff with smooth `+0.35` word-sync bonus on clean tier-0; tightened early-exit to `tier == 0 && rank >= 5.2`.
  - Exact LRCLIB `instrumental: true` beats weak covers and caches as `#!inst|`.
  - Disk cache (`kSourceSet = "sources-5"`): verifies stored normalized key (FNV collision guard), strips `\r`, uses unique `.tmp` + mutex, never short-circuits on `tier == 2`, caches `ranked[0]`, fixes UTF-8 BOM check (`0xEF 0xBB 0xBF`).
- **Parsing & Bilingual Cleaning**:
  - `ParseLrc`: honors `[offset:±ms]`, shifts `wt` on multi-timestamp lines, expands credit/pure-music/section-header filters (EN/CN/KR/RU/AR/HE).
  - `WordsToLrc`: flushes at CJK boundaries so CJK word-level timing is preserved; `YrcToLrc` scans tag-to-tag so `(ooh)` isn't truncated; `LyricsfileToLrc` fixes `\uXXXX` off-by-one and arbitrary YAML key order.
  - `Prepare`: breaks 50/50 bilingual script ties using first-line-at-shared-timestamp votes + player title/artist script (`titleScript`); preserves Kanji-only lines in Japanese songs; strips inline ` / <other-script>` translations; preserves `wt` in lockstep during ad-lib extraction instead of clearing it; uses Unicode `NormRaw` + fuzzy Jaccard (`>= 0.75`) for chorus detection (fixes 100%-chorus bug on Russian/Arabic/Hebrew).

### Audio-to-Lyrics Auto-Sync (`src/sync.cpp`)
- Keyed per-song memory and `Signature()` by `(app, track, LySourceHash)` (provider + scale + wordSynced) so lyric upgrades reset the old lock cleanly while retaining `S.on` vocal evidence.
- Skipped `Update()` and `MemRemember()` when `IsEstimated(ly)`.
- Fixed `needZ`/`needRatio`/`needSure` mutation leak from wide search into fine tracking (local `wide*` variables).
- Required `>= 10` genuinely timed words before setting `S.wordSynced = true`.
- Replaced `O(n * half)` triangle blur with `O(n)` 2-pass prefix-sum box blur (~20× faster).
- Computed unbiased `e.z` from unpenalized scores while using penalized scores for peak selection.
- Unicode-aware `Syllables()`, finite/range validation on `sync2.tsv`, safe `#next` modulo, UTF-8 BOM check, and managed saver thread (`~Memory()` join).

### Art Direction / Style Classifier (`src/kinetic_style.cpp`)
- Unicode-aware `LowerUni`/`IsUniAlpha`/`IsUniUpper`/`IsUniAlnum`; CJK keywords scanned as substrings on raw lines; exact + safe inflection matching (`MatchesLex`); removed false-positive stopwords (`go`, `dich`, `hold`, `ones`, `memory`, `paper`, duplicate `lights`).
- Fixed `AnalyzeLyrics()` density calculation: only uses `L.words` span when `words.front().timed && words.back().timed`, otherwise uses real inter-line duration `clamp(nextT - L.t, 0.8, 7.5)` (fixes slow line-synced ballads being misclassified as Hyper/Brutalist).
- Rebalanced `Direct()` weights: removed Neon Night's flat `+0.2` bias, capped art weight (`0.82`), normalized audio-unavailable behavior, added calm/energy guardrails and used `bass`/`bright`/`vocal`/`repetition`, restricted `variety` jitter to top-band fits (`>= maxFit * 0.65f`), wrapped `a.h2` into `[0, 1)`, normalized seed hash.

---

## 5. Kinetic Renderer, TextFx, Post-Processing, Lyric SFX & UI

- **`src/textfx.h`, `src/textfx.cpp`**:
  - Two-pass `LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, ...)` in `Shape()` (fixes `ß -> SS` truncation).
  - UTF-16 surrogate pair decoding in `Covers()`.
  - `FOLDERID_Fonts`, COM `HRESULT` checks, zero-alloc heterogeneous lookup in `cache_`, `Shutdown()`.
- **`src/kinetic_post.h`, `src/kinetic_post.cpp`**:
  - `ComPtr<ID3D11Texture2D> g_out` (fixes raw-pointer ABA bug), fixed sticky failure in `Prepare()`, added `Shutdown()` and `ClearOut()`.
  - Lazy-allocated `g_trail` + compact `DXGI_FORMAT_R11G11B10_FLOAT` for `g_trail` and `g_mip[3..4]`.
  - Fixed `Dump()` height cache check, `pw <= 0` guard, and `NaN` guard in `enc`.
- **`src/kinetic.h`, `src/kinetic.cpp`, `src/kinetic_demo.cpp`**:
  - Moved `DrawBackground()` to `kpost::Back()` (half-res) so `LettersSrv()` contains only sharp letters and `ly.background > 0` no longer blocks weather; wired `g_set.dim` to modes 3 & 4.
  - Added `UpdateLookOnly()` and `Shutdown()`.
  - Fixed `ly.autoAccent`/`accent` in `PalRed` & `PalPhosphor`, linear `ly.react` scaling (`* 1.35f` instead of capped at 62.5%), true `ly.camera == 0` lock, subtle `ly.chaos` tilt, steady `ly.hdrBoost`, live relayout on `variety`/`choreo`, `ly.themeSet` preserving `EWave`, `!ly.autoSync` skipping `sync::Update`, empty idle frame early-out (`kpost::ClearOut()`).
  - Fixed `std::clamp` UB in `Show()`, `CompVertical` div-by-zero & `ly.scale`, `CompStream` loop cap, `dirs` left pan (`{-1, 0}`), `XSlide` fadeout, `HueToward` negative `fmod`, `DrawClock` per-minute cache + `localtime_s` check, `DrawInfo` artist truncation & scale, `ESlam` `S.prevNow` clamp, `!set.enabled` state cleanup, non-blocking generation-tagged `LoadArt`/`PollArt` + intro re-decision, zero-copy `DrawBack` (`zOverride`).
  - Fixed `kinetic_demo.cpp` quiet-span `m.kicks` decrement bug.
- **`src/lyric_sfx.cpp`**:
  - Fixed `HeroSoon` corrupting `lastBig` with future timestamps; reserved top 8 ring slots for `CMix`/`CStop`; protected active risers (`tag == 1`) from voice stealing; updated smoothed mix targets during idle sleep; hoisted `expf` out of per-sample loop (per 16-sample block); decoupled `ly.sfx` from `user.sound`.
- **`src/ui.cpp`**:
  - Bugfixes: `FlyPlace` `std::clamp` UB guard; `s.preset < kPresetCount` bounds checks everywhere; dedicated `ImFontAtlas` for `g_flyCtx` (fixes DX11 `TexID` aliasing); full resource teardown in `Shutdown()`; per-page `Reset page` arming timer; `ly.monitor` reset; removed `PageMusic` `g_shown--` bug; added `Viewability` to search; clamped flyout `ly.offset` to `[-2, 2]`; full 9-field `MusicMode()` check; `std::isfinite` guard in slider input; right-click reset on `ColorRow`; live registry refresh for `autoStart`; pre-scaled CPU nearest-neighbor logo (removed D3D draw callback); updated tooltips.
  - Visual & UX: tightened radii (`3–4 px`), subtle hairline borders, `JetBrainsMono NF` preferred for monospace, Cyrillic + Extended Latin + Japanese fallback glyph ranges, inline **Demo Song Preview** & **Re-sync** controls in `PageLyrics`, and **user-saved presets** quick pills in the tray flyout.
- **`CMakeLists.txt`, `installer/overcast.iss`**:
  - Added `/GL` & `/LTCG` for Release and explicit `winmm` link library; installer uninstall script now tries `CloseMainWindow()` cleanly before `Stop-Process -Force`.

---

## 6. Suggested Manual Verification Checklist

- [ ] **Snow & Melt**: Select *Blizzard* / *Snowfall*, let drifts & icicles build on taskbar/window tops, then switch to *Rain* / *Thunderstorm* -> verify wet slush look, slumping drifts, melting icicles, meltwater drips, thawing edge frost runners, and rain dimpling the snow until completely gone.
- [ ] **Settings Wiring**:
  - Toggle `ly.background` (1..4) with rain/snow active -> weather still falls and collides only with letters; `dim` affects gradient/flowing modes too.
  - Toggle `keepFocusClear` -> focused window stays softly clear while desktop/taskbar still have weather.
  - Enable `focus` + `showInCapture` -> background blur stays live without freezing.
  - Turn off `ly.enabled` with `musicWeather > 0` and `mwLook > 0` -> weather still picks up the playing song's colors.
  - Turn off `user.sound` with `ly.sfx` on -> lyric SFX still play; toggle `snowPile = 0` or `windowsAreRoofs = false` -> drifts melt cleanly.
  - Test `ly.autoAccent = false` in *Brutalist* and *Terminal* styles -> custom accent color applies.
  - Test `ly.camera = 0`, `ly.react` 0..100%, `ly.hdrBoost` 1x..3x, `ly.variety`.
- [ ] **Lyrics / Sync / Style**:
  - Test English, German (`ß`/umlauts), Russian (Cyrillic), Japanese (CJK), slowed/remastered, and instrumental tracks via `--lyrics-test` / `--style-test` or live Spotify/browser playback.
  - Verify tray flyout renders Cyrillic/Japanese titles without `????` and shows user-saved presets.
- [ ] **CLI Automated Tests**:
  - `build\Release\overcast.exe --media-test`
  - `build\Release\overcast.exe --lyrics-test "<artist>" "<title>" <dur>`
  - `build\Release\overcast.exe --style-test "<artist>" "<title>"`
  - `build\Release\overcast.exe --ui-snapshot out.png` / `--ui-flyout`
