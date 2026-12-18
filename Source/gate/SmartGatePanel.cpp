#include "SmartGatePanel.h"

namespace tubforge
{
namespace
{
const juce::Colour kPanel   { 0xff141416 };
const juce::Colour kBorder  { 0xff2a2a2f };
const juce::Colour kOrange  { 0xfff97316 };
const juce::Colour kCyan    { 0xff38bdf8 };
const juce::Colour kText    { 0xfff1f5f9 };
const juce::Colour kMuted   { 0xff8a8a92 };
const juce::Colour kWell    { 0xff0a0a0b };
const juce::Colour kGrid    { 0xff1e1e22 };
const juce::Colour kNoise   { 0xff3a4252 };
const juce::Colour kCut     { 0xff6366f1 };
const juce::Colour kTone    { 0xff22c55e };
constexpr float kTopDb = 0.0f, kBottomDb = -100.0f;
}

void GateSwitch::paintButton(juce::Graphics& g, bool over, bool)
{
    auto b = getLocalBounds().toFloat();
    auto pill = b.withSizeKeepingCentre(44.0f, 24.0f);
    const bool on = getToggleState();
    g.setColour(on ? onColour_ : juce::Colour(0xff1d1d20));
    g.fillRoundedRectangle(pill, 12.0f);
    g.setColour(over ? kText.withAlpha(0.5f) : kBorder);
    g.drawRoundedRectangle(pill, 12.0f, 1.0f);
    g.setColour(kText);
    const float cx = on ? pill.getRight() - 12.0f : pill.getX() + 12.0f;
    g.fillEllipse(cx - 9.0f, pill.getCentreY() - 9.0f, 18.0f, 18.0f);
}

SmartGatePanel::SmartGatePanel(juce::AudioProcessorValueTreeState& state, SmartGate& gate)
    : state_(state), gate_(gate)
{
    addAndMakeVisible(onSwitch_);
    onSwitch_.setTooltip("Smart Gate on or off. Off = the signal passes untouched.");
    onAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(state_, "sgOn", onSwitch_);

    autoBox_.setColour(juce::ToggleButton::textColourId, kText);
    autoBox_.setColour(juce::ToggleButton::tickColourId, kCyan);
    autoBox_.setTooltip("Follows the noise floor of each band by itself. Off = uses the noise you taught it with Learn noise (until you teach it, it follows by itself).");
    addAndMakeVisible(autoBox_);
    autoAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(state_, "sgAuto", autoBox_);

    learnBtn_.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff1d1d20));
    learnBtn_.setColour(juce::TextButton::textColourOffId, kText);
    learnBtn_.setTooltip("Stop playing and press: the next 2 seconds are measured as your noise.");
    learnBtn_.onClick = [this] { gate_.startLearning(); };
    addAndMakeVisible(learnBtn_);
    addAndMakeVisible(presetRow_);

    setupKnob(thresholdKnob_, thresholdLbl_, "THRESHOLD", "sgThreshold", thresholdAtt_);
    thresholdKnob_.textFromValueFunction = [](double v) { return "+" + juce::String(v, 1) + " dB over noise"; };
    thresholdKnob_.valueFromTextFunction = [](const juce::String& t) { return t.retainCharacters("0123456789.-").getDoubleValue(); };
    thresholdKnob_.setTooltip("How far above its noise a band must be to stay open.");
    setupKnob(depthKnob_, depthLbl_, "DEPTH", "sgDepth", depthAtt_);
    depthKnob_.textFromValueFunction = [](double v) { return juce::String(v, 1) + " dB"; };
    depthKnob_.setTooltip("The most a band is turned down.");
    setupKnob(releaseKnob_, releaseLbl_, "RELEASE", "sgRelease", releaseAtt_);
    releaseKnob_.textFromValueFunction = [](double v) { return juce::String(juce::roundToInt(v)) + " ms"; };
    releaseKnob_.setTooltip("How fast a band closes after the note.");
    setupKnob(evenKnob_, evenLbl_, "EVENNESS", "sgEven", evenAtt_);
    evenKnob_.textFromValueFunction = [](double v) { return juce::String(juce::roundToInt(v)) + " %"; };
    evenKnob_.setTooltip("Keeps the bands together. 100% = one ordinary gate (the tone cannot change).");
    for (auto* k : { &thresholdKnob_, &depthKnob_, &releaseKnob_, &evenKnob_ }) k->updateText();

    addAndMakeVisible(toneSwitch_);
    toneSwitch_.setTooltip("Gives back to each band what the gate took from the guitar (not the noise). Never above the input.");
    toneAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(state_, "sgToneMatch", toneSwitch_);
    toneLbl_.setText("TONE MATCH", juce::dontSendNotification);
    toneLbl_.setJustificationType(juce::Justification::centred);
    toneLbl_.setFont(juce::FontOptions(11.5f, juce::Font::bold));
    toneLbl_.setColour(juce::Label::textColourId, kText);
    addAndMakeVisible(toneLbl_);

    shownLevel_.fill(-120.0f);
    seenLearned_ = gate_.learnedCount();
    // the meters' timer runs only while the panel is shown (visibilityChanged)
}

