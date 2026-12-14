#include "kinetic_post.h"
#include "gpu.h"
#include "textfx.h"
#include <wincodec.h>
#include <DirectXPackedVector.h>

namespace kpost {
namespace {
struct Tex { ComPtr<ID3D11Texture2D> t; ComPtr<ID3D11ShaderResourceView> srv; ComPtr<ID3D11RenderTargetView> rtv; int w = 0, h = 0; };
constexpr int kMips = 5;
Tex g_front, g_back, g_mip[kMips];
ComPtr<ID2D1Bitmap1> g_frontBmp, g_backBmp;
ComPtr<ID3D11RenderTargetView> g_outRtv;
ID3D11Texture2D* g_out = nullptr;
int g_w = 0, g_h = 0;
ComPtr<ID3D11Buffer> g_cb;
bool g_ok = false;

struct CB {
    float texel[2], threshold, knee;
    float glow, chroma, flash, shadow;
    float shadowOff[2], pw, time;
    float weight, grain, scan, pad1;
    float center[2], res[2];
};

bool Make(Tex& x, int w, int h) {
    x.w = std::max(1, w); x.h = std::max(1, h);
    return MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, x.w, x.h, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, x.t, &x.srv, nullptr, &x.rtv);
}

// GPU timestamps around the whole lyric layer, read back a few frames later so nothing waits
struct Q { ComPtr<ID3D11Query> dis, a, b; bool used = false; };
Q g_q[6];
int g_qi = 0;
}

bool Prepare(ID3D11Texture2D* out) {
    if (!out) return false;
    D3D11_TEXTURE2D_DESC d{}; out->GetDesc(&d);
    if (out == g_out && (int)d.Width == g_w && (int)d.Height == g_h) return g_ok;
    g_out = out; g_w = d.Width; g_h = d.Height; g_ok = false;
    g_outRtv.Reset(); g_frontBmp.Reset(); g_backBmp.Reset();
    if (!(d.BindFlags & D3D11_BIND_RENDER_TARGET)) return false;
    if (FAILED(g_gpu.device->CreateRenderTargetView(out, nullptr, &g_outRtv))) return false;
    if (!Make(g_front, g_w, g_h) || !Make(g_back, g_w / 2, g_h / 2)) return false;
    for (int i = 0; i < kMips; i++) if (!Make(g_mip[i], g_w >> (i + 1), g_h >> (i + 1))) return false;
    if (!g_cb) MakeConstant(sizeof(CB), g_cb);
    g_frontBmp = g_text.TargetFor(g_front.t.Get());
    g_backBmp = g_text.TargetFor(g_back.t.Get());
    g_ok = g_frontBmp && g_backBmp && g_cb;
    LOG("lyrics post: %dx%d, %s", g_w, g_h, g_ok ? "ready" : "FAILED");
    return g_ok;
}

ID2D1Bitmap1* Front() { return g_frontBmp.Get(); }
ID2D1Bitmap1* Back() { return g_backBmp.Get(); }
ID3D11ShaderResourceView* FrontSrv() { return g_ok ? g_front.srv.Get() : nullptr; }

