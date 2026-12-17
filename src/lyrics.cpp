#include "lyrics.h"
#include "common.h"
#include "media.h"
#include <winsock2.h>   // only for SOCKADDR_STORAGE, which winhttp.h needs for WINHTTP_CONNECTION_INFO
#include <winhttp.h>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <functional>
#include <map>
#include <set>
#include <regex>
#include <sstream>
#include <fstream>
#include <ctime>
#include <cwctype>
#include "json/json.hpp"
#include "miniz/miniz.h"

using json = nlohmann::json;

namespace lyrics {
namespace {

// ---------------------------------------------------------------- http

// One WinHTTP session for every request: it keeps TLS connections alive between requests and songs (the
// handshake to far-away servers costs more than the request itself), speaks HTTP/2 and gzip (LRCLIB search
// answers are ~500 KB of JSON uncompressed). Genius sits behind Cloudflare, which turns away anything that does
// not introduce itself as a browser, so it gets a second session with a browser User-Agent.
HINTERNET OpenSession(const wchar_t* ua) {
    HINTERNET h = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
    if (!h) h = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0);
    if (h) {
        DWORD v = WINHTTP_DECOMPRESSION_FLAG_ALL; WinHttpSetOption(h, WINHTTP_OPTION_DECOMPRESSION, &v, sizeof v);
        DWORD p = WINHTTP_PROTOCOL_FLAG_HTTP2; WinHttpSetOption(h, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &p, sizeof p);
        DWORD mc = 16; WinHttpSetOption(h, WINHTTP_OPTION_MAX_CONNS_PER_SERVER, &mc, sizeof mc);
    }
    return h;
}
const wchar_t* kBrowserUA = L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";
std::mutex g_sessMu;
HINTERNET g_sess = nullptr, g_browserSess = nullptr;
std::atomic<bool> g_shuttingDown{false};
// detached workers (fetches, provider queries, keep-warm touches) are counted so Stop can wait for them
// before it closes the sessions they use
std::mutex g_workMu;
std::condition_variable g_workCv;
int g_workers = 0;
struct WorkerRef {
    WorkerRef() { std::lock_guard<std::mutex> l(g_workMu); g_workers++; }
    ~WorkerRef() { std::lock_guard<std::mutex> l(g_workMu); if (--g_workers == 0) g_workCv.notify_all(); }
};
HINTERNET Session(bool browser = false) {
    std::lock_guard<std::mutex> l(g_sessMu);
    if (g_shuttingDown) return nullptr;
    if (browser) { if (!g_browserSess) g_browserSess = OpenSession(kBrowserUA); return g_browserSess; }
    if (!g_sess) g_sess = OpenSession(L"overcast/1.0");
    return g_sess;
}
void CloseSessions() {
    std::lock_guard<std::mutex> l(g_sessMu);
    if (g_sess) { WinHttpCloseHandle(g_sess); g_sess = nullptr; }
    if (g_browserSess) { WinHttpCloseHandle(g_browserSess); g_browserSess = nullptr; }
}

// when each host was last talked to (the keep-warm thread tops up connections that are about to go idle)
std::mutex g_hostMu;
std::map<std::wstring, double> g_hostUsed;

struct HttpOpt {
    int timeoutMs = 6000;
    const wchar_t* referer = nullptr;
    bool browser = false, head = false;
    double* retryAfter = nullptr;   // seconds the server asked us to back off after a 429, else 0
    DWORD* status = nullptr;
    int* localPort = nullptr;       // which socket served the request: same port = reused connection
    HINTERNET session = nullptr;    // own session (the idle probe needs connection pools of its own)
};

// requests that failed for reasons other than "not found" (offline, timeout, 429, server error): a search that saw
// any of these must not be saved as a miss for hours
std::atomic<int> g_httpFail{0};

std::string Http(const std::wstring& url, const HttpOpt& o) {
    if (o.retryAfter) *o.retryAfter = 0;
    if (o.status) *o.status = 0;
    URL_COMPONENTS uc{sizeof uc};
    wchar_t host[256], path[4096], extra[4096];
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 4096;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 4096;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return {};
    HINTERNET s = o.session ? o.session : Session(o.browser);
    if (!s) return {};
    std::wstring hostName(host, uc.dwHostNameLength);
    std::wstring full = std::wstring(path, uc.dwUrlPathLength) + std::wstring(extra, uc.dwExtraInfoLength);
    std::string body;
    HINTERNET c = WinHttpConnect(s, hostName.c_str(), uc.nPort, 0);
    if (!c) return {};
    HINTERNET r = WinHttpOpenRequest(c, o.head ? L"HEAD" : L"GET", full.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (r) {
        WinHttpSetTimeouts(r, o.timeoutMs, o.timeoutMs, o.timeoutMs, o.timeoutMs);
        std::wstring hdr = o.browser ? L"Accept: application/json, text/javascript, */*\r\nAccept-Language: en-US,en;q=0.9\r\n" : L"Accept: application/json\r\n";
        if (o.referer) hdr += std::wstring(L"Referer: ") + o.referer + L"\r\n";
        bool sent = WinHttpSendRequest(r, hdr.c_str(), (DWORD)-1, nullptr, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr);
        if (!sent && !o.head && !g_shuttingDown) g_httpFail++;
        if (sent) {
            { std::lock_guard<std::mutex> l(g_hostMu); g_hostUsed[hostName + (o.browser ? L"#b" : L"")] = NowSeconds(); }
            if (o.localPort) {
                WINHTTP_CONNECTION_INFO ci{}; DWORD cs = sizeof ci; ci.cbSize = sizeof ci;
                const unsigned char* a = (const unsigned char*)&ci.LocalAddress;   // family (2 bytes), then the port in network order
                *o.localPort = WinHttpQueryOption(r, WINHTTP_OPTION_CONNECTION_INFO, &ci, &cs) ? (a[2] << 8 | a[3]) : -1;
            }
            DWORD status = 0, sz = sizeof status;
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &sz, nullptr);
            if (o.status) *o.status = status;
            if (!o.head && (status == 429 || status >= 500)) g_httpFail++;
            if (status != 200 && !o.head && getenv("OVERCAST_LYRICS_DEBUG")) LOG("http %lu %s", status, Narrow(url).c_str());
            if (status == 429 && o.retryAfter) {
                wchar_t ra[64]; DWORD rs = sizeof ra;
                double wait = 10.0;
                if (WinHttpQueryHeaders(r, WINHTTP_QUERY_RETRY_AFTER, nullptr, ra, &rs, nullptr)) {
                    SYSTEMTIME st{};
                    if (iswdigit(ra[0])) wait = _wtof(ra);   // seconds
                    else if (WinHttpTimeToSystemTime(ra, &st)) {   // or an HTTP date
                        FILETIME ft, nowFt; SystemTimeToFileTime(&st, &ft); GetSystemTimeAsFileTime(&nowFt);
                        auto u = [](FILETIME f) { return ((unsigned long long)f.dwHighDateTime << 32) | f.dwLowDateTime; };
                        wait = ((double)u(ft) - (double)u(nowFt)) / 1e7;
                    }
                }
                *o.retryAfter = std::clamp(wait, 2.0, 300.0);
            }
            if (status == 200 && !o.head) {
                DWORD avail = 0;
                std::string chunk;
                while (WinHttpQueryDataAvailable(r, &avail) && avail) {
                    chunk.resize(avail);
                    DWORD got = 0;
                    if (!WinHttpReadData(r, chunk.data(), avail, &got) || !got) break;
                    body.append(chunk.data(), got);
                    if (body.size() > 8 * 1024 * 1024) break;
                }
            }
        }
        WinHttpCloseHandle(r);
    }
    WinHttpCloseHandle(c);
    return body;
}

std::string HttpGet(const std::wstring& url, int timeoutMs = 6000, const wchar_t* referer = nullptr, double* retryAfter = nullptr) {
    HttpOpt o; o.timeoutMs = timeoutMs; o.referer = referer; o.retryAfter = retryAfter;
    return Http(url, o);
}

std::wstring Enc(const std::wstring& v) {
    std::string u = Narrow(v), o;
    char buf[4];
    for (unsigned char c : u) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
        else { snprintf(buf, sizeof buf, "%%%02X", c); o += buf; }
    }
    return Widen(o);
}

json ParseJson(const std::string& s) {
    try { return json::parse(s); } catch (...) { return json(); }
}

std::wstring J(const json& j, const char* key) {
    if (!j.is_object() || !j.contains(key)) return {};
    if (j[key].is_string()) return Widen(j[key].get<std::string>());
    if (j[key].is_number_integer()) return std::to_wstring(j[key].get<long long>());
    return {};
}
double JN(const json& j, const char* key) {
    if (!j.is_object() || !j.contains(key)) return 0;
    if (j[key].is_number()) return j[key].get<double>();
    if (j[key].is_string()) return atof(j[key].get<std::string>().c_str());
    return 0;
}

// ---------------------------------------------------------------- text helpers

// Unicode-aware lowercase via Win32 invariant locale (CRT towlower only works on ASCII in the default "C" locale).
std::wstring Lower(const std::wstring& s) {
    if (s.empty()) return {};
    int n = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr, 0);
    if (n <= 0) return s;
    std::wstring o(n, 0);
    LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, s.c_str(), (int)s.size(), o.data(), n, nullptr, nullptr, 0);
    return o;
}

bool IsUniAlpha(wchar_t c) { WORD t = 0; return GetStringTypeW(CT_CTYPE1, &c, 1, &t) && (t & C1_ALPHA); }
bool IsUniAlnum(wchar_t c) { WORD t = 0; return GetStringTypeW(CT_CTYPE1, &c, 1, &t) && (t & (C1_ALPHA | C1_DIGIT)); }
bool IsUniSpace(wchar_t c) { WORD t = 0; return c == 0x3000 || (GetStringTypeW(CT_CTYPE1, &c, 1, &t) && (t & C1_SPACE)); }

std::wstring Trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n　"), b = s.find_last_not_of(L" \t\r\n　");
    return a == std::wstring::npos ? L"" : s.substr(a, b - a + 1);
}

std::wstring Collapse(const std::wstring& s) {
    std::wstring o;
    for (wchar_t c : s) { if (IsUniSpace(c)) { if (!o.empty() && o.back() != L' ') o += L' '; } else o += c; }
    return Trim(o);
}

std::wstring Clean(const std::wstring& s) {
    // Strip matched bracket pairs and trailing " - edition" suffixes, but never empty a title like "(Nice Dream)"
    static const std::wregex br(L"\\s*(?:\\([^)]*\\)|\\[[^\\]]*\\]|【[^】]*】|（[^）]*）)"), dash(L"\\s+[-–—]\\s+.*$");
    std::wstring c = Trim(std::regex_replace(std::regex_replace(s, br, L""), dash, L""));
    if (!c.empty()) return c;
    // Title was wrapped entirely in brackets: keep the inner words
    static const std::wregex outer(L"^[\\(\\[【（]+|[\\)\\]】）]+$");
    return Trim(std::regex_replace(s, outer, L""));
}

std::wstring MainArtist(const std::wstring& a) {
    // Split multi-artist credits without breaking "AC/DC", "Tyler, The Creator", etc.
    static const std::wregex sep(L"\\s*(?:feat\\.?|ft\\.?|featuring)\\s+|、|;|\\s+[x×]\\s+|\\s+with\\s+|\\s+和\\s+|\\s+/\\s+|\\s+&\\s+", std::regex::icase);
    std::wsmatch m;
    std::wstring cur = Trim(a);
    if (std::regex_search(cur, m, sep) && m.position(0) > 0) cur = Trim(cur.substr(0, m.position(0)));
    // Split on comma unless followed by "the " (e.g. "Tyler, The Creator")
    size_t comma = cur.find(L',');
    if (comma != std::wstring::npos && comma > 0) {
        std::wstring after = Lower(Trim(cur.substr(comma + 1)));
        if (after.rfind(L"the ", 0) != 0) cur = Trim(cur.substr(0, comma));
    }
    return cur;
}

bool IsCJK(wchar_t c) { return (c >= 0x3040 && c <= 0x30FF) || (c >= 0x3400 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF); }
bool IsHangul(wchar_t c) { return (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0x1100 && c <= 0x11FF) || (c >= 0x3130 && c <= 0x318F); }

// Lowercase, no accents, full-width folded to ASCII, ß -> ss, traditional Chinese folded to simplified, punctuation -> space.
// NormRaw keeps brackets and post-dash text intact (used for raw title containment and line keys).
std::wstring NormRaw(const std::wstring& s) {
    std::wstring c = Trim(s);
    if (c.empty()) return c;
    int n = FoldStringW(MAP_COMPOSITE | MAP_FOLDCZONE, c.c_str(), (int)c.size(), nullptr, 0);
    if (n > 0) { std::wstring f(n, 0); if (FoldStringW(MAP_COMPOSITE | MAP_FOLDCZONE, c.c_str(), (int)c.size(), f.data(), n) > 0) c = f; }
    if (std::any_of(c.begin(), c.end(), IsCJK)) {
        int m = LCMapStringEx(L"zh-CN", LCMAP_SIMPLIFIED_CHINESE, c.c_str(), (int)c.size(), nullptr, 0, nullptr, nullptr, 0);
        if (m > 0) { std::wstring f(m, 0); if (LCMapStringEx(L"zh-CN", LCMAP_SIMPLIFIED_CHINESE, c.c_str(), (int)c.size(), f.data(), m, nullptr, nullptr, 0) > 0) c = f; }
    }
    c = Lower(c);
    std::wstring o;
    o.reserve(c.size());
    for (wchar_t ch : c) {
        if ((ch >= 0x300 && ch <= 0x36F) || ch == 0xFEFF) continue;   // combining accents & BOM
        if (ch == L'ß') { o += L"ss"; continue; }
        if (ch == L'\'' || ch == L'’' || ch == L'ʼ' || ch == L'.') continue;   // "don't" == "dont", "fred again.." == "fred again"
        if (IsUniAlnum(ch) || ch > 0x2E7F) { o += ch; continue; }
        // Thai, Devanagari, Arabic ... vowel signs and marks belong to their word (not a word break)
        WORD t3 = 0;
        if (ch > 0x36F && GetStringTypeW(CT_CTYPE3, &ch, 1, &t3) && (t3 & (C3_NONSPACING | C3_VOWELMARK | C3_DIACRITIC))) { o += ch; continue; }
        if (!o.empty() && o.back() != L' ') o += L' ';
    }
    return Trim(o);
}

std::wstring Norm(const std::wstring& s) {
    std::wstring c = Clean(s);
    std::wstring n = NormRaw(c);
    return n.empty() ? NormRaw(s) : n;
}

std::vector<std::wstring> Split(const std::wstring& s) {
    std::vector<std::wstring> out;
    std::wstringstream ss(s);
    std::wstring w;
    while (ss >> w) out.push_back(w);
    return out;
}

// True when `needle` appears inside `hay` on token boundaries (space or string edges), so "in" never matches "into" or "winter".
bool ContainsTokenSeq(const std::wstring& hay, const std::wstring& needle) {
    if (needle.empty() || needle.size() > hay.size()) return false;
    size_t pos = 0;
    while ((pos = hay.find(needle, pos)) != std::wstring::npos) {
        bool leftOk = pos == 0 || hay[pos - 1] == L' ' || IsCJK(hay[pos]) || IsCJK(hay[pos - 1]);
        size_t end = pos + needle.size();
        bool rightOk = end == hay.size() || hay[end] == L' ' || IsCJK(hay[end - 1]) || IsCJK(hay[end]);
        if (leftOk && rightOk) return true;
        pos++;
    }
    return false;
}

// Similarity of two already normalised strings.
double SimN(const std::wstring& a, const std::wstring& b) {
    if (a.empty() || b.empty()) return 0;
    if (a == b) return 1.0;
    // CJK strings have no spaces: compare character bigrams (Dice coefficient) so partial matches work cleanly
    bool cjkA = std::any_of(a.begin(), a.end(), IsCJK), cjkB = std::any_of(b.begin(), b.end(), IsCJK);
    if (cjkA && cjkB && a.find(L' ') == std::wstring::npos && b.find(L' ') == std::wstring::npos) {
        if (a.find(b) != std::wstring::npos || b.find(a) != std::wstring::npos) {
            double ratio = (double)std::min(a.size(), b.size()) / (double)std::max(a.size(), b.size());
            return 0.55 + 0.40 * ratio;
        }
        if (a.size() < 2 || b.size() < 2) return 0;
        std::map<uint32_t, int> bg;
        for (size_t i = 0; i + 1 < a.size(); i++) bg[((uint32_t)a[i] << 16) | a[i + 1]]++;
        int inter = 0;
        for (size_t i = 0; i + 1 < b.size(); i++) {
            auto it = bg.find(((uint32_t)b[i] << 16) | b[i + 1]);
            if (it != bg.end() && it->second > 0) { inter++; it->second--; }
        }
        return 0.85 * (2.0 * inter) / (double)(a.size() + b.size() - 2);
    }
    if (ContainsTokenSeq(a, b) || ContainsTokenSeq(b, a)) {
        double ratio = (double)std::min(a.size(), b.size()) / (double)std::max(a.size(), b.size());
        return 0.55 + 0.35 * ratio;
    }
    auto A = Split(a), B = Split(b);
    std::set<std::wstring> as(A.begin(), A.end()), bs(B.begin(), B.end());
    int hit = 0;
    for (auto& x : bs) hit += as.count(x) ? 1 : 0;
    size_t uni = as.size() + bs.size() - hit;
    return uni ? 0.78 * hit / (double)uni : 0.0;
}
double Sim(const std::wstring& a, const std::wstring& b) { return SimN(Norm(a), Norm(b)); }

