#pragma once
#include "common.h"
#include "capture.h"
#include "weather.h"
#include "settings.h"

// One transparent, click-through, topmost window per monitor, drawn through DirectComposition.
// The monitor's own report (EDID through DXGI). Zero nits: unknown.
struct PanelInfo {
    float peakNits = 0, fullNits = 0, minNits = 0;
    bool oled = false;          // a near-zero black level: an emissive panel (OLED / QD-OLED / micro-LED)
    bool wideGamut = false;     // primaries well beyond sRGB
};

class Overlay {
public:
    bool Create(HMONITOR mon, int index, bool excludeFromCapture);
    void Render(WindowTracker& tracker, double dt, POINT cursor, bool paused, const Settings& user, int monitorCount);
    void Destroy();
    bool clipWanted = false;                       // snapshot hotkey: copy this frame before it is presented
    ComPtr<ID3D11ShaderResourceView> clipSrv;
    bool CopyBackBuffer(ComPtr<ID3D11ShaderResourceView>& outSrv) const;   // live snapshot hotkey
    bool deviceLost = false;
    HWND hwnd{};
    HMONITOR monitor{};
    RECT rect{};
    float paperWhite = 1.0f;
    bool hdrActive = false;
    PanelInfo panel;                 // what the monitor itself reports (peak, full-frame, black level)
    DesktopCapture capture;
    Weather weather;
    // snapshot mode renders offscreen so frames can be flattened over the desktop and saved
    ComPtr<ID3D11Texture2D> snapTex;
    ComPtr<ID3D11ShaderResourceView> snapSrv;
    ComPtr<ID3D11RenderTargetView> snapRtv;
    // kinetic lyrics layer (only on the lyrics monitor)
    ComPtr<ID3D11Texture2D> lyricsTex;
    ComPtr<ID3D11ShaderResourceView> lyricsSrv;
    int index = 0;
    int refreshHz = 60;
private:
    ComPtr<IDXGISwapChain1> swap_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<IDCompositionVisual> visual_;
    ComPtr<ID3D11RenderTargetView> rtv_;
    ComPtr<ID3D11DeviceContext1> ctx1_;
    bool visible_ = true;
    HANDLE waitable_ = nullptr;      // signalled when this monitor can take another frame without Present blocking
    double skippedDt_ = 0;           // time of ticks this monitor sat out, handed to its next frame
    bool shownInCapture_ = false;    // display affinity currently lets screen capture see this window
    bool wallpaperMode_ = false;     // currently parented to desktop WorkerW (behind windows)
    Settings monEff_;                // eased per-monitor override settings (when monPreset/monScale differ)
    bool monEffInit_ = false;
    uint32_t frameNo_ = 0;           // frames presented while visible to capture (numbers the corner marker)
};

float QueryPaperWhite(HMONITOR mon, bool* hdrActive = nullptr);
PanelInfo QueryPanel(HMONITOR mon);   // IDXGIOutput6::GetDesc1: luminance range and colour space of this monitor // SDR white level in scRGB units (1.0 = 80 nits) + real HDR state
