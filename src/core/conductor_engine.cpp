#include "conductor_engine.hpp"

#include <jansson.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace deepsynth {

namespace {

constexpr float kPulseSec = 0.01f;

// Index of `role` in `list`, or -1.
int roleRank(const char* role, const char* const* list, size_t n) {
    if (!role) return -1;
    for (size_t i = 0; i < n; ++i) {
        if (std::strcmp(role, list[i]) == 0) return static_cast<int>(i);
    }
    return -1;
}

std::string toLower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

double numberOr(json_t* v, double def) {
    return (v && json_is_number(v)) ? json_number_value(v) : def;
}

// ---------------------------------------------------------------------------
// Tonality
// ---------------------------------------------------------------------------

struct Tonality {
    int rootPc = 0;                  // 0 = C
    std::vector<int> scale;          // semitone offsets from the root
};

// "C", "C#", "Db", "F#m" ... -> pitch class, or -1.
int parseNoteName(const std::string& name) {
    if (name.empty()) return -1;
    static const int kNat[7] = {9, 11, 0, 2, 4, 5, 7}; // A..G
    char c = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
    if (c < 'A' || c > 'G') return -1;
    int pc = kNat[c - 'A'];
    if (name.size() > 1) {
        if (name[1] == '#') pc += 1;
        else if (name[1] == 'b') pc -= 1;
    }
    return (pc % 12 + 12) % 12;
}

std::vector<int> scaleIntervals(const std::string& scaleName) {
    const std::string s = toLower(scaleName);
    if (s == "major" || s == "maj" || s == "ionian") return {0, 2, 4, 5, 7, 9, 11};
    if (s == "dorian") return {0, 2, 3, 5, 7, 9, 10};
    if (s == "phrygian") return {0, 1, 3, 5, 7, 8, 10};
    if (s == "lydian") return {0, 2, 4, 6, 7, 9, 11};
    if (s == "mixolydian") return {0, 2, 4, 5, 7, 9, 10};
    if (s == "locrian") return {0, 1, 3, 5, 6, 8, 10};
    if (s == "harmonic_minor" || s == "harmonic minor") return {0, 2, 3, 5, 7, 8, 11};
    if (s == "minor_pentatonic" || s == "pentatonic_minor") return {0, 3, 5, 7, 10};
    if (s == "major_pentatonic" || s == "pentatonic_major" || s == "pentatonic") return {0, 2, 4, 7, 9};
    return {0, 2, 3, 5, 7, 8, 10}; // natural minor / aeolian (default)
}

std::string shortScaleName(const std::string& scaleName) {
    const std::string s = toLower(scaleName);
    if (s == "minor" || s == "aeolian" || s == "min") return "min";
    if (s == "major" || s == "ionian" || s == "maj") return "maj";
    return s.empty() ? "min" : s;
}

bool pcInScale(const Tonality& t, int pc) {
    const int rel = ((pc - t.rootPc) % 12 + 12) % 12;
    return std::find(t.scale.begin(), t.scale.end(), rel) != t.scale.end();
}

// Nearest scale pitch class to `pc` (ties resolve downward).
int snapPcToScale(const Tonality& t, int pc) {
    for (int d = 0; d < 7; ++d) {
        if (pcInScale(t, pc - d)) return ((pc - d) % 12 + 12) % 12;
        if (pcInScale(t, pc + d)) return ((pc + d) % 12 + 12) % 12;
    }
    return t.rootPc;
}

// MIDI note of pitch class `pc` in the octave starting at `baseMidi`.
int midiInOctave(int pc, int baseMidi) {
    return baseMidi + ((pc - baseMidi) % 12 + 12) % 12;
}

// Scale-locked pitch classes a bar should use: the harmonic plan's chord tones that sit in the
// scale (chord root first), else root / fifth / third of the key.
std::vector<int> barPitchClasses(const Tonality& t, json_t* harmonicPlan, int bar) {
    std::vector<int> pcs;
    json_t* best = nullptr;
    int bestBar = -1;
    if (json_is_array(harmonicPlan)) {
        for (size_t i = 0; i < json_array_size(harmonicPlan); ++i) {
            json_t* e = json_array_get(harmonicPlan, i);
            if (!json_is_object(e)) continue;
            json_t* b = json_object_get(e, "bar");
            int eb = (b && json_is_integer(b)) ? static_cast<int>(json_integer_value(b)) : static_cast<int>(i);
            if (eb <= bar && eb > bestBar) {
                bestBar = eb;
                best = e;
            }
        }
    }
    if (best) {
        json_t* root = json_object_get(best, "root_pc");
        if (root && json_is_integer(root)) {
            pcs.push_back(snapPcToScale(t, static_cast<int>(json_integer_value(root)) % 12));
        }
        json_t* chroma = json_object_get(best, "chroma");
        if (json_is_array(chroma)) {
            for (size_t i = 0; i < json_array_size(chroma); ++i) {
                json_t* c = json_array_get(chroma, i);
                if (!json_is_integer(c)) continue;
                int pc = (static_cast<int>(json_integer_value(c)) % 12 + 12) % 12;
                if (pcInScale(t, pc) && std::find(pcs.begin(), pcs.end(), pc) == pcs.end()) pcs.push_back(pc);
            }
        }
    }
    if (pcs.empty()) {
        pcs.push_back(t.rootPc);
        if (t.scale.size() > 4) pcs.push_back((t.rootPc + t.scale[4]) % 12); // fifth
        if (t.scale.size() > 2) pcs.push_back((t.rootPc + t.scale[2]) % 12); // third
    }
    return pcs;
}

// ---------------------------------------------------------------------------
// Lanes
// ---------------------------------------------------------------------------

void parseRhythmInto(json_t* rhythmObj, const char* const* roles, size_t nRoles, std::array<bool, 16>& out) {
    if (!json_is_object(rhythmObj)) return;
    for (size_t r = 0; r < nRoles; ++r) {
        json_t* arr = json_object_get(rhythmObj, roles[r]);
        if (!json_is_array(arr)) continue;
        size_t len = std::min<size_t>(16, json_array_size(arr));
        for (size_t i = 0; i < len; ++i) {
            if (json_number_value(json_array_get(arr, i)) > 0.0) {
                out[i] = true;
            }
        }
        return;
    }
}

bool laneHasActivity(json_t* rhythmObj, json_t* noteLanesObj, const char* role) {
    json_t* notes = json_is_object(noteLanesObj) ? json_object_get(noteLanesObj, role) : nullptr;
    if (json_is_array(notes) && json_array_size(notes) > 0) return true;
    json_t* arr = json_is_object(rhythmObj) ? json_object_get(rhythmObj, role) : nullptr;
    if (!json_is_array(arr)) return false;
    for (size_t i = 0; i < json_array_size(arr); ++i) {
        if (json_number_value(json_array_get(arr, i)) > 0.0) return true;
    }
    return false;
}

// One pitched lane (bass or lead). The first role in `roles` with any activity in this section
// supplies both its rhythm gates and its note events. Gated steps without a usable pitch get a
// scale-locked pitch from the tonality / harmonic plan instead of a flat default voltage.
void parseNotesInto(json_t* noteLanesObj,
                    json_t* rhythmObj,
                    const char* const* roles,
                    size_t nRoles,
                    const std::vector<int>& fillPcs,
                    int baseMidi,
                    std::array<NoteStep, 16>& out) {
    for (auto& s : out) {
        s.gate = false;
        s.vOct = static_cast<float>(midiInOctave(fillPcs.front(), baseMidi) - 60) / 12.0f;
        s.velocity = 0.8f;
        s.lengthSteps = 1;
    }
    const char* role = nullptr;
    for (size_t r = 0; r < nRoles && !role; ++r) {
        if (laneHasActivity(rhythmObj, noteLanesObj, roles[r])) role = roles[r];
    }
    if (!role) return;

    std::array<bool, 16> pitched{};
    json_t* rhythm = json_is_object(rhythmObj) ? json_object_get(rhythmObj, role) : nullptr;
    if (json_is_array(rhythm)) {
        size_t len = std::min<size_t>(16, json_array_size(rhythm));
        for (size_t i = 0; i < len; ++i) {
            if (json_number_value(json_array_get(rhythm, i)) > 0.0) out[i].gate = true;
        }
    }
    json_t* notes = json_is_object(noteLanesObj) ? json_object_get(noteLanesObj, role) : nullptr;
    if (json_is_array(notes)) {
        for (size_t i = 0; i < json_array_size(notes); ++i) {
            json_t* ev = json_array_get(notes, i);
            if (!json_is_object(ev)) continue;
            json_t* st = json_object_get(ev, "step");
            if (!st || !json_is_integer(st)) continue;
            int step1 = static_cast<int>(json_integer_value(st));
            if (step1 < 1 || step1 > 16) continue;
            const int idx = step1 - 1;
            out[idx].gate = true;
            json_t* mn = json_object_get(ev, "midi_note");
            json_t* pcv = json_object_get(ev, "pitch_cv");
            if (mn && json_is_number(mn) && std::isfinite(json_number_value(mn))) {
                out[idx].vOct = static_cast<float>((json_number_value(mn) - 60.0) / 12.0);
                pitched[idx] = true;
            } else if (pcv && json_is_number(pcv) && std::isfinite(json_number_value(pcv))) {
                out[idx].vOct = static_cast<float>(json_number_value(pcv));
                pitched[idx] = true;
            }
            json_t* vel = json_object_get(ev, "velocity");
            if (vel && json_is_number(vel) && std::isfinite(json_number_value(vel))) {
                out[idx].velocity = std::clamp(static_cast<float>(json_number_value(vel)), 0.05f, 1.0f);
            }
            json_t* l = json_object_get(ev, "length");
            if (l && json_is_integer(l)) {
                out[idx].lengthSteps = std::clamp(static_cast<int>(json_integer_value(l)), 1, 16);
            }
        }
    }
    // Fill unpitched gates by walking the bar's chord tones in order (root first).
    int k = 0;
    for (size_t i = 0; i < 16; ++i) {
        if (!out[i].gate || pitched[i]) continue;
        const int pc = fillPcs[static_cast<size_t>(k) % fillPcs.size()];
        out[i].vOct = static_cast<float>(midiInOctave(pc, baseMidi) - 60) / 12.0f;
        ++k;
    }
}

// ---------------------------------------------------------------------------
// Energy
// ---------------------------------------------------------------------------

// Section-name prior for energy (0..1) and whether the section rises.
float nameEnergyPrior(const std::string& rawName, bool& rises) {
    const std::string n = toLower(rawName);
    auto has = [&](const char* s) { return n.find(s) != std::string::npos; };
    rises = false;
    if (has("drop") || has("peak") || has("climax") || has("chorus") || has("main")) return 0.9f;
    if (has("build") || has("rise") || has("riser") || has("pre")) {
        rises = true;
        return 0.6f;
    }
    if (has("break") || has("bridge") || has("ambient") || has("interlude")) return 0.3f;
    if (has("intro") || has("outro") || has("end")) return 0.25f;
    if (has("verse") || has("groove")) return 0.55f;
    return 0.5f;
}

// Explicit energy on a JSON object: `target_energy` or `energy` (0..1, or 0..10 scaled down).
bool explicitEnergy(json_t* obj, float& out) {
    if (!json_is_object(obj)) return false;
    for (const char* key : {"target_energy", "energy"}) {
        json_t* v = json_object_get(obj, key);
        if (v && json_is_number(v) && std::isfinite(json_number_value(v))) {
            double e = json_number_value(v);
            if (e > 1.0) e /= 10.0;
            out = std::clamp(static_cast<float>(e), 0.0f, 1.0f);
            return true;
        }
    }
    return false;
}

} // namespace

