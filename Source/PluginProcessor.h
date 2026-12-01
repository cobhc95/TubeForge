#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include "dsp/AmpProfile.h"
#include "dsp/TubeAmpEngine.h"
#include "dsp/ToneMatcher.h"
#include "gate/SmartGate.h"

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

class TubForgeAudioProcessor : public juce::AudioProcessor
{
public:
    TubForgeAudioProcessor();
    ~TubForgeAudioProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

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
    void startCapture(tubforge::TargetMode mode = tubforge::TargetMode::Auto, bool fastEngine = false);
    bool isCapturing() const noexcept { return isCapturing_.load(); }
    float getCaptureProgress() const noexcept { return captureProgress_.load(); }
    juce::String getCaptureStatus() const;

    bool hasDiLoaded() const;
    bool hasTargetLoaded() const;
    juce::String getDiLabel() const;
    juce::String getTargetLabel() const;

    tubforge::AmpCaptureProfile getActiveProfileCopy() const;

    // Save / load .tubforge capture file or custom .wav Cabinet IR
    bool saveProfileToFile(const juce::File& file) const;
    bool loadProfileFromFile(const juce::File& file);
    bool loadCustomCabIrFile(const juce::File& file);

    // Presets: every matched song is a .tubforge file in Documents/TubeForge - Unified/Presets
    static juce::File getPresetsDirectory();
    static juce::File getStockPresetsDirectory();
    static juce::StringArray listPresetNames();
    bool loadPresetByName(const juce::String& name);
    juce::String getCurrentPresetName() const;

    // Metering
    float getInputLevelDb() const noexcept { return inputLevelDb_.load(); }
    float getOutputLevelDb() const noexcept { return outputLevelDb_.load(); }

    // Smart Gate (Gate tab): on the DI, before the amp.  Off by default = the v1.2 signal path.
    tubforge::SmartGate& getSmartGate() noexcept { return smartGate_; }

    // Tuner: copies the newest n samples of the DI (before the gate) into dst; returns n, or 0 if not enough yet
    int readTunerInput(float* dst, int n) const noexcept;

    juce::AudioProcessorValueTreeState apvts;

private:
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

    // Real-time DSP (mono guitar -> dual-mono stereo)
    tubforge::TubeAmpEngine ampEngine_;
    tubforge::SmartGate smartGate_;
    static constexpr uint32_t kTunerRing = 1u << 16;               // 1.4 s at 48 kHz
    std::array<float, kTunerRing> tunerRing_ {};
    std::atomic<uint32_t> tunerWrite_ { 0 };
    std::atomic<bool> profileDirty_ { false };

    mutable std::mutex profileMutex_;
    tubforge::AmpCaptureProfile activeProfile_;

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
