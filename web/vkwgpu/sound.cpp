// The sound's way out of the browser (src/WebSound.h says why it is not miniaudio's own).
//   mixing thread -> ring in wasm memory -> AudioWorklet (web/page/sound.js) -> gain (hidden page: 0) -> speakers
#include "WebSound.h"
#include "Log.h"
#include "Phone.h"
#include "miniaudio.h"
#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>

// The context starts when the browser lets it: at once on a page that was already touched, else at the next touch or key
// (iOS also stops it for a phone call: the same way back). Hidden, it fades out and stops, and with it the mixing: the
// music goes on from there.
EM_JS(int, web_sound_open, (int ctl, int ring, int frames), {
    let ctx;
    try { ctx = new (self.AudioContext || self.webkitAudioContext)({ latencyHint: 'balanced' }); } catch (e) { return 0; }
    if (!ctx.audioWorklet || !self.crossOriginIsolated) { ctx.close(); return 0; }
    const S = Module.satSound = { ctx, keep: false }, gain = S.gain = ctx.createGain();
    gain.connect(ctx.destination);
    const wanted = () => !document.hidden || S.keep;
    const go = () => { if (wanted() && ctx.state !== 'running' && ctx.state !== 'closed') ctx.resume().catch(() => {}); };
    S.look = () => {
        const on = wanted(), t = ctx.currentTime;
        gain.gain.cancelScheduledValues(t), gain.gain.setTargetAtTime(on ? 1 : 0, t, 0.02);
        if (on) go(); else setTimeout(() => { if (!wanted()) ctx.suspend().catch(() => {}); }, 150);
    };
    for (const e of ['pointerdown', 'pointerup', 'touchend', 'click', 'keydown']) addEventListener(e, go, { capture: true, passive: true });
    document.addEventListener('visibilitychange', S.look);
    addEventListener('pageshow', S.look);
    ctx.addEventListener('statechange', () => console.log('sound: ' + ctx.state + ', ' + ctx.sampleRate + ' Hz, delay behind the ring ' + Math.round(((ctx.outputLatency || 0) + ctx.baseLatency) * 1000) + ' ms'));
    const load = tries => ctx.audioWorklet.addModule('sound.js').then(() => {
        const node = S.node = new AudioWorkletNode(ctx, 'sat-sound', { numberOfInputs: 0, outputChannelCount: [2], processorOptions: { memory: HEAP32.buffer, ctl, ring, frames } });
        node.onprocessorerror = () => console.error('sound: the audio worklet stopped');
        node.connect(gain);
    }).catch(e => { if (tries) setTimeout(load, 2000, tries - 1); else console.error('sound: no worklet: ' + e.message); });
    load(5);
    go();
    return ctx.sampleRate;
});
EM_JS(void, web_sound_close, (), { const S = Module.satSound; if (S) S.ctx.close().catch(() => {}), document.removeEventListener('visibilitychange', S.look), Module.satSound = null; });
EM_JS(void, web_sound_keep, (int on), { const S = Module.satSound; if (S && S.keep !== !!on) S.keep = !!on, S.look(); });
EM_JS(double, web_sound_latency, (), { const c = Module.satSound?.ctx; return c ? ((c.outputLatency || 0) + c.baseLatency) * 1000 : 0; });
EM_JS(int, web_sound_running, (), { return Module.satSound?.ctx.state === 'running' ? 1 : 0; });

