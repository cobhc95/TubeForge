#pragma once

#include <juce_gui_extra/juce_gui_extra.h>
#include "PluginProcessor.h"
#include "gate/SmartGatePanel.h"
#include "tuner/TunerStrip.h"
#include "CapturesPanel.h"
#include "PresetRow.h"
#include "UpdatesPanel.h"
#include "ProgramBar.h"
#include "reverb/ReverbPanel.h"
#include "TubeLook.h"

// The v1.2 window (drop zones, match graph with Match %, active-rig line, knobs) plus the v1.3 additions:
// play buttons for the DI and the song, a button that removes the DI, and the song strip with one selected part.

class DropZoneComponent : public juce::Component,
                          public juce::FileDragAndDropTarget
{
public:
    DropZoneComponent(const juce::String& title, juce::Colour accent);

    void setSubtitle(const juce::String& text);
    void setLoaded(bool loaded);
    void setRightInset(int px) { rightInset_ = px; }      // room kept free for the buttons placed over the zone
    std::function<void(const juce::File&)> onFileDropped;

    void paint(juce::Graphics& g) override;
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray&, int, int) override;
    void fileDragExit(const juce::StringArray&) override;
    void filesDropped(const juce::StringArray& files, int, int) override;

private:
    juce::String title_;
    juce::String subtitle_;
    juce::Colour accent_;
    bool isDragOver_ = false;
    bool isLoaded_ = false;
    int rightInset_ = 0;
};

class SpectrumDisplayComponent : public juce::Component
{
public:
    void setProfile(const tubforge::AmpCaptureProfile& p);
    void paint(juce::Graphics& g) override;

private:
    tubforge::AmpCaptureProfile profile_;
};

// Round play / stop button.
class PlayButton : public juce::Button
{
public:
    PlayButton() : juce::Button("play") {}
    void setPlaying(bool p) { if (p != playing_) { playing_ = p; repaint(); } }
    void paintButton(juce::Graphics& g, bool over, bool down) override;

private:
    bool playing_ = false;
};

// The whole song with one selected part between two drag handles.
class SongStrip : public juce::Component,
                  public juce::FileDragAndDropTarget
{
public:
    explicit SongStrip(TubForgeAudioProcessor& p) : processor_(p) {}
    void setPeaks(WaveformPeaks p) { peaks_ = std::move(p); repaint(); }
    std::function<void()> onSelectionChosen;        // after the player let go of a handle or the part
    std::function<void(const juce::File&)> onFileDropped;

    void paint(juce::Graphics& g) override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int, int) override;

private:
    enum Grab { None, StartEdge, EndEdge, Body };
    Grab hit(float x) const;
    float secToX(double s) const;
    double xToSec(float x) const;
    juce::Rectangle<float> wave() const { return getLocalBounds().toFloat().reduced(10.0f, 6.0f).withTrimmedTop(18.0f).withTrimmedBottom(14.0f); }

    TubForgeAudioProcessor& processor_;
    WaveformPeaks peaks_;
    Grab grab_ = None;
    double grabSec_ = 0.0, grabStart_ = 0.0, grabEnd_ = 0.0;
};

