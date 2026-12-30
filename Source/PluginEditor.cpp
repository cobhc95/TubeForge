#include "PluginEditor.h"
#include <BinaryData.h>
#include <algorithm>
#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
 #include <shellapi.h>
 #undef Rectangle
 #undef DrawText
#endif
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
constexpr int kHeaderH = 54;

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

    if (!profile_.valid || profile_.matchScorePercent<=0)
    {
        g.setColour(kTextMuted);
        g.setFont(juce::FontOptions(13.0f));
        g.drawText("Match a song to compare it with your rig.",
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
    g.drawText("Saved capture", static_cast<int>(plot.getX() + 46), static_cast<int>(r.getY() + 5), 120, 14, juce::Justification::left);
    g.setColour(kTextPrimary);
    g.setFont(juce::FontOptions(20.0f, juce::Font::bold));
    g.drawText(juce::String(profile_.matchScorePercent, 1) + "%", static_cast<int>(r.getRight() - 112), static_cast<int>(r.getY() + 6), 100, 22,
               juce::Justification::right);
    g.setColour(kTextMuted);
    g.setFont(juce::FontOptions(10.0f, juce::Font::bold));
    const juce::String rating=profile_.voiceCount ? (profile_.matchedNotes>0 ? "NOTES + SECTIONS" : "SECTIONS ONLY") : "SPECTRUM";
    g.drawText(rating, static_cast<int>(r.getRight() - 112), static_cast<int>(r.getY() + 28), 100, 12, juce::Justification::right);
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
    viewH_ = view_.desiredViewHeight();
    getProperties().set("designH", viewH_);
    addAndMakeVisible(view_);
    view_.setBounds(0, 0, kViewW, viewH_);
    view_.onViewHeightChanged = [this](int newH) { updateViewHeight(newH); };
    // 60 % to 400 % of the designed size, always in its proportions; supports high-DPI and maximised windows
    setResizable(true, true);
    setResizeLimits(kViewW * 6 / 10, viewH_ * 6 / 10, kViewW * 4, viewH_ * 4);
    if (auto* c = getConstrainer()) c->setFixedAspectRatio(static_cast<double>(kViewW) / viewH_);
    const double scale = juce::jlimit(0.6, 2.0, static_cast<double>(processor_.apvts.state.getProperty("uiScale", 1.0)));
    setSize(juce::roundToInt(kViewW * scale), juce::roundToInt(viewH_ * scale));
}

void TubForgeAudioProcessorEditor::updateViewHeight(int newH)
{
    if (newH == viewH_) return;
    const double scale = juce::jlimit(0.6, 4.0, static_cast<double>(getWidth()) / static_cast<double>(kViewW));
    viewH_ = newH;
    getProperties().set("designH", viewH_);
    view_.setBounds(0, 0, kViewW, viewH_);
    setResizeLimits(kViewW * 6 / 10, viewH_ * 6 / 10, kViewW * 4, viewH_ * 4);
    if (auto* c = getConstrainer()) c->setFixedAspectRatio(static_cast<double>(kViewW) / viewH_);
    setSize(juce::roundToInt(kViewW * scale), juce::roundToInt(viewH_ * scale));
}

void TubForgeAudioProcessorEditor::paint(juce::Graphics& g)
{
    g.fillAll(kBgDark);
}

void TubForgeAudioProcessorEditor::resized()
{
    const float sx = static_cast<float>(getWidth()) / static_cast<float>(kViewW);
    const float sy = static_cast<float>(getHeight()) / static_cast<float>(viewH_);
    const float scale = juce::jmax(0.55f, juce::jmin(sx, sy));
    const float tx = (static_cast<float>(getWidth()) - static_cast<float>(kViewW) * scale) * 0.5f;
    const float ty = (static_cast<float>(getHeight()) - static_cast<float>(viewH_) * scale) * 0.5f;
    view_.setTransform(juce::AffineTransform::scale(scale).translated(tx, ty));
    if (scale <= 2.0f)
        processor_.apvts.state.setProperty("uiScale", scale, nullptr);      // reopens at the same size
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
    setWantsKeyboardFocus(true);
    addChildComponent(pasteSong_);
    pasteSong_.setTooltip("Paste a copied audio file or its full path (Ctrl+V)");
    pasteSong_.onClick=[this,loadSong] {
        juce::String path;
       #if JUCE_WINDOWS
        if (IsClipboardFormatAvailable(CF_HDROP) && OpenClipboard(nullptr))
        {
            if (auto files=static_cast<HDROP>(GetClipboardData(CF_HDROP)))
            {
                wchar_t file[32768]{};
                if (DragQueryFileW(files,0,file,32768)) path=juce::String(file);
            }
            CloseClipboard();
        }
       #endif
        if(path.isEmpty()) path=juce::SystemClipboard::getTextFromClipboard().trim().unquoted();
        if (juce::File::isAbsolutePath(path) && isAudioFile(path) && juce::File(path).existsAsFile())
            loadSong(juce::File(path));
        else
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::InfoIcon,"Paste song",
                "Copy an audio file or its full local path, then press Paste.");
    };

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
    styleBtn(presetHotkeyBtn_, juce::Colour(0xff242b38));
    styleBtn(captureSaveLevelBtn_, juce::Colour(0xff242b38));
    styleBtn(importGear_, juce::Colour(0xff242b38));

    addAndMakeVisible(browseDiBtn_);
    addAndMakeVisible(recordDiBtn_);
    addAndMakeVisible(browseTargetBtn_);
    addAndMakeVisible(presetBox_);
    addAndMakeVisible(presetHotkeyBtn_);
    addAndMakeVisible(voiceBox_);
    voiceBox_.addItem("Average",1);
    voiceBox_.addItem("Left",2);
    voiceBox_.addItem("Right",3);
    voiceBox_.setTextWhenNothingSelected("Single");
    voiceBox_.setTooltip("Select a guitar tone from the recording (Average, Left, or Right). Recalls its amp, cabinet and EQ.");
    voiceBox_.onChange=[this]{
        if(processor_.selectMatchVoice(voiceBox_.getSelectedId()-1)) {
            spectrumDisplay_.setProfile(processor_.getActiveProfileCopy(activeChannel()));
            spectrumDisplay_.repaint();
        }
    };
    addAndMakeVisible(stereoBtn_);
    stereoBtn_.setTooltip("Switch between Mono (default single rig) and Stereo (parallel Left and Right rigs).");
    stereoBtn_.onClick=[this]{
        const bool next = !processor_.isStereoMode();
        processor_.setStereoMode(next);
        if (!next && editChannel_ != 0) bindChannelControls(0);
        stereoShown_ = next;
        if (onViewHeightChanged) onViewHeightChanged(desiredViewHeight());
        auto prof = processor_.getActiveProfileCopy(activeChannel());
        spectrumDisplay_.setProfile(prof);
        spectrumDisplay_.repaint();
        refreshRig();
        resized();
    };
    addAndMakeVisible(captureBtn_);
    addChildComponent(captureMatchLevel_);
    addChildComponent(captureSaveLevelBtn_);
    addAndMakeVisible(savePresetBtn_);
    addAndMakeVisible(loadPresetBtn_);
    addAndMakeVisible(levelMatchToggle_);
    addAndMakeVisible(importGear_);
    addAndMakeVisible(cabToggle_);
    addAndMakeVisible(limiterToggle_);
    addAndMakeVisible(settingsRow_);

    captureMatchLevel_.setToggleState(true, juce::dontSendNotification);
    captureMatchLevel_.setColour(juce::ToggleButton::textColourId, kTextPrimary);
    captureMatchLevel_.setColour(juce::ToggleButton::tickColourId, kAccentOrange);
    captureMatchLevel_.setTooltip("When checked, the captured preset is saved already matched to the stock presets' loudness.");
    captureSaveLevelBtn_.setTooltip("Match the currently loaded preset to the stock output level and overwrite it on disk (for personal presets).");
    captureSaveLevelBtn_.onClick = [this] { bakeCurrentPresetLevel(); };

    levelMatchToggle_.setColour(juce::ToggleButton::textColourId, kTextPrimary);
    levelMatchToggle_.setColour(juce::ToggleButton::tickColourId, kAccentOrange);
    levelMatchToggle_.setTooltip("Automatically matches the output volume of all presets (stock and personal) so they sound roughly the same loudness when switching. Manual Output / OUT volume controls still work normally.");
    levelMatchAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
        processor_.apvts, "levelMatch", levelMatchToggle_);
    levelMatchToggle_.onClick = [this] {
        const bool on = levelMatchToggle_.getToggleState();
        const float offDb = processor_.getLevelMatchOffsetDb();
        if (on)
            gearNotice_ = std::abs(offDb) >= 0.2f
                ? ("Match level ON (" + juce::String(offDb >= 0 ? "+" : "") + juce::String(offDb, 1) + " dB trim on this preset)")
                : "Match level ON (this preset already matches stock level)";
        else
            gearNotice_ = "Match level OFF (raw preset level)";
        noticeTicks_ = 90;
        repaint();
    };

    presetHotkeyBtn_.setTooltip("Assign a keyboard shortcut to the current preset (stock or personal). Alt+Left / Alt+Right steps through presets.");
    presetHotkeyBtn_.onClick = [this] {
        const auto key = processor_.getCurrentPresetName();
        if (key.isEmpty())
        {
            gearNotice_ = "Select or save a preset first to assign a hotkey.";
            noticeTicks_ = 90;
            repaint();
            return;
        }
        auto name = key.startsWith("stock:") ? key.substring(6) : key;
        if (name.containsChar('/')) name = name.fromLastOccurrenceOf("/", false, false);
        bindHotkeyForPreset(key, name);
    };

    presetBox_.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff242b38));
    presetBox_.setColour(juce::ComboBox::textColourId, kTextPrimary);
    presetBox_.setTextWhenNothingSelected("Load a preset");
    presetBox_.setTextWhenNoChoicesAvailable("No presets yet - capture a song");
    presetBox_.onChange = [this]() {
        const int idx = presetBox_.getSelectedId()-1;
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

    engineModeBox_.addItem("Pro NAM + guitar isolation", 1);
    engineModeBox_.addItem("Capture with the fast matcher (3 s)", 2);
    engineModeBox_.setSelectedId(1, juce::dontSendNotification);
    engineModeBox_.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff242b38));
    engineModeBox_.setColour(juce::ComboBox::textColourId, kAccentCyan);

    captureBtn_.onClick = [this]() {
        const int id = targetModeBox_.getSelectedId();
        auto mode = tubforge::TargetMode::Auto;
        if (id == 2) mode = tubforge::TargetMode::FullMix;
        else if (id == 3) mode = tubforge::TargetMode::IsolatedAmp;
        processor_.startCapture(mode, engineModeBox_.getSelectedId() == 2, captureMatchLevel_.getToggleState());
    };

    addChildComponent(origin_);
    addChildComponent(folder_);
    addChildComponent(gearSearch_);
    addChildComponent(openGear_);
    addChildComponent(syncGear_);
    addChildComponent(emptyGear_);
    emptyGear_.setJustificationType(juce::Justification::centred);
    emptyGear_.setText("No results. Change the filters or import files.",juce::dontSendNotification);
    origin_.addItemList({"All","Stock","Yours"},1);
    origin_.setSelectedId(1,juce::dontSendNotification);
    gearSearch_.setTextToShowWhenEmpty("Search",kTextMuted);
    gearSearch_.setColour(juce::TextEditor::backgroundColourId,juce::Colour(0xff101014));
    gearSearch_.setColour(juce::TextEditor::textColourId,kTextPrimary);
    gearSearch_.setColour(juce::TextEditor::focusedOutlineColourId,kAccentOrange);
    gearSearch_.onTextChange=[this]{ filterGear(); };
    folder_.onChange=[this]{
        if(folder_.getSelectedId()>1) origin_.setSelectedId(3,juce::dontSendNotification);
        filterGear();
    };
    origin_.onChange=[this]{
        folder_.setSelectedId(1,juce::dontSendNotification);
        filterGear();
    };
    openGear_.onClick=[this]{
        (block_==RigCard::Cabinet?processor_.getUserCabinetsDirectory():processor_.getUserAmpsDirectory()).getParentDirectory().startAsProcess();
    };
    syncGear_.onClick=[this]{ updateGear(false); };
    importGear_.setTooltip("Copy one or more files to your library. You can also drop files on the pedal or its browser.");
    importGear_.onClick=[this]{
        const bool cab=block_==RigCard::Cabinet;
        fileChooser_=std::make_unique<juce::FileChooser>(cab?"Import cabinet IRs":"Import amp captures",
            juce::File::getSpecialLocation(juce::File::userDocumentsDirectory),cab?"*.wav":"*.nam");
        using F=juce::FileBrowserComponent;
        fileChooser_->launchAsync(F::openMode|F::canSelectFiles|F::canSelectMultipleItems,
            [this,cab](const juce::FileChooser& fc){addGear(fc.getResults(),cab);});
    };
    for(int i=0;i<4;++i)
    {
        auto& button=matchGear_[i];
        addChildComponent(button);
        button.setButtonText("Include in matching");
        button.setTooltip("Use this file in future song matches if compatible. You can still play it manually when unchecked.");
        button.onClick=[this,i]{
            const auto index=size_t(page_*4+i);
            if(index>=visibleGear_.size()) return;
            auto& e=visibleGear_[index];
            if(e.from!="Yours") return;
            const auto enabled=matchGear_[i].getToggleState();
            if(!processor_.includeInMatching(e.file,enabled)){
                gearNotice_="Could not save matching preference. Check folder access.";
                noticeTicks_=90;
                matchGear_[i].setToggleState(!enabled,juce::dontSendNotification);
            }
        };
    }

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
                {
                    for (const auto& e : processor_.listPresets(false))
                        if (e.file==f) { processor_.loadPresetByName(e.presetKey); return; }
                    if(f.hasFileExtension("nam")) addGear({f},false);
                    else processor_.loadProfileFromFile(f);
                }
            });
    };

    cabToggle_.setColour(juce::ToggleButton::textColourId, kTextPrimary);
    cabToggle_.setColour(juce::ToggleButton::tickColourId, kAccentOrange);
    cabAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
        processor_.apvts, "cabEnabled", cabToggle_);
    limiterToggle_.setColour(juce::ToggleButton::textColourId, kTextPrimary);
    limiterToggle_.setColour(juce::ToggleButton::tickColourId, kAccentOrange);
    limiterToggle_.setTooltip("A transparent limiter on the output with no delay: nothing leaves the rig above -0.3 dBFS, so a hot amp "
                              "cannot clip. Notes under that are not touched.");
    limiterAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
        processor_.apvts, "limiter", limiterToggle_);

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

    addAndMakeVisible(programBar_);
    addChildComponent(reverbPanel_);
    addChildComponent(capturesPanel_);
    capturesPanel_.onRetrain = [this](const juce::String& name) { processor_.startRetrain(name); };
    capturesPanel_.onSetHotkey = [this](const juce::String& key, const juce::String& name) { bindHotkeyForPreset(key, name); };
    capturesPanel_.hotkeyBadge = [this](const juce::String& key) { return tubforge::PresetHotkeys::formatBadge(hotkeys_.getForPreset(key)); };
    capturesPanel_.onLoad = [this](const juce::String& key) {
        if(processor_.loadPresetByName(key)) showTab(kRigTab);
    };
    capturesPanel_.onPlayAmp = [this](const juce::File& f, const juce::String& name) { processor_.playAmpUnmatched(f, name); };
    capturesPanel_.onTrainAmp = [this](const juce::File& f, const juce::String& name) { processor_.startTrainAmp(f, name); };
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
    engineModeBox_.setTooltip("Pro searches the amp and cabinet library. Fast uses the legacy local matcher.");
    targetModeBox_.setTooltip("For the NEXT capture only: what the song is. Auto detect, a full mix (the guitar is separated first) or an isolated amp track.");
    presetBox_.setTooltip("Play a saved capture: your own and the stock presets");
    loadPresetBtn_.setTooltip("Load a capture (.tubforge) or a .nam model");
    savePresetBtn_.setTooltip("Save this capture");
    addChildComponent(gatePanel_);
    gatePanel_.useBoardBypass();
    gatePanel_.setOutName("AMP");

    for (size_t i=0;i<blocks_.size();++i)
    {
        addAndMakeVisible(blocks_[i]);
        auto& light=blocks_[i].power;
        blocks_[i].addAndMakeVisible(light);
        light.onClick=[this,i]{
            constexpr const char* ids[]{"sgOn","driveOn","ampOn","cabEnabled","eqOn","rvOn","limOn"};
            const auto id=ids[i];
            if(i==RigCard::Drive && value("rigDrive")==0)
            {
                setParam("rigDrive",float(lastDrive_));
                setParam(id,1);
            }
            else setParam(id,value(id)>.5f?0.f:1.f);
            refreshRig();
        };
        blocks_[i].onClick=[this,i]{ selectBlock(int(i), 0); };
    }
    for (size_t i=0;i<blocksR_.size();++i)
    {
        addChildComponent(blocksR_[i]);
        auto& light=blocksR_[i].power;
        blocksR_[i].addAndMakeVisible(light);
        light.onClick=[this,i]{
            constexpr const char* idsR[]{"sgOn","r_driveOn","r_ampOn","r_cabEnabled","r_eqOn","rvOn","limOn"};
            const auto id=idsR[i];
            if(i==RigCard::Drive && value("r_rigDrive")==0)
            {
                setParam("r_rigDrive",float(lastDriveR_));
                setParam(id,1);
            }
            else setParam(id,value(id)>.5f?0.f:1.f);
            refreshRig();
        };
        blocksR_[i].onClick=[this,i]{ selectBlock(int(i), 1); };
    }
    for (size_t i=0;i<models_.size();++i)
    {
        addAndMakeVisible(models_[i]);
        models_[i].onClick=[this,i]{ chooseModel(int(i)); };
    }
    const char* names[]{"Drive","Tone","Level","Low cut Hz","High cut Hz","Level dB",
                        "100 Hz","250 Hz","800 Hz","2 kHz","5 kHz","8 kHz","Input dB","Ceiling dB","Release ms"};
    for(int i=0;i<15;++i)
        setupKnob(fxKnobs_[i],fxLabels_[i],names[i],tubforge::RigEffects::ids[i<6?i+1:i+2],fxAtt_[i]);
    addChildComponent(eq32View_);
    eq32View_.onChange = [this] { refreshRig(); };
    addChildComponent(eqFlatBtn_);
    eqFlatBtn_.setTooltip("Flatten all 32 Match EQ bands to 0.0 dB for the selected channel.");
    eqFlatBtn_.onClick = [this] {
        const int ch = activeChannel();
        const auto* ids32 = (ch == 1) ? tubforge::RigEffects::eq32IdsR : tubforge::RigEffects::eq32Ids;
        const auto* ids6  = (ch == 1) ? tubforge::RigEffects::idsR : tubforge::RigEffects::ids;
        for (int i = 0; i < 32; ++i) setParam(ids32[i], 0.0f);
        for (int i = 0; i < 6; ++i)  setParam(ids6[i + 8], 0.0f);
        eq32View_.repaint();
        refreshRig();
    };
    for (auto* b:{&match_,&prev_,&next_,&add_,&remove_,&swap_,&train_,&library_}) addAndMakeVisible(b);
    for (auto* l:{&section_,&pageLabel_}) { addAndMakeVisible(l); l->setColour(juce::Label::textColourId,kAccentOrange); }
    match_.setColour(juce::TextButton::buttonColourId,kAccentOrange);
    match_.setColour(juce::TextButton::textColourOffId,juce::Colours::black);
    match_.onClick=[this]{ matching_=!matching_; resized(); };
    addChildComponent(rematch_);
    addChildComponent(driveNote_);
    driveNote_.setColour(juce::Label::textColourId,kTextMuted);
    rematch_.setTooltip("Use the saved DI and song to find an amp-only capture and an optional editable drive. Saves a new preset and may change the amp and cab.");
    rematch_.onClick=[this]{
        auto preset=processor_.getCurrentPresetName();
        if(preset.isNotEmpty()) processor_.startRetrain(preset);
    };
    library_.onClick=[this]{ showTab(libraryOpen_?kRigTab:kCapturesTab); };
    prev_.onClick=[this]{ --page_; refreshRig(); };
    next_.onClick=[this]{ ++page_; refreshRig(); };
    add_.setTooltip("Add a stereo limiter after reverb");
    add_.onClick=[this]{ setParam("limOn",1); setParam("limBefore",0); setParam("limiter",1); selectBlock(RigCard::Limiter); };
    remove_.onClick=[this]{ setParam("limiter",0); selectBlock(RigCard::Amp); };
    swap_.onClick=[this]{ setParam("limBefore",before_?0.f:1.f); refreshRig(); };
    train_.onClick=[this]{
        const int ch = activeChannel();
        const auto& curAmp = (ch == 1) ? ampNameR_ : ampName_;
        for (auto& a:amps_) if(a.name==curAmp && a.usable){ processor_.startTrainAmp(a.file,a.name,ch); break; }
    };
    auto setupHeaderKnob = [&](juce::Slider& knob, juce::Label& lbl, const char* title, const char* tip) {
        addAndMakeVisible(knob);
        knob.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        knob.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 58, 13);
        knob.setColour(juce::Slider::rotarySliderFillColourId, kAccentOrange);
        knob.setColour(juce::Slider::rotarySliderOutlineColourId, kBorderCol);
        knob.setColour(juce::Slider::thumbColourId, kTextPrimary);
        knob.setColour(juce::Slider::textBoxTextColourId, tubforge::look::kAmber);
        knob.setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        knob.setTextValueSuffix(" dB");
        knob.setDoubleClickReturnValue(true, 0.0);
        knob.setTooltip(tip);
        addAndMakeVisible(lbl);
        lbl.setText(title, juce::dontSendNotification);
        lbl.setJustificationType(juce::Justification::centred);
        lbl.setFont(juce::FontOptions(10.0f, juce::Font::bold));
        lbl.setColour(juce::Label::textColourId, kTextMuted);
    };
    setupHeaderKnob(masterIn_, masterInLbl_, "IN",
                    "Master input trim: the very first stage entering TubeForge (before Match Input, Gate, Drive and Amp). Double-click for 0 dB.");
    setupHeaderKnob(masterOut_, masterOutLbl_, "OUT",
                    "Master output trim: the very last stage leaving TubeForge (after Reverb and Limiter). Double-click for 0 dB.");
    using TrimAttachment=juce::AudioProcessorValueTreeState::SliderAttachment;
    masterInAtt_=std::make_unique<TrimAttachment>(processor_.apvts,"masterIn",masterIn_);
    masterOutAtt_=std::make_unique<TrimAttachment>(processor_.apvts,"masterOut",masterOut_);
    addAndMakeVisible(inputMatch_);
    addAndMakeVisible(calibrate_);
    addAndMakeVisible(resetTrim_);
    addAndMakeVisible(calibrationInfo_);
    addAndMakeVisible(inputTarget_);
    for(int db=3;db<=18;++db) inputTarget_.addItem("Target -"+juce::String(db)+" dBFS",db);
    inputTarget_.setTooltip("Estimated hard-strum peak, not a guitar limit. Pick a less negative target for less attenuation.");
    inputTarget_.onChange=[this]{
        auto& m=processor_.inputMatch;
        m.reference.store(-float(inputTarget_.getSelectedId()));
        if(m.enabled.load()) m.apply();
        calibrationError_=0;
    };
    calibrationInfo_.setColour(juce::Label::textColourId,kTextPrimary);
    calibrationInfo_.setFont(juce::FontOptions(13.f));
    inputMatch_.setTooltip("Use your hard-strum measurement for this rig. Editing locks the current trim. Reset removes it.");
    calibrate_.setTooltip("Play several hard chords for five seconds. Reduces half the excess above target, up to 6 dB. Never boosts.");
    resetTrim_.setTooltip("Remove the current pre-drive trim. Your last measurement stays available for other stock presets.");
    resetTrim_.onClick=[this]{ processor_.inputMatch.reset(); calibrationError_=0; };
    inputMatch_.onClick=[this]{
        auto& m=processor_.inputMatch;
        calibrationError_=0;
        if(inputMatch_.getToggleState()) m.apply(); else m.reset();
    };
    calibrate_.onClick=[this]{
        auto& m=processor_.inputMatch;
        calibrationError_=0;
        if(m.request.load()) m.cancel(); else m.start();
    };
    train_.setTooltip("Record or browse a dry guitar take. Train the selected amp through this cabinet without loading a song.");
    showTab(int(processor_.apvts.state.getProperty("uiTab",0)));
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

