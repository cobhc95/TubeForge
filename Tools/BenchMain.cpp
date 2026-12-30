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
int runAmpTest(int argc, char** argv);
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
    for (int i = 0; i < 100 && !(p.getCaptureStatus().startsWith("Ready") || p.getCaptureStatus().startsWith("Your riff")); ++i)          // riff search (waits up to 90 s)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
    if (juce::SystemStats::getEnvironmentVariable("TF_SNAP_TAB", {}).isNotEmpty())
        p.loadPresetByName(presetFile.getFileNameWithoutExtension());     // README pictures: the status names the preset
    if (auto action=juce::SystemStats::getEnvironmentVariable("TF_SNAP_BUTTON",{}); action.isNotEmpty())
        for (auto* view:ed->getChildren())
            for (auto* child:view->getChildren())
                if (auto* button=dynamic_cast<juce::Button*>(child); button && (button->getButtonText()==action || button->getName().startsWith(action+" ")))
                    button->onClick();
    if (auto search=juce::SystemStats::getEnvironmentVariable("TF_SNAP_SEARCH",{}); search.isNotEmpty())
        for (auto* view:ed->getChildren())
            for (auto* child:view->getChildren())
                if (auto* text=dynamic_cast<juce::TextEditor*>(child); text && text->isVisible())
                    text->setText(search);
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
    if (argc < 3 || (argc < 4 && juce::String(argv[1]) != "--reverb-test" && juce::String(argv[1]) != "--hotkey-test" && juce::String(argv[1]) != "--level-match-test"))
    {
        std::cout << "usage: TubForgeBench preset.tubforge di.wav out.wav [block] [gateDb] [cab] [passes]\n";
        return 2;
    }
    juce::ScopedJuceInitialiser_GUI juceInit;
    if (juce::String(argv[1]) == "--level-match-test")
    {
        TubForgeAudioProcessor p;
        p.setPlayConfigDetails(2, 2, 48000, 128);
        p.prepareToPlay(48000, 128);
        if (!p.loadProfileFromFile(juce::File(juce::String(argv[2])))) return 101;
        auto measureRms = [&]() -> float {
            juce::AudioBuffer<float> buf(2, 128);
            juce::MidiBuffer midi;
            double sq = 0.0;
            int cnt = 0;
            for (int b = 0; b < 60; ++b)
            {
                for (int i = 0; i < 128; ++i)
                {
                    const double t = (b * 128 + i) / 48000.0;
                    const float x = static_cast<float>(0.05 * (std::sin(2.0 * 3.14159265 * 110.0 * t)
                                                             + 0.6 * std::sin(2.0 * 3.14159265 * 220.0 * t)
                                                             + 0.4 * std::sin(2.0 * 3.14159265 * 330.0 * t)));
                    buf.setSample(0, i, x);
                    buf.setSample(1, i, x);
                }
                p.processBlock(buf, midi);
                if (b >= 10)
                    for (int i = 0; i < 128; ++i) { const float y = buf.getSample(0, i); sq += double(y) * y; ++cnt; }
            }
            return static_cast<float>(std::sqrt(sq / std::max(1, cnt) + 1e-18));
        };
        auto setLm = [&](bool on) {
            auto* q = p.apvts.getParameter("levelMatch");
            q->setValueNotifyingHost(on ? 1.0f : 0.0f);
        };
        setLm(false); const float rOff = measureRms();
        setLm(true);  const float rOn  = measureRms();
        const float delta1 = 20.0f * std::log10((rOn + 1e-9f) / (rOff + 1e-9f));
        // Simulate restoring an older DAW/Standalone state that had NO matchedOutputGain stored
        juce::MemoryBlock state;
        p.getStateInformation(state);
        auto xml = juce::AudioProcessor::getXmlFromBinary(state.getData(), int(state.getSize()));
        if (!xml) return 102;
        auto parsed = juce::JSON::parse(xml->getStringAttribute("tubforgeProfileJson"));
        if (auto* obj = parsed.getDynamicObject()) obj->removeProperty("matchedOutputGain");
        xml->setAttribute("tubforgeProfileJson", juce::JSON::toString(parsed, true));
        juce::MemoryBlock legacyState;
        juce::AudioProcessor::copyXmlToBinary(*xml, legacyState);
        TubForgeAudioProcessor p2;
        p2.setPlayConfigDetails(2, 2, 48000, 128);
        p2.prepareToPlay(48000, 128);
        p2.setStateInformation(legacyState.getData(), int(legacyState.getSize()));
        const float trimLegacy = p2.getLevelMatchOffsetDb();
        std::cout << "Live toggle delta=" << delta1 << " dB, restored-legacy trim=" << trimLegacy << " dB\n";
        if (std::abs(delta1) < 1.0f || std::abs(delta1 - trimLegacy) > 0.25f) return 103;
        return 0;
    }
    if (juce::String(argv[1]) == "--hotkey-test")
    {
        tubforge::PresetHotkeys hk;
        const juce::String pA = "stock:Killswitch Engage - Atonement (I Am Broken Too)";
        const juce::String pB = "Private/Master of Puppets";
        hk.setForPreset(pA, "F1");
        hk.setForPreset(pB, "ctrl + 2");
        if (hk.findPresetForKey(juce::KeyPress::createFromDescription("F1")) != pA) return 91;
        if (hk.findPresetForKey(juce::KeyPress::createFromDescription("ctrl + 2")) != pB) return 92;
        // Reassigning F1 to private preset B must cleanly vacate pA
        const auto replaced = hk.setForPreset(pB, "F1");
        if (replaced != pA) return 93;
        if (hk.getForPreset(pA).isNotEmpty()) return 94;
        if (hk.findPresetForKey(juce::KeyPress::createFromDescription("F1")) != pB) return 95;
        // Reload from disk into a fresh PresetHotkeys instance
        tubforge::PresetHotkeys hk2;
        if (hk2.findPresetForKey(juce::KeyPress::createFromDescription("F1")) != pB) return 96;
        if (!hk2.isNextKey(juce::KeyPress::createFromDescription("alt + cursor right"))) return 97;
        hk2.setForPreset(pB, {});
        if (hk2.getForPreset(pB).isNotEmpty()) return 98;
        std::cout << "Preset hotkeys (stock, private, reassignment, reload, clear) passed\n";
        return 0;
    }
    if (juce::String(argv[1])=="--voice-test")
    {
        TubForgeAudioProcessor p;
        p.prepareToPlay(48000,32);
        if(!p.loadProfileFromFile(juce::File(juce::String(argv[2])))) return 81;
        auto a=p.getActiveProfileCopy();
        if(a.voiceCount!=3 || a.matchVoice!=0 || p.selectMatchVoice(3)) return 82;
        if(!p.selectMatchVoice(1)) return 83;
        auto left=p.getActiveProfileCopy();
        if(!p.selectMatchVoice(2)) return 84;
        auto right=p.getActiveProfileCopy();
        if(left.cabIr==right.cabIr || left.targetSpectrumDb==right.targetSpectrumDb || right.matchVoice!=2) return 85;
        juce::MemoryBlock state;
        p.getStateInformation(state);
        if(!p.selectMatchVoice(0)) return 86;
        p.setStateInformation(state.getData(),int(state.getSize()));
        if(p.getActiveProfileCopy().matchVoice!=2 || !p.selectMatchVoice(1)) return 87;
        std::cout<<"Stereo cabinet corrections, saved graphs and recall passed\n";
        return 0;
    }
    if (juce::String(argv[1])=="--input-test")
    {
        TubForgeAudioProcessor p;
        p.prepareToPlay(48000,128);
        auto& m=p.inputMatch;
        m.select(-12,true);
        auto run=[&](float peak){
            m.start();
            for(int i=0;i<240000;++i) {
                if(i%128==0)m.block();
                m.process(i%24000==0 ? peak : .0001f);
            }
            return m.finish();
        };
        if(run(.5f)!=1 || std::abs(m.trim.load()+2.9897f)>.01f) return 70;
        m.block();
        for(int i=0;i<2000;++i)m.process(.1f);
        if(std::abs(m.process(.5f)-.35439f)>.001f) return 71;
        if(run(.001f)!=-1 || run(1.f)!=-2 || m.trim.load()>-2.9f) return 72;
        juce::MemoryBlock state;
        p.getStateInformation(state);
        m.reset();
        p.setStateInformation(state.getData(),int(state.getSize()));
        if(!m.enabled.load() || m.trim.load()>-2.9f) return 73;
        p.apvts.getParameter("inputDb")->setValueNotifyingHost(.75f);
        if(m.enabled.load() || m.trim.load()>-2.9f) return 74;
        m.reference.store(-18);
        if(run(.87f)!=1 || m.trim.load()!=-6.f) return 77;
        if(run(.04f)!=1 || m.trim.load()!=0) return 75;
        m.start(); m.edited(); m.block();
        if(m.finish() || m.enabled.load()) return 76;
        std::cout<<"Calibration, clip rejection, recall, manual edit and quiet input passed\n";
        return 0;
    }
    if (juce::String(argv[1])=="--folders-test")
    {
        TubForgeAudioProcessor p;
        const auto stock=juce::String(argv[2]), mine=juce::String(argv[3]);
        juce::String first,second;
        for (const auto& e:p.listPresets())
        {
            if(e.presetKey==stock) first=e.section;
            if(e.presetKey==mine) second=e.section;
        }
        if(first.isEmpty() || second.isEmpty() || first==second || p.resolvePreset("../escape").existsAsFile()) return 31;
        if(!p.loadPresetByName(stock) || p.getCurrentPresetName()!=stock) return 32;
        auto a=p.getActiveProfileCopy().officialNam.modelName;
        if(!p.loadPresetByName(mine) || p.getCurrentPresetName()!=mine) return 33;
        auto b=p.getActiveProfileCopy().officialNam.modelName;
        std::cout<<first<<" / "<<a<<" and "<<second<<" / "<<b<<std::endl;
        return a!=b ? 0 : 34;
    }
    if (juce::String(argv[1])=="--library-test")
    {
        using P=TubForgeAudioProcessor;
        // This test only runs in a fresh isolated bench folder.
        if(!juce::SystemStats::getEnvironmentVariable("TUBFORGE_DOCS_FOLDER",{}).startsWith("TubeForgeBenchLibrary")
           || !P::userFiles(true).isEmpty() || !P::userFiles(false).isEmpty()) return 60;
        juce::File src{juce::String(argv[2])};
        for(bool cab:{false,true})
        {
            auto file=src.getChildFile(cab?"test.wav":"test.nam");
            auto other=src.getChildFile("second").getChildFile(file.getFileName());
            auto added=P::importGear({file,file,other,src.getChildFile("broken"+file.getFileExtension())},cab);
            std::cout<<added.message<<std::endl;
            if(added.added!=2 || added.duplicates!=1 || added.skipped!=1) return 61;
            if(!added.first.hasIdenticalContentTo(file)) return 62;
            const auto folder=added.first.getSiblingFile("High gain").getChildFile("Dark");
            folder.createDirectory();
            const auto nested=folder.getChildFile(file.getFileName());
            if(!added.first.moveFileTo(nested)) return 63;
            if(!P::includeInMatching(nested,false) || P::includedInMatching(nested)) return 64;
            auto gear=cab?P::listCabinets():P::listAmpCaptures();
            auto item=std::find_if(gear.begin(),gear.end(),[&](const auto& e){return e.file==nested;});
            if(item==gear.end() || !item->usable || item->section.isEmpty()) return 65;
        }
        auto p=std::make_unique<P>();
        p->setPlayConfigDetails(2,2,48000,32); p->prepareToPlay(48000,32);
        std::unique_ptr<juce::AudioProcessorEditor> ed(p->createEditor());
        ed->setSize(880,728); ed->setVisible(true);
        for(auto* view:ed->getChildren())
            if(auto* drop=dynamic_cast<juce::FileDragAndDropTarget*>(view))
            {
                for(bool cab:{false,true})
                {
                    auto path=src.getChildFile(cab?"test.wav":"test.nam").getFullPathName();
                    drop->filesDropped({path},cab?510:320,220);
                    juce::MessageManager::getInstance()->runDispatchLoopUntil(700);
                    if(P::userFiles(cab).size()!=2) return 66;
                    const auto prof=p->getActiveProfileCopy();
                    const auto name=juce::String(cab?prof.cabModelName:prof.officialNam.modelName);
                    std::cout<<name<<std::endl;
                    if(!name.contains("High gain/Dark/test")) return 67;
                    auto img=ed->createComponentSnapshot(ed->getLocalBounds());
                    juce::FileOutputStream stream(src.getChildFile(cab?"cab.png":"amp.png"));
                    stream.setPosition(0); stream.truncate();
                    juce::PNGImageFormat().writeImageToStream(img,stream);
                }
                auto find=[&](int kind,juce::String query,juce::String expected){
                    for(auto* c:view->getChildren())
                        if(auto* card=dynamic_cast<RigCard*>(c);card && card->kind==kind && card->title.isNotEmpty()) card->onClick();
                    // Two personal files, one nested, must precede two stock results.
                    int count=0;
                    bool nested=false;
                    for(auto* c:view->getChildren())
                        if(auto* card=dynamic_cast<RigCard*>(c);card && card->title.isEmpty() && card->isVisible()){
                            if(card->imported!=(card->getX()<440)) return false;
                            if(card->imported && card->note.contains("Dark")) nested=true;
                            ++count;
                        }
                    if(count!=4 || !nested) return false;
                    for(auto* c:view->getChildren())
                        if(auto* text=dynamic_cast<juce::TextEditor*>(c);text && text->isVisible()) text->setText(query);
                    juce::MessageManager::getInstance()->runDispatchLoopUntil(150);
                    for(auto* c:view->getChildren())
                        if(auto* card=dynamic_cast<RigCard*>(c);card && card->title.isEmpty() && card->isVisible()
                           && (card->model+" "+card->note).containsIgnoreCase(expected)) return !card->imported;
                    return false;
                };
                if(!find(RigCard::Amp,"clean amps","clean") || !find(RigCard::Amp,"distorted","rock") || !find(RigCard::Amp,"metal","high gain")
                    || !find(RigCard::Cabinet,"BG412S","BG412S")) return 70;
                std::cout<<"Import order, folder badges, stock badge reset and searches passed"<<std::endl;
                return p->saveProfileToFile(src.getChildFile("library.tubforge"))?0:68;
            }
        return 69;
    }
    if (juce::String(argv[1])=="--lights-test")
    {
        auto p=std::make_unique<TubForgeAudioProcessor>();
        p->setPlayConfigDetails(2,2,48000,32);
        p->prepareToPlay(48000,32);
        if(!p->loadProfileFromFile(juce::File(juce::String(argv[2])))) return 50;
        auto set=[&](const char* id,float v){auto* q=p->apvts.getParameter(id);q->setValueNotifyingHost(q->convertTo0to1(v));};
        set("limiter",1); set("limBefore",1); set("rigDrive",2);
        std::unique_ptr<juce::AudioProcessorEditor> ed(p->createEditor());
        ed->setVisible(true);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
        std::array<RigCard*,7> board{};
        for(auto* view:ed->getChildren())
            for(auto* child:view->getChildren())
                if(auto* card=dynamic_cast<RigCard*>(child); card && card->title.isNotEmpty())
                    board[size_t(card->kind)]=card;
        constexpr const char* ids[]{"sgOn","driveOn","ampOn","cabEnabled","eqOn","rvOn","limOn"};
        for(size_t i=0;i<board.size();++i)
        {
            auto* card=board[i];
            if(!card || !card->isVisible() || card->getComponentAt(13,14)!=&card->power
               || card->getComponentAt(card->getWidth()/2,14)!=card) return 51;
            auto* other=board[(i+1)%board.size()];
            if(!other) return 52;
            other->onClick();
            auto* param=p->apvts.getRawParameterValue(ids[i]);
            const float initial=param->load();
            for(int j=0;j<2;++j){
                card->power.triggerClick();
                juce::MessageManager::getInstance()->runDispatchLoopUntil(180);
                if(!other->selected || card->selected || !card->isVisible() ||
                   card->power.getToggleState()!=(param->load()>.5f) ||
                   (initial==param->load())!=(j==1)) return 53;
            }
            std::cout<<ids[i]<<" toggle and restore passed"<<std::endl;
        }
        for(int layout=0;layout<3;++layout)
        {
            set("limiter",layout==0?0.f:1.f);
            set("limBefore",layout==2?1.f:0.f);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
            for(auto* card:board)
            {
                if(!card->isVisible()) continue;
                auto bounds=card->headingBounds();
                if(bounds.intersects(card->power.getBounds()) || bounds.getCentreX()!=card->getWidth()/2
                   || bounds.getBottom()>24 || bounds.getWidth()<=0) return 55;
                for(auto* next:board)
                    if(next!=card && next->isVisible() && next->getBounds().intersects(card->getBounds())) return 56;
            }
            std::cout<<"Layout "<<layout<<" centred, no overlap"<<std::endl;
        }
        board[RigCard::Amp]->onClick();
        auto image=ed->createComponentSnapshot(ed->getLocalBounds());
        juce::FileOutputStream stream{juce::File(juce::String(argv[3]))};
        stream.setPosition(0); stream.truncate();
        return juce::PNGImageFormat().writeImageToStream(image,stream)?0:54;
    }
    if (juce::String(argv[1])=="--hot-test")
    {
        // Render the same hard low-string attack at two output trims. The former
        // 0.94 discontinuity broke proportionality before the linked limiter.
        auto render=[&](float trim,bool limit,bool bypass,std::vector<float>& out) {
            auto proc=std::make_unique<TubForgeAudioProcessor>();
            auto& p=*proc;
            p.setPlayConfigDetails(2,2,48000,32);
            p.prepareToPlay(48000,32);
            if(!p.loadProfileFromFile(juce::File(juce::String(argv[2])))) return false;
            auto set=[&](const char* id,float value){
                auto* param=p.apvts.getParameter(id);
                param->setValueNotifyingHost(param->convertTo0to1(value));
            };
            set("outputDb",trim); set("sgOn",0); set("rvOn",0); set("limBefore",0);
            set("limiter",1); set("limOn",limit?1.f:0.f); set("limCeiling",-1);
            if(bypass) for(auto id:{"ampOn","cabEnabled","driveOn","eqOn"}) set(id,0);
            juce::AudioBuffer<float> b(2,32);
            juce::MidiBuffer midi;
            for(int k=0;k<750;k++){
                for(int i=0;i<32;i++){
                    const double t=(32*k+i)/48000.;
                    const float di=float(.98*std::sin(2*juce::MathConstants<double>::pi*61.74*t)*std::exp(-2*t));
                    b.setSample(0,i,di); b.setSample(1,i,di);
                    if(bypass) out.push_back(di);
                }
                p.processBlock(b,midi);
                const auto db=20*std::log10(b.getMagnitude(0,32)+1e-5f);
                if(std::abs(db-p.getOutputLevelDb())>.001f) return false;
                for(int i=0;i<32;i++){
                    float y=b.getSample(0,i);
                    if(!std::isfinite(y) || (bypass && std::abs(y-out[size_t(32*k+i)])>.0001f)) return false;
                    if(!bypass) out.push_back(y);
                }
            }
            return true;
        };
        std::vector<float> a,b,c,d;
        if(!render(0,false,false,a)||!render(12,false,false,b)||!render(12,true,false,c)||!render(0,false,true,d)) return 40;
        float error=0,peak=0,limited=0;
        for(size_t i=0;i<a.size();++i){
            error=std::max(error,std::abs(a[i]*juce::Decibels::decibelsToGain(12.f)-b[i]));
            peak=std::max(peak,std::abs(b[i]));
            limited=std::max(limited,std::abs(c[i]));
        }
        std::cout<<"48 kHz / 32 frames, peak "<<peak<<", gain error "<<error<<", limited "<<limited<<std::endl;
        return peak>.94f && error<.001f && limited<=.89126f ? 0 : 41;
    }
    if (juce::String(argv[1])=="--rig-test")
    {
        TubForgeAudioProcessor p;
        p.prepareToPlay(48000,512);
        if(!p.loadPresetByName("Killswitch Engage - Atonement (I Am Broken Too)")) return 10;
        auto cabs=p.listCabinets();
        if(cabs.size()<30 || p.listAmpCaptures().size()<40) return 11;
        for(auto& c:cabs) if(!p.loadCustomCabIrFile(c.file)) return 12;
        auto set=[&](const char* id,float v){auto* q=p.apvts.getParameter(id);q->setValueNotifyingHost(q->convertTo0to1(v));};
        juce::File f{juce::String(argv[3])};
        // A fit from the Python engine contains native pedal controls only.
        auto fit=juce::JSON::parse(p.resolvePreset("Killswitch Engage - Atonement (I Am Broken Too)"));
        auto* obj=fit.getDynamicObject();
        if (!obj) return 18;
        obj->removeProperty("rigParameters");
        obj->setProperty("rigDrive",2); obj->setProperty("pedalGain",.12);
        obj->setProperty("pedalTone",.87); obj->setProperty("pedalLevel",.68);
        obj->setProperty("eq100",-.4);
        auto matches=[&]{
            auto get=[&](const char* id){return p.apvts.getRawParameterValue(id)->load();};
            return std::abs(get("eq100")+.4f)<.001f && get("rigDrive")==2 && std::abs(get("pedalGain")-.12f)<.001f
                && std::abs(get("pedalTone")-.87f)<.001f && std::abs(get("pedalLevel")-.68f)<.001f;
        };
        if(!f.replaceWithText(juce::JSON::toString(fit)) || !p.loadProfileFromFile(f) || !matches()) return 19;
        set("limBefore",1); set("eq250",2);
        if(!p.loadCustomCabIrFile(cabs.back().file) || !matches()) return 20;
        if(!p.saveProfileToFile(f)) return 13;
        set("rigDrive",0); set("pedalGain",1); set("pedalTone",0); set("pedalLevel",0);
        if(!p.loadProfileFromFile(f) || !matches()) return 14;
        tubforge::RigEffects fx;
        fx.limiting=true; fx.ceiling=.8f; fx.release=.05f;
        float l[]{4,-1},r[]{2,-8};
        fx.limit(l,r,2);
        if(std::abs(l[0]-.8f)>.00001 || std::abs(r[0]-.4f)>.00001 || std::abs(r[1]+.8f)>.00001) return 15;
        std::cout<<"Cabinet bank, state and linked limiter passed"<<std::endl;
        if(argc>4){
            juce::String err;
            if(!p.loadDiFile(juce::File(juce::String(argv[2])),err)) return 16;
            auto current=p.getActiveProfileCopy();
            p.startTrainAmp({},juce::String(current.officialNam.modelName));
            while(p.isCapturing()) juce::Thread::sleep(200);
            std::cout<<p.getCaptureStatus()<<std::endl;
            auto result=p.getActiveProfileCopy();
            if(!p.getCaptureStatus().startsWith("Trained") || !result.noiseTrained || result.cabModelName!=current.cabModelName) return 17;
        }
        return 0;
    }
    if (juce::String(argv[1]) == "--reverb-test")
        return runReverbTest(argc, argv);
    if (juce::String(argv[1]) == "--amp-test")
        return runAmpTest(argc, argv);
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
    if (const auto lm = juce::SystemStats::getEnvironmentVariable("TF_LEVEL_MATCH", {}); lm.isNotEmpty())
        setParam("levelMatch", lm.getIntValue() != 0 ? 1.0f : 0.0f);
    if (const auto mo = juce::SystemStats::getEnvironmentVariable("TF_MASTER_OUT", {}); mo.isNotEmpty())
        setParam("masterOut", mo.getFloatValue());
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
