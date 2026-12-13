#include "PluginEditor.h"
#include <BinaryData.h>
#include "TubeLook.h"

namespace
{
// the amp faceplate (TubeLook.h)
const juce::Colour kBgDark      = tubforge::look::kBg;
const juce::Colour kPanelBg     = tubforge::look::kPanel;
const juce::Colour kBorderCol   = tubforge::look::kBorder;
const juce::Colour kAccentOrange{ 0xfff97316 };
const juce::Colour kAccentCyan  { 0xff38bdf8 };
const juce::Colour kTextPrimary { 0xfff1f5f9 };
const juce::Colour kTextMuted   = tubforge::look::kMuted;
// the DI and song section keeps the look it had: its panels, play buttons and waveform
const juce::Colour kZonePanel   { 0xff1a1e26 };
const juce::Colour kZoneBorder  { 0xff2c3342 };
const juce::Colour kZoneMuted   { 0xff94a3b8 };
const juce::Colour kZoneWell    { 0xff0d1015 };
const juce::Colour kDim         { 0xff3a4252 };   // song outside the selected part
constexpr int kHeaderH = 90;     // the header: title, tuner and meters; then the program and the tabs
constexpr int kBodyY = kHeaderH - 54;   // the Rig page sits this far lower than in the one-row header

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
    g.setColour(isDragOver_ ? accent_.withAlpha(0.18f) : kZonePanel);
    g.fillRoundedRectangle(r, 8.0f);

    g.setColour(isDragOver_ ? accent_ : (isLoaded_ ? accent_.withAlpha(0.65f) : kZoneBorder));
    g.drawRoundedRectangle(r, 8.0f, isDragOver_ ? 2.0f : 1.2f);

    auto text = r.withTrimmedRight(static_cast<float>(rightInset_));
    g.setColour(accent_);
    g.setFont(juce::FontOptions(13.0f, juce::Font::bold));
    g.drawText(title_, text.removeFromTop(24.0f).reduced(10.0f, 4.0f), juce::Justification::centredLeft);

