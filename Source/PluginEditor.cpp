#include "PluginEditor.h"

namespace
{
// colours of the v1.2 window
const juce::Colour kBgDark      { 0xff111318 };
const juce::Colour kPanelBg     { 0xff1a1e26 };
const juce::Colour kBorderCol   { 0xff2c3342 };
const juce::Colour kAccentOrange{ 0xfff97316 };
const juce::Colour kAccentCyan  { 0xff38bdf8 };
const juce::Colour kTextPrimary { 0xfff1f5f9 };
const juce::Colour kTextMuted   { 0xff94a3b8 };
const juce::Colour kDim         { 0xff3a4252 };   // song outside the selected part

juce::String minSec(double sec)
{
    const int t = static_cast<int>(std::floor(sec + 0.5));
    return juce::String(t / 60) + ":" + juce::String(t % 60).paddedLeft('0', 2);
}

bool isAudioFile(const juce::String& path)
{
    const auto ext = juce::File(path).getFileExtension().toLowerCase();
    return ext == ".wav" || ext == ".aif" || ext == ".aiff" || ext == ".flac" || ext == ".mp3" || ext == ".ogg";
}
} // namespace

//==============================================================================
DropZoneComponent::DropZoneComponent(const juce::String& title, juce::Colour accent)
    : title_(title), accent_(accent)
{
}

void DropZoneComponent::setSubtitle(const juce::String& text)
{
    if (subtitle_ != text)
    {
        subtitle_ = text;
        repaint();
    }
}

void DropZoneComponent::setLoaded(bool loaded)
{
    if (isLoaded_ != loaded)
    {
        isLoaded_ = loaded;
        repaint();
    }
}

void DropZoneComponent::paint(juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat().reduced(2.0f);
    g.setColour(isDragOver_ ? accent_.withAlpha(0.18f) : kPanelBg);
    g.fillRoundedRectangle(r, 8.0f);

    g.setColour(isDragOver_ ? accent_ : (isLoaded_ ? accent_.withAlpha(0.65f) : kBorderCol));
    g.drawRoundedRectangle(r, 8.0f, isDragOver_ ? 2.0f : 1.2f);

    auto text = r.withTrimmedRight(static_cast<float>(rightInset_));
    g.setColour(accent_);
    g.setFont(juce::FontOptions(13.0f, juce::Font::bold));
    g.drawText(title_, text.removeFromTop(24.0f).reduced(10.0f, 4.0f), juce::Justification::centredLeft);

    g.setColour(isLoaded_ ? kTextPrimary : kTextMuted);
    g.setFont(juce::FontOptions(12.5f));
    g.drawText(subtitle_, text.reduced(10.0f, 2.0f), juce::Justification::centredLeft, true);
}

bool DropZoneComponent::isInterestedInFileDrag(const juce::StringArray& files)
{
    for (const auto& f : files)
        if (isAudioFile(f))
            return true;
    return false;
}

void DropZoneComponent::fileDragEnter(const juce::StringArray&, int, int)
{
    isDragOver_ = true;
    repaint();
}

void DropZoneComponent::fileDragExit(const juce::StringArray&)
{
    isDragOver_ = false;
    repaint();
}

void DropZoneComponent::filesDropped(const juce::StringArray& files, int, int)
{
    isDragOver_ = false;
    repaint();
    if (!files.isEmpty() && onFileDropped)
        onFileDropped(juce::File(files[0]));
}

//==============================================================================
void SpectrumDisplayComponent::setProfile(const tubforge::AmpCaptureProfile& p)
{
    profile_ = p;
    repaint();
}