ConductorEngine::ConductorEngine() {
    ArrangementPlan def;
    def.bpm = 128.0;
    def.key = "C:min";
    def.totalBars = 16;
    ArrangementSection sec;
    sec.name = "init";
    sec.startBar = 0;
    sec.bars = 16;
    for (int i = 0; i < 16; i += 4) sec.lanes.kickGates[i] = true;
    for (int i = 2; i < 16; i += 4) sec.lanes.hatGates[i] = true;
    def.sections.push_back(sec);
    plans_[0] = def;
    plans_[1] = def;
    plans_[2] = def;
    metaKey_ = def.key;
    metaBpm_ = def.bpm;
    metaTotalBars_ = def.totalBars;
    metaSectionNames_ = {sec.name};
}

bool ConductorEngine::parseArrangementJson(const std::string& jsonStr,
                                             ArrangementPlan& outPlan,
                                             std::string& outErr) {
    json_error_t err;
    json_t* root = json_loads(jsonStr.c_str(), 0, &err);
    if (!root) {
        outErr = std::string("JSON parse error: ") + err.text;
        return false;
    }
    if (!json_is_object(root)) {
        json_decref(root);
        outErr = "arrangement response is not an object";
        return false;
    }

    ArrangementPlan plan;
    if (json_t* pid = json_object_get(root, "patch_id"); pid && json_is_string(pid)) {
        plan.patchId = json_string_value(pid);
    }
    if (json_t* k = json_object_get(root, "key"); k && json_is_string(k)) {
        plan.key = json_string_value(k);
    }
    if (json_t* b = json_object_get(root, "bpm"); b && json_is_number(b) && std::isfinite(json_number_value(b))) {
        plan.bpm = std::clamp(json_number_value(b), 40.0, 220.0);
    }

    json_t* arrObj = json_object_get(root, "arrangement");
    json_t* harmonicPlan = nullptr;
    Tonality tonality;
    tonality.scale = scaleIntervals("minor");
    if (json_is_object(arrObj)) {
        if (json_t* tb = json_object_get(arrObj, "total_bars"); tb && json_is_integer(tb)) {
            plan.totalBars = std::max(1, static_cast<int>(json_integer_value(tb)));
        }
        if (plan.bpm == 128.0) {
            if (json_t* b = json_object_get(arrObj, "bpm"); b && json_is_number(b) && std::isfinite(json_number_value(b))) {
                plan.bpm = std::clamp(json_number_value(b), 40.0, 220.0);
            }
        }
        harmonicPlan = json_object_get(arrObj, "harmonic_plan");
        json_t* ton = json_object_get(arrObj, "tonality");
        if (json_is_object(ton)) {
            json_t* tk = json_object_get(ton, "key");
            json_t* ts = json_object_get(ton, "scale");
            const std::string keyName = (tk && json_is_string(tk)) ? json_string_value(tk) : "";
            const std::string scaleName = (ts && json_is_string(ts)) ? json_string_value(ts) : "minor";
            const int pc = parseNoteName(keyName);
            if (pc >= 0) {
                tonality.rootPc = pc;
                tonality.scale = scaleIntervals(scaleName);
                plan.key = keyName + ":" + shortScaleName(scaleName);
            }
        }
    }
    if (tonality.rootPc == 0 && plan.key != "C:min") {
        // Top-level "key" such as "F#:min" when no arrangement.tonality was given.
        const size_t colon = plan.key.find(':');
        const int pc = parseNoteName(plan.key.substr(0, colon));
        if (pc >= 0) {
            tonality.rootPc = pc;
            if (colon != std::string::npos) tonality.scale = scaleIntervals(plan.key.substr(colon + 1));
        }
    }

    json_t* cuesheet = json_object_get(root, "cuesheet");
    json_t* sections = json_is_object(cuesheet) ? json_object_get(cuesheet, "sections") : nullptr;
    if (!json_is_array(sections) && json_is_object(arrObj)) {
        sections = json_object_get(arrObj, "sections");
    }
    if (!json_is_array(sections) || json_array_size(sections) == 0) {
        json_decref(root);
        outErr = "missing cuesheet.sections";
        return false;
    }

    json_t* phrases = json_object_get(root, "phrases");
    json_t* pc = json_object_get(root, "performance_contract");
    json_t* pcSections = json_is_object(pc) ? json_object_get(pc, "sections") : nullptr;

    static constexpr const char* kKickRoles[] = {"kick"};
    static constexpr const char* kHatRoles[] = {"closed_hat", "open_hat", "clap_snare", "ride_cymbal", "perc_tom"};
    static constexpr const char* kBassRoles[] = {"acid_bass", "bass", "rolling_bass", "sub_bass"};
    static constexpr const char* kLeadRoles[] = {"lead", "lead_hook", "synth_stab"};
    static constexpr const char* kPadRoles[] = {"pad_texture", "pad", "dub_delay_fx", "noise_fx"};

    const size_t nSecs = json_array_size(sections);
    // Largest active-role count, so density is relative to this arrangement.
    size_t maxActive = 1;
    for (size_t i = 0; i < nSecs; ++i) {
        json_t* act = json_object_get(json_array_get(sections, i), "active");
        if (json_is_array(act)) maxActive = std::max(maxActive, json_array_size(act));
    }

    int runningBar = 0;
    for (size_t i = 0; i < nSecs; ++i) {
        json_t* sObj = json_array_get(sections, i);
        if (!json_is_object(sObj)) continue;

        ArrangementSection sec;
        if (json_t* nm = json_object_get(sObj, "name"); nm && json_is_string(nm)) {
            sec.name = json_string_value(nm);
        } else {
            sec.name = "sec_" + std::to_string(i);
        }
        sec.bars = std::clamp(static_cast<int>(numberOr(json_object_get(sObj, "bars"), 1.0)), 1, 4096);
        json_t* sb = json_object_get(sObj, "start_bar");
        sec.startBar = (sb && json_is_integer(sb)) ? std::max(0, static_cast<int>(json_integer_value(sb))) : runningBar;
        runningBar = sec.startBar + sec.bars;

        json_t* rhythm = json_object_get(sObj, "rhythm");
        json_t* noteLanes = json_object_get(sObj, "note_lanes");
        parseRhythmInto(rhythm, kKickRoles, 1, sec.lanes.kickGates);
        parseRhythmInto(rhythm, kHatRoles, 5, sec.lanes.hatGates);
        const std::vector<int> fillPcs = barPitchClasses(tonality, harmonicPlan, sec.startBar);
        parseNotesInto(noteLanes, rhythm, kBassRoles, 4, fillPcs, 36, sec.lanes.bassSteps);
        parseNotesInto(noteLanes, rhythm, kLeadRoles, 3, fillPcs, 60, sec.lanes.leadSteps);

        // Automation: level ramps per lane (the highest-priority role of each lane wins).
        int kickRank = 99, hatRank = 99, bassRank = 99, leadRank = 99, padRank = 99;
        double levelFromSum = 0.0, levelToSum = 0.0;
        int levelCount = 0;
        if (json_t* autoArr = json_object_get(sObj, "automation"); json_is_array(autoArr)) {
            for (size_t a = 0; a < json_array_size(autoArr); ++a) {
                json_t* item = json_array_get(autoArr, a);
                if (!json_is_object(item)) continue;
                json_t* param = json_object_get(item, "param");
                if (param && json_is_string(param) && std::strcmp(json_string_value(param), "level") != 0) continue;
                const char* role = json_string_value(json_object_get(item, "role"));
                const float fromV = std::clamp(static_cast<float>(numberOr(json_object_get(item, "from"), 0.0)), 0.0f, 1.0f);
                const float toV = std::clamp(static_cast<float>(numberOr(json_object_get(item, "to"), fromV)), 0.0f, 1.0f);
                levelFromSum += fromV;
                levelToSum += toV;
                ++levelCount;
                int rank;
                if ((rank = roleRank(role, kKickRoles, 1)) >= 0 && rank < kickRank) {
                    kickRank = rank;
                    sec.lanes.kickLevelStart = fromV;
                    sec.lanes.kickLevelEnd = toV;
                } else if ((rank = roleRank(role, kHatRoles, 5)) >= 0 && rank < hatRank) {
                    hatRank = rank;
                    sec.lanes.hatLevelStart = fromV;
                    sec.lanes.hatLevelEnd = toV;
                } else if ((rank = roleRank(role, kBassRoles, 4)) >= 0 && rank < bassRank) {
                    bassRank = rank;
                    sec.lanes.bassLevelStart = fromV;
                    sec.lanes.bassLevelEnd = toV;
                } else if ((rank = roleRank(role, kLeadRoles, 3)) >= 0 && rank < leadRank) {
                    leadRank = rank;
                    sec.lanes.leadLevelStart = fromV;
                    sec.lanes.leadLevelEnd = toV;
                } else if ((rank = roleRank(role, kPadRoles, 4)) >= 0 && rank < padRank) {
                    padRank = rank;
                    sec.lanes.padLevelStart = fromV;
                    sec.lanes.padLevelEnd = toV;
                }
            }
        }

        // Energy: explicit value if the server gave one; otherwise derived from the section
        // name, how many roles play, and the mean automated level, ramping across the section.
        float explicitE = 0.0f;
        json_t* phrase = (json_is_array(phrases) && i < json_array_size(phrases)) ? json_array_get(phrases, i) : nullptr;
        if (explicitEnergy(sObj, explicitE) || explicitEnergy(phrase, explicitE)) {
            sec.lanes.energy = explicitE;
            sec.lanes.energyEnd = explicitE;
        } else {
            bool rises = false;
            const float prior = nameEnergyPrior(sec.name, rises);
            json_t* act = json_object_get(sObj, "active");
            const float density = json_is_array(act)
                                      ? static_cast<float>(json_array_size(act)) / static_cast<float>(maxActive)
                                      : 0.5f;
            const float lvlFrom = levelCount ? static_cast<float>(levelFromSum / levelCount) : 0.5f;
            const float lvlTo = levelCount ? static_cast<float>(levelToSum / levelCount) : 0.5f;
            const float start = 0.5f * prior + 0.3f * density + 0.2f * lvlFrom;
            float end = 0.5f * prior + 0.3f * density + 0.2f * lvlTo;
            if (rises) end += 0.2f;
            sec.lanes.energy = std::clamp(start, 0.0f, 1.0f);
            sec.lanes.energyEnd = std::clamp(end, 0.0f, 1.0f);
        }

        if (json_is_array(pcSections) && i < json_array_size(pcSections)) {
            json_t* pSec = json_array_get(pcSections, i);
            json_t* evs = json_object_get(pSec, "events");
            if (json_is_array(evs)) {
                for (size_t e = 0; e < json_array_size(evs); ++e) {
                    json_t* ev = json_array_get(evs, e);
                    const char* bid = json_string_value(json_object_get(ev, "binding_id"));
                    if (!bid) continue;
                    float fromV = std::clamp(static_cast<float>(numberOr(json_object_get(ev, "from"), 0.5)), 0.0f, 1.0f);
                    float toV = std::clamp(static_cast<float>(numberOr(json_object_get(ev, "to"), fromV)), 0.0f, 1.0f);
                    if (std::strstr(bid, "bass") != nullptr) {
                        sec.lanes.bassCv1Start = fromV;
                        sec.lanes.bassCv1End = toV;
                    } else if (std::strstr(bid, "lead") != nullptr || std::strstr(bid, "stab") != nullptr) {
                        sec.lanes.leadCv1Start = fromV;
                        sec.lanes.leadCv1End = toV;
                    }
                }
            }
        }

        plan.sections.push_back(sec);
    }

    plan.totalBars = std::max(plan.totalBars, runningBar);
    outPlan = std::move(plan);
    json_decref(root);
    if (outPlan.sections.empty()) {
        outErr = "no usable sections";
        return false;
    }
    return true;
}

