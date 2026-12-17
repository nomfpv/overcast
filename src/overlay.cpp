#include "overlay.h"
#include "gpu.h"
#include <shellscalingapi.h>
#include "kinetic.h"
#include "textfx.h"

static ID3D11Texture2D* g_lyricsBound = nullptr;   // the texture g_text currently draws into

float g_captureSdrScale = 1.0f;

PanelInfo QueryPanel(HMONITOR mon) {
    PanelInfo pi;
    if (!g_gpu.factory) return pi;
    ComPtr<IDXGIAdapter1> ad;
    for (UINT a = 0; g_gpu.factory->EnumAdapters1(a, &ad) != DXGI_ERROR_NOT_FOUND; a++, ad.Reset()) {
        ComPtr<IDXGIOutput> out;
        for (UINT i = 0; ad->EnumOutputs(i, &out) != DXGI_ERROR_NOT_FOUND; i++, out.Reset()) {
            ComPtr<IDXGIOutput6> o6;
            DXGI_OUTPUT_DESC1 d{};
            if (FAILED(out.As(&o6)) || FAILED(o6->GetDesc1(&d)) || d.Monitor != mon) continue;
            pi.peakNits = d.MaxLuminance; pi.fullNits = d.MaxFullFrameLuminance; pi.minNits = d.MinLuminance;
            // a panel that reports nothing useful (0, or the 0.5/270/1499 placeholders some drivers send) stays unknown
            if (pi.peakNits < 80 || pi.peakNits > 10000) pi.peakNits = 0;
            if (pi.fullNits < 80 || pi.fullNits > 10000 || (pi.peakNits > 0 && pi.fullNits > pi.peakNits)) pi.fullNits = pi.peakNits;
            pi.oled = d.MinLuminance > 0 && d.MinLuminance <= 0.005f;
            // red primary further out than sRGB's x = 0.64 (P3 0.68, Rec.2020 0.708)
            pi.wideGamut = d.RedPrimary[0] >= 0.665f;
            return pi;
        }
    }
    return pi;
}

float QueryPaperWhite(HMONITOR mon, bool* hdrActive) {
    if (hdrActive) *hdrActive = false;
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    GetMonitorInfoW(mon, &mi);
    UINT32 np = 0, nm = 0;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    LONG qres = ERROR_INSUFFICIENT_BUFFER;
    for (int tries = 0; tries < 3 && qres == ERROR_INSUFFICIENT_BUFFER; tries++) {
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return 1.0f;
        paths.resize(np); modes.resize(nm);
        qres = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr);
    }
    if (qres != ERROR_SUCCESS) return 1.0f;
    for (UINT32 i = 0; i < np; i++) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
        src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        src.header.size = sizeof src;
        src.header.adapterId = paths[i].sourceInfo.adapterId;
        src.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS || wcscmp(src.viewGdiDeviceName, mi.szDevice) != 0) continue;
        if (hdrActive) {
            DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO aci{};
            aci.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
            aci.header.size = sizeof aci;
            aci.header.adapterId = paths[i].targetInfo.adapterId;
            aci.header.id = paths[i].targetInfo.id;
            if (DisplayConfigGetDeviceInfo(&aci.header) == ERROR_SUCCESS)
                *hdrActive = (aci.advancedColorEnabled != 0);
        }
        DISPLAYCONFIG_SDR_WHITE_LEVEL w{};
        w.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        w.header.size = sizeof w;
        w.header.adapterId = paths[i].targetInfo.adapterId;
        w.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&w.header) == ERROR_SUCCESS && w.SDRWhiteLevel > 0) return w.SDRWhiteLevel / 1000.0f;
    }
    return 1.0f;
}

bool g_overlayRebuild = false;   // an overlay saw its monitor's DPI or mode change (main rebuilds them)
static LRESULT CALLBACK OverlayProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    if (m == WM_DPICHANGED || m == WM_DISPLAYCHANGE) { g_overlayRebuild = true; return 0; }   // rebuild the overlays at the new size
    return DefWindowProcW(h, m, w, l);
}