SmartGatePanel::~SmartGatePanel() { stopTimer(); }

void SmartGatePanel::visibilityChanged()
{
    if (isVisible()) startTimerHz(30); else stopTimer();
}

void SmartGatePanel::setupKnob(juce::Slider& s, juce::Label& l, const juce::String& name, const juce::String& id,
                               std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>& att)
{
    s.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    s.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 130, 18);
    s.setColour(juce::Slider::rotarySliderFillColourId, kOrange);
    s.setColour(juce::Slider::rotarySliderOutlineColourId, kBorder);
    s.setColour(juce::Slider::thumbColourId, kText);
    s.setColour(juce::Slider::textBoxTextColourId, juce::Colour(0xffffb36b));
    s.setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    addAndMakeVisible(s);
    l.setText(name, juce::dontSendNotification);
    l.setJustificationType(juce::Justification::centred);
    l.setFont(juce::FontOptions(11.5f, juce::Font::bold));
    l.setColour(juce::Label::textColourId, kText);
    addAndMakeVisible(l);
    att = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(state_, id, s);
}

juce::String SmartGatePanel::statusText() const
{
    const bool on = state_.getRawParameterValue("sgOn")->load() > 0.5f;
    const bool autoNoise = state_.getRawParameterValue("sgAuto")->load() > 0.5f;
    if (gate_.isLearning()) return "Listening to your noise. Don't play for 2 seconds.";
    if (!on) return "Off: the signal passes untouched.";
    if (autoNoise) return "Noise floor followed automatically.";
    if (gate_.hasLearned()) return "Using the noise you taught it.";
    return "Stop playing and press Learn noise.";
}

void SmartGatePanel::timerCallback()
{
    const int lc = gate_.learnedCount();
    if (lc != seenLearned_)
    {
        seenLearned_ = lc;
        if (auto* p = state_.getParameter("sgAuto"))       // a learned noise floor is used from now on
            p->setValueNotifyingHost(0.0f);
    }
    for (int k = 0; k < SmartGate::kBands; ++k)
    {
        const float lv = gate_.meters.levelDb[k].load();
        shownLevel_[k] = lv > shownLevel_[k] ? lv : std::max(lv, shownLevel_[k] - 2.5f);      // falls 75 dB/s
        shownNoise_[k] = gate_.meters.noiseDb[k].load();
        shownThr_[k] = gate_.meters.thresholdDb[k].load();
        const float gn = gate_.meters.gainDb[k].load();
        shownGain_[k] = gn < shownGain_[k] ? gn : shownGain_[k] + 0.6f * (gn - shownGain_[k]);
        shownTone_[k] = gate_.meters.toneDb[k].load();
    }
    repaint(topBar_);
    repaint(graph_);
}

