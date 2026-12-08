#pragma once
// The Reverb tab: on/off, the room (Room, Studio, Hall, Arena: real recordings), ten controls, the presets, and a picture of the
// room's decay (the energy over time, and how long each octave rings).
#include <juce_gui_extra/juce_gui_extra.h>
#include "RoomReverb.h"
#include "../PresetRow.h"
#include "../gate/SmartGatePanel.h"

namespace tubforge::reverb
{
// the presets that come with TubeForge, written into the Reverb Presets folder once (the player may delete them)
void seedStockPresets(juce::AudioProcessorValueTreeState& state);
juce::StringArray presetIds();          // every reverb setting but on/off

class ReverbPanel : public juce::Component, private juce::Timer
{
public:
    ReverbPanel(juce::AudioProcessorValueTreeState& state, std::function<Display()> display, std::function<bool()> ready);
    ~ReverbPanel() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;

private:
    void timerCallback() override;
    void setupKnob(int k, const juce::String& name, const juce::String& id, const juce::String& tip);
    void showType();

    juce::AudioProcessorValueTreeState& state_;
    std::function<Display()> displayFn_;
    std::function<bool()> readyFn_;
    Display shown_;
    int shownType_ = -1;
    bool shownOn_ = false, shownReady_ = false;

    tubforge::GateSwitch onSwitch_ { juce::Colour(0xfff97316) };
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> onAtt_;
    std::array<juce::TextButton, 4> typeBtn_;
    std::unique_ptr<PresetRow> presetRow_;
    static constexpr int kKnobs = 10;
    std::array<juce::Slider, kKnobs> knob_;
    std::array<juce::Label, kKnobs> label_;
    std::array<std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>, kKnobs> att_;

    juce::Rectangle<int> topBar_, graph_, knobs_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ReverbPanel)
};
} // namespace tubforge::reverb
