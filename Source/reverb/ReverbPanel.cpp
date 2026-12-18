#include "ReverbPanel.h"

namespace tubforge::reverb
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
const juce::Colour kButton  { 0xff1d1d20 };
const char* const kKind = "Reverb Presets";
constexpr int kStockVersion = 2;     // 2: the recorded rooms (Decay and High decay against the recording)

struct Stock
{
    const char* name;
    int type;
    float time, size, pre, highDecay, mix, bass = 100.0f, lowCut = 90.0f, highCut = 12000.0f, width = 100.0f, early = 0.0f;
};
} // namespace

juce::StringArray presetIds()
{
    auto i = params::ids();
    i.removeString("rvOn");
    return i;
}

void seedStockPresets(juce::AudioProcessorValueTreeState&)
{
    const auto dir = presetstore::folder(kKind);
    const auto marker = dir.getChildFile("stock.txt");
    const int had = marker.loadFileAsString().trim().getIntValue();
    if (had >= kStockVersion) return;
    const Stock stock[] = {
        { "Small Room",       kRoom,    80.0f,  40.0f,  0.0f, 100.0f, 18.0f },
        { "Live Room",        kRoom,   125.0f,  65.0f,  2.0f, 105.0f, 22.0f },
        { "Studio Booth",     kStudio,  70.0f,  40.0f,  0.0f,  95.0f, 16.0f },
        { "Tracking Studio",  kStudio, 100.0f,  50.0f,  0.0f, 100.0f, 20.0f },
        { "Chamber Hall",     kHall,    75.0f,  40.0f,  8.0f, 100.0f, 22.0f },
        { "Concert Hall",     kHall,   100.0f,  50.0f, 12.0f, 100.0f, 26.0f },
        { "Cathedral Hall",   kHall,   180.0f,  85.0f, 20.0f, 105.0f, 28.0f, 115.0f },
        { "Arena",            kArena,   80.0f,  40.0f, 10.0f, 100.0f, 20.0f },
        { "Stadium",          kArena,  100.0f,  60.0f, 25.0f, 100.0f, 24.0f },
        { "Stadium Slapback", kArena,  110.0f,  80.0f, 40.0f,  95.0f, 22.0f, 100.0f, 90.0f, 12000.0f, 100.0f, 4.0f },
        { "Ambient Wash",     kHall,   200.0f, 100.0f, 40.0f,  90.0f, 35.0f, 100.0f, 200.0f, 8000.0f },
    };
    for (const auto& s : stock)
    {
        const auto f = dir.getChildFile(juce::String(s.name) + ".xml");
        // never overwrite one the player made; the stock ones of version 1 are rewritten (their values meant
        // something else on the modelled rooms)
        if (f.existsAsFile() && had == 0) continue;
        juce::XmlElement xml("TubeForgePreset");
        auto add = [&xml](const char* id, double v) {
            auto* e = xml.createNewChildElement("p");
            e->setAttribute("id", id);
            e->setAttribute("v", v);
        };
        add("rvType", s.type);      add("rvMix", s.mix);         add("rvTime", s.time);
        add("rvSize", s.size);      add("rvPreDelay", s.pre);    add("rvHighDecay", s.highDecay);
        add("rvBass", s.bass);      add("rvLowCut", s.lowCut);   add("rvHighCut", s.highCut);
        add("rvWidth", s.width);    add("rvEarly", s.early);
        xml.writeTo(f);
    }
    marker.replaceWithText(juce::String(kStockVersion));
}

