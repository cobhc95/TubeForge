#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

namespace tubforge
{

// SMART GATE: a 4-band downward expander that finds the noise by itself and keeps the tone.
//
// 1. Split.  The signal is cut into 4 bands (lows < 160 Hz, low mids 160-650, high mids 650-2600, highs > 2600) by
//    taking a Linkwitz-Riley lowpass off the signal and keeping the rest: low = LP(x), rest = x - low, and so on.
//    The 4 bands always add up to exactly x, so with every band open the output IS the input.
// 2. Noise.  Each band's steady level is watched; the quietest it has been over the last 8 seconds is its noise
//    floor (hum in the lows, hiss in the highs).  Or "Learn": 2 seconds of the player not playing, averaged.
// 3. Expand.  A band below (noise + threshold) is turned down along a smooth S-curve: open at the threshold, the
//    full depth at the noise floor.  Opens in about 0.5 ms, holds a third of the release time (5-30 ms), closes with the release time.
// 4. Even out.  Each band is pulled toward the most open band (evenness 100% = one ordinary gate: no tone change).
// 5. Tone match.  While the guitar plays, the long-term level of each band coming out is compared with what came
//    in minus the noise.  A band the gate thinned (usually the highs as a note dies away) is given that back, up to
//    6 dB and never above the input: the noise is removed, the tone of the guitar is not.
// 6. Add the bands back up.
//
// Audio thread: no allocation, no locks.  Zero latency.  Off = the input comes out unchanged, bit for bit.
class SmartGate
{
public:
    static constexpr int kBands = 4;
    static constexpr int kMaxCh = 2;
    static constexpr int kTick = 16;                       // control rate: every 16 samples
    static constexpr float kNoiseMinDb = -110.0f;

    static const char* bandName(int k) noexcept
    {
        static const char* names[kBands] = { "LOWS  <160 Hz", "LOW MIDS  160-650", "HIGH MIDS  650-2.6k", "HIGHS  >2.6k" };
        return names[k];
    }

    struct Params
    {
        bool on = false;
        float thresholdDb = 6.0f;     // how far above the noise floor a band has to be to stay open
        float depthDb = 30.0f;        // the most a band is turned down
        float releaseMs = 20.0f;
        float evenness = 0.5f;        // 0..1
        bool toneMatch = true;
        bool autoNoise = true;        // follow the noise floor; off = use the learned one
        std::array<float, kBands> bandAdjDb {};    // set by hand: each band's threshold moved up or down from the automatic one
        float playRangeDb = 24.0f;    // anything this far under what was just played counts as noise (gate = peak - range + threshold);
                                      // 24 dB makes a high-gain rig's chord endings decay like the player's own amp sim
    };

    // read by the window (any thread)
    struct Meters
    {
        std::array<std::atomic<float>, kBands> levelDb {}, noiseDb {}, thresholdDb {}, gainDb {}, toneDb {};
    };

    SmartGate()
    {
        for (auto& l : learned_) l.store(kNoiseMinDb);
        for (int k = 0; k < kBands; ++k)
        {
            meters.levelDb[k].store(-120.0f); meters.noiseDb[k].store(kNoiseMinDb); meters.thresholdDb[k].store(kNoiseMinDb);
            meters.gainDb[k].store(0.0f); meters.toneDb[k].store(0.0f);
        }
        prepare(44100.0);
    }

