// TubForgeBench --amp-test <di.wav> <amp.nam> [trained.tubforge]
// Plays an amp unmatched (default cab, level set from a test signal) through the REAL processor and prints the level of
// the DI through it; with a third argument it loads that preset (an amp trained on the DI's noise) and prints the same.
#include "PluginProcessor.h"
#include <iostream>

int runAmpTest(int argc, char** argv)
{
    if (argc < 4) { std::cout << "usage: TubForgeBench --amp-test di.wav amp.nam [trained.tubforge]\n"; return 2; }
    const double sr = 48000.0;
    const int block = 256;
    auto proc = std::make_unique<TubForgeAudioProcessor>();
    proc->setPlayConfigDetails(2, 2, sr, block);
    proc->prepareToPlay(sr, block);
    auto pump = [](int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); };
    juce::String err;
    proc->loadDiFile(juce::File(juce::String(argv[2])), err);
    for (int i = 0; i < 100 && proc->getDiPeaks().seconds <= 0; ++i) pump(100);

    auto level = [&](const char* what) {
        const juce::File f { juce::String(argv[2]) };
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(juce::File(f)));
        const int n = static_cast<int>(std::min<juce::int64>(r->lengthInSamples, static_cast<juce::int64>(10 * r->sampleRate)));
        juce::AudioBuffer<float> in(1, n);
        r->read(&in, 0, n, 0, true, false);
        double ss = 0; size_t cnt = 0; float peak = 0;
        juce::MidiBuffer midi;
        for (int pos = 0; pos < n; pos += block)
        {
            const int m = std::min(block, n - pos);
            juce::AudioBuffer<float> b(2, block); b.clear();
            b.copyFrom(0, 0, in, 0, pos, m); b.copyFrom(1, 0, in, 0, pos, m);
            proc->processBlock(b, midi);
            for (int i = 0; i < m; ++i) { const float v = b.getSample(0, i); peak = std::max(peak, std::abs(v)); if (pos > 24000 && std::abs(v) > 0.01f) { ss += v * v; ++cnt; } }
        }
        std::cout << what << ": peak " << peak << ", rms of the notes " << (cnt ? std::sqrt(ss / cnt) : 0.0) << " (" << cnt << " samples)\n";
    };
    proc->playAmpUnmatched(juce::File(juce::String(argv[3])), "Test amp");
    for (int i = 0; i < 300 && !proc->getCaptureStatus().startsWith("Playing"); ++i) pump(100);
    std::cout << proc->getCaptureStatus() << "\n";
    pump(300);
    level("unmatched");
    if (argc > 4)
    {
        std::cout << "load trained: " << (proc->loadProfileFromFile(juce::File(juce::String(argv[4]))) ? "ok" : "FAILED") << "\n";
        pump(300);
        level("trained");
    }
    return 0;
}