// Dominant writing system of a normalised string: 0 Latin, 1 Cyrillic, 2 CJK/Kana, 3 Hangul, 4 Arabic/Hebrew, 5 Other.
int ScriptClass(const std::wstring& n) {
    int c[6] = {};
    for (wchar_t ch : n) {
        if ((ch >= L'a' && ch <= L'z') || (ch >= 0xC0 && ch <= 0x24F)) c[0]++;
        else if (ch >= 0x400 && ch <= 0x4FF) c[1]++;
        else if (IsCJK(ch)) c[2]++;
        else if (IsHangul(ch)) c[3]++;
        else if ((ch >= 0x590 && ch <= 0x6FF) || (ch >= 0x750 && ch <= 0x77F)) c[4]++;
        else if (ch > 0x24F) c[5]++;
    }
    int best = 0;
    for (int i = 1; i < 6; i++) if (c[i] > c[best]) best = i;
    return c[best] > 0 ? best : -1;
}

std::wstring FmtT(double t) {
    if (t < 0) t = 0;
    int m = (int)(t / 60);
    wchar_t b[32];
    swprintf_s(b, L"%02d:%05.2f", m, t - m * 60);
    return b;
}

std::wstring DecodeEntities(const std::wstring& t) {
    static const std::map<std::wstring, std::wstring> ent = {{L"amp", L"&"}, {L"apos", L"'"}, {L"quot", L"\""}, {L"lt", L"<"}, {L"gt", L">"},
        {L"nbsp", L" "}, {L"rsquo", L"’"}, {L"lsquo", L"‘"}, {L"rdquo", L"”"}, {L"ldquo", L"“"}, {L"hellip", L"…"}, {L"mdash", L"—"}, {L"ndash", L"–"}};
    if (t.find(L'&') == std::wstring::npos) return t;
    std::wstring o;
    for (size_t i = 0; i < t.size(); i++) {
        if (t[i] == L'&') {
            size_t e = t.find(L';', i);
            if (e != std::wstring::npos && e - i <= 9) {
                std::wstring k = t.substr(i + 1, e - i - 1);
                if (!k.empty() && k[0] == L'#') {
                    long c = (k.size() > 1 && (k[1] == L'x' || k[1] == L'X')) ? wcstol(k.c_str() + 2, nullptr, 16) : wcstol(k.c_str() + 1, nullptr, 10);
                    if (c > 0 && c < 0x110000 && !(c >= 0xD800 && c <= 0xDFFF)) {
                        if (c < 0x10000) o += (wchar_t)c;
                        else { c -= 0x10000; o += (wchar_t)(0xD800 + (c >> 10)); o += (wchar_t)(0xDC00 + (c & 0x3FF)); }
                        i = e; continue;
                    }
                } else {
                    auto it = ent.find(Lower(k));
                    if (it != ent.end()) { o += it->second; i = e; continue; }
                }
            }
        }
        o += t[i];
    }
    return o;
}

// ---------------------------------------------------------------- what the player reports -> what the song is

// Port of the JS fixMeta: "Artist - Song (Official Video)" from YouTube & co -> title "Song", artist "Artist";
// "- Topic" / VEVO channels; K-pop/J-pop "Artist 'Song'" / Artist「Song」. Spotify's "Song - 2004 Remaster" is left alone.
std::pair<std::wstring, std::wstring> FixMeta(const std::wstring& title, const std::wstring& artist) {
    static const std::wstring VID_JUNK = L"official|lyrics?|lyric video|audio|(?:music\\s*)?video|visuali[sz]er|m/?v|hd|hq|4k|8k|color coded|eng sub|han/rom/eng|legendado|tradu[cç][aã]o|letra|перевод|текст|клип|премьера";
    static const std::wstring VER_JUNK = L"prod\\.?|produced|remaster(?:ed)?|explicit|clean|slowed|sped\\s*up|reverb|nightcore|bass\\s*boosted|8d|extended|radio\\s*edit";
    static const std::wregex vidJunk(L"[\\(\\[【「『（]\\s*(?:" + VID_JUNK + L")(?![A-Za-z0-9])[^\\)\\]】」』）]*[\\)\\]】」』）]", std::regex::icase),
        verJunk(L"[\\(\\[【「『（]\\s*(?:" + VER_JUNK + L")(?![A-Za-z0-9])[^\\)\\]】」』）]*[\\)\\]】」』）]", std::regex::icase),
        feat(L"\\s+(?:ft\\.?|feat\\.?|featuring)\\s+[^()\\[\\]\\-–—|]+", std::regex::icase),
        with(L"[\\(\\[]\\s*(?:with|ft\\.?|feat\\.?)\\s[^\\)\\]]*[\\)\\]]", std::regex::icase),
        pipe(L"\\s+\\|\\s+.*$"), tag(L"\\s*#\\S+"),
        mv(L"\\s+(?:official\\s+)?(?:m/?v|music video|lyric video|video)\\s*$", std::regex::icase), empty(L"[\\(\\[]\\s*[\\)\\]]"),
        chanRe(L"(vevo|\\s-\\s*topic|official)$", std::regex::icase), topic(L"\\s*-\\s*Topic$", std::regex::icase), vevo(L"\\s*VEVO$", std::regex::icase),
        offc(L"\\s+Official$", std::regex::icase),
        quoted(L"^(.+?)(?:\\s+['\"“‘]|\\s*[「『])(.+?)['\"”’」』]\\s*$"), dashed(L"^(.+?)\\s+[-–—_]\\s+(.+)$"),
        editionRight(L"\\b(?:remaster(?:ed)?|edit|mix|remix|rmx|live|acoustic|unplugged|version|ver\\.?|slowed|sped\\s*up|nightcore|reverb|demo|instrumental|mono|stereo|deluxe|bonus|radio|extended|sessions?|from\\s+\"|(?:19|20)\\d{2})\\b", std::regex::icase),
        parens(L"\\s*[\\(\\[].*?[\\)\\]]\\s*"), trailDash(L"\\s*[-–—_]+\\s*$");
    std::wstring t = title;
    // Detect whether actual video/YouTube upload tags were present (NOT just "(feat. X)" or "(Remastered)")
    bool vid = std::regex_search(t, vidJunk) || std::regex_search(t, pipe) || std::regex_search(t, tag) || std::regex_search(t, mv);
    t = std::regex_replace(t, vidJunk, L"");
    t = std::regex_replace(t, verJunk, L"");
    t = std::regex_replace(t, feat, L" ");
    t = std::regex_replace(t, with, L"");
    t = std::regex_replace(t, pipe, L"");
    t = std::regex_replace(t, tag, L"");
    t = std::regex_replace(t, mv, L"");
    t = std::regex_replace(t, empty, L"");
    t = Collapse(t);
    std::wstring a0 = Trim(artist);
    bool chan = a0.empty() || std::regex_search(a0, chanRe);
    std::wstring a = Trim(std::regex_replace(std::regex_replace(std::regex_replace(a0, topic, L""), vevo, L""), offc, L""));
    std::wsmatch q;
    if (std::regex_match(t, q, quoted) && q[1].length() < 60) {
        if (chan || vid || a.empty() || Sim(q[1].str(), a) >= 0.6) a = Trim(std::regex_replace(q[1].str(), parens, L" "));
        t = Trim(q[2].str());
    } else if (std::regex_match(t, q, dashed)) {
        std::wstring L = Trim(q[1].str()), R = Trim(q[2].str());
        bool rIsEdition = std::regex_search(R, editionRight);
        // "Artist - Song - Slowed / 2011 Remaster / Live": the edition is only the last part; the middle is the song
        if (rIsEdition) {
            static const std::wregex lastDash(L"^(.+?)\\s+[-–—]\\s+([^-–—]+)$");
            std::wsmatch m2;
            if (std::regex_match(R, m2, lastDash) && std::regex_search(m2[2].first, m2[2].second, editionRight) &&
                !std::regex_search(m2[1].first, m2[1].second, editionRight)) {
                R = Trim(m2[1].str());
                rIsEdition = false;
            }
        }
        if (!rIsEdition) {
            if (chan || a.empty() || Sim(L, a) >= 0.8) { if (chan || a.empty()) a = L; t = R; }
            else if (Sim(R, a) >= 0.8) t = L;
            else if (vid) { a = L; t = R; }
        }
    }
    t = Collapse(std::regex_replace(t, empty, L" "));
    a = Trim(std::regex_replace(a, trailDash, L""));
    return {t.empty() ? title : t, a};
}

// ---------------------------------------------------------------- parsing

struct Raw { double t; std::wstring text; std::vector<double> wt; std::wstring tr; };   // tr: the translation or romanisation that came with the line

std::vector<Raw> ParseLrc(const std::wstring& txt0) {
    std::wstring txt = DecodeEntities(txt0);
    static const std::wregex tag(L"\\[(\\d+):(\\d+(?:\\.\\d+)?)\\]"), anyTag(L"\\[[^\\]]*\\]"),
        offsetTag(L"\\[offset\\s*:\\s*([+-]?\\d+)\\s*\\]", std::regex::icase),
        wtag(L"<(\\d+):(\\d+(?:\\.\\d+)?)>([^<]*)"), hasW(L"<\\d+:\\d+(?:\\.\\d+)?>"),
        // credit lines (lyricist, composer, producer ...) in Chinese, Japanese, Korean, Russian, English, Arabic, Hebrew
        credit(L"^(作词|作詞|作曲|编曲|編曲|词|詞|曲|填词|制作|監製|监制|混音|母带|和声|合声|和音|吉他|贝斯|鼓|录音|弦乐|出品|发行|统筹|企划|演唱|歌手|작사|작곡|편곡|слова|музыка|текст|producer|produced by|composer|composed by|lyricist|lyrics by|lyrics|written by|arrange|arranged by|mix|mixed by|master|vocal|كلمات|ألحان|الحان|توزيع|غناء|مكساج|ماستر|מילים|לחן|עיבוד)[^:：]{0,14}[:：]", std::regex::icase),
        notice(L"著作权|未经.{0,8}许可|享有本|版权所有|纯音乐[，,。\\s]*请欣赏|此歌曲为没有填词的纯音乐|腾讯音乐|网易云音乐"),
        secHdr(L"^[\\[\\(【](?:verse|chorus|pre-?chorus|bridge|intro|outro|hook|refrain|interlude|instrumental|solo|break|couplet|припев|куплет|интро|аутро)[^\\]\\)】]{0,24}[\\]\\)】]$", std::regex::icase);
    double offsetSec = 0;
    {
        std::wsmatch om;
        if (std::regex_search(txt, om, offsetTag)) {
            double ms = _wtof(om[1].str().c_str());
            if (std::isfinite(ms) && std::fabs(ms) <= 30000.0) offsetSec = ms / 1000.0;   // LRC spec: +offset shifts lyrics earlier -> subtract, or standard players subtract offset
        }
    }
    std::vector<Raw> out;
    std::wstringstream ss(txt);
    std::wstring raw;
    while (std::getline(ss, raw)) {
        if (!raw.empty() && raw.back() == L'\r') raw.pop_back();
        if (raw.find(L'[') == std::wstring::npos) continue;
        std::vector<double> times;
        for (std::wsregex_iterator it(raw.begin(), raw.end(), tag), end; it != end; ++it)
            times.push_back(std::max(0.0, _wtof((*it)[1].str().c_str()) * 60 + _wtof((*it)[2].str().c_str()) - offsetSec));
        if (times.empty()) continue;
        std::wstring body = std::regex_replace(raw, anyTag, L"");
        std::vector<double> wt;
        if (body.find(L'<') != std::wstring::npos && std::regex_search(body, hasW)) {
            std::wstring words;
            // words before the first <mm:ss> tag start with the line ("[00:12.00] I <00:12.40> love <...> you")
            size_t firstTag = body.find(L'<');
            if (firstTag != std::wstring::npos && firstTag > 0)
                for (auto& w : Tokenize(body.substr(0, firstTag))) { if (!words.empty()) words += L' '; words += w; wt.push_back(times[0]); }
            for (std::wsregex_iterator it(body.begin(), body.end(), wtag), end; it != end; ++it) {
                double t = std::max(0.0, _wtof((*it)[1].str().c_str()) * 60 + _wtof((*it)[2].str().c_str()) - offsetSec);
                std::wstring piece = (*it)[3].str();
                for (auto& w : Tokenize(piece)) { if (!words.empty()) words += L' '; words += w; wt.push_back(t); }
            }
            body = words;
        }
        std::wstring text = Trim(body);
        if (std::regex_search(text, credit) || std::regex_search(text, notice) || std::regex_match(text, secHdr)) continue;
        for (size_t k = 0; k < times.size(); k++) {
            double t = times[k];
            if (k == 0 || wt.empty()) {
                out.push_back({t, text, wt});
            } else {
                // Shift enhanced word timestamps relative to the repeated line timestamp
                double dt = t - times[0];
                std::vector<double> shifted = wt;
                for (double& x : shifted) x = std::max(0.0, x + dt);
                out.push_back({t, text, std::move(shifted)});
            }
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const Raw& a, const Raw& b) { return a.t < b.t; });
    return out;
}

// word-timed line formats -> enhanced LRC (syllable pieces glue into words until a space or CJK boundary)
std::wstring WordsToLrc(double lineT, const std::vector<std::pair<double, std::wstring>>& pieces) {
    std::wstring o = L"[" + FmtT(lineT) + L"]", cur;
    double ct = -1;
    bool first = true;
    auto flush = [&]() { if (!cur.empty()) { o += (first ? L"<" : L" <") + FmtT(ct) + L">" + cur; first = false; cur.clear(); ct = -1; } };
    for (auto& [t, text] : pieces) {
        for (wchar_t c : text) {
            if (IsUniSpace(c)) { flush(); continue; }
            if (IsCJK(c)) {
                if (!cur.empty() && (!IsCJK(cur.back()) || cur.size() >= 2)) flush();
                if (ct < 0) ct = t;
                cur += c;
                if (cur.size() >= 2) flush();
                continue;
            }
            if (!cur.empty() && IsCJK(cur.back())) flush();
            if (ct < 0) ct = t;
            cur += c;
        }
    }
    flush();
    return o;
}

std::wstring YrcToLrc(const std::wstring& y) {   // NetEase: [lineMs,durMs](wordMs,durMs,0)word
    static const std::wregex line(L"^\\[(\\d+),(\\d+)\\](.*)$"), w(L"\\((\\d+),(\\d+),\\d+\\)");
    std::wstring out;
    std::wstringstream ss(y);
    std::wstring l;
    while (std::getline(ss, l)) {
        if (!l.empty() && l.back() == L'\r') l.pop_back();
        std::wsmatch m;
        if (!std::regex_match(l, m, line)) continue;
        std::vector<std::pair<double, std::wstring>> pieces;
        std::wstring rest = m[3].str();
        // Scan tag-to-tag so parenthesised text like "(ooh)" inside a word isn't truncated
        std::vector<std::pair<size_t, std::pair<size_t, double>>> tags;
        for (std::wsregex_iterator it(rest.begin(), rest.end(), w), end; it != end; ++it)
            tags.push_back({(size_t)it->position(), {(size_t)(it->position() + it->length()), _wtof((*it)[1].str().c_str()) / 1000.0}});
        for (size_t i = 0; i < tags.size(); i++) {
            size_t a = tags[i].second.first;
            size_t b = (i + 1 < tags.size()) ? tags[i + 1].first : rest.size();
            pieces.push_back({tags[i].second.second, rest.substr(a, b - a)});
        }
        if (!pieces.empty()) out += WordsToLrc(_wtof(m[1].str().c_str()) / 1000, pieces) + L"\n";
    }
    return out;
}

std::wstring KrcToLrc(const std::wstring& k) {   // Kugou: [lineMs,durMs]<offMs,durMs,0>word (offsets relative to the line)
    static const std::wregex line(L"^\\[(\\d+),(\\d+)\\](.*)$"), w(L"<(\\d+),(\\d+),\\d+>([^<]*)");
    std::wstring out;
    std::wstringstream ss(k);
    std::wstring l;
    while (std::getline(ss, l)) {
        l = Trim(l);
        std::wsmatch m;
        if (!std::regex_match(l, m, line)) continue;
        double st = _wtof(m[1].str().c_str());
        std::vector<std::pair<double, std::wstring>> pieces;
        std::wstring rest = m[3].str();
        for (std::wsregex_iterator it(rest.begin(), rest.end(), w), end; it != end; ++it)
            pieces.push_back({(st + _wtof((*it)[1].str().c_str())) / 1000, (*it)[3].str()});
        if (pieces.empty()) out += L"[" + FmtT(st / 1000) + L"]" + Trim(rest) + L"\n";
        else out += WordsToLrc(st / 1000, pieces) + L"\n";
    }
    return out;
}