    void prepare(double sampleRate) noexcept
    {
        sr_ = sampleRate > 8000.0 ? sampleRate : 44100.0;
        static constexpr double cross[kBands - 1] = { 160.0, 650.0, 2600.0 };
        for (int s = 0; s < kBands - 1; ++s)
            lp_[s] = butterLowpass(std::min(cross[s], 0.45 * sr_), sr_);

        const double tick = kTick / sr_;
        aAttack_ = std::exp(-1.0 / (0.001 * sr_));
        static constexpr double rel[kBands] = { 0.030, 0.015, 0.008, 0.005 };   // longer for the low bands: no ripple
        for (int k = 0; k < kBands; ++k) aRelease_[k] = std::exp(-1.0 / (rel[k] * sr_));
        aSlow_ = std::exp(-1.0 / (0.015 * sr_));             // quick enough to reach the noise in a short gap of a tight riff
        gOpen_ = static_cast<float>(std::exp(-tick / 0.0005));
        aTone_ = static_cast<float>(std::exp(-tick / 2.0));
        aRef_ = static_cast<float>(std::exp(-tick / 0.3));
        subLen_ = static_cast<int>(std::lround(1.0 / tick));
        warmTicks_ = static_cast<int>(std::lround(0.2 / tick));
        riseDbPerTick_ = static_cast<float>(1.5 * tick);
        learnLen_ = static_cast<int>(std::lround(2.0 / tick));
        peakFallPerTick_ = static_cast<float>(8.0 * tick);
        setParams(params_);
        reset();
    }

    void reset() noexcept
    {
        for (auto& ch : xs_) for (auto& s : ch) s = {};
        env_.fill(0.0); slow_.fill(0.0);
        gDb_.fill(0.0f); hold_.fill(0);
        cur_.fill(1.0f); step_.fill(0.0f); target_.fill(1.0f);
        tonePin_.fill(0.0f); tonePout_.fill(0.0f); toneDb_.fill(0.0f);
        floor_.fill(kNoiseMinDb);
        noiseRef_.fill(kNoiseMinDb);
        peak_.fill(-200.0f);
        curMin_.fill(1e9f);
        for (auto& r : ring_) r.fill(1e9f);
        ringPos_ = 0; ringFilled_ = 0; subCount_ = 0; ticks_ = 0; pos_ = 0;
        learnLeft_ = 0;
        learning_.store(false);
    }

    void setPlayRangeOverride(float db) noexcept { rangeOverride_ = db; }      // bench experiments
    void setParams(const Params& p) noexcept
    {
        params_ = p;
        params_.depthDb = std::clamp(p.depthDb, 1.0f, 90.0f);
        if (rangeOverride_ > 0.0f) params_.playRangeDb = rangeOverride_;
        params_.evenness = std::clamp(p.evenness, 0.0f, 1.0f);
        gRelease_ = static_cast<float>(std::exp(-(kTick / sr_) / (std::max(5.0f, p.releaseMs) * 0.001)));
        // hold: a third of the release (5-30 ms; 6.7 ms at the default 20 ms), so a mute burst is not held open
        holdTicks_ = static_cast<int>(std::lround(std::clamp(p.releaseMs / 3.0f, 5.0f, 30.0f) * 0.001 * sr_ / kTick));
    }

    // Learn: the next 2 seconds are taken as noise (the player stops playing)
    void startLearning() noexcept { learnRequest_.store(true); learning_.store(true); }
    bool isLearning() const noexcept { return learning_.load(); }
    int learnedCount() const noexcept { return learnedCount_.load(); }      // goes up each time a learn finishes
    bool hasLearned() const noexcept { return learnedValid_.load(); }
    std::array<float, kBands> getLearned() const noexcept
    {
        std::array<float, kBands> a {};
        for (int k = 0; k < kBands; ++k) a[k] = learned_[k].load();
        return a;
    }
    void setLearned(const std::array<float, kBands>& a, bool valid) noexcept
    {
        for (int k = 0; k < kBands; ++k) learned_[k].store(std::max(kNoiseMinDb, a[k]));
        learnedValid_.store(valid);
    }

    // The gate's current opening as one gain (the most open band), for closing an amp's output in step with the DI:
    // a high-gain amp turns a DI that is already 30 dB down into full-level hash, so gating only its input is not enough.
    float openGain() const noexcept
    {
        if (unity_) return 1.0f;
        float m = 0.0f;
        for (int k = 1; k < kBands; ++k) m = std::max(m, cur_[k]);     // the lows are high-passed before most amps
        return std::min(1.0f, m);
    }

    // one mono sample
    inline float processSample(float x) noexcept
    {
        float v[1] = { x };
        processFrame(v, 1);
        return v[0];
    }

