#include "gpu.h"
#include <d3dcompiler.h>
#include <filesystem>
#include <fstream>
#include <regex>
#include <thread>
#include <mutex>
#include <atomic>

Gpu g_gpu;

// Shaders compiled ahead on a background thread, so the first frame that uses an effect does not stall for the
// 10-20 ms a compile takes. Keyed like the cache: "file:entry".
namespace {
std::mutex g_preMu;
std::unordered_map<std::string, ComPtr<ID3DBlob>> g_pre;
std::atomic<int> g_preGen{0};
std::thread g_preThread;
ComPtr<ID3DBlob> TakePre(const std::string& key) {
    std::lock_guard<std::mutex> l(g_preMu);
    auto it = g_pre.find(key);
    if (it == g_pre.end()) return nullptr;
    ComPtr<ID3DBlob> blob = std::move(it->second);
    g_pre.erase(it);   // free compiled bytecode once the GPU object is created
    return blob;
}
void StopPrecompile() {
    ++g_preGen;
    if (g_preThread.joinable()) g_preThread.join();
    std::lock_guard<std::mutex> l(g_preMu);
    g_pre.clear();
}
}

void Gpu::Precompile() {
    StopPrecompile();
    int gen = ++g_preGen;
    std::wstring dir = shaderDir;
    g_preThread = std::thread([this, gen, dir] {
        namespace fs = std::filesystem;
        double t0 = NowSeconds();
        int n = 0;
        // entry points follow a naming rule: VS, PS, CS, or those with a suffix (PS_Composite, CS_Rain, ...)
        std::regex decl(R"((?:^|\n)[ \t]*(?:\[[^\]]*\][ \t]*)?[\w<>]+[ \t]+((?:VS|PS|CS)(?:_\w+)?)[ \t]*\()");
        std::error_code ec;
        for (auto& f : fs::directory_iterator(dir, ec)) {
            if (g_preGen != gen) return;
            if (f.path().extension() != L".hlsl") continue;
            std::ifstream in(f.path(), std::ios::binary);
            std::string src((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            std::string file = Narrow(f.path().filename().wstring());
            for (std::sregex_iterator it(src.begin(), src.end(), decl), end; it != end; ++it) {
                if (g_preGen != gen) return;   // shaders changed again: a newer pass takes over
                std::string entry = (*it)[1];
                const char* profile = entry[0] == 'V' ? "vs_5_0" : entry[0] == 'P' ? "ps_5_0" : "cs_5_0";
                auto blob = Compile(file.c_str(), entry.c_str(), profile);
                if (!blob) continue;
                std::lock_guard<std::mutex> l(g_preMu);
                if (g_preGen != gen) return;   // check generation under lock so stale blobs never slip in
                g_pre[file + ":" + entry] = blob;
                n++;
            }
        }
        LOG("shaders: %d compiled ahead in %.2f s", n, NowSeconds() - t0);
    });
}

void Gpu::Shutdown() {
    StopPrecompile();
    cache_.clear();
    linearClamp.Reset(); linearWrap.Reset(); pointClamp.Reset();
    blendPremul.Reset(); blendAdd.Reset(); blendMax.Reset(); blendOpaque.Reset();
    raster.Reset();
    dcomp.Reset(); ctx.Reset(); device.Reset(); adapter.Reset(); factory.Reset();
}

static std::wstring FindShaderDir() {
    namespace fs = std::filesystem;
    // OVERCAST_SHADERS=<dir>: test runs try shader edits in a copy, without the running overlay reloading them
    wchar_t env[MAX_PATH];
    DWORD en = GetEnvironmentVariableW(L"OVERCAST_SHADERS", env, MAX_PATH);
    if (en > 0 && en < MAX_PATH && fs::exists(env)) return env;
    // Prefer the source tree so shaders can be edited live while the app runs.
    std::wstring src = Widen(OVERCAST_SOURCE_DIR) + L"\\shaders";
    if (fs::exists(src)) return src;
    return ExeDir() + L"\\shaders";
}

static uint64_t ShaderStamp(const std::wstring& dir) {
    namespace fs = std::filesystem;
    uint64_t h = 0;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(dir, ec)) {
        auto t = fs::last_write_time(e.path(), ec).time_since_epoch().count();
        h = h * 1315423911ull + (uint64_t)t;
    }
    return h;
}

bool Gpu::Init() {
    HR_CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIFactory6> f6;
    factory.As(&f6);
    if (f6) f6->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
    if (!adapter) {
        ComPtr<IDXGIFactory1> f1; factory.As(&f1);
        f1->EnumAdapters1(0, &adapter);
    }
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_DRIVER_TYPE drv = adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE;
#ifdef _DEBUG
    HRESULT dhr = D3D11CreateDevice(adapter.Get(), drv, nullptr, flags | D3D11_CREATE_DEVICE_DEBUG, levels, 2,
                                    D3D11_SDK_VERSION, &device, nullptr, &ctx);
    if (FAILED(dhr))
#endif
    HR_CHECK(D3D11CreateDevice(adapter.Get(), drv, nullptr, flags, levels, 2,
                               D3D11_SDK_VERSION, &device, nullptr, &ctx));
    ComPtr<IDXGIDevice> dxgiDev;
    device.As(&dxgiDev);
    HR_CHECK(DCompositionCreateDevice(dxgiDev.Get(), IID_PPV_ARGS(&dcomp)));

    auto sampler = [&](D3D11_FILTER f, D3D11_TEXTURE_ADDRESS_MODE m, ComPtr<ID3D11SamplerState>& out) {
        D3D11_SAMPLER_DESC d{};
        d.Filter = f; d.AddressU = d.AddressV = d.AddressW = m;
        d.MaxLOD = D3D11_FLOAT32_MAX; d.MaxAnisotropy = 1;
        device->CreateSamplerState(&d, &out);
    };
    sampler(D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, linearClamp);
    sampler(D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_WRAP, linearWrap);
    sampler(D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, pointClamp);

    auto blend = [&](D3D11_BLEND src, D3D11_BLEND dst, D3D11_BLEND_OP op, D3D11_BLEND srcA, D3D11_BLEND dstA, bool enable, ComPtr<ID3D11BlendState>& out) {
        D3D11_BLEND_DESC d{};
        auto& r = d.RenderTarget[0];
        r.BlendEnable = enable;
        r.SrcBlend = src; r.DestBlend = dst; r.BlendOp = op;
        r.SrcBlendAlpha = srcA; r.DestBlendAlpha = dstA; r.BlendOpAlpha = op;
        r.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        device->CreateBlendState(&d, &out);
    };
    blend(D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, true, blendPremul);
    blend(D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ONE, true, blendAdd);
    blend(D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_MAX, D3D11_BLEND_ONE, D3D11_BLEND_ONE, true, blendMax);
    blend(D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, false, blendOpaque);

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
    device->CreateRasterizerState(&rd, &raster);

    shaderDir = FindShaderDir();
    lastStamp_ = ShaderStamp(shaderDir);
    LOG("shaders from %s", Narrow(shaderDir).c_str());
    Precompile();
    return true;
}

void Gpu::CheckShaderReload() {
    double now = NowSeconds();
    if (now - lastCheck_ < 0.5) return;
    lastCheck_ = now;
    uint64_t s = ShaderStamp(shaderDir);
    if (s != lastStamp_) {
        lastStamp_ = s;
        cache_.clear();
        shaderGeneration++;
        LOG("shaders changed, reloading");
        Precompile();
    }
}

static const char* kFallback =
    "float4 VS(uint id : SV_VertexID) : SV_Position { return float4(0, 0, 0, 0); }\n"
    "float4 PS() : SV_Target { return 0; }\n"
    "[numthreads(1,1,1)] void CS() {}\n";

static ComPtr<ID3DBlob> CompileFallback(const char* entry, const char* profile) {
    ComPtr<ID3DBlob> code, err;
    D3DCompile(kFallback, strlen(kFallback), "fallback", nullptr, nullptr, entry, profile, 0, 0, &code, &err);
    return code;
}

ComPtr<ID3DBlob> Gpu::Compile(const char* file, const char* entry, const char* profile) {
    std::wstring path = shaderDir + L"\\" + Widen(file);
    ComPtr<ID3DBlob> code, err;
    UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
    HRESULT hr = D3DCompileFromFile(path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, profile, flags, 0, &code, &err);
    if (FAILED(hr)) {
        LOG("shader %s:%s failed: %s", file, entry, err ? (const char*)err->GetBufferPointer() : "file not found");
        return nullptr;
    }
    return code;
}

ID3D11VertexShader* Gpu::VS(const char* file, const char* entry) {
    auto& e = cache_[{file, entry, 'V'}];
    if (!e.obj && !e.failed) {
        std::string key = std::string(file) + ":" + entry;
        auto blob = TakePre(key);
        if (!blob) { double t0 = NowSeconds(); blob = Compile(file, entry, "vs_5_0"); LOG("shader %s compiled during a frame (%.1f ms)", key.c_str(), (NowSeconds() - t0) * 1000); }
        if (!blob) blob = CompileFallback("VS", "vs_5_0");
        ComPtr<ID3D11VertexShader> s;
        if (blob && SUCCEEDED(device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &s))) e.obj = s;
        else e.failed = true;
    }
    return (ID3D11VertexShader*)e.obj.Get();
}

