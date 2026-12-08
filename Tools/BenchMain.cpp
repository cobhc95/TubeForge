// TubForgeBench: runs the REAL plugin processor offline on a DI file with a .tubforge preset.
//   - prints how much CPU the audio callback needs (seconds of processing per second of audio)
//   - writes the output, so it can be compared with the engine's render and with earlier builds
// usage: TubForgeBench <preset.tubforge> <di.wav> <out.wav> [blockSize=512] [gateDb=-90] [cab=1] [passes=1]
//        TubForgeBench --ui-test <di.wav> <song.wav> <song2.wav> <outdir> [hostRate=48000]   (previews + window, see UiTest.cpp)
//        TubForgeBench --state-test <preset.tubforge> <di.wav> <song.wav>   (host reset and the DI remove button)
//        TubForgeBench --swap-test <presetA> <presetB> <di.wav> [rate=48000]   (a new capture loaded while audio runs)
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "reverb/ReverbPanel.h"
int runUiTest(int argc, char** argv);
int runGateTest(int argc, char** argv);
int runSnapGate(int argc, char** argv);
int runTunerTest(int argc, char** argv);
int runSnapCaptures(int argc, char** argv);
int runDefaultsTest(int argc, char** argv);
int runHostSnap(int argc, char** argv);
int runGateDi(int argc, char** argv);
int runReverbTest(int argc, char** argv);

// The host's reset recalls the state the plugin had when it was added; that must unload the DI and the song.
// Recalling a state that holds a capture must leave them alone.  The remove button must unload the DI.
// Picture of the window with a capture, a DI and a song loaded (waits for the waveforms and the riff search).
static int runSnap(char** argv)
{
    TubForgeAudioProcessor p;
    p.setPlayConfigDetails(2, 2, 48000.0, 512);
    p.prepareToPlay(48000.0, 512);
    // README pictures: TF_SNAP_TAB = 0 rig, 1 gate, 2 captures, 3 reverb; TF_SNAP_REVERB = a stock reverb preset to turn
    // on; TF_SNAP_PROGRAM = a program saved (in the bench's documents folder) and shown as chosen
    const juce::File presetFile { juce::String(argv[2]) };
    if (!p.loadPresetByName(presetFile.getFileNameWithoutExtension()))
        p.loadProfileFromFile(presetFile);
    if (const auto t = juce::SystemStats::getEnvironmentVariable("TF_SNAP_TAB", {}); t.isNotEmpty())
        p.apvts.state.setProperty("uiTab", t.getIntValue(), nullptr);
    if (const auto rv = juce::SystemStats::getEnvironmentVariable("TF_SNAP_REVERB", {}); rv.isNotEmpty())
    {
        tubforge::reverb::seedStockPresets(p.apvts);
        tubforge::presetstore::apply(p.apvts, tubforge::reverb::presetIds(), tubforge::presetstore::folder("Reverb Presets").getChildFile(rv + ".xml"));
        p.apvts.state.setProperty("preset_ReverbPresets", rv, nullptr);
        p.apvts.getParameter("rvOn")->setValueNotifyingHost(1.0f);
        for (int i = 0; i < 300 && !p.isReverbReady(); ++i) juce::Thread::sleep(20);
    }
    if (const auto pr = juce::SystemStats::getEnvironmentVariable("TF_SNAP_PROGRAM", {}); pr.isNotEmpty())
        p.saveProgram(pr);
    juce::String err;
    p.loadDiFile(juce::File(juce::String(argv[3])), err);
    p.loadTargetFile(juce::File(juce::String(argv[4])), err);
    std::unique_ptr<juce::AudioProcessorEditor> ed(p.createEditor());
    ed->setVisible(true);
    ed->setSize(TubForgeAudioProcessorEditor::kViewW, TubForgeAudioProcessorEditor::kViewH);     // full size, whatever the screen
    for (int i = 0; i < 900 && !(p.getCaptureStatus().startsWith("Ready") || p.getCaptureStatus().startsWith("Your riff")); ++i)          // riff search (waits up to 90 s)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
    if (juce::SystemStats::getEnvironmentVariable("TF_SNAP_TAB", {}).isNotEmpty())
        p.loadPresetByName(presetFile.getFileNameWithoutExtension());     // README pictures: the status names the preset
    juce::MessageManager::getInstance()->runDispatchLoopUntil(1500);
    {   // play 2.3 s of the DI through the plugin so the tuner and the meters show something
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(juce::File(juce::String(argv[3]))));
        const int n = r ? (int) std::min<juce::int64>(r->lengthInSamples, (juce::int64) (r->sampleRate * 2.3)) : 0;
        juce::AudioBuffer<float> di(1, std::max(1, n)); if (r) r->read(&di, 0, n, 0, true, false);
        juce::AudioBuffer<float> io(2, 512); juce::MidiBuffer midi;
        for (int pos = 0; pos + 512 <= n; pos += 512)
        {
            io.copyFrom(0, 0, di, 0, pos, 512); io.copyFrom(1, 0, di, 0, pos, 512);
            p.processBlock(io, midi);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
        }
    }
    auto img = ed->createComponentSnapshot(ed->getLocalBounds(), true, 2.0f);
    juce::File out { juce::String { argv[5] } };
    out.deleteFile();
    juce::FileOutputStream os { out };
    juce::PNGImageFormat().writeImageToStream(img, os);
    std::cout << "window " << ed->getWidth() << "x" << ed->getHeight() << "; status: " << p.getCaptureStatus() << "\n";
    ed.reset();
    p.releaseResources();
    return 0;
}

