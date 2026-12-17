#include "capture.h"
#include "gpu.h"
#include <wincodec.h>

extern float g_captureSdrScale; // set by the overlay before Update for 8-bit sources

bool DesktopCapture::Init(HMONITOR mon, int width, int height) {
    mon_ = mon; w_ = width; h_ = height;
    UINT mips = 1;
    for (int s = std::max(width, height); s > 1; s >>= 1) mips++;
    if (!MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, width, height,
                     D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, tex, &srv, nullptr, nullptr,
                     mips, D3D11_RESOURCE_MISC_GENERATE_MIPS))
        return false;
    D3D11_RENDER_TARGET_VIEW_DESC r{};
    r.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; r.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D; r.Texture2D.MipSlice = 0;
    g_gpu.device->CreateRenderTargetView(tex.Get(), &r, &rtv_);
    float black[4] = {0, 0, 0, 1};
    g_gpu.ctx->ClearRenderTargetView(rtv_.Get(), black);
    Open();
    return true;
}

bool DesktopCapture::Open() {
    dup_.Reset();
    available = false;
    ComPtr<IDXGIOutput> out;
    for (UINT i = 0; SUCCEEDED(g_gpu.adapter->EnumOutputs(i, &out)); i++, out.Reset()) {
        DXGI_OUTPUT_DESC d;
        out->GetDesc(&d);
        if (d.Monitor != mon_) continue;
        ComPtr<IDXGIOutput5> o5;
        if (SUCCEEDED(out.As(&o5))) {
            DXGI_FORMAT fmts[] = {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_B8G8R8A8_UNORM};
            HRESULT hr = o5->DuplicateOutput1(g_gpu.device.Get(), 0, 2, fmts, &dup_);
            if (FAILED(hr)) LOG("DuplicateOutput1 failed 0x%08X", (unsigned)hr);
        }
        if (!dup_) {
            ComPtr<IDXGIOutput1> o1;
            if (SUCCEEDED(out.As(&o1))) o1->DuplicateOutput(g_gpu.device.Get(), &dup_);
        }
        break;
    }
    if (!dup_) {
        LOG("desktop capture unavailable for this monitor (other GPU?)");
        retryAt_ = NowSeconds() + 3;
        return false;
    }
    DXGI_OUTDUPL_DESC dd;
    dup_->GetDesc(&dd);
    hdrSource = dd.ModeDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    rotation_ = dd.Rotation >= DXGI_MODE_ROTATION_ROTATE90 && dd.Rotation <= DXGI_MODE_ROTATION_ROTATE270 ? (int)dd.Rotation - 1 : 0;
    available = true;
    LOG("desktop capture on, source format %d, rotation %d", (int)dd.ModeDesc.Format, rotation_ * 90);
    return true;
}

