// AudioSystem.cpp — miniaudio implementation.
// MINIAUDIO_IMPLEMENTATION must appear in exactly one translation unit.
// miniaudio pulls in minimp3 and minivorbis automatically; no extra libs needed.
#include "FrameProfile.h" // (before windows.h and its max)
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#include "AudioSystem.h"
#include "Phone.h"
#include "WebSound.h"
#include "AmbientSynth.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

AudioSystem::~AudioSystem() { cleanup(); }

// ── The capture tap ───────────────────────────────────────────────────────────
// One node with three inputs (music, sfx, ambience: the Bus bit order) and one output (their sum) to the endpoint.
// CONTINUOUS_PROCESSING: miniaudio fires it with a full block every period, silent inputs padded with silence, so the
// recording advances with the device clock even while every bus is quiet.
struct AudioCaptureTap {
    ma_node_base base;              // first: miniaudio treats the node pointer as its base
    ma_pcm_rb rb;                   // interleaved stereo f32 at the engine's rate; SPSC (audio thread -> reader)
    bool rbOk = false;
    ma_uint32 channels = 2;         // the engine's (a 5.1 device: the first two are kept)
    std::atomic<uint32_t> mask{0};  // Bus bits being recorded; 0 = not capturing
    std::atomic<uint64_t> lost{0};  // frames the full ring could not take (the reader replays them as silence)
};

static void tapProcess(ma_node* node, const float** in, ma_uint32* inCount, float** out, ma_uint32* outCount)
{
    AudioCaptureTap* t = reinterpret_cast<AudioCaptureTap*>(node);
    const ma_uint32 n = (std::min)(*inCount, *outCount);
    const ma_uint32 ch = t->channels;
    float* o = out[0];
    for (size_t i = 0; i < (size_t)n * ch; ++i) o[i] = in[0][i] + in[1][i] + in[2][i];
    *inCount = n;
    *outCount = n;
    const uint32_t mask = t->mask.load(std::memory_order_acquire);
    if (!mask || !t->rbOk) return;
    const ma_uint32 rc = ch > 1 ? 1 : 0; // the right channel's offset (a mono engine: both from channel 0)
    ma_uint32 done = 0;
    while (done < n) {
        ma_uint32 want = n - done;
        void* w = nullptr;
        if (ma_pcm_rb_acquire_write(&t->rb, &want, &w) != MA_SUCCESS || want == 0) break;
        float* d = static_cast<float*>(w);
        for (ma_uint32 f = 0; f < want; ++f) {
            const size_t s = (size_t)(done + f) * ch;
            float l = 0.0f, r = 0.0f;
            for (int b = 0; b < 3; ++b)
                if (mask & (1u << b)) { l += in[b][s]; r += in[b][s + rc]; }
            d[f * 2] = l;
            d[f * 2 + 1] = r;
        }
        ma_pcm_rb_commit_write(&t->rb, want);
        done += want;
    }
    if (done < n) t->lost.fetch_add(n - done, std::memory_order_relaxed);
}

static ma_node_vtable kTapVtable = {tapProcess, nullptr, 3, 1, MA_NODE_FLAG_CONTINUOUS_PROCESSING};

// ── init ─────────────────────────────────────────────────────────────────────
void AudioSystem::init(bool offline)
{
    engine_ = new ma_engine;
    ma_engine_config cfg = ma_engine_config_init();
    // Every volume change is ramped over 50 ms: the ambience eases layer gains once per frame,
    // and unsmoothed per-frame steps are audible as zipper noise on a steady wind.
    cfg.defaultVolumeSmoothTimeInPCMFrames = 2400;
    if (offline) {
        // Harness: no device at all. The graph is only pulled by renderWav().
        cfg.noDevice   = MA_TRUE;
        cfg.channels   = 2;
        cfg.sampleRate = 48000;
    }
#ifdef __EMSCRIPTEN__
    // A page's sound is mixed by a thread of its own and played by the browser's audio thread; the files lie in memory.
    // With miniaudio's device both hung on the page's main thread (WebSound.h).
    else if (const uint32_t rate = websound::open()) {
        webOut_ = true;
        cfg.noDevice   = MA_TRUE;
        cfg.channels   = 2;
        cfg.sampleRate = rate;
        cfg.pResourceManagerVFS = websound::vfs();
    }
#endif
    if (ma_engine_init(&cfg, engine_) != MA_SUCCESS) {
        fprintf(stderr, "[AudioSystem] ma_engine_init failed — audio disabled.\n");
        delete engine_;
        engine_ = nullptr;
        return;
    }
    ma_engine_set_volume(engine_, masterVol_);

    // Music sub-mix: all streaming background tracks attach here.
    musicGroup_ = new ma_sound_group;
    if (ma_sound_group_init(engine_, 0, nullptr, musicGroup_) != MA_SUCCESS) {
        fprintf(stderr, "[AudioSystem] Failed to create music group.\n");
        delete musicGroup_;
        musicGroup_ = nullptr;
    } else {
        ma_sound_group_set_volume(musicGroup_, musicVol_);
    }

    // SFX sub-mix: all fire-and-forget UI sounds attach here.
    sfxGroup_ = new ma_sound_group;
    if (ma_sound_group_init(engine_, 0, nullptr, sfxGroup_) != MA_SUCCESS) {
        fprintf(stderr, "[AudioSystem] Failed to create SFX group.\n");
        delete sfxGroup_;
        sfxGroup_ = nullptr;
    } else {
        ma_sound_group_set_volume(sfxGroup_, sfxVol_);
    }

    // Ambience sub-mix: looping beds, procedural voices and ambience one-shots.
    ambienceGroup_ = new ma_sound_group;
    if (ma_sound_group_init(engine_, 0, nullptr, ambienceGroup_) != MA_SUCCESS) {
        fprintf(stderr, "[AudioSystem] Failed to create ambience group.\n");
        delete ambienceGroup_;
        ambienceGroup_ = nullptr;
    } else {
        applyAmbienceVolume();
    }

    // The capture tap goes between the three buses and the endpoint (see AudioCaptureTap). Without it the buses
    // stay on the endpoint and videos are silent.
    {
        const ma_uint32 ch = ma_engine_get_channels(engine_);
        auto* t = new AudioCaptureTap;
        t->channels = ch;
        ma_uint32 inCh[3] = {ch, ch, ch}, outCh[1] = {ch};
        ma_node_config nc = ma_node_config_init();
        nc.vtable = &kTapVtable;
        nc.pInputChannels = inCh;
        nc.pOutputChannels = outCh;
        if (ma_node_init(ma_engine_get_node_graph(engine_), &nc, nullptr, &t->base) != MA_SUCCESS) {
            fprintf(stderr, "[AudioSystem] Failed to create the capture tap: videos will be silent.\n");
            delete t;
        } else {
            ma_node_attach_output_bus(&t->base, 0, ma_engine_get_endpoint(engine_), 0);
            // 8 s of headroom: the frame thread drains it every frame; a longer stall becomes silence, not drift.
            t->rbOk = ma_pcm_rb_init(ma_format_f32, 2, ma_engine_get_sample_rate(engine_) * 8, nullptr, nullptr,
                                     &t->rb) == MA_SUCCESS;
            ma_sound_group* gs[3] = {musicGroup_, sfxGroup_, ambienceGroup_};
            for (int b = 0; b < 3; ++b)
                if (gs[b]) ma_node_attach_output_bus(gs[b], 0, &t->base, (ma_uint32)b);
            tap_ = t;
        }
    }

    offline_ = offline;
    initialized_ = true;
#ifdef __EMSCRIPTEN__
    if (webOut_)
        websound::start([e = engine_](float* out, uint32_t n) {
            ma_uint64 got = 0;
            ma_engine_read_pcm_frames(e, out, n, &got);
            std::fill(out + got * 2, out + (size_t)n * 2, 0.0f);
        });
#endif
}

