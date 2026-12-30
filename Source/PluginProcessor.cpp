#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "gate/SmartGateParams.h"
#include "PresetRow.h"

#include <cmath>
#include <numeric>

TubForgeAudioProcessor::TubForgeAudioProcessor()
    : AudioProcessor(BusesProperties()
          .withInput("Input", juce::AudioChannelSet::stereo(), true)
          .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      apvts(*this, nullptr, "PARAMETERS", createParameterLayout())
{
    for(auto* param:getParameters())
        if(auto* q=dynamic_cast<juce::RangedAudioParameter*>(param))
            if(q->paramID!="outputDb" && q->paramID!="masterOut" && q->paramID!="levelMatch") apvts.addParameterListener(q->paramID,this);
    mainInput_=apvts.getRawParameterValue("masterIn");
    mainOutput_=apvts.getRawParameterValue("masterOut");
    levelMatchRef_=apvts.getRawParameterValue("levelMatch");
    formatManager_.registerBasicFormats();
    gateRefs_ = std::make_unique<tubforge::gateparams::Refs>(apvts);
    int k = 0;
    for (const char* id : { "inputDb", "gainScale", "tightOffset", "bassDb", "midDb", "trebleDb", "presenceDb", "gateDb", "outputDb", "cabEnabled" })
        ampRefs_[static_cast<size_t>(k++)] = apvts.getRawParameterValue(id);
    k = 0;
    for (const char* id : { "r_inputDb", "r_gainScale", "r_tightOffset", "r_bassDb", "r_midDb", "r_trebleDb", "r_presenceDb", "r_gateDb", "r_outputDb", "r_cabEnabled" })
        ampRefsR_[static_cast<size_t>(k++)] = apvts.getRawParameterValue(id);
    ampOn_=apvts.getRawParameterValue("ampOn");
    ampOnR_=apvts.getRawParameterValue("r_ampOn");
    limOn_=apvts.getRawParameterValue("limOn");
    driveOn_=apvts.getRawParameterValue("driveOn");
    driveOnR_=apvts.getRawParameterValue("r_driveOn");
    stereoMode_=apvts.getRawParameterValue("stereoMode");
    limiterRef_ = apvts.getRawParameterValue("limiter");
    for (size_t i=0; i<rig_.refs.size(); ++i)
    {
        rig_.refs[i]=apvts.getRawParameterValue(tubforge::RigEffects::ids[i]);
        rigR_.refs[i]=apvts.getRawParameterValue(tubforge::RigEffects::idsR[i]);
    }
    for (int i=0; i<tubforge::RigEffects::kEq32Bands; ++i)
    {
        rig_.eq32Refs[size_t(i)]=apvts.getRawParameterValue(tubforge::RigEffects::eq32Ids[i]);
        rigR_.eq32Refs[size_t(i)]=apvts.getRawParameterValue(tubforge::RigEffects::eq32IdsR[i]);
    }
    ampEngine_.prepare(44100.0);
    ampEngineR_.prepare(44100.0);
    adoptActiveProfile(0);
    adoptActiveProfile(1);
    tubforge::presetstore::applyStartup(apvts, tubforge::presetstore::settingsIds(), "Settings");   // the player's own starting values
   #ifndef TUBFORGE_BENCH            // measurements start from no capture
    if (!loadPresetByName(kDefaultPresetName))
        loadPresetByName("Killswitch Engage - Atonement (I Am Broken Too)");
   #endif
}

// The active profile has changed: the audio side adopts it at its next block, the saved state is rebuilt on demand
void TubForgeAudioProcessor::markProfileChanged(int channel)
{
    inputMatch.edited();
    profileGen_.fetch_add(1);
    if (channel == 1) profileDirtyR_.store(true);
    else profileDirty_.store(true);
}

// The audio side takes over the active profile (caller holds profileMutex_, or nothing else can touch it yet)
void TubForgeAudioProcessor::adoptActiveProfile(int channel)
{
    if (channel == 1)
    {
        ampEngineR_.setProfile(activeProfileR_);
        lastEqR_ = true;
    }
    else
    {
        ampEngine_.setProfile(activeProfile_);
        lastEq_ = true;
        presetGateRange_.store(activeProfile_.gatePlayRangeDb);
    }
}

TubForgeAudioProcessor::~TubForgeAudioProcessor()
{
    for(auto* param:getParameters())
        if(auto* q=dynamic_cast<juce::RangedAudioParameter*>(param))
            if(q->paramID!="outputDb" && q->paramID!="masterOut" && q->paramID!="levelMatch") apvts.removeParameterListener(q->paramID,this);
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
        juce::ParameterID("gateDb", 1), "Gate", juce::NormalisableRange<float>(-90.0f, -20.0f, 0.5f), -90.0f));   // off in a new TubeForge: the Smart Gate does the gating
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("outputDb", 1), "Output", juce::NormalisableRange<float>(-24.0f, 12.0f, 0.1f), -2.5f));   // 2.5 dB under the captured level, so the limiter rarely has to act
    params.push_back(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID("cabEnabled", 1), "Cab IR", true));
    params.push_back(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID("levelMatch", 1), "Match level", true));
    params.push_back(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID("limiter", 1), "Limiter", false));
    tubforge::gateparams::add(params, false);          // Gate tab: off in a new TubeForge (the trained amp is quiet by itself)
    tubforge::reverb::params::add(params);             // Reverb tab: off in a new TubeForge
    auto add = [&](const char* id, const char* label, float lo, float hi, float step, float initial) {
        params.push_back(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID(id, 1), label,
            juce::NormalisableRange<float>(lo,hi,step), initial));
    };
    params.push_back(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID("rigDrive",1),
        "Pedal", juce::StringArray{"Bypass","Boost","Green OD","Crunch","Preamp"},0));
    add("pedalGain","Drive",0,1,.01f,.35f);
    add("pedalTone","Tone",0,1,.01f,.5f);
    add("pedalLevel","Pedal level",0,1,.01f,.5f);
    add("cabLow","Low cut Hz",20,500,1,20);
    add("cabHigh","High cut Hz",2000,20000,10,20000);
    add("cabLevel","Cab level dB",-18,12,.1f,0);
    params.push_back(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("eqOn",1),"Match EQ",true));
    for (auto id : {"eq100","eq250","eq800","eq2k","eq5k","eq8k"})
        add(id,id,-12,12,.1f,0);
    for (int i=0; i<tubforge::RigEffects::kEq32Bands; ++i)
    {
        juce::String lbl = juce::String("EQ ") + tubforge::RigEffects::kEq32Labels[i] + " Hz";
        params.push_back(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID(tubforge::RigEffects::eq32Ids[i], 1), lbl,
            juce::NormalisableRange<float>(-12.f, 12.f, 0.1f), 0.f));
    }
    add("limInput","Limiter input dB",-12,18,.1f,0);
    add("limCeiling","Ceiling dB",-24,0,.1f,-.3f);
    add("limRelease","Release ms",5,800,1,60);
    params.push_back(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("limBefore",1),"Limit before reverb",false));

    for (auto id : {"ampOn", "limOn", "driveOn"})
        params.push_back(std::make_unique<juce::AudioParameterBool>(juce::ParameterID(id,1),
            juce::String(id)=="ampOn" ? "Amp enabled" : juce::String(id)=="limOn" ? "Limiter enabled" : "Drive enabled", true));
    add("masterIn","Rig input dB",-24,18,.1f,0);
    add("masterOut","Rig output dB",-36,12,.1f,0);

    // Stereo Dual-Rig mode (default OFF = Mono) + independent Right channel parameters
    params.push_back(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("stereoMode", 1), "Stereo mode", false));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("r_inputDb", 1), "Right Input", juce::NormalisableRange<float>(-18.0f, 18.0f, 0.1f), 0.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("r_gainScale", 1), "Right Gain", juce::NormalisableRange<float>(0.25f, 2.5f, 0.01f, 0.7f), 1.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("r_tightOffset", 1), "Right Tight", juce::NormalisableRange<float>(-100.0f, 200.0f, 1.0f), 0.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("r_bassDb", 1), "Right Bass", juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("r_midDb", 1), "Right Mid", juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("r_trebleDb", 1), "Right Treble", juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("r_presenceDb", 1), "Right Presence", juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("r_gateDb", 1), "Right Gate", juce::NormalisableRange<float>(-90.0f, -20.0f, 0.5f), -90.0f));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("r_outputDb", 1), "Right Output", juce::NormalisableRange<float>(-24.0f, 12.0f, 0.1f), -2.5f));
    params.push_back(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID("r_cabEnabled", 1), "Right Cab IR", true));
    params.push_back(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID("r_rigDrive", 1),
        "Right Pedal", juce::StringArray{"Bypass","Boost","Green OD","Crunch","Preamp"}, 0));
    add("r_pedalGain","Right Drive",0,1,.01f,.35f);
    add("r_pedalTone","Right Tone",0,1,.01f,.5f);
    add("r_pedalLevel","Right Pedal level",0,1,.01f,.5f);
    add("r_cabLow","Right Low cut Hz",20,500,1,20);
    add("r_cabHigh","Right High cut Hz",2000,20000,10,20000);
    add("r_cabLevel","Right Cab level dB",-18,12,.1f,0);
    params.push_back(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("r_eqOn", 1), "Right Match EQ", true));
    for (auto id : {"r_eq100","r_eq250","r_eq800","r_eq2k","r_eq5k","r_eq8k"})
        add(id,id,-12,12,.1f,0);
    for (int i=0; i<tubforge::RigEffects::kEq32Bands; ++i)
    {
        juce::String lbl = juce::String("Right EQ ") + tubforge::RigEffects::kEq32Labels[i] + " Hz";
        params.push_back(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID(tubforge::RigEffects::eq32IdsR[i], 1), lbl,
            juce::NormalisableRange<float>(-12.f, 12.f, 0.1f), 0.f));
    }
    for (auto id : {"r_ampOn", "r_driveOn"})
        params.push_back(std::make_unique<juce::AudioParameterBool>(juce::ParameterID(id, 1),
            juce::String(id)=="r_ampOn" ? "Right Amp enabled" : "Right Drive enabled", true));
    return { params.begin(), params.end() };
}

void TubForgeAudioProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    currentSampleRate_ = (sampleRate > 8000.0) ? sampleRate : 44100.0;
    inTrim_.reset(currentSampleRate_,.02);
    outTrim_.reset(currentSampleRate_,.02);
    inTrim_.setCurrentAndTargetValue(juce::Decibels::decibelsToGain(mainInput_->load()));
    outTrim_.setCurrentAndTargetValue(juce::Decibels::decibelsToGain(mainOutput_->load()));
    inputMatch.prepare(currentSampleRate_);
    ampEngine_.prepare(currentSampleRate_);
    ampEngineR_.prepare(currentSampleRate_);
    rig_.pedal = {};
    rig_.lo.reset(); rig_.hi.reset(); rig_.envelope=1;
    for (auto& f : rig_.filters) f.reset();
    for (auto& f : rig_.eq32Filters) f.reset();
    rigR_.pedal = {};
    rigR_.lo.reset(); rigR_.hi.reset(); rigR_.envelope=1;
    for (auto& f : rigR_.filters) f.reset();
    for (auto& f : rigR_.eq32Filters) f.reset();
    smartGate_.prepare(currentSampleRate_);
    sgPost_.assign(8192, 1.0f); sgPostPos_ = 0;
    reverb_.prepare(currentSampleRate_, samplesPerBlock);
    {
        const size_t n = static_cast<size_t>(std::max(16384, samplesPerBlock));
        rvRig_.assign(n, 0.0f); rvRigR_.assign(n, 0.0f); rvGain_.assign(n, 0.0f); rvSongL_.assign(n, 0.0f); rvSongR_.assign(n, 0.0f);
    }
    {
        std::lock_guard<std::mutex> lock(profileMutex_);
        tubforge::fitCabToRate(activeProfile_, currentSampleRate_);     // matched cabinet rebuilt for the host's rate
        tubforge::fitCabToRate(activeProfileR_, currentSampleRate_);
        adoptActiveProfile(0);
        adoptActiveProfile(1);
    }
    // The REC DI buffer (kMaxDiRecordSec) is allocated when REC DI is first pressed (startDiRecording, message thread), not for
    // every instance; here it only follows a change of sample rate while a recording is running.
    if (isRecordingDi_.load())
        recBuffer_.assign(static_cast<size_t>(currentSampleRate_ * kMaxDiRecordSec), 0.0f);
    else if (recBuffer_.size() != static_cast<size_t>(currentSampleRate_ * kMaxDiRecordSec))
        std::vector<float>().swap(recBuffer_);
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
    ampEngineR_.reset();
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
            adoptActiveProfile(0);
        else
            profileDirty_.store(true);
    }
    if (profileDirtyR_.exchange(false))
    {
        std::unique_lock<std::mutex> lock(profileMutex_, std::try_to_lock);
        if (lock.owns_lock())
            adoptActiveProfile(1);
        else
            profileDirtyR_.store(true);
    }
    const bool stereo = stereoMode_ != nullptr && stereoMode_->load() > 0.5f;
    const int lat = stereo ? std::max(ampEngine_.latencySamples(), ampEngineR_.latencySamples())
                           : ampEngine_.latencySamples();
    if (getLatencySamples() != lat)
        setLatencySamples(lat);

    const bool ampOn=ampOn_->load()>.5f, driveOn=driveOn_->load()>.5f;
    const bool ampOnR=ampOnR_->load()>.5f, driveOnR=driveOnR_->load()>.5f;
    rig_.update(currentSampleRate_,limiterRef_->load()>.5f && limOn_->load()>.5f);
    if (stereo)
        rigR_.update(currentSampleRate_, false);
    if (lastEq_ != rig_.eq || voiceCabDirty_.load())
    {
        std::unique_lock<std::mutex> lock(profileMutex_,std::try_to_lock);
        if (lock.owns_lock())
        {
            voiceCabDirty_.store(false);
            ampEngine_.setCabinet(activeProfile_,rig_.eq);
            ampEngine_.setParams(activeProfile_.params);
            lastEq_=rig_.eq;
        }
    }
    if (stereo && (lastEqR_ != rigR_.eq || voiceCabDirtyR_.load()))
    {
        std::unique_lock<std::mutex> lock(profileMutex_,std::try_to_lock);
        if (lock.owns_lock())
        {
            voiceCabDirtyR_.store(false);
            ampEngineR_.setCabinet(activeProfileR_,rigR_.eq);
            ampEngineR_.setParams(activeProfileR_.params);
            lastEqR_=rigR_.eq;
        }
    }
    // the knobs: read through pointers looked up once; the amp's filters are redesigned only when one has moved
    tubforge::UserToneControls ctrl;
    ctrl.inputDb = ampRefs_[0]->load();
    ctrl.gainScale = ampRefs_[1]->load();
    ctrl.tightHzOffset = ampRefs_[2]->load();
    ctrl.bassDb = ampRefs_[3]->load();
    ctrl.midDb = ampRefs_[4]->load();
    ctrl.trebleDb = ampRefs_[5]->load();
    ctrl.presenceDb = ampRefs_[6]->load();
    ctrl.gateDb = ampRefs_[7]->load();
    ctrl.outputDb = ampRefs_[8]->load();
    ctrl.cabEnabled = ampRefs_[9]->load() > 0.5f;
    ctrl.levelMatch = levelMatchRef_ == nullptr || levelMatchRef_->load() > 0.5f;
    if (!(ctrl == lastControls_))
    {
        ampEngine_.setUserControls(ctrl);
        lastControls_ = ctrl;
    }
    tubforge::UserToneControls ctrlR;
    if (stereo)
    {
        ctrlR.inputDb = ampRefsR_[0]->load();
        ctrlR.gainScale = ampRefsR_[1]->load();
        ctrlR.tightHzOffset = ampRefsR_[2]->load();
        ctrlR.bassDb = ampRefsR_[3]->load();
        ctrlR.midDb = ampRefsR_[4]->load();
        ctrlR.trebleDb = ampRefsR_[5]->load();
        ctrlR.presenceDb = ampRefsR_[6]->load();
        ctrlR.gateDb = ampRefsR_[7]->load();
        ctrlR.outputDb = ampRefsR_[8]->load();
        ctrlR.cabEnabled = ampRefsR_[9]->load() > 0.5f;
        ctrlR.levelMatch = ctrl.levelMatch;
        if (!(ctrlR == lastControlsR_))
        {
            ampEngineR_.setUserControls(ctrlR);
            lastControlsR_ = ctrlR;
        }
    }
    {
        auto gp = tubforge::gateparams::read(*gateRefs_);
        // the capture says how gentle the gate may be with this amp (see the engine's [Gate] step).  A capture that
        // could not measure it (no chord endings in its DI) gets a gentle 40 dB: the trained amp is quiet by itself,
        // and the strict 24 dB took pinch harmonics and dying notes (they ring 15-25 dB under the pick attack).
        const float r = presetGateRange_.load(std::memory_order_relaxed);
        gp.playRangeDb = r >= 12.0f ? r : 40.0f;
        smartGate_.setParams(gp);
    }

    const int numSamples = buffer.getNumSamples();
    const int numInCh = getTotalNumInputChannels();
    const int numOutCh = getTotalNumOutputChannels();

    const float* inL = (numInCh > 0) ? buffer.getReadPointer(0) : nullptr;
    const float* inR = (numInCh > 1) ? buffer.getReadPointer(1) : nullptr;
    float* outL = (numOutCh > 0) ? buffer.getWritePointer(0) : nullptr;
    float* outR = (numOutCh > 1) ? buffer.getWritePointer(1) : nullptr;

    const bool recording = isRecordingDi_.load();
    size_t recPos = recWritePos_.load();
    const size_t recCap = recording ? recBuffer_.size() : 0;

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
    // Smart Gate after the amp too: its opening (from the DI) closes the amp's output, lined up with the amp's latency.
    // Gate open or off: the gain is exactly 1 and the signal is untouched.
    const int sgLat = std::clamp(ampEngine_.latencySamples(), 0, 8000);
    auto postGateGain = [&]() noexcept {                 // call once per sample, after the Smart Gate has seen it
        if (sgPost_.empty()) return 1.0f;
        const uint32_t mask = static_cast<uint32_t>(sgPost_.size() - 1);
        sgPost_[sgPostPos_ & mask] = smartGate_.openGain();
        const float g = sgPost_[(sgPostPos_ - static_cast<uint32_t>(sgLat)) & mask];
        ++sgPostPos_;
        return g;
    };

    // The live input: the guitar DI is typically on Left (Ch 1), or mono summed if the input is stereo.  It is also
    // what REC DI records.
    inputMatch.block();
    inTrim_.setTargetValue(juce::Decibels::decibelsToGain(mainInput_->load()));
    outTrim_.setTargetValue(juce::Decibels::decibelsToGain(mainOutput_->load()));
    auto trimOutput=[&]() noexcept {
        for(int i=0;i<numSamples;++i) {
            const float gain=outTrim_.getNextValue();
            outL[i]*=gain;
            if(outR) outR[i]*=gain;
        }
    };
    auto liveInput = [&](int i) noexcept {
        float v = 0.0f;
        if (inL != nullptr && inR != nullptr)
            v = (std::abs(inR[i]) > 1e-6f) ? 0.5f * (inL[i] + inR[i]) : inL[i];
        else if (inL != nullptr)
            v = inL[i];
        v *= inTrim_.getNextValue();
        if (recording && recPos < recCap)
            recBuffer_[recPos++] = v;
        return inputMatch.process(v);
    };
    // The rig: Smart Gate (off = the DI unchanged) -> amp -> the gate's opening after the amp.  The DI also goes to
    // the input meter and the tuner.
    auto gateDi = [&](float di, float& openGain) noexcept {
        inPeak = std::max(inPeak, std::abs(di));
        tunerRing_[tw++ & (kTunerRing - 1)] = di;
        const float gated = smartGate_.processSample(di);
        openGain = postGateGain();
        return gated;
    };
    auto runRigStereo = [&](float di, float& wetL, float& wetR) noexcept {
        float g = 1.0f;
        const float gated = gateDi(di, g);
        const float xL = driveOn ? rig_.pedal.process(gated) : gated;
        const float aL = ampOn ? ampEngine_.processSample(xL) : ampEngine_.bypassAmp(xL);
        wetL = rig_.post(aL * g, ctrl.cabEnabled);
        if (stereo)
        {
            const float xR = driveOnR ? rigR_.pedal.process(gated) : gated;
            const float aR = ampOnR ? ampEngineR_.processSample(xR) : ampEngineR_.bypassAmp(xR);
            wetR = rigR_.post(aR * g, ctrlR.cabEnabled);
        }
        else
        {
            wetR = wetL;
        }
    };

    if (pvKind_ == kPreviewNone)
    {
    // ---- no preview: chunked processing so each neural amp gets contiguous samples
    constexpr int kChunk = 128;
    float rigL[kChunk], rigR[kChunk], open[kChunk];
    for (int pos = 0; pos < numSamples; pos += kChunk)
    {
        const int m = std::min(kChunk, numSamples - pos);
        if (!stereo)
        {
            for (int i = 0; i < m; ++i)
            {
                const float gated = gateDi(liveInput(pos + i), open[i]);
                rigL[i] = driveOn ? rig_.pedal.process(gated) : gated;
            }
            if (ampOn) ampEngine_.processBlock(rigL, rigL, m);
            else for (int i=0;i<m;++i) rigL[i]=ampEngine_.bypassAmp(rigL[i]);
            for (int i = 0; i < m; ++i)
            {
                const float wet = rig_.post(rigL[i]*open[i],ctrl.cabEnabled);
                outPeak = std::max(outPeak, std::abs(wet));
                if (outL != nullptr) outL[pos + i] = wet;
                if (outR != nullptr) outR[pos + i] = wet;
            }
        }
        else
        {
            for (int i = 0; i < m; ++i)
            {
                const float gated = gateDi(liveInput(pos + i), open[i]);
                rigL[i] = driveOn ? rig_.pedal.process(gated) : gated;
                rigR[i] = driveOnR ? rigR_.pedal.process(gated) : gated;
            }
            if (ampOn) ampEngine_.processBlock(rigL, rigL, m);
            else for (int i=0;i<m;++i) rigL[i]=ampEngine_.bypassAmp(rigL[i]);
            if (ampOnR) ampEngineR_.processBlock(rigR, rigR, m);
            else for (int i=0;i<m;++i) rigR[i]=ampEngineR_.bypassAmp(rigR[i]);
            for (int i = 0; i < m; ++i)
            {
                const float wL = rig_.post(rigL[i]*open[i], ctrl.cabEnabled);
                const float wR = rigR_.post(rigR[i]*open[i], ctrlR.cabEnabled);
                outPeak = std::max(outPeak, std::max(std::abs(wL), std::abs(wR)));
                if (outL != nullptr && outR != nullptr)
                {
                    outL[pos + i] = wL;
                    outR[pos + i] = wR;
                }
                else if (outL != nullptr)
                {
                    outL[pos + i] = 0.5f * (wL + wR);
                }
            }
        }
    }
    // ---- the reverb: shared stereo room across L and R, then optional limiter, then master OUT knob (very last)
    if (outL != nullptr)
    {
        if (rig_.before) rig_.limit(outL, stereo ? outR : nullptr, numSamples);
        if (stereo && outR != nullptr)
            reverb_.processStereo(outL, outR, outL, outR, numSamples);
        else
            reverb_.process(outL, outL, outR, numSamples);
        if (!rig_.before) rig_.limit(outL,outR,numSamples);
        trimOutput();
        outPeak = 0.0f;
        for (int i = 0; i < numSamples; ++i)
            outPeak = std::max(outPeak, std::max(std::abs(outL[i]), outR != nullptr ? std::abs(outR[i]) : 0.0f));
    }
    }
    else
    {
    // ---- a preview is playing: the DI replaces the live input, or the song replaces the rig's output
    const float step = 1.0f / static_cast<float>(std::max(32.0, 0.006 * rate));     // 6 ms fades: no clicks
    const float stepFast = sourceGone ? std::max(step, 1.0f / static_cast<float>(std::max(1, numSamples))) : step;
    const auto* src = pvSource_;
    const juce::int64 fadeLen = static_cast<juce::int64>(1.0f / step) + 1;
    const bool reverbFits = static_cast<size_t>(numSamples) <= rvRig_.size() && static_cast<size_t>(numSamples) <= rvRigR_.size();
    for (int i = 0; i < numSamples; ++i)
    {
        const float live = liveInput(i);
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
        float wetL = 0.0f, wetR = 0.0f;
        runRigStereo((pvKind_ == kPreviewDi) ? live + g * (pl - live) : live, wetL, wetR);
        float oL = wetL, oR = wetR;
        if (pvKind_ == kPreviewSong) { oL = wetL + g * (pl - wetL); oR = wetR + g * (pr - wetR); }
        outPeak = std::max(outPeak, std::max(std::abs(oL), std::abs(oR)));
        if (outL != nullptr) outL[i] = oL;
        if (outR != nullptr) outR[i] = oR;
        if (reverbFits)
        {
            const bool song = pvKind_ == kPreviewSong;
            rvRig_[static_cast<size_t>(i)] = wetL;
            rvRigR_[static_cast<size_t>(i)] = wetR;
            rvGain_[static_cast<size_t>(i)] = song ? g : 0.0f;
            rvSongL_[static_cast<size_t>(i)] = pl;
            rvSongR_[static_cast<size_t>(i)] = pr;
        }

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
    // A replaced file must not be read after this block (its buffer may be freed): the fade above ends within the
    // block, but for some block sizes float rounding leaves the gain a hair above zero, so end it here for certain.
    if (sourceGone && pvKind_ != kPreviewNone)
    {
        pvKind_ = kPreviewNone;
        pvSource_ = nullptr;
        previewPlaying_.store(kPreviewNone);
    }
    // ---- the reverb: the last stage, on the rig only; the song preview stays dry on top of it, then master OUT knob (very last)
    if (reverbFits && outL != nullptr)
    {
        if (rig_.before) rig_.limit(rvRig_.data(), stereo ? rvRigR_.data() : nullptr, numSamples);
        if (stereo)
            reverb_.processStereo(rvRig_.data(), rvRigR_.data(), outL, outR, numSamples);
        else
            reverb_.process(rvRig_.data(), outL, outR, numSamples);
        if (!rig_.before) rig_.limit(outL,outR,numSamples);
        for (int i = 0; i < numSamples; ++i)
        {
            const auto k = static_cast<size_t>(i);
            const float g = rvGain_[k];
            if (outR != nullptr)
            {
                outL[i] += g * (rvSongL_[k] - outL[i]);
                outR[i] += g * (rvSongR_[k] - outR[i]);
            }
            else
            {
                outL[i] += g * (rvSongL_[k] - outL[i]);
            }
        }
        trimOutput();
        outPeak = 0.0f;
        for (int i = 0; i < numSamples; ++i)
            outPeak = std::max(outPeak, std::max(std::abs(outL[i]), outR != nullptr ? std::abs(outR[i]) : 0.0f));
    }
    }

    reduction_.store(-juce::Decibels::gainToDecibels(rig_.envelope));

    // the Windows volume, for the program of its own (setListenGain); ramped over the block, so a change never clicks
    {
        const float target = listenGain_.load(std::memory_order_relaxed);
        if (target != 1.0f || listenGainNow_ != 1.0f)
        {
            const float from = listenGainNow_, step = (target - from) / static_cast<float>(juce::jmax(1, numSamples));
            for (int ch = 0; ch < juce::jmin(numOutCh, buffer.getNumChannels()); ++ch)
            {
                float* d = buffer.getWritePointer(ch);
                for (int i = 0; i < numSamples; ++i)
                    d[i] *= from + step * static_cast<float>(i + 1);
            }
            listenGainNow_ = target;
        }
    }

    tunerWrite_.store(tw, std::memory_order_release);

    if (recording)
    {
        recWritePos_.store(recPos);    // full: the flag stays on, so the window stops it and keeps what was recorded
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
    // the audio thread looks at the buffer only while the flag is set, so it can be allocated here first
    const auto need = static_cast<size_t>(hostRate_.load() * kMaxDiRecordSec);
    if (!isRecordingDi_.load() && recBuffer_.size() != need)
        recBuffer_.assign(need, 0.0f);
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
        diBuffer_.sampleRate = hostRate_.load();
        diBuffer_.left.assign(recBuffer_.begin(), recBuffer_.begin() + static_cast<std::ptrdiff_t>(n));
        diBuffer_.right.clear();
        diSourceFile_ = juce::File();
        diIsLiveRecording_ = true;
        const double dur = static_cast<double>(n) / hostRate_.load();
        diLabel_ = "Recorded Live DI (" + juce::String(dur, 1) + "s" + (dur > kMaxSelectionSec ? ", the first 45 s are used)" : ")");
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
    return static_cast<float>(recWritePos_.load()) / static_cast<float>(hostRate_.load());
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
    // prefer a CUDA environment (NVIDIA), then GPU/DirectML (AMD/NVIDIA/Intel), then generic venv or bundled runtime
    auto pyExe = root.getChildFile(".venv_cuda/Scripts/python.exe");
    if (!pyExe.existsAsFile()) pyExe = root.getChildFile(".venv_gpu/Scripts/python.exe");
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

// A preset name no capture or stock preset has yet: "Song (0.42)", then "Song (0.42) 2", "Song (0.42) 3"...
// so every capture is a new preset and never overwrites an earlier one
static juce::String uniquePresetName(juce::String base)
{
    base = juce::File::createLegalFileName(base).trim();
    if (base.isEmpty()) base = "Capture";
    const auto mine = TubForgeAudioProcessor::getPresetsDirectory();
    const auto stock = TubForgeAudioProcessor::getStockPresetsDirectory();
    auto taken = [&](const juce::String& n) {
        return mine.getChildFile(n + ".tubforge").existsAsFile()
            || (stock != juce::File() && stock.getChildFile(n + ".tubforge").existsAsFile());
    };
    if (!taken(base)) return base;
    for (int i = 2;; ++i)
        if (const auto n = base + " " + juce::String(i); !taken(n))
            return n;
}

void TubForgeAudioProcessor::startCapture(tubforge::TargetMode mode, bool fastEngine, bool matchStockLevel)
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
                                  mode, fastEngine, matchStockLevel, targetName, hasSel, selS, selE]() mutable {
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
                // the capture's source (DI, the part of the song, its separated guitar) is kept too, so a later engine can retrain it
                juce::File outSource = tmpDir.getChildFile("auto_capture_result.tubsource");
                outSource.deleteFile();
                // the new preset's name: the song file, the part's start time, and " 2", " 3"... when that name is taken
                juce::String plannedName = tgtFile.getFileNameWithoutExtension();
                if (const int st = static_cast<int>(std::floor(selS + 0.5)); hasSel && st > 0)
                    plannedName << " (" << (st / 60) << "." << juce::String(st % 60).paddedLeft('0', 2) << ")";
                plannedName = uniquePresetName(plannedName);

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
                args.add("--user-amps");                               // your own amp captures
                args.add(getUserAmpsDirectory().getFullPathName());
                args.add("--user-cabs");
                args.add(getUserCabinetsDirectory().getFullPathName());
                args.add("--save-source");
                args.add(outSource.getFullPathName());
                args.add("--source-name");
                args.add(plannedName);
                args.add(matchStockLevel ? "--match-level" : "--no-match-level");

                setStatus(0.03f, "Starting the capture engine...");
                juce::ChildProcess proc;
                if (proc.start(args, juce::ChildProcess::wantStdOut | juce::ChildProcess::wantStdErr))
                {
                    // the engine reports as lines "PROGRESS <percent> <message>"
                    // any other line is kept: when the engine fails, its last line says why (Python's "...Error: ...")
                    juce::String lastOther;
                    auto onLine = [&setStatus, &lastOther](const juce::String& line) {
                        if (!line.startsWith("PROGRESS "))
                        {
                            if (line.contains("Error") || line.contains("Exception")) lastOther = line;
                            return;
                        }
                        const auto rest = line.fromFirstOccurrenceOf("PROGRESS ", false, false);
                        const int pct = rest.upToFirstOccurrenceOf(" ", false, false).getIntValue();
                        setStatus(juce::jlimit(0.0f, 1.0f, pct / 100.0f), rest.fromFirstOccurrenceOf(" ", false, false));
                    };
                    juce::String pending;
                    char buf[512];
                    while (proc.isRunning())
                    {
                        if (shuttingDown_.load()) { proc.kill(); break; }      // the plugin is being closed: do not wait for the capture
                        const int nRead = proc.readProcessOutput(buf, sizeof(buf) - 1);
                        if (nRead > 0)
                        {
                            buf[nRead] = '\0';
                            pending += juce::String::fromUTF8(buf, nRead);
                            while (pending.containsChar('\n'))
                            {
                                onLine(pending.upToFirstOccurrenceOf("\n", false, false).trim());
                                pending = pending.fromFirstOccurrenceOf("\n", false, false);
                            }
                        }
                        else
                        {
                            juce::Thread::sleep(40);
                        }
                    }

                    // whatever was still in the pipe
                    for (const auto& line : juce::StringArray::fromLines(proc.readAllProcessOutput()))
                        onLine(line);

                    if (outPreset.existsAsFile() && loadProfileFromFile(outPreset))
                    {
                        // every finished capture is a new preset; capturing the same part again never overwrites the earlier one
                        const auto presetName = plannedName;
                        if (outPreset.copyFileTo(getPresetsDirectory().getChildFile(presetName + ".tubforge")))
                        {
                            if (outSource.existsAsFile())
                                outSource.copyFileTo(getSourcesDirectory().getChildFile(presetName + ".tubsource"));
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
                        // say what went wrong: the engine's error (cut to fit the status line), or the song when there is none
                        auto why = lastOther.trim();
                        if (why.length() > 140) why = why.substring(0, 137) + "...";
                        setStatus(1.0f, why.isNotEmpty() ? "The capture failed - " + why
                                                         : "The capture failed. Check that the song file plays, then try again.");
                        isCapturing_.store(false);
                        return;
                    }
                }
            }
            // The full capture (NAM amp, noise training, clean-amp step) needs the engine. Never fall back quietly to the
            // fast matcher: its result has no amp model and is not trained on noise, so it would pass for a broken capture.
            setStatus(1.0f, !tgtFile.existsAsFile()
                                ? juce::String("The capture failed - the song file could not be read. Load it again, then capture.")
                                : juce::String("The capture failed - the capture engine is missing or damaged (")
                                      + (script.existsAsFile() ? "no Python runtime" : "no engine script")
                                      + "). Run the TubeForge setup again with the runtime pack next to it.");
            isCapturing_.store(false);
            return;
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
            tubforge::fitCabToRate(result, hostRate_.load());
            const std::array<float, 6> zeroEq {};
            const float matched = calibratePresetOutputGain(result, 0, 0.35f, 0.5f, 0.5f, zeroEq, nullptr);
            result.params.matchedOutputGain = matched;
            if (matchStockLevel)
                result.params.outputGain = matched;
            {
                std::lock_guard<std::mutex> pl(profileMutex_);
                inputMatch.reset();
                activeProfile_ = result;
            }
            markProfileChanged();

            // this capture is a new preset too, so the preset list never still shows the previous one
            juce::String base = tgtFile.existsAsFile() ? tgtFile.getFileNameWithoutExtension() : targetName;
            if (const int st = static_cast<int>(std::floor(selS + 0.5)); hasSel && st > 0)
                base << " (" << (st / 60) << "." << juce::String(st % 60).paddedLeft('0', 2) << ")";
            const auto presetName = uniquePresetName(base);
            const bool saved = saveProfileToFile(getPresetsDirectory().getChildFile(presetName + ".tubforge"));
            {
                std::lock_guard<std::mutex> sl(statusMutex_);
                currentPresetName_ = saved ? presetName : juce::String();
            }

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

tubforge::AmpCaptureProfile TubForgeAudioProcessor::getActiveProfileCopy(int channel) const
{
    std::lock_guard<std::mutex> lock(profileMutex_);
    return channel == 1 ? activeProfileR_ : activeProfile_;
}

juce::var TubForgeAudioProcessor::profileToJson(const tubforge::AmpCaptureProfile& p)
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty("name", juce::String(p.name));
    obj->setProperty("cabModelName", juce::String(p.cabModelName));
    obj->setProperty("noiseTrained",p.noiseTrained);
    obj->setProperty("captureSource",juce::String(p.sourceName));
    obj->setProperty("cabRate",p.cabRate);
    if (p.hasBaseCab)
    {
        juce::Array<juce::var> raw;
        for (auto v:p.baseCab) raw.add(v);
        obj->setProperty("baseCabIr",raw);
    }
    obj->setProperty("auditTop3", juce::String(p.auditTop3));
    obj->setProperty("sampleRate", p.sampleRate);
    obj->setProperty("valid", p.valid);
    obj->setProperty("targetWasFullMix", p.targetWasFullMix);
    obj->setProperty("matchScorePercent", p.matchScorePercent);
    if(p.voiceCount>0) {
        obj->setProperty("matchVoices",juce::JSON::parse(juce::String(p.matchVoices)));
        obj->setProperty("matchVoice",p.matchVoice);
    }
    if (p.hasMatchedEq32)
    {
        juce::Array<juce::var> eqArr;
        for (float g : p.matchedEq32) eqArr.add(g);
        obj->setProperty("matchEq32", eqArr);
    }
    obj->setProperty("smartGateRangeDb", p.gatePlayRangeDb);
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
    if (p.params.matchedOutputGain > 1e-6f)
        obj->setProperty("matchedOutputGain", p.params.matchedOutputGain);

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

static bool parseNamModelObj(juce::DynamicObject* nm, tubforge::OfficialNamWeights& dst)
{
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
}

bool TubForgeAudioProcessor::jsonToProfile(const juce::var& v, tubforge::AmpCaptureProfile& out)
{
    auto* obj = v.getDynamicObject();
    if (obj == nullptr) return false;

    out.name = obj->getProperty("name").toString().toStdString();
    out.noiseTrained = bool(v["noiseTrained"]) || bool(v["cleanAmp"]["kept"]);
    out.sourceName = v["captureSource"].toString().toStdString();
    out.cabRate = double(v["cabRate"]);
    if (auto* a=v["baseCabIr"].getArray(); a && a->size()==int(out.baseCab.size()))
    {
        out.hasBaseCab=true;
        for (int i=0;i<a->size();++i) out.baseCab[size_t(i)]=float((*a)[i]);
    }
    if (obj->hasProperty("cabModelName"))
        out.cabModelName = obj->getProperty("cabModelName").toString().toStdString();
    if (obj->hasProperty("auditTop3"))
        out.auditTop3 = obj->getProperty("auditTop3").toString().toStdString();
    out.sampleRate = static_cast<double>(obj->getProperty("sampleRate"));
    out.valid = static_cast<bool>(obj->getProperty("valid"));
    out.targetWasFullMix = static_cast<bool>(obj->getProperty("targetWasFullMix"));
    out.matchScorePercent = static_cast<float>(obj->getProperty("matchScorePercent"));
    if(auto* voices=v["matchVoices"].getArray(); voices && (voices->size()==1 || voices->size()==3)) {
        out.voiceCount=voices->size();
        out.matchVoice=juce::jlimit(0,out.voiceCount-1,int(v["matchVoice"]));
        out.matchVoices=juce::JSON::toString(v["matchVoices"],true).toStdString();
        const auto& item=voices->getReference(out.matchVoice);
        out.matchedNotes=int(item["notes"]);
        out.matchedSections=int(item["sections"]);
    }
    out.matchedEq32.fill(0.0f);
    out.hasMatchedEq32 = false;
    if (auto* eqArr = v["matchEq32"].getArray(); eqArr && eqArr->size() == 32)
    {
        for (int i = 0; i < 32; ++i)
            out.matchedEq32[size_t(i)] = juce::jlimit(-12.f, 12.f, float((*eqArr)[i]));
        out.hasMatchedEq32 = true;
    }
    if (obj->hasProperty("smartGateRangeDb"))
        out.gatePlayRangeDb = static_cast<float>(obj->getProperty("smartGateRangeDb"));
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
    if (obj->hasProperty("matchedOutputGain"))
        out.params.matchedOutputGain = static_cast<float>(obj->getProperty("matchedOutputGain"));
    else
        out.params.matchedOutputGain = 0.0f;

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

juce::File TubForgeAudioProcessor::libraryRoot()
{
    return tubforge::presetstore::folder("Presets").getParentDirectory();
}

juce::File TubForgeAudioProcessor::getPresetsDirectory()
{
    return tubforge::presetstore::folder("Presets/Yours");
}

// Setup creates a portable working library. Uninstalled development builds
// still read the checked-in stock pack until a library has been provisioned.
static bool hasLibrary()
{
    return TubForgeAudioProcessor::libraryRoot().getChildFile("Settings/Library.json").existsAsFile();
}

juce::File TubForgeAudioProcessor::getStockPresetsDirectory()
{
    if(hasLibrary()) return libraryRoot().getChildFile("Presets/Stock");
    const auto root=findProjectRoot();
    return root==juce::File()?juce::File():root.getChildFile("Captures/Presets");
}

namespace {
juce::String gearName(const juce::File& file,const juce::File& root)
{
    return "User: "+file.getRelativePathFrom(root).replaceCharacter(juce::File::getSeparatorChar(),'/')
                      .dropLastCharacters(file.getFileExtension().length());
}

bool readImpulse(const juce::File& file,std::vector<float>& samples,double& rate)
{
    juce::WavAudioFormat format;
    auto stream=file.createInputStream();
    if(!stream) return false;
    std::unique_ptr<juce::AudioFormatReader> r(format.createReaderFor(stream.release(),true));
    if (!r || r->lengthInSamples<=0 || r->numChannels<1 || r->sampleRate<8000 || r->sampleRate>384000) return false;
    rate=r->sampleRate;
    // Only the first 4096 frames and the IR after the detected peak are used.
    const int n=int(std::min<juce::int64>(4096+tubforge::kCabIrLength,r->lengthInSamples));
    juce::AudioBuffer<float> data(1,n);
    if(!r->read(&data,0,n,0,true,false)) return false;
    samples.assign(data.getReadPointer(0),data.getReadPointer(0)+n);
    return std::all_of(samples.begin(),samples.end(),[](float x){return std::isfinite(x);})
        && data.getMagnitude(0,0,std::min(4096,n))>1.e-6f;
}
juce::File matchFlag(const juce::File& f) { return f.getSiblingFile(f.getFileName()+".tubmatch"); }
}

bool TubForgeAudioProcessor::includedInMatching(const juce::File& f)
{
    return matchFlag(f).loadFileAsString().trim()!="exclude";
}

bool TubForgeAudioProcessor::includeInMatching(const juce::File& f,bool enabled)
{
    const auto flag=matchFlag(f);
    if (!f.existsAsFile() || (flag.exists() && flag.loadFileAsString().trim()!="exclude")) return false;
    return enabled ? (!flag.exists() || flag.deleteFile()) : flag.replaceWithText("exclude");
}

juce::File TubForgeAudioProcessor::getUserCabinetsDirectory()
{
    auto dir=libraryRoot().getChildFile("Cabinets/Yours");
    dir.createDirectory();
    return dir;
}

juce::Array<juce::File> TubForgeAudioProcessor::userFiles(bool cabinets)
{
    auto dir=cabinets?getUserCabinetsDirectory():getUserAmpsDirectory();
    auto files=dir.findChildFiles(juce::File::findFiles,true,cabinets?"*.wav":"*.nam",juce::File::FollowSymlinks::no);
    files.sort();
    return files;
}

TubForgeAudioProcessor::ImportResult TubForgeAudioProcessor::importGear(const juce::Array<juce::File>& files,bool cabinets)
{
    ImportResult result;
    const auto dir=cabinets?getUserCabinetsDirectory():getUserAmpsDirectory();
    auto existing=userFiles(cabinets);
    juce::String why;
    for(const auto& source:files)
    {
        std::vector<float> samples;
        double rate=0;
        if(!source.existsAsFile() || !source.hasFileExtension(cabinets?"wav":"nam")
           || !(cabinets?readImpulse(source,samples,rate):checkNamFile(source,why)))
        {
            ++result.skipped;
            continue;
        }
        juce::File target;
        for(const auto& other:existing)
            if(source==other || (source.getSize()==other.getSize() && source.hasIdenticalContentTo(other)))
            { target=other; break; }
        if(target.existsAsFile()) ++result.duplicates;
        else
        {
            target=dir.getNonexistentChildFile(source.getFileNameWithoutExtension(),source.getFileExtension());
            if(!source.copyFileTo(target)) { ++result.skipped; continue; }
            existing.add(target);
            ++result.added;
        }
        if(result.first==juce::File()) result.first=target;
    }
    result.message="Added "+juce::String(result.added)+"   /   Already in library "+juce::String(result.duplicates)
                  +"   /   Skipped "+juce::String(result.skipped);
    if(result.skipped) result.message+="   "+(why.isNotEmpty()?why:juce::String("Check file format and folder access"));
    return result;
}

std::vector<TubForgeAudioProcessor::CaptureEntry> TubForgeAudioProcessor::listCabinets()
{
    std::vector<CaptureEntry> out;
    const auto original=findProjectRoot().getChildFile("Captures/Cabinets");
    auto dir=hasLibrary()?libraryRoot().getChildFile("Cabinets/Stock"):original;
    auto index=juce::JSON::parse(original.getChildFile("index.json"));
    if (auto* rows=index.getArray())
        for (const auto& row:*rows)
        {
            CaptureEntry e;
            e.name=row["name"].toString();
            e.file=dir.getChildFile(row["file"].toString());
            e.from=row["credit"].toString();
            if (e.file.existsAsFile()) out.push_back(e);
        }
    const auto root=getUserCabinetsDirectory();
    for(const auto& file:userFiles(true))
    {
        CaptureEntry e;
        e.file=file; e.from="Yours"; e.name=gearName(file,root);
        e.section=file.getParentDirectory()==root?juce::String():file.getParentDirectory().getRelativePathFrom(root);
        std::vector<float> samples;
        double rate=0;
        e.usable=readImpulse(file,samples,rate);
        if(!e.usable) e.why="Invalid or silent WAV";
        out.push_back(e);
    }
    return out;
}

juce::File TubForgeAudioProcessor::getUserAmpsDirectory()
{
    auto dir=libraryRoot().getChildFile("Amps/Yours");
    dir.createDirectory();
    return dir;
}

// A .nam file the plugin can play: WaveNet, readable, and a layout the built-in NAM engine runs
bool TubForgeAudioProcessor::checkNamFile(const juce::File& f, juce::String& why)
{
    const auto v = juce::JSON::parse(f);
    auto* obj = v.getDynamicObject();
    if (obj == nullptr) { why = "not usable: can't read this file"; return false; }
    const auto arch = obj->getProperty("architecture").toString();
    if (arch != "WaveNet") { why = "not usable: " + (arch.isEmpty() ? juce::String("unknown") : arch) + " model, only WaveNet"; return false; }
    tubforge::AmpCaptureProfile p;
    if (!jsonToProfile(v, p) || !p.officialNam.valid) { why = "not usable: can't read the model"; return false; }
    tubforge::OfficialNamEngine e;
    if (!e.load(p.officialNam)) { why = "not usable: this WaveNet layout isn't supported"; return false; }
    return true;
}

std::vector<TubForgeAudioProcessor::CaptureEntry> TubForgeAudioProcessor::listAmpCaptures()
{
    std::vector<CaptureEntry> out;
    const auto root = findProjectRoot();
    auto kindName = [](const juce::String& c) {
        return c == "metal" ? juce::String("high gain") : c;
    };
    const bool portable=hasLibrary();
    // stock: the Captures pack (or, in a development folder, Models/bank_config.json)
    const auto pack = root.getChildFile("Captures").getChildFile("captures.json");
    if (root != juce::File() && pack.existsAsFile())
    {
        const auto v = juce::JSON::parse(pack);
        if (auto* arr = v.getProperty("amps", {}).getArray())
            for (const auto& a : *arr)
            {
                CaptureEntry e;
                e.name = a.getProperty("name", {}).toString();
                e.kind = kindName(a.getProperty("category", {}).toString());
                e.embeddedDrive = a["embeddedDrive"].toString();
                const auto author = a.getProperty("author", {}).toString();
                e.from = author.isEmpty() ? juce::String("Stock") : "Stock - " + author;
                e.file = (portable?libraryRoot().getChildFile("Amps/Stock"):root.getChildFile("Captures/Amps")).getChildFile(a.getProperty("file", {}).toString());
                if(portable && !e.file.existsAsFile()) continue;
                e.usable = e.file.existsAsFile();
                if (!e.usable) e.why = "missing: run the engine setup again";
                out.push_back(e);
            }
    }
    else if (root != juce::File())
    {
        const auto v = juce::JSON::parse(root.getChildFile("Models").getChildFile("bank_config.json"));
        if (auto* arr = v.getProperty("amps", {}).getArray())
            for (const auto& a : *arr)
            {
                CaptureEntry e;
                e.name = a.getProperty("name", {}).toString();
                e.kind = kindName(a.getProperty("category", {}).toString());
                e.embeddedDrive = a["embeddedDrive"].toString();
                e.from = "Stock";
                e.file = root.getChildFile(a.getProperty("path", {}).toString());
                e.usable = e.file.existsAsFile();
                if (!e.usable) e.why = "missing";
                out.push_back(e);
            }
    }
    // yours: My amps, and the older engine folder Models/User_NAMs
    juce::Array<juce::File> dirs { getUserAmpsDirectory() };
    if (!portable && root != juce::File()) dirs.add(root.getChildFile("Models").getChildFile("User_NAMs"));
    std::vector<CaptureEntry> yours;
    for (const auto& d : dirs)
        for (const auto& f : d.findChildFiles(juce::File::findFiles, true, "*.nam",juce::File::FollowSymlinks::no))
        {
            CaptureEntry e;
            e.name = gearName(f,d);
            e.section=f.getParentDirectory()==d?juce::String():f.getParentDirectory().getRelativePathFrom(d);
            e.kind = "-";
            e.from = "Yours";
            e.file = f;
            e.usable = checkNamFile(f, e.why);
            yours.push_back(e);
        }
    std::sort(yours.begin(), yours.end(), [](const auto& a, const auto& b) { return a.name.compareNatural(b.name) < 0; });
    out.insert(out.begin(), yours.begin(), yours.end());          // yours first
    return out;
}

// a string field of a preset, found in its text (a preset holds an amp network: parsing all of it for a list is slow)
static juce::String presetTextField(const juce::String& text, const juce::String& key)
{
    const int i = text.indexOf("\"" + key + "\"");
    if (i < 0) return {};
    const auto rest = text.substring(i + key.length() + 2, i + key.length() + 300).fromFirstOccurrenceOf(":", false, false).trimStart();
    return rest.startsWithChar('"') ? rest.substring(1).upToFirstOccurrenceOf("\"", false, false) : juce::String();
}

juce::File TubForgeAudioProcessor::getSourcesDirectory()
{
    auto dir = libraryRoot().getChildFile("Capture Sources");
    dir.createDirectory();
    return dir;
}

juce::File TubForgeAudioProcessor::findCaptureSource(const juce::File& preset)
{
    const auto dir = getSourcesDirectory();
    const auto named = presetTextField(preset.loadFileAsString(), "captureSource");
    if (named.isNotEmpty())
        if (const auto f = dir.getChildFile(juce::File::createLegalFileName(named) + ".tubsource"); f.existsAsFile()) return f;
    return dir.getChildFile(preset.getFileNameWithoutExtension() + ".tubsource");
}

void TubForgeAudioProcessor::startRetrain(const juce::String& presetName)
{
    if (isCapturing_.load()) return;
    auto setStatus = [this](float p, const juce::String& s) {
        captureProgress_.store(p);
        std::lock_guard<std::mutex> sl(statusMutex_);
        captureStatus_ = s;
    };
    const auto preset = resolvePreset(presetName);
    if (!preset.existsAsFile()) { setStatus(1.f, "Preset moved or removed. Choose it again."); return; }
    const auto source = findCaptureSource(preset);
    const auto title = preset.getFileNameWithoutExtension();
    const auto root = findProjectRoot();
    const auto script = root.getChildFile("Tools/tubforge_engine.py");
    const auto pyExe = findPython(root);
    if (!source.existsAsFile()) { setStatus(1.0f, "No capture source is kept for this preset on this PC, so it cannot be retrained."); return; }
    if (!script.existsAsFile() || !pyExe.existsAsFile()) { setStatus(1.0f, "The capture engine was not found."); return; }
    playPreview(kPreviewNone);
    if (captureThread_.joinable())
        captureThread_.join();
    isCapturing_.store(true);
    captureProgress_.store(0.02f);
    captureThread_ = std::thread([this, presetName=title, source, root, script, pyExe, setStatus]() {
        auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("TubeForgeUnified");
        tmpDir.createDirectory();
        juce::TemporaryFile tempResult(tmpDir.getChildFile("rematch-" + juce::Uuid().toString() + ".tubforge"));
        const auto outPreset = tempResult.getFile();
        juce::StringArray args { pyExe.getFullPathName(), script.getFullPathName(), source.getFullPathName(), "--preset", outPreset.getFullPathName(),
                                 "--root", root.getFullPathName(), "--user-amps", getUserAmpsDirectory().getFullPathName(),
                                 "--user-cabs", getUserCabinetsDirectory().getFullPathName(),
                                 "--source-name", source.getFileNameWithoutExtension() };
        setStatus(0.03f, "Retraining " + presetName + ": starting the capture engine...");
        juce::ChildProcess proc;
        if (proc.start(args, juce::ChildProcess::wantStdOut | juce::ChildProcess::wantStdErr))
        {
            auto onLine = [&](const juce::String& line) {
                if (!line.startsWith("PROGRESS ")) return;
                const auto rest = line.fromFirstOccurrenceOf("PROGRESS ", false, false);
                setStatus(juce::jlimit(0.0f, 1.0f, rest.upToFirstOccurrenceOf(" ", false, false).getIntValue() / 100.0f),
                          "Retraining: " + rest.fromFirstOccurrenceOf(" ", false, false));
            };
            juce::String pending;
            char buf[512];
            while (proc.isRunning())
            {
                if (shuttingDown_.load()) { proc.kill(); break; }
                const int nRead = proc.readProcessOutput(buf, sizeof(buf) - 1);
                if (nRead <= 0) { juce::Thread::sleep(40); continue; }
                buf[nRead] = '\0';
                pending += juce::String::fromUTF8(buf, nRead);
                while (pending.containsChar('\n'))
                {
                    onLine(pending.upToFirstOccurrenceOf("\n", false, false).trim());
                    pending = pending.fromFirstOccurrenceOf("\n", false, false);
                }
            }
            for (const auto& line : juce::StringArray::fromLines(proc.readAllProcessOutput()))
                onLine(line);
        }
        const auto newName = uniquePresetName(presetName.endsWith(" retrained") ? presetName : presetName + " retrained");
        const auto destination = getPresetsDirectory().getChildFile(newName + ".tubforge");
        if (!outPreset.existsAsFile() || !juce::JSON::parse(outPreset).isObject())
            setStatus(1.0f, "The retrain failed. The preset is unchanged.");
        else if (!outPreset.copyFileTo(destination))
            setStatus(1.0f, "Could not save the new preset. The current rig is unchanged.");
        else if (!loadPresetByName(newName))
            setStatus(1.0f, "Saved " + newName + " but could not load it.");
        else
            setStatus(1.0f, "Rematched and saved as " + newName);
        isCapturing_.store(false);
    });
}

// ---------------------------------------------------------------------------------------------------------------------
// Unmatched amps
// ---------------------------------------------------------------------------------------------------------------------
namespace
{
constexpr double kUnmatchedRate = 48000.0;      // the rate of the default cab; the engine converts it to the host's
constexpr float kUnmatchedDiRms = 0.08f;        // the played notes of a DI come to this level before the amp (the engine's own reference)
constexpr float kUnmatchedOutRms = 0.1f;        // and leave the rig at this level

struct CabBiquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    static CabBiquad make(int kind, double sr, double f, double q, double gainDb = 0.0)
    {
        const double w0 = 2.0 * 3.14159265358979323846 * f / sr, c = std::cos(w0), al = std::sin(w0) / (2.0 * q);
        double b0, b1, b2, a0, a1, a2;
        if (kind == 0)      { b0 = (1 + c) / 2; b1 = -(1 + c); b2 = (1 + c) / 2; a0 = 1 + al; a1 = -2 * c; a2 = 1 - al; }     // high pass
        else if (kind == 1) { b0 = (1 - c) / 2; b1 = 1 - c;    b2 = (1 - c) / 2; a0 = 1 + al; a1 = -2 * c; a2 = 1 - al; }     // low pass
        else { const double A = std::pow(10.0, gainDb / 40.0);                                                              // peak
               b0 = 1 + al * A; b1 = -2 * c; b2 = 1 - al * A; a0 = 1 + al / A; a1 = -2 * c; a2 = 1 - al / A; }
        CabBiquad b; b.b0 = b0 / a0; b.b1 = b1 / a0; b.b2 = b2 / a0; b.a1 = a1 / a0; b.a2 = a2 / a0;
        return b;
    }
    double run(double x) { const double y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return y; }
};
}

// A plain guitar cabinet for an amp that has no song to be matched to: low end held back under 80 Hz, a little body at
// 110 Hz, the box dip around 400 Hz, the speaker's bump near 2.8 kHz and its steep roll-off above 5 kHz.
std::array<float, tubforge::kCabIrLength> TubForgeAudioProcessor::makeDefaultCabIr(double sr)
{
    CabBiquad f[] = { CabBiquad::make(0, sr, 80.0, 0.7071), CabBiquad::make(2, sr, 110.0, 1.0, 3.0), CabBiquad::make(2, sr, 400.0, 1.0, -2.0),
                      CabBiquad::make(2, sr, 2800.0, 1.5, 3.0), CabBiquad::make(1, sr, 5200.0, 0.5412), CabBiquad::make(1, sr, 5200.0, 1.3065) };
    std::array<float, tubforge::kCabIrLength> ir {};
    for (int i = 0; i < tubforge::kCabIrLength; ++i)
    {
        double x = (i == 0) ? 1.0 : 0.0;
        for (auto& b : f) x = b.run(x);
        if (i >= tubforge::kCabIrLength - 64)
            x *= 0.5 * (1.0 + std::cos(tubforge::kPi * static_cast<double>(i - (tubforge::kCabIrLength - 64)) / 64.0));
        ir[static_cast<size_t>(i)] = static_cast<float>(x);
    }
    return ir;
}

// A blank rig starts with a measured response whenever the cabinet pack is present.
static void ensureCabinet(tubforge::AmpCaptureProfile& p)
{
    if(p.valid || p.cabRate>8000) return;
    auto cabs=TubForgeAudioProcessor::listCabinets();
    if(cabs.empty()) return;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(cabs.front().file));
    if(!reader) return;
    juce::AudioBuffer<float> data(1,int(p.cabIr.size()));
    if(!reader->read(&data,0,data.getNumSamples(),0,true,false)) return;
    std::copy_n(data.getReadPointer(0),p.cabIr.size(),p.cabIr.begin());
    p.cabRate=reader->sampleRate;
    p.cabModelName=cabs.front().name.toStdString();
}

// Input gain that brings the played notes of the loaded DI to the engine's reference level (0 when there is no DI)
static float unmatchedInputGainDb(const tubforge::StereoAudioBuffer& di)
{
    double sum = 0.0; size_t n = 0;
    for (const float v : di.left)
        if (std::abs(v) > 0.005f) { sum += static_cast<double>(v) * v; ++n; }
    if (n < 4800) return 0.0f;
    const double rms = std::sqrt(sum / static_cast<double>(n));
    return juce::jlimit(-24.0f, 30.0f, static_cast<float>(20.0 * std::log10(static_cast<double>(kUnmatchedDiRms) / std::max(rms, 1e-6))));
}

// Output gain that brings a strummed test signal (power chords at the reference level) through the amp and cab to the
// reference output level.  Runs the real engine, so it is the level the player hears.
static float calibrateOutputGain(const tubforge::AmpCaptureProfile& profile)
{
    const int sr = static_cast<int>(kUnmatchedRate), n = sr * 4;
    std::vector<float> x(static_cast<size_t>(n), 0.0f), y(static_cast<size_t>(n), 0.0f);
    const double f0[3] = { 82.41, 123.47, 164.81 };
    for (int pluck = 0; pluck < 6; ++pluck)
    {
        const int s0 = pluck * (sr * 6 / 10);
        for (int i = 0; s0 + i < n && i < sr; ++i)
        {
            const double t = static_cast<double>(i) / sr;
            double v = 0.0;
            for (const double f : f0)
                for (int h = 1; h <= 6; ++h) v += std::sin(2.0 * 3.14159265358979323846 * f * h * t) / h;
            x[static_cast<size_t>(s0 + i)] += static_cast<float>(v * std::exp(-t / 0.35) * std::min(1.0, t / 0.002));
        }
    }
    double ss = 0.0; size_t cnt = 0;
    for (const float v : x) if (std::abs(v) > 1e-3f) { ss += static_cast<double>(v) * v; ++cnt; }
    const float k = kUnmatchedDiRms / static_cast<float>(std::sqrt(ss / std::max<size_t>(1, cnt)));
    for (auto& v : x) v *= k;

    auto engine = std::make_unique<tubforge::TubeAmpEngine>();
    engine->prepare(kUnmatchedRate);
    auto p = profile;
    p.params.outputGain = 1.0f;
    tubforge::fitCabToRate(p, kUnmatchedRate);
    engine->setProfile(p);
    engine->setUserControls({});
    for (int pos = 0; pos < n; pos += 512)
        engine->processBlock(x.data() + pos, y.data() + pos, std::min(512, n - pos));

    float peak = 0.0f;
    for (int i = sr / 2; i < n; ++i) peak = std::max(peak, std::abs(y[static_cast<size_t>(i)]));
    double so = 0.0; size_t co = 0;
    for (int i = sr / 2; i < n; ++i)
        if (std::abs(y[static_cast<size_t>(i)]) > peak * 0.01f) { so += static_cast<double>(y[static_cast<size_t>(i)]) * y[static_cast<size_t>(i)]; ++co; }
    if (co == 0 || peak < 1e-6f) return 1.0f;
    return juce::jlimit(0.05f, 8.0f, kUnmatchedOutRms / static_cast<float>(std::sqrt(so / static_cast<double>(co))));
}

void TubForgeAudioProcessor::playAmpUnmatched(const juce::File& nam, const juce::String& displayName, int channel)
{
    {
        std::lock_guard<std::mutex> sl(statusMutex_);
        captureStatus_ = "Loading " + displayName + (channel == 1 ? " (Right)..." : "...");
    }
    float inDb = 0.0f;
    {
        std::lock_guard<std::mutex> fl(audioFilesMutex_);
        inDb = unmatchedInputGainDb(diBuffer_);
    }
    worker_.addJob([this, nam, displayName, inDb, channel] {
        tubforge::AmpCaptureProfile p;
        if (!jsonToProfile(juce::JSON::parse(nam), p) || !p.officialNam.valid)
        {
            std::lock_guard<std::mutex> sl(statusMutex_);
            captureStatus_ = displayName + " can't be played: the file isn't a WaveNet .nam this engine runs.";
            return;
        }
        p.name = displayName.toStdString();
        p.officialNam.modelName = p.name;
        p.officialNam.inputGainDb = inDb;
        p.sampleRate = kUnmatchedRate;
        auto original = getActiveProfileCopy(channel);
        ensureCabinet(original);
        const bool keepCab = original.valid || original.cabRate>8000;
        p.cabIr = keepCab ? original.cabIr : makeDefaultCabIr(kUnmatchedRate);
        p.cabModelName = keepCab ? original.cabModelName : "Default cab";
        p.cabRate = original.cabRate>8000 ? original.cabRate : original.valid ? original.sampleRate : kUnmatchedRate;
        p.baseCab = original.baseCab;
        p.hasBaseCab = original.hasBaseCab;
        p.gatePlayRangeDb = 0.0f;
        p.params.outputGain = calibrateOutputGain(p);
        if (shuttingDown_.load()) return;
        tubforge::fitCabToRate(p, hostRate_.load());
        p.params.matchedOutputGain = calibrateChannelOutputGain(p, channel);
        {
            std::lock_guard<std::mutex> lock(profileMutex_);
            if (channel == 1)
            {
                activeProfileR_ = p;
                rightCustomized_ = true;
            }
            else
            {
                inputMatch.reset();
                activeProfile_ = p;
                if (!isStereoMode() && !rightCustomized_)
                    activeProfileR_ = p;
            }
        }
        markProfileChanged(channel);
        if (channel == 0 && !isStereoMode() && !rightCustomized_)
            markProfileChanged(1);
        std::lock_guard<std::mutex> sl(statusMutex_);
        if (channel == 0) currentPresetName_.clear();
        captureStatus_ = "Playing " + displayName + (channel == 1 ? " (Right)" : "") + " through " + juce::String(p.cabModelName);
    });
}

void TubForgeAudioProcessor::startTrainAmp(const juce::File& nam, const juce::String& displayName, int channel)
{
    if (isCapturing_.load()) return;
    auto setStatus = [this](float p, const juce::String& s) {
        captureProgress_.store(p);
        std::lock_guard<std::mutex> sl(statusMutex_);
        captureStatus_ = s;
    };
    tubforge::StereoAudioBuffer di;
    juce::File diFile;
    bool live = false;
    {
        std::lock_guard<std::mutex> fl(audioFilesMutex_);
        di = diBuffer_;
        diFile = diSourceFile_;
        live = diIsLiveRecording_;
    }
    if (di.left.empty()) { setStatus(1.0f, "Load or record your DI first: the amp is trained on the noise in it."); return; }
    const auto root = findProjectRoot();
    const auto script = root.getChildFile("Tools/tubforge_engine.py");
    const auto pyExe = findPython(root);
    if (!script.existsAsFile() || !pyExe.existsAsFile()) { setStatus(1.0f, "The capture engine was not found, so the amp cannot be trained."); return; }
    playPreview(kPreviewNone);
    if (captureThread_.joinable())
        captureThread_.join();
    isCapturing_.store(true);
    captureProgress_.store(0.02f);
    auto selected = getActiveProfileCopy(channel);
    auto& aRefs = (channel == 1) ? ampRefsR_ : ampRefs_;
    auto& rFx = (channel == 1) ? rigR_ : rig_;
    auto* dOn = (channel == 1) ? driveOnR_ : driveOn_;
    ensureCabinet(selected);
    const bool same = selected.useOfficialNam && juce::String(selected.officialNam.modelName)==displayName;
    const float inDb = same ? selected.officialNam.inputGainDb : unmatchedInputGainDb(di);
    auto hp=juce::jlimit(0.f,500.f,(same?selected.officialNam.preHpfHz:0.f)+aRefs[2]->load());
    if(hp<=28) hp=0;
    const float gainOffset=aRefs[0]->load()+juce::Decibels::gainToDecibels(aRefs[1]->load());
    const auto generation=profileGen_.load();
    auto snapshot=profileToJson(selected);
    auto* settings=new juce::DynamicObject();
    for (auto* param:getParameters())
        if (auto* q=dynamic_cast<juce::RangedAudioParameter*>(param))
            if(q->paramID!="masterIn" && q->paramID!="masterOut") settings->setProperty(q->paramID,q->getValue());
    const float fixedTrim=inputMatch.trim.load();
    const float trainInput=juce::Decibels::decibelsToGain(fixedTrim+mainInput_->load());
    snapshot.getDynamicObject()->setProperty("fixedInputTrimDb",fixedTrim);
    snapshot.getDynamicObject()->setProperty("rigParameters",juce::var(settings));
    tubforge::DriveStage pedal;
    pedal.set(di.sampleRate,dOn->load()>.5f ? int(rFx.refs[0]->load()) : 0,rFx.refs[1]->load(),rFx.refs[2]->load(),rFx.refs[3]->load());
    const bool raw = selected.hasBaseCab && rFx.refs[7]->load()<.5f;
    captureThread_ = std::thread([this, nam, displayName, di = std::move(di), diFile, live, root, script, pyExe, inDb,
                                  setStatus, selected=std::move(selected), snapshot, settings, same, pedal, raw, hp, gainOffset, generation, trainInput]() mutable {
        auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("TubeForgeTrain","",false);
        struct TrainingFiles {
            juce::File folder;
            ~TrainingFiles() { for (auto name:{"teacher.nam","live_di.wav","default_cab.f32","train_amp_result.tubforge"})
                folder.getChildFile(name).deleteFile();
                folder.deleteFile(); }
        } cleanup { tmpDir };
        tmpDir.createDirectory();
        juce::File diPath = diFile;
        if (live || !diPath.existsAsFile() || pedal.type || trainInput!=1.f)
        {
            for(auto& x:di.left) x*=trainInput;
            if (pedal.type) for (auto& x:di.left) x=pedal.process(x);
            diPath = tmpDir.getChildFile("live_di.wav");
            if (!writeTempMonoWav(diPath, di.left, di.sampleRate))
            {
                setStatus(1.0f, "Failed to write temporary DI file.");
                isCapturing_.store(false);
                return;
            }
        }
        auto teacher=nam;
        if (same)
        {
            teacher=tmpDir.getChildFile("teacher.nam");
            if(!teacher.replaceWithText(juce::JSON::toString(snapshot["namModel"],true)))
            {
                setStatus(1,"Could not prepare the selected amp."); isCapturing_.store(false); return;
            }
        }
        const auto cabFile = tmpDir.getChildFile("default_cab.f32");
        {
            const auto ir = (selected.valid || selected.cabRate>8000) ? (raw ? selected.baseCab : selected.cabIr) : makeDefaultCabIr(kUnmatchedRate);
            cabFile.replaceWithData(ir.data(), ir.size() * sizeof(float));
        }
        const auto outPreset = tmpDir.getChildFile("train_amp_result.tubforge");
        outPreset.deleteFile();
        juce::StringArray args { pyExe.getFullPathName(), script.getFullPathName(), diPath.getFullPathName(),
                                 "--preset", outPreset.getFullPathName(), "--root", root.getFullPathName(),
                                 "--train-amp", teacher.getFullPathName(), "--amp-name", displayName,
                                 "--cab-ir", cabFile.getFullPathName(), "--cab-ir-rate",
                                 juce::String(selected.cabRate>8000 ? selected.cabRate : selected.valid ? selected.sampleRate : kUnmatchedRate,0),
                                 "--input-gain-db", juce::String(inDb+(same?gainOffset:0.f),3), "--target-rms", juce::String(kUnmatchedOutRms, 4),
                                 "--amp-front",juce::String(hp,3),juce::String(same?selected.officialNam.preMidDb:0.f,3),
                                 juce::String(same?selected.officialNam.preAttackBoost:0.f,3),
                                 juce::String(same?selected.officialNam.preSustainTight:0.f,3) };
        setStatus(0.03f, "Training " + displayName + ": starting the capture engine...");
        juce::String lastOther;
        juce::ChildProcess proc;
        if (proc.start(args, juce::ChildProcess::wantStdOut | juce::ChildProcess::wantStdErr))
        {
            auto onLine = [&](const juce::String& line) {
                if (!line.startsWith("PROGRESS "))
                {
                    if (line.contains("Error") || line.contains("Exception")) lastOther = line;
                    return;
                }
                const auto rest = line.fromFirstOccurrenceOf("PROGRESS ", false, false);
                setStatus(juce::jlimit(0.0f, 1.0f, rest.upToFirstOccurrenceOf(" ", false, false).getIntValue() / 100.0f),
                          "Training: " + rest.fromFirstOccurrenceOf(" ", false, false));
            };
            juce::String pending;
            char buf[512];
            while (proc.isRunning())
            {
                if (shuttingDown_.load()) { proc.kill(); break; }
                const int nRead = proc.readProcessOutput(buf, sizeof(buf) - 1);
                if (nRead <= 0) { juce::Thread::sleep(40); continue; }
                buf[nRead] = '\0';
                pending += juce::String::fromUTF8(buf, nRead);
                while (pending.containsChar('\n'))
                {
                    onLine(pending.upToFirstOccurrenceOf("\n", false, false).trim());
                    pending = pending.fromFirstOccurrenceOf("\n", false, false);
                }
            }
            for (const auto& line : juce::StringArray::fromLines(proc.readAllProcessOutput()))
                onLine(line);
        }
        auto result=juce::JSON::parse(outPreset);
        if (result.isObject() && !bool(result["cleanAmp"]["kept"]))
            setStatus(1.f,"Noise training did not pass the tone checks. Your rig is unchanged.");
        else if (result.isObject())
        {
            auto saved=same ? snapshot : result;
            auto* obj=saved.getDynamicObject();
            for (const char* key:{"namModel","cleanAmp","smartGateRangeDb"})
                obj->setProperty(key,result[key]);
            obj->setProperty("noiseTrained",true);
            obj->setProperty("fixedInputTrimDb",snapshot["fixedInputTrimDb"]);
            obj->setProperty("rigParameters",snapshot["rigParameters"]);
            if (!same && (selected.valid || selected.cabRate>8000))
                for (const char* key:{"cabIr","baseCabIr","cabModelName"})
                    obj->setProperty(key,snapshot[key]);
            obj->setProperty("cabRate",selected.cabRate>8000 ? selected.cabRate : selected.valid ? selected.sampleRate : di.sampleRate);
            const auto name=uniquePresetName(displayName+" (trained)");
            const auto file=getPresetsDirectory().getChildFile(name+".tubforge");
            bool changed=generation!=profileGen_.load();
            for(const auto& setting:settings->getProperties())
                if(auto* q=apvts.getParameter(setting.name.toString()))
                    changed |= std::abs(q->getValue()-float(setting.value))>.00001f;
            const bool written=file.replaceWithText(juce::JSON::toString(saved,true));
            if (written && changed)
                setStatus(1.f,"Saved "+name+". Your latest edits are still active.");
            else if (written && loadProfileFromFile(file))
            {
                { std::lock_guard<std::mutex> lock(statusMutex_); currentPresetName_=name; }
                setStatus(1.f,"Trained on your noise and saved as "+name);
            }
            else setStatus(1.f,"Could not save the trained amp.");
        }
        else
        {
            auto why = lastOther.trim();
            if (why.length() > 140) why = why.substring(0, 137) + "...";
            setStatus(1.0f, why.isNotEmpty() ? "The training failed - " + why : "The training failed. The amp is unchanged.");
        }
        isCapturing_.store(false);
    });
}

std::vector<TubForgeAudioProcessor::CaptureEntry> TubForgeAudioProcessor::listPresets(bool details)
{
    std::vector<CaptureEntry> out;
    auto scan = [&](juce::File root, bool stock)
    {
        if (!root.isDirectory()) return;
        for (const auto& f : root.findChildFiles(juce::File::findFiles, true, "*.tubforge", juce::File::FollowSymlinks::no))
        {
            CaptureEntry e;
            e.file = f;
            e.name = f.getFileNameWithoutExtension();
            e.from = stock ? "Stock" : "Yours";
            const auto path = f.getRelativePathFrom(root).replaceCharacter(juce::File::getSeparatorChar(), '/');
            const auto folder = path.dropLastCharacters(f.getFileName().length());
            e.presetKey = (stock ? juce::String("stock:") : juce::String()) + folder + e.name;
            e.section = e.from;
            if (folder.isNotEmpty()) e.section += " / " + folder.dropLastCharacters(1).replace("/", " / ");
            if (details)
            {
                e.engine = presetTextField(f.loadFileAsString(), "engineVersion");
                e.hasSource = findCaptureSource(f).existsAsFile();
            }
            out.push_back(std::move(e));
        }
    };
    scan(getStockPresetsDirectory(), true);
    scan(getPresetsDirectory(), false);
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        if (a.from != b.from) return a.from == "Stock";
        if (a.section != b.section) return a.section.compareNatural(b.section, true) < 0;
        return a.name.compareNatural(b.name, true) < 0;
    });
    return out;
}