void ConductorEngine::setArrangement(const ArrangementPlan& plan) {
    if (plan.sections.empty()) return; // step() requires at least one section
    std::lock_guard<std::mutex> lk(writeMutex_);
    plans_[writePlanIdx_] = plan;
    metaKey_ = plan.key;
    metaBpm_ = plan.bpm;
    metaTotalBars_ = plan.totalBars;
    metaSectionNames_.clear();
    for (const auto& s : plan.sections) metaSectionNames_.push_back(s.name);
    uint8_t prev = middlePlanState_.exchange(
        static_cast<uint8_t>((writePlanIdx_ & 0x3) | 0x4),
        std::memory_order_acq_rel);
    writePlanIdx_ = static_cast<int>(prev & 0x3);
    hasPlan_.store(true, std::memory_order_release);
}

void ConductorEngine::setRunning(bool running) {
    running_.store(running, std::memory_order_relaxed);
}

bool ConductorEngine::isRunning() const {
    return running_.load(std::memory_order_relaxed);
}

void ConductorEngine::reset() {
    phase16_ = 0.0;
    globalStep16_ = 0;
    currentBar_ = 0;
    currentSectionIdx_ = -1;
    primedAtReset_ = true;
    extClkSubCounter_ = 0;
    timeSinceLastExtClk_ = 0.0;
    measuredStep16Sec_ = 0.0;
    hasMeasuredExtClk_ = false;
    clkPulseTimer_ = 0.0f;
    barPulseTimer_ = 0.0f;
    sectionPulseTimer_ = 0.0f;
    bassGateTimer_ = 0.0f;
    leadGateTimer_ = 0.0f;
    kickGateTimer_ = 0.0f;
    hatGateTimer_ = 0.0f;
    snapBar_.store(0, std::memory_order_relaxed);
    snapStep_.store(0, std::memory_order_relaxed);
    snapSectionIdx_.store(0, std::memory_order_relaxed);
}