// LRCLIB "lyricsfile" (YAML: lines -> words with start_ms) -> enhanced LRC. Hand-rolled instead of regex because
// a search answer carries ~20 of these with thousands of YAML lines each. Only used when most lines are word-timed.
std::wstring LyricsfileToLrc(const std::wstring& y) {
    struct W { std::wstring text; double t = -1; };
    struct L { std::wstring text; double t = -1, e = -1; std::vector<W> w; };
    auto unq = [](std::wstring v) {
        v = Trim(v);
        if (v.size() >= 2 && v[0] == L'\'') { v = v.substr(1, v.size() - 2); size_t p = 0; while ((p = v.find(L"''", p)) != std::wstring::npos) { v.erase(p, 1); p++; } return v; }
        if (v.size() >= 2 && v[0] == L'"') {
            std::wstring o;
            for (size_t i = 1; i + 1 < v.size(); i++) {
                if (v[i] == L'\\' && i + 2 < v.size()) {
                    wchar_t n = v[++i];
                    if (n == L'n' || n == L't') o += L' ';
                    else if (n == L'u' && i + 5 < v.size()) { o += (wchar_t)wcstol(v.substr(i + 1, 4).c_str(), nullptr, 16); i += 4; }
                    else o += n;
                } else o += v[i];
            }
            return o;
        }
        return v;
    };
    std::vector<L> lines;
    bool inL = false;
    int base = -1;
    W* cw = nullptr;
    int wordInd = -1;   // indent of the word list items: deeper keys belong to the word, keys back at line level to the line
    size_t pos = 0;
    while (pos < y.size()) {
        size_t nl = y.find(L'\n', pos);
        if (nl == std::wstring::npos) nl = y.size();
        std::wstring_view raw(y.data() + pos, nl - pos);
        pos = nl + 1;
        if (!raw.empty() && raw.back() == L'\r') raw.remove_suffix(1);
        if (!inL) { if (raw.rfind(L"lines", 0) == 0 && raw.find(L':') != std::wstring_view::npos) inL = true; continue; }
        if (!raw.empty() && (IsUniAlpha(raw[0]) || raw[0] == L'_')) break;
        size_t ind = 0;
        while (ind < raw.size() && (raw[ind] == L' ' || raw[ind] == L'\t')) ind++;
        std::wstring_view r = raw.substr(ind);
        bool wordItem = false;
        if (r.size() > 2 && r[0] == L'-' && (r[1] == L' ' || r[1] == L'\t')) {
            if (base < 0) base = (int)ind;
            if ((int)ind == base) { lines.push_back({}); cw = nullptr; wordInd = -1; }
            else if (!lines.empty()) { lines.back().w.push_back({}); cw = &lines.back().w.back(); wordItem = true; if (wordInd < 0) wordInd = (int)ind; }
            size_t k = 1;
            while (k < r.size() && (r[k] == L' ' || r[k] == L'\t')) k++;
            r = r.substr(k);
        }
        if (lines.empty()) continue;
        if (r.rfind(L"text:", 0) == 0) {
            std::wstring v(r.substr(5));
            if (!v.empty() && v[0] == L' ') v.erase(0, 1);
            if (cw && (wordItem || (int)ind > wordInd)) cw->text = unq(v);
            else lines.back().text = unq(v);
            continue;
        }
        bool st = r.rfind(L"start_ms:", 0) == 0, en = r.rfind(L"end_ms:", 0) == 0;
        if (st || en) {
            std::wstring num(r.substr(st ? 9 : 7));
            num = Trim(num);
            if (num.empty() || !iswdigit(num[0])) continue;
            double v = _wtof(num.c_str()) / 1000;
            if (cw && (wordItem || (int)ind > wordInd)) { if (st) cw->t = v; }
            else if (st) lines.back().t = v;
            else lines.back().e = v;
        }
    }
    std::vector<L*> ok;
    int timed = 0;
    for (auto& l : lines) if (l.t >= 0) { ok.push_back(&l); for (auto& w : l.w) if (w.t >= 0) { timed++; break; } }
    if (ok.empty() || timed < ok.size() * 0.5) return {};
    std::wstring out;
    for (size_t i = 0; i < ok.size(); i++) {
        auto& l = *ok[i];
        std::vector<std::pair<double, std::wstring>> pieces;
        for (auto& w : l.w) if (w.t >= 0) pieces.push_back({w.t, w.text});
        out += pieces.empty() ? L"[" + FmtT(l.t) + L"]" + l.text : WordsToLrc(l.t, pieces);
        out += L"\n";
        if (l.e > l.t && (i + 1 >= ok.size() || ok[i + 1]->t - l.e >= 4)) out += L"[" + FmtT(l.e) + L"]\n";
    }
    return out;
}

// ---------------------------------------------------------------- plain lyrics -> estimated line times

int Syllables(const std::wstring& s) {
    static const std::wstring vowels = L"aeiouyàáâãäåæèéêëìíîïòóôõöøùúûüýÿœаеёиоуыэюяіїє";
    int n = 0, words = 0;
    bool inV = false, inW = false;
    std::wstring low = Lower(s);
    for (wchar_t c : low) {
        if (IsCJK(c) || IsHangul(c)) { n++; inV = false; inW = false; continue; }
        bool letter = IsUniAlpha(c) || c == L'\'';
        if (letter && !inW) words++;
        inW = letter;
        bool v = vowels.find(c) != std::wstring::npos;
        if (v && !inV) n++;
        inV = v;
    }
    return std::max(n, words);
}

// Only plain text exists: spread the lines over the sung part of the song by syllable count, with breaths between
// lines and longer pauses between verses. Clearly a guess; the result is marked Lyrics::estimated.
std::wstring EstimateLrc(const std::wstring& plain, double dur) {
    static const std::wregex header(L"^[\\[\\(].*[\\]\\)]$");
    struct P { std::wstring text; double w; };
    std::vector<P> ls;
    double pend = 0;
    std::wstringstream ss(DecodeEntities(plain));
    std::wstring l;
    while (std::getline(ss, l)) {
        l = Trim(l);
        if (l.empty() || std::regex_match(l, header)) { if (!ls.empty()) pend = 5; continue; }   // verse break / "[Chorus]"
        if (l.rfind(L"Paroles de la chanson", 0) == 0) continue;   // lyrics.ovh header
        ls.push_back({l, pend + 2.0 + Syllables(l)});   // breath + syllables
        pend = 0;
    }
    if (ls.size() < 3) return {};
    double tot = 0;
    for (auto& p : ls) tot += p.w;
    double start, end;
    if (dur > 30) { start = std::clamp(dur * 0.07, 5.0, 18.0); end = dur - std::clamp(dur * 0.06, 5.0, 15.0); }
    else { start = 12; end = start + tot / 3.2; }
    std::wstring out;
    double acc = 0;
    for (auto& p : ls) {
        acc += p.w - (2.0 + Syllables(p.text));   // the pause before this line
        out += L"[" + FmtT(start + (end - start) * acc / tot) + L"]" + p.text + L"\n";
        acc += 2.0 + Syllables(p.text);
    }
    return out;
}

// ---------------------------------------------------------------- which version of a song a title names

// "Song - Slowed", "Song (Sped Up)", "Song - 2019 Edit", "Song (Hardtekk Remix)": the marker sits in a bracket or after
// a " - ". Norm()/Clean() cut exactly that part off BOTH sides when titles are compared (so "Song - Slowed" == "Song"),
// which is why the marker is read separately, from the raw titles. Remasters / album versions are deliberately no marker.
enum { ArrRemix = 1, ArrEdit = 2, ArrLive = 4, ArrCover = 8, ArrExt = 16, ArrInst = 32, ArrAcoustic = 64 };
struct Ver { int speed = 0; int arr = 0; };   // speed: -1 slower / +1 faster than the original; arr: arrangement bits

Ver VersionOf(const std::wstring& title) {
    static const std::wregex br(L"[\\(\\[【（]([^\\)\\]】）]*)[\\)\\]】）]"), dash(L"\\s[-–—]\\s"),
        nonRemix(L"(?:original|album|stereo|mono|atmos|dolby|(?:19|20)\\d{2})\\s+(?:mix|version|edit|remaster(?:ed)?)"),
        down(L"\\b(?:slowed|day\\s*core)\\b|降速|慢速|减速|降调"),   // not "slow down": that is a song title
        up(L"\\b(?:sped[\\s\\-]*up|speed(?:ed)?[\\s\\-]*up|speedup|night\\s*core(?:d)?)\\b|加速|升调"),
        weak(L"(?:\\s|[+&]|and|n|version|ver|reverb(?:ed)?|slow(?:er)?|fast(?:er)?)+"),   // a segment made only of such words ("Slow + Reverb")
        remix(L"\\b(?:remix|rmx|rework(?:ed)?|bootleg|mashup|vip|flip|mix|dub|refix)\\b|混音"),
        edit(L"\\bedit\\b|re-?edit|\\bradio\\b|single version|short version"),
        live(L"\\blive\\b|\\bsessions?\\b|in concert|演唱会|现场"),
        acoustic(L"\\bacoustic\\b|\\bunplugged\\b|piano version|stripped"),
        cover(L"\\bcover\\b|翻唱"), ext(L"\\bextended\\b|long version"), inst(L"\\binstrumental\\b|karaoke|伴奏");
    std::vector<std::wstring> seg;
    for (std::wsregex_iterator it(title.begin(), title.end(), br), end; it != end; ++it) seg.push_back(Lower((*it)[1].str()));
    std::wstring rest = std::regex_replace(title, br, L" ");
    bool first = true;
    for (std::wsregex_token_iterator ti(rest.begin(), rest.end(), dash, -1), te; ti != te; ++ti) { if (!first) seg.push_back(Lower(ti->str())); first = false; }
    Ver v;
    // "Song Slowed Down", "Song Nightcore": only match outside brackets/dash if actual non-speed title words remain
    {
        std::wstring all = Lower(title);
        if (std::regex_search(all, down) && !Trim(std::regex_replace(all, down, L"")).empty()) v.speed = -1;
        else if (std::regex_search(all, up) && !Trim(std::regex_replace(all, up, L"")).empty()) v.speed = 1;
    }
    for (auto s : seg) {
        s = std::regex_replace(s, nonRemix, L"");
        if (std::regex_search(s, down)) v.speed = -1;
        else if (std::regex_search(s, up)) v.speed = 1;
        else if (std::regex_match(s, weak) && (s.find(L"slow") != std::wstring::npos || s.find(L"fast") != std::wstring::npos)) v.speed = s.find(L"slow") != std::wstring::npos ? -1 : 1;
        if (std::regex_search(s, remix)) v.arr |= ArrRemix;
        if (std::regex_search(s, edit)) v.arr |= ArrEdit;
        if (std::regex_search(s, live)) v.arr |= ArrLive;
        if (std::regex_search(s, acoustic)) v.arr |= ArrAcoustic;
        if (std::regex_search(s, cover)) v.arr |= ArrCover;
        if (std::regex_search(s, ext)) v.arr |= ArrExt;
        if (std::regex_search(s, inst)) v.arr |= ArrInst;
    }
    return v;
}

bool IsKaraokeOrTributeArtist(const std::wstring& artist) {
    if (artist.empty()) return false;
    static const std::wregex re(L"\\b(?:karaoke|tribute|lullaby|lullabies|8-?bit|music\\s*box|string\\s*quartet|cover\\s*band|made\\s*famous\\s*by|originally\\s*performed\\s*by|piano\\s*tribute|backing\\s*tracks?|sing\\s*along)\\b|翻唱|伴奏", std::regex::icase);
    return std::regex_search(artist, re);
}

bool HasLrcTimestamp(const std::wstring& s) {
    static const std::wregex re(L"\\[\\d+:\\d{2}");
    return std::regex_search(s, re);
}

// ---------------------------------------------------------------- candidates

struct Cand {
    std::wstring src, title, artist, album, lrc, lf, plain;   // lf: LRCLIB lyricsfile, turned into word timing in Prep
    std::wstring nt, na, naFull, nAlbum;                      // normalised title / main artist / full artist / album
    Ver ver;                        // version marker in the entry's own title (slowed, remix, ...)
    double dur = 0;
    int prio = 0;                   // source preference on ties: lrclib, netease, kugou, qq
    bool word = false, instrumental = false, unverifiedMeta = false;
    std::vector<Raw> raw;
    double lastT = 0;
    bool even = false;              // machine-even line spacing: an auto-generated decoy
    double flaw = 0;                // signs of a sloppy entry: stacked or zero timestamps, words split evenly by a machine
    double wordFrac = 0;            // lines that carry word timing
    std::vector<std::pair<std::wstring, double>> sig;   // first lines (normalised) and their times: compared across sources
};
using CandP = std::shared_ptr<Cand>;

struct Job {
    uint32_t track = 0;
    std::wstring title, artist, album, rawTitle, rawArtist;   // title/artist after FixMeta
    std::wstring nt, na, naFull, nAlbum, nraw, ntRaw;         // normalised
    Ver ver;                                                  // version marker in the player's title
    bool video = false;                                       // a music-video title: runs longer than the song
    bool lateDur = false;                                     // test hook: the duration is delivered late on purpose
    int titleScript = -1;                                     // dominant script of player title/artist (breaks 50/50 bilingual ties)
    std::atomic<double> dur{0};
    std::mutex mu;
    std::condition_variable cv;
    std::vector<CandP> cands, plains;
    std::set<long long> lrclibIds;
    int running = 0, changes = 0;
    std::atomic<bool> cancel{false};
    std::map<std::wstring, double> timing;   // provider -> seconds (bench diagnostics)
    std::map<std::wstring, int> runningBy;   // provider -> requests still out
    double t0 = 0;
};

double DurTerm(double qd, double cd, bool video) {
    if (qd <= 0 || cd <= 0) return 0;
    double d = std::fabs(cd - qd);
    // Only true music videos get long intro/skit/outro leniency
    bool mv = video && qd > cd && qd - cd < 100;
    // steps for the verdict, plus a gentle slope so 0.4 s beats 1.8 s between two otherwise equal entries
    return (d < 2 ? 1.5 : d < 5 ? 0.8 : d < 15 ? 0 : mv ? -0.3 : -1.5) - std::min(d, 15.0) * 0.02;
}

double ScoreOne(const Cand& c, const std::wstring& qt, const std::wstring& qa, const std::wstring& qaFull, const std::wstring& nraw, double dur, bool video) {
    double st = SimN(c.nt, qt);
    // Hard title floor: a different song by the same artist can never pass just because artist + duration match
    double minTitle = qa.empty() ? 0.80 : 0.45;
    if (st < minTitle) return -10.0;
    double sa = qa.empty() ? 0 : std::max(SimN(c.na, qa), qaFull.empty() ? 0 : SimN(c.naFull, qaFull));
    // Re-upload or fan channel: the real artist is often only in the video title (token-boundary check on NormRaw!)
    double inT = c.na.size() > 1 && ContainsTokenSeq(nraw, c.na) ? 0.9 : 0;
    // Same artist written in another script ("Jay Chou" / "周杰伦", "Kino" / "Кино"): partial credit when the title matches
    int scC = ScriptClass(c.na), scQ = ScriptClass(qa);
    if (!qa.empty() && !c.na.empty() && scC >= 0 && scQ >= 0 && scC != scQ && st >= 0.8) sa = std::max(sa, 0.6);
    double am = std::max(sa, inT);
    double s = st * 3.0 + am * 2.0 + DurTerm(dur, c.dur, video);
    // Continuous wrong-artist penalty when an artist was given and this candidate does not match it
    if (!qa.empty() && am < 0.40) s -= (0.40 - am) / 0.40 * 2.2;
    return s;
}

// The titles compare equal with their markers cut off, so the markers decide between "Song" and "Song - Slowed".
double VerTerm(const Cand& c, const Job& j, double baseScore) {
    double t = 0;
    bool identityOk = baseScore >= 2.4;   // positive version bonuses cannot rescue a wrong song
    if (c.ver.speed) t += c.ver.speed == j.ver.speed ? (identityOk ? 0.8 : 0.0) : -2.5;
    if (c.ver.arr) t += (c.ver.arr & j.ver.arr) ? (identityOk ? 0.8 : 0.0) : -1.2;
    // "Song (Instrumental)" / karaoke track: a vocal entry for the original must never be shown over it
    if ((j.ver.arr & ArrInst) && !(c.ver.arr & ArrInst) && !c.instrumental) t -= 4.0;
    // Penalise karaoke / tribute / cover-band artists unless the user explicitly asked for a cover or karaoke
    if (!(j.ver.arr & (ArrCover | ArrInst)) && IsKaraokeOrTributeArtist(c.artist)) t -= 2.5;
    // Album tie-breaker when both sides report an album
    if (identityOk && !j.nAlbum.empty() && !c.nAlbum.empty() && SimN(c.nAlbum, j.nAlbum) >= 0.7) t += 0.35;
    return t;
}