namespace
{
constexpr uint32_t kFrames = 1u << 16, kBlock = 480;     // the ring: 1.4 s at 48 kHz; a power of two (sound.js)
enum { Written, Read, Gaps, GapFrames, Lowest, Resume, Calls };     // ctl; Written and Read count frames and wrap
alignas(16) std::atomic<int32_t> ctl[16];
alignas(16) float ring[kFrames * 2];

std::atomic<uint32_t> rate{0}, target{0};     // target: frames to be mixed ahead
std::atomic<double> mixMs{0}, mixedS{0};
std::atomic<bool> quit{false};
std::thread mixer;

int32_t ahead() { return (int32_t)((uint32_t)ctl[Written].load() - (uint32_t)ctl[Read].load()); }

// Keeps `target` frames in the ring. More where they did not last (a phone whose cores are all taken), and slowly less again
// where far more than half was never touched: what is ahead is also how late a click is heard.
void run(std::function<void(float *, uint32_t)> mix)
{
    const uint32_t sr = rate, least = target;
    int32_t gaps = 0, calls = 0;
    double looked = emscripten_get_now();
    float block[kBlock * 2];
    while (!quit)
    {
        if (const int32_t g = ctl[Gaps]; g != gaps)
        {
            gaps = g;
            target = std::min(target.load() * 3 / 2, kFrames * 7 / 8);
            looked = emscripten_get_now(), ctl[Lowest] = INT32_MAX;
        }
        else if (const double now = emscripten_get_now(); now - looked > 30000)
        {
            if (const int32_t low = ctl[Lowest].exchange(INT32_MAX); low != INT32_MAX && low > (int32_t)(target * 6 / 10))
                target = std::max(least, target * 7 / 8);
            looked = now;
        }
        ctl[Resume] = (int32_t)(target / 2);
        const double t0 = emscripten_get_now();
        uint32_t made = 0;
        while (ahead() < (int32_t)target && !quit)
        {
            mix(block, kBlock);
            const uint32_t w = (uint32_t)ctl[Written].load(), at = w & (kFrames - 1), n = std::min(kBlock, kFrames - at);
            memcpy(ring + at * 2, block, n * 8);
            memcpy(ring, block + n * 2, (kBlock - n) * 8);
            ctl[Written] = (int32_t)(w + kBlock);
            made += kBlock;
        }
        if (made) mixMs = mixMs + (emscripten_get_now() - t0), mixedS = mixedS + made / (double)sr;
        const int32_t c = ctl[Calls];
        usleep(c == calls ? 50000 : 20000);     // (nobody listens: a hidden page, or one not touched yet)
        calls = c;
    }
}

// ── Files in memory ──────────────────────────────────────────────────────────
struct File { websound::Bytes b; size_t at = 0; };
std::mutex filesLock;
std::map<std::string, std::weak_ptr<const std::vector<uint8_t>>> files;

ma_result openFile(ma_vfs *, const char *path, ma_uint32 mode, ma_vfs_file *out)
{
    if (mode & MA_OPEN_MODE_WRITE) return MA_ACCESS_DENIED;
    websound::Bytes b = websound::fetch(path);
    if (!b) return MA_DOES_NOT_EXIST;
    *out = (ma_vfs_file) new File{std::move(b)};
    return MA_SUCCESS;
}
ma_result closeFile(ma_vfs *, ma_vfs_file f) { delete (File *)f; return MA_SUCCESS; }
ma_result readFile(ma_vfs *, ma_vfs_file h, void *to, size_t n, size_t *got)
{
    File &f = *(File *)h;
    const size_t k = std::min(n, f.b->size() - f.at);
    memcpy(to, f.b->data() + f.at, k);
    f.at += k;
    if (got) *got = k;
    return k == 0 && n > 0 ? MA_AT_END : MA_SUCCESS;
}
ma_result seekFile(ma_vfs *, ma_vfs_file h, ma_int64 by, ma_seek_origin from)
{
    File &f = *(File *)h;
    const ma_int64 at = by + (from == ma_seek_origin_start ? 0 : from == ma_seek_origin_current ? (ma_int64)f.at : (ma_int64)f.b->size());
    if (at < 0 || at > (ma_int64)f.b->size()) return MA_BAD_SEEK;
    f.at = (size_t)at;
    return MA_SUCCESS;
}
ma_result tellFile(ma_vfs *, ma_vfs_file h, ma_int64 *at) { *at = (ma_int64)((File *)h)->at; return MA_SUCCESS; }
ma_result fileInfo(ma_vfs *, ma_vfs_file h, ma_file_info *i) { i->sizeInBytes = ((File *)h)->b->size(); return MA_SUCCESS; }
ma_vfs_callbacks memoryFiles{openFile, nullptr, closeFile, readFile, nullptr, seekFile, tellFile, fileInfo};
}