ID3D11PixelShader* Gpu::PS(const char* file, const char* entry) {
    auto& e = cache_[{file, entry, 'P'}];
    if (!e.obj && !e.failed) {
        std::string key = std::string(file) + ":" + entry;
        auto blob = TakePre(key);
        if (!blob) { double t0 = NowSeconds(); blob = Compile(file, entry, "ps_5_0"); LOG("shader %s compiled during a frame (%.1f ms)", key.c_str(), (NowSeconds() - t0) * 1000); }
        if (!blob) blob = CompileFallback("PS", "ps_5_0");
        ComPtr<ID3D11PixelShader> s;
        if (blob && SUCCEEDED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &s))) e.obj = s;
        else e.failed = true;
    }
    return (ID3D11PixelShader*)e.obj.Get();
}

ID3D11ComputeShader* Gpu::CS(const char* file, const char* entry) {
    auto& e = cache_[{file, entry, 'C'}];
    if (!e.obj && !e.failed) {
        std::string key = std::string(file) + ":" + entry;
        auto blob = TakePre(key);
        if (!blob) { double t0 = NowSeconds(); blob = Compile(file, entry, "cs_5_0"); LOG("shader %s compiled during a frame (%.1f ms)", key.c_str(), (NowSeconds() - t0) * 1000); }
        if (!blob) blob = CompileFallback("CS", "cs_5_0");
        ComPtr<ID3D11ComputeShader> s;
        if (blob && SUCCEEDED(device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &s))) e.obj = s;
        else e.failed = true;
    }
    return (ID3D11ComputeShader*)e.obj.Get();
}

