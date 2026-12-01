#pragma once

#include "AmpProfile.h"
#include "TubeAmpEngine.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <functional>
#include <numeric>
#include <vector>

namespace tubforge
{

enum class TargetMode
{
    Auto = 0,
    FullMix = 1,
    IsolatedAmp = 2
};

struct StereoAudioBuffer
{
    double sampleRate = 44100.0;
    std::vector<float> left;
    std::vector<float> right; // empty if mono
};

class ToneMatcher
{
public:
    using ProgressCallback = std::function<void(float progress01, const std::string& status)>;

    static AmpCaptureProfile captureTone(
        const StereoAudioBuffer& diAudio,
        const StereoAudioBuffer& targetAudio,
        TargetMode mode,
        const std::string& profileName,
        ProgressCallback onProgress = nullptr)
    {
        AmpCaptureProfile profile;
        profile.name = profileName;
        const double sr = (diAudio.sampleRate > 8000.0) ? diAudio.sampleRate : 44100.0;
        profile.sampleRate = sr;

        auto report = [&](float p, const std::string& msg) {
            if (onProgress) onProgress(p, msg);
        };

        if (diAudio.left.size() < 4096 || targetAudio.left.size() < 4096)
        {
            report(1.0f, "Audio too short (need at least 0.1s).");
            return profile;
        }

        report(0.05f, "Preparing DI & Target audio...");

        std::vector<float> diMono = extractMonoSmart(diAudio);

        StereoAudioBuffer targetResampled = targetAudio;
        if (std::abs(targetAudio.sampleRate - sr) > 1.0)
        {
            targetResampled.left = resampleLinear(targetAudio.left, targetAudio.sampleRate, sr);
            if (!targetAudio.right.empty())
                targetResampled.right = resampleLinear(targetAudio.right, targetAudio.sampleRate, sr);
            targetResampled.sampleRate = sr;
        }

        // Detect or apply Full Mix vs Isolated Target extraction
        bool isFullMix = false;
        if (mode == TargetMode::FullMix)
        {
            isFullMix = true;
        }
        else if (mode == TargetMode::IsolatedAmp)
        {
            isFullMix = false;
        }
        else
        {
            if (targetResampled.right.size() == targetResampled.left.size() && !targetResampled.right.empty())
            {
                double midSq = 0.0, sideSq = 0.0, lSq = 0.0, rSq = 0.0;
                const size_t step = std::max<size_t>(1, targetResampled.left.size() / 200000);
                for (size_t i = 0; i < targetResampled.left.size(); i += step)
                {
                    const double l = targetResampled.left[i];
                    const double r = targetResampled.right[i];
                    lSq += l * l;
                    rSq += r * r;
                    midSq += 0.25 * (l + r) * (l + r);
                    sideSq += 0.25 * (l - r) * (l - r);
                }
                const bool bothChannelsActive = (rSq > lSq * 0.05) && (lSq > rSq * 0.05);
                isFullMix = bothChannelsActive && (sideSq > midSq * 0.10);
            }
        }
        profile.targetWasFullMix = isFullMix;

        std::vector<float> targetGuitar;
        if (isFullMix && targetResampled.right.size() == targetResampled.left.size())
        {
            report(0.10f, "Isolating stereo rhythm guitars from full mix...");
            targetGuitar.resize(targetResampled.left.size());
            for (size_t i = 0; i < targetGuitar.size(); ++i)
                targetGuitar[i] = 0.5f * (targetResampled.left[i] - targetResampled.right[i]);
            applyBandpass(targetGuitar, sr, 65.0, 10500.0);
        }
        else
        {
            report(0.10f, "Analyzing isolated target amp track...");
            targetGuitar = extractMonoSmart(targetResampled);
            applyBandpass(targetGuitar, sr, 40.0, 13000.0);
        }

        // Extract active playing segments
        std::vector<float> diActive = extractActiveFrames(diMono, sr, 14.0);
        std::vector<float> targetActive = extractActiveFrames(targetGuitar, sr, 20.0);

        if (diActive.size() < 4096 || targetActive.size() < 4096)
        {
            report(1.0f, "Could not find active guitar signal.");
            return profile;
        }

        const float diRms = computeRms(diActive);
        const float targetRms = computeRms(targetActive);
        const float diNormScale = (diRms > 1e-6f) ? (0.025f / diRms) : 1.0f;

        report(0.18f, "Extracting target saturation, ZCR bite & spectral signature...");
        const TargetSignature targetSig = analyzeSignature(targetActive, sr);
        profile.targetCrestDb = targetSig.crestDb;
        profile.targetZcrHz = targetSig.zcrHz;

        constexpr int kFftSize = 4096;
        const std::vector<double> specTgtDb = computeWelchSpectrumDb(targetActive, kFftSize);

        // Short representative active slice for fast optimization
        const size_t optSamples = std::min<size_t>(diActive.size(), static_cast<size_t>(sr * 3.5));
        std::vector<float> diOpt(diActive.begin(), diActive.begin() + static_cast<std::ptrdiff_t>(optSamples));

        // PASS 1: Optimize 4-stage tube preamp (pre-cab)
        report(0.24f, "Pass 1: Optimizing 4-stage tube saturation & harmonic bite...");
        AmpParams pass1Params = optimizeAmpParamsPreCab(diOpt, diNormScale, targetSig, sr, [&](float p) {
            report(0.24f + 0.28f * p, "Pass 1: Matching preamp gain, tightness & harmonics...");
        });

        // Solve Cab IR #1 (1024-tap, 1/12-octave minimum-phase)
        report(0.54f, "Solving 1024-tap high-res minimum-phase Cabinet IR (Pass 1)...");
        std::vector<float> ampOut1 = renderPreampOnly(diActive, pass1Params, sr);
        const std::vector<double> specAmp1Db = computeWelchSpectrumDb(ampOut1, kFftSize);
        std::array<float, kCabIrLength> cabIr1 = solveMinimumPhaseCabIr(specAmp1Db, specTgtDb, sr, kFftSize);

        // PASS 2: Joint refinement THROUGH the solved Cabinet IR!
        // Matches exact post-cab ZCR (harmonic bite), crest factor, and envelope sustain!
        report(0.62f, "Pass 2: Joint post-cab saturation & bite refinement...");
        AmpParams bestParams = optimizeAmpParamsPostCab(diOpt, pass1Params, cabIr1, diNormScale, targetSig, sr, [&](float p) {
            report(0.62f + 0.22f * p, "Pass 2: Refining tube bite & dynamics through Cab IR...");
        });

        // Solve Cab IR #2 (final polish on refined preamp)
        report(0.86f, "Solving final 1024-tap Cabinet & Tone-Match IR...");
        std::vector<float> ampOut2 = renderPreampOnly(diActive, bestParams, sr);
        const std::vector<double> specAmp2Db = computeWelchSpectrumDb(ampOut2, kFftSize);
        std::array<float, kCabIrLength> finalCabIr = solveMinimumPhaseCabIr(specAmp2Db, specTgtDb, sr, kFftSize);

        // Final verification pass
        report(0.93f, "Verifying capture accuracy & matching level...");
        profile.params = bestParams;
        profile.cabIr = finalCabIr;
        profile.params.outputGain = 1.0f;

        TubeAmpEngine engine;
        engine.prepare(sr);
        engine.setProfile(profile);
        UserToneControls neutral;
        neutral.cabEnabled = true;
        neutral.gateDb = -90.0f;
        engine.setUserControls(neutral);

        std::vector<float> finalOut(diActive.size());
        for (size_t i = 0; i < diActive.size(); ++i)
            finalOut[i] = engine.processSample(diActive[i]);

        const float finalRms = computeRms(finalOut);
        const float desiredRms = std::clamp(targetRms, 0.08f, 0.28f);
        profile.params.outputGain = (finalRms > 1e-6f) ? std::clamp(desiredRms / finalRms, 0.05f, 4.0f) : 0.5f;

        for (float& s : finalOut)
            s *= profile.params.outputGain;

        const TargetSignature matchedSig = analyzeSignature(finalOut, sr);
        profile.capturedCrestDb = matchedSig.crestDb;
        profile.capturedZcrHz = matchedSig.zcrHz;

        const std::vector<double> specFinalDb = computeWelchSpectrumDb(finalOut, kFftSize);
        profile.matchScorePercent = computeSpectralMatchScore(specFinalDb, specTgtDb, sr, kFftSize);

        fillDisplaySpectrum(specTgtDb, sr, kFftSize, profile.targetSpectrumDb);
        fillDisplaySpectrum(specFinalDb, sr, kFftSize, profile.matchedSpectrumDb);

        profile.valid = true;
        report(1.0f, "Tone capture complete!");
        return profile;
    }

private:
    struct TargetSignature
    {
        float crestDb = 7.5f;
        float zcrHz = 3000.0f;         // Zero-crossing rate (directly measures harmonic distortion bite!)
        float envCv = 0.45f;           // 20ms envelope coefficient of variation
        float highMidRatioDb = -8.0f;  // 1.5k-5.5k vs 120-600 Hz
    };

