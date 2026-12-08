#pragma once
// The reverb: the last stage, after the amp and the cab, and independent of both. Off in a new TubeForge.
// Mono rig signal in, stereo out. The room's impulse response (RoomIR.h) is computed on this class's own thread
// whenever a setting changes, and played by a zero-latency convolution that crossfades from the old one to the new.
// While the reverb is off it computes and plays nothing.
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>
#include "RoomIR.h"
#include <atomic>
#include <mutex>

namespace tubforge::reverb
{
// ---- parameters (ids start with "rv")
namespace params
{
inline juce::StringArray ids()
{
    return { "rvOn", "rvType", "rvMix", "rvTime", "rvSize", "rvPreDelay", "rvHighDecay", "rvBass",
             "rvLowCut", "rvHighCut", "rvWidth", "rvEarly" };
}

inline void add(std::vector<std::unique_ptr<juce::RangedAudioParameter>>& p)
{
    using juce::NormalisableRange;
    auto fl = [&p](const char* id, const char* name, NormalisableRange<float> r, float def, std::function<juce::String(float, int)> txt) {
        p.push_back(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID(id, 1), name, r, def,
                        juce::AudioParameterFloatAttributes().withStringFromValueFunction(std::move(txt))));
    };
    auto hz = [](float v, int) { return v >= 1000.0f ? juce::String(v / 1000.0f, 1) + " kHz" : juce::String(juce::roundToInt(v)) + " Hz"; };
    auto pct = [](float v, int) { return juce::String(juce::roundToInt(v)) + " %"; };
    p.push_back(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("rvOn", 1), "Reverb", false));
    p.push_back(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID("rvType", 1), "Reverb room", typeNames(), static_cast<int>(kHall)));
    fl("rvMix", "Reverb mix", NormalisableRange<float>(0.0f, 100.0f, 0.5f), 15.0f, pct);
    // the recorded rooms: 100 % / 50 % / 0 ms = the room as it was recorded
    fl("rvTime", "Reverb decay", NormalisableRange<float>(25.0f, 200.0f, 1.0f, 0.65f), 100.0f, pct);
    fl("rvSize", "Reverb size", NormalisableRange<float>(0.0f, 100.0f, 1.0f), 50.0f, pct);
    fl("rvPreDelay", "Reverb pre-delay", NormalisableRange<float>(0.0f, 200.0f, 0.5f, 0.6f), 0.0f,
       [](float v, int) { return juce::String(v, v < 10.0f ? 1 : 0) + " ms"; });
    fl("rvHighDecay", "Reverb high decay", NormalisableRange<float>(50.0f, 150.0f, 1.0f), 100.0f, pct);
    fl("rvBass", "Reverb bass decay", NormalisableRange<float>(50.0f, 200.0f, 1.0f), 100.0f,
       [](float v, int) { return juce::String(v / 100.0f, 2) + "x"; });
    fl("rvLowCut", "Reverb low cut", NormalisableRange<float>(20.0f, 1000.0f, 1.0f, 0.4f), 90.0f, hz);
    fl("rvHighCut", "Reverb high cut", NormalisableRange<float>(1500.0f, 20000.0f, 10.0f, 0.5f), 12000.0f, hz);
    fl("rvWidth", "Reverb width", NormalisableRange<float>(0.0f, 100.0f, 1.0f), 100.0f, pct);
    fl("rvEarly", "Reverb early reflections", NormalisableRange<float>(-24.0f, 6.0f, 0.1f), 0.0f,
       [](float v, int) { return (v > 0.0f ? "+" : "") + juce::String(v, 1) + " dB"; });
}

struct Refs
{
    explicit Refs(juce::AudioProcessorValueTreeState& s)
    {
        const auto i = ids();
        for (int k = 0; k < i.size(); ++k) v[static_cast<size_t>(k)] = s.getRawParameterValue(i[k]);
    }
    std::array<std::atomic<float>*, 12> v {};
    bool on() const { return v[0]->load() > 0.5f; }
    float mix() const { return v[2]->load() * 0.01f; }
    Settings settings() const
    {
        Settings s;
        s.type = juce::roundToInt(v[1]->load());
        s.decay = v[3]->load() * 0.01f;
        s.size = v[4]->load() * 0.01f;
        s.preDelayMs = v[5]->load();
        s.highDecay = v[6]->load() * 0.01f;
        s.bassDecay = v[7]->load() * 0.01f;
        s.lowCutHz = v[8]->load();
        s.highCutHz = v[9]->load();
        s.width = v[10]->load() * 0.01f;
        s.earlyDb = v[11]->load();
        return s;
    }
};
} // namespace params

// what the Reverb tab draws: the decay of the room now playing
struct Display
{
    std::vector<float> envelopeDb;
    std::array<float, 7> decayPerBand {};
    double lengthS = 0.0;
    int generation = 0;
};

class RoomReverb : private juce::Thread
{
public:
    explicit RoomReverb(juce::AudioProcessorValueTreeState& state) : juce::Thread("TubeForge reverb"), refs_(state) {}
    ~RoomReverb() override { stopThread(10000); }

