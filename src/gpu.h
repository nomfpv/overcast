#pragma once
#include "common.h"
#include <unordered_map>

// One D3D11 device shared by every overlay, plus shader loading with hot reload.
struct Gpu {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDCompositionDevice> dcomp;

    ComPtr<ID3D11SamplerState> linearClamp, linearWrap, pointClamp;
    ComPtr<ID3D11BlendState> blendPremul, blendAdd, blendMax, blendOpaque;
    ComPtr<ID3D11RasterizerState> raster;

    bool Init();
    void Shutdown();
    void CheckShaderReload(); // call once per frame; cheap
    void Precompile();        // compile every shader on a background thread (first use then costs nothing)

    ID3D11VertexShader* VS(const char* file, const char* entry);
    ID3D11PixelShader* PS(const char* file, const char* entry);
    ID3D11ComputeShader* CS(const char* file, const char* entry);

    std::wstring shaderDir;
    int shaderGeneration = 0;
private:
    struct Entry { ComPtr<ID3D11DeviceChild> obj; bool failed = false; };
    struct PtrKey {
        const char* file;
        const char* entry;
        char kind;
        bool operator==(const PtrKey& o) const {
            return kind == o.kind && (file == o.file || strcmp(file, o.file) == 0) && (entry == o.entry || strcmp(entry, o.entry) == 0);
        }
    };
    struct PtrHash {
        size_t operator()(const PtrKey& k) const {
            size_t h = (size_t)k.kind * 1315423911ull;
            for (const char* p = k.file; *p; ++p) h = h * 131 + (unsigned char)*p;
            h ^= 0x9e3779b97f4a7c15ull;
            for (const char* p = k.entry; *p; ++p) h = h * 131 + (unsigned char)*p;
            return h;
        }
    };
    std::unordered_map<PtrKey, Entry, PtrHash> cache_;
    ComPtr<ID3DBlob> Compile(const char* file, const char* entry, const char* profile);
    uint64_t lastStamp_ = 0;
    double lastCheck_ = 0;
};

extern Gpu g_gpu;

// helpers
bool MakeTexture(DXGI_FORMAT fmt, UINT w, UINT h, UINT bind, ComPtr<ID3D11Texture2D>& tex,
                 ComPtr<ID3D11ShaderResourceView>* srv, ComPtr<ID3D11UnorderedAccessView>* uav,
                 ComPtr<ID3D11RenderTargetView>* rtv, UINT mips = 1, UINT miscFlags = 0);
bool MakeStructured(UINT stride, UINT count, bool uav, ComPtr<ID3D11Buffer>& buf,
                    ComPtr<ID3D11ShaderResourceView>* srv, ComPtr<ID3D11UnorderedAccessView>* uavOut,
                    const void* init = nullptr, bool dynamic = false);
bool MakeConstant(UINT size, ComPtr<ID3D11Buffer>& buf);
void Upload(ID3D11Buffer* buf, const void* data, size_t size);
