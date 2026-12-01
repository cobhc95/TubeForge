#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "gate/SmartGateParams.h"

#include <cmath>
#include <numeric>

TubForgeAudioProcessor::TubForgeAudioProcessor()
    : AudioProcessor(BusesProperties()
          .withInput("Input", juce::AudioChannelSet::stereo(), true)
          .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      apvts(*this, nullptr, "PARAMETERS", createParameterLayout())
{
    formatManager_.registerBasicFormats();
    ampEngine_.prepare(44100.0);
    ampEngine_.setProfile(activeProfile_);
}

TubForgeAudioProcessor::~TubForgeAudioProcessor()
{
    shuttingDown_.store(true);
    worker_.removeAllJobs(true, 15000);
    if (captureThread_.joinable())
        captureThread_.join();
    delete diPreview_.exchange(nullptr);
    delete songPreview_.exchange(nullptr);
}

juce::AudioProcessorValueTreeState::ParameterLayout TubForgeAudioProcessor::createParameterLayout()
{
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> params;

    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("inputDb", 1), "Input", juce::NormalisableRange<float>(-18.0f, 18.0f, 0.1f), 0.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("gainScale", 1), "Gain", juce::NormalisableRange<float>(0.25f, 2.5f, 0.01f, 0.7f), 1.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("tightOffset", 1), "Tight", juce::NormalisableRange<float>(-100.0f, 200.0f, 1.0f), 0.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("bassDb", 1), "Bass", juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("midDb", 1), "Mid", juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("trebleDb", 1), "Treble", juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("presenceDb", 1), "Presence", juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("gateDb", 1), "Gate", juce::NormalisableRange<float>(-90.0f, -20.0f, 0.5f), -58.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("outputDb", 1), "Output", juce::NormalisableRange<float>(-24.0f, 12.0f, 0.1f), 0.0f));
    params.push_back(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID("cabEnabled", 1), "Cab IR", true));
    tubforge::gateparams::add(params, false);          // Gate tab, off by default

    return { params.begin(), params.end() };
}

void TubForgeAudioProcessor::prepareToPlay(double sampleRate, int /*samplesPerBlock*/)
{
    currentSampleRate_ = (sampleRate > 8000.0) ? sampleRate : 44100.0;
    ampEngine_.prepare(currentSampleRate_);
    smartGate_.prepare(currentSampleRate_);
    {
        std::lock_guard<std::mutex> lock(profileMutex_);
        tubforge::fitCabToRate(activeProfile_, currentSampleRate_);     // matched cabinet rebuilt for the host's rate
        ampEngine_.setProfile(activeProfile_);
    }
    // Pre-allocate 60 seconds of live DI recording buffer (no allocations on audio thread)
    recBuffer_.assign(static_cast<size_t>(currentSampleRate_ * 60.0), 0.0f);
    recWritePos_.store(0);

    // previews are kept at the host's rate: rebuild them (in the background) when the rate changes
    const double oldRate = hostRate_.exchange(currentSampleRate_);
    if (oldRate != currentSampleRate_)
    {
        rebuildDiPreview();
        rebuildSongPreview();
    }
}

void TubForgeAudioProcessor::releaseResources()
{
    ampEngine_.reset();
}

bool TubForgeAudioProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    const auto in = layouts.getMainInputChannelSet();
    if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo())
        return false;
    if (in != juce::AudioChannelSet::mono() && in != juce::AudioChannelSet::stereo())
        return false;
    return true;
}

void TubForgeAudioProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    if (profileDirty_.exchange(false))
    {
        std::unique_lock<std::mutex> lock(profileMutex_, std::try_to_lock);
        if (lock.owns_lock())
            ampEngine_.setProfile(activeProfile_);
        else
            profileDirty_.store(true);
    }
    if (getLatencySamples() != ampEngine_.latencySamples())
        setLatencySamples(ampEngine_.latencySamples());

    tubforge::UserToneControls ctrl;
    ctrl.inputDb = apvts.getRawParameterValue("inputDb")->load();
    ctrl.gainScale = apvts.getRawParameterValue("gainScale")->load();
    ctrl.tightHzOffset = apvts.getRawParameterValue("tightOffset")->load();
    ctrl.bassDb = apvts.getRawParameterValue("bassDb")->load();
    ctrl.midDb = apvts.getRawParameterValue("midDb")->load();
    ctrl.trebleDb = apvts.getRawParameterValue("trebleDb")->load();
    ctrl.presenceDb = apvts.getRawParameterValue("presenceDb")->load();
    ctrl.gateDb = apvts.getRawParameterValue("gateDb")->load();
    ctrl.outputDb = apvts.getRawParameterValue("outputDb")->load();
    ctrl.cabEnabled = apvts.getRawParameterValue("cabEnabled")->load() > 0.5f;
    ampEngine_.setUserControls(ctrl);
    smartGate_.setParams(tubforge::gateparams::read(apvts));

    const int numSamples = buffer.getNumSamples();
    const int numInCh = getTotalNumInputChannels();
    const int numOutCh = getTotalNumOutputChannels();

    const float* inL = (numInCh > 0) ? buffer.getReadPointer(0) : nullptr;
    const float* inR = (numInCh > 1) ? buffer.getReadPointer(1) : nullptr;
    float* outL = (numOutCh > 0) ? buffer.getWritePointer(0) : nullptr;
    float* outR = (numOutCh > 1) ? buffer.getWritePointer(1) : nullptr;

    const bool recording = isRecordingDi_.load();
    size_t recPos = recWritePos_.load();
    const size_t recCap = recBuffer_.size();

    float inPeak = 0.0f;
    float outPeak = 0.0f;

    // ---- previews: adopt a new play/stop request from the window
    const double rate = currentSampleRate_;
    auto previewSlot = [this](int kind) -> PreviewAudio* {
        return kind == kPreviewDi ? diPreview_.load(std::memory_order_acquire)
             : kind == kPreviewSong ? songPreview_.load(std::memory_order_acquire) : nullptr;
    };
    auto startPreview = [&](int kind) {
        pvKind_ = kPreviewNone; pvFadingOut_ = false; pvGain_ = 0.0f; pvNextKind_ = kPreviewNone;
        auto* p = previewSlot(kind);
        if (p != nullptr && p->length() > 0)
        {
            juce::int64 s = 0, e = p->length();
            if (kind == kPreviewSong)
            {
                s = juce::jlimit<juce::int64>(0, e, static_cast<juce::int64>(selStart_.load() * p->sampleRate));
                e = juce::jlimit<juce::int64>(s, e, static_cast<juce::int64>(selEnd_.load() * p->sampleRate));
            }
            if (e - s > 64) { pvKind_ = kind; pvSource_ = p; pvPos_ = s; pvEnd_ = e; }
        }
        previewPlaying_.store(pvKind_);
    };
    if (const int seq = previewRequestSeq_.load(std::memory_order_acquire); seq != pvSeenSeq_)
    {
        pvSeenSeq_ = seq;
        const int req = previewRequest_.load();
        if (pvKind_ != kPreviewNone) { pvFadingOut_ = true; pvNextKind_ = req; }   // fade the current one out first
        else startPreview(req);
    }
    bool sourceGone = false;                       // a new file replaced the one playing: fade out within this block
    if (pvKind_ != kPreviewNone && previewSlot(pvKind_) != pvSource_)
    {
        sourceGone = true; pvFadingOut_ = true; pvNextKind_ = kPreviewNone;
    }

    uint32_t tw = tunerWrite_.load(std::memory_order_relaxed);   // tuner: the DI goes into its ring as it comes in

    if (pvKind_ == kPreviewNone)
    {
    // ---- no preview: exactly the v1.2 signal path
    for (int i = 0; i < numSamples; ++i)
    {
        // Guitar DI is typically on Left (Ch 1), or mono summed if stereo input
        float di = 0.0f;
        if (inL != nullptr && inR != nullptr)
            di = (std::abs(inR[i]) > 1e-6f) ? 0.5f * (inL[i] + inR[i]) : inL[i];
        else if (inL != nullptr)
            di = inL[i];

        inPeak = std::max(inPeak, std::abs(di));

        if (recording && recPos < recCap)
            recBuffer_[recPos++] = di;
        tunerRing_[tw++ & (kTunerRing - 1)] = di;

        const float wet = ampEngine_.processSample(smartGate_.processSample(di));     // gate off = di unchanged
        outPeak = std::max(outPeak, std::abs(wet));

        if (outL != nullptr) outL[i] = wet;
        if (outR != nullptr) outR[i] = wet;
    }
    }
    else
    {
    // ---- a preview is playing: the DI replaces the live input, or the song replaces the rig's output
    const float step = 1.0f / static_cast<float>(std::max(32.0, 0.006 * rate));     // 6 ms fades: no clicks
    const float stepFast = sourceGone ? std::max(step, 1.0f / static_cast<float>(std::max(1, numSamples))) : step;
    const auto* src = pvSource_;
    const juce::int64 fadeLen = static_cast<juce::int64>(1.0f / step) + 1;
    for (int i = 0; i < numSamples; ++i)
    {
        float live = 0.0f;
        if (inL != nullptr && inR != nullptr)
            live = (std::abs(inR[i]) > 1e-6f) ? 0.5f * (inL[i] + inR[i]) : inL[i];
        else if (inL != nullptr)
            live = inL[i];

        if (recording && recPos < recCap)
            recBuffer_[recPos++] = live;

        float pl = 0.0f, pr = 0.0f;
        if (pvKind_ != kPreviewNone)
        {
            if (!pvFadingOut_ && pvEnd_ - pvPos_ <= fadeLen) pvFadingOut_ = true;     // ease out at the end
            pvGain_ = pvFadingOut_ ? std::max(0.0f, pvGain_ - stepFast) : std::min(1.0f, pvGain_ + step);
            if (pvPos_ < pvEnd_ && pvPos_ < src->length())
            {
                const auto k = static_cast<size_t>(pvPos_);
                pl = src->left[k];
                pr = src->right.empty() ? pl : src->right[k];
                ++pvPos_;
            }
        }
        const float g = pvGain_;
        const float di = (pvKind_ == kPreviewDi) ? live + g * (pl - live) : live;
        inPeak = std::max(inPeak, std::abs(di));
        tunerRing_[tw++ & (kTunerRing - 1)] = di;

        const float wet = ampEngine_.processSample(smartGate_.processSample(di));
        float oL = wet, oR = wet;
        if (pvKind_ == kPreviewSong) { oL = wet + g * (pl - wet); oR = wet + g * (pr - wet); }
        outPeak = std::max(outPeak, std::max(std::abs(oL), std::abs(oR)));
        if (outL != nullptr) outL[i] = oL;
        if (outR != nullptr) outR[i] = oR;

        if (pvKind_ != kPreviewNone && pvFadingOut_ && pvGain_ <= 0.0f)
        {
            const int next = pvNextKind_;
            pvKind_ = kPreviewNone;
            previewPlaying_.store(kPreviewNone);
            if (next != kPreviewNone && !sourceGone)
            {
                startPreview(next);                       // switch: the new one fades in from here
                src = pvSource_;
            }
        }
    }
    }

    tunerWrite_.store(tw, std::memory_order_release);

    if (recording)
    {
        recWritePos_.store(recPos);
        if (recPos >= recCap)
            isRecordingDi_.store(false);
    }

    inputLevelDb_.store(20.0f * std::log10(inPeak + 1e-5f));
    outputLevelDb_.store(20.0f * std::log10(outPeak + 1e-5f));
    blocksDone_.fetch_add(1, std::memory_order_release);     // lets replaced preview buffers be freed safely
}

