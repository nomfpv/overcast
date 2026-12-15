#pragma once
#include "common.h"
#include "capture.h"
#include "weather.h"
#include "settings.h"

// One transparent, click-through, topmost window per monitor, drawn through DirectComposition.
class Overlay {
public:
    bool Create(HMONITOR mon, int index, bool excludeFromCapture);
    void Render(WindowTracker& tracker, double dt, POINT cursor, bool paused, const Settings& user);
    void Destroy();
    HWND hwnd{};
    HMONITOR monitor{};
    RECT rect{};
    float paperWhite = 1.0f;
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
    bool visible_ = true;
    HANDLE waitable_ = nullptr;      // signalled when this monitor can take another frame without Present blocking
    double skippedDt_ = 0;           // time of ticks this monitor sat out, handed to its next frame
    bool shownInCapture_ = false;    // display affinity currently lets screen capture see this window
    int frameNo_ = 0;                // frames presented while visible to capture (numbers the corner marker)
};

float QueryPaperWhite(HMONITOR mon); // SDR white level in scRGB units (1.0 = 80 nits)
