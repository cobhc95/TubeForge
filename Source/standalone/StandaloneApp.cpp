// TubeForge as a program of its own: plays a guitar through an audio interface (ASIO, Windows Audio or DirectSound)
// without a DAW.  JUCE's StandalonePluginHolder runs the plugin on the interface; the window is TubeForge's own:
//   - a strip above the rig: AUDIO, what is playing (interface, input, Windows volume), the IN and OUT meters and
//     the STANDBY / ON switch
//   - the input is disarmed at every start and whenever the audio settings are opened: nothing reaches the rig
//     until the switch is turned ON, so a wrongly chosen input (a microphone) cannot hiss or feed back through the speakers;
//     the IN meter shows the chosen input on STANDBY too, so the guitar can be checked before switching on
//   - the audio settings list the interface's inputs one by one: one input feeds the rig
//   - on the first start an installed ASIO driver is chosen over Windows Audio and the audio settings open
//   - the output follows the Windows volume and mute (ASIO plays past the Windows mixer, so without this the volume
//     keys would do nothing)
// The settings and the last rig are kept in Documents/TubeForge/Settings/TubeForge.settings.
#include <juce_audio_plugin_client/detail/juce_CheckSettingMacros.h>
#include <juce_audio_plugin_client/juce_audio_plugin_client.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>
#include "../PluginProcessor.h"
#include "../PresetRow.h"
#include "../TubeLook.h"
#if JUCE_WINDOWS
 #include <mmdeviceapi.h>
 #include <endpointvolume.h>
 #include <wrl/client.h>
#endif

namespace
{
const juce::Colour kBar { 0xff111113 }, kPanel { 0xff141416 }, kBorder { 0xff2a2a2f }, kOrange { 0xfff97316 },
                   kMuted { 0xff8a8a92 };

// the Windows volume of the default playback device, as the gain Windows itself would apply; 0 when muted
class WindowsVolume
{
public:
    // < 0 when it cannot be read (no playback device): the output then stays as it is
    float gain()
    {
       #if JUCE_WINDOWS
        if (++polls_ % 50 == 0) vol_ = nullptr;                 // the default device may have changed: look again
        if (vol_ == nullptr) acquire();
        if (vol_ == nullptr) return -1.0f;
        BOOL mute = FALSE;
        float scalar = 1.0f, db = 0.0f;
        if (FAILED(vol_->GetMute(&mute)) || FAILED(vol_->GetMasterVolumeLevelScalar(&scalar))
            || FAILED(vol_->GetMasterVolumeLevel(&db)))
        {
            vol_ = nullptr;
            return -1.0f;
        }
        scalar_ = mute ? 0.0f : scalar;
        if (mute || scalar < 0.005f) return 0.0f;
        return juce::Decibels::decibelsToGain(db, -96.0f);
       #else
        return -1.0f;
       #endif
    }

    // the slider's position, 0..100, for the bar; < 0 when unknown
    int percent() const { return percent_; }

private:
   #if JUCE_WINDOWS
    void acquire()
    {
        if (!comReady_) { CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); comReady_ = true; }
        Microsoft::WRL::ComPtr<IMMDeviceEnumerator> en;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return;
        Microsoft::WRL::ComPtr<IMMDevice> dev;
        if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) return;
        dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(vol_.ReleaseAndGetAddressOf()));
    }
    Microsoft::WRL::ComPtr<IAudioEndpointVolume> vol_;
    bool comReady_ = false;
   #endif
    int polls_ = 0, percent_ = -1;
    float scalar_ = 1.0f;
    friend class AudioBar;
};

// ARM as an amp's standby switch: a toggle, its label and a jewel lamp that lights while the input plays
class StandbySwitch final : public juce::Button
{
public:
    StandbySwitch() : juce::Button("Standby") {}
    void setOn(bool on) { on_ = on; repaint(); }