void SpectrumDisplayComponent::paint(juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat().reduced(2.0f);
    g.setColour(juce::Colour(0xff0d1015));
    g.fillRoundedRectangle(r, 8.0f);
    g.setColour(kBorderCol);
    g.drawRoundedRectangle(r, 8.0f, 1.0f);

    auto plot = r.reduced(12.0f, 18.0f);

    // Subtle frequency grid lines (100Hz, 300Hz, 1kHz, 3kHz, 8kHz)
    const double fMin = 60.0, fMax = 10000.0;
    const std::array<std::pair<double, const char*>, 5> marks = {{
        { 100.0, "100" }, { 300.0, "300" }, { 1000.0, "1k" }, { 3000.0, "3k" }, { 8000.0, "8k" }
    }};

    g.setFont(juce::FontOptions(10.5f));
    for (const auto& m : marks)
    {
        const float normX = static_cast<float>(std::log(m.first / fMin) / std::log(fMax / fMin));
        const float x = plot.getX() + normX * plot.getWidth();
        g.setColour(kBorderCol.withAlpha(0.55f));
        g.drawVerticalLine(static_cast<int>(x), plot.getY(), plot.getBottom());
        g.setColour(kTextMuted);
        g.drawText(m.second, static_cast<int>(x - 16), static_cast<int>(plot.getBottom() + 1), 32, 14, juce::Justification::centred);
    }

    if (!profile_.valid)
    {
        g.setColour(kTextMuted);
        g.setFont(juce::FontOptions(13.0f));
        g.drawText("Spectral Tone Match Curve (Target vs Captured Amp) will appear after Capture",
                   plot, juce::Justification::centred);
        return;
    }

    auto makeCurve = [&](const std::array<float, tubforge::kSpectrumDisplayBins>& db) {
        juce::Path path;
        for (int i = 0; i < tubforge::kSpectrumDisplayBins; ++i)
        {
            const float nx = static_cast<float>(i) / static_cast<float>(tubforge::kSpectrumDisplayBins - 1);
            const float ny = juce::jlimit(0.0f, 1.0f, (db[i] + 55.0f) / 58.0f);
            const float x = plot.getX() + nx * plot.getWidth();
            const float y = plot.getBottom() - ny * plot.getHeight();
            if (i == 0) path.startNewSubPath(x, y);
            else path.lineTo(x, y);
        }
        return path;
    };

    const auto tgtPath = makeCurve(profile_.targetSpectrumDb);
    const auto matPath = makeCurve(profile_.matchedSpectrumDb);

    g.setColour(kAccentOrange.withAlpha(0.85f));
    g.strokePath(tgtPath, juce::PathStrokeType(2.0f));

    g.setColour(kAccentCyan.withAlpha(0.95f));
    g.strokePath(matPath, juce::PathStrokeType(2.2f));

    // Legend
    g.setFont(juce::FontOptions(11.5f, juce::Font::bold));
    g.setColour(kAccentOrange);
    g.drawText("Target", static_cast<int>(plot.getX() + 4), static_cast<int>(r.getY() + 3), 60, 14, juce::Justification::left);
    g.setColour(kAccentCyan);
    g.drawText("TubForge Capture (" + juce::String(profile_.matchScorePercent, 1) + "%)",
               static_cast<int>(plot.getX() + 62), static_cast<int>(r.getY() + 3), 220, 14, juce::Justification::left);
}

//==============================================================================
void PlayButton::paintButton(juce::Graphics& g, bool over, bool down)
{
    auto r = getLocalBounds().toFloat().reduced(1.0f);
    const float d = std::min(r.getWidth(), r.getHeight());
    auto c = r.withSizeKeepingCentre(d, d);
    g.setColour(down ? kBorderCol.brighter(0.3f) : (over ? kBorderCol : juce::Colour(0xff242b38)));
    g.fillEllipse(c);
    g.setColour(kBorderCol.brighter(0.2f));
    g.drawEllipse(c, 1.0f);
    g.setColour(isEnabled() ? kTextPrimary : kTextMuted.withAlpha(0.5f));
    const float s = d * 0.36f;
    if (playing_)
        g.fillRoundedRectangle(c.withSizeKeepingCentre(s * 0.9f, s * 0.9f), 1.5f);
    else
    {
        juce::Path tri;
        const auto cx = c.getCentreX() + s * 0.1f, cy = c.getCentreY();
        tri.addTriangle(cx - s * 0.45f, cy - s * 0.55f, cx + s * 0.6f, cy, cx - s * 0.45f, cy + s * 0.55f);
        g.fillPath(tri);
    }
}

//==============================================================================
float SongStrip::secToX(double s) const
{
    const auto w = wave();
    return peaks_.seconds > 0.0 ? w.getX() + static_cast<float>(s / peaks_.seconds) * w.getWidth() : w.getX();
}

double SongStrip::xToSec(float x) const
{
    const auto w = wave();
    return peaks_.seconds * juce::jlimit(0.0, 1.0, static_cast<double>((x - w.getX()) / w.getWidth()));
}

SongStrip::Grab SongStrip::hit(float x) const
{
    if (peaks_.seconds <= 0.0) return None;
    const float xs = secToX(processor_.getSelectionStart()), xe = secToX(processor_.getSelectionEnd());
    if (std::abs(x - xs) <= 7.0f) return StartEdge;
    if (std::abs(x - xe) <= 7.0f) return EndEdge;
    if (x > xs && x < xe) return Body;
    return None;
}

