#pragma once

#include <juce_gui_extra/juce_gui_extra.h>

// Program-wide presets of a set of parameters: small files under Documents\<TubeForge folder>\<kind>, so every project
// and both plugins see the same list.  Used for the Smart Gate ("Gate Presets") and for the rig's knobs ("Settings").
namespace tubforge
{
namespace presetstore
{

inline juce::File folder(const juce::String& kind)
{
   #ifdef TUBFORGE_PRESETS_FOLDER
    juce::String docs = TUBFORGE_PRESETS_FOLDER;
   #else
    juce::String docs = "TubeForge - Unified";
   #endif
   #ifdef TUBFORGE_BENCH
    if (const auto f = juce::SystemStats::getEnvironmentVariable("TUBFORGE_DOCS_FOLDER", {}); f.isNotEmpty()) docs = f;
   #endif
    auto dir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile(docs).getChildFile(kind);
    dir.createDirectory();
    return dir;
}

inline juce::StringArray gateIds()
{
    return { "sgOn", "sgThreshold", "sgDepth", "sgRelease", "sgEven", "sgToneMatch", "sgAuto", "sgAdj0", "sgAdj1", "sgAdj2", "sgAdj3" };
}

inline juce::StringArray settingsIds()
{
    return { "inputDb", "gateDb", "gainScale", "tightOffset", "bassDb", "midDb", "trebleDb", "presenceDb", "outputDb", "cabEnabled", "levelMatch" };
}

inline juce::StringArray names(const juce::String& kind)
{
    juce::StringArray n;
    for (const auto& f : folder(kind).findChildFiles(juce::File::findFiles, false, "*.xml"))
        n.add(f.getFileNameWithoutExtension());
    n.sortNatural();
    return n;
}

inline bool save(juce::AudioProcessorValueTreeState& s, const juce::StringArray& ids, const juce::File& file)
{
    juce::XmlElement xml("TubeForgePreset");
    for (const auto& id : ids)
        if (auto* p = s.getParameter(id))
        {
            auto* e = xml.createNewChildElement("p");
            e->setAttribute("id", id);
            e->setAttribute("v", static_cast<double>(p->convertFrom0to1(p->getValue())));
        }
    return xml.writeTo(file);
}

inline bool apply(juce::AudioProcessorValueTreeState& s, const juce::StringArray& ids, const juce::File& file)
{
    const auto xml = juce::XmlDocument::parse(file);
    if (xml == nullptr || !xml->hasTagName("TubeForgePreset")) return false;
    for (auto* e : xml->getChildWithTagNameIterator("p"))
    {
        const auto id = e->getStringAttribute("id");
        if (!ids.contains(id)) continue;
        if (auto* p = s.getParameter(id))
        {
            const float v = p->convertTo0to1(static_cast<float>(e->getDoubleAttribute("v")));
            p->beginChangeGesture();
            p->setValueNotifyingHost(juce::jlimit(0.0f, 1.0f, v));
            p->endChangeGesture();
        }
    }
    return true;
}

// the preset every new instance opens with (empty = the factory values)
inline juce::String startupName(const juce::String& kind) { return folder(kind).getChildFile("startup.txt").loadFileAsString().trim(); }
inline void setStartupName(const juce::String& kind, const juce::String& name)
{
    const auto f = folder(kind).getChildFile("startup.txt");
    if (name.isEmpty()) f.deleteFile(); else f.replaceWithText(name);
}

inline void applyStartup(juce::AudioProcessorValueTreeState& s, const juce::StringArray& ids, const juce::String& kind)
{
   #ifdef TUBFORGE_BENCH            // measurements use the factory values, whatever the player chose
    if (juce::SystemStats::getEnvironmentVariable("TUBFORGE_DOCS_FOLDER", {}).isEmpty()) return;
   #endif
    const auto n = startupName(kind);
    if (n.isNotEmpty() && apply(s, ids, folder(kind).getChildFile(n + ".xml")))
        s.state.setProperty("preset_" + kind.removeCharacters(" "), n, nullptr);      // shown as the chosen preset
}

} // namespace presetstore

// dropdown + Save + Delete (+ Use on startup)
class PresetRow : public juce::Component
{
public:
    PresetRow(juce::AudioProcessorValueTreeState& state, juce::StringArray ids, juce::String kind, juce::String label, bool withStartup)
        : state_(state), ids_(std::move(ids)), kind_(std::move(kind)), label_(std::move(label)), withStartup_(withStartup)
    {
        const juce::Colour bg(0xff1d1d20), text(0xfff1f5f9);
        box_.setColour(juce::ComboBox::backgroundColourId, bg);
        box_.setColour(juce::ComboBox::textColourId, text);
        box_.setTextWhenNothingSelected(label_);
        box_.setTextWhenNoChoicesAvailable("No " + label_.toLowerCase() + " saved yet");
        box_.setTooltip(label_ + ": saved for every project. Pick one to use it.");
        box_.onChange = [this] {
            const auto n = box_.getText();
            if (box_.getSelectedId() > 0 && presetstore::apply(state_, ids_, file(n)))
                state_.state.setProperty(key(), n, nullptr);
            showStartup();
        };
        for (auto* b : { &saveBtn_, &delBtn_, &startBtn_ })
        {
            b->setColour(juce::TextButton::buttonColourId, bg);
            b->setColour(juce::TextButton::textColourOffId, text);
        }
        saveBtn_.setTooltip("Save the current values as a " + label_.toLowerCase());
        delBtn_.setTooltip("Delete the chosen " + label_.toLowerCase());
        startBtn_.setTooltip("Every new TubeForge opens with the chosen preset. Click again to go back to the factory values.");
        saveBtn_.onClick = [this] { askName(); };
        delBtn_.onClick = [this] { askDelete(); };
        startBtn_.onClick = [this] {
            const auto n = current();
            if (n.isEmpty()) return;
            presetstore::setStartupName(kind_, presetstore::startupName(kind_) == n ? juce::String() : n);
            showStartup();
        };
        addAndMakeVisible(box_);
        addAndMakeVisible(saveBtn_);
        addAndMakeVisible(delBtn_);
        if (withStartup_) addAndMakeVisible(startBtn_);
        refresh();
    }