bool TubForgeAudioProcessor::readAudioFile(
    juce::AudioFormatManager& fm,
    const juce::File& file,
    tubforge::StereoAudioBuffer& outBuf,
    juce::String& outError)
{
    std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(file));
    if (reader == nullptr)
    {
        outError = "Unsupported audio format: " + file.getFileName();
        return false;
    }

    // Cap reading to 5 minutes to keep memory bounded
    const juce::int64 maxFrames = static_cast<juce::int64>(reader->sampleRate * 300.0);
    const int numFrames = static_cast<int>(std::min<juce::int64>(reader->lengthInSamples, maxFrames));
    if (numFrames < 2048)
    {
        outError = "Audio file is too short.";
        return false;
    }

    const int numCh = std::min<int>(static_cast<int>(reader->numChannels), 2);
    juce::AudioBuffer<float> tmp(numCh, numFrames);
    reader->read(&tmp, 0, numFrames, 0, true, numCh > 1);

    outBuf.sampleRate = reader->sampleRate;
    outBuf.left.assign(tmp.getReadPointer(0), tmp.getReadPointer(0) + numFrames);
    if (numCh > 1)
        outBuf.right.assign(tmp.getReadPointer(1), tmp.getReadPointer(1) + numFrames);
    else
        outBuf.right.clear();

    return true;
}

bool TubForgeAudioProcessor::loadDiFile(const juce::File& file, juce::String& outError)
{
    tubforge::StereoAudioBuffer buf;
    if (!readAudioFile(formatManager_, file, buf, outError))
        return false;

    const double dur = static_cast<double>(buf.left.size()) / buf.sampleRate;
    {
        std::lock_guard<std::mutex> lock(audioFilesMutex_);
        diBuffer_ = std::move(buf);
        diSourceFile_ = file;
        diIsLiveRecording_ = false;
        diLabel_ = file.getFileName() + " (" + juce::String(dur, 1) + "s)";
    }
    diGeneration_.fetch_add(1);
    rebuildDiPreview();
    startRiffSearch();
    return true;
}

bool TubForgeAudioProcessor::loadTargetFile(const juce::File& file, juce::String& outError)
{
    tubforge::StereoAudioBuffer buf;
    // Try JUCE basic formats first; if MP3/OGG isn't supported by JUCE reader, still accept for Pro Python engine!
    if (readAudioFile(formatManager_, file, buf, outError))
    {
        const double dur = static_cast<double>(buf.left.size()) / buf.sampleRate;
        const juce::String chStr = buf.right.empty() ? "Mono" : "Stereo";
        std::lock_guard<std::mutex> lock(audioFilesMutex_);
        targetBuffer_ = std::move(buf);
        targetSourceFile_ = file;
        targetLabel_ = file.getFileName() + " (" + chStr + ", " + juce::String(dur, 1) + "s)";
        songGeneration_.fetch_add(1);
        selectionMovedByUser_.store(false);
        selStart_.store(0.0);
        selEnd_.store(std::min(dur, kMaxSelectionSec));
        rebuildSongPreview();
        startRiffSearch();
        return true;
    }
    else if (file.existsAsFile())
    {
        std::lock_guard<std::mutex> lock(audioFilesMutex_);
        targetBuffer_ = {};
        targetSourceFile_ = file;
        targetLabel_ = file.getFileName();
        songGeneration_.fetch_add(1);
        selStart_.store(0.0);
        selEnd_.store(0.0);                     // not readable here: no waveform, no selection, whole song as before
        rebuildSongPreview();
        return true;
    }
    return false;
}

void TubForgeAudioProcessor::startDiRecording()
{
    recWritePos_.store(0);
    isRecordingDi_.store(true);
}

void TubForgeAudioProcessor::stopDiRecording()
{
    isRecordingDi_.store(false);
    const size_t n = std::min(recWritePos_.load(), recBuffer_.size());
    if (n >= 4096)
    {
        std::lock_guard<std::mutex> lock(audioFilesMutex_);
        diBuffer_.sampleRate = currentSampleRate_;
        diBuffer_.left.assign(recBuffer_.begin(), recBuffer_.begin() + static_cast<std::ptrdiff_t>(n));
        diBuffer_.right.clear();
        diSourceFile_ = juce::File();
        diIsLiveRecording_ = true;
        const double dur = static_cast<double>(n) / currentSampleRate_;
        diLabel_ = "Recorded Live DI (" + juce::String(dur, 1) + "s)";
    }
    if (n >= 4096)
    {
        diGeneration_.fetch_add(1);
        rebuildDiPreview();
        startRiffSearch();
    }
}

void TubForgeAudioProcessor::clearDi()
{
    isRecordingDi_.store(false);                // a recording in progress is dropped too
    {
        std::lock_guard<std::mutex> lock(audioFilesMutex_);
        diBuffer_ = {};
        diSourceFile_ = juce::File();
        diIsLiveRecording_ = false;
        diLabel_.clear();
    }
    diGeneration_.fetch_add(1);                 // pending preview builds and riff searches for the old DI are dropped
    {
        std::lock_guard<std::mutex> lk(peaksMutex_);
        diPeaks_ = {};
    }
    publishPreview(diPreview_, nullptr);        // the audio thread sees the DI is gone and fades it out
    setStatus("DI removed. Load or record your DI.");
}

void TubForgeAudioProcessor::clearSong()
{
    {
        std::lock_guard<std::mutex> lock(audioFilesMutex_);
        targetBuffer_ = {};
        targetSourceFile_ = juce::File();
        targetLabel_.clear();
    }
    songGeneration_.fetch_add(1);
    selectionMovedByUser_.store(false);
    selStart_.store(0.0);
    selEnd_.store(0.0);
    {
        std::lock_guard<std::mutex> lk(peaksMutex_);
        songPeaks_ = {};
    }
    publishPreview(songPreview_, nullptr);
}

float TubForgeAudioProcessor::getRecordedDiSeconds() const noexcept
{
    return static_cast<float>(recWritePos_.load()) / static_cast<float>(currentSampleRate_);
}

//==============================================================================
// Previews and waveforms.  Everything here runs on the message thread or the worker, never on the audio thread.
void TubForgeAudioProcessor::setStatus(const juce::String& s)
{
    std::lock_guard<std::mutex> sl(statusMutex_);
    captureStatus_ = s;
}

