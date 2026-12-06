#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace deepsynth {

enum class SlotCategory {
    OSC,
    WT_OSC,
    FILTER,
    ENV,
    VCA,
    LFO,
    SEQ,
    CLOCK,
    DELAY,
    REVERB,
    MIXER,
    DISTORTION,
    DRUM,
    NOISE,
    RANDOM,
    UTILITY,
    UNKNOWN
};

struct InstalledModuleEntry {
    std::string pluginSlug;
    std::string pluginName;
    std::string modelSlug;
    std::string name;
    SlotCategory category = SlotCategory::UNKNOWN;
    int preferenceRank = 50; // Higher is preferred; Fundamental gets 40 as fallback
};

class InstalledCatalog {
public:
    // Scans rack::plugin::plugins currently loaded in VCV Rack (UI thread only).
    static InstalledCatalog scanFromRackPlugins();

    // Pure classification helpers (usable in headless tests too).
    static SlotCategory classifyFromStrings(const std::vector<std::string>& tags,
                                            const std::string& pluginSlug,
                                            const std::string& modelSlug,
                                            const std::string& modelName);
    static int rankForPlugin(const std::string& pluginSlug, const std::string& modelSlug);

    void clear();
    void addEntry(InstalledModuleEntry entry);

    const InstalledModuleEntry* pickForSlot(SlotCategory cat,
                                            const std::string& brandFilter = "",
                                            uint32_t seed = 0,
                                            int nodeIndex = 0) const;

    std::vector<std::string> availableBrands() const;
    int pluginCount() const;
    int moduleCount() const { return static_cast<int>(entries_.size()); }
    const std::vector<InstalledModuleEntry>& entries() const { return entries_; }

private:
    std::vector<InstalledModuleEntry> entries_;
};

} // namespace deepsynth