double Threshold(const Job& j) { return j.na.empty() ? 2.9 : 3.2; }   // title-only: an exact title is all we can check

double Score(const Cand& c, const Job& j, double dur) {
    double s = ScoreOne(c, j.nt, j.na, j.naFull, j.nraw, dur, j.video);
    if (j.ntRaw != j.nt) s = std::max(s, ScoreOne(c, j.ntRaw, Norm(MainArtist(j.rawArtist)), NormRaw(j.rawArtist), j.nraw, dur, j.video) - 0.2);
    if (!j.na.empty()) s = std::max(s, ScoreOne(c, j.na, j.nt, j.nt, j.nraw, dur, j.video) - 0.3);   // player swapped artist and title
    // Unverified metadata (lyrics.ovh echoes query strings back): cap below verified matches like Genius/LRCLIB
    if (c.unverifiedMeta) s = std::min(s, Threshold(j) + 0.4);
    return s + VerTerm(c, j, s);
}

// parse once, in the provider's thread, so the coordinator only sorts
void Prep(Cand& c, const Job& j) {
    if (!c.lf.empty()) { auto w = LyricsfileToLrc(c.lf); if (!w.empty()) c.lrc = w; c.lf.clear(); }
    c.raw = ParseLrc(c.lrc);
    // a "Title - Artist" header line at the very start (QQ, NetEase)
    for (size_t i = 0; i < std::min<size_t>(3, c.raw.size()); i++) {
        auto n = Norm(c.raw[i].text);
        if (c.raw[i].t < 20 && !j.nt.empty() && n.find(j.nt) != std::wstring::npos &&
            (c.raw[i].text.find(L" - ") != std::wstring::npos || (!j.na.empty() && n.find(j.na) != std::wstring::npos))) {
            c.raw.erase(c.raw.begin() + i); break;
        }
    }
    c.word = std::any_of(c.raw.begin(), c.raw.end(), [](const Raw& r) { return !r.wt.empty(); });
    // timing quality
    {
        int n = 0, dup = 0, zero = 0, back = 0, wl = 0;
        double prev = -1;
        std::vector<double> cvs;
        c.sig.clear();
        for (auto& r : c.raw) {
            if (r.text.empty()) continue;
            n++;
            if (prev >= 0 && std::fabs(r.t - prev) < 0.01) dup++;
            if (prev >= 0 && r.t < prev - 0.01) back++;
            if (r.t < 0.5) zero++;
            prev = r.t;
            if (!r.wt.empty()) wl++;
            if (r.wt.size() >= 4) {
                // a person (or a good aligner) gives words uneven lengths; a machine that split the line evenly does not
                double mu = 0, var = 0;
                for (size_t k = 1; k < r.wt.size(); k++) mu += r.wt[k] - r.wt[k - 1];
                mu /= (r.wt.size() - 1);
                for (size_t k = 1; k < r.wt.size(); k++) { double g = r.wt[k] - r.wt[k - 1] - mu; var += g * g; }
                if (mu > 0) cvs.push_back(std::sqrt(var / (r.wt.size() - 1)) / mu);
            }
            if (c.sig.size() < 40) { auto nt = Norm(r.text); if (nt.size() >= 4) c.sig.push_back({nt, r.t}); }
        }
        c.wordFrac = n ? (double)wl / n : 0;
        c.flaw = 0;
        if (n >= 6) {
            c.flaw += std::max(0.0, (double)dup / n - 0.1) * 4.0;   // a few stacked lines are duets; many are a broken file
            c.flaw += std::max(0.0, (double)back / n - 0.05) * 6.0;
            if (zero >= 3) c.flaw += 1.5;                           // plain text stamped [00:00.00]
        }
        if (cvs.size() >= 6) {
            std::nth_element(cvs.begin(), cvs.begin() + cvs.size() / 2, cvs.end());
            if (cvs[cvs.size() / 2] < 0.04) { c.word = false; c.flaw += 0.3; }   // evenly split words: really only line timing
        }
        if (c.word && c.wordFrac < 0.5) c.flaw += 0.2;                        // word timing on a few lines only
    }
    std::vector<double> ts;
    for (auto& r : c.raw) if (!r.text.empty()) { ts.push_back(r.t); if (ts.size() >= 400) break; }
    c.lastT = ts.empty() ? 0 : *std::max_element(ts.begin(), ts.end());
    if (ts.size() >= 8) {
        std::vector<double> g;
        for (size_t i = 1; i < ts.size(); i++) g.push_back(ts[i] - ts[i - 1]);
        double mu = 0; for (double x : g) mu += x; mu /= g.size();
        double var = 0; for (double x : g) var += (x - mu) * (x - mu);
        c.even = mu > 0 && std::sqrt(var / g.size()) / mu < 0.06;
    }
}

double Penalty(const Cand& c, double dur) {
    if (c.raw.size() < 4) return 0;
    double p = (dur > 0 && c.lastT > dur + 3 ? 2.0 : 0.0) + (c.even ? 2.5 : 0.0) + std::min(c.flaw, 3.0);
    // Truncated / 30-second preview LRC (very few lines ending before 45% of a normal-length song)
    if (dur > 60 && c.lastT > 0 && c.lastT < dur * 0.45 && c.raw.size() < 15) p += 2.5;
    return p;
}

void NormCand(Cand& c) {
    c.nt = Norm(c.title);
    c.na = Norm(MainArtist(c.artist));
    c.naFull = NormRaw(c.artist);
    c.nAlbum = Norm(c.album);
    c.ver = VersionOf(c.title);
}

void AddCand(Job& j, Cand c) {
    NormCand(c);
    // could it pass at all, even with a perfect duration? if not, skip the parsing
    if (Score(c, j, 0) + 1.5 <= Threshold(j)) return;
    Prep(c, j);
    if (c.raw.size() <= 2) {
        // NetEase / QQ mark a track without words with one notice line ("纯音乐，请欣赏"): an instrumental verdict
        static const std::wregex instNote(L"纯音乐|此歌曲为没有填词|没有填词|instrumental", std::regex::icase);
        if (c.raw.empty() && std::regex_search(c.lrc, instNote)) {
            Cand ic = std::move(c);
            ic.instrumental = true; ic.lrc.clear(); ic.raw.clear();
            std::lock_guard<std::mutex> l(j.mu);
            j.plains.push_back(std::make_shared<Cand>(std::move(ic)));
            j.changes++;
            j.cv.notify_all();
        }
        return;
    }
    std::lock_guard<std::mutex> l(j.mu);
    j.cands.push_back(std::make_shared<Cand>(std::move(c)));
    j.changes++;
    j.cv.notify_all();
}

void AddPlain(Job& j, Cand c) {
    NormCand(c);
    if (Score(c, j, 0) + 1.5 <= Threshold(j)) return;
    std::lock_guard<std::mutex> l(j.mu);
    j.plains.push_back(std::make_shared<Cand>(std::move(c)));
    j.changes++;
    j.cv.notify_all();
}

// ---------------------------------------------------------------- providers

void AddLrclib(Job& j, const json& x) {
    if (!x.is_object()) return;
    long long id = x.contains("id") && x["id"].is_number_integer() ? x["id"].get<long long>() : -1;
    {
        std::lock_guard<std::mutex> l(j.mu);
        if (id >= 0 && !j.lrclibIds.insert(id).second) return;   // the same record from another query
    }
    Cand c;
    c.src = L"lrclib"; c.prio = 0;
    c.title = J(x, "trackName"); c.artist = J(x, "artistName"); c.album = J(x, "albumName"); c.dur = JN(x, "duration");
    if (x.contains("syncedLyrics") && x["syncedLyrics"].is_string()) {
        c.lrc = Widen(x["syncedLyrics"].get<std::string>());
        if (x.contains("lyricsfile") && x["lyricsfile"].is_string()) c.lf = Widen(x["lyricsfile"].get<std::string>());
        AddCand(j, std::move(c));
    } else if (x.contains("instrumental") && x["instrumental"].is_boolean() && x["instrumental"].get<bool>()) {
        c.instrumental = true; AddPlain(j, std::move(c));
    } else if (x.contains("plainLyrics") && x["plainLyrics"].is_string()) {
        c.plain = Widen(x["plainLyrics"].get<std::string>()); AddPlain(j, std::move(c));
    }
}

// LRCLIB answers 429 when asked too often: then leave it alone for as long as it says
std::atomic<double> g_lrclibPauseUntil{0};

void LrclibQuery(Job& j, const std::wstring& path) {
    if (j.cancel || NowSeconds() < g_lrclibPauseUntil) return;
    double t0 = NowSeconds(), retry = 0;
    std::string body = HttpGet(L"https://lrclib.net/api/" + path, 7000, nullptr, &retry);
    if (retry > 0) g_lrclibPauseUntil = NowSeconds() + retry;
    auto r = ParseJson(body);
    if (getenv("OVERCAST_LYRICS_DEBUG")) LOG("lrclib %s -> %zu bytes, %zu items, %.2f s", Narrow(path).c_str(), body.size(), r.is_array() ? r.size() : (size_t)r.is_object(), NowSeconds() - t0);
    if (r.is_array()) { int k = 0; for (auto& x : r) { if (k++ >= 20 || j.cancel) break; AddLrclib(j, x); } }
    else AddLrclib(j, r);
}

std::vector<std::wstring> LrclibPaths(const Job& j) {
    std::vector<std::wstring> p;
    std::wstring ct = Clean(j.title), ma = MainArtist(j.artist);
    auto get = [&](const std::wstring& t, const std::wstring& a) { return L"get?track_name=" + Enc(t) + L"&artist_name=" + Enc(a); };
    if (!ma.empty()) {
        p.push_back(get(ct, ma));   // exact lookup: one small record, usually the fastest answer of all
        // Keep exact lookup independent of album_name (a single/deluxe album mismatch would otherwise 404)
        if (j.title != ct || j.artist != ma) p.push_back(get(j.title, j.artist));
        // free-text search matches any field, so it also catches swapped artist/title and spelling variants
        p.push_back(L"search?q=" + Enc(ct + L" " + ma));
        // an altered version has its own entries ("Song - Slowed"): the plain queries above find the original's family
        if (j.ver.speed || j.ver.arr) {
            std::wstring w = j.ver.speed < 0 ? L" slowed" : j.ver.speed > 0 ? L" sped up" : L"";
            if (j.ver.arr & ArrRemix) w += L" remix";
            else if (j.ver.arr & ArrEdit) w += L" edit";
            else if (j.ver.arr & ArrAcoustic) w += L" acoustic";
            else if (j.ver.arr & ArrLive) w += L" live";
            p.push_back(L"search?q=" + Enc(ct + w + L" " + ma));
        }
    } else {
        p.push_back(L"search?q=" + Enc(ct));
    }
    return p;
}

void ProvNetease(Job& j) {
    std::wstring q = Clean(j.title) + L" " + MainArtist(j.artist);
    auto r = ParseJson(HttpGet(L"https://music.163.com/api/search/get?type=1&limit=6&s=" + Enc(Trim(q)), 6000, L"https://music.163.com/"));
    if (!r.is_object() || !r.contains("result") || !r["result"].is_object() || !r["result"].contains("songs") || !r["result"]["songs"].is_array()) return;
    std::vector<std::pair<double, std::pair<Cand, long long>>> songs;
    for (auto& s : r["result"]["songs"]) {
        if (!s.is_object()) continue;
        Cand c; c.src = L"netease"; c.prio = 1; c.title = J(s, "name"); c.dur = JN(s, "duration") / 1000;
        if (s.contains("album") && s["album"].is_object()) c.album = J(s["album"], "name");
        if (s.contains("artists") && s["artists"].is_array())
            for (auto& a : s["artists"]) { if (!c.artist.empty()) c.artist += L", "; c.artist += J(a, "name"); }
        NormCand(c);
        long long id = s.contains("id") && s["id"].is_number_integer() ? s["id"].get<long long>() : 0;
        if (id > 0) songs.push_back({Score(c, j, j.dur), {c, id}});
    }
    std::stable_sort(songs.begin(), songs.end(), [](auto& a, auto& b) { return a.first > b.first; });
    std::vector<std::thread> th;
    for (size_t k = 0; k < std::min<size_t>(2, songs.size()); k++) {
        if (songs[k].first + 1.5 <= Threshold(j)) break;
        th.emplace_back([&j, c = songs[k].second.first, id = songs[k].second.second]() mutable {
            if (j.cancel) return;
            wchar_t idb[32]; swprintf_s(idb, L"%lld", id);
            auto l = ParseJson(HttpGet(std::wstring(L"https://music.163.com/api/song/lyric/v1?lv=1&kv=1&tv=-1&yv=1&rv=1&id=") + idb, 6000, L"https://music.163.com/"));
            if (!l.is_object()) return;
            if (l.contains("yrc") && l["yrc"].is_object() && l["yrc"].contains("lyric") && l["yrc"]["lyric"].is_string()) {
                c.lrc = YrcToLrc(Widen(l["yrc"]["lyric"].get<std::string>()));
                if (!c.lrc.empty()) { AddCand(j, c); return; }
            }
            if (l.contains("lrc") && l["lrc"].is_object() && l["lrc"].contains("lyric") && l["lrc"]["lyric"].is_string()) {
                c.lrc = Widen(l["lrc"]["lyric"].get<std::string>());
                if (HasLrcTimestamp(c.lrc)) AddCand(j, c);
            }
        });
    }
    for (auto& t : th) t.join();
}

std::string B64(const std::string& in) {
    static const std::string tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    int val = 0, bits = -8;
    for (unsigned char c : in) {
        size_t p = tbl.find(c);
        if (p == std::string::npos) continue;
        val = ((val << 6) + (int)p) & 0xFFFFFF; bits += 6;
        if (bits >= 0) { out.push_back(char((val >> bits) & 0xFF)); bits -= 8; }
    }
    return out;
}

void ProvKugou(Job& j) {
    wchar_t d[32]; swprintf_s(d, L"%d", (int)std::lround(j.dur * 1000));
    std::wstring kw = MainArtist(j.artist).empty() ? Clean(j.title) : MainArtist(j.artist) + L" - " + Clean(j.title);
    // Omit &duration= on speed-changed tracks so Kugou can still return the original recording for stretching
    bool sendDur = j.dur > 0 && j.ver.speed == 0;
    auto r = ParseJson(HttpGet(L"https://lyrics.kugou.com/search?ver=1&man=yes&client=pc&hash=&keyword=" + Enc(kw) + (sendDur ? std::wstring(L"&duration=") + d : L""), 6000));
    if (!r.is_object() || !r.contains("candidates") || !r["candidates"].is_array()) return;
    struct K { Cand c; std::wstring id, key; double score; };
    std::vector<K> cs;
    for (auto& x : r["candidates"]) {
        if (!x.is_object()) continue;
        K k;
        k.c.src = L"kugou"; k.c.prio = 2; k.c.title = J(x, "song"); k.c.artist = J(x, "singer"); k.c.dur = JN(x, "duration") / 1000;
        k.id = J(x, "id"); k.key = J(x, "accesskey");
        if (k.id.empty() || k.key.empty()) continue;
        NormCand(k.c);
        k.score = Score(k.c, j, j.dur);
        cs.push_back(k);
    }
    std::stable_sort(cs.begin(), cs.end(), [](const K& a, const K& b) { return a.score > b.score; });
    static const unsigned char key[16] = {64, 71, 97, 119, 94, 50, 116, 71, 81, 54, 49, 45, 206, 210, 110, 105};
    std::vector<std::thread> th;
    for (size_t i = 0; i < std::min<size_t>(2, cs.size()); i++) {
        if (cs[i].score + 1.5 <= Threshold(j)) break;
        th.emplace_back([&j, k = cs[i]] {
            if (j.cancel) return;
            auto dj = ParseJson(HttpGet(L"https://lyrics.kugou.com/download?ver=1&client=pc&fmt=krc&charset=utf8&id=" + k.id + L"&accesskey=" + k.key, 6000));
            if (!dj.is_object() || !dj.contains("content") || !dj["content"].is_string()) return;
            std::string bin = B64(dj["content"].get<std::string>());
            std::wstring txt;
            int ctype = dj.contains("contenttype") && dj["contenttype"].is_number_integer() ? dj["contenttype"].get<int>() : 0;
            if (ctype == 2) txt = Widen(bin);
            else if (bin.size() > 4 && bin.compare(0, 4, "krc1") == 0) {
                std::string x(bin.begin() + 4, bin.end());
                for (size_t n = 0; n < x.size(); n++) x[n] = (char)((unsigned char)x[n] ^ key[n % 16]);
                size_t outLen = 0;
                void* p = tinfl_decompress_mem_to_heap(x.data(), x.size(), &outLen, TINFL_FLAG_PARSE_ZLIB_HEADER);
                if (p) {
                    if (outLen <= 2 * 1024 * 1024) txt = Widen(std::string((char*)p, outLen));
                    mz_free(p);
                }
            }
            if (!txt.empty() && txt[0] == 0xFEFF) txt.erase(0, 1);
            static const std::wregex krcLine(L"^\\[\\d+,\\d+\\]", std::regex::multiline);
            Cand c = k.c;
            c.lrc = std::regex_search(txt, krcLine) ? KrcToLrc(txt) : txt;
            if (HasLrcTimestamp(c.lrc)) AddCand(j, c);
        });
    }
    for (auto& t : th) t.join();
}

