#pragma once
// Include miniaudio declarations (NOT the implementation — MINIAUDIO_IMPLEMENTATION
// is defined only in AudioSystem.cpp). This brings in the type definitions needed
// for the pointer members below without triggering any conflicting forward declarations.
#include "miniaudio.h"
#include "AmbientSynth.h" // Voice owns its synth (unique_ptr needs the complete type in every TU)

#include <atomic>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>


struct AudioCaptureTap; // AudioSystem.cpp: the node every bus reaches the speakers through

// ── AudioSystem ───────────────────────────────────────────────────────────────
// Thin wrapper around miniaudio that provides:
//   • A sequential music playlist (streaming, no gap between tracks).
//   • Fire-and-forget UI sound effects.
//   • Three independent volume tiers: master > music, master > sfx.
//   • An ambience bus (master > ambience) of long-running voices — looping samples and
//     procedural AmbientSynth voices — each with its own gain, plus positioned one-shots.
//     The sim's Ambience table decides the gains; this class only plays them.
//   • Offline mode (harness runs): the engine has no device. Nothing is audible and nothing is
//     mixed until renderWav() pulls the mix synchronously into a WAV — a deterministic recording
//     of exactly what the listener would hear, for spectrograms and level checks.
//
// Lifecycle (managed by App):
//   init()      — start the audio device (WASAPI on Windows)
//   update(dt)  — call once per frame to advance the playlist on track end
//   cleanup()   — stop all audio and release the device
//
// Simulation integration:
//   App calls sim->setAudio(&audio) after both are initialised so each
//   simulation can set up its own playlist and trigger UI sounds from buildUI.
// ─────────────────────────────────────────────────────────────────────────────
class AudioSystem {
public:
    AudioSystem()  = default;
    ~AudioSystem();

    // Non-copyable — owns native audio resources.
    AudioSystem(const AudioSystem&)            = delete;
    AudioSystem& operator=(const AudioSystem&) = delete;

    void init(bool offline = false);
    void cleanup();
    void update(float dt);   // advance playlist when current track ends

    // ── Music playlist ───────────────────────────────────────────────────────
    // Tracks play in order, then loop back to the first track, with a silent GAP between tracks
    // (default 30 s) so the ambience has room to breathe. The player (Settings -> Sound) can pause,
    // skip and go back; pausing also freezes the gap countdown.
    //
    // UPWELL: a track may carry a second file, a stem written to be layered over it (the composer's
    // `<track>_upwell.mp3`). It starts on the same engine frame as the track, stays sample-locked to
    // it through pause/resume, plays at the gain the sim asks for (setUpwellGain — the sim raises it
    // with the glare on screen), and is allowed to ring out its own tail after the track ends.
    void addTrack(const std::string& path, const std::string& upwellPath = std::string());
    void clearTracks();
    void startMusic();       // begin from track 0
    void stopMusic();
    void playTrack(int idx, bool cued = false); // jump to a track now (no gap). cued: something is timed to it (the intro): a browser waits for the file
    void nextTrack();
    void endTrack();         // end the current track now, as if it had played out: the gap starts
    void prevTrack();        // restarts the current track if more than 3 s in, else the previous one
    void setMusicPaused(bool paused);
    bool musicPaused() const { return musicPaused_; }
    void setMusicGap(float seconds) { musicGapS_ = seconds < 0.0f ? 0.0f : seconds; }
    float musicGap() const { return musicGapS_; }
    // Seconds until the next track starts while between tracks, else 0.
    float gapRemaining() const { return gapLeft_; }
    int  trackIndex() const { return trackIdx_; }
    int  trackCount() const { return (int)tracks_.size(); }
    std::string trackName(int idx) const;   // "gravity_wave.mp3" -> "Gravity Wave"
    const std::string& trackPath(int idx) const; // as given to addTrack (empty if out of range)
    bool musicOn() const { return musicOn_; }         // started and not stopped
    bool trackPlaying() const { return music_ != nullptr; } // a track is loaded (not in a gap)
    bool trackHasUpwell() const { return upwell_ != nullptr; }
    void  setUpwellGain(float g);            // 0..1, the upwell stem's volume under the music bus
    float upwellGain() const { return upwellGain_; }
    float trackPosition() const;            // seconds into the current track
    float trackLength() const;              // seconds, 0 if unknown