    void paintButton(juce::Graphics& g, bool over, bool down) override
    {
        auto r = getLocalBounds().toFloat().reduced(0.5f);
        g.setColour(on_ ? juce::Colour(0xff2a1405) : juce::Colour(0xff1a0f06));
        g.fillRoundedRectangle(r, 4.0f);
        g.setColour(on_ ? tubforge::look::kGlow : (over ? juce::Colour(0xff8a5420) : juce::Colour(0xff5a3410)));
        g.drawRoundedRectangle(r, 4.0f, 1.0f);

        auto in = r.reduced(7.0f, 3.0f);
        // the toggle: a slot and its lever, up when on
        auto slot = in.removeFromLeft(10.0f).withSizeKeepingCentre(10.0f, in.getHeight());
        g.setColour(juce::Colour(0xff2a2a2e));
        g.fillRoundedRectangle(slot, 3.0f);
        g.setColour(juce::Colour(0xff55555c));
        g.drawRoundedRectangle(slot, 3.0f, 1.0f);
        auto lever = slot.reduced(2.0f).withHeight(slot.getHeight() * 0.42f);
        if (!on_ || down) lever = lever.withY(slot.getBottom() - 2.0f - lever.getHeight());
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xffe6e6ea), 0.0f, lever.getY(), juce::Colour(0xff8a8a92), 0.0f, lever.getBottom(), false));
        g.fillRoundedRectangle(lever, 2.0f);

        // the jewel lamp
        const float d = juce::jmin(in.getHeight() - 4.0f, 13.0f);
        auto lamp = in.removeFromRight(d + 2.0f).withSizeKeepingCentre(d, d);
        if (on_)
            for (int i = 3; i >= 1; --i)
            {
                g.setColour(tubforge::look::kGlow.withAlpha(0.12f));
                g.fillEllipse(lamp.expanded(2.0f * static_cast<float>(i)));
            }
        juce::ColourGradient jewel(on_ ? juce::Colour(0xffffe1b0) : juce::Colour(0xff5a2a00), lamp.getX() + d * 0.35f, lamp.getY() + d * 0.35f,
                                   on_ ? juce::Colour(0xff7a2e00) : juce::Colour(0xff1a0a00), lamp.getRight(), lamp.getBottom(), true);
        jewel.addColour(0.5, on_ ? juce::Colour(0xffff7a00) : juce::Colour(0xff2a1200));
        g.setGradientFill(jewel);
        g.fillEllipse(lamp);
        g.setColour(on_ ? juce::Colour(0xff8a8a92) : juce::Colour(0xff6b6b72));
        g.drawEllipse(lamp, 1.5f);

        g.setColour(on_ ? juce::Colours::white : tubforge::look::kAmber);
        g.setFont(tubforge::look::buttonFont(getHeight()));
        g.drawFittedText(on_ ? "ON - PLAYING" : "STANDBY", in.reduced(6.0f, 0.0f).toNearestInt(), juce::Justification::centred, 1, 0.7f);
    }

private:
    bool on_ = false;
};

// the input's peak, read before the holder mutes it, so the meter shows the chosen input while disarmed
class InputLevel final : public juce::AudioIODeviceCallback
{
public:
    void audioDeviceIOCallbackWithContext(const float* const* in, int numIn, float* const* out, int numOut, int n,
                                          const juce::AudioIODeviceCallbackContext&) override
    {
        float p = 0.0f;
        for (int c = 0; c < numIn; ++c)
            if (in[c] != nullptr)
            {
                const auto r = juce::FloatVectorOperations::findMinAndMax(in[c], n);
                p = juce::jmax(p, r.getEnd(), -r.getStart());
            }
        for (int c = 0; c < numOut; ++c)
            if (out[c] != nullptr) juce::FloatVectorOperations::clear(out[c], n);   // this callback plays nothing
        if (p > peak_.load(std::memory_order_relaxed)) peak_.store(p, std::memory_order_relaxed);
    }
    void audioDeviceAboutToStart(juce::AudioIODevice*) override {}
    void audioDeviceStopped() override {}
    float takePeak() noexcept { return peak_.exchange(0.0f, std::memory_order_relaxed); }

private:
    std::atomic<float> peak_ { 0.0f };
};

