// AmbientSynth.cpp — procedural ambience voices. See AmbientSynth.h for the threading contract.
//
// Building blocks (all per-sample, all allocation-free):
//   Svf    — Andrew Simper's trapezoidal state-variable filter. Stable under per-block modulation,
//            which is the whole point here (gusts sweep a band-pass continuously). `k * bp` is the
//            unity-peak band-pass.
//   Pink   — Paul Kellet's economy pink filter on white noise.
//   Drift  — a smooth random walk in [0, 1]: cosine interpolation between random targets whose
//            spacing is random around 1/rate. Gusts, pitch drift, chorus clustering.
// Levels were set by rendering each synth alone through the harness (tools/harness/scripts/
// ambience_solos.satcmd + imgtools.py audio): at level 1, layer gain 1 and the default ambience
// volume, every kind measures roughly -24 LUFS (ungated) — the table's gains then set the mix.
#include "AmbientSynth.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
constexpr float kPi = 3.14159265358979f;
constexpr float kTwoPi = 6.28318530717959f;

inline float rnd(uint32_t &s)
{
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return (float)(s >> 8) * (1.0f / 16777216.0f);
}

struct Svf
{
    float ic1 = 0, ic2 = 0, a1 = 0, a2 = 0, a3 = 0, k = 1;
    float lp = 0, bp = 0, hp = 0;
    void set(float fc, float q, float sr)
    {
        fc = std::clamp(fc, 10.0f, 0.45f * sr);
        const float g = tanf(kPi * fc / sr);
        k = 1.0f / std::max(q, 0.05f);
        a1 = 1.0f / (1.0f + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }
    void tick(float v0)
    {
        const float v3 = v0 - ic2;
        const float v1 = a1 * ic1 + a2 * v3;
        const float v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2.0f * v1 - ic1;
        ic2 = 2.0f * v2 - ic2;
        lp = v2;
        bp = v1;
        hp = v0 - k * v1 - v2;
    }
    float band() const { return k * bp; } // unity gain at the centre frequency
};

struct Pink
{
    float b0 = 0, b1 = 0, b2 = 0;
    float tick(float w)
    {
        b0 = 0.99765f * b0 + w * 0.0990460f;
        b1 = 0.96300f * b1 + w * 0.2965164f;
        b2 = 0.57000f * b2 + w * 1.0526913f;
        return (b0 + b1 + b2 + w * 0.1848f) * 0.3f;
    }
};

struct Brown
{
    float z = 0;
    float tick(float w)
    {
        z = z * 0.996f + w * 0.06f;
        return z * 1.6f;
    }
};

struct Drift
{
    float a = 0.5f, b = 0.5f, t = 1.0f, dur = 1.0f;
    float tick(float dtS, float rate, uint32_t &s)
    {
        t += dtS;
        if (t >= dur)
        {
            a = b;
            b = rnd(s);
            t = 0.0f;
            dur = (0.5f + rnd(s)) / std::max(rate, 1e-3f);
        }
        const float x = t / dur;
        return a + (b - a) * (0.5f - 0.5f * cosf(kPi * x));
    }
};

// Constant-power pan, p in [-1, 1].
inline void panGains(float p, float &l, float &r)
{
    const float a = (std::clamp(p, -1.0f, 1.0f) + 1.0f) * (kPi * 0.25f);
    l = cosf(a);
    r = sinf(a);
}

// Colour: 0 white, 0.5 pink, 1 brown.
inline float colour(float c, float w, float pk, float br)
{
    if (c < 0.5f)
        return w + (pk - w) * (c * 2.0f);
    return pk + (br - pk) * (c * 2.0f - 1.0f);
}

// Stereo flanger: a short delay swept by a slow LFO (left and right in quadrature) with feedback,
// mixed back over the dry signal — the comb-filter "jet" sweep.
struct Flanger
{
    static constexpr int kLen = 2048; // 42 ms at 48 kHz, a power of two
    float bufL[kLen] = {}, bufR[kLen] = {};
    int w = 0;
    float ph = 0.0f;
    float read(const float *b, float d) const
    {
        float p = (float)w - d;
        while (p < 0.0f)
            p += (float)kLen;
        const int i0 = (int)p;
        const float f = p - (float)i0;
        return b[i0 & (kLen - 1)] * (1.0f - f) + b[(i0 + 1) & (kLen - 1)] * f;
    }
    void process(float &l, float &r, float sr, float rateHz, float maxMs, float fb, float mix)
    {
        ph += kTwoPi * rateHz / sr;
        if (ph > kTwoPi)
            ph -= kTwoPi;
        const float span = std::clamp(maxMs, 0.1f, 15.0f) * 0.001f * sr;
        const float base = 0.0003f * sr;
        const float yl = read(bufL, base + span * (0.5f + 0.5f * sinf(ph)));
        const float yr = read(bufR, base + span * (0.5f + 0.5f * cosf(ph)));
        fb = std::clamp(fb, -0.9f, 0.9f);
        bufL[w] = l + yl * fb;
        bufR[w] = r + yr * fb;
        w = (w + 1) & (kLen - 1);
        l = (l + mix * yl) / (1.0f + 0.5f * mix);
        r = (r + mix * yr) / (1.0f + 0.5f * mix);
    }
};

// Stereo phaser: six first-order all-passes whose break frequency an LFO sweeps between lo and hi
// (log-spaced), with feedback. The coefficient is set once per block — cheap, and inaudible.
struct Phaser
{
    static constexpr int kStages = 6;
    float zl[kStages] = {}, zr[kStages] = {};
    float yl = 0.0f, yr = 0.0f, al = 0.0f, ar = 0.0f, ph = 0.0f;
    static float coef(float f, float sr)
    {
        const float t = tanf(kPi * std::clamp(f, 20.0f, 0.45f * sr) / sr);
        return (t - 1.0f) / (t + 1.0f);
    }
    void setBlock(float dtS, float sr, float rateHz, float depth, float lo, float hi)
    {
        ph += kTwoPi * rateHz * dtS;
        if (ph > kTwoPi)
            ph -= kTwoPi;
        const float d = std::clamp(depth, 0.0f, 1.0f);
        auto sweep = [&](float s) { return lo * powf(hi / lo, 0.5f + 0.5f * d * s); };
        al = coef(sweep(sinf(ph)), sr);
        ar = coef(sweep(cosf(ph)), sr);
    }
    static float chain(float x, float a, float *z)
    {
        for (int k = 0; k < kStages; ++k)
        {
            const float y = a * x + z[k];
            z[k] = x - a * y;
            x = y;
        }
        return x;
    }
    void process(float &l, float &r, float fb, float mix)
    {
        fb = std::clamp(fb, -0.85f, 0.85f);
        yl = chain(l + yl * fb, al, zl);
        yr = chain(r + yr * fb, ar, zr);
        l = (l + mix * yl) / (1.0f + mix);
        r = (r + mix * yr) / (1.0f + mix);
    }
};

// Easing coefficient for a per-block one-pole toward a target with time constant tau.
inline float blockEase(float frames, float sr, float tau) { return 1.0f - expf(-frames / (sr * tau)); }

// Band-limited harmonic wavetable: `harm` partials whose amplitudes fall as h^-bright (even ones
// scaled by 1-odd), normalised to unit peak, linearly interpolated. bright = 1 and harm at Nyquist
// IS a saw; the drone uses it for its organ-like series and the saw stack for a warm saw stack.
// Rebuild is the expensive part (harm x kTab sines), so the shape is cached and only rebuilt when a
// shape parameter actually moves — same rule both callers used separately before this was shared.
struct Wavetable
{
    static constexpr int kTab = 2048;
    float tab[kTab] = {};
    int harm = -1;
    float bright = -1.0f, odd = -1.0f;

    void rebuild(int h, float br, float od)
    {
        float peak = 1e-6f;
        for (int i = 0; i < kTab; ++i)
        {
            const float x = kTwoPi * (float)i / (float)kTab;
            float v = 0.0f;
            for (int k = 1; k <= h; ++k)
            {
                const float a = powf((float)k, -br) * ((k % 2 == 0) ? (1.0f - od) : 1.0f);
                v += a * sinf((float)k * x);
            }
            tab[i] = v;
            peak = std::max(peak, std::fabs(v));
        }
        for (float &v : tab)
            v /= peak;
        harm = h;
        bright = br;
        odd = od;
    }

    void ensure(int h, float br, float od)
    {
        if (h != harm || std::fabs(br - bright) > 0.01f || std::fabs(od - odd) > 0.01f)
            rebuild(h, br, od);
    }

    float lookup(float ph) const
    {
        const float p = ph * (float)kTab;
        const int i0 = (int)p;
        const float f = p - (float)i0;
        return tab[i0 & (kTab - 1)] * (1.0f - f) + tab[(i0 + 1) & (kTab - 1)] * f;
    }
};

// ── wind / air ───────────────────────────────────────────────────────────────────────────────────
// Wind is band-limited noise whose loudness AND pitch rise together in a gust. Four parts:
//   band    coloured noise through two cascaded band-passes (12 dB/oct skirts, the "whoosh"); a
//           gust raises its level strongly and slides its centre up
//   rumble  a little low-passed brown noise (the pressure buffeting a microphone would add)
//   hiss    high-passed white noise growing with the square of the gust (grit, grass, snow)
//   whistle a narrow band that only speaks near gust peaks (edges of rock and ice)
// The output is high-passed at 45 Hz: sub-bass under the music costs headroom and reads as mud.
// Gusts: two random walks (a slow swell and faster puffs) plus a flutter a few times per second.
// One generator, parameterised: desert, alpine, glacier, jet-stream roar, the thin stratosphere.
const AmbientSynth::ParamDef kWindParams[] = {
    {"level", 1.0f},     {"color", 0.4f},     {"center_hz", 500.0f}, {"q", 0.9f},
    {"body", 0.15f},     {"body_hz", 140.0f}, {"gust", 0.7f},        {"gust_rate", 0.35f},
    {"whistle", 0.0f},   {"whistle_hz", 900.0f}, {"width", 0.7f},    {"hiss", 0.25f},
    {"hiss_hz", 3500.0f}, {"flutter", 0.25f},
};
enum
{
    kWLevel,
    kWColor,
    kWCenter,
    kWQ,
    kWBody,
    kWBodyHz,
    kWGust,
    kWGustRate,
    kWWhistle,
    kWWhistleHz,
    kWWidth,
    kWHiss,
    kWHissHz,
    kWFlutter
};

class WindSynth final : public AmbientSynth
{
public:
    WindSynth(uint32_t sr, uint32_t seed)
        : AmbientSynth("wind", kWindParams, (int)(sizeof(kWindParams) / sizeof(kWindParams[0])), sr, seed)
    {
    }

protected:
    void block(float *out, uint32_t n) override
    {
        const float bt = (float)n / sr_;
        const float rate = std::max(p_[kWGustRate], 0.01f);
        const float g = std::clamp(0.55f * slow_.tick(bt, rate * 0.4f, rng_) + 0.45f * fast_.tick(bt, rate * 1.6f, rng_),
                                   0.0f, 1.0f);
        const float depth = std::clamp(p_[kWGust], 0.0f, 1.0f);
        const float flutter = 1.0f + std::clamp(p_[kWFlutter], 0.0f, 1.0f) * depth * 0.6f *
                                         (flut_.tick(bt, 4.0f, rng_) - 0.5f);
        // Gusts are a swing in DECIBELS (+-15 dB at full depth, around g = 0.45 so peaks overshoot):
        // loudness is perceived logarithmically, and a linear swing read as a steady hiss.
        const float gustTarget = exp2f(depth * 5.0f * (g - 0.45f)) * flutter;
        // ... and the band slides +-0.7 octave with them: a gust is higher as well as louder.
        const float fc = p_[kWCenter] * exp2f(1.4f * (g - 0.45f));
        bandL_.set(fc, p_[kWQ], sr_);
        bandL2_.set(fc * 1.1f, p_[kWQ], sr_);
        bandR_.set(fc * 1.06f, p_[kWQ], sr_);
        bandR2_.set(fc * 1.16f, p_[kWQ], sr_);
        bodyL_.set(p_[kWBodyHz], 0.7f, sr_);
        bodyR_.set(p_[kWBodyHz] * 0.93f, 0.7f, sr_);
        hissL_.set(p_[kWHissHz] * (0.8f + 0.5f * g), 0.7f, sr_);
        hissR_.set(p_[kWHissHz] * (0.84f + 0.5f * g), 0.7f, sr_);
        hpL_.set(45.0f, 0.7f, sr_);
        hpR_.set(45.0f, 0.7f, sr_);
        const float wf = p_[kWWhistleHz] * (0.8f + 0.4f * g);
        whL_.set(wf, 28.0f, sr_);
        whR_.set(wf * 1.013f, 28.0f, sr_);
        const float whTarget = p_[kWWhistle] * smooth(0.45f, 0.9f, g) * 2.0f;
        const float hissTarget = p_[kWHiss] * (0.15f + 1.4f * g * g);
        const float w = std::clamp(p_[kWWidth], 0.0f, 1.0f);
        const float norm = 1.0f / sqrtf((1.0f - w) * (1.0f - w) + w * w);
        const float body = std::clamp(p_[kWBody], 0.0f, 1.0f);
        const float c = std::clamp(p_[kWColor], 0.0f, 1.0f);
        const float lvl = p_[kWLevel] * 0.33f;

        for (uint32_t i = 0; i < n; ++i)
        {
            const float x = (float)(i + 1) / (float)n;
            const float gust = gustPrev_ + (gustTarget - gustPrev_) * x;
            const float wh = whPrev_ + (whTarget - whPrev_) * x;
            const float hs = hissPrev_ + (hissTarget - hissPrev_) * x;
            const float wc = bip();
            const float nl = (wc * (1.0f - w) + bip() * w) * norm;
            const float nr = (wc * (1.0f - w) + bip() * w) * norm;
            const float bl = brownL_.tick(nl), br = brownR_.tick(nr);
            const float cl = colour(c, nl, pinkL_.tick(nl), bl);
            const float cr = colour(c, nr, pinkR_.tick(nr), br);
            bandL_.tick(cl);
            bandL2_.tick(bandL_.band());
            bandR_.tick(cr);
            bandR2_.tick(bandR_.band());
            bodyL_.tick(bl);
            bodyR_.tick(br);
            hissL_.tick(nl);
            hissR_.tick(nr);
            whL_.tick(nl);
            whR_.tick(nr);
            hpL_.tick((bandL2_.band() * 1.6f + bodyL_.lp * body) * gust + hissL_.hp * hs * 0.5f + whL_.band() * wh);
            hpR_.tick((bandR2_.band() * 1.6f + bodyR_.lp * body) * gust + hissR_.hp * hs * 0.5f + whR_.band() * wh);
            out[2 * i] = hpL_.hp * lvl;
            out[2 * i + 1] = hpR_.hp * lvl;
        }
        gustPrev_ = gustTarget;
        whPrev_ = whTarget;
        hissPrev_ = hissTarget;
    }

private:
    static float smooth(float a, float b, float x)
    {
        const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }
    Drift slow_, fast_, flut_;
    Svf bandL_, bandL2_, bandR_, bandR2_, bodyL_, bodyR_, hissL_, hissR_, whL_, whR_, hpL_, hpR_;
    Pink pinkL_, pinkR_;
    Brown brownL_, brownR_;
    float gustPrev_ = 1.0f, whPrev_ = 0.0f, hissPrev_ = 0.0f;
};

// ── hum ──────────────────────────────────────────────────────────────────────────────────────────
// Pink noise through a few resonances at f0, 2f0, ... (moderate Q, so it reads as a hum of air
// and machinery rather than a note) plus broadband "air handler" noise, with slow pitch drift and
// a slow swell. The LEO cabin bed and the warm aurora hum are both this.
const AmbientSynth::ParamDef kHumParams[] = {
    {"level", 1.0f}, {"f0", 70.0f},       {"harmonics", 3.0f}, {"q", 10.0f},        {"drift", 25.0f},
    {"drift_rate", 0.05f}, {"air", 0.4f}, {"air_hz", 900.0f},  {"wobble", 0.2f},    {"wobble_rate", 0.15f},
    {"width", 0.6f},
};
enum
{
    kHLevel,
    kHF0,
    kHHarm,
    kHQ,
    kHDrift,
    kHDriftRate,
    kHAir,
    kHAirHz,
    kHWobble,
    kHWobbleRate,
    kHWidth
};

class HumSynth final : public AmbientSynth
{
public:
    HumSynth(uint32_t sr, uint32_t seed)
        : AmbientSynth("hum", kHumParams, (int)(sizeof(kHumParams) / sizeof(kHumParams[0])), sr, seed)
    {
    }

protected:
    void block(float *out, uint32_t n) override
    {
        const float bt = (float)n / sr_;
        const float d = pitch_.tick(bt, p_[kHDriftRate], rng_);
        const float factor = powf(2.0f, p_[kHDrift] * (2.0f * d - 1.0f) / 1200.0f);
        const int harm = std::clamp((int)lroundf(p_[kHHarm]), 1, 4);
        for (int h = 0; h < harm; ++h)
        {
            const float f = p_[kHF0] * (float)(h + 1) * factor;
            resL_[h].set(f, p_[kHQ], sr_);
            resR_[h].set(f * 1.004f, p_[kHQ], sr_);
        }
        airL_.set(p_[kHAirHz], 0.6f, sr_);
        airR_.set(p_[kHAirHz] * 1.1f, 0.6f, sr_);
        hpL_.set(32.0f, 0.7f, sr_);
        hpR_.set(32.0f, 0.7f, sr_);
        const float wob = std::clamp(p_[kHWobble], 0.0f, 1.0f);
        const float swellTarget = (1.0f - wob) + wob * 2.0f * swell_.tick(bt, p_[kHWobbleRate], rng_);
        const float w = std::clamp(p_[kHWidth], 0.0f, 1.0f);
        const float air = p_[kHAir];
        // Resonance gain compensation: a narrower band passes less noise power.
        const float resGain = 1.8f * sqrtf(std::max(p_[kHQ], 0.5f));
        const float lvl = p_[kHLevel] * 0.45f;

        for (uint32_t i = 0; i < n; ++i)
        {
            const float x = (float)(i + 1) / (float)n;
            const float swell = swellPrev_ + (swellTarget - swellPrev_) * x;
            const float wc = bip();
            const float nl = wc * (1.0f - w) + bip() * w;
            const float nr = wc * (1.0f - w) + bip() * w;
            const float pl = pinkL_.tick(nl), pr = pinkR_.tick(nr);
            float l = 0.0f, r = 0.0f;
            for (int h = 0; h < harm; ++h)
            {
                resL_[h].tick(pl);
                resR_[h].tick(pr);
                const float wgt = 1.0f / (float)(h + 1);
                l += resL_[h].band() * wgt;
                r += resR_[h].band() * wgt;
            }
            airL_.tick(pl);
            airR_.tick(pr);
            hpL_.tick((l * resGain + airL_.lp * air) * swell);
            hpR_.tick((r * resGain + airR_.lp * air) * swell);
            out[2 * i] = hpL_.hp * lvl;
            out[2 * i + 1] = hpR_.hp * lvl;
        }
        swellPrev_ = swellTarget;
    }

private:
    Drift pitch_, swell_;
    Svf resL_[4], resR_[4], airL_, airR_, hpL_, hpR_;
    Pink pinkL_, pinkR_;
    float swellPrev_ = 1.0f;
};

// ── beeps ────────────────────────────────────────────────────────────────────────────────────────
// FSK data bursts: a burst is a run of short tone symbols drawn from a few frequencies around the
// carrier, with raised-cosine edges, a random pan and distance, and a small Doppler glide across
// the burst (a passing satellite). Bursts arrive as a Poisson process at `rate` per second, which
// the ambience table drives from how many satellites of a group are within hearing range.
const AmbientSynth::ParamDef kBeepParams[] = {
    {"level", 1.0f},   {"rate", 1.0f},    {"carrier_hz", 2400.0f}, {"spread", 0.25f},
    {"tone_ms", 22.0f}, {"tones_min", 3.0f}, {"tones_max", 10.0f},  {"gap_ms", 6.0f},
    {"doppler", 0.5f}, {"width", 0.8f},   {"bright_hz", 6000.0f},  {"symbols", 3.0f},
};
enum
{
    kBLevel,
    kBRate,
    kBCarrier,
    kBSpread,
    kBToneMs,
    kBTonesMin,
    kBTonesMax,
    kBGapMs,
    kBDoppler,
    kBWidth,
    kBBright,
    kBSymbols
};

class BeepSynth final : public AmbientSynth
{
public:
    BeepSynth(uint32_t sr, uint32_t seed)
        : AmbientSynth("beeps", kBeepParams, (int)(sizeof(kBeepParams) / sizeof(kBeepParams[0])), sr, seed)
    {
    }

protected:
    struct Voice
    {
        bool on = false;
        float gl = 0, gr = 0, amp = 0;
        float sym[4] = {};
        int nsym = 2;
        int tonesLeft = 0;
        int toneLen = 0, pos = 0, gapLeft = 0;
        int burstLen = 1, burstPos = 0;
        float f = 0, phase = 0, glide = 0;
    };