    static std::vector<float> renderPreampOnly(const std::vector<float>& di, const AmpParams& p, double sr)
    {
        TubeAmpEngine engine;
        engine.prepare(sr);
        engine.setParams(p);
        UserToneControls neutral;
        neutral.cabEnabled = false;
        neutral.gateDb = -90.0f;
        engine.setUserControls(neutral);

        std::vector<float> out(di.size());
        for (size_t i = 0; i < di.size(); ++i)
            out[i] = engine.processPreampAndPoweramp(di[i]);
        return out;
    }

    static std::vector<float> extractMonoSmart(const StereoAudioBuffer& buf)
    {
        if (buf.right.size() != buf.left.size() || buf.right.empty())
            return buf.left;

        double lSq = 0.0, rSq = 0.0;
        const size_t step = std::max<size_t>(1, buf.left.size() / 100000);
        for (size_t i = 0; i < buf.left.size(); i += step)
        {
            lSq += buf.left[i] * buf.left[i];
            rSq += buf.right[i] * buf.right[i];
        }
        if (rSq < lSq * 0.01) return buf.left;
        if (lSq < rSq * 0.01) return buf.right;

        std::vector<float> mono(buf.left.size());
        for (size_t i = 0; i < mono.size(); ++i)
            mono[i] = 0.5f * (buf.left[i] + buf.right[i]);
        return mono;
    }