juce::File TubForgeAudioProcessor::resolvePreset(const juce::String& key)
{
    // Resolve against the scanned roots only. Old projects used a bare file stem.
    juce::File previous;
    int matches = 0;
    for (const auto& e : listPresets(false))
    {
        if (e.presetKey == key) return e.file;
        if (e.name == key) { previous=e.file; ++matches; }
    }
    return matches==1 ? previous : juce::File();
}

bool TubForgeAudioProcessor::loadPresetByName(const juce::String& name)
{
    auto f = resolvePreset(name);
    if (!f.existsAsFile() || !loadProfileFromFile(f))
        return false;
    std::lock_guard<std::mutex> sl(statusMutex_);
    currentPresetName_ = name;
    if (!name.containsChar('/') && !name.startsWith("stock:") && f.getParentDirectory()!=getPresetsDirectory())
    {
        const auto stock = getStockPresetsDirectory();
        const bool bundled = stock.isDirectory() && f.isAChildOf(stock);
        currentPresetName_ = (bundled ? juce::String("stock:") : juce::String())
            + f.getRelativePathFrom(bundled ? stock : getPresetsDirectory()).replaceCharacter(juce::File::getSeparatorChar(), '/')
                .dropLastCharacters(f.getFileExtension().length());
    }
    captureStatus_ = "Preset loaded: " + f.getFileNameWithoutExtension();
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
    auto p = getActiveProfileCopy(0);
    auto profile=profileToJson(p);
    if (isStereoMode() || rightCustomized_)
        profile.getDynamicObject()->setProperty("rightProfile", profileToJson(getActiveProfileCopy(1)));
    auto* params=new juce::DynamicObject();
    for (auto* param:getParameters())
        if (auto* q=dynamic_cast<juce::RangedAudioParameter*>(param))
            if(q->paramID!="masterIn" && q->paramID!="masterOut" && q->paramID!="levelMatch") params->setProperty(q->paramID,q->getValue());
    profile.getDynamicObject()->setProperty("fixedInputTrimDb",inputMatch.trim.load());
    profile.getDynamicObject()->setProperty("inputReferenceDb",inputMatch.reference.load());
    profile.getDynamicObject()->setProperty("rigParameters",juce::var(params));
    const juce::String json=juce::JSON::toString(profile,false);
    return file.replaceWithText(json);
}