std::unique_ptr<PreviewAudio> TubForgeAudioProcessor::makePreview(const tubforge::StereoAudioBuffer& src, double hostRate)
{
    auto out = std::make_unique<PreviewAudio>();
    out->sampleRate = hostRate;
    if (src.left.empty() || src.sampleRate < 8000.0)
        return out;
    const auto inRate = static_cast<long long>(std::llround(src.sampleRate));
    const auto outRate = static_cast<long long>(std::llround(hostRate));
    if (inRate == outRate)
    {
        out->left = src.left;
        out->right = src.right;
        return out;
    }
    // offline rational resampling with the engine's own Kaiser polyphase filter
    const long long g = std::gcd(inRate, outRate);
    const int up = static_cast<int>(outRate / g), down = static_cast<int>(inRate / g);
    auto convert = [&](const std::vector<float>& x, std::vector<float>& y) {
        tubforge::PolyResampler rs;
        rs.configure(up, down);
        y.clear();
        y.reserve(static_cast<size_t>(static_cast<double>(x.size()) * up / down) + 16);
        double tmp[64];
        const int maxOut = static_cast<int>(sizeof(tmp) / sizeof(tmp[0]));
        for (float v : x)
        {
            const int n = rs.push(static_cast<double>(v), tmp, maxOut);
            for (int k = 0; k < n; ++k) y.push_back(static_cast<float>(tmp[k]));
        }
    };
    convert(src.left, out->left);
    if (!src.right.empty()) convert(src.right, out->right);
    if (!out->right.empty() && out->right.size() != out->left.size())
        out->right.resize(out->left.size(), 0.0f);
    return out;
}

WaveformPeaks TubForgeAudioProcessor::makePeaks(const tubforge::StereoAudioBuffer& src, int bins)
{
    WaveformPeaks w;
    const size_t n = src.left.size();
    if (n == 0 || src.sampleRate <= 0.0) return w;
    w.seconds = static_cast<double>(n) / src.sampleRate;
    w.peaks.assign(static_cast<size_t>(bins), 0.0f);
    float top = 1e-6f;
    for (int b = 0; b < bins; ++b)
    {
        const size_t a = n * static_cast<size_t>(b) / static_cast<size_t>(bins);
        const size_t e = std::max(a + 1, n * static_cast<size_t>(b + 1) / static_cast<size_t>(bins));
        float pk = 0.0f;
        for (size_t i = a; i < e && i < n; ++i)
        {
            pk = std::max(pk, std::abs(src.left[i]));
            if (!src.right.empty()) pk = std::max(pk, std::abs(src.right[i]));
        }
        w.peaks[static_cast<size_t>(b)] = pk;
        top = std::max(top, pk);
    }
    for (auto& v : w.peaks) v /= top;
    return w;
}

void TubForgeAudioProcessor::publishPreview(std::atomic<PreviewAudio*>& slot, std::unique_ptr<PreviewAudio> next)
{
    // the audio thread may still be reading the old buffer during the block it is in: free it two blocks later
    auto* old = slot.exchange(next.release(), std::memory_order_acq_rel);
    if (old != nullptr)
    {
        std::lock_guard<std::mutex> lk(retiredMutex_);
        retired_.emplace_back(std::unique_ptr<PreviewAudio>(old), blocksDone_.load(std::memory_order_acquire));
    }
}

void TubForgeAudioProcessor::freeRetiredPreviews()
{
    const auto done = blocksDone_.load(std::memory_order_acquire);
    std::lock_guard<std::mutex> lk(retiredMutex_);
    retired_.erase(std::remove_if(retired_.begin(), retired_.end(),
                                  [done](const auto& r) { return done >= r.second + 2; }),
                   retired_.end());
}

void TubForgeAudioProcessor::rebuildDiPreview()
{
    const int gen = diGeneration_.load();
    worker_.addJob([this, gen] {
        if (shuttingDown_.load() || gen != diGeneration_.load()) return;
        tubforge::StereoAudioBuffer di;
        {
            std::lock_guard<std::mutex> lock(audioFilesMutex_);
            di = diBuffer_;
        }
        di.right.clear();                       // the rig is mono: play what the capture uses (left / recorded channel)
        auto peaks = makePeaks(di, 300);
        auto pv = makePreview(di, hostRate_.load());
        if (gen != diGeneration_.load()) return;
        {
            std::lock_guard<std::mutex> lk(peaksMutex_);
            diPeaks_ = std::move(peaks);
        }
        publishPreview(diPreview_, std::move(pv));
    });
}

void TubForgeAudioProcessor::rebuildSongPreview()
{
    const int gen = songGeneration_.load();
    worker_.addJob([this, gen] {
        if (shuttingDown_.load() || gen != songGeneration_.load()) return;
        tubforge::StereoAudioBuffer song;
        {
            std::lock_guard<std::mutex> lock(audioFilesMutex_);
            song = targetBuffer_;
        }
        auto peaks = makePeaks(song, 1200);
        auto pv = makePreview(song, hostRate_.load());
        if (gen != songGeneration_.load()) return;
        {
            std::lock_guard<std::mutex> lk(peaksMutex_);
            songPeaks_ = std::move(peaks);
        }
        publishPreview(songPreview_, std::move(pv));
    });
}

WaveformPeaks TubForgeAudioProcessor::getDiPeaks() const
{
    std::lock_guard<std::mutex> lk(peaksMutex_);
    return diPeaks_;
}

WaveformPeaks TubForgeAudioProcessor::getSongPeaks() const
{
    std::lock_guard<std::mutex> lk(peaksMutex_);
    return songPeaks_;
}

void TubForgeAudioProcessor::playPreview(int kind)
{
    previewRequest_.store(kind);
    previewRequestSeq_.fetch_add(1, std::memory_order_release);
}

void TubForgeAudioProcessor::setSelection(double startSec, double endSec, bool byUser)
{
    double songSec = 0.0;
    {
        std::lock_guard<std::mutex> lock(audioFilesMutex_);
        if (targetBuffer_.sampleRate > 0.0)
            songSec = static_cast<double>(targetBuffer_.left.size()) / targetBuffer_.sampleRate;
    }
    if (songSec <= 0.0) return;
    const double minLen = std::min(kMinSelectionSec, songSec);
    double len = juce::jlimit(minLen, std::min(kMaxSelectionSec, songSec), endSec - startSec);
    double s = juce::jlimit(0.0, songSec - len, startSec);
    selStart_.store(s);
    selEnd_.store(s + len);
    if (byUser) selectionMovedByUser_.store(true);
}

juce::File TubForgeAudioProcessor::findPython(const juce::File& root)
{
    // prefer the GPU environment (DirectML amp renders, automatic CPU fallback inside the engine)
    auto pyExe = root.getChildFile(".venv_gpu/Scripts/python.exe");
    if (!pyExe.existsAsFile()) pyExe = root.getChildFile(".venv/Scripts/python.exe");
    if (!pyExe.existsAsFile()) pyExe = root.getChildFile(".venv/bin/python");
    if (!pyExe.existsAsFile()) pyExe = root.getChildFile("python/python.exe");      // setup / portable download
    return pyExe;
}

static juce::String formatMinSec(double sec)
{
    const int t = static_cast<int>(std::floor(sec + 0.5));
    return juce::String(t / 60) + ":" + juce::String(t % 60).paddedLeft('0', 2);
}

void TubForgeAudioProcessor::startRiffSearch()
{
    const int dg = diGeneration_.load(), sg = songGeneration_.load();
    worker_.addJob([this, dg, sg] {
        auto stale = [&] { return shuttingDown_.load() || dg != diGeneration_.load() || sg != songGeneration_.load(); };
        if (stale()) return;
        tubforge::StereoAudioBuffer di;
        juce::File diFile, songFile;
        bool live = false;
        double songSec = 0.0;
        {
            std::lock_guard<std::mutex> lock(audioFilesMutex_);
            if (targetBuffer_.left.empty() || targetBuffer_.sampleRate <= 0.0) return;   // need a readable song
            if (diBuffer_.left.size() < 4096) return;                                   // and a DI
            songSec = static_cast<double>(targetBuffer_.left.size()) / targetBuffer_.sampleRate;
            diFile = diSourceFile_; songFile = targetSourceFile_; live = diIsLiveRecording_;
            if (live || !diFile.existsAsFile()) di = diBuffer_;
        }
        const double diSec = [&] {
            std::lock_guard<std::mutex> lock(audioFilesMutex_);
            return static_cast<double>(diBuffer_.left.size()) / std::max(1.0, diBuffer_.sampleRate);
        }();
        const double len = juce::jlimit(std::min(kMinSelectionSec, songSec), std::min(kMaxSelectionSec, songSec), diSec);

        const auto root = findProjectRoot();
        const auto script = root.getChildFile("Tools/find_riff.py");
        const auto py = findPython(root);
        if (!script.existsAsFile() || !py.existsAsFile()) return;     // no Python: the selection stays at 0:00

        auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("TubeForgeUnified");
        tmpDir.createDirectory();
        if (live || !diFile.existsAsFile())
        {
            diFile = tmpDir.getChildFile("live_di_riff.wav");
            if (!writeTempMonoWav(diFile, di.left, di.sampleRate)) return;
        }
        setStatus("Looking for your riff in the song...");

        juce::ChildProcess proc;
        juce::StringArray args { py.getFullPathName(), script.getFullPathName(),
                                 diFile.getFullPathName(), songFile.getFullPathName(), "--json" };
        if (!proc.start(args, juce::ChildProcess::wantStdOut)) return;
        juce::String out;
        char buf[512];
        const auto t0 = juce::Time::getMillisecondCounter();
        while (proc.isRunning())
        {
            if (stale() || juce::Time::getMillisecondCounter() - t0 > 60000) { proc.kill(); return; }
            const int n = proc.readProcessOutput(buf, sizeof(buf));
            if (n > 0) out += juce::String::fromUTF8(buf, n);
            else juce::Thread::sleep(30);
        }
        out += proc.readAllProcessOutput();
        if (stale()) return;

        // find_riff prints one JSON line last; earlier lines (if any) are ignored
        const auto lines = juce::StringArray::fromLines(out.trim());
        const juce::var r = juce::JSON::parse(lines.isEmpty() ? juce::String() : lines[lines.size() - 1]);
        if (!r.isObject()) { setStatus("Could not look for your riff; the part starts at 0:00 - drag it to where you play."); return; }
        const double start = static_cast<double>(r["start"]);
        const bool found = static_cast<bool>(r["found"]);     // find_riff.py FOUND_MIN, derived in bench/riff_table.py

        if (selectionMovedByUser_.load()) return;          // the player already chose a part: leave it
        if (found)
        {
            setSelection(start, start + len, false);
            setStatus("Ready. Your riff was found at " + formatMinSec(getSelectionStart())
                      + "; drag the edges to change the part.");
        }
        else
        {
            setSelection(0.0, len, false);
            setStatus("Your riff was not found in this song, so the part starts at 0:00. Drag it to the part you play.");
        }
    });
}