void Run(const Params& p) {
    if (!g_ok) return;
    auto* ctx = g_gpu.ctx.Get();
    ID3D11ShaderResourceView* nul[4] = {};
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetInputLayout(nullptr);
    ctx->RSSetState(g_gpu.raster.Get());
    ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
    ctx->PSSetSamplers(0, 1, g_gpu.linearClamp.GetAddressOf());
    ctx->PSSetConstantBuffers(0, 1, g_cb.GetAddressOf());
    CB cb{};
    cb.threshold = p.threshold; cb.knee = 0.35f; cb.glow = p.glow; cb.chroma = p.chroma; cb.flash = p.flash; cb.shadow = p.shadow;
    cb.shadowOff[0] = 0; cb.shadowOff[1] = 0.006f; cb.pw = p.pw; cb.time = p.time; cb.grain = p.grain;
    cb.scan = p.scan; cb.center[0] = p.cx; cb.center[1] = p.cy; cb.res[0] = (float)g_w; cb.res[1] = (float)g_h;
    auto pass = [&](const char* ps, const Tex* src, ID3D11RenderTargetView* dst, int w, int h, ID3D11BlendState* blend, float weight) {
        D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
        ctx->RSSetViewports(1, &vp);
        cb.texel[0] = src ? 1.0f / src->w : 0; cb.texel[1] = src ? 1.0f / src->h : 0; cb.weight = weight;
        Upload(g_cb.Get(), &cb, sizeof cb);
        ctx->PSSetShaderResources(0, 4, nul);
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
    // composite
    D3D11_VIEWPORT vp{0, 0, (float)g_w, (float)g_h, 0, 1};
    ctx->RSSetViewports(1, &vp);
    cb.texel[0] = 1.0f / g_w; cb.texel[1] = 1.0f / g_h;
    Upload(g_cb.Get(), &cb, sizeof cb);
    ctx->PSSetShaderResources(0, 4, nul);
    ID3D11RenderTargetView* o = g_outRtv.Get();
    ctx->OMSetRenderTargets(1, &o, nullptr);
    ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
    ID3D11ShaderResourceView* srvs[4] = {g_front.srv.Get(), g_back.srv.Get(), g_mip[2].srv.Get(), g_mip[0].srv.Get()};
    ctx->PSSetShaderResources(0, 4, srvs);
    ctx->PSSetShader(g_gpu.PS("lyrics_post.hlsl", "PS_Composite"), nullptr, 0);
    ctx->Draw(3, 0);
    ctx->PSSetShaderResources(0, 4, nul);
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
bool Dump(const std::wstring& path, const std::wstring& background, float pw) {
    if (!g_out) return false;
    D3D11_TEXTURE2D_DESC d{}; g_out->GetDesc(&d);
    d.BindFlags = 0; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0; d.MipLevels = 1;
    ComPtr<ID3D11Texture2D> st;
    if (FAILED(g_gpu.device->CreateTexture2D(&d, nullptr, &st))) return false;
    g_gpu.ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, g_out, 0, nullptr);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(g_gpu.ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    UINT w = d.Width, h = d.Height;
    ComPtr<IWICImagingFactory> wic;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    static std::vector<BYTE> bg; static std::wstring bgPath;
    if (bgPath != background) {
        bgPath = background; bg.assign((size_t)w * h * 4, 30);
        ComPtr<IWICBitmapDecoder> dec; ComPtr<IWICBitmapFrameDecode> fr; ComPtr<IWICFormatConverter> cv; ComPtr<IWICBitmapScaler> sc;
        if (wic && SUCCEEDED(wic->CreateDecoderFromFilename(background.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)) &&
            SUCCEEDED(dec->GetFrame(0, &fr)) && SUCCEEDED(wic->CreateFormatConverter(&cv)) &&
            SUCCEEDED(cv->Initialize(fr.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
            SUCCEEDED(wic->CreateBitmapScaler(&sc)) && SUCCEEDED(sc->Initialize(cv.Get(), w, h, WICBitmapInterpolationModeFant)))
            sc->CopyPixels(nullptr, w * 4, (UINT)bg.size(), bg.data());
    }
    static float toLin[256]; if (toLin[255] == 0) for (int i = 0; i < 256; i++) { float c = i / 255.f; toLin[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
    std::vector<BYTE> out((size_t)w * h * 4);
    auto enc = [](float c) { c = c < 0 ? 0 : c > 1 ? 1 : c; c = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f; return (BYTE)(c * 255 + 0.5f); };
    for (UINT y = 0; y < h; y++) {
        const uint16_t* row = (const uint16_t*)((const BYTE*)m.pData + y * m.RowPitch);
        for (UINT x = 0; x < w; x++) {
            float c[4]; for (int k = 0; k < 4; k++) c[k] = DirectX::PackedVector::XMConvertHalfToFloat(row[x * 4 + k]);
            BYTE* b = &bg[((size_t)y * w + x) * 4]; BYTE* o = &out[((size_t)y * w + x) * 4];
            float a = std::min(1.0f, std::max(0.0f, c[3]));
            o[2] = enc((c[0] + toLin[b[2]] * pw * (1 - a)) / pw); o[1] = enc((c[1] + toLin[b[1]] * pw * (1 - a)) / pw); o[0] = enc((c[2] + toLin[b[0]] * pw * (1 - a)) / pw); o[3] = 255;
        }
    }
    g_gpu.ctx->Unmap(st.Get(), 0);
    ComPtr<IWICStream> stream; ComPtr<IWICBitmapEncoder> e; ComPtr<IWICBitmapFrameEncode> f;
    bool ok = wic && SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &e)) && SUCCEEDED(e->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
              SUCCEEDED(e->CreateNewFrame(&f, nullptr)) && SUCCEEDED(f->Initialize(nullptr)) && SUCCEEDED(f->SetSize(w, h));
    if (ok) { WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA; f->SetPixelFormat(&fmt); ok = SUCCEEDED(f->WritePixels(h, w * 4, (UINT)out.size(), out.data())) && SUCCEEDED(f->Commit()) && SUCCEEDED(e->Commit()); }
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