class TubForgeMainView : public juce::Component,
                                     private juce::Timer
{
public:
    explicit TubForgeMainView(TubForgeAudioProcessor&);
    ~TubForgeMainView() override;

    void paint(juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    void setupKnob(juce::Slider& slider, juce::Label& label, const juce::String& name,
                   const juce::String& paramId,
                   std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>& att);
    void browseForFile(bool isDi);
    void refreshPresetList();
    enum Tab { kRigTab = 0, kGateTab = 1, kCapturesTab = 2, kReverbTab = 3 };   // numbers kept: saved in projects
    void showTab(int tab);

    TubForgeAudioProcessor& processor_;

    DropZoneComponent diDropZone_ { "1. YOUR DI", juce::Colour(0xff38bdf8) };
    DropZoneComponent targetDropZone_ { "2. THE SONG", juce::Colour(0xfff97316) };
    PlayButton diPlayBtn_, songPlayBtn_;
    SongStrip songStrip_ { processor_ };

    juce::TextButton browseDiBtn_ { "Browse DI" };
    juce::TextButton recordDiBtn_ { "REC DI" };
    juce::TextButton clearDiBtn_ { juce::String::fromUTF8("\xc3\x97") };   // remove the DI
    juce::TextButton browseTargetBtn_ { "Browse song" };
    juce::ComboBox targetModeBox_;                  // what the song is: auto detect, full mix, isolated amp track
    juce::ComboBox engineModeBox_;                  // Pro NAM + RoFormer, or the fast built-in matcher
    juce::ComboBox presetBox_;
    juce::StringArray presetNames_;
    int presetRefreshCountdown_ = 0;

    juce::TextButton captureBtn_ { "CAPTURE TONE" };
    juce::TextButton savePresetBtn_ { "Save" };
    juce::TextButton loadPresetBtn_ { "Load" };
    juce::TextButton loadCabBtn_ { "Load cab IR" };
    juce::ToggleButton cabToggle_ { "Cab IR" };
    tubforge::PresetRow settingsRow_ { processor_.apvts, tubforge::presetstore::settingsIds(), "Settings", "Settings", true };   // the knobs, for every project

    SpectrumDisplayComponent spectrumDisplay_;

    // RIG / GATE tabs: the Gate tab shows the Smart Gate panel in place of everything under the header
    juce::TextButton rigTab_ { "RIG" }, gateTab_ { "GATE" }, reverbTab_ { "REVERB" }, capturesTab_ { "CAPTURES" };
    ProgramBar programBar_ { processor_ };          // the whole program, in the header's second row
    tubforge::reverb::ReverbPanel reverbPanel_ { processor_.apvts, [this] { return processor_.getReverbDisplay(); },
                                                 [this] { return processor_.isReverbReady(); } };
    CapturesPanel capturesPanel_;
    tubforge::SmartGatePanel gatePanel_ { processor_.apvts, processor_.getSmartGate() };
    bool gateShown_ = false;                        // true on any tab but Rig (the Rig page is hidden)

    // the tuner in the header, on every tab; it listens to the DI before the gate
    tubforge::TunerStrip tuner_ { [this](float* d, int n) { return processor_.readTunerInput(d, n); },
                                  [this] { return processor_.getSampleRate(); }, processor_.apvts.state };
    juce::Label rigLabel_;                          // amp and cab, right of the status; the full line is its tooltip
    // update check: CHECK UPDATE right of the name, orange "Update x.y.z" when a newer release is out (see UpdateCheck.h)
    tubforge::look::RefreshButton updatesBtn_ { "Check update" };
    tubforge::updates::Fetch updateFetch_;
    bool updateFetchWasRunning_ = true;
    void refreshUpdatesButton();
    juce::TooltipWindow tooltipWindow_ { this, 700 };

    juce::Slider inputKnob_, gateKnob_, gainKnob_, tightKnob_, bassKnob_, midKnob_, trebleKnob_, presenceKnob_, outputKnob_;
    juce::Label inputLbl_, gateLbl_, gainLbl_, tightLbl_, bassLbl_, midLbl_, trebleLbl_, presenceLbl_, outputLbl_;

    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>
        inputAtt_, gateAtt_, gainAtt_, tightAtt_, bassAtt_, midAtt_, trebleAtt_, presenceAtt_, outputAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> cabAtt_;

    std::unique_ptr<juce::FileChooser> fileChooser_;

    float captureProgress_ = 0.0f;
    juce::String statusText_, lastProfileStatus_;
    juce::String rigBannerText_;
    juce::SharedResourcePointer<tubforge::look::TubeLookAndFeel> lnf_;   // TubeLook.h: before the controls that use it
    tubforge::look::TubeMeterState inMeter_, outMeter_;
    int meterX() const { return getWidth() - 16 - 150; }    // the plugin's IN/OUT frame, at the header's right edge
    bool isStandalone() const { return processor_.wrapperType == juce::AudioProcessor::wrapperType_Standalone; }
    std::unique_ptr<juce::Drawable> logo_;      // the glowing valve, left of the title
    float inMeterDb_ = -60.0f;
    float outMeterDb_ = -60.0f;
    double lastSongSec_ = -1.0, lastDiSec_ = -1.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TubForgeMainView)
};

// The plugin window: the view above, drawn at any size. The view keeps its own layout (kViewW x kViewH) and is
// scaled as a whole, so everything grows and shrinks together and stays sharp. Drag the window's edge or the corner;
// the size is kept with the project.
class TubForgeAudioProcessorEditor : public juce::AudioProcessorEditor
{
public:
    static constexpr int kViewW = 880, kViewH = 728;
    explicit TubForgeAudioProcessorEditor(TubForgeAudioProcessor&);
    void resized() override;

private:
    TubForgeAudioProcessor& processor_;
    TubForgeMainView view_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TubForgeAudioProcessorEditor)
};