    g.setColour(isLoaded_ ? kTextPrimary : kZoneMuted);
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
        g.drawText("After a capture, the song (orange) and your capture (blue) are compared here.",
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
    g.drawText("Song", static_cast<int>(plot.getX() + 4), static_cast<int>(r.getY() + 5), 40, 14, juce::Justification::left);
    g.setColour(kAccentCyan);
    g.drawText("Your capture", static_cast<int>(plot.getX() + 46), static_cast<int>(r.getY() + 5), 120, 14, juce::Justification::left);
    g.setColour(kTextPrimary);
    g.setFont(juce::FontOptions(20.0f, juce::Font::bold));
    g.drawText(juce::String(profile_.matchScorePercent, 1) + "%", static_cast<int>(r.getRight() - 112), static_cast<int>(r.getY() + 6), 100, 22,
               juce::Justification::right);
    g.setColour(kTextMuted);
    g.setFont(juce::FontOptions(10.0f, juce::Font::bold));
    g.drawText("MATCH", static_cast<int>(r.getRight() - 112), static_cast<int>(r.getY() + 28), 100, 12, juce::Justification::right);
}

//==============================================================================
void PlayButton::paintButton(juce::Graphics& g, bool over, bool down)
{
    auto r = getLocalBounds().toFloat().reduced(1.0f);
    const float d = std::min(r.getWidth(), r.getHeight());
    auto c = r.withSizeKeepingCentre(d, d);
    g.setColour(down ? kZoneBorder.brighter(0.3f) : (over ? kZoneBorder : juce::Colour(0xff242b38)));
    g.fillEllipse(c);
    g.setColour(kZoneBorder.brighter(0.2f));
    g.drawEllipse(c, 1.0f);
    g.setColour(isEnabled() ? kTextPrimary : kZoneMuted.withAlpha(0.5f));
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
    g.setColour(kZoneWell);
    g.fillRoundedRectangle(box, 8.0f);
    g.setColour(kZoneBorder);
    g.drawRoundedRectangle(box, 8.0f, 1.0f);

    const auto w = wave();
    const float mid = w.getCentreY(), half = w.getHeight() * 0.5f - 2.0f;
    if (peaks_.peaks.empty())
    {
        g.setColour(kZoneMuted);
        g.setFont(juce::FontOptions(12.5f));
        g.drawText("Load a song: its waveform appears here, and you drag the edges to pick the part you play",
                   getLocalBounds(), juce::Justification::centred);
        return;
    }
    const double s0 = processor_.getSelectionStart(), s1 = processor_.getSelectionEnd();
    {
        // header: what the strip is for, and the selected part
        const auto head = juce::Rectangle<float>(w.getX(), box.getY() + 4.0f, w.getWidth(), 16.0f);
        g.setColour(kZoneMuted);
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
    g.setColour(kZoneMuted);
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
    : AudioProcessorEditor(&p), processor_(p), view_(p)
{
    addAndMakeVisible(view_);
    view_.setBounds(0, 0, kViewW, kViewH);
    // 60 % to 200 % of the designed size, always in its proportions; the host's window edge and the corner both resize
    setResizable(true, true);
    setResizeLimits(kViewW * 6 / 10, kViewH * 6 / 10, kViewW * 2, kViewH * 2);
    if (auto* c = getConstrainer()) c->setFixedAspectRatio(static_cast<double>(kViewW) / kViewH);
    const double scale = juce::jlimit(0.6, 2.0, static_cast<double>(processor_.apvts.state.getProperty("uiScale", 1.0)));
    setSize(juce::roundToInt(kViewW * scale), juce::roundToInt(kViewH * scale));
}

void TubForgeAudioProcessorEditor::resized()
{
    const float scale = static_cast<float>(getWidth()) / static_cast<float>(kViewW);
    view_.setTransform(juce::AffineTransform::scale(scale));
    processor_.apvts.state.setProperty("uiScale", scale, nullptr);          // reopens at the same size
}

TubForgeMainView::TubForgeMainView(TubForgeAudioProcessor& p)
    : processor_(p)
{
    setSize(TubForgeAudioProcessorEditor::kViewW, TubForgeAudioProcessorEditor::kViewH);
    setLookAndFeel(&lnf_.getObject());
    logo_ = juce::Drawable::createFromImageData(BinaryData::tubeforge_svg, BinaryData::tubeforge_svgSize);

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

    for (juce::Component* c : { static_cast<juce::Component*>(&browseDiBtn_), static_cast<juce::Component*>(&recordDiBtn_),
                                static_cast<juce::Component*>(&clearDiBtn_), static_cast<juce::Component*>(&browseTargetBtn_),
                                static_cast<juce::Component*>(&targetModeBox_) })
        c->getProperties().set("classic", true);              // the DI and song section keeps its original look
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
    addAndMakeVisible(settingsRow_);

    presetBox_.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff242b38));
    presetBox_.setColour(juce::ComboBox::textColourId, kTextPrimary);
    presetBox_.setTextWhenNothingSelected("Load a preset");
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
    targetModeBox_.addItem("Song: auto detect", 1);
    targetModeBox_.addItem("Song: full mix (isolate the guitar)", 2);
    targetModeBox_.addItem("Song: isolated amp track", 3);
    targetModeBox_.setSelectedId(1, juce::dontSendNotification);
    targetModeBox_.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff242b38));
    targetModeBox_.setColour(juce::ComboBox::textColourId, kTextPrimary);

    engineModeBox_.addItem("Capture with Pro NAM + RoFormer", 1);
    engineModeBox_.addItem("Capture with the fast matcher (3 s)", 2);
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
    setupKnob(gateKnob_, gateLbl_, "AMP GATE", "gateDb", gateAtt_);
    gateKnob_.textFromValueFunction = [](double v) { return v <= -88.0 ? juce::String("OFF") : juce::String(v, 1) + " dB"; };
    gateKnob_.valueFromTextFunction = [](const juce::String& t) { return t.trim().startsWithIgnoreCase("off") ? -90.0 : t.getDoubleValue(); };
    gateKnob_.updateText();
    gateKnob_.setTooltip("Amp gate: listens to your clean DI and turns down the amp's finished sound. Fully left = off. The Smart Gate is on the Gate tab.");
    setupKnob(gainKnob_, gainLbl_, "GAIN", "gainScale", gainAtt_);
    setupKnob(tightKnob_, tightLbl_, "TIGHT", "tightOffset", tightAtt_);
    setupKnob(bassKnob_, bassLbl_, "BASS", "bassDb", bassAtt_);
    setupKnob(midKnob_, midLbl_, "MID", "midDb", midAtt_);
    setupKnob(trebleKnob_, trebleLbl_, "TREBLE", "trebleDb", trebleAtt_);
    setupKnob(presenceKnob_, presenceLbl_, "PRES", "presenceDb", presenceAtt_);
    setupKnob(outputKnob_, outputLbl_, "OUTPUT", "outputDb", outputAtt_);

    addAndMakeVisible(gateTab_);
    addAndMakeVisible(rigTab_);
    addAndMakeVisible(reverbTab_);
    addAndMakeVisible(capturesTab_);
    addAndMakeVisible(programBar_);
    addChildComponent(reverbPanel_);
    addChildComponent(capturesPanel_);
    capturesPanel_.onRetrain = [this](const juce::String& name) { processor_.startRetrain(name); };
    capturesPanel_.busyText = [this] {
        return processor_.isCapturing() ? juce::String(juce::roundToInt(processor_.getCaptureProgress() * 100.0f)) + " %  " + processor_.getCaptureStatus()
                                        : juce::String();
    };
    addAndMakeVisible(tuner_);
    rigLabel_.setFont(juce::FontOptions(11.5f, juce::Font::bold));
    rigLabel_.setColour(juce::Label::textColourId, kAccentCyan);
    rigLabel_.setJustificationType(juce::Justification::centredRight);
    rigLabel_.setInterceptsMouseClicks(true, false);
    addAndMakeVisible(rigLabel_);
    engineModeBox_.setTooltip("For the NEXT capture only (the loaded sound does not change). Pro NAM + RoFormer: separates the guitar, picks the closest of 41 real amps and matches the cabinet to the record (minutes). Fast: a built-in matcher, tone only (seconds).");
    targetModeBox_.setTooltip("For the NEXT capture only: what the song is. Auto detect, a full mix (the guitar is separated first) or an isolated amp track.");
    presetBox_.setTooltip("Play a saved capture: your own and the stock presets");
    loadPresetBtn_.setTooltip("Load a capture (.tubforge) or a .nam model");
    savePresetBtn_.setTooltip("Save this capture");
    addChildComponent(gatePanel_);
    gatePanel_.setOutName("AMP");
    rigTab_.setTooltip("The amp: capture, presets and knobs");
    gateTab_.setTooltip("Smart Gate: a 4-band noise gate on your DI, before the amp");
    capturesTab_.setTooltip("The amps the engine can pick from, your presets, and how to add your own captures");
    rigTab_.onClick = [this] { showTab(kRigTab); };
    gateTab_.onClick = [this] { showTab(kGateTab); };
    capturesTab_.onClick = [this] { showTab(kCapturesTab); };
    reverbTab_.setTooltip("Reverb: a room after the amp (off until you turn it on)");
    reverbTab_.onClick = [this] { showTab(kReverbTab); };
    showTab(static_cast<int>(processor_.apvts.state.getProperty("uiTab", static_cast<bool>(processor_.apvts.state.getProperty("uiGateTab", false)) ? 1 : 0)));

    // update check: once a day at most, while this window is open, and only when the player has not turned it off
    updatesBtn_.onClick = [this] {
        auto panel = std::make_unique<tubforge::updates::UpdatesPanel>(JucePlugin_VersionString, [this] { refreshUpdatesButton(); });
        juce::CallOutBox::launchAsynchronously(std::move(panel), updatesBtn_.getScreenBounds(), nullptr);
    };
    addAndMakeVisible(updatesBtn_);
    if (tubforge::updates::claimCheckIfDue())
        updateFetch_.startThread(juce::Thread::Priority::low);
    refreshUpdatesButton();

    timerCallback();
    startTimerHz(20);
}

