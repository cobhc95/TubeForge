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
        juce::ParameterID("sgThreshold", 1), "Gate Threshold", juce::NormalisableRange<float>(0.0f, 24.0f, 0.5f), 6.0f,
        juce::AudioParameterFloatAttributes().withLabel("dB")));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("sgDepth", 1), "Gate Depth", juce::NormalisableRange<float>(3.0f, 60.0f, 0.5f), 30.0f,
        juce::AudioParameterFloatAttributes().withLabel("dB")));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("sgRelease", 1), "Gate Release", juce::NormalisableRange<float>(10.0f, 500.0f, 1.0f, 0.5f), 90.0f,
        juce::AudioParameterFloatAttributes().withLabel("ms")));
    params.push_back(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID("sgEven", 1), "Gate Evenness", juce::NormalisableRange<float>(0.0f, 100.0f, 1.0f), 50.0f,
        juce::AudioParameterFloatAttributes().withLabel("%")));
    params.push_back(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("sgToneMatch", 1), "Gate Tone Match", true));
    params.push_back(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("sgAuto", 1), "Gate Auto Noise", true));
}

inline SmartGate::Params read(juce::AudioProcessorValueTreeState& s)
{
    SmartGate::Params p;
    p.on = s.getRawParameterValue("sgOn")->load() > 0.5f;
    p.thresholdDb = s.getRawParameterValue("sgThreshold")->load();
    p.depthDb = s.getRawParameterValue("sgDepth")->load();
    p.releaseMs = s.getRawParameterValue("sgRelease")->load();
    p.evenness = s.getRawParameterValue("sgEven")->load() * 0.01f;
    p.toneMatch = s.getRawParameterValue("sgToneMatch")->load() > 0.5f;
    p.autoNoise = s.getRawParameterValue("sgAuto")->load() > 0.5f;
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