// QQ Music: key-less search (smartbox) + line-synced LRC. Its word-timed QRC is encrypted with a custom DES
// variant, so only the LRC is used; it still finds Chinese songs the others miss.
void ProvQQ(Job& j) {
    std::wstring q = Trim(Clean(j.title) + L" " + MainArtist(j.artist));
    auto r = ParseJson(HttpGet(L"https://c.y.qq.com/splcloud/fcgi-bin/smartbox_new.fcg?format=json&inCharset=utf-8&outCharset=utf-8&key=" + Enc(q), 6000, L"https://y.qq.com/"));
    if (!r.is_object() || !r.contains("data") || !r["data"].is_object() || !r["data"].contains("song") || !r["data"]["song"].is_object() ||
        !r["data"]["song"].contains("itemlist") || !r["data"]["song"]["itemlist"].is_array()) return;
    std::vector<std::pair<double, std::pair<Cand, std::wstring>>> songs;
    for (auto& s : r["data"]["song"]["itemlist"]) {
        if (!s.is_object()) continue;
        Cand c; c.src = L"qq"; c.prio = 3; c.title = J(s, "name"); c.artist = J(s, "singer");
        NormCand(c);
        std::wstring mid = J(s, "mid");
        if (!mid.empty()) songs.push_back({Score(c, j, 0), {c, mid}});
    }
    std::stable_sort(songs.begin(), songs.end(), [](auto& a, auto& b) { return a.first > b.first; });
    std::vector<std::thread> th;
    for (size_t k = 0; k < std::min<size_t>(2, songs.size()); k++) {
        if (songs[k].first + 1.5 <= Threshold(j)) break;
        th.emplace_back([&j, c = songs[k].second.first, mid = songs[k].second.second]() mutable {
            if (j.cancel) return;
            auto l = ParseJson(HttpGet(L"https://c.y.qq.com/lyric/fcgi-bin/fcg_query_lyric_new.fcg?format=json&nobase64=1&g_tk=5381&songmid=" + Enc(mid), 6000, L"https://y.qq.com/"));
            if (!l.is_object() || !l.contains("lyric") || !l["lyric"].is_string()) return;
            c.lrc = Widen(l["lyric"].get<std::string>());
            if (HasLrcTimestamp(c.lrc)) AddCand(j, c);
        });
    }
    for (auto& t : th) t.join();
}

// lyrics.ovh: plain text only, used for the estimated-timing last resort
void ProvOvh(Job& j) {
    std::wstring a = MainArtist(j.artist), t = Clean(j.title);
    if (a.empty() || t.empty()) return;
    auto r = ParseJson(HttpGet(L"https://api.lyrics.ovh/v1/" + Enc(a) + L"/" + Enc(t), 6000));
    if (!r.is_object() || !r.contains("lyrics") || !r["lyrics"].is_string()) return;
    Cand c; c.src = L"lyrics.ovh"; c.prio = 5; c.title = t; c.artist = a; c.unverifiedMeta = true;
    c.plain = Widen(r["lyrics"].get<std::string>());
    if (c.plain.size() > 40) AddPlain(j, std::move(c));
}

// Unescape a JS single-quoted string literal holding JSON text: decode ONLY JS-level escapes (\' and \\)
// so JSON escapes (\n, \", \uXXXX) remain valid JSON for json::parse!
std::string JsSingleQuoteToJson(const std::string& s) {
    std::string o;
    o.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            char n = s[i + 1];
            if (n == '\'') { o += '\''; i++; continue; }
            if (n == '\\') { o += '\\'; i++; continue; }
        }
        o += s[i];
    }
    return o;
}

// Genius: plain text only, but by far the best coverage of small, underground and German-language artists.
// Its JSON search and the small embed.js need a browser User-Agent (Cloudflare answers 403 otherwise).
void ProvGenius(Job& j) {
    std::wstring q = Trim(Clean(j.title) + L" " + MainArtist(j.artist));
    if (q.empty()) return;
    HttpOpt o; o.browser = true;
    auto r = ParseJson(Http(L"https://genius.com/api/search/song?per_page=5&q=" + Enc(q), o));
    if (!r.is_object() || !r.contains("response") || !r["response"].is_object() || !r["response"].contains("sections") || !r["response"]["sections"].is_array()) return;
    static const std::wregex geniusTrans(L"^genius\\s+(?:english|german|deutsche|french|spanish|russian|korean|japanese|chinese|portuguese|italian|arabic|turkish|polish)?\\s*(?:translations?|romanizations?|traductions?|traducciones|übersetzungen)", std::regex::icase);
    Cand best; double bestS = -1; long long bestId = 0;
    for (auto& sec : r["response"]["sections"]) {
        if (!sec.is_object() || !sec.contains("hits") || !sec["hits"].is_array()) continue;
        for (auto& h : sec["hits"]) {
            if (!h.is_object() || !h.contains("result") || !h["result"].is_object()) continue;
            auto& x = h["result"];
            std::wstring pa = (x.contains("primary_artist") && x["primary_artist"].is_object()) ? J(x["primary_artist"], "name") : J(x, "artist_names");
            if (std::regex_search(pa, geniusTrans)) continue;   // reject fan-translated Genius pages
            Cand c; c.src = L"genius"; c.prio = 4; c.title = J(x, "title"); c.artist = pa;
            NormCand(c);
            double sc = std::max(Score(c, j, 0), [&] { Cand d = c; d.artist = J(x, "artist_names"); NormCand(d); return Score(d, j, 0); }());
            if (sc > bestS && x.contains("id") && x["id"].is_number_integer()) { bestS = sc; best = c; bestId = x["id"].get<long long>(); }
        }
    }
    if (!bestId || bestS <= Threshold(j) || j.cancel) return;
    std::string js = Http(L"https://genius.com/songs/" + std::to_wstring(bestId) + L"/embed.js", o);
    size_t body = js.find("rg_embed_body");
    if (body == std::string::npos) return;
    size_t a = js.rfind("JSON.parse('", body);
    if (a == std::string::npos) return;
    a += 12;
    size_t b = a;
    while ((b = js.find("')", b)) != std::string::npos) {
        size_t bs = 0;
        while (b > a + bs && js[b - 1 - bs] == '\\') bs++;
        if ((bs & 1) == 0) break;
        b++;
    }
    if (b == std::string::npos) return;
    std::string html;
    try { html = json::parse(JsSingleQuoteToJson(js.substr(a, b - a))).get<std::string>(); } catch (...) { return; }
    size_t p = html.find("rg_embed_body");
    p = p == std::string::npos ? p : html.find('>', p);
    if (p == std::string::npos) return;
    // Match nested <div>...</div> depth instead of stopping at the first inner </div>
    size_t pos = p + 1, end = html.size();
    int depth = 1;
    while (pos < html.size() && depth > 0) {
        size_t lt = html.find('<', pos);
        if (lt == std::string::npos) break;
        if (html.compare(lt, 4, "<div") == 0) depth++;
        else if (html.compare(lt, 5, "</div") == 0) { depth--; if (depth == 0) { end = lt; break; } }
        pos = lt + 1;
    }
    std::string h = html.substr(p + 1, end - p - 1), txt;
    // <br> -> line break, other tags (links to annotations, <p>) dropped
    for (size_t i = 0; i < h.size(); i++) {
        if (h[i] == '<') {
            size_t k = h.find('>', i);
            if (k == std::string::npos) break;
            std::string tag = h.substr(i, k - i + 1);
            if (tag.rfind("<br", 0) == 0 || tag.rfind("</p", 0) == 0 || tag.rfind("</div", 0) == 0) txt += '\n';
            i = k;
        } else if (h[i] != '\n' && h[i] != '\r') txt += h[i];
    }
    best.plain = DecodeEntities(Widen(txt));
    if (best.plain.size() > 40) AddPlain(j, std::move(best));
}

// ---------------------------------------------------------------- prepare for display

std::wstring Key(const std::wstring& t) {
    return NormRaw(t);
}

void MarkSections(std::vector<Line>& lines) {
    struct Block { std::vector<Line*> ls; double start = 0, end = 0; SectionType type = SectionType::Verse; int after = 0; };
    std::vector<Block> blocks;
    Block* cur = nullptr;
    for (size_t i = 0; i < lines.size(); i++) {
        Line& L = lines[i];
        if (L.text.empty()) { cur = nullptr; continue; }
        Line* prev = i ? &lines[i - 1] : nullptr;
        if (!cur || !prev || prev->text.empty() || L.t - prev->t > 3.6) { blocks.push_back({}); cur = &blocks.back(); cur->start = L.t; }
        cur->ls.push_back(&L);
        cur->end = L.t;
    }
    double T = lines.empty() ? 1 : lines.back().t;
    for (auto& b : blocks) {
        int c = 0;
        for (auto* l : b.ls) c += l->chorus;
        b.type = c * 2 >= (int)b.ls.size() ? SectionType::Chorus : SectionType::Verse;
    }
    for (size_t i = 0; i + 1 < blocks.size(); i++) {
        auto& b = blocks[i]; auto& n = blocks[i + 1];
        if (b.type == SectionType::Chorus && n.type == SectionType::Chorus && n.start - b.end < 7 && b.ls.size() <= 4) b.type = SectionType::Pre;
    }
    for (size_t i = 1; i + 1 < blocks.size(); i++) {
        auto& b = blocks[i]; auto& n = blocks[i + 1];
        if (b.type == SectionType::Verse && n.type == SectionType::Chorus && b.ls.size() <= 3) b.type = SectionType::Pre;
    }
    int seen = 0;
    for (auto& b : blocks) { if (b.type == SectionType::Chorus) seen++; b.after = seen; }
    for (int i = (int)blocks.size() - 1; i >= 0; i--) {
        auto& b = blocks[i];
        if (b.type != SectionType::Chorus && b.after >= 2 && b.start > T * 0.5) { b.type = SectionType::Bridge; break; }
    }
    std::map<int, int> num;
    for (auto& b : blocks) {
        int n = ++num[(int)b.type];
        for (size_t k = 0; k < b.ls.size(); k++) b.ls[k]->sec = {b.type, n, (int)k, (int)b.ls.size(), b.start, b.end};
    }
}