// A capture finishing (or a preset picked) while the host is playing: the new tone must be heard without reopening.
// Plays the DI through preset A, switches to B from another thread mid-stream, and prints the output level per second.
static int runSwapTest(int argc, char** argv)
{
    const double rate = argc > 5 ? std::atof(argv[5]) : 48000.0;
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(juce::File(juce::String(argv[4]))));
    if (r == nullptr) return 1;
    const int n = static_cast<int>(std::min<juce::int64>(r->lengthInSamples, static_cast<juce::int64>(r->sampleRate * 12)));
    juce::AudioBuffer<float> di(1, n); r->read(&di, 0, n, 0, true, false);
    TubForgeAudioProcessor p;
    p.setPlayConfigDetails(2, 2, rate, 512);
    p.loadProfileFromFile(juce::File(juce::String(argv[2])));
    p.prepareToPlay(rate, 512);
    juce::AudioBuffer<float> io(2, 512); juce::MidiBuffer midi;
    double acc = 0.0; int cnt = 0, sec = 0; bool swapped = false;
    for (int pos = 0; pos + 512 <= n; pos += 512)
    {
        if (!swapped && pos >= static_cast<int>(rate * 4))
        {
            std::thread t([&] { p.loadProfileFromFile(juce::File(juce::String(argv[3]))); }); t.join();
            swapped = true; std::cout << "-- switched to preset B --\n";
        }
        if (swapped && pos >= static_cast<int>(rate * 8) && pos < static_cast<int>(rate * 8) + 512)
        {
            std::thread t([&] { p.loadProfileFromFile(juce::File(juce::String(argv[2]))); }); t.join();
            std::cout << "-- switched back to preset A --\n";
        }
        io.copyFrom(0, 0, di, 0, pos, 512); io.copyFrom(1, 0, di, 0, pos, 512);
        p.processBlock(io, midi);
        for (int i = 0; i < 512; ++i) { const double v = io.getSample(0, i); acc += std::isfinite(v) ? v * v : 1e9; }
        cnt += 512;
        if (cnt >= static_cast<int>(rate)) { std::cout << "second " << sec++ << ": " << 10.0 * std::log10(acc / cnt + 1e-20) << " dB RMS\n"; acc = 0; cnt = 0; }
    }
    return 0;
}