bool MakeTexture(DXGI_FORMAT fmt, UINT w, UINT h, UINT bind, ComPtr<ID3D11Texture2D>& tex,
                 ComPtr<ID3D11ShaderResourceView>* srv, ComPtr<ID3D11UnorderedAccessView>* uav,
                 ComPtr<ID3D11RenderTargetView>* rtv, UINT mips, UINT misc) {
    tex.Reset();
    if (srv) srv->Reset();
    if (uav) uav->Reset();
    if (rtv) rtv->Reset();
    if (w == 0 || h == 0) return false;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w; d.Height = h; d.MipLevels = mips; d.ArraySize = 1; d.Format = fmt;
    d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = bind; d.MiscFlags = misc;
    HR_CHECK(g_gpu.device->CreateTexture2D(&d, nullptr, &tex));
    if (srv) HR_CHECK(g_gpu.device->CreateShaderResourceView(tex.Get(), nullptr, &(*srv)));
    if (uav) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = fmt; u.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        HR_CHECK(g_gpu.device->CreateUnorderedAccessView(tex.Get(), &u, &(*uav)));
    }
    if (rtv) {
        D3D11_RENDER_TARGET_VIEW_DESC r{};
        r.Format = fmt; r.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        HR_CHECK(g_gpu.device->CreateRenderTargetView(tex.Get(), &r, &(*rtv)));
    }
    return true;
}

bool MakeStructured(UINT stride, UINT count, bool uav, ComPtr<ID3D11Buffer>& buf,
                    ComPtr<ID3D11ShaderResourceView>* srv, ComPtr<ID3D11UnorderedAccessView>* uavOut,
                    const void* init, bool dynamic) {
    buf.Reset();
    if (srv) srv->Reset();
    if (uavOut) uavOut->Reset();
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = stride * count; d.StructureByteStride = stride;
    d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
    d.Usage = dynamic ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT;
    d.CPUAccessFlags = dynamic ? D3D11_CPU_ACCESS_WRITE : 0;
    D3D11_SUBRESOURCE_DATA sd{init};
    HR_CHECK(g_gpu.device->CreateBuffer(&d, init ? &sd : nullptr, &buf));
    if (srv) HR_CHECK(g_gpu.device->CreateShaderResourceView(buf.Get(), nullptr, &(*srv)));
    if (uavOut) HR_CHECK(g_gpu.device->CreateUnorderedAccessView(buf.Get(), nullptr, &(*uavOut)));
    return true;
}

bool MakeConstant(UINT size, ComPtr<ID3D11Buffer>& buf) {
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = (size + 15) & ~15u; d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    d.Usage = D3D11_USAGE_DYNAMIC; d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    HR_CHECK(g_gpu.device->CreateBuffer(&d, nullptr, &buf));
    return true;
}

void Upload(ID3D11Buffer* buf, const void* data, size_t size) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(g_gpu.ctx->Map(buf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, data, size);
        g_gpu.ctx->Unmap(buf, 0);
    }
}
