#pragma once

#include "AmpProfile.h"
#include "CabRate.h"
#include "SlidingMax.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numeric>
#include <vector>
#include <cstddef>
#include <emmintrin.h>

namespace tubforge
{

constexpr double kPi = 3.14159265358979323846;

struct Biquad
{
    double b0 = 1.0, b1 = 0.0, b2 = 0.0;
    double a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;

    void reset() noexcept
    {
        z1 = 0.0;
        z2 = 0.0;
    }

    inline float process(float x) noexcept
    {
        const double in = static_cast<double>(x);
        const double out = b0 * in + z1;
        z1 = b1 * in - a1 * out + z2;
        z2 = b2 * in - a2 * out;
        return static_cast<float>(out);
    }

    void setHighPass(double sr, double freqHz, double q = 0.7071) noexcept
    {
        freqHz = std::clamp(freqHz, 10.0, sr * 0.45);
        const double w0 = 2.0 * kPi * freqHz / sr;
        const double c = std::cos(w0);
        const double s = std::sin(w0);
        const double alpha = s / (2.0 * q);
        const double a0 = 1.0 + alpha;
        b0 = ((1.0 + c) * 0.5) / a0;
        b1 = (-(1.0 + c)) / a0;
        b2 = ((1.0 + c) * 0.5) / a0;
        a1 = (-2.0 * c) / a0;
        a2 = (1.0 - alpha) / a0;
    }

    void setLowPass(double sr, double freqHz, double q = 0.7071) noexcept
    {
        freqHz = std::clamp(freqHz, 20.0, sr * 0.48);
        const double w0 = 2.0 * kPi * freqHz / sr;
        const double c = std::cos(w0);
        const double s = std::sin(w0);
        const double alpha = s / (2.0 * q);
        const double a0 = 1.0 + alpha;
        b0 = ((1.0 - c) * 0.5) / a0;
        b1 = (1.0 - c) / a0;
        b2 = ((1.0 - c) * 0.5) / a0;
        a1 = (-2.0 * c) / a0;
        a2 = (1.0 - alpha) / a0;
    }

    void setPeaking(double sr, double freqHz, double q, double gainDb) noexcept
    {
        if (std::abs(gainDb) < 0.01)
        {
            b0 = 1.0; b1 = 0.0; b2 = 0.0; a1 = 0.0; a2 = 0.0;
            return;
        }
        freqHz = std::clamp(freqHz, 20.0, sr * 0.45);
        const double A = std::pow(10.0, gainDb / 40.0);
        const double w0 = 2.0 * kPi * freqHz / sr;
        const double c = std::cos(w0);
        const double s = std::sin(w0);
        const double alpha = s / (2.0 * q);
        const double a0 = 1.0 + alpha / A;
        b0 = (1.0 + alpha * A) / a0;
        b1 = (-2.0 * c) / a0;
        b2 = (1.0 - alpha * A) / a0;
        a1 = (-2.0 * c) / a0;
        a2 = (1.0 - alpha / A) / a0;
    }

    void setLowShelf(double sr, double freqHz, double gainDb) noexcept
    {
        if (std::abs(gainDb) < 0.01)
        {
            b0 = 1.0; b1 = 0.0; b2 = 0.0; a1 = 0.0; a2 = 0.0;
            return;
        }
        const double A = std::pow(10.0, gainDb / 40.0);
        const double w0 = 2.0 * kPi * std::clamp(freqHz, 20.0, sr * 0.4) / sr;
        const double c = std::cos(w0);
        const double s = std::sin(w0);
        const double alpha = s / 2.0 * std::sqrt(2.0);
        const double twoSqrtAAlpha = 2.0 * std::sqrt(A) * alpha;
        const double a0 = (A + 1.0) + (A - 1.0) * c + twoSqrtAAlpha;
        b0 = (A * ((A + 1.0) - (A - 1.0) * c + twoSqrtAAlpha)) / a0;
        b1 = (2.0 * A * ((A - 1.0) - (A + 1.0) * c)) / a0;
        b2 = (A * ((A + 1.0) - (A - 1.0) * c - twoSqrtAAlpha)) / a0;
        a1 = (-2.0 * ((A - 1.0) + (A + 1.0) * c)) / a0;
        a2 = ((A + 1.0) + (A - 1.0) * c - twoSqrtAAlpha) / a0;
    }

    void setHighShelf(double sr, double freqHz, double gainDb) noexcept
    {
        if (std::abs(gainDb) < 0.01)
        {
            b0 = 1.0; b1 = 0.0; b2 = 0.0; a1 = 0.0; a2 = 0.0;
            return;
        }
        const double A = std::pow(10.0, gainDb / 40.0);
        const double w0 = 2.0 * kPi * std::clamp(freqHz, 20.0, sr * 0.45) / sr;
        const double c = std::cos(w0);
        const double s = std::sin(w0);
        const double alpha = s / 2.0 * std::sqrt(2.0);
        const double twoSqrtAAlpha = 2.0 * std::sqrt(A) * alpha;
        const double a0 = (A + 1.0) - (A - 1.0) * c + twoSqrtAAlpha;
        b0 = (A * ((A + 1.0) + (A - 1.0) * c + twoSqrtAAlpha)) / a0;
        b1 = (-2.0 * A * ((A - 1.0) + (A + 1.0) * c)) / a0;
        b2 = (A * ((A + 1.0) + (A - 1.0) * c - twoSqrtAAlpha)) / a0;
        a1 = (2.0 * ((A - 1.0) - (A + 1.0) * c)) / a0;
        a2 = ((A + 1.0) - (A - 1.0) * c - twoSqrtAAlpha) / a0;
    }
};

struct UserToneControls
{
    float inputDb = 0.0f;       // -18 .. +18 dB
    float gainScale = 1.0f;     // 0.25 .. 2.5x multiplier on captured drive
    float tightHzOffset = 0.0f; // -100 .. +200 Hz offset on pre-HPF
    float bassDb = 0.0f;        // -12 .. +12 dB
    float midDb = 0.0f;         // -12 .. +12 dB
    float trebleDb = 0.0f;      // -12 .. +12 dB
    float presenceDb = 0.0f;    // -12 .. +12 dB
    float gateDb = -70.0f;      // -90 .. -20 dB (-90 = off)
    float outputDb = 0.0f;      // -24 .. +12 dB
    bool cabEnabled = true;
    bool levelMatch = true;     // Match preset output loudness to stock reference (independent of manual Output/OUT)