    // a block, 1 or 2 channels, in place
    void process(float* const* chans, int numCh, int n) noexcept
    {
        numCh = std::clamp(numCh, 1, kMaxCh);
        float v[kMaxCh];
        for (int i = 0; i < n; ++i)
        {
            for (int c = 0; c < numCh; ++c) v[c] = chans[c][i];
            processFrame(v, numCh);
            for (int c = 0; c < numCh; ++c) chans[c][i] = v[c];
        }
    }

    Meters meters;

private:
    struct Coefs { double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };
    struct State { double z1 = 0, z2 = 0; };

    static Coefs butterLowpass(double fc, double sr) noexcept
    {
        const double w = 2.0 * 3.14159265358979323846 * fc / sr;
        const double cw = std::cos(w), alpha = std::sin(w) / (2.0 * 0.70710678118654752);
        const double a0 = 1.0 + alpha;
        Coefs c;
        c.b0 = (1.0 - cw) * 0.5 / a0; c.b1 = (1.0 - cw) / a0; c.b2 = c.b0;
        c.a1 = -2.0 * cw / a0; c.a2 = (1.0 - alpha) / a0;
        return c;
    }
    static inline double biquad(const Coefs& c, State& s, double x) noexcept
    {
        const double y = c.b0 * x + s.z1;
        s.z1 = c.b1 * x - c.a1 * y + s.z2;
        s.z2 = c.b2 * x - c.a2 * y;
        return y;
    }

    inline void processFrame(float* v, int numCh) noexcept
    {
        if (pos_ == 0) controlTick();

        double band[kMaxCh][kBands];
        std::array<double, kBands> p {};
        for (int c = 0; c < numCh; ++c)
        {
            double r = v[c];
            for (int s = 0; s < kBands - 1; ++s)
            {
                const double lo = biquad(lp_[s], xs_[c][2 * s + 1], biquad(lp_[s], xs_[c][2 * s], r));   // LR4 lowpass
                band[c][s] = lo;
                r -= lo;
            }
            band[c][kBands - 1] = r;
            for (int k = 0; k < kBands; ++k) p[k] = std::max(p[k], band[c][k] * band[c][k]);
        }
        for (int k = 0; k < kBands; ++k)
        {
            const double a = p[k] > env_[k] ? aAttack_ : aRelease_[k];
            env_[k] = a * env_[k] + (1.0 - a) * p[k];
            slow_[k] = aSlow_ * slow_[k] + (1.0 - aSlow_) * p[k];
        }

        if (!unity_)
        {
            float g[kBands];
            for (int k = 0; k < kBands; ++k) { cur_[k] += step_[k]; g[k] = cur_[k]; }
            for (int c = 0; c < numCh; ++c)
            {
                double y = 0.0;
                for (int k = 0; k < kBands; ++k) y += g[k] * band[c][k];
                v[c] = static_cast<float>(y);
            }
        }
        if (++pos_ >= kTick) pos_ = 0;
        for (auto& e : env_) if (e < 1e-30) e = 0.0;          // no denormals
        for (auto& e : slow_) if (e < 1e-30) e = 0.0;
    }

    static inline float toDb(double pw) noexcept { return 10.0f * std::log10(static_cast<float>(pw) + 1e-30f); }

