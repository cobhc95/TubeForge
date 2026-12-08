// TubeForge Gate: the Smart Gate on its own, to put in front of any amp.
#include <juce_audio_processors/juce_audio_processors.h>
#include "SmartGatePanel.h"
#include "../TubeLook.h"

namespace
{

class GateProcessor : public juce::AudioProcessor
{
public:
    GateProcessor()
        : AudioProcessor(BusesProperties()
              .withInput("Input", juce::AudioChannelSet::stereo(), true)
              .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
          apvts(*this, nullptr, "PARAMETERS", layout()), refs(apvts)
    {
    }

    static juce::AudioProcessorValueTreeState::ParameterLayout layout()
    {
        std::vector<std::unique_ptr<juce::RangedAudioParameter>> p;
        tubforge::gateparams::add(p, true);         // on when added: that is what the plugin is for
        return { p.begin(), p.end() };
    }

    void prepareToPlay(double sr, int) override { gate.prepare(sr); }
    void releaseResources() override {}

    bool isBusesLayoutSupported(const BusesLayout& l) const override
    {
        const auto in = l.getMainInputChannelSet(), out = l.getMainOutputChannelSet();
        return in == out && (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo());
    }

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals nd;
        for (int c = getTotalNumInputChannels(); c < getTotalNumOutputChannels(); ++c)
            buffer.clear(c, 0, buffer.getNumSamples());
        gate.setParams(tubforge::gateparams::read(refs));
        gate.process(buffer.getArrayOfWritePointers(), std::min(2, buffer.getNumChannels()), buffer.getNumSamples());
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "TubeForge Gate"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& dest) override
    {
        auto xml = apvts.copyState().createXml();
        tubforge::gateparams::saveLearned(*xml, gate);
        copyXmlToBinary(*xml, dest);
    }
    void setStateInformation(const void* data, int size) override
    {
        std::unique_ptr<juce::XmlElement> xml(getXmlFromBinary(data, size));
        if (xml != nullptr && xml->hasTagName(apvts.state.getType()))
        {
            tubforge::gateparams::loadLearned(*xml, gate);
            apvts.replaceState(juce::ValueTree::fromXml(*xml));
        }
    }

    tubforge::SmartGate gate;
    juce::AudioProcessorValueTreeState apvts;
    tubforge::gateparams::Refs refs;
};

class GateEditor : public juce::AudioProcessorEditor
{
public:
    explicit GateEditor(GateProcessor& p) : AudioProcessorEditor(&p), panel_(p.apvts, p.gate)
    {
        setLookAndFeel(&lnf_.getObject());                   // the same faceplate as TubeForge (TubeLook.h)
        addAndMakeVisible(panel_);
        setSize(880, 640);
    }
    ~GateEditor() override { setLookAndFeel(nullptr); }
    void paint(juce::Graphics& g) override
    {
        g.fillAll(juce::Colour(0xff0c0c0d));
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xff1a1a1d), 0.0f, 0.0f, juce::Colour(0xff111113), 0.0f, 54.0f, false));
        g.fillRect(0, 0, getWidth(), 54);
        g.setColour(juce::Colour(0xff2a2a2f));
        g.drawHorizontalLine(53, 0.0f, static_cast<float>(getWidth()));
        g.setColour(juce::Colour(0xfff97316));
        g.setFont(juce::Font(juce::FontOptions(20.0f, juce::Font::bold)).withExtraKerningFactor(0.06f));
        g.drawText("TUBEFORGE GATE", 18, 8, 260, 26, juce::Justification::left);
        g.setColour(juce::Colour(0xff8a8a92));
        g.setFont(juce::FontOptions(11.0f));
        g.drawText("4-BAND SMART NOISE GATE  |  FINDS THE NOISE, KEEPS THE TONE", 18, 32, 420, 16, juce::Justification::left);
       #ifdef JucePlugin_VersionString
        g.setColour(juce::Colour(0xfff1f5f9));
        g.setFont(juce::FontOptions(12.0f, juce::Font::bold));
        g.drawText(juce::String("v") + JucePlugin_VersionString + "  |  " + juce::String(getAudioProcessor()->getSampleRate() / 1000.0, 1) + " kHz",
                   getWidth() - 200, 12, 182, 18, juce::Justification::right);
       #endif
    }
    void resized() override { panel_.setBounds(0, 54, getWidth(), getHeight() - 54); }

private:
    juce::SharedResourcePointer<tubforge::look::TubeLookAndFeel> lnf_;
    tubforge::SmartGatePanel panel_;
};

juce::AudioProcessorEditor* GateProcessor::createEditor() { return new GateEditor(*this); }

} // namespace

juce::AudioProcessor* createTubeForgeGateProcessor() { return new GateProcessor(); }     // for the bench

#ifndef TUBFORGE_GATE_NO_ENTRY
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new GateProcessor(); }
#endif