    // ── UI sound effects (fire-and-forget, very short) ───────────────────────
    void playSfx(const std::string& path);
    void keepSfx(const std::string& path); // at load: playSfx then has it in memory

    // ── Volume controls (0.0 – 1.0) ──────────────────────────────────────────
    // master  : overall output gain applied to both music and sfx
    // music   : sub-mix gain for streaming background tracks only
    // sfx     : sub-mix gain for UI sound effects only
    void  setMasterVolume(float v);
    void  setMusicVolume(float v);
    void  setSfxVolume(float v);
    float getMasterVolume() const { return masterVol_; }
    float getMusicVolume()  const { return musicVol_;  }
    float getSfxVolume()    const { return sfxVol_;    }
    // A multiplier on the music bus under the user's music volume (the sim fades music out with
    // altitude). 0..1; not persisted.
    void  setMusicFade(float f);
    float musicFade() const { return musicFade_; }

    bool isInitialized() const { return initialized_; }
    bool isOffline() const { return offline_; }
    uint32_t sampleRate() const;

    // ── Ambience bus ─────────────────────────────────────────────────────────
    // A voice plays continuously while its gain is > 0 and is stopped (costs nothing) at 0.
    // Returns a handle >= 0, or -1 if the file could not be loaded.
    int  addAmbienceLoop(const std::string& path);
    int  addAmbienceSynth(std::unique_ptr<AmbientSynth> synth);
    // (2026-10-21) The same, made on a worker thread: the handle is returned at once and the voice is silent until it
    // is ready (it then takes the gain set meanwhile). Opening a FLAC stream (decoding it whole, offline) or building a
    // synth on the main thread was a 5-50 ms hitch each time a layer first became audible (~50 ms on the first frame).
    // `make` runs on the worker. voiceFailed(): the file could not be loaded (known once the worker is done).
    int  addAmbienceLoopAsync(const std::string& path);
    int  addAmbienceSynthAsync(std::function<std::unique_ptr<AmbientSynth>()> make);
    bool voiceFailed(int voice) const;
    bool voicePending(int voice) const;
    void finishPendingVoices(); // waits for every voice still being made (offline renders, teardown)
    void setVoiceGain(int voice, float gain);
    float voiceGain(int voice) const;
    AmbientSynth* voiceSynth(int voice) const;
    void clearAmbience();
    // One-shot on the ambience bus (a gull call): pan in [-1, 1]. Finished ones are reaped in update().
    void playAmbienceOneShot(const std::string& path, float gain, float pan);
    void  setAmbienceVolume(float v);
    // A multiplier on the ambience bus under the user's ambience volume (the sim halves it during
    // the intro). 0..1; not persisted.
    void  setAmbienceFade(float f);
    float ambienceFade() const { return ambienceFade_; }
    float getAmbienceVolume() const { return ambienceVol_; }

    // ── Offline render (offline mode only) ───────────────────────────────────
    enum Bus : uint32_t { BusMusic = 1, BusSfx = 2, BusAmbience = 4, BusAll = 7 };
    struct RenderStats {
        double rmsDb = -120.0, peakDb = -120.0;   // over the whole recording, both channels
        std::vector<double> rmsDbPerSecond;
        double seconds = 0.0;
    };
    // Renders `seconds` of the mix (after a short discarded pre-roll that lets volume ramps and
    // just-started voices settle) into a 16-bit stereo WAV. `busMask` mutes the other buses and
    // `soloVoice` >= 0 mutes every other ambience voice for the duration. `perChunk(dt)` runs
    // between 1/60 s chunks so event layers keep scheduling while the render runs.
    bool renderWav(const std::string& path, double seconds, uint32_t busMask, int soloVoice,
                   const std::function<void(float)>& perChunk, RenderStats& stats, std::string& err);
    void setSolo2(int voice) { solo2_ = voice; } // before renderWav; it clears it

