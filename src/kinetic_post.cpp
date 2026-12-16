#include "kinetic_post.h"
#include "gpu.h"
#include "textfx.h"
#include <wincodec.h>
#include <DirectXPackedVector.h>

namespace kpost {
namespace {
struct Tex { ComPtr<ID3D11Texture2D> t; ComPtr<ID3D11ShaderResourceView> srv; ComPtr<ID3D11RenderTargetView> rtv; int w = 0, h = 0; };
constexpr int kMips = 5;
Tex g_front, g_back, g_mip[kMips], g_trail, g_vel;   // g_vel: half resolution, per-letter velocity (made on first use)   // g_trail: half resolution, the afterglow's own feedback
ComPtr<ID3D11BlendState> g_trailBlend;   // dst = src + dst * blend factor
bool g_trailDirty = true;               // the trail buffer holds something that must be cleared before it is used again
ComPtr<ID2D1Bitmap1> g_frontBmp, g_backBmp, g_velBmp;
ComPtr<ID3D11RenderTargetView> g_outRtv;
ComPtr<ID3D11Texture2D> g_out;
int g_w = 0, g_h = 0;
ComPtr<ID3D11Buffer> g_cb;
bool g_ok = false;

struct CB {
    float texel[2], threshold, knee;
    float glow, chroma, flash, shadow;
    float shadowOff[2], pw, time;
    float weight, grain, scan, pad1;
    float center[2], res[2];
    float streak, heat, tear, trail;
    float depth, boltFlash, boltX, boltY;
    float motion, vmax, dirX, dirY;
    float flat[6][4];
};

bool Make(Tex& x, int w, int h, DXGI_FORMAT fmt = DXGI_FORMAT_R16G16B16A16_FLOAT) {
    x.w = std::max(1, w); x.h = std::max(1, h);
    return MakeTexture(fmt, x.w, x.h, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, x.t, &x.srv, nullptr, &x.rtv);
}
void ResetTex(Tex& x) { x.t.Reset(); x.srv.Reset(); x.rtv.Reset(); x.w = x.h = 0; }

// GPU timestamps around the whole lyric layer, read back a few frames later so nothing waits
struct Q { ComPtr<ID3D11Query> dis, a, b; bool used = false; };
Q g_q[6];
int g_qi = 0;
}

bool Prepare(ID3D11Texture2D* out) {
    if (!out) return false;
    D3D11_TEXTURE2D_DESC d{}; out->GetDesc(&d);
    if (g_ok && out == g_out.Get() && (int)d.Width == g_w && (int)d.Height == g_h) return true;
    g_out.Reset(); g_w = 0; g_h = 0; g_ok = false;
    g_outRtv.Reset(); g_frontBmp.Reset(); g_backBmp.Reset(); g_velBmp.Reset();
    ResetTex(g_front); ResetTex(g_back); ResetTex(g_trail); ResetTex(g_vel);
    for (auto& m : g_mip) ResetTex(m);
    if (!(d.BindFlags & D3D11_BIND_RENDER_TARGET)) return false;
    int w = (int)d.Width, h = (int)d.Height;
    if (FAILED(g_gpu.device->CreateRenderTargetView(out, nullptr, &g_outRtv))) return false;
    // g_trail is lazily allocated only when afterglow is actually used; far bloom mips use compact R11G11B10F
    if (!Make(g_front, w, h) || !Make(g_back, w / 2, h / 2)) return false;
    g_trailDirty = true;
    if (!g_trailBlend) {
        D3D11_BLEND_DESC bd{}; auto& rt = bd.RenderTarget[0];
        rt.BlendEnable = TRUE; rt.SrcBlend = D3D11_BLEND_ONE; rt.DestBlend = D3D11_BLEND_BLEND_FACTOR; rt.BlendOp = D3D11_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D11_BLEND_ZERO; rt.DestBlendAlpha = D3D11_BLEND_ZERO; rt.BlendOpAlpha = D3D11_BLEND_OP_ADD; rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        g_gpu.device->CreateBlendState(&bd, &g_trailBlend);
    }
    for (int i = 0; i < kMips; i++) {
        DXGI_FORMAT fmt = (i >= 3) ? DXGI_FORMAT_R11G11B10_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
        if (!Make(g_mip[i], w >> (i + 1), h >> (i + 1), fmt)) return false;
    }
    if (!g_cb) MakeConstant(sizeof(CB), g_cb);
    g_frontBmp = g_text.TargetFor(g_front.t.Get());
    g_backBmp = g_text.TargetFor(g_back.t.Get());
    g_ok = g_frontBmp && g_backBmp && g_cb;
    if (g_ok) { g_out = out; g_w = w; g_h = h; }
    LOG("lyrics post: %dx%d, %s", w, h, g_ok ? "ready" : "FAILED");
    return g_ok;
}

void Shutdown() {
    g_out.Reset(); g_outRtv.Reset(); g_frontBmp.Reset(); g_backBmp.Reset(); g_velBmp.Reset();
    ResetTex(g_front); ResetTex(g_back); ResetTex(g_trail); ResetTex(g_vel);
    for (auto& m : g_mip) ResetTex(m);
    g_trailBlend.Reset(); g_cb.Reset();
    for (auto& q : g_q) { q.dis.Reset(); q.a.Reset(); q.b.Reset(); q.used = false; }
    g_w = g_h = 0; g_ok = false; g_trailDirty = true;
}

void ClearOut() {
    if (!g_ok || !g_outRtv) return;
    const float z[4] = {0, 0, 0, 0};
    g_gpu.ctx->ClearRenderTargetView(g_outRtv.Get(), z);
    g_trailDirty = true;
}

ID2D1Bitmap1* Front() { return g_frontBmp.Get(); }
ID2D1Bitmap1* Back() { return g_backBmp.Get(); }
ID3D11ShaderResourceView* FrontSrv() { return g_ok ? g_front.srv.Get() : nullptr; }
ID3D11ShaderResourceView* BloomSrv() { return g_ok ? g_mip[1].srv.Get() : nullptr; }
ID2D1Bitmap1* Vel() {
    if (!g_ok) return nullptr;
    if (!g_velBmp) {
        if (!Make(g_vel, g_w / 2, g_h / 2)) return nullptr;
        g_velBmp = g_text.TargetFor(g_vel.t.Get());
    }
    return g_velBmp.Get();
}

void Run(const Params& p) {
    if (!g_ok) return;
    auto* ctx = g_gpu.ctx.Get();
    ID3D11ShaderResourceView* nul[6] = {};
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetInputLayout(nullptr);
    ctx->RSSetState(g_gpu.raster.Get());
    ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
    ctx->PSSetSamplers(0, 1, g_gpu.linearClamp.GetAddressOf());
    ctx->PSSetConstantBuffers(0, 1, g_cb.GetAddressOf());
    CB cb{};
    cb.threshold = p.threshold; cb.knee = 0.35f; cb.glow = p.glow; cb.chroma = p.chroma; cb.flash = p.flash; cb.shadow = p.shadow;
    cb.shadowOff[0] = 0; cb.shadowOff[1] = 0.006f; cb.pw = p.pw; cb.time = p.time; cb.grain = p.grain;
    cb.streak = p.streak; cb.heat = p.heat; cb.tear = p.tear; cb.trail = p.trail;
    cb.depth = p.depth; cb.boltFlash = p.boltFlash; cb.boltX = p.boltX; cb.boltY = 0;
    cb.motion = g_velBmp ? p.motion : 0; cb.vmax = 96; cb.dirX = 0.55f; cb.dirY = 0.83f;
    for (int i = 0; i < 6; i++) for (int k = 0; k < 4; k++) cb.flat[i][k] = i < p.flatN ? p.flat[i][k] : 0;
    cb.scan = p.scan; cb.center[0] = p.cx; cb.center[1] = p.cy; cb.res[0] = (float)g_w; cb.res[1] = (float)g_h;
    auto pass = [&](const char* ps, const Tex* src, ID3D11RenderTargetView* dst, int w, int h, ID3D11BlendState* blend, float weight) {
        D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
        ctx->RSSetViewports(1, &vp);
        cb.texel[0] = src ? 1.0f / src->w : 0; cb.texel[1] = src ? 1.0f / src->h : 0; cb.weight = weight;
        Upload(g_cb.Get(), &cb, sizeof cb);
        ctx->PSSetShaderResources(0, 6, nul);
        ctx->OMSetRenderTargets(1, &dst, nullptr);
        ctx->OMSetBlendState(blend, nullptr, 0xffffffff);
        if (src) ctx->PSSetShaderResources(0, 1, src->srv.GetAddressOf());
        ctx->PSSetShader(g_gpu.PS("lyrics_post.hlsl", ps), nullptr, 0);
        ctx->Draw(3, 0);
    };
    // bloom pyramid: bright parts of the words, halved five times, then summed back up (each level adds a wider halo)
    pass("PS_Prefilter", &g_front, g_mip[0].rtv.Get(), g_mip[0].w, g_mip[0].h, g_gpu.blendOpaque.Get(), 1);
    for (int i = 1; i < kMips; i++) pass("PS_Down", &g_mip[i - 1], g_mip[i].rtv.Get(), g_mip[i].w, g_mip[i].h, g_gpu.blendOpaque.Get(), 1);
    static const float upW[kMips] = {0, 0.85f, 0.65f, 0.55f, 0.5f};
    for (int i = kMips - 1; i >= 1; i--) pass("PS_Up", &g_mip[i], g_mip[i - 1].rtv.Get(), g_mip[i - 1].w, g_mip[i - 1].h, g_gpu.blendAdd.Get(), upW[i]);
    // afterglow: the finished bloom of this frame is blended into a half-resolution buffer that fades by exp(-dt / tau) each
    // frame (dst = src * (1 - decay) + dst * decay, so a static word settles at its own brightness and only what has
    // moved away leaves a trail); the composite adds what is left beyond the current frame. One extra half-res pass.
    if (p.trail > 0.01f && g_trailBlend) {
        if (!g_trail.t) { Make(g_trail, g_w / 2, g_h / 2, DXGI_FORMAT_R11G11B10_FLOAT); g_trailDirty = true; }
        if (g_trail.t) {
            if (g_trailDirty) { const float z[4] = {0, 0, 0, 0}; ctx->ClearRenderTargetView(g_trail.rtv.Get(), z); g_trailDirty = false; }
            float decay = std::exp(-std::max(1e-3f, p.dt) / std::max(0.05f, p.trailTau));
            const float bf[4] = {decay, decay, decay, decay};
            D3D11_VIEWPORT tv{0, 0, (float)g_trail.w, (float)g_trail.h, 0, 1};
            ctx->RSSetViewports(1, &tv);
            cb.texel[0] = 1.0f / g_mip[0].w; cb.texel[1] = 1.0f / g_mip[0].h; cb.weight = 1 - decay;
            Upload(g_cb.Get(), &cb, sizeof cb);
            ctx->PSSetShaderResources(0, 6, nul);
            ID3D11RenderTargetView* tr = g_trail.rtv.Get();
            ctx->OMSetRenderTargets(1, &tr, nullptr);
            ctx->OMSetBlendState(g_trailBlend.Get(), bf, 0xffffffff);
            ctx->PSSetShaderResources(0, 1, g_mip[0].srv.GetAddressOf());
            ctx->PSSetShader(g_gpu.PS("lyrics_post.hlsl", "PS_Trail"), nullptr, 0);
            ctx->Draw(3, 0);
        } else cb.trail = 0;
    } else g_trailDirty = true;
    // composite
    D3D11_VIEWPORT vp{0, 0, (float)g_w, (float)g_h, 0, 1};
    ctx->RSSetViewports(1, &vp);
    cb.texel[0] = 1.0f / g_w; cb.texel[1] = 1.0f / g_h;
    Upload(g_cb.Get(), &cb, sizeof cb);
    ctx->PSSetShaderResources(0, 6, nul);
    ID3D11RenderTargetView* o = g_outRtv.Get();
    ctx->OMSetRenderTargets(1, &o, nullptr);
    ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
    ID3D11ShaderResourceView* srvs[6] = {g_front.srv.Get(), g_back.srv.Get(), g_mip[2].srv.Get(), g_mip[0].srv.Get(), g_trail.srv.Get(), g_vel.srv.Get()};
    ctx->PSSetShaderResources(0, 6, srvs);
    ctx->PSSetShader(g_gpu.PS("lyrics_post.hlsl", "PS_Composite"), nullptr, 0);
    ctx->Draw(3, 0);
    ctx->PSSetShaderResources(0, 6, nul);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ctx->OMSetBlendState(nullptr, nullptr, 0xffffffff);
}

void TimerBegin() {
    Q& q = g_q[g_qi];
    if (!q.dis) {
        D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}; g_gpu.device->CreateQuery(&d, &q.dis);
        d.Query = D3D11_QUERY_TIMESTAMP; g_gpu.device->CreateQuery(&d, &q.a); g_gpu.device->CreateQuery(&d, &q.b);
    }
    if (q.used) return;   // still waiting for its result: skip measuring this frame
    g_gpu.ctx->Begin(q.dis.Get());
    g_gpu.ctx->End(q.a.Get());
}
void TimerEnd() {
    Q& q = g_q[g_qi];
    if (q.used || !q.dis) return;
    g_gpu.ctx->End(q.b.Get());
    g_gpu.ctx->End(q.dis.Get());
    q.used = true;
    g_qi = (g_qi + 1) % 6;
}
// Test aid. OVERCAST_LYRICS_DUMP_SCALE=0.5 writes half-size frames (2x2 box average), OVERCAST_LYRICS_DUMP_FMT=bmp writes
// uncompressed BMP (ffmpeg reads it directly, almost no encode cost) instead of PNG. Conversion uses lookup tables.
bool Dump(const std::wstring& path0, const std::wstring& background, float pw) {
    if (!g_out) return false;
    static const float scaleEnv = [] { wchar_t b[16]; return GetEnvironmentVariableW(L"OVERCAST_LYRICS_DUMP_SCALE", b, 16) ? (float)_wtof(b) : 1.0f; }();
    static const bool bmp = [] { wchar_t b[16]; return GetEnvironmentVariableW(L"OVERCAST_LYRICS_DUMP_FMT", b, 16) && !_wcsicmp(b, L"bmp"); }();
    std::wstring path = path0;
    if (bmp) { size_t d = path.rfind(L'.'); if (d != std::wstring::npos) path = path.substr(0, d) + L".bmp"; }
    D3D11_TEXTURE2D_DESC d{}; g_out->GetDesc(&d);
    static ComPtr<ID3D11Texture2D> st; static UINT stW = 0, stH = 0;   // the staging copy is kept between frames
    if (!st || stW != d.Width || stH != d.Height) {
        D3D11_TEXTURE2D_DESC sd = d; sd.BindFlags = 0; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; sd.MiscFlags = 0; sd.MipLevels = 1;
        st.Reset(); if (FAILED(g_gpu.device->CreateTexture2D(&sd, nullptr, &st))) return false; stW = d.Width; stH = d.Height;
    }
    g_gpu.ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, g_out.Get(), 0, nullptr);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(g_gpu.ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    UINT w = d.Width, h = d.Height;
    int div = scaleEnv <= 0.3f ? 4 : scaleEnv <= 0.75f ? 2 : 1;
    UINT ow = std::max(1u, w / div), oh = std::max(1u, h / div);
    ComPtr<IWICImagingFactory> wic;
    if (!bmp) CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    static std::vector<BYTE> bg; static std::wstring bgPath; static UINT bgW = 0, bgH = 0;
    if (bgPath != background || bgW != ow || bgH != oh) {
        bgPath = background; bgW = ow; bgH = oh; bg.assign((size_t)ow * oh * 4, 30);
        ComPtr<IWICImagingFactory> wf; CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wf));
        ComPtr<IWICBitmapDecoder> dec; ComPtr<IWICBitmapFrameDecode> fr; ComPtr<IWICFormatConverter> cv; ComPtr<IWICBitmapScaler> sc;
        if (wf && SUCCEEDED(wf->CreateDecoderFromFilename(background.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)) &&
            SUCCEEDED(dec->GetFrame(0, &fr)) && SUCCEEDED(wf->CreateFormatConverter(&cv)) &&
            SUCCEEDED(cv->Initialize(fr.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
            SUCCEEDED(wf->CreateBitmapScaler(&sc)) && SUCCEEDED(sc->Initialize(cv.Get(), ow, oh, WICBitmapInterpolationModeFant)))
            sc->CopyPixels(nullptr, ow * 4, (UINT)bg.size(), bg.data());
    }
    static float toLin[256]; static BYTE encLut[4097]; static bool lut = false;
    if (!lut) {
        lut = true;
        for (int i = 0; i < 256; i++) { float c = i / 255.f; toLin[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
        for (int i = 0; i <= 4096; i++) { float c = i / 4096.0f; c = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f; encLut[i] = (BYTE)(c * 255 + 0.5f); }
    }
    static float halfLut[65536]; static bool hl = false;   // half float bits -> float, once
    if (!hl) { hl = true; for (int i = 0; i < 65536; i++) halfLut[i] = DirectX::PackedVector::XMConvertHalfToFloat((uint16_t)i); }
    auto enc = [&](float c) { if (!std::isfinite(c)) return (BYTE)0; c = c < 0 ? 0 : c > 1 ? 1 : c; return encLut[(int)(c * 4096 + 0.5f)]; };
    const float ipw = 1.0f / std::max(pw, 0.05f), inv = 1.0f / (div * div);
    std::vector<BYTE> out((size_t)ow * oh * 4);
    for (UINT y = 0; y < oh; y++)
        for (UINT x = 0; x < ow; x++) {
            float c[4] = {0, 0, 0, 0};
            for (int sy = 0; sy < div; sy++) {
                const uint16_t* row = (const uint16_t*)((const BYTE*)m.pData + (size_t)(y * div + sy) * m.RowPitch);
                for (int sx = 0; sx < div; sx++) for (int k = 0; k < 4; k++) c[k] += halfLut[row[(x * div + sx) * 4 + k]];
            }
            for (int k = 0; k < 4; k++) c[k] *= inv;
            BYTE* b = &bg[((size_t)y * ow + x) * 4]; BYTE* o = &out[((size_t)y * ow + x) * 4];
            float a = std::min(1.0f, std::max(0.0f, c[3]));
            o[2] = enc((c[0] + toLin[b[2]] * pw * (1 - a)) * ipw); o[1] = enc((c[1] + toLin[b[1]] * pw * (1 - a)) * ipw); o[0] = enc((c[2] + toLin[b[0]] * pw * (1 - a)) * ipw); o[3] = 255;
        }
    g_gpu.ctx->Unmap(st.Get(), 0);
    if (bmp) {
        // 32-bit top-down BMP: 14-byte file header + 40-byte info header, then the pixels as they are
        BYTE hdr[54] = {'B', 'M'}; uint32_t fs = 54 + (uint32_t)out.size(), off = 54, ih = 40; int32_t bw = (int32_t)ow, bh = -(int32_t)oh; uint16_t pl = 1, bpp = 32;
        memcpy(hdr + 2, &fs, 4); memcpy(hdr + 10, &off, 4); memcpy(hdr + 14, &ih, 4); memcpy(hdr + 18, &bw, 4); memcpy(hdr + 22, &bh, 4); memcpy(hdr + 26, &pl, 2); memcpy(hdr + 28, &bpp, 2);
        FILE* f = nullptr; if (_wfopen_s(&f, path.c_str(), L"wb") || !f) return false;
        fwrite(hdr, 1, 54, f); fwrite(out.data(), 1, out.size(), f); fclose(f);
        return true;
    }
    ComPtr<IWICStream> stream; ComPtr<IWICBitmapEncoder> e; ComPtr<IWICBitmapFrameEncode> f;
    bool ok = wic && SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &e)) && SUCCEEDED(e->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
              SUCCEEDED(e->CreateNewFrame(&f, nullptr)) && SUCCEEDED(f->Initialize(nullptr)) && SUCCEEDED(f->SetSize(ow, oh));
    if (ok) { WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA; f->SetPixelFormat(&fmt); ok = SUCCEEDED(f->WritePixels(oh, ow * 4, (UINT)out.size(), out.data())) && SUCCEEDED(f->Commit()) && SUCCEEDED(e->Commit()); }
    return ok;
}

bool TakeGpuMs(float& ms) {
    for (auto& q : g_q) {
        if (!q.used) continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj; UINT64 a, b;
        if (g_gpu.ctx->GetData(q.dis.Get(), &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        if (g_gpu.ctx->GetData(q.a.Get(), &a, sizeof a, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        if (g_gpu.ctx->GetData(q.b.Get(), &b, sizeof b, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        q.used = false;
        if (dj.Disjoint || !dj.Frequency) continue;
        ms = (float)((double)(b - a) / dj.Frequency * 1000.0);
        return true;
    }
    return false;
}
}
