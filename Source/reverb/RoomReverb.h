#pragma once
// The reverb: the last stage, after the amp and the cab, and independent of both. Off in a new TubeForge.
// Mono rig signal in, stereo out. The room's impulse response (RoomIR.h) is computed on this class's own thread
// whenever a setting changes, and played by a zero-latency convolution that crossfades from the old one to the new.
// While the reverb is off it computes and plays nothing.
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>
#include "RoomIR.h"
#include <array>
#include <atomic>
#include <mutex>
#include <vector>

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
    fl("rvMix", "Reverb mix", NormalisableRange<float>(0.0f, 100.0f, 0.5f), 10.0f, pct);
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
        split_ = splitFor(sampleRate);
        for (auto& p : pairs_) p.prepare(sampleRate, maxBlock_);
        delayed_.assign(static_cast<size_t>(maxBlock_), 0.0f);
        monoScratch_.assign(static_cast<size_t>(maxBlock_), 0.0f);
        ring_.assign(static_cast<size_t>(split_ + maxBlock_), 0.0f);
        ringPos_ = 0;
        cur_ = 0; pending_ = false; fadePos_ = -1; settle_ = 0;
        settleLen_ = juce::roundToInt(0.08 * sampleRate);              // JUCE's own 50 ms install crossfade, and some
        fadeLen_ = juce::roundToInt(0.05 * sampleRate);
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
        processStereo(mono, mono, outL, outR, n);
    }

    // audio thread. Discrete stereo rig input (inL, inR) -> stereo output (outL, outR).
    // Dry paths stay completely separate L/R; the room tail is fed by 0.5*(inL + inR).
    void processStereo(const float* inL, const float* inR, float* outL, float* outR, int n) noexcept
    {
        if (inR == nullptr) inR = inL;
        const bool on = refs_.on();
        const float mix = juce::jlimit(0.0f, 1.0f, refs_.mix());
        // the balance: the dry signal stays at full level up to 50 %, the reverb comes up to full level by 50 %
        const float wetT = (on && ready_.load(std::memory_order_acquire)) ? std::min(1.0f, 2.0f * mix) : 0.0f;
        const float dryT = on ? std::min(1.0f, 2.0f * (1.0f - mix)) : 1.0f;
        wetGain_.setTargetValue(wetT);
        dryGain_.setTargetValue(dryT);
        if (!on && !active_ && !wetGain_.isSmoothing() && !dryGain_.isSmoothing())
        {
            if (outL != nullptr && outL != inL) std::copy(inL, inL + n, outL);
            if (outR != nullptr && outR != inR) std::copy(inR, inR + n, outR);
            return;
        }
        if (!active_) { for (auto& p : pairs_) p.reset(); std::fill(ring_.begin(), ring_.end(), 0.0f); settle_ = 0; active_ = true; }
        takeNewImpulse();
        const int ringLen = static_cast<int>(ring_.size());
        for (int pos = 0; pos < n; pos += maxBlock_)
        {
            const int m = std::min(maxBlock_, n - pos);
            // the late part hears the same signal split_ samples later (a ring buffer)
            for (int i = 0; i < m; ++i)
            {
                const float monoIn = 0.5f * (inL[pos + i] + inR[pos + i]);
                monoScratch_[static_cast<size_t>(i)] = monoIn;
                ring_[static_cast<size_t>(ringPos_)] = monoIn;
                int r = ringPos_ - split_; if (r < 0) r += ringLen;
                delayed_[static_cast<size_t>(i)] = ring_[static_cast<size_t>(r)];
                if (++ringPos_ == ringLen) ringPos_ = 0;
            }
            auto& a = pairs_[static_cast<size_t>(cur_)];
            auto& b = pairs_[static_cast<size_t>(1 - cur_)];
            a.run(monoScratch_.data(), delayed_.data(), m);
            const bool second = pending_ || fadePos_ >= 0;
            if (second) b.run(monoScratch_.data(), delayed_.data(), m);
            const float* al = a.out.getReadPointer(0); const float* ar = a.out.getReadPointer(1);
            const float* bl = b.out.getReadPointer(0); const float* br = b.out.getReadPointer(1);
            for (int i = 0; i < m; ++i)
            {
                float wl = al[i], wr = ar[i];
                if (fadePos_ >= 0)
                {
                    const float g = std::min(1.0f, static_cast<float>(fadePos_) / static_cast<float>(fadeLen_));
                    wl += g * (bl[i] - wl); wr += g * (br[i] - wr);
                    ++fadePos_;
                }
                const float dry = dryGain_.getNextValue();
                const float w = wetGain_.getNextValue();
                if (outR != nullptr) { outL[pos + i] = inL[pos + i] * dry + w * wl; outR[pos + i] = inR[pos + i] * dry + w * wr; }
                else outL[pos + i] = monoScratch_[static_cast<size_t>(i)] * dry + w * 0.5f * (wl + wr);
            }
            if (fadePos_ >= fadeLen_) { cur_ = 1 - cur_; fadePos_ = -1; }    // the new room took over
            // both halves of the new room are installed: let JUCE's own crossfade end, then switch to it as one
            if (pending_ && b.installed() && (settle_ += m) >= settleLen_)
            {
                pending_ = false;
                if (ready_.load()) fadePos_ = 0;
                else { cur_ = 1 - cur_; ready_.store(true, std::memory_order_release); }
            }
        }
        if (!on && !wetGain_.isSmoothing() && wetGain_.getCurrentValue() == 0.0f) active_ = false;   // faded out: rest
    }

    Display display() const { std::lock_guard<std::mutex> l(displayMutex_); return display_; }
    bool isReady() const noexcept { return ready_.load(); }