    void startTone(Voice &v)
    {
        v.f = v.sym[(int)(uni() * (float)v.nsym) % v.nsym];
        v.toneLen = std::max(8, (int)(p_[kBToneMs] * (0.6f + 0.8f * uni()) * 0.001f * sr_));
        v.pos = 0;
    }

    void block(float *out, uint32_t n) override
    {
        const float bt = (float)n / sr_;
        // Poisson arrivals, at most a few per block.
        int births = (int)floorf(std::max(p_[kBRate], 0.0f) * bt + uni());
        for (Voice &v : voices_)
        {
            if (births <= 0)
                break;
            if (v.on)
                continue;
            --births;
            v.on = true;
            v.amp = 0.25f + 0.75f * uni() * uni();
            panGains(bip() * std::clamp(p_[kBWidth], 0.0f, 1.0f), v.gl, v.gr);
            v.nsym = std::clamp((int)lroundf(p_[kBSymbols]), 1, 4);
            const float base = p_[kBCarrier] * (1.0f + p_[kBSpread] * bip());
            for (int s = 0; s < v.nsym; ++s)
                v.sym[s] = base * (1.0f + 0.13f * (float)s);
            const int tmin = std::max(1, (int)lroundf(p_[kBTonesMin]));
            const int tmax = std::max(tmin, (int)lroundf(p_[kBTonesMax]));
            v.tonesLeft = tmin + (int)(uni() * (float)(tmax - tmin + 1));
            v.burstLen = std::max(1, (int)((float)v.tonesLeft * (p_[kBToneMs] + p_[kBGapMs]) * 0.001f * sr_));
            v.burstPos = 0;
            v.glide = p_[kBDoppler] * 0.04f * bip();
            v.gapLeft = 0;
            startTone(v);
        }
        lpL_.set(p_[kBBright], 0.7f, sr_);
        lpR_.set(p_[kBBright], 0.7f, sr_);
        const int gap = (int)(p_[kBGapMs] * 0.001f * sr_);
        const int ramp = std::max(2, (int)(0.0025f * sr_));
        const float lvl = p_[kBLevel] * 0.5f;

        for (uint32_t i = 0; i < n; ++i)
        {
            float l = 0.0f, r = 0.0f;
            for (Voice &v : voices_)
            {
                if (!v.on)
                    continue;
                ++v.burstPos;
                if (v.gapLeft > 0)
                {
                    if (--v.gapLeft == 0)
                        startTone(v);
                    continue;
                }
                const float prog = std::min(1.0f, (float)v.burstPos / (float)v.burstLen);
                const float f = v.f * (1.0f + v.glide * (prog - 0.5f));
                v.phase += kTwoPi * f / sr_;
                if (v.phase > kTwoPi)
                    v.phase -= kTwoPi;
                float env = 1.0f;
                if (v.pos < ramp)
                    env = 0.5f - 0.5f * cosf(kPi * (float)v.pos / (float)ramp);
                else if (v.toneLen - v.pos < ramp)
                    env = 0.5f - 0.5f * cosf(kPi * (float)(v.toneLen - v.pos) / (float)ramp);
                // A slightly squared-off sine: the "digital" timbre of a modem blip.
                const float s = tanhf(1.8f * sinf(v.phase)) * env * v.amp;
                l += s * v.gl;
                r += s * v.gr;
                if (++v.pos >= v.toneLen)
                {
                    if (--v.tonesLeft <= 0)
                        v.on = false;
                    else if (gap > 0)
                        v.gapLeft = gap;
                    else
                        startTone(v);
                }
            }
            lpL_.tick(l);
            lpR_.tick(r);
            out[2 * i] = lpL_.lp * lvl;
            out[2 * i + 1] = lpR_.lp * lvl;
        }
    }

private:
    Voice voices_[8];
    Svf lpL_, lpR_;
};

// ── disk ─────────────────────────────────────────────────────────────────────────────────────────
// A room of servers: fan noise, a faint spindle whine, and seek activity — bursts of head clicks
// (an impulse ringing a small high resonance plus a low thunk) at irregular few-ms intervals.
const AmbientSynth::ParamDef kDiskParams[] = {
    {"level", 1.0f}, {"activity", 1.5f}, {"whine", 0.25f}, {"whine_hz", 120.0f}, {"fan", 0.5f},
    {"fan_hz", 1400.0f}, {"click_hz", 2800.0f}, {"seek_ms", 14.0f}, {"clicks", 1.0f}, {"width", 0.7f},
};
enum
{
    kDLevel,
    kDActivity,
    kDWhine,
    kDWhineHz,
    kDFan,
    kDFanHz,
    kDClickHz,
    kDSeekMs,
    kDClicks,
    kDWidth
};

class DiskSynth final : public AmbientSynth
{
public:
    DiskSynth(uint32_t sr, uint32_t seed)
        : AmbientSynth("disk", kDiskParams, (int)(sizeof(kDiskParams) / sizeof(kDiskParams[0])), sr, seed)
    {
    }

protected:
    struct Burst
    {
        bool on = false;
        int left = 0, next = 0, interval = 0;
        float gl = 0, gr = 0, amp = 0;
    };

    void block(float *out, uint32_t n) override
    {
        const float bt = (float)n / sr_;
        int births = (int)floorf(std::max(p_[kDActivity], 0.0f) * bt + uni());
        for (Burst &b : bursts_)
        {
            if (births <= 0)
                break;
            if (b.on)
                continue;
            --births;
            b.on = true;
            b.left = 3 + (int)(uni() * 24.0f * std::max(p_[kDClicks], 0.1f));
            b.interval = std::max(16, (int)(p_[kDSeekMs] * (0.5f + uni()) * 0.001f * sr_));
            b.next = 0;
            b.amp = 0.3f + 0.7f * uni();
            panGains(bip() * std::clamp(p_[kDWidth], 0.0f, 1.0f), b.gl, b.gr);
        }
        clickL_.set(p_[kDClickHz], 5.0f, sr_);
        clickR_.set(p_[kDClickHz] * 1.09f, 5.0f, sr_);
        thunkL_.set(170.0f, 3.0f, sr_);
        thunkR_.set(185.0f, 3.0f, sr_);
        fanL_.set(p_[kDFanHz], 0.6f, sr_);
        fanR_.set(p_[kDFanHz] * 0.9f, 0.6f, sr_);
        hpL_.set(60.0f, 0.7f, sr_);
        hpR_.set(60.0f, 0.7f, sr_);
        const float wobTarget = 0.8f + 0.4f * wob_.tick(bt, 0.3f, rng_);
        const float w = std::clamp(p_[kDWidth], 0.0f, 1.0f);
        const float lvl = p_[kDLevel] * 1.2f;

        for (uint32_t i = 0; i < n; ++i)
        {
            const float x = (float)(i + 1) / (float)n;
            const float wob = wobPrev_ + (wobTarget - wobPrev_) * x;
            float exL = 0.0f, exR = 0.0f;
            for (Burst &b : bursts_)
            {
                if (!b.on || --b.next > 0)
                    continue;
                const float a = b.amp * (0.5f + 0.5f * uni()) * 24.0f;
                exL += a * b.gl;
                exR += a * b.gr;
                b.next = (int)((float)b.interval * (0.4f + 1.2f * uni()));
                if (--b.left <= 0)
                    b.on = false;
            }
            clickL_.tick(exL);
            clickR_.tick(exR);
            thunkL_.tick(exL);
            thunkR_.tick(exR);
            whinePh_ += kTwoPi * p_[kDWhineHz] / sr_;
            if (whinePh_ > kTwoPi)
                whinePh_ -= kTwoPi;
            const float whine = (sinf(whinePh_) * 0.6f + sinf(2.0f * whinePh_) * 0.25f + sinf(3.0f * whinePh_) * 0.1f) *
                                p_[kDWhine] * 0.06f * wob;
            const float wc = bip();
            const float nl = wc * (1.0f - w) + bip() * w;
            const float nr = wc * (1.0f - w) + bip() * w;
            fanL_.tick(pinkL_.tick(nl));
            fanR_.tick(pinkR_.tick(nr));
            const float fan = p_[kDFan] * 0.45f;
            hpL_.tick(clickL_.band() * 0.5f + thunkL_.band() * 0.35f + fanL_.lp * fan + whine);
            hpR_.tick(clickR_.band() * 0.5f + thunkR_.band() * 0.35f + fanR_.lp * fan + whine);
            out[2 * i] = hpL_.hp * lvl;
            out[2 * i + 1] = hpR_.hp * lvl;
        }
        wobPrev_ = wobTarget;
    }

private:
    Burst bursts_[4];
    Svf clickL_, clickR_, thunkL_, thunkR_, fanL_, fanR_, hpL_, hpR_;
    Pink pinkL_, pinkR_;
    Drift wob_;
    float whinePh_ = 0.0f, wobPrev_ = 1.0f;
};

// ── chorus (magnetospheric VLF) ──────────────────────────────────────────────────────────────────
// What a VLF receiver hears in the magnetosphere (the Van Allen Probes / EMFISIS recordings):
// "chorus" — clusters of short rising chirps — over a bed of hiss, occasional whistlers (lightning
// energy dispersed along a field line: a tone falling as f = (D/t)^2), and sferic crackle. The
// chirps and whistlers (not the hiss) run through a slow stereo flanger.
const AmbientSynth::ParamDef kChorusParams[] = {
    {"level", 1.0f},        {"hiss", 0.35f},       {"chorus_rate", 6.0f}, {"chorus_hz", 1400.0f},
    {"chorus_rise", 1.0f},  {"chorus_ms", 260.0f}, {"cluster", 0.7f},     {"whistler_rate", 0.06f},
    {"crackle", 3.0f},      {"width", 0.8f},       {"flange", 0.6f},      {"flange_rate", 0.12f},
    {"flange_ms", 4.0f},    {"flange_fb", 0.55f},
};
enum
{
    kCLevel,
    kCHiss,
    kCRate,
    kCHz,
    kCRise,
    kCMs,
    kCCluster,
    kCWhistler,
    kCCrackle,
    kCWidth,
    kCFlange,
    kCFlangeRate,
    kCFlangeMs,
    kCFlangeFb
};

class ChorusSynth final : public AmbientSynth
{
public:
    ChorusSynth(uint32_t sr, uint32_t seed)
        : AmbientSynth("chorus", kChorusParams, (int)(sizeof(kChorusParams) / sizeof(kChorusParams[0])), sr, seed)
    {
    }

protected:
    struct Chirp
    {
        bool on = false;
        float t = 0, dur = 1, f0 = 1000, rise = 1, phase = 0, amp = 0, gl = 0, gr = 0;
    };
    struct Whistler
    {
        bool on = false;
        float t = 0, dur = 1, t0 = 0, d = 0, phase = 0, amp = 0, gl = 0, gr = 0;
    };

    void block(float *out, uint32_t n) override
    {
        const float bt = (float)n / sr_;
        const float cl = std::clamp(p_[kCCluster], 0.0f, 1.0f);
        const float c = cluster_.tick(bt, 0.12f, rng_);
        const float rate = std::max(p_[kCRate], 0.0f) * ((1.0f - cl) + cl * 2.2f * c * c);
        const float w = std::clamp(p_[kCWidth], 0.0f, 1.0f);
        int births = (int)floorf(rate * bt + uni());
        for (Chirp &ch : chirps_)
        {
            if (births <= 0)
                break;
            if (ch.on)
                continue;
            --births;
            ch.on = true;
            ch.t = 0.0f;
            ch.dur = std::max(0.03f, p_[kCMs] * 0.001f * (0.5f + uni()));
            ch.f0 = p_[kCHz] * (0.65f + 0.8f * uni());
            ch.rise = p_[kCRise] * (0.6f + 0.8f * uni());
            ch.amp = 0.2f + 0.8f * uni() * uni();
            panGains(bip() * w, ch.gl, ch.gr);
        }
        if (uni() < std::max(p_[kCWhistler], 0.0f) * bt)
        {
            for (Whistler &wh : whistlers_)
            {
                if (wh.on)
                    continue;
                wh.on = true;
                wh.dur = 0.8f + 1.2f * uni();
                // f = (D / t)^2 from 7 kHz down to 700 Hz over dur.
                const float fHi = 7000.0f, fLo = 700.0f;
                wh.d = wh.dur / (1.0f / sqrtf(fLo) - 1.0f / sqrtf(fHi));
                wh.t0 = wh.d / sqrtf(fHi);
                wh.t = 0.0f;
                wh.amp = 0.5f + 0.5f * uni();
                panGains(bip() * w * 0.6f, wh.gl, wh.gr);
                break;
            }
        }
        int crackles = (int)floorf(std::max(p_[kCCrackle], 0.0f) * bt + uni());
        int crackleAt[4] = {-1, -1, -1, -1};
        for (int k = 0; k < std::min(crackles, 4); ++k)
            crackleAt[k] = (int)(uni() * (float)n);
        hissL_.set(2600.0f, 0.6f, sr_);
        hissR_.set(2900.0f, 0.6f, sr_);
        crL_.set(3200.0f, 1.2f, sr_);
        crR_.set(3500.0f, 1.2f, sr_);
        const float dt = 1.0f / sr_;
        const float hiss = p_[kCHiss];
        const float lvl = p_[kCLevel] * 0.9f;

        for (uint32_t i = 0; i < n; ++i)
        {
            float l = 0.0f, r = 0.0f;
            for (Chirp &ch : chirps_)
            {
                if (!ch.on)
                    continue;
                const float x = ch.t / ch.dur;
                const float f = ch.f0 * exp2f(ch.rise * powf(x, 0.8f));
                ch.phase += kTwoPi * f * dt;
                if (ch.phase > kTwoPi)
                    ch.phase -= kTwoPi;
                const float env = sinf(kPi * x);
                const float s = sinf(ch.phase) * env * env * ch.amp;
                l += s * ch.gl;
                r += s * ch.gr;
                ch.t += dt;
                if (ch.t >= ch.dur)
                    ch.on = false;
            }
            for (Whistler &wh : whistlers_)
            {
                if (!wh.on)
                    continue;
                const float tt = wh.t0 + wh.t;
                const float f = (wh.d / tt) * (wh.d / tt);
                wh.phase += kTwoPi * f * dt;
                if (wh.phase > kTwoPi)
                    wh.phase -= kTwoPi;
                const float x = wh.t / wh.dur;
                const float env = std::min(1.0f, wh.t / 0.04f) * (1.0f - x) * (1.0f - x);
                const float s = sinf(wh.phase) * env * wh.amp * 0.6f;
                l += s * wh.gl;
                r += s * wh.gr;
                wh.t += dt;
                if (wh.t >= wh.dur)
                    wh.on = false;
            }
            if (p_[kCFlange] > 0.0f)
                flanger_.process(l, r, sr_, p_[kCFlangeRate], p_[kCFlangeMs], p_[kCFlangeFb], p_[kCFlange]);
            float ex = 0.0f;
            for (int k = 0; k < 4; ++k)
                if (crackleAt[k] == (int)i)
                    ex += (0.5f + uni()) * 3.0f;
            crL_.tick(ex * (0.6f + 0.4f * uni()));
            crR_.tick(ex * (0.6f + 0.4f * uni()));
            const float wc = bip();
            hissL_.tick(wc * (1.0f - w) + bip() * w);
            hissR_.tick(wc * (1.0f - w) + bip() * w);
            out[2 * i] = (l + hissL_.band() * hiss * 0.4f + crL_.band() * 0.5f) * lvl;
            out[2 * i + 1] = (r + hissR_.band() * hiss * 0.4f + crR_.band() * 0.5f) * lvl;
        }
    }

private:
    Chirp chirps_[16];
    Whistler whistlers_[3];
    Svf hissL_, hissR_, crL_, crR_;
    Drift cluster_;
    Flanger flanger_;
};

// ── drone ────────────────────────────────────────────────────────────────────────────────────────
// A machine or electrical tone, built to sit UNDER music: a harmonic series on f0 (wavetable, with
// a second detuned copy per side for slow beating), through a phaser; an optional thin whine a few
// octaves up with vibrato (a fridge, a transformer, a server hall); a little air; an optional
// compressor cycle (the hum swells on and drops back like a fridge); and occasional soft low
// "status" tones — short motifs on consonant ratios of a base pitch, not a melody. Pitches are
// meant to be given as multiples of the ambience's tonal root ({"root": k} in the table), so every
// drone in the sim shares a key.
const AmbientSynth::ParamDef kDroneParams[] = {
    {"level", 1.0f},        {"f0", 110.0f},        {"harmonics", 6.0f},   {"bright", 1.0f},
    {"odd", 0.0f},          {"detune", 4.0f},      {"phaser", 0.5f},      {"phaser_rate", 0.08f},
    {"phaser_depth", 0.8f}, {"phaser_fb", 0.5f},   {"whine", 0.0f},       {"whine_ratio", 16.0f},
    {"whine_wobble", 6.0f}, {"air", 0.1f},         {"air_hz", 600.0f},    {"cycle_s", 0.0f},
    {"cycle_depth", 0.5f},  {"tones", 0.05f},      {"tone_ratio", 4.0f},  {"tone_ms", 180.0f},
    {"tone_level", 0.5f},   {"swell", 0.15f},      {"width", 0.6f},
};
enum
{
    kDLvl,
    kDF0,
    kDHarm,
    kDBright,
    kDOdd,
    kDDetune,
    kDPhaser,
    kDPhRate,
    kDPhDepth,
    kDPhFb,
    kDrWhine,
    kDrWhineRatio,
    kDrWhineWobble,
    kDAir,
    kDAirHz,
    kDCycleS,
    kDCycleDepth,
    kDTones,
    kDToneRatio,
    kDToneMs,
    kDToneLevel,
    kDSwell,
    kDDWidth
};

class DroneSynth final : public AmbientSynth
{
public:
    DroneSynth(uint32_t sr, uint32_t seed)
        : AmbientSynth("drone", kDroneParams, (int)(sizeof(kDroneParams) / sizeof(kDroneParams[0])), sr, seed)
    {
        ph_[1] = 0.37f;
        ph_[2] = 0.71f;
    }

protected:
    // Consonant ratios over the tone base (just intonation: 1, 9/8, 5/4, 3/2, 5/3, 2) and a few
    // short motifs over them. Sparse, soft and repeated: status chirps, not a tune.
    static constexpr float kRatios[6] = {1.0f, 1.125f, 1.25f, 1.5f, 1.6667f, 2.0f};
    static constexpr int kMotifs[7][3] = {{0, 0, -1}, {0, 3, -1}, {0, 2, 3}, {3, 0, -1}, {0, 5, -1}, {3, 2, 0}, {0, 3, 5}};

