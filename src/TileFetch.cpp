// The desktop's source of ground tiles for SatelliteSimTerrainStream.cpp, SatelliteSimGroundImagery.cpp and SatelliteSimStreets.cpp (the browser's is
// web/vkwgpu/platform.cpp): the same five functions. Windows' own HTTP client, a few threads, and what was fetched kept on
// disk (%LOCALAPPDATA%/SatLightSim/tile_cache, shared by every copy of the app and by the harness; at most kCacheBytes, the
// longest unused go first), so a place seen before needs no network.
// A tile that cannot be had arrives empty: the ground is then the DEM and the day map, as without this file.
#if defined(_WIN32) && !defined(__EMSCRIPTEN__) && SAT_TERRAIN_STREAM
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>

#include "Log.h"

#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace
{
namespace fs = std::filesystem;
constexpr int kThreads = 8;
constexpr uintmax_t kCacheBytes = 1024ull << 20;
struct Job { int kind, id, z, x, y; };
struct Done { int id; std::vector<unsigned char> data; int wait = 0; };

struct TileFetch
{
    std::mutex m;
    std::condition_variable cv;
    std::deque<Job> jobs;
    std::deque<Done> done;
    std::vector<std::thread> threads;
    bool quit = false;
    int said = 0;
    HINTERNET session = nullptr;
    fs::path dir;

    ~TileFetch()
    {
        {
            std::lock_guard<std::mutex> l(m);
            quit = true;
        }
        cv.notify_all();
        if (session) WinHttpCloseHandle(session);   // (ends the requests that are waiting)
        for (auto &t : threads) t.join();
    }
    void start()
    {
        if (const wchar_t *base = _wgetenv(L"LOCALAPPDATA")) dir = fs::path(base) / "SatLightSim" / "tile_cache";
        session = WinHttpOpen(L"tile-client/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (session)
        {
            WinHttpSetTimeouts(session, 5000, 5000, 5000, 15000);
            DWORD h2 = WINHTTP_PROTOCOL_FLAG_HTTP2;
            WinHttpSetOption(session, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &h2, sizeof h2);
            DWORD gz = WINHTTP_DECOMPRESSION_FLAG_ALL;
            WinHttpSetOption(session, WINHTTP_OPTION_DECOMPRESSION, &gz, sizeof gz);
        }
        for (int i = 0; i < kThreads; ++i) threads.emplace_back([this, i] { run(i); });
    }
    // The cache back to three quarters of its size when it is over it, the files unused for longest first.
    void trim()
    {
        struct F { fs::file_time_type t; uintmax_t n; fs::path p; };
        std::vector<F> all;
        uintmax_t sum = 0;
        std::error_code ec;
        if (dir.empty()) return;
        for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        {
            std::error_code e2;
            if (!it->is_regular_file(e2)) continue;
            const std::string ext = it->path().extension().string();
            if (ext != ".png" && ext != ".jpg" && ext != ".pbf") continue;
            all.push_back({it->last_write_time(e2), it->file_size(e2), it->path()});
            sum += all.back().n;
        }
        if (sum <= kCacheBytes) return;
        std::sort(all.begin(), all.end(), [](const F &a, const F &b) { return a.t < b.t; });
        for (const F &f : all)
        {
            if (sum <= kCacheBytes / 4 * 3) break;
            std::error_code e2;
            if (fs::remove(f.p, e2)) sum -= f.n;
        }
    }
    static bool whole(const std::vector<unsigned char> &d, int kind)
    {
        if (kind == 2) return !d.empty() && (d[0] == 0x1A || d.size() == 1);    // (one byte: there is no such tile)
        if (d.size() < 64) return false;
        const bool png = std::memcmp(d.data(), "\x89PNG", 4) == 0;
        return kind == 0 ? png : png || (d[0] == 0xFF && d[1] == 0xD8);     // (a colour tile without a picture, open sea, comes as a small PNG of one blue)
    }
    static inline thread_local DWORD lastStatus = 0, lastError = 0;
    static inline thread_local int lastWait = 0;      // the last refusal's Retry-After, s
    static inline thread_local bool lastEmpty = false; // the last answer was whole and has no bytes
    // The streets' tiles stand under a date that changes every week: the server's description of them has it.
    std::mutex streetM;
    std::wstring streetPath;
    ULONGLONG streetPathFailed = 0;     // (asked for once by the threads that wait for it together, not by each)
    int streetPathWait = 0;
    bool street(HINTERNET &con, const std::wstring &zxy, std::vector<unsigned char> &out)
    {
        std::wstring base;
        {
            std::lock_guard<std::mutex> l(streetM);
            const bool again = streetPathFailed == 0 || GetTickCount64() - streetPathFailed > 1000;
            if (streetPath.empty() && !again)
                lastWait = streetPathWait;
            else if (streetPath.empty() && !get(con, L"tiles.openfreemap.org", L"/planet", out))
                streetPathFailed = GetTickCount64(), streetPathWait = lastWait;
            else if (streetPath.empty())
            {
                const std::string t(out.begin(), out.end()), host = "https://tiles.openfreemap.org";
                const size_t a = t.find(host + "/planet/"), b = a == std::string::npos ? a : t.find("/{z}/", a);
                if (b != std::string::npos && b - a < 200) streetPath.assign(t.begin() + (long)(a + host.size()), t.begin() + (long)b);
            }
            base = streetPath;
        }
        out.clear();
        if (base.empty()) return false;
        // (Nothing in a tile, sea or ice: 200 and no bytes. No such tile: 204 or 404.)
        const bool got = get(con, L"tiles.openfreemap.org", base + zxy + L".pbf", out);
        if (got && !out.empty()) return true;
        if (got ? !lastEmpty : lastStatus != 204 && lastStatus != 404) return false;
        out.assign(1, 0);
        return true;
    }
    // Seconds, or a date.
    static int retryAfter(HINTERNET r)
    {
        DWORD s = 0, len = sizeof s;
        if (WinHttpQueryHeaders(r, WINHTTP_QUERY_RETRY_AFTER | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &s, &len, WINHTTP_NO_HEADER_INDEX))
            return (int)std::min<DWORD>(s, 86400);
        SYSTEMTIME at{};
        FILETIME a{}, n{};
        len = sizeof at;
        if (!WinHttpQueryHeaders(r, WINHTTP_QUERY_RETRY_AFTER | WINHTTP_QUERY_FLAG_SYSTEMTIME, WINHTTP_HEADER_NAME_BY_INDEX, &at, &len, WINHTTP_NO_HEADER_INDEX) || !SystemTimeToFileTime(&at, &a))
            return 0;
        GetSystemTimeAsFileTime(&n);
        const long long d = (long long)((ULONGLONG)a.dwHighDateTime << 32 | a.dwLowDateTime) - (long long)((ULONGLONG)n.dwHighDateTime << 32 | n.dwLowDateTime);
        return (int)std::clamp(d / 10000000 + 1, 0ll, 86400ll);
    }
    bool get(HINTERNET &con, const wchar_t *host, const std::wstring &path, std::vector<unsigned char> &out)
    {
        out.clear();
        lastStatus = 0, lastError = 0, lastWait = 0, lastEmpty = false;
        if (!session) return false;
        if (!con) con = WinHttpConnect(session, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (!con) return false;
        HINTERNET r = WinHttpOpenRequest(con, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (!r) return false;
        bool ok = WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr);
        DWORD status = 0, len = sizeof status;
        ok = ok && WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX);
        lastError = ok ? 0 : GetLastError();
        lastStatus = ok ? status : 0;
        lastWait = ok && status != 200 ? retryAfter(r) : 0;
        // (A length that is given and not 0: the bytes were lost. Not all of the empty answers give one.)
        DWORD size = 0;
        len = sizeof size;
        const bool sized = ok && WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &size, &len, WINHTTP_NO_HEADER_INDEX) && size > 0;
        ok = ok && status == 200;
        while (ok)
        {
            unsigned char buf[16384];
            DWORD n = 0;
            ok = WinHttpReadData(r, buf, sizeof buf, &n);
            if (!ok || n == 0) break;
            out.insert(out.end(), buf, buf + n);
            if (out.size() > (4u << 20)) ok = false;
        }
        WinHttpCloseHandle(r);
        if (!ok) out.clear();
        lastEmpty = ok && out.empty() && !sized;
        return ok;
    }
    void run(int me)
    {
        if (me == 0) trim();
        HINTERNET con[3] = {};
        for (;;)
        {
            Job j;
            {
                std::unique_lock<std::mutex> l(m);
                cv.wait(l, [&] { return quit || !jobs.empty(); });
                if (quit) break;
                j = jobs.front();
                jobs.pop_front();
            }
            const fs::path file = dir.empty() ? fs::path() : dir / (j.kind == 0 ? "elevation" : j.kind == 1 ? "colour" : "streets") / std::to_string(j.z) / std::to_string(j.x) /
                                  (std::to_string(j.y) + (j.kind == 0 ? ".png" : j.kind == 1 ? ".jpg" : ".pbf"));
            Done d{j.id, {}};
            lastWait = 0;
            std::error_code ec;
            if (std::ifstream f(file, std::ios::binary | std::ios::ate); f)
            {
                d.data.resize((size_t)f.tellg());
                f.seekg(0);
                f.read((char *)d.data.data(), (std::streamsize)d.data.size());
                if (!f || !whole(d.data, j.kind)) d.data.clear();
                else fs::last_write_time(file, fs::file_time_type::clock::now(), ec);
            }
            if (d.data.empty())
            {
                const std::wstring z = std::to_wstring(j.z), x = std::to_wstring(j.x), y = std::to_wstring(j.y);
                const bool ok = j.kind == 0
                    ? get(con[0], L"s3.amazonaws.com", L"/elevation-tiles-prod/terrarium/" + z + L"/" + x + L"/" + y + L".png", d.data)
                    : j.kind == 2 ? street(con[2], L"/" + z + L"/" + x + L"/" + y, d.data)
                    : get(con[1], L"tiles.maps.eox.at", L"/wmts/1.0.0/s2cloudless_3857/default/g/" + z + L"/" + y + L"/" + x + L".jpg", d.data);
                if (!ok || !whole(d.data, j.kind)) d.data.clear(), d.wait = lastWait;
                if (!d.data.empty() && !file.empty())
                {
                    fs::create_directories(file.parent_path(), ec);
                    const fs::path tmp = fs::path(file) += "." + std::to_string(me);
                    {
                        std::ofstream f(tmp, std::ios::binary);
                        f.write((const char *)d.data.data(), (std::streamsize)d.data.size());
                    }
                    fs::rename(tmp, file, ec);
                    if (ec) fs::remove(tmp, ec);
                }
            }
            std::lock_guard<std::mutex> l(m);
            if (d.data.empty() && !quit && said < 16)
            {
                if (++said == 1) Log::line("ground tiles: the built-in maps stand in for those that cannot be fetched");
                Log::line("ground tiles: no " + std::string(j.kind == 0 ? "elevation" : j.kind == 1 ? "colour" : "streets") + " tile " + std::to_string(j.z) + "/" + std::to_string(j.x) + "/" +
                          std::to_string(j.y) + ", status " + std::to_string(lastStatus) + ", error " + std::to_string(lastError) + ", retry after " + std::to_string(d.wait) + " s");
            }
            done.push_back(std::move(d));
        }
        for (HINTERNET c : con) if (c) WinHttpCloseHandle(c);
    }
};
TileFetch &fetcher()
{
    static TileFetch f;
    return f;
}
}