juce::File TubForgeAudioProcessor::findProjectRoot()
{
    auto envHome = juce::SystemStats::getEnvironmentVariable("TUBFORGE_HOME", {});
    if (envHome.isNotEmpty())
    {
        juce::File f(envHome);
        if (f.getChildFile("Tools/tubforge_engine.py").existsAsFile())
            return f;
    }
#ifdef TUBFORGE_PROJECT_ROOT
    {
        juce::File f(TUBFORGE_PROJECT_ROOT);
        if (f.getChildFile("Tools/tubforge_engine.py").existsAsFile())
            return f;
    }
#endif
    // portable download: the engine folder sits next to the plugin (walk up from the plugin's own file)
    auto cur = juce::File::getSpecialLocation(juce::File::currentApplicationFile).getParentDirectory();
    for (int i = 0; i < 6; ++i)
    {
        if (cur.getChildFile("Tools/tubforge_engine.py").existsAsFile())
            return cur;
        if (cur.getChildFile("TubeForge Engine/Tools/tubforge_engine.py").existsAsFile())
            return cur.getChildFile("TubeForge Engine");
        cur = cur.getParentDirectory();
    }
   #if JUCE_WINDOWS
    // setup download: the engine is installed for the user
    const auto installed = juce::File::getSpecialLocation(juce::File::windowsLocalAppData).getChildFile("TubeForge Engine");
    if (installed.getChildFile("Tools/tubforge_engine.py").existsAsFile())
        return installed;
   #endif
    return {};
}

bool TubForgeAudioProcessor::writeTempMonoWav(const juce::File& outFile, const std::vector<float>& samples, double sr)
{
    juce::WavAudioFormat wavFmt;
    outFile.deleteFile();
    std::unique_ptr<juce::FileOutputStream> fos(outFile.createOutputStream());
    if (fos == nullptr || !fos->openedOk())
        return false;

    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFmt.createWriterFor(fos.get(), sr, 1, 24, {}, 0));
    if (writer == nullptr)
        return false;

    fos.release(); // writer owns stream
    juce::AudioBuffer<float> buf(1, static_cast<int>(samples.size()));
    std::copy(samples.begin(), samples.end(), buf.getWritePointer(0));
    return writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
}

void TubForgeAudioProcessor::startCapture(tubforge::TargetMode mode, bool fastEngine)
{
    if (isCapturing_.load()) return;
    playPreview(kPreviewNone);                  // a capture stops both previews

    tubforge::StereoAudioBuffer diCopy, targetCopy;
    juce::File diFileCopy, targetFileCopy;
    bool isLiveRec = false;
    juce::String targetName;
    bool hasSel = false;
    double selS = 0.0, selE = 0.0;
    juce::int64 s0 = 0, s1 = 0;
    {
        std::lock_guard<std::mutex> lock(audioFilesMutex_);
        const bool hasDi = (diBuffer_.left.size() >= 4096) || diSourceFile_.existsAsFile();
        const bool hasTgt = (targetBuffer_.left.size() >= 4096) || targetSourceFile_.existsAsFile();
        if (!hasDi || !hasTgt)
        {
            std::lock_guard<std::mutex> sl(statusMutex_);
            captureStatus_ = "Load or record your DI and load a song first.";
            return;
        }
        // only the selected part of the song is used (none when the song could not be read here: whole song)
        selS = selStart_.load(); selE = selEnd_.load();
        if (selE > selS && targetBuffer_.sampleRate > 0.0 && !targetBuffer_.left.empty())
        {
            hasSel = true;
            const auto n = static_cast<juce::int64>(targetBuffer_.left.size());
            s0 = juce::jlimit<juce::int64>(0, n, static_cast<juce::int64>(std::llround(selS * targetBuffer_.sampleRate)));
            s1 = juce::jlimit<juce::int64>(s0, n, static_cast<juce::int64>(std::llround(selE * targetBuffer_.sampleRate)));
        }
        diCopy = diBuffer_;
        if (hasSel)
        {
            targetCopy.sampleRate = targetBuffer_.sampleRate;
            targetCopy.left.assign(targetBuffer_.left.begin() + s0, targetBuffer_.left.begin() + s1);
            if (!targetBuffer_.right.empty())
                targetCopy.right.assign(targetBuffer_.right.begin() + s0, targetBuffer_.right.begin() + s1);
        }
        else
            targetCopy = targetBuffer_;
        diFileCopy = diSourceFile_;
        targetFileCopy = targetSourceFile_;
        isLiveRec = diIsLiveRecording_;
        targetName = targetLabel_.upToFirstOccurrenceOf(" (", false, false);
    }

    selectionMovedByUser_.store(true);          // a riff search still running must not move the part under a capture
    if (captureThread_.joinable())
        captureThread_.join();

    isCapturing_.store(true);
    captureProgress_.store(0.02f);

    captureThread_ = std::thread([this, di = std::move(diCopy), tgt = std::move(targetCopy),
                                  diFile = diFileCopy, tgtFile = targetFileCopy, isLiveRec,
                                  mode, fastEngine, targetName, hasSel, selS, selE]() mutable {
        auto setStatus = [this](float p, const juce::String& s) {
            captureProgress_.store(p);
            std::lock_guard<std::mutex> sl(statusMutex_);
            captureStatus_ = s;
        };

        if (!fastEngine)
        {
            const auto root = findProjectRoot();
            const auto script = root.getChildFile("Tools/tubforge_engine.py");
            const auto pyExe = findPython(root);

            if (script.existsAsFile() && pyExe.existsAsFile() && tgtFile.existsAsFile())
            {
                auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("TubeForgeUnified");
                tmpDir.createDirectory();

                juce::File diPath = diFile;
                if (isLiveRec || !diPath.existsAsFile())
                {
                    diPath = tmpDir.getChildFile("live_di.wav");
                    setStatus(0.02f, "Preparing your recorded DI...");
                    if (!writeTempMonoWav(diPath, di.left, di.sampleRate))
                    {
                        setStatus(1.0f, "Failed to write temporary live DI file.");
                        isCapturing_.store(false);
                        return;
                    }
                }

                juce::File outPreset = tmpDir.getChildFile("auto_capture_result.tubforge");
                outPreset.deleteFile();

                juce::StringArray args;
                args.add(pyExe.getFullPathName());
                args.add(script.getFullPathName());
                args.add(diPath.getFullPathName());
                args.add(tgtFile.getFullPathName());
                args.add("--preset");
                args.add(outPreset.getFullPathName());
                args.add("--mode");
                args.add(mode == tubforge::TargetMode::FullMix ? "mix"
                         : mode == tubforge::TargetMode::IsolatedAmp ? "isolated" : "auto");   // auto: the engine detects it
                if (hasSel)
                {
                    args.add("--target-start");
                    args.add(juce::String(selS, 3));
                    args.add("--target-end");
                    args.add(juce::String(selE, 3));
                }
                args.add("--root");
                args.add(root.getFullPathName());

                setStatus(0.03f, "Starting the capture engine...");
                juce::ChildProcess proc;
                if (proc.start(args, juce::ChildProcess::wantStdOut | juce::ChildProcess::wantStdErr))
                {
                    juce::String pending;
                    char buf[512];
                    while (proc.isRunning())
                    {
                        const int nRead = proc.readProcessOutput(buf, sizeof(buf) - 1);
                        if (nRead > 0)
                        {
                            buf[nRead] = '\0';
                            pending += juce::String::fromUTF8(buf, nRead);
                            while (pending.containsChar('\n'))
                            {
                                auto line = pending.upToFirstOccurrenceOf("\n", false, false).trim();
                                pending = pending.fromFirstOccurrenceOf("\n", false, false);
                                if (line.startsWith("PROGRESS "))
                                {
                                    auto rest = line.fromFirstOccurrenceOf("PROGRESS ", false, false);
                                    const int pct = rest.upToFirstOccurrenceOf(" ", false, false).getIntValue();
                                    auto msg = rest.fromFirstOccurrenceOf(" ", false, false);
                                    setStatus(juce::jlimit(0.0f, 1.0f, pct / 100.0f), msg);
                                }
                            }
                        }
                        else
                        {
                            juce::Thread::sleep(40);
                        }
                    }

                    // Drain any remaining output
                    auto tail = proc.readAllProcessOutput();
                    if (tail.isNotEmpty())
                    {
                        auto lines = juce::StringArray::fromLines(tail);
                        for (const auto& line : lines)
                        {
                            if (line.startsWith("PROGRESS "))
                            {
                                auto rest = line.fromFirstOccurrenceOf("PROGRESS ", false, false);
                                const int pct = rest.upToFirstOccurrenceOf(" ", false, false).getIntValue();
                                auto msg = rest.fromFirstOccurrenceOf(" ", false, false);
                                setStatus(juce::jlimit(0.0f, 1.0f, pct / 100.0f), msg);
                            }
                        }
                    }

                    if (outPreset.existsAsFile() && loadProfileFromFile(outPreset))
                    {
                        // keep every finished capture as a preset, named after the song file it was matched to
                        auto presetName = juce::File::createLegalFileName(tgtFile.getFileNameWithoutExtension()).trim();
                        if (presetName.isEmpty()) presetName = "Capture";
                        // a part that does not start at 0:00 gets its start time, so a second part never overwrites the first
                        const int startSec = static_cast<int>(std::floor(selS + 0.5));
                        if (hasSel && startSec > 0)
                            presetName << " (" << (startSec / 60) << "." << juce::String(startSec % 60).paddedLeft('0', 2) << ")";
                        if (outPreset.copyFileTo(getPresetsDirectory().getChildFile(presetName + ".tubforge")))
                        {
                            std::lock_guard<std::mutex> sl(statusMutex_);
                            currentPresetName_ = presetName;
                        }
                        auto p = getActiveProfileCopy();
                        const auto sel = juce::JSON::parse(outPreset.loadFileAsString())["selector"].toString();
                        setStatus(1.0f, "Captured: " + juce::String(p.officialNam.modelName) + ". "
                                  + (sel == "aligned" ? "Your riff was matched note by note against the song."
                                                      : "Your DI plays different notes from this part, so it was matched on overall tone."));
                        isCapturing_.store(false);
                        return;
                    }
                    else
                    {
                        setStatus(1.0f, "The capture failed. Check that the song file plays, then try again.");
                        isCapturing_.store(false);
                        return;
                    }
                }
            }
            // Fall through to the fast C++ matcher only when the Python engine cannot be found
            setStatus(0.05f, "The neural engine was not found - using the fast built-in matcher instead...");
        }

        auto result = tubforge::ToneMatcher::captureTone(
            di, tgt, mode, targetName.toStdString(),
            [this](float p, const std::string& msg) {
                captureProgress_.store(p);
                std::lock_guard<std::mutex> sl(statusMutex_);
                captureStatus_ = juce::String(msg);
            });

        if (result.valid)
        {
            result.cabModelName = "2048-Tap Minimum-Phase Tone-Match Cab";
            tubforge::fitCabToRate(result, currentSampleRate_);
            {
                std::lock_guard<std::mutex> pl(profileMutex_);
                activeProfile_ = result;
            }
            profileDirty_.store(true);

            setStatus(1.0f, fastEngine ? juce::String("Captured with the fast built-in matcher, on overall tone.")
                                       : juce::String("Captured with the fast built-in matcher (the neural engine was not found), on overall tone."));
        }
        isCapturing_.store(false);
    });
}