    static std::vector<float> resampleLinear(const std::vector<float>& in, double srcSr, double dstSr)
    {
        if (in.empty() || srcSr <= 0.0 || dstSr <= 0.0) return in;
        const double ratio = srcSr / dstSr;
        const size_t outLen = static_cast<size_t>(static_cast<double>(in.size()) / ratio);
        std::vector<float> out(outLen);
        for (size_t i = 0; i < outLen; ++i)
        {
            const double pos = i * ratio;
            const size_t idx = static_cast<size_t>(pos);
            const float frac = static_cast<float>(pos - idx);
            const float a = in[std::min(idx, in.size() - 1)];
            const float b = in[std::min(idx + 1, in.size() - 1)];
            out[i] = a + frac * (b - a);
        }
        return out;
    }

    static void applyBandpass(std::vector<float>& x, double sr, double lowHz, double highHz)
    {
        Biquad hp, lp;
        hp.setHighPass(sr, lowHz, 0.7071);
        lp.setLowPass(sr, highHz, 0.7071);
        for (float& s : x)
            s = lp.process(hp.process(s));
    }

    static float computeRms(const std::vector<float>& x)
    {
        if (x.empty()) return 0.0f;
        double sum = 0.0;
        for (float v : x) sum += static_cast<double>(v) * v;
        return static_cast<float>(std::sqrt(sum / static_cast<double>(x.size())));
    }