void TubForgeMainView::refreshUpdatesButton()
{
    namespace up = tubforge::updates;
    const auto latest = up::availableVersion(JucePlugin_VersionString);
    const bool news = latest.isNotEmpty() && !up::isDismissed(latest);
    updatesBtn_.setButtonText(news ? "Update " + latest : "Check update");
    updatesBtn_.setColour(juce::TextButton::textColourOffId, news ? kAccentOrange : juce::Colour(0xffc9c9cf));
    updatesBtn_.setTooltip(news ? "TubeForge " + latest + " is available: click to see it (nothing is downloaded)"
                                : "Update check: once a day, can be turned off");
}

void TubForgeMainView::showTab(int tab)
{
    tab = juce::jlimit(0, 3, tab);
    const bool gate = tab != kRigTab;              // the Rig page is hidden
    gateShown_ = gate;
    processor_.apvts.state.setProperty("uiTab", tab, nullptr);          // reopens on the same tab
    for (auto* c : getChildren())
        if (c != &rigTab_ && c != &gateTab_ && c != &capturesTab_ && c != &reverbTab_ && c != &gatePanel_
            && c != &capturesPanel_ && c != &reverbPanel_ && c != &programBar_ && c != &updatesBtn_
            && c != &tuner_ && c != &tooltipWindow_ && c != &clearDiBtn_)
            c->setVisible(!gate);
    clearDiBtn_.setVisible(!gate && lastDiSec_ > 0.0 && !processor_.isRecordingDi());
    gatePanel_.setVisible(tab == kGateTab);
    capturesPanel_.setVisible(tab == kCapturesTab);
    reverbPanel_.setVisible(tab == kReverbTab);
    auto style = [](juce::TextButton& b, bool on) {                 // tabs light up (TubeLook.h)
        b.getProperties().set("tab", true);
        b.getProperties().set("tabOn", on);
        b.repaint();
    };
    style(rigTab_, tab == kRigTab);
    style(gateTab_, tab == kGateTab);
    style(capturesTab_, tab == kCapturesTab);
    style(reverbTab_, tab == kReverbTab);
    repaint();
}

