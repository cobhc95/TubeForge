// TubForgeBench --gate-test <di.wav> <preset.tubforge>
// Measures the Smart Gate on a real DI with hum and hiss added:
//   - off = bit-exact,  open (playing) = bit-exact,
//   - how much the noise goes down in the gaps (on the DI, and after the amp),
//   - the tone: per-octave level of the output against the clean DI, while playing and while notes die away.
#include "PluginProcessor.h"
#include "gate/SmartGate.h"
#include "tuner/TunerStrip.h"
#include <juce_dsp/juce_dsp.h>
#include <random>

namespace
{
constexpr int kOrder = 12, kN = 1 << kOrder, kHop = kN / 2;
const double kOct[] = { 63, 125, 250, 500, 1000, 2000, 4000, 8000 };
constexpr int kNumOct = 8;

double rmsDb(const float* x, int n)
{
    double s = 0; for (int i = 0; i < n; ++i) s += double(x[i]) * x[i];
    return 10.0 * std::log10(s / std::max(1, n) + 1e-20);
}

// per-octave power of y, summed over the frames whose clean-DI level is in [lo, hi) dBFS
struct OctaveSum { std::array<double, kNumOct> p {}; int frames = 0; };

OctaveSum octaves(const std::vector<float>& y, const std::vector<float>& clean, double sr, double lo, double hi)
{
    juce::dsp::FFT fft(kOrder);
    juce::dsp::WindowingFunction<float> win(kN, juce::dsp::WindowingFunction<float>::hann, false);
    std::vector<float> buf(2 * kN);
    OctaveSum out;
    for (size_t s = 0; s + kN <= y.size(); s += kHop)
    {
        const double lv = rmsDb(clean.data() + s, kN);
        if (lv < lo || lv >= hi) continue;
        std::fill(buf.begin(), buf.end(), 0.0f);
        std::copy(y.begin() + (long) s, y.begin() + (long) s + kN, buf.begin());
        win.multiplyWithWindowingTable(buf.data(), kN);
        fft.performFrequencyOnlyForwardTransform(buf.data());
        for (int b = 1; b < kN / 2; ++b)
        {
            const double f = b * sr / kN;
            for (int o = 0; o < kNumOct; ++o)
                if (f >= kOct[o] / std::sqrt(2.0) && f < kOct[o] * std::sqrt(2.0)) out.p[o] += double(buf[b]) * buf[b];
        }
        ++out.frames;
    }
    return out;
}

void printDiff(const char* label, const OctaveSum& a, const OctaveSum& ref)
{
    std::printf("  %-34s", label);
    double worst = 0;
    for (int o = 0; o < kNumOct; ++o)
    {
        const double d = 10.0 * std::log10((a.p[o] + 1e-20) / (ref.p[o] + 1e-20));
        worst = std::max(worst, std::abs(d));
        std::printf(" %+6.2f", d);
    }
    std::printf("   | worst %.2f dB  (%d frames)\n", worst, ref.frames);
}

std::vector<float> runGate(const std::vector<float>& x, double sr, tubforge::SmartGate::Params prm, tubforge::SmartGate* keep = nullptr)
{
    tubforge::SmartGate local;
    tubforge::SmartGate& g = keep ? *keep : local;
    g.prepare(sr);
    g.setParams(prm);
    std::vector<float> y(x);
    float* ch[1] = { y.data() };
    for (size_t pos = 0; pos < y.size(); pos += 512)
    {
        float* c[1] = { ch[0] + pos };
        g.process(c, 1, (int) std::min<size_t>(512, y.size() - pos));
    }
    return y;
}

std::vector<float> runRig(const std::vector<float>& x, double sr, const juce::File& preset, bool gateOn)
{
    TubForgeAudioProcessor p;
    p.setPlayConfigDetails(2, 2, sr, 512);
    p.loadProfileFromFile(preset);
    p.prepareToPlay(sr, 512);
    p.apvts.getParameter("sgOn")->setValueNotifyingHost(gateOn ? 1.0f : 0.0f);
    std::vector<float> y(x.size(), 0.0f);
    juce::AudioBuffer<float> io(2, 512); juce::MidiBuffer midi;
    for (size_t pos = 0; pos + 512 <= x.size(); pos += 512)
    {
        io.clear();
        std::copy(x.begin() + (long) pos, x.begin() + (long) pos + 512, io.getWritePointer(0));
        p.processBlock(io, midi);
        std::copy(io.getReadPointer(0), io.getReadPointer(0) + 512, y.begin() + (long) pos);
    }
    p.releaseResources();
    return y;
}

double gapLevel(const std::vector<float>& y, const std::vector<float>& clean, int skip)
{
    // gaps: 50 ms frames where the clean DI is under -75 dBFS (silence; the DI's own noise is about -92) (after the first `skip` samples: the gate is learning)
    double s = 0; long n = 0; const int fr = 2205;
    for (size_t i = (size_t) skip; i + fr <= y.size(); i += fr)
        if (rmsDb(clean.data() + i, fr) < -75.0)
            for (int k = 0; k < fr; ++k) { s += double(y[i + k]) * y[i + k]; ++n; }
    return 10.0 * std::log10(s / std::max(1L, n) + 1e-20);
}
}

