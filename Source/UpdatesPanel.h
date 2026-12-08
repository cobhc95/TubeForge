#pragma once
// The panel the header's Updates button opens: what the last check found, the release page (opened in the player's own
// browser, nothing is downloaded), and the switch that turns the daily check off or on again.

#include <juce_gui_basics/juce_gui_basics.h>
#include "UpdateCheck.h"

namespace tubforge::updates
{
class UpdatesPanel : public juce::Component
{
public:
    // onChanged: the header refreshes its button (a check turned off, an update put aside)
    UpdatesPanel(juce::String currentVersion, std::function<void()> onChanged)
        : current_(std::move(currentVersion)), onChanged_(std::move(onChanged))
    {
        title_.setText("UPDATES", juce::dontSendNotification);
        title_.setFont(juce::FontOptions(13.0f, juce::Font::bold));
        title_.setColour(juce::Label::textColourId, juce::Colour(0xfff97316));
        addAndMakeVisible(title_);

        message_.setFont(juce::FontOptions(13.0f));
        message_.setColour(juce::Label::textColourId, juce::Colour(0xffe2e8f0));
        message_.setJustificationType(juce::Justification::topLeft);
        addAndMakeVisible(message_);

        note_.setFont(juce::FontOptions(11.0f));
        note_.setColour(juce::Label::textColourId, juce::Colour(0xff94a3b8));
        note_.setJustificationType(juce::Justification::topLeft);
        note_.setText("The check only reads the version number of the latest release on github.com, at most once a day "
                      "and only while this window is open. Nothing is downloaded or installed: updating is up to you.",
                      juce::dontSendNotification);
        addAndMakeVisible(note_);

        for (auto* b : { &openBtn_, &laterBtn_, &neverBtn_ })
        {
            b->setColour(juce::TextButton::buttonColourId, juce::Colour(0xff242b38));
            b->setColour(juce::TextButton::textColourOffId, juce::Colour(0xffe2e8f0));
            addAndMakeVisible(*b);
        }
        openBtn_.setColour(juce::TextButton::buttonColourId, juce::Colour(0xfff97316));
        openBtn_.setColour(juce::TextButton::textColourOffId, juce::Colours::white);

        dailyToggle_.setColour(juce::ToggleButton::textColourId, juce::Colour(0xffe2e8f0));
        dailyToggle_.setColour(juce::ToggleButton::tickColourId, juce::Colour(0xfff97316));
        addAndMakeVisible(dailyToggle_);

        openBtn_.onClick = [this] { juce::URL(releasePage()).launchInDefaultBrowser(); };
        laterBtn_.onClick = [this] { if (latest_.isNotEmpty()) dismiss(latest_); changed(); };
        neverBtn_.onClick = [this] { setEnabled(false); changed(); };
        dailyToggle_.onClick = [this] { setEnabled(dailyToggle_.getToggleState()); changed(); };

        refresh();
        setSize(380, 236);
    }

    void paint(juce::Graphics& g) override { g.fillAll(juce::Colour(0xff151a23)); }

    void resized() override
    {
        auto r = getLocalBounds().reduced(16, 12);
        title_.setBounds(r.removeFromTop(20));
        message_.setBounds(r.removeFromTop(44));
        auto row = r.removeFromTop(30);
        if (openBtn_.isVisible())
        {
            openBtn_.setBounds(row.removeFromLeft(170));
            row.removeFromLeft(8);
            laterBtn_.setBounds(row.removeFromLeft(90));
        }
        r.removeFromTop(10);
        dailyToggle_.setBounds(r.removeFromTop(24));
        r.removeFromTop(4);
        neverBtn_.setBounds(r.removeFromTop(26).removeFromLeft(200));
        r.removeFromTop(8);
        note_.setBounds(r);
    }

private:
    void changed() { refresh(); if (onChanged_) onChanged_(); }

    void refresh()
    {
        const bool on = isEnabled();
        latest_ = availableVersion(current_);
        juce::String msg;
        if (!on)
            msg = "Update checks are off. You are on version " + current_ + ".";
        else if (latest_.isNotEmpty())
            msg = "TubeForge " + latest_ + " is available. You have " + current_ + ".";
        else
        {
            const auto t = lastCheck();
            msg = "You have the latest version (" + current_ + ").";
            if (t.toMilliseconds() > 0) msg << "\nLast checked " << t.toString(true, true, false) << ".";
            else msg << "\nThe first check runs when this window opens.";
        }
        message_.setText(msg, juce::dontSendNotification);
        dailyToggle_.setToggleState(on, juce::dontSendNotification);
        openBtn_.setVisible(on && latest_.isNotEmpty());
        laterBtn_.setVisible(openBtn_.isVisible());
        neverBtn_.setVisible(on);
        resized();
    }

    juce::String current_, latest_;
    std::function<void()> onChanged_;
    juce::Label title_, message_, note_;
    juce::TextButton openBtn_ { "Open the release page" }, laterBtn_ { "Not now" }, neverBtn_ { "Never check for updates" };
    juce::ToggleButton dailyToggle_ { "Check GitHub for a new version once a day" };
};
} // namespace tubforge::updates
