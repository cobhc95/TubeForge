#include "RoomIR.h"
#include <juce_dsp/juce_dsp.h>
#include <cmath>
#include <map>
#include <random>

namespace tubforge::reverb
{
namespace
{
constexpr int kBands = 7;
constexpr float kBandHz[kBands] = { 125.0f, 250.0f, 500.0f, 1000.0f, 2000.0f, 4000.0f, 8000.0f };
// air absorption: intensity attenuation coefficient m (1/m), 20 C and 50 % humidity
constexpr float kAirM[kBands] = { 0.0001f, 0.0003f, 0.0006f, 0.0012f, 0.0026f, 0.0074f, 0.0220f };
constexpr float kC = 343.0f;
constexpr float kPi = 3.14159265358979f;

struct Model
{
    float dims[3];              // width (x), length (y), height (z) in metres at size 0.5
    float alpha[kBands];        // average absorption of the surfaces, per octave
    float scatter;              // share of a higher-order reflection that is scattered (diffuse)
    float sourceToMic;          // metres, at size 0.5
    float micSpacing;           // metres between the two microphones
    int maxOrder;               // image-source order
    float earlyMaxMs;           // how long the computed early reflections go on
};

const Model kModels[kNumTypes] = {
    // Room: a furnished room of a house
    { { 5.2f, 4.1f, 2.7f },     { 0.20f, 0.22f, 0.24f, 0.26f, 0.29f, 0.33f, 0.40f }, 0.45f,  2.0f, 0.17f, 9,  140.0f },
    // Studio: a live tracking room, wood and diffusers, the highs kept under control
    { { 8.5f, 6.2f, 3.6f },     { 0.28f, 0.30f, 0.33f, 0.36f, 0.42f, 0.50f, 0.58f }, 0.65f,  2.8f, 0.17f, 8,  160.0f },
    // Hall: a concert hall, plaster and wood
    { { 38.0f, 25.0f, 16.0f },  { 0.13f, 0.12f, 0.13f, 0.15f, 0.18f, 0.23f, 0.32f }, 0.70f, 14.0f, 0.55f, 5,  320.0f },
    // Stadium: an open concrete bowl, long slap echoes over a big wash
    { { 210.0f, 160.0f, 45.0f },{ 0.10f, 0.10f, 0.11f, 0.13f, 0.17f, 0.26f, 0.42f }, 0.30f, 45.0f, 1.00f, 3, 1300.0f },
};

// a per-octave value at any frequency: flat outside 125 Hz .. 8 kHz, linear in log frequency between the bands
float atFreq(const float* v, float f)
{
    if (f <= kBandHz[0]) return v[0];
    if (f >= kBandHz[kBands - 1]) return v[kBands - 1];
    const float o = std::log2(f / kBandHz[0]);          // octaves above 125 Hz: band index
    const int i = juce::jlimit(0, kBands - 2, static_cast<int>(o));
    const float t = o - static_cast<float>(i);
    return v[i] + t * (v[i + 1] - v[i]);
}

int nextPow2(int n) { int p = 1; while (p < n) p <<= 1; return p; }
int log2i(int n) { int o = 0; while ((1 << o) < n) ++o; return o; }

using Cpx = juce::dsp::Complex<float>;

// JUCE's inverse transform: measured once whether it divides by N, so the code below is right either way
float inverseScale(juce::dsp::FFT& fft)
{
    const int n = fft.getSize();
    std::vector<Cpx> in(static_cast<size_t>(n), Cpx(1.0f, 0.0f)), out(static_cast<size_t>(n));
    fft.perform(in.data(), out.data(), true);
    return 1.0f / out[0].real();                       // a flat spectrum is an impulse of height 1 after a scaled inverse
}

// minimum-phase FIR (length n) with the given magnitude at bin k (0..n/2), by the folded real cepstrum
std::vector<float> minimumPhase(const std::vector<float>& mag, int n)
{
    juce::dsp::FFT fft(log2i(n));
    const float inv = inverseScale(fft);
    std::vector<Cpx> a(static_cast<size_t>(n)), b(static_cast<size_t>(n));
    for (int k = 0; k < n; ++k)
    {
        const int kk = k <= n / 2 ? k : n - k;
        a[static_cast<size_t>(k)] = Cpx(std::log(std::max(mag[static_cast<size_t>(kk)], 1e-6f)), 0.0f);
    }
    fft.perform(a.data(), b.data(), true);                               // real cepstrum
    for (auto& v : b) v *= inv;
    for (int i = 1; i < n / 2; ++i) b[static_cast<size_t>(i)] *= 2.0f;  // fold the anticausal part onto the causal one
    for (int i = n / 2 + 1; i < n; ++i) b[static_cast<size_t>(i)] = Cpx(0.0f, 0.0f);
    fft.perform(b.data(), a.data(), false);
    for (auto& v : a) v = std::exp(v);
    fft.perform(a.data(), b.data(), true);
    std::vector<float> h(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) h[static_cast<size_t>(i)] = b[static_cast<size_t>(i)].real() * inv;
    return h;
}

// y += x convolved with h (FFT)
void convolveAdd(const std::vector<float>& x, const std::vector<float>& h, std::vector<float>& y)
{
    const int n = nextPow2(static_cast<int>(x.size() + h.size()));
    juce::dsp::FFT fft(log2i(n));
    const float inv = inverseScale(fft);
    std::vector<Cpx> a(static_cast<size_t>(n)), b(static_cast<size_t>(n)), fa(static_cast<size_t>(n)), fb(static_cast<size_t>(n));
    for (size_t i = 0; i < x.size(); ++i) a[i] = Cpx(x[i], 0.0f);
    for (size_t i = 0; i < h.size(); ++i) b[i] = Cpx(h[i], 0.0f);
    fft.perform(a.data(), fa.data(), false);
    fft.perform(b.data(), fb.data(), false);
    for (int i = 0; i < n; ++i) fa[static_cast<size_t>(i)] *= fb[static_cast<size_t>(i)];
    fft.perform(fa.data(), a.data(), true);
    const size_t m = std::min(y.size(), static_cast<size_t>(n));
    for (size_t i = 0; i < m; ++i) y[i] += a[i].real() * inv;
}

// adds a tap at a fractional position (Lanczos, 8 points)
void addTap(std::vector<float>& v, double pos, float amp)
{
    const int i0 = static_cast<int>(std::floor(pos));
    const double fr = pos - i0;
    for (int k = -3; k <= 4; ++k)
    {
        const int idx = i0 + k;
        if (idx < 0 || idx >= static_cast<int>(v.size())) continue;
        const double x = static_cast<double>(k) - fr;
        double w = 1.0;
        if (std::abs(x) > 1e-9)
        {
            const double px = juce::MathConstants<double>::pi * x;
            w = (std::sin(px) / px) * (std::sin(px / 4.0) / (px / 4.0));
        }
        v[static_cast<size_t>(idx)] += amp * static_cast<float>(w);
    }
}
} // namespace

ImpulseResponse makeImpulseResponse(const Settings& sIn, double fs, const std::function<bool()>& shouldStop)
{
    ImpulseResponse out;
    auto stop = [&] { return shouldStop && shouldStop(); };
    Settings s = sIn;
    s.type = juce::jlimit(0, kNumTypes - 1, s.type);
    const Model& m = kModels[s.type];
    const float fsF = static_cast<float>(fs);

    // ---- the room at this size
    const float scale = 0.55f + 0.9f * juce::jlimit(0.0f, 1.0f, s.size);
    const float L[3] = { m.dims[0] * scale, m.dims[1] * scale, m.dims[2] * scale };
    const float V = L[0] * L[1] * L[2];
    const float S = 2.0f * (L[0] * L[1] + L[0] * L[2] + L[1] * L[2]);

    // decay per band: the room's own (Sabine with air), scaled so 1 kHz is the Decay setting, then damping and bass
    float rt[kBands], alphaEff[kBands], area[kBands];
    float rtNat[kBands];
    for (int b = 0; b < kBands; ++b) rtNat[b] = 0.161f * V / (S * m.alpha[b] + 4.0f * kAirM[b] * V);
    const float decay = juce::jlimit(0.1f, 20.0f, s.decayS);
    for (int b = 0; b < kBands; ++b)
    {
        float r = rtNat[b] * decay / rtNat[3];
        const float octAbove1k = std::log2(kBandHz[b] / 1000.0f);
        if (octAbove1k > 0.0f) r *= std::pow(2.0f, -juce::jlimit(0.0f, 1.0f, s.damping) * 1.3f * octAbove1k);
        const float bass = juce::jlimit(0.5f, 2.0f, s.bassDecay);
        if (b == 0) r *= bass;
        if (b == 1) r *= std::sqrt(bass);
        rt[b] = juce::jlimit(0.05f, 25.0f, r);
        // the absorption that gives this decay (used for the reflections too, so both parts tell the same room)
        alphaEff[b] = juce::jlimit(0.005f, 0.95f, (0.161f * V / rt[b] - 4.0f * kAirM[b] * V) / S);
        area[b] = S * alphaEff[b] + 4.0f * kAirM[b] * V;          // equivalent absorption area, m2
        out.decayPerBand[static_cast<size_t>(b)] = rt[b];
    }
    float rtMax = 0.0f;
    for (float r : rt) rtMax = std::max(rtMax, r);

    // ---- source, microphones
    const float src[3] = { L[0] * 0.57f, L[1] * 0.22f, std::min(1.3f, L[2] * 0.5f) };
    const float dist = std::min(m.sourceToMic * scale, L[1] * 0.62f);
    const float mic[3] = { L[0] * 0.46f, src[1] + dist, std::min(1.6f, L[2] * 0.6f) };
    const float half = m.micSpacing * 0.5f;
    // facing the source (-y); the left microphone sits at +x and aims 55 degrees to the left, the right one mirrored
    const float sa = std::sin(55.0f * kPi / 180.0f), ca = std::cos(55.0f * kPi / 180.0f);
    const float micPos[2][3] = { { mic[0] + half, mic[1], mic[2] }, { mic[0] - half, mic[1], mic[2] } };
    const float aim[2][3] = { { sa, -ca, 0.0f }, { -sa, -ca, 0.0f } };
    float direct[2];
    for (int c = 0; c < 2; ++c)
        direct[c] = std::sqrt(juce::square(src[0] - micPos[c][0]) + juce::square(src[1] - micPos[c][1]) + juce::square(src[2] - micPos[c][2]));

    // ---- early reflections, grouped by bounce count and distance (each group shares one wall-and-air filter)
    const int earlyLen = static_cast<int>(m.earlyMaxMs * 0.001f * fsF) + 64;
    struct Group { std::vector<float> train[2]; float dist = 0.0f; int hits = 0; };
    std::map<int, Group> groups;
    const float bucketEdge[3] = { 25.0f, 80.0f, 200.0f };
    const float bucketRep[4] = { 12.0f, 50.0f, 140.0f, 320.0f };
    std::mt19937 rng(static_cast<unsigned>(1234 + s.type * 7));
    std::uniform_real_distribution<float> uni(-1.0f, 1.0f);
    float firstArrival = 1e9f;

    auto image = [](int i, float len, float p) { return static_cast<float>(i) * len + ((i % 2 == 0) ? p : len - p); };
    const int N = m.maxOrder;
    for (int i = -N; i <= N; ++i)
        for (int j = -(N - std::abs(i)); j <= N - std::abs(i); ++j)
            for (int k = -(N - std::abs(i) - std::abs(j)); k <= N - std::abs(i) - std::abs(j); ++k)
            {
                const int hits = std::abs(i) + std::abs(j) + std::abs(k);
                if (hits == 0) continue;                                   // the direct sound is the dry signal
                const float p[3] = { image(i, L[0], src[0]), image(j, L[1], src[1]), image(k, L[2], src[2]) };
                // scattering: higher orders lose part of their energy into a few smeared taps
                const float sc = m.scatter * std::min(1.0f, static_cast<float>(hits - 1) / 3.0f);
                float jit[4];
                for (auto& v : jit) v = uni(rng);
                for (int c = 0; c < 2; ++c)
                {
                    const float v[3] = { p[0] - micPos[c][0], p[1] - micPos[c][1], p[2] - micPos[c][2] };
                    const float d = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                    const float t = (d - direct[c]) / kC * fsF;              // samples after the direct sound
                    if (t < 0.0f || t >= static_cast<float>(earlyLen - 8)) continue;
                    firstArrival = std::min(firstArrival, t);
                    const float cosA = (v[0] * aim[c][0] + v[1] * aim[c][1] + v[2] * aim[c][2]) / d;
                    const float amp = (0.5f + 0.5f * cosA) / d;                // cardioid, 1/r
                    int bucket = 0;
                    while (bucket < 3 && d > bucketEdge[bucket]) ++bucket;
                    auto& g = groups[hits * 4 + bucket];
                    if (g.train[0].empty())
                    {
                        g.train[0].assign(static_cast<size_t>(earlyLen), 0.0f);
                        g.train[1].assign(static_cast<size_t>(earlyLen), 0.0f);
                        g.dist = bucketRep[bucket]; g.hits = hits;
                    }
                    addTap(g.train[c], t, amp * std::sqrt(1.0f - sc));
                    if (sc > 0.0f)
                    {
                        const float spreadMs = (0.4f + 0.35f * static_cast<float>(hits)) * scale;
                        for (int q = 0; q < 4; ++q)
                        {
                            const float tq = t + jit[q] * spreadMs * 0.001f * fsF * (c == 0 ? 1.0f : 0.83f);
                            if (tq >= 0.0f && tq < static_cast<float>(earlyLen - 8))
                                addTap(g.train[c], tq, amp * std::sqrt(sc * 0.25f));
                        }
                    }
                }
            }
    if (stop()) return out;
    if (firstArrival > 1e8f) firstArrival = 0.002f * fsF;

    std::vector<float> early[2] = { std::vector<float>(static_cast<size_t>(earlyLen), 0.0f), std::vector<float>(static_cast<size_t>(earlyLen), 0.0f) };
    const int firN = 4096;
    for (auto& [key, g] : groups)
    {
        juce::ignoreUnused(key);
        if (stop()) return out;
        std::vector<float> mag(static_cast<size_t>(firN / 2 + 1));
        for (int b = 0; b <= firN / 2; ++b)
        {
            const float f = std::max(20.0f, static_cast<float>(b) * fsF / static_cast<float>(firN));
            const float alpha = atFreq(alphaEff, f);
            const float air = atFreq(kAirM, f);
            mag[static_cast<size_t>(b)] = std::pow(std::sqrt(1.0f - alpha), static_cast<float>(g.hits)) * std::exp(-0.5f * air * g.dist);
        }
        const auto h = minimumPhase(mag, firN);
        for (int c = 0; c < 2; ++c) convolveAdd(g.train[c], h, early[c]);
    }

    // ---- late reverberation
    // where it takes over: about the room's mixing time, after the first reflections
    const float tMixS = juce::jlimit(0.02f, 0.25f, 2.0f * std::sqrt(V) * 0.001f);
    const float t0 = firstArrival / fsF, t1 = std::max(t0 + 0.01f, tMixS);
    const int tailLen = static_cast<int>((t1 + rtMax * 1.15f) * fsF);
    const int lenNoPre = std::min(std::max(earlyLen, tailLen), static_cast<int>(14.0 * fs));

    // per band: the diffuse energy left after t1 (16 pi / A, relative to a direct sound at 1 m, as the reflections are),
    // as the variance a white noise needs to carry it with this band's decay; a cardioid hears 1/3 of a diffuse field
    float var[kBands];
    for (int b = 0; b < kBands; ++b)
    {
        const float e = 16.0f * kPi / area[b] * std::exp(-13.8f * t1 / rt[b]) / 3.0f;
        var[b] = e * 13.8f / (fsF * rt[b]);
    }
    const int fftN = 2048, hop = fftN / 4;
    juce::dsp::FFT fft(log2i(fftN));
    std::vector<float> win(static_cast<size_t>(fftN));
    for (int i = 0; i < fftN; ++i) win[static_cast<size_t>(i)] = 0.5f - 0.5f * std::cos(2.0f * kPi * static_cast<float>(i) / static_cast<float>(fftN));
    std::normal_distribution<float> gauss(0.0f, std::sqrt(0.5f));
    std::mt19937 nrng(static_cast<unsigned>(98765 + s.type));
    std::vector<float> tail[2] = { std::vector<float>(static_cast<size_t>(lenNoPre + fftN), 0.0f), std::vector<float>(static_cast<size_t>(lenNoPre + fftN), 0.0f) };

    // per bin: gain at t1 (before calibration), decay, and how alike the two microphones are
    const int bins = fftN / 2 + 1;
    std::vector<float> gain(static_cast<size_t>(bins)), rtBin(static_cast<size_t>(bins)), cohA(static_cast<size_t>(bins)), cohB(static_cast<size_t>(bins));
    float logRt[kBands], vv[kBands];
    for (int b = 0; b < kBands; ++b) { logRt[b] = std::log(rt[b]); vv[b] = var[b]; }
    for (int k = 0; k < bins; ++k)
    {
        const float f = std::max(1.0f, static_cast<float>(k) * fsF / static_cast<float>(fftN));
        gain[static_cast<size_t>(k)] = std::sqrt(std::max(0.0f, atFreq(vv, f)));
        rtBin[static_cast<size_t>(k)] = std::exp(atFreq(logRt, f));
        const float x = 2.0f * kPi * f * m.micSpacing / kC;
        const float coh = juce::jlimit(0.0f, 1.0f, x < 1e-4f ? 1.0f : std::abs(std::sin(x) / x));
        cohA[static_cast<size_t>(k)] = std::sqrt(coh);
        cohB[static_cast<size_t>(k)] = std::sqrt(1.0f - coh);
    }

    // the synthesis: random spectra, each bin fading with its own decay, overlap-added with a Hann window
    std::vector<Cpx> spec(static_cast<size_t>(fftN)), time(static_cast<size_t>(fftN));
    auto synthFrame = [&](int start, float tc, int c, const Cpx* common, const Cpx* own, std::vector<float>& dst, float calib) {
        for (int k = 0; k < bins; ++k)
        {
            const size_t kk = static_cast<size_t>(k);
            const float env = gain[kk] * std::exp(-6.91f * (tc - t1) / rtBin[kk]) * calib;
            Cpx v = (common[kk] * cohA[kk] + own[kk] * cohB[kk]) * env;
            if (k == 0 || k == fftN / 2) v = Cpx(v.real(), 0.0f);
            spec[kk] = v;
            if (k > 0 && k < fftN / 2) spec[static_cast<size_t>(fftN - k)] = std::conj(v);
        }
        fft.perform(spec.data(), time.data(), true);
        juce::ignoreUnused(c);
        for (int i = 0; i < fftN; ++i)
        {
            const int idx = start + i;
            if (idx >= 0 && idx < static_cast<int>(dst.size())) dst[static_cast<size_t>(idx)] += time[static_cast<size_t>(i)].real() * win[static_cast<size_t>(i)];
        }
    };

    // calibration: the variance this synthesis gives for a unit gain and no decay
    float calib = 1.0f;
    {
        std::vector<float> probe(static_cast<size_t>(fftN * 12), 0.0f);
        std::vector<Cpx> cm(static_cast<size_t>(bins)), ow(static_cast<size_t>(bins));
        auto savedGain = gain; auto savedRt = rtBin;
        std::fill(gain.begin(), gain.end(), 1.0f);
        std::fill(rtBin.begin(), rtBin.end(), 1e9f);
        for (int fr = 0; fr < 44; ++fr)
        {
            for (int k = 0; k < bins; ++k) { cm[static_cast<size_t>(k)] = Cpx(gauss(nrng), gauss(nrng)); ow[static_cast<size_t>(k)] = Cpx(gauss(nrng), gauss(nrng)); }
            synthFrame(fr * hop - fftN, t1, 0, cm.data(), ow.data(), probe, 1.0f);
        }
        double acc = 0.0; int cnt = 0;
        for (int i = fftN * 3; i < fftN * 8; ++i) { acc += static_cast<double>(probe[static_cast<size_t>(i)]) * probe[static_cast<size_t>(i)]; ++cnt; }
        const double v0 = acc / std::max(1, cnt);
        calib = v0 > 0.0 ? static_cast<float>(1.0 / std::sqrt(v0)) : 1.0f;
        gain = savedGain; rtBin = savedRt;
    }

    {
        std::vector<Cpx> cm(static_cast<size_t>(bins)), ow(static_cast<size_t>(bins));
        const int frames = tailLen / hop + 4;
        for (int fr = 0; fr < frames; ++fr)
        {
            if ((fr & 63) == 0 && stop()) return out;
            const int start = fr * hop - fftN / 2;
            const float tc = static_cast<float>(start + fftN / 2) / fsF;
            for (int k = 0; k < bins; ++k) cm[static_cast<size_t>(k)] = Cpx(gauss(nrng), gauss(nrng));
            for (int c = 0; c < 2; ++c)
            {
                for (int k = 0; k < bins; ++k) ow[static_cast<size_t>(k)] = Cpx(gauss(nrng), gauss(nrng));
                synthFrame(start, tc, c, cm.data(), ow.data(), tail[c], calib);
            }
        }
    }

    // ---- assemble: early reflections, the late part fading in from the first reflection to t1, the pre-delay
    const int pre = static_cast<int>(juce::jlimit(0.0f, 500.0f, s.preDelayMs) * 0.001f * fsF);
    const int total = pre + lenNoPre;
    out.buffer.setSize(2, total);
    out.buffer.clear();
    const float earlyGain = juce::Decibels::decibelsToGain(juce::jlimit(-40.0f, 12.0f, s.earlyDb));
    const int r0 = static_cast<int>(t0 * fsF), r1 = static_cast<int>(t1 * fsF);
    for (int c = 0; c < 2; ++c)
    {
        float* d = out.buffer.getWritePointer(c) + pre;
        for (int i = 0; i < lenNoPre; ++i)
        {
            float ramp = 1.0f;
            if (i <= r0) ramp = 0.0f;
            else if (i < r1) ramp = 0.5f - 0.5f * std::cos(kPi * static_cast<float>(i - r0) / static_cast<float>(r1 - r0));
            float v = ramp * tail[c][static_cast<size_t>(i)];
            if (i < earlyLen)
            {
                // the computed reflections fade out over their last quarter, into the late part
                const float fadeStart = static_cast<float>(earlyLen) * 0.75f;
                const float ef = i < fadeStart ? 1.0f : 0.5f + 0.5f * std::cos(kPi * (static_cast<float>(i) - fadeStart) / (static_cast<float>(earlyLen) - fadeStart));
                v += earlyGain * ef * early[c][static_cast<size_t>(i)];
            }
            d[i] = v;
        }
    }
    if (stop()) return out;

    // ---- the reverb's own low and high cut, stereo width
    {
        const float lc = juce::jlimit(20.0f, 2000.0f, s.lowCutHz);
        const float hc = juce::jlimit(1000.0f, static_cast<float>(fs * 0.45), s.highCutHz);
        for (int c = 0; c < 2; ++c)
        {
            juce::dsp::IIR::Filter<float> hp1(juce::dsp::IIR::Coefficients<float>::makeHighPass(fs, lc, 0.7071f));
            juce::dsp::IIR::Filter<float> lp1(juce::dsp::IIR::Coefficients<float>::makeLowPass(fs, hc, 0.7071f));
            float* d = out.buffer.getWritePointer(c);
            for (int i = 0; i < total; ++i) d[i] = lp1.processSample(hp1.processSample(d[i]));
        }
        const float w = juce::jlimit(0.0f, 1.0f, s.width);
        float* l = out.buffer.getWritePointer(0);
        float* r = out.buffer.getWritePointer(1);
        for (int i = 0; i < total; ++i)
        {
            const float mid = 0.5f * (l[i] + r[i]), side = 0.5f * (l[i] - r[i]) * w;
            l[i] = mid + side; r[i] = mid - side;
        }
    }

    // ---- level: the same loudness for every room (energy 0.5 per channel: a sustained note's reverb 3 dB under it),
    // and a short fade at the very end
    {
        double e = 0.0;
        for (int c = 0; c < 2; ++c)
        {
            const float* d = out.buffer.getReadPointer(c);
            for (int i = 0; i < total; ++i) e += static_cast<double>(d[i]) * d[i];
        }
        e *= 0.5;
        if (e > 1e-20)
            out.buffer.applyGain(static_cast<float>(std::sqrt(0.5 / e)));
        const int fade = std::min(total / 4, static_cast<int>(0.05 * fs));
        for (int c = 0; c < 2; ++c)
            out.buffer.applyGainRamp(c, total - fade, fade, 1.0f, 0.0f);
    }

    // ---- energy every 10 ms, for the display
    {
        const int step = std::max(1, static_cast<int>(0.01 * fs));
        float peak = -200.0f;
        for (int pos = 0; pos < total; pos += step)
        {
            double acc = 0.0;
            const int n = std::min(step, total - pos);
            for (int c = 0; c < 2; ++c)
            {
                const float* d = out.buffer.getReadPointer(c) + pos;
                for (int i = 0; i < n; ++i) acc += static_cast<double>(d[i]) * d[i];
            }
            const float db = static_cast<float>(10.0 * std::log10(acc / (2.0 * n) + 1e-30));
            out.envelopeDb.push_back(db);
            peak = std::max(peak, db);
        }
        for (auto& v : out.envelopeDb) v = std::max(-90.0f, v - peak);
    }
    out.sampleRate = fs;
    return out;
}
} // namespace tubforge::reverb