// ── cleanup ───────────────────────────────────────────────────────────────────
void AudioSystem::cleanup()
{
    if (!initialized_) return;

    stopMusic();
    clearAmbience();
#ifdef __EMSCRIPTEN__
    for (auto& f : trackDropped_) f->wait();
    adoptTrack();
    websound::stop();
#endif

    if (ambienceGroup_) {
        ma_sound_group_uninit(ambienceGroup_);
        delete ambienceGroup_;
        ambienceGroup_ = nullptr;
    }
    if (sfxGroup_) {
        for (ma_sound* s : keptSfx_) { ma_sound_uninit(s); delete s; }
        keptSfx_.clear();
        ma_sound_group_uninit(sfxGroup_);
        delete sfxGroup_;
        sfxGroup_ = nullptr;
    }
    if (musicGroup_) {
        ma_sound_group_uninit(musicGroup_);
        delete musicGroup_;
        musicGroup_ = nullptr;
    }
    if (tap_) {
        // (After the groups: uninitialising a group detaches it from the tap.)
        tap_->mask.store(0);
        ma_node_uninit(&tap_->base, nullptr);
        if (tap_->rbOk) ma_pcm_rb_uninit(&tap_->rb);
        delete tap_;
        tap_ = nullptr;
    }
    if (capRs_) {
        ma_linear_resampler_uninit(capRs_, nullptr);
        delete capRs_;
        capRs_ = nullptr;
    }
    if (engine_) {
        ma_engine_uninit(engine_);
        delete engine_;
        engine_ = nullptr;
    }

    initialized_ = false;
}

// ── update ────────────────────────────────────────────────────────────────────
// Poll for track completion each frame and advance the playlist.
// miniaudio's end-of-stream callback runs on the audio thread, so polling
// ma_sound_at_end() from the main thread is the safe, simple approach here.
void AudioSystem::update(float dt)
{
    if (!initialized_) return;
#ifdef __EMSCRIPTEN__
    if (webOut_) websound::report();
    const bool loading = !adoptTrack();
#endif

    // Reap finished ambience one-shots.
    for (size_t i = 0; i < oneShots_.size();) {
        if (ma_sound_at_end(oneShots_[i].sound)) {
            ma_sound_uninit(oneShots_[i].sound);
            delete oneShots_[i].sound;
            oneShots_[i] = oneShots_.back();
            oneShots_.pop_back();
        } else {
            ++i;
        }
    }

    // The last track's upwell, ringing out its tail into the gap.
    if (upwellTail_ && ma_sound_at_end(upwellTail_)) {
        ma_sound_uninit(upwellTail_);
        delete upwellTail_;
        upwellTail_ = nullptr;
    }

    if (!musicOn_ || musicPaused_ || tracks_.empty()) return;
#ifdef __EMSCRIPTEN__
    if (loading) return;
#endif

    // Keep the upwell locked to its track. They start on one engine frame and read at the same rate,
    // so they should never drift; a resync (a seek, which can click) only happens past ~50 ms.
    // (Read cursors, in the files' own frames: both files are 44.1 kHz; a stem at another rate
    // would need its cursor scaled, and is not what the composer exports.)
    if (music_ && upwell_ && ma_sound_is_playing(music_) && !ma_sound_at_end(upwell_)) {
        ma_uint64 a = 0, b = 0;
        if (ma_sound_get_cursor_in_pcm_frames(music_, &a) == MA_SUCCESS &&
            ma_sound_get_cursor_in_pcm_frames(upwell_, &b) == MA_SUCCESS) {
            const ma_uint64 d = a > b ? a - b : b - a;
            if (d > ma_engine_get_sample_rate(engine_) / 20)
                ma_sound_seek_to_pcm_frame(upwell_, a);
        }
    }

    // Between tracks: count the gap down, then start the next one.
    if (!music_) {
        gapLeft_ -= dt;
        if (gapLeft_ <= 0.0f) {
            gapLeft_ = 0.0f;
            trackIdx_ = (trackIdx_ + 1) % (int)tracks_.size();
            loadTrack(trackIdx_);
        }
        return;
    }
    if (ma_sound_at_end(music_)) {
        ma_sound_uninit(music_);
        delete music_;
        music_ = nullptr;
        releaseUpwell(true); // its tail may run past the track (BIOS, LEO Motif: ~5 s)
        gapLeft_ = musicGapS_;
        if (gapLeft_ <= 0.0f) {
            trackIdx_ = (trackIdx_ + 1) % (int)tracks_.size();
            loadTrack(trackIdx_);
        }
    }
}

