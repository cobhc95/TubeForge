#pragma once

#include <juce_gui_extra/juce_gui_extra.h>
#include "PresetRow.h"
#include <map>

namespace tubforge
{

// Stores user-defined keyboard hotkeys for switching presets (both stock and personal/private presets),
// plus optional Previous/Next preset hotkeys, in Documents/<TubeForge>/Settings/PresetHotkeys.json.
class PresetHotkeys
{
public:
    static juce::File file()
    {
        return presetstore::folder("Settings").getChildFile("PresetHotkeys.json");
    }

    static juce::String defaultPrevDesc() { return "alt + cursor left"; }
    static juce::String defaultNextDesc() { return "alt + cursor right"; }

    static juce::String formatBadge(const juce::String& desc)
    {
        if (desc.isEmpty()) return {};
        auto s = desc.trim();
        s = s.replace("command + ", "Ctrl+", true)
             .replace("ctrl + ", "Ctrl+", true)
             .replace("alt + ", "Alt+", true)
             .replace("shift + ", "Shift+", true)
             .replace("cursor left", "Left", true)
             .replace("cursor right", "Right", true)
             .replace("cursor up", "Up", true)
             .replace("cursor down", "Down", true);
        if (s.length() == 1) s = s.toUpperCase();
        return s;
    }

    static bool isBindableKey(const juce::KeyPress& k)
    {
        const int code = k.getKeyCode();
        if (code == 0 || code == juce::KeyPress::escapeKey) return false;
        // Reject bare modifier keys (no actual key pressed)
        if (code == 16 || code == 17 || code == 18) return false;
        return k.getTextDescription().isNotEmpty();
    }

    static bool matches(const juce::String& desc, const juce::KeyPress& k)
    {
        if (desc.isEmpty()) return false;
        const auto target = juce::KeyPress::createFromDescription(desc);
        if (!target.isValid()) return false;
        if (target == k) return true;
        // Normalize case-insensitive letter matching with identical Ctrl/Alt/Shift flags
        const auto wantMods = target.getModifiers().getRawFlags()
            & (juce::ModifierKeys::ctrlModifier | juce::ModifierKeys::commandModifier
               | juce::ModifierKeys::altModifier | juce::ModifierKeys::shiftModifier);
        const auto gotMods = k.getModifiers().getRawFlags()
            & (juce::ModifierKeys::ctrlModifier | juce::ModifierKeys::commandModifier
               | juce::ModifierKeys::altModifier | juce::ModifierKeys::shiftModifier);
        if (wantMods != gotMods) return false;
        const int a = target.getKeyCode(), b = k.getKeyCode();
        if (a == b) return true;
        if (a >= 'a' && a <= 'z' && b == (a - 'a' + 'A')) return true;
        if (b >= 'a' && b <= 'z' && a == (b - 'a' + 'A')) return true;
        return false;
    }

    void refreshIfChanged()
    {
        const auto f = file();
        const auto mod = f.existsAsFile() ? f.getLastModificationTime().toMilliseconds() : juce::int64(0);
        if (loaded_ && mod == lastModMs_) return;
        load();
    }

    void load()
    {
        bindings_.clear();
        prevDesc_ = defaultPrevDesc();
        nextDesc_ = defaultNextDesc();
        const auto f = file();
        lastModMs_ = f.existsAsFile() ? f.getLastModificationTime().toMilliseconds() : juce::int64(0);
        loaded_ = true;
        if (!f.existsAsFile()) return;
        const auto parsed = juce::JSON::parse(f.loadFileAsString());
        if (auto* obj = parsed.getDynamicObject())
        {
            if (obj->hasProperty("prevKey")) prevDesc_ = obj->getProperty("prevKey").toString();
            if (obj->hasProperty("nextKey")) nextDesc_ = obj->getProperty("nextKey").toString();
            if (auto* map = obj->getProperty("presets").getDynamicObject())
            {
                for (const auto& kv : map->getProperties())
                {
                    const auto v = kv.value.toString().trim();
                    if (v.isNotEmpty())
                        bindings_[kv.name.toString()] = v;
                }
            }
        }
    }

    bool save()
    {
        auto* root = new juce::DynamicObject();
        root->setProperty("prevKey", prevDesc_);
        root->setProperty("nextKey", nextDesc_);
        auto* map = new juce::DynamicObject();
        for (const auto& kv : bindings_)
            if (kv.second.isNotEmpty())
                map->setProperty(kv.first, kv.second);
        root->setProperty("presets", juce::var(map));
        const auto f = file();
        const bool ok = f.replaceWithText(juce::JSON::toString(juce::var(root), true));
        lastModMs_ = f.existsAsFile() ? f.getLastModificationTime().toMilliseconds() : juce::int64(0);
        loaded_ = true;
        return ok;
    }

    juce::String getForPreset(const juce::String& presetKey)
    {
        refreshIfChanged();
        const auto it = bindings_.find(presetKey);
        return it != bindings_.end() ? it->second : juce::String();
    }

    // Assigns `keyDesc` (empty clears) to `presetKey`. Removes any conflicting preset assignment and returns its key.
    juce::String setForPreset(const juce::String& presetKey, const juce::String& keyDesc)
    {
        refreshIfChanged();
        juce::String replaced;
        const auto clean = keyDesc.trim();
        if (clean.isEmpty())
        {
            bindings_.erase(presetKey);
            save();
            return {};
        }
        const auto kp = juce::KeyPress::createFromDescription(clean);
        for (auto it = bindings_.begin(); it != bindings_.end(); )
        {
            if (it->first != presetKey && kp.isValid() && matches(it->second, kp))
            {
                replaced = it->first;
                it = bindings_.erase(it);
            }
            else
            {
                ++it;
            }
        }
        bindings_[presetKey] = clean;
        save();
        return replaced;
    }

