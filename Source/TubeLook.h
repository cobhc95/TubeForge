#pragma once
// TubeForge's look: a black amp faceplate with orange lamps.  Brushed black buttons, orange for the main action,
// knurled knobs with a glowing pointer, tabs that light up, dark wells for the lists, tube meters.
// A control marked "classic" (getProperties().set("classic", true)) keeps JUCE's plain look: the DI and song
// section keeps its original appearance.  A tab is marked "tab", and "tabOn" when it is chosen.
#include <juce_gui_basics/juce_gui_basics.h>

namespace tubforge::look
{
inline const juce::Colour kBg      { 0xff0c0c0d };
inline const juce::Colour kPanel   { 0xff141416 };
inline const juce::Colour kBorder  { 0xff2a2a2f };
inline const juce::Colour kWell    { 0xff0a0a0b };
inline const juce::Colour kOrange  { 0xfff97316 };
inline const juce::Colour kGlow    { 0xffff8a1f };
inline const juce::Colour kAmber   { 0xffffb36b };
inline const juce::Colour kText    { 0xfff1f5f9 };
inline const juce::Colour kMuted   { 0xff8a8a92 };

// the lettering of every button: bold, spaced, sized by the button's height
inline juce::Font buttonFont(int buttonHeight)
{
    return juce::Font(juce::FontOptions(juce::jmin(11.5f, static_cast<float>(buttonHeight) * 0.5f), juce::Font::bold))
        .withExtraKerningFactor(0.06f);
}

inline bool isClassic(const juce::Component& c) { return static_cast<bool>(c.getProperties()["classic"]); }

// a vacuum tube as a level meter: the glass, the glow of the valve (0..1) and the pins; red when clipping
inline void drawTubeMeter(juce::Graphics& g, juce::Rectangle<float> r, float level, bool clipping)
{
    const float pinH = juce::jmax(2.0f, r.getHeight() * 0.12f);
    auto glass = r.withTrimmedBottom(pinH);
    juce::Path p;
    const float rad = glass.getWidth() * 0.45f;
    p.addRoundedRectangle(glass.getX(), glass.getY(), glass.getWidth(), glass.getHeight(), rad, rad, true, true, false, false);
    g.setColour(juce::Colour(0xff101012));
    g.fillPath(p);

    const float a = juce::jlimit(0.0f, 1.0f, level);
    if (a > 0.02f)
    {
        const auto hot = clipping ? juce::Colour(0xffff3b1f) : kGlow;
        // the halo around the glass
        for (int i = 3; i >= 1; --i)
        {
            g.setColour(hot.withAlpha(0.10f * a));
            g.fillRoundedRectangle(glass.expanded(1.5f * static_cast<float>(i)), rad + 1.5f * static_cast<float>(i));
        }
        const auto c = glass.getCentre().translated(0.0f, glass.getHeight() * 0.18f);
        juce::ColourGradient grad(juce::Colour(0xffffd696).withAlpha(a), c.x, c.y,
                                  juce::Colour(0xff3c1400).withAlpha(0.0f), c.x + glass.getWidth() * 0.62f, c.y, true);
        grad.addColour(0.38, hot.withAlpha(a));
        grad.addColour(0.78, juce::Colour(0xff3c1400).withAlpha(0.9f * a));
        g.saveState();
        g.reduceClipRegion(p);
        g.setGradientFill(grad);
        g.fillRect(glass);
        // the plate inside the glass
        g.setColour(juce::Colours::black.withAlpha(0.35f));
        g.drawRect(glass.reduced(glass.getWidth() * 0.28f, glass.getHeight() * 0.22f), 1.0f);
        g.restoreState();
    }
    else
    {
        g.setColour(juce::Colours::black.withAlpha(0.4f));
        g.drawRect(glass.reduced(glass.getWidth() * 0.28f, glass.getHeight() * 0.22f), 1.0f);
    }
    // a highlight on the glass and its edge
    g.setColour(juce::Colours::white.withAlpha(0.10f));
    g.fillRoundedRectangle(glass.getX() + glass.getWidth() * 0.18f, glass.getY() + rad * 0.5f, 1.6f, glass.getHeight() * 0.45f, 0.8f);
    g.setColour(a > 0.02f ? juce::Colour(0xff8a6a4a) : juce::Colour(0xff6b6b72));
    g.strokePath(p, juce::PathStrokeType(1.0f));
    // the base
    g.setColour(juce::Colour(0xff2c2c31));
    g.fillRoundedRectangle(r.getX() - 1.5f, glass.getBottom(), r.getWidth() + 3.0f, pinH, 1.0f);
}

// a tube meter's state: the glow follows the level and fades; the number holds the peak for a moment
struct TubeMeterState
{
    float glow = 0.0f, holdDb = -100.0f, shownDb = -60.0f;
    int ticks = 0;
    void push(float db, int holdTicks)              // call at the meter's refresh rate
    {
        glow = juce::jmax(juce::jlimit(0.0f, 1.0f, (db + 54.0f) / 54.0f), glow - 0.06f);
        holdDb = juce::jmax(holdDb, db);
        if (++ticks >= holdTicks)
        {
            ticks = 0;
            shownDb = juce::jmax(-60.0f, holdDb);
            holdDb = -100.0f;
        }
    }
};

// one meter: its label, its tube and its peak in dB, in one row
inline void drawMeterRow(juce::Graphics& g, juce::Rectangle<float> r, const juce::String& label, const TubeMeterState& m,
                         float labelW = 28.0f)
{
    const bool clip = m.shownDb > -0.5f;
    g.setColour(kMuted);
    g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)).withExtraKerningFactor(0.1f));
    g.drawText(label, r.removeFromLeft(labelW), juce::Justification::centredLeft);
    const float th = juce::jmin(r.getHeight(), 17.0f);
    drawTubeMeter(g, r.removeFromLeft(th * 0.58f).withSizeKeepingCentre(th * 0.58f, th), m.glow, clip);
    r.removeFromLeft(7.0f);
    g.setColour(clip ? juce::Colour(0xffff3b1f) : (m.shownDb > -59.5f ? kAmber : kMuted));
    g.setFont(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 11.0f, juce::Font::bold));
    g.drawText(m.shownDb > -59.5f ? juce::String(m.shownDb, 1) + " dB" : juce::String::fromUTF8("\xe2\x80\x93 dB"),
               r, juce::Justification::centredLeft);
}

