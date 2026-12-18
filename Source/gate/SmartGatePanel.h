#pragma once

#include <juce_gui_extra/juce_gui_extra.h>
#include "SmartGateParams.h"
#include "../PresetRow.h"

namespace tubforge
{

// round on/off switch
class GateSwitch : public juce::ToggleButton
{
public:
    explicit GateSwitch(juce::Colour on) : onColour_(on) {}
    void paintButton(juce::Graphics& g, bool over, bool down) override;

private:
    juce::Colour onColour_;
};

// The Smart Gate's panel: the same one on TubeForge's Gate tab and in the TubeForge Gate plugin.
class SmartGatePanel : public juce::Component, private juce::Timer
{
public:
    SmartGatePanel(juce::AudioProcessorValueTreeState& state, SmartGate& gate);
    ~SmartGatePanel() override;
    void useBoardBypass() { onSwitch_.setVisible(false); }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;
    void setOutName(const juce::String& s) { outName_ = s; }     // the last step of the signal line: OUT, or AMP in TubeForge

    // drag a band's orange threshold line to set that band by hand; double-click it to go back to automatic
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;

private:
    void timerCallback() override;
    void setupKnob(juce::Slider& s, juce::Label& l, const juce::String& name, const juce::String& id,
                   std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>& att);
    juce::String statusText() const;
    juce::Rectangle<float> plotArea() const;
    juce::Rectangle<float> column(int k) const;
    float yOf(float db) const;
    float dbAt(float y) const;
    int lineHit(juce::Point<float> p) const;          // the band whose threshold line is under p, or -1
    float bandAdj(int k) const;
    void setBandAdj(int k, float db);
    int dragBand_ = -1;
    float dragStartAdj_ = 0.0f, dragStartY_ = 0.0f;

    juce::AudioProcessorValueTreeState& state_;
    SmartGate& gate_;

    GateSwitch onSwitch_ { juce::Colour(0xfff97316) };
    GateSwitch toneSwitch_ { juce::Colour(0xff22c55e) };
    juce::ToggleButton autoBox_ { "Find noise automatically" };
    juce::TextButton learnBtn_ { "LEARN NOISE (2 s)" };
    PresetRow presetRow_ { state_, presetstore::gateIds(), "Gate Presets", "Gate preset", false };   // for every project, both plugins
    juce::Slider thresholdKnob_, depthKnob_, releaseKnob_, evenKnob_;
    juce::Label thresholdLbl_, depthLbl_, releaseLbl_, evenLbl_, toneLbl_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> thresholdAtt_, depthAtt_, releaseAtt_, evenAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> onAtt_, toneAtt_, autoAtt_;

    juce::Rectangle<int> topBar_, graph_, flow_, knobs_;
    std::array<float, SmartGate::kBands> shownLevel_ {}, shownNoise_ {}, shownThr_ {}, shownGain_ {}, shownTone_ {};
    int seenLearned_ = 0;
    juce::String outName_ { "OUT" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SmartGatePanel)
};

} // namespace tubforge