bool TubForgeAudioProcessor::loadProfileFromFile(const juce::File& file)
{
    const juce::var parsed = juce::JSON::parse(file.loadFileAsString());
    tubforge::AmpCaptureProfile loaded;
    if (!jsonToProfile(parsed, loaded))
        return false;

    const bool hasExplicitParams = parsed["rigParameters"].getDynamicObject() != nullptr;
    for (auto id : {"ampOn","limOn","driveOn","r_ampOn","r_driveOn"})
        if (!parsed["rigParameters"].hasProperty(id)) apvts.getParameter(id)->setValueNotifyingHost(1.f);
    if (auto* settings=parsed["rigParameters"].getDynamicObject())
    {
        for (const auto& item:settings->getProperties())
            if (item.name.toString() != "stereoMode" && item.name.toString() != "levelMatch")
                if (auto* q=apvts.getParameter(item.name.toString()))
                    q->setValueNotifyingHost(juce::jlimit(0.f,1.f,float(item.value)));
    }
    else
    {
        // A freshly fitted preset stores the pedal in native units. A saved rig
        // uses normalized host parameters above. Older captures omit the knobs.
        const bool hasEq32 = loaded.hasMatchedEq32;
        for (size_t i=0; i<rig_.refs.size(); ++i)
        {
            const auto id=tubforge::RigEffects::ids[i];
            if (auto* q=apvts.getParameter(id))
            {
                const auto value=parsed[id];
                const bool isLegacyEq = (i>=8 && i<=13);
                const bool fitted=(i<6 || (isLegacyEq && !hasEq32)) && (value.isDouble() || value.isInt() || value.isInt64());
                q->setValueNotifyingHost(fitted ? q->convertTo0to1(float(value)) : q->getDefaultValue());
            }
        }
        for (int i=0; i<tubforge::RigEffects::kEq32Bands; ++i)
        {
            if (auto* q=apvts.getParameter(tubforge::RigEffects::eq32Ids[i]))
                q->setValueNotifyingHost(hasEq32 ? q->convertTo0to1(loaded.matchedEq32[size_t(i)]) : q->getDefaultValue());
        }
    }
    tubforge::fitCabToRate(loaded, hostRate_.load());
    loaded.params.matchedOutputGain = calibrateChannelOutputGain(loaded, 0);
    tubforge::AmpCaptureProfile loadedR = loaded;
    bool customR = false;
    if (parsed.hasProperty("rightProfile") && jsonToProfile(parsed["rightProfile"], loadedR))
    {
        tubforge::fitCabToRate(loadedR, hostRate_.load());
        loadedR.params.matchedOutputGain = calibrateChannelOutputGain(loadedR, 1);
        customR = true;
    }
    {
        std::lock_guard<std::mutex> lock(profileMutex_);
        activeProfile_ = loaded;
        activeProfileR_ = loadedR;
        savedMonoVoice_ = loaded.matchVoice;
        rightCustomized_ = customR;
    }
    if (!hasExplicitParams && !customR)
        syncRightFromLeftParams();
    markProfileChanged(0);
    markProfileChanged(1);

    // Pre-populate Right channel with the Right voice (index 2) if 3 voices exist,
    // and if already in Stereo mode, put Left voice (index 1) on Left channel too!
    if (!customR && loaded.voiceCount == 3)
    {
        applyVoiceToChannel(loaded, 2, 1);
        if (isStereoMode())
            applyVoiceToChannel(loaded, 1, 0);
    }

    const auto stock=getStockPresetsDirectory();
    const bool factory=stock.isDirectory() && file.isAChildOf(stock) && !parsed.hasProperty("rigParameters");
    inputMatch.select(float(parsed.getProperty("inputReferenceDb",-12.f)),factory,
                      float(parsed.getProperty("fixedInputTrimDb",0.f)));
    {
        std::lock_guard<std::mutex> sl(statusMutex_);
        currentPresetName_.clear();
        captureStatus_ = "Loaded: " + juce::String(loaded.useOfficialNam && loaded.officialNam.valid ? loaded.officialNam.modelName : loaded.name);
    }
    return true;
}

