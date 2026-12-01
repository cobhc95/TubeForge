#pragma once

#include <juce_dsp/juce_dsp.h>
#include <cmath>
#include <memory>
#include <vector>

namespace tubforge
{

// Pitch of a window of the clean DI, for the tuner.  Runs on the window's timer, never on the audio thread.
// McLeod's normalised square difference (autocorrelation by FFT) on the signal lowpassed at 2.5 kHz and taken down
// to about 11-12 kHz.  The lowest note it can find is 2 / window: 40 ms -> 50 Hz (guitar), 120 ms -> 17 Hz (bass).
class PitchDetector
{
public:
    struct Result { float hz = 0.0f; float clarity = 0.0f; float levelDb = -120.0f; };

    Result detect(const float* x, int n, double sr)
    {
        Result res;
        if (n < 64 || sr < 8000.0) return res;
        const int dec = std::max(1, static_cast<int>(sr / 11000.0));
        const double srd = sr / dec;

        // lowpass (two Butterworth sections at 2.5 kHz), then keep every dec-th sample
        const double w = 2.0 * juce::MathConstants<double>::pi * 2500.0 / sr;
        const double cw = std::cos(w), al = std::sin(w) / (2.0 * 0.7071067811865476), a0 = 1.0 + al;
        const double b0 = (1.0 - cw) * 0.5 / a0, b1 = (1.0 - cw) / a0, a1 = -2.0 * cw / a0, a2 = (1.0 - al) / a0;
        double s1[2] = { 0, 0 }, s2[2] = { 0, 0 };
        buf_.clear();
        for (int i = 0; i < n; ++i)
        {
            double v = x[i];
            for (double* s : { s1, s2 })
            {
                const double y = b0 * v + s[0];
                s[0] = b1 * v - a1 * y + s[1];
                s[1] = b0 * v - a2 * y;
                v = y;
            }
            if (i % dec == 0) buf_.push_back(static_cast<float>(v));
        }
        const int m = static_cast<int>(buf_.size());
        double mean = 0; for (float v : buf_) mean += v; mean /= m;
        double e = 0; for (auto& v : buf_) { v -= static_cast<float>(mean); e += double(v) * v; }
        res.levelDb = static_cast<float>(10.0 * std::log10(e / m + 1e-20));
        if (e <= 1e-14) return res;

        // autocorrelation r[t] by FFT
        int order = 1; while ((1 << order) < 2 * m) ++order;
        if (fft_ == nullptr || fftOrder_ != order) { fft_ = std::make_unique<juce::dsp::FFT>(order); fftOrder_ = order; }
        const int N = 1 << order;
        work_.assign(static_cast<size_t>(2 * N), 0.0f);
        std::copy(buf_.begin(), buf_.end(), work_.begin());
        fft_->performRealOnlyForwardTransform(work_.data());
        for (int k = 0; k < N; ++k)
        {
            const float re = work_[2 * k], im = work_[2 * k + 1];
            work_[2 * k] = re * re + im * im; work_[2 * k + 1] = 0.0f;
        }
        fft_->performRealOnlyInverseTransform(work_.data());
        const double scale = e / std::max(1e-30, double(work_[0]));        // work_[t] = r[t] up to a constant: fix it by r[0] = e

        // NSDF: 2 r[t] / (sum x[j]^2 + x[j+t]^2)
        const int tMax = m / 2, tMin = std::max(2, static_cast<int>(srd / 1400.0));
        nsdf_.assign(static_cast<size_t>(tMax + 1), 0.0f);
        double msum = 2.0 * e;
        for (int t = 0; t <= tMax; ++t)
        {
            if (t > 0) msum -= double(buf_[t - 1]) * buf_[t - 1] + double(buf_[m - t]) * buf_[m - t];
            nsdf_[t] = msum > 1e-20 ? static_cast<float>(2.0 * work_[t] * scale / msum) : 0.0f;
        }

        // the highest peak of each positive lobe after the first zero crossing; the first one within 90% of the best
        int t = 1;
        while (t < tMax && nsdf_[t] > 0.0f) ++t;
        std::vector<int> peaks;
        float best = 0.0f;
        while (t < tMax)
        {
            while (t < tMax && nsdf_[t] <= 0.0f) ++t;
            int pk = -1;
            while (t < tMax && nsdf_[t] > 0.0f) { if (t >= tMin && (pk < 0 || nsdf_[t] > nsdf_[pk])) pk = t; ++t; }
            if (pk > 0 && pk < tMax) { peaks.push_back(pk); best = std::max(best, nsdf_[pk]); }
        }
        for (int pk : peaks)
            if (nsdf_[pk] >= 0.9f * best)
            {
                if (pk > (tMax * 19) / 20) break;          // a note too low for this window: nothing rather than a wrong note
                const float l = nsdf_[pk - 1], c = nsdf_[pk], r = nsdf_[pk + 1];
                const float den = l - 2.0f * c + r;
                const float d = std::abs(den) > 1e-9f ? 0.5f * (l - r) / den : 0.0f;
                res.hz = static_cast<float>(srd / (pk + juce::jlimit(-0.5f, 0.5f, d)));
                res.clarity = c;
                break;
            }
        return res;
    }

private:
    std::unique_ptr<juce::dsp::FFT> fft_;
    int fftOrder_ = 0;
    std::vector<float> buf_, work_, nsdf_;
};

} // namespace tubforge