    struct Note
    {
        bool on = false;
        float t = 0.0f, dur = 0.2f, f = 220.0f, ph = 0.0f, amp = 0.0f, gl = 0.7f, gr = 0.7f;
    };

    void block(float *out, uint32_t n) override
    {
        const float bt = (float)n / sr_;
        const int harm = std::clamp((int)lroundf(p_[kDHarm]), 1, 12);
        const float bright = std::max(p_[kDBright], 0.0f), odd = std::clamp(p_[kDOdd], 0.0f, 1.0f);
        tab_.ensure(harm, bright, odd);

        // Compressor cycle: on for 60% of the period, off for 40%, with 2 s ramps.
        float cycleTarget = 1.0f;
        const float period = p_[kDCycleS];
        if (period > 1.0f)
        {
            cycT_ += bt;
            if (cycT_ >= period)
                cycT_ -= period;
            const float onEnd = 0.6f * period;
            const float e = cycT_ < onEnd ? std::min(1.0f, cycT_ / 2.0f) : std::max(0.0f, 1.0f - (cycT_ - onEnd) / 2.0f);
            const float d = std::clamp(p_[kDCycleDepth], 0.0f, 1.0f);
            cycleTarget = (1.0f - d) + d * e;
        }
        const float sw = std::clamp(p_[kDSwell], 0.0f, 1.0f);
        const float swellTarget = ((1.0f - sw) + sw * 2.0f * swell_.tick(bt, 0.07f, rng_)) * cycleTarget;
        phaser_.setBlock(bt, sr_, p_[kDPhRate], p_[kDPhDepth], 180.0f, 2400.0f);
        airL_.set(p_[kDAirHz], 0.6f, sr_);
        airR_.set(p_[kDAirHz] * 1.1f, 0.6f, sr_);
        hpL_.set(30.0f, 0.7f, sr_);
        hpR_.set(30.0f, 0.7f, sr_);
        // Tone phrases (Poisson), each a short motif.
        if (!phraseLeft_ && uni() < std::max(p_[kDTones], 0.0f) * bt)
        {
            motif_ = (int)(uni() * 7.0f) % 7;
            motifPos_ = 0;
            phraseLeft_ = true;
            nextNote_ = 0.0f;
            phrasePan_ = bip() * 0.5f;
            phraseAmp_ = 0.6f + 0.4f * uni();
        }
        if (phraseLeft_)
        {
            nextNote_ -= bt;
            if (nextNote_ <= 0.0f)
            {
                const int step = motifPos_ < 3 ? kMotifs[motif_][motifPos_] : -1;
                if (step < 0)
                    phraseLeft_ = false;
                else
                {
                    for (Note &nt : notes_)
                        if (!nt.on)
                        {
                            nt.on = true;
                            nt.t = 0.0f;
                            nt.dur = std::max(0.04f, p_[kDToneMs] * 0.001f) * 2.5f;
                            nt.f = p_[kDF0] * p_[kDToneRatio] * kRatios[step];
                            nt.amp = phraseAmp_;
                            panGains(phrasePan_, nt.gl, nt.gr);
                            break;
                        }
                    ++motifPos_;
                    nextNote_ = std::max(0.04f, p_[kDToneMs] * 0.001f) * 1.6f;
                }
            }
        }

        const float cents = p_[kDDetune] / 1200.0f;
        const float f0 = std::max(p_[kDF0], 10.0f);
        const float inc0 = f0 / sr_, incUp = f0 * exp2f(cents) / sr_, incDn = f0 * exp2f(-cents) / sr_;
        const float w = std::clamp(p_[kDDWidth], 0.0f, 1.0f);
        const float whine = p_[kDrWhine] * 0.12f;
        const float wobDepth = p_[kDrWhineWobble] / 1200.0f;
        const float fWhine = f0 * p_[kDrWhineRatio];
        const float air = p_[kDAir];
        const float phMix = std::clamp(p_[kDPhaser], 0.0f, 1.0f);
        const float tauTone = std::max(0.02f, p_[kDToneMs] * 0.001f) * 0.5f;
        const float toneLvl = p_[kDToneLevel] * 0.35f;
        const float lvl = p_[kDLvl] * 0.3f;
        const float dt = 1.0f / sr_;

        for (uint32_t i = 0; i < n; ++i)
        {
            const float x = (float)(i + 1) / (float)n;
            const float swell = swellPrev_ + (swellTarget - swellPrev_) * x;
            ph_[0] += inc0;
            ph_[1] += incUp;
            ph_[2] += incDn;
            for (float &p : ph_)
                if (p >= 1.0f)
                    p -= 1.0f;
            const float a = tab_.lookup(ph_[0]), b = tab_.lookup(ph_[1]), c = tab_.lookup(ph_[2]);
            // The detuned copies are a quarter of the mix: at 40% they pumped the level +-7 dB at
            // the beat rate, a slow "wah" that grew tiresome.
            float l = a * 0.75f + (b * (1.0f - w * 0.5f) + c * w * 0.5f) * 0.25f;
            float r = a * 0.75f + (c * (1.0f - w * 0.5f) + b * w * 0.5f) * 0.25f;
            phaser_.process(l, r, p_[kDPhFb], phMix);
            if (whine > 0.0f)
            {
                vib_ += kTwoPi * 0.31f * dt;
                if (vib_ > kTwoPi)
                    vib_ -= kTwoPi;
                phW_ += kTwoPi * fWhine * exp2f(wobDepth * sinf(vib_)) * dt;
                if (phW_ > kTwoPi)
                    phW_ -= kTwoPi;
                const float s = sinf(phW_) * whine;
                l += s;
                r += s;
            }
            const float wc = bip();
            airL_.tick(pinkL_.tick(wc * (1.0f - w) + bip() * w));
            airR_.tick(pinkR_.tick(wc * (1.0f - w) + bip() * w));
            l = l * swell + airL_.lp * air * 2.0f;
            r = r * swell + airR_.lp * air * 2.0f;
            for (Note &nt : notes_)
            {
                if (!nt.on)
                    continue;
                nt.ph += kTwoPi * nt.f * dt;
                if (nt.ph > kTwoPi)
                    nt.ph -= kTwoPi;
                const float env = std::min(1.0f, nt.t / 0.02f) * expf(-nt.t / tauTone);
                const float s = (sinf(nt.ph) + 0.15f * sinf(2.0f * nt.ph)) * env * nt.amp * toneLvl;
                l += s * nt.gl;
                r += s * nt.gr;
                nt.t += dt;
                if (nt.t >= nt.dur)
                    nt.on = false;
            }
            hpL_.tick(l);
            hpR_.tick(r);
            out[2 * i] = hpL_.hp * lvl;
            out[2 * i + 1] = hpR_.hp * lvl;
        }
        swellPrev_ = swellTarget;
    }

private:
    Wavetable tab_;
    float ph_[3] = {0.0f, 0.0f, 0.0f};
    float phW_ = 0.0f, vib_ = 0.0f, cycT_ = 0.0f, swellPrev_ = 1.0f;
    Phaser phaser_;
    Svf airL_, airR_, hpL_, hpR_;
    Pink pinkL_, pinkR_;
    Drift swell_;
    Note notes_[6];
    bool phraseLeft_ = false;
    int motif_ = 0, motifPos_ = 0;
    float nextNote_ = 0.0f, phrasePan_ = 0.0f, phraseAmp_ = 1.0f;
};

// ── saw stack (unused by default) ─────────────────────────────────────────────────────────────────
// The first beam sound (2026-09-27, layer beam_swell), kept as a synth kind for the table: it read as
// an FPV drone, and the beams are now the glare pad (flares on screen) over the site bass below.
// The Reflect Orbital beam light, heard as warmth: about one saw oscillator per beam of light in
// view. A single beam is one oscillator high up and quiet; what makes it read as a twinkle rather
// than a tone is its own slow amplitude shimmer (`shimmer`, each voice its own random rate), which
// averages away into a steady warm wash as voices arrive. More beams add more oscillators — a
// FRACTIONAL count, so the last one crossfades in and the count can never step — each a little
// sharper than the last, so the stack widens and beats as it grows, while the whole stack sinks by
// `fall_oct`: the light getting heavier and lower as the mirrors converge, with `sub` folding in an
// octave below for the body. A shared ~30-cent vibrato, offset per voice so the stack breathes as a
// chord instead of one organ, is the "uneasy warmth" this was asked for.
// Everything pitched is a RATIO of f0_hz (f0 x 2^-(fall_oct) x 2^(cents/1200)), so the voice stays a
// multiple of the tonal root like every other pitched layer ({"root": k} in the table). `fall_oct`
// is a separate parameter rather than a mod on f0_hz because a parameter that is BOTH a table
// `params` entry and a `mod` target is overwritten by the root write every frame — Ambience::update
// applies mods first and the table's root params after.
const AmbientSynth::ParamDef kSawParams[] = {
    {"level", 1.0f},     {"f0_hz", 440.0f},      {"voices", 1.0f},     {"detune_cents", 22.0f},
    {"fall_oct", 0.0f},  {"sub", 0.0f},          {"bright", 0.55f},    {"drive", 0.3f},
    {"shimmer", 0.45f},  {"shimmer_rate", 0.5f}, {"lfo_cents", 30.0f}, {"lfo_rate_hz", 0.19f},
    {"spread", 0.8f},    {"hp_hz", 40.0f},
};
enum
{
    kSwLvl,
    kSwF0,
    kSwVoices,
    kSwDetune,
    kSwFall,
    kSwSub,
    kSwBright,
    kSwDrive,
    kSwShimmer,
    kSwShimRate,
    kSwLfoCents,
    kSwLfoRate,
    kSwSpread,
    kSwHp
};

class SawSynth final : public AmbientSynth
{
public:
    SawSynth(uint32_t sr, uint32_t seed)
        : AmbientSynth("saw", kSawParams, (int)(sizeof(kSawParams) / sizeof(kSawParams[0])), sr, seed)
    {
        for (int v = 0; v < kMaxVoices; ++v)
        {
            ph_[v] = uni();                              // the voices start spread over the cycle
            const float off = kTwoPi * (float)v * 0.37f; // ... and so does their vibrato
            lfoCos_[v] = cosf(off);
            lfoSin_[v] = sinf(off);
            shimRate_[v] = 0.6f + 0.8f * uni();          // each voice shimmers at its own rate
        }
    }

protected:
    static constexpr int kMaxVoices = 12;
    // One FIXED band limit, built once: 16 harmonics is everything the low-pass below this leaves
    // audible, and it stays under Nyquist for the whole range this voice can reach (the table's
    // root tops out at 82 Hz, x12 = 984 Hz for voice 0, x2^(22 cents x 11) for the sharpest — 16
    // x 1.13 kHz = 18 kHz, still below 24 kHz). A pitch-tracking table would be more "correct" and
    // sound identical, but it would rebuild on every beam arriving — a 30k-sine loop on the audio
    // thread, per crossing, for harmonics the low-pass has already muted.
    static constexpr int kTableHarm = 16;
    // Trimmed so a full stack measures about -24 LUFS at level 1, gain 1 (see the file header):
    // measured -23.0 LUFS at the Topaz beam site, all beams in view, via ambience_solos.satcmd.
    static constexpr float kOut = 0.19f;

    void block(float *out, uint32_t n) override
    {
        const float bt = (float)n / sr_;
        const float f0 = std::max(p_[kSwF0], 5.0f) * exp2f(-std::clamp(p_[kSwFall], -2.0f, 5.0f));
        const float voices = std::clamp(p_[kSwVoices], 0.0f, (float)kMaxVoices);
        const int nFull = std::min((int)voices, kMaxVoices);
        const float frac = voices - (float)nFull;
        const float cents = std::clamp(p_[kSwDetune], 0.0f, 200.0f) / 1200.0f;

        // Voice 0 is exactly f0_hz; each further voice is `detune_cents` sharper. `bright` is the
        // table's harmonic roll-off (1.0 with no band limit is a pure saw; below that the top end is
        // softened — warm) and the low-pass below scales with the pitch, so the stack darkens as it
        // sinks. See kTableHarm for why the band limit doesn't follow fTop.
        const float fTop = f0 * exp2f(cents * (float)std::max(nFull, 1));
        tab_.ensure(kTableHarm, std::max(p_[kSwBright], 0.05f), 0.0f);

        const float spread = std::clamp(p_[kSwSpread], 0.0f, 1.0f);
        const float shim = std::clamp(p_[kSwShimmer], 0.0f, 1.0f);
        const float shimRate = std::max(p_[kSwShimRate], 0.0f);
        for (int v = 0; v < kMaxVoices; ++v)
        {
            inc_[v] = f0 * exp2f(cents * (float)v) / sr_;
            panGains(spread * ((v % 2) ? 1.0f : -1.0f) * (float)v / (float)(kMaxVoices - 1), gl_[v], gr_[v]);
            shimGain_[v] = 1.0f - shim * (1.0f - shim_[v].tick(bt, shimRate * shimRate_[v], rng_));
        }

        // Soft saturation on the sum: the stack MUST get louder as beams arrive (that is the whole
        // point of the layer), and tanh is what keeps twelve of them from clipping while it does —
        // the peak stops rising long before the RMS does.
        const float drive = std::clamp(p_[kSwDrive], 0.0f, 1.0f);
        const float sat = 1.0f + 4.0f * drive, satInv = 1.0f / sat, post = 1.0f + 1.5f * drive;
        // Cents as a ratio, linear approximation (1200/ln2 = 1731.2 cents per octave).
        const float lfoDepth = std::clamp(p_[kSwLfoCents], 0.0f, 300.0f) / 1731.0f;
        const float lfoInc = kTwoPi * std::max(p_[kSwLfoRate], 0.0f) * bt;
        const float sub = std::clamp(p_[kSwSub], 0.0f, 1.0f);
        const float fc = std::clamp(fTop * (1.0f + 6.0f * std::max(p_[kSwBright], 0.05f)), 300.0f, 0.42f * sr_);
        const float hp = std::clamp(p_[kSwHp], 10.0f, 4000.0f);
        lpL_.set(fc, 0.7f, sr_);
        lpR_.set(fc * 1.04f, 0.7f, sr_); // a hair apart, so the two sides never sound identical
        hpL_.set(hp, 0.7f, sr_);
        hpR_.set(hp, 0.7f, sr_);
        const float subInc = 0.5f * f0 / sr_;
        const int nv = std::min(kMaxVoices, nFull + (frac > 0.0f ? 1 : 0));
        const float level = p_[kSwLvl];

        for (uint32_t i = 0; i < n; ++i)
        {
            lfoPh_ += lfoInc;
            if (lfoPh_ >= kTwoPi)
                lfoPh_ -= kTwoPi;
            const float sa = sinf(lfoPh_), ca = cosf(lfoPh_);
            float l = 0.0f, r = 0.0f;
            for (int v = 0; v < nv; ++v)
            {
                // sin(lfo + off_v) from one sin/cos pair per block: a rotation per voice, not a
                // per-voice sin. Those offsets are what stop the stack moving as one body.
                float &ph = ph_[v];
                ph += inc_[v] * (1.0f + lfoDepth * (sa * lfoCos_[v] + ca * lfoSin_[v]));
                if (ph >= 1.0f)
                    ph -= 1.0f;
                const float s = tab_.lookup(ph) * shimGain_[v] * (v == nFull ? frac : 1.0f);
                l += s * gl_[v];
                r += s * gr_[v];
            }
            if (sub > 0.0f)
            {
                subPh_ += subInc;
                if (subPh_ >= 1.0f)
                    subPh_ -= 1.0f;
                const float s = sinf(kTwoPi * subPh_) * sub * 0.6f;
                l += s;
                r += s;
            }
            lpL_.tick(tanhf(l * sat) * satInv * post);
            lpR_.tick(tanhf(r * sat) * satInv * post);
            hpL_.tick(lpL_.lp);
            hpR_.tick(lpR_.lp);
            out[2 * i] = hpL_.hp * level * kOut;
            out[2 * i + 1] = hpR_.hp * level * kOut;
        }
    }

private:
    Wavetable tab_;
    float ph_[kMaxVoices] = {};
    float inc_[kMaxVoices] = {};
    float gl_[kMaxVoices] = {}, gr_[kMaxVoices] = {};
    float lfoCos_[kMaxVoices] = {}, lfoSin_[kMaxVoices] = {};
    float shimGain_[kMaxVoices] = {};
    float shimRate_[kMaxVoices] = {};
    Drift shim_[kMaxVoices];
    float lfoPh_ = 0.0f, subPh_ = 0.0f;
    Svf lpL_, lpR_, hpL_, hpR_;
};

// Feedback-delay-network reverb: four delay lines (31.7-49.9 ms x size), a Hadamard mix in the loop
// and a one-pole damping per line, each line's gain set from its own length so the whole tail falls
// 60 dB in `t60` seconds. Enough to turn a dry chord into a space; allocation-free (fixed buffers).
struct Fdn
{
    static constexpr int kLen = 8192; // power of two; 49.9 ms x size 2 at 48 kHz fits (4790)
    float buf[4][kLen] = {};
    int len[4] = {64, 64, 64, 64};
    float g[4] = {};
    float lp[4] = {};
    int w = 0;
    float srSet = 0.0f, t60Set = -1.0f, sizeSet = -1.0f;