// small line icons for the bar, drawn in a square
enum class Icon { sliders, plug, pick, volume, muted };
void drawIcon(juce::Graphics& g, Icon icon, juce::Rectangle<float> r, juce::Colour c)
{
    const float x = r.getX(), y = r.getY(), s = juce::jmin(r.getWidth(), r.getHeight());
    juce::Path p;
    const juce::PathStrokeType st(s * 0.11f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);
    g.setColour(c);
    switch (icon)
    {
        case Icon::sliders:
            for (int i = 0; i < 3; ++i)
            {
                const float ly = y + s * (0.22f + 0.28f * static_cast<float>(i));
                p.startNewSubPath(x + s * 0.08f, ly);
                p.lineTo(x + s * 0.92f, ly);
                const float kx = x + s * (i == 1 ? 0.66f : (i == 0 ? 0.32f : 0.45f));
                g.fillEllipse(kx - s * 0.12f, ly - s * 0.12f, s * 0.24f, s * 0.24f);
            }
            g.strokePath(p, st);
            break;
        case Icon::plug:
            p.addRoundedRectangle(x + s * 0.25f, y + s * 0.30f, s * 0.50f, s * 0.34f, s * 0.08f);
            p.startNewSubPath(x + s * 0.38f, y + s * 0.30f); p.lineTo(x + s * 0.38f, y + s * 0.08f);
            p.startNewSubPath(x + s * 0.62f, y + s * 0.30f); p.lineTo(x + s * 0.62f, y + s * 0.08f);
            p.startNewSubPath(x + s * 0.50f, y + s * 0.64f); p.lineTo(x + s * 0.50f, y + s * 0.92f);
            g.strokePath(p, st);
            break;
        case Icon::pick:
            p.startNewSubPath(x + s * 0.50f, y + s * 0.95f);
            p.cubicTo(x + s * 0.15f, y + s * 0.62f, x + s * 0.02f, y + s * 0.20f, x + s * 0.20f, y + s * 0.10f);
            p.cubicTo(x + s * 0.38f, y + s * 0.02f, x + s * 0.62f, y + s * 0.02f, x + s * 0.80f, y + s * 0.10f);
            p.cubicTo(x + s * 0.98f, y + s * 0.20f, x + s * 0.85f, y + s * 0.62f, x + s * 0.50f, y + s * 0.95f);
            p.closeSubPath();
            g.strokePath(p, st);
            break;
        case Icon::volume:
        case Icon::muted:
            p.startNewSubPath(x + s * 0.08f, y + s * 0.38f);
            p.lineTo(x + s * 0.28f, y + s * 0.38f); p.lineTo(x + s * 0.50f, y + s * 0.15f);
            p.lineTo(x + s * 0.50f, y + s * 0.85f); p.lineTo(x + s * 0.28f, y + s * 0.62f);
            p.lineTo(x + s * 0.08f, y + s * 0.62f); p.closeSubPath();
            if (icon == Icon::volume)
            {
                p.startNewSubPath(x + s * 0.66f, y + s * 0.32f);
                p.quadraticTo(x + s * 0.78f, y + s * 0.50f, x + s * 0.66f, y + s * 0.68f);
                p.startNewSubPath(x + s * 0.78f, y + s * 0.18f);
                p.quadraticTo(x + s * 1.00f, y + s * 0.50f, x + s * 0.78f, y + s * 0.82f);
            }
            else
            {
                p.startNewSubPath(x + s * 0.66f, y + s * 0.35f); p.lineTo(x + s * 0.94f, y + s * 0.65f);
                p.startNewSubPath(x + s * 0.94f, y + s * 0.35f); p.lineTo(x + s * 0.66f, y + s * 0.65f);
            }
            g.strokePath(p, st);
            break;
    }
}

// AUDIO: the button that opens the audio settings, with its icon
class AudioButton final : public juce::Button
{
public:
    AudioButton() : juce::Button("Audio settings") {}
    void paintButton(juce::Graphics& g, bool over, bool down) override
    {
        getLookAndFeel().drawButtonBackground(g, *this, juce::Colour(0xff1d1d20), over, down);
        auto r = getLocalBounds().toFloat();
        const auto font = tubforge::look::buttonFont(getHeight());
        const float tw = juce::GlyphArrangement::getStringWidth(font, "AUDIO");
        auto c = r.withSizeKeepingCentre(12.0f + 6.0f + tw, r.getHeight());
        drawIcon(g, Icon::sliders, c.removeFromLeft(12.0f).withSizeKeepingCentre(12.0f, 12.0f), tubforge::look::kGlow);
        g.setColour(juce::Colour(0xfff1f5f9));
        g.setFont(font);
        g.drawText("AUDIO", c.withTrimmedLeft(6.0f), juce::Justification::centredLeft);
    }
};

class AudioBar final : public juce::Component, public juce::SettableTooltipClient, private juce::Timer, private juce::ChangeListener, private juce::Value::Listener
{
public:
    static constexpr int kHeight = 40, kDesignWidth = 880;      // the rig's designed width (PluginEditor.h kViewW)

    explicit AudioBar(juce::StandalonePluginHolder& h) : holder_(h)
    {
        settingsBtn_.setTooltip("The interface, its input (the guitar), the outputs, the sample rate and the buffer size");
        settingsBtn_.onClick = [this] { showSettings(); };
        addAndMakeVisible(settingsBtn_);

        setLookAndFeel(&lnf_.getObject());
        armBtn_.setTooltip("STANDBY: the input does not reach the rig. ON: you play. Lets the input into the rig. Off at every start and while the audio settings are changed, so a "
                           "wrong input (a microphone) cannot hiss or feed back through the speakers.");
        armBtn_.onClick = [this] { setArmed(!armed()); };
        addAndMakeVisible(armBtn_);

        muteValue_.referTo(holder_.getMuteInputValue());
        muteValue_.addListener(this);
        holder_.deviceManager.addChangeListener(this);
        holder_.deviceManager.addAudioCallback(&level_);
        updateArm();
        updateInfo();
        startTimerHz(30);
    }

    ~AudioBar() override
    {
        setLookAndFeel(nullptr);
        holder_.deviceManager.removeAudioCallback(&level_);
        holder_.deviceManager.removeChangeListener(this);
        muteValue_.removeListener(this);
    }

    bool armed() const { return !static_cast<bool>(muteValue_.getValue()); }
    void setArmed(bool on) { muteValue_.setValue(!on); }