    static std::vector<float> extractActiveFrames(const std::vector<float>& x, double sr, double maxSeconds)
    {
        const size_t hop = static_cast<size_t>(sr * 0.1);
        const size_t numFrames = x.size() / hop;
        if (numFrames == 0) return x;

        struct FrameInfo { size_t idx; float rms; };
        std::vector<FrameInfo> frames;
        frames.reserve(numFrames);
        for (size_t f = 0; f < numFrames; ++f)
        {
            double s = 0.0;
            const size_t base = f * hop;
            for (size_t i = 0; i < hop; ++i)
                s += x[base + i] * x[base + i];
            frames.push_back({ f, static_cast<float>(std::sqrt(s / static_cast<double>(hop))) });
        }

        std::vector<float> rmsVals;
        rmsVals.reserve(numFrames);
        for (const auto& fi : frames) rmsVals.push_back(fi.rms);
        std::sort(rmsVals.begin(), rmsVals.end());
        const float p75 = rmsVals[static_cast<size_t>(rmsVals.size() * 0.75)];
        const float thr = p75 * 0.45f;

        std::vector<size_t> selected;
        for (const auto& fi : frames)
            if (fi.rms >= thr) selected.push_back(fi.idx);

        if (selected.size() < 5)
        {
            std::sort(frames.begin(), frames.end(), [](const FrameInfo& a, const FrameInfo& b) { return a.rms > b.rms; });
            const size_t take = std::min<size_t>(numFrames, static_cast<size_t>(maxSeconds * 10.0));
            selected.clear();
            for (size_t i = 0; i < take; ++i) selected.push_back(frames[i].idx);
            std::sort(selected.begin(), selected.end());
        }

        const size_t maxFrames = static_cast<size_t>(maxSeconds * 10.0);
        if (selected.size() > maxFrames)
        {
            std::vector<size_t> sub;
            sub.reserve(maxFrames);
            for (size_t i = 0; i < maxFrames; ++i)
                sub.push_back(selected[(i * selected.size()) / maxFrames]);
            selected = std::move(sub);
        }

        std::vector<float> out;
        out.reserve(selected.size() * hop);
        for (size_t f : selected)
        {
            const size_t base = f * hop;
            out.insert(out.end(), x.begin() + static_cast<std::ptrdiff_t>(base),
                       x.begin() + static_cast<std::ptrdiff_t>(base + hop));
        }
        return out;
    }

    static TargetSignature analyzeSignature(const std::vector<float>& x, double sr)
    {
        TargetSignature sig;
        std::vector<float> xb = x;
        applyBandpass(xb, sr, 90.0, 6500.0);

        const float rms = computeRms(xb) + 1e-9f;
        std::vector<float> absVals;
        absVals.reserve(xb.size() / 4 + 1);
        for (size_t i = 0; i < xb.size(); i += 4)
            absVals.push_back(std::abs(xb[i]));
        std::sort(absVals.begin(), absVals.end());
        const float p98 = absVals[static_cast<size_t>(absVals.size() * 0.98)];
        sig.crestDb = 20.0f * std::log10((p98 + 1e-9f) / rms);

        // Zero-Crossing Rate in Hz (strongly correlates with harmonic distortion grit & bite)
        size_t crossings = 0;
        for (size_t i = 1; i < xb.size(); ++i)
        {
            if ((xb[i] >= 0.0f && xb[i - 1] < 0.0f) || (xb[i] < 0.0f && xb[i - 1] >= 0.0f))
                ++crossings;
        }
        sig.zcrHz = static_cast<float>(static_cast<double>(crossings) * sr / (2.0 * static_cast<double>(std::max<size_t>(1, xb.size()))));

        // 20ms envelope coefficient of variation
        const size_t hop = static_cast<size_t>(sr * 0.02);
        const size_t nf = xb.size() / hop;
        if (nf > 4)
        {
            double mean = 0.0;
            std::vector<double> env(nf);
            for (size_t f = 0; f < nf; ++f)
            {
                double s = 0.0;
                for (size_t i = 0; i < hop; ++i) s += xb[f * hop + i] * xb[f * hop + i];
                env[f] = std::sqrt(s / static_cast<double>(hop));
                mean += env[f];
            }
            mean /= static_cast<double>(nf);
            double var = 0.0;
            for (double e : env) var += (e - mean) * (e - mean);
            sig.envCv = static_cast<float>(std::sqrt(var / static_cast<double>(nf)) / (mean + 1e-9));
        }

        const auto spec = computeWelchSpectrumDb(x, 1024);
        auto bandAvg = [&](double f0, double f1) {
            const int b0 = std::max(1, static_cast<int>(f0 * 1024.0 / sr));
            const int b1 = std::min(511, static_cast<int>(f1 * 1024.0 / sr));
            double sum = 0.0;
            for (int b = b0; b <= b1; ++b) sum += spec[b];
            return static_cast<float>(sum / std::max(1, b1 - b0 + 1));
        };
        sig.highMidRatioDb = bandAvg(1500.0, 5500.0) - bandAvg(120.0, 600.0);
        return sig;
    }

