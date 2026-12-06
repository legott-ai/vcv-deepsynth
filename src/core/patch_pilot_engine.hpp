#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace deepsynth {

struct RackParamDescriptor {
    int64_t moduleId = -1;
    std::string pluginSlug;
    std::string modelSlug;
    int paramId = 0;
    std::string name;
    std::string unit;
    float minVal = 0.0f;
    float maxVal = 1.0f;
    float defaultVal = 0.5f;
    float currentVal = 0.5f;
    int mappedSlot = -1; // -1 if unmapped, 0..7 if mapped to PatchPilot slot
};

struct ParamDelta {
    int64_t moduleId = -1;
    int paramId = 0;
    float fromVal = 0.0f;
    float toVal = 0.0f;
    std::string reason;
};

struct MorphPlan {
    std::string prompt;
    std::vector<RackParamDescriptor> snapshotA;
    std::vector<ParamDelta> deltas;
    float morphProgress = 0.0f; // 0..1
    bool active = false;
};

class PatchPilotEngine {
public:
    static std::vector<ParamDelta> planLocalSteering(const std::string& prompt,
                                                     const std::vector<RackParamDescriptor>& inventory,
                                                     bool slotsOnly);

    static bool parseLlmSteeringJson(const std::string& llmResponseBody,
                                     const std::vector<RackParamDescriptor>& inventory,
                                     std::vector<ParamDelta>& outDeltas);

    static std::string serializeInventoryJson(const std::vector<RackParamDescriptor>& inventory);

    // Computes interpolated values at t in [0, 1] using smoothstep.
    static std::vector<std::pair<std::pair<int64_t, int>, float>> evaluateMorph(const MorphPlan& plan, float t);
};

} // namespace deepsynth