    void showSettings()
    {
        setArmed(false);
        juce::DialogWindow::LaunchOptions o;
        o.content.setOwned(new SettingsContent(holder_.deviceManager));
        o.dialogTitle = "TubeForge audio settings";
        o.dialogBackgroundColour = kPanel;
        o.escapeKeyTriggersCloseButton = true;
        o.useNativeTitleBar = true;
        o.resizable = false;
        o.componentToCentreAround = getTopLevelComponent();
        o.launchAsync();
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(kBar);
        g.setColour(kBorder);
        g.fillRect(0, getHeight() - 1, getWidth(), 1);

        // the amp head: IN and OUT, each a tube that glows with the level and its peak in dB, in one frame beside STANDBY
        {
            const auto unit = meterArea_.toFloat();
            tubforge::look::drawWell(g, unit);
            auto in = unit.reduced(10.0f, 3.0f);
            auto left = in.removeFromLeft(in.getWidth() * 0.5f);
            g.setColour(kBorder);
            g.fillRect(in.getX(), unit.getY() + 6.0f, 1.0f, unit.getHeight() - 12.0f);
            tubforge::look::drawMeterRow(g, left.withTrimmedRight(6.0f), "IN", inMeter_, 22.0f);
            tubforge::look::drawMeterRow(g, in.withTrimmedLeft(9.0f), "OUT", outMeter_, 28.0f);
        }

        // the tags: interface, input, Windows volume
        for (const auto& c : chips_)
        {
            if (c.bounds.isEmpty()) continue;
            const auto b = c.bounds.toFloat().reduced(0.5f);
            g.setColour(tubforge::look::kWell);
            g.fillRoundedRectangle(b, b.getHeight() * 0.5f);
            g.setColour(kBorder);
            g.drawRoundedRectangle(b, b.getHeight() * 0.5f, 1.0f);
            auto t = b.reduced(8.0f, 0.0f);
            if (c.hasIcon)
                drawIcon(g, c.icon, t.removeFromLeft(12.0f).withSizeKeepingCentre(12.0f, 12.0f), tubforge::look::kGlow);
            g.setColour(c.quiet ? juce::Colour(0xff6c6c74) : juce::Colour(0xffa8a8b0));
            g.setFont(chipFont());
            g.drawText(c.text, t.withTrimmedLeft(c.hasIcon ? 5.0f : 0.0f), juce::Justification::centredLeft, true);
        }

    }

    void resized() override
    {
        // the same sizes as the rig's own buttons (26 high, 16 from the edges)
        auto r = getLocalBounds().reduced(16, 0).withSizeKeepingCentre(getWidth() - 32, 26);
        settingsBtn_.setBounds(r.removeFromLeft(92));
        armBtn_.setBounds(r.removeFromRight(124));
        r.removeFromRight(8);
        meterArea_ = r.removeFromRight(210);
        r.removeFromRight(10);
        chipArea_ = r.withTrimmedLeft(8);
        layoutChips();
    }

private:
    struct SettingsContent final : juce::Component
    {
        explicit SettingsContent(juce::AudioDeviceManager& dm)
            : selector(dm, 0, 1, 1, 2, false, false, false, false)       // at most one input; one or two outputs; each on its own
        {
            note.setText("Choose the input your guitar is plugged into. TubeForge stays on STANDBY until you switch it ON.",
                         juce::dontSendNotification);
            note.setColour(juce::Label::textColourId, kMuted);
            note.setFont(juce::FontOptions(13.0f));
            done.setButtonText("Done");
            done.onClick = [this] {
                if (auto* w = findParentComponentOfClass<juce::DialogWindow>()) w->exitModalState(0);
            };
            addAndMakeVisible(note);
            addAndMakeVisible(selector);
            addAndMakeVisible(done);
            setLookAndFeel(&lnf.getObject());
            setSize(560, 520);
        }
        ~SettingsContent() override { setLookAndFeel(nullptr); }
        void resized() override
        {
            auto r = getLocalBounds().reduced(12);
            note.setBounds(r.removeFromTop(36));
            done.setBounds(r.removeFromBottom(30).removeFromRight(100));
            selector.setBounds(r);
        }
        juce::SharedResourcePointer<tubforge::look::TubeLookAndFeel> lnf;
        juce::Label note;
        juce::AudioDeviceSelectorComponent selector;
        juce::TextButton done;
    };

    void timerCallback() override
    {
        if (++ticks_ % 3 == 0)
            if (auto* tf = dynamic_cast<TubForgeAudioProcessor*>(holder_.processor.get()))
            {
                const float g = volume_.gain();
                if (g >= 0.0f) tf->setListenGain(g);
                const int pct = g < 0.0f ? -1 : juce::roundToInt(100.0f * volume_.scalar_);   // the number Windows shows
                if (pct != volume_.percent_) { volume_.percent_ = pct; updateInfo(); }
            }
        // IN is the interface's input before STANDBY, so the guitar can be checked first; OUT is what the rig plays
        const float inDb = juce::Decibels::gainToDecibels(level_.takePeak(), -100.0f);
        float outDb = -100.0f;
        if (auto* tf = dynamic_cast<TubForgeAudioProcessor*>(holder_.processor.get()))
        {
            tf->setDeviceInputLevelDb(inDb);
            outDb = tf->getOutputLevelDb();
        }
        inMeter_.push(inDb, 15);                 // 30 a second: the numbers hold the peak for half a second
        outMeter_.push(outDb, 15);
        repaint(meterArea_);
    }