    bool operator== (const UserToneControls& o) const noexcept
    {
        return inputDb == o.inputDb && gainScale == o.gainScale && tightHzOffset == o.tightHzOffset && bassDb == o.bassDb
            && midDb == o.midDb && trebleDb == o.trebleDb && presenceDb == o.presenceDb && gateDb == o.gateDb
            && outputDb == o.outputDb && cabEnabled == o.cabEnabled && levelMatch == o.levelMatch;
    }
};

// Streaming rational resampler that reproduces scipy.signal.resample_poly(x, up, down) sample for sample (same Kaiser
// (beta 5) windowed-sinc prototype of length 2 * 10 * max(up, down) + 1, scaled by `up`), only later in time.
// The capture engine runs the amp model at the model's own sample rate through exactly this filter, so the plugin has to
// do the same or it is not the amp that was matched.
class PolyResampler
{
public:
    void configure(int up, int down)
    {
        up_ = std::max(1, up); down_ = std::max(1, down);
        const int mx = std::max(up_, down_);
        half_ = 10 * mx;
        const int len = 2 * half_ + 1;
        h_.assign(static_cast<size_t>(len), 0.0);
        const double fc = 1.0 / static_cast<double>(mx);
        const double i0b = besselI0(5.0);
        double sum = 0.0;
        for (int n = 0; n < len; ++n)
        {
            const double m = static_cast<double>(n - half_);
            const double xs = fc * m;
            const double sinc = (std::abs(xs) < 1e-12) ? 1.0 : std::sin(kPi * xs) / (kPi * xs);
            const double r = m / static_cast<double>(half_);
            const double w = besselI0(5.0 * std::sqrt(std::max(0.0, 1.0 - r * r))) / i0b;
            h_[static_cast<size_t>(n)] = fc * sinc * w;
            sum += h_[static_cast<size_t>(n)];
        }
        for (auto& v : h_) v *= static_cast<double>(up_) / sum;
        buf_.assign(kBuf, 0.0);
        reset();
    }

    void reset() noexcept
    {
        std::fill(buf_.begin(), buf_.end(), 0.0);
        k_ = -1; j_ = 0;
    }

    // Push one input sample; writes the output samples that are now computable (in order) and returns how many.
    inline int push(double x, double* out, int maxOut) noexcept
    {
        ++k_;
        buf_[static_cast<size_t>(k_ & (kBuf - 1))] = x;
        int n = 0;
        while (n < maxOut)
        {
            const long long need = (j_ * down_ + half_) / up_;            // newest input this output uses
            if (need > k_) break;
            long long idx = j_ * down_ + half_ - need * up_;              // 0 .. up-1
            const long long last = 2LL * half_;
            double acc = 0.0;
            for (long long k = need; idx <= last && k >= 0; idx += up_, --k)
                acc += h_[static_cast<size_t>(idx)] * buf_[static_cast<size_t>(k & (kBuf - 1))];
            out[n++] = acc;
            ++j_;
        }
        return n;
    }

private:
    static double besselI0(double x) noexcept
    {
        double sum = 1.0, term = 1.0;
        const double q = 0.25 * x * x;
        for (int k = 1; k < 60; ++k)
        {
            term *= q / (static_cast<double>(k) * static_cast<double>(k));
            sum += term;
            if (term < 1e-17 * sum) break;
        }
        return sum;
    }

    static constexpr long long kBuf = 256;
    int up_ = 1, down_ = 1, half_ = 10;
    std::vector<double> h_;
    std::vector<double> buf_;
    long long k_ = -1, j_ = 0;
};

// GATE.  Listens to the clean DI, turns the FINISHED sound down.
// Why after the amp: a matched high-gain rig squeezes 60 dB of input range into less than 10 dB of output range
// (bench/gain_curve.py), so anything that turns the DI down before the amp - the gate as it used to be, or a noise
// reducer in front of the plugin - hardly lowers the hiss and fuzz that come out.
// Level = largest |DI| of the last 16 ms (steady on a held low note, no ripple at the note's pitch).
// Gain  = 1 at and above the threshold (playing is untouched), (level / threshold)^2 below it.
// Opens in about 0.1 ms, closes with a 30 ms time constant.  Off = gain exactly 1, nothing in the path.
class DiKeyedGate
{
public:
    void prepare(double sr)
    {
        peak_.prepare(static_cast<int>(std::lround(0.016 * sr)));
        aOpen_ = std::exp(-1.0f / static_cast<float>(0.0001 * sr));
        aClose_ = std::exp(-1.0f / static_cast<float>(0.030 * sr));
        reset();
    }

    void reset() noexcept
    {
        peak_.reset();
        gain_ = 1.0f;
    }

    void setThreshold(float lin) noexcept { thresh_ = std::max(1e-7f, lin); }
    float gain() const noexcept { return gain_; }
    void open() noexcept { gain_ = 1.0f; }

