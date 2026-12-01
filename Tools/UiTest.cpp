// TubForgeBench --ui-test <di.wav> <song.wav> <song2.wav> <outdir> [hostRate=48000]
// Drives the REAL processor and window offline, in real time, with silence on the live input:
//   play / stop / play again, switch DI <-> song, move the selection while the song plays, load a new song and a new
//   DI while a preview plays, start a capture while one plays (the capture runs to the end).
// Writes <outdir>/ui_test.wav (what the plugin put out), <outdir>/ui_events.txt (sample index + event) and
// <outdir>/window.png (snapshot of the plugin window).  Prints the longest processBlock and the capture's status.
#include "PluginProcessor.h"
#include <chrono>
#include <iostream>

int runUiTest(int argc, char** argv)
{
    if (argc < 6) { std::cout << "usage: TubForgeBench --ui-test di.wav song.wav song2.wav outdir [rate]\n"; return 2; }
    const juce::File diFile { juce::String(argv[2]) }, songFile { juce::String(argv[3]) }, song2File { juce::String(argv[4]) };
    const juce::File outDir { juce::String(argv[5]) };
    outDir.createDirectory();
    const double sr = argc > 6 ? std::atof(argv[6]) : 48000.0;
    const int block = 256;

    auto proc = std::make_unique<TubForgeAudioProcessor>();
    proc->setPlayConfigDetails(2, 2, sr, block);
    proc->prepareToPlay(sr, block);
    auto pump = [](int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); };
    auto waitFor = [&](auto cond, int maxMs) {
        const auto t0 = juce::Time::getMillisecondCounter();
        while (!cond() && juce::Time::getMillisecondCounter() - t0 < static_cast<juce::uint32>(maxMs)) pump(20);
        return cond();
    };

    juce::String err;
    proc->loadDiFile(diFile, err);
    proc->loadTargetFile(songFile, err);
    waitFor([&] { return proc->getDiPeaks().seconds > 0 && proc->getSongPeaks().seconds > 0; }, 30000);
    waitFor([&] { auto s = proc->getCaptureStatus(); return s.startsWith("Ready") || s.contains("not found") || s.contains("Could not"); }, 60000);
    std::cout << "after loading: " << proc->getCaptureStatus() << " | selection " << proc->getSelectionStart() << " - " << proc->getSelectionEnd() << " s\n";

    std::unique_ptr<juce::AudioProcessorEditor> ed(proc->createEditor());
    ed->setVisible(true);   // never put on screen: no addToDesktop
    pump(400);
    {
        auto img = ed->createComponentSnapshot(ed->getLocalBounds(), true, 2.0f);
        juce::PNGImageFormat png;
        auto f = outDir.getChildFile("window.png");
        f.deleteFile();
        if (auto os = f.createOutputStream()) png.writeImageToStream(img, *os);
    }

    // ---- event script (seconds of audio -> action)
    struct Ev { double t; const char* what; std::function<void()> fn; };
    const double sel0 = proc->getSelectionStart();
    std::vector<Ev> evs = {
        { 0.5, "play DI", [&] { proc->playPreview(TubForgeAudioProcessor::kPreviewDi); } },
        { 2.0, "stop", [&] { proc->playPreview(TubForgeAudioProcessor::kPreviewNone); } },
        { 2.5, "play DI again", [&] { proc->playPreview(TubForgeAudioProcessor::kPreviewDi); } },
        { 3.5, "switch to song", [&] { proc->playPreview(TubForgeAudioProcessor::kPreviewSong); } },
        { 5.0, "switch to DI", [&] { proc->playPreview(TubForgeAudioProcessor::kPreviewDi); } },
        { 5.6, "switch to song", [&] { proc->playPreview(TubForgeAudioProcessor::kPreviewSong); } },
        { 6.5, "move selection +20 s while song plays (and restart it, as the window does on release)", [&] {
              proc->setSelection(sel0 + 20.0, sel0 + 20.0 + (proc->getSelectionEnd() - proc->getSelectionStart()), true);
              proc->playPreview(TubForgeAudioProcessor::kPreviewSong); } },
        { 7.5, "load another song while the song plays", [&] { juce::String e; proc->loadTargetFile(song2File, e); } },
        { 9.0, "play the new song's part", [&] { proc->playPreview(TubForgeAudioProcessor::kPreviewSong); } },
        { 10.0, "play DI", [&] { proc->playPreview(TubForgeAudioProcessor::kPreviewDi); } },
        { 10.8, "load the DI again while it plays", [&] { juce::String e; proc->loadDiFile(diFile, e); } },
        { 12.0, "play DI", [&] { proc->playPreview(TubForgeAudioProcessor::kPreviewDi); } },
        { 13.0, "move the selection back, play song", [&] {
              juce::String e; proc->loadTargetFile(songFile, e); } },
        { 14.5, "play song", [&] { proc->playPreview(TubForgeAudioProcessor::kPreviewSong); } },
        { 15.5, "start a capture while the song plays", [&] { proc->startCapture(); } },
    };
    const double total = 17.0;
    const int n = static_cast<int>(total * sr);
    juce::AudioBuffer<float> out(2, n);
    juce::AudioBuffer<float> buf(2, block);
    juce::MidiBuffer midi;
    juce::String log;
    size_t next = 0;
    double worstMs = 0.0;
    std::vector<std::pair<double, int>> blockMs;
    const auto start = std::chrono::steady_clock::now();
    for (int pos = 0; pos < n; pos += block)
    {
        while (next < evs.size() && pos >= static_cast<int>(evs[next].t * sr))
        {
            evs[next].fn();
            log << pos << "\t" << evs[next].what << "\t(playing now: " << proc->getPlayingPreview() << ")\n";
            ++next;
        }
        const int m = std::min(block, n - pos);
        buf.setSize(2, m, false, false, true);
        buf.clear();                                   // silence on the live input
        const auto t0 = std::chrono::steady_clock::now();
        proc->processBlock(buf, midi);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        worstMs = std::max(worstMs, ms);
        blockMs.emplace_back(ms, pos);
        out.copyFrom(0, pos, buf, 0, 0, m);
        out.copyFrom(1, pos, buf, 1, 0, m);
        // real time: the background work (new files, previews) happens while the audio runs, as in a host
        const auto due = start + std::chrono::duration<double>((pos + m) / sr);
        while (std::chrono::steady_clock::now() < due) pump(1);
    }
    outDir.getChildFile("ui_events.txt").replaceWithText(log);
    {
        auto f = outDir.getChildFile("ui_test.wav");
        f.deleteFile();
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::FileOutputStream> fos(f.createOutputStream());
        std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(fos.get(), sr, 2, 32, {}, 0));
        if (w != nullptr) { fos.release(); w->writeFromAudioSampleBuffer(out, 0, n); }
    }
    std::cout << "longest processBlock: " << worstMs << " ms (block of " << block << " = " << 1000.0 * block / sr << " ms of audio)\n";
    std::sort(blockMs.begin(), blockMs.end(), [](auto& a, auto& b) { return a.first > b.first; });
    std::vector<double> all; for (auto& b : blockMs) all.push_back(b.first);
    std::cout << "processBlock: median " << all[all.size() / 2] << " ms, 99.9th percentile " << all[all.size() / 1000] << " ms; slowest:";
    for (int i = 0; i < 6; ++i) std::cout << "  " << blockMs[i].first << " ms at " << blockMs[i].second / sr << " s";
    std::cout << "\n";
    std::cout << "playing after the capture started: " << proc->getPlayingPreview() << "\n";

    // the capture keeps the window responsive: pump while it runs
    const auto c0 = juce::Time::getMillisecondCounter();
    while (proc->isCapturing() && juce::Time::getMillisecondCounter() - c0 < 900000u) pump(200);
    std::cout << "capture took " << (juce::Time::getMillisecondCounter() - c0) / 1000 << " s; status: " << proc->getCaptureStatus()
              << " | preset: " << proc->getCurrentPresetName() << "\n";
    pump(300);
    {
        auto img = ed->createComponentSnapshot(ed->getLocalBounds(), true, 2.0f);
        juce::PNGImageFormat png;
        auto f = outDir.getChildFile("window_after_capture.png");
        f.deleteFile();
        if (auto os = f.createOutputStream()) png.writeImageToStream(img, *os);
    }
    ed.reset();
    proc.reset();
    return 0;
}