    static AmpParams optimizeAmpParamsPreCab(
        const std::vector<float>& diOpt,
        float diNormScale,
        const TargetSignature& target,
        double sr,
        std::function<void(float)> onSubProgress)
    {
        auto evalLoss = [&](const AmpParams& p) -> float {
            std::vector<float> y = renderPreampOnly(diOpt, p, sr);
            const TargetSignature s = analyzeSignature(y, sr);
            const float crestErr = (s.crestDb - target.crestDb);
            const float envErr = (s.envCv - target.envCv) * 7.0f;
            // Pre-cab ZCR is naturally ~1.15x higher than post-cab guitar ZCR
            const float zcrTarget = std::clamp(target.zcrHz * 1.15f, 800.0f, 5200.0f);
            const float zcrErr = (s.zcrHz - zcrTarget) / 450.0f;
            const float harmTarget = target.highMidRatioDb + 5.0f;
            const float harmErr = (s.highMidRatioDb - harmTarget) * 0.25f;

            return crestErr * crestErr * 2.0f + zcrErr * zcrErr * 3.0f + envErr * envErr + harmErr * harmErr;
        };

        const std::array<float, 7> driveGrid = { 1.5f, 5.0f, 12.0f, 24.0f, 42.0f, 68.0f, 105.0f };
        AmpParams best;
        best.preHpfHz = 180.0f;
        best.preMidDb = 6.0f;
        best.preMidHz = 900.0f;
        best.interHpfHz = 130.0f;
        best.asymmetry = 0.24f;
        best.clipHardness = 2.0f;
        best.sag = 0.12f;
        best.interStageLpfHz = 7600.0f;

        float bestLoss = 1e9f;
        for (size_t i = 0; i < driveGrid.size(); ++i)
        {
            AmpParams cand = best;
            cand.drive = driveGrid[i] * diNormScale;
            cand.preHpfHz = (driveGrid[i] > 15.0f) ? 210.0f : 90.0f;
            cand.interHpfHz = (driveGrid[i] > 15.0f) ? 140.0f : 60.0f;
            cand.clipHardness = (driveGrid[i] > 20.0f) ? 2.4f : 1.3f;
            const float loss = evalLoss(cand);
            if (loss < bestLoss)
            {
                bestLoss = loss;
                best = cand;
            }
            if (onSubProgress) onSubProgress(0.35f * static_cast<float>(i + 1) / static_cast<float>(driveGrid.size()));
        }

        struct StepSpec { float* field; float step; float lo; float hi; };
        AmpParams cur = best;
        std::array<StepSpec, 7> specs = {{
            { &cur.drive,           std::max(2.0f, cur.drive * 0.35f), 0.5f * diNormScale, 180.0f * diNormScale },
            { &cur.preHpfHz,        90.0f,  55.0f,  550.0f },
            { &cur.interHpfHz,      60.0f,  45.0f,  300.0f },
            { &cur.preMidDb,        4.0f,  -2.0f,   14.0f  },
            { &cur.clipHardness,    0.8f,   1.0f,   3.8f   },
            { &cur.asymmetry,       0.15f,  0.0f,   0.55f  },
            { &cur.interStageLpfHz, 1800.0f, 3500.0f, 12500.0f }
        }};

        constexpr int kRounds = 2;
        for (int round = 0; round < kRounds; ++round)
        {
            for (size_t p = 0; p < specs.size(); ++p)
            {
                const float orig = *specs[p].field;
                float bestVal = orig;
                for (float dir : { -1.0f, 1.0f })
                {
                    const float trial = std::clamp(orig + dir * specs[p].step, specs[p].lo, specs[p].hi);
                    *specs[p].field = trial;
                    const float loss = evalLoss(cur);
                    if (loss < bestLoss)
                    {
                        bestLoss = loss;
                        bestVal = trial;
                    }
                }
                *specs[p].field = bestVal;
                specs[p].step *= 0.5f;
            }
            if (onSubProgress) onSubProgress(0.35f + 0.65f * static_cast<float>(round + 1) / static_cast<float>(kRounds));
        }
        return cur;
    }

