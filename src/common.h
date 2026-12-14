#pragma once
#include <windows.h>
#include <wrl/client.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <dcomp.h>
#include <cstdint>
#include <cmath>
#include <string>
#include <vector>
#include <memory>
#include <algorithm>

using Microsoft::WRL::ComPtr;

void LogLine(const char* fmt, ...);
#define LOG(...) LogLine(__VA_ARGS__)
#define HR_CHECK(expr) do { HRESULT _hr = (expr); if (FAILED(_hr)) { LOG("%s failed: 0x%08X (%s:%d)", #expr, (unsigned)_hr, __FILE__, __LINE__); return false; } } while (0)

struct float2 { float x = 0, y = 0; };
struct float4 { float x = 0, y = 0, z = 0, w = 0; };

inline float Clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
inline float Lerp(float a, float b, float t) { return a + (b - a) * t; }
inline float Approach(float cur, float target, float rate, float dt) { return target + (cur - target) * std::exp(-rate * dt); }

// Small, fast, deterministic RNG (xorshift)
struct Rng {
    uint32_t s = 0x9E3779B9u;
    uint32_t Next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    float F() { return (Next() >> 8) * (1.0f / 16777216.0f); }
    float Range(float a, float b) { return a + (b - a) * F(); }
};

double NowSeconds();
void ProfLap(int slot, double ms);   // frame timing (see main.cpp)
std::wstring ExeDir();
std::wstring AppDataDir(); // %APPDATA%\overcast, created on demand
std::string Narrow(const std::wstring& w);
std::wstring Widen(const std::string& s);