void AudioSystem::playTrack(int idx, bool cued)
{
    if (!initialized_ || tracks_.empty()) return;
    trackIdx_ = ((idx % (int)tracks_.size()) + (int)tracks_.size()) % (int)tracks_.size();
    gapLeft_ = 0.0f;
    musicOn_ = true;
    loadTrack(trackIdx_);
#ifdef __EMSCRIPTEN__
    if (cued) adoptTrack(true);
#else
    (void)cued;
#endif
    if (musicPaused_ && music_) ma_sound_stop(music_);
}

void AudioSystem::nextTrack() { playTrack(trackIdx_ + 1); }

void AudioSystem::endTrack()
{
    if (!initialized_ || !music_) return;
    ma_sound_uninit(music_);
    delete music_;
    music_ = nullptr;
    releaseUpwell(true);
    gapLeft_ = musicGapS_;
    if (gapLeft_ <= 0.0f) {
        trackIdx_ = (trackIdx_ + 1) % (int)tracks_.size();
        loadTrack(trackIdx_);
    }
}

void AudioSystem::prevTrack()
{
    if (music_ && trackPosition() > 3.0f)
        playTrack(trackIdx_);
    else
        playTrack(trackIdx_ - 1);
}

void AudioSystem::setMusicPaused(bool paused)
{
    musicPaused_ = paused;
    if (!music_) return;
    if (paused) {
        ma_sound_stop(music_);   // keeps the cursor: resume continues from here
        if (upwell_) ma_sound_stop(upwell_);
    } else {
        // Re-lock the upwell to where the track stopped, then start both on one frame.
        ma_uint64 cur = 0;
        if (upwell_ && ma_sound_get_cursor_in_pcm_frames(music_, &cur) == MA_SUCCESS)
            ma_sound_seek_to_pcm_frame(upwell_, cur);
        startSynced();
    }
}

void AudioSystem::setUpwellGain(float g)
{
    upwellGain_ = std::clamp(g, 0.0f, 1.0f);
    if (upwell_) ma_sound_set_volume(upwell_, upwellGain_);
    if (upwellTail_) ma_sound_set_volume(upwellTail_, upwellGain_);
}

void AudioSystem::releaseUpwell(bool keepTail)
{
    if (upwellTail_) { // a previous tail still ringing: it goes now
        ma_sound_uninit(upwellTail_);
        delete upwellTail_;
        upwellTail_ = nullptr;
    }
    if (!upwell_) return;
    if (keepTail && !ma_sound_at_end(upwell_)) {
        upwellTail_ = upwell_;
    } else {
        ma_sound_uninit(upwell_);
        delete upwell_;
    }
    upwell_ = nullptr;
}

// Both on one engine frame: a start time a little ahead of the mixer (so the audio thread cannot
// read between the two calls), or the current engine time offline, where nothing is mixed until
// renderWav pulls the graph.
void AudioSystem::startSynced()
{
    if (!music_) return;
    ma_uint64 at = ma_engine_get_time_in_pcm_frames(engine_) + (offline_ ? 0 : ma_engine_get_sample_rate(engine_) / 20);
#ifdef __EMSCRIPTEN__
    // (after a hold-up the mixer makes everything it is behind in one go: past that, or the two could start apart)
    if (webOut_) at += (ma_uint64)(websound::targetMs() * 0.001 * ma_engine_get_sample_rate(engine_));
#endif
    ma_sound_set_start_time_in_pcm_frames(music_, at);
    ma_sound_start(music_);
    if (upwell_) {
        ma_sound_set_start_time_in_pcm_frames(upwell_, at);
        ma_sound_start(upwell_);
    }
}

const std::string& AudioSystem::trackPath(int idx) const
{
    static const std::string kNone;
    return (idx < 0 || idx >= (int)tracks_.size()) ? kNone : tracks_[idx];
}