juce::String TubForgeAudioProcessor::getCaptureStatus() const
{
    std::lock_guard<std::mutex> lock(statusMutex_);
    return captureStatus_;
}

bool TubForgeAudioProcessor::hasDiLoaded() const
{
    std::lock_guard<std::mutex> lock(audioFilesMutex_);
    return diBuffer_.left.size() >= 4096 || diSourceFile_.existsAsFile();
}

bool TubForgeAudioProcessor::hasTargetLoaded() const
{
    std::lock_guard<std::mutex> lock(audioFilesMutex_);
    return targetBuffer_.left.size() >= 4096 || targetSourceFile_.existsAsFile();
}

juce::String TubForgeAudioProcessor::getDiLabel() const
{
    std::lock_guard<std::mutex> lock(audioFilesMutex_);
    return diLabel_;
}

juce::String TubForgeAudioProcessor::getTargetLabel() const
{
    std::lock_guard<std::mutex> lock(audioFilesMutex_);
    return targetLabel_;
}

tubforge::AmpCaptureProfile TubForgeAudioProcessor::getActiveProfileCopy() const
{
    std::lock_guard<std::mutex> lock(profileMutex_);
    return activeProfile_;
}

juce::var TubForgeAudioProcessor::profileToJson(const tubforge::AmpCaptureProfile& p)
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty("name", juce::String(p.name));
    obj->setProperty("cabModelName", juce::String(p.cabModelName));
    obj->setProperty("auditTop3", juce::String(p.auditTop3));
    obj->setProperty("sampleRate", p.sampleRate);
    obj->setProperty("valid", p.valid);
    obj->setProperty("targetWasFullMix", p.targetWasFullMix);
    obj->setProperty("matchScorePercent", p.matchScorePercent);
    obj->setProperty("targetCrestDb", p.targetCrestDb);
    obj->setProperty("capturedCrestDb", p.capturedCrestDb);
    obj->setProperty("useNeuralWaveNet", p.useNeuralWaveNet);
    obj->setProperty("useDiffAmp", p.useDiffAmp);
    obj->setProperty("useOfficialNam", p.useOfficialNam);
    obj->setProperty("usePerceptualPolish", p.usePerceptualPolish);
    obj->setProperty("articulationDepthDb", p.articulation.depthDb);
    obj->setProperty("articulationTrim", p.articulation.trim);
    obj->setProperty("articulationShelfHz", p.articulation.shelfHz);
    obj->setProperty("articulationHighTrim", p.articulation.highTrim);
    obj->setProperty("articulationTopHz", p.articulation.topHz);
    obj->setProperty("articulationHighLiftDb", p.articulation.highLiftDb);
    obj->setProperty("articulationHighDropDb", p.articulation.highDropDb);
    obj->setProperty("articulationHighPartTrim", p.articulation.highPartTrim);
    obj->setProperty("toneLevelLowSlope", p.articulation.toneLowSlope);
    obj->setProperty("toneLevelHighSlope", p.articulation.toneHighSlope);
    obj->setProperty("toneLevelMedianDb", p.articulation.toneMedianDb);
    obj->setProperty("toneLevelLowTrim", p.articulation.toneLowTrim);
    obj->setProperty("toneLevelHighTrim", p.articulation.toneHighTrim);
    obj->setProperty("postDeFizzLpfHz", p.articulation.deFizzLpfHz);

    obj->setProperty("drive", p.params.drive);
    obj->setProperty("preHpfHz", p.params.preHpfHz);
    obj->setProperty("preMidDb", p.params.preMidDb);
    obj->setProperty("preMidHz", p.params.preMidHz);
    obj->setProperty("interHpfHz", p.params.interHpfHz);
    obj->setProperty("asymmetry", p.params.asymmetry);
    obj->setProperty("clipHardness", p.params.clipHardness);
    obj->setProperty("sag", p.params.sag);
    obj->setProperty("interStageLpfHz", p.params.interStageLpfHz);
    obj->setProperty("outputGain", p.params.outputGain);

    juce::Array<juce::var> irArr;
    for (float v : p.cabIr) irArr.add(v);
    obj->setProperty("cabIr", irArr);

    juce::Array<juce::var> tgtSpec, matSpec;
    for (float v : p.targetSpectrumDb) tgtSpec.add(v);
    for (float v : p.matchedSpectrumDb) matSpec.add(v);
    obj->setProperty("targetSpectrumDb", tgtSpec);
    obj->setProperty("matchedSpectrumDb", matSpec);

    if (p.useNeuralWaveNet && p.wavenet.valid)
    {
        auto toVarArr = [](const std::vector<float>& vec) {
            juce::Array<juce::var> a;
            a.ensureStorageAllocated(static_cast<int>(vec.size()));
            for (float x : vec) a.add(x);
            return a;
        };

        auto* wn = new juce::DynamicObject();
        wn->setProperty("channels", p.wavenet.channels);
        wn->setProperty("in_gain", p.wavenet.inGain);
        wn->setProperty("in_proj_w", toVarArr(p.wavenet.inProjW));
        wn->setProperty("in_proj_b", toVarArr(p.wavenet.inProjB));
        wn->setProperty("head_w", toVarArr(p.wavenet.headW));
        wn->setProperty("head_b", toVarArr(p.wavenet.headB));

        juce::Array<juce::var> blocksArr;
        for (const auto& blk : p.wavenet.blocks)
        {
            auto* bo = new juce::DynamicObject();
            bo->setProperty("dilation", blk.dilation);
            bo->setProperty("conv_w", toVarArr(blk.convW));
            bo->setProperty("conv_b", toVarArr(blk.convB));
            bo->setProperty("mix_w", toVarArr(blk.mixW));
            bo->setProperty("mix_b", toVarArr(blk.mixB));
            bo->setProperty("skip_w", toVarArr(blk.skipW));
            bo->setProperty("skip_b", toVarArr(blk.skipB));
            blocksArr.add(juce::var(bo));
        }
        wn->setProperty("blocks", blocksArr);
        obj->setProperty("wavenet", juce::var(wn));
    }

    if (p.useDiffAmp && p.diffAmp.valid)
    {
        auto* da = new juce::DynamicObject();
        da->setProperty("diNormScale", p.diffAmp.diNormScale);
        da->setProperty("g1", p.diffAmp.g1);
        da->setProperty("g2", p.diffAmp.g2);
        da->setProperty("g3", p.diffAmp.g3);
        da->setProperty("g4", p.diffAmp.g4);
        da->setProperty("bias1", p.diffAmp.bias1);
        da->setProperty("bias2", p.diffAmp.bias2);
        da->setProperty("bias3", p.diffAmp.bias3);
        da->setProperty("hard3", p.diffAmp.hard3);
        da->setProperty("hpAlpha", p.diffAmp.hpAlpha);
        da->setProperty("lpAlpha", p.diffAmp.lpAlpha);
        da->setProperty("sag", p.diffAmp.sag);
        juce::Array<juce::var> preArr;
        for (float x : p.diffAmp.preEq) preArr.add(x);
        da->setProperty("preEq", preArr);
        obj->setProperty("diffAmp", juce::var(da));
    }

    if (p.useOfficialNam && p.officialNam.valid)
    {
        obj->setProperty("namInputGainDb", p.officialNam.inputGainDb);
        obj->setProperty("namPreHpfHz", p.officialNam.preHpfHz);
        obj->setProperty("namPreMidDb", p.officialNam.preMidDb);
        obj->setProperty("namPreMidHz", p.officialNam.preMidHz);
        obj->setProperty("namPreAttackBoost", p.officialNam.preAttackBoost);
        obj->setProperty("namPreSustainTight", p.officialNam.preSustainTight);
        obj->setProperty("namModelName", juce::String(p.officialNam.modelName));

        auto* nm = new juce::DynamicObject();
        nm->setProperty("architecture", "WaveNet");
        nm->setProperty("sample_rate", p.officialNam.sampleRate);

        auto* cfg = new juce::DynamicObject();
        cfg->setProperty("head_scale", p.officialNam.headScale);
        juce::Array<juce::var> layersArr;
        for (const auto& lc : p.officialNam.layerConfigs)
        {
            auto* lo = new juce::DynamicObject();
            lo->setProperty("input_size", lc.inputSize);
            lo->setProperty("condition_size", lc.conditionSize);
            lo->setProperty("head_size", lc.headSize);
            lo->setProperty("channels", lc.channels);
            lo->setProperty("kernel_size", lc.kernelSize);
            lo->setProperty("gated", lc.gated);
            lo->setProperty("head_bias", lc.headBias);
            juce::String actStr = "Tanh";
            if (lc.activation == tubforge::NamActivation::ReLU) actStr = "ReLU";
            else if (lc.activation == tubforge::NamActivation::SiLU) actStr = "SiLU";
            else if (lc.activation == tubforge::NamActivation::LeakyReLU) actStr = "LeakyReLU";
            lo->setProperty("activation", actStr);
            juce::Array<juce::var> dils;
            for (int d : lc.dilations) dils.add(d);
            lo->setProperty("dilations", dils);
            layersArr.add(juce::var(lo));
        }
        cfg->setProperty("layers", layersArr);
        nm->setProperty("config", juce::var(cfg));

        juce::Array<juce::var> wArr;
        wArr.ensureStorageAllocated(static_cast<int>(p.officialNam.weights.size()));
        for (float w : p.officialNam.weights) wArr.add(w);
        nm->setProperty("weights", wArr);
        obj->setProperty("namModel", juce::var(nm));
    }

    if (p.usePerceptualPolish && p.polishWeights.valid)
    {
        auto toArr = [](const auto& arr) {
            juce::Array<juce::var> a;
            for (float v : arr) a.add(v);
            return a;
        };
        auto* po = new juce::DynamicObject();
        po->setProperty("w1", toArr(p.polishWeights.w1));
        po->setProperty("b1", toArr(p.polishWeights.b1));
        po->setProperty("w2", toArr(p.polishWeights.w2));
        po->setProperty("b2", toArr(p.polishWeights.b2));
        po->setProperty("w3", toArr(p.polishWeights.w3));
        po->setProperty("b3", toArr(p.polishWeights.b3));
        po->setProperty("featMean", toArr(p.polishWeights.featMean));
        po->setProperty("featStd", toArr(p.polishWeights.featStd));
        po->setProperty("outputTrim", p.polishWeights.outputTrim);
        po->setProperty("deFizzLpfHz", p.polishWeights.deFizzLpfHz);
        obj->setProperty("perceptualPolish", juce::var(po));
    }

    return juce::var(obj);
}

