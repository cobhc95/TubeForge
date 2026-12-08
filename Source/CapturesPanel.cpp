#include "CapturesPanel.h"

namespace
{
const juce::Colour kPanel  { 0xff141416 };
const juce::Colour kBorder { 0xff2a2a2f };
const juce::Colour kText   { 0xfff1f5f9 };
const juce::Colour kMuted  { 0xff8a8a92 };
const juce::Colour kCyan   { 0xff38bdf8 };
const juce::Colour kOrange { 0xfff97316 };
const juce::Colour kGreen  { 0xff22c55e };
const juce::Colour kBtn    { 0xff1d1d20 };
constexpr int kNameW = 262, kKindW = 92;
}

void CapturesPanel::ListModel::paintListBoxItem(int row, juce::Graphics& g, int w, int h, bool selected)
{
    if (row < 0 || row >= getNumRows()) return;
    const auto& e = rows[static_cast<size_t>(row)];
    if (selected) g.fillAll(juce::Colour(0xff1e1e22));
    const bool yours = e.from == "Yours";
    g.setFont(juce::FontOptions(12.0f));
    if (!presets)
    {
        g.setColour(!e.usable ? kOrange : yours ? kGreen : kMuted);
        g.drawText(e.usable ? juce::String::fromUTF8("\xe2\x97\x8f") : juce::String("!"), 4, 0, 14, h, juce::Justification::centred);
    }
    const int x0 = presets ? 8 : 22;
    g.setColour(e.usable ? kText : kOrange);
    g.drawText(e.name, x0, 0, (presets ? kNameW - 6 : kNameW) - 4, h, juce::Justification::centredLeft, true);
    if (presets)
    {   // which engine trained it, and whether its source is here to retrain it
        g.setFont(juce::FontOptions(11.0f));
        g.setColour(e.hasSource ? kGreen : kMuted);
        g.drawText((e.engine.isNotEmpty() ? "engine " + e.engine : juce::String("older engine"))
                       + juce::String::fromUTF8("  \xc2\xb7  ") + (e.hasSource ? "source kept" : "no source"),
                   kNameW + 4, 0, w - kNameW - 78, h, juce::Justification::centredLeft, true);
        g.setFont(juce::FontOptions(12.0f));
    }
    if (!e.usable)
    {
        g.setFont(juce::FontOptions(11.0f));
        g.drawText(e.why, kNameW + 22, 0, w - kNameW - 26, h, juce::Justification::centredLeft, true);
        return;
    }
    if (!presets)
    {
        g.setColour(kMuted);
        g.drawText(e.kind, kNameW + 22, 0, kKindW, h, juce::Justification::centredLeft, true);
    }
    g.setColour(yours ? kCyan : kMuted);
    const int fx = presets ? w - 70 : kNameW + kKindW + 26;
    g.drawText(e.from, fx, 0, w - fx - 4, h, juce::Justification::centredLeft, true);
}

juce::String CapturesPanel::ListModel::getTooltipForRow(int row)
{
    if (row < 0 || row >= getNumRows()) return {};
    const auto& e = rows[static_cast<size_t>(row)];
    return e.name + "\n" + shownPath(e.file) + (e.usable ? juce::String() : "\n" + e.why)
         + (presets ? juce::String(e.hasSource ? "\nIts capture source is kept on this PC: Retrain runs today's engine on it."
                                               : "\nNo capture source on this PC (captured before 0.1.11, or made elsewhere).") : juce::String());
}

juce::String CapturesPanel::shownPath(const juce::File& f)
{
    const auto docs = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
    const auto local = juce::File::getSpecialLocation(juce::File::windowsLocalAppData);
    if (f.isAChildOf(docs)) return "Documents\\" + f.getRelativePathFrom(docs);
    if (local.exists() && f.isAChildOf(local)) return "%LOCALAPPDATA%\\" + f.getRelativePathFrom(local);
    return f.getFullPathName();
}

