#pragma once
// The preset selector in the header (called a program in the code and its files): the whole program (gate, amp and its knobs, reverb) in one preset.
// Separate from the amp presets on the Rig tab: an amp preset changes the amp only, a program changes everything.
#include <juce_gui_extra/juce_gui_extra.h>
#include "PluginProcessor.h"

class ProgramBar : public juce::Component
{
public:
    explicit ProgramBar(TubForgeAudioProcessor& p) : processor_(p)
    {
        const juce::Colour bg(0xff1d1d20), text(0xfff1f5f9);
        box_.setColour(juce::ComboBox::backgroundColourId, bg);
        box_.setColour(juce::ComboBox::textColourId, text);
        box_.setTextWhenNothingSelected("Preset: none chosen");
        box_.setTextWhenNoChoicesAvailable("No preset saved yet");
        box_.setTooltip("Presets: the whole of TubeForge in one file (gate, amp, knobs, reverb). "
                        "An amp preset on the Rig tab changes only the amp.");
        box_.onChange = [this] {
            if (box_.getSelectedId() > 0) processor_.loadProgram(box_.getText());
        };
        for (auto* b : { &saveBtn_, &delBtn_ })
        {
            b->setColour(juce::TextButton::buttonColourId, bg);
            b->setColour(juce::TextButton::textColourOffId, text);
        }
        saveBtn_.setTooltip("Save everything as a preset: gate, amp, knobs and reverb");
        delBtn_.setTooltip("Delete the chosen preset");
        saveBtn_.onClick = [this] { askName(); };
        delBtn_.onClick = [this] { askDelete(); };
        addAndMakeVisible(box_);
        addAndMakeVisible(saveBtn_);
        addAndMakeVisible(delBtn_);
        refresh();
    }

    // called about once a second: picks up programs saved by another TubeForge, and a program loaded with the project
    void refresh()
    {
        const auto names = TubForgeAudioProcessor::listProgramNames();
        const auto keep = processor_.apvts.state.getProperty("programName").toString();
        if (names == names_ && keep == shown_) return;
        names_ = names; shown_ = keep;
        box_.clear(juce::dontSendNotification);
        box_.addItemList(names_, 1);
        if (const int i = names_.indexOf(keep); i >= 0) box_.setSelectedId(i + 1, juce::dontSendNotification);
    }

    void resized() override
    {
        auto r = getLocalBounds();
        r.removeFromLeft(74);                                       // "PRESET"
        delBtn_.setBounds(r.removeFromRight(54)); r.removeFromRight(6);
        saveBtn_.setBounds(r.removeFromRight(50)); r.removeFromRight(6);
        box_.setBounds(r);
    }

    void paint(juce::Graphics& g) override
    {
        g.setColour(juce::Colour(0xff8a8a92));
        g.setFont(juce::FontOptions(11.5f, juce::Font::bold));
        g.drawText("PRESET", getLocalBounds().withWidth(70), juce::Justification::centredLeft);
    }

private:
    juce::String current() const { return box_.getSelectedId() > 0 ? box_.getText() : juce::String(); }

    void askName()
    {
        auto* w = new juce::AlertWindow("Save preset", "Everything as it is now: gate, amp, knobs and reverb.\nName:",
                                        juce::MessageBoxIconType::NoIcon, this);
        w->addTextEditor("name", current());
        w->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
        w->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        juce::Component::SafePointer<ProgramBar> safe(this);
        w->enterModalState(true, juce::ModalCallbackFunction::create([safe, w](int r) {
            const auto n = juce::File::createLegalFileName(w->getTextEditorContents("name").trim());
            if (r != 1 || safe == nullptr || n.isEmpty()) return;
            if (safe->processor_.saveProgram(n)) safe->refresh();
        }), true);
    }

    void askDelete()
    {
        const auto n = current();
        if (n.isEmpty()) return;
        juce::Component::SafePointer<ProgramBar> safe(this);
        juce::AlertWindow::showAsync(juce::MessageBoxOptions().withIconType(juce::MessageBoxIconType::QuestionIcon)
                                         .withTitle("Delete preset")
                                         .withMessage("Delete \"" + n + "\"? It goes to the Recycle Bin.")
                                         .withButton("Delete").withButton("Cancel").withAssociatedComponent(this),
            [safe, n](int r) {
                if (r != 1 || safe == nullptr) return;
                TubForgeAudioProcessor::getProgramsDirectory().getChildFile(n + ".tubprogram").moveToTrash();
                safe->processor_.apvts.state.removeProperty("programName", nullptr);
                safe->refresh();
            });
    }

    TubForgeAudioProcessor& processor_;
    juce::ComboBox box_;
    juce::TextButton saveBtn_ { "Save" }, delBtn_ { "Delete" };
    juce::StringArray names_;
    juce::String shown_ { "\x01" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ProgramBar)
};