bool TubForgeAudioProcessor::jsonToProfile(const juce::var& v, tubforge::AmpCaptureProfile& out)
{
    auto* obj = v.getDynamicObject();
    if (obj == nullptr) return false;

    out.name = obj->getProperty("name").toString().toStdString();
    if (obj->hasProperty("cabModelName"))
        out.cabModelName = obj->getProperty("cabModelName").toString().toStdString();
    if (obj->hasProperty("auditTop3"))
        out.auditTop3 = obj->getProperty("auditTop3").toString().toStdString();
    out.sampleRate = static_cast<double>(obj->getProperty("sampleRate"));
    out.valid = static_cast<bool>(obj->getProperty("valid"));
    out.targetWasFullMix = static_cast<bool>(obj->getProperty("targetWasFullMix"));
    out.matchScorePercent = static_cast<float>(obj->getProperty("matchScorePercent"));
    out.targetCrestDb = static_cast<float>(obj->getProperty("targetCrestDb"));
    out.capturedCrestDb = static_cast<float>(obj->getProperty("capturedCrestDb"));

    out.params.drive = static_cast<float>(obj->getProperty("drive"));
    out.params.preHpfHz = static_cast<float>(obj->getProperty("preHpfHz"));
    out.params.preMidDb = static_cast<float>(obj->getProperty("preMidDb"));
    out.params.preMidHz = static_cast<float>(obj->getProperty("preMidHz"));
    if (obj->hasProperty("interHpfHz"))
        out.params.interHpfHz = static_cast<float>(obj->getProperty("interHpfHz"));
    out.params.asymmetry = static_cast<float>(obj->getProperty("asymmetry"));
    if (obj->hasProperty("clipHardness"))
        out.params.clipHardness = static_cast<float>(obj->getProperty("clipHardness"));
    out.params.sag = static_cast<float>(obj->getProperty("sag"));
    out.params.interStageLpfHz = static_cast<float>(obj->getProperty("interStageLpfHz"));
    out.params.outputGain = static_cast<float>(obj->getProperty("outputGain"));

    if (auto* irArr = obj->getProperty("cabIr").getArray())
    {
        for (int i = 0; i < std::min<int>(irArr->size(), tubforge::kCabIrLength); ++i)
            out.cabIr[i] = static_cast<float>((*irArr)[i]);
    }
    if (auto* tArr = obj->getProperty("targetSpectrumDb").getArray())
    {
        for (int i = 0; i < std::min<int>(tArr->size(), tubforge::kSpectrumDisplayBins); ++i)
            out.targetSpectrumDb[i] = static_cast<float>((*tArr)[i]);
    }
    if (auto* mArr = obj->getProperty("matchedSpectrumDb").getArray())
    {
        for (int i = 0; i < std::min<int>(mArr->size(), tubforge::kSpectrumDisplayBins); ++i)
            out.matchedSpectrumDb[i] = static_cast<float>((*mArr)[i]);
    }

    out.useNeuralWaveNet = static_cast<bool>(obj->getProperty("useNeuralWaveNet"));
    if (out.useNeuralWaveNet)
    {
        if (auto* wn = obj->getProperty("wavenet").getDynamicObject())
        {
            auto readVec = [](const juce::var& arrVar, std::vector<float>& dst) {
                dst.clear();
                if (auto* a = arrVar.getArray())
                {
                    dst.reserve(static_cast<size_t>(a->size()));
                    for (const auto& item : *a) dst.push_back(static_cast<float>(item));
                }
            };

            out.wavenet.channels = static_cast<int>(wn->getProperty("channels"));
            out.wavenet.inGain = static_cast<float>(wn->getProperty("in_gain"));
            readVec(wn->getProperty("in_proj_w"), out.wavenet.inProjW);
            readVec(wn->getProperty("in_proj_b"), out.wavenet.inProjB);
            readVec(wn->getProperty("head_w"), out.wavenet.headW);
            readVec(wn->getProperty("head_b"), out.wavenet.headB);

            out.wavenet.blocks.clear();
            if (auto* bArr = wn->getProperty("blocks").getArray())
            {
                for (const auto& bItem : *bArr)
                {
                    if (auto* bo = bItem.getDynamicObject())
                    {
                        tubforge::WaveNetBlockWeights bw;
                        bw.dilation = static_cast<int>(bo->getProperty("dilation"));
                        readVec(bo->getProperty("conv_w"), bw.convW);
                        readVec(bo->getProperty("conv_b"), bw.convB);
                        readVec(bo->getProperty("mix_w"), bw.mixW);
                        readVec(bo->getProperty("mix_b"), bw.mixB);
                        readVec(bo->getProperty("skip_w"), bw.skipW);
                        readVec(bo->getProperty("skip_b"), bw.skipB);
                        out.wavenet.blocks.push_back(std::move(bw));
                    }
                }
            }
            out.wavenet.valid = (out.wavenet.channels > 0 && !out.wavenet.blocks.empty() && !out.wavenet.headB.empty());
        }
    }

    out.useDiffAmp = static_cast<bool>(obj->getProperty("useDiffAmp"));
    if (out.useDiffAmp)
    {
        if (auto* da = obj->getProperty("diffAmp").getDynamicObject())
        {
            out.diffAmp.diNormScale = static_cast<float>(da->getProperty("diNormScale"));
            out.diffAmp.g1 = static_cast<float>(da->getProperty("g1"));
            out.diffAmp.g2 = static_cast<float>(da->getProperty("g2"));
            out.diffAmp.g3 = static_cast<float>(da->getProperty("g3"));
            out.diffAmp.g4 = static_cast<float>(da->getProperty("g4"));
            out.diffAmp.bias1 = static_cast<float>(da->getProperty("bias1"));
            out.diffAmp.bias2 = static_cast<float>(da->getProperty("bias2"));
            out.diffAmp.bias3 = static_cast<float>(da->getProperty("bias3"));
            out.diffAmp.hard3 = static_cast<float>(da->getProperty("hard3"));
            out.diffAmp.hpAlpha = static_cast<float>(da->getProperty("hpAlpha"));
            out.diffAmp.lpAlpha = static_cast<float>(da->getProperty("lpAlpha"));
            out.diffAmp.sag = static_cast<float>(da->getProperty("sag"));
            if (auto* pa = da->getProperty("preEq").getArray())
            {
                for (int i = 0; i < std::min<int>(pa->size(), 33); ++i)
                    out.diffAmp.preEq[i] = static_cast<float>((*pa)[i]);
            }
            out.diffAmp.valid = true;
        }
    }

    auto parseNamModelObj = [](juce::DynamicObject* nm, tubforge::OfficialNamWeights& dst) -> bool {
        if (nm == nullptr) return false;
        if (nm->getProperty("architecture").toString() != "WaveNet") return false;
        dst.sampleRate = nm->hasProperty("sample_rate") ? static_cast<double>(nm->getProperty("sample_rate")) : 48000.0;
        if (dst.sampleRate < 8000.0) dst.sampleRate = 48000.0;

        auto* cfg = nm->getProperty("config").getDynamicObject();
        if (cfg == nullptr) return false;
        dst.headScale = cfg->hasProperty("head_scale") ? static_cast<float>(cfg->getProperty("head_scale")) : 0.02f;

        dst.layerConfigs.clear();
        if (auto* lArr = cfg->getProperty("layers").getArray())
        {
            for (const auto& item : *lArr)
            {
                if (auto* lo = item.getDynamicObject())
                {
                    tubforge::NamLayerConfig lc;
                    lc.inputSize = static_cast<int>(lo->getProperty("input_size"));
                    lc.conditionSize = static_cast<int>(lo->getProperty("condition_size"));
                    lc.headSize = static_cast<int>(lo->getProperty("head_size"));
                    lc.channels = static_cast<int>(lo->getProperty("channels"));
                    lc.kernelSize = static_cast<int>(lo->getProperty("kernel_size"));
                    lc.gated = static_cast<bool>(lo->getProperty("gated"));
                    lc.headBias = static_cast<bool>(lo->getProperty("head_bias"));
                    auto actStr = lo->getProperty("activation").toString();
                    if (actStr == "ReLU") lc.activation = tubforge::NamActivation::ReLU;
                    else if (actStr == "SiLU") lc.activation = tubforge::NamActivation::SiLU;
                    else if (actStr == "LeakyReLU") lc.activation = tubforge::NamActivation::LeakyReLU;
                    else lc.activation = tubforge::NamActivation::Tanh;
                    if (auto* dArr = lo->getProperty("dilations").getArray())
                        for (const auto& dv : *dArr) lc.dilations.push_back(static_cast<int>(dv));
                    dst.layerConfigs.push_back(std::move(lc));
                }
            }
        }

        dst.weights.clear();
        if (auto* wArr = nm->getProperty("weights").getArray())
        {
            dst.weights.reserve(static_cast<size_t>(wArr->size()));
            for (const auto& wv : *wArr) dst.weights.push_back(static_cast<float>(wv));
        }

        dst.valid = (!dst.layerConfigs.empty() && !dst.weights.empty());
        return dst.valid;
    };

    // Support both .tubforge presets containing a NAM model AND standalone raw .nam files!
    out.useOfficialNam = static_cast<bool>(obj->getProperty("useOfficialNam"));
    if (out.useOfficialNam)
    {
        out.officialNam.inputGainDb = static_cast<float>(obj->getProperty("namInputGainDb"));
        if (obj->hasProperty("namPreHpfHz"))
            out.officialNam.preHpfHz = static_cast<float>(obj->getProperty("namPreHpfHz"));
        if (obj->hasProperty("namPreMidDb"))
            out.officialNam.preMidDb = static_cast<float>(obj->getProperty("namPreMidDb"));
        if (obj->hasProperty("namPreMidHz"))
            out.officialNam.preMidHz = static_cast<float>(obj->getProperty("namPreMidHz"));
        if (obj->hasProperty("namPreAttackBoost"))
            out.officialNam.preAttackBoost = static_cast<float>(obj->getProperty("namPreAttackBoost"));
        if (obj->hasProperty("namPreSustainTight"))
            out.officialNam.preSustainTight = static_cast<float>(obj->getProperty("namPreSustainTight"));
        out.officialNam.modelName = obj->getProperty("namModelName").toString().toStdString();
        parseNamModelObj(obj->getProperty("namModel").getDynamicObject(), out.officialNam);
    }
    else if (obj->getProperty("architecture").toString() == "WaveNet" && obj->hasProperty("weights"))
    {
        // Direct raw .nam file loaded!
        out.valid = true;
        out.useOfficialNam = true;
        out.officialNam.inputGainDb = 0.0f;
        out.params.outputGain = 1.0f;
        out.cabIr.fill(0.0f);
        out.cabIr[0] = 1.0f;
        parseNamModelObj(obj, out.officialNam);
    }

    out.usePerceptualPolish = static_cast<bool>(obj->getProperty("usePerceptualPolish"));
    out.articulation.depthDb = obj->hasProperty("articulationDepthDb") ? juce::jlimit(0.0f, 12.0f, static_cast<float>(obj->getProperty("articulationDepthDb"))) : 0.0f;
    out.articulation.trim = obj->hasProperty("articulationTrim") ? juce::jlimit(0.1f, 4.0f, static_cast<float>(obj->getProperty("articulationTrim"))) : 1.0f;
    out.articulation.shelfHz = obj->hasProperty("articulationShelfHz") ? juce::jlimit(0.0f, 4000.0f, static_cast<float>(obj->getProperty("articulationShelfHz"))) : 0.0f;
    out.articulation.highTrim = obj->hasProperty("articulationHighTrim") ? juce::jlimit(0.5f, 2.0f, static_cast<float>(obj->getProperty("articulationHighTrim"))) : 1.0f;
    out.articulation.topHz = obj->hasProperty("articulationTopHz") ? juce::jlimit(0.0f, 20000.0f, static_cast<float>(obj->getProperty("articulationTopHz"))) : 0.0f;
    out.articulation.highLiftDb = obj->hasProperty("articulationHighLiftDb") ? juce::jlimit(0.0f, 12.0f, static_cast<float>(obj->getProperty("articulationHighLiftDb"))) : 0.0f;
    out.articulation.highDropDb = obj->hasProperty("articulationHighDropDb") ? juce::jlimit(0.0f, 12.0f, static_cast<float>(obj->getProperty("articulationHighDropDb"))) : 0.0f;
    out.articulation.highPartTrim = obj->hasProperty("articulationHighPartTrim") ? juce::jlimit(0.5f, 2.0f, static_cast<float>(obj->getProperty("articulationHighPartTrim"))) : 1.0f;
    out.articulation.toneLowSlope = obj->hasProperty("toneLevelLowSlope") ? juce::jlimit(-1.0f, 1.0f, static_cast<float>(obj->getProperty("toneLevelLowSlope"))) : 0.0f;
    out.articulation.toneHighSlope = obj->hasProperty("toneLevelHighSlope") ? juce::jlimit(-1.0f, 1.0f, static_cast<float>(obj->getProperty("toneLevelHighSlope"))) : 0.0f;
    out.articulation.toneMedianDb = obj->hasProperty("toneLevelMedianDb") ? static_cast<float>(obj->getProperty("toneLevelMedianDb")) : 0.0f;
    out.articulation.toneLowTrim = obj->hasProperty("toneLevelLowTrim") ? juce::jlimit(0.5f, 2.0f, static_cast<float>(obj->getProperty("toneLevelLowTrim"))) : 1.0f;
    out.articulation.toneHighTrim = obj->hasProperty("toneLevelHighTrim") ? juce::jlimit(0.5f, 2.0f, static_cast<float>(obj->getProperty("toneLevelHighTrim"))) : 1.0f;
    out.articulation.deFizzLpfHz = obj->hasProperty("postDeFizzLpfHz") ? static_cast<float>(obj->getProperty("postDeFizzLpfHz")) : 0.0f;
    if (out.usePerceptualPolish)
    {
        if (auto* po = obj->getProperty("perceptualPolish").getDynamicObject())
        {
            auto readFixed = [](const juce::var& v, auto& dst) {
                if (auto* a = v.getArray())
                    for (size_t i = 0; i < std::min<size_t>(static_cast<size_t>(a->size()), dst.size()); ++i)
                        dst[i] = static_cast<float>((*a)[static_cast<int>(i)]);
            };
            readFixed(po->getProperty("w1"), out.polishWeights.w1);
            readFixed(po->getProperty("b1"), out.polishWeights.b1);
            readFixed(po->getProperty("w2"), out.polishWeights.w2);
            readFixed(po->getProperty("b2"), out.polishWeights.b2);
            readFixed(po->getProperty("w3"), out.polishWeights.w3);
            readFixed(po->getProperty("b3"), out.polishWeights.b3);
            readFixed(po->getProperty("featMean"), out.polishWeights.featMean);
            readFixed(po->getProperty("featStd"), out.polishWeights.featStd);
            out.polishWeights.outputTrim = po->hasProperty("outputTrim") ? static_cast<float>(po->getProperty("outputTrim")) : 1.0f;
            out.polishWeights.deFizzLpfHz = po->hasProperty("deFizzLpfHz") ? static_cast<float>(po->getProperty("deFizzLpfHz")) : 0.0f;
            out.polishWeights.valid = true;
        }
    }

    return true;
}