float TubForgeAudioProcessor::calibrateChannelOutputGain(const tubforge::AmpCaptureProfile& prof, int channel) const
{
    const auto& rfx = (channel == 1) ? rigR_ : rig_;
    const bool dOn = (channel == 1 ? driveOnR_->load() : driveOn_->load()) > 0.5f;
    const int drv = dOn ? juce::roundToInt(rfx.refs[0]->load()) : 0;
    const float pg = rfx.refs[1]->load(), pt = rfx.refs[2]->load(), pl = rfx.refs[3]->load();
    const float cabLowHz = rfx.refs[4]->load(), cabHighHz = rfx.refs[5]->load(), cabLevelDb = rfx.refs[6]->load();
    std::array<float, 6> eqDb {};
    std::array<float, 32> eq32Db {};
    const bool eqActive = rfx.refs[7]->load() > 0.5f;
    if (eqActive)
    {
        for (size_t i = 0; i < 6; ++i) eqDb[i] = rfx.refs[8 + i]->load();
        for (size_t i = 0; i < 32; ++i) eq32Db[i] = rfx.eq32Refs[i] ? rfx.eq32Refs[i]->load() : 0.0f;
    }
    return calibratePresetOutputGain(prof, drv, pg, pt, pl, eqDb, eqActive ? &eq32Db : nullptr,
                                     cabLowHz, cabHighHz, cabLevelDb);
}

