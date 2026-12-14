#include "overlay.h"
#include "gpu.h"
#include <shellscalingapi.h>
#include "kinetic.h"
#include "textfx.h"

float g_captureSdrScale = 1.0f;

float QueryPaperWhite(HMONITOR mon) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    GetMonitorInfoW(mon, &mi);
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return 1.0f;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS) return 1.0f;
    for (UINT32 i = 0; i < np; i++) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
        src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        src.header.size = sizeof src;
        src.header.adapterId = paths[i].sourceInfo.adapterId;
        src.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS || wcscmp(src.viewGdiDeviceName, mi.szDevice) != 0) continue;
        DISPLAYCONFIG_SDR_WHITE_LEVEL w{};
        w.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        w.header.size = sizeof w;
        w.header.adapterId = paths[i].targetInfo.adapterId;
        w.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&w.header) == ERROR_SUCCESS && w.SDRWhiteLevel > 0) return w.SDRWhiteLevel / 1000.0f;
    }
    return 1.0f;
}

static LRESULT CALLBACK OverlayProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(h, m, w, l);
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

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = w; sd.Height = h;
    sd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    HR_CHECK(g_gpu.factory->CreateSwapChainForComposition(g_gpu.device.Get(), &sd, nullptr, &swap_));
    ComPtr<IDXGISwapChain3> sc3;
    if (SUCCEEDED(swap_.As(&sc3))) sc3->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
    HR_CHECK(g_gpu.dcomp->CreateTargetForHwnd(hwnd, TRUE, &target_));
    HR_CHECK(g_gpu.dcomp->CreateVisual(&visual_));
    visual_->SetContent(swap_.Get());
    target_->SetRoot(visual_.Get());
    g_gpu.dcomp->Commit();

    ComPtr<ID3D11Texture2D> back;
    swap_->GetBuffer(0, IID_PPV_ARGS(&back));
    g_gpu.device->CreateRenderTargetView(back.Get(), nullptr, &rtv_);

    paperWhite = QueryPaperWhite(mon);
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

void Overlay::Render(WindowTracker& tracker, double dt, POINT cursor, bool paused, const Settings& user) {
    if (paused != !visible_) {
        visible_ = !paused;
        ShowWindow(hwnd, visible_ ? SW_SHOWNOACTIVATE : SW_HIDE);
    }
    if (paused) return;
    g_captureSdrScale = capture.hdrSource ? 1.0f : paperWhite;
    double t0 = NowSeconds();
    auto lap = [&](int slot) { double t = NowSeconds(); ProfLap(slot, (t - t0) * 1000); t0 = t; };
    capture.Update();
    lap(3);
    ID3D11ShaderResourceView* ly = nullptr;
    static const bool noLyrics = TestArg(L"--no-lyrics", 0) > 0;   // snapshot runs: measure the weather alone
    if (user.ly.enabled && user.ly.monitor == index && !noLyrics) {
        int w = rect.right - rect.left, h = rect.bottom - rect.top;
        static ID3D11Texture2D* bound = nullptr;
        if (!lyricsTex) MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, w, h, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, lyricsTex, &lyricsSrv, nullptr, nullptr);
        if (bound != lyricsTex.Get()) { g_text.BindTarget(lyricsTex.Get()); bound = lyricsTex.Get(); }
        if (kinetic::Frame(NowSeconds(), (float)dt, w, h, paperWhite, user.ly)) ly = lyricsSrv.Get();
    }
    lap(4);
    ID3D11RenderTargetView* out = snapRtv ? snapRtv.Get() : rtv_.Get();
    static const bool front = TestArg(L"--lyrics-front", 0) > 0;     // snapshot runs: lyrics in front of the glass
    weather.Frame(out, &capture, tracker, paperWhite, dt, cursor, ly, user.ly.glow, user.lyricsBehindGlass && !front,
                  ly ? kinetic::LettersSrv() : nullptr);
    lap(5);
    if (snapRtv) return;
    swap_->Present(0, 0);
    lap(6);
}

void Overlay::Destroy() {
    rtv_.Reset(); visual_.Reset(); target_.Reset(); swap_.Reset();
    capture.Release();
    if (hwnd) DestroyWindow(hwnd);
    hwnd = nullptr;
}
