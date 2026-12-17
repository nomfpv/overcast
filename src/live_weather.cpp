#include "live_weather.h"
#include "common.h"
#include <winhttp.h>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace liveweather {
namespace {

struct LiveData {
    bool valid = false;
    std::string resolvedCity;
    float tempC = 12.0f;
    float rainMm = 0.0f;
    float snowCm = 0.0f;
    float cloudPct = 0.0f;
    float windKmh = 0.0f;
    int wmo = 0;
    bool isDay = true;
    double fetchedAt = 0;
};

std::mutex g_mu;
std::condition_variable g_cv;
std::thread g_thread;
std::atomic<bool> g_stop{false};

bool g_enabled = false;
std::string g_city;
bool g_forceRefresh = false;
std::string g_status = "Off.";
LiveData g_data;
std::mutex g_reqMu;
HINTERNET g_activeReq = nullptr;   // the request in flight: Stop closes it, which aborts a blocking send or read at once
int g_failures = 0;                // failed fetches in a row: the retry backs off 15 s, 30 s, 1 min, 5 min, 15 min

// Cached geocoding result so we don't re-geocode the same city every 15 minutes
std::string g_geoCity;
double g_geoLat = 0, g_geoLon = 0;
std::string g_geoName;
bool g_geoValid = false;

std::string UrlEncode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
        else if (c == ' ') o += "%20";
        else { o += '%'; o += hex[c >> 4]; o += hex[c & 15]; }
    }
    return o;
}

