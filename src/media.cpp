#include "media.h"
#include "common.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>
#include <thread>
#include <mutex>
#include <atomic>

using namespace winrt;
using namespace winrt::Windows::Media::Control;
using namespace winrt::Windows::Storage::Streams;

namespace media {
namespace {
std::mutex g_mu;
NowPlaying g_np;
std::atomic<bool> g_run{false};
std::thread g_thread;

uint32_t Hash(const std::wstring& s) {
    uint32_t h = 2166136261u;
    for (wchar_t c : s) { h ^= (uint32_t)c; h *= 16777619u; }
    return h;
}

void Poll(GlobalSystemMediaTransportControlsSessionManager& mgr, std::wstring& lastKey, std::wstring& lastArtKey) {
    auto session = mgr.GetCurrentSession();
    NowPlaying np;
    {
        std::lock_guard<std::mutex> l(g_mu);
        np = g_np;
    }
    if (!session) {
        np.valid = false;
        np.playing = false;
        std::lock_guard<std::mutex> l(g_mu);
        g_np = np;
        return;
    }
    auto props = session.TryGetMediaPropertiesAsync().get();
    auto info = session.GetPlaybackInfo();
    auto tl = session.GetTimelineProperties();
    double now = NowSeconds();
    np.valid = true;
    np.title = props.Title().c_str();
    np.artist = props.Artist().c_str();
    if (np.artist.empty()) np.artist = props.AlbumArtist().c_str();
    np.album = props.AlbumTitle().c_str();
    np.app = session.SourceAppUserModelId().c_str();
    bool wasPlaying = np.playing;
    np.playing = info.PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
    double rate = 1;
    if (auto r = info.PlaybackRate()) rate = r.Value();
    if (!(rate > 0.05 && rate < 8)) rate = 1;
    double end = std::chrono::duration<double>(tl.EndTime() - tl.StartTime()).count();
    if (end > 1) np.duration = end;
    // The timeline is a snapshot taken at LastUpdatedTime; extrapolate to now while playing.
    double pos = std::chrono::duration<double>(tl.Position()).count();
    auto updated = tl.LastUpdatedTime();
    auto nowClock = winrt::clock::now();
    double age = std::chrono::duration<double>(nowClock - updated).count();
    if (age < 0 || age > 3600) age = 0;
    double stamp = std::chrono::duration<double>(updated.time_since_epoch()).count();
    std::wstring key = np.artist + L"|" + np.title;
    if (key != lastKey) {
        lastKey = key;
        np.trackId = Hash(key);
        np.duration = end > 1 ? end : 0;
        np.position = pos + (np.playing && stamp > np.lastTimelineUpdate ? age * rate : 0);
        np.positionAt = now;
        np.rate = rate;
        np.reports = stamp > np.lastTimelineUpdate ? 1 : 0;
        np.reportAt = np.reports ? now - age : 0;
        np.seeks = 0;
        np.lastTimelineUpdate = stamp;
    } else if (stamp > np.lastTimelineUpdate) {
        // fresh report (an older stamp than the last one is a stale echo and is ignored)
        double fresh = pos + (np.playing ? age * rate : 0);
        if (np.reports > 0 && wasPlaying && np.playing && std::abs(fresh - np.Position(now)) > 0.25) {
            np.seeks++;
            LOG("media: position report %.1f s, expected %.1f s", fresh, np.Position(now));
        }
        np.lastTimelineUpdate = stamp;
        np.position = fresh;
        np.positionAt = now;
        np.rate = rate;
        np.reports++;
        np.reportAt = now - age;
    } else if (!np.playing) {
        np.position = pos;
        np.positionAt = now;
    } else if (!wasPlaying || rate != np.rate) {
        // resumed or changed speed without a new report: re-anchor so the extrapolation starts here
        np.position = wasPlaying ? np.Position(now) : pos;
        np.positionAt = now;
        np.rate = rate;
    }
    // cover art, re-read when the track changes
    std::wstring artKey = key + L"|" + np.album;
    if (artKey != lastArtKey) {
        lastArtKey = artKey;
        np.art.clear();
        try {
            if (auto thumb = props.Thumbnail()) {
                auto stream = thumb.OpenReadAsync().get();
                uint32_t size = (uint32_t)stream.Size();
                if (size > 0 && size < 20 * 1024 * 1024) {
                    Buffer buf(size);
                    auto read = stream.ReadAsync(buf, size, InputStreamOptions::None).get();
                    np.art.assign(read.data(), read.data() + read.Length());
                }
            }
        } catch (...) {}
        np.artId = Hash(artKey) ^ (uint32_t)np.art.size();
    }
    std::lock_guard<std::mutex> l(g_mu);
    g_np = np;
}
}

void Start() {
    if (g_run) return;
    g_run = true;
    g_thread = std::thread([] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        GlobalSystemMediaTransportControlsSessionManager mgr{nullptr};
        std::wstring lastKey, lastArtKey;
        while (g_run) {
            try {
                if (!mgr) mgr = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
                Poll(mgr, lastKey, lastArtKey);
            } catch (...) {
                mgr = nullptr;   // the session service restarted; reconnect next time
            }
            for (int i = 0; i < 2 && g_run; i++) Sleep(50);   // every 100 ms: seeks show up fast
        }
        winrt::uninit_apartment();
    });
}

NowPlaying Snapshot() {
    // test hook: OVERCAST_FAKE="artist|title|duration|startPosition" pretends a track is playing
    static NowPlaying fake; static bool init = false, on = false;
    if (!init) {
        init = true;
        wchar_t buf[512];
        if (GetEnvironmentVariableW(L"OVERCAST_FAKE", buf, 512)) {
            std::wstring v = buf; std::vector<std::wstring> f; size_t a = 0, b;
            while ((b = v.find(L'|', a)) != std::wstring::npos) { f.push_back(v.substr(a, b - a)); a = b + 1; }
            f.push_back(v.substr(a));
            if (f.size() >= 4) {
                fake.artist = f[0]; fake.title = f[1]; fake.duration = _wtof(f[2].c_str()); fake.position = _wtof(f[3].c_str());
                fake.playing = true; fake.valid = true; fake.trackId = 7777; fake.positionAt = NowSeconds(); on = true;
            }
        }
    }
    if (on) return fake;
    std::lock_guard<std::mutex> l(g_mu);
    return g_np;
}

void Stop() {
    g_run = false;
    if (g_thread.joinable()) g_thread.join();
}
}