    void set(float sr, float t60, float size)
    {
        if (sr == srSet && std::fabs(t60 - t60Set) < 0.02f && std::fabs(size - sizeSet) < 0.02f)
            return;
        static constexpr float kMs[4] = {31.7f, 37.3f, 43.1f, 49.9f};
        for (int k = 0; k < 4; ++k)
        {
            len[k] = std::clamp((int)(kMs[k] * size * 0.001f * sr), 16, kLen - 1);
            g[k] = powf(10.0f, -3.0f * (float)len[k] / (std::max(t60, 0.1f) * sr));
        }
        srSet = sr;
        t60Set = t60;
        sizeSet = size;
    }
    // damp: 0 = bright tail, 1 = very dark.
    void process(float inL, float inR, float damp, float &outL, float &outR)
    {
        float d[4];
        const float c = 1.0f - std::clamp(damp, 0.0f, 0.95f);
        for (int k = 0; k < 4; ++k)
        {
            const float y = buf[k][(w - len[k]) & (kLen - 1)];
            lp[k] += (y - lp[k]) * c;
            d[k] = lp[k] * g[k];
        }
        const float h0 = 0.5f * (d[0] + d[1] + d[2] + d[3]);
        const float h1 = 0.5f * (d[0] - d[1] + d[2] - d[3]);
        const float h2 = 0.5f * (d[0] + d[1] - d[2] - d[3]);
        const float h3 = 0.5f * (d[0] - d[1] - d[2] + d[3]);
        buf[0][w] = inL + h0;
        buf[1][w] = inR + h1;
        buf[2][w] = inL * 0.6f - inR * 0.4f + h2;
        buf[3][w] = inR * 0.6f - inL * 0.4f + h3;
        w = (w + 1) & (kLen - 1);
        outL = d[0] + 0.6f * d[2];
        outR = d[1] + 0.6f * d[3];
    }
};

// ── pad (the glare chorus) ───────────────────────────────────────────────────────────────────────
// Bright flares in view heard as a chord: hollow voices (odd harmonics — a clarinet's, a stopped
// pipe's — through a low-pass and a long FDN tail), one after another as more flares glare, each in
// the sim's key. The sim writes three pitch-class masks RELATIVE to f0_hz (bit k = k semitones above
// it): the SCALE (the music's own pitch set), the CHORD the music is on now, and TENSION tones (the
// minor second and tritone by default, ambience.json "tonality") that are only reached by the last
// voices. Voices are placed by a fixed LADDER of roles, so what a given number of flares sounds like
// is always the same shape in whatever key:
//   1 flare  ~ 2 voices: the chord's fifth and octave — open, hollow, no third: a single glint
//   more     the root below, then the third high up, the ninth against the octave (the first
//            cluster), the fifth an octave down, the seventh, the root two octaves down, the sixth
//            against the fifth, a TENSION tone a semitone off the root, a low fifth, the tritone.
// So the stack widens downward and fills in with seconds as flares gather: deeper and more crowded,
// still inside the music's notes until the very end, where the tension tones rub against it.
// Every voice has its own slow pitch WARP (a drift of +-warp_cents, which the table grows with the
// glare): the chord never quite sits still, the way gravity_wave's piano bends under it. A voice
// that joins BLOOMS: louder for bloom_s, with a glassy octave partial on top — the fleeting part —
// then settles into the chord or fades with the flare. `voices` is fractional (the last voice
// crossfades), so the count can never step. A chord change glides every voice to its new note over
// glide_s instead of jumping.
const AmbientSynth::ParamDef kPadParams[] = {
    {"level", 1.0f},
    {"f0_hz", 330.0f},
    {"scale_mask", 1453.0f, true}, // Aeolian until the sim says otherwise (1 2 b3 4 5 b6 b7)
    {"chord_mask", 129.0f, true},  // root + fifth
    {"tension_mask", 66.0f, true}, // b2 + #4
    {"voices", 0.0f},
    {"hollow", 0.8f},
    {"bright", 1.6f},
    {"detune_cents", 5.0f},
    {"warp_cents", 10.0f},
    {"warp_rate", 0.06f},
    {"glide_s", 0.9f},
    {"attack_s", 0.4f},
    {"release_s", 1.1f},
    {"bloom", 0.8f},
    {"bloom_s", 1.4f},
    {"shimmer", 0.25f},
    {"cutoff_hz", 2400.0f},
    {"reverb", 0.4f},
    {"reverb_s", 4.5f},
    {"spread", 0.8f},
    {"hp_hz", 110.0f},
};
enum
{
    kPdLvl,
    kPdF0,
    kPdScale,
    kPdChord,
    kPdTension,
    kPdVoices,
    kPdHollow,
    kPdBright,
    kPdDetune,
    kPdWarp,
    kPdWarpRate,
    kPdGlide,
    kPdAttack,
    kPdRelease,
    kPdBloom,
    kPdBloomS,
    kPdShimmer,
    kPdCutoff,
    kPdReverb,
    kPdReverbS,
    kPdSpread,
    kPdHp
};

class PadSynth final : public AmbientSynth
{
public:
    PadSynth(uint32_t sr, uint32_t seed)
        : AmbientSynth("pad", kPadParams, (int)(sizeof(kPadParams) / sizeof(kPadParams[0])), sr, seed)
    {
        sine_.rebuild(1, 1.0f, 0.0f);
        for (int v = 0; v < kMaxVoices; ++v)
        {
            phA_[v] = uni();
            phB_[v] = uni();
            phS_[v] = uni();
            warpRate_[v] = 0.7f + 0.6f * uni();
            shimRate_[v] = 0.5f + 0.9f * uni();
            // Alternate sides, wider for later (lower, busier) voices.
            pan_[v] = ((v % 2) ? 1.0f : -1.0f) * (0.2f + 0.8f * (float)v / (float)(kMaxVoices - 1));
        }
    }

protected:
    static constexpr int kMaxVoices = 12;
    static constexpr int kTableHarm = 10; // f0 x 2^(26/12) x 10 stays under Nyquist for f0 < 470 Hz
    // Trimmed so four voices at level 1, gain 1 measure about -24 LUFS (see the file header).
    static constexpr float kOut = 0.055f;

    enum RoleKind
    {
        kChord,
        kScale,
        kTension
    };
    struct Role
    {
        float pref; // preferred interval, semitones from f0
        RoleKind kind;
    };
    // The ladder (see the class comment). A chord role takes the nearest chord tone within 3
    // semitones, else a scale tone; a scale role the nearest unused scale tone; a tension role the
    // nearest tension tone within 7, else a scale tone. No two voices share a note.
    static constexpr Role kRoles[kMaxVoices] = {
        {7.0f, kChord},  {12.0f, kChord},  {0.0f, kChord},   {15.5f, kChord},  {14.0f, kScale},    {-5.0f, kChord},
        {10.5f, kScale}, {-12.0f, kChord}, {8.5f, kScale},   {13.0f, kTension}, {-17.0f, kChord}, {18.0f, kTension},
    };

    static bool has(uint16_t m, int iv) { return (m >> (((iv % 12) + 12) % 12)) & 1u; }

    void placeVoices(uint16_t scale, uint16_t chord, uint16_t tension)
    {
        if (!chord)
            chord = 129; // root + fifth
        scale |= chord | 1u;
        uint64_t used = 0; // bit (iv + 24)
        auto search = [&](uint16_t m, float pref, float maxDist) -> int
        {
            int best = INT32_MIN;
            float bestD = 1e9f;
            for (int iv = -24; iv <= 26; ++iv)
            {
                if (!has(m, iv) || (used >> (iv + 24)) & 1ull)
                    continue;
                const float d = std::fabs((float)iv - pref);
                if (d <= maxDist && d < bestD)
                {
                    bestD = d;
                    best = iv;
                }
            }
            return best;
        };
        for (int v = 0; v < kMaxVoices; ++v)
        {
            const Role &r = kRoles[v];
            int iv = INT32_MIN;
            if (r.kind == kChord)
            {
                iv = search(chord, r.pref, 3.0f);
                if (iv == INT32_MIN)
                    iv = search(scale, r.pref, 3.0f);
            }
            else if (r.kind == kScale)
                iv = search(scale, r.pref, 3.0f);
            else if (tension)
                iv = search(tension, r.pref, 7.0f);
            if (iv == INT32_MIN)
                iv = search(scale, r.pref, 99.0f);
            if (iv == INT32_MIN)
                iv = (int)r.pref;
            used |= 1ull << (iv + 24);
            note_[v] = (float)iv;
            if (!placed_)
                cur_[v] = (float)iv; // the first placement doesn't glide in from nowhere
        }
        placed_ = true;
    }

    void block(float *out, uint32_t n) override
    {
        const float bt = (float)n / sr_;
        const uint16_t scale = (uint16_t)std::clamp((int)lroundf(p_[kPdScale]), 0, 4095);
        const uint16_t chord = (uint16_t)std::clamp((int)lroundf(p_[kPdChord]), 0, 4095);
        const uint16_t tension = (uint16_t)std::clamp((int)lroundf(p_[kPdTension]), 0, 4095);
        if (!placed_ || scale != scale_ || chord != chord_ || tension != tension_)
        {
            scale_ = scale;
            chord_ = chord;
            tension_ = tension;
            placeVoices(scale, chord, tension);
        }
        const float bright = std::max(p_[kPdBright], 0.3f), hollow = std::clamp(p_[kPdHollow], 0.0f, 1.0f);
        tab_.ensure(kTableHarm, bright, hollow);

        const float f0 = std::max(p_[kPdF0], 20.0f);
        const float voices = std::clamp(p_[kPdVoices], 0.0f, (float)kMaxVoices);
        const float aAtk = 1.0f - expf(-bt / std::max(p_[kPdAttack], 0.01f));
        const float aRel = 1.0f - expf(-bt / std::max(p_[kPdRelease], 0.01f));
        const float aGlide = 1.0f - expf(-bt / std::max(p_[kPdGlide], 0.01f));
        const float bloomDecay = expf(-bt / std::max(p_[kPdBloomS], 0.05f));
        const float aBloom = 1.0f - expf(-bt / 0.04f); // the bloom's own 40 ms rise: no click
        const float bloomAmt = std::clamp(p_[kPdBloom], 0.0f, 2.0f);
        const float warp = std::clamp(p_[kPdWarp], 0.0f, 200.0f);
        const float shim = std::clamp(p_[kPdShimmer], 0.0f, 1.0f);
        const float det = std::clamp(p_[kPdDetune], 0.0f, 100.0f) / 2400.0f; // half the spread, octaves
        const float spread = std::clamp(p_[kPdSpread], 0.0f, 1.0f);

        float bloomSum = 0.0f;
        int nv = 0;
        for (int v = 0; v < kMaxVoices; ++v)
        {
            const float gt = std::clamp(voices - (float)v, 0.0f, 1.0f);
            if (gt >= 0.5f && gtPrev_[v] < 0.5f)
                bloomEnv_[v] = 1.0f; // a voice joins: it blooms
            gtPrev_[v] = gt;
            gate_[v] += (gt - gate_[v]) * (gt > gate_[v] ? aAtk : aRel);
            bloomEnv_[v] *= bloomDecay;
            bloomLvl_[v] += (bloomEnv_[v] - bloomLvl_[v]) * aBloom;
            cur_[v] += (note_[v] - cur_[v]) * aGlide;
            const float w = warp * (2.0f * warp_[v].tick(bt, p_[kPdWarpRate] * warpRate_[v], rng_) - 1.0f);
            const float f = f0 * exp2f((cur_[v] + w * 0.01f) / 12.0f);
            incA_[v] = f * exp2f(det) / sr_;
            incB_[v] = f * exp2f(-det) / sr_;
            incS_[v] = 2.0f * f * 1.0015f / sr_;
            const float sg = 1.0f - shim * (1.0f - shim_[v].tick(bt, shimRate_[v], rng_));
            ampTarget_[v] = gate_[v] * (1.0f + bloomAmt * bloomLvl_[v]) * sg;
            sparkTarget_[v] = gate_[v] * bloomAmt * bloomLvl_[v] * 0.35f;
            panGains(spread * std::clamp(pan_[v] - 0.2f, -1.0f, 1.0f), glA_[v], grA_[v]);
            panGains(spread * std::clamp(pan_[v] + 0.2f, -1.0f, 1.0f), glB_[v], grB_[v]);
            bloomSum += gate_[v] * bloomLvl_[v];
            if (ampTarget_[v] > 1e-5f || amp_[v] > 1e-5f)
                nv = v + 1;
        }

        // The low-pass opens a little with the blooms: a new flare is brighter than the chord.
        const float fc = std::clamp(p_[kPdCutoff] * (1.0f + 0.6f * std::min(bloomSum, 2.0f)), 200.0f, 0.42f * sr_);
        lpL_.set(fc, 0.6f, sr_);
        lpR_.set(fc * 1.05f, 0.6f, sr_);
        const float hp = std::clamp(p_[kPdHp], 20.0f, 2000.0f);
        hpL_.set(hp, 0.7f, sr_);
        hpR_.set(hp, 0.7f, sr_);
        const float wet = std::clamp(p_[kPdReverb], 0.0f, 1.0f);
        fdn_.set(sr_, std::max(p_[kPdReverbS], 0.2f), 1.6f);
        const float level = p_[kPdLvl] * kOut;

        for (uint32_t i = 0; i < n; ++i)
        {
            const float x = (float)(i + 1) / (float)n;
            float l = 0.0f, r = 0.0f;
            for (int v = 0; v < nv; ++v)
            {
                const float a = amp_[v] + (ampTarget_[v] - amp_[v]) * x;
                const float sp = spark_[v] + (sparkTarget_[v] - spark_[v]) * x;
                phA_[v] += incA_[v];
                if (phA_[v] >= 1.0f)
                    phA_[v] -= 1.0f;
                phB_[v] += incB_[v];
                if (phB_[v] >= 1.0f)
                    phB_[v] -= 1.0f;
                const float sa = tab_.lookup(phA_[v]) * a * 0.5f, sb = tab_.lookup(phB_[v]) * a * 0.5f;
                l += sa * glA_[v] + sb * glB_[v];
                r += sa * grA_[v] + sb * grB_[v];
                if (sp > 1e-5f)
                {
                    phS_[v] += incS_[v];
                    if (phS_[v] >= 1.0f)
                        phS_[v] -= 1.0f;
                    const float s = sine_.lookup(phS_[v]) * sp;
                    l += s * glB_[v];
                    r += s * grA_[v];
                }
            }
            lpL_.tick(l);
            lpR_.tick(r);
            float wl, wr;
            fdn_.process(lpL_.lp, lpR_.lp, 0.35f, wl, wr);
            hpL_.tick(lpL_.lp * (1.0f - 0.5f * wet) + wl * wet * 0.8f);
            hpR_.tick(lpR_.lp * (1.0f - 0.5f * wet) + wr * wet * 0.8f);
            // A soft ceiling for twelve voices blooming at once. Kept gentle: at 1.4x the chord's
            // difference tones (third-order intermodulation) showed up as mud below 200 Hz.
            out[2 * i] = tanhf(hpL_.hp * level * 0.6f) / 0.6f;
            out[2 * i + 1] = tanhf(hpR_.hp * level * 0.6f) / 0.6f;
        }
        for (int v = 0; v < kMaxVoices; ++v)
        {
            amp_[v] = ampTarget_[v];
            spark_[v] = sparkTarget_[v];
        }
    }

private:
    Wavetable tab_, sine_;
    Drift warp_[kMaxVoices], shim_[kMaxVoices];
    float warpRate_[kMaxVoices] = {}, shimRate_[kMaxVoices] = {}, pan_[kMaxVoices] = {};
    float note_[kMaxVoices] = {}, cur_[kMaxVoices] = {}; // interval (semitones): placed, and gliding
    float gate_[kMaxVoices] = {}, gtPrev_[kMaxVoices] = {}, bloomEnv_[kMaxVoices] = {}, bloomLvl_[kMaxVoices] = {};
    float amp_[kMaxVoices] = {}, ampTarget_[kMaxVoices] = {}, spark_[kMaxVoices] = {}, sparkTarget_[kMaxVoices] = {};
    float phA_[kMaxVoices] = {}, phB_[kMaxVoices] = {}, phS_[kMaxVoices] = {};
    float incA_[kMaxVoices] = {}, incB_[kMaxVoices] = {}, incS_[kMaxVoices] = {};
    float glA_[kMaxVoices] = {}, grA_[kMaxVoices] = {}, glB_[kMaxVoices] = {}, grB_[kMaxVoices] = {};
    uint16_t scale_ = 0, chord_ = 0, tension_ = 0;
    bool placed_ = false;
    Svf lpL_, lpR_, hpL_, hpR_;
    Fdn fdn_;
};

// ── bass (the beam-site hum) ─────────────────────────────────────────────────────────────────────
// A pedal on the tonic for where Reflect beams concentrate: a harmonic tone on f0 beating against a
// copy `beat_hz` sharp (the two sides beat against each other, so the throb moves across the head),
// the fifth above it, a sine an octave below, all driven into a soft clip and low-passed — then a
// slow SAG: the pitch drifts down by up to `bend_cents` and back (gravity_wave's queasy bass), with
// a slow amplitude throb on top. The table grows the sag, the drive and the sub with the number of
// beams concentrated near the listener.
const AmbientSynth::ParamDef kBassParams[] = {
    {"level", 1.0f},     {"f0_hz", 82.0f},     {"fifth", 0.3f},       {"sub", 0.35f},
    {"bright", 1.3f},    {"hollow", 0.3f},     {"beat_hz", 0.3f},     {"throb", 0.25f},
    {"throb_rate", 0.11f}, {"bend_cents", 0.0f}, {"bend_rate", 0.035f}, {"drive", 0.35f},
    {"cutoff_hz", 420.0f}, {"width", 0.5f},    {"hp_hz", 28.0f},
};
enum
{
    kBsLvl,
    kBsF0,
    kBsFifth,
    kBsSub,
    kBsBright,
    kBsHollow,
    kBsBeat,
    kBsThrob,
    kBsThrobRate,
    kBsBend,
    kBsBendRate,
    kBsDrive,
    kBsCutoff,
    kBsWidth,
    kBsHp
};

class BassSynth final : public AmbientSynth
{
public:
    BassSynth(uint32_t sr, uint32_t seed)
        : AmbientSynth("bass", kBassParams, (int)(sizeof(kBassParams) / sizeof(kBassParams[0])), sr, seed)
    {
        for (float &p : ph_)
            p = uni();
    }

protected:
    // Trimmed so level 1, gain 1 measures about -24 LUFS (see the file header).
    static constexpr float kOut = 0.21f;