void SongStrip::paint(juce::Graphics& g)
{
    auto box = getLocalBounds().toFloat().reduced(1.0f);
    g.setColour(juce::Colour(0xff0d1015));
    g.fillRoundedRectangle(box, 8.0f);
    g.setColour(kBorderCol);
    g.drawRoundedRectangle(box, 8.0f, 1.0f);

    const auto w = wave();
    const float mid = w.getCentreY(), half = w.getHeight() * 0.5f - 2.0f;
    if (peaks_.peaks.empty())
    {
        g.setColour(kTextMuted);
        g.setFont(juce::FontOptions(12.5f));
        g.drawText("Load a song: its waveform appears here, and you drag the edges to pick the part you play",
                   getLocalBounds(), juce::Justification::centred);
        return;
    }
    const double s0 = processor_.getSelectionStart(), s1 = processor_.getSelectionEnd();
    {
        // header: what the strip is for, and the selected part
        const auto head = juce::Rectangle<float>(w.getX(), box.getY() + 4.0f, w.getWidth(), 16.0f);
        g.setColour(kTextMuted);
        g.setFont(juce::FontOptions(11.0f, juce::Font::bold));
        g.drawText("PART OF THE SONG TO CAPTURE  (drag the edges or the part)", head, juce::Justification::centredLeft);
        g.setColour(kAccentOrange);
        g.setFont(juce::FontOptions(12.0f, juce::Font::bold));
        if (s1 > s0)
            g.drawText(minSec(s0) + " - " + minSec(s1) + " of " + minSec(peaks_.seconds), head, juce::Justification::centredRight);
    }
    const int bars = std::max(1, static_cast<int>(w.getWidth() / 3.0f));
    const auto& p = peaks_.peaks;
    for (int b = 0; b < bars; ++b)
    {
        const size_t a = p.size() * static_cast<size_t>(b) / static_cast<size_t>(bars);
        const size_t e = std::max(a + 1, p.size() * static_cast<size_t>(b + 1) / static_cast<size_t>(bars));
        float pk = 0.0f;
        for (size_t i = a; i < e && i < p.size(); ++i) pk = std::max(pk, p[i]);
        const float x = w.getX() + b * 3.0f;
        const double t = xToSec(x + 1.0f);
        g.setColour(t >= s0 && t < s1 ? kAccentOrange : kDim);         // outside the selection: dimmed
        const float h = std::max(1.0f, pk * half);
        g.fillRect(x, mid - h, 2.0f, 2.0f * h);
    }
    if (s1 > s0)
    {
        const float xs = secToX(s0), xe = secToX(s1);
        auto sel = juce::Rectangle<float>(xs, w.getY(), xe - xs, w.getHeight());
        g.setColour(kAccentOrange.withAlpha(0.12f));
        g.fillRoundedRectangle(sel, 3.0f);
        g.setColour(kAccentOrange);
        g.drawRoundedRectangle(sel, 3.0f, 1.0f);
        g.setColour(kTextPrimary);
        g.fillRoundedRectangle(xs - 3.0f, sel.getY(), 5.0f, sel.getHeight(), 2.5f);
        g.fillRoundedRectangle(xe - 2.0f, sel.getY(), 5.0f, sel.getHeight(), 2.5f);
    }
    // time axis: 0:00, three marks, end
    g.setColour(kTextMuted);
    g.setFont(juce::FontOptions(10.5f));
    const float axisY = w.getBottom() + 1.0f;
    for (int k = 0; k <= 4; ++k)
    {
        const double t = peaks_.seconds * k / 4.0;
        const float x = secToX(t);
        const auto just = k == 0 ? juce::Justification::centredLeft : (k == 4 ? juce::Justification::centredRight : juce::Justification::centred);
        const float bx = k == 0 ? x : (k == 4 ? x - 60.0f : x - 30.0f);
        g.drawText(minSec(t), juce::Rectangle<float>(bx, axisY, 60.0f, 13.0f), just);
    }
}

void SongStrip::mouseMove(const juce::MouseEvent& e)
{
    const auto h = hit(e.position.x);
    setMouseCursor(h == StartEdge || h == EndEdge ? juce::MouseCursor::LeftRightResizeCursor
                   : (h == Body ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor));
}

void SongStrip::mouseDown(const juce::MouseEvent& e)
{
    grab_ = hit(e.position.x);
    grabSec_ = xToSec(e.position.x);
    grabStart_ = processor_.getSelectionStart();
    grabEnd_ = processor_.getSelectionEnd();
    if (grab_ == None && peaks_.seconds > 0.0)
    {
        // a click outside the part moves the part there, keeping its length
        const double len = grabEnd_ - grabStart_;
        processor_.setSelection(grabSec_ - 0.5 * len, grabSec_ + 0.5 * len, true);
        grab_ = Body;
        grabStart_ = processor_.getSelectionStart();
        grabEnd_ = processor_.getSelectionEnd();
    }
    repaint();
}

