// WebSound.h — the browser build's sound output (web/vkwgpu/sound.cpp, web/page/sound.js). Not compiled on the desktop.
//
// miniaudio's own browser device is a ScriptProcessorNode: its callback runs on the page's main thread, which here is the
// app's, and holds ~43 ms of sound. Any frame longer than that is heard as a gap. Instead the engine runs without a device
// and a thread mixes it a little ahead into a ring in shared memory, which an AudioWorklet (the browser's own audio thread)
// plays. Files are read whole into memory by the thread that wants them: a read of an open file is a call to the main thread.
#pragma once
#ifdef __EMSCRIPTEN__
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace websound
{
using Bytes = std::shared_ptr<const std::vector<uint8_t>>;

// Makes the page's audio context. -> its sample rate; 0: not here (no AudioWorklet, or SATLIGHTSIM_WEB_SOUND=old): use
// miniaudio's own device.
uint32_t open();
void *vfs();                                        // a ma_vfs whose files lie in memory
Bytes fetch(const std::string &path);               // a file for the vfs's next open of it, for as long as this is held. Any thread
// Starts the mixing thread; mix(out, n) writes n interleaved stereo frames.
void start(std::function<void(float *, uint32_t)> mix);
void stop();
void keepPlaying(bool on);                          // also while the page is hidden (a video being recorded)

struct Stats
{
    bool running = false;                           // the browser is taking sound (false: before the first touch, or hidden)
    uint32_t gaps = 0;                              // times the ring ran dry
    double gapMs = 0, aheadMs = 0, targetMs = 0;    // silence that made; what is mixed ahead now, and what is meant to be
    double mixedS = 0, mixMs = 0;                   // sound mixed so far (s), and the thread's time for it (ms)
    double latencyMs = 0;                           // the browser's own, behind the ring
};
Stats stats();
double targetMs();
void report();                                      // once a frame: a line in the log every 60 s, or 10 s after a gap
}
#endif