    inline void push(float ax) noexcept
    {
        if (!peak_.ready()) return;
        const float pk = peak_.push(ax);
        const float r = pk / thresh_;
        const float target = (r >= 1.0f) ? 1.0f : r * r;
        const float a = (target > gain_) ? aOpen_ : aClose_;
        gain_ = a * gain_ + (1.0f - a) * target;
    }

private:
    SlidingMax<float> peak_;                 // largest |DI| of the last 16 ms
    float thresh_ = 0.001f, gain_ = 1.0f, aOpen_ = 0.9f, aClose_ = 0.999f;
};

class TubeAmpEngine
{
public:
    void prepare(double sampleRate) noexcept
    {
        sr_ = (sampleRate > 8000.0) ? sampleRate : 44100.0;
        osSr_ = sr_ * 2.0;
        gate_.prepare(sr_);
        sagAttack_ = std::exp(-1.0f / static_cast<float>(0.004 * osSr_));
        sagRelease_ = std::exp(-1.0f / static_cast<float>(0.085 * osSr_));

        // Proper 4th-order cascaded anti-aliasing Butterworth lowpass for 2x decimation
        aaDown1_.setLowPass(osSr_, sr_ * 0.43, 0.5412);
        aaDown2_.setLowPass(osSr_, sr_ * 0.43, 1.3065);

        dcBlock1_.setHighPass(osSr_, 28.0, 0.7071);
        dcBlock3_.setHighPass(osSr_, 30.0, 0.7071);
        dcBlockOut_.setHighPass(sr_, 25.0, 0.7071);
        polishEngine_.prepare(sr_);
        articulation_.prepare(sr_);

        // Stage 1 Pre-Amp Dynamic Articulation filters (pick-attack band + low-string split)
        // The capture engine shapes the pick band with scipy.signal.butter(2, [900, 4500], "bandpass"); a high-pass
        // followed by a low-pass is NOT the same filter (the plugin differed from the engine by -13 dB because of it).
        setButterBandpass2(preAttHp_, preAttLp_, sr_, 900.0, 4500.0);
        preSubLp_.setLowPass(sr_, 240.0, 0.7071);
        preFastA_ = std::exp(-1.0f / static_cast<float>(0.003 * sr_));
        preSlowA_ = std::exp(-1.0f / static_cast<float>(0.040 * sr_));
        configureNamRate();

        reset();
        updateFilters();
    }

    void reset() noexcept
    {
        preHpf_.reset();
        preMid_.reset();
        preBright_.reset();
        interHpf1_.reset();
        interHpf2_.reset();
        interLpf1_.reset();
        interLpf2_.reset();
        dcBlock1_.reset();
        dcBlock3_.reset();
        dcBlockOut_.reset();
        aaDown1_.reset();
        aaDown2_.reset();
        bassEq_.reset();
        midEq_.reset();
        trebleEq_.reset();
        presenceEq_.reset();
        firBuf_.fill(0.0f);
        firIdx_ = 0;
        prevSample_ = 0.0f;
        gate_.reset();
        sagEnv_ = 0.0f;
        waveNet_.reset();
        officialNam_.reset();
        polishEngine_.reset();
        articulation_.reset();
        preAttHp_.reset(); preAttLp_.reset(); preSubLp_.reset();
        preFastEnv_ = preSlowEnv_ = 0.0f;
        namUp_.reset(); namDown_.reset();
        namOutRing_.fill(0.0f); dryRing_.fill(0.0f);
        namOutCount_ = 0; namInCount_ = 0; dryCount_ = 0;
        diffPreBuf_.fill(0.0f);
        diffPreIdx_ = 0;
        diffPrevX_ = 0.0f;
        diffHp1_ = diffHp2_ = diffLp1_ = diffLp2_ = diffSag_ = 0.0f;
    }

    void setCabinet(const AmpCaptureProfile& profile, bool matched) noexcept
    {
        const bool raw = !matched && profile.hasBaseCab;
        const auto& host = raw ? profile.baseHost : profile.cabHost;
        cabIr_ = raw ? profile.baseCab : profile.cabIr;
        cabSr_ = profile.cabRate > 8000 ? profile.cabRate : (profile.sampleRate > 8000.0) ? profile.sampleRate : 44100.0;
        cabHostLen_ = 0;
        if (!host.empty() && std::abs(profile.cabHostSr - sr_) < 0.5)
        {
            cabHostLen_ = std::min(static_cast<int>(host.size()), kMaxCabRun) & ~31;
            std::copy(host.begin(), host.begin() + cabHostLen_, cabHostBuf_.begin());
        }
        updateCabRev();
    }

    void setProfile(const AmpCaptureProfile& profile) noexcept
    {
        params_ = profile.params;
        setCabinet(profile, true);
        useNeuralWaveNet_ = profile.useNeuralWaveNet && profile.wavenet.valid;
        useDiffAmp_ = profile.useDiffAmp && profile.diffAmp.valid;
        useOfficialNam_ = profile.useOfficialNam && profile.officialNam.valid;
        if (useNeuralWaveNet_)
            waveNet_.loadWeights(profile.wavenet);
        if (useDiffAmp_)
            diffW_ = profile.diffAmp;
        if (useOfficialNam_)
        {
            officialNam_.load(profile.officialNam);
            namPreHpfHz_ = profile.officialNam.preHpfHz;
            namPreMidDb_ = profile.officialNam.preMidDb;
            namPreMidHz_ = profile.officialNam.preMidHz;
            namPreAttackBoost_ = profile.officialNam.preAttackBoost;
            namPreSustainTight_ = profile.officialNam.preSustainTight;
        }
        usePerceptualPolish_ = profile.usePerceptualPolish && profile.polishWeights.valid;
        if (usePerceptualPolish_)
            polishEngine_.loadWeights(profile.polishWeights);
        articulation_.load(usePerceptualPolish_ ? ArticulationParams {} : profile.articulation);
        configureNamRate();
        updateFilters();
    }