void ConductorEngine::requestReset() {
    pendingReset_.store(true, std::memory_order_release);
}

void ConductorEngine::setExtClkDiv(int div) {
    int clamped = 1;
    if (div == 2 || div == 3 || div == 6) clamped = div;
    extClkDiv_.store(clamped, std::memory_order_relaxed);
}

int ConductorEngine::extClkDiv() const {
    return extClkDiv_.load(std::memory_order_relaxed);
}

ConductorOutputs ConductorEngine::step(float dt,
                                         bool extClkRising,
                                         bool extResetRising,
                                         bool useExtClk,
                                         float bpmScale,
                                         float swing,
                                         float energyBias) {
    // Adopt a newly published plan (wait-free single-atomic triple-buffer swap).
    if ((middlePlanState_.load(std::memory_order_acquire) & 0x4) != 0) {
        uint8_t next = middlePlanState_.exchange(
            static_cast<uint8_t>(readPlanIdx_ & 0x3),
            std::memory_order_acq_rel);
        readPlanIdx_ = static_cast<int>(next & 0x3);
    }
    const ArrangementPlan& plan = plans_[readPlanIdx_];
    if (pendingReset_.exchange(false, std::memory_order_acquire) || extResetRising) {
        reset();
    }

    if (!std::isfinite(dt) || dt < 0.0f) dt = 0.0f;
    if (!std::isfinite(bpmScale)) bpmScale = 1.0f;
    if (!std::isfinite(swing)) swing = 0.0f;
    if (!std::isfinite(energyBias)) energyBias = 0.0f;

    auto decrementTimer = [dt](float& t) {
        if (t > 0.0f) t = std::max(0.0f, t - dt);
    };
    decrementTimer(clkPulseTimer_);
    decrementTimer(barPulseTimer_);
    decrementTimer(sectionPulseTimer_);
    decrementTimer(bassGateTimer_);
    decrementTimer(leadGateTimer_);
    decrementTimer(kickGateTimer_);
    decrementTimer(hatGateTimer_);

    bool advanceStep = false;
    bool firstStepAfterReset = false;
    double step16DurSec = 60.0 / (std::max(30.0, plan.bpm * bpmScale) * 4.0);

    if (running_.load(std::memory_order_relaxed)) {
        if (useExtClk) {
            if (!primedAtReset_) {
                timeSinceLastExtClk_ += dt;
            }
            if (extClkRising) {
                int div = std::max(1, extClkDiv_.load(std::memory_order_relaxed));
                if (primedAtReset_) {
                    primedAtReset_ = false;
                    extClkSubCounter_ = 0;
                    timeSinceLastExtClk_ = 0.0;
                    advanceStep = true;
                    firstStepAfterReset = true;
                } else {
                    ++extClkSubCounter_;
                    if (extClkSubCounter_ >= div) {
                        extClkSubCounter_ = 0;
                        if (timeSinceLastExtClk_ > 0.005 && timeSinceLastExtClk_ < 2.0) {
                            measuredStep16Sec_ = std::clamp(timeSinceLastExtClk_, 0.03, 1.0);
                            hasMeasuredExtClk_ = true;
                        }
                        timeSinceLastExtClk_ = 0.0;
                        advanceStep = true;
                    }
                }
            }
        } else {
            if (primedAtReset_) {
                primedAtReset_ = false;
                phase16_ = 0.0;
                advanceStep = true;
                firstStepAfterReset = true;
            } else {
                double stepOffset = ((globalStep16_ % 2) == 1) ? std::clamp<double>(swing, 0.0, 0.45) * 0.5 : 0.0;
                phase16_ += dt / step16DurSec;
                if (phase16_ >= (1.0 + stepOffset)) {
                    phase16_ -= (1.0 + stepOffset);
                    advanceStep = true;
                }
            }
        }
    }

    const int totalBars = std::max(1, plan.totalBars);
    const size_t nSections = plan.sections.size();
    auto sectionForBar = [&](int barIdx) {
        for (size_t i = 0; i < nSections; ++i) {
            const auto& s = plan.sections[i];
            if (barIdx >= s.startBar && barIdx < s.startBar + s.bars) return static_cast<int>(i);
        }
        return 0;
    };
    // A plan swap can shrink totalBars below the current position.
    if (globalStep16_ >= totalBars * 16) globalStep16_ %= totalBars * 16;

    if (advanceStep) {
        if (!firstStepAfterReset) {
            globalStep16_ = (globalStep16_ + 1) % (totalBars * 16);
        }
        const int bar = (globalStep16_ / 16) % totalBars;
        const int step16 = globalStep16_ % 16;
        clkPulseTimer_ = kPulseSec;
        if (step16 == 0) {
            barPulseTimer_ = kPulseSec;
        }
        const int nextSecIdx = sectionForBar(bar);
        if (nextSecIdx != currentSectionIdx_) {
            currentSectionIdx_ = nextSecIdx;
            sectionPulseTimer_ = kPulseSec;
        }
        const auto& curSec = plan.sections[std::min<size_t>(static_cast<size_t>(currentSectionIdx_), nSections - 1)];
        double gateStepDurSec = (useExtClk && hasMeasuredExtClk_) ? measuredStep16Sec_ : step16DurSec;

        if (curSec.lanes.kickGates[step16]) {
            kickGateTimer_ = static_cast<float>(gateStepDurSec * 0.55);
        }
        if (curSec.lanes.hatGates[step16]) {
            hatGateTimer_ = static_cast<float>(gateStepDurSec * 0.45);
        }
        const NoteStep& bs = curSec.lanes.bassSteps[step16];
        if (bs.gate) {
            heldBassVOct_ = bs.vOct;
            bassGateTimer_ = static_cast<float>(gateStepDurSec * std::max(1, bs.lengthSteps) * 0.8);
        }
        const NoteStep& ls = curSec.lanes.leadSteps[step16];
        if (ls.gate) {
            heldLeadVOct_ = ls.vOct;
            leadGateTimer_ = static_cast<float>(gateStepDurSec * std::max(1, ls.lengthSteps) * 0.8);
        }
    }

    const int bar = (globalStep16_ / 16) % totalBars;
    const int step16 = globalStep16_ % 16;
    const ArrangementSection& sec = plan.sections[std::min<size_t>(static_cast<size_t>(sectionForBar(bar)), nSections - 1)];

    float secFrac = std::clamp(
        (static_cast<float>(bar - sec.startBar) + static_cast<float>(step16) / 16.0f) /
            static_cast<float>(std::max(1, sec.bars)),
        0.0f,
        1.0f);

    float energy = std::clamp(sec.lanes.energy + (sec.lanes.energyEnd - sec.lanes.energy) * secFrac + energyBias,
                              0.0f,
                              1.0f);
    float sweep = std::clamp(sec.lanes.bassCv1Start + (sec.lanes.bassCv1End - sec.lanes.bassCv1Start) * secFrac,
                             0.0f,
                             1.0f);

    snapBar_.store(bar, std::memory_order_relaxed);
    snapStep_.store(step16, std::memory_order_relaxed);
    snapSectionIdx_.store(std::max(0, currentSectionIdx_), std::memory_order_relaxed);
    snapEnergy_.store(energy, std::memory_order_relaxed);
    snapSweep_.store(sweep, std::memory_order_relaxed);

    auto lerp10 = [secFrac](float a, float b) {
        return std::clamp(a + (b - a) * secFrac, 0.0f, 1.0f) * 10.0f;
    };

    ConductorOutputs out;
    out.clkOut = clkPulseTimer_ > 0.0f ? 10.0f : 0.0f;
    out.barOut = barPulseTimer_ > 0.0f ? 10.0f : 0.0f;
    out.sectionOut = sectionPulseTimer_ > 0.0f ? 10.0f : 0.0f;
    out.energyCv = energy * 10.0f;
    out.sweepCv = sweep * 10.0f;

    out.kickGate = kickGateTimer_ > 0.0f ? 10.0f : 0.0f;
    out.kickLevelCv = lerp10(sec.lanes.kickLevelStart, sec.lanes.kickLevelEnd);
    out.hatGate = hatGateTimer_ > 0.0f ? 10.0f : 0.0f;
    out.hatLevelCv = lerp10(sec.lanes.hatLevelStart, sec.lanes.hatLevelEnd);

    out.bassVOct = heldBassVOct_;
    out.bassGate = bassGateTimer_ > 0.0f ? 10.0f : 0.0f;
    out.bassCv1 = lerp10(sec.lanes.bassCv1Start, sec.lanes.bassCv1End);

    out.leadVOct = heldLeadVOct_;
    out.leadGate = leadGateTimer_ > 0.0f ? 10.0f : 0.0f;
    out.leadCv1 = lerp10(sec.lanes.leadCv1Start, sec.lanes.leadCv1End);
    out.padLevelCv = lerp10(sec.lanes.padLevelStart, sec.lanes.padLevelEnd);

    return out;
}

ConductorSnapshot ConductorEngine::snapshot() const {
    ConductorSnapshot s;
    s.hasArrangement = hasPlan_.load(std::memory_order_acquire);
    s.running = running_.load(std::memory_order_relaxed);
    s.currentBar = snapBar_.load(std::memory_order_relaxed);
    s.currentStep16 = snapStep_.load(std::memory_order_relaxed);
    s.energy = snapEnergy_.load(std::memory_order_relaxed);
    s.sweep = snapSweep_.load(std::memory_order_relaxed);
    const int idx = snapSectionIdx_.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(writeMutex_);
    s.bpm = metaBpm_;
    s.key = metaKey_;
    s.totalBars = metaTotalBars_;
    if (!metaSectionNames_.empty()) {
        s.sectionName = metaSectionNames_[std::min<size_t>(static_cast<size_t>(std::max(0, idx)), metaSectionNames_.size() - 1)];
    }
    return s;
}

} // namespace deepsynth