    static AmpParams optimizeAmpParamsPostCab(
        const std::vector<float>& diOpt,
        const AmpParams& initParams,
        const std::array<float, kCabIrLength>& cabIr,
        float diNormScale,
        const TargetSignature& target,
        double sr,
        std::function<void(float)> onSubProgress)
    {
        auto evalPostCabLoss = [&](const AmpParams& p) -> float {
            TubeAmpEngine eng;
            eng.prepare(sr);
            eng.setParams(p);
            eng.setCabIr(cabIr);
            UserToneControls ctrl;
            ctrl.cabEnabled = true;
            ctrl.gateDb = -90.0f;
            eng.setUserControls(ctrl);

            std::vector<float> y(diOpt.size());
            for (size_t i = 0; i < diOpt.size(); ++i)
                y[i] = eng.processSample(diOpt[i]);

            const TargetSignature s = analyzeSignature(y, sr);
            const float crestErr = (s.crestDb - target.crestDb);
            const float zcrErr = (s.zcrHz - target.zcrHz) / 300.0f;
            const float envErr = (s.envCv - target.envCv) * 6.0f;
            return crestErr * crestErr * 2.5f + zcrErr * zcrErr * 4.0f + envErr * envErr;
        };

        AmpParams cur = initParams;
        float bestLoss = evalPostCabLoss(cur);

        struct StepSpec { float* field; float step; float lo; float hi; };
        std::array<StepSpec, 5> specs = {{
            { &cur.drive,           std::max(2.0f, cur.drive * 0.30f), 0.5f * diNormScale, 200.0f * diNormScale },
            { &cur.preHpfHz,        70.0f,  55.0f,  580.0f },
            { &cur.clipHardness,    0.7f,   1.0f,   3.8f   },
            { &cur.preMidDb,        3.5f,  -2.0f,   14.0f  },
            { &cur.sag,             0.14f,  0.0f,   0.50f  }
        }};

        constexpr int kRounds = 2;
        for (int round = 0; round < kRounds; ++round)
        {
            for (size_t p = 0; p < specs.size(); ++p)
            {
                const float orig = *specs[p].field;
                float bestVal = orig;
                for (float dir : { -1.0f, 1.0f })
                {
                    const float trial = std::clamp(orig + dir * specs[p].step, specs[p].lo, specs[p].hi);
                    *specs[p].field = trial;
                    const float loss = evalPostCabLoss(cur);
                    if (loss < bestLoss)
                    {
                        bestLoss = loss;
                        bestVal = trial;
                    }
                }
                *specs[p].field = bestVal;
                specs[p].step *= 0.5f;
            }
            if (onSubProgress) onSubProgress(static_cast<float>(round + 1) / static_cast<float>(kRounds));
        }
        return cur;
    }