CapturesPanel::CapturesPanel()
{
    for (auto* l : { &ampList_, &presetList_ })
    {
        l->setRowHeight(24);
        l->setColour(juce::ListBox::backgroundColourId, kPanel);
        l->setColour(juce::ListBox::outlineColourId, juce::Colours::transparentBlack);
        l->getVerticalScrollBar().setColour(juce::ScrollBar::thumbColourId, kBorder.brighter(0.3f));
        addAndMakeVisible(*l);
    }
    presetModel_.presets = true;
    for (auto* b : { &refreshBtn_, &addBtn_, &openPresetsBtn_, &openAmpsBtn_, &copyPathBtn_, &retrainBtn_ })
    {
        b->setColour(juce::TextButton::buttonColourId, kBtn);
        b->setColour(juce::TextButton::textColourOffId, kText);
        addAndMakeVisible(*b);
    }
    refreshBtn_.setTooltip("Look again for amp captures and presets");
    addBtn_.setTooltip("Copy .nam files into your amps folder");
    openPresetsBtn_.setTooltip("Open your presets folder");
    openAmpsBtn_.setTooltip("Open your amps folder");
    copyPathBtn_.setTooltip("Copy the folder's path");

    retrainBtn_.setTooltip("Click a preset, then Retrain: today's engine runs again on the preset's kept source "
                           "(your DI and the part of the song) and saves the result beside it.");
    retrainBtn_.onClick = [this] {
        const int row = presetList_.getSelectedRow();
        if (row < 0 || row >= presetModel_.getNumRows()) { note_ = "Click a preset in the list first."; repaint(); return; }
        const auto& e = presetModel_.rows[static_cast<size_t>(row)];
        if (!e.hasSource) { note_ = "No capture source is kept for \"" + e.name + "\" on this PC, so it cannot be retrained."; repaint(); return; }
        note_.clear();
        if (onRetrain) onRetrain(e.name);
    };
    refreshBtn_.onClick = [this] { note_.clear(); refresh(); };
    addBtn_.onClick = [this] { addFiles(); };
    openAmpsBtn_.onClick = [] { TubForgeAudioProcessor::getUserAmpsDirectory().startAsProcess(); };
    openPresetsBtn_.onClick = [] { TubForgeAudioProcessor::getPresetsDirectory().startAsProcess(); };
    copyPathBtn_.onClick = [this] {
        juce::SystemClipboard::copyTextToClipboard(TubForgeAudioProcessor::getUserAmpsDirectory().getFullPathName());
        note_ = "Path copied.";
        repaint();
    };
}

CapturesPanel::~CapturesPanel() = default;

void CapturesPanel::visibilityChanged()
{
    if (isVisible()) { refresh(); startTimerHz(4); }
    else stopTimer();
}

void CapturesPanel::timerCallback()
{
    const bool busy = busyText && busyText().isNotEmpty();
    if (wasBusy_ && !busy) refresh();          // a capture or retrain just finished: the new preset is in the list
    if (busy || wasBusy_) repaint(presetHead_);
    retrainBtn_.setEnabled(!busy);
    wasBusy_ = busy;
}

void CapturesPanel::refresh()
{
    ampsFolderText_ = shownPath(TubForgeAudioProcessor::getUserAmpsDirectory());     // not in paint: it touches the disk
    ampModel_.rows = TubForgeAudioProcessor::listAmpCaptures();
    presetModel_.rows = TubForgeAudioProcessor::listPresets();
    int stock = 0, yours = 0, bad = 0;
    for (const auto& e : ampModel_.rows)
    {
        if (!e.usable) ++bad;
        else if (e.from == "Yours") ++yours;
        else ++stock;
    }
    ampCounts_ = juce::String(stock) + " stock" + juce::String::fromUTF8("  \xc2\xb7  ") + juce::String(yours) + " yours"
               + (bad > 0 ? juce::String::fromUTF8("  \xc2\xb7  ") + juce::String(bad) + " not usable" : juce::String());
    int ps = 0, py = 0;
    for (const auto& e : presetModel_.rows) (e.from == "Yours" ? py : ps)++;
    presetCounts_ = juce::String(ps) + " stock" + juce::String::fromUTF8("  \xc2\xb7  ") + juce::String(py)
                  + " yours" + juce::String::fromUTF8("  \xc2\xb7  ") + "in the preset list on the Rig tab";
    ampList_.updateContent();
    presetList_.updateContent();
    repaint();
}

