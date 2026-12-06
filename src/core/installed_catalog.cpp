#include "installed_catalog.hpp"

#include <rack.hpp>
#include <tag.hpp>

#include <algorithm>
#include <cctype>
#include <map>
#include <set>

namespace deepsynth {

namespace {

std::string lowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

bool hasAny(const std::string& hay, std::initializer_list<const char*> needles) {
    for (const char* n : needles) {
        if (hay.find(n) != std::string::npos) return true;
    }
    return false;
}

uint32_t mixHash(uint32_t seed, int idx, int catInt) {
    uint32_t x = seed ^ static_cast<uint32_t>(idx * 0x9e3779b1U) ^ static_cast<uint32_t>(catInt * 0x85ebca6bU);
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

} // namespace

SlotCategory InstalledCatalog::classifyFromStrings(const std::vector<std::string>& tags,
                                                     const std::string& pluginSlug,
                                                     const std::string& modelSlug,
                                                     const std::string& modelName) {
    std::string combined = lowerAscii(pluginSlug + " " + modelSlug + " " + modelName);
    std::string tagJoined;
    for (const auto& t : tags) {
        tagJoined += " " + lowerAscii(t);
    }

    // Reject blanks / visual panels
    if (hasAny(tagJoined, {"blank"}) || hasAny(combined, {"blankpanel", "blank_panel", "blank-panel"})) {
        return SlotCategory::UNKNOWN;
    }

    if (hasAny(combined, {"plaits", "braids", "macro", "wavetable", "vco2", "morph"}) ||
        hasAny(tagJoined, {"wavetable"})) {
        return SlotCategory::WT_OSC;
    }
    if (hasAny(tagJoined, {"drum", "percussion", "physical modeling"}) ||
        hasAny(combined, {"kick", "snare", "hat", "cymbal", "drum", "peaks", "basimilus"})) {
        return SlotCategory::DRUM;
    }
    if (hasAny(tagJoined, {"low-frequency oscillator", "lfo"}) || hasAny(combined, {"lfo"})) {
        return SlotCategory::LFO;
    }
    if (hasAny(tagJoined, {"clock generator"}) || hasAny(combined, {"clocked", "clocker", "masterclock"})) {
        return SlotCategory::CLOCK;
    }
    if (hasAny(tagJoined, {"sequencer", "arpeggiator"}) || hasAny(combined, {"seq", "step", "marbles", "turing"})) {
        return SlotCategory::SEQ;
    }
    if (hasAny(tagJoined, {"oscillator", "synth voice"}) || hasAny(combined, {"vco", "osc", "sine", "saw"})) {
        return SlotCategory::OSC;
    }
    if (hasAny(tagJoined, {"filter", "equalizer"}) || hasAny(combined, {"vcf", "svf", "filter", "ripples", "lpg", "ladder"})) {
        return SlotCategory::FILTER;
    }
    if (hasAny(tagJoined, {"envelope generator", "function generator"}) ||
        hasAny(combined, {"adsr", "env", "rampage", "maths", "tides", "function"})) {
        return SlotCategory::ENV;
    }
    if (hasAny(tagJoined, {"reverb"}) || hasAny(combined, {"reverb", "verb", "clouds", "plateau", "supercell"})) {
        return SlotCategory::REVERB;
    }
    if (hasAny(tagJoined, {"delay"}) || hasAny(combined, {"delay", "echo", "chronoblob", "tape"})) {
        return SlotCategory::DELAY;
    }
    if (hasAny(tagJoined, {"distortion", "waveshaper", "overdrive"}) ||
        hasAny(combined, {"dist", "drive", "fold", "satur", "debris", "crush"})) {
        return SlotCategory::DISTORTION;
    }
    if (hasAny(tagJoined, {"mixer"}) || hasAny(combined, {"mixer", "vcmix", "mixmaster", "summing"})) {
        return SlotCategory::MIXER;
    }
    if (hasAny(tagJoined, {"voltage-controlled amplifier"}) || hasAny(combined, {"vca"})) {
        return SlotCategory::VCA;
    }
    if (hasAny(tagJoined, {"noise"}) || hasAny(combined, {"noise"})) {
        return SlotCategory::NOISE;
    }
    if (hasAny(tagJoined, {"random", "sample and hold"}) || hasAny(combined, {"random", "s&h", "noise&h"})) {
        return SlotCategory::RANDOM;
    }
    if (hasAny(tagJoined, {"attenuator", "utility", "slew limiter", "dual/multiple", "multiple"})) {
        return SlotCategory::UTILITY;
    }
    return SlotCategory::UNKNOWN;
}

int InstalledCatalog::rankForPlugin(const std::string& pluginSlug, const std::string& modelSlug) {
    std::string p = lowerAscii(pluginSlug);
    std::string m = lowerAscii(modelSlug);
    if (p == "bogaudio") return 96;
    if (p == "audibleinstruments") return 93;
    if (p == "befaco") return 90;
    if (p.rfind("vult", 0) == 0) return 88;
    if (p.rfind("alm", 0) == 0) return 86;
    if (p == "countmodula") return 84;
    if (p == "jw-modules") return 82;
    if (p == "ml_modules") return 80;
    if (p == "hetrickcv") return 78;
    if (p == "as") return 76;
    if (p == "impromptumodular") return 75;
    if (p == "chowdsp") return 74;
    if (p == "valley") return 72;
    if (p == "fundamental") {
        // Keep Fundamental below user's curated third-party plugins so MY MODULES showcases them,
        // while keeping VCMixer/VCA-1 cleanly ranked above complex multi-bus mixers when needed.
        if (m == "vcmixer" || m == "vca-1") return 45;
        return 40;
    }
    return 65;
}

InstalledCatalog InstalledCatalog::scanFromRackPlugins() {
    InstalledCatalog cat;
    for (rack::plugin::Plugin* p : rack::plugin::plugins) {
        if (!p) continue;
        if (p->slug == "DeepSynth" || p->slug == "Core") continue;
        for (rack::plugin::Model* m : p->models) {
            if (!m || m->hidden) continue;
            std::vector<std::string> tags;
            tags.reserve(m->tagIds.size());
            for (int tid : m->tagIds) {
                tags.push_back(rack::tag::getTag(tid));
            }
            SlotCategory sc = classifyFromStrings(tags, p->slug, m->slug, m->name);
            if (sc == SlotCategory::UNKNOWN) continue;

            InstalledModuleEntry e;
            e.pluginSlug = p->slug;
            e.pluginName = p->name.empty() ? p->slug : p->name;
            e.modelSlug = m->slug;
            e.name = m->name.empty() ? m->slug : m->name;
            e.category = sc;
            e.preferenceRank = rankForPlugin(p->slug, m->slug);
            cat.addEntry(std::move(e));
        }
    }
    return cat;
}

void InstalledCatalog::clear() {
    entries_.clear();
}

void InstalledCatalog::addEntry(InstalledModuleEntry entry) {
    entries_.push_back(std::move(entry));
}

const InstalledModuleEntry* InstalledCatalog::pickForSlot(SlotCategory cat,
                                                          const std::string& brandFilter,
                                                          uint32_t seed,
                                                          int nodeIndex) const {
    if (entries_.empty() || cat == SlotCategory::UNKNOWN) return nullptr;
    std::string bfLow = lowerAscii(brandFilter);

    auto collect = [&](SlotCategory targetCat, const std::string& filterLow) {
        std::vector<const InstalledModuleEntry*> cands;
        for (const auto& e : entries_) {
            if (e.category != targetCat) continue;
            if (!filterLow.empty() && lowerAscii(e.pluginSlug) != filterLow) continue;
            cands.push_back(&e);
        }
        return cands;
    };

    auto cands = collect(cat, bfLow);
    if (cands.empty() && !bfLow.empty()) {
        // Fallback across all installed plugins if the filtered brand lacks this slot type.
        cands = collect(cat, "");
    }
    if (cands.empty() && cat == SlotCategory::WT_OSC) {
        cands = collect(SlotCategory::OSC, bfLow);
        if (cands.empty()) cands = collect(SlotCategory::OSC, "");
    } else if (cands.empty() && cat == SlotCategory::REVERB) {
        cands = collect(SlotCategory::DELAY, bfLow);
        if (cands.empty()) cands = collect(SlotCategory::DELAY, "");
    } else if (cands.empty() && cat == SlotCategory::CLOCK) {
        cands = collect(SlotCategory::LFO, bfLow);
        if (cands.empty()) cands = collect(SlotCategory::LFO, "");
    }
    if (cands.empty()) return nullptr;

    std::stable_sort(cands.begin(), cands.end(), [](const InstalledModuleEntry* a, const InstalledModuleEntry* b) {
        if (a->preferenceRank != b->preferenceRank) return a->preferenceRank > b->preferenceRank;
        if (a->pluginSlug != b->pluginSlug) return a->pluginSlug < b->pluginSlug;
        return a->modelSlug < b->modelSlug;
    });

    // When seed == 0, deterministically pick top ranked; otherwise pick among top third-party candidates.
    size_t poolCount = 0;
    const int topRank = cands.front()->preferenceRank;
    for (const auto* e : cands) {
        if (e->preferenceRank >= std::max(60, topRank - 18)) {
            ++poolCount;
        }
    }
    if (poolCount == 0) poolCount = 1;
    if (seed == 0) {
        return cands.front();
    }
    uint32_t h = mixHash(seed, nodeIndex, static_cast<int>(cat));
    return cands[h % poolCount];
}

std::vector<std::string> InstalledCatalog::availableBrands() const {
    std::map<std::string, int> counts;
    for (const auto& e : entries_) {
        if (e.category != SlotCategory::UNKNOWN) {
            counts[e.pluginSlug]++;
        }
    }
    std::vector<std::pair<std::string, int>> ranked(counts.begin(), counts.end());
    std::sort(ranked.begin(), ranked.end(), [&](const auto& a, const auto& b) {
        int ra = rankForPlugin(a.first, "");
        int rb = rankForPlugin(b.first, "");
        if (ra != rb) return ra > rb;
        if (a.second != b.second) return a.second > b.second;
        return a.first < b.first;
    });
    std::vector<std::string> out;
    out.reserve(ranked.size());
    for (const auto& p : ranked) out.push_back(p.first);
    return out;
}

int InstalledCatalog::pluginCount() const {
    std::set<std::string> uniq;
    for (const auto& e : entries_) uniq.insert(e.pluginSlug);
    return static_cast<int>(uniq.size());
}

} // namespace deepsynth