    void changeListenerCallback(juce::ChangeBroadcaster*) override
    {
        updateInfo();
        holder_.saveAudioDeviceState();          // remembered at once: the settings open by themselves only on the first start
        if (auto* props = dynamic_cast<juce::PropertiesFile*>(holder_.settings.get())) props->saveIfNeeded();
    }
    void valueChanged(juce::Value&) override { updateArm(); }

    void updateArm()
    {
        const bool on = armed();
        armBtn_.setOn(on);
        repaint();
    }

    juce::Font chipFont() const { return juce::Font(juce::FontOptions(11.0f)); }

    void updateInfo()
    {
        auto& dm = holder_.deviceManager;
        chips_.clear();
        juce::String tip;
        if (auto* dev = dm.getCurrentAudioDevice())
        {
            const int ch = dev->getActiveInputChannels().findNextSetBit(0);
            const auto names = dev->getInputChannelNames();
            auto name = dev->getName().replace(" ASIO Driver", "").replace(" Audio", "");
            chips_.push_back({ name + juce::String::fromUTF8(" \xc2\xb7 ") + dm.getCurrentAudioDeviceType(), Icon::plug, true, false });
            chips_.push_back({ ch >= 0 ? "Input " + juce::String(ch + 1) : juce::String("No input"), Icon::pick, true, false });
            const double rate = dev->getCurrentSampleRate();
            const int buf = dev->getCurrentBufferSizeSamples();
            tip << dm.getCurrentAudioDeviceType() << ": " << dev->getName() << "\n"
                << (ch >= 0 ? "Input " + juce::String(ch + 1) + (names[ch].isNotEmpty() ? " (" + names[ch] + ")" : juce::String()) : juce::String("No input"))
                << ", " << juce::String(rate / 1000.0, 1) << " kHz, buffer " << buf << " samples ("
                << juce::String(1000.0 * buf / juce::jmax(1.0, rate), 1) << " ms)";
        }
        else
        {
            chips_.push_back({ "No audio interface: press AUDIO", Icon::plug, true, false });
        }
        if (volume_.percent() >= 0)
        {
            chips_.push_back({ volume_.percent() == 0 ? juce::String("Muted") : juce::String(volume_.percent()) + " %",
                               volume_.percent() == 0 ? Icon::muted : Icon::volume, true, false });
            tip << "\nThe output follows the Windows volume";
        }
        setTooltip(tip);
        layoutChips();
        repaint();
    }

    // the tags from the left; when the bar is narrow the last ones go first
    void layoutChips()
    {
        int x = chipArea_.getX();
        const auto font = chipFont();
        std::vector<int> widths;
        int total = 0;
        for (const auto& c : chips_)
        {
            widths.push_back(juce::roundToInt(1.12f * juce::GlyphArrangement::getStringWidth(font, c.text)) + 20 + (c.hasIcon ? 16 : 0));
            total += widths.back() + 6;
        }
        std::vector<bool> show(chips_.size(), true);
        for (size_t i = 0; i < chips_.size() && total > chipArea_.getWidth(); ++i)
            if (chips_[i].quiet) { show[i] = false; total -= widths[i] + 6; }
        for (size_t i = chips_.size(); i-- > 0 && total > chipArea_.getWidth();)
            if (show[i] && i != 0) { show[i] = false; total -= widths[i] + 6; }
        for (size_t i = 0; i < chips_.size(); ++i)
        {
            if (!show[i]) { chips_[i].bounds = {}; continue; }
            const int w = juce::jmin(widths[i], chipArea_.getRight() - x);
            chips_[i].bounds = { x, chipArea_.getCentreY() - 11, w, 22 };
            x += w + 6;
        }
    }

    struct Chip
    {
        juce::String text;
        Icon icon;
        bool hasIcon, quiet;
        juce::Rectangle<int> bounds {};
    };
    std::vector<Chip> chips_;
    juce::Rectangle<int> chipArea_, meterArea_;
    tubforge::look::TubeMeterState inMeter_, outMeter_;

    juce::StandalonePluginHolder& holder_;
    juce::Value muteValue_;
    InputLevel level_;
    WindowsVolume volume_;
    int ticks_ = 0;
    juce::SharedResourcePointer<tubforge::look::TubeLookAndFeel> lnf_;
    AudioButton settingsBtn_;
    StandbySwitch armBtn_;
};

// the bar above the plugin's own window; the window follows the plugin's size
class MainContent final : public juce::Component, private juce::ComponentListener
{
public:
    explicit MainContent(juce::StandalonePluginHolder& h) : holder_(h), bar_(h)
    {
        addAndMakeVisible(bar_);
        editor_.reset(holder_.processor->createEditorIfNeeded());
        if (editor_ != nullptr)
        {
            addAndMakeVisible(*editor_);
            editor_->addComponentListener(this);
        }
        fitToEditor();
    }

