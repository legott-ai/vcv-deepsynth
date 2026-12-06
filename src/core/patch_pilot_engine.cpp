#include "patch_pilot_engine.hpp"

#include <jansson.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <sstream>

namespace deepsynth {

namespace {

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

bool containsAny(const std::string& hayLower, const std::string& hayRaw, const std::vector<const char*>& needles) {
    for (const char* n : needles) {
        if (hayLower.find(n) != std::string::npos || hayRaw.find(n) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::vector<std::string> splitClauses(const std::string& prompt) {
    // Split on ',', ';', '\n', ' and ', ' 그리고 ', ' 하고 '
    std::string s = prompt;
    auto replaceAll = [&](const std::string& from, const std::string& to) {
        size_t pos = 0;
        while ((pos = s.find(from, pos)) != std::string::npos) {
            s.replace(pos, from.size(), to);
            pos += to.size();
        }
    };
    replaceAll(";", ",");
    replaceAll("\n", ",");
    replaceAll(" and ", ",");
    replaceAll(" AND ", ",");
    replaceAll(" 그리고 ", ",");
    replaceAll(" 하고 ", ",");

    std::vector<std::string> clauses;
    std::stringstream ss(s);
    std::string item;
    while (std::getline(ss, item, ',')) {
        size_t start = item.find_first_not_of(" \t\r");
        if (start == std::string::npos) continue;
        size_t end = item.find_last_not_of(" \t\r");
        clauses.push_back(item.substr(start, end - start + 1));
    }
    if (clauses.empty() && !prompt.empty()) {
        clauses.push_back(prompt);
    }
    return clauses;
}

enum class Axis {
    NONE,
    CUTOFF,
    RESONANCE,
    ATTACK,
    DECAY_RELEASE,
    DRIVE,
    SPACE_WET,
    LEVEL,
    MOD_RATE
};

struct ClauseIntent {
    std::string moduleFilter; // empty = any matching module
    Axis axis = Axis::NONE;
    float direction = 0.0f; // +1 or -1
    float magnitude = 0.25f; // fraction of [min, max]
    std::string reason;
};

std::string detectModuleFilter(const std::string& low, const std::string& raw) {
    if (containsAny(low, raw, {"bass", "베이스", "서브"})) return "bass";
    if (containsAny(low, raw, {"kick", "킥"})) return "kick";
    if (containsAny(low, raw, {"hat", "하이햇", "햇"})) return "hat";
    if (containsAny(low, raw, {"lead", "리드"})) return "lead";
    if (containsAny(low, raw, {"pad", "패드"})) return "pad";
    if (containsAny(low, raw, {"vcf", "svf", "filter", "필터"})) return "filter";
    if (containsAny(low, raw, {"reverb", "리버브"})) return "reverb";
    if (containsAny(low, raw, {"delay", "딜레이", "에코"})) return "delay";
    if (containsAny(low, raw, {"dist", "드라이브", "새츄"})) return "dist";
    if (containsAny(low, raw, {"adsr", "env", "엔벨"})) return "adsr";
    if (containsAny(low, raw, {"vco", "osc", "오실"})) return "vco";
    if (containsAny(low, raw, {"lfo"})) return "lfo";
    if (containsAny(low, raw, {"mix", "vca", "믹서"})) return "mixer";
    return {};
}

std::vector<ClauseIntent> analyzeClause(const std::string& clause) {
    std::string low = toLowerAscii(clause);
    std::string modFilter = detectModuleFilter(low, clause);
    float boostMag = containsAny(low, clause, {"much", "way", "lot", "아주", "많이", "확", "크게"}) ? 0.35f : 0.22f;

    std::vector<ClauseIntent> intents;

    // 1. Cutoff / Brightness
    if (containsAny(low, clause, {"bright", "brighter", "open", "밝게", "열어", "선명", "cutoff"})) {
        float dir = containsAny(low, clause, {"down", "close", "낮", "닫", "줄"}) ? -1.0f : 1.0f;
        intents.push_back({modFilter, Axis::CUTOFF, dir, boostMag, "brightness/cutoff"});
    } else if (containsAny(low, clause, {"dark", "darker", "muffled", "warm", "어둡", "먹먹", "닫아"})) {
        intents.push_back({modFilter, Axis::CUTOFF, -1.0f, boostMag, "darker/warmer cutoff"});
    }

    // 2. Resonance
    if (containsAny(low, clause, {"acid", "squelch", "resonance", "res ", "레조넌스", "애시드", "공명"})) {
        float dir = containsAny(low, clause, {"less", "reduce", "lower", "줄", "내"}) ? -1.0f : 1.0f;
        intents.push_back({modFilter, Axis::RESONANCE, dir, boostMag, "resonance"});
    }

    // 3. Attack
    if (containsAny(low, clause, {"attack", "어택"})) {
        float dir = containsAny(low, clause, {"slow", "long", "soft", "느리", "길게", "올", "키"}) ? 1.0f : -1.0f;
        intents.push_back({modFilter, Axis::ATTACK, dir, boostMag, "envelope attack"});
    }

    // 4. Decay / Punch / Tightness
    if (containsAny(low, clause, {"punchy", "tight", "snappy", "short", "staccato", "펀치", "짧게", "타이트"})) {
        intents.push_back({modFilter, Axis::DECAY_RELEASE, -1.0f, boostMag, "tight/snappy decay"});
    } else if (containsAny(low, clause, {"long", "sustain", "decay", "길게", "디케이", "서스테인"})) {
        float dir = containsAny(low, clause, {"short", "less", "줄", "짧"}) ? -1.0f : 1.0f;
        intents.push_back({modFilter, Axis::DECAY_RELEASE, dir, boostMag, "longer decay/release"});
    }

    // 5. Drive / Aggression
    if (containsAny(low, clause, {"drive", "dirty", "gritty", "distort", "aggressive", "satur", "드라이브", "거칠", "왜곡", "강하"})) {
        float dir = containsAny(low, clause, {"clean", "less", "reduce", "깨끗", "줄", "내"}) ? -1.0f : 1.0f;
        intents.push_back({modFilter, Axis::DRIVE, dir, boostMag, "drive/saturation"});
    } else if (containsAny(low, clause, {"clean", "깨끗하게"})) {
        intents.push_back({modFilter, Axis::DRIVE, -1.0f, boostMag, "cleaner drive"});
    }

    // 6. Space / Reverb / Delay
    if (containsAny(low, clause, {"reverb", "delay", "echo", "space", "wet", "ambient", "리버브", "딜레이", "공간감", "잔향"})) {
        float dir = containsAny(low, clause, {"dry", "less", "reduce", "줄", "내", "빼"}) ? -1.0f : 1.0f;
        intents.push_back({modFilter, Axis::SPACE_WET, dir, boostMag, "space/wet mix"});
    } else if (containsAny(low, clause, {"dry", "드라이하게"})) {
        intents.push_back({modFilter, Axis::SPACE_WET, -1.0f, boostMag, "drier mix"});
    }

    // 7. Volume / Level
    if (containsAny(low, clause, {"louder", "turn up", "boost", "raise", "volume", "vol", "볼륨", "키워", "올려", "크게"})) {
        float dir = containsAny(low, clause, {"down", "lower", "quieter", "내", "줄", "작게"}) ? -1.0f : 1.0f;
        intents.push_back({modFilter, Axis::LEVEL, dir, boostMag, "level"});
    } else if (containsAny(low, clause, {"quieter", "softer", "turn down", "lower", "mute", "작게", "줄여", "내려"})) {
        intents.push_back({modFilter, Axis::LEVEL, -1.0f, boostMag, "quieter level"});
    }

    // 8. Modulation Rate
    if (containsAny(low, clause, {"faster", "wobble", "lfo", "rate", "speed", "빠르게", "느리게", "모듈"})) {
        float dir = containsAny(low, clause, {"slower", "slow", "느리게"}) ? -1.0f : 1.0f;
        intents.push_back({modFilter, Axis::MOD_RATE, dir, boostMag, "modulation rate"});
    }

    // Generic direction on explicit module filter without specific axis (e.g. "리버브 키워", "드라이브 올려줘")
    if (intents.empty() && !modFilter.empty()) {
        float dir = containsAny(low, clause, {"down", "less", "lower", "줄", "내", "작", "빼"}) ? -1.0f : 1.0f;
        Axis fallbackAxis = Axis::LEVEL;
        if (modFilter == "reverb" || modFilter == "delay") fallbackAxis = Axis::SPACE_WET;
        else if (modFilter == "dist") fallbackAxis = Axis::DRIVE;
        else if (modFilter == "filter") fallbackAxis = Axis::CUTOFF;
        intents.push_back({modFilter, fallbackAxis, dir, boostMag, "module steering"});
    }

    return intents;
}

bool moduleMatchesFilter(const RackParamDescriptor& d, const std::string& filter) {
    if (filter.empty()) return true;
    std::string modelLow = toLowerAscii(d.modelSlug + " " + d.pluginSlug + " " + d.name);
    if (filter == "filter") {
        return modelLow.find("vcf") != std::string::npos || modelLow.find("svf") != std::string::npos ||
               modelLow.find("filter") != std::string::npos;
    }
    if (filter == "reverb") {
        return modelLow.find("reverb") != std::string::npos || modelLow.find("plateau") != std::string::npos;
    }
    if (filter == "delay") {
        return modelLow.find("delay") != std::string::npos || modelLow.find("chrono") != std::string::npos;
    }
    if (filter == "dist") {
        return modelLow.find("dist") != std::string::npos || modelLow.find("debri") != std::string::npos ||
               modelLow.find("drive") != std::string::npos;
    }
    if (filter == "adsr") {
        return modelLow.find("adsr") != std::string::npos || modelLow.find("env") != std::string::npos;
    }
    if (filter == "mixer") {
        return modelLow.find("mix") != std::string::npos || modelLow.find("vca") != std::string::npos;
    }
    if (filter == "vco") {
        return modelLow.find("vco") != std::string::npos || modelLow.find("osc") != std::string::npos;
    }
    if (filter == "lfo") {
        return modelLow.find("lfo") != std::string::npos;
    }
    // Role cues ("hat", "bass", "kick", "lead", "pad"): check module name/plugin/model or mixer channel param name
    return modelLow.find(filter) != std::string::npos;
}

bool paramMatchesAxis(const RackParamDescriptor& d, Axis axis) {
    std::string pLow = toLowerAscii(d.name);
    std::string mLow = toLowerAscii(d.modelSlug);
    switch (axis) {
        case Axis::CUTOFF:
            return pLow.find("freq") != std::string::npos || pLow.find("cut") != std::string::npos ||
                   pLow.find("tone") != std::string::npos || pLow.find("damp") != std::string::npos ||
                   pLow.find("bright") != std::string::npos;
        case Axis::RESONANCE:
            return pLow.find("res") != std::string::npos || pLow == "q" || pLow.find("emph") != std::string::npos;
        case Axis::ATTACK:
            return pLow.find("attack") != std::string::npos || pLow == "atk";
        case Axis::DECAY_RELEASE:
            return pLow.find("decay") != std::string::npos || pLow.find("release") != std::string::npos ||
                   pLow.find("sustain") != std::string::npos;
        case Axis::DRIVE:
            return pLow.find("drive") != std::string::npos || pLow.find("satur") != std::string::npos ||
                   pLow.find("fold") != std::string::npos || pLow.find("dist") != std::string::npos ||
                   (mLow.find("dist") != std::string::npos && pLow.find("gain") != std::string::npos);
        case Axis::SPACE_WET:
            return pLow.find("mix") != std::string::npos || pLow.find("wet") != std::string::npos ||
                   pLow.find("feedback") != std::string::npos || pLow.find("time") != std::string::npos ||
                   ((mLow.find("reverb") != std::string::npos || mLow.find("delay") != std::string::npos) &&
                    pLow.find("decay") != std::string::npos);
        case Axis::LEVEL:
            return pLow.find("level") != std::string::npos || pLow.find("vol") != std::string::npos ||
                   pLow.find("gain") != std::string::npos || pLow.find("master") != std::string::npos ||
                   pLow.rfind("ch", 0) == 0;
        case Axis::MOD_RATE:
            return pLow.find("rate") != std::string::npos || pLow.find("fm") != std::string::npos ||
                   pLow.find("pwm") != std::string::npos ||
                   (mLow.find("lfo") != std::string::npos && pLow.find("freq") != std::string::npos);
        case Axis::NONE:
        default:
            return false;
    }
}

} // namespace

std::vector<ParamDelta> PatchPilotEngine::planLocalSteering(const std::string& prompt,
                                                             const std::vector<RackParamDescriptor>& inventory,
                                                             bool slotsOnly) {
    auto clauses = splitClauses(prompt);
    std::map<std::pair<int64_t, int>, ParamDelta> merged;

    for (const auto& clause : clauses) {
        auto intents = analyzeClause(clause);
        for (const auto& intent : intents) {
            for (const auto& d : inventory) {
                if (slotsOnly && d.mappedSlot < 0) continue;
                // Avoid changing VCO pitch when user asked for filter brightness unless explicitly targeting VCO
                if (intent.axis == Axis::CUTOFF && intent.moduleFilter.empty()) {
                    std::string mLow = toLowerAscii(d.modelSlug);
                    if (mLow.find("vco") != std::string::npos && toLowerAscii(d.name).find("freq") != std::string::npos) {
                        continue;
                    }
                }
                if (!moduleMatchesFilter(d, intent.moduleFilter)) {
                    // Fallback: if filter is a role cue (e.g. "hat") and no module matched by model/param name,
                    // allow Mixer/VCA level match only if param name includes it; already checked above.
                    continue;
                }
                if (!paramMatchesAxis(d, intent.axis)) continue;

                float span = std::max(1e-5f, d.maxVal - d.minVal);
                auto key = std::make_pair(d.moduleId, d.paramId);
                auto it = merged.find(key);
                float base = (it != merged.end()) ? it->second.toVal : d.currentVal;
                float target = std::clamp(base + intent.direction * intent.magnitude * span, d.minVal, d.maxVal);
                if (std::abs(target - d.currentVal) > 1e-4f) {
                    merged[key] = ParamDelta{d.moduleId, d.paramId, d.currentVal, target, intent.reason};
                }
            }
        }
    }

    std::vector<ParamDelta> out;
    out.reserve(merged.size());
    for (auto& kv : merged) {
        out.push_back(std::move(kv.second));
    }
    return out;
}

bool PatchPilotEngine::parseLlmSteeringJson(const std::string& llmResponseBody,
                                              const std::vector<RackParamDescriptor>& inventory,
                                              std::vector<ParamDelta>& outDeltas) {
    json_error_t err;
    json_t* root = json_loads(llmResponseBody.c_str(), 0, &err);
    if (!root) return false;

    std::string contentStr;
    json_t* choices = json_object_get(root, "choices");
    if (json_is_array(choices) && json_array_size(choices) > 0) {
        json_t* msg = json_object_get(json_array_get(choices, 0), "message");
        json_t* cnt = json_is_object(msg) ? json_object_get(msg, "content") : nullptr;
        if (cnt && json_is_string(cnt)) contentStr = json_string_value(cnt);
    } else if (json_object_get(root, "deltas")) {
        contentStr = llmResponseBody;
    }
    json_decref(root);
    if (contentStr.empty()) return false;

    size_t lbrace = contentStr.find('{');
    size_t rbrace = contentStr.rfind('}');
    if (lbrace == std::string::npos || rbrace == std::string::npos || rbrace <= lbrace) return false;

    json_t* parsed = json_loads(contentStr.substr(lbrace, rbrace - lbrace + 1).c_str(), 0, &err);
    if (!parsed) return false;
    json_t* deltasArr = json_object_get(parsed, "deltas");
    if (!json_is_array(deltasArr)) {
        json_decref(parsed);
        return false;
    }

    std::map<std::pair<int64_t, int>, RackParamDescriptor> byKey;
    for (const auto& d : inventory) {
        byKey[{d.moduleId, d.paramId}] = d;
    }

    outDeltas.clear();
    for (size_t i = 0; i < json_array_size(deltasArr); ++i) {
        json_t* item = json_array_get(deltasArr, i);
        int64_t mid = json_integer_value(json_object_get(item, "moduleId"));
        int pid = static_cast<int>(json_integer_value(json_object_get(item, "paramId")));
        json_t* tv = json_object_get(item, "toVal");
        if (!tv || !json_is_number(tv)) continue;
        auto it = byKey.find({mid, pid});
        if (it == byKey.end()) continue;
        float clamped = std::clamp(static_cast<float>(json_number_value(tv)), it->second.minVal, it->second.maxVal);
        const char* rsn = json_string_value(json_object_get(item, "reason"));
        outDeltas.push_back(ParamDelta{mid, pid, it->second.currentVal, clamped, rsn ? rsn : "llm"});
    }

    json_decref(parsed);
    return !outDeltas.empty();
}

std::string PatchPilotEngine::serializeInventoryJson(const std::vector<RackParamDescriptor>& inventory) {
    json_t* arr = json_array();
    for (const auto& d : inventory) {
        json_t* o = json_object();
        json_object_set_new(o, "moduleId", json_integer(d.moduleId));
        json_object_set_new(o, "model", json_string(d.modelSlug.c_str()));
        json_object_set_new(o, "paramId", json_integer(d.paramId));
        json_object_set_new(o, "name", json_string(d.name.c_str()));
        json_object_set_new(o, "min", json_real(d.minVal));
        json_object_set_new(o, "max", json_real(d.maxVal));
        json_object_set_new(o, "val", json_real(d.currentVal));
        if (d.mappedSlot >= 0) {
            json_object_set_new(o, "slot", json_integer(d.mappedSlot));
        }
        json_array_append_new(arr, o);
    }
    char* dumped = json_dumps(arr, JSON_COMPACT);
    std::string out = dumped ? dumped : "[]";
    if (dumped) std::free(dumped);
    json_decref(arr);
    return out;
}

std::vector<std::pair<std::pair<int64_t, int>, float>> PatchPilotEngine::evaluateMorph(const MorphPlan& plan, float t) {
    float clamped = std::clamp(t, 0.0f, 1.0f);
    // Smoothstep S-curve for musical automation feel
    float s = clamped * clamped * (3.0f - 2.0f * clamped);
    std::vector<std::pair<std::pair<int64_t, int>, float>> out;
    out.reserve(plan.deltas.size());
    for (const auto& d : plan.deltas) {
        float v = d.fromVal + (d.toVal - d.fromVal) * s;
        out.push_back({{d.moduleId, d.paramId}, v});
    }
    return out;
}

} // namespace deepsynth
