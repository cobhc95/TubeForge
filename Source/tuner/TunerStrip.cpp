#include "TunerStrip.h"
#include "../TubeLook.h"

namespace tubforge
{
namespace
{
const juce::Colour kWell   { 0xff070707 };
const juce::Colour kBorder { 0xff2a2a2f };
const juce::Colour kText   { 0xfff1f5f9 };
const juce::Colour kMuted  { 0xff8a8a92 };
const juce::Colour kGreen  { 0xff22c55e };
const juce::Colour kOrange { 0xfff97316 };
const char* kNames[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };

// The settings box: listening window (with guitar / 7-8 string / bass shortcuts) and the reference A4
class TunerSettings : public juce::Component
{
public:
    explicit TunerSettings(juce::ValueTree s) : s_(s)
    {
        setLookAndFeel(&lnf_.getObject());          // a call-out box is not inside the editor: it needs the look itself
        title_.setText("TUNER", juce::dontSendNotification);
        title_.setFont(juce::FontOptions(12.0f, juce::Font::bold));
        title_.setColour(juce::Label::textColourId, kText);
        addAndMakeVisible(title_);

        winLbl_.setText("Listening window", juce::dontSendNotification);
        a4Lbl_.setText("Reference A4", juce::dontSendNotification);
        for (auto* l : { &winLbl_, &a4Lbl_ })
        {
            l->setFont(juce::FontOptions(11.5f));
            l->setColour(juce::Label::textColourId, kMuted);
            addAndMakeVisible(*l);
        }

        win_.setSliderStyle(juce::Slider::LinearHorizontal);
        win_.setRange(20.0, 200.0, 1.0);
        win_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 62, 20);
        win_.setTextValueSuffix(" ms");
        win_.setValue(static_cast<double>(s_.getProperty("tunerWindowMs", TunerStrip::kDefaultWindowMs)), juce::dontSendNotification);
        win_.onValueChange = [this] { s_.setProperty("tunerWindowMs", win_.getValue(), nullptr); };

        a4_.setSliderStyle(juce::Slider::LinearHorizontal);
        a4_.setRange(430.0, 450.0, 0.5);
        a4_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 62, 20);
        a4_.setTextValueSuffix(" Hz");
        a4_.setValue(static_cast<double>(s_.getProperty("tunerA4", TunerStrip::kDefaultA4)), juce::dontSendNotification);
        a4_.onValueChange = [this] { s_.setProperty("tunerA4", a4_.getValue(), nullptr); };
        a4_.setDoubleClickReturnValue(true, TunerStrip::kDefaultA4);

        for (auto* sl : { &win_, &a4_ })
        {
            sl->setColour(juce::Slider::trackColourId, kOrange);
            sl->setColour(juce::Slider::backgroundColourId, kBorder);
            sl->setColour(juce::Slider::thumbColourId, kText);
            sl->setColour(juce::Slider::textBoxTextColourId, kText);
            sl->setColour(juce::Slider::textBoxOutlineColourId, kBorder);
            addAndMakeVisible(*sl);
        }

        const std::pair<juce::TextButton*, double> presets[] = { { &guitar_, 40.0 }, { &ext_, 70.0 }, { &bass_, 120.0 } };
        for (auto [b, ms] : presets)
        {
            b->setColour(juce::TextButton::buttonColourId, juce::Colour(0xff1d1d20));
            b->setColour(juce::TextButton::textColourOffId, kText);
            b->onClick = [this, ms] { win_.setValue(ms); };
            addAndMakeVisible(*b);
        }
        guitar_.setTooltip("40 ms: guitar in standard and drop tunings");
        ext_.setTooltip("70 ms: 7 and 8-string guitars, very low tunings");
        bass_.setTooltip("120 ms: bass guitar (down to low B and below)");

        note_.setText("Longer = steadier and finds lower notes. Shorter = reacts faster. Listens to your DI.", juce::dontSendNotification);
        note_.setFont(juce::FontOptions(11.0f));
        note_.setColour(juce::Label::textColourId, kMuted);
        addAndMakeVisible(note_);
        setSize(300, 196);
    }
    ~TunerSettings() override { setLookAndFeel(nullptr); }

    void paint(juce::Graphics& g) override { g.fillAll(juce::Colour(0xff1d1d20)); }