    void controlTick() noexcept
    {
        const Params& P = params_;
        ++ticks_;

        if (learnRequest_.exchange(false))
        {
            learnLeft_ = learnLen_; learnAcc_.fill(0.0); learnN_ = 0;
        }

        std::array<float, kBands> lvl {}, noise {}, over {}, thr {};
        bool learnedNow = learnedValid_.load(std::memory_order_relaxed);
        for (int k = 0; k < kBands; ++k)
        {
            lvl[k] = toDb(env_[k]);
            const float slowDb = toDb(slow_[k]);

            // noise floor: the quietest the band's level (15 ms average) has been over the last 8 x 1 s
            if (ticks_ > warmTicks_)
                curMin_[k] = std::min(curMin_[k], slowDb);
            float m = curMin_[k];
            for (int r = 0; r < ringFilled_; ++r) m = std::min(m, ring_[k][r]);
            if (m < 1e8f)
            {
                const float t = std::max(kNoiseMinDb, m + 1.5f);           // the minimum of a steady noise sits ~1.5 dB under its mean
                if (t < floor_[k] || ringFilled_ < kRing) floor_[k] = t;   // falls at once; rises slowly once settled
                else floor_[k] = std::min(t, floor_[k] + riseDbPerTick_);
            }

            // the noise as the gate's own (fast) detector sees it: its average level while it is near that floor.
            // Comparing like with like keeps the ordinary ups and downs of the hiss under the threshold.
            if (noiseRef_[k] < floor_[k] - 3.0f) noiseRef_[k] = floor_[k];
            if (lvl[k] < floor_[k] + 4.5f) noiseRef_[k] += (1.0f - aRef_) * (lvl[k] - noiseRef_[k]);
            noiseRef_[k] = std::clamp(noiseRef_[k], floor_[k] - 3.0f, floor_[k] + 4.5f);

            if (learnLeft_ > 0) learnAcc_[k] += lvl[k];
            noise[k] = (P.autoNoise || !learnedNow) ? noiseRef_[k] : learned_[k].load(std::memory_order_relaxed);

            // A DI's gaps are not all equally quiet (hand on or off the strings, hum that comes and goes), so the
            // quietest gap alone puts the floor too low and the noisier gaps keep the gate open.  As with a gate set
            // by hand on a high-gain rig, anything more than playRangeDb under what was just played counts as noise
            // too.  The recent peak falls 8 dB/s, so after a long pause the floor estimate above takes over again.
            peak_[k] = std::max(lvl[k], peak_[k] - peakFallPerTick_);
            noise[k] = std::max(noise[k], peak_[k] - P.playRangeDb);
            thr[k] = std::max(3.0f, P.thresholdDb + P.bandAdjDb[k]);      // how far above its noise this band opens
            over[k] = lvl[k] - (noise[k] + thr[k]);
        }
        if (ticks_ > warmTicks_ && ++subCount_ >= subLen_)
        {
            for (int k = 0; k < kBands; ++k) { ring_[k][ringPos_] = curMin_[k]; curMin_[k] = 1e9f; }
            ringPos_ = (ringPos_ + 1) % kRing;
            ringFilled_ = std::min(kRing, ringFilled_ + 1);
            subCount_ = 0;
        }
        if (learnLeft_ > 0)
        {
            ++learnN_;
            if (--learnLeft_ == 0)
            {
                for (int k = 0; k < kBands; ++k)
                    learned_[k].store(std::max(kNoiseMinDb, static_cast<float>(learnAcc_[k] / std::max(1, learnN_))));
                learnedValid_.store(true);
                learnedCount_.fetch_add(1);
                learning_.store(false);
            }
        }

        // expander per band: open at and above the threshold, the full depth at the noise and below, a smooth
        // S-curve in between.  A band only opens up again when it crosses its threshold (or, with evenness, when
        // another band does): the hiss wandering about under the threshold never opens anything.
        std::array<float, kBands> gt {};
        float gmax = -1e9f;
        bool signal = false, anyOver = false;
        for (int k = 0; k < kBands; ++k)
        {
            const float x = std::clamp(-over[k] / thr[k], 0.0f, 1.0f);
            gt[k] = -P.depthDb * x * x * (3.0f - 2.0f * x);
            gmax = std::max(gmax, gt[k]);
            anyOver = anyOver || over[k] >= 0.0f;
            signal = signal || over[k] >= 3.0f;
        }

        std::array<float, kBands> fin {};
        float openMax = -1e9f;
        for (int k = 0; k < kBands; ++k)
        {
            const float t = gt[k] + P.evenness * (gmax - gt[k]);
            float& g = gDb_[k];
            const bool mayOpen = over[k] >= 0.0f || (anyOver && P.evenness > 0.0f);
            if (t > g) { if (mayOpen) { g = t + gOpen_ * (g - t); hold_[k] = holdTicks_; } }
            else if (hold_[k] > 0) --hold_[k];
            else g = t + gRelease_ * (g - t);
            if (g > -0.001f) g = 0.0f;
            openMax = std::max(openMax, g);
        }

        // tone match: give back what the gate took from the guitar (not from the noise), while it plays
        const float openness = std::clamp((openMax + P.depthDb) / P.depthDb, 0.0f, 1.0f);
        for (int k = 0; k < kBands; ++k)
        {
            if (P.toneMatch && signal && P.on)
            {
                const double nPow = std::pow(10.0, 0.1 * noise[k]);
                const float pin = static_cast<float>(std::max(0.0, env_[k] - nPow));
                const float pout = static_cast<float>(env_[k] * std::pow(10.0, 0.1 * gDb_[k]));
                tonePin_[k] = aTone_ * tonePin_[k] + (1.0f - aTone_) * pin;
                tonePout_[k] = aTone_ * tonePout_[k] + (1.0f - aTone_) * pout;
            }
            float corr = 0.0f;
            if (P.toneMatch && tonePout_[k] > 1e-24f && tonePin_[k] > 0.0f)
                corr = std::clamp(10.0f * std::log10(tonePin_[k] / tonePout_[k]), 0.0f, 6.0f);
            toneDb_[k] = corr;
            fin[k] = P.on ? std::min(0.0f, gDb_[k] + corr * openness) : 0.0f;
            if (fin[k] > -0.001f) fin[k] = 0.0f;
        }

        // gains ramp from the last tick's to this tick's over the next 16 samples
        bool unity = true;
        for (int k = 0; k < kBands; ++k)
        {
            cur_[k] = target_[k];
            const float lin = fin[k] == 0.0f ? 1.0f : std::pow(10.0f, 0.05f * fin[k]);
            step_[k] = (lin - cur_[k]) / static_cast<float>(kTick);
            target_[k] = lin;
            unity = unity && lin == 1.0f && cur_[k] == 1.0f;
        }
        unity_ = unity;

        if ((ticks_ & 7) == 0)
            for (int k = 0; k < kBands; ++k)
            {
                meters.levelDb[k].store(lvl[k], std::memory_order_relaxed);
                meters.noiseDb[k].store(noise[k], std::memory_order_relaxed);
                meters.thresholdDb[k].store(noise[k] + thr[k], std::memory_order_relaxed);
                meters.gainDb[k].store(fin[k], std::memory_order_relaxed);
                meters.toneDb[k].store(P.on ? toneDb_[k] * openness : 0.0f, std::memory_order_relaxed);
            }
    }

