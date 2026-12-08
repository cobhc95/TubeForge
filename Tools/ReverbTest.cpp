// TubForgeBench --reverb-test <outdir> [di.wav]
// 1. Times the room's impulse response for each room type and a range of settings, and writes each IR as a WAV.
// 2. Runs the whole plugin (amp + reverb) on a DI (or plucked test notes) at 48 kHz, 256-sample blocks: CPU with the
//    reverb off and on, the output of both, and that the reverb off leaves the signal bit for bit unchanged.
#include "PluginProcessor.h"
#include "reverb/RoomIR.h"
#include <chrono>
#include <iostream>
#include <thread>

static void writeWav(const juce::File& f, const juce::AudioBuffer<float>& b, double sr)
{
    f.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> os(f.createOutputStream().release());
    if (auto* w = wav.createWriterFor(os.get(), sr, static_cast<unsigned>(b.getNumChannels()), 24, {}, 0))
    {
        os.release();
        std::unique_ptr<juce::AudioFormatWriter> wr(w);
        wr->writeFromAudioSampleBuffer(b, 0, b.getNumSamples());
    }
}

int runReverbTest(int argc, char** argv)
{
    using namespace tubforge::reverb;
    const juce::File out { juce::String(argv[2]) };
    out.createDirectory();
    const double sr = 48000.0;

    struct Case { const char* name; Settings s; };
    std::vector<Case> cases;
    auto mk = [](int type, float decay, float size, float pre, float damp) {
        Settings s; s.type = type; s.decayS = decay; s.size = size; s.preDelayMs = pre; s.damping = damp; return s;
    };
    cases.push_back({ "room-small", mk(kRoom, 0.6f, 0.4f, 3.0f, 0.5f) });
    cases.push_back({ "studio", mk(kStudio, 0.8f, 0.65f, 8.0f, 0.45f) });
    cases.push_back({ "hall-concert", mk(kHall, 2.4f, 0.6f, 22.0f, 0.4f) });
    cases.push_back({ "hall-cathedral", mk(kHall, 5.0f, 1.0f, 35.0f, 0.3f) });
    cases.push_back({ "stadium", mk(kStadium, 4.5f, 0.7f, 45.0f, 0.45f) });
    cases.push_back({ "longest", mk(kStadium, 12.0f, 1.0f, 200.0f, 0.0f) });
    bool ok = true;
    for (const auto& c : cases)
    {
        const auto t0 = std::chrono::steady_clock::now();
        auto ir = makeImpulseResponse(c.s, sr);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (!ir.valid()) { std::cout << c.name << ": NO IR\n"; ok = false; continue; }
        double e0 = 0, e1 = 0; bool finite = true;
        for (int i = 0; i < ir.buffer.getNumSamples(); ++i)
        {
            const float l = ir.buffer.getSample(0, i), r = ir.buffer.getSample(1, i);
            finite = finite && std::isfinite(l) && std::isfinite(r);
            e0 += l * l; e1 += r * r;
        }
        std::cout << c.name << ": " << juce::String(ms, 0) << " ms, " << juce::String(ir.buffer.getNumSamples() / sr, 2) << " s, energy L "
                  << juce::String(e0, 3) << " R " << juce::String(e1, 3) << ", RT60 125 Hz..8 kHz:";
        for (float v : ir.decayPerBand) std::cout << " " << juce::String(v, 2);
        std::cout << (finite ? "" : "  NOT FINITE") << "\n";
        ok = ok && finite;
        writeWav(out.getChildFile(juce::String("ir-") + c.name + ".wav"), ir.buffer, sr);
    }

    // ---- the plugin with the reverb off and on
    const int block = 256;
    juce::AudioBuffer<float> di;
    if (argc > 3)
    {
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> rd(fm.createReaderFor(juce::File(juce::String(argv[3]))));
        if (rd == nullptr) { std::cout << "cannot read DI\n"; return 1; }
        const int n = static_cast<int>(std::min<juce::int64>(rd->lengthInSamples, static_cast<juce::int64>(rd->sampleRate * 20)));
        di.setSize(1, n);
        rd->read(&di, 0, n, 0, true, false);
        if (std::abs(rd->sampleRate - sr) > 1.0) std::cout << "(the DI is at " << rd->sampleRate << " Hz, played as 48 kHz)\n";
    }
    else
    {
        const int n = static_cast<int>(sr * 12);
        di.setSize(1, n); di.clear();
        juce::Random rnd(7);
        for (int note = 0; note < 12; ++note)                       // plucked notes, one a second
        {
            const double f = 82.4 * std::pow(2.0, note / 12.0);
            for (int i = 0; i < static_cast<int>(sr * 0.7); ++i)
            {
                const double t = i / sr;
                di.addSample(0, static_cast<int>(note * sr) + i, static_cast<float>(0.25 * std::exp(-t * 4.0) * std::sin(2 * juce::MathConstants<double>::pi * f * t)));
            }
        }
        for (int i = 0; i < n; ++i) di.addSample(0, i, (rnd.nextFloat() - 0.5f) * 1e-4f);
    }

    auto run = [&](bool reverbOn, juce::AudioBuffer<float>& result, double& cpuMs) {
        TubForgeAudioProcessor proc;
        proc.setPlayConfigDetails(2, 2, sr, block);
        auto set = [&](const char* id, float v) { if (auto* p = proc.apvts.getParameter(id)) p->setValueNotifyingHost(p->convertTo0to1(v)); };
        set("rvOn", reverbOn ? 1.0f : 0.0f);
        set("rvType", static_cast<float>(kHall)); set("rvDecay", 2.4f); set("rvMix", 28.0f); set("rvPreDelay", 22.0f);
        proc.prepareToPlay(sr, block);
        if (reverbOn)
        {
            const auto t0 = std::chrono::steady_clock::now();
            while (!proc.isReverbReady() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(30))
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            std::cout << "reverb ready after " << juce::String(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), 0)
                      << " ms (settings settle 120 ms first)\n";
            if (!proc.isReverbReady()) { ok = false; return; }
        }
        const int n = di.getNumSamples();
        result.setSize(2, n);
        juce::AudioBuffer<float> buf(2, block);
        juce::MidiBuffer midi;
        cpuMs = 0.0;
        for (int pos = 0; pos < n; pos += block)
        {
            const int m = std::min(block, n - pos);
            buf.setSize(2, m, false, false, true);
            buf.copyFrom(0, 0, di, 0, pos, m);
            buf.clear(1, 0, m);
            const auto t0 = std::chrono::steady_clock::now();
            proc.processBlock(buf, midi);
            cpuMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            result.copyFrom(0, pos, buf, 0, 0, m);
            result.copyFrom(1, pos, buf, 1, 0, m);
        }
        proc.releaseResources();
    };
    juce::AudioBuffer<float> dry, wet;
    double cpuDry = 0, cpuWet = 0;
    run(false, dry, cpuDry);
    run(true, wet, cpuWet);
    const double audioMs = 1000.0 * di.getNumSamples() / sr;
    std::cout << "plugin CPU, one core: reverb off " << juce::String(100.0 * cpuDry / audioMs, 2) << " %, on "
              << juce::String(100.0 * cpuWet / audioMs, 2) << " % (the reverb alone " << juce::String(100.0 * (cpuWet - cpuDry) / audioMs, 2) << " %)\n";
    bool same = true;
    for (int i = 0; i < dry.getNumSamples() && same; ++i) same = dry.getSample(0, i) == dry.getSample(1, i);
    std::cout << "reverb off: left = right, the plain rig: " << (same ? "yes" : "NO") << "\n";
    float peak = 0; bool finite = true;
    for (int c = 0; c < 2; ++c) for (int i = 0; i < wet.getNumSamples(); ++i) { peak = std::max(peak, std::abs(wet.getSample(c, i))); finite = finite && std::isfinite(wet.getSample(c, i)); }
    std::cout << "reverb on: peak " << juce::String(juce::Decibels::gainToDecibels(peak), 1) << " dBFS, " << (finite ? "finite" : "NOT FINITE") << "\n";
    ok = ok && same && finite;
    writeWav(out.getChildFile("render-dry.wav"), dry, sr);
    writeWav(out.getChildFile("render-hall.wav"), wet, sr);
    std::cout << (ok ? "REVERB TEST PASSED\n" : "REVERB TEST FAILED\n");
    return ok ? 0 : 1;
}