namespace websound
{
// SATLIGHTSIM_WEB_SOUND (tests): old = miniaudio's device; disk = files read while they play, as before; <n> = ms mixed ahead at first.
static bool asked(const char *what) { const char *o = getenv("SATLIGHTSIM_WEB_SOUND"); return o && !strcmp(o, what); }
void *vfs() { return asked("disk") ? nullptr : &memoryFiles; }

Bytes fetch(const std::string &path)
{
    if (asked("disk")) return std::make_shared<std::vector<uint8_t>>();
    {
        std::lock_guard<std::mutex> l(filesLock);
        if (auto it = files.find(path); it != files.end())
            if (Bytes b = it->second.lock()) return b;
    }
    // (open, fstat and read: three calls to the page's thread; the first one also waits for the file to be fetched)
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) return nullptr;
    struct stat st{};
    auto b = std::make_shared<std::vector<uint8_t>>();
    if (fstat(fd, &st) == 0) b->resize((size_t)st.st_size);
    size_t n = 0;
    for (ssize_t k; n < b->size() && (k = ::read(fd, b->data() + n, b->size() - n)) > 0;) n += (size_t)k;
    ::close(fd);
    if (n == 0 || n != b->size()) return nullptr;
    std::lock_guard<std::mutex> l(filesLock);
    files[path] = b;
    return b;
}

uint32_t open()
{
    if (asked("old")) return 0;
    const char *o = getenv("SATLIGHTSIM_WEB_SOUND");
    for (auto &c : ctl) c = 0;
    ctl[Lowest] = INT32_MAX;
    rate = (uint32_t)web_sound_open((int)(intptr_t)ctl, (int)(intptr_t)ring, (int)kFrames);
    const double ms = o && atof(o) > 0 ? std::clamp(atof(o), 20.0, 1000.0) : phone::active() ? 200.0 : 100.0;
    target = (uint32_t)(ms * 0.001 * rate);
    if (!rate) Log::line("sound: no audio worklet in this browser, the page's own thread plays it");
    return rate;
}
void start(std::function<void(float *, uint32_t)> mix) { quit = false, mixer = std::thread(run, std::move(mix)); }
void stop()
{
    if (!mixer.joinable()) return;
    quit = true;
    mixer.join();
    web_sound_close();
}
void keepPlaying(bool on) { web_sound_keep(on); }
double targetMs() { return rate ? target * 1000.0 / rate : 0; }

Stats stats()
{
    Stats s;
    const double ms = rate ? 1000.0 / rate : 0;
    s.running = web_sound_running();
    s.gaps = (uint32_t)ctl[Gaps].load(), s.gapMs = ctl[GapFrames] * ms;
    s.aheadMs = ahead() * ms, s.targetMs = target * ms;
    s.mixedS = mixedS, s.mixMs = mixMs, s.latencyMs = web_sound_latency();
    return s;
}

void report()
{
    static double last = 0;
    static Stats was;
    const double now = emscripten_get_now();
    if (!last) last = now;
    if (now - last < 10000 || (now - last < 60000 && (uint32_t)ctl[Gaps].load() == was.gaps)) return;
    const Stats s = stats();
    char b[240];
    snprintf(b, sizeof b, "sound: %u gaps (%.0f ms) in %.0f s, %.0f of %.0f ms ahead, mixing %.1f ms a second, the browser's delay %.0f ms%s",
             s.gaps - was.gaps, s.gapMs - was.gapMs, (now - last) / 1000, s.aheadMs, s.targetMs,
             s.mixedS > was.mixedS ? (s.mixMs - was.mixMs) / (s.mixedS - was.mixedS) : 0.0, s.latencyMs, s.running ? "" : ", not playing");
    Log::line(b);
    last = now, was = s;
}
}