void SongStrip::mouseDrag(const juce::MouseEvent& e)
{
    if (grab_ == None) return;
    const double t = xToSec(e.position.x), d = t - grabSec_;
    if (grab_ == Body)
        processor_.setSelection(grabStart_ + d, grabEnd_ + d, true);
    else if (grab_ == StartEdge)
        processor_.setSelection(std::min(t, grabEnd_ - TubForgeAudioProcessor::kMinSelectionSec), grabEnd_, true);
    else
        processor_.setSelection(grabStart_, std::max(t, grabStart_ + TubForgeAudioProcessor::kMinSelectionSec), true);
    repaint();
}

void SongStrip::mouseUp(const juce::MouseEvent&)
{
    if (grab_ != None && onSelectionChosen) onSelectionChosen();
    grab_ = None;
}

bool SongStrip::isInterestedInFileDrag(const juce::StringArray& files)
{
    for (const auto& f : files)
        if (isAudioFile(f))
            return true;
    return false;
}

void SongStrip::filesDropped(const juce::StringArray& files, int, int)
{
    if (!files.isEmpty() && onFileDropped)
        onFileDropped(juce::File(files[0]));
}

//==============================================================================
TubForgeAudioProcessorEditor::TubForgeAudioProcessorEditor(TubForgeAudioProcessor& p)
    : AudioProcessorEditor(&p), processor_(p)
{
    setSize(880, 692);

    addAndMakeVisible(diDropZone_);
    addAndMakeVisible(targetDropZone_);
    addAndMakeVisible(songStrip_);
    addAndMakeVisible(spectrumDisplay_);
    addAndMakeVisible(diPlayBtn_);
    addAndMakeVisible(songPlayBtn_);
    addChildComponent(clearDiBtn_);
    diDropZone_.setRightInset(84);
    targetDropZone_.setRightInset(48);

    auto loadDi = [this](const juce::File& f) { juce::String err; processor_.loadDiFile(f, err); };
    auto loadSong = [this](const juce::File& f) { juce::String err; processor_.loadTargetFile(f, err); };
    diDropZone_.onFileDropped = loadDi;
    targetDropZone_.onFileDropped = loadSong;
    songStrip_.onFileDropped = loadSong;

    diPlayBtn_.setTooltip("Play your DI through the rig");
    songPlayBtn_.setTooltip("Play the selected part of the song");
    clearDiBtn_.setTooltip("Remove this DI");
    diPlayBtn_.onClick = [this] {
        processor_.playPreview(processor_.getPlayingPreview() == TubForgeAudioProcessor::kPreviewDi
                               ? TubForgeAudioProcessor::kPreviewNone : TubForgeAudioProcessor::kPreviewDi);
    };
    songPlayBtn_.onClick = [this] {
        processor_.playPreview(processor_.getPlayingPreview() == TubForgeAudioProcessor::kPreviewSong
                               ? TubForgeAudioProcessor::kPreviewNone : TubForgeAudioProcessor::kPreviewSong);
    };
    songStrip_.onSelectionChosen = [this] {
        // the song preview follows a moved part: start again from its new beginning
        if (processor_.getPlayingPreview() == TubForgeAudioProcessor::kPreviewSong)
            processor_.playPreview(TubForgeAudioProcessor::kPreviewSong);
    };
    clearDiBtn_.onClick = [this]() { processor_.clearDi(); };

    auto styleBtn = [](juce::TextButton& b, juce::Colour bg) {
        b.setColour(juce::TextButton::buttonColourId, bg);
        b.setColour(juce::TextButton::textColourOffId, kTextPrimary);
    };

    styleBtn(browseDiBtn_, juce::Colour(0xff242b38));
    styleBtn(recordDiBtn_, juce::Colour(0xff7f1d1d));
    styleBtn(clearDiBtn_, juce::Colour(0xff242b38));
    styleBtn(browseTargetBtn_, juce::Colour(0xff242b38));
    styleBtn(captureBtn_, kAccentOrange);
    styleBtn(savePresetBtn_, juce::Colour(0xff242b38));
    styleBtn(loadPresetBtn_, juce::Colour(0xff242b38));
    styleBtn(loadCabBtn_, juce::Colour(0xff242b38));

    addAndMakeVisible(browseDiBtn_);
    addAndMakeVisible(recordDiBtn_);
    addAndMakeVisible(browseTargetBtn_);
    addAndMakeVisible(presetBox_);
    addAndMakeVisible(captureBtn_);
    addAndMakeVisible(savePresetBtn_);
    addAndMakeVisible(loadPresetBtn_);
    addAndMakeVisible(loadCabBtn_);
    addAndMakeVisible(cabToggle_);

    presetBox_.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff242b38));
    presetBox_.setColour(juce::ComboBox::textColourId, kTextPrimary);
    presetBox_.setTextWhenNothingSelected("Presets (your matched songs)...");
    presetBox_.setTextWhenNoChoicesAvailable("No presets yet - capture a song");
    presetBox_.onChange = [this]() {
        const int idx = presetBox_.getSelectedItemIndex();
        if (idx >= 0 && idx < presetNames_.size() && presetNames_[idx] != processor_.getCurrentPresetName())
            processor_.loadPresetByName(presetNames_[idx]);
    };
    refreshPresetList();

    browseDiBtn_.onClick = [this]() { browseForFile(true); };
    browseTargetBtn_.onClick = [this]() { browseForFile(false); };

    recordDiBtn_.onClick = [this]() {
        if (processor_.isRecordingDi())
            processor_.stopDiRecording();
        else
            processor_.startDiRecording();
    };

    addAndMakeVisible(targetModeBox_);
    addAndMakeVisible(engineModeBox_);
    targetModeBox_.addItem("Auto Detect Target", 1);
    targetModeBox_.addItem("Full Mix (Isolate Guitar)", 2);
    targetModeBox_.addItem("Isolated Amp Track", 3);
    targetModeBox_.setSelectedId(1, juce::dontSendNotification);
    targetModeBox_.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff242b38));
    targetModeBox_.setColour(juce::ComboBox::textColourId, kTextPrimary);

    engineModeBox_.addItem("Pro NAM + RoFormer (41 Amps / 16 Cabs)", 1);
    engineModeBox_.addItem("Fast C++ Local DSP (3s)", 2);
    engineModeBox_.setSelectedId(1, juce::dontSendNotification);
    engineModeBox_.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff242b38));
    engineModeBox_.setColour(juce::ComboBox::textColourId, kAccentCyan);

    captureBtn_.onClick = [this]() {
        const int id = targetModeBox_.getSelectedId();
        auto mode = tubforge::TargetMode::Auto;
        if (id == 2) mode = tubforge::TargetMode::FullMix;
        else if (id == 3) mode = tubforge::TargetMode::IsolatedAmp;
        processor_.startCapture(mode, engineModeBox_.getSelectedId() == 2);
    };

    loadCabBtn_.onClick = [this]() {
        fileChooser_ = std::make_unique<juce::FileChooser>(
            "Load Studio Cabinet IR (.wav)", juce::File::getSpecialLocation(juce::File::userDocumentsDirectory), "*.wav");
        fileChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [this](const juce::FileChooser& fc) {
                auto f = fc.getResult();
                if (f.existsAsFile())
                    processor_.loadCustomCabIrFile(f);
            });
    };

    savePresetBtn_.onClick = [this]() {
        fileChooser_ = std::make_unique<juce::FileChooser>(
            "Save TubeForge capture", TubForgeAudioProcessor::getPresetsDirectory(), "*.tubforge");
        fileChooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
            [this](const juce::FileChooser& fc) {
                auto f = fc.getResult();
                if (f != juce::File())
                {
                    processor_.saveProfileToFile(f.withFileExtension(".tubforge"));
                    refreshPresetList();
                }
            });
    };

    loadPresetBtn_.onClick = [this]() {
        fileChooser_ = std::make_unique<juce::FileChooser>(
            "Load TubeForge capture or .nam model", TubForgeAudioProcessor::getPresetsDirectory(), "*.tubforge;*.nam");
        fileChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [this](const juce::FileChooser& fc) {
                auto f = fc.getResult();
                if (f.existsAsFile())
                    processor_.loadProfileFromFile(f);
            });
    };

    cabToggle_.setColour(juce::ToggleButton::textColourId, kTextPrimary);
    cabToggle_.setColour(juce::ToggleButton::tickColourId, kAccentOrange);
    cabAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
        processor_.apvts, "cabEnabled", cabToggle_);

    setupKnob(inputKnob_, inputLbl_, "INPUT", "inputDb", inputAtt_);
    setupKnob(gateKnob_, gateLbl_, "GATE", "gateDb", gateAtt_);
    gateKnob_.textFromValueFunction = [](double v) { return v <= -88.0 ? juce::String("OFF") : juce::String(v, 1) + " dB"; };
    gateKnob_.valueFromTextFunction = [](const juce::String& t) { return t.trim().startsWithIgnoreCase("off") ? -90.0 : t.getDoubleValue(); };
    gateKnob_.updateText();
    gateKnob_.setTooltip("Noise gate. Listens to the clean guitar, turns down the finished sound. Fully left = OFF (nothing in the plugin gates).");
    setupKnob(gainKnob_, gainLbl_, "GAIN", "gainScale", gainAtt_);
    setupKnob(tightKnob_, tightLbl_, "TIGHT", "tightOffset", tightAtt_);
    setupKnob(bassKnob_, bassLbl_, "BASS", "bassDb", bassAtt_);
    setupKnob(midKnob_, midLbl_, "MID", "midDb", midAtt_);
    setupKnob(trebleKnob_, trebleLbl_, "TREBLE", "trebleDb", trebleAtt_);
    setupKnob(presenceKnob_, presenceLbl_, "PRES", "presenceDb", presenceAtt_);
    setupKnob(outputKnob_, outputLbl_, "OUTPUT", "outputDb", outputAtt_);

    timerCallback();
    startTimerHz(20);
}