    // bench: SSE registers for the amp model and the cabinet even on a processor with AVX (the two must give the
    // same samples)
    void setAvx(bool on) noexcept { officialNam_.setAvx(on); cabAvx_ = on && OfficialNamEngine::cpuHasAvx(); cabAvx2_ = on && OfficialNamEngine::cpuHasAvx2Fma(); }
    bool usesAvx() const noexcept { return cabAvx_; }

    // Samples by which the output lags the input (non-zero only when the amp model has to be run at another rate)
    int latencySamples() const noexcept { return namResample_ ? namLatency_ : 0; }

    void setParams(const AmpParams& p) noexcept
    {
        params_ = p;
        updateFilters();
    }

    void setCabIr(const std::array<float, kCabIrLength>& ir) noexcept
    {
        cabIr_ = ir;
        cabSr_ = sr_;                 // a cabinet handed over directly is taken to be at the running rate
        cabHostLen_ = 0;
        updateCabRev();
    }

    void setUserControls(const UserToneControls& c) noexcept
    {
        controls_ = c;
        updateFilters();
    }

    // ---- the rig in three parts, used by processSample (one sample) and processBlock (a block, same arithmetic) ----

    // 1. Input knob and the DI-keyed GATE's detector.
    // GATE: the level of the clean DI is LISTENED TO here, the gain is APPLIED AFTER the amp (postStage).
    // A matched high-gain rig turns 60 dB of input range into less than 10 dB of output range, so anything that
    // turns the DI down before the amp (this gate as it used to be, or a noise reducer in front of the plugin)
    // barely lowers the hiss.  Above the threshold the gain is exactly 1.
    inline float inputStage(float x) noexcept
    {
        x *= inputLin_;
        if (controls_.gateDb > -88.0f)
            gate_.push(std::abs(x));
        else
            gate_.open();
        return x;
    }

    // 2a. What goes into an Official NAM capture: Stage 1 Pre-Articulation, tight high-pass, mid push
    inline float namInput(float x) noexcept
    {
        // Stage 1: Dry-DI Pre-Amp Dynamic Articulation & Low-End Intermodulation Cleaner
        // Sharpens 900-4500 Hz pick-attack transients AND trims muddy <240 Hz sustain bloom BEFORE clipping!
        if (namPreAttackBoost_ > 0.01f || namPreSustainTight_ > 0.01f)
        {
            const float ax = std::abs(x);
            preFastEnv_ = preFastA_ * preFastEnv_ + (1.0f - preFastA_) * ax;
            preSlowEnv_ = preSlowA_ * preSlowEnv_ + (1.0f - preSlowA_) * ax;
            const float onset = std::clamp((preFastEnv_ - preSlowEnv_) / (preSlowEnv_ + 1e-5f), 0.0f, 3.0f);
            const float sustainFrac = 1.0f / (1.0f + 2.5f * onset); // 1 during sustain, ~0.15 on pick attack

            const float pickBand = preAttLp_.process(preAttHp_.process(x));
            const float subBand = preSubLp_.process(x);
            x = x + (namPreAttackBoost_ * onset * pickBand) - (namPreSustainTight_ * 0.65f * sustainFrac * subBand);
        }

        if (namPreHpfActive_)
            x = namPreHpf_.process(x);
        if (namPreMidActive_)
            x = namPreMid_.process(x);
        return x;
    }

    // 2b. The amp model's output at the host's rate for one host sample whose model-rate outputs (nUp of them, the
    // amp already applied) are handed over.  host rate -> model rate -> model -> host rate uses the same filter as
    // the capture engine; the output is the engine's, namLatency_ samples later.
    inline float namResampledOut(const float* z, int nUp) noexcept
    {
        for (int i = 0; i < nUp; ++i)
        {
            double dn[8];
            const int nDn = namDown_.push(static_cast<double>(z[i]), dn, 8);
            for (int q = 0; q < nDn; ++q)
                namOutRing_[static_cast<size_t>(namOutCount_++ & (kRing - 1))] = static_cast<float>(dn[q]);
        }
        const long long want = namInCount_++ - static_cast<long long>(namLatency_);
        return (want >= 0 && want < namOutCount_) ? namOutRing_[static_cast<size_t>(want & (kRing - 1))] : 0.0f;
    }

    // No DC blocker while the matched cabinet is on: the engine has none, the cabinet filter already removes DC, and
    // a 25 Hz high-pass here shifts the phase of the whole low end against the engine's render.
    inline float namOutput(float y) noexcept { return controls_.cabEnabled ? y : dcBlockOut_.process(y); }

    inline float processPreampAndPoweramp(float x) noexcept
    {
        x = inputStage(x);

        // If an Official NAM v0.5.0 WaveNet capture is loaded, run Stage 1 Pre-Articulation + Stage 2 NAM natively!
        if (useOfficialNam_ && officialNam_.isReady())
        {
            x = namInput(x);
            if (!namResample_)
                return namOutput(officialNam_.processSample(x, controls_.gainScale));

            // The model was trained at another sample rate
            double up[8];
            float z[8];
            const int nUp = namUp_.push(static_cast<double>(x), up, 8);
            for (int i = 0; i < nUp; ++i)
                z[i] = officialNam_.processSample(static_cast<float>(up[i]), controls_.gainScale);
            return namOutput(namResampledOut(z, nUp));
        }

        // If a Zero-Blur Differentiable Neural Amp capture is loaded, run it bit-for-bit natively!
        if (useDiffAmp_)
        {
            return processDiffAmpPreamp(x);
        }

        // If a NAM-style Neural WaveNet capture is loaded, run real-time WaveNet directly!
        if (useNeuralWaveNet_ && waveNet_.isReady())
        {
            return dcBlockOut_.process(waveNet_.processSample(x, controls_.gainScale));
        }

        // Pre-EQ (TS9-style bass tightening + mid/bite push before clipping)
        x = preHpf_.process(x);
        x = preMid_.process(x);
        x = preBright_.process(x);

        // 2x oversampled 4-stage high-gain tube preamp + poweramp
        const float s0 = 0.5f * (prevSample_ + x);
        const float s1 = x;
        prevSample_ = x;

        const float y0 = processTubeSampleOS(s0);
        const float y1 = processTubeSampleOS(s1);

        // Properly cascaded 4th-order anti-aliasing filter before 2:1 decimation
        aaDown2_.process(aaDown1_.process(y0));                  // result dropped (2:1 decimation); the filters must still run
        const float out = aaDown2_.process(aaDown1_.process(y1));

        return dcBlockOut_.process(out);
    }

