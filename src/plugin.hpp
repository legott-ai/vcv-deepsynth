#pragma once

#include <rack.hpp>

using namespace rack;

extern Plugin* pluginInstance;

#ifndef DEEPSYNTH_OSS_EDITION
extern Model* modelDeepSynthVoice;
#endif
extern Model* modelDeepSynthConductor;
extern Model* modelDeepSynthPatchPilot;
extern Model* modelDeepSynthRackBuilder;
