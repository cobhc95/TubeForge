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
#include "RigCard.h"
#include "PresetHotkeys.h"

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

class TubForgeMainView : public juce::Component, public juce::FileDragAndDropTarget,
                                     private juce::KeyListener, private juce::Timer
{
public:
    explicit TubForgeMainView(TubForgeAudioProcessor&);
    ~TubForgeMainView() override;
    bool keyPressed(const juce::KeyPress&) override;
    bool keyPressed(const juce::KeyPress&, juce::Component*) override;
    void parentHierarchyChanged() override;

    void paint(juce::Graphics&) override;
    void resized() override;
    std::function<void(int)> onViewHeightChanged;
    int desiredViewHeight() const noexcept { return stereoShown_ ? 824 : 728; }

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
    juce::TextButton pasteSong_ { "Paste" };
    juce::ComboBox targetModeBox_;                  // what the song is: auto detect, full mix, isolated amp track
    juce::ComboBox engineModeBox_;                  // Pro NAM + RoFormer, or the fast built-in matcher
    juce::ComboBox presetBox_, voiceBox_;
    juce::TextButton stereoBtn_ { "Mono" };
    juce::StringArray presetNames_;
    int presetRefreshCountdown_ = 0;

    juce::TextButton captureBtn_ { "CAPTURE TONE" };
    juce::ToggleButton captureMatchLevel_ { "Match output to stock presets (save into capture)" };
    juce::TextButton captureSaveLevelBtn_ { "Match & overwrite current preset" };
    juce::TextButton savePresetBtn_ { "Save" };
    juce::TextButton loadPresetBtn_ { "Load" };
    juce::ToggleButton levelMatchToggle_ { "Match level" };
    juce::TextButton presetHotkeyBtn_ { "Key" };
    juce::TextButton importGear_, openGear_{"Open folder"}, syncGear_{"Refresh"};
    juce::ComboBox origin_, folder_;
    juce::TextEditor gearSearch_;
    juce::Label emptyGear_;
    std::array<juce::ToggleButton,4> matchGear_;
    juce::String gearNotice_, gearStamp_;
    int noticeTicks_=0;
    bool isInterestedInFileDrag(const juce::StringArray&) override;
    void filesDropped(const juce::StringArray&,int,int) override;
    void addGear(const juce::Array<juce::File>&,bool);
    void updateGear(bool reset);
    void filterGear();
    juce::String gearStamp() const;
    juce::ToggleButton cabToggle_ { "Cab IR" };
    juce::ToggleButton limiterToggle_ { "Limiter" };
    tubforge::PresetRow settingsRow_ { processor_.apvts, tubforge::presetstore::settingsIds(), "Settings", "Settings", true };   // the knobs, for every project

    SpectrumDisplayComponent spectrumDisplay_;

    std::array<RigCard,7> blocks_, blocksR_;
    std::array<RigCard,4> models_;
    std::array<juce::Slider,15> fxKnobs_;
    std::array<juce::Label,15> fxLabels_;
    std::array<std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>,15> fxAtt_;

    // Interactive 32-band Graphic Match EQ (40 Hz .. 16 kHz, fine 1/6-oct high-end sculpting)
    class MatchEq32View : public juce::Component
    {
    public:
        explicit MatchEq32View(juce::AudioProcessorValueTreeState& state) : apvts_(state) {}
        void setChannel(int ch) { channel_ = (ch == 1) ? 1 : 0; repaint(); }
        int getChannel() const noexcept { return channel_; }
        void paint(juce::Graphics& g) override;
        void mouseDown(const juce::MouseEvent& e) override;
        void mouseDrag(const juce::MouseEvent& e) override;
        void mouseUp(const juce::MouseEvent& e) override;
        void mouseMove(const juce::MouseEvent& e) override;
        void mouseExit(const juce::MouseEvent&) override { hoverBand_ = -1; repaint(); }
        void mouseDoubleClick(const juce::MouseEvent& e) override;
        std::function<void()> onChange;
    private:
        const char* paramId(int band) const noexcept
        {
            return (channel_ == 1) ? tubforge::RigEffects::eq32IdsR[band] : tubforge::RigEffects::eq32Ids[band];
        }
        float bandDb(int band) const noexcept
        {
            if (auto* p = apvts_.getRawParameterValue(paramId(band))) return p->load();
            return 0.0f;
        }
        void setBandDb(int band, float db);
        juce::Rectangle<float> plotArea() const noexcept;
        int bandAtX(float x) const noexcept;
        float dbAtY(float y) const noexcept;
        juce::AudioProcessorValueTreeState& apvts_;
        int channel_ = 0;
        int hoverBand_ = -1;
        int dragBand_ = -1;
        bool dragging_ = false;
    };
    MatchEq32View eq32View_ { processor_.apvts };
    juce::TextButton eqFlatBtn_ { "Flat (0 dB)" };
    std::vector<TubForgeAudioProcessor::CaptureEntry> amps_, cabinets_, visibleGear_;
    juce::TextButton match_{"Match song"}, library_{"Library"}, prev_{"<"}, next_{">"}, add_{"+"};
    juce::ToggleButton inputMatch_{"Match input"};
    juce::TextButton calibrate_{"Calibrate 5s"}, resetTrim_{"Reset"};
    juce::Slider masterIn_,masterOut_;
    juce::Label masterInLbl_, masterOutLbl_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> masterInAtt_,masterOutAtt_;
    juce::ComboBox inputTarget_;
    juce::Label calibrationInfo_;
    int calibrationError_=0;
    juce::TextButton swap_{"Move before reverb"}, remove_{"Remove"}, train_{"Train on my noise"};
    juce::Label section_, pageLabel_;
    int block_=RigCard::Amp, page_=0, lastDrive_=2, lastDriveR_=2;
    int editChannel_=0;
    bool stereoShown_=false;
    bool matching_=false, libraryOpen_=false, hasLimit_=false, before_=false;
    juce::String ampName_, cabName_, embeddedDrive_;
    juce::String ampNameR_, cabNameR_, embeddedDriveR_;
    juce::TextButton rematch_{"Rematch from source"};
    juce::Label driveNote_;
    bool trained_=false, trainedR_=false;
    void selectBlock(int, int channel = -1);
    void bindChannelControls(int channel);
    int activeChannel() const noexcept { return stereoShown_ ? editChannel_ : 0; }
    void refreshRig();
    void chooseModel(int);
    void setParam(const juce::String&,float);
    float value(const juce::String& id) const { return processor_.apvts.getRawParameterValue(id)->load(); }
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
    struct IdleTips final : juce::TooltipWindow
    {
        explicit IdleTips(juce::Component* owner) : TooltipWindow(owner, 0), root(*owner)
        { root.addMouseListener(this,true); }
        ~IdleTips() override { root.removeMouseListener(this); }
        void mouseMove(const juce::MouseEvent&) override { restart(); }
        void mouseEnter(const juce::MouseEvent& e) override { restart(); refreshHover(e); }
        void mouseExit(const juce::MouseEvent& e) override { restart(); refreshHover(e); }
        static void refreshHover(const juce::MouseEvent& e)
        {
            for (auto* c=e.eventComponent;c;c=c->getParentComponent())
                if(dynamic_cast<juce::ComboBox*>(c) || dynamic_cast<juce::Slider*>(c))
                {
                    c->repaint();
                    break;
                }
        }
        void mouseDown(const juce::MouseEvent&) override { restart(); }
        void mouseDrag(const juce::MouseEvent&) override { restart(); }
        void restart() { moved=juce::Time::getMillisecondCounter(); hideTip(); }
        juce::String getTipFor(juce::Component& c) override
        {
            if(juce::Time::getMillisecondCounter()-moved<2000) return {};
            return TooltipWindow::getTipFor(c);
        }
        juce::Component& root;
        juce::uint32 moved=juce::Time::getMillisecondCounter();
    };
    IdleTips tooltipWindow_ { this };

    juce::Slider inputKnob_, gateKnob_, gainKnob_, tightKnob_, bassKnob_, midKnob_, trebleKnob_, presenceKnob_, outputKnob_;
    juce::Label inputLbl_, gateLbl_, gainLbl_, tightLbl_, bassLbl_, midLbl_, trebleLbl_, presenceLbl_, outputLbl_;

    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>
        inputAtt_, gateAtt_, gainAtt_, tightAtt_, bassAtt_, midAtt_, trebleAtt_, presenceAtt_, outputAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> cabAtt_, limiterAtt_, levelMatchAtt_;
    tubforge::PresetHotkeys hotkeys_;
    juce::Component::SafePointer<juce::Component> hotkeyHost_;
    void bakeCurrentPresetLevel();
    void bindHotkeyForPreset(const juce::String& presetKey, const juce::String& displayName);
    bool handleGlobalHotkey(const juce::KeyPress& key);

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
    void paint(juce::Graphics&) override;
    void resized() override;
    void updateViewHeight(int newH);

private:
    TubForgeAudioProcessor& processor_;
    TubForgeMainView view_;
    int viewH_ = kViewH;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TubForgeAudioProcessorEditor)
};