    ~MainContent() override
    {
        if (editor_ != nullptr)
        {
            editor_->removeComponentListener(this);
            holder_.processor->editorBeingDeleted(editor_.get());
            editor_ = nullptr;
        }
    }

    AudioBar& bar() { return bar_; }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(kBar);
    }

    void resized() override
    {
        if (inLayout_) return;
        inLayout_ = true;
        const int cw = juce::jmax(1, getWidth());
        const int ch = juce::jmax(1, getHeight());
        const float edDesignW = static_cast<float>(AudioBar::kDesignWidth);
        const float edDesignH = editor_ != nullptr
            ? static_cast<float>(static_cast<int>(editor_->getProperties().getWithDefault("designH", 728)))
            : 728.0f;
        const float totalDesignH = static_cast<float>(AudioBar::kHeight) + edDesignH;
        // Uniformly scale so both bar + rig fit cleanly at any window aspect ratio (including maximised)
        scale_ = juce::jlimit(0.55f, 4.0f, juce::jmin(static_cast<float>(cw) / edDesignW,
                                                      static_cast<float>(ch) / totalDesignH));
        const int scaledW = juce::roundToInt(edDesignW * scale_);
        const int scaledBarH = barHeight();
        const int scaledEdH = juce::roundToInt(edDesignH * scale_);
        const int ox = juce::jmax(0, (cw - scaledW) / 2);
        const int oy = juce::jmax(0, (ch - (scaledBarH + scaledEdH)) / 2);

        bar_.setTransform(juce::AffineTransform());
        bar_.setBounds(0, 0, AudioBar::kDesignWidth, AudioBar::kHeight);
        bar_.setTransform(juce::AffineTransform::scale(scale_).translated(static_cast<float>(ox), static_cast<float>(oy)));
        if (editor_ != nullptr)
            editor_->setBounds(ox, oy + scaledBarH, scaledW, scaledEdH);
        inLayout_ = false;
    }

private:
    void componentMovedOrResized(juce::Component&, bool, bool wasResized) override
    {
        if (wasResized && !inLayout_) fitToEditor();
    }
    void fitToEditor()
    {
        if (inLayout_) return;
        if (auto* top = dynamic_cast<juce::ResizableWindow*>(getTopLevelComponent()); top != nullptr && top->isFullScreen())
            return;
        const int w = editor_ != nullptr ? editor_->getWidth() : 880;
        const int h = editor_ != nullptr ? editor_->getHeight() : 728;
        scale_ = static_cast<float>(w) / static_cast<float>(AudioBar::kDesignWidth);
        inLayout_ = true;
        setSize(w, h + barHeight());                            // exactly the rig's size when dragged by corner
        inLayout_ = false;
        resized();
    }

    int barHeight() const { return juce::roundToInt(static_cast<float>(AudioBar::kHeight) * scale_); }

    float scale_ = 1.0f;
    bool inLayout_ = false;
    juce::StandalonePluginHolder& holder_;
    AudioBar bar_;
    std::unique_ptr<juce::AudioProcessorEditor> editor_;
};

class MainWindow final : public juce::DocumentWindow
{
public:
    explicit MainWindow(std::unique_ptr<juce::StandalonePluginHolder> h)
        : juce::DocumentWindow("TubeForge", kBar, juce::DocumentWindow::allButtons),
          holder_(std::move(h))
    {
        setUsingNativeTitleBar(true);
        content_ = std::make_unique<MainContent>(*holder_);
        setContentNonOwned(content_.get(), true);
        setResizable(true, false);
        setResizeLimits(528, 468, 3840, 2400);

        auto* props = holder_->settings.get();
        constexpr int kNone = -100000;
        const int x = props != nullptr ? props->getIntValue("windowX", kNone) : kNone;
        const int y = props != nullptr ? props->getIntValue("windowY", kNone) : kNone;
        const int savedW = props != nullptr ? props->getIntValue("windowW", 0) : 0;
        const int savedH = props != nullptr ? props->getIntValue("windowH", 0) : 0;
        const bool wasMax = props != nullptr && props->getBoolValue("windowMaximised", false);
        const auto& displays = juce::Desktop::getInstance().getDisplays();
        const auto area = displays.getPrimaryDisplay()->userArea;
        if (savedW >= 528 && savedH >= 468 && savedW <= area.getWidth() && savedH <= area.getHeight())
            setSize(savedW, savedH);
        bool onScreen = false;
        if (x != kNone)
            for (const auto& d : displays.displays)
                onScreen = onScreen || d.userArea.contains(x + 40, y + 20);
        if (onScreen)
            setTopLeftPosition(x, y);
        else
            setTopLeftPosition(area.getCentreX() - getWidth() / 2, juce::jmax(area.getY(), area.getCentreY() - getHeight() / 2));
        if (wasMax)
            setFullScreen(true);
    }