    // The DI that keys the articulation stage, delayed by the same amount as the amp path
    inline float delayedDi(float x) noexcept
    {
        if (!namResample_)
            return x;
        dryRing_[static_cast<size_t>(dryCount_ & (kRing - 1))] = x;
        const long long want = dryCount_ - static_cast<long long>(namLatency_);
        ++dryCount_;
        return (want >= 0) ? dryRing_[static_cast<size_t>(want & (kRing - 1))] : 0.0f;
    }

    // 3. Everything after the amp: tone knobs, cabinet, articulation, gate gain, output
    inline float postStage(float y, float dryDi, float gateGain) noexcept
    {
        // Post-tone stack (user tweaks)
        y = bassEq_.process(y);
        y = midEq_.process(y);
        y = trebleEq_.process(y);
        y = presenceEq_.process(y);

        y = cabinetStage(y);
        return finishStage(y, dryDi, gateGain);
    }

    inline float bypassAmp(float x) noexcept
    {
        return cabinetStage(delayedDi(x)) * outputLin_;
    }

    inline float cabinetStage(float y) noexcept
    {
        // 2048-tap Minimum-Phase FIR Cabinet / Tone-Match Convolver
        if (controls_.cabEnabled)
        {
            const int cabLen = cabLen_;
            firBuf_[firIdx_] = y;
            firBuf_[firIdx_ + cabLen] = y;

            // Same products as "sum of cab[k] * hist[-k]", added up 32 at a time in eight running sums.
            // (cabRun_ is the cabinet for the running sample rate, stored back to front so both arrays are walked
            // forwards; 2048 taps at the capture's rate, proportionally more at a higher host rate.)
            const float* win = &firBuf_[firIdx_ + 1];
            const float* rev = cabRun_.data();
            float acc;
            if (cabAvx2_)
            {
                acc = namkernel::cabDotAvx2(rev, win, cabLen);
            }
            else if (cabAvx_)
            {
                acc = namkernel::cabDotAvx(rev, win, cabLen);
            }
            else
            {
            __m128 a0 = _mm_setzero_ps(), a1 = a0, a2 = a0, a3 = a0, a4 = a0, a5 = a0, a6 = a0, a7 = a0;
            for (int j = 0; j < cabLen; j += 32)
            {
                a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(rev + j), _mm_loadu_ps(win + j)));
                a1 = _mm_add_ps(a1, _mm_mul_ps(_mm_loadu_ps(rev + j + 4), _mm_loadu_ps(win + j + 4)));
                a2 = _mm_add_ps(a2, _mm_mul_ps(_mm_loadu_ps(rev + j + 8), _mm_loadu_ps(win + j + 8)));
                a3 = _mm_add_ps(a3, _mm_mul_ps(_mm_loadu_ps(rev + j + 12), _mm_loadu_ps(win + j + 12)));
                a4 = _mm_add_ps(a4, _mm_mul_ps(_mm_loadu_ps(rev + j + 16), _mm_loadu_ps(win + j + 16)));
                a5 = _mm_add_ps(a5, _mm_mul_ps(_mm_loadu_ps(rev + j + 20), _mm_loadu_ps(win + j + 20)));
                a6 = _mm_add_ps(a6, _mm_mul_ps(_mm_loadu_ps(rev + j + 24), _mm_loadu_ps(win + j + 24)));
                a7 = _mm_add_ps(a7, _mm_mul_ps(_mm_loadu_ps(rev + j + 28), _mm_loadu_ps(win + j + 28)));
            }
            const __m128 s4 = _mm_add_ps(_mm_add_ps(_mm_add_ps(a0, a1), _mm_add_ps(a2, a3)), _mm_add_ps(_mm_add_ps(a4, a5), _mm_add_ps(a6, a7)));
            alignas(16) float part[4];
            _mm_store_ps(part, s4);
            acc = (part[0] + part[1]) + (part[2] + part[3]);
            }

            if (++firIdx_ >= cabLen)
                firIdx_ = 0;
            y = acc;
        }