void CapturesPanel::addFiles()
{
    chooser_ = std::make_unique<juce::FileChooser>("Add amp captures (.nam)", juce::File::getSpecialLocation(juce::File::userHomeDirectory), "*.nam");
    chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                          | juce::FileBrowserComponent::canSelectMultipleItems,
        [this](const juce::FileChooser& fc) {
            const auto dir = TubForgeAudioProcessor::getUserAmpsDirectory();
            int added = 0, bad = 0;
            juce::String lastWhy;
            for (const auto& f : fc.getResults())
            {
                juce::String why;
                if (!TubForgeAudioProcessor::checkNamFile(f, why)) { ++bad; lastWhy = f.getFileName() + ": " + why; continue; }
                if (f.copyFileTo(dir.getChildFile(f.getFileName()))) ++added;
            }
            if (added + bad == 0) return;
            note_ = "Added " + juce::String(added) + (added == 1 ? " capture." : " captures.");
            if (bad > 0) note_ << "  Not added: " << lastWhy << (bad > 1 ? " (and " + juce::String(bad - 1) + " more)" : juce::String());
            refresh();
        });
}

void CapturesPanel::resized()
{
    auto r = getLocalBounds().reduced(16, 12);
    right_ = r.removeFromRight(316);
    r.removeFromRight(12);
    left_ = r;

    auto l = left_.reduced(12, 10);
    ampHead_ = l.removeFromTop(64);
    auto btns = ampHead_.withHeight(28).removeFromRight(184);
    addBtn_.setBounds(btns.removeFromRight(90));
    btns.removeFromRight(6);
    refreshBtn_.setBounds(btns);
    const int listH = (l.getHeight() - 70) * 3 / 5;
    ampList_.setBounds(l.removeFromTop(listH));
    l.removeFromTop(12);
    presetHead_ = l.removeFromTop(48);
    openPresetsBtn_.setBounds(presetHead_.withHeight(28).removeFromRight(104));
    retrainBtn_.setBounds(presetHead_.withHeight(28).removeFromRight(190).removeFromLeft(80));
    presetList_.setBounds(l);

    guide_ = right_.reduced(14, 12);
    openAmpsBtn_.setBounds(guide_.getX() + 26, guide_.getY() + 144, 128, 26);
    copyPathBtn_.setBounds(guide_.getX() + 160, guide_.getY() + 144, 128, 26);
}