    void block(float *out, uint32_t n) override
    {
        const float bt = (float)n / sr_;
        tab_.ensure(8, std::max(p_[kBsBright], 0.3f), std::clamp(p_[kBsHollow], 0.0f, 1.0f));
        const float sag = p_[kBsBend] * bend_.tick(bt, p_[kBsBendRate], rng_); // down only
        const float f = std::max(p_[kBsF0], 15.0f) * exp2f(-sag / 1200.0f);
        const float beat = std::clamp(p_[kBsBeat], 0.0f, 10.0f);
        inc_[0] = f / sr_;
        inc_[1] = (f + beat) / sr_;
        inc_[2] = 1.5f * f / sr_;
        inc_[3] = (1.5f * f + 0.7f * beat) / sr_;
        inc_[4] = 0.5f * f / sr_;
        throbPh_ += kTwoPi * std::max(p_[kBsThrobRate], 0.0f) * bt;
        if (throbPh_ > kTwoPi)
            throbPh_ -= kTwoPi;
        const float th = std::clamp(p_[kBsThrob], 0.0f, 1.0f);
        const float ampTarget = 1.0f - th * (0.5f + 0.5f * sinf(throbPh_));
        const float fifth = std::clamp(p_[kBsFifth], 0.0f, 1.0f), sub = std::clamp(p_[kBsSub], 0.0f, 1.0f);
        const float w = std::clamp(p_[kBsWidth], 0.0f, 1.0f);
        const float drive = std::clamp(p_[kBsDrive], 0.0f, 1.0f);
        const float sat = 1.0f + 5.0f * drive, satInv = 1.0f / sat;
        const float fc = std::clamp(p_[kBsCutoff], 60.0f, 0.42f * sr_);
        lpL_.set(fc, 0.8f, sr_);
        lpR_.set(fc * 1.04f, 0.8f, sr_);
        hpL_.set(std::clamp(p_[kBsHp], 15.0f, 200.0f), 0.7f, sr_);
        hpR_.set(std::clamp(p_[kBsHp], 15.0f, 200.0f), 0.7f, sr_);
        const float level = p_[kBsLvl] * kOut;

        for (uint32_t i = 0; i < n; ++i)
        {
            const float x = (float)(i + 1) / (float)n;
            const float amp = ampPrev_ + (ampTarget - ampPrev_) * x;
            for (int k = 0; k < 5; ++k)
            {
                ph_[k] += inc_[k];
                if (ph_[k] >= 1.0f)
                    ph_[k] -= 1.0f;
            }
            const float a = tab_.lookup(ph_[0]), b = tab_.lookup(ph_[1]);
            const float c = tab_.lookup(ph_[2]) * fifth, d = tab_.lookup(ph_[3]) * fifth;
            const float s = sinf(kTwoPi * ph_[4]) * sub;
            // The beating pair split across the sides by `width`: the throb of the beat moves.
            float l = (a * (1.0f - 0.5f * w) + b * 0.5f * w) * 0.6f + (c * (1.0f - 0.5f * w) + d * 0.5f * w) * 0.35f + s;
            float r = (b * (1.0f - 0.5f * w) + a * 0.5f * w) * 0.6f + (d * (1.0f - 0.5f * w) + c * 0.5f * w) * 0.35f + s;
            l = tanhf(l * amp * sat) * satInv * (1.0f + drive);
            r = tanhf(r * amp * sat) * satInv * (1.0f + drive);
            lpL_.tick(l);
            lpR_.tick(r);
            hpL_.tick(lpL_.lp);
            hpR_.tick(lpR_.lp);
            out[2 * i] = hpL_.hp * level;
            out[2 * i + 1] = hpR_.hp * level;
        }
        ampPrev_ = ampTarget;
    }

private:
    Wavetable tab_;
    Drift bend_;
    float ph_[5] = {}, inc_[5] = {};
    float throbPh_ = 0.0f, ampPrev_ = 1.0f;
    Svf lpL_, lpR_, hpL_, hpR_;
};

// ── surf ─────────────────────────────────────────────────────────────────────────────────────────
// Breaking waves. Each wave: a swell that builds (low roar rising), the break (a bright broadband
// burst), a roar that opens up and dies away, then the wash — fizz whose band slides down as the
// water drains back. Two wave trains at incommensurate periods keep it from sounding like a
// metronome, over a constant bed of distant surf. Pink noise, not brown, and high-passed at 55 Hz:
// real surf is broadband; a brown-noise roar was a sub-bass wall with no wave in it.
// `distance` 0 = on the beach, 1 = open ocean out of sight of the break (no crash, a soft low wash).
const AmbientSynth::ParamDef kSurfParams[] = {
    {"level", 1.0f}, {"period", 10.0f},  {"jitter", 0.3f},  {"roar_hz", 600.0f}, {"fizz", 0.6f},
    {"fizz_hz", 3200.0f}, {"distance", 0.0f}, {"bed", 0.3f}, {"width", 0.7f}, {"crash", 0.7f},
};
enum
{
    kSLevel,
    kSPeriod,
    kSJitter,
    kSRoarHz,
    kSFizz,
    kSFizzHz,
    kSDistance,
    kSBed,
    kSWidth,
    kSCrash
};

class SurfSynth final : public AmbientSynth
{
public:
    SurfSynth(uint32_t sr, uint32_t seed)
        : AmbientSynth("surf", kSurfParams, (int)(sizeof(kSurfParams) / sizeof(kSurfParams[0])), sr, seed)
    {
        trains_[0].t = 0.3f;
        trains_[1].t = 0.75f;
        trains_[1].scale = 1.37f;
        trains_[1].amp = 0.55f;
    }

protected:
    static constexpr float kBreak = 0.42f; // phase of the break within a wave

    struct Train
    {
        float t = 0.0f; // phase within the current wave, 0..1
        float dur = 10.0f;
        float scale = 1.0f, amp = 1.0f, size = 1.0f, pan = 0.0f;
        float sinceBreak = 100.0f; // seconds
    };

    // Swell+roar and wash envelopes of one wave at phase x.
    static void envelopes(float x, float &roar, float &wash)
    {
        if (x < kBreak)
        {
            const float b = x / kBreak;
            roar = 0.3f * b * b;
        }
        else
        {
            const float y = x - kBreak;
            roar = std::min(1.0f, 0.3f + y / 0.02f) * expf(-y / 0.12f);
        }
        const float y = x - (kBreak + 0.04f);
        wash = y > 0.0f ? std::min(1.0f, y / 0.05f) * expf(-y / 0.2f) : 0.0f;
    }

    void block(float *out, uint32_t n) override
    {
        const float bt = (float)n / sr_;
        const float dist = std::clamp(p_[kSDistance], 0.0f, 1.0f);
        float roarT = 0.0f, washT = 0.0f, crashT = 0.0f, panR = 0.0f, panW = 0.0f;
        for (Train &tr : trains_)
        {
            const float before = tr.t;
            tr.t += bt / tr.dur;
            tr.sinceBreak += bt;
            if (before < kBreak && tr.t >= kBreak)
                tr.sinceBreak = 0.0f;
            if (tr.t >= 1.0f)
            {
                tr.t -= 1.0f;
                tr.dur = std::max(2.0f, p_[kSPeriod] * tr.scale * (1.0f + p_[kSJitter] * bip()));
                tr.size = 0.45f + 0.55f * uni();
                tr.pan = bip() * 0.5f;
            }
            float r, w;
            envelopes(tr.t, r, w);
            const float a = tr.amp * tr.size;
            roarT += r * a;
            washT += w * a;
            crashT += a * expf(-tr.sinceBreak / 0.35f);
            panR += r * a * tr.pan;
            panW += w * a * tr.pan;
        }
        const float near = 1.0f - 0.85f * dist;
        const float roarPan = roarT > 1e-4f ? panR / roarT * near : 0.0f;
        const float washPan = washT > 1e-4f ? panW / washT : 0.0f;
        roarT *= 0.35f + 0.65f * near;
        washT *= near * p_[kSFizz];
        crashT *= near * near * p_[kSCrash];
        const float open = std::min(roarT, 1.2f);
        const float rhz = p_[kSRoarHz] * (1.0f - 0.55f * dist);
        roarL_.set(rhz * (0.7f + 2.0f * open), 0.7f, sr_);
        roarR_.set(rhz * (0.74f + 2.0f * open), 0.7f, sr_);
        crashL_.set(5000.0f * (1.0f - 0.6f * dist), 0.6f, sr_);
        crashR_.set(5300.0f * (1.0f - 0.6f * dist), 0.6f, sr_);
        const float fz = p_[kSFizzHz] * (0.5f + 0.8f * std::min(washT / std::max(p_[kSFizz], 0.05f), 1.0f));
        fizzL_.set(fz, 0.8f, sr_);
        fizzR_.set(fz * 1.08f, 0.8f, sr_);
        bedL_.set(450.0f * (1.0f - 0.4f * dist), 0.6f, sr_);
        bedR_.set(480.0f * (1.0f - 0.4f * dist), 0.6f, sr_);
        hpL_.set(55.0f, 0.7f, sr_);
        hpR_.set(55.0f, 0.7f, sr_);
        const float w = std::clamp(p_[kSWidth], 0.0f, 1.0f);
        const float bed = p_[kSBed] + 0.3f * dist;
        const float lvl = p_[kSLevel] * 1.1f;
        float gRl, gRr, gWl, gWr;
        panGains(roarPan, gRl, gRr);
        panGains(washPan, gWl, gWr);

        for (uint32_t i = 0; i < n; ++i)
        {
            const float x = (float)(i + 1) / (float)n;
            const float roar = roarPrev_ + (roarT - roarPrev_) * x;
            const float wash = washPrev_ + (washT - washPrev_) * x;
            const float crash = crashPrev_ + (crashT - crashPrev_) * x;
            const float wc = bip();
            const float nl = wc * (1.0f - w) + bip() * w;
            const float nr = wc * (1.0f - w) + bip() * w;
            const float pl = pinkL_.tick(nl), pr = pinkR_.tick(nr);
            roarL_.tick(pl);
            roarR_.tick(pr);
            crashL_.tick(nl);
            crashR_.tick(nr);
            fizzL_.tick(nl);
            fizzR_.tick(nr);
            bedL_.tick(pl);
            bedR_.tick(pr);
            hpL_.tick(roarL_.lp * roar * gRl * 1.41f + crashL_.lp * crash * 0.35f + fizzL_.band() * wash * gWl * 0.45f +
                      bedL_.lp * bed);
            hpR_.tick(roarR_.lp * roar * gRr * 1.41f + crashR_.lp * crash * 0.35f + fizzR_.band() * wash * gWr * 0.45f +
                      bedR_.lp * bed);
            out[2 * i] = hpL_.hp * lvl;
            out[2 * i + 1] = hpR_.hp * lvl;
        }
        roarPrev_ = roarT;
        washPrev_ = washT;
        crashPrev_ = crashT;
    }

private:
    Train trains_[2];
    Svf roarL_, roarR_, crashL_, crashR_, fizzL_, fizzR_, bedL_, bedR_, hpL_, hpR_;
    Pink pinkL_, pinkR_;
    float roarPrev_ = 0.0f, washPrev_ = 0.0f, crashPrev_ = 0.0f;
};

// ── rain ─────────────────────────────────────────────────────────────────────────────────────────
// Rain around the listener (2026-09-28; driven by the cloud field's rain rate at the eye). Three parts:
//   hiss    the sum of countless distant impacts: white noise through a broad band-pass (2-6 kHz),
//           whose centre drops a little and whose level rises with the intensity
//   rumble  heavy rain only: pink noise low-passed (~500 Hz), the roar of a downpour on everything
//   drops   individual near impacts: a Poisson stream of short decaying noise ticks, each through its
//           own resonance (1.2-6 kHz), level (heavy-tailed) and pan; the rate follows the intensity
// `intensity` 0..1 (a drizzle .. a cumulonimbus core), slowly gusting (+-20%) on its own.
const AmbientSynth::ParamDef kRainParams[] = {
    {"level", 1.0f}, {"intensity", 0.5f}, {"drops", 1.0f}, {"hiss_hz", 3500.0f}, {"rumble", 1.0f}, {"width", 0.8f},
};
enum
{
    kRLevel,
    kRIntensity,
    kRDrops,
    kRHissHz,
    kRRumble,
    kRWidth
};

class RainSynth final : public AmbientSynth
{
public:
    RainSynth(uint32_t sr, uint32_t seed)
        : AmbientSynth("rain", kRainParams, (int)(sizeof(kRainParams) / sizeof(kRainParams[0])), sr, seed)
    {
    }

protected:
    static constexpr int kDrops = 12;
    struct Drop
    {
        Svf f;
        float env = 0.0f, decay = 0.0f, gl = 0.0f, gr = 0.0f;
    };