static HWND FindWallpaperWorkerW() {
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (!progman) return nullptr;
    DWORD_PTR res = 0;
    SendMessageTimeoutW(progman, 0x052C, 0xD, 1, SMTO_NORMAL, 500, &res);
    // Windows 11 24H2 and later: the wallpaper's WorkerW is a child of Progman (before, a top-level window after it)
    if (HWND child = FindWindowExW(progman, nullptr, L"WorkerW", nullptr)) return child;
    struct Ctx { HWND worker = nullptr; } c;
    EnumWindows([](HWND top, LPARAM lp) -> BOOL {
        if (FindWindowExW(top, nullptr, L"SHELLDLL_DefView", nullptr)) {
            HWND w = FindWindowExW(nullptr, top, L"WorkerW", nullptr);
            if (w) { ((Ctx*)lp)->worker = w; return FALSE; }
        }
        return TRUE;
    }, (LPARAM)&c);
    return c.worker;
}

bool Overlay::Create(HMONITOR mon, int index, bool excludeFromCapture) {
    monitor = mon;
    this->index = index;
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(mon, &mi);
    rect = mi.rcMonitor;
    int w = rect.right - rect.left, h = rect.bottom - rect.top;

    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = OverlayProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"overcast.overlay";
        RegisterClassW(&wc);
        registered = true;
    }
    hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST |
                               WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                           L"overcast.overlay", L"overcast", WS_POPUP, rect.left, rect.top, w, h, nullptr, nullptr,
                           GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) return false;
    SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
    // The weather must not see itself in the desktop capture (and screenshots stay clean).
    if (excludeFromCapture) SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE);
    shownInCapture_ = !excludeFromCapture;
    capture.compensate = shownInCapture_;

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = w; sd.Height = h;
    sd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    HR_CHECK(g_gpu.factory->CreateSwapChainForComposition(g_gpu.device.Get(), &sd, nullptr, &swap_));
    // Monitors run at different rates (here 240 and 280 Hz) while one loop draws them all. Presenting to the
    // slower one faster than it shows frames made Present block for up to 10 ms. With a latency waitable object
    // each monitor only takes a new frame when its last one is out, and simply sits out a tick otherwise.
    {
        ComPtr<IDXGISwapChain2> sc2;
        if (SUCCEEDED(swap_.As(&sc2))) { sc2->SetMaximumFrameLatency(1); waitable_ = sc2->GetFrameLatencyWaitableObject(); }
    }
    ComPtr<IDXGISwapChain3> sc3;
    if (SUCCEEDED(swap_.As(&sc3))) sc3->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
    HR_CHECK(g_gpu.dcomp->CreateTargetForHwnd(hwnd, TRUE, &target_));
    HR_CHECK(g_gpu.dcomp->CreateVisual(&visual_));
    visual_->SetContent(swap_.Get());
    target_->SetRoot(visual_.Get());
    g_gpu.dcomp->Commit();

    ComPtr<ID3D11Texture2D> back;
    HR_CHECK(swap_->GetBuffer(0, IID_PPV_ARGS(&back)));
    HR_CHECK(g_gpu.device->CreateRenderTargetView(back.Get(), nullptr, &rtv_));
    g_gpu.ctx.As(&ctx1_);

    paperWhite = QueryPaperWhite(mon, &hdrActive);
    UINT dx = 96, dy = 96;
    GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy);
    capture.Init(mon, w, h);
    extern bool g_snapshotMode;
    if (g_snapshotMode)
        MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, w, h, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, snapTex, &snapSrv, nullptr, &snapRtv);
    if (!weather.Init(w, h, rect, mi.rcWork, dx / 96.0f, index)) return false;
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    MONITORINFOEXW mx{}; mx.cbSize = sizeof mx; GetMonitorInfoW(mon, &mx);
    DEVMODEW dm{}; dm.dmSize = sizeof dm; EnumDisplaySettingsW(mx.szDevice, ENUM_CURRENT_SETTINGS, &dm);
    refreshHz = dm.dmDisplayFrequency > 1 ? (int)dm.dmDisplayFrequency : 60;
    LOG("overlay %d: %dx%d at %d,%d paper white %.2f dpi %.2f, %d Hz", index, w, h, rect.left, rect.top, paperWhite, dx / 96.0f, refreshHz);
    return true;
}