bool DesktopCapture::LoadImageFile(const std::wstring& path, float paperWhite) {
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    HR_CHECK(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)));
    HR_CHECK(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec));
    HR_CHECK(dec->GetFrame(0, &frame));
    HR_CHECK(wic->CreateFormatConverter(&conv));
    HR_CHECK(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
    UINT iw, ih;
    conv->GetSize(&iw, &ih);
    std::vector<BYTE> px((size_t)iw * ih * 4);
    HR_CHECK(conv->CopyPixels(nullptr, iw * 4, (UINT)px.size(), px.data()));
    D3D11_TEXTURE2D_DESC d{};
    d.Width = iw; d.Height = ih; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{px.data(), iw * 4};
    ComPtr<ID3D11Texture2D> img;
    ComPtr<ID3D11ShaderResourceView> imgSrv;
    HR_CHECK(g_gpu.device->CreateTexture2D(&d, &sd, &img));
    HR_CHECK(g_gpu.device->CreateShaderResourceView(img.Get(), nullptr, &imgSrv));
    ComPtr<ID3D11Buffer> cb;
    MakeConstant(16, cb);
    float c[4] = {paperWhite, 0, 0, 0};
    Upload(cb.Get(), c, sizeof c);
    auto* ctx = g_gpu.ctx.Get();
    D3D11_VIEWPORT vp{0, 0, (float)w_, (float)h_, 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
    ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetInputLayout(nullptr);
    ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
    ctx->PSSetShader(g_gpu.PS("fullscreen.hlsl", "PS_SrgbToLinear"), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, imgSrv.GetAddressOf());
    ctx->PSSetSamplers(0, 1, g_gpu.linearClamp.GetAddressOf());
    ctx->PSSetConstantBuffers(0, 1, cb.GetAddressOf());
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* nul = nullptr;
    ctx->PSSetShaderResources(0, 1, &nul);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ctx->GenerateMips(srv.Get());
    dup_.Reset();
    fixedImage = true;
    available = true;
    return true;
}

bool DesktopCapture::Update() {
    if (fixedImage) return false;
    if (!dup_) {
        if (NowSeconds() > retryAt_) Open();
        if (!dup_) return false;
    }
    // compensating: the desktop changes every frame (our weather is in it), but only every fourth frame is kept
    // for taking it back out, so the frames in between are not even acquired
    if (compensate && !processNow && !justShown) return false;
    DXGI_OUTDUPL_FRAME_INFO info;
    ComPtr<IDXGIResource> res;
    HRESULT hr = dup_->AcquireNextFrame(0, &info, &res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) return false;
    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL || FAILED(hr)) {
        dup_.Reset();
        available = false;
        retryAt_ = NowSeconds() + 0.5;
        return false;
    }
    bool changed = false;
    if (info.LastPresentTime.QuadPart != 0) {
        ComPtr<ID3D11Texture2D> frame;
        if (FAILED(res.As(&frame)) || !frame) { dup_->ReleaseFrame(); return false; }
        D3D11_TEXTURE2D_DESC fd;
        frame->GetDesc(&fd);
        hdrSource = fd.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;   // follows HDR being switched on or off
        auto* ctx = g_gpu.ctx.Get();
        // what changed: a frame with no dirty rects (only the cursor moved, or nothing) needs no copy at all;
        // without move rects the dirty rects alone can be copied
        UINT nDirty = 0, nMove = 0;
        bool partial = false;
        if (info.TotalMetadataBufferSize > 0 && !compensate) {
            if (meta_.size() < info.TotalMetadataBufferSize) meta_.resize(info.TotalMetadataBufferSize);
            UINT got = 0;
            if (SUCCEEDED(dup_->GetFrameMoveRects((UINT)meta_.size(), (DXGI_OUTDUPL_MOVE_RECT*)meta_.data(), &got))) nMove = got / sizeof(DXGI_OUTDUPL_MOVE_RECT);
            else nMove = 1;
            got = 0;
            if (nMove == 0 && SUCCEEDED(dup_->GetFrameDirtyRects((UINT)meta_.size(), (RECT*)meta_.data(), &got))) {
                nDirty = got / sizeof(RECT);
                partial = true;
                if (nDirty == 0) { dup_->ReleaseFrame(); return false; }
            }
        }
        if (compensate && (int)fd.Width == w_ && (int)fd.Height == h_) {
            if (!raw_ || rawDesc_.Format != fd.Format) {
                D3D11_TEXTURE2D_DESC rd = fd;
                rd.BindFlags = D3D11_BIND_SHADER_RESOURCE; rd.MiscFlags = 0; rd.CPUAccessFlags = 0; rd.Usage = D3D11_USAGE_DEFAULT;
                rd.MipLevels = 1; rd.ArraySize = 1;
                raw_.Reset(); rawSrv_.Reset();
                g_gpu.device->CreateTexture2D(&rd, nullptr, &raw_);
                if (raw_) g_gpu.device->CreateShaderResourceView(raw_.Get(), nullptr, &rawSrv_);
                rawDesc_ = rd;
                if (!unCb_) MakeConstant(48, unCb_);
            }
            if (!rawSrv_ || !unCb_) { dup_->ReleaseFrame(); return false; }
            ctx->CopyResource(raw_.Get(), frame.Get());
            struct UncompositeCB { float scale, srgb, maxA, clean; int slot[4]; float step, pad[3]; } c{};
            static_assert(sizeof(UncompositeCB) == 48);
            bool srgb = fd.Format != DXGI_FORMAT_R16G16B16A16_FLOAT;
            c.scale = srgb ? g_captureSdrScale : 1.0f; c.srgb = srgb ? 1.0f : 0.0f;
            c.maxA = srgb ? 0.85f : 0.96f;   // 8-bit captures lose too much precision under thick weather
            c.clean = justShown ? 1.0f : 0.0f;
            for (int i = 0; i < kRing; i++) c.slot[i] = ringSrv[i] ? ringFrame[i] : -1;
            c.step = kMarkStep;
            Upload(unCb_.Get(), &c, sizeof c);
            justShown = false;
            D3D11_VIEWPORT vp{0, 0, (float)w_, (float)h_, 0, 1};
            ctx->RSSetViewports(1, &vp);
            ctx->RSSetState(g_gpu.raster.Get());
            ctx->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
            ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->IASetInputLayout(nullptr);
            ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
            ctx->PSSetShader(g_gpu.PS("uncomposite.hlsl", "PS_Uncomposite"), nullptr, 0);
            ID3D11ShaderResourceView* srvs[5] = {rawSrv_.Get(), ringSrv[0].Get(), ringSrv[1].Get(), ringSrv[2].Get(), ringSrv[3].Get()};
            ctx->PSSetShaderResources(0, 5, srvs);
            ctx->PSSetSamplers(0, 1, g_gpu.pointClamp.GetAddressOf());
            ctx->PSSetConstantBuffers(0, 1, unCb_.GetAddressOf());
            ctx->Draw(3, 0);
            ID3D11ShaderResourceView* nul[5] = {};
            ctx->PSSetShaderResources(0, 5, nul);
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
        } else if (fd.Format == DXGI_FORMAT_R16G16B16A16_FLOAT && (int)fd.Width == w_ && (int)fd.Height == h_ && rotation_ == 0) {
            if (partial && nDirty <= 64) {
                const RECT* rc = (const RECT*)meta_.data();
                for (UINT k = 0; k < nDirty; k++) {
                    D3D11_BOX b{(UINT)std::max(0L, rc[k].left), (UINT)std::max(0L, rc[k].top), 0,
                                (UINT)std::min((LONG)w_, rc[k].right), (UINT)std::min((LONG)h_, rc[k].bottom), 1};
                    if (b.right > b.left && b.bottom > b.top) ctx->CopySubresourceRegion(tex.Get(), 0, b.left, b.top, 0, frame.Get(), 0, &b);
                }
            } else ctx->CopySubresourceRegion(tex.Get(), 0, 0, 0, 0, frame.Get(), 0, nullptr);
        } else {
            // 8-bit source, or a size that differs from ours (rotated/scaled output, also while compensating, where the
            // self-refraction removal can't line up): stretch into our texture in a full-screen pass
            bool fp16 = fd.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
            D3D11_TEXTURE2D_DESC cd = fd;
            cd.BindFlags = D3D11_BIND_SHADER_RESOURCE; cd.MiscFlags = 0; cd.CPUAccessFlags = 0; cd.Usage = D3D11_USAGE_DEFAULT;
            cd.MipLevels = 1; cd.ArraySize = 1;
            auto& sd = stagingDesc_;
            if (!staging_ || sd.Width != cd.Width || sd.Height != cd.Height || sd.Format != cd.Format) {
                staging_.Reset(); stagingSrv_.Reset();
                g_gpu.device->CreateTexture2D(&cd, nullptr, &staging_);
                if (staging_) g_gpu.device->CreateShaderResourceView(staging_.Get(), nullptr, &stagingSrv_);
                sd = cd;
            }
            if (!stagingSrv_) { dup_->ReleaseFrame(); return false; }
            ctx->CopyResource(staging_.Get(), frame.Get());
            if (!sdrCb_) MakeConstant(16, sdrCb_);
            auto& cb = sdrCb_;
            float c[4] = {g_captureSdrScale, (float)rotation_, 0, 0};
            Upload(cb.Get(), c, sizeof c);
            D3D11_VIEWPORT vp{0, 0, (float)w_, (float)h_, 0, 1};
            ctx->RSSetViewports(1, &vp);
            ctx->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
            ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->IASetInputLayout(nullptr);
            ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
            ctx->PSSetShader(g_gpu.PS("fullscreen.hlsl", fp16 ? "PS_CaptureCopy" : "PS_CaptureSrgb"), nullptr, 0);
            ctx->PSSetShaderResources(0, 1, stagingSrv_.GetAddressOf());
            // a scaled source (other resolution) is filtered; a same-size one is taken texel for texel
            bool scaled = rotation_ % 2 ? ((int)fd.Height != w_ || (int)fd.Width != h_) : ((int)fd.Width != w_ || (int)fd.Height != h_);
            ctx->PSSetSamplers(0, 1, scaled ? g_gpu.linearClamp.GetAddressOf() : g_gpu.pointClamp.GetAddressOf());
            ctx->PSSetConstantBuffers(0, 1, cb.GetAddressOf());
            ctx->Draw(3, 0);
            ID3D11ShaderResourceView* nul = nullptr;
            ctx->PSSetShaderResources(0, 1, &nul);
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
        }
        mipsDirty = true;   // made in EnsureMips, only if the capture itself is sampled this frame
        changed = true;
    }
    dup_->ReleaseFrame();
    return changed;
}

void DesktopCapture::EnsureMips() {
    if (mipsDirty && srv) { g_gpu.ctx->GenerateMips(srv.Get()); mipsDirty = false; }
}

void DesktopCapture::Release() {
    dup_.Reset(); tex.Reset(); srv.Reset(); rtv_.Reset();
    raw_.Reset(); rawSrv_.Reset(); unCb_.Reset();
    staging_.Reset(); stagingSrv_.Reset(); sdrCb_.Reset();
    for (int i = 0; i < kRing; i++) { ring[i].Reset(); ringSrv[i].Reset(); ringFrame[i] = -1; }
    available = false;
}