TubForgeMainView::~TubForgeMainView()
{
    stopTimer();
    setLookAndFeel(nullptr);
}

void TubForgeMainView::setupKnob(
    juce::Slider& slider, juce::Label& label, const juce::String& name,
    const juce::String& paramId,
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>& att)
{
    slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 58, 18);
    slider.setColour(juce::Slider::rotarySliderFillColourId, kAccentOrange);
    slider.setColour(juce::Slider::rotarySliderOutlineColourId, kBorderCol);
    slider.setColour(juce::Slider::thumbColourId, kTextPrimary);
    slider.setColour(juce::Slider::textBoxTextColourId, tubforge::look::kAmber);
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

void TubForgeMainView::browseForFile(bool isDi)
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

void TubForgeMainView::refreshPresetList()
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

void TubForgeMainView::timerCallback()
{
    processor_.freeRetiredPreviews();
    bool refreshProfile = false;
    if (--presetRefreshCountdown_ <= 0)          // about once a second: pick up new captures and saved presets
    {
        presetRefreshCountdown_ = 20;
        refreshPresetList();
        refreshProfile = true;
        if (updateFetchWasRunning_ && !updateFetch_.isThreadRunning())
            refreshUpdatesButton();                  // the day's check has just finished
        updateFetchWasRunning_ = updateFetch_.isThreadRunning();
        programBar_.refresh();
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
    clearDiBtn_.setVisible(!gateShown_ && lastDiSec_ > 0.0 && !processor_.isRecordingDi());

    if (processor_.isDiRecordingFull())
        processor_.stopDiRecording();                       // the minute is used up: keep the recording
    if (processor_.isRecordingDi())
    {
        const int s = static_cast<int>(processor_.getRecordedDiSeconds()), mx = static_cast<int>(TubForgeAudioProcessor::kMaxDiRecordSec);
        recordDiBtn_.setButtonText("STOP " + juce::String(s / 60) + ":" + juce::String(s % 60).paddedLeft('0', 2)
                                   + " / " + juce::String(mx / 60) + ":" + juce::String(mx % 60).paddedLeft('0', 2));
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
    inMeter_.push(inMeterDb_, 10);                // the tubes fade slowly; the numbers hold the peak for half a second
    outMeter_.push(outMeterDb_, 10);

    // the graph and the rig line follow the loaded capture.  A capture holds the whole amp model, so it is copied
    // when the status line changes (a capture or preset was loaded) and once a second, not 20 times a second.
    if (statusText_ != lastProfileStatus_) { lastProfileStatus_ = statusText_; refreshProfile = true; }
    if (refreshProfile)
    {
        auto prof = processor_.getActiveProfileCopy();
        spectrumDisplay_.setProfile(prof);
        juce::String shortText;
        const auto dot = juce::String::fromUTF8("   \xc2\xb7   ");
        auto cabName = juce::String(prof.cabModelName).replace("Matched Cab + Articulation", "Matched cab");
        if (prof.useOfficialNam && prof.officialNam.valid)
        {
            shortText = "AMP  " + juce::String(prof.officialNam.modelName) + dot + "CAB  " + cabName;
            rigBannerText_ = "Amp: " + juce::String(prof.officialNam.modelName) + "\nCab: " + juce::String(prof.cabModelName);
            if (!prof.auditTop3.empty())
                rigBannerText_ += "\nTop audited: " + juce::String(prof.auditTop3);
        }
        else if (prof.valid)
        {
            shortText = "AMP  " + juce::String(prof.name) + dot + "CAB  " + cabName;
            rigBannerText_ = "Amp: " + juce::String(prof.name) + "\nCab: " + juce::String(prof.cabModelName);
        }
        else
        {
            shortText = "AMP  Default high-gain";
            rigBannerText_ = "No capture loaded: load your DI and the song, then CAPTURE TONE.";
        }
        if (shortText != rigLabel_.getText())
        {
            rigLabel_.setText(shortText, juce::dontSendNotification);
            rigLabel_.setTooltip(rigBannerText_);
            resized();
        }
    }
    repaint(0, 0, getWidth(), 54);              // meters
    repaint(16, 300 + kBodyY, getWidth() - 32, 30);      // status line
}

void TubForgeMainView::paint(juce::Graphics& g)
{
    g.fillAll(kBgDark);

    // Header bar
    auto header = getLocalBounds().removeFromTop(kHeaderH);
    g.setGradientFill(juce::ColourGradient(juce::Colour(0xff1a1a1d), 0.0f, 0.0f, juce::Colour(0xff111113), 0.0f,
                                           static_cast<float>(kHeaderH), false));
    g.fillRect(header);
    g.setColour(kBorderCol);
    g.drawHorizontalLine(kHeaderH - 1, 0.0f, static_cast<float>(getWidth()));
    g.setColour(kBorderCol.withAlpha(0.5f));
    g.drawHorizontalLine(54, 16.0f, static_cast<float>(getWidth() - 16));      // the program row and the tabs below

    g.setColour(kAccentOrange);
    g.setFont(juce::FontOptions(20.0f, juce::Font::bold));
    if (logo_ != nullptr)
        logo_->drawWithin(g, { 10.0f, 6.0f, 42.0f, 42.0f }, juce::RectanglePlacement::centred, 1.0f);
    g.drawText("TUBEFORGE", 56, 8, 190, 26, juce::Justification::left);


    // which build this is, and the sample rate it is running at
   #ifndef JucePlugin_VersionString
    #define JucePlugin_VersionString "bench"
   #endif
    g.setColour(kTextMuted);
    g.setFont(juce::FontOptions(11.0f));
    g.drawText(juce::String("v") + JucePlugin_VersionString + juce::String::fromUTF8("  \xc2\xb7  ")
                   + juce::String(processor_.getSampleRate() / 1000.0, 1) + " kHz",
               56, 32, 200, 16, juce::Justification::left);

    // IN above OUT in a frame right of the tuner: a tube that glows with the level, and the peak in dB.  The program
    // of its own shows them beside its STANDBY switch instead (StandaloneApp.cpp), and the tuner takes this place.
    if (!isStandalone())
    {
        const juce::Rectangle<float> unit { static_cast<float>(meterX()), 5.0f, 150.0f, 44.0f };
        tubforge::look::drawWell(g, unit);
        auto rows = unit.reduced(9.0f, 3.0f);
        tubforge::look::drawMeterRow(g, rows.removeFromTop(rows.getHeight() * 0.5f), "IN", inMeter_);
        tubforge::look::drawMeterRow(g, rows, "OUT", outMeter_);
    }

    if (gateShown_) return;                  // the Gate tab paints itself

    // Status & progress bar
    auto statusRect = juce::Rectangle<int>(16, 302 + kBodyY, getWidth() - 32, 26);
    g.setColour(kPanelBg);
    g.fillRoundedRectangle(statusRect.toFloat(), 5.0f);
    if (captureProgress_ > 0.01f && captureProgress_ < 0.999f)
    {
        g.setColour(kAccentOrange.withAlpha(0.38f));
        g.fillRoundedRectangle(statusRect.toFloat().withWidth(statusRect.getWidth() * captureProgress_), 5.0f);
    }
    g.setColour(kTextPrimary);
    g.setFont(juce::FontOptions(12.0f));
    g.drawText(statusText_, statusRect.reduced(10, 0).withRight(rigLabel_.getX() - 12), juce::Justification::centredLeft, true);

    // the capture controls (left) and the presets (right) are two things: a thin divider between them
    g.setColour(kBorderCol);
    g.fillRect(477, 264 + kBodyY, 1, 28);

    // Amp section panel background
    auto ampPanel = juce::Rectangle<int>(16, 526 + kBodyY, getWidth() - 32, 150);
    g.setGradientFill(juce::ColourGradient(juce::Colour(0xff1c1c1f), 0.0f, static_cast<float>(ampPanel.getY()),
                                           juce::Colour(0xff121214), 0.0f, static_cast<float>(ampPanel.getBottom()), false));
    g.fillRoundedRectangle(ampPanel.toFloat(), 6.0f);
    g.setColour(juce::Colour(0xff2c2c31));
    g.drawRoundedRectangle(ampPanel.toFloat(), 6.0f, 1.0f);
    for (auto pt : { ampPanel.getTopLeft().translated(8, 8), ampPanel.getTopRight().translated(-8, 8),
                     ampPanel.getBottomLeft().translated(8, -8), ampPanel.getBottomRight().translated(-8, -8) })
    {                                                         // the faceplate's screws
        g.setColour(juce::Colour(0xff3a3a40));
        g.fillEllipse(static_cast<float>(pt.x) - 3.0f, static_cast<float>(pt.y) - 3.0f, 6.0f, 6.0f);
        g.setColour(juce::Colour(0xff151517));
        g.drawLine(static_cast<float>(pt.x) - 2.0f, static_cast<float>(pt.y) + 2.0f, static_cast<float>(pt.x) + 2.0f, static_cast<float>(pt.y) - 2.0f, 1.0f);
    }
}

void TubForgeMainView::resized()
{
    // Header buttons
    tuner_.setBounds(290, 5, (isStandalone() ? getWidth() - 16 : meterX() - 8) - 290, 44);   // the program has its meters beside STANDBY
    updatesBtn_.setBounds(186, 17, 96, 20);                   // right of the name, small
    // second row: the program at the left, the tabs at the right in the order of the signal
    programBar_.setBounds(18, 60, 420, 26);
    {
        int x = getWidth() - 16;
        for (auto [b, w] : { std::pair<juce::TextButton*, int> { &capturesTab_, 88 }, { &reverbTab_, 76 }, { &rigTab_, 60 }, { &gateTab_, 64 } })
        {
            x -= w;
            b->setBounds(x, 59, w, 28);
            x -= 6;
        }
    }
    for (auto* panel : { static_cast<juce::Component*>(&capturesPanel_), static_cast<juce::Component*>(&gatePanel_),
                         static_cast<juce::Component*>(&reverbPanel_) })
        panel->setBounds(0, kHeaderH, getWidth(), getHeight() - kHeaderH);

    // Drop zones row; the play buttons (and the DI's remove button) sit at the right end of each zone
    const int halfW = (getWidth() - 48) / 2;
    diDropZone_.setBounds(16, 64 + kBodyY, halfW, 74);
    targetDropZone_.setBounds(32 + halfW, 64 + kBodyY, halfW, 74);
    diPlayBtn_.setBounds(diDropZone_.getRight() - 12 - 32, diDropZone_.getY() + 21, 32, 32);
    clearDiBtn_.setBounds(diPlayBtn_.getX() - 8 - 28, diDropZone_.getY() + 23, 28, 28);
    songPlayBtn_.setBounds(targetDropZone_.getRight() - 12 - 32, targetDropZone_.getY() + 21, 32, 32);

    // Row 1 under drop zones: file browsing & live DI rec
    browseDiBtn_.setBounds(16, 144 + kBodyY, 110, 28);
    recordDiBtn_.setBounds(132, 144 + kBodyY, 130, 28);
    browseTargetBtn_.setBounds(32 + halfW, 144 + kBodyY, 130, 28);
    targetModeBox_.setBounds(168 + halfW, 144 + kBodyY, halfW - 136, 28);

    // the whole song, with the part that is captured
    songStrip_.setBounds(16, 180 + kBodyY, getWidth() - 32, 74);

    // Row 2: Capture Engine selector + big CAPTURE TONE button + presets
    engineModeBox_.setBounds(16, 262 + kBodyY, 250, 32);
    captureBtn_.setBounds(274, 262 + kBodyY, 200, 32);
    presetBox_.setBounds(482, 262 + kBodyY, 250, 32);
    loadPresetBtn_.setBounds(740, 262 + kBodyY, 58, 32);
    savePresetBtn_.setBounds(806, 262 + kBodyY, 58, 32);

    // status line: the status at the left, the amp and cab at the right
    {
        const int w = juce::jlimit(120, 470, juce::roundToInt(juce::GlyphArrangement::getStringWidth(
                          juce::Font(juce::FontOptions(11.5f, juce::Font::bold)), rigLabel_.getText())) + 16);
        rigLabel_.setBounds(getWidth() - 16 - w - 4, 302 + kBodyY, w, 26);
    }

    // Spectrum display
    spectrumDisplay_.setBounds(16, 336 + kBodyY, getWidth() - 32, 182);

    // 9 Amp Knobs + Cab IR controls
    const int top = 526 + kBodyY;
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
    settingsRow_.setBounds(24, top + 116, 430, 26);
    loadCabBtn_.setBounds(getWidth() - 122, top + 116, 98, 26);
}