bool HttpGet(const wchar_t* host, const std::wstring& path, std::string& body) {
    body.clear();
    HINTERNET ses = WinHttpOpen(L"overcast/1.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) return false;
    WinHttpSetTimeouts(ses, 4000, 4000, 4000, 6000);
    HINTERNET con = WinHttpConnect(ses, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!con) { WinHttpCloseHandle(ses); return false; }
    HINTERNET req = WinHttpOpenRequest(con, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    {
        std::lock_guard l(g_reqMu);
        if (g_stop.load()) { if (req) WinHttpCloseHandle(req); req = nullptr; }
        g_activeReq = req;
    }
    bool ok = false;
    if (req && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(req, nullptr)) {
        DWORD status = 0, ssz = sizeof status;
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &ssz, WINHTTP_NO_HEADER_INDEX);
        if (status == 200) {
            char buf[4096];
            DWORD avail = 0;
            while (WinHttpQueryDataAvailable(req, &avail) && avail > 0 && body.size() < 262144) {
                DWORD chunk = std::min<DWORD>(avail, sizeof buf);
                DWORD got = 0;
                if (!WinHttpReadData(req, buf, chunk, &got) || got == 0) break;
                body.append(buf, got);
            }
            ok = !body.empty();
        }
    }
    {
        std::lock_guard l(g_reqMu);
        if (req && g_activeReq == req) WinHttpCloseHandle(req);   // otherwise Stop has closed it already
        g_activeReq = nullptr;
    }
    WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    return ok;
}

// Minimal JSON field extractors (for flat Open-Meteo payloads)
bool JsonDouble(const std::string& json, const char* key, size_t from, double& out) {
    std::string needle = std::string("\"") + key + "\":";
    size_t p = json.find(needle, from);
    if (p == std::string::npos) return false;
    p += needle.size();
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t')) p++;
    char* end = nullptr;
    double v = strtod(json.c_str() + p, &end);
    if (end == json.c_str() + p || !std::isfinite(v)) return false;
    out = v;
    return true;
}

bool JsonString(const std::string& json, const char* key, size_t from, std::string& out) {
    std::string needle = std::string("\"") + key + "\":\"";
    size_t p = json.find(needle, from);
    if (p == std::string::npos) return false;
    p += needle.size();
    std::string r;
    while (p < json.size() && json[p] != '"') {
        if (json[p] == '\\' && p + 1 < json.size()) { p++; r += json[p++]; }
        else r += json[p++];
    }
    out = std::move(r);
    return !out.empty();
}

const char* WmoDescription(int code) {
    if (code == 0) return "clear";
    if (code <= 2) return "partly cloudy";
    if (code == 3) return "overcast";
    if (code == 45 || code == 48) return "fog";
    if (code >= 51 && code <= 57) return "drizzle";
    if (code >= 61 && code <= 65) return "rain";
    if (code == 66 || code == 67) return "freezing rain";
    if (code >= 71 && code <= 77) return "snow";
    if (code >= 80 && code <= 82) return "rain showers";
    if (code == 85 || code == 86) return "snow showers";
    if (code == 95) return "thunderstorm";
    if (code == 96 || code == 99) return "thunderstorm with hail";
    return "cloudy";
}

bool FetchOnce(const std::string& city) {
    if (city.empty()) {
        std::lock_guard lk(g_mu);
        g_status = "Enter a city name to fetch live weather.";
        g_data.valid = false;
        return false;
    }
    bool needGeo = false;
    double lat = 0, lon = 0;
    std::string resolved;
    {
        std::lock_guard lk(g_mu);
        if (!g_geoValid || g_geoCity != city) needGeo = true;
        else { lat = g_geoLat; lon = g_geoLon; resolved = g_geoName; }
        g_status = "Looking up " + city + "...";
    }
    if (needGeo) {
        std::string body;
        std::wstring path = L"/v1/search?name=" + Widen(UrlEncode(city)) + L"&count=1&language=en&format=json";
        if (!HttpGet(L"geocoding-api.open-meteo.com", path, body)) {
            std::lock_guard lk(g_mu);
            g_status = "Could not reach Open-Meteo geocoding.";
            return false;
        }
        size_t resPos = body.find("\"results\"");
        if (resPos == std::string::npos || !JsonDouble(body, "latitude", resPos, lat) || !JsonDouble(body, "longitude", resPos, lon)) {
            std::lock_guard lk(g_mu);
            g_status = "City not found: " + city;
            g_geoValid = false;
            g_data.valid = false;
            return false;
        }
        if (!JsonString(body, "name", resPos, resolved)) resolved = city;
        std::lock_guard lk(g_mu);
        g_geoCity = city; g_geoLat = lat; g_geoLon = lon; g_geoName = resolved; g_geoValid = true;
    }

    char qbuf[256];
    snprintf(qbuf, sizeof qbuf,
             "/v1/forecast?latitude=%.4f&longitude=%.4f&current=temperature_2m,precipitation,rain,snowfall,weather_code,cloud_cover,wind_speed_10m,is_day",
             lat, lon);
    std::string fbody;
    if (!HttpGet(L"api.open-meteo.com", Widen(qbuf), fbody)) {
        std::lock_guard lk(g_mu);
        g_status = "Could not reach Open-Meteo forecast.";
        return false;
    }
    // Skip `"current_units":{...}` and search inside `"current":{...}`
    size_t curPos = fbody.find("\"current\":{");
    if (curPos == std::string::npos) {
        std::lock_guard lk(g_mu);
        g_status = "Unexpected Open-Meteo response.";
        return false;
    }
    double temp = 12, rain = 0, snow = 0, wmo = 0, cloud = 0, wind = 0, isDay = 1;
    JsonDouble(fbody, "temperature_2m", curPos, temp);
    JsonDouble(fbody, "rain", curPos, rain);
    JsonDouble(fbody, "snowfall", curPos, snow);
    JsonDouble(fbody, "weather_code", curPos, wmo);
    JsonDouble(fbody, "cloud_cover", curPos, cloud);
    JsonDouble(fbody, "wind_speed_10m", curPos, wind);
    JsonDouble(fbody, "is_day", curPos, isDay);

    LiveData d;
    d.valid = true;
    d.resolvedCity = resolved;
    d.tempC = (float)temp;
    d.rainMm = (float)rain;
    d.snowCm = (float)snow;
    d.wmo = (int)std::lround(wmo);
    d.cloudPct = (float)cloud;
    d.windKmh = (float)wind;
    d.isDay = isDay > 0.5;
    d.fetchedAt = NowSeconds();

    char sbuf[160];
    snprintf(sbuf, sizeof sbuf, "%s: %.0f C, %s (wind %.0f km/h)", resolved.c_str(), d.tempC, WmoDescription(d.wmo), d.windKmh);
    LOG("live weather: %s (wmo=%d rain=%.2f snow=%.2f cloud=%.0f%%)", sbuf, d.wmo, d.rainMm, d.snowCm, d.cloudPct);
    std::lock_guard lk(g_mu);
    g_data = std::move(d);
    g_status = sbuf;
    return true;
}

void WorkerLoop() {
    constexpr double kIntervalSec = 15.0 * 60.0;
    double nextFetch = 0;
    std::string lastCity;
    while (!g_stop.load()) {
        bool enabled = false, force = false;
        std::string city;
        {
            std::unique_lock lk(g_mu);
            g_cv.wait_for(lk, std::chrono::seconds(2), [] { return g_stop.load() || g_forceRefresh; });
            if (g_stop.load()) break;
            enabled = g_enabled;
            city = g_city;
            force = g_forceRefresh;
            g_forceRefresh = false;
        }
        if (!enabled) { lastCity.clear(); nextFetch = 0; continue; }
        double now = NowSeconds();
        if (force || city != lastCity || now >= nextFetch) {
            if (city != lastCity) g_failures = 0;
            lastCity = city;
            if (FetchOnce(city) || city.empty()) { g_failures = 0; nextFetch = now + kIntervalSec; }
            else {
                static const double backoff[] = {15, 30, 60, 300, 900};
                nextFetch = now + backoff[std::min(g_failures, 4)];
                g_failures++;
            }
        }
    }
}

} // namespace

