#pragma once

// The matched cabinet is stored at the sample rate of the capture (44.1 kHz).  A filter stored as taps only means what
// it should at that rate: played at 48 kHz every frequency of the cabinet moves up by 8.8 % (about 1.5 semitones).
// convertCabToRate() rebuilds the cabinet for the host's rate: the same loudness at every frequency, and - because the
// stored cabinet is minimum phase, so its phase follows from its loudness curve - the same phase.
// Checked in bench/cab_rate_check.py: within 0.01 dB of the stored cabinet at 48, 88.2 and 96 kHz.
// Not for the audio thread (four 65536-point FFTs).

#include "AmpProfile.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace tubforge
{

constexpr int kMaxCabRun = 9216;     // 2048 taps at 44.1 kHz stretched to 192 kHz, multiple of 32

inline void cabFft(std::vector<std::complex<double>>& a, bool inverse)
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
        const double ang = 2.0 * 3.14159265358979323846 / static_cast<double>(len) * (inverse ? 1.0 : -1.0);
        const std::complex<double> wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len)
        {
            std::complex<double> w(1.0, 0.0);
            for (size_t k = 0; k < len / 2; ++k)
            {
                const std::complex<double> u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
    if (inverse)
        for (auto& v : a) v /= static_cast<double>(n);
}

inline std::vector<float> convertCabToRate(const float* ir, int n, double fs1, double fs2)
{
    int L = static_cast<int>(std::ceil(static_cast<double>(n) * fs2 / fs1));
    L = std::clamp((L + 31) / 32 * 32, 32, kMaxCabRun);
    const size_t N = 1u << 16;
    const size_t H = N / 2;
    std::vector<std::complex<double>> a(N, std::complex<double>(0.0, 0.0));
    for (int i = 0; i < n && static_cast<size_t>(i) < N; ++i) a[static_cast<size_t>(i)] = static_cast<double>(ir[i]);
    cabFft(a, false);
    std::vector<double> lm1(H + 1);
    for (size_t k = 0; k <= H; ++k) lm1[k] = std::log(std::abs(a[k]) + 1e-9);

    // loudness curve read off at the host rate's frequencies; above the stored band the last value is held
    const double top = std::min(fs1, fs2) * 0.5 * 0.97;
    for (size_t k = 0; k <= H; ++k)
    {
        const double f = std::min(static_cast<double>(k) * fs2 / static_cast<double>(N), top);
        const double pos = f * static_cast<double>(N) / fs1;
        const size_t i0 = std::min(static_cast<size_t>(pos), H);
        const size_t i1 = std::min(i0 + 1, H);
        const double fr = pos - static_cast<double>(i0);
        a[k] = std::complex<double>(lm1[i0] * (1.0 - fr) + lm1[i1] * fr, 0.0);
    }
    for (size_t k = 1; k < H; ++k) a[N - k] = a[k];

    // minimum phase from the loudness curve (real cepstrum, folded)
    cabFft(a, true);
    for (size_t k = 1; k < H; ++k) a[k] = std::complex<double>(2.0 * a[k].real(), 0.0);
    a[0] = std::complex<double>(a[0].real(), 0.0);
    a[H] = std::complex<double>(a[H].real(), 0.0);
    for (size_t k = H + 1; k < N; ++k) a[k] = std::complex<double>(0.0, 0.0);
    cabFft(a, false);
    for (auto& v : a) v = std::exp(v);
    cabFft(a, true);

    std::vector<float> out(static_cast<size_t>(L));
    for (int m = 0; m < L; ++m) out[static_cast<size_t>(m)] = static_cast<float>(a[static_cast<size_t>(m)].real());
    return out;
}

// Fills profile.cabHost with the cabinet for the host's rate (empty when the host runs at the capture's own rate).
inline void fitCabToRate(AmpCaptureProfile& p, double hostSr)
{
    const double own = p.cabRate > 8000 ? p.cabRate : (p.sampleRate > 8000.0) ? p.sampleRate : 44100.0;
    p.cabHostSr = hostSr;
    p.baseHost.clear();
    if (p.hasBaseCab && std::abs(hostSr-own)>=0.5)
        p.baseHost=convertCabToRate(p.baseCab.data(), kCabIrLength, own, hostSr);
    if (std::abs(hostSr - own) < 0.5)
        p.cabHost.clear();
    else
        p.cabHost = convertCabToRate(p.cabIr.data(), kCabIrLength, own, hostSr);
}

} // namespace tubforge