    juce::String findPresetForKey(const juce::KeyPress& k)
    {
        refreshIfChanged();
        for (const auto& kv : bindings_)
            if (matches(kv.second, k))
                return kv.first;
        return {};
    }

    bool isPrevKey(const juce::KeyPress& k) { refreshIfChanged(); return matches(prevDesc_, k); }
    bool isNextKey(const juce::KeyPress& k) { refreshIfChanged(); return matches(nextDesc_, k); }
    juce::String prevDesc() { refreshIfChanged(); return prevDesc_; }
    juce::String nextDesc() { refreshIfChanged(); return nextDesc_; }

    // Modal key-capture prompt: press any key combination to bind, Backspace/Clear to remove, Esc to cancel.
    static void launchBindDialog(juce::Component* parent, const juce::String& presetDisplayName,
                                 const juce::String& currentDesc,
                                 std::function<void(bool accepted, const juce::String& newDesc)> onDone)
    {
        struct CaptureView final : juce::Component
        {
            CaptureView(const juce::String& name, const juce::String& cur,
                        std::function<void(bool, const juce::String&)> cb)
                : name_(name), current_(cur), onDone_(std::move(cb))
            {
                setWantsKeyboardFocus(true);
                clearBtn_.setButtonText("Clear hotkey");
                clearBtn_.setEnabled(cur.isNotEmpty());
                clearBtn_.onClick = [this] { finish(true, {}); };
                cancelBtn_.setButtonText("Cancel");
                cancelBtn_.onClick = [this] { finish(false, {}); };
                addAndMakeVisible(clearBtn_);
                addAndMakeVisible(cancelBtn_);
                setSize(390, 164);
                juce::MessageManager::callAsync([safe = juce::Component::SafePointer<CaptureView>(this)] {
                    if (safe != nullptr) safe->grabKeyboardFocus();
                });
            }

            void paint(juce::Graphics& g) override
            {
                g.fillAll(juce::Colour(0xff141416));
                auto r = getLocalBounds().reduced(16);
                g.setColour(juce::Colour(0xfff1f5f9));
                g.setFont(juce::FontOptions(14.0f, juce::Font::bold));
                g.drawText("Hotkey for: " + name_, r.removeFromTop(24), juce::Justification::centredLeft, true);
                r.removeFromTop(6);
                auto box = r.removeFromTop(44).toFloat();
                g.setColour(juce::Colour(0xff0b0d12));
                g.fillRoundedRectangle(box, 6.0f);
                g.setColour(juce::Colour(0xfff97316));
                g.drawRoundedRectangle(box, 6.0f, 1.4f);
                g.setColour(juce::Colour(0xff38bdf8));
                g.setFont(juce::FontOptions(13.5f, juce::Font::bold));
                g.drawText(current_.isNotEmpty()
                               ? "Current: " + PresetHotkeys::formatBadge(current_) + "   (press new key...)"
                               : "Press any key combination (e.g. F1, 1, Ctrl+1, Alt+M)...",
                           box.toNearestInt(), juce::Justification::centred, true);
                r.removeFromTop(6);
                g.setColour(juce::Colour(0xff8a8a92));
                g.setFont(juce::FontOptions(11.5f));
                g.drawText("Esc cancels. Backspace clears. Alt+Left / Alt+Right steps presets.",
                           r.removeFromTop(20), juce::Justification::centredLeft, true);
            }

            void resized() override
            {
                auto row = getLocalBounds().reduced(16).removeFromBottom(28);
                cancelBtn_.setBounds(row.removeFromRight(86));
                row.removeFromRight(8);
                clearBtn_.setBounds(row.removeFromRight(106));
            }

            bool keyPressed(const juce::KeyPress& k) override
            {
                if (k.getKeyCode() == juce::KeyPress::escapeKey)
                {
                    finish(false, {});
                    return true;
                }
                if ((k.getKeyCode() == juce::KeyPress::backspaceKey || k.getKeyCode() == juce::KeyPress::deleteKey)
                    && !k.getModifiers().isAnyModifierKeyDown())
                {
                    finish(true, {});
                    return true;
                }
                if (PresetHotkeys::isBindableKey(k))
                {
                    finish(true, k.getTextDescription());
                    return true;
                }
                return false;
            }

            void finish(bool accepted, const juce::String& desc)
            {
                if (finished_) return;
                finished_ = true;
                if (onDone_) onDone_(accepted, desc);
                if (auto* w = findParentComponentOfClass<juce::DialogWindow>())
                    w->exitModalState(accepted ? 1 : 0);
            }

            juce::String name_, current_;
            std::function<void(bool, const juce::String&)> onDone_;
            juce::TextButton clearBtn_, cancelBtn_;
            bool finished_ = false;
        };

        juce::DialogWindow::LaunchOptions o;
        o.content.setOwned(new CaptureView(presetDisplayName, currentDesc, std::move(onDone)));
        o.dialogTitle = "Set preset hotkey";
        o.dialogBackgroundColour = juce::Colour(0xff141416);
        o.escapeKeyTriggersCloseButton = true;
        o.useNativeTitleBar = true;
        o.resizable = false;
        o.componentToCentreAround = parent != nullptr ? parent->getTopLevelComponent() : nullptr;
        o.launchAsync();
    }

private:
    std::map<juce::String, juce::String> bindings_;
    juce::String prevDesc_ = defaultPrevDesc();
    juce::String nextDesc_ = defaultNextDesc();
    juce::int64 lastModMs_ = 0;
    bool loaded_ = false;
};

} // namespace tubforge