// kind 0: elevation, Terrain Tiles on AWS's open data; 1: colour, EOX's Sentinel-2 cloudless 2016;
// 2: streets, OpenStreetMap's as OpenFreeMap's vector tiles.
extern "C" void web_tile_request(int kind, int id, int z, int x, int y)
{
    TileFetch &f = fetcher();
    if (f.threads.empty()) f.start();
    {
        std::lock_guard<std::mutex> l(f.m);
        f.jobs.push_back({kind, id, z, x, y});
    }
    f.cv.notify_one();
}
// The oldest arrival: its id (-1: none) and size (0: it failed), then its bytes.
extern "C" int web_tile_id()
{
    TileFetch &f = fetcher();
    std::lock_guard<std::mutex> l(f.m);
    return f.done.empty() ? -1 : f.done.front().id;
}
extern "C" int web_tile_size()
{
    TileFetch &f = fetcher();
    std::lock_guard<std::mutex> l(f.m);
    return (int)f.done.front().data.size();
}
// Of one that failed: the seconds its server asks us to wait (Retry-After), 0 = it did not say.
extern "C" int web_tile_wait()
{
    TileFetch &f = fetcher();
    std::lock_guard<std::mutex> l(f.m);
    return f.done.front().wait;
}
extern "C" void web_tile_take(unsigned char *to)
{
    TileFetch &f = fetcher();
    std::lock_guard<std::mutex> l(f.m);
    if (to) std::memcpy(to, f.done.front().data.data(), f.done.front().data.size());
    f.done.pop_front();
}
#endif