juce::File TubForgeAudioProcessor::getPresetsDirectory()
{
   #ifndef TUBFORGE_PRESETS_FOLDER
    #define TUBFORGE_PRESETS_FOLDER "TubeForge - Unified"      // the owner's existing captures live here
   #endif
    auto dir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile(TUBFORGE_PRESETS_FOLDER).getChildFile("Presets");
    dir.createDirectory();
    return dir;
}

// Stock presets ship with the engine, in its Presets folder (read only; a capture of yours with the same name wins)
juce::File TubForgeAudioProcessor::getStockPresetsDirectory()
{
    const auto root = findProjectRoot();
    return root == juce::File() ? juce::File() : root.getChildFile("Presets");
}

juce::StringArray TubForgeAudioProcessor::listPresetNames()
{
    juce::StringArray names;
    for (const auto& f : getPresetsDirectory().findChildFiles(juce::File::findFiles, false, "*.tubforge"))
        names.add(f.getFileNameWithoutExtension());
    if (const auto stock = getStockPresetsDirectory(); stock.isDirectory())
        for (const auto& f : stock.findChildFiles(juce::File::findFiles, false, "*.tubforge"))
            names.addIfNotAlreadyThere(f.getFileNameWithoutExtension());
    names.sortNatural();
    return names;
}