TubForgeAudioProcessorEditor::~TubForgeAudioProcessorEditor()
{
    stopTimer();
}

void TubForgeAudioProcessorEditor::setupKnob(
    juce::Slider& slider, juce::Label& label, const juce::String& name,
    const juce::String& paramId,
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>& att)
{
    slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 58, 18);
    slider.setColour(juce::Slider::rotarySliderFillColourId, kAccentOrange);
    slider.setColour(juce::Slider::rotarySliderOutlineColourId, kBorderCol);
    slider.setColour(juce::Slider::thumbColourId, kTextPrimary);
    slider.setColour(juce::Slider::textBoxTextColourId, kTextMuted);
    slider.setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    addAndMakeVisible(slider);

    label.setText(name, juce::dontSendNotification);
    label.setJustificationType(juce::Justification::centred);
    label.setFont(juce::FontOptions(11.5f, juce::Font::bold));
    label.setColour(juce::Label::textColourId, kTextPrimary);
    addAndMakeVisible(label);

    att = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
        processor_.apvts, paramId, slider);
}

void TubForgeAudioProcessorEditor::browseForFile(bool isDi)
{
    fileChooser_ = std::make_unique<juce::FileChooser>(
        isDi ? "Select DI Guitar WAV" : "Select Target Song or Amp WAV",
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory),
        "*.wav;*.aiff;*.aif;*.flac;*.mp3");

    fileChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [this, isDi](const juce::FileChooser& fc) {
            auto f = fc.getResult();
            if (f.existsAsFile())
            {
                juce::String err;
                if (isDi) processor_.loadDiFile(f, err);
                else processor_.loadTargetFile(f, err);
            }
        });
}