private:
    // one room: the IR's first split_ samples on small blocks (no latency), the rest on big blocks, fed split_ late
    struct Pair
    {
        explicit Pair(juce::dsp::ConvolutionMessageQueue& q)
            : early(juce::dsp::Convolution::NonUniform { 256 }, q), late(juce::dsp::Convolution::NonUniform { 4096 }, q) {}
        void prepare(double rate, int maxBlock)
        {
            early.prepare({ rate, static_cast<juce::uint32>(maxBlock), 2 });
            late.prepare({ rate, static_cast<juce::uint32>(maxBlock), 2 });
            out.setSize(2, maxBlock); lateIn.setSize(2, maxBlock);
            wantEarly = wantLate = -1;
        }
        void reset() { early.reset(); late.reset(); }
        bool installed() const { return early.getCurrentIRSize() == wantEarly && late.getCurrentIRSize() == wantLate; }
        void run(const float* in, const float* delayed, int m)
        {
            out.copyFrom(0, 0, in, m); out.copyFrom(1, 0, in, m);
            juce::dsp::AudioBlock<float> blk(out.getArrayOfWritePointers(), 2, static_cast<size_t>(m));
            early.process(juce::dsp::ProcessContextReplacing<float>(blk));
            lateIn.copyFrom(0, 0, delayed, m); lateIn.copyFrom(1, 0, delayed, m);
            juce::dsp::AudioBlock<float> lblk(lateIn.getArrayOfWritePointers(), 2, static_cast<size_t>(m));
            late.process(juce::dsp::ProcessContextReplacing<float>(lblk));
            out.addFrom(0, 0, lateIn, 0, 0, m); out.addFrom(1, 0, lateIn, 1, 0, m);
        }
        juce::dsp::Convolution early, late;
        juce::AudioBuffer<float> out, lateIn;
        int wantEarly = -1, wantLate = -1;
    };

    // the computed IR, handed from the reverb thread to the audio thread (which loads it: JUCE's load is real-time safe)
    struct Slot
    {
        juce::AudioBuffer<float> early, late;
        int earlyLen = 0, lateLen = 0;
        double rate = 0.0;
    };

    // audio thread: a new room goes into the spare pair, which runs beside the live one until both its halves are in
    void takeNewImpulse() noexcept
    {
        if (fadePos_ >= 0 || !slotFull_.load(std::memory_order_acquire)) return;
        if (slot_.rate == rate_.load())
        {
            auto& p = pairs_[static_cast<size_t>(1 - cur_)];
            // the IR sizes tell when each half is installed: a pad of 1-3 zero samples makes them differ from before
            auto clash = [&p](int e, int l) {
                return e == p.early.getCurrentIRSize() || e == p.wantEarly || l == p.late.getCurrentIRSize() || l == p.wantLate;
            };
            int pad = 1;
            while (pad < 3 && clash(slot_.earlyLen + pad, slot_.lateLen + pad)) ++pad;
            slot_.early.setSize(2, slot_.earlyLen + pad, true, true, true);
            slot_.late.setSize(2, slot_.lateLen + pad, true, true, true);
            p.wantEarly = slot_.earlyLen + pad; p.wantLate = slot_.lateLen + pad;
            p.early.loadImpulseResponse(std::move(slot_.early), slot_.rate, juce::dsp::Convolution::Stereo::yes,
                                        juce::dsp::Convolution::Trim::no, juce::dsp::Convolution::Normalise::no);
            p.late.loadImpulseResponse(std::move(slot_.late), slot_.rate, juce::dsp::Convolution::Stereo::yes,
                                       juce::dsp::Convolution::Trim::no, juce::dsp::Convolution::Normalise::no);
            pending_ = true; settle_ = 0;
        }
        slotFull_.store(false, std::memory_order_release);
    }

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
            // the audio thread has not taken the last one yet (busy switching rooms, or stopped): wait for it
            while (slotFull_.load(std::memory_order_acquire) && !threadShouldExit() && refs_.on()) wait(10);
            if (threadShouldExit()) break;
            if (slotFull_.load(std::memory_order_acquire)) continue;     // the reverb went off meanwhile
            {
                std::lock_guard<std::mutex> l(displayMutex_);
                display_.envelopeDb = std::move(ir.envelopeDb);
                display_.decayPerBand = ir.decayPerBand;
                display_.lengthS = ir.buffer.getNumSamples() / rate;
                display_.generation = ++gen;
            }
            const int split = splitFor(rate), total = ir.buffer.getNumSamples();
            slot_.earlyLen = std::min(total, split);
            slot_.lateLen = std::max(1, total - split);
            slot_.early = juce::AudioBuffer<float>(2, slot_.earlyLen + 3);
            slot_.late = juce::AudioBuffer<float>(2, slot_.lateLen + 3);
            slot_.early.clear(); slot_.late.clear();
            for (int c = 0; c < 2; ++c)
            {
                slot_.early.copyFrom(c, 0, ir.buffer, c, 0, slot_.earlyLen);
                if (total > split) slot_.late.copyFrom(c, 0, ir.buffer, c, split, total - split);
            }
            slot_.rate = rate;
            slotFull_.store(true, std::memory_order_release);
            built = want; builtRate = rate; haveBuilt = true; builtPrep = prep;
        }
    }

    // Where the IR is split: 8192 samples at 48 kHz (170 ms).  One convolution with JUCE's two block sizes (256, then
    // about the host's block) spent ~10 % of a core on a hall; the late part on 4096-sample blocks costs a fraction.
    static int splitFor(double rate) { return juce::nextPowerOfTwo(juce::roundToInt(8192.0 * rate / 48000.0)); }

    params::Refs refs_;
    juce::dsp::ConvolutionMessageQueue loadQueue_;                      // builds the convolution engines, one at a time
    std::array<Pair, 2> pairs_ { Pair { loadQueue_ }, Pair { loadQueue_ } };   // the live room and the next one
    Slot slot_;
    std::atomic<bool> slotFull_ { false };
    std::vector<float> ring_, delayed_, monoScratch_;
    int ringPos_ = 0, split_ = 8192;
    int cur_ = 0, fadePos_ = -1, fadeLen_ = 2400, settle_ = 0, settleLen_ = 3840;
    bool pending_ = false;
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