std::string AudioSystem::trackName(int idx) const
{
    if (idx < 0 || idx >= (int)tracks_.size()) return std::string();
    std::string s = tracks_[idx];
    const size_t slash = s.find_last_of("/\\");
    if (slash != std::string::npos) s = s.substr(slash + 1);
    const size_t dot = s.find_last_of('.');
    if (dot != std::string::npos) s = s.substr(0, dot);
    bool up = true;
    for (char& c : s) {
        if (c == '_' || c == '-') { c = ' '; up = true; }
        else if (up) { c = (char)toupper((unsigned char)c); up = false; }
    }
    // Orbit acronyms stay acronyms: "leo_motif" -> "LEO Motif", not "Leo Motif".
    for (const char* w : {"Leo", "Meo", "Geo", "Heo"}) {
        for (size_t p = s.find(w); p != std::string::npos; p = s.find(w, p + 3)) {
            if (p + 3 == s.size() || s[p + 3] == ' ')
                for (size_t k = 1; k < 3; ++k) s[p + k] = (char)toupper((unsigned char)s[p + k]);
        }
    }
    return s;
}

float AudioSystem::trackPosition() const
{
    float t = 0.0f;
    if (music_) ma_sound_get_cursor_in_seconds(music_, &t);
    return t;
}

float AudioSystem::trackLength() const
{
    float t = 0.0f;
    if (music_) ma_sound_get_length_in_seconds(music_, &t);
    return t;
}

// ── playlist management ───────────────────────────────────────────────────────
void AudioSystem::addTrack(const std::string& path, const std::string& upwellPath)
{
    tracks_.push_back(path);
    upwells_.push_back(upwellPath);
}

void AudioSystem::clearTracks()
{
    stopMusic();
    tracks_.clear();
    upwells_.clear();
    trackIdx_ = 0;
}

void AudioSystem::startMusic()
{
    if (tracks_.empty() || !initialized_) return;
    trackIdx_ = 0;
    gapLeft_ = 0.0f;
    musicOn_ = true;
    loadTrack(0);
#ifdef __EMSCRIPTEN__
    adoptTrack(true); // (the intro is cut to it; the loading screen is up)
#endif
}

void AudioSystem::stopMusic()
{
    musicOn_ = false;
#ifdef __EMSCRIPTEN__
    dropLoading();
#endif
    if (music_) {
        ma_sound_uninit(music_);
        delete music_;
        music_ = nullptr;
    }
    releaseUpwell(false);
}

// ── loadTrack (private) ───────────────────────────────────────────────────────
// Stream from disk (MA_SOUND_FLAG_STREAM) so large music files don't sit in RAM.
// The file is read relative to the working directory, which is the exe directory
// at runtime (matching the same convention used by shader and icon loading).
void AudioSystem::loadTrack(int idx)
{
    if (!initialized_ || idx < 0 || idx >= (int)tracks_.size()) return;

    if (music_) { // release the old track (not stopMusic(): that also switches the player off)
        ma_sound_uninit(music_);
        delete music_;
        music_ = nullptr;
    }
    releaseUpwell(false); // a skip cuts the stem with its track
#ifdef __EMSCRIPTEN__
    // Fetched and opened by a worker, and started by update() once it is there: a frame waited for the server, and for the
    // scan of an MP3's length. The bytes come first and are held (websound::fetch): the thread that decodes every other
    // sound's next second opens the file, and must not wait for a server.
    dropLoading();
    if (webOut_) {
        trackLoading_ = std::make_shared<std::future<Loaded>>(std::async(std::launch::async,
            [engine = engine_, group = musicGroup_, path = tracks_[idx], up = idx < (int)upwells_.size() ? upwells_[idx] : std::string()]() {
                auto make = [&](const std::string& p) -> ma_sound* {
                    const websound::Bytes held = p.empty() ? nullptr : websound::fetch(p);
                    auto* s = held ? new ma_sound : nullptr;
                    if (s && ma_sound_init_from_file(engine, p.c_str(), MA_SOUND_FLAG_STREAM, group, nullptr, s) != MA_SUCCESS) {
                        delete s;
                        s = nullptr;
                    }
                    if (!s && !p.empty()) fprintf(stderr, "[AudioSystem] Failed to load track: %s\n", p.c_str());
                    return s;
                };
                Loaded l;
                l.music = make(path);
                if (l.music) l.upwell = make(up);
                return l;
            }));
        return;
    }
#endif
    music_ = new ma_sound;

    // Stream; don't decode the entire file. Offline (harness) renders pull the graph far faster than
    // real time and outrun the streamer's page loads — every ~1 s of music came out with a 0.25 s
    // hole — so offline the track is decoded up front, once a recording actually asks for music.
    ma_uint32 flags = (offline_ && musicDecoded_) ? MA_SOUND_FLAG_DECODE : MA_SOUND_FLAG_STREAM;
    if (ma_sound_init_from_file(engine_,
                                tracks_[idx].c_str(),
                                flags,
                                musicGroup_,   // attach to music sub-mix
                                nullptr,
                                music_) != MA_SUCCESS)
    {
        fprintf(stderr, "[AudioSystem] Failed to load track: %s\n", tracks_[idx].c_str());
        delete music_;
        music_ = nullptr;
        return;
    }

    if (idx < (int)upwells_.size() && !upwells_[idx].empty()) {
        upwell_ = new ma_sound;
        if (ma_sound_init_from_file(engine_, upwells_[idx].c_str(), flags, musicGroup_, nullptr, upwell_) != MA_SUCCESS) {
            fprintf(stderr, "[AudioSystem] Failed to load upwell: %s\n", upwells_[idx].c_str());
            delete upwell_;
            upwell_ = nullptr;
        } else {
            ma_sound_set_volume(upwell_, upwellGain_);
        }
    }
    startSynced();
}