        return y;
    }

    inline float finishStage(float y, float dryDi, float gateGain) noexcept
    {
        // Output trim before Stage 3 Neural Perceptual Polish
        y *= params_.outputGain;

        // Stage 3: Zero-Latency DI-Sidechain Neural Perceptual Polish (Articulation & Note Separation!)
        if (usePerceptualPolish_ && polishEngine_.isReady())
            y = polishEngine_.processSample(dryDi, y);
        else if (articulation_.isActive())
            y = articulation_.processSample(dryDi, y);       // Unified Step 3: one-number articulation stage

        // GATE gain (keyed by the clean DI in inputStage), applied to the finished sound
        if (controls_.gateDb > -88.0f)
            y *= gateGain;

        // Master preset level match (applied after articulation so toneLevel sees its trained level,
        // and before user Output/OUT controls so manual reductions always behave normally).
        const float levelScale = (controls_.levelMatch && params_.matchedOutputGain > 1e-6f && params_.outputGain > 1e-6f)
            ? (params_.matchedOutputGain / params_.outputGain)
            : 1.0f;

        // Preserve float headroom through the cabinet/EQ and into the linked limiter.
        return y * (levelScale * outputLin_);
    }

    inline float processSample(float x) noexcept
    {
        const float dryDi = delayedDi(x);
        const float y = processPreampAndPoweramp(x);
        return postStage(y, dryDi, gate_.gain());
    }

    // A block: the same output as processSample for each sample in turn, bit for bit.  With an Official NAM capture
    // the three parts run one after the other over the block, so the amp model gets its samples together and can
    // compute several side by side (OfficialNamEngine::processBlock).  in and out may be the same.
    void processBlock(const float* in, float* out, int n) noexcept
    {
        if (!(useOfficialNam_ && officialNam_.isReady()))
        {
            for (int i = 0; i < n; ++i) out[i] = processSample(in[i]);
            return;
        }
        constexpr int kChunk = 128;
        float dry[kChunk], gateGain[kChunk], pre[kChunk], amp[kChunk];
        for (int pos = 0; pos < n; pos += kChunk)
        {
            const int m = std::min(kChunk, n - pos);
            for (int i = 0; i < m; ++i)
            {
                const float x = in[pos + i];
                dry[i] = delayedDi(x);
                pre[i] = namInput(inputStage(x));
                gateGain[i] = gate_.gain();
            }
            if (!namResample_)
            {
                officialNam_.processBlock(pre, amp, m, controls_.gainScale);
            }
            else
            {
                // every model-rate sample of the chunk first (through the amp together), then back to the host's rate
                double up[8];
                float z[kChunk * 8];                           // a host sample gives at most 8 model-rate samples (PolyResampler::push)
                int nUp[kChunk], total = 0;
                for (int i = 0; i < m; ++i)
                {
                    nUp[i] = namUp_.push(static_cast<double>(pre[i]), up, 8);
                    for (int q = 0; q < nUp[i]; ++q) z[total + q] = static_cast<float>(up[q]);
                    total += nUp[i];
                }
                officialNam_.processBlock(z, z, total, controls_.gainScale);
                const float* zp = z;
                for (int i = 0; i < m; ++i)
                {
                    amp[i] = namResampledOut(zp, nUp[i]);
                    zp += nUp[i];
                }
            }
            for (int i = 0; i < m; ++i)
                out[pos + i] = postStage(namOutput(amp[i]), dry[i], gateGain[i]);
        }
    }