float TubForgeAudioProcessor::calibratePresetOutputGain(const tubforge::AmpCaptureProfile& prof, int driveModel,
                                                        float pedalGain, float pedalTone, float pedalLevel,
                                                        const std::array<float, 6>& eqDb,
                                                        const std::array<float, 32>* eq32Db,
                                                        float cabLowHz, float cabHighHz, float cabLevelDb)
{
    const float baseGain = prof.params.outputGain > 1e-6f ? prof.params.outputGain : 1.0f;
    if (!prof.valid && !prof.useOfficialNam)
        return baseGain;

    constexpr double kSr = 48000.0;
    constexpr int kSrI = 48000;
    constexpr int kChordLen = kSrI / 4;          // 250 ms per chord x 4 chords = 1.0 s total (~100 ms compute on AVX2)
    constexpr int kTotal = kChordLen * 4;
    constexpr float kStockMatchDiRms = 0.038f;   // realistic humbucker DI RMS (~ -28.4 dBFS RMS, ~ -11.6 dBFS peak)
    constexpr float kStockMatchOutRms = 0.195f;  // target active RMS before outputDb (-2.5 dB -> ~ -16.6 dBFS stock mean)

    // 4 distinct chords across the neck (E5, A5, G5, D5) with realistic frequency-dependent guitar-string
    // harmonic decay (high harmonics decay faster than fundamentals) so saturated, crunch, and articulated
    // presets calibrate to the same perceived playing loudness.
    std::vector<float> buf(static_cast<size_t>(kTotal), 0.0f);
    static constexpr double kChords[4][4] = {
        {  82.41, 123.47, 164.81, 246.94 },
        { 110.00, 164.81, 220.00, 329.63 },
        {  98.00, 146.83, 196.00, 293.66 },
        { 146.83, 220.00, 293.66, 440.00 }
    };
    constexpr double kTwoPi = 6.28318530717958647692;
    for (int ci = 0; ci < 4; ++ci)
    {
        const int s0 = ci * kChordLen;
        const int m = std::min(kChordLen + kSrI / 12, kTotal - s0);
        for (int i = 0; i < m; ++i)
        {
            const double t = static_cast<double>(i) / kSr;
            const double atk = std::min(1.0, t / 0.002);
            double v = 0.0;
            for (int ni = 0; ni < 4; ++ni)
            {
                const double freq = kChords[ci][ni];
                const double phase = 0.7 * ni;
                for (int h = 1; h <= 20; ++h)
                {
                    const double fh = freq * h;
                    if (fh > 5500.0) break;
                    const double tau = 0.28 / (1.0 + 0.14 * (h - 1));
                    const double amp = 1.0 / std::pow(static_cast<double>(h), 0.75);
                    v += amp * std::sin(kTwoPi * fh * t + phase * h) * std::exp(-t / tau);
                }
            }
            buf[static_cast<size_t>(s0 + i)] += static_cast<float>(v * atk);
        }
    }
    double xss = 0.0;
    for (const float v : buf) xss += static_cast<double>(v) * v;
    const float xRms = static_cast<float>(std::sqrt(xss / static_cast<double>(kTotal)));
    const float normK = xRms > 1e-6f ? (kStockMatchDiRms / xRms) : 1.0f;

    tubforge::DriveStage drv;
    drv.set(kSr, driveModel, pedalGain, pedalTone, pedalLevel);
    if (driveModel > 0)
        for (auto& s : buf) s = drv.process(s * normK);
    else
        for (auto& s : buf) s *= normK;

    auto eng = std::make_unique<tubforge::TubeAmpEngine>();
    eng->prepare(kSr);
    tubforge::AmpCaptureProfile probe = prof;
    probe.params.matchedOutputGain = 0.0f;
    tubforge::fitCabToRate(probe, kSr);
    eng->setProfile(probe);
    tubforge::UserToneControls ctrl;
    ctrl.gateDb = -90.0f;
    ctrl.outputDb = 0.0f;
    ctrl.cabEnabled = true;
    ctrl.levelMatch = false;
    eng->setUserControls(ctrl);
    for (int pos = 0; pos < kTotal; pos += 512)
        eng->processBlock(buf.data() + pos, buf.data() + pos, std::min(512, kTotal - pos));

    tubforge::Biquad cabLo, cabHi;
    const bool useCabLo = cabLowHz > 20.5f;
    const bool useCabHi = cabHighHz < 19950.0f;
    if (useCabLo) cabLo.setHighPass(kSr, cabLowHz);
    if (useCabHi) cabHi.setLowPass(kSr, std::min(0.46 * kSr, static_cast<double>(cabHighHz)));
    const float cabGain = std::pow(10.0f, cabLevelDb * 0.05f);
    if (useCabLo || useCabHi || std::abs(cabLevelDb) >= 0.05f)
    {
        for (auto& s : buf)
        {
            if (useCabLo) s = cabLo.process(s);
            if (useCabHi) s = cabHi.process(s);
            s *= cabGain;
        }
    }

    std::array<tubforge::Biquad, 6> eq {};
    constexpr double kEqHz[6] = { 100.0, 250.0, 800.0, 2000.0, 5000.0, 8000.0 };
    bool anyEq = false;
    for (size_t i = 0; i < 6; ++i)
    {
        if (std::abs(eqDb[i]) >= 0.05f)
        {
            eq[i].setPeaking(kSr, kEqHz[i], 1.1, eqDb[i]);
            anyEq = true;
        }
    }
    if (anyEq)
    {
        for (auto& s : buf)
            for (size_t i = 0; i < 6; ++i)
                if (std::abs(eqDb[i]) >= 0.05f) s = eq[i].process(s);
    }

    std::array<tubforge::Biquad, 32> eq32 {};
    std::array<int, 32> eq32Active {};
    int eq32ActiveCount = 0;
    if (eq32Db != nullptr)
    {
        for (int i = 0; i < 32; ++i)
        {
            const float g = (*eq32Db)[static_cast<size_t>(i)];
            if (std::abs(g) >= 0.05f)
            {
                eq32[static_cast<size_t>(i)].setPeaking(kSr, std::min(0.46 * kSr, tubforge::RigEffects::kEq32Hz[i]),
                                                        tubforge::RigEffects::kEq32Q[i], g);
                eq32Active[static_cast<size_t>(eq32ActiveCount++)] = i;
            }
        }
    }
    if (eq32ActiveCount > 0)
    {
        for (auto& s : buf)
            for (int k = 0; k < eq32ActiveCount; ++k)
                s = eq32[static_cast<size_t>(eq32Active[static_cast<size_t>(k)])].process(s);
    }

    // Measure RMS >100 Hz (so sub-bass rumble does not skew perceived guitar loudness)
    tubforge::Biquad measHpf;
    measHpf.setHighPass(kSr, 100.0, 0.7071);
    const int i0 = kSrI / 16, i1 = kTotal - kSrI / 24;
    double sumSq = 0.0;
    for (int i = 0; i < i1; ++i)
    {
        const double y = static_cast<double>(measHpf.process(buf[static_cast<size_t>(i)]));
        if (i >= i0 && std::isfinite(y))
            sumSq += y * y;
    }
    const double rms = std::sqrt(sumSq / static_cast<double>(std::max(1, i1 - i0)) + 1e-12);
    if (rms < 1e-5)
        return baseGain;

    const float scale = juce::jlimit(0.125f, 12.0f, static_cast<float>(kStockMatchOutRms / rms));
    return juce::jlimit(0.05f, 16.0f, baseGain * scale);
}