int runGateTest(int argc, char** argv)
{
    if (argc < 4) { std::cout << "usage: --gate-test <di.wav> <preset.tubforge>\n"; return 1; }
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(juce::File(juce::String(argv[2]))));
    if (r == nullptr) return 1;
    const double sr = r->sampleRate;
    const int n = (int) std::min<juce::int64>(r->lengthInSamples, (juce::int64) (sr * 60));
    juce::AudioBuffer<float> b(1, n); r->read(&b, 0, n, 0, true, false);
    std::vector<float> clean(b.getReadPointer(0), b.getReadPointer(0) + n);

    // the DI's own noise: the quietest 5% of 50 ms frames
    {
        std::vector<double> lv;
        for (int i = 0; i + 2205 <= n; i += 2205) lv.push_back(rmsDb(clean.data() + i, 2205));
        std::sort(lv.begin(), lv.end());
        std::printf("DI: %.1f s at %.0f Hz, own noise about %.1f dBFS, median frame %.1f dBFS\n", n / sr, sr, lv[lv.size() / 20], lv[lv.size() / 2]);
    }

    // hum (50 Hz and harmonics, -66 dBFS) + hiss (-72 dBFS), the kind a single-coil DI picks up
    std::vector<float> noise(n);
    std::mt19937 rng(7); std::normal_distribution<float> nd(0.0f, 1.0f);
    const float hissRms = std::pow(10.0f, -72.0f / 20.0f), humAmp = std::pow(10.0f, -66.0f / 20.0f) * std::sqrt(2.0f);
    for (int i = 0; i < n; ++i)
    {
        double h = 0; for (int k = 1; k <= 7; ++k) h += std::sin(2.0 * juce::MathConstants<double>::pi * 50.0 * k * i / sr) / (k * k);
        noise[i] = hissRms * nd(rng) + humAmp * float(h) * 0.7f;
    }
    std::vector<float> noisy(n);
    for (int i = 0; i < n; ++i) noisy[i] = clean[i] + noise[i];
    std::printf("added noise: %.1f dBFS (hum + hiss)\n\n", rmsDb(noise.data(), n));

    tubforge::SmartGate::Params def; def.on = true;
    const int skip = (int) (sr * 5);

    // 0. noise floor found vs the noise that was added
    {
        tubforge::SmartGate a, b;
        auto off = def; off.on = false;
        runGate(noisy, sr, def, &a);
        runGate(noise, sr, off, &b);
        std::printf("0. per band: noise found / noise added (fast level) / threshold / gain at the end\n");
        for (int k = 0; k < 4; ++k)
            std::printf("   %-20s %7.1f  %7.1f  %7.1f  %7.1f\n", tubforge::SmartGate::bandName(k), a.meters.noiseDb[k].load(),
                        b.meters.levelDb[k].load(), a.meters.thresholdDb[k].load(), a.meters.gainDb[k].load());
        tubforge::SmartGate c;
        auto yn = runGate(noise, sr, def, &c);
        for (int k = 0; k < 4; ++k)
            std::printf("   noise only, %-20s level %6.1f noise %6.1f thr %6.1f gain %6.1f tone %5.1f\n", tubforge::SmartGate::bandName(k), c.meters.levelDb[k].load(),
                        c.meters.noiseDb[k].load(), c.meters.thresholdDb[k].load(), c.meters.gainDb[k].load(), c.meters.toneDb[k].load());
        std::printf("   noise alone through the gate (after 10 s): %.1f dBFS in, %.1f dBFS out\n",
                    rmsDb(noise.data() + (int) (sr * 10), n - (int) (sr * 10)), rmsDb(yn.data() + (int) (sr * 10), n - (int) (sr * 10)));
        // Learn: 3 s of noise alone with Learn pressed, then the DI; auto noise off
        {
            tubforge::SmartGate L; L.prepare(sr);
            auto pl = def; pl.autoNoise = false; L.setParams(pl);
            std::vector<float> x(noise.begin(), noise.begin() + (int) (sr * 3));
            x.insert(x.end(), noisy.begin(), noisy.end());
            L.startLearning();
            float* c1[1] = { x.data() };
            for (size_t pos = 0; pos < x.size(); pos += 512) { float* cc[1] = { c1[0] + pos }; L.process(cc, 1, (int) std::min<size_t>(512, x.size() - pos)); }
            const auto lv = L.getLearned();
            std::printf("   learned (3 s of noise, Learn pressed): %.1f %.1f %.1f %.1f dB, learning done: %s\n", lv[0], lv[1], lv[2], lv[3],
                        L.hasLearned() && !L.isLearning() ? "yes" : "NO");
        }
        // lengths of the silent gaps in the DI
        int runs[5] = {}, cur = 0; const int fr = 441;     // 10 ms frames
        for (int i = 0; i + fr <= n; i += fr)
        {
            if (rmsDb(clean.data() + i, fr) < -75.0) ++cur;
            else { if (cur > 0) ++runs[cur < 5 ? 0 : cur < 10 ? 1 : cur < 20 ? 2 : cur < 50 ? 3 : 4]; cur = 0; }
        }
        std::printf("   silent gaps in the DI: %d under 50 ms, %d 50-100 ms, %d 100-200 ms, %d 200-500 ms, %d longer\n", runs[0], runs[1], runs[2], runs[3], runs[4]);
    }

    // 1. off = bit exact
    { auto p = def; p.on = false; auto y = runGate(noisy, sr, p);
      std::printf("1. gate off: %s\n", y == noisy ? "output = input, bit for bit" : "OUTPUT DIFFERS"); }

    // 2. defaults
    auto y = runGate(noisy, sr, def);
    long same = 0, loud = 0;
    for (int i = skip; i + 2205 <= n; i += 2205)
        if (rmsDb(clean.data() + i, 2205) > -30.0)
            for (int k = 0; k < 2205; ++k) { ++loud; same += (y[i + k] == noisy[i + k]); }
    std::printf("2. playing (clean DI above -30 dBFS): %.1f%% of samples come out exactly as they went in\n", 100.0 * same / std::max(1L, loud));
    std::printf("3. noise in the gaps on the DI: %.1f dBFS in, %.1f dBFS out  (%.1f dB less)\n",
                gapLevel(noisy, clean, skip), gapLevel(y, clean, skip), gapLevel(noisy, clean, skip) - gapLevel(y, clean, skip));

    // 4. tone: output against the clean DI, per octave (63 Hz .. 8 kHz)
    std::printf("\n4. tone, output minus clean DI, dB per octave:   63    125    250    500     1k     2k     4k     8k\n");
    struct Case { const char* name; float even; bool tone; };
    const Case cases[] = { { "defaults (even 50%, tone match)", 0.5f, true }, { "tone match off", 0.5f, false },
                           { "evenness 0%, tone match", 0.0f, true }, { "evenness 0%, tone match off", 0.0f, false },
                           { "evenness 100%", 1.0f, true } };
    std::vector<float> cleanS(clean.begin() + skip, clean.end()), noisyS(noisy.begin() + skip, noisy.end());
    for (const char* zone : { "playing (> -30 dBFS)", "notes dying away (-55..-30)" })
    {
        const bool play = zone[0] == 'p';
        const double lo = play ? -30.0 : -55.0, hi = play ? 100.0 : -30.0;
        const auto ref = octaves(cleanS, cleanS, sr, lo, hi);
        std::printf(" %s\n", zone);
        printDiff("no gate (DI + noise)", octaves(noisyS, cleanS, sr, lo, hi), ref);
        for (const auto& c : cases)
        {
            auto p = def; p.evenness = c.even; p.toneMatch = c.tone;
            auto yy = runGate(noisy, sr, p);
            std::vector<float> yS(yy.begin() + skip, yy.end());
            printDiff(c.name, octaves(yS, cleanS, sr, lo, hi), ref);
        }
    }

    // 5. after the amp
    const juce::File preset { juce::String { argv[3] } };
    auto rigOff = runRig(noisy, sr, preset, false), rigOn = runRig(noisy, sr, preset, true), rigClean = runRig(clean, sr, preset, false);
    std::printf("\n5. after the amp (%s):\n", preset.getFileNameWithoutExtension().toRawUTF8());
    std::printf("   noise in the gaps: %.1f dBFS without the Smart Gate, %.1f dBFS with it  (%.1f dB less; clean DI gives %.1f)\n",
                gapLevel(rigOff, clean, skip), gapLevel(rigOn, clean, skip), gapLevel(rigOff, clean, skip) - gapLevel(rigOn, clean, skip),
                gapLevel(rigClean, clean, skip));
    std::vector<float> rcS(rigClean.begin() + skip, rigClean.end()), roS(rigOff.begin() + skip, rigOff.end()), rnS(rigOn.begin() + skip, rigOn.end());
    std::printf("   tone after the amp, minus the amp on the clean DI:  63    125    250    500     1k     2k     4k     8k\n");
    for (const char* zone : { "playing", "dying away" })
    {
        const bool play = zone[0] == 'p';
        const double lo = play ? -30.0 : -55.0, hi = play ? 100.0 : -30.0;
        const auto ref = octaves(rcS, cleanS, sr, lo, hi);
        std::printf("   %s\n", zone);
        printDiff("without Smart Gate", octaves(roS, cleanS, sr, lo, hi), ref);
        printDiff("with Smart Gate", octaves(rnS, cleanS, sr, lo, hi), ref);
    }

    // 6. CPU
    {
        auto t0 = juce::Time::getHighResolutionTicks();
        for (int k = 0; k < 5; ++k) runGate(noisy, sr, def);
        const double secs = juce::Time::highResolutionTicksToSeconds(juce::Time::getHighResolutionTicks() - t0);
        std::printf("\n6. CPU: %.2f%% of one core (mono)\n", 100.0 * secs / (5.0 * n / sr));
    }
    return 0;
}

