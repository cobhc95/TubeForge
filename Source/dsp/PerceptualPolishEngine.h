#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace tubforge
{

struct PerceptualPolishWeights
{
    bool valid = false;
    // MLP: 8 -> 16 (SiLU) -> 16 (SiLU) -> 4 band gains (dB, +/- 7.5 dB)
    std::array<float, 16 * 8> w1 {};
    std::array<float, 16> b1 {};
    std::array<float, 16 * 16> w2 {};
    std::array<float, 16> b2 {};
    std::array<float, 4 * 16> w3 {};
    std::array<float, 4> b3 {};
    std::array<float, 8> featMean {};
    std::array<float, 8> featStd { 1, 1, 1, 1, 1, 1, 1, 1 };
    float outputTrim = 1.0f;
    // Stage 5: Learned target-adaptive Post-Polish De-Fizz Low-Pass cutoff (Hz, 0 = bypass)
    float deFizzLpfHz = 0.0f;
};

// Lightweight zero-latency 4-band Linkwitz-Riley-style splitter + DI-sidechain Neural Articulation Polish
class PerceptualPolishEngine
{
public:
    void prepare(double sampleRate) noexcept
    {
        sr_ = (sampleRate > 8000.0) ? sampleRate : 44100.0;
        // 3 cascaded 2nd-order Butterworth split points: 250 Hz, 1000 Hz, 4200 Hz
        setLP(lp250a_, sr_, 250.0); setLP(lp250b_, sr_, 250.0);
        setHP(hp250a_, sr_, 250.0); setHP(hp250b_, sr_, 250.0);

        setLP(lp1000a_, sr_, 1000.0); setLP(lp1000b_, sr_, 1000.0);
        setHP(hp1000a_, sr_, 1000.0); setHP(hp1000b_, sr_, 1000.0);

        setLP(lp4200a_, sr_, 4200.0); setLP(lp4200b_, sr_, 4200.0);
        setHP(hp4200a_, sr_, 4200.0); setHP(hp4200b_, sr_, 4200.0);

        // Smooth 1-pole envelope coefficients
        aFastDi_  = std::exp(-1.0f / static_cast<float>(0.004 * sr_));
        aSlowDi_  = std::exp(-1.0f / static_cast<float>(0.045 * sr_));
        aFastWet_ = std::exp(-1.0f / static_cast<float>(0.006 * sr_));
        aSlowWet_ = std::exp(-1.0f / static_cast<float>(0.045 * sr_));
        aGainSm_  = std::exp(-1.0f / static_cast<float>(0.003 * sr_)); // 3ms smooth gain transitions (zero clicks!)

        reset();
    }

    void reset() noexcept
    {
        lp250a_.reset(); lp250b_.reset(); hp250a_.reset(); hp250b_.reset();
        lp1000a_.reset(); lp1000b_.reset(); hp1000a_.reset(); hp1000b_.reset();
        lp4200a_.reset(); lp4200b_.reset(); hp4200a_.reset(); hp4200b_.reset();
        deFizz1_.reset(); deFizz2_.reset();
        envFastDi_ = envSlowDi_ = envSlowWet_ = 0.0f;
        envWet_.fill(0.0f);
        curGains_.fill(1.0f);
        targetGains_.fill(1.0f);
        hopCounter_ = 0;
    }

    void loadWeights(const PerceptualPolishWeights& w) noexcept
    {
        w_ = w;
        ready_ = w.valid;
        deFizzActive_ = (w_.deFizzLpfHz > 1500.0f && w_.deFizzLpfHz < sr_ * 0.44);
        if (deFizzActive_)
        {
            setLP(deFizz1_, sr_, w_.deFizzLpfHz);
            setLP(deFizz2_, sr_, w_.deFizzLpfHz);
        }
    }

    bool isReady() const noexcept { return ready_; }

    inline float processSample(float dryDi, float wetPostCab) noexcept
    {
        if (!ready_) return wetPostCab;

        // 1. Update dry DI transient/sustain envelopes (pick-attack sidechain!)
        const float diSq = dryDi * dryDi;
        envFastDi_ = aFastDi_ * envFastDi_ + (1.0f - aFastDi_) * diSq;
        envSlowDi_ = aSlowDi_ * envSlowDi_ + (1.0f - aSlowDi_) * diSq;

        // 2. 4-band split of wet post-cab signal (250 Hz, 1000 Hz, 4200 Hz)
        const float b0 = lp250b_.process(lp250a_.process(wetPostCab));
        const float hi250 = hp250b_.process(hp250a_.process(wetPostCab));

        const float b1 = lp1000b_.process(lp1000a_.process(hi250));
        const float hi1000 = hp1000b_.process(hp1000a_.process(hi250));

        const float b2 = lp4200b_.process(lp4200a_.process(hi1000));
        const float b3 = hp4200b_.process(hp4200a_.process(hi1000));

        const float bands[4] = { b0, b1, b2, b3 };
        for (int i = 0; i < 4; ++i)
            envWet_[i] = aFastWet_ * envWet_[i] + (1.0f - aFastWet_) * (bands[i] * bands[i]);
        envSlowWet_ = aSlowWet_ * envSlowWet_ + (1.0f - aSlowWet_) * (wetPostCab * wetPostCab);

        // 3. Evaluate lightweight 8->16->16->4 Neural Polish MLP every 16 samples (~0.36ms)
        if (++hopCounter_ >= 16)
        {
            hopCounter_ = 0;
            evalMlp();
        }

        // 4. Smoothly interpolate 4-band articulation gains & recombine
        float out = 0.0f;
        for (int i = 0; i < 4; ++i)
        {
            curGains_[i] = aGainSm_ * curGains_[i] + (1.0f - aGainSm_) * targetGains_[i];
            out += bands[i] * curGains_[i];
        }
        out *= w_.outputTrim;

        // Stage 5: Target-adaptive 4th-order Post-Polish De-Fizz cleaner (removes modulation fizz > knee!)
        if (deFizzActive_)
            out = deFizz2_.process(deFizz1_.process(out));
        return out;
    }

private:
    struct BQ
    {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        void reset() noexcept { z1 = z2 = 0; }
        inline float process(float x) noexcept
        {
            const double in = static_cast<double>(x);
            const double out = b0 * in + z1;
            z1 = b1 * in - a1 * out + z2;
            z2 = b2 * in - a2 * out;
            return static_cast<float>(out);
        }
    };

    static void setLP(BQ& q, double sr, double f0) noexcept
    {
        const double w0 = 2.0 * 3.14159265358979323846 * std::clamp(f0, 20.0, sr * 0.45) / sr;
        const double c = std::cos(w0), s = std::sin(w0);
        const double alpha = s / (2.0 * 0.70710678);
        const double a0 = 1.0 + alpha;
        q.b0 = ((1.0 - c) * 0.5) / a0; q.b1 = (1.0 - c) / a0; q.b2 = q.b0;
        q.a1 = (-2.0 * c) / a0; q.a2 = (1.0 - alpha) / a0;
    }

    static void setHP(BQ& q, double sr, double f0) noexcept
    {
        const double w0 = 2.0 * 3.14159265358979323846 * std::clamp(f0, 20.0, sr * 0.45) / sr;
        const double c = std::cos(w0), s = std::sin(w0);
        const double alpha = s / (2.0 * 0.70710678);
        const double a0 = 1.0 + alpha;
        q.b0 = ((1.0 + c) * 0.5) / a0; q.b1 = (-(1.0 + c)) / a0; q.b2 = q.b0;
        q.a1 = (-2.0 * c) / a0; q.a2 = (1.0 - alpha) / a0;
    }

    static inline float silu(float x) noexcept { return x / (1.0f + std::exp(-x)); }

    void evalMlp() noexcept
    {
        const float lFastDi = 0.5f * std::log(envFastDi_ + 1e-10f);
        const float lSlowDi = 0.5f * std::log(envSlowDi_ + 1e-10f);
        const float diSpike = std::clamp(lFastDi - lSlowDi, -4.0f, 4.0f);

        float feat[8] = {
            lFastDi,
            lSlowDi,
            diSpike,
            0.5f * std::log(envWet_[0] + 1e-10f),
            0.5f * std::log(envWet_[1] + 1e-10f),
            0.5f * std::log(envWet_[2] + 1e-10f),
            0.5f * std::log(envWet_[3] + 1e-10f),
            0.5f * std::log(envSlowWet_ + 1e-10f)
        };
        for (int i = 0; i < 8; ++i)
            feat[i] = std::clamp((feat[i] - w_.featMean[i]) / (w_.featStd[i] + 1e-5f), -6.0f, 6.0f);

        float h1[16];
        for (int o = 0; o < 16; ++o)
        {
            float acc = w_.b1[o];
            const float* row = &w_.w1[o * 8];
            for (int i = 0; i < 8; ++i) acc += row[i] * feat[i];
            h1[o] = silu(acc);
        }

        float h2[16];
        for (int o = 0; o < 16; ++o)
        {
            float acc = w_.b2[o];
            const float* row = &w_.w2[o * 16];
            for (int i = 0; i < 16; ++i) acc += row[i] * h1[i];
            h2[o] = silu(acc);
        }

        for (int o = 0; o < 4; ++o)
        {
            float acc = w_.b3[o];
            const float* row = &w_.w3[o * 16];
            for (int i = 0; i < 16; ++i) acc += row[i] * h2[i];
            // Bounded smooth dynamic gain in [-7.5 dB, +7.5 dB]
            const float db = 7.5f * std::tanh(acc);
            targetGains_[o] = std::pow(10.0f, db / 20.0f);
        }
    }

    double sr_ = 44100.0;
    bool ready_ = false;
    PerceptualPolishWeights w_;

    BQ lp250a_, lp250b_, hp250a_, hp250b_;
    BQ lp1000a_, lp1000b_, hp1000a_, hp1000b_;
    BQ lp4200a_, lp4200b_, hp4200a_, hp4200b_;
    BQ deFizz1_, deFizz2_;
    bool deFizzActive_ = false;

    float aFastDi_ = 0.99f, aSlowDi_ = 0.999f, aFastWet_ = 0.99f, aSlowWet_ = 0.999f, aGainSm_ = 0.99f;
    float envFastDi_ = 0.0f, envSlowDi_ = 0.0f, envSlowWet_ = 0.0f;
    std::array<float, 4> envWet_ {};
    std::array<float, 4> curGains_ { 1, 1, 1, 1 };
    std::array<float, 4> targetGains_ { 1, 1, 1, 1 };
    int hopCounter_ = 0;
};

// ------------------------------------------------------------------------------------------------------------------
// Articulation stage v2 (Unified Step 3) - replaces the 4-band neural Polish.  1:1 with Tools/articulation.py.
//   y = (wet + (k * g(t) - 1) * h) * trim,   h = wet - LP1(wet) (bilinear one-pole at shelfHz),   g_dB(t) = depthDb * c(t)
//   (shelfHz = 0: the whole spectrum moves, y = wet * g(t) * trim)
//   c(t) in [-1, +1] from the dry DI's note BODY (100-1500 Hz): fast (4 ms) vs slow (45 ms) power envelope,
//   + on a pick attack, - in the valley before the next note.  Only the part above the first-order shelf moves, as ONE
//   band: the low-end body is never ducked between notes, and the shelf is monotone (no crossover notch).  k keeps the
//   long-term level of the moved part, so the tone stays where the Cab IR put it.  depthDb = 0 is exactly transparent.
//   Keyed on the body so a finger-lift / string squeak at the end of a note can never be boosted as a pick attack.
struct ArticulationParams
{
    float depthDb = 0.0f;       // 0 = off
    float shelfHz = 0.0f;       // first-order shelf corner; 0 = broadband
    float highTrim = 1.0f;      // k: long-term level compensation of the moved (mid) part
    float topHz = 0.0f;         // upper edge of the moved band; above it only the valley part (g <= 1) applies.  0 = no edge
    float highLiftDb = 0.0f;    // highs above topHz: lift at a full pick attack ...
    float highDropDb = 0.0f;    // ... and drop in a full valley (both 0 = valley part of the mid gain only)
    float highPartTrim = 1.0f;  // long-run level compensation of the high part when it is moved in time
    // Third step - tone that follows the playing level (Tools/tone_level.py):
    //   y += (kLo * 10^(aLo*v/20) - 1) * LP1_250(y) + (kHi * 10^(aHi*v/20) - 1) * (y - LP1_2000(y))
    //   v = level of y itself (80 Hz-6 kHz, 10 ms) in dB minus toneMedianDb, limited to +-6 dB
    float toneLowSlope = 0.0f;  // dB of low-band gain per dB of level (0 = off)
    float toneHighSlope = 0.0f; // dB of high-band gain per dB of level (0 = off)
    float toneMedianDb = 0.0f;  // level reference measured by the engine on the capture
    float toneLowTrim = 1.0f;
    float toneHighTrim = 1.0f;
    float trim = 1.0f;          // level re-match after the gain (and the engine's peak safety scale)
    float deFizzLpfHz = 0.0f;   // Stage 5 static de-fizz low-pass (0 = bypass), same meaning as in PerceptualPolishWeights
};

class ArticulationEngine
{
public:
    void prepare(double sampleRate) noexcept
    {
        sr_ = (sampleRate > 8000.0) ? sampleRate : 44100.0;
        setBq(bodyHp_, sr_, 100.0, true);
        setBq(bodyLp_, sr_, 1500.0, false);
        aFast_ = std::exp(-1.0 / (0.004 * sr_));
        aSlow_ = std::exp(-1.0 / (0.045 * sr_));
        aSm_ = std::exp(-1.0 / (0.003 * sr_));
        setBq(tlHp_, sr_, 80.0, true);
        setBq(tlLp_, sr_, 6000.0, false);
        aTl_ = std::exp(-1.0 / (0.010 * sr_));
        {
            const double k1 = std::tan(3.14159265358979323846 * 250.0 / sr_);
            tlLoB0_ = k1 / (1.0 + k1); tlLoA1_ = (k1 - 1.0) / (k1 + 1.0);
            const double k2 = std::tan(3.14159265358979323846 * std::min(2000.0, sr_ * 0.45) / sr_);
            tlHiB0_ = k2 / (1.0 + k2); tlHiA1_ = (k2 - 1.0) / (k2 + 1.0);
        }
        // 16 ms peak hold before both envelopes, so a held low note gives a steady gain (no ripple at the note's pitch)
        holdWin_ = std::max(1, static_cast<int>(std::lround(0.016 * sr_)));
        holdCap_ = holdWin_ + 1;
        holdVal_.assign(static_cast<size_t>(holdCap_), 0.0);
        holdIdx_.assign(static_cast<size_t>(holdCap_), 0);
        load(p_);
        reset();
    }

    void reset() noexcept
    {
        bodyHp_.reset(); bodyLp_.reset(); deFizz1_.reset(); deFizz2_.reset();
        envFast_ = envSlow_ = cSm_ = 0.0;
        lpState_ = tpS1_ = tpS2_ = 0.0;
        tlHp_.reset(); tlLp_.reset();
        tlEnv_ = tlLoS_ = tlHiS_ = 0.0;
        holdHead_ = holdTail_ = 0;
        holdN_ = 0;
    }

    void load(const ArticulationParams& p) noexcept
    {
        p_ = p;
        highActive_ = p_.highLiftDb > 0.0f || p_.highDropDb > 0.0f;
        toneActive_ = p_.toneLowSlope != 0.0f || p_.toneHighSlope != 0.0f;
        gainActive_ = p_.depthDb > 0.0f || highActive_;
        kNat_ = static_cast<double>(p_.depthDb) * 0.11512925464970229;      // dB -> natural log of amplitude
        shelfActive_ = p_.shelfHz > 20.0f;
        if (shelfActive_)
        {
            const double kk = std::tan(3.14159265358979323846 * std::min(static_cast<double>(p_.shelfHz), sr_ * 0.45) / sr_);
            lpB0_ = kk / (1.0 + kk);
            lpA1_ = (kk - 1.0) / (kk + 1.0);
        }
        topActive_ = shelfActive_ && p_.topHz > p_.shelfHz;
        if (topActive_)
        {
            const double kk = std::tan(3.14159265358979323846 * std::min(static_cast<double>(p_.topHz), sr_ * 0.45) / sr_);
            tpB0_ = kk / (1.0 + kk);
            tpA1_ = (kk - 1.0) / (kk + 1.0);
        }
        deFizzActive_ = (p_.deFizzLpfHz > 1500.0f && p_.deFizzLpfHz < sr_ * 0.44);
        if (deFizzActive_)
        {
            setBq(deFizz1_, sr_, p_.deFizzLpfHz, false);
            setBq(deFizz2_, sr_, p_.deFizzLpfHz, false);
        }
    }

    bool isActive() const noexcept { return gainActive_ || toneActive_ || deFizzActive_ || p_.trim != 1.0f; }

    inline float processSample(float dryDi, float wetPostCab) noexcept
    {
        double y = static_cast<double>(wetPostCab);
        if (gainActive_)
        {
            const double b = bodyLp_.process(bodyHp_.process(static_cast<double>(dryDi)));
            const double sq = slidingMax(b * b);
            envFast_ = aFast_ * envFast_ + (1.0 - aFast_) * sq;
            envSlow_ = aSlow_ * envSlow_ + (1.0 - aSlow_) * sq;
            const double s = 10.0 * std::log10((envFast_ + 2.5e-9) / (envSlow_ + 2.5e-9));
            const double c = std::clamp(s / 9.0, -1.0, 1.0);
            cSm_ = aSm_ * cSm_ + (1.0 - aSm_) * c;
            const double g = std::exp(kNat_ * cSm_);
            if (shelfActive_)
            {
                // LP1 (bilinear one-pole), transposed direct form II: lp = b0*x + s;  s = b0*x - a1*lp
                const double lp = lpB0_ * y + lpState_;
                lpState_ = lpB0_ * y - lpA1_ * lp;
                const double h = y - lp;                              // everything above the shelf
                if (topActive_)
                {
                    // mid = LP1(LP1(h)) at topHz; high = h - mid.  mid: attack and valley.  high: valley only, never boosted.
                    const double m1 = tpB0_ * h + tpS1_;
                    tpS1_ = tpB0_ * h - tpA1_ * m1;
                    const double mid = tpB0_ * m1 + tpS2_;
                    tpS2_ = tpB0_ * m1 - tpA1_ * mid;
                    double gHigh = std::min(g, 1.0);
                    if (highActive_)
                        gHigh = static_cast<double>(p_.highPartTrim) * std::exp(0.11512925464970229 *
                                (static_cast<double>(p_.highLiftDb) * std::max(cSm_, 0.0) + static_cast<double>(p_.highDropDb) * std::min(cSm_, 0.0)));
                    y += (static_cast<double>(p_.highTrim) * g - 1.0) * mid + (gHigh - 1.0) * (h - mid);
                }
                else
                    y += (static_cast<double>(p_.highTrim) * g - 1.0) * h;
            }
            else
                y *= g;
        }
        if (toneActive_)
        {
            // level of the signal itself, relative to the reference the engine measured on the capture
            const double d = tlLp_.process(tlHp_.process(y));
            tlEnv_ = aTl_ * tlEnv_ + (1.0 - aTl_) * d * d;
            const double v = std::clamp(10.0 * std::log10(tlEnv_ + 1e-12) - static_cast<double>(p_.toneMedianDb), -6.0, 6.0);
            const double lo = tlLoB0_ * y + tlLoS_;
            tlLoS_ = tlLoB0_ * y - tlLoA1_ * lo;
            const double lp2 = tlHiB0_ * y + tlHiS_;
            tlHiS_ = tlHiB0_ * y - tlHiA1_ * lp2;
            const double gLo = static_cast<double>(p_.toneLowTrim) * std::exp(0.11512925464970229 * static_cast<double>(p_.toneLowSlope) * v);
            const double gHi = static_cast<double>(p_.toneHighTrim) * std::exp(0.11512925464970229 * static_cast<double>(p_.toneHighSlope) * v);
            y += (gLo - 1.0) * lo + (gHi - 1.0) * (y - lp2);
        }
        y *= static_cast<double>(p_.trim);
        if (deFizzActive_)
            y = deFizz2_.process(deFizz1_.process(y));
        return static_cast<float>(y);
    }

private:
    struct BQ
    {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        void reset() noexcept { z1 = z2 = 0; }
        inline double process(double in) noexcept
        {
            const double out = b0 * in + z1;
            z1 = b1 * in - a1 * out + z2;
            z2 = b2 * in - a2 * out;
            return out;
        }
    };

    static void setBq(BQ& q, double sr, double f0, bool highPass) noexcept
    {
        const double w0 = 2.0 * 3.14159265358979323846 * std::min(f0, sr * 0.45) / sr;
        const double c = std::cos(w0), s = std::sin(w0);
        const double alpha = s / (2.0 * 0.70710678);
        const double a0 = 1.0 + alpha;
        if (highPass) { q.b0 = ((1.0 + c) * 0.5) / a0; q.b1 = (-(1.0 + c)) / a0; }
        else          { q.b0 = ((1.0 - c) * 0.5) / a0; q.b1 = (1.0 - c) / a0; }
        q.b2 = q.b0;
        q.a1 = (-2.0 * c) / a0; q.a2 = (1.0 - alpha) / a0;
    }

    // Maximum of the last holdWin_ samples (monotonic deque in a ring buffer, amortised O(1), no allocation here)
    inline double slidingMax(double x) noexcept
    {
        if (holdCap_ < 2) return x;
        while (holdHead_ != holdTail_)
        {
            const int last = (holdTail_ + holdCap_ - 1) % holdCap_;
            if (holdVal_[static_cast<size_t>(last)] <= x) holdTail_ = last; else break;
        }
        holdVal_[static_cast<size_t>(holdTail_)] = x;
        holdIdx_[static_cast<size_t>(holdTail_)] = holdN_;
        holdTail_ = (holdTail_ + 1) % holdCap_;
        if (holdIdx_[static_cast<size_t>(holdHead_)] <= holdN_ - holdWin_) holdHead_ = (holdHead_ + 1) % holdCap_;
        ++holdN_;
        return holdVal_[static_cast<size_t>(holdHead_)];
    }

    std::vector<double> holdVal_;
    std::vector<long long> holdIdx_;
    int holdWin_ = 1, holdCap_ = 0, holdHead_ = 0, holdTail_ = 0;
    long long holdN_ = 0;

    double sr_ = 44100.0;
    ArticulationParams p_;
    bool gainActive_ = false, deFizzActive_ = false, shelfActive_ = false;
    double lpB0_ = 0.0, lpA1_ = 0.0, lpState_ = 0.0;
    bool topActive_ = false, highActive_ = false, toneActive_ = false;
    BQ tlHp_, tlLp_;
    double aTl_ = 0.99, tlEnv_ = 0.0, tlLoB0_ = 0.0, tlLoA1_ = 0.0, tlLoS_ = 0.0, tlHiB0_ = 0.0, tlHiA1_ = 0.0, tlHiS_ = 0.0;
    double tpB0_ = 0.0, tpA1_ = 0.0, tpS1_ = 0.0, tpS2_ = 0.0;
    double kNat_ = 0.0;
    BQ bodyHp_, bodyLp_, deFizz1_, deFizz2_;
    double aFast_ = 0.99, aSlow_ = 0.999, aSm_ = 0.99;
    double envFast_ = 0.0, envSlow_ = 0.0, cSm_ = 0.0;
};

} // namespace tubforge