private:
    static inline float softHardClip(float x, float hardness) noexcept
    {
        // Smooth transition from warm tanh (hardness=1) to tight 5150/diode clipping (hardness=3.5)
        const float a = x * hardness;
        const float t = std::tanh(a);
        return t / std::tanh(hardness);
    }

    inline float processDiffAmpStepOS(float x) noexcept
    {
        const float g1 = diffW_.g1 * controls_.gainScale;
        const float g2 = diffW_.g2;
        const float g3 = diffW_.g3;
        const float g4 = diffW_.g4;
        const float hpA = diffW_.hpAlpha;
        const float lpA = diffW_.lpAlpha;
        const float lpA2 = lpA * 0.85f;
        const float hard = diffW_.hard3;
        const float thHard = std::tanh(hard) + 1e-6f;

        // Stage 1: Input Triode + 1-pole inter-stage HPF
        float y = std::tanh(g1 * x + diffW_.bias1) - std::tanh(diffW_.bias1);
        diffHp1_ = hpA * diffHp1_ + (1.0f - hpA) * y;
        y -= diffHp1_;

        // Stage 2: High-Gain Triode + 1-pole LPF + 1-pole HPF
        y = std::tanh(g2 * y + diffW_.bias2) - std::tanh(diffW_.bias2);
        diffLp1_ = lpA * diffLp1_ + (1.0f - lpA) * y;
        y = diffLp1_;
        diffHp2_ = hpA * diffHp2_ + (1.0f - hpA) * y;
        y -= diffHp2_;

        // Stage 3: Cold-Clipper Asymmetric Metal Stage + LPF
        const float s3 = g3 * y + diffW_.bias3;
        if (s3 >= 0.0f)
            y = std::tanh(s3 * hard) / thHard - std::tanh(diffW_.bias3 * 0.85f);
        else
            y = std::tanh(s3 * 0.85f) - std::tanh(diffW_.bias3 * 0.85f);
        diffLp2_ = lpA2 * diffLp2_ + (1.0f - lpA2) * y;
        y = diffLp2_;

        // Stage 4: Poweramp with dynamic supply sag
        diffSag_ = 0.992f * diffSag_ + 0.008f * std::abs(y);
        const float rail = 1.0f / (1.0f + diffW_.sag * 2.0f * diffSag_);
        y = std::tanh(g4 * y * rail);
        return y;
    }

    inline float processDiffAmpPreamp(float x) noexcept
    {
        x *= diffW_.diNormScale;
        // 33-tap causal Pre-EQ FIR
        diffPreBuf_[diffPreIdx_] = x;
        float pre = 0.0f;
        int idx = diffPreIdx_;
        for (int k = 0; k < 33; ++k)
        {
            pre += diffW_.preEq[k] * diffPreBuf_[idx];
            if (--idx < 0) idx = 32;
        }
        if (++diffPreIdx_ >= 33) diffPreIdx_ = 0;

        // 2x oversampled 4-stage tube preamp
        const float s0 = 0.5f * (diffPrevX_ + pre);
        const float s1 = pre;
        diffPrevX_ = pre;

        const float y0 = processDiffAmpStepOS(s0);
        const float y1 = processDiffAmpStepOS(s1);
        return 0.5f * (y0 + y1);
    }

    inline float processTubeSampleOS(float x) noexcept
    {
        const float totalDrive = std::clamp(params_.drive * controls_.gainScale, 0.5f, 400.0f);
        const float g1 = std::sqrt(totalDrive) * 2.2f;
        const float g2 = std::sqrt(totalDrive) * 1.65f;
        const float g3 = 1.8f + 0.15f * std::sqrt(totalDrive);
        const float bias = params_.asymmetry;
        const float hard = std::clamp(params_.clipHardness, 0.8f, 4.0f);

        // Stage 1: Input Triode
        float y = std::tanh(g1 * x + bias * 0.45f) - std::tanh(bias * 0.45f);
        y = dcBlock1_.process(y);
        y = interHpf1_.process(y); // Prevents low-end blocking between stages!

        // Stage 2: High-Gain Triode
        float s2 = g2 * y - bias * 0.55f;
        y = std::tanh(s2) + std::tanh(bias * 0.55f);
        y = interLpf1_.process(y);
        y = interHpf2_.process(y);

        // Stage 3: Cold-Clipper Asymmetric Metal Stage (creates crisp pick attack & 2-5kHz bite)
        float s3 = g3 * y + bias;
        if (s3 > 0.0f)
            y = softHardClip(s3 * 1.25f, hard) - softHardClip(bias * 1.25f, hard);
        else
            y = std::tanh(s3 * 0.88f) - std::tanh(bias * 0.88f);
        y = dcBlock3_.process(y);
        y = interLpf2_.process(y);

        // Stage 4: Poweramp with dynamic supply sag
        const float ay = std::abs(y);
        const float sc = (ay > sagEnv_) ? sagAttack_ : sagRelease_;
        sagEnv_ = sc * sagEnv_ + (1.0f - sc) * ay;
        const float rail = 1.0f / (1.0f + params_.sag * 1.6f * sagEnv_);
        y = std::tanh(y * 1.30f * rail);

        return y;
    }

    void updateFilters() noexcept
    {
        inputLin_ = std::pow(10.0f, controls_.inputDb / 20.0f);
        outputLin_ = std::pow(10.0f, controls_.outputDb / 20.0f);
        gate_.setThreshold(std::pow(10.0f, controls_.gateDb / 20.0f));

        const double hpf = std::clamp(static_cast<double>(params_.preHpfHz + controls_.tightHzOffset), 35.0, 650.0);
        preHpf_.setHighPass(sr_, hpf, 0.7071);

        const double namHpf = static_cast<double>(namPreHpfHz_ + controls_.tightHzOffset);
        namPreHpfActive_ = (namHpf > 28.0);
        if (namPreHpfActive_)
            namPreHpf_.setHighPass(sr_, std::clamp(namHpf, 28.0, 500.0), 0.7071);
        namPreMidActive_ = (std::abs(namPreMidDb_) > 0.1f);
        if (namPreMidActive_)
            namPreMid_.setPeaking(sr_, std::clamp(static_cast<double>(namPreMidHz_), 400.0, 3500.0), 1.0, namPreMidDb_);
        preMid_.setPeaking(sr_, params_.preMidHz, 0.95, params_.preMidDb);
        preBright_.setHighShelf(sr_, 2200.0, std::clamp(params_.preMidDb * 0.45, 0.0, 6.0));

        interHpf1_.setHighPass(osSr_, std::clamp(static_cast<double>(params_.interHpfHz), 35.0, 380.0), 0.7071);
        interHpf2_.setHighPass(osSr_, std::clamp(static_cast<double>(params_.interHpfHz * 0.85), 35.0, 350.0), 0.7071);

        interLpf1_.setLowPass(osSr_, std::clamp(static_cast<double>(params_.interStageLpfHz * 1.25), 3500.0, 16000.0), 0.7071);
        interLpf2_.setLowPass(osSr_, std::clamp(static_cast<double>(params_.interStageLpfHz), 3000.0, 14000.0), 0.7071);

        bassEq_.setLowShelf(sr_, 130.0, controls_.bassDb);
        midEq_.setPeaking(sr_, 750.0, 0.9, controls_.midDb);
        trebleEq_.setHighShelf(sr_, 2800.0, controls_.trebleDb);
        presenceEq_.setPeaking(sr_, 4200.0, 1.2, controls_.presenceDb);
    }

    double sr_ = 44100.0;
    double osSr_ = 88200.0;
    AmpParams params_;
    UserToneControls controls_;
    std::array<float, kCabIrLength> cabIr_ { 1.0f };
    std::array<float, kMaxCabRun> cabRun_ = makeUnitRev();
    std::array<float, kMaxCabRun> cabHostBuf_ {};
    int cabLen_ = kCabIrLength;
    int cabHostLen_ = 0;
    double cabSr_ = 44100.0;          // the rate the stored cabIr_ belongs to
    static std::array<float, kMaxCabRun> makeUnitRev() noexcept
    {
        std::array<float, kMaxCabRun> r {};
        r[kCabIrLength - 1] = 1.0f;
        return r;
    }
    // Chooses the cabinet for the running rate: the stored taps when the host runs at the capture's rate (bit for bit
    // as before), otherwise the version rebuilt for the host rate (handed over ready-made by the processor; rebuilt
    // here only if it was not).
    void updateCabRev()
    {
        const float* src = cabIr_.data();
        int len = kCabIrLength;
        std::vector<float> made;
        if (std::abs(sr_ - cabSr_) >= 0.5)
        {
            if (cabHostLen_ >= 32)
            {
                src = cabHostBuf_.data();
                len = cabHostLen_;
            }
            else
            {
                made = convertCabToRate(cabIr_.data(), kCabIrLength, cabSr_, sr_);
                src = made.data();
                len = std::min(static_cast<int>(made.size()), kMaxCabRun) & ~31;
            }
        }
        for (int k = 0; k < len; ++k)
            cabRun_[static_cast<size_t>(len - 1 - k)] = src[k];
        if (len != cabLen_)
        {
            cabLen_ = len;
            firBuf_.fill(0.0f);
            firIdx_ = 0;
        }
    }

    float inputLin_ = 1.0f;
    float outputLin_ = 1.0f;
    // Two biquads that together equal scipy.signal.butter(2, [f1, f2], btype="bandpass", fs=sr)
    static void setButterBandpass2(Biquad& s1, Biquad& s2, double sr, double f1, double f2) noexcept
    {
        using cd = std::complex<double>;
        f1 = std::clamp(f1, 10.0, sr * 0.45); f2 = std::clamp(f2, f1 * 1.01, sr * 0.49);
        const double w1 = 4.0 * std::tan(kPi * f1 / sr), w2 = 4.0 * std::tan(kPi * f2 / sr);   // pre-warped, fs = 2
        const double bw = w2 - w1, wo = std::sqrt(w1 * w2);
        const cd proto[2] = { cd(-0.7071067811865476, 0.7071067811865476), cd(-0.7071067811865476, -0.7071067811865476) };
        cd ps[4];
        for (int i = 0; i < 2; ++i)
        {
            const cd plp = proto[i] * (bw * 0.5);
            const cd root = std::sqrt(plp * plp - cd(wo * wo, 0.0));
            ps[2 * i] = plp + root; ps[2 * i + 1] = plp - root;
        }
        cd pz[4]; cd den(1.0, 0.0);
        for (int i = 0; i < 4; ++i) { pz[i] = (cd(4.0, 0.0) + ps[i]) / (cd(4.0, 0.0) - ps[i]); den *= (cd(4.0, 0.0) - ps[i]); }
        const double gain = (bw * bw) * 16.0 / den.real();                // k * bw^2 * prod(fs2 - zeros) / prod(fs2 - poles)
        cd up[2]; int n = 0;
        for (int i = 0; i < 4 && n < 2; ++i) if (pz[i].imag() > 0.0) up[n++] = pz[i];
        if (n < 2) { s1.b0 = 1; s1.b1 = s1.b2 = s1.a1 = s1.a2 = 0; s2 = s1; return; }
        auto setSec = [](Biquad& q, cd pole, double g) {
            q.b0 = g; q.b1 = 0.0; q.b2 = -g;                              // zeros at z = +1 and z = -1
            q.a1 = -2.0 * pole.real(); q.a2 = std::norm(pole);
        };
        setSec(s1, up[0], gain); setSec(s2, up[1], 1.0);
    }

    void configureNamRate()
    {
        // The resamplers start over below, so the counters that pair their output with the input must start over too.
        // Without this, a capture loaded while audio runs (host rate != model rate) waits for output that never comes:
        // silence until the plugin is restarted.
        namOutRing_.fill(0.0f); dryRing_.fill(0.0f);
        namOutCount_ = 0; namInCount_ = 0; dryCount_ = 0;
        namResample_ = false;
        namLatency_ = 0;
        if (!(useOfficialNam_ && officialNam_.isReady()))
            return;
        const int host = static_cast<int>(std::lround(sr_));
        const int model = static_cast<int>(std::lround(officialNam_.modelSampleRate()));
        if (host <= 0 || model <= 0 || host == model)
            return;
        const int g = std::gcd(host, model);
        const int a = model / g, b = host / g;                       // host -> model: up a, down b
        namUp_.configure(a, b);
        namDown_.configure(b, a);
        namLatency_ = 2 * static_cast<int>(std::ceil(10.0 * static_cast<double>(std::max(a, b)) / static_cast<double>(a))) + 1;
        namResample_ = namLatency_ < static_cast<int>(kRing) - 8;
    }

    static constexpr long long kRing = 1024;
    PolyResampler namUp_, namDown_;
    bool namResample_ = false;
    int namLatency_ = 0;
    std::array<float, 1024> namOutRing_ {};
    std::array<float, 1024> dryRing_ {};
    long long namOutCount_ = 0, namInCount_ = 0, dryCount_ = 0;

    bool cabAvx_ = OfficialNamEngine::cpuHasAvx();
    bool cabAvx2_ = OfficialNamEngine::cpuHasAvx2Fma();

    DiKeyedGate gate_;

    float sagAttack_ = 0.99f;
    float sagRelease_ = 0.999f;
    float sagEnv_ = 0.0f;
    float prevSample_ = 0.0f;

    Biquad preHpf_, preMid_, preBright_;
    Biquad interHpf1_, interHpf2_;
    Biquad interLpf1_, interLpf2_;
    Biquad dcBlock1_, dcBlock3_, dcBlockOut_;
    Biquad aaDown1_, aaDown2_;
    Biquad bassEq_, midEq_, trebleEq_, presenceEq_;

    std::array<float, kMaxCabRun * 2> firBuf_ {};
    int firIdx_ = 0;

    bool useNeuralWaveNet_ = false;
    WaveNetEngine waveNet_;

    bool useOfficialNam_ = false;
    OfficialNamEngine officialNam_;
    float namPreHpfHz_ = 0.0f;
    bool namPreHpfActive_ = false;
    Biquad namPreHpf_;
    float namPreMidDb_ = 0.0f;
    float namPreMidHz_ = 1100.0f;
    bool namPreMidActive_ = false;
    Biquad namPreMid_;
    float namPreAttackBoost_ = 0.0f;
    float namPreSustainTight_ = 0.0f;
    Biquad preAttHp_, preAttLp_, preSubLp_;
    float preFastA_ = 0.99f, preSlowA_ = 0.999f;
    float preFastEnv_ = 0.0f, preSlowEnv_ = 0.0f;

    bool usePerceptualPolish_ = false;
    PerceptualPolishEngine polishEngine_;
    ArticulationEngine articulation_;

    bool useDiffAmp_ = false;
    DiffAmpWeights diffW_;
    std::array<float, 33> diffPreBuf_ {};
    int diffPreIdx_ = 0;
    float diffPrevX_ = 0.0f;
    float diffHp1_ = 0.0f, diffHp2_ = 0.0f, diffLp1_ = 0.0f, diffLp2_ = 0.0f;
    float diffSag_ = 0.0f;
};

} // namespace tubforge