    static void fft(std::vector<std::complex<double>>& a, bool inverse)
    {
        const size_t n = a.size();
        for (size_t i = 1, j = 0; i < n; ++i)
        {
            size_t bit = n >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) std::swap(a[i], a[j]);
        }
        for (size_t len = 2; len <= n; len <<= 1)
        {
            const double ang = 2.0 * kPi / static_cast<double>(len) * (inverse ? 1.0 : -1.0);
            const std::complex<double> wlen(std::cos(ang), std::sin(ang));
            for (size_t i = 0; i < n; i += len)
            {
                std::complex<double> w(1.0, 0.0);
                for (size_t j = 0; j < len / 2; ++j)
                {
                    const auto u = a[i + j];
                    const auto v = a[i + j + len / 2] * w;
                    a[i + j] = u + v;
                    a[i + j + len / 2] = u - v;
                    w *= wlen;
                }
            }
        }
        if (inverse)
        {
            for (auto& x : a) x /= static_cast<double>(n);
        }
    }

    static std::vector<double> computeWelchSpectrumDb(const std::vector<float>& x, int fftSize)
    {
        const int half = fftSize / 2 + 1;
        std::vector<double> power(half, 0.0);
        std::vector<double> win(fftSize);
        for (int i = 0; i < fftSize; ++i)
            win[i] = 0.5 * (1.0 - std::cos(2.0 * kPi * i / (fftSize - 1)));

        const int hop = fftSize / 2;
        int count = 0;
        std::vector<std::complex<double>> buf(fftSize);
        for (size_t start = 0; start + fftSize <= x.size(); start += hop)
        {
            for (int i = 0; i < fftSize; ++i)
                buf[i] = { static_cast<double>(x[start + i]) * win[i], 0.0 };
            fft(buf, false);
            for (int k = 0; k < half; ++k)
                power[k] += std::norm(buf[k]);
            ++count;
        }
        if (count == 0) count = 1;
        std::vector<double> db(half);
        for (int k = 0; k < half; ++k)
            db[k] = 10.0 * std::log10(power[k] / static_cast<double>(count) + 1e-12);
        return db;
    }

