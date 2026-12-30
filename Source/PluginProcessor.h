#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include "dsp/AmpProfile.h"
#include "dsp/TubeAmpEngine.h"
#include "dsp/RigEffects.h"
#include "dsp/InputMatch.h"
#include "dsp/ToneMatcher.h"
#include "gate/SmartGateParams.h"
#include "reverb/RoomReverb.h"

#include <array>
#include <atomic>
#include <mutex>
#include <thread>

// Audio for the two previews, already at the host's sample rate (built off the audio thread, never changed after).
struct PreviewAudio
{
    std::vector<float> left, right;     // right empty = mono
    double sampleRate = 44100.0;
    int length() const noexcept { return static_cast<int>(left.size()); }
};

// Waveform overview of a loaded file: peak per bin, 0..1.
struct WaveformPeaks
{
    std::vector<float> peaks;
    double seconds = 0.0;
};

class TubForgeAudioProcessor : public juce::AudioProcessor, private juce::AudioProcessorValueTreeState::Listener
{
public:
    TubForgeAudioProcessor();
    ~TubForgeAudioProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    // the program of its own (TubeForge.exe) plays through ASIO, past the Windows mixer: it sets this from the Windows
    // volume and mute, and the output follows (the OUT meter still shows the rig's own level).  Stays 1 in a DAW.
    void setListenGain(float g) noexcept { listenGain_.store(g, std::memory_order_relaxed); }
private:
    std::atomic<float> listenGain_ { 1.0f };
    float listenGainNow_ = 1.0f;
    // Limiter (the "limiter" switch): the last stage of the rig, no look-ahead so no delay.  limGain_ is the audio thread's gain.
    std::atomic<float> *ampOn_{}, *limOn_{}, *driveOn_{};
    std::atomic<float> *ampOnR_{}, *driveOnR_{}, *stereoMode_{};
    std::atomic<float>* limiterRef_ = nullptr;
    tubforge::RigEffects rig_, rigR_;
    bool lastEq_ = true, lastEqR_ = true;
    std::atomic<float> reduction_ {0};
public:

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.02; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    // Audio loading & live DI recording
    bool loadDiFile(const juce::File& file, juce::String& outError);
    bool loadTargetFile(const juce::File& file, juce::String& outError);

    void startDiRecording();
    void stopDiRecording();
    void clearDi();                             // remove the DI (a file or a recording added by accident)
    void clearSong();
    bool isRecordingDi() const noexcept { return isRecordingDi_.load(); }
    static constexpr double kMaxDiRecordSec = 60.0;      // REC DI keeps up to 1 minute (a capture uses the first 45 s), then stops and keeps it
    bool isDiRecordingFull() const noexcept { return isRecordingDi_.load() && recWritePos_.load() >= recBuffer_.size(); }
    float getRecordedDiSeconds() const noexcept;

    // Previews: the DI through the rig (replaces the live input), or the selected part of the song straight out.
    enum PreviewKind { kPreviewNone = 0, kPreviewDi = 1, kPreviewSong = 2 };
    void playPreview(int kind);                 // starts kind, stops the other; kPreviewNone stops
    int getPlayingPreview() const noexcept { return previewPlaying_.load(); }
    void freeRetiredPreviews();                 // message thread, from the editor's timer

    // Waveforms and the song selection (seconds in the song file)
    WaveformPeaks getDiPeaks() const;
    WaveformPeaks getSongPeaks() const;
    double getSelectionStart() const noexcept { return selStart_.load(); }
    double getSelectionEnd() const noexcept { return selEnd_.load(); }
    void setSelection(double startSec, double endSec, bool byUser);   // clamped to the limits below
    static constexpr double kMinSelectionSec = 15.0;   // the engine's 14 s amp-selector window, plus its 0.1 s analysis frame
    static constexpr double kMaxSelectionSec = 45.0;   // the engine reads at most --seconds 45 of DI and song