void Overlay::Render(WindowTracker& tracker, double dt, POINT cursor, bool paused, const Settings& user, int monitorCount) {
    if (index >= 0 && index < 4 && !user.monEnabled[index]) paused = true;
    bool justShown = false;
    if (paused != !visible_) {
        visible_ = !paused;
        ShowWindow(hwnd, visible_ ? SW_SHOWNOACTIVATE : SW_HIDE);
        justShown = visible_;
    }
    if (paused) return;
    if (waitable_ && !snapRtv && WaitForSingleObjectEx(waitable_, 0, FALSE) == WAIT_TIMEOUT) { skippedDt_ = std::min(skippedDt_ + dt, 0.1); return; }
    dt = std::min(dt + skippedDt_, 0.1);
    skippedDt_ = 0;
    // wallpaper mode: attach behind desktop icons on WorkerW (or restore topmost overlay)
    extern bool g_snapshotMode;
    bool wantWall = user.wallpaperMode && !g_snapshotMode;
    if (wantWall != wallpaperMode_) {
        int w = rect.right - rect.left, h = rect.bottom - rect.top;
        if (wantWall) {
            HWND worker = FindWallpaperWorkerW();
            SetWindowDisplayAffinity(hwnd, WDA_NONE);
            LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex & ~WS_EX_TOPMOST);
            if (worker) {
                // a child window of the desktop: WS_CHILD instead of WS_POPUP, or SetParent leaves it half top-level
                LONG_PTR st = GetWindowLongPtrW(hwnd, GWL_STYLE);
                SetWindowLongPtrW(hwnd, GWL_STYLE, (st & ~WS_POPUP) | WS_CHILD);
                SetParent(hwnd, worker);
                POINT pt{rect.left, rect.top};
                ScreenToClient(worker, &pt);
                SetWindowPos(hwnd, HWND_TOP, pt.x, pt.y, w, h, SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
            } else {
                SetWindowPos(hwnd, HWND_BOTTOM, rect.left, rect.top, w, h, SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
            }
            wallpaperMode_ = true;
            LOG("overlay %d: wallpaper mode on (%s)", index, worker ? "WorkerW" : "bottom-z");
        } else {
            SetParent(hwnd, nullptr);
            LONG_PTR st = GetWindowLongPtrW(hwnd, GWL_STYLE);
            SetWindowLongPtrW(hwnd, GWL_STYLE, (st & ~WS_CHILD) | WS_POPUP);
            LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex | WS_EX_TOPMOST);
            SetWindowPos(hwnd, HWND_TOPMOST, rect.left, rect.top, w, h, SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
            SetWindowDisplayAffinity(hwnd, shownInCapture_ ? WDA_NONE : WDA_EXCLUDEFROMCAPTURE);
            wallpaperMode_ = false;
            LOG("overlay %d: wallpaper mode off", index);
        }
        justShown = true;
    }
    // screen sharing: let capture see the weather, and take it back out of our own desktop copy (capture.cpp)
    bool wantShow = (user.showInCapture || wallpaperMode_) && !g_snapshotMode;
    if (wantShow != shownInCapture_) {
        if (!wallpaperMode_) SetWindowDisplayAffinity(hwnd, wantShow ? WDA_NONE : WDA_EXCLUDEFROMCAPTURE);
        shownInCapture_ = wantShow;
        capture.compensate = wantShow;
        for (int& f : capture.ringFrame) f = -1;
        justShown = true;
        LOG("overlay %d: %s screen capture", index, wantShow ? "visible to" : "hidden from");
    }
    capture.justShown = justShown;   // a capture taken before our first present this time cannot contain us
    capture.processNow = (frameNo_ & 3u) == 1u || (frameNo_ & 3u) == 2u;   // the one or two frames after a kept frame
    g_captureSdrScale = capture.hdrSource ? 1.0f : paperWhite;
    double t0 = NowSeconds();
    auto lap = [&](int slot) { double t = NowSeconds(); ProfLap(slot, (t - t0) * 1000); t0 = t; };
    weather.ProfBegin();
    capture.Update();
    weather.ProfMark(0);
    lap(3);
    ID3D11ShaderResourceView* ly = nullptr;
    static const bool noLyrics = TestArg(L"--no-lyrics", 0) > 0;   // snapshot runs: measure the weather alone
    int lyMon = std::clamp(user.ly.monitor, 0, std::max(0, monitorCount - 1));
    if (user.ly.enabled && lyMon == index && !noLyrics) {
        int w = rect.right - rect.left, h = rect.bottom - rect.top;
        if (!lyricsTex)
            MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, w, h, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, lyricsTex, &lyricsSrv, nullptr, nullptr);
        // g_text is shared by all overlays: point it at our texture whenever it was last bound to another one
        if (lyricsTex && g_lyricsBound != lyricsTex.Get())
            g_lyricsBound = g_text.BindTarget(lyricsTex.Get()) ? lyricsTex.Get() : nullptr;
        if (user.ly.area == 3) {
            const RECT& f = tracker.foreground;
            bool here = f.right > f.left && f.left < rect.right && f.right > rect.left && f.top < rect.bottom && f.bottom > rect.top && !tracker.foregroundFullscreen;
            if (here) kinetic::SetAvoid((float)(f.left - rect.left), (float)(f.top - rect.top), (float)(f.right - rect.left), (float)(f.bottom - rect.top));
            else kinetic::SetAvoid(0, 0, 0, 0);
        }
        if (lyricsTex && kinetic::Frame(NowSeconds(), (float)dt, w, h, paperWhite, user.ly)) ly = lyricsSrv.Get();
    }
    weather.ProfMark(1);
    lap(4);
    ID3D11RenderTargetView* out = snapRtv ? snapRtv.Get() : rtv_.Get();
    static const bool front = TestArg(L"--lyrics-front", 0) > 0;     // snapshot runs: lyrics in front of the glass
    const Settings* monOverride = nullptr;
    if (index >= 0 && index < 4) {
        const int mp = user.monPreset[index];
        const float ms = user.monScale[index];
        if (mp >= 0 || std::fabs(ms - 1.0f) > 0.01f) {
            Settings target = user;
            if (mp >= 0 && mp < kPresetCount) target.ApplyPreset(mp);
            target.rain = Clamp01(target.rain * ms);
            target.snow = Clamp01(target.snow * ms);
            target.hail = Clamp01(target.hail * ms);
            target.glass = Clamp01(target.glass * ms);
            target.fog = Clamp01(target.fog * ms);
            target.mist = Clamp01(target.mist * ms);
            target.haze = Clamp01(target.haze * ms);
            target.groundFog = Clamp01(target.groundFog * ms);
            target.darkness = Clamp01(target.darkness * ms);
            target.storm = Clamp01(target.storm * ms);
            target.stormClouds = Clamp01(target.stormClouds * ms);
            target.splashes = Clamp01(target.splashes * ms);
            target.reflect = Clamp01(target.reflect * ms);
            target.vignette = Clamp01(target.vignette * ms);
            target.sun = Clamp01(target.sun * ms);
            if (!monEffInit_) { monEff_ = target; monEffInit_ = true; }
            else {
                // every switch and non-eased field straight from the target (new settings included), the weather eased
                Settings prev = monEff_;
                monEff_ = target;
                monEff_.KeepEasedFrom(prev);
                monEff_.EaseWeather(target, (float)dt);
            }
            monOverride = &monEff_;
        } else {
            monEffInit_ = false;
        }
    }
    weather.SetPanel(panel.peakNits, panel.fullNits, panel.oled);
    weather.Frame(out, &capture, tracker, paperWhite, dt, cursor, ly, user.ly.glow, user.lyricsBehindGlass && !front,
                  ly ? kinetic::LettersSrv() : nullptr, monOverride, hdrActive);
    lap(5);
    if (snapRtv) { weather.ProfEnd(); return; }
    if (clipWanted) { clipWanted = false; CopyBackBuffer(clipSrv); }   // the snapshot hotkey: before the corner marker and Present
    if (shownInCapture_) {
        // every fourth frame: number it in the corner pixel and keep a copy, so the captures right after can take
        // it back out (the desktop behind the glass updates ~70 times a second, plenty, at a quarter of the cost).
        // Other frames get a black corner pixel, which reads as 'not one of ours'.
        bool keep = (frameNo_ & 3u) == 0u;
        int slot = (int)((frameNo_ >> 2) % (uint32_t)DesktopCapture::kRing), k = (int)((frameNo_ >> 2) & 7u);
        int w = rect.right - rect.left, h = rect.bottom - rect.top;
        if (!capture.ring[slot]) MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, w, h, D3D11_BIND_SHADER_RESOURCE, capture.ring[slot], &capture.ringSrv[slot], nullptr, nullptr);
        float v = keep ? (1 + k) * DesktopCapture::kMarkStep : 0.0f;
        float mark[4] = {v, v, v, 1};
        D3D11_RECT r{0, 0, 1, 1};
        if (ctx1_) ctx1_->ClearView(out, mark, &r, 1);
        if (keep && capture.ring[slot]) {
            ComPtr<ID3D11Resource> bb;
            out->GetResource(&bb);
            g_gpu.ctx->CopyResource(capture.ring[slot].Get(), bb.Get());
            capture.ringFrame[slot] = k;
        }
        frameNo_++;
    }
    weather.ProfEnd();
    HRESULT phr = swap_->Present(0, 0);
    if (phr == DXGI_ERROR_DEVICE_REMOVED || phr == DXGI_ERROR_DEVICE_RESET) deviceLost = true;
    lap(6);
}

