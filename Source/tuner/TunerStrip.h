#pragma once

#include <juce_gui_extra/juce_gui_extra.h>
#include "PitchDetector.h"
#include <functional>

namespace tubforge
{

// small gear button that opens the tuner's settings
class GearButton : public juce::Button
{
public:
    GearButton() : juce::Button("tuner settings") {}
    void paintButton(juce::Graphics& g, bool over, bool down) override;
};

// The tuner in TubeForge's header, shown on every tab: note, a needle bar for the cents, the frequency.
// It listens to the clean DI (before the gate and the amp).  Settings live in `settings` (saved with the project):
// "tunerWindowMs" (20..200, 40 = guitar, 120 = bass) and "tunerA4" (430..450 Hz).
class TunerStrip : public juce::Component, private juce::Timer
{
public:
    using Reader = std::function<int(float* dst, int n)>;      // copies the newest n samples of the DI; returns how many

    TunerStrip(Reader reader, std::function<double()> sampleRate, juce::ValueTree settings);
    ~TunerStrip() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    static constexpr double kDefaultWindowMs = 40.0, kDefaultA4 = 440.0;

private:
    void timerCallback() override;
    void showSettings();
    double windowMs() const;
    double a4() const;

    Reader reader_;
    std::function<double()> rate_;
    juce::ValueTree settings_;
    PitchDetector detector_;
    GearButton gear_;
    std::vector<float> win_;

    float recent_[3] {};
    int recentN_ = 0;
    int note_ = -1;               // MIDI note shown, -1 = none yet
    float cents_ = 0.0f, hz_ = 0.0f;
    double lastHeardMs_ = -1e9;
    bool live_ = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TunerStrip)
};

// the tuner's settings box (shown by the gear button)
std::unique_ptr<juce::Component> createTunerSettings(juce::ValueTree settings);

} // namespace tubforge