    void block(float *out, uint32_t n) override
    {
        const float bt = (float)n / sr_;
        const float gust = 0.8f + 0.4f * gust_.tick(bt, 0.15f, rng_);
        const float I = std::clamp(p_[kRIntensity] * gust, 0.0f, 1.2f);
        const float hz = p_[kRHissHz] * (1.1f - 0.25f * std::min(I, 1.0f));
        hissL_.set(hz, 0.55f, sr_);
        hissR_.set(hz * 1.07f, 0.55f, sr_);
        rumL_.set(420.0f + 200.0f * I, 0.6f, sr_);
        rumR_.set(450.0f + 200.0f * I, 0.6f, sr_);
        hpL_.set(60.0f, 0.7f, sr_);
        hpR_.set(60.0f, 0.7f, sr_);
        const float hiss = 0.25f * sqrtf(I);
        const float rumble = p_[kRRumble] * 0.6f * I * I;
        const float rate = p_[kRDrops] * (6.0f + 260.0f * I) / sr_; // impacts per sample
        const float w = std::clamp(p_[kRWidth], 0.0f, 1.0f);
        const float lvl = p_[kRLevel];

        for (uint32_t i = 0; i < n; ++i)
        {
            const float x = (float)(i + 1) / (float)n;
            const float hissG = hissPrev_ + (hiss - hissPrev_) * x;
            const float rumG = rumPrev_ + (rumble - rumPrev_) * x;
            if (uni() < rate)
            {
                Drop &d = drops_[next_];
                next_ = (next_ + 1) % kDrops;
                d.f.set(1200.0f * powf(5.0f, uni()), 4.0f + 6.0f * uni(), sr_);
                const float a = 0.15f + 0.85f * powf(uni(), 3.0f); // mostly faint, a few close
                d.env = a;
                d.decay = expf(-1.0f / (sr_ * (0.002f + 0.006f * uni())));
                panGains(bip() * 0.9f, d.gl, d.gr);
            }
            const float wc = bip();
            const float nl = wc * (1.0f - w) + bip() * w;
            const float nr = wc * (1.0f - w) + bip() * w;
            hissL_.tick(nl);
            hissR_.tick(nr);
            rumL_.tick(pinkL_.tick(nl));
            rumR_.tick(pinkR_.tick(nr));
            float dl = 0.0f, dr = 0.0f;
            for (Drop &d : drops_)
            {
                if (d.env < 1e-4f)
                    continue;
                d.f.tick(wc * d.env);
                d.env *= d.decay;
                dl += d.f.band() * d.gl;
                dr += d.f.band() * d.gr;
            }
            hpL_.tick(hissL_.band() * hissG + rumL_.lp * rumG + dl * 0.8f);
            hpR_.tick(hissR_.band() * hissG + rumR_.lp * rumG + dr * 0.8f);
            out[2 * i] = hpL_.hp * lvl;
            out[2 * i + 1] = hpR_.hp * lvl;
        }
        hissPrev_ = hiss;
        rumPrev_ = rumble;
    }

private:
    Drop drops_[kDrops];
    int next_ = 0;
    Drift gust_;
    Svf hissL_, hissR_, rumL_, rumR_, hpL_, hpR_;
    Pink pinkL_, pinkR_;
    float hissPrev_ = 0.0f, rumPrev_ = 0.0f;
};

// ── thunder ─────────────────────────────────────────────────────────────────────────────────────────
// One roll of thunder per trigger (the sim schedules it at the flash's distance / 343 m/s, from the
// lightning flash list; SatelliteSimAmbience.cpp). A roll is low-passed noise under an envelope of
// overlapping "peals" — each a swell and decay as the sound from another stretch of the channel
// arrives — that thin out over the roll; close strikes open with a crack. Distance does most of the
// work, as it does outdoors: it lowers the cutoff (the air takes the highs), slows the onset (the
// channel is kilometres long, so the sound arrives smeared), lengthens the roll and lowers the level.
// Params (all snap): trigger (a counter: any change starts a roll), distance_km, energy (a ground
// strike ~1, in cloud ~0.5), pan.
// pushEvent (2026-10-10): STREAMED voices, one per sounding flash. The sim (SatelliteSimAmbience.cpp thunderStep)
// follows each flash's expanding sound shell against the listener every frame and sends [voice, level, distance
// km, pan]: the level is the channel length whose sound reaches the listener now (power, 1/r^2, per second), so
// the roll's shape is the channel's own geometry AS HEARD FROM WHERE THE LISTENER IS NOW — it stays right while
// the listener moves (even faster than sound) or time is warped. A voice is noise under that level (eased: the
// updates come at the frame rate), low-passed by the distance, with a ripping crackle within ~4 km; all voices
// feed a slow low rumble (the echoes off ground and cloud), which joins the peals into one roll. A voice with no
// update for 0.25 s falls silent. (It replaced a whole envelope precomputed at the flash for where the listener
// stood then.) `trigger` still starts a generic roll (SoundTool).
// A STRIKE (2026-11-21, issue_20261121_163317: "close lightning does not have the low frequency and snap crackle";
// pushEvent's 5th value = 2, [_, strength, km to the channel's nearest piece, pan, 2]) is sent once, as the roll's
// front arrives, for a channel within 8 km: the snap (a burst of bright noise, 0.3 ms up, 12 + 70 ms down), the
// crackle (sparse sharp ticks thinning out over ~0.5 s) and the boom (a sine falling from ~75 to 34 Hz with low
// brown noise, ~0.5 s). Distance sorts them as the air does: the snap's band and level fall fastest (1 / (1 + km /
// 0.35), cutoff 9 kHz / (1 + km / 0.4)), the crackle is gone by ~2 km, the boom carries (1 / (1 + km / 2.5)) and
// fades out between 4 and 8 km, where the roll alone is left (unchanged: the roll is the streamed voices above).
// A ROCKET (5th value = 1; a 6th = the far rumble's level) is a voice of its own kind: see rocketTick.
const AmbientSynth::ParamDef kThunderParams[] = {
    {"level", 1.0f}, {"trigger", 0.0f, true}, {"distance_km", 5.0f, true}, {"energy", 1.0f, true}, {"pan", 0.0f, true},
};
enum
{
    kTLevel,
    kTTrigger,
    kTDist,
    kTEnergy,
    kTPan,
};

class ThunderSynth final : public AmbientSynth
{
public:
    ThunderSynth(uint32_t sr, uint32_t seed)
        : AmbientSynth("thunder", kThunderParams, (int)(sizeof(kThunderParams) / sizeof(kThunderParams[0])), sr, seed)
    {
    }

protected:
    static constexpr int kRolls = 4;
    static constexpr int kVoices = 8;
    struct Roll
    {
        bool on = false;
        float t = 0.0f, dur = 0.0f, rise = 0.0f, gain = 0.0f, gl = 0.0f, gr = 0.0f;
        float crack = 0.0f, peal = 0.0f, pealTarget = 0.0f, pealRate = 0.0f, pealDecay = 0.0f, base = 0.0f;
        Svf lpL, lpR, crHp;
        Brown brL, brR;
    };
    struct Voice
    {
        bool on = false;
        float target = 0.0f, lv = 0.0f, dist = 5.0f, pan = 0.0f, since = 1e9f;
        float gl = 0.707f, gr = 0.707f, tgl = 0.707f, tgr = 0.707f;
        float att = 0.001f, rel = 0.0002f, crack = 0.0f;
        // A loud roll keeps its SHAPE (2026-11-21): pk follows the roll's largest level (falling back over ~1.5 s) and
        // the whole roll is scaled so that peak plays at 2.5 + 0.45 log2(pk / 2.5): a strike 300 m off (level ~50) is
        // a bang that falls away by 20 dB in a second, as its channel recedes. Until then the level was clamped at 8
        // and the limiter did the rest: a strike within ~3 km was 6-10 s of noise held flat at the limiter (-2 to -6 dBFS
        // for seconds in the simulator's render), with no snap and no boom to hear in it. Rolls that never pass 2.5 are untouched.
        float pk = 0.0f, agc = 1.0f;
        float flick = 1.0f, flickTarget = 1.0f, flickT = 0.0f;
        float peal = 1.0f, pealTarget = 1.0f, pealT = 0.0f;
        Svf lpL, lpR, crHp;
        Brown brL, brR;
        Pink pkL, pkR;
        // A rocket's roar (pushEvent's 5th value, 2026-10-19): a steady low roar instead of peals, a sub-bass layer,
        // Mach-wave crackle, a punch when it first arrives, and a share sent to the echo (ground and landscape).
        bool rocket = false;
        float crk = 0.0f;
        float spool = 1.0f;                  // 0 at ignition's arrival -> 1: the roar builds over ~2 s
        float far = 0.0f, farTarget = 0.0f;  // the distant rumble (the film's convention, like the collisions' boom)
        float swell = 1.0f, swellTarget = 1.0f, swellT = 0.0f;
        Svf subL, subR, crLp, deepL, deepR, farL, farR;
        Brown brF1, brF2;
    };
    // A close strike's snap, crackle and boom (pushEvent kind 2).
    static constexpr int kStrikes = 6;
    struct Strike
    {
        bool on = false;
        float t = 0.0f, gl = 0.707f, gr = 0.707f;
        float gCrack = 0.0f, gCrackle = 0.0f, gBoom = 0.0f, boomAtt = 0.008f, boomDec = 0.6f, ph = 0.0f, crk = 0.0f;
        Svf crHp, crLp, ckHp, ckLp, boomLp;
        Brown br;
    };

    void start()
    {
        Roll &r = rolls_[next_];
        next_ = (next_ + 1) % kRolls;
        const float d = std::clamp(p_[kTDist], 0.1f, 40.0f);
        const float e = std::clamp(p_[kTEnergy], 0.0f, 2.0f);
        r = Roll{};
        r.on = true;
        r.dur = std::min(4.0f + 0.9f * d + 2.0f * uni(), 18.0f);
        r.rise = 0.02f + 0.07f * d;
        r.gain = e * 1.6f / (1.0f + d / 2.5f);
        const float fc = distCutoff(d);
        r.lpL.set(fc, 0.6f, sr_);
        r.lpR.set(fc * 1.04f, 0.6f, sr_);
        r.crHp.set(900.0f, 0.7f, sr_);
        r.crack = e * std::clamp(1.0f - d / 2.5f, 0.0f, 1.0f);
        r.pealRate = 0.8f + 0.8f * uni();
        r.pealDecay = expf(-1.0f / (sr_ * (0.35f + 0.5f * uni())));
        r.base = 0.15f;
        attack_ = 1.0f - expf(-1.0f / (sr_ * 0.05f));
        panGains(std::clamp(p_[kTPan], -1.0f, 1.0f) * 0.8f, r.gl, r.gr);
    }
    // The air takes the highs: ~3 kHz at 1 km, ~1.1 kHz at 5, ~650 Hz at 10, ~350 Hz at 20. (Until 2026-10-10 it
    // was 360 Hz at 5 km and 100 Hz at 20: nothing but sub-bass from any storm not overhead — inaudible on small
    // speakers, the user's "displays as playing, but I don't really hear it".)
    static float distCutoff(float dKm) { return std::clamp(5000.0f / (1.0f + dKm / 1.5f), 110.0f, 5000.0f); }

public:
    // [voice 0..7, level, distance km, pan, kind (0 thunder, 1 a rocket's roar, 2 a strike), a rocket's far rumble]
    bool pushEvent(const float *data, int n) override
    {
        if (n < 4)
            return false;
        const uint32_t w = qW_.load(std::memory_order_relaxed);
        if (w - qR_.load(std::memory_order_acquire) >= kQ)
            return false;
        Ev &e = q_[w % kQ];
        std::copy(data, data + 4, e.d);
        e.d[4] = n >= 5 ? data[4] : 0.0f;
        e.d[5] = n >= 6 ? data[5] : 0.0f;
        qW_.store(w + 1, std::memory_order_release);
        return true;
    }

protected:
    void block(float *out, uint32_t n) override
    {
        if (p_[kTTrigger] != lastTrig_)
        {
            lastTrig_ = p_[kTTrigger];
            start();
        }
        while (qR_.load(std::memory_order_relaxed) != qW_.load(std::memory_order_acquire))
        {
            const uint32_t rI = qR_.load(std::memory_order_relaxed);
            const float *d = q_[rI % kQ].d;
            if (d[4] > 1.5f)
            {
                startStrike(d[1], d[2], d[3]);
                qR_.store(rI + 1, std::memory_order_release);
                continue;
            }
            Voice &v = voices_[std::clamp((int)d[0], 0, kVoices - 1)];
            const bool rk = d[4] > 0.5f;
            // A roar arriving out of silence builds up (the engines coming to thrust); the bang is the sim's
            // ignition thump (an `impact` event), not this voice's.
            if (rk && d[1] > 0.0f && (!v.rocket || v.lv < 0.02f) && v.target <= 0.0f)
                v.spool = 0.0f;
            if (!rk && d[1] > 0.0f && v.target <= 0.0f && v.lv < 1e-3f)
                v.pk = 0.0f; // a new roll on this voice
            v.rocket = rk;
            v.target = std::clamp(d[1], 0.0f, rk ? 24.0f : 64.0f);
            v.farTarget = rk ? std::clamp(d[5], 0.0f, 8.0f) : 0.0f;
            v.dist = std::clamp(d[2], 0.03f, rk ? 3000.0f : 60.0f);
            v.pan = std::clamp(d[3], -1.0f, 1.0f);
            v.since = 0.0f;
            qR_.store(rI + 1, std::memory_order_release);
        }
        const float bt = (float)n / sr_;
        for (Voice &v : voices_)
        {
            v.since += bt;
            if (v.since > 0.25f)
                v.target = v.farTarget = 0.0f;
            v.on = v.target > 0.0f || v.lv > 1e-5f || (v.rocket && (v.farTarget > 0.0f || v.far > 1e-5f));
            if (!v.on)
                continue;
            const float fc = distCutoff(v.dist);
            v.lpL.set(fc, 0.6f, sr_);
            v.lpR.set(fc * 1.04f, 0.6f, sr_);
            v.crHp.set(1500.0f, 0.7f, sr_);
            // A near clap snaps, a far one swells (and the level arrives in frame-rate steps: never faster).
            v.att = 1.0f - expf(-1.0f / (sr_ * std::min(0.012f + 0.004f * v.dist, 0.08f)));
            v.rel = 1.0f - expf(-1.0f / (sr_ * std::min(0.09f + 0.012f * v.dist, 0.4f)));
            v.crack = std::clamp(1.0f - v.dist / 4.0f, 0.0f, 1.0f);
            v.pk = std::max(v.pk * expf(-bt / 1.5f), std::max(v.target, v.lv));
            v.agc = v.pk > 2.5f ? (2.5f + 0.45f * log2f(v.pk / 2.5f)) / v.pk : 1.0f;
            panGains(v.pan * 0.8f, v.tgl, v.tgr);
            if (v.rocket)
            {
                // The roar is low: the air takes its highs sooner than thunder's (~1.2 kHz at 1 km, ~580 at 5).
                const float rc = std::clamp(2200.0f / (1.0f + v.dist / 1.8f), 90.0f, 2200.0f);
                v.lpL.set(rc, 0.55f, sr_);
                v.lpR.set(rc * 1.05f, 0.55f, sr_);
                v.subL.set(62.0f, 0.8f, sr_);
                v.subR.set(66.0f, 0.8f, sr_);
                // The weight (2026-11-21, "louder and bassier up close"): a band about 36 Hz under the 62-Hz layer,
                // and the far rumble's own low band.
                v.deepL.set(36.0f, 1.1f, sr_);
                v.deepR.set(39.0f, 1.1f, sr_);
                v.farL.set(110.0f, 0.7f, sr_);
                v.farR.set(120.0f, 0.7f, sr_);
                // Crackle carries tens of km (the N-waves keep their shape longer than the roar keeps its highs).
                v.crHp.set(350.0f, 0.7f, sr_);
                v.crLp.set(std::clamp(9000.0f / (1.0f + v.dist / 4.0f), 600.0f, 9000.0f), 0.6f, sr_);
                v.crack = std::clamp(1.0f - v.dist / 40.0f, 0.0f, 1.0f);
                v.att = 1.0f - expf(-1.0f / (sr_ * 0.03f));
                v.rel = 1.0f - expf(-1.0f / (sr_ * 0.35f));
            }
        }
        // The rockets' echo: their roar off the ground, the water and the landscape (a long, dark tail).
        echo_.set(sr_, 3.4f, 2.6f);
        rumL_.set(150.0f, 0.6f, sr_);
        rumR_.set(165.0f, 0.6f, sr_);
        const float rumAtt = 1.0f - expf(-1.0f / (sr_ * 0.25f)), rumRel = 1.0f - expf(-1.0f / (sr_ * 2.2f));
        const float lvl = p_[kTLevel];
        const float dt = 1.0f / sr_;
        for (uint32_t i = 0; i < n; ++i)
        {
            float l = 0.0f, rr = 0.0f, feed = 0.0f, sendL = 0.0f, sendR = 0.0f;
            for (Voice &v : voices_)
            {
                if (!v.on)
                    continue;
                if (v.rocket)
                {
                    rocketTick(v, dt, l, rr, sendL, sendR, feed);
                    continue;
                }
                v.lv += (v.target - v.lv) * (v.target > v.lv ? v.att : v.rel);
                v.gl += (v.tgl - v.gl) * 0.002f;
                v.gr += (v.tgr - v.gr) * 0.002f;
                // A flicker (~10 Hz: the arrivals within a frame are not smooth) on slower peals (0.3-1.2 s: the
                // channel's sound comes past hills and through cloud in swells, never as an even hiss).
                v.flickT -= dt;
                if (v.flickT <= 0.0f)
                {
                    v.flickT = 0.05f + 0.1f * uni();
                    v.flickTarget = 0.55f + 0.9f * uni();
                }
                v.flick += (v.flickTarget - v.flick) * 0.0015f;
                v.pealT -= dt;
                if (v.pealT <= 0.0f)
                {
                    v.pealT = 0.3f + 0.9f * uni();
                    v.pealTarget = 0.4f + 1.2f * uni() * uni();
                }
                v.peal += (v.pealTarget - v.peal) * 0.00025f;
                // Pink for the body (100-800 Hz: what carries on small speakers), brown for the weight.
                const float wl = bip(), wr = bip();
                v.lpL.tick(v.pkL.tick(wl) * 2.2f + v.brL.tick(wl) * 0.9f);
                v.lpR.tick(v.pkR.tick(wr) * 2.2f + v.brR.tick(wr) * 0.9f);
                float o = 0.0f;
                if (v.crack > 0.0f)
                {
                    // The rip: crackling impulses, denser the more of the channel is arriving.
                    const float a = std::min(v.lv * v.agc, 3.0f);
                    v.crHp.tick(uni() < a * 0.03f ? bip() * 4.0f : bip() * 0.15f);
                    o = v.crHp.hp * v.crack * a * 0.06f;
                }
                const float e = v.lv * v.agc * v.flick * v.peal * 0.24f;
                l += (v.lpL.lp * e + o) * v.gl * 1.41f;
                rr += (v.lpR.lp * e + o) * v.gr * 1.41f;
                feed += v.lv * v.agc;
            }
            // The rumble under the peals: fast up, ~2 s down.
            feed *= 0.45f;
            rumEnv_ += (feed - rumEnv_) * (feed > rumEnv_ ? rumAtt : rumRel);
            if (rumEnv_ > 1e-5f)
            {
                rumL_.tick(rumBrL_.tick(bip()) * 2.0f);
                rumR_.tick(rumBrR_.tick(bip()) * 2.0f);
                l += rumL_.lp * rumEnv_ * 0.3f;
                rr += rumR_.lp * rumEnv_ * 0.3f;
            }
            for (Roll &r : rolls_)
            {
                if (!r.on)
                    continue;
                r.t += dt;
                if (r.t > r.dur)
                {
                    r.on = false;
                    continue;
                }
                // Peals: a Poisson stream thinning out over the roll, each a swell (~50 ms attack: an
                // instant jump clicked) and a slow decay.
                const float rate = r.pealRate * expf(-r.t / (0.4f * r.dur));
                if (uni() < rate * dt)
                    r.pealTarget += 0.25f + 2.0f * uni() * uni() * uni();
                r.pealTarget *= r.pealDecay;
                r.peal += (r.pealTarget - r.peal) * attack_;
                const float onset = std::min(r.t / r.rise, 1.0f);
                const float fade = 1.0f - smooth01((r.t - 0.55f * r.dur) / (0.45f * r.dur));
                const float env = (r.peal + r.base * expf(-r.t / (0.2f * r.dur))) * onset * onset * fade;
                const float wl = bip(), wr = bip();
                r.lpL.tick(r.brL.tick(wl) * 2.0f + wl * 0.3f);
                r.lpR.tick(r.brR.tick(wr) * 2.0f + wr * 0.3f);
                float o = 0.0f;
                if (r.crack > 0.0f && r.t < 0.25f)
                {
                    r.crHp.tick(bip());
                    o = r.crHp.hp * r.crack * expf(-r.t / 0.05f) * 1.5f;
                }
                l += (r.lpL.lp * env * 0.24f + o * 0.07f) * r.gain * r.gl;
                rr += (r.lpR.lp * env * 0.24f + o * 0.07f) * r.gain * r.gr;
            }
            for (Strike &k : strikes_)
                if (k.on)
                    strikeTick(k, dt, l, rr);
            // The echo runs only while something feeds it or its tail is still ringing.
            echoEnv_ = std::max(std::fabs(sendL) + std::fabs(sendR), echoEnv_ * 0.99997f);
            if (echoEnv_ > 1e-6f)
            {
                float eL = 0.0f, eR = 0.0f;
                echo_.process(sendL, sendR, 0.55f, eL, eR);
                l += eL * 0.55f;
                rr += eR * 0.55f;
            }
            // A soft limit: the loudest peals of a close strike stacked past full scale.
            out[2 * i] = softLimit(l * lvl);
            out[2 * i + 1] = softLimit(rr * lvl);
        }
    }
    static float smooth01(float x)
    {
        x = std::clamp(x, 0.0f, 1.0f);
        return x * x * (3.0f - 2.0f * x);
    }
    // x / (1 + |x| / 2) as before up to 0.8 out (1.33 in: the rolls are untouched), then bent onto 0.98: a close
    // strike's snap or a lift-off 300 m away can no longer pass full scale (the old curve's ceiling was 2).
    static float softLimit(float x)
    {
        const float y = x / (1.0f + fabsf(x) * 0.5f), a = fabsf(y);
        if (a <= 0.8f)
            return y;
        const float z = 0.8f + 0.18f * tanhf((a - 0.8f) / 0.18f);
        return y < 0.0f ? -z : z;
    }