float TubForgeAudioProcessor::getLevelMatchOffsetDb() const
{
    std::lock_guard<std::mutex> lock(profileMutex_);
    if (activeProfile_.params.matchedOutputGain > 1e-6f && activeProfile_.params.outputGain > 1e-6f)
        return juce::Decibels::gainToDecibels(activeProfile_.params.matchedOutputGain / activeProfile_.params.outputGain);
    return 0.0f;
}

bool TubForgeAudioProcessor::applyMatchedLevelToCurrentPreset(juce::String& outMessage)
{
    auto prof = getActiveProfileCopy(0);
    if (!prof.valid && !prof.useOfficialNam)
    {
        outMessage = "Load a preset first.";
        return false;
    }
    const float matched = calibrateChannelOutputGain(prof, 0);
    const float prev = prof.params.outputGain > 1e-6f ? prof.params.outputGain : 1.0f;
    const float shiftDb = juce::Decibels::gainToDecibels(matched / prev);
    prof.params.outputGain = matched;
    prof.params.matchedOutputGain = matched;
    if (prof.articulation.toneMedianDb != 0.0f)
        prof.articulation.toneMedianDb += shiftDb;
    {
        std::lock_guard<std::mutex> lock(profileMutex_);
        activeProfile_.params.outputGain = matched;
        activeProfile_.params.matchedOutputGain = matched;
        activeProfile_.articulation.toneMedianDb = prof.articulation.toneMedianDb;
    }
    markProfileChanged(0);

    // If a user preset is active, update its outputGain & matchedOutputGain directly in-place on disk
    // while keeping all original metadata/fields intact.
    const auto key = getCurrentPresetName();
    if (key.isNotEmpty())
    {
        const auto file = resolvePreset(key);
        const auto mine = getPresetsDirectory();
        if (file.existsAsFile() && mine.isDirectory() && file.isAChildOf(mine))
        {
            auto parsed = juce::JSON::parse(file.loadFileAsString());
            if (auto* obj = parsed.getDynamicObject())
            {
                if (!obj->hasProperty("rawOutputGain"))
                    obj->setProperty("rawOutputGain", prev);
                obj->setProperty("outputGain", matched);
                obj->setProperty("matchedOutputGain", matched);
                if (prof.articulation.toneMedianDb != 0.0f)
                    obj->setProperty("toneLevelMedianDb", prof.articulation.toneMedianDb);
                if (file.replaceWithText(juce::JSON::toString(parsed, false)))
                {
                    outMessage = "Level matched (" + juce::String(shiftDb >= 0 ? "+" : "") + juce::String(shiftDb, 1)
                               + " dB) and saved to " + file.getFileNameWithoutExtension() + ".";
                    return true;
                }
            }
        }
    }
    outMessage = "Level matched (" + juce::String(shiftDb >= 0 ? "+" : "") + juce::String(shiftDb, 1)
               + " dB) in session. Press Save to store a personal copy.";
    return true;
}

bool TubForgeAudioProcessor::loadCustomCabIrFile(const juce::File& file, int channel)
{
    double rate=0;
    std::vector<float> ir;
    if (!readImpulse(file,ir,rate)) return false;
    // Trim leading silence up to 8 samples before peak
    size_t pk = 0;
    float maxV = 0.0f;
    for (size_t i = 0; i < std::min<size_t>(ir.size(), 4096); ++i)
    {
        if (std::abs(ir[i]) > maxV) { maxV = std::abs(ir[i]); pk = i; }
    }
    const bool bundled=file.getParentDirectory()==(hasLibrary()?libraryRoot().getChildFile("Cabinets/Stock"):findProjectRoot().getChildFile("Captures/Cabinets"));
    const size_t start = bundled ? 0 : (pk > 8) ? (pk - 8) : 0;

    std::array<float, tubforge::kCabIrLength> newIr {};
    double energy = 0.0;
    const size_t copyLen = std::min<size_t>(tubforge::kCabIrLength, ir.size() - start);
    for (size_t i = 0; i < copyLen; ++i)
    {
        float v = ir[start + i];
        if (!bundled && i >= tubforge::kCabIrLength - 64)
        {
            const double t = static_cast<double>(i - (tubforge::kCabIrLength - 64)) / 64.0;
            v *= static_cast<float>(0.5 * (1.0 + std::cos(tubforge::kPi * t)));
        }
        newIr[i] = v;
        energy += static_cast<double>(v) * v;
    }
    if (!std::isfinite(energy) || energy <= 1.e-12) return false;
    const float norm = (energy > 1e-12) ? static_cast<float>(1.0 / std::sqrt(energy)) : 1.0f;
    for (float& v : newIr) v *= norm;

    {
        std::lock_guard<std::mutex> lock(profileMutex_);
        auto& targetProf = (channel == 1) ? activeProfileR_ : activeProfile_;
        targetProf.matchVoices.clear();
        targetProf.voiceCount=0;
        targetProf.matchScorePercent=0;
        targetProf.cabIr = newIr;
        targetProf.cabRate=rate;
        targetProf.hasBaseCab=false;
        const auto dir=getUserCabinetsDirectory();
        targetProf.cabModelName = (file.isAChildOf(dir) ? gearName(file,dir) : file.getFileNameWithoutExtension()).toStdString();
        tubforge::fitCabToRate(targetProf, hostRate_.load());
        targetProf.params.matchedOutputGain = calibrateChannelOutputGain(targetProf, channel);
        if (channel == 1) rightCustomized_ = true;
        else if (!isStereoMode() && !rightCustomized_) activeProfileR_ = activeProfile_;
    }
    markProfileChanged(channel);
    if (channel == 0 && !isStereoMode() && !rightCustomized_) markProfileChanged(1);
    {
        std::lock_guard<std::mutex> sl(statusMutex_);
        captureStatus_ = "Loaded Studio Cab IR" + juce::String(channel == 1 ? " (Right): " : ": ") + file.getFileNameWithoutExtension();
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
    // The profile as JSON (about 360 KB) is only written out again when the profile has changed: hosts ask for the
    // state on every save, autosave and undo point.
    juce::String profileJson, profileJsonR;
    {
        std::lock_guard<std::mutex> lock(stateJsonMutex_);
        const auto gen = profileGen_.load();
        if (stateJsonGen_ != gen || stateJson_.isEmpty())
        {
            stateJson_ = juce::JSON::toString(profileToJson(getActiveProfileCopy(0)), true);
            stateJsonR_ = (isStereoMode() || rightCustomized_)
                              ? juce::JSON::toString(profileToJson(getActiveProfileCopy(1)), true)
                              : juce::String();
            stateJsonGen_ = gen;
        }
        profileJson = stateJson_;
        profileJsonR = stateJsonR_;
    }
    xml->setAttribute("tubforgeProfileJson", profileJson);
    if (profileJsonR.isNotEmpty())
        xml->setAttribute("tubforgeProfileJsonR", profileJsonR);
    tubforge::gateparams::saveLearned(*xml, smartGate_);
    xml->setAttribute("tubforgePresetName", getCurrentPresetName());       // the amp preset's name, shown again on reopening
    storeInputMatch(*xml);
    copyXmlToBinary(*xml, destData);
}

void TubForgeAudioProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    std::unique_ptr<juce::XmlElement> xmlState(getXmlFromBinary(data, sizeInBytes));
    if (xmlState != nullptr && xmlState->hasTagName(apvts.state.getType()))
    {
        const auto profileJson = xmlState->getStringAttribute("tubforgeProfileJson");
        xmlState->removeAttribute("tubforgeProfileJson");
        const auto profileJsonR = xmlState->getStringAttribute("tubforgeProfileJsonR");
        xmlState->removeAttribute("tubforgeProfileJsonR");
        const auto presetName = xmlState->getStringAttribute("tubforgePresetName");     // empty before 0.1.11
        xmlState->removeAttribute("tubforgePresetName");
        tubforge::gateparams::loadLearned(*xmlState, smartGate_);
        juce::XmlElement matchState("Input");
        for(auto key:{"matchInput","matchRef","matchPeak","matchTrim"})
            if(xmlState->hasAttribute(key)) matchState.setAttribute(key,xmlState->getStringAttribute(key));
        for(auto key:{"matchInput","matchRef","matchPeak","matchTrim"}) xmlState->removeAttribute(key);
        const bool hasSmartGate = xmlState->getChildByAttribute("id", "sgOn") != nullptr;   // saved before 0.1.4: no Smart Gate
        apvts.replaceState(juce::ValueTree::fromXml(*xmlState));
        playPreview(kPreviewNone);              // a state recalled by the host never starts or keeps a preview
        if (!hasSmartGate)                       // a project from before the Smart Gate sounds as it did: gate off
            if (auto* sg = apvts.getParameter("sgOn")) sg->setValueNotifyingHost(0.0f);

        // the host's "reset to default" recalls the state the plugin had when it was added: no capture loaded.
        // Then the window goes back to empty too: no DI, no song.
        static const juce::String noCaptureJson = juce::JSON::toString(profileToJson(tubforge::AmpCaptureProfile{}), true);
        if (profileJson.isEmpty() || profileJson == noCaptureJson)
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
                tubforge::fitCabToRate(loaded, hostRate_.load());
                loaded.params.matchedOutputGain = calibrateChannelOutputGain(loaded, 0);
                tubforge::AmpCaptureProfile loadedR = loaded;
                bool hasR = false;
                if (profileJsonR.isNotEmpty() && jsonToProfile(juce::JSON::parse(profileJsonR), loadedR))
                {
                    tubforge::fitCabToRate(loadedR, hostRate_.load());
                    loadedR.params.matchedOutputGain = calibrateChannelOutputGain(loadedR, 1);
                    hasR = true;
                }
                {
                    std::lock_guard<std::mutex> lock(profileMutex_);
                    activeProfile_ = loaded;
                    activeProfileR_ = loadedR;
                    rightCustomized_ = hasR;
                    markProfileChanged(0);
                    markProfileChanged(1);
                }
                if (!hasR && loaded.voiceCount == 3)
                    applyVoiceToChannel(loaded, 2, 1);
                std::lock_guard<std::mutex> sl(statusMutex_);
                currentPresetName_ = presetName;          // the project's own capture: not the preset a new TubeForge opens with
            }
        }
        restoreInputMatch(matchState);
    }
}

// ---- Programs
static const char* const kProgramUiKeys[] = { "preset_GatePresets", "preset_Settings", "preset_ReverbPresets" };

juce::File TubForgeAudioProcessor::getProgramsDirectory()
{
    return tubforge::presetstore::folder("Programs");
}

juce::StringArray TubForgeAudioProcessor::listProgramNames()
{
    juce::StringArray n;
    for (const auto& f : getProgramsDirectory().findChildFiles(juce::File::findFiles, false, "*.tubprogram"))
        n.add(f.getFileNameWithoutExtension());
    n.sortNatural();
    return n;
}

bool TubForgeAudioProcessor::saveProgram(const juce::String& name)
{
    if (name.isEmpty()) return false;
    juce::XmlElement xml("TubeForgeProgram");
    xml.setAttribute("version", 1);
    xml.setAttribute("engine", JucePlugin_VersionString);
    xml.setAttribute("ampPreset", getCurrentPresetName());
    for (auto* k : kProgramUiKeys)
        if (apvts.state.hasProperty(k)) xml.setAttribute(k, apvts.state.getProperty(k).toString());
    for (auto* rp : getParameters())
        if (auto* p = dynamic_cast<juce::RangedAudioParameter*>(rp))
        {
            auto* e = xml.createNewChildElement("p");
            e->setAttribute("id", p->paramID);
            e->setAttribute("v", static_cast<double>(p->convertFrom0to1(p->getValue())));
        }
    tubforge::gateparams::saveLearned(xml, smartGate_);
    xml.createNewChildElement("amp")->addTextElement(juce::JSON::toString(profileToJson(getActiveProfileCopy(0)), true));
    if (isStereoMode() || rightCustomized_)
        xml.createNewChildElement("ampR")->addTextElement(juce::JSON::toString(profileToJson(getActiveProfileCopy(1)), true));
    storeInputMatch(xml);
    if (!xml.writeTo(getProgramsDirectory().getChildFile(name + ".tubprogram"))) return false;
    apvts.state.setProperty("programName", name, nullptr);
    return true;
}