void TubForgeAudioProcessorEditor::refreshPresetList()
{
    const auto names = TubForgeAudioProcessor::listPresetNames();
    const auto current = processor_.getCurrentPresetName();
    if (names != presetNames_)
    {
        presetNames_ = names;
        presetBox_.clear(juce::dontSendNotification);
        for (int i = 0; i < presetNames_.size(); ++i)
            presetBox_.addItem(presetNames_[i], i + 1);
    }
    const int want = presetNames_.indexOf(current);
    if (want != presetBox_.getSelectedItemIndex())
        presetBox_.setSelectedItemIndex(want, juce::dontSendNotification);
}

void TubForgeAudioProcessorEditor::timerCallback()
{
    processor_.freeRetiredPreviews();
    bool refreshProfile = false;
    if (--presetRefreshCountdown_ <= 0)          // about once a second: pick up new captures and saved presets
    {
        presetRefreshCountdown_ = 20;
        refreshPresetList();
        refreshProfile = true;
    }
    diDropZone_.setSubtitle(processor_.getDiLabel());
    diDropZone_.setLoaded(processor_.hasDiLoaded());
    targetDropZone_.setSubtitle(processor_.getTargetLabel());
    targetDropZone_.setLoaded(processor_.hasTargetLoaded());

    // the DI and the song (waveforms are built in the background when a file loads)
    const auto dp = processor_.getDiPeaks();
    lastDiSec_ = dp.seconds;
    const auto sp = processor_.getSongPeaks();
    if (sp.seconds != lastSongSec_)
    {
        lastSongSec_ = sp.seconds;
        songStrip_.setPeaks(sp);
    }
    songStrip_.repaint();

    const int playing = processor_.getPlayingPreview();
    diPlayBtn_.setPlaying(playing == TubForgeAudioProcessor::kPreviewDi);
    songPlayBtn_.setPlaying(playing == TubForgeAudioProcessor::kPreviewSong);
    diPlayBtn_.setEnabled(lastDiSec_ > 0.0);
    songPlayBtn_.setEnabled(lastSongSec_ > 0.0);
    clearDiBtn_.setVisible(lastDiSec_ > 0.0 && !processor_.isRecordingDi());

    if (processor_.isRecordingDi())
    {
        recordDiBtn_.setButtonText("STOP (" + juce::String(processor_.getRecordedDiSeconds(), 1) + "s)");
        recordDiBtn_.setColour(juce::TextButton::buttonColourId, juce::Colour(0xffdc2626));
    }
    else
    {
        recordDiBtn_.setButtonText("REC DI");
        recordDiBtn_.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff7f1d1d));
    }

    const bool cap = processor_.isCapturing();
    captureBtn_.setEnabled(!cap);
    captureBtn_.setButtonText(cap ? "CAPTURING..." : "CAPTURE TONE");

    captureProgress_ = processor_.getCaptureProgress();
    statusText_ = processor_.getCaptureStatus();
    inMeterDb_ = processor_.getInputLevelDb();
    outMeterDb_ = processor_.getOutputLevelDb();

    // the graph and the rig line follow the loaded capture.  A capture holds the whole amp model, so it is copied
    // when the status line changes (a capture or preset was loaded) and once a second, not 20 times a second.
    if (statusText_ != lastProfileStatus_) { lastProfileStatus_ = statusText_; refreshProfile = true; }
    if (refreshProfile)
    {
        auto prof = processor_.getActiveProfileCopy();
        spectrumDisplay_.setProfile(prof);
        if (prof.useOfficialNam && prof.officialNam.valid)
        {
            rigBannerText_ = "ACTIVE RIG:  [AMP] " + juce::String(prof.officialNam.modelName)
                + "   |   [CAB] " + juce::String(prof.cabModelName);
            if (!prof.auditTop3.empty())
                rigBannerText_ += "   |   Top Audited: " + juce::String(prof.auditTop3);
        }
        else if (prof.valid)
        {
            rigBannerText_ = "ACTIVE RIG:  " + juce::String(prof.name) + "   |   [CAB] " + juce::String(prof.cabModelName);
        }
        else
        {
            rigBannerText_ = "ACTIVE RIG:  Default Modern High-Gain  (Drop a song + DI or click REC DI, then CAPTURE TONE)";
        }
    }
    repaint(0, 0, getWidth(), 54);              // meters
    repaint(16, 300, getWidth() - 32, 58);      // status and rig lines
}