    ~MainWindow() override
    {
        if (auto* props = holder_->settings.get())
        {
            const bool isMax = isFullScreen();
            props->setValue("windowMaximised", isMax);
            if (!isMax)
            {
                props->setValue("windowX", getX());
                props->setValue("windowY", getY());
                props->setValue("windowW", getWidth());
                props->setValue("windowH", getHeight());
            }
        }
        holder_->stopPlaying();
        clearContentComponent();
        content_ = nullptr;
        holder_ = nullptr;
    }

    juce::StandalonePluginHolder& holder() { return *holder_; }
    AudioBar& bar() { return content_->bar(); }

    void closeButtonPressed() override
    {
        holder_->savePluginState();
        juce::JUCEApplicationBase::quit();
    }

private:
    std::unique_ptr<juce::StandalonePluginHolder> holder_;
    std::unique_ptr<MainContent> content_;
};

class TubeForgeStandaloneApp final : public juce::JUCEApplication
{
public:
    TubeForgeStandaloneApp()
    {
        juce::PropertiesFile::Options options;
        options.applicationName = "TubeForge";
        options.filenameSuffix = ".settings";
        options.osxLibrarySubFolder = "Application Support";
        options.folderName = "";
        settings_=std::make_unique<juce::PropertiesFile>(tubforge::presetstore::folder("Settings").getChildFile("TubeForge.settings"),options);
    }

    const juce::String getApplicationName() override    { return "TubeForge"; }
    const juce::String getApplicationVersion() override { return JucePlugin_VersionString; }
    bool moreThanOneInstanceAllowed() override          { return false; }   // two copies would fight over the interface
    void anotherInstanceStarted(const juce::String&) override
    {
        if (window_ != nullptr) window_->toFront(true);
    }

    void initialise(const juce::String&) override
    {
        auto* settings = settings_.get();
        const bool firstStart = !settings->containsKey("audioSetup");
        settings->setValue("shouldMuteInput", true);                       // disarmed at every start

        // one input (the guitar) and two outputs
        juce::Array<juce::StandalonePluginHolder::PluginInOuts> channels;
        channels.add(juce::StandalonePluginHolder::PluginInOuts { 1, 2 });
        auto holder = std::make_unique<juce::StandalonePluginHolder>(settings, false, juce::String(), nullptr, channels, false);
        holder->getMuteInputValue().setValue(true);

        window_ = std::make_unique<MainWindow>(std::move(holder));
        window_->setVisible(true);

        if (firstStart)
        {
            auto& dm = window_->holder().deviceManager;
            if (dm.getCurrentAudioDeviceType() != "ASIO")
                for (auto* type : dm.getAvailableDeviceTypes())
                    if (type->getTypeName() == "ASIO")
                    {
                        type->scanForDevices();
                        if (!type->getDeviceNames().isEmpty())
                            dm.setCurrentAudioDeviceType("ASIO", true);
                    }
        }

        // one input feeds the rig: a setup saved with a pair keeps only its first input
        {
            auto& dm = window_->holder().deviceManager;
            auto setup = dm.getAudioDeviceSetup();
            if (setup.inputChannels.countNumberOfSetBits() > 1)
            {
                const int first = setup.inputChannels.findNextSetBit(0);
                setup.inputChannels.clear();
                setup.inputChannels.setBit(first);
                setup.useDefaultInputChannels = false;
                dm.setAudioDeviceSetup(setup, true);
            }
        }

        if (firstStart)
        {
            juce::MessageManager::callAsync([this] {
                if (window_ != nullptr) window_->bar().showSettings();
            });
        }

       #if JUCE_WINDOWS
        juce::MessageManager::callAsync([this] {
            if (window_ != nullptr) checkStandaloneRuntime();
        });
       #endif
    }

