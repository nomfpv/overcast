#pragma once
#include "common.h"

// Desktop Duplication of one monitor into a mipmapped FP16 texture (linear scRGB).
// The overlay windows exclude themselves from capture, so this is the desktop *behind* the weather.
struct DesktopCapture {
    bool Init(HMONITOR mon, int width, int height);
    bool Update();           // pulls a new frame if the desktop changed; returns true if the texture changed
    void Release();
    bool LoadImageFile(const std::wstring& path, float paperWhite); // test mode: a fixed picture instead of the desktop
    bool fixedImage = false;

    ComPtr<ID3D11Texture2D> tex;            // R16G16B16A16_FLOAT, full mip chain
    ComPtr<ID3D11ShaderResourceView> srv;
    bool available = false;
    bool hdrSource = false;  // true when duplication delivers FP16 scRGB directly
    bool mipsDirty = false;  // the mips are made only when the capture itself is sampled (EnsureMips)
    void EnsureMips();

    // Screen sharing: when the overlay is visible to capture, the duplicated desktop contains our own weather.
    // The overlay keeps its last outputs here (premultiplied, with a frame number in pixel 0,0) and Update()
    // takes the weather back out, so the glass never refracts or dims itself.
    static constexpr int kRing = 4;
    bool compensate = false;
    bool justShown = false;                   // the overlay was hidden until now: this capture is clean
    bool processNow = true;                   // compensating: only the captures right after a kept frame are worth reading
    ComPtr<ID3D11Texture2D> ring[kRing];
    ComPtr<ID3D11ShaderResourceView> ringSrv[kRing];
    int ringFrame[kRing] = {-1, -1, -1, -1};  // frame number (mod 8) held by each slot
    static constexpr float kMarkStep = 0.02f;   // a near-black pixel in the corner, 1..8 steps

private:
    bool Open();
    HMONITOR mon_{};
    int w_ = 0, h_ = 0;
    ComPtr<IDXGIOutputDuplication> dup_;
    ComPtr<ID3D11RenderTargetView> rtv_;
    ComPtr<ID3D11Texture2D> raw_;             // the captured frame as it came (for taking the weather out)
    ComPtr<ID3D11ShaderResourceView> rawSrv_;
    D3D11_TEXTURE2D_DESC rawDesc_{};
    ComPtr<ID3D11Buffer> unCb_;
    // 8-bit source: the frame is copied here, then converted to linear. One per monitor: monitors that differ in
    // size or format must not take turns reallocating a shared copy every frame.
    ComPtr<ID3D11Texture2D> staging_;
    ComPtr<ID3D11ShaderResourceView> stagingSrv_;
    D3D11_TEXTURE2D_DESC stagingDesc_{};
    ComPtr<ID3D11Buffer> sdrCb_;
    double retryAt_ = 0;
    int rotation_ = 0;                        // DXGI_MODE_ROTATION - 1 (0 = none)
    std::vector<uint8_t> meta_;               // dirty / move rects of the last frame
};