ReverbPanel::ReverbPanel(juce::AudioProcessorValueTreeState& state, std::function<Display()> display, std::function<bool()> ready)
    : state_(state), displayFn_(std::move(display)), readyFn_(std::move(ready))
{
    seedStockPresets(state_);

    addChildComponent(onSwitch_);
    onSwitch_.setTooltip("Reverb on or off. Off = the rig passes untouched and the reverb uses no CPU.");
    onAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(state_, "rvOn", onSwitch_);

    const auto names = typeNames();
    // the recorded room behind each type, with its credit, in the tooltip
    juce::String tips[4];
    const char* what[] = { "A real room, recorded: close walls, short and dense.",
                           "A real recording studio's live room: even and controlled.",
                           "A real concert hall: wide, smooth and long.",
                           "The largest real space we have, with the slap echo of a stadium bowl: huge and distant." };
    for (int k = 0; k < 4; ++k)
    {
        tips[k] = what[k];
        if (const auto* r = recording(k)) tips[k] << "\n" << r->place << "\n" << r->credit;
    }
    for (int k = 0; k < 4; ++k)
    {
        auto& b = typeBtn_[static_cast<size_t>(k)];
        b.setButtonText(names[k].toUpperCase());
        b.setTooltip(tips[k]);
        b.setClickingTogglesState(false);
        b.setConnectedEdges((k > 0 ? juce::Button::ConnectedOnLeft : 0) | (k < 3 ? juce::Button::ConnectedOnRight : 0));
        b.onClick = [this, k] {
            if (auto* p = state_.getParameter("rvType"))
            {
                p->beginChangeGesture();
                p->setValueNotifyingHost(p->convertTo0to1(static_cast<float>(k)));
                p->endChangeGesture();
            }
            showType();
        };
        addAndMakeVisible(b);
    }

    presetRow_ = std::make_unique<PresetRow>(state_, presetIds(), kKind, "Reverb preset", false);
    addAndMakeVisible(*presetRow_);

    setupKnob(0, "MIX", "rvMix", "How much reverb. Up to 50 % the dry rig stays at full level; past it the dry rig goes down.");
    setupKnob(1, "DECAY", "rvTime", "How long the room rings, against the recording (100 % = as recorded). The graph shows the RT60 in seconds.");
    setupKnob(2, "SIZE", "rvSize", "Stretches the recorded room: bigger = reflections further apart, longer and deeper. 50 % = as recorded.");
    setupKnob(3, "PRE-DELAY", "rvPreDelay", "Extra time before the room answers (the room's own gap is kept): keeps the attack of the notes clear.");
    setupKnob(4, "HIGH DECAY", "rvHighDecay", "How long the highs ring against the recording: lower = softer walls, an audience. 100 % = as recorded.");
    setupKnob(5, "BASS DECAY", "rvBass", "How long the lows ring against the recording. 1.00x = as recorded.");
    setupKnob(6, "LOW CUT", "rvLowCut", "Takes the lows out of the reverb only (keeps palm mutes tight).");
    setupKnob(7, "HIGH CUT", "rvHighCut", "Takes the highs out of the reverb only (darker, further away).");
    setupKnob(8, "WIDTH", "rvWidth", "Stereo width of the reverb. 0 % = mono.");
    setupKnob(9, "EARLY", "rvEarly", "The level of the first reflections off the walls, compared to the tail.");
    showType();
}

ReverbPanel::~ReverbPanel() { stopTimer(); }

void ReverbPanel::visibilityChanged()
{
    if (isVisible()) { startTimerHz(10); timerCallback(); } else stopTimer();
}

void ReverbPanel::setupKnob(int k, const juce::String& name, const juce::String& id, const juce::String& tip)
{
    auto& s = knob_[static_cast<size_t>(k)];
    auto& l = label_[static_cast<size_t>(k)];
    s.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    s.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 110, 18);
    s.setColour(juce::Slider::rotarySliderFillColourId, k == 0 ? kOrange : kCyan);
    s.setColour(juce::Slider::rotarySliderOutlineColourId, kBorder);
    s.setColour(juce::Slider::thumbColourId, kText);
    s.setColour(juce::Slider::textBoxTextColourId, juce::Colour(0xffffb36b));
    s.setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    s.setTooltip(tip);
    addAndMakeVisible(s);
    l.setText(name, juce::dontSendNotification);
    l.setJustificationType(juce::Justification::centred);
    l.setFont(juce::FontOptions(11.5f, juce::Font::bold));
    l.setColour(juce::Label::textColourId, kText);
    addAndMakeVisible(l);
    att_[static_cast<size_t>(k)] = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(state_, id, s);
}