    void refresh()
    {
        const auto n = presetstore::names(kind_);
        const auto keep = state_.state.getProperty(key()).toString();
        box_.clear(juce::dontSendNotification);
        box_.addItemList(n, 1);
        if (const int i = n.indexOf(keep); i >= 0) box_.setSelectedId(i + 1, juce::dontSendNotification);
        showStartup();
    }

    void visibilityChanged() override { if (isShowing()) refresh(); }

    void resized() override
    {
        auto r = getLocalBounds();
        if (withStartup_) { startBtn_.setBounds(r.removeFromRight(112)); r.removeFromRight(6); }
        delBtn_.setBounds(r.removeFromRight(54)); r.removeFromRight(6);
        saveBtn_.setBounds(r.removeFromRight(50)); r.removeFromRight(6);
        box_.setBounds(r);
    }

private:
    juce::String key() const { return "preset_" + kind_.removeCharacters(" "); }
    juce::File file(const juce::String& name) const { return presetstore::folder(kind_).getChildFile(name + ".xml"); }
    juce::String current() const { return box_.getSelectedId() > 0 ? box_.getText() : juce::String(); }

    void showStartup()
    {
        const auto n = current();
        const bool on = n.isNotEmpty() && presetstore::startupName(kind_) == n;
        startBtn_.setButtonText(on ? "On startup: yes" : "Use on startup");
        startBtn_.setColour(juce::TextButton::buttonColourId, on ? juce::Colour(0xfff97316) : juce::Colour(0xff1d1d20));
        startBtn_.setColour(juce::TextButton::textColourOffId, on ? juce::Colour(0xff0c0c0d) : juce::Colour(0xfff1f5f9));
    }

    void askName()
    {
        auto* w = new juce::AlertWindow("Save " + label_.toLowerCase(), "Name:", juce::MessageBoxIconType::NoIcon, this);
        w->addTextEditor("name", current());
        w->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
        w->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        juce::Component::SafePointer<PresetRow> safe(this);
        w->enterModalState(true, juce::ModalCallbackFunction::create([safe, w](int r) {
            const auto n = juce::File::createLegalFileName(w->getTextEditorContents("name").trim());
            if (r != 1 || safe == nullptr || n.isEmpty() || n == "startup") return;
            if (presetstore::save(safe->state_, safe->ids_, safe->file(n)))
            {
                safe->state_.state.setProperty(safe->key(), n, nullptr);
                safe->refresh();
            }
        }), true);
    }

    void askDelete()
    {
        const auto n = current();
        if (n.isEmpty()) return;
        juce::Component::SafePointer<PresetRow> safe(this);
        juce::AlertWindow::showAsync(juce::MessageBoxOptions().withIconType(juce::MessageBoxIconType::QuestionIcon)
                                         .withTitle("Delete " + label_.toLowerCase())
                                         .withMessage("Delete \"" + n + "\"? It goes to the Recycle Bin.")
                                         .withButton("Delete").withButton("Cancel").withAssociatedComponent(this),
            [safe, n](int r) {
                if (r != 1 || safe == nullptr) return;
                safe->file(n).moveToTrash();
                if (presetstore::startupName(safe->kind_) == n) presetstore::setStartupName(safe->kind_, {});
                safe->state_.state.removeProperty(safe->key(), nullptr);
                safe->refresh();
            });
    }

    juce::AudioProcessorValueTreeState& state_;
    juce::StringArray ids_;
    juce::String kind_, label_;
    bool withStartup_;
    juce::ComboBox box_;
    juce::TextButton saveBtn_ { "Save" }, delBtn_ { "Delete" }, startBtn_ { "Use on startup" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PresetRow)
};

} // namespace tubforge