    void startStrike(float strength, float km, float pan)
    {
        int best = 0;
        for (int i = 0; i < kStrikes; ++i)
        {
            if (!strikes_[i].on)
            {
                best = i;
                break;
            }
            if (strikes_[i].t > strikes_[best].t)
                best = i;
        }
        Strike &k = strikes_[best];
        k = Strike{};
        const float d = std::clamp(km, 0.03f, 8.0f), e = std::clamp(strength, 0.0f, 2.0f);
        k.on = true;
        k.gCrack = e / (1.0f + d / 0.35f) * (1.0f - smooth01((d - 3.0f) / 3.0f));
        k.gCrackle = e / (1.0f + (d / 0.5f) * (d / 0.5f));
        k.gBoom = e / (1.0f + d / 2.5f) * (1.0f - smooth01((d - 4.0f) / 4.0f));
        k.boomAtt = 0.006f + 0.012f * d;
        k.boomDec = 0.45f + 0.12f * d;
        k.crHp.set(700.0f, 0.7f, sr_);
        k.crLp.set(std::clamp(9000.0f / (1.0f + d / 0.4f), 500.0f, 9000.0f), 0.6f, sr_);
        k.ckHp.set(1800.0f, 0.7f, sr_);
        k.ckLp.set(std::clamp(8000.0f / (1.0f + d / 0.6f), 1500.0f, 8000.0f), 0.7f, sr_);
        k.boomLp.set(240.0f, 0.7f, sr_);
        panGains(std::clamp(pan, -1.0f, 1.0f) * 0.8f, k.gl, k.gr);
    }

    // One sample of a strike: the snap, the crackle after it, the boom under both.
    void strikeTick(Strike &k, float dt, float &l, float &rr)
    {
        k.t += dt;
        if (k.t > 0.4f + 8.0f * k.boomDec)
        {
            k.on = false;
            return;
        }
        float o = 0.0f;
        if (k.gCrack > 1e-4f && k.t < 0.6f)
        {
            const float env = (1.0f - expf(-k.t / 0.0003f)) * (0.75f * expf(-k.t / 0.012f) + 0.25f * expf(-k.t / 0.07f));
            k.crHp.tick(bip());
            k.crLp.tick(k.crHp.hp);
            o += k.crLp.lp * env * k.gCrack * kStrikeCrack;
        }
        if (k.gCrackle > 1e-4f && k.t < 0.9f)
        {
            // Sharp ticks, ~400 a second at the snap thinning to ~25: the "tearing" of the nearest branches.
            const float rate = 25.0f + 400.0f * expf(-k.t / 0.12f);
            k.crk = uni() < rate * dt ? (bip() > 0.0f ? 1.0f : -1.0f) * (0.4f + 0.6f * uni()) : k.crk * 0.55f;
            k.ckHp.tick(k.crk);
            k.ckLp.tick(k.ckHp.hp);
            o += k.ckLp.lp * expf(-k.t / 0.22f) * k.gCrackle * kStrikeCrackle;
        }
        if (k.gBoom > 1e-4f)
        {
            const float f = 34.0f + 41.0f * expf(-k.t / 0.09f);
            k.ph += f * dt;
            k.ph -= floorf(k.ph);
            const float env = (1.0f - expf(-k.t / k.boomAtt)) * expf(-k.t / k.boomDec);
            k.boomLp.tick(k.br.tick(bip()) * 2.0f);
            o += (sinf(6.2831853f * k.ph) * 0.8f + k.boomLp.lp * 0.6f) * env * k.gBoom * kStrikeBoom;
        }
        l += o * k.gl * 1.41f;
        rr += o * k.gr * 1.41f;
    }

    // One sample of a rocket (2026-11-21 rework, issue_20261121_164722): the ROAR as it reaches the listener through
    // the air (the sim's retarded-time level): brown + pink noise low-passed by the distance (the body) over a 62-Hz
    // layer and a ~36-Hz band (the weight: "louder and bassier up close"), Mach-wave crackle (sparse one-sided spikes:
    // the N-waves' "ripping" heard at launch viewing sites); it builds over ~3 s when it first arrives (the bang of
    // ignition is the sim's `impact` thump). And the FAR RUMBLE (the 6th event value): the film's convention for a
    // rocket burning far off, like the collisions' distant boom: low brown noise under ~65 Hz in slow swells, level
    // by the sim's far law, no dependence on the air. Both feed the echo (ground and landscape; a long, dark tail).
    void rocketTick(Voice &v, float dt, float &l, float &rr, float &sendL, float &sendR, float &feed)
    {
        v.spool = std::min(v.spool + dt / 3.0f, 1.0f);
        const float sp = v.spool * v.spool * (3.0f - 2.0f * v.spool);
        v.lv += (v.target - v.lv) * (v.target > v.lv ? v.att : v.rel);
        v.far += (v.farTarget - v.far) * (v.farTarget > v.far ? 0.00012f : 0.00004f); // ~0.2 s up, ~0.5 s down
        v.gl += (v.tgl - v.gl) * 0.002f;
        v.gr += (v.tgr - v.gr) * 0.002f;
        // Slow swells of the roar (turbulence, the wind), never the thunder's peals.
        v.pealT -= dt;
        if (v.pealT <= 0.0f)
        {
            v.pealT = 0.4f + 0.8f * uni();
            v.pealTarget = 0.8f + 0.4f * uni();
        }
        v.peal += (v.pealTarget - v.peal) * 0.0003f;
        v.swellT -= dt;
        if (v.swellT <= 0.0f)
        {
            v.swellT = 0.8f + 1.6f * uni();
            v.swellTarget = 0.6f + 0.8f * uni();
        }
        v.swell += (v.swellTarget - v.swell) * 0.00008f;
        const float wl = bip(), wr = bip();
        const float bl = v.brL.tick(wl), br = v.brR.tick(wr);
        float oL = 0.0f, oR = 0.0f;
        if (v.lv > 1e-5f)
        {
            v.lpL.tick(bl * 2.0f + v.pkL.tick(wl) * 1.1f);
            v.lpR.tick(br * 2.0f + v.pkR.tick(wr) * 1.1f);
            v.subL.tick(bl * 3.0f);
            v.subR.tick(br * 3.0f);
            v.deepL.tick(bl * 3.0f);
            v.deepR.tick(br * 3.0f);
            // Crackle: one-sided spikes, denser as more of the roar arrives.
            const float a = std::min(v.lv, 4.0f);
            if (v.crack > 0.0f && uni() < a * 0.006f)
                v.crk += (0.4f + 2.6f * uni() * uni()) * v.crack;
            v.crk *= 0.82f;
            v.crHp.tick(v.crk);
            v.crLp.tick(v.crHp.hp);
            const float c = v.crLp.lp * 0.9f;
            const float g = v.lv * v.peal * sp * kRocketGain;
            const float e = c * 0.5f * std::min(v.lv, 3.0f) * 0.035f * sp;
            oL = (v.lpL.lp + v.subL.lp * kRocketSub + v.deepL.bp * kRocketDeep) * g + e;
            oR = (v.lpR.lp + v.subR.lp * kRocketSub + v.deepR.bp * kRocketDeep) * g + e;
        }
        if (v.far > 1e-5f)
        {
            v.farL.tick(v.brF1.tick(bip()) * 3.0f);
            v.farR.tick(v.brF2.tick(bip()) * 3.0f);
            const float g = v.far * v.swell * kRocketFar;
            oL += v.farL.lp * g;
            oR += v.farR.lp * g;
        }
        l += oL * v.gl * 1.41f;
        rr += oR * v.gr * 1.41f;
        sendL += oL * 0.5f;
        sendR += oR * 0.5f;
        feed += v.lv * 0.25f;
    }

    // Levels (tuned against tools/sound_tool renders; docs/subsystems/sound.md "Launch sounds", "Thunder").
    static constexpr float kStrikeCrack = 5.5f, kStrikeCrackle = 2.2f, kStrikeBoom = 0.55f;
    static constexpr float kRocketGain = 0.0082f, kRocketSub = 2.4f, kRocketDeep = 2.4f, kRocketFar = 0.016f;

private:
    static constexpr uint32_t kQ = 256;
    struct Ev
    {
        float d[6];
    };
    Ev q_[kQ];
    std::atomic<uint32_t> qW_{0}, qR_{0};
    float attack_ = 0.0005f;   // the generic roll's peal swell (set from the rate in start())
    Roll rolls_[kRolls];
    Voice voices_[kVoices];
    Strike strikes_[kStrikes];
    Svf rumL_, rumR_;
    Brown rumBrL_, rumBrR_;
    float rumEnv_ = 0.0f;
    Fdn echo_;
    float echoEnv_ = 0.0f;
    int next_ = 0;
    float lastTrig_ = 0.0f;
};

// ── impact (2026-11-03, issue_20261030_180204) ──────────────────────────────────────────────────────
// One hit per satellite collision the sim sees happen (SatelliteSimAmbience.cpp impactStep: the frame whose sim
// interval holds the impact, the same "impact frame" as the flash). Space carries no sound: this is the film's
// convention, scaled by what hit what and how far off. pushEvent [gain, bass 0..1, cutoff Hz, reverb send 0..1,
// attack s, decay s, pan -1..1, thump Hz, crack 0..1]; the sim derives them from the collision's energy (CoM-frame
// kinetic energy), the pair's mass and the distance, and from where the listener is (in the atmosphere: the
// low-passed, slow, distant variant). A voice is
//   * a crack: a burst of high-passed noise, ~15 ms (a close, high-energy hit is FAST),
//   * the body: brown + pink noise low-passed at the cutoff, attack .. decay,
//   * a thump: a sine falling an octave onto the thump frequency over ~80 ms (bass: energy and mass),
// and a share of all of it goes to a reverb (an FDN; its tail grows with the bass, darker from the ground).
const AmbientSynth::ParamDef kImpactParams[] = {
    {"level", 1.0f},
};

class ImpactSynth final : public AmbientSynth
{
public:
    ImpactSynth(uint32_t sr, uint32_t seed)
        : AmbientSynth("impact", kImpactParams, (int)(sizeof(kImpactParams) / sizeof(kImpactParams[0])), sr, seed)
    {
    }
    bool pushEvent(const float *data, int n) override
    {
        if (n < 9)
            return false;
        const uint32_t w = qW_.load(std::memory_order_relaxed);
        if (w - qR_.load(std::memory_order_acquire) >= kQ)
            return false;
        std::copy(data, data + 9, q_[w % kQ].d);
        qW_.store(w + 1, std::memory_order_release);
        return true;
    }

protected:
    static constexpr int kVoices = 4;
    struct Voice
    {
        bool on = false;
        float t = 0.0f, gain = 0.0f, bass = 0.0f, rev = 0.0f, att = 0.002f, dec = 0.3f, thumpHz = 50.0f, crack = 0.0f;
        float gl = 0.707f, gr = 0.707f, ph = 0.0f, crk = 0.0f;
        Svf lpL, lpR, crHp;
        Brown brL, brR;
        Pink pkL, pkR;
    };

    void block(float *out, uint32_t n) override
    {
        while (qR_.load(std::memory_order_relaxed) != qW_.load(std::memory_order_acquire))
        {
            const uint32_t rI = qR_.load(std::memory_order_relaxed);
            const float *d = q_[rI % kQ].d;
            // A free voice, else the oldest.
            int v = 0;
            for (int k = 0; k < kVoices; ++k)
            {
                if (!voices_[k].on)
                {
                    v = k;
                    break;
                }
                if (voices_[k].t > voices_[v].t)
                    v = k;
            }
            Voice &o = voices_[v];
            o = Voice{};
            o.on = true;
            o.gain = std::clamp(d[0], 0.0f, 4.0f);
            o.bass = std::clamp(d[1], 0.0f, 1.0f);
            const float fc = std::clamp(d[2], 80.0f, 12000.0f);
            o.rev = std::clamp(d[3], 0.0f, 1.0f);
            o.att = std::clamp(d[4], 0.0005f, 0.5f);
            o.dec = std::clamp(d[5], 0.05f, 6.0f);
            panGains(std::clamp(d[6], -1.0f, 1.0f) * 0.8f, o.gl, o.gr);
            o.thumpHz = std::clamp(d[7], 20.0f, 120.0f);
            o.crack = std::clamp(d[8], 0.0f, 1.0f);
            o.lpL.set(fc, 0.7f, sr_);
            o.lpR.set(fc * 1.05f, 0.7f, sr_);
            o.crHp.set(2200.0f, 0.7f, sr_);
            // The tail: longer with the bass, darker when the hit itself is dark (from the ground).
            revT60_ = fc < 600.0f ? 1.4f + 1.0f * o.bass : 0.4f + 0.8f * o.bass; // short in orbit, long from the ground
            revDamp_ = fc < 600.0f ? 0.75f : 0.35f;
            fc600_ = fc < 600.0f;
            qR_.store(rI + 1, std::memory_order_release);
        }
        rev_.set(sr_, revT60_, fc600_ ? 2.2f : 1.4f);
        const float lvl = p_[kILevel];
        const float dt = 1.0f / sr_;
        for (uint32_t i = 0; i < n; ++i)
        {
            float l = 0.0f, r = 0.0f, sL = 0.0f, sR = 0.0f;
            bool any = false;
            for (Voice &v : voices_)
            {
                if (!v.on)
                    continue;
                any = true;
                v.t += dt;
                const float env = (1.0f - expf(-v.t / v.att)) * expf(-v.t / v.dec);
                if (v.t > v.att + 8.0f * v.dec + 0.5f)
                {
                    v.on = false;
                    continue;
                }
                const float wl = bip(), wr = bip();
                v.lpL.tick(v.brL.tick(wl) * 1.6f + v.pkL.tick(wl) * 1.4f);
                v.lpR.tick(v.brR.tick(wr) * 1.6f + v.pkR.tick(wr) * 1.4f);
                // The crack: ~15 ms of bright noise, then a few sparse ticks (shrapnel) for ~0.2 s.
                float c = 0.0f;
                if (v.crack > 0.0f && v.t < 0.3f)
                {
                    v.crk = v.t < 0.015f ? bip() : (uni() < 0.004f ? bip() * 0.6f : v.crk * 0.7f);
                    v.crHp.tick(v.crk);
                    c = v.crHp.hp * v.crack * (v.t < 0.015f ? 1.0f : expf(-(v.t - 0.015f) / 0.06f));
                }
                // The thump: an octave fall onto thumpHz over ~80 ms, the bass's share.
                float th = 0.0f;
                if (v.bass > 0.0f)
                {
                    const float f = v.thumpHz * (1.0f + expf(-v.t / 0.08f));
                    v.ph += f * dt;
                    v.ph -= floorf(v.ph);
                    th = sinf(6.2831853f * v.ph) * v.bass * (1.0f - expf(-v.t / 0.004f)) *
                         expf(-v.t / (0.15f + 0.6f * v.bass));
                }
                const float oL = (v.lpL.lp * env * 1.6f + c * 2.4f + th * 2.2f) * v.gain;
                const float oR = (v.lpR.lp * env * 1.6f + c * 2.4f + th * 2.2f) * v.gain;
                l += oL * v.gl * 1.41f;
                r += oR * v.gr * 1.41f;
                sL += oL * v.rev;
                sR += oR * v.rev;
            }
            revEnv_ = std::max(std::fabs(sL) + std::fabs(sR), revEnv_ * 0.99997f);
            if (revEnv_ > 1e-6f)
            {
                float eL = 0.0f, eR = 0.0f;
                rev_.process(sL, sR, revDamp_, eL, eR);
                l += eL * 0.7f;
                r += eR * 0.7f;
            }
            // (2026-11-21) x / (1 + |x| / 2) as before up to 0.8 out, then bent onto 0.98: a big hit close by passed
            // full scale (the old curve's ceiling was 2).
            out[2 * i] = boundedLimit(l * lvl);
            out[2 * i + 1] = boundedLimit(r * lvl);
        }
    }