bool TubForgeAudioProcessor::loadPresetByName(const juce::String& name)
{
    auto f = getPresetsDirectory().getChildFile(name + ".tubforge");
    if (!f.existsAsFile())
        if (const auto stock = getStockPresetsDirectory(); stock.isDirectory())
            f = stock.getChildFile(name + ".tubforge");
    if (!f.existsAsFile() || !loadProfileFromFile(f))
        return false;
    std::lock_guard<std::mutex> sl(statusMutex_);
    currentPresetName_ = name;
    captureStatus_ = "Preset loaded: " + name;
    if (const auto p = getActiveProfileCopy(); p.useOfficialNam && p.officialNam.valid)
        captureStatus_ << " (" << juce::String(p.officialNam.modelName) << ")";
    return true;
}

juce::String TubForgeAudioProcessor::getCurrentPresetName() const
{
    std::lock_guard<std::mutex> sl(statusMutex_);
    return currentPresetName_;
}

bool TubForgeAudioProcessor::saveProfileToFile(const juce::File& file) const
{
    auto p = getActiveProfileCopy();
    const juce::String json = juce::JSON::toString(profileToJson(p), false);
    return file.replaceWithText(json);
}

bool TubForgeAudioProcessor::loadProfileFromFile(const juce::File& file)
{
    const juce::var parsed = juce::JSON::parse(file.loadFileAsString());
    tubforge::AmpCaptureProfile loaded;
    if (!jsonToProfile(parsed, loaded))
        return false;

    tubforge::fitCabToRate(loaded, currentSampleRate_);
    {
        std::lock_guard<std::mutex> lock(profileMutex_);
        activeProfile_ = loaded;
    }
    profileDirty_.store(true);
    {
        std::lock_guard<std::mutex> sl(statusMutex_);
        captureStatus_ = "Loaded: " + juce::String(loaded.useOfficialNam && loaded.officialNam.valid ? loaded.officialNam.modelName : loaded.name);
    }
    return true;
}

bool TubForgeAudioProcessor::loadCustomCabIrFile(const juce::File& file)
{
    tubforge::StereoAudioBuffer buf;
    juce::String err;
    if (!readAudioFile(formatManager_, file, buf, err) || buf.left.empty())
        return false;

    std::vector<float> ir = buf.left;
    // Trim leading silence up to 8 samples before peak
    size_t pk = 0;
    float maxV = 0.0f;
    for (size_t i = 0; i < std::min<size_t>(ir.size(), 4096); ++i)
    {
        if (std::abs(ir[i]) > maxV) { maxV = std::abs(ir[i]); pk = i; }
    }
    const size_t start = (pk > 8) ? (pk - 8) : 0;

    std::array<float, tubforge::kCabIrLength> newIr {};
    double energy = 0.0;
    const size_t copyLen = std::min<size_t>(tubforge::kCabIrLength, ir.size() - start);
    for (size_t i = 0; i < copyLen; ++i)
    {
        float v = ir[start + i];
        if (i >= tubforge::kCabIrLength - 64)
        {
            const double t = static_cast<double>(i - (tubforge::kCabIrLength - 64)) / 64.0;
            v *= static_cast<float>(0.5 * (1.0 + std::cos(tubforge::kPi * t)));
        }
        newIr[i] = v;
        energy += static_cast<double>(v) * v;
    }
    const float norm = (energy > 1e-12) ? static_cast<float>(1.0 / std::sqrt(energy)) : 1.0f;
    for (float& v : newIr) v *= norm;

    {
        std::lock_guard<std::mutex> lock(profileMutex_);
        activeProfile_.cabIr = newIr;
        activeProfile_.cabModelName = file.getFileNameWithoutExtension().toStdString();
        tubforge::fitCabToRate(activeProfile_, currentSampleRate_);
    }
    profileDirty_.store(true);
    {
        std::lock_guard<std::mutex> sl(statusMutex_);
        captureStatus_ = "Loaded Studio Cab IR: " + file.getFileNameWithoutExtension();
    }
    return true;
}

int TubForgeAudioProcessor::readTunerInput(float* dst, int n) const noexcept
{
    const uint32_t w = tunerWrite_.load(std::memory_order_acquire);
    if (n <= 0 || static_cast<uint32_t>(n) > kTunerRing / 2 || w < static_cast<uint32_t>(n)) return 0;
    for (int i = 0; i < n; ++i)
        dst[i] = tunerRing_[(w - static_cast<uint32_t>(n) + static_cast<uint32_t>(i)) & (kTunerRing - 1)];
    return n;
}

void TubForgeAudioProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    auto xml = state.createXml();
    auto profileJson = juce::JSON::toString(profileToJson(getActiveProfileCopy()), true);
    xml->setAttribute("tubforgeProfileJson", profileJson);
    tubforge::gateparams::saveLearned(*xml, smartGate_);
    copyXmlToBinary(*xml, destData);
}

void TubForgeAudioProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    std::unique_ptr<juce::XmlElement> xmlState(getXmlFromBinary(data, sizeInBytes));
    if (xmlState != nullptr && xmlState->hasTagName(apvts.state.getType()))
    {
        const auto profileJson = xmlState->getStringAttribute("tubforgeProfileJson");
        xmlState->removeAttribute("tubforgeProfileJson");
        tubforge::gateparams::loadLearned(*xmlState, smartGate_);
        apvts.replaceState(juce::ValueTree::fromXml(*xmlState));
        playPreview(kPreviewNone);              // a state recalled by the host never starts or keeps a preview

        // the host's "reset to default" recalls the state the plugin had when it was added: no capture loaded.
        // Then the window goes back to empty too: no DI, no song.
        if (profileJson.isEmpty() || profileJson == juce::JSON::toString(profileToJson(tubforge::AmpCaptureProfile{}), true))
        {
            if (!isCapturing())
            {
                clearDi();
                clearSong();
            }
            {
                std::lock_guard<std::mutex> sl(statusMutex_);
                currentPresetName_.clear();
            }
            setStatus("Load or record your DI, then load the song.");
        }

        if (profileJson.isNotEmpty())
        {
            tubforge::AmpCaptureProfile loaded;
            if (jsonToProfile(juce::JSON::parse(profileJson), loaded))
            {
                tubforge::fitCabToRate(loaded, currentSampleRate_);
                std::lock_guard<std::mutex> lock(profileMutex_);
                activeProfile_ = loaded;
                profileDirty_.store(true);
            }
        }
    }
}

juce::AudioProcessorEditor* TubForgeAudioProcessor::createEditor()
{
    return new TubForgeAudioProcessorEditor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new TubForgeAudioProcessor();
}