    // Tone capture (the neural engine; the fast C++ matcher only when the Python engine is missing)
    // mode: what the song is (Auto detects it).  fastEngine: the built-in C++ matcher (seconds) instead of the
    // neural engine (minutes); the fast matcher is also used when the neural engine cannot be found.
    void startCapture(tubforge::TargetMode mode = tubforge::TargetMode::Auto, bool fastEngine = false, bool matchStockLevel = true);
    // Measures the currently loaded preset through the active signal chain, aligns its output gain to the stock
    // reference loudness, updates the active profile, and overwrites the preset file on disk if it is a personal preset.
    bool applyMatchedLevelToCurrentPreset(juce::String& outMessage);
    // dB offset currently applied by the master level-match toggle for the active preset (0 when already matched).
    float getLevelMatchOffsetDb() const;
    // Runs today's engine again on a preset's kept source (its DI, the part of the song, the separated guitar) and
    // saves the result beside it as "<name> retrained".  Progress and result show as the capture status.
    void startRetrain(const juce::String& presetName);
    static juce::File getSourcesDirectory();                       // Documents/<TubeForge>/Capture Sources (*.tubsource)
    static juce::File findCaptureSource(const juce::File& preset);  // the preset's source file, or a file that does not exist
    bool isCapturing() const noexcept { return isCapturing_.load(); }
    float getCaptureProgress() const noexcept { return captureProgress_.load(); }
    juce::String getCaptureStatus() const;

    bool hasDiLoaded() const;
    bool hasTargetLoaded() const;
    juce::String getDiLabel() const;
    juce::String getTargetLabel() const;

    tubforge::AmpCaptureProfile getActiveProfileCopy(int channel = 0) const;

    // Save / load .tubforge capture file or custom .wav Cabinet IR
    bool saveProfileToFile(const juce::File& file) const;
    bool loadProfileFromFile(const juce::File& file);
    bool loadCustomCabIrFile(const juce::File& file, int channel = 0);

    bool isStereoMode() const noexcept { return stereoMode_ != nullptr && stereoMode_->load() > 0.5f; }
    void setStereoMode(bool enabled);

    // Presets: every matched song is a .tubforge file in Documents/TubeForge - Unified/Presets
    static juce::File libraryRoot();
    static juce::File getPresetsDirectory();
    static juce::File getStockPresetsDirectory();

    // Captures: the amps the engine can pick from.  Stock = the Captures pack that ships with the engine;
    // yours = .nam files in getUserAmpsDirectory() (Documents\TubeForge\Captures\My amps).
    struct CaptureEntry
    {
        juce::String name, kind, from;     // from: "Stock - <author>" or "Yours"
        juce::File file;
        bool usable = true;
        juce::String why;                  // when not usable
        juce::String engine;               // presets: the engine version that trained it (empty: before versions were written)
        bool hasSource = false;            // presets: its capture source is on this PC, so it can be retrained
        juce::String embeddedDrive;
        juce::String presetKey, section; // file identity and display heading are separate
    };
    // Unmatched amps: any amp of the list played as it is, with no song to match.  It gets a default cabinet and a level
    // set from a test signal at once; "train" runs the capture engine's noise training on the DI that is loaded and saves
    // the result as a preset ("<amp> (trained)").  Both are for the amp list on the Captures tab.
    void playAmpUnmatched(const juce::File& nam, const juce::String& displayName, int channel = 0);       // background; status shows the result
    void startTrainAmp(const juce::File& nam, const juce::String& displayName, int channel = 0);
    float gainReduction() const { return reduction_.load(); }
    static std::vector<CaptureEntry> listCabinets();
    static std::array<float, tubforge::kCabIrLength> makeDefaultCabIr(double sr);
    static juce::File getUserAmpsDirectory();
    static juce::File getUserCabinetsDirectory();
    static juce::Array<juce::File> userFiles(bool cabinets);
    struct ImportResult
    {
        juce::File first;
        int added=0, duplicates=0, skipped=0;
        juce::String message;
    };
    static ImportResult importGear(const juce::Array<juce::File>& files, bool cabinets);
    static bool includedInMatching(const juce::File&);
    static bool includeInMatching(const juce::File&,bool);
    static std::vector<CaptureEntry> listAmpCaptures();
    static std::vector<CaptureEntry> listPresets(bool details=true);
    static bool checkNamFile(const juce::File& f, juce::String& why);
    static juce::File resolvePreset(const juce::String& key);
    static constexpr const char* kDefaultPresetName = "stock:Killswitch Engage - Atonement (I Am Broken Too)";
    bool loadPresetByName(const juce::String& name);
    juce::String getCurrentPresetName() const;
    bool selectMatchVoice(int index);

    // Programs: the whole program in one file (every knob of every tab, the amp and its preset name, the learned
    // gate noise), in Documents\TubeForge\Programs.  Separate from the amp presets: picking an amp changes the amp only.
    static juce::File getProgramsDirectory();
    static juce::StringArray listProgramNames();
    bool saveProgram(const juce::String& name);
    bool loadProgram(const juce::String& name);