juce::AudioProcessor* createTubeForgeGateProcessor();

// TubForgeBench --snap-gate <preset.tubforge> <di.wav> <outdir>: pictures of TubeForge's Gate tab and of the TubeForge Gate
// plugin, each after 9 s of the DI with hum and hiss added has gone through
int runSnapGate(int argc, char** argv)
{
    if (argc < 5) return 1;
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(juce::File(juce::String(argv[3]))));
    if (r == nullptr) return 1;
    const double sr = r->sampleRate;
    // stop 150 ms into the first silent gap of 200 ms or more after 6 s (or at 8.6 s): the bands are closing there
    int n = (int) (sr * 8.62);
    {
        const int all = (int) std::min<juce::int64>(r->lengthInSamples, (juce::int64) (sr * 60));
        juce::AudioBuffer<float> c(1, all); r->read(&c, 0, all, 0, true, false);
        const int fr = (int) (sr * 0.01); int run = 0;
        const bool inGap = argc > 5;
        for (int i = (int) (sr * 6); inGap && i + fr <= all; i += fr)
        {
            if (rmsDb(c.getReadPointer(0) + i, fr) < -75.0) { if (++run == 15) { n = i + fr; break; } }
            else run = 0;
        }
    }
    juce::AudioBuffer<float> b(1, n); r->read(&b, 0, n, 0, true, false);
    std::mt19937 rng(7); std::normal_distribution<float> nd(0.0f, 1.0f);
    for (int i = 0; i < n; ++i)
    {
        double h = 0; for (int k = 1; k <= 7; ++k) h += std::sin(2.0 * juce::MathConstants<double>::pi * 50.0 * k * i / sr) / (k * k);
        b.getWritePointer(0)[i] += std::pow(10.0f, -72.0f / 20.0f) * nd(rng) + std::pow(10.0f, -66.0f / 20.0f) * 1.414f * 0.7f * float(h);
    }
    const juce::File outDir { juce::String { argv[4] } };
    auto shoot = [&](juce::AudioProcessor& p, const char* name) {
        p.setPlayConfigDetails(2, 2, sr, 512);
        p.prepareToPlay(sr, 512);
        if (auto* on = p.getParameters()[0]) { (void) on; }
        if (auto* tf = dynamic_cast<TubForgeAudioProcessor*>(&p))
        {
            tf->apvts.getParameter("sgOn")->setValueNotifyingHost(1.0f);
            tf->apvts.state.setProperty("uiGateTab", true, nullptr);
        }
        juce::AudioBuffer<float> io(2, 512); juce::MidiBuffer midi;
        std::unique_ptr<juce::AudioProcessorEditor> ed(p.createEditor());
        ed->setVisible(true);
        for (int pos = 0; pos + 512 <= n; pos += 512)
        {
            io.copyFrom(0, 0, b, 0, pos, 512); io.copyFrom(1, 0, b, 0, pos, 512);
            p.processBlock(io, midi);
            if ((pos / 512) % 8 == 0) juce::MessageManager::getInstance()->runDispatchLoopUntil(1);
        }
        juce::MessageManager::getInstance()->runDispatchLoopUntil(400);
        auto img = ed->createComponentSnapshot(ed->getLocalBounds(), true, 1.5f);
        auto f = outDir.getChildFile(name); f.deleteFile();
        juce::FileOutputStream os { f };
        juce::PNGImageFormat().writeImageToStream(img, os);
        std::cout << name << " " << ed->getWidth() << "x" << ed->getHeight() << "\n";
        ed.reset();
    };
    {
        TubForgeAudioProcessor p;
        p.loadProfileFromFile(juce::File(juce::String(argv[2])));
        shoot(p, "gate-tab.png");
    }
    {
        std::unique_ptr<juce::AudioProcessor> g(createTubeForgeGateProcessor());
        shoot(*g, "gate-plugin.png");
    }
    {
        juce::ValueTree vt("S");
        auto c = tubforge::createTunerSettings(vt);
        c->setVisible(true);
        auto img = c->createComponentSnapshot(c->getLocalBounds(), true, 2.0f);
        auto f = outDir.getChildFile("tuner-settings.png"); f.deleteFile();
        juce::FileOutputStream os { f };
        juce::PNGImageFormat().writeImageToStream(img, os);
    }
    return 0;
}