    void resized() override
    {
        auto r = getLocalBounds().reduced(12, 10);
        title_.setBounds(r.removeFromTop(20));
        r.removeFromTop(4);
        winLbl_.setBounds(r.removeFromTop(18));
        win_.setBounds(r.removeFromTop(24));
        auto row = r.removeFromTop(26).reduced(0, 2);
        const int w = row.getWidth() / 3;
        guitar_.setBounds(row.removeFromLeft(w).reduced(2, 0));
        ext_.setBounds(row.removeFromLeft(w).reduced(2, 0));
        bass_.setBounds(row.reduced(2, 0));
        r.removeFromTop(6);
        a4Lbl_.setBounds(r.removeFromTop(18));
        a4_.setBounds(r.removeFromTop(24));
        note_.setBounds(r);
    }

private:
    juce::ValueTree s_;
    juce::Label title_, winLbl_, a4Lbl_, note_;
    juce::Slider win_, a4_;
    juce::TextButton guitar_ { "Guitar" }, ext_ { "7/8-string" }, bass_ { "Bass" };
    juce::SharedResourcePointer<tubforge::look::TubeLookAndFeel> lnf_;
};
} // namespace

std::unique_ptr<juce::Component> createTunerSettings(juce::ValueTree settings) { return std::make_unique<TunerSettings>(settings); }

void GearButton::paintButton(juce::Graphics& g, bool over, bool down)
{
    auto c = getLocalBounds().toFloat().getCentre();
    const float R = std::min(getWidth(), getHeight()) * 0.38f, r = R * 0.72f;
    juce::Path p;
    for (int i = 0; i < 16; ++i)                     // 8 teeth
    {
        const float a0 = juce::MathConstants<float>::twoPi * i / 16.0f, a1 = juce::MathConstants<float>::twoPi * (i + 1) / 16.0f;
        const float rr = (i % 2 == 0) ? R : r;
        const auto pt = [&](float a) { return juce::Point<float>(c.x + rr * std::sin(a), c.y - rr * std::cos(a)); };
        if (i == 0) p.startNewSubPath(pt(a0)); else p.lineTo(pt(a0));
        p.lineTo(pt(a1));
    }
    p.closeSubPath();
    p.addEllipse(c.x - r * 0.42f, c.y - r * 0.42f, r * 0.84f, r * 0.84f);
    p.setUsingNonZeroWinding(false);
    g.setColour(down ? kText : over ? kText.withAlpha(0.85f) : kMuted);
    g.fillPath(p);
}

TunerStrip::TunerStrip(Reader reader, std::function<double()> sampleRate, juce::ValueTree settings)
    : reader_(std::move(reader)), rate_(std::move(sampleRate)), settings_(settings)
{
    gear_.setTooltip("Tuner settings: listening window (guitar or bass) and reference A4");
    gear_.onClick = [this] { showSettings(); };
    addAndMakeVisible(gear_);
    startTimerHz(30);
}

TunerStrip::~TunerStrip() { stopTimer(); }

double TunerStrip::windowMs() const
{
    return juce::jlimit(20.0, 200.0, static_cast<double>(settings_.getProperty("tunerWindowMs", kDefaultWindowMs)));
}

double TunerStrip::a4() const
{
    return juce::jlimit(430.0, 450.0, static_cast<double>(settings_.getProperty("tunerA4", kDefaultA4)));
}

void TunerStrip::showSettings()
{
    juce::CallOutBox::launchAsynchronously(createTunerSettings(settings_), gear_.getScreenBounds(), nullptr);
}

void TunerStrip::resized()
{
    gear_.setBounds(getWidth() - 28, (getHeight() - 22) / 2, 22, 22);
}

void TunerStrip::timerCallback()
{
    const double sr = rate_ ? rate_() : 0.0;
    if (sr < 8000.0) return;
    const int n = static_cast<int>(sr * windowMs() / 1000.0);
    win_.resize(static_cast<size_t>(n));
    const int got = reader_ ? reader_(win_.data(), n) : 0;
    const double now = juce::Time::getMillisecondCounterHiRes();
    bool heard = false;
    if (got == n)
    {
        const auto r = detector_.detect(win_.data(), n, sr);
        if (r.clarity >= 0.8f && r.levelDb > -62.0f && r.hz > 15.0f && r.hz < 1500.0f)
        {
            recent_[recentN_ % 3] = r.hz;
            ++recentN_;
            float hz = r.hz;
            if (recentN_ >= 3)                         // median of the last three: no one-off octave jumps
            {
                float a = recent_[0], b = recent_[1], c = recent_[2];
                hz = std::max(std::min(a, b), std::min(std::max(a, b), c));
            }
            const double midi = 69.0 + 12.0 * std::log2(hz / a4());
            const int nn = static_cast<int>(std::lround(midi));
            const float c = static_cast<float>((midi - nn) * 100.0);
            cents_ = (nn == note_ && live_) ? cents_ + 0.4f * (c - cents_) : c;
            note_ = nn;
            hz_ = hz;
            lastHeardMs_ = now;
            heard = true;
        }
    }
    if (!heard) recentN_ = 0;
    const bool wasLive = live_;
    live_ = heard;
    if (heard || wasLive || now - lastHeardMs_ < 1600.0) repaint();
}