void SmartGatePanel::resized()
{
    const bool small=getHeight()<500;
    auto area = getLocalBounds().reduced(16, small?5:12);
    topBar_ = area.removeFromTop(44);
    area.removeFromTop(6);
    knobs_ = area.removeFromBottom(small?112:160);
    area.removeFromBottom(6);
    flow_ = area.removeFromBottom(small?0:40);
    if(!small) area.removeFromBottom(10);
    graph_ = area;
    auto t = topBar_.reduced(10, 8);
    onSwitch_.setBounds(t.removeFromLeft(48));
    t.removeFromLeft(110);                           // "SMART GATE" painted here
    autoBox_.setBounds(t.removeFromLeft(190));
    t.removeFromLeft(10);
    learnBtn_.setBounds(t.removeFromLeft(140));
    presetRow_.setBounds(t.removeFromRight(300));

    auto k = knobs_.reduced(10, 10);
    const int w = k.getWidth() / 5;
    auto place = [&](juce::Component& knob, juce::Label& lbl) {
        auto c = k.removeFromLeft(w);
        lbl.setBounds(c.removeFromTop(18));
        knob.setBounds(c.withSizeKeepingCentre(std::min(c.getWidth(), 140), c.getHeight()));
    };
    place(thresholdKnob_, thresholdLbl_);
    place(depthKnob_, depthLbl_);
    place(releaseKnob_, releaseLbl_);
    place(evenKnob_, evenLbl_);
    auto c = k;
    toneLbl_.setBounds(c.removeFromTop(18));
    toneSwitch_.setBounds(c.withSizeKeepingCentre(60, 40).translated(0, -8));
}

juce::Rectangle<float> SmartGatePanel::plotArea() const
{
    return graph_.reduced(14, 0).withTrimmedTop(32).withTrimmedBottom(44).withTrimmedLeft(36).toFloat();
}

juce::Rectangle<float> SmartGatePanel::column(int k) const
{
    const auto plot = plotArea();
    const float colW = plot.getWidth() / SmartGate::kBands;
    return { plot.getX() + k * colW + 10.0f, plot.getY(), colW - 20.0f, plot.getHeight() };
}

float SmartGatePanel::yOf(float db) const
{
    const auto plot = plotArea();
    const float n = (juce::jlimit(kBottomDb, kTopDb, db) - kTopDb) / (kBottomDb - kTopDb);
    return plot.getY() + n * plot.getHeight();
}

float SmartGatePanel::dbAt(float y) const
{
    const auto plot = plotArea();
    return kTopDb + (y - plot.getY()) / plot.getHeight() * (kBottomDb - kTopDb);
}

int SmartGatePanel::lineHit(juce::Point<float> p) const
{
    for (int k = 0; k < SmartGate::kBands; ++k)
        if (column(k).contains(p) && std::abs(p.y - yOf(shownThr_[k])) <= 7.0f)
            return k;
    return -1;
}

float SmartGatePanel::bandAdj(int k) const
{
    return state_.getRawParameterValue("sgAdj" + juce::String(k))->load();
}

void SmartGatePanel::setBandAdj(int k, float db)
{
    if (auto* p = state_.getParameter("sgAdj" + juce::String(k)))
        p->setValueNotifyingHost(p->convertTo0to1(juce::jlimit(-30.0f, 30.0f, db)));
}

void SmartGatePanel::mouseMove(const juce::MouseEvent& e)
{
    setMouseCursor(lineHit(e.position) >= 0 ? juce::MouseCursor::UpDownResizeCursor : juce::MouseCursor::NormalCursor);
}

void SmartGatePanel::mouseDown(const juce::MouseEvent& e)
{
    dragBand_ = lineHit(e.position);
    if (dragBand_ < 0) return;
    dragStartAdj_ = bandAdj(dragBand_);
    dragStartY_ = e.position.y;
    if (auto* p = state_.getParameter("sgAdj" + juce::String(dragBand_))) p->beginChangeGesture();
}

void SmartGatePanel::mouseDrag(const juce::MouseEvent& e)
{
    if (dragBand_ < 0) return;
    const float delta = dbAt(e.position.y) - dbAt(dragStartY_);
    setBandAdj(dragBand_, std::round((dragStartAdj_ + delta) * 2.0f) * 0.5f);
    shownThr_[dragBand_] = gate_.meters.noiseDb[dragBand_].load()
                         + std::max(3.0f, state_.getRawParameterValue("sgThreshold")->load() + bandAdj(dragBand_));
    repaint(graph_);
}

void SmartGatePanel::mouseUp(const juce::MouseEvent&)
{
    if (dragBand_ >= 0)
        if (auto* p = state_.getParameter("sgAdj" + juce::String(dragBand_))) p->endChangeGesture();
    dragBand_ = -1;
}