void TubForgeMainView::parentHierarchyChanged()
{
    auto* top = getTopLevelComponent();
    if (top == hotkeyHost_.getComponent()) return;
    if (auto* prev = hotkeyHost_.getComponent())
        prev->removeKeyListener(this);
    hotkeyHost_ = top;
    if (top != nullptr)
        top->addKeyListener(this);
}

void TubForgeMainView::bakeCurrentPresetLevel()
{
    juce::String msg;
    processor_.applyMatchedLevelToCurrentPreset(msg);
    gearNotice_ = msg;
    noticeTicks_ = 120;
    repaint();
}

void TubForgeMainView::bindHotkeyForPreset(const juce::String& presetKey, const juce::String& displayName)
{
    const auto current = hotkeys_.getForPreset(presetKey);
    juce::Component::SafePointer<TubForgeMainView> safe(this);
    tubforge::PresetHotkeys::launchBindDialog(this, displayName, current,
        [safe, presetKey, displayName](bool accepted, const juce::String& newDesc) {
            if (!accepted || safe == nullptr) return;
            const auto replaced = safe->hotkeys_.setForPreset(presetKey, newDesc);
            if (newDesc.isEmpty())
                safe->gearNotice_ = "Cleared hotkey for " + displayName + ".";
            else
            {
                const auto badge = tubforge::PresetHotkeys::formatBadge(newDesc);
                safe->gearNotice_ = "Hotkey [" + badge + "] assigned to " + displayName
                                  + (replaced.isNotEmpty() ? " (moved from previous preset)." : ".");
            }
            safe->noticeTicks_ = 120;
            safe->presetNames_.clear(); // force combo item badges to rebuild
            safe->refreshPresetList();
            if (safe->capturesPanel_.isVisible()) safe->capturesPanel_.refresh();
            safe->repaint();
        });
}