static int runStateTest(char** argv)
{
    auto ok = [](bool c, const char* what) { std::cout << (c ? "PASS  " : "FAIL  ") << what << "\n"; return c; };
    juce::MemoryBlock fresh, withCapture;
    { TubForgeAudioProcessor a; a.getStateInformation(fresh); }
    { TubForgeAudioProcessor b; b.loadProfileFromFile(juce::File(juce::String(argv[2]))); b.getStateInformation(withCapture); }
    TubForgeAudioProcessor p;
    p.setPlayConfigDetails(2, 2, 48000.0, 512);
    p.prepareToPlay(48000.0, 512);
    juce::String err;
    bool all = ok(p.loadDiFile(juce::File(juce::String(argv[3])), err) && p.loadTargetFile(juce::File(juce::String(argv[4])), err), "DI and song load");
    p.setStateInformation(withCapture.getData(), static_cast<int>(withCapture.getSize()));
    all &= ok(p.hasDiLoaded() && p.getTargetLabel().isNotEmpty(), "recalling a state with a capture keeps the DI and the song");
    p.setStateInformation(fresh.getData(), static_cast<int>(fresh.getSize()));
    all &= ok(!p.hasDiLoaded() && p.getTargetLabel().isEmpty() && p.getCurrentPresetName().isEmpty(), "reset to default unloads the DI, the song and the capture name");
    all &= ok(p.getDiPeaks().seconds == 0.0 && p.getSongPeaks().seconds == 0.0, "both waveforms are empty after reset");
    p.loadDiFile(juce::File(juce::String(argv[3])), err);
    p.clearDi();
    all &= ok(!p.hasDiLoaded() && p.getDiLabel().isEmpty(), "the remove button unloads the DI");
    // "Fast C++ Local DSP" picked in the window: the built-in matcher runs, not the neural engine
    p.loadDiFile(juce::File(juce::String(argv[3])), err);
    p.loadTargetFile(juce::File(juce::String(argv[4])), err);
    p.startCapture(tubforge::TargetMode::Auto, true);
    for (int i = 0; i < 600 && p.isCapturing(); ++i) juce::Thread::sleep(100);
    std::cout << "      status: " << p.getCaptureStatus() << "\n";
    all &= ok(!p.isCapturing() && p.getCaptureStatus().startsWith("Captured with the fast built-in matcher, on"),
              "the fast engine choice runs the built-in matcher");
    p.releaseResources();
    return all ? 0 : 1;
}
#include <chrono>
#include <thread>
#include <cmath>
#include <iostream>