bool Overlay::CopyBackBuffer(ComPtr<ID3D11ShaderResourceView>& outSrv) const {
    if (!swap_) return false;
    ComPtr<ID3D11Texture2D> bb, copy;
    if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&bb)))) return false;
    D3D11_TEXTURE2D_DESC d{};
    bb->GetDesc(&d);
    if (!MakeTexture(d.Format, (int)d.Width, (int)d.Height, D3D11_BIND_SHADER_RESOURCE, copy, &outSrv, nullptr, nullptr)) return false;
    g_gpu.ctx->CopyResource(copy.Get(), bb.Get());
    return true;
}

void Overlay::Destroy() {
    if (waitable_) { CloseHandle(waitable_); waitable_ = nullptr; }
    ctx1_.Reset();
    if (g_lyricsBound == lyricsTex.Get()) g_lyricsBound = nullptr;
    lyricsSrv.Reset(); lyricsTex.Reset();
    snapRtv.Reset(); snapSrv.Reset(); snapTex.Reset();
    rtv_.Reset(); visual_.Reset(); target_.Reset(); swap_.Reset();
    capture.Release();
    if (hwnd) {
        if (wallpaperMode_) SetParent(hwnd, nullptr);
        DestroyWindow(hwnd);
    }
    wallpaperMode_ = false;
    hwnd = nullptr;
}