void ReverbPanel::showType()
{
    const int t = juce::roundToInt(state_.getRawParameterValue("rvType")->load());
    shownType_ = t;
    for (int k = 0; k < 4; ++k)
    {
        auto& b = typeBtn_[static_cast<size_t>(k)];
        const bool sel = k == t;
        b.setColour(juce::TextButton::buttonColourId, sel ? kOrange : kButton);
        b.setColour(juce::TextButton::textColourOffId, sel ? juce::Colour(0xff0c0c0d) : kText);
    }
}

void ReverbPanel::timerCallback()
{
    if (juce::roundToInt(state_.getRawParameterValue("rvType")->load()) != shownType_) showType();
    const bool on = state_.getRawParameterValue("rvOn")->load() > 0.5f;
    const bool ready = readyFn_ ? readyFn_() : false;
    auto d = displayFn_ ? displayFn_() : Display {};
    if (d.generation != shown_.generation || on != shownOn_ || ready != shownReady_)
    {
        shown_ = std::move(d);
        shownOn_ = on; shownReady_ = ready;
        repaint();
    }
}

void ReverbPanel::resized()
{
    auto area = getLocalBounds().reduced(16, 12);
    topBar_ = area.removeFromTop(44);
    area.removeFromTop(10);
    knobs_ = area.removeFromBottom(getHeight()<500?194:268);
    area.removeFromBottom(10);
    graph_ = area;

    auto t = topBar_.reduced(10, 8);
    onSwitch_.setBounds(t.removeFromLeft(48));
    t.removeFromLeft(86);                                     // "REVERB" painted here
    for (auto& b : typeBtn_) b.setBounds(t.removeFromLeft(78));
    presetRow_->setBounds(t.removeFromRight(250));

    auto k = knobs_.reduced(10, 8);
    const int gap = 14;                                       // keeps a row's values clear of the next row's names
    const int rowH = (k.getHeight() - gap) / 2;
    for (int row = 0; row < 2; ++row)
    {
        if (row > 0) k.removeFromTop(gap);
        auto r = k.removeFromTop(rowH);
        const int w = r.getWidth() / 5;
        for (int c = 0; c < 5; ++c)
        {
            const auto i = static_cast<size_t>(row * 5 + c);
            auto cell = r.removeFromLeft(w);
            label_[i].setBounds(cell.removeFromTop(18));
            knob_[i].setBounds(cell.withSizeKeepingCentre(std::min(cell.getWidth(), 120), cell.getHeight()));
        }
    }
}