   #if JUCE_WINDOWS
    // When TubeForge.exe is launched standalone (e.g. from the portable ZIP) without an installed Python capture runtime,
    // check for an offline TubeForge-Runtime-3.zip beside TubeForge.exe first, or offer to download & verify it from GitHub.
    void checkStandaloneRuntime()
    {
        if (juce::SystemStats::getEnvironmentVariable("TUBFORGE_SKIP_RUNTIME_PROMPT", {}).isNotEmpty())
            return;
        const juce::String needRuntime = "3";
        const juce::String runtimeZipName = "TubeForge-Runtime-3.zip";
        const juce::String runtimeUrl = "https://github.com/cobhc95/TubeForge/releases/download/runtime-3/TubeForge-Runtime-3.zip";
        const juce::String runtimeSha = "c24e17492f7e8dbee8057099a76b67c2e111ec44bccdf05d73adf88ce29f0134";

        auto hasRuntime = [&](const juce::File& dir) {
            if (!dir.getChildFile("python").getChildFile("python.exe").existsAsFile()) return false;
            auto info = dir.getChildFile("runtime.json").loadFileAsString().removeCharacters(" \r\n\t");
            return info.contains("\"runtime\":" + needRuntime);
        };

        const auto exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
        const auto localEngine = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                                     .getParentDirectory().getChildFile("Local").getChildFile("TubeForge Engine");
        const auto portableEngine = exeDir.getChildFile("TubeForge Engine");

        if (hasRuntime(localEngine) || hasRuntime(portableEngine))
            return;
        // Only prompt when running alongside a packaged engine folder (or installed engine) that lacks runtime 3
        const auto targetEngine = portableEngine.getChildFile("Tools").getChildFile("tubforge_engine.py").existsAsFile()
                                      ? portableEngine
                                      : (localEngine.getChildFile("Tools").getChildFile("tubforge_engine.py").existsAsFile()
                                             ? localEngine
                                             : juce::File());
        if (!targetEngine.isDirectory())
            return;

        // Check for offline TubeForge-Runtime-3.zip (or browser "(1)" copy) beside TubeForge.exe
        juce::File localZip = exeDir.getChildFile(runtimeZipName);
        if (!localZip.existsAsFile())
        {
            for (const auto& f : exeDir.findChildFiles(juce::File::findFiles, false, "TubeForge-Runtime-3*.zip"))
            {
                const auto rest = f.getFileName().substring(juce::String("TubeForge-Runtime-3").length());
                if (rest.isNotEmpty() && !(rest[0] >= '0' && rest[0] <= '9'))
                {
                    localZip = f;
                    break;
                }
            }
        }

        const bool haveLocalZip = localZip.existsAsFile();
        const juce::String title = "TubeForge capture runtime";
        const juce::String body = haveLocalZip
            ? "TubeForge found the offline runtime pack beside TubeForge.exe:\n" + localZip.getFileName()
              + "\n\nInstall it now so Song Match and neural training are ready? (You can still play all stock amps without it.)"
            : "The Python capture runtime (runtime 3, ~400 MB) is not installed yet. You can play all stock amps right away, "
              "or download and verify runtime 3 from GitHub now for Song Match and neural training.\n\n"
              "For offline setup, place " + runtimeZipName + " beside TubeForge.exe and relaunch.";

        auto opts = juce::MessageBoxOptions::makeOptionsOkCancel(
            juce::MessageBoxIconType::QuestionIcon, title, body,
            haveLocalZip ? "Install offline runtime" : "Download runtime from GitHub", "Not now", window_.get());

        juce::AlertWindow::showAsync(opts, [haveLocalZip, localZip, targetEngine, runtimeUrl, runtimeSha, runtimeZipName](int res) {
            if (res != 1) return;
            const auto setupPs = targetEngine.getChildFile("engine-setup.ps1");
            const auto tmpZip = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile(runtimeZipName);
            juce::String psCmd;
            if (haveLocalZip)
            {
                psCmd = "& '" + setupPs.getFullPathName().replace("'", "''") + "' -EngineDir '"
                      + targetEngine.getFullPathName().replace("'", "''") + "' -RuntimePack '"
                      + localZip.getFullPathName().replace("'", "''") + "'";
            }
            else
            {
                psCmd = "$ErrorActionPreference='Stop'; "
                        "$zip='" + tmpZip.getFullPathName().replace("'", "''") + "'; "
                        "Write-Host 'Downloading " + runtimeZipName + " from GitHub...'; "
                        "Invoke-WebRequest -Uri '" + runtimeUrl + "' -OutFile $zip; "
                        "$h=(Get-FileHash $zip -Algorithm SHA256).Hash.ToLower(); "
                        "if ($h -ne '" + runtimeSha + "') { Remove-Item $zip -Force; throw 'SHA-256 mismatch: ' + $h }; "
                        "& '" + setupPs.getFullPathName().replace("'", "''") + "' -EngineDir '"
                      + targetEngine.getFullPathName().replace("'", "''") + "' -RuntimePack $zip; "
                        "Remove-Item $zip -Force -ErrorAction SilentlyContinue; "
                        "Write-Host 'Done! You can close this window.'";
            }
            juce::ChildProcess proc;
            proc.start(juce::StringArray { "powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", psCmd });
        });
    }
   #endif

    void shutdown() override
    {
        window_ = nullptr;
        settings_->saveIfNeeded();
    }

    void systemRequestedQuit() override
    {
        if (window_ != nullptr)
            window_->holder().savePluginState();

        if (juce::ModalComponentManager::getInstance()->cancelAllModalComponents())
        {
            juce::Timer::callAfterDelay(100, [] {
                if (auto* app = juce::JUCEApplicationBase::getInstance())
                    app->systemRequestedQuit();
            });
        }
        else
        {
            quit();
        }
    }

private:
    std::unique_ptr<juce::PropertiesFile> settings_;
    std::unique_ptr<MainWindow> window_;
};
} // namespace

juce::JUCEApplicationBase* juce_CreateApplication();
juce::JUCEApplicationBase* juce_CreateApplication() { return new TubeForgeStandaloneApp(); }