    // ── Video sound capture (VideoRecorder's AAC track) ──────────────────────
    // Every bus reaches the speakers through one tap node (music, sfx, ambience in; their sum out). While a capture
    // is on, the tap also writes the buses in `busMask` (Bus bits) into a lock-free ring: before the master volume
    // (the master is the speakers' knob, so a muted master still records), after each bus's own volume and fades.
    // The ring holds 8 s; if the reader falls further behind, the lost frames come back as silence so the sound's
    // timeline never shrinks against the video's.
    bool startCapture(uint32_t busMask); // false when audio is off or the tap could not be made
    void stopCapture();
    bool capturing() const;
    // The rate readCapture() delivers: the engine's when it is 44.1 or 48 kHz (what AAC takes), else 48 kHz.
    uint32_t captureRate() const;
    // Up to maxFrames interleaved stereo float frames at captureRate(); returns how many. One reader at a time.
    uint32_t readCapture(float* dst, uint32_t maxFrames);
    // Offline mode (no device pulls the graph): mixes `frames` at captureRate() through it, discarded, so the tap
    // sees exactly what a listener would have heard during that time.
    void pumpOffline(uint32_t frames);

private:
    void loadTrack(int idx);    // load + start tracks_[idx] (and its upwell, on the same frame)
    void releaseUpwell(bool keepTail); // keepTail: let it ring out (reaped in update) instead of cutting
    void startSynced();         // start the track and its upwell on one engine frame
    void applyMusicVolume();    // push musicVol_ into the music group
    void applyVoiceVolume(int voice);

    struct Made {
        ma_sound* sound = nullptr;
        std::unique_ptr<AmbientSynth> synth;
    };
    struct Voice {
        ma_sound* sound = nullptr;
        std::unique_ptr<AmbientSynth> synth; // null for a sample loop
        float gain = 0.0f;
        bool playing = false;
        bool failed = false;
        std::shared_ptr<std::future<Made>> pending; // being made on a worker (addAmbience*Async)
    };
    bool adoptVoice(Voice& v, bool wait); // takes a finished worker's voice; false while it is not ready
    struct OneShot {
        ma_sound* sound = nullptr;
    };

    AudioCaptureTap* tap_       = nullptr;  // the capture node (AudioSystem.cpp)
    ma_linear_resampler* capRs_ = nullptr;  // readCapture's resampler when the engine is not 44.1 / 48 kHz
    uint64_t        capSilence_ = 0;        // output frames of silence still owed for ring overflows
    ma_engine*      engine_     = nullptr;
    ma_sound_group* musicGroup_ = nullptr;  // music sub-mix node
    ma_sound_group* sfxGroup_   = nullptr;  // SFX  sub-mix node
    std::vector<ma_sound*> keptSfx_;        // keepSfx: never played, they hold the decoded files
    ma_sound_group* ambienceGroup_ = nullptr;
    ma_sound*       music_      = nullptr;  // currently streaming track
    ma_sound*       upwell_     = nullptr;  // its upwell stem, sample-locked to it (or null)
    ma_sound*       upwellTail_ = nullptr;  // the last track's upwell, ringing out past its end
    float           upwellGain_ = 0.0f;

    std::vector<Voice>   voices_;
    std::vector<OneShot> oneShots_;
    int  solo_ = -1;            // renderWav's solo voice, -1 = none
    int  solo2_ = -1;           // ... and a second one heard with it (harness `audio record solo=a+b`)

    std::vector<std::string> tracks_;
    std::vector<std::string> upwells_;   // parallel to tracks_; empty = none
    int  trackIdx_   = 0;
    bool  musicPaused_ = false;
    bool  musicOn_     = false;   // startMusic() called and not stopped
    float musicGapS_   = 30.0f;
    float gapLeft_     = 0.0f;
    bool initialized_= false;
    bool offline_    = false;
#ifdef __EMSCRIPTEN__
    bool webOut_ = false;       // the page's sound goes out through WebSound.h, not a miniaudio device
    struct Loaded { ma_sound* music = nullptr; ma_sound* upwell = nullptr; };
    std::shared_ptr<std::future<Loaded>> trackLoading_;                // the track asked for last, being fetched and opened
    std::vector<std::shared_ptr<std::future<Loaded>>> trackDropped_;   // ones skipped before they were there
    void dropLoading();
    bool adoptTrack(bool wait = false); // false: a track is still on its way
#endif
    bool loopsDecoded() const;  // the ambience's loops whole in memory, not streamed
    bool musicDecoded_ = false; // offline: music loaded fully decoded (see loadTrack)

    float masterVol_ = 0.4f;
    float musicVol_  = 0.7f;
    float musicFade_ = 1.0f;
    float sfxVol_    = 1.0f;
    float ambienceVol_ = 0.7f;
    float ambienceFade_ = 1.0f;
    void applyAmbienceVolume();
};