    static float boundedLimit(float x)
    {
        const float y = x / (1.0f + fabsf(x) * 0.5f), a = fabsf(y);
        if (a <= 0.8f)
            return y;
        const float z = 0.8f + 0.18f * tanhf((a - 0.8f) / 0.18f);
        return y < 0.0f ? -z : z;
    }

private:
    enum
    {
        kILevel,
    };
    static constexpr uint32_t kQ = 64;
    struct Ev
    {
        float d[9];
    };
    Ev q_[kQ];
    std::atomic<uint32_t> qW_{0}, qR_{0};
    Voice voices_[kVoices];
    Fdn rev_;
    float revEnv_ = 0.0f, revT60_ = 0.0f, revDamp_ = 0.35f;
    bool fc600_ = false;
};

// ── debris (2026-12-19) ───────────────────────────────────────────────────────────────────────────
// A sea of tumbling wreckage (the Sun's Fury and after). Two parts:
//   * a drone: a low harmonic pair on f0 beating slowly against itself, with a second pair a semitone up
//     ("tension") that swells in and out on its own, through a slow phaser, over a little dark noise;
//   * rattles: each is ONE tumbling piece catching the Sun. It flutters at its tumble rate (flutter_hz, a
//     piece's own rate within x0.5 .. x2, drifting as it goes), and its loudness follows a light curve: one to
//     three narrow flashes, a broad facet glint between them. Every flutter strikes two inharmonic resonators
//     (thin sheet metal), softly: the strike is a ~1 ms raised-cosine pulse, not a click, and the whole bed is
//     low-passed and half of it goes to a reverb. (Bare clicks read as audio glitches: the retired "disk".)
// density = rattles started a second, flash 0..1 their level (the sim takes it to 0 in the Earth's shadow, where
// nothing glints: the drone stays). No melody: the resonators are inharmonic, only the drone has a pitch.
const AmbientSynth::ParamDef kDebrisParams[] = {
    {"level", 1.0f},    {"f0", 55.0f},      {"drone", 1.0f},    {"tension", 0.4f}, {"beat_cents", 9.0f},
    {"grit", 0.25f},    {"density", 1.0f},  {"flash", 1.0f},    {"flutter_hz", 9.0f}, {"metal_hz", 1500.0f},
    {"ring_s", 0.05f},  {"length_s", 2.4f}, {"tone_hz", 5200.0f}, {"reverb", 0.5f}, {"reverb_s", 3.0f},
    {"width", 0.9f},
};
enum
{
    kDbLevel,
    kDbF0,
    kDbDrone,
    kDbTension,
    kDbBeat,
    kDbGrit,
    kDbDensity,
    kDbFlash,
    kDbFlutter,
    kDbMetal,
    kDbRing,
    kDbLength,
    kDbTone,
    kDbReverb,
    kDbReverbS,
    kDbWidth
};

class DebrisSynth final : public AmbientSynth
{
public:
    DebrisSynth(uint32_t sr, uint32_t seed)
        : AmbientSynth("debris", kDebrisParams, (int)(sizeof(kDebrisParams) / sizeof(kDebrisParams[0])), sr, seed)
    {
        for (int k = 0; k < 4; ++k)
            ph_[k] = uni();
    }

protected:
    static constexpr int kPieces = 12;
    static constexpr float kStrikeS = 0.0004f; // a raised cosine: little above ~5 kHz, so no click, but the modes ring
    struct Piece
    {
        bool on = false;
        float t = 0.0f, dur = 1.0f;
        float ph = 0.0f, rate = 9.0f, drift = 0.0f; // the tumble: turns, Hz, Hz/s
        float pulse = 1.0f, hit = 0.0f;             // the strike: its progress (1 = over) and strength
        float amp = 0.0f, pan = 0.0f, panV = 0.0f;
        float at[3] = {}, wide[3] = {}, size[3] = {}; // the light curve's flashes: when, how long, how bright
        float c1 = 0.0f, r1 = 0.0f, c2 = 0.0f, r2 = 0.0f, y1a = 0.0f, y1b = 0.0f, y2a = 0.0f, y2b = 0.0f, g1 = 0.0f, g2 = 0.0f;
        float gl = 0.7f, gr = 0.7f, env = 0.0f;
    };

    float lightCurve(const Piece &p) const
    {
        const float x = p.t / p.dur;
        if (x <= 0.0f || x >= 1.0f)
            return 0.0f;
        float e = 0.16f; // the facets' broad glint
        for (int k = 0; k < 3; ++k)
        {
            const float d = (p.t - p.at[k]) / p.wide[k];
            e += p.size[k] * expf(-d * d);
        }
        const float s = sinf(kPi * x);
        return e * s * s;
    }

    void spawn()
    {
        Piece *p = nullptr;
        for (Piece &q : pieces_)
            if (!q.on)
            {
                p = &q;
                break;
            }
        if (!p)
            return; // all twelve are sounding: full enough
        *p = Piece{};
        p->on = true;
        p->dur = std::max(0.4f, p_[kDbLength] * (0.5f + 1.2f * uni()));
        p->rate = std::max(0.5f, p_[kDbFlutter]) * exp2f(bip());
        p->drift = p->rate * 0.25f * bip() / p->dur;
        const float u = uni();
        p->amp = 0.18f + 0.82f * u * u * u; // mostly far and faint, a few close
        p->pan = bip();
        p->panV = 0.35f * bip() / p->dur;
        const int flashes = 1 + (int)(uni() * 2.999f);
        for (int k = 0; k < 3; ++k)
        {
            p->at[k] = p->dur * (0.2f + 0.6f * uni());
            p->wide[k] = 0.07f + 0.16f * uni();
            p->size[k] = k < flashes ? 0.5f + 0.5f * uni() : 0.0f;
        }
        // Two modes of a thin plate, an inharmonic ratio apart; smaller pieces ring higher and shorter.
        const float f1 = std::clamp(p_[kDbMetal] * exp2f(1.1f * bip()), 200.0f, 0.2f * sr_);
        const float f2 = std::min(f1 * (1.47f + 0.9f * uni()), 0.3f * sr_);
        const float ring = std::max(0.005f, p_[kDbRing]) * (0.6f + 0.8f * uni());
        auto mode = [&](float f, float tau, float &c, float &r, float &g) {
            r = expf(-1.0f / (tau * sr_));
            c = 2.0f * r * cosf(kTwoPi * f / sr_);
            g = sinf(kTwoPi * f / sr_) / (0.5f * kStrikeS * sr_); // a strike of this area rings to about 1, at any pitch
        };
        mode(f1, ring, p->c1, p->r1, p->g1);
        mode(f2, ring * 0.6f, p->c2, p->r2, p->g2);
    }

    void block(float *out, uint32_t n) override
    {
        const float bt = (float)n / sr_, dt = 1.0f / sr_;
        tab_.ensure(7, 1.15f, 0.35f);
        phaser_.setBlock(bt, sr_, 0.045f, 0.9f, 140.0f, 1500.0f);
        rev_.set(sr_, std::max(0.3f, p_[kDbReverbS]), 2.0f);
        gritL_.set(260.0f, 0.8f, sr_);
        gritR_.set(290.0f, 0.8f, sr_);
        const float tone = std::clamp(p_[kDbTone], 500.0f, 0.4f * sr_);
        toneL_.set(tone, 0.6f, sr_);
        toneR_.set(tone, 0.6f, sr_);
        hpL_.set(38.0f, 0.7f, sr_);
        hpR_.set(38.0f, 0.7f, sr_);

        if (uni() < std::max(p_[kDbDensity], 0.0f) * bt)
            spawn();

        const float tenT = std::clamp(p_[kDbTension], 0.0f, 1.0f) * tens_.tick(bt, 0.06f, rng_);
        const float swT = 0.7f + 0.6f * swell_.tick(bt, 0.09f, rng_);
        const float f0 = std::max(p_[kDbF0], 15.0f), cents = p_[kDbBeat] / 2400.0f;
        const float inc[4] = {f0 * 2.0f * exp2f(cents) * dt, f0 * 2.0f * exp2f(-cents) * dt,
                              f0 * 2.0f * exp2f(1.0f / 12.0f + cents) * dt, f0 * exp2f(1.0f / 12.0f - cents) * dt};
        const float w = std::clamp(p_[kDbWidth], 0.0f, 1.0f);
        const float drone = p_[kDbDrone] * 0.15f, grit = p_[kDbGrit] * 0.45f, flash = std::max(p_[kDbFlash], 0.0f);
        const float rev = std::clamp(p_[kDbReverb], 0.0f, 1.0f), lvl = p_[kDbLevel];
        const float pulseStep = 1.0f / (kStrikeS * sr_);
        for (Piece &p : pieces_)
            if (p.on)
            {
                p.pan = std::clamp(p.pan + p.panV * bt, -1.0f, 1.0f);
                panGains(p.pan * w, p.gl, p.gr);
                p.env = lightCurve(p); // steps per block (1.3 ms): far slower than a flash
            }

        for (uint32_t i = 0; i < n; ++i)
        {
            const float x = (float)(i + 1) / (float)n;
            const float ten = tenP_ + (tenT - tenP_) * x, sw = swP_ + (swT - swP_) * x;
            for (int k = 0; k < 4; ++k)
            {
                ph_[k] += inc[k];
                if (ph_[k] >= 1.0f)
                    ph_[k] -= 1.0f;
            }
            const float a = tab_.lookup(ph_[0]), b = tab_.lookup(ph_[1]), c = tab_.lookup(ph_[2]), d = tab_.lookup(ph_[3]);
            float l = a * 0.6f + b * 0.4f + (c * 0.7f + d * 0.5f) * ten;
            float r = b * 0.6f + a * 0.4f + (c * 0.5f + d * 0.7f) * ten;
            phaser_.process(l, r, 0.45f, 0.8f);
            gritL_.tick(pinkL_.tick(bip()));
            gritR_.tick(pinkR_.tick(bip()));
            l = (l * drone + gritL_.lp * grit) * sw;
            r = (r * drone + gritR_.lp * grit) * sw;

            float ml = 0.0f, mr = 0.0f;
            for (Piece &p : pieces_)
            {
                if (!p.on)
                    continue;
                p.t += dt;
                if (p.t >= p.dur + 0.4f)
                {
                    p.on = false; // rung out
                    continue;
                }
                p.rate = std::max(0.5f, p.rate + p.drift * dt);
                p.ph += p.rate * dt;
                if (p.ph >= 1.0f)
                {
                    p.ph -= 1.0f + 0.12f * uni(); // (a little uneven: a tumble, not a motor)
                    p.pulse = 0.0f;
                    p.hit = p.env * (0.55f + 0.45f * uni());
                }
                float e = 0.0f;
                if (p.pulse < 1.0f)
                {
                    e = p.hit * (0.5f - 0.5f * cosf(kTwoPi * p.pulse));
                    p.pulse += pulseStep;
                }
                const float y1 = p.c1 * p.y1a - p.r1 * p.r1 * p.y1b + e * p.g1;
                p.y1b = p.y1a;
                p.y1a = y1;
                const float y2 = p.c2 * p.y2a - p.r2 * p.r2 * p.y2b + e * p.g2;
                p.y2b = p.y2a;
                p.y2a = y2;
                const float s = (y1 + 0.6f * y2) * p.amp * 0.4f;
                ml += s * p.gl;
                mr += s * p.gr;
            }
            toneL_.tick(ml * flash);
            toneR_.tick(mr * flash);
            float eL = 0.0f, eR = 0.0f;
            rev_.process(toneL_.lp * rev + l * rev * 0.25f, toneR_.lp * rev + r * rev * 0.25f, 0.45f, eL, eR);
            l += toneL_.lp * (1.0f - 0.5f * rev) + eL * 0.6f;
            r += toneR_.lp * (1.0f - 0.5f * rev) + eR * 0.6f;
            hpL_.tick(l);
            hpR_.tick(r);
            out[2 * i] = tanhf(hpL_.hp * lvl);
            out[2 * i + 1] = tanhf(hpR_.hp * lvl);
        }
        tenP_ = tenT;
        swP_ = swT;
    }

private:
    Wavetable tab_;
    Phaser phaser_;
    Fdn rev_;
    Svf gritL_, gritR_, toneL_, toneR_, hpL_, hpR_;
    Pink pinkL_, pinkR_;
    Drift tens_, swell_;
    float ph_[4] = {}, tenP_ = 0.0f, swP_ = 1.0f;
    Piece pieces_[kPieces];
};
} // namespace

// ── AmbientSynth base ────────────────────────────────────────────────────────────────────────────
const ma_data_source_vtable AmbientSynth::kVtable = {
    &AmbientSynth::dsRead, &AmbientSynth::dsSeek, &AmbientSynth::dsFormat,
    &AmbientSynth::dsCursor, &AmbientSynth::dsLength, nullptr, 0};

AmbientSynth::AmbientSynth(const char *kind, const ParamDef *defs, int count, uint32_t sampleRate, uint32_t seed)
    : sr_((float)sampleRate), rng_(seed ? seed : 0x9E3779B9u), kind_(kind), defs_(defs),
      paramCount_(std::min(count, kMaxParams))
{
    for (int i = 0; i < kMaxParams; ++i)
        target_[i].store(i < paramCount_ ? defs_[i].def : 0.0f, std::memory_order_relaxed);
    ma_data_source_config cfg = ma_data_source_config_init();
    cfg.vtable = &kVtable;
    ma_data_source_init(&cfg, &ds_.base);
    ds_.self = this;
}

AmbientSynth::~AmbientSynth() { ma_data_source_uninit(&ds_.base); }

std::unique_ptr<AmbientSynth> AmbientSynth::create(const std::string &kind, uint32_t sampleRate, uint32_t seed)
{
    if (kind == "wind")
        return std::make_unique<WindSynth>(sampleRate, seed);
    if (kind == "hum")
        return std::make_unique<HumSynth>(sampleRate, seed);
    if (kind == "drone")
        return std::make_unique<DroneSynth>(sampleRate, seed);
    if (kind == "beeps")
        return std::make_unique<BeepSynth>(sampleRate, seed);
    if (kind == "disk")
        return std::make_unique<DiskSynth>(sampleRate, seed);
    if (kind == "chorus")
        return std::make_unique<ChorusSynth>(sampleRate, seed);
    if (kind == "surf")
        return std::make_unique<SurfSynth>(sampleRate, seed);
    if (kind == "saw")
        return std::make_unique<SawSynth>(sampleRate, seed);
    if (kind == "pad")
        return std::make_unique<PadSynth>(sampleRate, seed);
    if (kind == "bass")
        return std::make_unique<BassSynth>(sampleRate, seed);
    if (kind == "rain")
        return std::make_unique<RainSynth>(sampleRate, seed);
    if (kind == "thunder")
        return std::make_unique<ThunderSynth>(sampleRate, seed);
    if (kind == "impact")
        return std::make_unique<ImpactSynth>(sampleRate, seed);
    if (kind == "debris")
        return std::make_unique<DebrisSynth>(sampleRate, seed);
    return nullptr;
}

std::vector<std::string> AmbientSynth::kinds()
{
    return {"wind", "hum", "drone", "beeps", "disk", "chorus", "surf", "saw", "pad", "bass", "rain", "thunder", "impact", "debris"};
}

int AmbientSynth::paramIndex(const std::string &name) const
{
    for (int i = 0; i < paramCount_; ++i)
        if (name == defs_[i].name)
            return i;
    return -1;
}

void AmbientSynth::setParam(int i, float v)
{
    if (i >= 0 && i < paramCount_ && std::isfinite(v))
        target_[i].store(v, std::memory_order_relaxed);
}

float AmbientSynth::param(int i) const
{
    return (i >= 0 && i < paramCount_) ? target_[i].load(std::memory_order_relaxed) : 0.0f;
}

float AmbientSynth::uni() { return rnd(rng_); }
float AmbientSynth::bip() { return rnd(rng_) * 2.0f - 1.0f; }
float AmbientSynth::gauss() { return (rnd(rng_) + rnd(rng_) + rnd(rng_) + rnd(rng_) - 2.0f) * 1.732f; }

void AmbientSynth::render(float *out, uint32_t frames)
{
    while (frames > 0)
    {
        const uint32_t n = std::min(frames, kBlock);
        const float a = first_ ? 1.0f : blockEase((float)n, sr_, 0.12f);
        for (int i = 0; i < paramCount_; ++i)
        {
            const float t = target_[i].load(std::memory_order_relaxed);
            p_[i] = defs_[i].snap ? t : p_[i] + (t - p_[i]) * a;
        }
        first_ = false;
        block(out, n);
        out += 2 * n;
        frames -= n;
    }
}

ma_result AmbientSynth::dsRead(ma_data_source *ds, void *out, ma_uint64 frames, ma_uint64 *read)
{
    auto *self = reinterpret_cast<DataSource *>(ds)->self;
    float *o = static_cast<float *>(out);
    ma_uint64 left = frames;
    while (left > 0)
    {
        const uint32_t n = (uint32_t)std::min<ma_uint64>(left, 4096);
        self->render(o, n);
        o += 2 * n;
        left -= n;
    }
    if (read)
        *read = frames;
    return MA_SUCCESS;
}

ma_result AmbientSynth::dsSeek(ma_data_source *, ma_uint64) { return MA_SUCCESS; }

ma_result AmbientSynth::dsFormat(ma_data_source *ds, ma_format *fmt, ma_uint32 *ch, ma_uint32 *sr, ma_channel *map,
                                 size_t mapCap)
{
    auto *self = reinterpret_cast<DataSource *>(ds)->self;
    if (fmt)
        *fmt = ma_format_f32;
    if (ch)
        *ch = 2;
    if (sr)
        *sr = (ma_uint32)self->sr_;
    if (map)
        ma_channel_map_init_standard(ma_standard_channel_map_default, map, mapCap, 2);
    return MA_SUCCESS;
}

ma_result AmbientSynth::dsCursor(ma_data_source *, ma_uint64 *cursor)
{
    if (cursor)
        *cursor = 0;
    return MA_SUCCESS;
}

ma_result AmbientSynth::dsLength(ma_data_source *, ma_uint64 *len)
{
    if (len)
        *len = 0;
    return MA_NOT_IMPLEMENTED; // infinite
}