    // Metering
    // the program of its own reports the interface's input level from before its STANDBY switch, so the IN meter shows
    // the guitar while the rig does not hear it yet; in a DAW this stays at -100 and the IN meter shows the track
    float getInputLevelDb() const noexcept { return std::max(inputLevelDb_.load(), deviceInputDb_.load(std::memory_order_relaxed)); }
    void setDeviceInputLevelDb(float db) noexcept { deviceInputDb_.store(db, std::memory_order_relaxed); }
private:
    std::atomic<float> deviceInputDb_ { -100.0f };
public:
    float getOutputLevelDb() const noexcept { return outputLevelDb_.load(); }

    // Smart Gate (Gate tab): on the DI, before the amp.  Off by default = the v1.2 signal path.
    tubforge::SmartGate& getSmartGate() noexcept { return smartGate_; }
    float getPresetGateRange() const noexcept { return presetGateRange_.load(); }
    tubforge::TubeAmpEngine& getAmpEngine(int channel = 0) noexcept { return channel == 1 ? ampEngineR_ : ampEngine_; }       // bench only

    // Tuner: copies the newest n samples of the DI (before the gate) into dst; returns n, or 0 if not enough yet
    int readTunerInput(float* dst, int n) const noexcept;

    std::atomic<float>* mainInput_=nullptr;
    std::atomic<float>* mainOutput_=nullptr;
    juce::SmoothedValue<float> inTrim_,outTrim_;
    std::atomic<bool> voiceCabDirty_{false}, voiceCabDirtyR_{false};
    tubforge::InputMatch inputMatch;
    void parameterChanged(const juce::String&,float) override { inputMatch.edited(); }
    void storeInputMatch(juce::XmlElement&) const;
    void restoreInputMatch(const juce::XmlElement&);
    juce::AudioProcessorValueTreeState apvts;

    // Reverb (Reverb tab): the last stage, after the amp; off by default
    tubforge::reverb::Display getReverbDisplay() const { return reverb_.display(); }
    bool isReverbReady() const noexcept { return reverb_.isReady(); }

private:
    tubforge::reverb::RoomReverb reverb_ { apvts };
    std::vector<float> rvRig_, rvRigR_, rvGain_, rvSongL_, rvSongR_;      // preview path scratch (prepareToPlay)
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    static bool readAudioFile(juce::AudioFormatManager& fm, const juce::File& file,
                              tubforge::StereoAudioBuffer& outBuf, juce::String& outError);
    static juce::var profileToJson(const tubforge::AmpCaptureProfile& p);
    static bool jsonToProfile(const juce::var& v, tubforge::AmpCaptureProfile& out);
    static juce::File findProjectRoot();
    static bool writeTempMonoWav(const juce::File& outFile, const std::vector<float>& samples, double sr);
    static juce::File findPython(const juce::File& root);
    void setStatus(const juce::String& s);
    std::atomic<double> hostRate_ { 44100.0 };
    std::atomic<bool> shuttingDown_ { false };

    juce::AudioFormatManager formatManager_;

    // Real-time DSP (mono guitar -> mono or true dual-rig stereo)
    tubforge::TubeAmpEngine ampEngine_, ampEngineR_;
    tubforge::SmartGate smartGate_;
    std::unique_ptr<tubforge::gateparams::Refs> gateRefs_;      // set in the constructor
    std::vector<float> sgPost_;                                 // the gate's opening, delayed by the amp's latency
    uint32_t sgPostPos_ = 0;
    static constexpr uint32_t kTunerRing = 1u << 16;               // 1.4 s at 48 kHz
    std::array<float, kTunerRing> tunerRing_ {};
    std::atomic<uint32_t> tunerWrite_ { 0 };
    std::atomic<bool> profileDirty_ { false }, profileDirtyR_ { false };
    void markProfileChanged(int channel = 0);                    // after every change of activeProfile_ / activeProfileR_
    std::atomic<uint32_t> profileGen_ { 0 };                    // counts those changes
    std::mutex stateJsonMutex_;                                  // the profile as JSON for the host's state, kept until it changes
    juce::String stateJson_, stateJsonR_;
    uint32_t stateJsonGen_ = 0;
    void adoptActiveProfile(int channel = 0);                    // amp engine and gate range take over activeProfile_
    bool applyVoiceToChannel(const tubforge::AmpCaptureProfile& src, int voiceIndex, int channel);
    void syncRightFromLeftParams();
    int savedMonoVoice_ = 0;
    bool rightCustomized_ = false;
    std::array<std::atomic<float>*, 10> ampRefs_ {}, ampRefsR_ {}; // the amp's knobs, in UserToneControls order (looked up once)
    std::atomic<float>* levelMatchRef_ = nullptr;
    float calibrateChannelOutputGain(const tubforge::AmpCaptureProfile& prof, int channel) const;
    static float calibratePresetOutputGain(const tubforge::AmpCaptureProfile& prof, int driveModel,
                                           float pedalGain, float pedalTone, float pedalLevel,
                                           const std::array<float, 6>& eqDb,
                                           const std::array<float, 32>* eq32Db = nullptr,
                                           float cabLowHz = 20.0f, float cabHighHz = 20000.0f,
                                           float cabLevelDb = 0.0f);
    tubforge::UserToneControls lastControls_, lastControlsR_;      // what each amp engine was last given
    std::atomic<float> presetGateRange_ { 0.0f };               // Smart Gate range the loaded capture asks for (0 = standard)

