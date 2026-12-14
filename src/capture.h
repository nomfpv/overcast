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

private:
    bool Open();
    HMONITOR mon_{};
    int w_ = 0, h_ = 0;
    ComPtr<IDXGIOutputDuplication> dup_;
    ComPtr<ID3D11RenderTargetView> rtv_;
    double retryAt_ = 0;
};