// the frame the meters (and the tuner) sit in
inline void drawWell(juce::Graphics& g, juce::Rectangle<float> r)
{
    g.setColour(juce::Colour(0xff070707));
    g.fillRoundedRectangle(r, 4.0f);
    g.setColour(kBorder);
    g.drawRoundedRectangle(r.reduced(0.5f), 4.0f, 1.0f);
}

// a small button with a refresh icon before its text: CHECK UPDATE in the header
class RefreshButton final : public juce::TextButton
{
public:
    using juce::TextButton::TextButton;
    void paintButton(juce::Graphics& g, bool over, bool down) override
    {
        getLookAndFeel().drawButtonBackground(g, *this, findColour(juce::TextButton::buttonColourId), over, down);
        const auto font = juce::Font(juce::FontOptions(9.5f, juce::Font::bold)).withExtraKerningFactor(0.05f);
        const auto label = getButtonText().toUpperCase();
        const float tw = juce::GlyphArrangement::getStringWidth(font, label);
        const float is = 10.0f;
        auto c = getLocalBounds().toFloat().withSizeKeepingCentre(juce::jmin(is + 5.0f + tw, (float) getWidth() - 8.0f), (float) getHeight());
        auto ic = c.removeFromLeft(is).withSizeKeepingCentre(is, is);
        juce::Path p;                                       // a circle almost closed, its arrowhead at the gap
        const float cx = ic.getCentreX(), cy = ic.getCentreY(), rr = is * 0.4f;
        p.addCentredArc(cx, cy, rr, rr, 0.0f, 0.5f, juce::MathConstants<float>::twoPi - 0.2f, true);
        g.setColour(kGlow);
        g.strokePath(p, juce::PathStrokeType(1.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        const float ax = cx + rr * std::sin(-0.2f), ay = cy - rr * std::cos(-0.2f);
        juce::Path head;
        head.addTriangle(ax - 2.6f, ay - 2.6f, ax + 1.8f, ay, ax - 2.6f, ay + 2.6f);
        g.fillPath(head);
        g.setColour(findColour(juce::TextButton::textColourOffId));
        g.setFont(font);
        g.drawFittedText(label, c.withTrimmedLeft(5.0f).toNearestInt(), juce::Justification::centredLeft, 1, 0.8f);
    }
};

class TubeLookAndFeel : public juce::LookAndFeel_V4
{
public:
    TubeLookAndFeel()
    {
        setColour(juce::PopupMenu::backgroundColourId, kPanel);
        setColour(juce::PopupMenu::textColourId, kText);
        setColour(juce::PopupMenu::highlightedBackgroundColourId, kOrange.withAlpha(0.85f));
        setColour(juce::PopupMenu::highlightedTextColourId, juce::Colours::black);
        setColour(juce::ComboBox::arrowColourId, kGlow);
        setColour(juce::ComboBox::outlineColourId, juce::Colour(0xff2e2e33));
        setColour(juce::ScrollBar::thumbColourId, juce::Colour(0xff3a3a40));
        setColour(juce::TooltipWindow::backgroundColourId, juce::Colour(0xff1d1d20));
        setColour(juce::TooltipWindow::textColourId, kText);
        setColour(juce::TooltipWindow::outlineColourId, kBorder);
        setColour(juce::AlertWindow::backgroundColourId, kPanel);
        setColour(juce::ResizableWindow::backgroundColourId, kBg);
    }

    static bool isAccent(juce::Colour c)
    {
        const float h = c.getHue();
        return c.getSaturation() > 0.6f && c.getBrightness() > 0.6f && h > 0.03f && h < 0.13f;
    }

    void drawButtonBackground(juce::Graphics& g, juce::Button& b, const juce::Colour& bg, bool over, bool down) override
    {
        if (isClassic(b)) { LookAndFeel_V4::drawButtonBackground(g, b, bg, over, down); return; }
        auto r = b.getLocalBounds().toFloat().reduced(0.5f);

        if (static_cast<bool>(b.getProperties()["tab"]))
        {
            const bool on = static_cast<bool>(b.getProperties()["tabOn"]);
            if (over && !on)
            {
                g.setColour(juce::Colours::white.withAlpha(0.04f));
                g.fillRoundedRectangle(r, 3.0f);
            }
            if (on)
            {
                const auto line = juce::Rectangle<float>(r.getX() + 4.0f, r.getBottom() - 2.5f, r.getWidth() - 8.0f, 2.0f);
                for (int i = 3; i >= 1; --i)
                {
                    g.setColour(kGlow.withAlpha(0.10f));
                    g.fillRoundedRectangle(line.expanded(static_cast<float>(i) * 1.5f, static_cast<float>(i)), 2.0f);
                }
                g.setColour(kGlow);
                g.fillRoundedRectangle(line, 1.0f);
            }
            return;
        }

        const bool accent = isAccent(bg);
        juce::Colour top, bottom, edge;
        if (accent)
        {
            top = juce::Colour(0xffff9a3c); bottom = juce::Colour(0xffe2690f); edge = kAmber;
        }
        else if (bg.getSaturation() > 0.35f)            // a coloured button (a red one): its colour, shaded
        {
            top = bg.brighter(0.18f); bottom = bg.darker(0.35f); edge = bg.brighter(0.35f);
        }
        else
        {
            top = juce::Colour(0xff28282c); bottom = juce::Colour(0xff17171a); edge = juce::Colour(0xff3a3a40);
        }
        if (over) { edge=kGlow; top = top.brighter(0.10f); bottom = bottom.brighter(0.10f); }
        if (down) std::swap(top, bottom);
        if (!b.isEnabled()) { top = top.withMultipliedAlpha(0.5f); bottom = bottom.withMultipliedAlpha(0.5f); }

        g.setGradientFill(juce::ColourGradient(top, 0.0f, r.getY(), bottom, 0.0f, r.getBottom(), false));
        g.fillRoundedRectangle(r, 3.0f);
        g.setColour(edge);
        g.drawRoundedRectangle(r, 3.0f, 1.0f);
        g.setColour(juce::Colours::black.withAlpha(0.6f));                  // the shadow of the lower edge
        g.drawLine(r.getX() + 3.0f, r.getBottom(), r.getRight() - 3.0f, r.getBottom(), 1.0f);
    }

    juce::Font getTextButtonFont(juce::TextButton& b, int buttonHeight) override
    {
        if (isClassic(b)) return LookAndFeel_V4::getTextButtonFont(b, buttonHeight);
        return buttonFont(buttonHeight);
    }

    void drawButtonText(juce::Graphics& g, juce::TextButton& b, bool over, bool down) override
    {
        if (isClassic(b)) { LookAndFeel_V4::drawButtonText(g, b, over, down); return; }
        g.setFont(getTextButtonFont(b, b.getHeight()));
        juce::Colour c;
        if (static_cast<bool>(b.getProperties()["tab"]))
            c = static_cast<bool>(b.getProperties()["tabOn"]) ? juce::Colours::white : (over ? kText.withAlpha(0.8f) : kMuted);
        else if (isAccent(b.findColour(juce::TextButton::buttonColourId)))
            c = juce::Colour(0xff2a1000);
        else
            c = b.findColour(b.getToggleState() ? juce::TextButton::textColourOnId : juce::TextButton::textColourOffId);
        g.setColour(b.isEnabled() ? c : c.withMultipliedAlpha(0.5f));
        g.drawFittedText(b.getButtonText().toUpperCase(), b.getLocalBounds().reduced(4, 2), juce::Justification::centred, 1, 0.7f);
    }

    void drawRotarySlider(juce::Graphics& g, int x, int y, int w, int h, float pos, float start, float end,
                          juce::Slider& s) override
    {
        if (isClassic(s)) { LookAndFeel_V4::drawRotarySlider(g, x, y, w, h, pos, start, end, s); return; }
        const auto area = juce::Rectangle<float>(static_cast<float>(x), static_cast<float>(y), static_cast<float>(w),
                                                 static_cast<float>(h)).reduced(2.0f);
        const float R = juce::jmin(area.getWidth(), area.getHeight()) * 0.5f;
        const auto c = area.getCentre();
        const float angle = start + pos * (end - start);
        const float rk = R * 0.80f;

        if(s.isEnabled() && s.isMouseOverOrDragging(true))
        {
            g.setColour(kGlow.withAlpha(.75f));
            g.drawEllipse(c.x-rk-1,c.y-rk-1,2*rk+2,2*rk+2,1.4f);
        }
        // the scale: dots around the knob, lit up to the value
        for (int i = 0; i <= 10; ++i)
        {
            const float t = static_cast<float>(i) / 10.0f;
            const float a = start + t * (end - start);
            const auto pt = c.getPointOnCircumference(R * 0.95f, a);
            g.setColour(t <= pos + 1e-4f && s.isEnabled() ? kGlow : juce::Colour(0xff3a3a40));
            g.fillEllipse(pt.x - 1.3f, pt.y - 1.3f, 2.6f, 2.6f);
        }

        // knurled skirt
        g.setColour(juce::Colour(0xff050506));
        g.fillEllipse(c.x - rk - 1.5f, c.y - rk - 1.5f, 2.0f * rk + 3.0f, 2.0f * rk + 3.0f);
        g.setColour(juce::Colour(0xff1a1a1d));
        g.fillEllipse(c.x - rk, c.y - rk, 2.0f * rk, 2.0f * rk);
        g.setColour(juce::Colour(0xff2e2e33));
        for (int i = 0; i < 40; ++i)
        {
            const float a = juce::MathConstants<float>::twoPi * static_cast<float>(i) / 40.0f + angle;
            g.drawLine(juce::Line<float>(c.getPointOnCircumference(rk * 0.76f, a), c.getPointOnCircumference(rk * 0.98f, a)), 1.2f);
        }
        // the cap
        const float rc = rk * 0.70f;
        juce::ColourGradient cap(juce::Colour(0xff45454b), c.x - rc * 0.5f, c.y - rc * 0.6f,
                                 juce::Colour(0xff151517), c.x + rc * 0.6f, c.y + rc * 0.8f, false);
        g.setGradientFill(cap);
        g.fillEllipse(c.x - rc, c.y - rc, 2.0f * rc, 2.0f * rc);
        g.setColour(juce::Colour(0xff3a3a40));
        g.drawEllipse(c.x - rc, c.y - rc, 2.0f * rc, 2.0f * rc, 1.0f);

        // the pointer, glowing
        const auto p0 = c.getPointOnCircumference(rc * 0.30f, angle), p1 = c.getPointOnCircumference(rc * 0.92f, angle);
        const auto lit = s.isEnabled() ? kGlow : juce::Colour(0xff55555c);
        g.setColour(lit.withAlpha(0.25f));
        g.drawLine(juce::Line<float>(p0, p1), 5.5f);
        g.setColour(lit);
        g.drawLine(juce::Line<float>(p0, p1), 2.6f);
    }

    void drawComboBox(juce::Graphics& g, int w, int h, bool down, int bx, int by, int bw, int bh, juce::ComboBox& box) override
    {
        if (isClassic(box)) { LookAndFeel_V4::drawComboBox(g, w, h, down, bx, by, bw, bh, box); return; }
        const auto r = juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h)).reduced(0.5f);
        const bool hover=box.isEnabled() && (box.isMouseOver(true)||down||box.isPopupActive());
        g.setColour(hover ? kWell.brighter(.12f) : kWell);
        g.fillRoundedRectangle(r, 3.0f);
        g.setColour(hover ? kGlow : box.hasKeyboardFocus(true) ? kOrange.withAlpha(0.6f) : juce::Colour(0xff2e2e33));
        g.drawRoundedRectangle(r, 3.0f, 1.0f);
        juce::Path arrow;
        const float ax = static_cast<float>(w) - 16.0f, ay = static_cast<float>(h) * 0.5f;
        arrow.startNewSubPath(ax - 4.0f, ay - 2.0f);
        arrow.lineTo(ax, ay + 2.0f);
        arrow.lineTo(ax + 4.0f, ay - 2.0f);
        g.setColour(box.isEnabled() ? kGlow : kMuted);
        g.strokePath(arrow, juce::PathStrokeType(1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    void drawTickBox(juce::Graphics& g, juce::Component& c, float x, float y, float w, float h, bool ticked,
                     bool enabled, bool over, bool down) override
    {
        if (isClassic(c)) { LookAndFeel_V4::drawTickBox(g, c, x, y, w, h, ticked, enabled, over, down); return; }
        const auto r = juce::Rectangle<float>(x, y, w, h).reduced(1.0f);
        if (ticked)
        {
            g.setColour(kOrange.withAlpha(enabled ? 1.0f : 0.5f));
            g.fillRoundedRectangle(r, 2.5f);
            g.setColour(kAmber);
            g.drawRoundedRectangle(r, 2.5f, 1.0f);
            juce::Path tick;
            tick.startNewSubPath(r.getX() + r.getWidth() * 0.22f, r.getCentreY());
            tick.lineTo(r.getX() + r.getWidth() * 0.43f, r.getBottom() - r.getHeight() * 0.25f);
            tick.lineTo(r.getRight() - r.getWidth() * 0.2f, r.getY() + r.getHeight() * 0.25f);
            g.setColour(juce::Colour(0xff2a1000));
            g.strokePath(tick, juce::PathStrokeType(1.8f));
        }
        else
        {
            g.setColour(kWell);
            g.fillRoundedRectangle(r, 2.5f);
            g.setColour(over ? juce::Colour(0xff6b6b72) : juce::Colour(0xff45454b));
            g.drawRoundedRectangle(r, 2.5f, 1.0f);
        }
    }
};
} // namespace tubforge::look
