#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "SmartGate.h"

// The Smart Gate's parameters, the same IDs in TubeForge (Gate tab) and in the TubeForge Gate plugin.
namespace tubforge::gateparams
{

inline void add(std::vector<std::unique_ptr<juce::RangedAudioParameter>>& params, bool onByDefault)
{
    params.push_back(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("sgOn", 1), "Smart Gate", onByDefault));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("sgThreshold", 1), "Gate Threshold", juce::NormalisableRange<float>(0.0f, 60.0f, 0.5f, 0.6f), 10.0f,
        juce::AudioParameterFloatAttributes().withLabel("dB")));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("sgDepth", 1), "Gate Depth", juce::NormalisableRange<float>(3.0f, 90.0f, 0.5f), 30.0f,
        juce::AudioParameterFloatAttributes().withLabel("dB")));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("sgRelease", 1), "Gate Release", juce::NormalisableRange<float>(10.0f, 500.0f, 1.0f, 0.5f), 60.0f,     // 60 ms: pinch harmonics fade, not chopped
        juce::AudioParameterFloatAttributes().withLabel("ms")));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("sgEven", 1), "Gate Evenness", juce::NormalisableRange<float>(0.0f, 100.0f, 1.0f), 25.0f,
        juce::AudioParameterFloatAttributes().withLabel("%")));
    params.push_back(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("sgToneMatch", 1), "Gate Tone Match", true));
    params.push_back(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("sgAuto", 1), "Gate Auto Noise", false));     // off: the learned noise (followed by itself until one is learned)
    // each band's threshold set by hand (dragging its line): up or down from the automatic threshold
    const char* names[SmartGate::kBands] = { "Gate Lows Threshold Adjust", "Gate Low Mids Threshold Adjust",
                                             "Gate High Mids Threshold Adjust", "Gate Highs Threshold Adjust" };
    for (int k = 0; k < SmartGate::kBands; ++k)
        params.push_back(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID("sgAdj" + juce::String(k), 1), names[k], juce::NormalisableRange<float>(-30.0f, 30.0f, 0.5f), 0.0f,
            juce::AudioParameterFloatAttributes().withLabel("dB")));
}

// The parameters' values, looked up once (on the message thread) so the audio thread only reads atomics
struct Refs
{
    explicit Refs(juce::AudioProcessorValueTreeState& s)
        : on(s.getRawParameterValue("sgOn")), threshold(s.getRawParameterValue("sgThreshold")),
          depth(s.getRawParameterValue("sgDepth")), release(s.getRawParameterValue("sgRelease")),
          even(s.getRawParameterValue("sgEven")), tone(s.getRawParameterValue("sgToneMatch")),
          autoNoise(s.getRawParameterValue("sgAuto"))
    {
        for (int k = 0; k < SmartGate::kBands; ++k)
            adj[k] = s.getRawParameterValue("sgAdj" + juce::String(k));
    }
    std::atomic<float> *on, *threshold, *depth, *release, *even, *tone, *autoNoise;
    std::atomic<float>* adj[SmartGate::kBands] {};
};

inline SmartGate::Params read(const Refs& r) noexcept
{
    SmartGate::Params p;
    p.on = r.on->load() > 0.5f;
    p.thresholdDb = r.threshold->load();
    p.depthDb = r.depth->load();
    p.releaseMs = r.release->load();
    p.evenness = r.even->load() * 0.01f;
    p.toneMatch = r.tone->load() > 0.5f;
    p.autoNoise = r.autoNoise->load() > 0.5f;
    for (int k = 0; k < SmartGate::kBands; ++k)
        p.bandAdjDb[k] = r.adj[k]->load();
    return p;
}

// the learned noise floor travels with the host's state as an attribute: "sgLearned" = "-80,-82,-79,-75"
inline void saveLearned(juce::XmlElement& xml, const SmartGate& g)
{
    if (!g.hasLearned()) return;
    juce::StringArray a;
    for (float v : g.getLearned()) a.add(juce::String(v, 2));
    xml.setAttribute("sgLearned", a.joinIntoString(","));
}

inline void loadLearned(juce::XmlElement& xml, SmartGate& g)
{
    const auto s = xml.getStringAttribute("sgLearned");
    xml.removeAttribute("sgLearned");
    juce::StringArray a;
    a.addTokens(s, ",", "");
    std::array<float, SmartGate::kBands> v {};
    v.fill(SmartGate::kNoiseMinDb);
    const bool ok = a.size() == SmartGate::kBands;
    if (ok) for (int k = 0; k < SmartGate::kBands; ++k) v[k] = a[k].getFloatValue();
    g.setLearned(v, ok);
}

} // namespace tubforge::gateparams