// TubForgeBench --tuner-test: plucked-string-like notes of exact pitch from bass low B to high E, each window setting;
// prints the error in cents 0.3 s into the note
int runTunerTest(int, char**)
{
    const double notes[] = { 30.87, 41.20, 46.25, 55.00, 61.74, 73.42, 82.41, 110.0, 146.83, 196.0, 246.94, 329.63, 659.26 };
    const char* names[] = { "B0 (bass low B)", "E1 (bass low E)", "F#1 (8-string)", "A1 (drop A)", "B1 (7-string)", "D2 (drop D)",
                            "E2 (low E)", "A2", "D3", "G3", "B3", "E4 (high E)", "E5 (12th fret)" };
    for (double sr : { 44100.0, 48000.0 })
    {
        std::printf("%.0f Hz            window:   40 ms     70 ms    120 ms\n", sr);
        for (size_t k = 0; k < std::size(notes); ++k)
        {
            const double f = notes[k];
            // a plucked-string-like note of exactly f: 16 harmonics (1/k, random phases), decaying, plus -70 dBFS hiss
            const int n = (int) sr;
            std::vector<float> y(n);
            std::mt19937 rng(1); std::uniform_real_distribution<float> u(0.f, 6.283f); std::normal_distribution<float> nd(0.f, 1.f);
            float ph[17]; for (auto& p0 : ph) p0 = u(rng);
            for (int i = 0; i < n; ++i)
            {
                double v = 0; const double t = i / sr;
                for (int h = 1; h <= 16 && h * f < sr / 2; ++h)
                    v += std::sin(6.283185307179586 * h * f * t + ph[h]) / h * std::exp(-t * (1.5 + 0.4 * h));
                y[i] = (float) (0.3 * v) + 0.0003f * nd(rng);
            }
            std::printf("  %-18s %7.2f Hz", names[k], f);
            for (double ms : { 40.0, 70.0, 120.0 })
            {
                tubforge::PitchDetector d;
                const int w = (int) (sr * ms / 1000.0);
                const int at = (int) (sr * 0.3);
                auto r = d.detect(y.data() + at - w, w, sr);
                if (r.hz <= 0.f) std::printf("     --   ");
                else std::printf("  %+7.1f c", 1200.0 * std::log2(r.hz / f));
            }
            std::printf("\n");
        }
    }
    return 0;
}