void TubForgeAudioProcessorEditor::paint(juce::Graphics& g)
{
    g.fillAll(kBgDark);

    // Header bar
    auto header = getLocalBounds().removeFromTop(54);
    g.setColour(kPanelBg);
    g.fillRect(header);
    g.setColour(kBorderCol);
    g.drawHorizontalLine(53, 0.0f, static_cast<float>(getWidth()));

    g.setColour(kAccentOrange);
    g.setFont(juce::FontOptions(20.0f, juce::Font::bold));
    g.drawText("TUBEFORGE", 18, 8, 210, 26, juce::Justification::left);

    g.setColour(kTextMuted);
    g.setFont(juce::FontOptions(11.0f));
    g.drawText("LOCAL NAM + BS-ROFORMER TONE CAPTURE", 18, 32, 280, 16, juce::Justification::left);

    // which build this is, and the sample rate it is running at
   #ifndef JucePlugin_VersionString
    #define JucePlugin_VersionString "bench"
   #endif
    g.setColour(kTextPrimary);
    g.setFont(juce::FontOptions(12.0f, juce::Font::bold));
    g.drawText(juce::String("v") + JucePlugin_VersionString + "  |  " + juce::String(processor_.getSampleRate() / 1000.0, 1) + " kHz",
               150, 12, 165, 18, juce::Justification::left);

    // Simple IN / OUT level bars in header
    auto drawMeter = [&](const juce::String& lbl, float db, int x) {
        g.setColour(kTextMuted);
        g.setFont(juce::FontOptions(10.0f, juce::Font::bold));
        g.drawText(lbl, x, 10, 32, 12, juce::Justification::left);
        const float norm = juce::jlimit(0.0f, 1.0f, (db + 60.0f) / 60.0f);
        g.setColour(juce::Colour(0xff0d1015));
        g.fillRoundedRectangle(static_cast<float>(x), 24.0f, 90.0f, 10.0f, 3.0f);
        g.setColour(norm > 0.9f ? juce::Colours::red : kAccentCyan);
        g.fillRoundedRectangle(static_cast<float>(x), 24.0f, 90.0f * norm, 10.0f, 3.0f);
    };
    drawMeter("IN", inMeterDb_, 325);
    drawMeter("OUT", outMeterDb_, 430);

    // Status & progress bar
    auto statusRect = juce::Rectangle<int>(16, 302, getWidth() - 32, 26);
    g.setColour(kPanelBg);
    g.fillRoundedRectangle(statusRect.toFloat(), 5.0f);
    if (captureProgress_ > 0.01f && captureProgress_ < 0.999f)
    {
        g.setColour(kAccentOrange.withAlpha(0.38f));
        g.fillRoundedRectangle(statusRect.toFloat().withWidth(statusRect.getWidth() * captureProgress_), 5.0f);
    }
    g.setColour(kTextPrimary);
    g.setFont(juce::FontOptions(12.0f));
    g.drawText(statusText_, statusRect.reduced(10, 0), juce::Justification::centredLeft, true);

    // Active Rig Banner
    auto rigRect = juce::Rectangle<int>(16, 334, getWidth() - 32, 22);
    g.setColour(juce::Colour(0xff141923));
    g.fillRoundedRectangle(rigRect.toFloat(), 4.0f);
    g.setColour(kAccentCyan);
    g.setFont(juce::FontOptions(11.5f, juce::Font::bold));
    g.drawText(rigBannerText_, rigRect.reduced(10, 0), juce::Justification::centredLeft, true);

    // Amp section panel background
    auto ampPanel = juce::Rectangle<int>(16, 526, getWidth() - 32, 150);
    g.setColour(kPanelBg);
    g.fillRoundedRectangle(ampPanel.toFloat(), 8.0f);
    g.setColour(kBorderCol);
    g.drawRoundedRectangle(ampPanel.toFloat(), 8.0f, 1.0f);
}

