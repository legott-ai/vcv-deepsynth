#include "pbir_to_vcv.hpp"

#include <jansson.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <sstream>

namespace deepsynth {

namespace {

// VCV Rack 2 Fundamental / Core port & param mappings for all 24 GF Lite slugs.
//
// Every Fundamental id below was checked against the shipped Fundamental 2.6.4
// binary (tests/tools/fundamental_probe.cpp prints the live paramQuantities /
// inputInfos / outputInfos tables):
//   VCO     P1 sync P2 freq(-54..54 st) P4 FM(-1..1) P5 PW(0.01..0.99) | I0 V/oct I1 FM I2 sync I3 PWM | O0 sin O1 tri O2 saw O3 sqr
//   VCO2    P2 freq P3 wave pos P4 FM | I0 FM I1 sync I2 wave I3 V/oct | O0 out
//   VCF     P0 cutoff P2 res P3 cutoff CV P4 drive(-1..1) | I0 freq I1 res I2 drive I3 audio | O0 LP O1 HP
//   ADSR    P0..P3 A/D/S/R | I0..I3 A/D/S/R CV I4 gate I5 retrig | O0 env
//   VCA-1   P0 level P1 response | I0 CV I1 in | O0 out
//   LFO     P0 offset(1=unipolar) P1 invert P2 freq(-8..10, 2^x Hz) | I0 FM I2 reset I3 PWM I4 clock | O0 sin O1 tri O2 saw O3 sqr
//   Delay   P0 time P1 feedback P2 tone P3 mix | I0..I3 CVs I4 audio I5 clock | O0 mix O1 wet
//   VCMixer P0 mix(0..2) P1..P4 ch(0..1.414) | I0 mix CV I1..I4 ch in I5..I8 ch CV | O0 mix O1..O4 ch
//   SEQ3    P0 tempo P1 run P2 reset P3 steps(1..8) P4..P11 CV1 P12..P19 CV2 P20..P27 CV3 P28..P35 step gates
//           | I0 tempo I1 clock I2 reset I3 steps I4 run | O0 trig O1..O3 CV1..3
//   Noise   O0 white O1 pink
//   Random  I2 trigger | O0 stepped
struct ModuleMapping {
    std::string pluginSlug;
    std::string modelSlug;
    std::string fallbackPlugin;
    std::string fallbackModel;
    int roleCol = 1; // 0=seq/clock, 1=source, 2=proc/filter, 3=vca/mix, 4=out
    std::string note;
};

bool isMixerSlug(const std::string& slug) {
    return slug == "Mixer" || slug == "MixMaster16" || slug == "DjMixer";
}

SlotCategory slotCategoryForSlug(const std::string& slug) {
    if (slug == "Clock" || slug == "Clocked") return SlotCategory::CLOCK;
    if (slug == "SEQ3" || slug == "PhraseSeq16") return SlotCategory::SEQ;
    if (slug == "VCO") return SlotCategory::OSC;
    if (slug == "WT-VCO") return SlotCategory::WT_OSC;
    if (slug == "Noise") return SlotCategory::NOISE;
    if (slug == "Random") return SlotCategory::RANDOM;
    if (slug == "Hora-DrumSynth") return SlotCategory::DRUM;
    if (slug == "LFO") return SlotCategory::LFO;
    if (slug == "ADSR") return SlotCategory::ENV;
    if (slug == "8vert" || slug == "Utilities") return SlotCategory::UTILITY;
    if (slug == "VCF" || slug == "SVF") return SlotCategory::FILTER;
    if (slug == "Distortion") return SlotCategory::DISTORTION;
    if (slug == "Delay") return SlotCategory::DELAY;
    if (slug == "Reverb") return SlotCategory::REVERB;
    if (slug == "VCA") return SlotCategory::VCA;
    if (isMixerSlug(slug)) return SlotCategory::MIXER;
    return SlotCategory::UNKNOWN;
}

ModuleMapping resolveFundamentalBase(const std::string& slug) {
    if (slug == "Clock" || slug == "Clocked") {
        return {"Fundamental", "LFO", "Fundamental", "LFO", 0, slug + "->Fundamental::LFO(clock)"};
    }
    if (slug == "SEQ3") {
        return {"Fundamental", "SEQ3", "Fundamental", "SEQ3", 0, ""};
    }
    if (slug == "PhraseSeq16") {
        return {"Fundamental", "SEQ3", "Fundamental", "SEQ3", 0, "PhraseSeq16->Fundamental::SEQ3"};
    }
    if (slug == "HostMidi") {
        return {"Core", "MIDIToCVInterface", "Fundamental", "SEQ3", 0, ""};
    }
    if (slug == "VCO") {
        return {"Fundamental", "VCO", "Fundamental", "VCO", 1, ""};
    }
    if (slug == "WT-VCO") {
        return {"Fundamental", "VCO2", "Fundamental", "VCO", 1, ""};
    }
    if (slug == "Noise") {
        return {"Fundamental", "Noise", "Fundamental", "Noise", 1, ""};
    }
    if (slug == "Random") {
        return {"Fundamental", "Random", "Fundamental", "Random", 1, ""};
    }
    if (slug == "Hora-DrumSynth") {
        return {"Fundamental", "VCO", "Fundamental", "VCO", 1, "Hora-DrumSynth->Fundamental::VCO(perc fallback)"};
    }
    if (slug == "LFO") {
        return {"Fundamental", "LFO", "Fundamental", "LFO", 1, ""};
    }
    if (slug == "ADSR") {
        return {"Fundamental", "ADSR", "Fundamental", "ADSR", 1, ""};
    }
    if (slug == "8vert") {
        return {"Fundamental", "8vert", "Fundamental", "8vert", 1, ""};
    }
    if (slug == "Utilities") {
        return {"Fundamental", "8vert", "Fundamental", "8vert", 2, "Utilities->Fundamental::8vert"};
    }
    if (slug == "VCF" || slug == "SVF") {
        return {"Fundamental", "VCF", "Fundamental", "VCF", 2, slug == "SVF" ? "SVF->Fundamental::VCF" : ""};
    }
    if (slug == "Distortion") {
        return {"Fundamental", "VCF", "Fundamental", "VCF", 2, "Distortion->Fundamental::VCF(drive)"};
    }
    if (slug == "Delay") {
        return {"Fundamental", "Delay", "Fundamental", "Delay", 2, ""};
    }
    if (slug == "Reverb") {
        return {"Fundamental", "Delay", "Fundamental", "Delay", 2, "Reverb->Fundamental::Delay(ambience)"};
    }
    if (slug == "VCA") {
        return {"Fundamental", "VCA-1", "Fundamental", "VCA-1", 3, ""};
    }
    if (isMixerSlug(slug)) {
        return {"Fundamental", "VCMixer", "Fundamental", "VCMixer", 3, slug != "Mixer" ? slug + "->Fundamental::VCMixer" : ""};
    }
    if (slug == "AudioOut") {
        return {"Core", "AudioInterface2", "Core", "AudioInterface", 4, ""};
    }
    return {"Fundamental", "VCO", "Fundamental", "VCO", 1, "Unknown(" + slug + ")->VCO"};
}

ModuleMapping resolveModuleMapping(const std::string& slug,
                                     VcvPalette palette,
                                     const InstalledCatalog* catalog,
                                     const std::string& brandFilter,
                                     uint32_t seed,
                                     int nodeIndex) {
    ModuleMapping base = resolveFundamentalBase(slug);

    if (palette == VcvPalette::MY_MODULES && catalog != nullptr &&
        slug != "HostMidi" && slug != "AudioOut") {
        SlotCategory cat = slotCategoryForSlug(slug);
        if (const InstalledModuleEntry* picked = catalog->pickForSlot(cat, brandFilter, seed, nodeIndex)) {
            ModuleMapping mm = base;
            mm.pluginSlug = picked->pluginSlug;
            mm.modelSlug = picked->modelSlug;
            // Fallback remains Fundamental/Core if anything fails to load
            if (picked->pluginSlug != base.pluginSlug || picked->modelSlug != base.modelSlug) {
                mm.note = slug + "->" + picked->pluginSlug + "::" + picked->modelSlug;
            } else {
                mm.note = "";
            }
            return mm;
        }
    }

    if (palette == VcvPalette::STUDIO_PRO) {
        if (slug == "VCO") {
            return {"Bogaudio", "Bogaudio-VCO", "Fundamental", "VCO", 1, "VCO->Bogaudio::VCO"};
        }
        if (slug == "WT-VCO") {
            return {"AudibleInstruments", "Plaits", "Fundamental", "VCO2", 1, "WT-VCO->AudibleInstruments::Plaits"};
        }
        if (slug == "VCF" || slug == "SVF") {
            return {"Bogaudio", "Bogaudio-VCF", "Fundamental", "VCF", 2, slug + "->Bogaudio::VCF"};
        }
        if (slug == "ADSR") {
            return {"Bogaudio", "Bogaudio-ADSR", "Fundamental", "ADSR", 1, "ADSR->Bogaudio::ADSR"};
        }
        if (slug == "VCA") {
            return {"Bogaudio", "Bogaudio-VCA", "Fundamental", "VCA-1", 3, "VCA->Bogaudio::VCA"};
        }
        if (slug == "Reverb") {
            return {"AudibleInstruments", "Clouds", "Fundamental", "Delay", 2, "Reverb->AudibleInstruments::Clouds"};
        }
    }

    return base;
}

int mapOutputPort(const std::string& slug, const std::string& port) {
    if (slug == "Clock" || slug == "Clocked") {
        return 3; // LFO square wave clock
    }
    if (slug == "SEQ3" || slug == "PhraseSeq16") {
        if (port == "trig" || port == "gate") return 0;
        if (port == "row1" || port == "cv") return 1;
        if (port == "row2" || port == "velocity") return 2;
        if (port == "row3") return 3;
        return 0;
    }
    if (slug == "VCO" || slug == "LFO") {
        if (port == "sine") return 0;
        if (port == "triangle") return 1;
        if (port == "saw") return 2;
        if (port == "square") return 3;
        return 2;
    }
    if (slug == "WT-VCO") return 0;
    if (slug == "VCF" || slug == "SVF") {
        if (port == "hpf") return 1;
        return 0; // lpf
    }
    if (slug == "ADSR") return 0;
    if (slug == "VCA") return 0;
    if (isMixerSlug(slug)) return 0; // VCMixer MIX_OUTPUT
    if (slug == "Delay" || slug == "Reverb") {
        if (port == "wet") return 1;
        return 0;
    }
    if (slug == "Distortion") return 0;
    if (slug == "Noise") {
        // Fundamental::Noise 2.x has only two outputs: 0=white, 1=pink.
        if (port == "pink") return 1;
        return 0;
    }
    if (slug == "Random") return 0;
    if (slug == "8vert") {
        if (port.rfind("out", 0) == 0 && port.size() > 3) {
            return std::clamp(std::atoi(port.c_str() + 3) - 1, 0, 7);
        }
        return 0;
    }
    return 0;
}

int mapInputPort(const std::string& slug, const std::string& port) {
    if (slug == "SEQ3" || slug == "PhraseSeq16") {
        if (port == "tempo_cv") return 0;
        if (port == "clock") return 1;
        if (port == "reset") return 2;
        if (port == "steps_cv") return 3;
        if (port == "run") return 4;
        return 1;
    }
    if (slug == "VCO") {
        if (port == "v_oct") return 0;
        if (port == "fm") return 1;
        if (port == "sync") return 2;
        if (port == "pw_cv") return 3;
        return 0;
    }
    if (slug == "WT-VCO") {
        // Fundamental::VCO2 inputs: 0=FM, 1=SYNC, 2=WAVE, 3=V/OCT
        if (port == "fm") return 0;
        if (port == "sync") return 1;
        if (port == "pos_cv" || port == "morph_cv") return 2;
        return 3;
    }
    if (slug == "LFO" || slug == "Clock" || slug == "Clocked") {
        // Fundamental::LFO inputs: 0=FM, 2=RESET, 3=PWM, 4=CLOCK (1 is a removed slot)
        if (port == "reset") return 2;
        if (port == "pw_cv" || port == "pwm") return 3;
        if (port == "clock") return 4;
        return 0;
    }
    if (slug == "Random") {
        // Fundamental::Random inputs: 0=rate CV, 1=shape CV, 2=TRIGGER, 3=EXTERNAL
        if (port == "rate_cv") return 0;
        if (port == "shape_cv") return 1;
        if (port == "ext" || port == "in") return 3;
        return 2;
    }
    if (slug == "VCF" || slug == "SVF") {
        // Fundamental::VCF inputs: 0=FREQ_CV, 1=RES_CV, 2=DRIVE_CV, 3=IN
        if (port == "freq_cv") return 0;
        if (port == "res_cv") return 1;
        if (port == "drive_cv") return 2;
        if (port == "in") return 3;
        return 3;
    }
    if (slug == "Distortion") {
        // Mapped to Fundamental::VCF: in=3, drive_cv=2
        if (port == "drive_cv") return 2;
        return 3;
    }
    if (slug == "ADSR") {
        // Fundamental::ADSR inputs: 0..3=A/D/S/R CV, 4=GATE, 5=RETRIG
        if (port == "attack_cv") return 0;
        if (port == "decay_cv") return 1;
        if (port == "sustain_cv") return 2;
        if (port == "release_cv") return 3;
        if (port == "gate") return 4;
        if (port == "retrig") return 5;
        return 4;
    }
    if (slug == "VCA") {
        // Fundamental::VCA-1 inputs: 0=CV, 1=IN
        if (port == "exp1" || port == "lin1" || port == "exp2" || port == "lin2" || port == "cv") return 0;
        return 1;
    }
    if (isMixerSlug(slug)) {
        // Fundamental::VCMixer inputs: 0=MIX_CV, 1..4=CH1..CH4, 5..8=CV1..CV4
        if (port == "mix_cv") return 0;
        if (port == "ch1") return 1;
        if (port == "ch2") return 2;
        if (port == "ch3") return 3;
        if (port == "ch4") return 4;
        if (port == "ch1_cv") return 5;
        if (port == "ch2_cv") return 6;
        if (port == "ch3_cv") return 7;
        if (port == "ch4_cv") return 8;
        return 1;
    }
    if (slug == "Delay" || slug == "Reverb") {
        // Fundamental::Delay inputs: 0=TIME_CV, 1=FEEDBACK_CV, 2=COLOR_CV, 3=MIX_CV, 4=IN
        if (port == "time_cv") return 0;
        if (port == "feedback_cv") return 1;
        if (port == "tone_cv") return 2;
        if (port == "mix_cv") return 3;
        return 4;
    }
    if (slug == "AudioOut") {
        // Core::AudioInterface2 inputs: 0=audio1(L), 1=audio2(R)
        if (port == "R" || port == "right") return 1;
        return 0;
    }
    if (slug == "8vert") {
        if (port.rfind("in", 0) == 0 && port.size() > 2) {
            return std::clamp(std::atoi(port.c_str() + 2) - 1, 0, 7);
        }
        return 0;
    }
    return 0;
}

std::vector<VcvParamSpec> convertParams(const std::string& slug,
                                        const std::map<std::string, float>& kv) {
    std::vector<VcvParamSpec> out;
    auto get = [&](const char* k, float def) -> float {
        auto it = kv.find(k);
        return (it != kv.end()) ? std::clamp(it->second, 0.0f, 1.0f) : def;
    };

    if (slug == "Clock" || slug == "Clocked") {
        float tempo = get("tempo", 0.5f);
        // LFO P0 OFFSET=1 gives a unipolar 0..10 V square clock; P2 FREQ is log2(Hz): -1..3 => 0.5..8 Hz.
        out.push_back({0, 1.0f});
        out.push_back({2, -1.0f + tempo * 4.0f});
        return out;
    }
    if (slug == "VCO") {
        out.push_back({1, 1.0f}); // sync mode
        out.push_back({2, (get("freq", 0.5f) - 0.5f) * 48.0f}); // freq semitones (-24..24 of -54..54)
        out.push_back({4, get("fm", 0.5f) * 2.0f - 1.0f});       // FM depth -1..1, centred when absent
        out.push_back({5, std::clamp(get("pwm", 0.5f), 0.01f, 0.99f)});
        return out;
    }
    if (slug == "VCF" || slug == "SVF") {
        // P1 is a removed (unnamed) slot in Fundamental 2.x.
        out.push_back({0, std::clamp(get("freq", 0.5f), 0.0066f, 0.9934f)});
        out.push_back({2, get("res", 0.2f)});
        out.push_back({3, (get("freq_cv", 0.5f) - 0.5f) * 2.0f});
        out.push_back({4, get("drive", 0.0f)});
        return out;
    }
    if (slug == "Distortion") {
        out.push_back({0, 0.85f});
        out.push_back({2, 0.1f});
        out.push_back({4, get("drive", 0.5f)});
        return out;
    }
    if (slug == "ADSR") {
        out.push_back({0, get("attack", 0.05f)});
        out.push_back({1, get("decay", 0.35f)});
        out.push_back({2, get("sustain", 0.4f)});
        out.push_back({3, get("release", 0.15f)});
        return out;
    }
    if (slug == "VCA") {
        out.push_back({0, get("level1", 0.85f)});
        return out;
    }
    if (isMixerSlug(slug)) {
        out.push_back({0, get("master", 0.9f)});
        out.push_back({1, get("ch1", 0.8f)});
        out.push_back({2, get("ch2", 0.8f)});
        out.push_back({3, get("ch3", 0.8f)});
        out.push_back({4, get("ch4", 0.8f)});
        return out;
    }
    if (slug == "Delay") {
        out.push_back({0, get("time", 0.4f)});
        out.push_back({1, get("feedback", 0.4f)});
        out.push_back({2, get("tone", 0.5f)});
        out.push_back({3, get("mix", 0.35f)});
        return out;
    }
    if (slug == "Reverb") {
        out.push_back({0, 0.12f});
        out.push_back({1, std::clamp(get("decay", 0.5f) * 0.7f, 0.05f, 0.8f)});
        out.push_back({2, get("damping", 0.5f)});
        out.push_back({3, get("mix", 0.3f)});
        return out;
    }
    if (slug == "SEQ3" || slug == "PhraseSeq16") {
        // P2 is the momentary RESET button and must never be written.
        out.push_back({0, 0.0f}); // internal tempo (2^0 Hz) when no clock is patched
        out.push_back({1, 1.0f}); // run
        out.push_back({3, get("steps", 1.0f) < 0.25f ? 1.0f : 8.0f});
        for (int s = 1; s <= 8; ++s) {
            std::string k1 = "row1_step" + std::to_string(s);
            std::string k2 = "row2_step" + std::to_string(s);
            std::string k3 = "row3_step" + std::to_string(s);
            std::string kg = "gate" + std::to_string(s);
            out.push_back({3 + s, (get(k1.c_str(), 0.5f) - 0.5f) * 10.0f});
            out.push_back({11 + s, (get(k2.c_str(), 0.5f) - 0.5f) * 10.0f});
            out.push_back({19 + s, (get(k3.c_str(), 0.5f) - 0.5f) * 10.0f});
            out.push_back({27 + s, get(kg.c_str(), 1.0f) > 0.5f ? 1.0f : 0.0f});
        }
        return out;
    }
    if (slug == "AudioOut") {
        out.push_back({0, get("level", 1.0f)});
        return out;
    }
    return out;
}

// Converts DeepSynth numeric output_id -> semantic PBIR port name.
std::string coreOutputName(const std::string& slug, int outId) {
    if (slug == "Clock" || slug == "Clocked") return "clock";
    if (slug == "SEQ3" || slug == "PhraseSeq16") {
        switch (outId) {
            case 0: return "trig";
            case 1: return "row1";
            case 2: return "row2";
            case 3: return "row3";
            default: return "trig";
        }
    }
    if (slug == "VCO" || slug == "LFO") {
        switch (outId) {
            case 0: return "sine";
            case 1: return "triangle";
            case 2: return "saw";
            case 3: return "square";
            default: return "saw";
        }
    }
    if (slug == "VCF" || slug == "SVF") return outId == 1 ? "hpf" : "lpf";
    if (slug == "ADSR") return "env";
    if (slug == "Noise") return outId == 1 ? "pink" : "white";
    if (slug == "Random") return "stepped";
    if (slug == "Delay" || slug == "Reverb") return outId == 1 ? "wet" : "out";
    return "out";
}

// Converts DeepSynth numeric input_id -> semantic PBIR port name.
std::string coreInputName(const std::string& slug, int inId) {
    if (slug == "SEQ3" || slug == "PhraseSeq16") {
        switch (inId) {
            case 0: return "tempo_cv";
            case 1: return "clock";
            case 2: return "reset";
            case 3: return "steps_cv";
            case 4: return "run";
            default: return "clock";
        }
    }
    if (slug == "VCO" || slug == "WT-VCO") {
        switch (inId) {
            case 0: return "v_oct";
            case 1: return "fm";
            case 2: return "sync";
            case 3: return slug == "WT-VCO" ? "morph_cv" : "pw_cv";
            default: return "v_oct";
        }
    }
    if (slug == "LFO" || slug == "Clock" || slug == "Clocked") {
        switch (inId) {
            case 0: return "fm";
            case 1: return "pwm";
            case 2: return "reset";
            case 3: return "clock";
            default: return "fm";
        }
    }
    if (slug == "ADSR") {
        switch (inId) {
            case 0: return "gate";
            case 1: return "retrig";
            case 2: return "attack_cv";
            case 3: return "decay_cv";
            case 4: return "sustain_cv";
            case 5: return "release_cv";
            default: return "gate";
        }
    }
    if (slug == "VCF" || slug == "SVF") {
        switch (inId) {
            case 0: return "in";
            case 1: return "freq_cv";
            case 2: return "res_cv";
            case 3: return "drive_cv";
            default: return "in";
        }
    }
    if (slug == "Distortion") return inId == 1 ? "drive_cv" : "in";
    if (slug == "VCA") {
        if (inId >= 2) return "lin1";
        return "in";
    }
    if (isMixerSlug(slug)) {
        switch (inId) {
            case 0: return "ch1";
            case 1: return "ch2";
            case 2: return "ch3";
            case 3: return "ch4";
            case 4: return "ch1_cv";
            case 5: return "ch2_cv";
            case 6: return "ch3_cv";
            case 7: return "ch4_cv";
            case 8: return "mix_cv";
            default: return "ch1";
        }
    }
    if (slug == "Delay" || slug == "Reverb") {
        switch (inId) {
            case 0: return "in";
            case 1: return "time_cv";
            case 2: return "feedback_cv";
            case 3: return "tone_cv";
            case 4: return "mix_cv";
            default: return "in";
        }
    }
    if (slug == "Random") return inId == 0 ? "trigger" : "rate_cv";
    if (slug == "AudioOut") return inId == 1 ? "R" : "L";
    return "in";
}

// Converts DeepSynth numeric params[] array -> semantic kv map.
std::map<std::string, float> coreParamKv(const std::string& slug, json_t* paramsArr) {
    std::map<std::string, float> kv;
    if (!json_is_array(paramsArr)) return kv;
    auto at = [&](size_t idx, float def) -> float {
        if (idx >= json_array_size(paramsArr)) return def;
        json_t* v = json_array_get(paramsArr, idx);
        return json_is_number(v) ? static_cast<float>(json_number_value(v)) : def;
    };
    if (slug == "Clock" || slug == "Clocked") {
        kv["tempo"] = at(0, 0.5f);
    } else if (slug == "VCO" || slug == "WT-VCO") {
        kv["freq"] = at(0, 0.5f);
        kv["fm"] = at(3, 0.5f);
        kv["pwm"] = at(4, 0.5f);
    } else if (slug == "LFO") {
        kv["freq"] = at(0, 0.5f);
        kv["pwm"] = at(1, 0.5f);
    } else if (slug == "ADSR") {
        kv["attack"] = at(0, 0.05f);
        kv["decay"] = at(1, 0.35f);
        kv["sustain"] = at(2, 0.4f);
        kv["release"] = at(3, 0.15f);
    } else if (slug == "VCF" || slug == "SVF") {
        kv["freq"] = at(0, 0.5f);
        kv["res"] = at(1, 0.2f);
        kv["drive"] = at(2, 0.0f);
        kv["freq_cv"] = at(3, 0.5f);
    } else if (slug == "Distortion") {
        kv["drive"] = at(0, 0.5f);
        kv["tone"] = at(1, 0.5f);
        kv["mix"] = at(2, 0.7f);
    } else if (slug == "VCA") {
        kv["level1"] = at(0, 0.85f);
    } else if (isMixerSlug(slug)) {
        kv["ch1"] = at(0, 0.8f);
        kv["ch2"] = at(1, 0.8f);
        kv["ch3"] = at(2, 0.8f);
        kv["ch4"] = at(3, 0.8f);
        kv["master"] = at(4, 0.9f);
    } else if (slug == "Delay") {
        kv["time"] = at(0, 0.4f);
        kv["feedback"] = at(1, 0.4f);
        kv["tone"] = at(2, 0.5f);
        kv["mix"] = at(3, 0.35f);
    } else if (slug == "Reverb") {
        kv["decay"] = at(1, 0.5f);
        kv["damping"] = at(2, 0.5f);
        kv["mix"] = at(3, 0.3f);
    } else if (slug == "SEQ3" || slug == "PhraseSeq16") {
        kv["steps"] = at(2, 1.0f);
        for (int s = 1; s <= 8; ++s) {
            kv["row1_step" + std::to_string(s)] = at(5 + s, 0.5f);
            kv["row2_step" + std::to_string(s)] = at(13 + s, 0.5f);
            kv["row3_step" + std::to_string(s)] = at(21 + s, 0.5f);
            kv["gate" + std::to_string(s)] = at(29 + s, 1.0f);
        }
    } else if (slug == "AudioOut") {
        kv["level"] = at(0, 1.0f);
    }
    return kv;
}

} // namespace

VcvBuildPlan PbirToVcvTranslator::translatePbir01(const std::string& pbir01Text,
                                                   VcvPalette palette,
                                                   const InstalledCatalog* catalog,
                                                   const std::string& brandFilter,
                                                   uint32_t seed) {
    VcvBuildPlan plan;
    if (pbir01Text.empty()) {
        plan.error = "empty PBIR 0.1 text";
        return plan;
    }

    std::map<std::string, int> refToIdx;
    std::istringstream iss(pbir01Text);
    std::string line;
    int colCounts[5] = {0, 0, 0, 0, 0};

    while (std::getline(iss, line)) {
        size_t s = line.find_first_not_of(" \t\r");
        if (s == std::string::npos) continue;
        line = line.substr(s);
        if (line.rfind("PBIR", 0) == 0 || line[0] == '#') continue;

        if (line.rfind("M ", 0) == 0) {
            std::istringstream ls(line.substr(2));
            std::string refName, slug;
            if (!(ls >> refName >> slug)) continue;

            std::map<std::string, float> kv;
            std::string tok;
            while (ls >> tok) {
                size_t eq = tok.find('=');
                if (eq != std::string::npos) {
                    std::string k = tok.substr(0, eq);
                    float v = static_cast<float>(std::atof(tok.substr(eq + 1).c_str()));
                    kv[k] = v;
                }
            }

            const int nodeIdx = static_cast<int>(plan.modules.size());
            ModuleMapping mm = resolveModuleMapping(slug, palette, catalog, brandFilter, seed, nodeIdx);
            VcvModuleNode node;
            node.refName = refName;
            node.sourceSlug = slug;
            node.pluginSlug = mm.pluginSlug;
            node.modelSlug = mm.modelSlug;
            node.fallbackPluginSlug = mm.fallbackPlugin;
            node.fallbackModelSlug = mm.fallbackModel;
            node.col = std::clamp(mm.roleCol, 0, 4);
            node.row = colCounts[node.col]++;
            node.xPx = node.col * 195.0f;
            node.yPx = node.row * 380.0f;
            node.params = convertParams(slug, kv);
            node.semanticParams = std::move(kv);
            node.mappingNote = mm.note;
            if (!mm.note.empty()) {
                plan.mappingNotes.push_back(mm.note);
            }

            refToIdx[refName] = nodeIdx;
            plan.modules.push_back(std::move(node));
        } else if (line.rfind("C ", 0) == 0) {
            std::string rest = line.substr(2);
            size_t gt = rest.find('>');
            if (gt == std::string::npos) continue;
            auto trim = [](std::string str) {
                size_t a = str.find_first_not_of(" \t\r");
                if (a == std::string::npos) return std::string{};
                size_t b = str.find_last_not_of(" \t\r");
                return str.substr(a, b - a + 1);
            };
            std::string lhs = trim(rest.substr(0, gt));
            std::string rhs = trim(rest.substr(gt + 1));
            size_t d1 = lhs.find('.');
            size_t d2 = rhs.find('.');
            if (d1 == std::string::npos || d2 == std::string::npos) continue;

            std::string srcRef = lhs.substr(0, d1);
            std::string srcPort = lhs.substr(d1 + 1);
            std::string dstRef = rhs.substr(0, d2);
            std::string dstPort = rhs.substr(d2 + 1);

            auto itSrc = refToIdx.find(srcRef);
            auto itDst = refToIdx.find(dstRef);
            if (itSrc == refToIdx.end() || itDst == refToIdx.end()) continue;

            const auto& srcNode = plan.modules[itSrc->second];
            const auto& dstNode = plan.modules[itDst->second];

            VcvCableEdge edge;
            edge.fromModuleIdx = itSrc->second;
            edge.fromPortId = mapOutputPort(srcNode.sourceSlug, srcPort);
            edge.toModuleIdx = itDst->second;
            edge.toPortId = mapInputPort(dstNode.sourceSlug, dstPort);
            edge.fromPortName = srcPort;
            edge.toPortName = dstPort;
            edge.debugLabel = lhs + " -> " + rhs;
            plan.cables.push_back(std::move(edge));
        }
    }

    if (plan.modules.empty()) {
        plan.error = "no modules parsed from PBIR 0.1";
        return plan;
    }
    plan.ok = true;
    return plan;
}

VcvBuildPlan PbirToVcvTranslator::translatePatchJson(const std::string& patchJsonText,
                                                      VcvPalette palette,
                                                      const InstalledCatalog* catalog,
                                                      const std::string& brandFilter,
                                                      uint32_t seed) {
    VcvBuildPlan plan;
    if (patchJsonText.empty()) {
        plan.error = "empty patch JSON";
        return plan;
    }

    json_error_t err;
    json_t* root = json_loads(patchJsonText.c_str(), 0, &err);
    if (!root || !json_is_object(root)) {
        if (root) json_decref(root);
        plan.error = "invalid patch JSON";
        return plan;
    }
    json_t* mods = json_object_get(root, "modules");
    json_t* cabs = json_object_get(root, "cables");
    if (!json_is_array(mods) || json_array_size(mods) == 0) {
        json_decref(root);
        plan.error = "no modules in patch JSON";
        return plan;
    }

    std::map<json_int_t, int> idToIdx;
    int colCounts[5] = {0, 0, 0, 0, 0};

    for (size_t i = 0; i < json_array_size(mods); ++i) {
        json_t* mj = json_array_get(mods, i);
        if (!json_is_object(mj)) continue;

        json_t* idJ = json_object_get(mj, "id");
        json_t* slugJ = json_object_get(mj, "slug");
        if (!json_is_integer(idJ) || !json_is_string(slugJ)) continue;

        json_int_t mid = json_integer_value(idJ);
        std::string slug = json_string_value(slugJ);
        std::map<std::string, float> kv = coreParamKv(slug, json_object_get(mj, "params"));

        const int nodeIdx = static_cast<int>(plan.modules.size());
        ModuleMapping mm = resolveModuleMapping(slug, palette, catalog, brandFilter, seed, nodeIdx);
        VcvModuleNode node;
        node.refName = slug + "_" + std::to_string(mid);
        node.sourceSlug = slug;
        node.pluginSlug = mm.pluginSlug;
        node.modelSlug = mm.modelSlug;
        node.fallbackPluginSlug = mm.fallbackPlugin;
        node.fallbackModelSlug = mm.fallbackModel;
        node.col = std::clamp(mm.roleCol, 0, 4);
        node.row = colCounts[node.col]++;
        node.xPx = node.col * 195.0f;
        node.yPx = node.row * 380.0f;
        node.params = convertParams(slug, kv);
        node.semanticParams = std::move(kv);
        node.mappingNote = mm.note;
        if (!mm.note.empty()) {
            plan.mappingNotes.push_back(mm.note);
        }

        idToIdx[mid] = nodeIdx;
        plan.modules.push_back(std::move(node));
    }

    if (json_is_array(cabs)) {
        for (size_t i = 0; i < json_array_size(cabs); ++i) {
            json_t* cj = json_array_get(cabs, i);
            if (!json_is_object(cj)) continue;
            json_t* om = json_object_get(cj, "output_module_id");
            json_t* oid = json_object_get(cj, "output_id");
            json_t* im = json_object_get(cj, "input_module_id");
            json_t* iid = json_object_get(cj, "input_id");
            if (!json_is_integer(om) || !json_is_integer(oid) ||
                !json_is_integer(im) || !json_is_integer(iid)) {
                continue;
            }
            auto itSrc = idToIdx.find(json_integer_value(om));
            auto itDst = idToIdx.find(json_integer_value(im));
            if (itSrc == idToIdx.end() || itDst == idToIdx.end()) continue;

            const auto& srcNode = plan.modules[itSrc->second];
            const auto& dstNode = plan.modules[itDst->second];
            std::string srcPort = coreOutputName(srcNode.sourceSlug, static_cast<int>(json_integer_value(oid)));
            std::string dstPort = coreInputName(dstNode.sourceSlug, static_cast<int>(json_integer_value(iid)));

            VcvCableEdge edge;
            edge.fromModuleIdx = itSrc->second;
            edge.fromPortId = mapOutputPort(srcNode.sourceSlug, srcPort);
            edge.toModuleIdx = itDst->second;
            edge.toPortId = mapInputPort(dstNode.sourceSlug, dstPort);
            edge.fromPortName = srcPort;
            edge.toPortName = dstPort;
            edge.debugLabel = srcNode.refName + "." + srcPort + " -> " + dstNode.refName + "." + dstPort;
            plan.cables.push_back(std::move(edge));
        }
    }

    json_decref(root);
    if (plan.modules.empty()) {
        plan.error = "no modules parsed from patch JSON";
        return plan;
    }
    plan.ok = true;
    return plan;
}

std::string PbirToVcvTranslator::exportVcvPatchJson(const VcvBuildPlan& plan) {
    json_t* root = json_object();
    json_object_set_new(root, "version", json_string("2.6.6"));

    json_t* mods = json_array();
    for (size_t i = 0; i < plan.modules.size(); ++i) {
        const auto& m = plan.modules[i];
        json_t* mj = json_object();
        json_object_set_new(mj, "id", json_integer(static_cast<json_int_t>(i + 1)));
        json_object_set_new(mj, "plugin", json_string(m.pluginSlug.c_str()));
        json_object_set_new(mj, "model", json_string(m.modelSlug.c_str()));
        json_object_set_new(mj, "version", json_string("2.0.0"));

        json_t* pos = json_array();
        json_array_append_new(pos, json_integer(static_cast<json_int_t>(m.col * 12)));
        json_array_append_new(pos, json_integer(static_cast<json_int_t>(m.row)));
        json_object_set_new(mj, "pos", pos);

        json_t* params = json_array();
        for (const auto& p : m.params) {
            json_t* pj = json_object();
            json_object_set_new(pj, "id", json_integer(p.paramId));
            json_object_set_new(pj, "value", json_real(p.value));
            json_array_append_new(params, pj);
        }
        json_object_set_new(mj, "params", params);
        json_array_append_new(mods, mj);
    }
    json_object_set_new(root, "modules", mods);

    json_t* cables = json_array();
    for (size_t i = 0; i < plan.cables.size(); ++i) {
        const auto& c = plan.cables[i];
        if (c.fromModuleIdx < 0 || c.toModuleIdx < 0) continue;
        json_t* cj = json_object();
        json_object_set_new(cj, "id", json_integer(static_cast<json_int_t>(i + 1)));
        json_object_set_new(cj, "outputModuleId", json_integer(static_cast<json_int_t>(c.fromModuleIdx + 1)));
        json_object_set_new(cj, "outputId", json_integer(c.fromPortId));
        json_object_set_new(cj, "inputModuleId", json_integer(static_cast<json_int_t>(c.toModuleIdx + 1)));
        json_object_set_new(cj, "inputId", json_integer(c.toPortId));
        json_object_set_new(cj, "color", json_string("#0986ad"));
        json_array_append_new(cables, cj);
    }
    json_object_set_new(root, "cables", cables);

    char* dumped = json_dumps(root, JSON_INDENT(2));
    std::string out = dumped ? dumped : "{}";
    if (dumped) std::free(dumped);
    json_decref(root);
    return out;
}

} // namespace deepsynth