    mutable std::mutex profileMutex_;
    tubforge::AmpCaptureProfile activeProfile_, activeProfileR_;

    mutable std::mutex audioFilesMutex_;
    tubforge::StereoAudioBuffer diBuffer_;
    tubforge::StereoAudioBuffer targetBuffer_;
    juce::File diSourceFile_;
    juce::File targetSourceFile_;
    bool diIsLiveRecording_ = false;
    juce::String diLabel_;
    juce::String targetLabel_;

    // ---- previews and waveforms
    void rebuildDiPreview();                    // background: peaks + host-rate copy of the DI
    void rebuildSongPreview();                  // background: peaks + host-rate copy of the song
    void startRiffSearch();                     // background: where is the DI's riff in the song?
    void publishPreview(std::atomic<PreviewAudio*>& slot, std::unique_ptr<PreviewAudio> next);
    static std::unique_ptr<PreviewAudio> makePreview(const tubforge::StereoAudioBuffer& src, double hostRate);
    static WaveformPeaks makePeaks(const tubforge::StereoAudioBuffer& src, int bins);

    juce::ThreadPool worker_ { 1 };             // all file work that must not block the window or the audio
    std::atomic<int> diGeneration_ { 0 }, songGeneration_ { 0 };
    std::atomic<bool> selectionMovedByUser_ { false };

    std::atomic<PreviewAudio*> diPreview_ { nullptr };
    std::atomic<PreviewAudio*> songPreview_ { nullptr };
    std::mutex retiredMutex_;                   // message/worker threads only; never taken by the audio thread
    std::vector<std::pair<std::unique_ptr<PreviewAudio>, juce::int64>> retired_;
    std::atomic<juce::int64> blocksDone_ { 0 };

    std::atomic<int> previewRequest_ { kPreviewNone };
    std::atomic<int> previewRequestSeq_ { 0 };
    std::atomic<int> previewPlaying_ { kPreviewNone };
    // audio thread only
    int pvSeenSeq_ = 0, pvKind_ = kPreviewNone, pvNextKind_ = kPreviewNone;
    juce::int64 pvPos_ = 0, pvEnd_ = 0;
    const PreviewAudio* pvSource_ = nullptr;
    float pvGain_ = 0.0f;
    bool pvFadingOut_ = false;

    std::atomic<double> selStart_ { 0.0 }, selEnd_ { 0.0 };
    mutable std::mutex peaksMutex_;
    WaveformPeaks diPeaks_, songPeaks_;

    // Live DI recording buffer (pre-allocated up to 60s on prepareToPlay)
    std::atomic<bool> isRecordingDi_ { false };
    std::vector<float> recBuffer_;
    std::atomic<size_t> recWritePos_ { 0 };
    double currentSampleRate_ = 44100.0;

    // Background capture worker
    std::atomic<bool> isCapturing_ { false };
    std::atomic<float> captureProgress_ { 0.0f };
    mutable std::mutex statusMutex_;
    juce::String captureStatus_ { "Load or record your DI, load a song, then click Capture tone." };
    std::thread captureThread_;
    juce::String currentPresetName_;

    std::atomic<float> inputLevelDb_ { -60.0f };
    std::atomic<float> outputLevelDb_ { -60.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TubForgeAudioProcessor)
};