    // message thread, before audio runs
    void prepare(double sampleRate, int maxBlock)
    {
        maxBlock_ = std::max(64, maxBlock);
        conv_.prepare({ sampleRate, static_cast<juce::uint32>(maxBlock_), 2 });
        wet_.setSize(2, maxBlock_);
        dryGain_.reset(sampleRate, 0.03); wetGain_.reset(sampleRate, 0.03);
        dryGain_.setCurrentAndTargetValue(1.0f); wetGain_.setCurrentAndTargetValue(0.0f);
        active_ = false; ready_.store(false);
        rate_.store(sampleRate);
        prepareGen_.fetch_add(1);                                       // the IR is computed again for this setup
        if (!isThreadRunning()) startThread(juce::Thread::Priority::low);
    }

    // audio thread. mono: the rig; outR may be null (mono output: the reverb's two channels are averaged)
    void process(const float* mono, float* outL, float* outR, int n) noexcept
    {
        const bool on = refs_.on();
        const float mix = juce::jlimit(0.0f, 1.0f, refs_.mix());
        // the balance: the dry signal stays at full level up to 50 %, the reverb comes up to full level by 50 %
        const float wetT = (on && ready_.load(std::memory_order_acquire)) ? std::min(1.0f, 2.0f * mix) : 0.0f;
        const float dryT = on ? std::min(1.0f, 2.0f * (1.0f - mix)) : 1.0f;
        wetGain_.setTargetValue(wetT);
        dryGain_.setTargetValue(dryT);
        if (!on && !active_ && !wetGain_.isSmoothing() && !dryGain_.isSmoothing())
        {
            if (outL != mono) std::copy(mono, mono + n, outL);
            if (outR != nullptr) std::copy(mono, mono + n, outR);
            return;
        }
        if (!active_) { conv_.reset(); active_ = true; }
        for (int pos = 0; pos < n; pos += maxBlock_)
        {
            const int m = std::min(maxBlock_, n - pos);
            wet_.copyFrom(0, 0, mono + pos, m);
            wet_.copyFrom(1, 0, mono + pos, m);
            juce::dsp::AudioBlock<float> blk(wet_.getArrayOfWritePointers(), 2, static_cast<size_t>(m));
            conv_.process(juce::dsp::ProcessContextReplacing<float>(blk));
            const float* wl = wet_.getReadPointer(0);
            const float* wr = wet_.getReadPointer(1);
            for (int i = 0; i < m; ++i)
            {
                const float d = mono[pos + i] * dryGain_.getNextValue();
                const float w = wetGain_.getNextValue();
                if (outR != nullptr) { outL[pos + i] = d + w * wl[i]; outR[pos + i] = d + w * wr[i]; }
                else outL[pos + i] = d + w * 0.5f * (wl[i] + wr[i]);
            }
        }
        if (!on && !wetGain_.isSmoothing() && wetGain_.getCurrentValue() == 0.0f) active_ = false;   // faded out: rest
    }

    Display display() const { std::lock_guard<std::mutex> l(displayMutex_); return display_; }
    bool isReady() const noexcept { return ready_.load(); }

private:
    void run() override
    {
        Settings built; double builtRate = 0.0; bool haveBuilt = false; int gen = 0, builtPrep = -1;
        while (!threadShouldExit())
        {
            wait(40);
            if (!refs_.on()) continue;                                  // nothing is computed while the reverb is off
            const double rate = rate_.load();
            Settings want = refs_.settings();
            const int prep = prepareGen_.load();
            if (rate <= 0.0 || (haveBuilt && want == built && rate == builtRate && prep == builtPrep)) continue;
            // wait until the settings rest for 120 ms (a knob being turned), then compute
            for (int still = 0; still < 3 && !threadShouldExit();)
            {
                wait(40);
                const auto now = refs_.settings();
                if (now == want) ++still; else { want = now; still = 0; }
            }
            if (threadShouldExit()) break;
            auto ir = makeImpulseResponse(want, rate, [this, want] { return threadShouldExit() || refs_.settings() != want; });
            if (!ir.valid()) continue;                                  // abandoned: a newer setting came in
            {
                std::lock_guard<std::mutex> l(displayMutex_);
                display_.envelopeDb = std::move(ir.envelopeDb);
                display_.decayPerBand = ir.decayPerBand;
                display_.lengthS = ir.buffer.getNumSamples() / rate;
                display_.generation = ++gen;
            }
            conv_.loadImpulseResponse(std::move(ir.buffer), rate, juce::dsp::Convolution::Stereo::yes,
                                      juce::dsp::Convolution::Trim::no, juce::dsp::Convolution::Normalise::no);
            built = want; builtRate = rate; haveBuilt = true; builtPrep = prep;
            ready_.store(true, std::memory_order_release);
        }
    }

    params::Refs refs_;
    juce::dsp::Convolution conv_ { juce::dsp::Convolution::NonUniform { 256 } };
    juce::AudioBuffer<float> wet_;
    juce::LinearSmoothedValue<float> dryGain_ { 1.0f }, wetGain_ { 0.0f };
    int maxBlock_ = 512;
    bool active_ = false;
    std::atomic<bool> ready_ { false };
    std::atomic<double> rate_ { 0.0 };
    std::atomic<int> prepareGen_ { 0 };
    mutable std::mutex displayMutex_;
    Display display_;
};
} // namespace tubforge::reverb
