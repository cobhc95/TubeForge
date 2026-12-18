#pragma once
// Update check: at most once a day, and only while the TubeForge window is open, ask GitHub for the version number of
// the latest release. Nothing is downloaded or installed: when there is a newer version the header says so, and the
// release page opens in the player's own browser only when they press the button. The player can turn it off at any time.
// The choice and the last result are kept for every project and both plugin instances, in
// Documents/TubeForge/Settings/Updates.settings.

#include <juce_core/juce_core.h>
#include <juce_data_structures/juce_data_structures.h>
#include <functional>
#include "PresetRow.h"

namespace tubforge::updates
{
inline constexpr const char* kLatestReleaseApi = "https://api.github.com/repos/cobhc95/TubeForge/releases/latest";
inline constexpr const char* kReleasesPage     = "https://github.com/cobhc95/TubeForge/releases";
inline constexpr juce::int64 kDayMs = 24LL * 60 * 60 * 1000;

// true when version a is newer than version b ("0.1.12" > "0.1.11"; a leading "v" and a "-beta" part are ignored)
inline bool isNewer(juce::String a, juce::String b)
{
    auto parts = [](juce::String v) {
        v = v.trim().trimCharactersAtStart("vV").upToFirstOccurrenceOf("-", false, false);
        juce::Array<int> out;
        for (const auto& p : juce::StringArray::fromTokens(v, ".", {})) out.add(p.getIntValue());
        return out;
    };
    const auto x = parts(a), y = parts(b);
    for (int i = 0; i < juce::jmax(x.size(), y.size()); ++i)
    {
        const int u = i < x.size() ? x[i] : 0, w = i < y.size() ? y[i] : 0;
        if (u != w) return u > w;
    }
    return false;
}

// the settings file, opened for one read or change (so every plugin instance sees the others' changes)
inline void withSettings(const std::function<void(juce::PropertiesFile&)>& fn)
{
    static juce::InterProcessLock lock("TubeForgeUpdates");
    juce::PropertiesFile::Options o;
    o.applicationName = "Updates";
    o.filenameSuffix = ".settings";
    o.folderName = "TubeForge";
    o.osxLibrarySubFolder = "Application Support";
    o.processLock = &lock;
    juce::PropertiesFile p(presetstore::folder("Settings").getChildFile("Updates.settings"),o);
    fn(p);
    p.saveIfNeeded();
}

inline bool isEnabled()          { bool on = true; withSettings([&](auto& p) { on = p.getBoolValue("checkDaily", true); }); return on; }
inline void setEnabled(bool on)  { withSettings([&](auto& p) { p.setValue("checkDaily", on); }); }
inline juce::Time lastCheck()    { juce::int64 t = 0; withSettings([&](auto& p) { t = p.getValue("lastCheckMs").getLargeIntValue(); }); return juce::Time(t); }

// the newer version, or {} when there is none or checks are off
inline juce::String availableVersion(const juce::String& current)
{
    juce::String latest; bool on = true;
    withSettings([&](auto& p) { on = p.getBoolValue("checkDaily", true); latest = p.getValue("latestVersion"); });
    return on && latest.isNotEmpty() && isNewer(latest, current) ? latest : juce::String();
}
inline bool isDismissed(const juce::String& v) { juce::String d; withSettings([&](auto& p) { d = p.getValue("dismissedVersion"); }); return d == v; }
inline void dismiss(const juce::String& v)     { withSettings([&](auto& p) { p.setValue("dismissedVersion", v); }); }

// the release page to open: only ever a page on github.com
inline juce::String releasePage()
{
    juce::String u; withSettings([&](auto& p) { u = p.getValue("latestUrl"); });
    return u.startsWith("https://github.com/") ? u : juce::String(kReleasesPage);
}

// true when checks are on and the last one is a day old or more; counts the check as done now, success or not,
// so there is never more than one request a day
inline bool claimCheckIfDue()
{
    bool due = false;
    withSettings([&](auto& p) {
        if (!p.getBoolValue("checkDaily", true)) return;
        const auto now = juce::Time::currentTimeMillis();
        if (now - p.getValue("lastCheckMs").getLargeIntValue() < kDayMs) return;
        p.setValue("lastCheckMs", juce::String(now));
        due = true;
    });
    return due;
}

// One check, in the background. Owned by the editor: closing the window cancels it.
class Fetch : public juce::Thread
{
public:
    Fetch() : juce::Thread("TubeForge update check") {}
    ~Fetch() override { stopThread(4000); }

    void run() override
    {
        // a plain GET of public release data; the request carries no information about the player
        const auto opts = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
                              .withConnectionTimeoutMs(8000)
                              .withExtraHeaders("Accept: application/vnd.github+json\r\nUser-Agent: TubeForge-update-check")
                              .withProgressCallback([this](int, int) { return !threadShouldExit(); });
        auto in = juce::URL(kLatestReleaseApi).createInputStream(opts);
        if (in == nullptr || threadShouldExit()) return;
        const auto v = juce::JSON::parse(in->readEntireStreamAsString());
        const auto tag = v.getProperty("tag_name", {}).toString().trim();
        if (tag.isEmpty() || static_cast<bool>(v.getProperty("draft", false)) || static_cast<bool>(v.getProperty("prerelease", false))) return;
        const auto url = v.getProperty("html_url", {}).toString().trim();
        withSettings([&](auto& p) {
            p.setValue("latestVersion", tag.trimCharactersAtStart("vV"));
            p.setValue("latestUrl", url);
        });
    }
};
} // namespace tubforge::updates