// Script classification for bilingual LRC filtering: 0 han, 1 kana, 2 hangul, 3 latin, 4 cyrillic, 5 arabic, 6 hebrew, 7 thai
int LineScriptOf(const std::wstring& t, int* hanCnt = nullptr) {
    int v[8] = {};
    for (wchar_t c : t) {
        if ((c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF) || (c >= 0xF900 && c <= 0xFAFF)) v[0]++;
        else if (c >= 0x3040 && c <= 0x30FF) v[1]++;
        else if (IsHangul(c)) v[2]++;
        else if ((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') || (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7)) v[3]++;
        else if (c >= 0x400 && c <= 0x4FF) v[4]++;
        else if ((c >= 0x600 && c <= 0x6FF) || (c >= 0x750 && c <= 0x77F)) v[5]++;
        else if (c >= 0x590 && c <= 0x5FF) v[6]++;
        else if (c >= 0xE00 && c <= 0xE7F) v[7]++;
    }
    if (hanCnt) *hanCnt = v[0];
    if (v[1]) { v[1] += v[0]; v[0] = 0; }   // Japanese mixes kanji + kana
    int best = -1, n = 0;
    for (int i = 0; i < 8; i++) if (v[i] > n) { n = v[i]; best = i; }
    return best;
}

// estimated: guessed line times, so no designed instrumental breaks inside the guess
std::vector<Line> Prepare(const std::vector<Raw>& raw0, bool estimated = false, int titleScript = -1) {
    // drop translation/romanisation lines in another script sitting on top of main-script lines
    std::vector<Raw> raw = raw0;
    {
        std::vector<int> sc(raw.size());
        std::map<int, int> cnt, firstVotes;
        for (size_t i = 0; i < raw.size(); i++) {
            sc[i] = raw[i].text.empty() ? -1 : LineScriptOf(raw[i].text);
            if (sc[i] >= 0) cnt[sc[i]]++;
        }
        // When two lines share a timestamp (< 0.6 s) in different scripts, the original almost always precedes its translation!
        for (size_t i = 0; i + 1 < raw.size(); i++) {
            if (sc[i] >= 0 && sc[i + 1] >= 0 && sc[i] != sc[i + 1] && std::fabs(raw[i + 1].t - raw[i].t) < 0.6)
                firstVotes[sc[i]]++;
        }
        // Map job's ScriptClass (0 Latin, 1 Cyrillic, 2 CJK, 3 Hangul, 4 Ar/He) to LineScriptOf bonus
        auto matchesTitle = [&](int lineSc) {
            if (titleScript == 0) return lineSc == 3;
            if (titleScript == 1) return lineSc == 4;
            if (titleScript == 2) return lineSc == 0 || lineSc == 1;
            if (titleScript == 3) return lineSc == 2;
            if (titleScript == 4) return lineSc == 5 || lineSc == 6;
            return false;
        };
        int main = -1, tot = 0;
        double bestScore = -1;
        for (auto& [k, v] : cnt) tot += v;
        for (auto& [k, v] : cnt) {
            // Break 50/50 bilingual ties using first-line-at-timestamp votes and title/artist script (never arbitrarily pick script 0 = Han!)
            double score = v + firstVotes[k] * 0.6 + (matchesTitle(k) ? std::max(2.0, tot * 0.08) : 0.0);
            if (score > bestScore) { bestScore = score; main = k; }
        }
        if (main >= 0 && tot >= 4) {
            std::vector<Raw> keep;
            std::vector<size_t> keepIdx; std::vector<std::wstring> trOf(raw.size());   // the dropped line's text, kept for the main line it belongs to
            for (size_t i = 0; i < raw.size(); i++) {
                bool drop = false; int owner = -1;
                // In Japanese songs (main == 1), a Kanji-only line (sc == 0) is part of the Japanese lyrics, NOT a Chinese translation!
                bool compatible = (sc[i] == main) || (main == 1 && sc[i] == 0);
                if (sc[i] >= 0 && !compatible)
                    for (size_t j = i >= 3 ? i - 3 : 0; j < std::min(raw.size(), i + 4); j++)
                        if (j != i && (sc[j] == main || (main == 1 && sc[j] == 0)) && std::fabs(raw[j].t - raw[i].t) < 0.6) {
                            drop = true;
                            if (owner < 0 || std::fabs(raw[j].t - raw[i].t) < std::fabs(raw[owner].t - raw[i].t)) owner = (int)j;
                        }
                if (drop && owner >= 0) {
                    std::wstring tt = Trim(raw[i].text);
                    if (!tt.empty()) trOf[owner] += (trOf[owner].empty() ? L"" : L" ") + tt;
                }
                if (!drop) {
                    Raw r = raw[i];
                    // Strip inline "original / translation" when the two halves are clearly in different scripts
                    size_t sl = r.text.find(L" / ");
                    if (sl != std::wstring::npos && sl > 1 && sl + 4 < r.text.size()) {
                        std::wstring left = Trim(r.text.substr(0, sl)), right = Trim(r.text.substr(sl + 3));
                        int slL = LineScriptOf(left), slR = LineScriptOf(right);
                        if (slL >= 0 && slR >= 0 && slL != slR && !(main == 1 && ((slL == 0 && slR == 1) || (slL == 1 && slR == 0)))) {
                            bool keepL = (slL == main || (main == 1 && slL == 0)) || !(slR == main || (main == 1 && slR == 0));
                            r.text = keepL ? left : right;
                            r.tr = keepL ? right : left;
                            r.wt.clear();
                        }
                    }
                    keep.push_back(std::move(r));
                    keepIdx.push_back(i);
                }
            }
            // a translation can sit after its main line in the list, so they are attached once every owner is known
            for (size_t k = 0; k < keep.size(); k++) if (keep[k].tr.empty()) keep[k].tr = trOf[keepIdx[k]];
            raw.swap(keep);
        }
    }
    // merge lines that arrive within 0.35 s of each other
    std::vector<Raw> src;
    for (auto& r : raw) {
        if (!src.empty() && !r.text.empty() && !src.back().text.empty() && r.t - src.back().t < 0.35) {
            src.back().text += L" " + r.text;
            if (!r.tr.empty()) src.back().tr += (src.back().tr.empty() ? L"" : L" ") + r.tr;
            if (!src.back().wt.empty() && !r.wt.empty()) src.back().wt.insert(src.back().wt.end(), r.wt.begin(), r.wt.end());
            else src.back().wt.clear();
            continue;
        }
        src.push_back(r);
    }
    std::vector<Line> out;
    static const std::wregex paren(L"\\(([^)]+)\\)"), parenAll(L"\\s*\\([^)]*\\)\\s*");
    for (size_t i = 0; i < src.size(); i++) {
        Line L;
        L.t = src[i].t;
        L.text = src[i].text;
        std::vector<double> wt = src[i].wt;
        L.trans = src[i].tr;
        std::wstring ad;
        if (L.text.find(L'(') != std::wstring::npos)
            for (std::wsregex_iterator it(L.text.begin(), L.text.end(), paren), end; it != end; ++it) {
                std::wstring a = Trim((*it)[1].str());
                if (!a.empty()) { if (!ad.empty()) ad += L" · "; ad += a; }
            }
        if (!ad.empty()) {
            std::wstring rest = Trim(std::regex_replace(L.text, parenAll, L" "));
            if (!rest.empty()) {
                // Preserve word-level timing by filtering out tokens that lay inside (...) instead of wiping wt!
                auto origToks = Tokenize(L.text);
                auto restToks = Tokenize(rest);
                if (wt.size() == origToks.size() && !restToks.empty()) {
                    std::vector<double> keptWt;
                    int depth = 0;
                    for (size_t k = 0; k < origToks.size(); k++) {
                        int dBefore = depth;
                        for (wchar_t ch : origToks[k]) { if (ch == L'(') depth++; else if (ch == L')' && depth > 0) depth--; }
                        bool inside = dBefore > 0 || origToks[k].find(L'(') != std::wstring::npos || origToks[k].find(L')') != std::wstring::npos;
                        if (!inside) keptWt.push_back(wt[k]);
                    }
                    wt = keptWt.size() == restToks.size() ? std::move(keptWt) : std::vector<double>{};
                } else {
                    wt.clear();
                }
                L.text = rest;
                L.adlib = ad;
            } else {
                L.text = ad; L.adlibOnly = true;
            }
        }
        auto words = Tokenize(L.text);
        double next = i + 1 < src.size() ? src[i + 1].t : L.t + 6;
        auto build = [&](Line& l, const std::vector<std::wstring>& ws, const std::vector<double>& t, double t0, double t1) {
            l.words.clear();
            if (t.size() == ws.size() && !ws.empty()) {
                for (size_t k = 0; k < ws.size(); k++) l.words.push_back({ws[k], t[k], true});
            } else {
                // estimate: spread the words over ~72 % of the gap, weighted by length
                double span = std::min((t1 - t0) * 0.72, ws.size() * 0.42), tot = 0;
                for (auto& w : ws) tot += w.size() + 2;
                double acc = 0;
                for (auto& w : ws) { l.words.push_back({w, t0 + span * acc / std::max(tot, 1.0), false}); acc += w.size() + 2; }
            }
        };
        if (words.size() > 14) {
            bool cjk = std::any_of(L.text.begin(), L.text.end(), IsCJK);
            size_t h = (words.size() + 1) / 2;
            std::vector<std::wstring> A(words.begin(), words.begin() + h), B(words.begin() + h, words.end());
            auto join = [&](const std::vector<std::wstring>& v) { std::wstring s; for (auto& x : v) { if (!s.empty() && !cjk) s += L' '; s += x; } return s; };
            // without word timing, split the time by how much text each half has
            double tMid = wt.size() == words.size() ? wt[h] : L.t + (next - L.t) * (join(A).size() / (double)std::max<size_t>(1, join(words).size()));
            Line a = L, b = L;
            a.text = join(A); b.text = join(B); b.t = tMid; b.adlib.clear(); b.trans.clear();
            build(a, A, wt.size() == words.size() ? std::vector<double>(wt.begin(), wt.begin() + h) : std::vector<double>{}, a.t, tMid);
            build(b, B, wt.size() == words.size() ? std::vector<double>(wt.begin() + h, wt.end()) : std::vector<double>{}, tMid, next);
            out.push_back(a); out.push_back(b);
            continue;
        }
        build(L, words, wt, L.t, next);
        out.push_back(L);
    }
    // chorus = a line that appears more than once (exact or >= 0.75 token similarity so minor punctuation/adlib tweaks still group)
    std::vector<std::wstring> keys(out.size());
    std::map<std::wstring, int> cnt, seen;
    for (size_t i = 0; i < out.size(); i++) {
        if (out[i].text.empty()) continue;
        std::wstring k = Key(out[i].text);
        if (k.empty()) continue;
        // Map near-identical lines (>= 3 tokens, SimN >= 0.75) onto the first canonical key
        for (auto& [ek, _] : cnt) {
            if (ek != k && ek.size() >= 8 && k.size() >= 8 && SimN(ek, k) >= 0.75) { k = ek; break; }
        }
        keys[i] = k;
        cnt[k]++;
    }
    for (size_t i = 0; i < out.size(); i++) {
        if (keys[i].empty()) continue;
        out[i].chorus = cnt[keys[i]] > 1 && Tokenize(out[i].text).size() >= 2;
        out[i].rep = seen[keys[i]]++;
    }
    MarkSections(out);
    // long instrumental gaps get a designed break instead of a stale line
    std::vector<Line> fin;
    for (size_t i = 0; i < out.size(); i++) {
        fin.push_back(out[i]);
        if (!estimated && !out[i].text.empty() && i + 1 < out.size() && out[i + 1].t - out[i].t > 9) {
            Line br;
            br.t = out[i].t + std::min(6.0, Tokenize(out[i].text).size() * 0.45 + 2.5);
            br.inst = true;
            fin.push_back(br);
        }
    }
    return fin;
}

// ---------------------------------------------------------------- disk cache

// %APPDATA%\overcast\lyrics\<hash>.lrc: "#source|word|estimated|duration|savedAt" then the LRC. "#!none|savedAt" is a
// short-lived miss. Old files with just "#source" still load.
std::mutex g_cacheMu;
std::wstring g_cacheDir = L"*";   // "*" = default under %APPDATA%, empty = no cache

const double kMissTtl = 3 * 3600, kEstTtl = 3 * 86400;
// A saved miss is only trusted by the same set of sources that missed. Bump this whenever a provider is added or
// a matching rule changes, so songs that were not found before are looked up again at once.
const wchar_t* kSourceSet = L"sources-5";   // 5: stricter title/artist/version matching, CJK/Unicode normalisation, bilingual tie-break

// Entries hold the ORIGINAL entry's lyrics and its own duration, never stretched times: whether they fit the track (as is,
// scaled, or not at all) is decided again on every read with the duration the player reports now. Tracks that name a
// version marker get their own file ("|v-1.0" in the key), so "Song - Slowed" and "Song" cannot hand each other's
// entry over; the old unmarked keys keep working for plain tracks.

std::wstring CachePath(const std::wstring& key) {
    std::wstring dir;
    { std::lock_guard<std::mutex> l(g_cacheMu); dir = g_cacheDir; }
    if (dir.empty()) return L"";
    if (dir == L"*") { wchar_t o[MAX_PATH]; dir = GetEnvironmentVariableW(L"OVERCAST_LYRICS_CACHE", o, MAX_PATH) ? std::wstring(o) : AppDataDir() + L"\\lyrics"; }   // env: test runs use a cache of their own
    CreateDirectoryW(dir.c_str(), nullptr);
    uint32_t h = 2166136261u;
    for (wchar_t c : key) { h ^= c; h *= 16777619u; }
    wchar_t b[32]; swprintf_s(b, L"\\%08x.lrc", h);
    return dir + b;
}

struct CacheHit { bool found = false, miss = false, instrumental = false, estimated = false; std::wstring src, lrc, title, artist; double dur = 0; };

std::wstring NoBar(std::wstring s) { for (auto& c : s) if (c == L'|' || c == 10 || c == 13) c = L'/'; return s; }

CacheHit CacheRead(const std::wstring& key) {
    CacheHit h;
    std::wstring p = CachePath(key);
    if (p.empty()) return h;
    std::string data;
    {
        std::lock_guard<std::mutex> l(g_cacheMu);
        FILE* fp = _wfopen(p.c_str(), L"rb");
        if (!fp) return h;
        char buf[16384];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, fp)) > 0) data.append(buf, n);
        fclose(fp);
    }
    std::wstring w = Widen(data);
    size_t nl = w.find(L'\n');
    if (w.rfind(L"#", 0) != 0) return h;
    std::wstring head = w.substr(1, nl == std::wstring::npos ? std::wstring::npos : nl - 1);
    if (!head.empty() && head.back() == L'\r') head.pop_back();
    std::vector<std::wstring> f;
    { std::wstringstream ss(head); std::wstring x; while (std::getline(ss, x, L'|')) f.push_back(x); }
    double now = (double)time(nullptr);
    if (!f.empty() && f[0] == L"!none") {
        double at = f.size() > 1 ? _wtof(f[1].c_str()) : 0;
        bool sameSources = f.size() > 2 && f[2] == kSourceSet;
        bool keyOk = f.size() <= 3 || f[3] == NoBar(key);
        if (sameSources && keyOk && now - at < kMissTtl) { h.found = h.miss = true; }
        return h;
    }
    if (!f.empty() && f[0] == L"!inst") {
        double at = f.size() > 1 ? _wtof(f[1].c_str()) : 0;
        bool sameSources = f.size() > 2 && f[2] == kSourceSet;
        bool keyOk = f.size() <= 3 || f[3] == NoBar(key);
        if (sameSources && keyOk && now - at < kEstTtl) { h.found = h.instrumental = true; }
        return h;
    }
    if (nl == std::wstring::npos || f.empty()) return h;
    // Guard against 32-bit FNV hash collisions when stored key field is present (field 7)
    if (f.size() > 7 && !f[7].empty() && f[7] != NoBar(key)) return h;
    h.src = f[0];
    h.estimated = f.size() > 2 && f[2] == L"1";
    h.dur = f.size() > 3 ? _wtof(f[3].c_str()) : 0;
    if (f.size() > 6) { h.title = f[5]; h.artist = f[6]; }
    double at = f.size() > 4 ? _wtof(f[4].c_str()) : now;
    if (h.estimated && now - at > kEstTtl) return h;   // look again: a synced version may exist by now
    h.lrc = w.substr(nl + 1);
    h.found = true;
    return h;
}

void CacheWrite(const std::wstring& key, const std::wstring& head, const std::wstring& lrc) {
    std::wstring p = CachePath(key);
    if (p.empty()) return;
    static std::atomic<uint32_t> seq{0};
    std::lock_guard<std::mutex> l(g_cacheMu);
    wchar_t suf[32]; swprintf_s(suf, L".%u.%u.tmp", GetCurrentThreadId(), ++seq);
    std::wstring tmp = p + suf;
    FILE* fp = _wfopen(tmp.c_str(), L"wb");
    if (!fp) return;
    std::string s = Narrow(L"#" + head + L"\n" + lrc);
    bool ok = fwrite(s.data(), 1, s.size(), fp) == s.size();
    fclose(fp);
    if (ok) MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING);
    else DeleteFileW(tmp.c_str());
}

// ---------------------------------------------------------------- async service

std::mutex g_mu;
std::wstring g_status;
uint32_t g_reqTrack = 0, g_doneTrack = 0, g_busyTrack = 0;
bool g_ready = false, g_takenThisTrack = false;
Lyrics g_result;
std::shared_ptr<Job> g_job;

void Publish(uint32_t track, Lyrics res, const std::wstring& status) {
    std::lock_guard<std::mutex> l(g_mu);
    if (g_reqTrack != track) return;
    // an upgrade the display never saw the first version of is just the first result
    if (res.upgrade && !(g_doneTrack == track && g_takenThisTrack)) res.upgrade = false;
    {
        double a = -1, b = -1;
        for (auto& l : res.lines) if (!l.inst && !l.text.empty()) { if (a < 0) a = l.t; b = l.t; }
        LOG("lyrics deliver: %s | scale %.3f | %s | %s | %zu lines, first %.2f s, last %.2f s, duration %.1f s", Narrow(res.source).c_str(), res.scale,
            res.estimated ? "ESTIMATED" : res.lines.empty() ? "none" : "timed", res.upgrade ? "upgrade" : "first", res.lines.size(), a, b, res.duration);
    }
    if (g_doneTrack != track) g_takenThisTrack = false;
    g_result = std::move(res); g_doneTrack = track; g_ready = true; g_status = status;
}

// scale != 1: case A, a uniform speed change. EVERY time (lines, words; sections, breaks and the duration follow from them)
// is multiplied; the cached/candidate data stays untouched.
Lyrics Build(const Cand& c, int revision, bool estimated = false, double scale = 1, int titleScript = -1) {
    Lyrics r;
    std::vector<Raw> raw = c.raw;
    if (scale != 1) for (auto& x : raw) { x.t *= scale; for (auto& w : x.wt) w *= scale; }
    r.lines = Prepare(raw, estimated, titleScript);
    r.estimated = estimated;
    r.wordSynced = c.word;
    r.source = c.src + (c.word ? L" · word-synced" : L"");
    if (scale != 1) { wchar_t b[48]; swprintf_s(b, L" · stretched x%.2f", scale); r.source += b; }
    r.scale = scale;
    r.duration = c.dur * scale;
    r.revision = revision;
    r.upgrade = revision > 0;
    r.matchTitle = c.title; r.matchArtist = c.artist;
    return r;
}

// tier 0: the timing fits the track as it is. 1: it fits after one uniform speed factor (case A, `scale`). 2: another
// arrangement of the song (case B): the words are right, the timing is not, so it is delivered untimed (estimated).
struct Pick { CandP c; double rank = 0; int tier = -1; double scale = 1; };

bool Fits(const Job& j, const Cand& c, double dur, bool* lenient = nullptr) {
    if (lenient) *lenient = false;
    if (dur <= 0) return true;
    // Speed-changed track + duration-less candidate without speed marker (e.g. QQ): do NOT claim tier 0 over stretched tier-1!
    if (j.ver.speed != 0 && c.dur <= 0 && c.ver.speed != j.ver.speed) return false;
    if (c.dur > 0) {
        double d = dur - c.dur, tol = std::max(10.0, dur * 0.03);
        if (j.ver.arr && !(c.ver.arr & j.ver.arr)) tol *= 0.6;
        if (!(j.video && d > 0 && d < 100) && std::fabs(d) > tol) {
            if (!(!j.ver.speed && !j.ver.arr && d > tol && d <= 30)) return false;
            if (lenient) *lenient = true;
        }
    }
    return !(c.raw.size() >= 4 && c.lastT > dur + 3);
}

double SpeedRatio(const Job& j, const Cand& c, double dur) {
    if (dur <= 0 || c.dur <= 0 || c.raw.size() < 6 || c.ver.speed) return 0;
    double r = dur / c.dur, last = c.lastT * r;
    double minTail = j.ver.speed ? 0.35 : 0.60;   // marked speed-edits with long outros still stretch cleanly
    if (last > dur + 2 || last < dur * minTail) return 0;
    if (j.ver.speed) return (j.ver.speed < 0 ? r >= 1.05 && r <= 1.55 : r >= 0.62 && r <= 0.95) ? r : 0;
    if (j.ver.arr || j.na.empty() || c.even || r > 0.92 || r < 0.65) return 0;
    if (c.lastT <= dur + 3) return 0;   // the original's last line would not even fit the track: its timing is provably wrong
    double f = 1 / r;                   // canonical speed-up rates (x1.1..x1.5) OR semitone pitch-shift ratios 2^(k/12) within 1.2 %
    static const double rates[] = {1.10, 1.12246, 1.15, 1.18921, 1.20, 1.25, 1.25992, 1.30, 1.33484, 1.35, 1.40, 1.41421, 1.50};
    if (std::none_of(std::begin(rates), std::end(rates), [&](double x) { return std::fabs(f / x - 1) <= 0.012; })) return 0;
    return SimN(c.nt, j.nt) >= 1 && SimN(c.na, j.na) >= 0.8 ? r : 0;
}

Pick Eval(const Job& j, const CandP& c, double dur) {
    Pick p; p.c = c;
    double thr = Threshold(j), s = Score(*c, j, dur), s0 = Score(*c, j, 0);
    bool len = false;
    if (s > thr && Fits(j, *c, dur, &len)) { p.tier = 0; p.rank = s - Penalty(*c, dur) - (len ? 1.0 : 0); return p; }
    if (dur <= 0) return p;
    if (!j.na.empty() && s0 > thr + 1.1) {
        double r = SpeedRatio(j, *c, dur);
        if (r > 0) { p.tier = 1; p.scale = r; p.rank = s0 + 0.8 - Penalty(*c, c->dur); return p; }
        p.tier = 2; p.rank = s0 - Penalty(*c, 0);
    }
    return p;
}