bool TubForgeMainView::handleGlobalHotkey(const juce::KeyPress& key)
{
    if (juce::ModalComponentManager::getInstance()->getNumModalComponents() > 0)
        return false;
    if (dynamic_cast<juce::TextEditor*>(juce::Component::getCurrentlyFocusedComponent()) != nullptr)
        return false;

    if (matching_ && key == juce::KeyPress('v', juce::ModifierKeys::commandModifier, 0))
    {
        pasteSong_.triggerClick();
        return true;
    }

    const auto targetKey = hotkeys_.findPresetForKey(key);
    if (targetKey.isNotEmpty())
    {
        if (processor_.loadPresetByName(targetKey))
        {
            const auto badge = tubforge::PresetHotkeys::formatBadge(hotkeys_.getForPreset(targetKey));
            auto label = targetKey.startsWith("stock:") ? targetKey.substring(6) : targetKey;
            if (label.containsChar('/')) label = label.fromLastOccurrenceOf("/", false, false);
            gearNotice_ = "Hotkey [" + badge + "] -> " + label;
            noticeTicks_ = 80;
            refreshPresetList();
            repaint();
            return true;
        }
    }

    if (hotkeys_.isPrevKey(key) || hotkeys_.isNextKey(key))
    {
        refreshPresetList();
        if (!presetNames_.isEmpty())
        {
            const int cur = presetNames_.indexOf(processor_.getCurrentPresetName());
            const int dir = hotkeys_.isNextKey(key) ? 1 : -1;
            const int next = (cur < 0) ? (dir > 0 ? 0 : presetNames_.size() - 1)
                                       : (cur + dir + presetNames_.size()) % presetNames_.size();
            if (processor_.loadPresetByName(presetNames_[next]))
            {
                refreshPresetList();
                repaint();
                return true;
            }
        }
    }
    return false;
}

bool TubForgeMainView::keyPressed(const juce::KeyPress& key)
{
    return handleGlobalHotkey(key);
}

bool TubForgeMainView::keyPressed(const juce::KeyPress& key, juce::Component*)
{
    return handleGlobalHotkey(key);
}

void TubForgeMainView::setParam(const juce::String& id,float v)
{
    if (auto* p=processor_.apvts.getParameter(id))
    {
        p->beginChangeGesture(); p->setValueNotifyingHost(p->convertTo0to1(v)); p->endChangeGesture();
    }
}

bool TubForgeMainView::isInterestedInFileDrag(const juce::StringArray& files)
{
    if(libraryOpen_ || matching_) return false;
    for(auto& name:files) if(juce::File(name).hasFileExtension("nam;wav")) return true;
    return false;
}

void TubForgeMainView::filesDropped(const juce::StringArray& paths,int x,int y)
{
    if(libraryOpen_ || matching_) return;
    const int dy = stereoShown_ ? 96 : 0;
    int target=y>=(326+dy)?block_:-1;
    for(int i:{RigCard::Amp,RigCard::Cabinet})
    {
        if(blocks_[i].getBounds().contains(x,y)) { target=i; if(stereoShown_ && editChannel_!=0) bindChannelControls(0); }
        if(stereoShown_ && blocksR_[i].getBounds().contains(x,y)) { target=i; if(editChannel_!=1) bindChannelControls(1); }
    }
    if(target!=RigCard::Amp && target!=RigCard::Cabinet) return;
    juce::Array<juce::File> files;
    for(auto& path:paths) files.add(juce::File(path));
    addGear(files,target==RigCard::Cabinet);
}