void SmartGatePanel::mouseDoubleClick(const juce::MouseEvent& e)
{
    const int k = lineHit(e.position);
    if (k < 0) return;
    if (auto* p = state_.getParameter("sgAdj" + juce::String(k)))
    {
        p->beginChangeGesture();
        p->setValueNotifyingHost(p->convertTo0to1(0.0f));
        p->endChangeGesture();
    }
}

void SmartGatePanel::paint(juce::Graphics& g)
{
    auto box = [&](juce::Rectangle<int> r) {
        g.setColour(kPanel); g.fillRoundedRectangle(r.toFloat(), 6.0f);
        g.setColour(kBorder); g.drawRoundedRectangle(r.toFloat().reduced(0.5f), 6.0f, 1.0f);
    };
    box(topBar_); box(graph_); box(flow_); box(knobs_);

    // top bar
    g.setColour(kText);
    g.setFont(juce::FontOptions(13.0f, juce::Font::bold));
    g.drawText("SMART GATE", topBar_.getX() + (onSwitch_.isVisible()?66:12), topBar_.getY(), 110, topBar_.getHeight(), juce::Justification::centredLeft);

    // bands
    const bool on = state_.getRawParameterValue("sgOn")->load() > 0.5f;
    g.setColour(kMuted);
    g.setFont(juce::FontOptions(11.0f, juce::Font::bold));
    g.drawText("4-BAND EXPANDER    /    LEVEL    FLOOR    THRESHOLD    CUT", graph_.getX() + 14, graph_.getY() + 8, 560, 16,
               juce::Justification::left);
    g.setFont(juce::FontOptions(10.5f));
    {   // what the gate needs from the player, when it needs something; otherwise how to set a band by hand
        const auto st = statusText();
        const bool plain = st.startsWith("Noise floor") || st.startsWith("Using the noise");
        g.setColour(gate_.isLearning() ? kCyan : kMuted);
        g.drawText(plain ? juce::String("drag an orange line to set that band by hand, double-click to reset") : st,
                   graph_.getRight() - 400, graph_.getY() + 8, 386, 16, juce::Justification::right);
        g.setColour(kMuted);
    }
    const auto plot = plotArea().toNearestInt();
    g.setFont(juce::FontOptions(10.0f));
    for (float db : { 0.0f, -25.0f, -50.0f, -75.0f, -100.0f })
    {
        g.setColour(kGrid);
        g.drawHorizontalLine(juce::roundToInt(yOf(db)), static_cast<float>(plot.getX()), static_cast<float>(plot.getRight()));
        g.setColour(kMuted);
        g.drawText(juce::String(juce::roundToInt(db)) + (db <= -100.0f ? " dB" : ""), plot.getX() - 44, juce::roundToInt(yOf(db)) - 7, 40, 14,
                   juce::Justification::right);
    }
    for (int k = 0; k < SmartGate::kBands; ++k)
    {
        const auto col = column(k);
        g.setColour(kWell); g.fillRoundedRectangle(col,5.f);

        const float yN = yOf(shownNoise_[k]);
        g.setColour(kNoise.withAlpha(0.75f));
        g.fillRect(col.withTop(yN));
        g.setColour(juce::Colour(0xffcbd5e1));
        g.setFont(juce::FontOptions(10.0f));
        if (col.getBottom() - yN > 14.0f)
            g.drawText("noise " + juce::String(juce::roundToInt(shownNoise_[k])) + " dB", col.withTop(yN).withHeight(16.0f).reduced(6.0f, 0.0f).toNearestInt(),
                       juce::Justification::centredLeft);

        const float lv = shownLevel_[k];
        const float bw = std::min(36.0f, col.getWidth() * 0.24f);
        for(float y=col.getBottom()-5.f; y>=col.getY(); y-=6.f)
        {
            const float t=(col.getBottom()-y)/col.getHeight();
            auto c=kCyan.interpolatedWith(juce::Colour(0xff89ffca),t);
            g.setColour(y+2.f>=yOf(lv)?c:c.withAlpha(.07f));
            g.fillRoundedRectangle(col.getCentreX()-bw*.5f,y,bw,4.f,1.f);
        }


        const float adj = bandAdj(k);
        const bool manual = std::abs(adj) >= 0.25f;
        g.setColour(manual ? kOrange.brighter(0.35f) : kOrange);
        g.fillRect(col.getX(), yOf(shownThr_[k]) - (manual ? 1.5f : 1.0f), col.getWidth(), manual ? 3.0f : 2.0f);
        g.fillEllipse(col.getRight() - 9.0f, yOf(shownThr_[k]) - 4.0f, 8.0f, 8.0f);        // a handle: drag the line
        if (manual || dragBand_ == k)
        {
            g.setFont(juce::FontOptions(10.0f, juce::Font::bold));
            g.drawText(juce::String("set by hand ") + (adj >= 0.0f ? "+" : "") + juce::String(adj, 1) + " dB",
                       juce::Rectangle<float>(col.getX() + 4.0f, yOf(shownThr_[k]) - 16.0f, col.getWidth() - 16.0f, 13.0f).toNearestInt(),
                       juce::Justification::centredRight);
        }

        const float cut = on ? -shownGain_[k] : 0.0f;
        if (cut > 0.2f)
        {
            const float h = cut / (kTopDb - kBottomDb) * col.getHeight();
            g.setColour(kCut.withAlpha(0.55f));
            g.fillRect(col.withHeight(h));
            g.setColour(juce::Colour(0xffe0e7ff));
            if (h > 14.0f)
                g.drawText("Reduction " + juce::String(cut, 1) + " dB", col.withHeight(h).toNearestInt(), juce::Justification::centred);
        }
        if (on && shownTone_[k] > 0.1f)
        {
            g.setColour(kTone);
            g.drawText("tone match +" + juce::String(shownTone_[k], 1) + " dB", col.withHeight(16.0f).translated(0.0f, (cut / (kTopDb - kBottomDb) * col.getHeight()) + 2.0f).toNearestInt(),
                       juce::Justification::centred);
        }

        g.setColour(kText);
        g.setFont(juce::FontOptions(11.0f, juce::Font::bold));
        g.drawText(SmartGate::bandName(k), juce::Rectangle<float>(col.getX() - 6.0f, col.getBottom() + 6.0f, col.getWidth() + 12.0f, 15.0f).toNearestInt(),
                   juce::Justification::centred);
        g.setColour(kMuted);
        g.setFont(juce::FontOptions(10.0f));
        g.drawText(!on ? juce::String("off") : cut <= 0.2f ? juce::String("open  0 dB") : "-" + juce::String(cut, 1) + " dB",
                   juce::Rectangle<float>(col.getX(), col.getBottom() + 21.0f, col.getWidth(), 14.0f).toNearestInt(), juce::Justification::centred);
    }

    if(flow_.isEmpty()) return;
    struct Step { const char* text; juce::Colour c; };
    const Step steps[] = { { "IN", juce::Colour(0xffcbd5e1) }, { "SPLIT IN 4", juce::Colour(0xffcbd5e1) },
                           { "EXPAND BELOW NOISE + THRESHOLD", juce::Colour(0xffcbd5e1) }, { "EVEN OUT", juce::Colour(0xffcbd5e1) },
                           { "TONE MATCH EQ", juce::Colour(0xff86efac) }, { "ADD BACK", juce::Colour(0xffcbd5e1) }, { outName_.toRawUTF8(), kOrange } };
    juce::Font f(juce::FontOptions(11.0f, juce::Font::bold));
    g.setFont(f);
    float x = flow_.getX() + 18.0f;
    for (size_t i = 0; i < std::size(steps); ++i)
    {
        const float w = juce::GlyphArrangement::getStringWidth(f, steps[i].text);
        g.setColour(steps[i].c);
        g.drawText(steps[i].text, juce::Rectangle<float>(x, static_cast<float>(flow_.getY()), w + 2.0f, static_cast<float>(flow_.getHeight())),
                   juce::Justification::centredLeft);
        x += w + 10.0f;
        if (i + 1 < std::size(steps))
        {
            g.setColour(kMuted);
            g.drawText(juce::String::fromUTF8("\xe2\x86\x92"), juce::Rectangle<float>(x, static_cast<float>(flow_.getY()), 14.0f, static_cast<float>(flow_.getHeight())),
                       juce::Justification::centredLeft);
            x += 24.0f;
        }
    }
}

} // namespace tubforge
