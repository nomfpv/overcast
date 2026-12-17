// Flattens the weather over the captured desktop and saves a PNG, so the look can be checked
// without a screenshot (the overlay is excluded from screen capture on purpose).
#include "overlay.h"
#include "gpu.h"
#include <wincodec.h>

bool g_snapshotMode = false;

bool SaveSnapshot(Overlay& o, const std::wstring& path) {
    auto* ctx = g_gpu.ctx.Get();
    int w = o.rect.right - o.rect.left, h = o.rect.bottom - o.rect.top;
    ComPtr<ID3D11Texture2D> flat, out, staging;
    ComPtr<ID3D11RenderTargetView> flatRtv, outRtv;
    ComPtr<ID3D11ShaderResourceView> flatSrv;
    if (!MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, w, h, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, flat, &flatSrv, nullptr, &flatRtv)) return false;
    if (!MakeTexture(DXGI_FORMAT_B8G8R8A8_UNORM, w, h, D3D11_BIND_RENDER_TARGET, out, nullptr, nullptr, &outRtv)) return false;

    ComPtr<ID3D11ShaderResourceView> overlaySrv = o.snapSrv ? o.snapSrv : o.clipSrv;
    if (!overlaySrv && !o.CopyBackBuffer(overlaySrv)) return false;
    if (o.capture.tex) ctx->CopySubresourceRegion(flat.Get(), 0, 0, 0, 0, o.capture.tex.Get(), 0, nullptr);
    else { float zero[4] = {0, 0, 0, 1}; ctx->ClearRenderTargetView(flatRtv.Get(), zero); }
    D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetInputLayout(nullptr);
    ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
    ctx->PSSetSamplers(0, 1, g_gpu.pointClamp.GetAddressOf());
    // weather over desktop
    ctx->OMSetRenderTargets(1, flatRtv.GetAddressOf(), nullptr);
    ctx->OMSetBlendState(g_gpu.blendPremul.Get(), nullptr, 0xffffffff);
    ctx->PSSetShader(g_gpu.PS("fullscreen.hlsl", "PS_Copy"), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, overlaySrv.GetAddressOf());
    ctx->Draw(3, 0);
    // to sRGB 8-bit (paper white maps to 1.0)
    ComPtr<ID3D11Buffer> cb;
    MakeConstant(16, cb);
    // --exposure k scales before the 8-bit clip, so HDR highlights above paper white can be judged in a test PNG
    float c[4] = {TestArg(L"--exposure", 1.0f) / o.paperWhite, 0, 0, 0};
    Upload(cb.Get(), c, sizeof c);
    ID3D11ShaderResourceView* nul = nullptr;
    ctx->PSSetShaderResources(0, 1, &nul);
    ctx->OMSetRenderTargets(1, outRtv.GetAddressOf(), nullptr);
    ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
    ctx->PSSetShader(g_gpu.PS("fullscreen.hlsl", "PS_ToSrgb"), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, flatSrv.GetAddressOf());
    ctx->PSSetConstantBuffers(0, 1, cb.GetAddressOf());
    ctx->Draw(3, 0);
    ctx->PSSetShaderResources(0, 1, &nul);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);

    D3D11_TEXTURE2D_DESC sd{};
    out->GetDesc(&sd);
    sd.BindFlags = 0; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    HR_CHECK(g_gpu.device->CreateTexture2D(&sd, nullptr, &staging));
    ctx->CopyResource(staging.Get(), out.Get());
    D3D11_MAPPED_SUBRESOURCE m;
    HR_CHECK(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m));

    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
              SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
              SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) &&
              SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(w, h));
    if (ok) {
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        frame->SetPixelFormat(&fmt);
        ok = SUCCEEDED(frame->WritePixels(h, m.RowPitch, m.RowPitch * h, (BYTE*)m.pData)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
    }
    ctx->Unmap(staging.Get(), 0);
    LOG("snapshot %s: %s", Narrow(path).c_str(), ok ? "saved" : "FAILED");
    return ok;
}