void TubForgeMainView::addGear(const juce::Array<juce::File>& files,bool cab)
{
    if(files.isEmpty()) return;
    const auto result=processor_.importGear(files,cab);
    gearNotice_=result.message;
    noticeTicks_=100;
    if(!result.first.existsAsFile()) return;
    selectBlock(cab?RigCard::Cabinet:RigCard::Amp);
    origin_.setSelectedId(3,juce::dontSendNotification);
    filterGear();
    for(int i=0;i<int(visibleGear_.size());++i)
        if(visibleGear_[i].file==result.first){
            page_=i/4;
            if(files.size()==1 && !processor_.isCapturing()) chooseModel(i%4);
            break;
        }
    refreshRig();
}

juce::String TubForgeMainView::gearStamp() const
{
    juce::String stamp;
    for(const auto& f:processor_.userFiles(block_==RigCard::Cabinet))
        stamp<<f.getFullPathName()<<"|"<<f.getSize()<<"|"<<f.getLastModificationTime().toMilliseconds()
             <<"|"<<int(processor_.includedInMatching(f))<<"\n";
    const auto stock=processor_.libraryRoot().getChildFile(block_==RigCard::Cabinet?"Cabinets/Stock":"Amps/Stock");
    auto files=stock.findChildFiles(juce::File::findFiles,false);
    files.sort();
    for(const auto& f:files)
        stamp<<f.getFileName()<<"|"<<f.getLastModificationTime().toMilliseconds()<<"\n";
    return stamp;
}

void TubForgeMainView::updateGear(bool reset)
{
    const bool cab=block_==RigCard::Cabinet;
    if(!cab && block_!=RigCard::Amp) return;
    auto& bank=cab?cabinets_:amps_;
    bank=cab?processor_.listCabinets():processor_.listAmpCaptures();
    gearStamp_=gearStamp();
    for(auto& b:matchGear_) b.setComponentID({});
    gearSearch_.setTextToShowWhenEmpty(cab?"Search cabinets":"Name or tone",kTextMuted);
    gearSearch_.setTooltip(cab?"Search a cabinet, file, folder or author":"Search by name or tone, e.g. clean, blues, crunch, distorted or metal");
    const auto previous=folder_.getText();
    folder_.clear(juce::dontSendNotification);
    juce::StringArray folders{"All folders"};
    for(const auto& item:bank)
        if(item.section.isNotEmpty()){
            auto path=item.section;
            while(path.isNotEmpty()){
                folders.addIfNotAlreadyThere(path);
                if(!path.containsChar(juce::File::getSeparatorChar())) break;
                path=path.upToLastOccurrenceOf(juce::File::getSeparatorString(),false,false);
            }
        }
    folder_.addItemList(folders,1);
    folder_.setSelectedId(reset?1:std::max(1,folders.indexOf(previous)+1),juce::dontSendNotification);
    if(reset) gearSearch_.setText({},false);
    filterGear();
}

void TubForgeMainView::filterGear()
{
    if(block_!=RigCard::Cabinet && block_!=RigCard::Amp) return;
    visibleGear_.clear();
    auto query=gearSearch_.getText().trim().toLowerCase().replaceCharacter('-',' ');
    if(block_==RigCard::Amp)
        query=query.replace(" amps","").replace(" amp","").replace("cleans","clean");
    auto terms=juce::StringArray::fromTokens(query," ",{});
    terms.removeEmptyStrings();
    for(const auto& e:(block_==RigCard::Amp?amps_:cabinets_))
    {
        if(origin_.getSelectedId()==2 && e.from=="Yours") continue;
        if(origin_.getSelectedId()==3 && e.from!="Yours") continue;
        if(folder_.getSelectedId()>1 && e.section!=folder_.getText()
           && !e.section.startsWith(folder_.getText()+juce::File::getSeparatorString())) continue;
        auto tags=e.name+" "+e.from+" "+e.kind+" "+e.section+" "+e.file.getFileNameWithoutExtension();
        if(block_==RigCard::Amp){
            if(e.kind=="high gain") tags+=" metal distortion distorted heavy";
            if(e.kind=="rock" || e.kind=="crunch") tags+=" rock crunch overdrive distortion distorted";
            if(e.kind=="blues") tags+=" breakup low gain";
        }
        bool hit=true;
        for(const auto& term:terms) if(!tags.containsIgnoreCase(term)){hit=false;break;}
        if(!hit) continue;
        visibleGear_.push_back(e);
    }
    // Only change the browser order. The engine keeps its stock default cabinet.
    std::stable_partition(visibleGear_.begin(),visibleGear_.end(),
                          [](const auto& entry){return entry.from=="Yours";});
    page_=0;
    refreshRig();
}

void TubForgeMainView::showTab(int tab)
{

    libraryOpen_=tab==kCapturesTab;
    selectBlock(tab==kGateTab?RigCard::Gate:tab==kReverbTab?RigCard::Reverb:RigCard::Amp);
}

void TubForgeMainView::bindChannelControls(int channel)
{
    channel = (channel == 1) ? 1 : 0;
    if (editChannel_ == channel) return;
    editChannel_ = channel;
    using SA = juce::AudioProcessorValueTreeState::SliderAttachment;
    auto rebind = [&](std::unique_ptr<SA>& att, juce::Slider& s, const char* id) {
        att.reset();
        att = std::make_unique<SA>(processor_.apvts, id, s);
    };
    if (channel == 1)
    {
        rebind(inputAtt_, inputKnob_, "r_inputDb");
        rebind(gateAtt_, gateKnob_, "r_gateDb");
        rebind(gainAtt_, gainKnob_, "r_gainScale");
        rebind(tightAtt_, tightKnob_, "r_tightOffset");
        rebind(bassAtt_, bassKnob_, "r_bassDb");
        rebind(midAtt_, midKnob_, "r_midDb");
        rebind(trebleAtt_, trebleKnob_, "r_trebleDb");
        rebind(presenceAtt_, presenceKnob_, "r_presenceDb");
        rebind(outputAtt_, outputKnob_, "r_outputDb");
        for (int i = 0; i < 12; ++i)
            rebind(fxAtt_[i], fxKnobs_[i], tubforge::RigEffects::idsR[i < 6 ? i + 1 : i + 2]);
    }
    else
    {
        rebind(inputAtt_, inputKnob_, "inputDb");
        rebind(gateAtt_, gateKnob_, "gateDb");
        rebind(gainAtt_, gainKnob_, "gainScale");
        rebind(tightAtt_, tightKnob_, "tightOffset");
        rebind(bassAtt_, bassKnob_, "bassDb");
        rebind(midAtt_, midKnob_, "midDb");
        rebind(trebleAtt_, trebleKnob_, "trebleDb");
        rebind(presenceAtt_, presenceKnob_, "presenceDb");
        rebind(outputAtt_, outputKnob_, "outputDb");
        for (int i = 0; i < 12; ++i)
            rebind(fxAtt_[i], fxKnobs_[i], tubforge::RigEffects::ids[i < 6 ? i + 1 : i + 2]);
    }
    spectrumDisplay_.setProfile(processor_.getActiveProfileCopy(activeChannel()));
    spectrumDisplay_.repaint();
    eq32View_.setChannel(activeChannel());
}

void TubForgeMainView::selectBlock(int which, int channel)
{
    if (channel >= 0 && stereoShown_)
        bindChannelControls(channel);
    block_=which;
    matching_=false;
    page_=0;
    const int ch = activeChannel();
    const auto& curAmp = (ch == 1) ? ampNameR_ : ampName_;
    const auto& curCab = (ch == 1) ? cabNameR_ : cabName_;
    if(which==RigCard::Amp || which==RigCard::Cabinet)
    {
        origin_.setSelectedId(1,juce::dontSendNotification);
        updateGear(true);
        if(!visibleGear_.empty() && visibleGear_.front().from!="Yours")
            for (int i=0;i<int(visibleGear_.size());++i)
                if(visibleGear_[i].name==(which==RigCard::Amp?curAmp:curCab)) page_=i/4;
    }
    processor_.apvts.state.setProperty("uiTab",libraryOpen_?kCapturesTab:which==RigCard::Gate?kGateTab:which==RigCard::Reverb?kReverbTab:kRigTab,nullptr);
    refreshRig();
    resized();
}

namespace {
const juce::StringArray pedalNames{"Off","Boost","Green OD","Crunch","Preamp"};
const juce::StringArray eqNames{"Matched","Mid lift","Warm","Bright"};
// Smooth 32-band musical offsets (in dB) layered on top of the active voice's matchedEq32 curve
const float eq32Shapes[4][32] = {
    // 0: Matched (0 offset -> restores exact matched 32-band curve)
    { 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0 },
    // 1: Mid lift (+2.5 dB punch around 630 Hz - 2 kHz, tight low-mids)
    { 0,0,0,0,0,0,-0.4f,-0.8f, -1.0f,-0.5f,0.4f,1.2f,2.0f,2.6f,2.5f,2.2f,
      1.8f,1.4f,0.8f,0.3f,0,0,0,0, 0,0,0,0,0,0,0,0 },
    // 2: Warm (gentle low-mid warmth + smooth high-end fizz roll-off above 3.5 kHz)
    { 0.6f,1.0f,1.4f,1.8f,1.8f,1.5f,1.0f,0.6f, 0.3f,0,0,0,0,0,0,0,
      -0.2f,-0.4f,-0.8f,-1.2f,-1.6f,-2.0f,-2.5f,-3.0f, -3.5f,-4.0f,-4.5f,-5.0f,-5.5f,-6.0f,-6.5f,-7.0f },
    // 3: Bright (tighter lows + crisp upper-mid presence around 2-5 kHz, clean ultrasonic)
    { -1.8f,-1.6f,-1.4f,-1.2f,-1.0f,-0.8f,-0.5f,-0.3f, 0,0,0,0,0,0,0.3f,0.6f,
      1.0f,1.4f,1.8f,2.0f,2.2f,2.0f,1.6f,1.2f, 0.8f,0.4f,0,0,0,0,0,0 }
};
}

// ============================================================================
// Interactive 32-Band Graphic Match EQ (40 Hz .. 16 kHz)
// ============================================================================
juce::Rectangle<float> TubForgeMainView::MatchEq32View::plotArea() const noexcept
{
    return getLocalBounds().toFloat().reduced(12.0f, 10.0f).withTrimmedLeft(34.0f).withTrimmedTop(16.0f).withTrimmedBottom(22.0f);
}

