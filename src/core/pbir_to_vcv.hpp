#pragma once

#include "installed_catalog.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace deepsynth {

struct VcvParamSpec {
    int paramId = 0;
    float value = 0.0f;
};

struct VcvModuleNode {
    std::string refName;
    std::string sourceSlug;
    std::string pluginSlug;
    std::string modelSlug;
    std::string fallbackPluginSlug;
    std::string fallbackModelSlug;
    int col = 0;
    int row = 0;
    float xPx = 0.0f;
    float yPx = 0.0f;
    std::vector<VcvParamSpec> params;
    std::map<std::string, float> semanticParams;
    std::string mappingNote;
};

enum class VcvPalette {
    FUNDAMENTAL = 0,
    STUDIO_PRO = 1,
    MY_MODULES = 2,
};

struct VcvCableEdge {
    int fromModuleIdx = -1;
    int fromPortId = 0;
    int toModuleIdx = -1;
    int toPortId = 0;
    std::string fromPortName;
    std::string toPortName;
    std::string debugLabel;
};

struct VcvBuildPlan {
    bool ok = false;
    std::vector<VcvModuleNode> modules;
    std::vector<VcvCableEdge> cables;
    std::vector<std::string> mappingNotes;
    std::string error;
};

class PbirToVcvTranslator {
public:
    static VcvBuildPlan translatePbir01(const std::string& pbir01Text,
                                        VcvPalette palette = VcvPalette::FUNDAMENTAL,
                                        const InstalledCatalog* catalog = nullptr,
                                        const std::string& brandFilter = "",
                                        uint32_t seed = 0);

    static VcvBuildPlan translatePatchJson(const std::string& patchJsonText,
                                           VcvPalette palette = VcvPalette::FUNDAMENTAL,
                                           const InstalledCatalog* catalog = nullptr,
                                           const std::string& brandFilter = "",
                                           uint32_t seed = 0);

    static std::string exportVcvPatchJson(const VcvBuildPlan& plan);
};

} // namespace deepsynth