void ReverbPanel::paint(juce::Graphics& g)
{
    for (auto r : { topBar_, graph_, knobs_ })
    {
        g.setColour(kPanel);
        g.fillRoundedRectangle(r.toFloat(), 8.0f);
        g.setColour(kBorder);
        g.drawRoundedRectangle(r.toFloat().reduced(0.5f), 8.0f, 1.0f);
    }
    g.setColour(kText);
    g.setFont(juce::FontOptions(15.0f, juce::Font::bold));
    g.drawText("REVERB", topBar_.reduced(10, 0).withTrimmedLeft(0).withWidth(84), juce::Justification::centredLeft);

    // ---- the room's decay
    auto gr = graph_.reduced(14, 10);
    g.setColour(kMuted);
    g.setFont(juce::FontOptions(12.0f));
    juce::String head = "Room decay";
    if (!shownOn_) head << "  -  off: turn it on to hear the room";
    else if (!shownReady_) head << "  -  building the room...";
    else if (shown_.lengthS > 0.0) head << "  -  " << juce::String(shown_.lengthS, 1) << " s impulse response";
    g.drawText(head, gr.removeFromTop(18), juce::Justification::centredLeft);
    gr.removeFromTop(6);

    auto bars = gr.removeFromRight(250);
    gr.removeFromRight(16);
    auto plot = gr.withTrimmedLeft(34).withTrimmedBottom(18).toFloat();
    g.setColour(kWell);
    g.fillRoundedRectangle(plot, 4.0f);

    const float lenS = static_cast<float>(std::max(0.1, shown_.lengthS));
    auto xOf = [&](float s) { return plot.getX() + plot.getWidth() * s / lenS; };
    auto yOf = [&](float db) { return plot.getY() + plot.getHeight() * juce::jlimit(0.0f, 1.0f, -db / 80.0f); };
    g.setFont(juce::FontOptions(10.5f));
    for (int db = 0; db >= -80; db -= 20)
    {
        g.setColour(kGrid);
        g.drawHorizontalLine(juce::roundToInt(yOf(static_cast<float>(db))), plot.getX(), plot.getRight());
        g.setColour(kMuted);
        g.drawText(juce::String(db), juce::Rectangle<float>(plot.getX() - 34.0f, yOf(static_cast<float>(db)) - 7.0f, 30.0f, 14.0f),
                   juce::Justification::centredRight);
    }
    const float stepS = lenS > 8.0f ? 2.0f : lenS > 4.0f ? 1.0f : lenS > 1.5f ? 0.5f : lenS > 0.6f ? 0.2f : 0.1f;
    for (float s = 0.0f; s <= lenS + 1e-3f; s += stepS)
    {
        g.setColour(kGrid);
        g.drawVerticalLine(juce::roundToInt(xOf(s)), plot.getY(), plot.getBottom());
        g.setColour(kMuted);
        g.drawText(juce::String(s, stepS < 1.0f ? 1 : 0) + " s", juce::Rectangle<float>(xOf(s) - 24.0f, plot.getBottom() + 2.0f, 48.0f, 14.0f),
                   juce::Justification::centred);
    }
    if (!shown_.envelopeDb.empty())
    {
        juce::Path p;
        p.startNewSubPath(plot.getX(), plot.getBottom());
        for (size_t i = 0; i < shown_.envelopeDb.size(); ++i)
            p.lineTo(xOf(0.01f * static_cast<float>(i)), yOf(shown_.envelopeDb[i]));
        p.lineTo(xOf(0.01f * static_cast<float>(shown_.envelopeDb.size())), plot.getBottom());
        p.closeSubPath();
        const auto c = shownOn_ ? kCyan : kMuted;
        g.setColour(c.withAlpha(0.18f));
        g.fillPath(p);
        g.setColour(c);
        g.strokePath(p, juce::PathStrokeType(1.4f));
    }

    // ---- how long each octave rings
    g.setColour(kWell);
    auto bp = bars.withTrimmedBottom(18).toFloat();
    g.fillRoundedRectangle(bp, 4.0f);
    const char* band[] = { "125", "250", "500", "1k", "2k", "4k", "8k" };
    float maxRt = 0.5f;
    for (float v : shown_.decayPerBand) maxRt = std::max(maxRt, v);
    const float colW = bp.getWidth() / 7.0f;
    g.setFont(juce::FontOptions(10.5f));
    for (int b = 0; b < 7; ++b)
    {
        const float v = shown_.decayPerBand[static_cast<size_t>(b)];
        const float h = (bp.getHeight() - 16.0f) * v / maxRt;
        auto col = juce::Rectangle<float>(bp.getX() + b * colW + 6.0f, bp.getBottom() - h, colW - 12.0f, h);
        g.setColour((shownOn_ ? kOrange : kMuted).withAlpha(0.85f));
        g.fillRoundedRectangle(col, 2.0f);
        g.setColour(kMuted);
        g.drawText(band[b], juce::Rectangle<float>(bp.getX() + b * colW, bp.getBottom() + 2.0f, colW, 14.0f), juce::Justification::centred);
        if (v > 0.0f)
        {
            g.setColour(kText);
            g.drawText(juce::String(v, v < 10.0f ? 1 : 0), juce::Rectangle<float>(bp.getX() + b * colW, col.getY() - 15.0f, colW, 14.0f),
                       juce::Justification::centred);
        }
    }
}
} // namespace tubforge::reverb