std::vector<Pick> Rank(Job& j, double dur) {
    std::vector<CandP> cs;
    { std::lock_guard<std::mutex> l(j.mu); cs = j.cands; }
    std::vector<Pick> out;
    for (auto& c : cs) { Pick p = Eval(j, c, dur); if (p.tier >= 0) out.push_back(p); }
    // title only, no artist: the artist most sources agree on is most likely the famous original, not a cover
    if (j.na.empty()) {
        std::map<std::wstring, int> votes;
        for (auto& p : out) votes[p.c->na]++;
        for (auto& p : out) p.rank += 0.25 * std::min(votes[p.c->na] - 1, 4);
    }
    // Consensus: two sources whose shared lines start at the same times (within 0.4 s) back each other up; an entry whose
    // timing disagrees with two that agree is probably shifted (an intro cut, a different master) and drops back.
    {
        size_t n = out.size();
        std::vector<int> agree(n, 0), disagree(n, 0);
        auto compare = [](const Cand& a, const Cand& b) -> int {   // 1 agree, -1 disagree, 0 too little in common
            std::vector<double> dts;
            for (auto& [t, at] : a.sig)
                for (auto& [u, bt] : b.sig) if (t == u) { dts.push_back(bt - at); break; }
            if (dts.size() < 6) return 0;
            std::vector<double> sd = dts;
            std::nth_element(sd.begin(), sd.begin() + sd.size() / 2, sd.end());
            double med = sd[sd.size() / 2];
            size_t close = std::count_if(dts.begin(), dts.end(), [&](double d) { return std::fabs(d - med) < 0.4; });
            if (std::fabs(med) < 0.4 && close >= dts.size() * 0.7) return 1;
            return std::fabs(med) > 1.0 ? -1 : 0;
        };
        for (size_t i = 0; i < n; i++)
            for (size_t k = i + 1; k < n; k++) {
                if (out[i].tier != 0 || out[k].tier != 0) continue;
                int v = compare(*out[i].c, *out[k].c);
                if (v > 0) { agree[i]++; agree[k]++; }
                else if (v < 0) { disagree[i]++; disagree[k]++; }
            }
        int maxAgree = n ? *std::max_element(agree.begin(), agree.end()) : 0;
        for (size_t i = 0; i < n; i++) {
            if (out[i].tier != 0) continue;
            out[i].rank += 0.2 * std::min(agree[i], 3);
            if (agree[i] == 0 && disagree[i] >= 2 && maxAgree >= 1) out[i].rank -= 0.8;
        }
    }
    // Smooth ranking: word-synced clean tier-0 gets a modest +0.35 bonus (no 0.5-point cliff!)
    std::stable_sort(out.begin(), out.end(), [](const Pick& a, const Pick& b) {
        if (a.tier != b.tier) return a.tier < b.tier;
        // the word bonus grows with how many lines actually carry word timing
        double ra = a.rank + (a.c->word && a.tier == 0 ? 0.15 + 0.3 * a.c->wordFrac : 0.0);
        double rb = b.rank + (b.c->word && b.tier == 0 ? 0.15 + 0.3 * b.c->wordFrac : 0.0);
        if (std::fabs(ra - rb) > 0.05) return ra > rb;
        if (a.c->word != b.c->word) return a.c->word;
        return a.c->prio < b.c->prio;
    });
    return out;
}

Lyrics Make(const Job& j, const Pick& p, int revision, double dur) {
    if (p.tier != 2) return Build(*p.c, revision, false, p.scale, j.titleScript);
    Cand e = *p.c;
    std::wstring plain;
    for (auto& x : e.raw) plain += x.text + L"\n";   // an empty text = an instrumental marker = a verse break
    e.lrc = EstimateLrc(plain, dur); e.dur = dur; e.lf.clear();
    Prep(e, j);
    wchar_t note[96]; swprintf_s(note, L" · different version (%.0f s vs %.0f s)", p.c->dur, dur);   // lyrics entry vs track
    Lyrics r;
    if (e.raw.size() > 2) r = Build(e, revision, true, 1, j.titleScript);
    r.estimated = true; r.revision = revision; r.upgrade = revision > 0; r.duration = dur;
    r.matchTitle = p.c->title; r.matchArtist = p.c->artist;
    r.source = p.c->src + note;
    return r;
}

void Fetch(std::shared_ptr<Job> job) {
    Job& j = *job;
    const uint32_t track = j.track;
    struct Done { uint32_t t; ~Done() { std::lock_guard<std::mutex> l(g_mu); if (g_busyTrack == t) g_busyTrack = 0; } } done{track};
    auto setStatus = [&](const std::wstring& s) { std::lock_guard<std::mutex> l(g_mu); if (g_reqTrack == track) g_status = s; };
    auto current = [&] { std::lock_guard<std::mutex> l(g_mu); return g_reqTrack == track; };
    std::wstring key = Norm(MainArtist(j.artist)) + L"|" + Norm(Clean(j.title));
    const int failAtStart = g_httpFail.load();
    // an altered version must not share its entry with the original (see kSourceSet)
    if (j.ver.speed || j.ver.arr) key += L"|v" + std::to_wstring(j.ver.speed) + L"." + std::to_wstring(j.ver.arr);

    // The duration often arrives a moment after the title: take it from the media session. durPending = the session
    // knows this track but has no duration for it yet, so one is worth waiting for (a few seconds at most).
    bool durPending = j.lateDur;
    double lastPoll = -1;
    auto pollDur = [&](double now) {
        if (j.dur > 0) { durPending = false; return; }
        if (now - lastPoll < 0.15) return;
        lastPoll = now;
        NowPlaying np = media::Snapshot();
        if (np.valid && np.trackId == track) { if (np.duration > 0) { j.dur = np.duration; durPending = false; } else durPending = true; }
    };
    auto waitDur = [&](double maxSec) {
        double t0 = NowSeconds();
        for (;;) {
            pollDur(NowSeconds() - j.t0);
            if (j.dur > 0 || !durPending || NowSeconds() - t0 >= maxSec || !current()) return;
            Sleep(30);
        }
    };

    // seen before: instant, no network. The entry is the original's lyrics with its own duration; whether it fits THIS
    // track (as is / stretched / another version) is decided now, with the duration known now, exactly like a fresh result.
    CacheHit hit = CacheRead(key);
    if (hit.found) {
        if (hit.miss) { Publish(track, Lyrics{}, L"no synced lyrics · saved"); return; }
        if (hit.instrumental) { Publish(track, Lyrics{}, L"instrumental · saved"); return; }
        Cand c; c.src = hit.src; c.lrc = hit.lrc; c.dur = hit.dur;
        c.title = hit.title.empty() ? j.title : hit.title; c.artist = hit.title.empty() ? j.artist : hit.artist;
        NormCand(c);
        Prep(c, j);
        if (c.raw.size() > 2 && hit.estimated) {
            Lyrics r = Build(c, 0, true, 1, j.titleScript);
            r.estimated = true;
            r.source = c.src + L" · plain · estimated timing · saved";
            std::wstring st = r.source;
            Publish(track, std::move(r), st);
            return;
        }
        if (c.raw.size() > 2) {
            auto cp = std::make_shared<Cand>(std::move(c));
            pollDur(0);
            if (j.ver.speed || j.ver.arr) waitDur(1.5);   // a marked version: do not flash the original's timing first
            Pick p = Eval(j, cp, j.dur);
            // Only short-circuit cache when it genuinely fits (tier 0) or stretches a speed-marked track (tier 1) — never lock in a tier-2 mismatch without checking network!
            if (p.tier == 0 || (p.tier == 1 && j.ver.speed != 0)) {
                auto show = [&](const Pick& q, int rev) {
                    if (q.tier < 0) { Lyrics w; w.upgrade = true; w.revision = 1; Publish(track, std::move(w), L"no synced lyrics · other version"); return; }   // withdrawn
                    Lyrics r = Make(j, q, rev, j.dur);
                    r.source += L" · saved";
                    std::wstring st = r.source;
                    Publish(track, std::move(r), st);
                };
                show(p, 0);
                waitDur(3);   // shown before the duration was known: check it again when it arrives
                if (j.dur > 0) { Pick q = Eval(j, cp, j.dur); if (q.tier != p.tier || std::fabs(q.scale - p.scale) > 1e-6) { LOG("lyrics: cached entry re-checked with the duration: tier %d -> %d", p.tier, q.tier); show(q, 1); } }
                return;
            }
        }
    }
    setStatus(L"finding lyrics…");

    // every provider and query variant at once; no waiting for the duration (it re-ranks when it arrives)
    auto launch = [&](const wchar_t* name, std::function<void(Job&)> fn) {
        std::wstring nm = name;
        { std::lock_guard<std::mutex> l(j.mu); j.running++; j.runningBy[nm]++; }
        std::thread([job, fn, nm, ref = std::make_shared<WorkerRef>()] {
            try { fn(*job); } catch (...) {}
            std::lock_guard<std::mutex> l(job->mu);
            job->running--; job->runningBy[nm]--; job->changes++;
            job->timing[nm] = std::max(job->timing[nm], NowSeconds() - job->t0);
            job->cv.notify_all();
        }).detach();
    };
    if (!getenv("OVERCAST_LYRICS_PLAIN_ONLY")) {   // test hook: exercise the estimated-timing fallback
        for (auto& p : LrclibPaths(j)) launch(L"lrclib", [p](Job& jj) { LrclibQuery(jj, p); });
        if (const char* xq = getenv("OVERCAST_LYRICS_EXTRA_QUERY")) { std::wstring p = L"search?q=" + Enc(Widen(xq)); launch(L"lrclib", [p](Job& jj) { LrclibQuery(jj, p); }); }   // test hook: also pull in a family of entries
        launch(L"netease", ProvNetease);
        launch(L"kugou", ProvKugou);
        launch(L"qq", ProvQQ);
    }
    // plain-text sources: only ever used when no synced lyrics exist, and never waited for
    launch(L"genius", ProvGenius);
    launch(L"ovh", ProvOvh);

    // best plain-text candidate so far: instrumental marker or lyrics to spread with estimated timing
    auto bestPlain = [&](double dur, double& score) {
        std::vector<CandP> plains;
        { std::lock_guard<std::mutex> l(j.mu); plains = j.plains; }
        CandP bp;
        score = Threshold(j);
        for (auto& p : plains) {
            double s = Score(*p, j, dur) + (p->instrumental ? 0.01 : 0) - p->prio * 0.001;   // ties: lrclib, genius, lyrics.ovh
            if (s > score) { score = s; bp = p; }
        }
        return bp;
    };

    CandP cur, plainShown;
    Cand estCand;                 // the estimated-timing lyrics actually shown (for the cache)
    bool upgraded = false, verdict = false, looseLaunched = false, instrumental = false;
    int curTier = 0; double curScale = 1;   // what was delivered for `cur`: as is / stretched / another version
    double firstSeen = -1;
    int lastChanges = -1;
    auto deliver = [&](const Pick& p, int rev, double dur, const char* why) {
        cur = p.c; curTier = p.tier; curScale = p.scale;
        Lyrics r = Make(j, p, rev, dur);
        LOG("lyrics pick (%s): %s '%s' / '%s' entry %.0f s, track %.0f s -> tier %d%s scale %.3f rank %.2f", why, Narrow(p.c->src).c_str(), Narrow(p.c->title).c_str(), Narrow(p.c->artist).c_str(),
            p.c->dur, dur, p.tier, p.tier == 0 ? " (fits)" : p.tier == 1 ? " (stretched)" : " (different version)", p.scale, p.rank);
        std::wstring st = r.source;
        Publish(track, std::move(r), st);
    };
    double lastDur = -1;
    std::vector<Pick> ranked;
    for (;;) {
        bool allDone, syncedDone;
        int changes;
        {
            std::unique_lock<std::mutex> l(j.mu);
            j.cv.wait_for(l, std::chrono::milliseconds(30), [&] { return j.changes != lastChanges || j.running == 0; });
            allDone = j.running == 0;
            syncedDone = j.running == j.runningBy[L"ovh"] + j.runningBy[L"genius"];   // only plain-text sources still out
            changes = j.changes;
        }
        {
            std::lock_guard<std::mutex> l(g_mu);
            if (g_reqTrack != track) { j.cancel = true; return; }
        }
        double now = NowSeconds() - j.t0;
        pollDur(now);
        double dur = j.dur;
        if (changes != lastChanges || dur != lastDur) { ranked = Rank(j, dur); lastChanges = changes; lastDur = dur; }
        const Pick* best = ranked.empty() ? nullptr : &ranked[0];
        // a title that names a version (slowed, remix ...) while the duration is still on its way: the first result
        // would be judged without it, so it waits (at most 1.5 s) rather than flash the original's timing
        bool hold = dur <= 0 && durPending && (j.ver.speed || j.ver.arr) && now < 1.5;
        if (!cur && best && firstSeen < 0) firstSeen = now;
        if (!cur && best && !hold) {
            // clearly the right song: show it now, word-synced or not (a word-timed version that turns up later
            // comes as the one upgrade). A doubtful match gets half a second for something better to arrive.
            bool confident = best->tier == 0 && best->rank >= 4.4;   // a stretched / "another version" verdict waits for a fitting entry to turn up
            if (confident || now - firstSeen >= 0.5 || syncedDone) deliver(*best, 0, dur, "first");
        } else if (cur) {
            const Pick* mine = nullptr;
            for (auto& p : ranked) if (p.c == cur) { mine = &p; break; }
            // The duration arrived after the result went out and shows it is not what was delivered (original timing
            // for a slowed track, ...): replace it, whatever the upgrade budget. Also when a fitting entry turns up
            // after one that did not fit.
            bool stale = !mine || mine->tier != curTier || std::fabs(mine->scale - curScale) > 1e-6;
            bool tierUp = best && mine && best->c != cur && best->tier < mine->tier;
            bool better = false;
            if (best && best->c != cur && !upgraded && mine) {
                double bestEff = best->rank + (best->c->word && best->tier == 0 ? 0.35 : 0.0);
                double mineEff = mine->rank + (cur->word && mine->tier == 0 ? 0.35 : 0.0);
                better = (best->c->word && !cur->word && best->rank >= mine->rank - 0.35) || bestEff >= mineEff + 1.2;
            }
            if (!best && !mine) {   // nothing left that fits at all: take the lyrics back
                cur.reset();
                Lyrics w; w.upgrade = true; w.revision = 1;
                Publish(track, std::move(w), L"no synced lyrics · other version");
            } else if (best && (stale || tierUp || better)) {
                if (!stale && !tierUp) upgraded = true;
                deliver(*best, 1, dur, stale ? "duration" : tierUp ? "fits" : "better");
            }
        }
        // If an exact LRCLIB instrumental record (title + artist + duration match) arrived and any synced match is weak/tier>0, trust instrumental!
        if (!instrumental && syncedDone) {
            double ps;
            CandP bp = bestPlain(dur, ps);
            if (bp && bp->instrumental && ps >= 5.2 && (!cur || curTier > 0 || (best && best->rank < 4.5))) {
                cur.reset();
                instrumental = true;
                Publish(track, Lyrics{}, L"instrumental");
            }
        }
        if (!cur && !hold && !instrumental && syncedDone && !looseLaunched && !j.na.empty() && !getenv("OVERCAST_LYRICS_PLAIN_ONLY")) {
            // nothing synced under the full name: one looser LRCLIB pass by title alone, artist matched fuzzily
            looseLaunched = true;
            std::wstring path = L"search?q=" + Enc(Clean(j.title));
            launch(L"lrclib", [path](Job& jj) { LrclibQuery(jj, path); });
            continue;
        }
        if (!cur && !hold && syncedDone && !plainShown && !instrumental) {
            // the synced sources are through: the verdict goes out now, the plain-text sources never hold it up
            double ps;
            CandP bp = bestPlain(dur, ps);
            if (bp && bp->instrumental && ps >= 4.4) {
                instrumental = true;
                Publish(track, Lyrics{}, L"instrumental");
            } else if (bp && !bp->instrumental) {
                double d = dur > 0 ? dur : bp->dur;
                Cand c = *bp;
                c.lrc = EstimateLrc(c.plain, d);
                c.dur = d;
                Prep(c, j);
                if (c.raw.size() > 2) {
                    plainShown = bp;
                    estCand = c;
                    Lyrics r = Build(c, 0, true, 1, j.titleScript);
                    r.source = c.src + L" · plain · estimated timing";
                    std::wstring st = r.source;
                    Publish(track, std::move(r), st);
                }
            }
            if (!plainShown && !instrumental && !verdict) {
                verdict = true;
                Publish(track, Lyrics{}, L"no synced lyrics · looking for plain text");
            }
        }
        // Only stop early on a high-confidence tier-0 word-synced exact match (never cancel LRCLIB for a shaky tier-1/low-rank word match)
        bool waitDur = (cur || hold) && dur <= 0 && durPending && now < 3.0;
        if (waitDur && allDone) Sleep(20);
        if (!waitDur && cur && cur->word && curTier == 0 && !ranked.empty() && ranked[0].c == cur && ranked[0].tier == 0 && ranked[0].rank >= 5.2) break;
        if (now > 10 || (!waitDur && (allDone || (cur && syncedDone) || plainShown || instrumental))) break;
    }
    j.cancel = true;   // stragglers stop before their next request
    if (getenv("OVERCAST_LYRICS_DEBUG"))
        for (auto& p : ranked) LOG("lyrics cand: tier %d rank %.2f scale %.3f | %s '%s' / '%s' | %.0f s, last line %.1f s, %zu lines%s", p.tier, p.rank, p.scale, Narrow(p.c->src).c_str(),
            Narrow(p.c->title).c_str(), Narrow(p.c->artist).c_str(), p.c->dur, p.c->lastT, p.c->raw.size(), p.c->word ? ", word" : "");
    {
        std::lock_guard<std::mutex> l(g_mu);
        if (g_reqTrack != track) return;
    }
    // Cache the best ranked candidate (may be better than cur if upgrade budget was already spent)
    CandP toCache = (!ranked.empty() && ranked[0].tier <= 1) ? ranked[0].c : cur;
    if (instrumental) {
        CacheWrite(key, L"!inst|" + std::to_wstring((long long)time(nullptr)) + L"|" + kSourceSet + L"|" + NoBar(key), L"");
    } else if (toCache) {
        wchar_t h[160]; swprintf_s(h, L"%s|%d|0|%.1f|%lld|", toCache->src.c_str(), toCache->word ? 1 : 0, toCache->dur, (long long)time(nullptr));
        CacheWrite(key, h + NoBar(toCache->title) + L"|" + NoBar(toCache->artist) + L"|" + NoBar(key), toCache->lrc);
    } else if (plainShown) {
        wchar_t h[160]; swprintf_s(h, L"%s|0|1|%.1f|%lld|", estCand.src.c_str(), estCand.dur, (long long)time(nullptr));
        CacheWrite(key, h + NoBar(estCand.title) + L"|" + NoBar(estCand.artist) + L"|" + NoBar(key), estCand.lrc);
    } else {
        if (verdict) setStatus(L"no synced lyrics");
        else Publish(track, Lyrics{}, L"no synced lyrics");
        // a miss is only remembered when every source really answered; offline or rate-limited: try again next time
        if (g_httpFail.load() == failAtStart) CacheWrite(key, L"!none|" + std::to_wstring((long long)time(nullptr)) + L"|" + kSourceSet + L"|" + NoBar(key), L"");
        else LOG("lyrics: not saving the miss (%d failed requests during the search)", g_httpFail.load() - failAtStart);
    }
}