    static constexpr int kRing = 8;

    double sr_ = 44100.0;
    Params params_;
    std::array<Coefs, kBands - 1> lp_ {};
    std::array<std::array<State, 2 * (kBands - 1)>, kMaxCh> xs_ {};
    double aAttack_ = 0.9, aSlow_ = 0.999;
    std::array<double, kBands> aRelease_ {};
    std::array<double, kBands> env_ {}, slow_ {};
    float aRef_ = 0.999f, gOpen_ = 0.5f, gRelease_ = 0.99f, aTone_ = 0.999f, riseDbPerTick_ = 0.001f;
    int holdTicks_ = 80, subLen_ = 1000, warmTicks_ = 500, learnLen_ = 5000;
    std::array<float, kBands> gDb_ {}, cur_ {}, step_ {}, target_ {}, tonePin_ {}, tonePout_ {}, toneDb_ {}, floor_ {}, noiseRef_ {}, curMin_ {};
    std::array<int, kBands> hold_ {};
    std::array<float, kBands> peak_ {};
    float peakFallPerTick_ = 0.003f;
    float rangeOverride_ = -1.0f;
    std::array<std::array<float, kRing>, kBands> ring_ {};
    int ringPos_ = 0, ringFilled_ = 0, subCount_ = 0, pos_ = 0;
    long long ticks_ = 0;
    bool unity_ = true;

    std::atomic<bool> learnRequest_ { false }, learning_ { false }, learnedValid_ { false };
    std::atomic<int> learnedCount_ { 0 };
    std::array<std::atomic<float>, kBands> learned_ {};
    int learnLeft_ = 0, learnN_ = 0;
    std::array<double, kBands> learnAcc_ {};
};

} // namespace tubforge