void TunerStrip::paint(juce::Graphics& g)
{
    auto b = getLocalBounds().toFloat().reduced(0.5f);
    const double age = juce::Time::getMillisecondCounterHiRes() - lastHeardMs_;
    const bool show = note_ >= 0 && age < 1500.0;
    const bool inTune = show && std::abs(cents_) <= 3.0f;
    g.setColour(kWell);
    g.fillRoundedRectangle(b, 6.0f);
    g.setColour(inTune && live_ ? kGreen : kBorder);
    g.drawRoundedRectangle(b, 6.0f, 1.0f);

    const auto noteArea = juce::Rectangle<float>(b.getX() + 6.0f, b.getY(), 46.0f, b.getHeight());
    const auto bar = juce::Rectangle<float>(noteArea.getRight() + 4.0f, b.getY() + 14.0f, b.getRight() - 36.0f - noteArea.getRight() - 4.0f, 6.0f);
    g.setColour(kBorder);
    g.fillRoundedRectangle(bar, 3.0f);
    g.setColour(kMuted);
    g.drawVerticalLine(juce::roundToInt(bar.getCentreX()), bar.getY() - 4.0f, bar.getBottom() + 4.0f);

    if (!show)
    {
        g.setColour(kMuted.withAlpha(0.6f));
        g.setFont(juce::FontOptions(24.0f, juce::Font::bold));
        g.drawText(juce::String::fromUTF8("\xe2\x80\x93"), noteArea, juce::Justification::centred);
        g.setFont(juce::FontOptions(10.0f));
        g.drawText("play a string", bar.withY(bar.getBottom() + 4.0f).withHeight(14.0f), juce::Justification::centredLeft);
        return;
    }

    const auto col = (inTune ? kGreen : std::abs(cents_) > 15.0f ? kOrange : kText).withAlpha(live_ ? 1.0f : 0.45f);
    const juce::String name = kNames[((note_ % 12) + 12) % 12];
    const int octave = note_ / 12 - 1;
    g.setColour(col);
    g.setFont(juce::FontOptions(26.0f, juce::Font::bold));
    const float nw = juce::GlyphArrangement::getStringWidth(juce::Font(juce::FontOptions(26.0f, juce::Font::bold)), name);
    const float nx = noteArea.getCentreX() - (nw + 8.0f) * 0.5f;
    g.drawText(name, juce::Rectangle<float>(nx, b.getY(), nw + 2.0f, b.getHeight()), juce::Justification::centredLeft);
    g.setColour(kMuted.withAlpha(live_ ? 1.0f : 0.45f));
    g.setFont(juce::FontOptions(11.0f));
    g.drawText(juce::String(octave), juce::Rectangle<float>(nx + nw + 1.0f, b.getCentreY(), 14.0f, 14.0f), juce::Justification::centredLeft);

    const float x = bar.getCentreX() + juce::jlimit(-1.0f, 1.0f, cents_ / 50.0f) * bar.getWidth() * 0.5f;
    g.setColour(col);
    g.fillRoundedRectangle(x - 2.0f, bar.getY() - 3.0f, 4.0f, bar.getHeight() + 6.0f, 1.0f);

    g.setColour(kMuted.withAlpha(live_ ? 1.0f : 0.45f));
    g.setFont(juce::FontOptions(10.0f));
    const auto txt = bar.withY(bar.getBottom() + 4.0f).withHeight(14.0f);
    const int c = juce::roundToInt(cents_);
    g.drawText((c > 0 ? "+" : "") + juce::String(c) + " cents", txt, juce::Justification::centredLeft);
    g.drawText(juce::String(hz_, 1) + " Hz", txt, juce::Justification::centredRight);
}

} // namespace tubforge