int TubForgeMainView::MatchEq32View::bandAtX(float x) const noexcept
{
    const auto r = plotArea();
    const float t = (x - r.getX()) / std::max(1.0f, r.getWidth());
    return juce::jlimit(0, tubforge::RigEffects::kEq32Bands - 1, int(std::floor(t * tubforge::RigEffects::kEq32Bands)));
}

float TubForgeMainView::MatchEq32View::dbAtY(float y) const noexcept
{
    const auto r = plotArea();
    const float t = 1.0f - (y - r.getY()) / std::max(1.0f, r.getHeight());
    const float db = juce::jlimit(-12.0f, 12.0f, -12.0f + t * 24.0f);
    return std::round(db * 10.0f) * 0.1f;
}

void TubForgeMainView::MatchEq32View::setBandDb(int band, float db)
{
    band = juce::jlimit(0, tubforge::RigEffects::kEq32Bands - 1, band);
    if (auto* p = apvts_.getParameter(paramId(band)))
    {
        p->beginChangeGesture();
        p->setValueNotifyingHost(p->convertTo0to1(juce::jlimit(-12.0f, 12.0f, db)));
        p->endChangeGesture();
    }
}

void TubForgeMainView::MatchEq32View::paint(juce::Graphics& g)
{
    const auto bounds = getLocalBounds().toFloat();
    g.setColour(juce::Colour(0xff10141c));
    g.fillRoundedRectangle(bounds, 7.0f);
    g.setColour(kBorderCol);
    g.drawRoundedRectangle(bounds.reduced(0.5f), 7.0f, 1.0f);

    const auto r = plotArea();
    const int N = tubforge::RigEffects::kEq32Bands;
    const float bw = r.getWidth() / float(N);
    const juce::Colour accent = (channel_ == 1) ? kAccentCyan : kAccentOrange;

    // Subtle tint over the fine 1/6-oct high-end tailoring zone (bands 18..29: 2.5 kHz .. 10 kHz)
    g.setColour(accent.withAlpha(0.045f));
    g.fillRect(r.getX() + 18.0f * bw, r.getY(), 12.0f * bw, r.getHeight());

    // Horizontal dB gridlines (+12, +6, 0, -6, -12)
    g.setFont(juce::FontOptions(9.5f));
    for (int db : { 12, 6, 0, -6, -12 })
    {
        const float y = r.getY() + (12.0f - float(db)) / 24.0f * r.getHeight();
        g.setColour(db == 0 ? juce::Colour(0xff4a5568) : juce::Colour(0xff1f2633));
        g.drawHorizontalLine(int(std::round(y)), r.getX(), r.getRight());
        g.setColour(kTextMuted);
        g.drawText((db > 0 ? "+" : "") + juce::String(db), int(r.getX() - 34), int(y - 6), 29, 12, juce::Justification::centredRight);
    }

    // Header label + live band readout
    g.setFont(juce::FontOptions(10.5f, juce::Font::bold));
    g.setColour(kTextMuted);
    g.drawText("32-BAND MATCH EQ   (DRAG TO SCULPT  /  DOUBLE-CLICK BAND TO ZERO)",
               int(r.getX()), int(bounds.getY() + 5), 440, 14, juce::Justification::centredLeft);
    const int activeIdx = dragging_ ? dragBand_ : hoverBand_;
    if (activeIdx >= 0 && activeIdx < N)
    {
        const float db = bandDb(activeIdx);
        const juce::String sign = db > 0.05f ? "+" : "";
        const juce::String readout = juce::String(tubforge::RigEffects::kEq32Labels[activeIdx]) + " Hz : "
                                   + sign + juce::String(db, 1) + " dB";
        g.setColour(accent);
        g.drawText(readout, int(r.getRight() - 180), int(bounds.getY() + 5), 180, 14, juce::Justification::centredRight);
    }

    const float zeroY = r.getY() + 0.5f * r.getHeight();
    juce::Path curve, fillPath;
    for (int i = 0; i < N; ++i)
    {
        const float db = bandDb(i);
        const float cx = r.getX() + (float(i) + 0.5f) * bw;
        const float y = r.getY() + (12.0f - db) / 24.0f * r.getHeight();

        // Subtle track column
        const bool isHi = (i == hoverBand_ || (dragging_ && i == dragBand_));
        g.setColour(isHi ? accent.withAlpha(0.14f) : juce::Colour(0xff161c27));
        g.fillRoundedRectangle(r.getX() + float(i) * bw + 2.0f, r.getY(), std::max(3.0f, bw - 4.0f), r.getHeight(), 2.0f);

        // Bar from 0 dB to value
        const float top = std::min(y, zeroY);
        const float h = std::max(2.0f, std::abs(y - zeroY));
        g.setColour(accent.withAlpha(isHi ? 0.92f : (std::abs(db) < 0.05f ? 0.25f : 0.65f)));
        g.fillRoundedRectangle(r.getX() + float(i) * bw + 3.0f, top, std::max(2.0f, bw - 6.0f), h, 2.0f);

        // Cap dot
        g.setColour(isHi ? juce::Colours::white : accent.brighter(0.3f));
        g.fillEllipse(cx - 2.5f, y - 2.5f, 5.0f, 5.0f);

        if (i == 0)
        {
            curve.startNewSubPath(cx, y);
            fillPath.startNewSubPath(cx, zeroY);
            fillPath.lineTo(cx, y);
        }
        else
        {
            curve.lineTo(cx, y);
            fillPath.lineTo(cx, y);
        }
        if (i == N - 1)
        {
            fillPath.lineTo(cx, zeroY);
            fillPath.closeSubPath();
        }
    }
    g.setColour(accent.withAlpha(0.11f));
    g.fillPath(fillPath);
    g.setColour(accent.withAlpha(0.85f));
    g.strokePath(curve, juce::PathStrokeType(1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // Frequency labels along bottom (every 2nd band for crisp spacing)
    g.setFont(juce::FontOptions(9.0f));
    for (int i = 0; i < N; i += 2)
    {
        const float cx = r.getX() + (float(i) + 0.5f) * bw;
        g.setColour((i == hoverBand_) ? kTextPrimary : kTextMuted);
        g.drawText(tubforge::RigEffects::kEq32Labels[i], int(cx - bw), int(r.getBottom() + 4), int(bw * 2.0f), 14, juce::Justification::centred);
    }
}

void TubForgeMainView::MatchEq32View::mouseDown(const juce::MouseEvent& e)
{
    dragging_ = true;
    const int b = bandAtX(float(e.x));
    dragBand_ = hoverBand_ = b;
    setBandDb(b, dbAtY(float(e.y)));
    repaint();
    if (onChange) onChange();
}

void TubForgeMainView::MatchEq32View::mouseDrag(const juce::MouseEvent& e)
{
    if (!dragging_) return;
    const int b = bandAtX(float(e.x));
    const float db = dbAtY(float(e.y));
    if (dragBand_ >= 0 && std::abs(b - dragBand_) > 1)
    {
        const int lo = std::min(dragBand_, b), hi = std::max(dragBand_, b);
        const float startDb = bandDb(dragBand_);
        for (int i = lo; i <= hi; ++i)
        {
            const float t = float(i - dragBand_) / float(b - dragBand_);
            setBandDb(i, startDb + t * (db - startDb));
        }
    }
    else
        setBandDb(b, db);
    dragBand_ = hoverBand_ = b;
    repaint();
    if (onChange) onChange();
}

void TubForgeMainView::MatchEq32View::mouseUp(const juce::MouseEvent&)
{
    dragging_ = false;
    dragBand_ = -1;
    repaint();
}

void TubForgeMainView::MatchEq32View::mouseMove(const juce::MouseEvent& e)
{
    const int b = plotArea().contains(e.position) ? bandAtX(float(e.x)) : -1;
    if (b != hoverBand_) { hoverBand_ = b; repaint(); }
}

void TubForgeMainView::MatchEq32View::mouseDoubleClick(const juce::MouseEvent& e)
{
    const int b = bandAtX(float(e.x));
    setBandDb(b, 0.0f);
    repaint();
    if (onChange) onChange();
}

void TubForgeMainView::chooseModel(int slot)
{
    int ix=page_*4+slot;
    const int ch = activeChannel();
    if (block_==RigCard::Amp && ix<int(visibleGear_.size()))
        processor_.playAmpUnmatched(visibleGear_[ix].file,visibleGear_[ix].name,ch);
    if (block_==RigCard::Cabinet && ix<int(visibleGear_.size()))
    {
        if(processor_.loadCustomCabIrFile(visibleGear_[ix].file,ch)) setParam(ch==1?"r_cabEnabled":"cabEnabled",1);
    }
    if (block_==RigCard::Drive) { setParam(ch==1?"r_rigDrive":"rigDrive",float(slot+1)); setParam(ch==1?"r_driveOn":"driveOn",1); }
    if (block_==RigCard::Equalizer)
    {
        const auto* ids6  = (ch == 1) ? tubforge::RigEffects::idsR : tubforge::RigEffects::ids;
        const auto* ids32 = (ch == 1) ? tubforge::RigEffects::eq32IdsR : tubforge::RigEffects::eq32Ids;
        const auto prof = processor_.getActiveProfileCopy(ch);
        for (int i = 0; i < 6; ++i) setParam(ids6[i + 8], 0.0f);
        for (int i = 0; i < 32; ++i)
        {
            const float base = prof.hasMatchedEq32 ? prof.matchedEq32[size_t(i)] : 0.0f;
            setParam(ids32[i], juce::jlimit(-12.0f, 12.0f, base + eq32Shapes[slot][i]));
        }
        setParam(ch==1?"r_eqOn":"eqOn",1);
        eq32View_.repaint();
    }
    refreshRig();
}

void TubForgeMainView::refreshRig()
{
    const bool stereo = processor_.isStereoMode();
    if (stereo != stereoShown_)
    {
        stereoShown_ = stereo;
        if (!stereo && editChannel_ != 0) bindChannelControls(0);
        if (onViewHeightChanged) onViewHeightChanged(desiredViewHeight());
        resized();
    }
    stereoBtn_.setButtonText(stereo ? "Stereo" : "Mono");
    stereoBtn_.setColour(juce::TextButton::buttonColourId, stereo ? kAccentOrange : juce::Colour(0xff242b38));
    stereoBtn_.setColour(juce::TextButton::textColourOffId, stereo ? juce::Colours::black : kTextPrimary);

    const bool lim=value("limiter")>.5f, before=value("limBefore")>.5f;
    if (hasLimit_!=lim || before_!=before)
    {
        hasLimit_=lim; before_=before;
        if (!lim && block_==RigCard::Limiter) block_=RigCard::Amp;
        resized();
    }
    const int ch = activeChannel();
    int drive=juce::roundToInt(value("rigDrive")), rv=juce::roundToInt(value("rvType"));
    int driveR=juce::roundToInt(value("r_rigDrive"));
    if(drive>0) lastDrive_=drive;
    if(driveR>0) lastDriveR_=driveR;
    const int activeDrive = (ch == 1) ? driveR : drive;
    const auto& activeEmb = (ch == 1) ? embeddedDriveR_ : embeddedDrive_;
    if(block_==RigCard::Drive)
    {
        rematch_.setEnabled(!processor_.isCapturing() && !processor_.isRecordingDi() && processor_.getCurrentPresetName().isNotEmpty());
        auto note=activeEmb.isNotEmpty()
            ? "Fixed in capture: "+activeEmb+". These controls add a separate pedal."
            : activeDrive ? juce::String("Editable pedal before the amp. Level sets how hard the pedal pushes the amp.")
                          : juce::String("Bypassed. Choose a pedal above to add it before the amplifier.");
        driveNote_.setText(note,juce::dontSendNotification);
    }
    bool gate=value("sgOn")>.5f, room=value("rvOn")>.5f, cab=value("cabEnabled")>.5f, eq=value("eqOn")>.5f;
    bool cabR=value("r_cabEnabled")>.5f, eqR=value("r_eqOn")>.5f;
    auto findEqShape = [&](int channelIdx) {
        const auto* ids32 = (channelIdx == 1) ? tubforge::RigEffects::eq32IdsR : tubforge::RigEffects::eq32Ids;
        const auto prof = processor_.getActiveProfileCopy(channelIdx);
        int s=-1;
        for(int k=0;k<4;++k)
        {
            bool same=true;
            for(int j=0;j<32;++j)
            {
                const float base = prof.hasMatchedEq32 ? prof.matchedEq32[size_t(j)] : 0.0f;
                const float target = juce::jlimit(-12.0f, 12.0f, base + eq32Shapes[k][j]);
                if (std::abs(value(ids32[j]) - target) > 0.15f) { same = false; break; }
            }
            if (same) s=k;
        }
        return s;
    };
    int shape = findEqShape(0);
    int shapeR = findEqShape(1);
    const int activeShape = (ch == 1) ? shapeR : shape;
    eq32View_.setChannel(ch);

    const juce::String headings[]{"SMART GATE","DRIVE","AMP","CABINET","MATCH EQ","REVERB","LIMITER"};
    auto shortName=[](const juce::String& name){
        return name.startsWith("User: ")?name.substring(6).fromLastOccurrenceOf("/",false,false):name;
    };
    const juce::String names[]{"4-band",pedalNames[drive],shortName(ampName_),shortName(cabName_),shape<0?juce::String("Custom"):eqNames[shape],
        tubforge::reverb::typeNames()[rv],"Peak"};
    const juce::String info[]{"Expander","Pre-amp",trained_?"(noise trained)":"Original","Impulse response","Post-cab","Stereo",before?"Pre-reverb":"Output"};
    bool on[]{gate,drive!=0&&value("driveOn")>.5f,value("ampOn")>.5f,cab,eq,room,lim&&value("limOn")>.5f};
    const bool sharedBlock = (block_==RigCard::Gate || block_==RigCard::Reverb || block_==RigCard::Limiter);
    for(int i=0;i<7;++i)
    {
        const bool selL = !matching_ && block_==i && (!stereo || ch==0 || sharedBlock);
        blocks_[i].configure(i,headings[i],names[i],on[i]?info[i]:juce::String("Bypassed"),
            selL,on[i],i==1?drive:i==4?shape:0);
    }
    if (stereo)
    {
        const juce::String namesR[]{"4-band",pedalNames[driveR],shortName(ampNameR_),shortName(cabNameR_),shapeR<0?juce::String("Custom"):eqNames[shapeR],
            tubforge::reverb::typeNames()[rv],"Peak"};
        const juce::String infoR[]{"Expander","Pre-amp",trainedR_?"(noise trained)":"Original","Impulse response","Post-cab","Stereo",before?"Pre-reverb":"Output"};
        bool onR[]{gate,driveR!=0&&value("r_driveOn")>.5f,value("r_ampOn")>.5f,cabR,eqR,room,lim&&value("limOn")>.5f};
        for(int i=0;i<7;++i)
        {
            const bool selR = !matching_ && block_==i && (ch==1 || sharedBlock);
            blocksR_[i].configure(i,headings[i],namesR[i],onR[i]?infoR[i]:juce::String("Bypassed"),
                selR,onR[i],i==1?driveR:i==4?shapeR:0);
        }
    }
    swap_.setButtonText(before?"Move after reverb":"Move before reverb");
    auto& entries=visibleGear_;
    bool paged=block_==RigCard::Amp||block_==RigCard::Cabinet;
    int count=paged?int(entries.size()):4;
    page_=juce::jlimit(0,std::max(0,(count-1)/4),page_);
    int start=page_*4;
    pageLabel_.setText(count?juce::String(start+1)+" - "+juce::String(std::min(count,start+4))+" / "+juce::String(count):"Empty",juce::dontSendNotification);
    emptyGear_.setVisible(paged && !matching_ && !libraryOpen_ && count==0);
    prev_.setEnabled(start>0); next_.setEnabled(start+4<count);
    const auto& curAmp = (ch == 1) ? ampNameR_ : ampName_;
    const auto& curCab = (ch == 1) ? cabNameR_ : cabName_;
    bool canTrain=false;
    for(auto& a:amps_) if(a.name==curAmp&&a.usable)canTrain=true;
    train_.setEnabled(canTrain && !processor_.isCapturing() && !processor_.isRecordingDi());
    const juce::String activeNames[]{"4-band",pedalNames[activeDrive],shortName(curAmp),shortName(curCab),
        activeShape<0?juce::String("Custom"):eqNames[activeShape],tubforge::reverb::typeNames()[rv],"Peak"};
    juce::String text=(stereo && !sharedBlock ? (ch==1 ? "RIGHT  " : "LEFT  ") : "") + headings[block_]+"    "+activeNames[block_];
    if(block_==RigCard::Limiter) text+="     Reduction "+juce::String(processor_.gainReduction(),1)+" dB";
    section_.setText(text,juce::dontSendNotification);
    for(int j=0;j<4;++j)
    {
        int i=start+j;
        auto& card=models_[j];
        bool show=!matching_ && !libraryOpen_ && (paged||block_==RigCard::Drive||block_==RigCard::Equalizer) && i<count;
        card.setVisible(show);
        auto& toggle=matchGear_[j];
        const bool custom=show && paged && entries[i].from=="Yours";
        toggle.setVisible(custom);
        if(custom && toggle.getComponentID()!=entries[i].file.getFullPathName()){
            toggle.setComponentID(entries[i].file.getFullPathName());
            toggle.setToggleState(processor_.includedInMatching(entries[i].file),juce::dontSendNotification);
            toggle.setEnabled(entries[i].usable);
        }
        if(!show)continue;
        card.setEnabled(!processor_.isCapturing() && (!paged||entries[i].usable));
        if(paged)
        {
            auto& e=entries[i];
            auto credit=e.from.startsWith("Stock")?e.from.replace("Stock - ","")+" / GPL-3.0":e.from;
            if(block_==RigCard::Amp && e.from!="Yours") credit=e.kind+" / "+credit;
            if(!e.usable) credit=e.why;
            else if(custom) credit=e.section.isNotEmpty()?e.section:juce::String(block_==RigCard::Amp?"NAM capture":"WAV impulse");
            if(e.embeddedDrive.isNotEmpty()) credit+=" / fixed "+e.embeddedDrive;
            const auto title=e.from=="Yours"?e.file.getFileNameWithoutExtension():e.name;
            card.configure(block_,{},title,credit,(block_==RigCard::Amp?curAmp:curCab)==e.name,true,i,custom);
        }
        else if(block_==RigCard::Drive)
            card.configure(block_,{},pedalNames[j+1],juce::StringArray{"Clean boost","Mid-focused overdrive","Hard drive","Full-range drive"}[j],activeDrive==j+1,true,j+1);
        else card.configure(block_,{},eqNames[j],j?"32-band tilt":"Matched 32-band",activeShape==j,true,j);
    }
}

TubForgeMainView::~TubForgeMainView()
{
    if (auto* prev = hotkeyHost_.getComponent())
        prev->removeKeyListener(this);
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
    if (presetBox_.isPopupActive()) return;
    const auto entries = TubForgeAudioProcessor::listPresets(false);
    juce::StringArray names;
    for (const auto& e : entries) names.add(e.presetKey);
    const auto current = processor_.getCurrentPresetName();
    if (names != presetNames_)
    {
        presetNames_ = names;
        presetBox_.clear(juce::dontSendNotification);
        juce::String group;
        int id=1;
        for (const auto& e : entries)
        {
            if (group!=e.section) { group=e.section; presetBox_.addSectionHeading(group); }
            const auto badge = tubforge::PresetHotkeys::formatBadge(hotkeys_.getForPreset(e.presetKey));
            presetBox_.addItem(badge.isNotEmpty() ? (e.name + "  [" + badge + "]") : e.name, id++);
        }
        if(capturesPanel_.isVisible()) capturesPanel_.refresh();
    }
    const int want = presetNames_.indexOf(current);
    if (want+1 != presetBox_.getSelectedId())
        presetBox_.setSelectedId(want+1, juce::dontSendNotification);
    const auto curBadge = current.isNotEmpty() ? tubforge::PresetHotkeys::formatBadge(hotkeys_.getForPreset(current)) : juce::String();
    presetHotkeyBtn_.setButtonText(curBadge.isNotEmpty() ? curBadge : "Key");
    presetHotkeyBtn_.setColour(juce::TextButton::textColourOffId, curBadge.isNotEmpty() ? kAccentCyan : kTextPrimary);
    const float offDb = processor_.getLevelMatchOffsetDb();
    levelMatchToggle_.setTooltip(
        "Automatically matches the output volume of all presets (stock and personal) so they stay roughly the same loudness when switching"
        + (std::abs(offDb) >= 0.1f ? juce::String(" (current preset trim: ") + (offDb >= 0 ? "+" : "") + juce::String(offDb, 1) + " dB)" : juce::String())
        + ". Manual Output / OUT volume controls still work normally.");
}

void TubForgeMainView::timerCallback()
{
    processor_.freeRetiredPreviews();
    {
        auto& m=processor_.inputMatch;
        const int result=m.finish();
        if(result) calibrationError_=result<0 ? result : 0;
        const bool running=m.request.load()!=0, active=m.enabled.load();
        inputMatch_.setToggleState(active,juce::dontSendNotification);
        calibrate_.setButtonText(running ? "Cancel" : "Calibrate 5s");
        calibrate_.setEnabled(running || (!processor_.isRecordingDi() && !processor_.isCapturing()));
        inputTarget_.setSelectedId(juce::roundToInt(-m.reference.load()),juce::dontSendNotification);
        inputTarget_.setEnabled(!running);
        const auto db=[](float n){return juce::String(n,1)+" dB";};
        juce::String text;
        if(running) text="Strum several hard chords now   "+juce::String((20-m.progress.load()+3)/4)+" s";
        else if(calibrationError_==-2) text="Near clipping. Lower interface gain and retry.";
        else if(calibrationError_==-1) text="Too quiet. Retry with several hard chords.";
        else if(active && m.measured.load()==0) text="Strum hard chords during calibration. Trim 0 dB.";
        else if(active) text="Peak "+db(m.measured.load())+"FS    50% trim "+db(m.trim.load());
        else if(m.trim.load()!=0) text="Fixed input trim "+db(m.trim.load())+"    Reset to remove";
        else text="Manual input    Calibrate to tame hot signals.";
        calibrationInfo_.setText(text,juce::dontSendNotification);
    }
    bool refreshProfile = false;
    if (--presetRefreshCountdown_ <= 0)          // about once a second: pick up new captures and saved presets
    {
        presetRefreshCountdown_ = 20;
        refreshPresetList();
        if(!libraryOpen_ && !matching_ && (block_==RigCard::Amp || block_==RigCard::Cabinet)
           && gearStamp()!=gearStamp_) updateGear(false);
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
    if(noticeTicks_>0) --noticeTicks_;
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
        const int ch = activeChannel();
        auto profL = processor_.getActiveProfileCopy(0);
        auto profR = processor_.getActiveProfileCopy(1);
        auto& prof = (ch == 1) ? profR : profL;
        spectrumDisplay_.setProfile(prof);
        voiceBox_.setEnabled(!processor_.isStereoMode() && profL.voiceCount==3);
        voiceBox_.setSelectedId(profL.voiceCount?profL.matchVoice+1:0,juce::dontSendNotification);
        auto name=juce::String(prof.officialNam.modelName);
        auto cabTitle=juce::String(prof.cabModelName);
        const auto& prevAmp = (ch == 1) ? ampNameR_ : ampName_;
        const auto& prevCab = (ch == 1) ? cabNameR_ : cabName_;
        if((block_==RigCard::Amp && prevAmp!=name)||(block_==RigCard::Cabinet && prevCab!=cabTitle))
        {
            const auto& bank=visibleGear_;
            const auto& current=block_==RigCard::Amp?name:cabTitle;
            // Keep imports visible on open, and stay on the page just auditioned.
            const bool alreadyVisible=std::any_of(models_.begin(),models_.end(),[&](const auto& card){
                return card.isVisible() && card.variant>=0 && card.variant<int(bank.size()) && bank[card.variant].name==current;
            });
            if(!alreadyVisible){
                page_=0;
                if(!bank.empty() && bank.front().from!="Yours")
                    for (int i=0;i<int(bank.size());++i)
                        if(bank[i].name==current) page_=i/4;
            }
        }
        auto nameL = juce::String(profL.officialNam.modelName);
        auto nameR = juce::String(profR.officialNam.modelName);
        ampName_=nameL.isNotEmpty()?nameL:juce::String(profL.name);
        ampNameR_=nameR.isNotEmpty()?nameR:juce::String(profR.name);
        embeddedDrive_.clear(); embeddedDriveR_.clear();
        for (const auto& amp:amps_)
        {
            if(amp.name==ampName_) embeddedDrive_=amp.embeddedDrive;
            if(amp.name==ampNameR_) embeddedDriveR_=amp.embeddedDrive;
        }
        cabName_=juce::String(profL.cabModelName);
        cabNameR_=juce::String(profR.cabModelName);
        trained_=profL.noiseTrained;
        trainedR_=profR.noiseTrained;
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
    refreshRig();
    repaint(16, 297 + (stereoShown_ ? 96 : 0), getWidth()-32, 30);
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

    if(libraryOpen_) return;
    const int dy = stereoShown_ ? 96 : 0;
    if (!stereoShown_)
    {
        g.setColour(kBorderCol);
        g.fillRect(20,228,830,3);
    }
    else
    {
        const int yL = 217, yR = 331, yMid = 274;
        const int gateR = blocks_[0].getRight();
        const int midL  = blocks_[1].getX();
        const int midR  = blocks_[4].getRight();
        const int rightSharedIdx = (hasLimit_ && before_) ? 6 : 5;
        const int revL  = blocks_[rightSharedIdx].getX();

        // Horizontal cables through the L & R middle chains and right shared blocks
        g.setColour(kBorderCol);
        g.fillRect(midL + 4, yL - 1, (midR - midL) - 8, 3);
        g.fillRect(midL + 4, yR - 1, (midR - midL) - 8, 3);
        g.fillRect(revL + 4, yMid - 1, (hasLimit_ ? 856 : 842) - (revL + 4), 3);

        auto drawArrowHead = [&](float tipX, float tipY, juce::Colour col) {
            juce::Path tri;
            tri.addTriangle(tipX, tipY, tipX - 6.5f, tipY - 4.0f, tipX - 6.5f, tipY + 4.0f);
            g.setColour(col);
            g.fillPath(tri);
        };
        auto drawElbowArrow = [&](float x0, float y0, float xm, float x1, float y1, juce::Colour col) {
            juce::Path p;
            p.startNewSubPath(x0, y0);
            p.lineTo(xm, y0);
            p.lineTo(xm, y1);
            p.lineTo(x1 - 5.0f, y1);
            g.setColour(col);
            g.strokePath(p, juce::PathStrokeType(2.2f, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded));
            drawArrowHead(x1, y1, col);
        };

        // Split arrows from shared Smart Gate -> Top (L) & Bottom (R) chains
        const float splitX = float(gateR + midL) * 0.5f - 1.0f;
        drawElbowArrow(float(gateR), float(yMid), splitX, float(midL), float(yL), kAccentOrange);
        drawElbowArrow(float(gateR), float(yMid), splitX, float(midL), float(yR), kAccentCyan);

        // Merge arrows from Top (L) & Bottom (R) chains -> shared Stereo Reverb / Limiter
        const float mergeX = float(midR + revL) * 0.5f + 1.0f;
        drawElbowArrow(float(midR), float(yL), mergeX, float(revL), float(yMid - 7), kAccentOrange);
        drawElbowArrow(float(midR), float(yR), mergeX, float(revL), float(yMid + 7), kAccentCyan);

        // Clean L / R labels beside the split arrows
        g.setFont(juce::FontOptions(11.5f, juce::Font::bold));
        g.setColour(kAccentOrange);
        g.drawText("L", int(splitX) + 1, yL - 17, 14, 15, juce::Justification::centred);
        g.setColour(kAccentCyan);
        g.drawText("R", int(splitX) + 1, yR + 3, 14, 15, juce::Justification::centred);
    }
    auto status=juce::Rectangle<int>(16,299+dy,848,26);
    g.setColour(kPanelBg);
    g.fillRoundedRectangle(status.toFloat(),4);
    if(processor_.isCapturing())
    {
        g.setColour(kAccentOrange.withAlpha(.36f));
        g.fillRoundedRectangle(status.toFloat().withWidth(status.getWidth()*captureProgress_),4);
    }
    g.setColour(kTextPrimary);
    g.setFont(juce::FontOptions(12.f));
    g.drawText(noticeTicks_>0?gearNotice_:statusText_,status.reduced(8,0),juce::Justification::centredLeft);
    if(!matching_ && block_!=RigCard::Gate && block_!=RigCard::Reverb)
    {
        g.setColour(kPanelBg);
        g.fillRoundedRectangle(12.0f, float(330 + dy), 856.0f, 388.0f, 7.0f);
        g.setColour(kBorderCol);

        g.drawHorizontalLine(366+dy,22,858);
        g.setColour(kTextMuted);
        if(block_==RigCard::Limiter)
        {
            g.drawText("STEREO LINKED    /    SAMPLE PEAK    /    ZERO LATENCY",24,392+dy,800,20,juce::Justification::centred);
            g.drawText(before_?"Reverb can exceed the ceiling in this position.":"Ceiling applies to the final rig output.",24,578+dy,800,20,juce::Justification::centred);
        }
    }
}

void TubForgeMainView::resized()
{
    const bool stereo = stereoShown_;
    const int dy = stereo ? 96 : 0;
    // Header bar: Logo | Check Update | Tuner (slightly narrower) | IN knob | OUT knob | [VST3 IN/OUT Meters]
    const int knobW = 60, knobGap = 4;
    const int rightEdge = isStandalone() ? (getWidth() - 16) : (meterX() - 6);
    const int outX = rightEdge - knobW;
    const int inX  = outX - knobGap - knobW;
    tuner_.setBounds(290, 5, (inX - 8) - 290, 44);
    updatesBtn_.setBounds(186, 17, 96, 20);                   // right of the name, small
    masterInLbl_.setBounds(inX, 1, knobW, 11);
    masterIn_.setBounds(inX, 11, knobW, 42);
    masterOutLbl_.setBounds(outX, 1, knobW, 11);
    masterOut_.setBounds(outX, 11, knobW, 42);
    masterIn_.setVisible(true);  masterInLbl_.setVisible(true);
    masterOut_.setVisible(true); masterOutLbl_.setVisible(true);
    // second row: the program at the left, the tabs at the right in the order of the signal
    programBar_.setBounds(16,58,437,26);
    library_.setBounds(759,58,105,26);
    library_.setButtonText(libraryOpen_?"Back to rig":"Library");
    if(!libraryOpen_) library_.setBounds(383,126,70,28);
    capturesPanel_.setVisible(libraryOpen_);
    capturesPanel_.setBounds(0,90,880,638+dy);
    if(libraryOpen_) capturesPanel_.toFront(false);
    auto place=[](juce::Component& c,bool visible,int x,int y,int w,int h){
        c.setBounds(x,y,w,h);
        c.setVisible(visible);
    };
    const bool main=!libraryOpen_;
    const bool edit=main&&!matching_;
    const bool amp=edit&&block_==RigCard::Amp, cabinet=edit&&block_==RigCard::Cabinet;
    const bool limiting=edit&&block_==RigCard::Limiter;
    const bool input=main&&(matching_||amp);
    gateShown_=!input;
    place(match_,main,16,126,116,28);
    match_.setButtonText(matching_?"Close match":"Match song");
    place(presetBox_,main,16,91,224,29);
    place(presetHotkeyBtn_,main,244,91,44,29);
    place(voiceBox_,main,292,91,82,29);
    place(stereoBtn_,main,378,91,75,29);
    place(loadPresetBtn_,main,137,126,50,28);
    place(savePresetBtn_,main,192,126,50,28);
    place(levelMatchToggle_,main,250,126,126,28);
    place(spectrumDisplay_,main,463,56,403,101);
    rigLabel_.setVisible(false);
    limiterToggle_.setVisible(false);
    if (!stereo)
    {
        int x=16;
        for(int i=0;i<7;++i)
        {
            int idx=hasLimit_&&before_&&i>=5?11-i:i;
            int w=hasLimit_?(i==2?158:i==3?124:104):(i==2?183:i==3?143:113);
            const bool showSlot = main && (i!=6 || hasLimit_);
            place(blocks_[idx], showSlot, x, 166, w, 127);
            blocksR_[idx].setVisible(false);
            if(i!=6||hasLimit_)x+=w+7;
        }
        place(add_,main&&!hasLimit_,x,211,34,34);
    }
    else
    {
        // Stereo split-and-merge pedalboard:
        // 1 shared Smart Gate (centered) -> splits via 2 arrows to L (top) & R (bottom) Drive/Amp/Cab/EQ
        // -> merges via 2 arrows into 1 shared Stereo Reverb (and 1 shared Limiter if added).
        const int rowY = 162, rowH = 110, rowRY = 276;
        const int sharedY = 213, sharedH = 122;
        for (int i = 0; i < 7; ++i) blocksR_[i].setVisible(false);

        if (!hasLimit_)
        {
            place(blocks_[0], main, 16, sharedY, 104, sharedH);
            const int midX[4] = { 150, 260, 434, 570 };
            const int midW[4] = { 104, 168, 130, 104 };
            for (int k = 0; k < 4; ++k)
            {
                place(blocks_[k + 1],  main, midX[k], rowY,  midW[k], rowH);
                place(blocksR_[k + 1], main, midX[k], rowRY, midW[k], rowH);
            }
            place(blocks_[5], main, 704, sharedY, 110, sharedH);
            blocks_[6].setVisible(false);
            place(add_, main, 824, 257, 34, 34);
        }
        else
        {
            place(blocks_[0], main, 16, sharedY, 94, sharedH);
            const int midX[4] = { 136, 233, 386, 505 };
            const int midW[4] = {  92, 148, 114,  92 };
            for (int k = 0; k < 4; ++k)
            {
                place(blocks_[k + 1],  main, midX[k], rowY,  midW[k], rowH);
                place(blocksR_[k + 1], main, midX[k], rowRY, midW[k], rowH);
            }
            const int firstRight  = before_ ? 6 : 5;
            const int secondRight = before_ ? 5 : 6;
            place(blocks_[firstRight],  main, 623, sharedY, 116, sharedH);
            place(blocks_[secondRight], main, 745, sharedY, 116, sharedH);
            add_.setVisible(false);
        }
    }
    place(gatePanel_,edit&&block_==RigCard::Gate,0,326+dy,880,402);
    place(reverbPanel_,edit&&block_==RigCard::Reverb,0,326+dy,880,402);
    const bool browse=edit&&block_!=RigCard::Gate&&block_!=RigCard::Reverb;
    const bool bank=amp||cabinet;
    place(section_,browse&&!bank,16,334+dy,440,28);
    importGear_.setButtonText(cabinet?"Import IR":"Import NAM");
    place(gearSearch_,bank,16,334+dy,142,28);
    place(origin_,bank,164,334+dy,82,28);
    place(folder_,bank,252,334+dy,131,28);
    place(importGear_,bank,389,334+dy,105,28);
    place(openGear_,bank,500,334+dy,106,28);
    place(syncGear_,bank,612,334+dy,86,28);
    emptyGear_.setBounds(16,372+dy,848,113);
    for(int i=0;i<4;++i){
        matchGear_[i].setBounds(16+i*214,486+dy,206,22);
        if(!bank) matchGear_[i].setVisible(false);
    }
    if(!bank) emptyGear_.setVisible(false);
    place(prev_,amp||cabinet,706,334+dy,36,27);
    place(pageLabel_,amp||cabinet,745,334+dy,77,27);
    place(next_,amp||cabinet,828,334+dy,36,27);
    place(driveNote_,browse&&block_==RigCard::Drive,16,490+dy,((activeChannel()==1?embeddedDriveR_:embeddedDrive_).isEmpty()?848:630),28);
    place(rematch_,browse&&block_==RigCard::Drive&&(activeChannel()==1?embeddedDriveR_:embeddedDrive_).isNotEmpty(),649,490+dy,215,28);
    place(swap_,limiting,568,334+dy,195,28);
    place(remove_,limiting,769,334+dy,95,28);
    for(int i=0;i<4;++i)
        place(models_[i],browse&&!limiting,16+i*214,372+dy,206,113);
    place(inputMatch_,amp,24,683+dy,129,29);
    place(calibrate_,amp,159,683+dy,119,29);
    place(inputTarget_,amp,287,683+dy,144,29);
    place(calibrationInfo_,amp,435,683+dy,336,29);
    place(resetTrim_,amp,775,683+dy,78,29);
    place(train_,amp,665,517+dy,199,31);
    place(browseDiBtn_,input,matching_?16:401,(matching_?433:517)+dy,110,31);
    place(recordDiBtn_,input,matching_?132:517,(matching_?433:517)+dy,140,31);
    place(diDropZone_,input,16,(matching_?348:511)+dy,matching_?416:378,matching_?74:44);
    place(diPlayBtn_,input,diDropZone_.getRight()-40,diDropZone_.getBounds().getCentreY()-15,30,30);
    place(clearDiBtn_,input&&lastDiSec_>0&&!processor_.isRecordingDi(),diPlayBtn_.getX()-35,diPlayBtn_.getY(),29,30);
    place(targetDropZone_,matching_,448,348+dy,416,74);
    place(songPlayBtn_,matching_,820,370+dy,32,32);
    place(browseTargetBtn_,matching_,448,433+dy,128,31);
    place(pasteSong_,matching_,583,433+dy,71,31);
    place(targetModeBox_,matching_,661,433+dy,203,31);
    place(songStrip_,matching_,16,482+dy,848,92);
    place(engineModeBox_,matching_,16,590+dy,370,38);
    place(captureBtn_,matching_,396,590+dy,468,38);
    place(captureMatchLevel_,matching_,16,638+dy,370,28);
    place(captureSaveLevelBtn_,matching_,396,638+dy,240,28);
    if (matching_) captureBtn_.setTooltip("Search amp and cabinet pairs, test a drive, train on your DI, then refine EQ.");
    auto knob=[&](int i,int count,juce::Slider& s,juce::Label& l,bool show,int top) {
        int width=828/count;
        int left=26+width*i;
        place(l,show,left,top,width,18);
        place(s,show,left,top+20,width,92);
    };
    juce::Slider* sliders[]{&inputKnob_,&gateKnob_,&gainKnob_,&tightKnob_,&bassKnob_,&midKnob_,&trebleKnob_,&presenceKnob_,&outputKnob_};
    juce::Label* labels[]{&inputLbl_,&gateLbl_,&gainLbl_,&tightLbl_,&bassLbl_,&midLbl_,&trebleLbl_,&presenceLbl_,&outputLbl_};
    for(int i=0;i<9;++i)knob(i,9,*sliders[i],*labels[i],amp,565+dy);
    for(int i=0;i<15;++i){
        int kind=i<3?1:i<6?3:i<12?4:6;
        // Replaced 6 legacy EQ knobs with interactive 32-band graphic Match EQ below
        const bool showKnob = (kind != 4) && browse && block_ == kind;
        knob(kind==4?i-6:i%3,kind==4?6:3,fxKnobs_[i],fxLabels_[i],showKnob,(limiting?432:523)+dy);
    }
    const bool showEq32 = browse && block_ == RigCard::Equalizer;
    place(eqFlatBtn_, showEq32, 766, 334 + dy, 98, 28);
    place(eq32View_, showEq32, 16, 496 + dy, 848, 210);
    cabToggle_.setVisible(false);
    settingsRow_.setVisible(false);

    if(browse&&!limiting)
    {
        int count=bank?int(visibleGear_.size()):4;
        for(int i=0;i<4;++i)models_[i].setVisible(page_*4+i<count);
    }
    repaint();
}