    // High-resolution 1/12-octave smoothing + 1024-tap Minimum-Phase Cepstral FIR solver
    static std::array<float, kCabIrLength> solveMinimumPhaseCabIr(
        const std::vector<double>& specAmpDb,
        const std::vector<double>& specTgtDb,
        double sr,
        int fftSize)
    {
        const int half = fftSize / 2 + 1;
        std::vector<double> diffDb(half, 0.0);
        for (int k = 0; k < half; ++k)
            diffDb[k] = specTgtDb[k] - specAmpDb[k];

        // 1/12-octave psychoacoustic smoothing (preserves V30 cabinet resonances & mic notches!)
        std::vector<double> smoothDb(half, 0.0);
        const double fracOct = std::pow(2.0, 1.0 / 24.0); // +/- 1/24 oct = 1/12 oct window
        for (int k = 1; k < half; ++k)
        {
            const int kLo = std::max(1, static_cast<int>(std::floor(k / fracOct)));
            const int kHi = std::min(half - 1, static_cast<int>(std::ceil(k * fracOct)));
            double sum = 0.0;
            for (int j = kLo; j <= kHi; ++j) sum += diffDb[j];
            smoothDb[k] = sum / static_cast<double>(kHi - kLo + 1);
        }
        smoothDb[0] = smoothDb[1];

        const int bLo = std::max(1, static_cast<int>(200.0 * fftSize / sr));
        const int bHi = std::min(half - 1, static_cast<int>(4000.0 * fftSize / sr));
        double midMean = 0.0;
        for (int k = bLo; k <= bHi; ++k) midMean += smoothDb[k];
        midMean /= std::max(1, bHi - bLo + 1);

        std::vector<double> logMag(fftSize, 0.0);
        for (int k = 0; k < half; ++k)
        {
            const double freq = static_cast<double>(k) * sr / static_cast<double>(fftSize);
            double gDb = std::clamp(smoothDb[k] - midMean, -32.0, 26.0);

            if (freq < 60.0)
            {
                const double t = std::max(0.0, freq / 60.0);
                gDb -= 28.0 * (1.0 - t) * (1.0 - t);
            }
            if (freq > 9500.0)
            {
                const double oct = std::log2(freq / 9500.0);
                gDb -= 30.0 * oct;
            }
            gDb = std::clamp(gDb, -64.0, 26.0);
            const double lnMag = gDb * (std::log(10.0) / 20.0);
            logMag[k] = lnMag;
            if (k > 0 && k < fftSize / 2)
                logMag[fftSize - k] = lnMag;
        }

        std::vector<std::complex<double>> cep(fftSize);
        for (int i = 0; i < fftSize; ++i) cep[i] = { logMag[i], 0.0 };
        fft(cep, true);

        for (int i = 1; i < fftSize / 2; ++i) cep[i] *= 2.0;
        for (int i = fftSize / 2 + 1; i < fftSize; ++i) cep[i] = { 0.0, 0.0 };

        fft(cep, false);
        for (int i = 0; i < fftSize; ++i) cep[i] = std::exp(cep[i]);
        fft(cep, true);

        std::array<float, kCabIrLength> ir {};
        double energy = 0.0;
        for (int i = 0; i < kCabIrLength; ++i)
        {
            double w = 1.0;
            if (i >= kCabIrLength - 96)
            {
                const double t = static_cast<double>(i - (kCabIrLength - 96)) / 96.0;
                w = 0.5 * (1.0 + std::cos(kPi * t));
            }
            const double v = cep[i].real() * w;
            ir[i] = static_cast<float>(v);
            energy += v * v;
        }

        const float norm = (energy > 1e-12) ? static_cast<float>(1.0 / std::sqrt(energy)) : 1.0f;
        for (float& v : ir) v *= norm;
        return ir;
    }

    static float computeSpectralMatchScore(
        const std::vector<double>& specA,
        const std::vector<double>& specB,
        double sr,
        int fftSize)
    {
        const int bLo = std::max(1, static_cast<int>(85.0 * fftSize / sr));
        const int bHi = std::min(fftSize / 2, static_cast<int>(7500.0 * fftSize / sr));
        double meanA = 0.0, meanB = 0.0;
        int n = 0;
        for (int k = bLo; k <= bHi; ++k) { meanA += specA[k]; meanB += specB[k]; ++n; }
        meanA /= std::max(1, n);
        meanB /= std::max(1, n);

        double mae = 0.0;
        for (int k = bLo; k <= bHi; ++k)
            mae += std::abs((specA[k] - meanA) - (specB[k] - meanB));
        mae /= std::max(1, n);

        return static_cast<float>(std::clamp(100.0 * std::exp(-mae / 12.0), 0.0, 99.9));
    }

    static void fillDisplaySpectrum(
        const std::vector<double>& specDb,
        double sr,
        int fftSize,
        std::array<float, kSpectrumDisplayBins>& out)
    {
        const double fMin = 60.0;
        const double fMax = 10000.0;
        double peak = -120.0;
        for (int i = 0; i < kSpectrumDisplayBins; ++i)
        {
            const double frac = static_cast<double>(i) / static_cast<double>(kSpectrumDisplayBins - 1);
            const double freq = fMin * std::pow(fMax / fMin, frac);
            const int bin = std::clamp(static_cast<int>(std::round(freq * fftSize / sr)), 1, fftSize / 2);
            out[i] = static_cast<float>(specDb[bin]);
            if (out[i] > peak) peak = out[i];
        }
        for (float& v : out) v = std::clamp(v - static_cast<float>(peak), -55.0f, 3.0f);
    }
};

} // namespace tubforge