bool TubForgeAudioProcessor::loadProgram(const juce::String& name)
{
    const auto xml = juce::XmlDocument::parse(getProgramsDirectory().getChildFile(name + ".tubprogram"));
    if (xml == nullptr || !xml->hasTagName("TubeForgeProgram")) return false;

    // the amp first (the knobs below are the amp's own settings too)
    const auto ampPreset = xml->getStringAttribute("ampPreset");
    if (auto* amp = xml->getChildByName("amp"))
    {
        tubforge::AmpCaptureProfile loaded;
        if (jsonToProfile(juce::JSON::parse(amp->getAllSubText()), loaded))
        {
            tubforge::fitCabToRate(loaded, hostRate_.load());
            tubforge::AmpCaptureProfile loadedR = loaded;
            bool hasR = false;
            if (auto* ampR = xml->getChildByName("ampR"))
                if (jsonToProfile(juce::JSON::parse(ampR->getAllSubText()), loadedR))
                {
                    tubforge::fitCabToRate(loadedR, hostRate_.load());
                    hasR = true;
                }
            std::lock_guard<std::mutex> lock(profileMutex_);
            activeProfile_ = loaded;
            activeProfileR_ = loadedR;
            rightCustomized_ = hasR;
            markProfileChanged(0);
            markProfileChanged(1);
        }
    }
    for (auto* e : xml->getChildWithTagNameIterator("p"))
        if (auto* p = apvts.getParameter(e->getStringAttribute("id")))
        {
            const float v = juce::jlimit(0.0f, 1.0f, p->convertTo0to1(static_cast<float>(e->getDoubleAttribute("v"))));
            if (std::abs(v - p->getValue()) < 1e-7f) continue;
            p->beginChangeGesture();
            p->setValueNotifyingHost(v);
            p->endChangeGesture();
        }
    // Recalibrate matchedOutputGain against the program's restored pedal/cab/EQ parameters
    {
        auto p0 = getActiveProfileCopy(0);
        auto p1 = getActiveProfileCopy(1);
        const float m0 = calibrateChannelOutputGain(p0, 0);
        const float m1 = calibrateChannelOutputGain(p1, 1);
        std::lock_guard<std::mutex> lock(profileMutex_);
        activeProfile_.params.matchedOutputGain = m0;
        activeProfileR_.params.matchedOutputGain = m1;
        markProfileChanged(0);
        markProfileChanged(1);
    }
    tubforge::gateparams::loadLearned(*xml, smartGate_);
    for (auto* k : kProgramUiKeys)
    {
        if (xml->hasAttribute(k)) apvts.state.setProperty(k, xml->getStringAttribute(k), nullptr);
        else apvts.state.removeProperty(k, nullptr);
    }
    apvts.state.setProperty("programName", name, nullptr);
    std::lock_guard<std::mutex> sl(statusMutex_);
    currentPresetName_ = ampPreset;
    captureStatus_ = "Preset loaded: " + name;
    restoreInputMatch(*xml);
    return true;
}

juce::AudioProcessorEditor* TubForgeAudioProcessor::createEditor()
{
    return new TubForgeAudioProcessorEditor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new TubForgeAudioProcessor();
}

void TubForgeAudioProcessor::storeInputMatch(juce::XmlElement& x) const
{
    x.setAttribute("matchInput",inputMatch.enabled.load());
    x.setAttribute("matchRef",double(inputMatch.reference.load()));
    x.setAttribute("matchPeak",double(inputMatch.measured.load()));
    x.setAttribute("matchTrim",double(inputMatch.trim.load()));
}

void TubForgeAudioProcessor::restoreInputMatch(const juce::XmlElement& x)
{
    inputMatch.measured.store(float(x.getDoubleAttribute("matchPeak",0)));
    inputMatch.select(float(x.getDoubleAttribute("matchRef",-12)),x.getBoolAttribute("matchInput",false),
                      float(x.getDoubleAttribute("matchTrim",0)));
}

void TubForgeAudioProcessor::syncRightFromLeftParams()
{
    static constexpr const char* kPairs[][2] = {
        {"inputDb","r_inputDb"}, {"gainScale","r_gainScale"}, {"tightOffset","r_tightOffset"},
        {"bassDb","r_bassDb"}, {"midDb","r_midDb"}, {"trebleDb","r_trebleDb"},
        {"presenceDb","r_presenceDb"}, {"gateDb","r_gateDb"}, {"outputDb","r_outputDb"},
        {"cabEnabled","r_cabEnabled"}, {"ampOn","r_ampOn"}, {"driveOn","r_driveOn"},
        {"rigDrive","r_rigDrive"}, {"pedalGain","r_pedalGain"}, {"pedalTone","r_pedalTone"},
        {"pedalLevel","r_pedalLevel"}, {"cabLow","r_cabLow"}, {"cabHigh","r_cabHigh"},
        {"cabLevel","r_cabLevel"}, {"eqOn","r_eqOn"}, {"eq100","r_eq100"}, {"eq250","r_eq250"},
        {"eq800","r_eq800"}, {"eq2k","r_eq2k"}, {"eq5k","r_eq5k"}, {"eq8k","r_eq8k"}
    };
    for (const auto& pair : kPairs)
        if (auto* src = apvts.getParameter(pair[0]))
            if (auto* dst = apvts.getParameter(pair[1]))
                dst->setValueNotifyingHost(src->getValue());
    for (int i = 0; i < tubforge::RigEffects::kEq32Bands; ++i)
        if (auto* src = apvts.getParameter(tubforge::RigEffects::eq32Ids[i]))
            if (auto* dst = apvts.getParameter(tubforge::RigEffects::eq32IdsR[i]))
                dst->setValueNotifyingHost(src->getValue());
}

// Recall a matched voice (Average / Left / Right) into channel 0 (Left/Mono) or channel 1 (Right).
// Supports both legacy presets (cabIr + 6-band EQ only) and 0.2.5 presets carrying an independent
// per-side neural amp (namModel, namModelName, namInputGainDb, outputGain, pedal, cabLow/High).
bool TubForgeAudioProcessor::applyVoiceToChannel(const tubforge::AmpCaptureProfile& src, int index, int channel)
{
    if (index < 0 || index >= src.voiceCount) return false;
    auto voices = juce::JSON::parse(juce::String(src.matchVoices));
    const auto& item = voices[index];
    auto* ir = item["cabIr"].getArray();
    if (!ir || ir->size() != int(src.cabIr.size())) return false;

    tubforge::AmpCaptureProfile p = src;
    for (int j = 0; j < ir->size(); ++j) p.cabIr[size_t(j)] = float((*ir)[j]);
    if (auto* bIr = item["baseCabIr"].getArray(); bIr && bIr->size() == int(p.baseCab.size()))
    {
        p.hasBaseCab = true;
        for (int j = 0; j < bIr->size(); ++j) p.baseCab[size_t(j)] = float((*bIr)[j]);
    }
    if (item.hasProperty("cabModelName"))
    {
        auto cn = item["cabModelName"].toString();
        if (cn.isNotEmpty()) p.cabModelName = cn.toStdString();
    }

    bool ampChanged = false;
    if (auto* nm = item["namModel"].getDynamicObject())
    {
        tubforge::OfficialNamWeights w;
        if (parseNamModelObj(nm, w))
        {
            w.inputGainDb = item.hasProperty("namInputGainDb") ? float(item["namInputGainDb"]) : p.officialNam.inputGainDb;
            w.preHpfHz = item.hasProperty("namPreHpfHz") ? float(item["namPreHpfHz"]) : p.officialNam.preHpfHz;
            w.preMidDb = item.hasProperty("namPreMidDb") ? float(item["namPreMidDb"]) : p.officialNam.preMidDb;
            w.preMidHz = item.hasProperty("namPreMidHz") ? float(item["namPreMidHz"]) : p.officialNam.preMidHz;
            w.modelName = item.hasProperty("namModelName") ? item["namModelName"].toString().toStdString() : p.officialNam.modelName;
            p.useOfficialNam = true;
            p.officialNam = std::move(w);
            if (item.hasProperty("outputGain")) p.params.outputGain = float(item["outputGain"]);
            if (item.hasProperty("noiseTrained")) p.noiseTrained = bool(item["noiseTrained"]);
            ampChanged = true;
        }
    }

    tubforge::fitCabToRate(p, hostRate_.load());
    auto* gains = item["gains"].getArray();
    auto* target = item["target"].getArray();
    auto* matched = item["matched"].getArray();
    if (!gains || gains->size() != 6 || !target || !matched ||
        target->size() != int(p.targetSpectrumDb.size()) || matched->size() != target->size()) return false;

    p.matchVoice = index;
    p.matchedNotes = int(item["notes"]);
    p.matchedSections = int(item["sections"]);
    p.matchScorePercent = float(item["score"]);
    for (int i = 0; i < target->size(); ++i)
    {
        p.targetSpectrumDb[size_t(i)] = float((*target)[i]);
        p.matchedSpectrumDb[size_t(i)] = float((*matched)[i]);
    }

    auto* eq32Arr = item["matchEq32"].getArray();
    const bool hasVoiceEq32 = (eq32Arr && eq32Arr->size() == 32);
    p.matchedEq32.fill(0.0f);
    p.hasMatchedEq32 = hasVoiceEq32;
    if (hasVoiceEq32)
        for (int i = 0; i < 32; ++i)
            p.matchedEq32[size_t(i)] = juce::jlimit(-12.f, 12.f, float((*eq32Arr)[i]));

    // Calibrate matched output gain for this voice (so switching Average / Left / Right / Stereo stays level-matched)
    {
        const auto& rfx = (channel == 1) ? rigR_ : rig_;
        const bool dOn = (channel == 1 ? driveOnR_->load() : driveOn_->load()) > 0.5f;
        int drv = dOn ? juce::roundToInt(rfx.refs[0]->load()) : 0;
        float pg = rfx.refs[1]->load(), pt = rfx.refs[2]->load(), pl = rfx.refs[3]->load();
        if (dOn && item.hasProperty("rigDrive")) drv = juce::roundToInt(float(item["rigDrive"]));
        if (item.hasProperty("pedalGain"))  pg = float(item["pedalGain"]);
        if (item.hasProperty("pedalTone"))  pt = float(item["pedalTone"]);
        if (item.hasProperty("pedalLevel")) pl = float(item["pedalLevel"]);
        float cabLo = rfx.refs[4]->load(), cabHi = rfx.refs[5]->load(), cabLvl = rfx.refs[6]->load();
        if (item.hasProperty("cabLow"))  cabLo = float(item["cabLow"]);
        if (item.hasProperty("cabHigh")) cabHi = float(item["cabHigh"]);
        std::array<float, 6> eqDb {};
        if (!hasVoiceEq32 && gains && gains->size() >= 6)
            for (int i = 0; i < 6; ++i) eqDb[size_t(i)] = juce::jlimit(-12.f, 12.f, float((*gains)[i]));
        p.params.matchedOutputGain = calibratePresetOutputGain(p, drv, pg, pt, pl, eqDb,
                                                               hasVoiceEq32 ? &p.matchedEq32 : nullptr,
                                                               cabLo, cabHi, cabLvl);
    }

    {
        std::lock_guard<std::mutex> lock(profileMutex_);
        if (channel == 0 && activeProfile_.matchVoices != src.matchVoices) return false;
        auto& dst = (channel == 1) ? activeProfileR_ : activeProfile_;
        if (ampChanged || channel == 1)
        {
            dst = std::move(p);
            if (channel == 1) profileDirtyR_.store(true);
            else profileDirty_.store(true);
        }
        else
        {
            dst.cabIr = p.cabIr;
            dst.cabHost = std::move(p.cabHost);
            dst.cabHostSr = p.cabHostSr;
            dst.cabModelName = p.cabModelName;
            if (p.hasBaseCab) { dst.hasBaseCab = true; dst.baseCab = p.baseCab; dst.baseHost = std::move(p.baseHost); }
            dst.matchVoice = index;
            dst.matchedNotes = p.matchedNotes;
            dst.matchedSections = p.matchedSections;
            dst.matchScorePercent = p.matchScorePercent;
            dst.targetSpectrumDb = p.targetSpectrumDb;
            dst.matchedSpectrumDb = p.matchedSpectrumDb;
            dst.matchedEq32 = p.matchedEq32;
            dst.hasMatchedEq32 = p.hasMatchedEq32;
            dst.params.matchedOutputGain = p.params.matchedOutputGain;
            voiceCabDirty_.store(true);
        }
        profileGen_.fetch_add(1);
    }

    const bool follow = (channel == 0) && inputMatch.enabled.load();
    auto setNative = [&](const char* id, float val) {
        if (auto* q = apvts.getParameter(id))
        {
            q->beginChangeGesture();
            q->setValueNotifyingHost(q->convertTo0to1(val));
            q->endChangeGesture();
        }
    };
    const char* eqIds[6] = {
        channel == 1 ? "r_eq100" : "eq100", channel == 1 ? "r_eq250" : "eq250",
        channel == 1 ? "r_eq800" : "eq800", channel == 1 ? "r_eq2k"  : "eq2k",
        channel == 1 ? "r_eq5k"  : "eq5k",  channel == 1 ? "r_eq8k"  : "eq8k"
    };
    const auto* eq32ParamIds = (channel == 1) ? tubforge::RigEffects::eq32IdsR : tubforge::RigEffects::eq32Ids;
    if (hasVoiceEq32)
    {
        for (int i = 0; i < 6; ++i) setNative(eqIds[i], 0.f);
        for (int i = 0; i < 32; ++i)
            setNative(eq32ParamIds[i], juce::jlimit(-12.f, 12.f, float((*eq32Arr)[i])));
    }
    else
    {
        for (int i = 0; i < 32; ++i) setNative(eq32ParamIds[i], 0.f);
        for (int i = 0; i < 6; ++i)
            setNative(eqIds[i], juce::jlimit(-12.f, 12.f, float((*gains)[i])));
    }

    // Recall per-voice pedal & cab cut settings if stored inside the voice
    static constexpr const char* kVoiceCtrl[][2] = {
        {"rigDrive","r_rigDrive"}, {"pedalGain","r_pedalGain"}, {"pedalTone","r_pedalTone"},
        {"pedalLevel","r_pedalLevel"}, {"cabLow","r_cabLow"}, {"cabHigh","r_cabHigh"}
    };
    for (const auto& kv : kVoiceCtrl)
        if (item.hasProperty(kv[0]) && (item[kv[0]].isDouble() || item[kv[0]].isInt() || item[kv[0]].isInt64()))
            setNative(channel == 1 ? kv[1] : kv[0], float(item[kv[0]]));

    if (follow) inputMatch.apply();
    return true;
}

bool TubForgeAudioProcessor::selectMatchVoice(int index)
{
    auto p = getActiveProfileCopy(0);
    if (!applyVoiceToChannel(p, index, 0)) return false;
    if (!isStereoMode()) savedMonoVoice_ = index;
    return true;
}

void TubForgeAudioProcessor::setStereoMode(bool enabled)
{
    const bool wasStereo = isStereoMode();
    if (auto* p = apvts.getParameter("stereoMode"))
    {
        p->beginChangeGesture();
        p->setValueNotifyingHost(enabled ? 1.0f : 0.0f);
        p->endChangeGesture();
    }
    if (enabled == wasStereo) return;

    auto pL = getActiveProfileCopy(0);
    if (enabled)
    {
        savedMonoVoice_ = pL.matchVoice;
        if (!rightCustomized_)
        {
            if (pL.voiceCount == 3)
            {
                // Stereo mode on a 3-voice preset: Top = Left voice, Bottom = Right voice!
                syncRightFromLeftParams();
                applyVoiceToChannel(pL, 1, 0);
                applyVoiceToChannel(pL, 2, 1);
            }
            else
            {
                // Single-voice or unmatched amp: duplicate Left onto Right so user can customize either side
                {
                    std::lock_guard<std::mutex> lock(profileMutex_);
                    activeProfileR_ = activeProfile_;
                }
                syncRightFromLeftParams();
                markProfileChanged(1);
            }
        }
    }
    else
    {
        // Returning to Mono: restore the user's Mono voice (Average / Left / Right) on channel 0
        if (!rightCustomized_ && pL.voiceCount == 3)
            applyVoiceToChannel(pL, juce::jlimit(0, 2, savedMonoVoice_), 0);
    }
}