void CapturesPanel::paint(juce::Graphics& g)
{
    for (auto b : { left_, right_ })
    {
        g.setColour(kPanel); g.fillRoundedRectangle(b.toFloat(), 6.0f);
        g.setColour(kBorder); g.drawRoundedRectangle(b.toFloat().reduced(0.5f), 6.0f, 1.0f);
    }

    // amps
    g.setColour(kText);
    g.setFont(juce::FontOptions(13.0f, juce::Font::bold));
    g.drawText("AMPS THE ENGINE CAN PICK FROM", ampHead_.getX(), ampHead_.getY(), 320, 18, juce::Justification::centredLeft);
    g.setColour(kMuted);
    g.setFont(juce::FontOptions(11.0f));
    g.drawText(ampCounts_, ampHead_.getX(), ampHead_.getY() + 19, ampHead_.getWidth() - 190, 16, juce::Justification::centredLeft, true);
    g.setFont(juce::FontOptions(10.0f, juce::Font::bold));
    const int hy = ampHead_.getBottom() - 16;
    g.drawText("NAME", ampHead_.getX() + 22, hy, 100, 14, juce::Justification::centredLeft);
    g.drawText("KIND", ampHead_.getX() + kNameW + 22, hy, 80, 14, juce::Justification::centredLeft);
    g.drawText("FROM", ampHead_.getX() + kNameW + kKindW + 26, hy, 80, 14, juce::Justification::centredLeft);
    g.setColour(kBorder);
    g.drawHorizontalLine(ampHead_.getBottom() - 1, static_cast<float>(ampHead_.getX()), static_cast<float>(ampHead_.getRight()));
    g.drawHorizontalLine(presetHead_.getY() - 6, static_cast<float>(presetHead_.getX()), static_cast<float>(presetHead_.getRight()));

    // presets
    g.setColour(kText);
    g.setFont(juce::FontOptions(13.0f, juce::Font::bold));
    g.drawText("PRESETS", presetHead_.getX(), presetHead_.getY(), 200, 18, juce::Justification::centredLeft);
    g.setColour(kMuted);
    g.setFont(juce::FontOptions(11.0f));
    {
        const auto busy = busyText ? busyText() : juce::String();
        if (busy.isNotEmpty()) g.setColour(kOrange);
        g.drawText(busy.isNotEmpty() ? busy : presetCounts_, presetHead_.getX(), presetHead_.getY() + 19, presetHead_.getWidth() - 200, 16,
                   juce::Justification::centredLeft, true);
    }

    // guide
    auto gd = guide_;
    g.setColour(kText);
    g.setFont(juce::FontOptions(13.0f, juce::Font::bold));
    g.drawText("ADD YOUR OWN AMP CAPTURES", gd.getX(), gd.getY(), gd.getWidth(), 18, juce::Justification::centredLeft);
    auto step = [&](int n, int y, const juce::String& text, int lines) {
        g.setColour(kOrange);
        g.fillEllipse(static_cast<float>(gd.getX()), static_cast<float>(y), 18.0f, 18.0f);
        g.setColour(juce::Colour(0xff0c0c0d));
        g.setFont(juce::FontOptions(11.0f, juce::Font::bold));
        g.drawText(juce::String(n), gd.getX(), y, 18, 18, juce::Justification::centred);
        g.setColour(juce::Colour(0xffcbd5e1));
        g.setFont(juce::FontOptions(11.5f));
        g.drawFittedText(text, gd.getX() + 26, y + 1, gd.getWidth() - 26, 16 * lines, juce::Justification::topLeft, lines, 1.0f);
    };
    step(1, gd.getY() + 30, "Get NAM amp captures (.nam files), for example from TONE3000, or make your own.", 2);
    step(2, gd.getY() + 70, "Put them in your amps folder:", 1);
    auto pathBox = juce::Rectangle<int>(gd.getX() + 26, gd.getY() + 92, gd.getWidth() - 26, 44);
    g.setColour(juce::Colour(0xff070707)); g.fillRoundedRectangle(pathBox.toFloat(), 4.0f);
    g.setColour(kBorder); g.drawRoundedRectangle(pathBox.toFloat(), 4.0f, 1.0f);
    g.setColour(kCyan);
    g.setFont(juce::FontOptions(11.0f));
    g.drawFittedText(ampsFolderText_, pathBox.reduced(8, 6), juce::Justification::topLeft, 3, 1.0f);
    g.setColour(juce::Colour(0xffcbd5e1));
    g.setFont(juce::FontOptions(11.5f));
    g.drawText(juce::String::fromUTF8("or press Add files\xe2\x80\xa6 on the left."), gd.getX() + 26, gd.getY() + 176, gd.getWidth() - 26, 16, juce::Justification::centredLeft);
    step(3, gd.getY() + 218, "Press Refresh. They appear in the list as Yours.", 2);
    step(4, gd.getY() + 258, "The next CAPTURE TONE tries them with the stock amps and picks the closest.", 2);

    g.setColour(kBorder);
    g.drawHorizontalLine(gd.getY() + 306, static_cast<float>(gd.getX()), static_cast<float>(gd.getRight()));
    g.setColour(kText);
    g.setFont(juce::FontOptions(12.0f, juce::Font::bold));
    g.drawText("GOOD TO KNOW", gd.getX(), gd.getY() + 316, gd.getWidth(), 16, juce::Justification::centredLeft);
    g.setColour(kMuted);
    g.setFont(juce::FontOptions(11.0f));
    const juce::String tips[] = {
        juce::String::fromUTF8("\xc2\xb7 Use captures of the amp alone, without a cabinet: TubeForge matches the cabinet itself."),
        juce::String::fromUTF8("\xc2\xb7 WaveNet .nam files (most captures today). Others are listed as not usable."),
        juce::String::fromUTF8("\xc2\xb7 A preset keeps its amp inside it, so it still plays if you remove the .nam file."),
        juce::String::fromUTF8("\xc2\xb7 Stock amps: community NAM captures, GPL-3.0. Credits are in the engine's Captures folder.") };
    int y = gd.getY() + 338;
    for (const auto& t : tips)
    {
        g.drawFittedText(t, gd.getX(), y, gd.getWidth(), 30, juce::Justification::topLeft, 2, 1.0f);
        y += 34;
    }
    if (note_.isNotEmpty())
    {
        g.setColour(kGreen);
        g.drawFittedText(note_, gd.getX(), gd.getBottom() - 34, gd.getWidth(), 34, juce::Justification::bottomLeft, 2, 1.0f);
    }
}