// ---------------------------------------------------------------- keeping connections warm

// A song change minutes after the last one would otherwise pay DNS + TCP + TLS (+ HTTP/2 setup) to every
// provider again: 0.3-1.5 s for the far-away ones. While music plays, a HEAD request tops up each connection
// shortly before the server would drop it. idle = how long that server keeps an idle connection open,
// measured with --lyrics-idle-probe (WinHTTP's own pool is not the limit).
struct WarmHost { const wchar_t* url; bool browser; double idle; std::atomic<bool> busy{false}; };
WarmHost g_warm[] = {
    // measured 2026-12: still reused after 60 s, gone after 90 s / still reused after 45 s, gone after 60 s
    {L"https://lrclib.net/api/", false, 60},
    {L"https://music.163.com/", false, 45},
    {L"https://lyrics.kugou.com/", false, 60},
    {L"https://c.y.qq.com/", false, 45},
    {L"https://genius.com/api/", true, 45},
    {L"https://api.lyrics.ovh/", false, 60},
};
std::atomic<int> g_playingOverride{-1};   // bench: pretend music is playing (1) instead of asking the media session
std::atomic<bool> g_started{false};
std::mutex g_warmMu;
std::condition_variable g_warmCv;
std::thread g_warmThread;

std::wstring HostKey(const WarmHost& h) {
    URL_COMPONENTS uc{sizeof uc};
    wchar_t host[256]; uc.lpszHostName = host; uc.dwHostNameLength = 256;
    if (!WinHttpCrackUrl(h.url, 0, 0, &uc)) return {};
    return std::wstring(host, uc.dwHostNameLength) + (h.browser ? L"#b" : L"");
}

void Touch(WarmHost& h) {
    if (g_shuttingDown) return;
    if (wcsstr(h.url, L"lrclib") && NowSeconds() < g_lrclibPauseUntil) return;   // it asked us to back off
    if (h.busy.exchange(true)) return;
    std::thread([&h, ref = std::make_shared<WorkerRef>()] {
        HttpOpt o; o.head = true; o.browser = h.browser; o.timeoutMs = 5000;
        if (!g_shuttingDown) Http(h.url, o);
        h.busy = false;
    }).detach();
}

void WarmLoop() {
    for (auto& h : g_warm) Touch(h);   // app start: resolve names and open the connections right away
    bool wasPlaying = false;
    while (!g_shuttingDown) {
        {
            std::unique_lock<std::mutex> lk(g_warmMu);
            g_warmCv.wait_for(lk, std::chrono::seconds(2), [] { return g_shuttingDown.load(); });
        }
        if (g_shuttingDown) break;
        bool playing;
        if (g_playingOverride >= 0) playing = g_playingOverride > 0;
        else { NowPlaying np = media::Snapshot(); playing = np.valid && np.playing; }
        if (playing) {
            double now = NowSeconds();
            for (auto& h : g_warm) {
                double used;
                { std::lock_guard<std::mutex> l(g_hostMu); used = g_hostUsed[HostKey(h)]; }
                // a few seconds before the server's idle limit (or at once when playback just resumed)
                if (now - used > h.idle - std::clamp(h.idle * 0.25, 3.0, 15.0) || (!wasPlaying && now - used > h.idle * 0.5)) Touch(h);
            }
        }
        wasPlaying = playing;
    }
}
}

std::vector<std::wstring> Tokenize(const std::wstring& text) {
    bool cjk = std::any_of(text.begin(), text.end(), IsCJK);
    if (!cjk) return Split(text);
    // CJK has no spaces: group characters in twos so a line isn't 30 one-character units
    std::vector<std::wstring> out;
    std::wstring cur;
    bool curCjk = false;
    for (wchar_t c : text) {
        if (IsUniSpace(c)) { if (!cur.empty()) { out.push_back(cur); cur.clear(); } continue; }
        if (iswpunct(c) && !cur.empty()) { cur += c; continue; }
        // a Latin word next to CJK ("사랑해baby", "我爱you") stays whole and separate: flush where the script changes
        bool k = IsCJK(c);
        if (!cur.empty() && k != curCjk) { out.push_back(cur); cur.clear(); }
        curCjk = k;
        cur += c;
        if (k && cur.size() >= 2) { out.push_back(cur); cur.clear(); }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

bool IsSmallWord(const std::wstring& w) {
    static const std::set<std::wstring> smallWords = {L"a", L"an", L"the", L"to", L"of", L"in", L"on", L"at", L"by", L"for", L"and", L"or", L"but", L"so", L"if",
        L"is", L"am", L"are", L"was", L"be", L"i", L"my", L"me", L"you", L"your", L"we", L"our", L"it", L"its", L"it's", L"i'm", L"i'll", L"you're", L"that",
        L"this", L"with", L"from", L"as", L"up", L"oh", L"ooh", L"yeah", L"no", L"do", L"don't", L"can", L"just", L"like"};
    std::wstring k;
    for (wchar_t c : Lower(w)) if (IsUniAlpha(c) || c == L'\'') k += c;
    return smallWords.count(k) > 0;
}

void Request(uint32_t trackId, const std::wstring& title, const std::wstring& artist, const std::wstring& album, double duration) {
    auto job = std::make_shared<Job>();
    job->track = trackId;
    job->rawTitle = title; job->rawArtist = artist; job->album = album;
    auto [t, a] = FixMeta(title, artist);
    job->title = t; job->artist = a;
    job->nt = Norm(Clean(t)); job->na = Norm(MainArtist(a));
    job->naFull = NormRaw(a);
    job->nAlbum = Norm(album);
    job->nraw = NormRaw(title);   // keeps brackets and post-dash text so inT can spot artists in upload titles
    job->ntRaw = Norm(Clean(title));
    job->titleScript = ScriptClass(job->nt + L" " + job->na);
    job->ver = VersionOf(title);   // from the raw title: FixMeta and Clean() cut the marker off
    static const std::wregex vid(L"official\\s*(?:music\\s*)?video|music\\s*video|lyrics?\\s*video|\\bm/?v\\b|visuali[sz]er", std::regex::icase);
    job->video = std::regex_search(title, vid);
    job->dur = duration;
    if (getenv("OVERCAST_LYRICS_LATE_DUR") && duration > 0) {   // test hook: the duration arrives N ms after the request, as from a media session
        job->dur = 0; job->lateDur = true;
        std::thread([trackId, duration, ms = atoi(getenv("OVERCAST_LYRICS_LATE_DUR"))] { Sleep(ms); SetDuration(trackId, duration); }).detach();
    }
    job->t0 = NowSeconds();
    {
        std::lock_guard<std::mutex> l(g_mu);
        if (g_job) g_job->cancel = true;
        g_job = job;
        g_reqTrack = trackId;
        g_busyTrack = trackId;
        g_ready = false;
        g_status = L"";
    }
    std::thread([job, ref = std::make_shared<WorkerRef>()] { Fetch(job); }).detach();
}

void SetDuration(uint32_t trackId, double duration) {
    std::lock_guard<std::mutex> l(g_mu);
    if (g_job && g_job->track == trackId && duration > 0) { g_job->dur = duration; std::lock_guard<std::mutex> l2(g_job->mu); g_job->changes++; g_job->cv.notify_all(); }
}

bool Take(uint32_t trackId, Lyrics& out) {
    std::lock_guard<std::mutex> l(g_mu);
    if (!g_ready || g_doneTrack != trackId) return false;
    out = g_result;
    g_ready = false;
    g_takenThisTrack = true;
    return true;
}

std::wstring Status() {
    std::lock_guard<std::mutex> l(g_mu);
    return g_status;
}

bool Busy(uint32_t trackId) { std::lock_guard<std::mutex> l(g_mu); return g_busyTrack == trackId; }

void Start() {
    if (g_started.exchange(true)) return;
    g_shuttingDown = false;
    g_warmThread = std::thread(WarmLoop);
}

void Stop() {
    g_shuttingDown = true;
    {
        std::lock_guard<std::mutex> l(g_mu);
        if (g_job) g_job->cancel = true;
    }
    g_warmCv.notify_all();
    if (g_warmThread.joinable()) g_warmThread.join();
    g_started = false;
    // let running requests finish (they all carry timeouts and check g_shuttingDown); if some are still stuck,
    // leave the sessions open rather than closing handles under them: the process is exiting anyway
    std::unique_lock<std::mutex> l(g_workMu);
    if (g_workCv.wait_for(l, std::chrono::milliseconds(1500), [] { return g_workers == 0; })) { l.unlock(); CloseSessions(); }
    else LOG("lyrics: %d workers still running at shutdown", g_workers);
}

// How long each provider keeps an idle connection: per (host, wait) a private session makes a request, waits,
// makes another and checks whether the same local socket served both.
int ProbeIdle() {
    const double waits[] = {5, 15, 30, 45, 60, 90, 120, 180, 240};
    std::mutex mu;
    std::vector<std::thread> th;
    for (auto& h : g_warm)
        for (double w : waits)
            th.emplace_back([&h, w, &mu] {
                HttpOpt o; o.head = true; o.browser = h.browser; o.timeoutMs = 8000;
                o.session = OpenSession(h.browser ? kBrowserUA : L"overcast/1.0");
                int p1 = -1, p2 = -1; DWORD s1 = 0, s2 = 0;
                double t0 = NowSeconds();
                o.localPort = &p1; o.status = &s1; Http(h.url, o);
                double cold = NowSeconds() - t0;
                Sleep((DWORD)(w * 1000));
                t0 = NowSeconds();
                o.localPort = &p2; o.status = &s2; Http(h.url, o);
                double again = NowSeconds() - t0;
                std::lock_guard<std::mutex> l(mu);
                LOG("idle-probe %-28s wait %4.0f s: %s (ports %d/%d, status %lu/%lu, first %.3f s, second %.3f s)", Narrow(h.url).c_str(), w,
                    p1 > 0 && p1 == p2 ? "REUSED" : "new connection", p1, p2, s1, s2, cold, again);
                WinHttpCloseHandle(o.session);
            });
    for (auto& t : th) t.join();
    return 0;
}

int Bench(const std::wstring& path, const std::wstring& cacheDir, double gap, bool warm) {
    { std::lock_guard<std::mutex> l(g_cacheMu); g_cacheDir = cacheDir; }
    if (warm) { g_playingOverride = 1; Start(); Sleep(3000); }   // like the app: connections opened at start, kept warm while playing
    std::ifstream f(path, std::ios::binary);
    if (!f) { LOG("bench: cannot open %s", Narrow(path).c_str()); return 1; }
    struct Song { std::wstring artist, title; double dur; };
    std::vector<Song> songs;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() >= 3 && (unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF) line.erase(0, 3);
        if (line.empty() || line[0] == '#') continue;
        std::wstring w = Widen(line);
        size_t a = w.find(L'\t'), b = a == std::wstring::npos ? a : w.find(L'\t', a + 1);
        if (a == std::wstring::npos) continue;
        songs.push_back({w.substr(0, a), w.substr(a + 1, b == std::wstring::npos ? std::wstring::npos : b - a - 1), b == std::wstring::npos ? 0 : _wtof(w.substr(b + 1).c_str())});
    }
    std::vector<double> firsts, verdicts;
    int hits = 0, words = 0, est = 0, hangs = 0, upgrades = 0;
    for (size_t k = 0; k < songs.size(); k++) {
        auto& s = songs[k];
        uint32_t id = 50000 + (uint32_t)k;
        double t0 = NowSeconds(), tFirst = -1, tFinal = -1, tVerdict = -1;
        Request(id, s.title, s.artist, L"", s.dur);
        Lyrics first, last;
        bool got = false, hung = false;
        for (;;) {
            Lyrics ly;
            if (Take(id, ly)) {
                got = true; tFinal = NowSeconds() - t0; last = ly;
                if (tVerdict < 0) tVerdict = tFinal;   // the user sees lyrics or "no synced lyrics" from here on
                if (!ly.lines.empty() && tFirst < 0) { tFirst = tFinal; first = ly; }
                upgrades += ly.upgrade;
            }
            if (got && !Busy(id)) break;
            if (NowSeconds() - t0 > 30) { hung = true; break; }
            Sleep(2);
        }
        if (!Busy(id)) tFinal = NowSeconds() - t0;
        bool hit = !last.lines.empty();
        hits += hit; words += last.wordSynced; est += last.estimated; hangs += hung;
        if (tFirst >= 0) firsts.push_back(tFirst);
        if (tVerdict >= 0) verdicts.push_back(tVerdict);
        std::string tim;
        {
            std::lock_guard<std::mutex> l(g_mu);
            if (g_job && g_job->track == id) {
                std::lock_guard<std::mutex> l2(g_job->mu);
                for (auto& [n, t] : g_job->timing) { char b[48]; snprintf(b, sizeof b, " %s %.2f", Narrow(n).c_str(), t); tim += b; }
            }
        }
        auto fx = FixMeta(s.title, s.artist);
        LOG("bench %2zu | %-28.28s | %-34.34s | first %6.3f | verdict %6.3f | final %6.3f | %-4s | %3zu lines | %s | %s| q: %s / %s | got: %s / %s |%s", k + 1, Narrow(s.artist).c_str(), Narrow(s.title).c_str(),
            tFirst, tVerdict, tFinal, hit ? (last.wordSynced ? "WORD" : last.estimated ? "EST" : "LINE") : (hung ? "HANG" : "MISS"), last.lines.size(), Narrow(last.source).c_str(),
            Narrow(first.source != last.source ? L"first: " + first.source + L" " : L"").c_str(), Narrow(fx.second).c_str(), Narrow(fx.first).c_str(),
            Narrow(last.matchArtist).c_str(), Narrow(last.matchTitle).c_str(), tim.c_str());
        // be polite between songs; --bench-gap simulates real listening, where the connections go idle in between
        Sleep((DWORD)(std::max(gap, 2.0) * 1000));
    }
    std::sort(firsts.begin(), firsts.end());
    std::sort(verdicts.begin(), verdicts.end());
    auto pct = [](const std::vector<double>& v, double p) { return v.empty() ? -1.0 : v[std::min(v.size() - 1, (size_t)(p * (v.size() - 1) + 0.5))]; };
    int n = (int)songs.size();
    LOG("bench summary: %d songs, gap %.0f s, %s | hit %d (%.0f%%) | word-synced %d (%.0f%%) | estimated %d | upgrades %d | hangs %d | time-to-first median %.3f s, p90 %.3f s, max %.3f s | verdict median %.3f s, max %.3f s",
        n, std::max(gap, 2.0), warm ? "kept warm" : "cold", hits, 100.0 * hits / std::max(n, 1), words, 100.0 * words / std::max(n, 1), est, upgrades, hangs,
        pct(firsts, 0.5), pct(firsts, 0.9), pct(firsts, 1.0), pct(verdicts, 0.5), pct(verdicts, 1.0));
    return 0;
}
}
