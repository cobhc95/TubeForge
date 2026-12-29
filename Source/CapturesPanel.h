#pragma once

#include <juce_gui_extra/juce_gui_extra.h>
#include "PluginProcessor.h"

// The Captures tab: the amps the engine can pick from (stock and yours), the presets, and how to add your own.
class CapturesPanel : public juce::Component, private juce::Timer
{
public:
    CapturesPanel();
    ~CapturesPanel() override;

    void refresh();
    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;

    std::function<void(const juce::File&, const juce::String&)> onPlayAmp;     // play the chosen amp as it is (no match)
    std::function<void(const juce::File&, const juce::String&)> onTrainAmp;    // train the chosen amp on the loaded DI's noise
    std::function<void(const juce::String&)> onRetrain;     // run today's engine again on the chosen preset's kept source
    std::function<void(const juce::String&)> onLoad;
    std::function<void(const juce::String&, const juce::String&)> onSetHotkey;  // (presetKey, displayName)
    std::function<juce::String(const juce::String&)> hotkeyBadge;               // formatted hotkey badge for presetKey
    std::function<juce::String()> busyText;                 // what the engine is doing right now (empty: nothing)

private:
    using Entry = TubForgeAudioProcessor::CaptureEntry;

    struct ListModel : public juce::ListBoxModel
    {
        std::vector<Entry> rows;
        bool presets = false;
        std::function<juce::String(const juce::String&)> badgeForKey;
        int getNumRows() override { return static_cast<int>(rows.size()); }
        void paintListBoxItem(int row, juce::Graphics& g, int w, int h, bool selected) override;
        std::function<void(int)> onDouble;
        void listBoxItemDoubleClicked(int row, const juce::MouseEvent&) override { if (onDouble) onDouble(row); }
        juce::String getTooltipForRow(int row) override;
    };

    void timerCallback() override;
    bool wasBusy_ = false;
    juce::String ampsFolderText_;       // "My amps" folder as shown in the how-to (set in refresh)
    void addFiles();
    void withSelectedAmp(const std::function<void(const juce::File&, const juce::String&)>& fn, int row = -1);
    static juce::String shownPath(const juce::File& f);     // "Documents\..." rather than the full path with the user name

    ListModel ampModel_, presetModel_;
    juce::ListBox ampList_ { "amps", &ampModel_ }, presetList_ { "presets", &presetModel_ };
    juce::TextButton refreshBtn_ { "Refresh" }, addBtn_ { juce::String::fromUTF8("Add files\xe2\x80\xa6") },
                     openPresetsBtn_ { "Presets" }, openStockBtn_ { "All files" }, retrainBtn_ { "Retrain" }, hotkeyBtn_ { "Hotkey" },
                     playAmpBtn_ { "Play amp" }, trainAmpBtn_ { "Train on my noise" }, openAmpsBtn_ { "Open folder" }, copyPathBtn_ { "Copy path" };
    std::unique_ptr<juce::FileChooser> chooser_;

    juce::Rectangle<int> left_, right_, ampHead_, presetHead_, guide_;
    juce::String ampCounts_, presetCounts_, note_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CapturesPanel)
};