void Start() {
    if (g_thread.joinable()) return;
    g_stop = false;
    g_thread = std::thread(WorkerLoop);
}

void Stop() {
    g_stop = true;
    {
        std::lock_guard l(g_reqMu);
        if (g_activeReq) { WinHttpCloseHandle(g_activeReq); g_activeReq = nullptr; }
    }
    g_cv.notify_all();
    if (g_thread.joinable()) g_thread.join();
}

void RefreshNow() {
    std::lock_guard lk(g_mu);
    g_forceRefresh = true;
    g_cv.notify_all();
}

std::string Status() {
    std::lock_guard lk(g_mu);
    return g_status;
}

void Apply(const Settings& user, Settings& run) {
    LiveData d;
    bool has = false;
    {
        std::lock_guard lk(g_mu);
        bool changed = (g_enabled != user.liveWeather) || (g_city != user.liveCity);
        g_enabled = user.liveWeather;
        g_city = user.liveCity;
        if (!g_enabled) g_status = "Off.";
        if (changed && g_enabled) { g_forceRefresh = true; g_cv.notify_all(); }
        if (g_enabled && g_data.valid) { d = g_data; has = true; }
    }
    if (!has) return;

    // Reset weather channels to neutral baseline, then map live WMO conditions cleanly
    run.rain = 0; run.snow = 0; run.hail = 0; run.storm = 0; run.stormClouds = 0;
    run.glass = 0; run.mist = 0.05f; run.fog = 0.05f; run.haze = 0; run.groundFog = 0;
    run.sun = 0; run.reflect = 0.1f; run.leaves = 0; run.aurora = 0;

    const float cloudK = Clamp01(d.cloudPct / 100.0f);
    const float windK = Clamp01(d.windKmh / 55.0f);
    run.wind = windK * 0.85f;
    run.gusts = Clamp01(0.15f + windK * 0.8f);
    run.stormClouds = cloudK > 0.55f ? (cloudK - 0.55f) * 1.4f : 0.0f;
    run.darkness = Clamp01((d.isDay ? 0.04f : 0.28f) + cloudK * 0.24f);
    run.vignette = Clamp01(0.15f + cloudK * 0.25f + (d.isDay ? 0.0f : 0.15f));

    int c = d.wmo;
    if (c == 0 || c == 1) {
        if (d.isDay) { run.sun = c == 0 ? 0.65f : 0.35f; run.sunHeight = 0.55f; }
    } else if (c == 45 || c == 48) {
        run.groundFog = 0.78f; run.haze = 0.55f; run.fog = 0.42f; run.mist = 0.3f;
    } else if (c >= 51 && c <= 57) {
        run.rain = 0.18f + Clamp01(d.rainMm * 0.3f) * 0.25f;
        run.glass = 0.38f; run.mist = 0.22f; run.reflect = 0.32f;
    } else if ((c >= 61 && c <= 67) || (c >= 80 && c <= 82)) {
        float heavy = (c == 65 || c == 82) ? 0.9f : (c == 63 || c == 81) ? 0.6f : 0.35f;
        run.rain = Clamp01(std::max(heavy, d.rainMm / 6.0f));
        run.glass = Clamp01(0.45f + run.rain * 0.45f);
        run.mist = 0.25f + run.rain * 0.2f;
        run.reflect = 0.4f + run.rain * 0.35f;
        run.stormClouds = std::max(run.stormClouds, 0.45f + run.rain * 0.4f);
    } else if ((c >= 71 && c <= 77) || c == 85 || c == 86) {
        float heavy = (c == 75 || c == 86) ? 0.92f : (c == 73 || c == 85) ? 0.62f : 0.38f;
        run.snow = Clamp01(std::max(heavy, d.snowCm / 2.0f));
        run.fog = 0.22f + run.snow * 0.15f;
        run.haze = 0.15f + run.snow * 0.25f;
        run.reflect = 0.0f;
    } else if (c >= 95) {
        run.rain = 0.85f; run.glass = 0.78f; run.storm = 0.82f; run.stormClouds = 0.92f;
        run.reflect = 0.72f; run.darkness = std::max(run.darkness, 0.38f);
        if (c == 96 || c == 99) run.hail = 0.68f;
    }
}

} // namespace liveweather