#ifdef __EMSCRIPTEN__
void AudioSystem::dropLoading()
{
    if (trackLoading_) trackDropped_.push_back(std::move(trackLoading_));
    trackLoading_ = nullptr;
}

bool AudioSystem::adoptTrack(bool wait)
{
    const auto ready = [](auto& f) { return f->wait_for(std::chrono::seconds(0)) == std::future_status::ready; };
    for (size_t i = 0; i < trackDropped_.size();) {
        if (!ready(trackDropped_[i])) { ++i; continue; }
        const Loaded l = trackDropped_[i]->get();
        for (ma_sound* s : {l.music, l.upwell})
            if (s) { ma_sound_uninit(s); delete s; }
        trackDropped_.erase(trackDropped_.begin() + (ptrdiff_t)i);
    }
    if (!trackLoading_) return true;
    if (!wait && !ready(trackLoading_)) return false;
    const Loaded l = trackLoading_->get();
    trackLoading_ = nullptr;
    music_ = l.music;
    upwell_ = l.upwell;
    if (upwell_) ma_sound_set_volume(upwell_, upwellGain_);
    if (!music_) gapLeft_ = (std::max)(musicGapS_, 5.0f); // (it did not come: the next one after a gap, not at once and for ever)
    else if (!musicPaused_) startSynced();
    return true;
}
#endif

// ── SFX ───────────────────────────────────────────────────────────────────────
// ma_engine_play_sound creates a self-managed, fire-and-forget node attached to
// sfxGroup_ so the SFX sub-mix volume applies automatically.
void AudioSystem::playSfx(const std::string& path)
{
    if (!initialized_) return;
    FPROF_SCOPE("audio.playSfx");
    ma_engine_play_sound(engine_, path.c_str(), sfxGroup_);
}

// Loads a sound playSfx will be asked for and holds on to it: played cold it is opened and decoded inside the click, and in a
// browser, where a file is fetched when it is first opened, the click's frame waited for the server (70-150 ms on a phone).
void AudioSystem::keepSfx(const std::string& path)
{
    if (!initialized_) return;
    ma_sound* s = new ma_sound;
    if (ma_sound_init_from_file(engine_, path.c_str(), MA_SOUND_FLAG_DECODE | MA_SOUND_FLAG_NO_PITCH | MA_SOUND_FLAG_NO_SPATIALIZATION, sfxGroup_, nullptr, s) != MA_SUCCESS) {
        delete s;
        return;
    }
    keptSfx_.push_back(s);
}

// ── Volume setters ────────────────────────────────────────────────────────────
void AudioSystem::setMasterVolume(float v)
{
    masterVol_ = std::clamp(v, 0.0f, 1.0f);
    if (engine_) ma_engine_set_volume(engine_, masterVol_);
}

void AudioSystem::setMusicVolume(float v)
{
    musicVol_ = std::clamp(v, 0.0f, 1.0f);
    applyMusicVolume();
}

void AudioSystem::setSfxVolume(float v)
{
    sfxVol_ = std::clamp(v, 0.0f, 1.0f);
    if (sfxGroup_) ma_sound_group_set_volume(sfxGroup_, sfxVol_);
}

void AudioSystem::setMusicFade(float f)
{
    f = std::clamp(f, 0.0f, 1.0f);
    if (f == musicFade_) return;
    musicFade_ = f;
    applyMusicVolume();
}

void AudioSystem::applyMusicVolume()
{
    if (musicGroup_) ma_sound_group_set_volume(musicGroup_, musicVol_ * musicFade_);
}

uint32_t AudioSystem::sampleRate() const
{
    return engine_ ? ma_engine_get_sample_rate(engine_) : 48000;
}

void AudioSystem::setAmbienceVolume(float v)
{
    ambienceVol_ = std::clamp(v, 0.0f, 1.0f);
    applyAmbienceVolume();
}

void AudioSystem::setAmbienceFade(float f)
{
    f = std::clamp(f, 0.0f, 1.0f);
    if (f == ambienceFade_) return;
    ambienceFade_ = f;
    applyAmbienceVolume();
}

void AudioSystem::applyAmbienceVolume()
{
    if (ambienceGroup_) ma_sound_group_set_volume(ambienceGroup_, ambienceVol_ * ambienceFade_);
}

// ── Ambience voices ───────────────────────────────────────────────────────────
// Loops STREAM in the live app: a voice is created the first time its layer becomes audible, on
// the main thread, and decoding a 36 s FLAC there would be a visible hitch (and ~9 MB of PCM each).
// Offline renders outrun the streamer (see loadTrack), so there they are decoded up front. Not on a phone's page: a muted harness
// run there held some 230 MB of them that a player's page never has (web/MOBILE.md, "Memory"), and records nothing.
bool AudioSystem::loopsDecoded() const
{
#ifdef __EMSCRIPTEN__
    if (phone::active())
        return false;
#endif
    return offline_;
}

int AudioSystem::addAmbienceLoop(const std::string& path)
{
    if (!initialized_ || !ambienceGroup_) return -1;
    auto* snd = new ma_sound;
    const ma_uint32 flags = (loopsDecoded() ? MA_SOUND_FLAG_DECODE : MA_SOUND_FLAG_STREAM) | MA_SOUND_FLAG_NO_SPATIALIZATION;
    if (ma_sound_init_from_file(engine_, path.c_str(), flags, ambienceGroup_, nullptr, snd) != MA_SUCCESS) {
        fprintf(stderr, "[AudioSystem] Failed to load ambience loop: %s\n", path.c_str());
        delete snd;
        return -1;
    }
    ma_sound_set_looping(snd, MA_TRUE);
    ma_sound_set_volume(snd, 0.0f);
    Voice v;
    v.sound = snd;
    voices_.push_back(std::move(v));
    return (int)voices_.size() - 1;
}

