#include "RoomIR.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_dsp/juce_dsp.h>
#include <BinaryData.h>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>

namespace tubforge::reverb
{
namespace
{
constexpr int kBands = 7;
constexpr float kBandHz[kBands] = { 125.0f, 250.0f, 500.0f, 1000.0f, 2000.0f, 4000.0f, 8000.0f };
constexpr double kPi = 3.14159265358979323846;
const char* const kResource[kNumTypes] = { "room", "studio", "hall", "arena" };

// a per-octave value at any frequency: flat outside 125 Hz .. 8 kHz, linear in log frequency between the bands
float atFreq(const std::array<float, kBands>& v, float f)
{
    if (f <= kBandHz[0]) return v[0];
    if (f >= kBandHz[kBands - 1]) return v[kBands - 1];
    const float o = std::log2(f / kBandHz[0]);
    const int i = juce::jlimit(0, kBands - 2, static_cast<int>(o));
    const float t = o - static_cast<float>(i);
    return v[static_cast<size_t>(i)] + t * (v[static_cast<size_t>(i + 1)] - v[static_cast<size_t>(i)]);
}

int nextPow2(int n) { int p = 1; while (p < n) p <<= 1; return p; }
int log2i(int n) { int o = 0; while ((1 << o) < n) ++o; return o; }

std::unique_ptr<Recording> load(int type)
{
    const juce::String base = kResource[type];
    int flacSize = 0, jsonSize = 0;
    const char* flac = BinaryData::getNamedResource((base + "_flac").toRawUTF8(), flacSize);
    const char* json = BinaryData::getNamedResource((base + "_json").toRawUTF8(), jsonSize);
    if (flac == nullptr || json == nullptr) return nullptr;
    juce::FlacAudioFormat fmt;
    std::unique_ptr<juce::AudioFormatReader> reader(
        fmt.createReaderFor(new juce::MemoryInputStream(flac, static_cast<size_t>(flacSize), false), true));
    if (reader == nullptr || reader->lengthInSamples <= 0) return nullptr;
    auto r = std::make_unique<Recording>();
    const int n = static_cast<int>(reader->lengthInSamples);
    r->ir.setSize(2, n);
    reader->read(&r->ir, 0, n, 0, true, true);
    if (reader->numChannels < 2) r->ir.copyFrom(1, 0, r->ir, 0, 0, n);
    r->sampleRate = reader->sampleRate;
    const auto meta = juce::JSON::parse(juce::String::fromUTF8(json, jsonSize));
    if (auto* rt = meta["rt60"].getArray(); rt != nullptr && rt->size() == kBands)
        for (int b = 0; b < kBands; ++b) r->rt60[static_cast<size_t>(b)] = static_cast<float>(static_cast<double>((*rt)[b]));
    else
        return nullptr;
    r->earlyMs = static_cast<float>(static_cast<double>(meta.getProperty("earlyMs", 80.0)));
    // stored flattened (Tools/prepare_reverb_ir.py): the decay is multiplied back in, in float
    if (const double flatRt = meta.getProperty("flatRt", 0.0); flatRt > 0.0)
        for (int c = 0; c < 2; ++c)
        {
            float* d = r->ir.getWritePointer(c);
            const double k = -3.0 / (flatRt * r->sampleRate);
            for (int i = 0; i < n; ++i) d[i] *= static_cast<float>(std::pow(10.0, k * i));
        }
    r->place = meta.getProperty("place", juce::String()).toString();
    r->credit = meta.getProperty("credit", juce::String()).toString();
    return r;
}

// resamples x by ratio (output samples per input sample) with a Kaiser-windowed sinc: band-limited to the lower of
// the two rates, so a shrunk room does not alias.  Ratio > 1 also slows the room down (Size), < 1 speeds it up.
std::vector<float> resample(const float* x, int n, double ratio)
{
    const double fc = std::min(1.0, ratio) * 0.96;          // cutoff, relative to the input's Nyquist
    const int half = static_cast<int>(std::ceil(28.0 / fc)); // kernel half-width, input samples
    constexpr int kRes = 256;                                // table steps per input sample
    const double beta = 9.0;
    auto bessel0 = [](double v) { double s = 1.0, t = 1.0; for (int k = 1; k < 40; ++k) { t *= (v / 2.0) / k; s += t * t; } return s; };
    const double i0b = bessel0(beta);
    std::vector<float> table(static_cast<size_t>(half * kRes + 2));
    for (size_t i = 0; i < table.size(); ++i)
    {
        const double u = static_cast<double>(i) / kRes;              // distance in input samples
        const double a = u / half;
        const double w = a >= 1.0 ? 0.0 : bessel0(beta * std::sqrt(1.0 - a * a)) / i0b;
        const double sx = fc * u;
        const double s = sx == 0.0 ? 1.0 : std::sin(kPi * sx) / (kPi * sx);
        table[i] = static_cast<float>(fc * s * w);
    }
    const int m = static_cast<int>(std::floor(n * ratio));
    std::vector<float> y(static_cast<size_t>(std::max(0, m)));
    for (int j = 0; j < m; ++j)
    {
        const double p = j / ratio;
        const int c = static_cast<int>(std::floor(p));
        double acc = 0.0;
        for (int i = std::max(0, c - half + 1); i <= std::min(n - 1, c + half); ++i)
        {
            const double u = std::abs(p - i) * kRes;
            const int k = static_cast<int>(u);
            if (k + 1 >= static_cast<int>(table.size())) continue;
            const float fr = static_cast<float>(u - k);
            acc += x[i] * (table[static_cast<size_t>(k)] + fr * (table[static_cast<size_t>(k + 1)] - table[static_cast<size_t>(k)]));
        }
        y[static_cast<size_t>(j)] = static_cast<float>(acc);
    }
    return y;
}

// the recording at this rate and size, kept for the next call: turning any other knob does not resample again
// the decay curve per octave, which Decay, High and Bass decay scale: the energy decay curve (Schroeder's backward
// integral) of the left and right summed, in dB under its start, every kEdcStep samples
constexpr int kEdcBands = 9;
constexpr float kEdcHz[kEdcBands] = { 63.0f, 125.0f, 250.0f, 500.0f, 1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f };
constexpr int kEdcStep = 64;

struct Stretched
{
    int type = -1; float size = -1.0f; double fs = 0.0;
    std::vector<float> ch[2];
    std::array<float, kBands> rt {};    // its RT60 per band after the stretch
    float earlyMs = 0.0f;
    std::vector<float> edcDb[kEdcBands];
    int edcBands = 0;                   // the bands under 0.42 fs
};

void decayCurves(Stretched& s)
{
    const int n = static_cast<int>(s.ch[0].size());
    s.edcBands = 0;
    for (int b = 0; b < kEdcBands; ++b)
    {
        if (kEdcHz[b] * 1.41f > static_cast<float>(s.fs * 0.45)) break;
        auto co = juce::dsp::IIR::Coefficients<float>::makeBandPass(s.fs, kEdcHz[b], 1.4142f);
        juce::dsp::IIR::Filter<float> f1(co), f2(co);
        std::vector<double> e(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i)
        {
            const double y = f2.processSample(f1.processSample(s.ch[0][static_cast<size_t>(i)] + s.ch[1][static_cast<size_t>(i)]));
            e[static_cast<size_t>(i)] = y * y;
        }
        // what would follow the end, had the recording gone on at this band's decay (so the curve does not plunge there)
        const int last = std::min(n, static_cast<int>(0.1 * s.fs));
        double tailE = 0.0;
        for (int i = n - last; i < n; ++i) tailE += e[static_cast<size_t>(i)];
        tailE /= std::max(1, last);
        const float rtB = atFreq(s.rt, kEdcHz[b]);
        double acc = tailE * rtB * s.fs / (6.0 * std::log(10.0));
        auto& out = s.edcDb[b];
        out.assign(static_cast<size_t>(n / kEdcStep + 2), 0.0f);
        for (int i = n - 1; i >= 0; --i)
        {
            acc += e[static_cast<size_t>(i)];
            if (i % kEdcStep == 0) out[static_cast<size_t>(i / kEdcStep)] = static_cast<float>(10.0 * std::log10(acc + 1e-300));
        }
        out.back() = out[out.size() - 2];
        const float top = out[0];
        for (auto& v : out) v -= top;
        ++s.edcBands;
    }
}

std::mutex cacheMutex;
Stretched cache;

bool stretched(const Recording& rec, int type, float size, double fs, Stretched& out, const std::function<bool()>& stop)
{
    {
        std::lock_guard<std::mutex> l(cacheMutex);
        if (cache.type == type && cache.size == size && cache.fs == fs) { out = cache; return true; }
    }
    const double k = std::pow(2.0, static_cast<double>(juce::jlimit(0.0f, 1.0f, size)) - 0.5);   // time stretch 0.71 .. 1.41
    const double ratio = fs / rec.sampleRate * k;
    Stretched s; s.type = type; s.size = size; s.fs = fs;
    for (int c = 0; c < 2; ++c)
    {
        if (stop && stop()) return false;
        s.ch[c] = resample(rec.ir.getReadPointer(c), rec.ir.getNumSamples(), ratio);
    }
    // stretched by k: what rang at f now rings k times longer at f / k
    for (int b = 0; b < kBands; ++b)
        s.rt[static_cast<size_t>(b)] = static_cast<float>(k) * atFreq(rec.rt60, kBandHz[b] * static_cast<float>(k));
    s.earlyMs = rec.earlyMs * static_cast<float>(k);
    if (stop && stop()) return false;
    decayCurves(s);
    {
        std::lock_guard<std::mutex> l(cacheMutex);
        cache = s;
    }
    out = std::move(s);
    return true;
}

float decayAt(const Settings& s, const std::array<float, kBands>& rt, float f)
{
    float t = atFreq(rt, f) * juce::jlimit(0.25f, 2.0f, s.decay);
    if (f > 1000.0f) t *= std::pow(juce::jlimit(0.5f, 1.5f, s.highDecay), std::min(1.0f, std::log2(f / 1000.0f) / 3.0f));
    if (f < 500.0f)  t *= std::pow(juce::jlimit(0.5f, 2.0f, s.bassDecay), std::min(1.0f, std::log2(500.0f / std::max(f, 1.0f)) / 2.0f));
    // at most twice the recording at any frequency: its stored tail reaches that far (3.6 RT60), no further
    return juce::jlimit(0.05f, 2.0f * atFreq(rt, f), t);
}
} // namespace

const Recording* recording(int type)
{
    static std::once_flag once;
    static std::unique_ptr<Recording> recs[kNumTypes];
    std::call_once(once, [] { for (int t = 0; t < kNumTypes; ++t) recs[t] = load(t); });
    return (type >= 0 && type < kNumTypes) ? recs[type].get() : nullptr;
}

ImpulseResponse makeImpulseResponse(const Settings& s, double fs, const std::function<bool()>& shouldStop)
{
    ImpulseResponse out;
    auto stop = [&] { return shouldStop && shouldStop(); };
    const auto* rec = recording(s.type);
    if (rec == nullptr || fs <= 0.0) return out;
    Stretched st;
    if (!stretched(*rec, s.type, s.size, fs, st, shouldStop)) return out;
    const int srcLen = static_cast<int>(st.ch[0].size());
    const float fsF = static_cast<float>(fs);

    // ---- how long it has to be: until the slowest frequency has fallen by 72 dB.  Under a guitar, the reverb more
    // than about 70 dB down is not heard; 105 dB (1.75 RT60) made the convolution 45 % longer for nothing
    float tMax = 0.0f;
    std::array<float, kBands> target {};
    for (int b = 0; b < kBands; ++b)
    {
        target[static_cast<size_t>(b)] = decayAt(s, st.rt, kBandHz[b]);
        tMax = std::max(tMax, target[static_cast<size_t>(b)]);
    }
    const int len = std::min(srcLen, static_cast<int>(tMax * 1.2f * fsF) + 1);

    // ---- the decay, per frequency: short-time spectrum (sqrt-Hann in and out, 75 % overlap).  Each bin's level is
    // moved along the room's own decay curve: at a point where the recording has fallen by D dB, it is set to have
    // fallen by D * (recorded RT / wanted RT).  So every part of the decay (the first, faster slope of a hall and
    // its slower late one alike) runs that much faster or slower, and 100 % leaves the recording untouched.
    const int N = nextPow2(static_cast<int>(2048.0 * fs / 48000.0));
    const int hop = N / 4;
    juce::dsp::FFT fft(log2i(N));
    // JUCE's inverse may or may not divide by N, depending on the FFT engine: measured on a round trip
    float roundTrip = 1.0f;
    {
        std::vector<float> probe(static_cast<size_t>(2 * N), 0.0f);
        probe[1] = 1.0f;
        fft.performRealOnlyForwardTransform(probe.data(), true);
        fft.performRealOnlyInverseTransform(probe.data());
        roundTrip = 1.0f / probe[1];
    }
    std::vector<float> win(static_cast<size_t>(N));
    for (int i = 0; i < N; ++i) win[static_cast<size_t>(i)] = static_cast<float>(std::sqrt(0.5 - 0.5 * std::cos(2.0 * kPi * i / N)));
    const int bins = N / 2 + 1;
    std::vector<float> scale(static_cast<size_t>(bins));    // recorded RT / wanted RT, minus 1
    std::vector<int> band(static_cast<size_t>(bins));       // the decay curves around this bin, and the mix of the two
    std::vector<float> mixUp(static_cast<size_t>(bins));
    bool untouched = true;
    for (int k = 0; k < bins; ++k)
    {
        const float f = std::max(1.0f, static_cast<float>(k) * fsF / static_cast<float>(N));
        scale[static_cast<size_t>(k)] = atFreq(st.rt, f) / decayAt(s, st.rt, f) - 1.0f;
        untouched = untouched && std::abs(scale[static_cast<size_t>(k)]) < 1e-6f;
        const float o = juce::jlimit(0.0f, static_cast<float>(std::max(0, st.edcBands - 1)), std::log2(f / kEdcHz[0]));
        const int i = std::min(static_cast<int>(o), std::max(0, st.edcBands - 2));
        band[static_cast<size_t>(k)] = i;
        mixUp[static_cast<size_t>(k)] = st.edcBands > 1 ? juce::jlimit(0.0f, 1.0f, o - static_cast<float>(i)) : 0.0f;
    }
    juce::AudioBuffer<float> shaped(2, len);
    shaped.clear();
    std::vector<float> frame(static_cast<size_t>(2 * N));
    std::vector<float> gain(static_cast<size_t>(bins));
    for (int start = -N + hop; start < len; start += hop)
    {
        if (stop()) return out;
        const int centre = juce::jlimit(0, srcLen - 1, start + N / 2);
        const size_t edcAt = static_cast<size_t>(centre / kEdcStep);
        for (int k = 0; k < bins; ++k)
        {
            const int i = band[static_cast<size_t>(k)];
            const float m = mixUp[static_cast<size_t>(k)];
            float d = st.edcDb[i][edcAt];
            if (m > 0.0f) d += m * (st.edcDb[i + 1][edcAt] - d);
            gain[static_cast<size_t>(k)] = untouched ? 1.0f : std::pow(10.0f, d * scale[static_cast<size_t>(k)] / 20.0f);
        }
        for (int c = 0; c < 2; ++c)
        {
            std::fill(frame.begin(), frame.end(), 0.0f);
            for (int i = 0; i < N; ++i)
            {
                const int at = start + i;
                if (at >= 0 && at < srcLen) frame[static_cast<size_t>(i)] = st.ch[c][static_cast<size_t>(at)] * win[static_cast<size_t>(i)];
            }
            fft.performRealOnlyForwardTransform(frame.data(), true);
            for (int k = 0; k < bins; ++k)
            {
                frame[static_cast<size_t>(2 * k)] *= gain[static_cast<size_t>(k)];
                frame[static_cast<size_t>(2 * k + 1)] *= gain[static_cast<size_t>(k)];
            }
            fft.performRealOnlyInverseTransform(frame.data());
            float* d = shaped.getWritePointer(c);
            for (int i = 0; i < N; ++i)
            {
                const int at = start + i;
                if (at >= 0 && at < len) d[at] += frame[static_cast<size_t>(i)] * win[static_cast<size_t>(i)] * 0.5f * roundTrip;  // Hann at 75 % sums to 2
            }
        }
    }

    // ---- early reflections against the rest (a cosine crossover from the room's early time to 1.5 times it),
    // then the pre-delay
    const float earlyGain = juce::Decibels::decibelsToGain(juce::jlimit(-24.0f, 12.0f, s.earlyDb));
    const int e0 = static_cast<int>(st.earlyMs * 0.001f * fsF), e1 = std::max(e0 + 1, static_cast<int>(st.earlyMs * 0.0015f * fsF));
    const int pre = static_cast<int>(juce::jlimit(0.0f, 500.0f, s.preDelayMs) * 0.001f * fsF);
    const int total = pre + len;
    out.buffer.setSize(2, total);
    out.buffer.clear();
    for (int c = 0; c < 2; ++c)
    {
        const float* src = shaped.getReadPointer(c);
        float* d = out.buffer.getWritePointer(c) + pre;
        for (int i = 0; i < len; ++i)
        {
            float g = 1.0f;
            if (i < e0) g = earlyGain;
            else if (i < e1) g = earlyGain + (1.0f - earlyGain) * (0.5f - 0.5f * std::cos(static_cast<float>(kPi) * static_cast<float>(i - e0) / static_cast<float>(e1 - e0)));
            d[i] = src[i] * g;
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

    // ---- level: the same loudness for every room and setting (energy 0.5 per channel: a sustained note's reverb
    // 3 dB under it), and a short fade at the very end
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
    out.decayPerBand = target;
    out.sampleRate = fs;
    return out;
}
} // namespace tubforge::reverb
