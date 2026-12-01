#include "SmartGatePanel.h"

namespace tubforge
{
namespace
{
const juce::Colour kPanel   { 0xff1a1e26 };
const juce::Colour kBorder  { 0xff2c3342 };
const juce::Colour kOrange  { 0xfff97316 };
const juce::Colour kCyan    { 0xff38bdf8 };
const juce::Colour kText    { 0xfff1f5f9 };
const juce::Colour kMuted   { 0xff94a3b8 };
const juce::Colour kWell    { 0xff141821 };
const juce::Colour kGrid    { 0xff232a36 };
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
    g.setColour(on ? onColour_ : juce::Colour(0xff242b38));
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
    autoBox_.setTooltip("Follows the noise floor of each band by itself. Off = uses the noise you taught it with Learn noise.");
    addAndMakeVisible(autoBox_);
    autoAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(state_, "sgAuto", autoBox_);

    learnBtn_.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff242b38));
    learnBtn_.setColour(juce::TextButton::textColourOffId, kText);
    learnBtn_.setTooltip("Stop playing and press: the next 2 seconds are measured as your noise.");
    learnBtn_.onClick = [this] { gate_.startLearning(); };
    addAndMakeVisible(learnBtn_);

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
    startTimerHz(30);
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
    s.setColour(juce::Slider::textBoxTextColourId, kMuted);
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
    auto area = getLocalBounds().reduced(16, 12);
    topBar_ = area.removeFromTop(44);
    area.removeFromTop(10);
    knobs_ = area.removeFromBottom(160);
    area.removeFromBottom(10);
    flow_ = area.removeFromBottom(40);
    area.removeFromBottom(10);
    graph_ = area;

    auto t = topBar_.reduced(10, 8);
    onSwitch_.setBounds(t.removeFromLeft(48));
    t.removeFromLeft(110);                           // "SMART GATE" painted here
    autoBox_.setBounds(t.removeFromLeft(190));
    t.removeFromLeft(10);
    learnBtn_.setBounds(t.removeFromLeft(140));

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
    g.drawText("SMART GATE", topBar_.getX() + 66, topBar_.getY(), 110, topBar_.getHeight(), juce::Justification::centredLeft);
    g.setColour(gate_.isLearning() ? kCyan : kMuted);
    g.setFont(juce::FontOptions(12.0f));
    const int sx = learnBtn_.getRight() + 16;
    g.drawText(statusText(), sx, topBar_.getY(), topBar_.getRight() - sx - 10, topBar_.getHeight(), juce::Justification::centredLeft);

    // bands
    const bool on = state_.getRawParameterValue("sgOn")->load() > 0.5f;
    g.setColour(kMuted);
    g.setFont(juce::FontOptions(11.0f, juce::Font::bold));
    g.drawText("4 BANDS: LEVEL, NOISE FLOOR, THRESHOLD AND HOW MUCH IS TURNED DOWN", graph_.getX() + 14, graph_.getY() + 8, 600, 16,
               juce::Justification::left);
    auto plot = graph_.reduced(14, 0).withTrimmedTop(32).withTrimmedBottom(44).withTrimmedLeft(36);
    auto yOf = [&](float db) {
        const float n = (juce::jlimit(kBottomDb, kTopDb, db) - kTopDb) / (kBottomDb - kTopDb);
        return static_cast<float>(plot.getY()) + n * static_cast<float>(plot.getHeight());
    };
    g.setFont(juce::FontOptions(10.0f));
    for (float db : { 0.0f, -25.0f, -50.0f, -75.0f, -100.0f })
    {
        g.setColour(kGrid);
        g.drawHorizontalLine(juce::roundToInt(yOf(db)), static_cast<float>(plot.getX()), static_cast<float>(plot.getRight()));
        g.setColour(kMuted);
        g.drawText(juce::String(juce::roundToInt(db)) + (db <= -100.0f ? " dB" : ""), plot.getX() - 44, juce::roundToInt(yOf(db)) - 7, 40, 14,
                   juce::Justification::right);
    }
    const float colW = static_cast<float>(plot.getWidth()) / SmartGate::kBands;
    for (int k = 0; k < SmartGate::kBands; ++k)
    {
        const auto col = juce::Rectangle<float>(plot.getX() + k * colW + 10.0f, static_cast<float>(plot.getY()), colW - 20.0f,
                                                static_cast<float>(plot.getHeight()));
        g.setColour(kWell); g.fillRect(col);

        const float yN = yOf(shownNoise_[k]);
        g.setColour(kNoise.withAlpha(0.75f));
        g.fillRect(col.withTop(yN));
        g.setColour(juce::Colour(0xffcbd5e1));
        g.setFont(juce::FontOptions(10.0f));
        if (col.getBottom() - yN > 14.0f)
            g.drawText("noise " + juce::String(juce::roundToInt(shownNoise_[k])) + " dB", col.withTop(yN).withHeight(16.0f).reduced(6.0f, 0.0f).toNearestInt(),
                       juce::Justification::centredLeft);

        const float lv = shownLevel_[k];
        const float bw = std::min(50.0f, col.getWidth() * 0.32f);
        g.setColour(kCyan.withAlpha(0.85f));
        g.fillRect(juce::Rectangle<float>(col.getCentreX() - bw * 0.5f, yOf(lv), bw, col.getBottom() - yOf(lv)));

        g.setColour(kOrange);
        g.fillRect(col.getX(), yOf(shownThr_[k]) - 1.0f, col.getWidth(), 2.0f);

        const float cut = on ? -shownGain_[k] : 0.0f;
        if (cut > 0.2f)
        {
            const float h = cut / (kTopDb - kBottomDb) * col.getHeight();
            g.setColour(kCut.withAlpha(0.55f));
            g.fillRect(col.withHeight(h));
            g.setColour(juce::Colour(0xffe0e7ff));
            if (h > 14.0f)
                g.drawText("turned down " + juce::String(cut, 1) + " dB", col.withHeight(h).toNearestInt(), juce::Justification::centred);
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

    // signal flow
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