int AudioSystem::addAmbienceSynth(std::unique_ptr<AmbientSynth> synth)
{
    if (!initialized_ || !ambienceGroup_ || !synth) return -1;
    auto* snd = new ma_sound;
    if (ma_sound_init_from_data_source(engine_, synth->dataSource(), MA_SOUND_FLAG_NO_SPATIALIZATION,
                                       ambienceGroup_, snd) != MA_SUCCESS) {
        fprintf(stderr, "[AudioSystem] Failed to create ambience synth '%s'\n", synth->kind());
        delete snd;
        return -1;
    }
    ma_sound_set_volume(snd, 0.0f);
    Voice v;
    v.sound = snd;
    v.synth = std::move(synth);
    voices_.push_back(std::move(v));
    return (int)voices_.size() - 1;
}

int AudioSystem::addAmbienceLoopAsync(const std::string& path)
{
    if (!initialized_ || !ambienceGroup_) return -1;
    const ma_uint32 flags = (loopsDecoded() ? MA_SOUND_FLAG_DECODE : MA_SOUND_FLAG_STREAM) | MA_SOUND_FLAG_NO_SPATIALIZATION;
    ma_engine* engine = engine_;
    ma_sound_group* group = ambienceGroup_;
    Voice v;
#ifdef __EMSCRIPTEN__
    const auto open = [engine, group, flags, path, web = webOut_]() {
#else
    const auto open = [engine, group, flags, path]() {
#endif
        Made m;
#ifdef __EMSCRIPTEN__
        const websound::Bytes held = web ? websound::fetch(path) : nullptr; // (loadTrack: the decoding thread waits for no server)
#endif
        auto* snd = new ma_sound;
        if (ma_sound_init_from_file(engine, path.c_str(), flags, group, nullptr, snd) != MA_SUCCESS) {
            fprintf(stderr, "[AudioSystem] Failed to load ambience loop: %s\n", path.c_str());
            delete snd;
            return m;
        }
        ma_sound_set_looping(snd, MA_TRUE);
        ma_sound_set_volume(snd, 0.0f);
        m.sound = snd;
        return m;
    };
    v.pending = std::make_shared<std::future<Made>>(std::async(std::launch::async, open));
    voices_.push_back(std::move(v));
    return (int)voices_.size() - 1;
}

int AudioSystem::addAmbienceSynthAsync(std::function<std::unique_ptr<AmbientSynth>()> make)
{
    if (!initialized_ || !ambienceGroup_ || !make) return -1;
    ma_engine* engine = engine_;
    ma_sound_group* group = ambienceGroup_;
    Voice v;
    v.pending = std::make_shared<std::future<Made>>(std::async(std::launch::async, [engine, group, make]() {
        Made m;
        std::unique_ptr<AmbientSynth> synth = make();
        if (!synth) return m;
        auto* snd = new ma_sound;
        if (ma_sound_init_from_data_source(engine, synth->dataSource(), MA_SOUND_FLAG_NO_SPATIALIZATION, group, snd) !=
            MA_SUCCESS) {
            fprintf(stderr, "[AudioSystem] Failed to create ambience synth '%s'\n", synth->kind());
            delete snd;
            return m;
        }
        ma_sound_set_volume(snd, 0.0f);
        m.sound = snd;
        m.synth = std::move(synth);
        return m;
    }));
    voices_.push_back(std::move(v));
    return (int)voices_.size() - 1;
}

bool AudioSystem::adoptVoice(Voice& v, bool wait)
{
    if (!v.pending) return true;
    if (!wait && v.pending->wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
    Made m = v.pending->get();
    v.pending.reset();
    v.sound = m.sound;
    v.synth = std::move(m.synth);
    v.failed = v.sound == nullptr;
    v.playing = false;
    return true;
}

bool AudioSystem::voiceFailed(int voice) const
{
    return voice >= 0 && voice < (int)voices_.size() && voices_[voice].failed;
}

bool AudioSystem::voicePending(int voice) const
{
    return voice >= 0 && voice < (int)voices_.size() && voices_[voice].pending != nullptr;
}

void AudioSystem::finishPendingVoices()
{
    for (int i = 0; i < (int)voices_.size(); ++i)
        if (voices_[i].pending) {
            adoptVoice(voices_[i], true);
            if (voices_[i].sound) applyVoiceVolume(i);
        }
}

void AudioSystem::applyVoiceVolume(int i)
{
    Voice& v = voices_[i];
    if (v.pending && !adoptVoice(v, false)) return; // not made yet: it takes the gain when it is
    if (!v.sound) return;                           // the worker could not make it
    const float g = (solo_ < 0 || solo_ == i || solo2_ == i) ? v.gain : 0.0f;
    ma_sound_set_volume(v.sound, g);
    // Start/stop on the voice's own gain (not the solo-muted one), so a solo render does not
    // restart the other voices when it ends. A stopped voice costs nothing.
    const bool want = v.gain > 1e-4f;
    if (want && !v.playing) {
        ma_sound_start(v.sound);
        v.playing = true;
    } else if (!want && v.playing) {
        ma_sound_stop(v.sound);
        v.playing = false;
    }
}

void AudioSystem::setVoiceGain(int voice, float gain)
{
    if (voice < 0 || voice >= (int)voices_.size()) return;
    voices_[voice].gain = (std::max)(0.0f, gain);
    applyVoiceVolume(voice);
}

float AudioSystem::voiceGain(int voice) const
{
    return (voice >= 0 && voice < (int)voices_.size()) ? voices_[voice].gain : 0.0f;
}

AmbientSynth* AudioSystem::voiceSynth(int voice) const
{
    // (null while a worker is still making it: the caller's per-frame parameter writes start once it is up)
    return (voice >= 0 && voice < (int)voices_.size() && !voices_[voice].pending) ? voices_[voice].synth.get() : nullptr;
}

void AudioSystem::clearAmbience()
{
    for (Voice& v : voices_)
        adoptVoice(v, true); // (a worker still making one: wait, then release it below)
    for (Voice& v : voices_) {
        if (v.sound) {
            ma_sound_uninit(v.sound); // detaches from the graph before the synth it reads goes away
            delete v.sound;
        }
    }
    voices_.clear();
    for (OneShot& o : oneShots_) {
        ma_sound_uninit(o.sound);
        delete o.sound;
    }
    oneShots_.clear();
}

void AudioSystem::playAmbienceOneShot(const std::string& path, float gain, float pan)
{
    if (!initialized_ || !ambienceGroup_ || gain <= 1e-4f) return;
    if (solo_ >= 0) return;             // a solo render hears one voice, not the gulls as well
    if (oneShots_.size() >= 24) return; // a runaway event rate must not pile up voices
    auto* snd = new ma_sound;
    // DECODE goes through the resource manager's cache: the file is decoded once and shared.
    const ma_uint32 flags = MA_SOUND_FLAG_DECODE | MA_SOUND_FLAG_NO_SPATIALIZATION;
    if (ma_sound_init_from_file(engine_, path.c_str(), flags, ambienceGroup_, nullptr, snd) != MA_SUCCESS) {
        delete snd;
        return;
    }
    ma_sound_set_volume(snd, gain);
    ma_sound_set_pan(snd, std::clamp(pan, -1.0f, 1.0f));
    ma_sound_start(snd);
    oneShots_.push_back({snd});
}

// ── Video sound capture ───────────────────────────────────────────────────────
bool AudioSystem::capturing() const { return tap_ && tap_->mask.load() != 0; }

uint32_t AudioSystem::captureRate() const
{
    const uint32_t r = engine_ ? ma_engine_get_sample_rate(engine_) : 48000;
    return (r == 44100 || r == 48000) ? r : 48000;
}

bool AudioSystem::startCapture(uint32_t busMask)
{
    if (!initialized_ || !tap_ || !tap_->rbOk || !(busMask & BusAll)) return false;
    tap_->mask.store(0, std::memory_order_release);
    // Drop whatever an earlier capture left in the ring (the reader owns the read side; at most one block of the
    // last capture can still land after its stop, long before this).
    for (;;) {
        ma_uint32 n = ma_pcm_rb_available_read(&tap_->rb);
        void* p = nullptr;
        if (n == 0 || ma_pcm_rb_acquire_read(&tap_->rb, &n, &p) != MA_SUCCESS || n == 0) break;
        ma_pcm_rb_commit_read(&tap_->rb, n);
    }
    tap_->lost.store(0);
    capSilence_ = 0;
    if (capRs_) {
        ma_linear_resampler_uninit(capRs_, nullptr);
        delete capRs_;
        capRs_ = nullptr;
    }
    const uint32_t inRate = ma_engine_get_sample_rate(engine_), outRate = captureRate();
    if (inRate != outRate) {
        capRs_ = new ma_linear_resampler;
        ma_linear_resampler_config rc = ma_linear_resampler_config_init(ma_format_f32, 2, inRate, outRate);
        if (ma_linear_resampler_init(&rc, nullptr, capRs_) != MA_SUCCESS) {
            delete capRs_;
            capRs_ = nullptr;
            return false;
        }
    }
    tap_->mask.store(busMask & BusAll, std::memory_order_release);
#ifdef __EMSCRIPTEN__
    if (webOut_) websound::keepPlaying(true); // (a hidden page's sound stops, a recording's does not)
#endif
    return true;
}

void AudioSystem::stopCapture()
{
#ifdef __EMSCRIPTEN__
    if (webOut_) websound::keepPlaying(false);
#endif
    if (tap_) tap_->mask.store(0, std::memory_order_release);
}

uint32_t AudioSystem::readCapture(float* dst, uint32_t maxFrames)
{
    if (!tap_ || !tap_->rbOk || !dst) return 0;
    const uint32_t inRate = ma_engine_get_sample_rate(engine_), outRate = captureRate();
    if (const uint64_t lost = tap_->lost.exchange(0)) capSilence_ += lost * outRate / inRate;
    const uint32_t sil = (uint32_t)(std::min<uint64_t>)(capSilence_, maxFrames);
    std::fill(dst, dst + (size_t)sil * 2, 0.0f);
    capSilence_ -= sil;
    uint32_t done = sil;
    while (done < maxFrames) {
        ma_uint32 n = ma_pcm_rb_available_read(&tap_->rb);
        void* p = nullptr;
        if (n == 0) break;
        if (!capRs_) n = (std::min)(n, maxFrames - done);
        if (ma_pcm_rb_acquire_read(&tap_->rb, &n, &p) != MA_SUCCESS || n == 0) break;
        if (!capRs_) {
            memcpy(dst + (size_t)done * 2, p, (size_t)n * 2 * sizeof(float));
            ma_pcm_rb_commit_read(&tap_->rb, n);
            done += n;
        } else {
            ma_uint64 fin = n, fout = maxFrames - done;
            ma_linear_resampler_process_pcm_frames(capRs_, p, &fin, dst + (size_t)done * 2, &fout);
            ma_pcm_rb_commit_read(&tap_->rb, (ma_uint32)fin);
            done += (uint32_t)fout;
            if (fin == 0 && fout == 0) break;
        }
    }
    return done;
}

void AudioSystem::pumpOffline(uint32_t frames)
{
    if (!initialized_ || !offline_ || frames == 0) return;
    float buf[1024 * 2];
    while (frames > 0) {
        const uint32_t n = (std::min)(frames, 1024u);
        ma_uint64 got = 0;
        ma_engine_read_pcm_frames(engine_, buf, n, &got);
        frames -= n;
    }
}

// ── Offline render ────────────────────────────────────────────────────────────
namespace {
double toDb(double v) { return v > 1e-9 ? 20.0 * std::log10(v) : -120.0; }

bool writeWav16(const std::string& path, const std::vector<int16_t>& pcm, uint32_t sr, uint16_t ch)
{
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    const uint32_t dataBytes = (uint32_t)(pcm.size() * sizeof(int16_t));
    auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    f.write("RIFF", 4); u32(36 + dataBytes); f.write("WAVE", 4);
    f.write("fmt ", 4); u32(16); u16(1); u16(ch); u32(sr); u32(sr * ch * 2); u16((uint16_t)(ch * 2)); u16(16);
    f.write("data", 4); u32(dataBytes);
    f.write(reinterpret_cast<const char*>(pcm.data()), dataBytes);
    return (bool)f;
}
} // namespace

bool AudioSystem::renderWav(const std::string& path, double seconds, uint32_t busMask, int soloVoice,
                            const std::function<void(float)>& perChunk, RenderStats& stats, std::string& err)
{
    if (!initialized_) { err = "audio is not initialised"; return false; }
    if (!offline_) { err = "renderWav needs offline mode (a harness run without --sound)"; return false; }
    seconds = std::clamp(seconds, 0.1, 120.0);
    const uint32_t sr = sampleRate();
    const uint32_t chunk = sr / 60;

    // Mute what was not asked for; restore afterwards.
    auto groupVol = [](ma_sound_group* g, float v) { if (g) ma_sound_group_set_volume(g, v); };
    groupVol(musicGroup_, (busMask & BusMusic) ? musicVol_ * musicFade_ : 0.0f);
    groupVol(sfxGroup_, (busMask & BusSfx) ? sfxVol_ : 0.0f);
    groupVol(ambienceGroup_, (busMask & BusAmbience) ? ambienceVol_ * ambienceFade_ : 0.0f);
    if ((busMask & BusMusic) && !musicDecoded_ && music_) {
        musicDecoded_ = true;
        loadTrack(trackIdx_);
    }
    finishPendingVoices(); // a recording hears every voice asked for before it, as if it had been made at once
    solo_ = (soloVoice >= 0 && soloVoice < (int)voices_.size()) ? soloVoice : -1;
    for (int i = 0; i < (int)voices_.size(); ++i) applyVoiceVolume(i);
    if (solo_ >= 0)
        for (OneShot& o : oneShots_) ma_sound_set_volume(o.sound, 0.0f);

    std::vector<float> buf((size_t)chunk * 2);
    auto pull = [&](uint32_t frames) {
        ma_uint64 got = 0;
        ma_engine_read_pcm_frames(engine_, buf.data(), frames, &got);
        for (size_t i = (size_t)got * 2; i < (size_t)frames * 2; ++i) buf[i] = 0.0f;
    };
    // Pre-roll: lets the 50 ms volume ramps above and just-started voices settle.
    for (uint32_t done = 0; done < sr / 4; done += chunk) {
        if (perChunk) perChunk((float)chunk / (float)sr);
        pull(chunk);
    }

    const uint64_t total = (uint64_t)(seconds * sr);
    std::vector<int16_t> pcm;
    pcm.reserve((size_t)total * 2);
    double sumSq = 0.0, peak = 0.0, secSq = 0.0;
    uint64_t secFrames = 0;
    stats.rmsDbPerSecond.clear();
    for (uint64_t done = 0; done < total; done += chunk) {
        const uint32_t n = (uint32_t)(std::min<uint64_t>)(chunk, total - done);
        if (perChunk) perChunk((float)n / (float)sr);
        pull(n);
        for (uint32_t i = 0; i < n * 2; ++i) {
            const double v = buf[i];
            sumSq += v * v;
            secSq += v * v;
            peak = (std::max)(peak, std::fabs(v));
            pcm.push_back((int16_t)std::lround(std::clamp(v, -1.0, 1.0) * 32767.0));
        }
        secFrames += n;
        if (secFrames >= sr) {
            stats.rmsDbPerSecond.push_back(toDb(std::sqrt(secSq / (double)(secFrames * 2))));
            secSq = 0.0;
            secFrames = 0;
        }
    }

    solo_ = -1;
    solo2_ = -1;
    for (int i = 0; i < (int)voices_.size(); ++i) applyVoiceVolume(i);
    groupVol(musicGroup_, musicVol_ * musicFade_);
    groupVol(sfxGroup_, sfxVol_);
    groupVol(ambienceGroup_, ambienceVol_ * ambienceFade_);

    stats.seconds = (double)total / sr;
    stats.rmsDb = toDb(std::sqrt(sumSq / (std::max<double>)(1.0, (double)total * 2)));
    stats.peakDb = toDb(peak);
    if (!writeWav16(path, pcm, sr, 2)) { err = "could not write " + path; return false; }
    return true;
}
