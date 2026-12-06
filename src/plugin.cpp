#include "plugin.hpp"

Plugin* pluginInstance = nullptr;

void init(Plugin* p) {
    pluginInstance = p;

#ifndef DEEPSYNTH_OSS_EDITION
    p->addModel(modelDeepSynthVoice);
#endif
    p->addModel(modelDeepSynthConductor);
    p->addModel(modelDeepSynthPatchPilot);
    p->addModel(modelDeepSynthRackBuilder);
}