int main(int argc, char** argv)
{
    if (argc < 3 || (argc < 4 && juce::String(argv[1]) != "--reverb-test"))
    {
        std::cout << "usage: TubForgeBench preset.tubforge di.wav out.wav [block] [gateDb] [cab] [passes]\n";
        return 2;
    }
    juce::ScopedJuceInitialiser_GUI juceInit;
    if (juce::String(argv[1]) == "--reverb-test")
        return runReverbTest(argc, argv);
    if (juce::String(argv[1]) == "--ui-test")
        return runUiTest(argc, argv);
    if (juce::String(argv[1]) == "--gate-di")
        return runGateDi(argc, argv);
    if (juce::String(argv[1]) == "--host-snap")
        return runHostSnap(argc, argv);
    if (juce::String(argv[1]) == "--defaults-test")
        return runDefaultsTest(argc, argv);
    if (juce::String(argv[1]) == "--snap-captures")
        return runSnapCaptures(argc, argv);
    if (juce::String(argv[1]) == "--tuner-test")
        return runTunerTest(argc, argv);
    if (juce::String(argv[1]) == "--snap-gate")
        return runSnapGate(argc, argv);
    if (juce::String(argv[1]) == "--gate-test")
        return runGateTest(argc, argv);
    if (juce::String(argv[1]) == "--snap" && argc >= 6)
        return runSnap(argv);
    if (juce::String(argv[1]) == "--swap-test" && argc >= 5)
        return runSwapTest(argc, argv);
    if (juce::String(argv[1]) == "--state-test" && argc >= 5)
        return runStateTest(argv);
    const int block = argc > 4 ? std::atoi(argv[4]) : 512;
    const float gateDb = argc > 5 ? static_cast<float>(std::atof(argv[5])) : -90.0f;
    const bool cab = argc > 6 ? std::atoi(argv[6]) != 0 : true;
    const int passes = argc > 7 ? std::max(1, std::atoi(argv[7])) : 1;

    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(juce::File(juce::String(argv[2]))));
    if (reader == nullptr) { std::cout << "cannot read DI\n"; return 1; }
    const int n = static_cast<int>(reader->lengthInSamples);
    const double sr = reader->sampleRate;
    juce::AudioBuffer<float> di(1, n);
    reader->read(&di, 0, n, 0, true, false);

    TubForgeAudioProcessor proc;
    proc.setPlayConfigDetails(2, 2, sr, block);
    if (!proc.loadProfileFromFile(juce::File(juce::String(argv[1])))) { std::cout << "cannot load preset\n"; return 1; }
    auto setParam = [&](const char* id, float value) {
        if (auto* p = proc.apvts.getParameter(id))
            p->setValueNotifyingHost(p->convertTo0to1(value));
    };
    setParam("gateDb", gateDb);
    setParam("cabEnabled", cab ? 1.0f : 0.0f);
    // TF_SMARTGATE=0/1 switches the Smart Gate (default: the plugin's own default); TF_SG_THRESHOLD, TF_SG_DEPTH set it
    if (const auto sg = juce::SystemStats::getEnvironmentVariable("TF_SMARTGATE", {}); sg.isNotEmpty())
        setParam("sgOn", sg.getIntValue() != 0 ? 1.0f : 0.0f);
    if (const auto v = juce::SystemStats::getEnvironmentVariable("TF_SG_THRESHOLD", {}); v.isNotEmpty())
        setParam("sgThreshold", v.getFloatValue());
    if (const auto v = juce::SystemStats::getEnvironmentVariable("TF_SG_DEPTH", {}); v.isNotEmpty())
        setParam("sgDepth", v.getFloatValue());
    if (const auto v = juce::SystemStats::getEnvironmentVariable("TF_SG_RELEASE", {}); v.isNotEmpty())
        setParam("sgRelease", v.getFloatValue());
    if (const auto v = juce::SystemStats::getEnvironmentVariable("TF_SG_RANGE", {}); v.isNotEmpty())
        proc.getSmartGate().setPlayRangeOverride(v.getFloatValue());
    std::cout << "smart gate " << (proc.apvts.getRawParameterValue("sgOn")->load() > 0.5f ? "on" : "off") << ", ";
    proc.prepareToPlay(sr, block);
    std::cout << "capture's gate range " << proc.getPresetGateRange() << " dB, ";
    // TF_AVX=0: amp model and cabinet on SSE registers even where AVX is there (null test of one against the other)
    if (juce::SystemStats::getEnvironmentVariable("TF_AVX", {}) == "0")
        proc.getAmpEngine().setAvx(false);
    std::cout << "amp model and cab on " << (proc.getAmpEngine().usesAvx() ? "AVX" : "SSE") << ", ";

    juce::AudioBuffer<float> out(1, n);
    juce::AudioBuffer<float> buf(2, block);
    juce::MidiBuffer midi;
    double best = 1e9;
    for (int pass = 0; pass < passes; ++pass)
    {
        proc.reset();
        proc.prepareToPlay(sr, block);
        const auto t0 = std::chrono::steady_clock::now();
        for (int pos = 0; pos < n; pos += block)
        {
            const int m = std::min(block, n - pos);
            buf.setSize(2, m, false, false, true);
            buf.copyFrom(0, 0, di, 0, pos, m);
            buf.copyFrom(1, 0, di, 0, pos, m);
            proc.processBlock(buf, midi);
            out.copyFrom(0, pos, buf, 0, 0, m);
        }
        const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        best = std::min(best, dt);
    }
    const double audioSec = n / sr;
    std::cout << "audio " << audioSec << " s at " << sr << " Hz, block " << block << ", gate " << gateDb << " dB, cab " << (cab ? "on" : "off")
              << " | processing " << best << " s  => " << (100.0 * best / audioSec) << " % of one core\n";

    juce::File outFile { juce::String(argv[3]) };
    outFile.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::FileOutputStream> fos(outFile.createOutputStream());
    if (fos != nullptr)
    {
        std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(fos.get(), sr, 1, 32, {}, 0));
        if (w != nullptr)
        {
            fos.release();
            w->writeFromAudioSampleBuffer(out, 0, n);
        }
    }
    return 0;
}