void TubForgeAudioProcessorEditor::resized()
{
    // Header buttons
    loadPresetBtn_.setBounds(getWidth() - 236, 12, 106, 30);
    savePresetBtn_.setBounds(getWidth() - 122, 12, 106, 30);

    // Drop zones row; the play buttons (and the DI's remove button) sit at the right end of each zone
    const int halfW = (getWidth() - 48) / 2;
    diDropZone_.setBounds(16, 64, halfW, 74);
    targetDropZone_.setBounds(32 + halfW, 64, halfW, 74);
    diPlayBtn_.setBounds(diDropZone_.getRight() - 12 - 32, diDropZone_.getY() + 21, 32, 32);
    clearDiBtn_.setBounds(diPlayBtn_.getX() - 8 - 28, diDropZone_.getY() + 23, 28, 28);
    songPlayBtn_.setBounds(targetDropZone_.getRight() - 12 - 32, targetDropZone_.getY() + 21, 32, 32);

    // Row 1 under drop zones: file browsing & live DI rec
    browseDiBtn_.setBounds(16, 144, 110, 28);
    recordDiBtn_.setBounds(132, 144, 130, 28);
    browseTargetBtn_.setBounds(32 + halfW, 144, 130, 28);
    targetModeBox_.setBounds(168 + halfW, 144, halfW - 136, 28);

    // the whole song, with the part that is captured
    songStrip_.setBounds(16, 180, getWidth() - 32, 74);

    // Row 2: Capture Engine selector + big CAPTURE TONE button + presets
    engineModeBox_.setBounds(16, 262, 300, 32);
    captureBtn_.setBounds(326, 262, 230, 32);
    presetBox_.setBounds(566, 262, getWidth() - 582, 32);

    // Spectrum display
    spectrumDisplay_.setBounds(16, 364, getWidth() - 32, 154);

    // 9 Amp Knobs + Cab IR controls
    const int top = 526;
    const int knobY = top + 24;
    const int knobW = 82;
    const int knobH = 88;
    const int startX = 24;
    const int gap = 9;

    auto placeKnob = [&](int idx, juce::Slider& s, juce::Label& l) {
        const int x = startX + idx * (knobW + gap);
        l.setBounds(x, top + 6, knobW, 18);
        s.setBounds(x, knobY, knobW, knobH);
    };

    placeKnob(0, inputKnob_, inputLbl_);
    placeKnob(1, gateKnob_, gateLbl_);
    placeKnob(2, gainKnob_, gainLbl_);
    placeKnob(3, tightKnob_, tightLbl_);
    placeKnob(4, bassKnob_, bassLbl_);
    placeKnob(5, midKnob_, midLbl_);
    placeKnob(6, trebleKnob_, trebleLbl_);
    placeKnob(7, presenceKnob_, presenceLbl_);
    placeKnob(8, outputKnob_, outputLbl_);

    cabToggle_.setBounds(getWidth() - 210, top + 118, 82, 24);
    loadCabBtn_.setBounds(getWidth() - 122, top + 116, 98, 26);
}
