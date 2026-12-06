#include "../plugin.hpp"
#include "../core/http_client.hpp"
#include "../core/patch_pilot_engine.hpp"
#include "ui_common.hpp"

#include <jansson.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct DeepSynthPatchPilot : Module {
    enum ParamId {
        MORPH_PARAM,
        MORPH_TIME_PARAM,
        SCOPE_PARAM,
        AI_MODE_PARAM,
        PARAMS_LEN
    };
    enum InputId {
        MORPH_CV_INPUT,
        INPUTS_LEN
    };
    enum OutputId {
        OUTPUTS_LEN
    };
    enum LightId {
        ACTIVE_LIGHT,
        BUSY_LIGHT,
        LIGHTS_LEN
    };

    static constexpr int kNumSlots = 8;

    deepsynth::DeepSynthApiClient api;
    std::array<ParamHandle, kNumSlots> slotHandles;
    bool handlesRegistered = false;

    mutable std::mutex stateMutex;
    std::string promptText = "darker filter, more drive";
    std::string statusLine = "READY (SCAN OR LEARN SLOTS)";
    int learningSlot = -1;
    std::array<std::string, kNumSlots> slotLabels;

    deepsynth::MorphPlan activePlan;
    bool pendingPlanReady = false;
    bool pendingRevert = false;
    bool pendingUndoPush = false;
    bool promptDirtyFromJson = false;
    bool autoTriggerPending = false;
    int autoTriggerDelayFrames = 60;
    std::atomic<bool> applyRequested{false};
    std::atomic<bool> apiBusy{false};
    std::atomic<bool> apiCancel{false};
    std::thread apiThread;

    std::atomic<float> morphCvVal{0.0f};
    std::atomic<bool> morphCvConnected{false};

    // Canonical single-atomic permutation triple-buffer for real-time morph deltas in process().
    std::array<std::vector<deepsynth::ParamDelta>, 3> rtDeltas;
    int rtReadBuf_{0};
    int rtWriteBuf_{2};
    std::atomic<uint8_t> rtMiddleState_{1};
    std::mutex rtWriteMutex;
    std::atomic<bool> rtPlanActive{false};
    std::atomic<bool> rtAutoMorphing{false};
    std::atomic<float> rtAutoMorphClock{0.0f};
    std::atomic<bool> rtForceApply{false};
    int rtControlDivider{0};
    float lastRtAppliedMorph{-1.0f};

    DeepSynthPatchPilot() {
        config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, LIGHTS_LEN);
        configParam(MORPH_PARAM, 0.f, 1.f, 1.f, "Morph A -> B");
        configParam(MORPH_TIME_PARAM, 0.f, 5.f, 0.4f, "Auto Morph Time", " s");
        configSwitch(SCOPE_PARAM, 0.f, 1.f, 0.f, "Steering Scope", {"All Rack", "8 Slots"});
        configSwitch(AI_MODE_PARAM, 0.f, 1.f, 0.f, "Planner Mode", {"Local NL", "AI + Local"});
        configInput(MORPH_CV_INPUT, "Morph CV (0-10V)");

        static const NVGcolor kSlotColors[kNumSlots] = {
            nvgRGB(0x38, 0xbd, 0xf8), nvgRGB(0x22, 0xc5, 0x5e), nvgRGB(0xf5, 0x9e, 0x0b), nvgRGB(0xec, 0x48, 0x99),
            nvgRGB(0xa7, 0x8b, 0xfa), nvgRGB(0x14, 0xb8, 0xa6), nvgRGB(0xf9, 0x73, 0x16), nvgRGB(0xea, 0xb3, 0x08),
        };
        for (int i = 0; i < kNumSlots; ++i) {
            slotHandles[i].color = kSlotColors[i];
            slotLabels[i] = "SLOT " + std::to_string(i + 1);
        }
        registerHandles();
    }

    ~DeepSynthPatchPilot() override {
        apiCancel.store(true, std::memory_order_release);
        if (apiThread.joinable()) apiThread.join();
        unregisterHandles();
    }

    void publishRtPlan(const std::vector<deepsynth::ParamDelta>& deltas, bool active, bool autoMorph) {
        {
            std::lock_guard<std::mutex> lk(rtWriteMutex);
            rtDeltas[rtWriteBuf_].clear();
            for (const auto& d : deltas) {
                if (std::isfinite(d.fromVal) && std::isfinite(d.toVal)) rtDeltas[rtWriteBuf_].push_back(d);
            }
            uint8_t prev = rtMiddleState_.exchange(
                static_cast<uint8_t>((rtWriteBuf_ & 0x3) | 0x4),
                std::memory_order_acq_rel);
            rtWriteBuf_ = static_cast<int>(prev & 0x3);
        }
        rtPlanActive.store(active && !deltas.empty(), std::memory_order_release);
        rtAutoMorphClock.store(0.0f, std::memory_order_relaxed);
        rtAutoMorphing.store(autoMorph && active && !deltas.empty(), std::memory_order_release);
        rtForceApply.store(true, std::memory_order_release);
    }

    void registerHandles() {
        if (!handlesRegistered && APP && APP->engine) {
            for (int i = 0; i < kNumSlots; ++i) {
                APP->engine->addParamHandle(&slotHandles[i]);
            }
            handlesRegistered = true;
        }
    }

    void unregisterHandles() {
        if (handlesRegistered && APP && APP->engine) {
            for (int i = 0; i < kNumSlots; ++i) {
                APP->engine->removeParamHandle(&slotHandles[i]);
            }
            handlesRegistered = false;
        }
    }

    void process(const ProcessArgs& args) override {
        // Adopt a newly published delta set (wait-free single-atomic triple-buffer swap).
        if ((rtMiddleState_.load(std::memory_order_acquire) & 0x4) != 0) {
            uint8_t next = rtMiddleState_.exchange(
                static_cast<uint8_t>(rtReadBuf_ & 0x3),
                std::memory_order_acq_rel);
            rtReadBuf_ = static_cast<int>(next & 0x3);
        }

        bool cvConn = inputs[MORPH_CV_INPUT].isConnected();
        float cvRaw = inputs[MORPH_CV_INPUT].getVoltage();
        float cvVal = std::isfinite(cvRaw) ? std::clamp(cvRaw / 10.0f, 0.0f, 1.0f) : 0.0f;
        morphCvConnected.store(cvConn, std::memory_order_relaxed);
        morphCvVal.store(cvVal, std::memory_order_relaxed);

        bool active = rtPlanActive.load(std::memory_order_acquire);
        if (active && APP && APP->engine) {
            bool force = rtForceApply.exchange(false, std::memory_order_acq_rel);
            if (force || (++rtControlDivider >= 64)) {
                int steps = std::max(1, rtControlDivider);
                rtControlDivider = 0;

                float morphT = cvConn ? cvVal : params[MORPH_PARAM].getValue();
                if (rtAutoMorphing.load(std::memory_order_acquire) && !cvConn) {
                    float mTime = std::max(0.02f, params[MORPH_TIME_PARAM].getValue());
                    float clk = rtAutoMorphClock.load(std::memory_order_relaxed) + args.sampleTime * static_cast<float>(steps);
                    rtAutoMorphClock.store(clk, std::memory_order_relaxed);
                    morphT = std::clamp(clk / mTime, 0.0f, 1.0f);
                    params[MORPH_PARAM].setValue(morphT);
                    if (morphT >= 1.0f) {
                        rtAutoMorphing.store(false, std::memory_order_release);
                    }
                }

                if (force || std::abs(morphT - lastRtAppliedMorph) > 1e-4f) {
                    lastRtAppliedMorph = morphT;
                    float s = morphT * morphT * (3.0f - 2.0f * morphT);
                    const auto& deltas = rtDeltas[rtReadBuf_];
                    for (const auto& d : deltas) {
                        // process() runs under the engine's shared lock, so the _NoLock lookup is
                        // the correct (non-blocking) form here.
                        if (engine::Module* tm = APP->engine->getModule_NoLock(d.moduleId)) {
                            if (d.paramId >= 0 && static_cast<size_t>(d.paramId) < tm->params.size()) {
                                float v = d.fromVal + (d.toVal - d.fromVal) * s;
                                if (static_cast<size_t>(d.paramId) < tm->paramQuantities.size()) {
                                    if (ParamQuantity* pq = tm->paramQuantities[d.paramId]) {
                                        v = std::clamp(v, pq->getMinValue(), pq->getMaxValue());
                                    }
                                }
                                // Write the param directly: Engine::setParamSmoothValue has one
                                // global smoothing slot, so per-delta calls would snap every other
                                // target and fight the user's knob drags on the UI thread.
                                tm->params[d.paramId].setValue(v);
                            }
                        }
                    }
                }
            }
        } else {
            rtControlDivider = 0;
            lastRtAppliedMorph = -1.0f;
        }

        lights[BUSY_LIGHT].setBrightness(apiBusy.load() ? 1.f : 0.f);
        lights[ACTIVE_LIGHT].setBrightness(active ? 1.f : 0.1f);
    }

    json_t* dataToJson() override {
        json_t* root = json_object();
        {
            std::lock_guard<std::mutex> lk(stateMutex);
            json_object_set_new(root, "prompt", json_string(promptText.c_str()));
            json_object_set_new(root, "activePlanActive", json_boolean(activePlan.active));
            json_object_set_new(root, "activePlanPrompt", json_string(activePlan.prompt.c_str()));
            json_t* deltasArr = json_array();
            for (const auto& d : activePlan.deltas) {
                json_t* dj = json_object();
                json_object_set_new(dj, "moduleId", json_integer(d.moduleId));
                json_object_set_new(dj, "paramId", json_integer(d.paramId));
                json_object_set_new(dj, "fromVal", json_real(d.fromVal));
                json_object_set_new(dj, "toVal", json_real(d.toVal));
                json_object_set_new(dj, "reason", json_string(d.reason.c_str()));
                json_array_append_new(deltasArr, dj);
            }
            json_object_set_new(root, "activePlanDeltas", deltasArr);
        }
        json_t* slots = json_array();
        for (int i = 0; i < kNumSlots; ++i) {
            json_t* s = json_object();
            json_object_set_new(s, "moduleId", json_integer(slotHandles[i].moduleId));
            json_object_set_new(s, "paramId", json_integer(slotHandles[i].paramId));
            json_array_append_new(slots, s);
        }
        json_object_set_new(root, "slots", slots);
        return root;
    }

    void dataFromJson(json_t* root) override {
        // NOTE: Engine::fromJson holds Engine::mutex exclusively; never call locking Engine methods here.
        std::vector<deepsynth::ParamDelta> restoredDeltas;
        bool restoredActive = false;
        {
            std::lock_guard<std::mutex> lk(stateMutex);
            if (json_t* p = json_object_get(root, "prompt"); p && json_is_string(p)) {
                promptText = json_string_value(p);
                promptDirtyFromJson = true;
            }
            if (json_t* at = json_object_get(root, "autoTrigger"); at && json_is_true(at)) {
                autoTriggerPending = true;
                autoTriggerDelayFrames = 60;
            }
            if (json_t* apa = json_object_get(root, "activePlanActive"); apa && json_is_boolean(apa)) {
                activePlan.active = json_is_true(apa);
            }
            if (json_t* app = json_object_get(root, "activePlanPrompt"); app && json_is_string(app)) {
                activePlan.prompt = json_string_value(app);
            }
            if (json_t* apd = json_object_get(root, "activePlanDeltas"); json_is_array(apd)) {
                activePlan.deltas.clear();
                for (size_t i = 0; i < json_array_size(apd); ++i) {
                    json_t* dj = json_array_get(apd, i);
                    if (!json_is_object(dj)) continue;
                    deepsynth::ParamDelta d;
                    json_t* midJ = json_object_get(dj, "moduleId");
                    d.moduleId = (midJ && json_is_integer(midJ)) ? json_integer_value(midJ) : -1;
                    d.paramId = static_cast<int>(json_integer_value(json_object_get(dj, "paramId")));
                    d.fromVal = static_cast<float>(json_number_value(json_object_get(dj, "fromVal")));
                    d.toVal = static_cast<float>(json_number_value(json_object_get(dj, "toVal")));
                    if (json_t* r = json_object_get(dj, "reason"); r && json_is_string(r)) {
                        d.reason = json_string_value(r);
                    }
                    activePlan.deltas.push_back(std::move(d));
                }
            }
            restoredActive = activePlan.active && !activePlan.deltas.empty();
            if (restoredActive) {
                restoredDeltas = activePlan.deltas;
                statusLine = "STEERING " + std::to_string(restoredDeltas.size()) + " PARAMS";
            }
        }
        publishRtPlan(restoredDeltas, restoredActive, false);

        json_t* slots = json_object_get(root, "slots");
        if (json_is_array(slots) && APP && APP->engine) {
            size_t n = std::min<size_t>(kNumSlots, json_array_size(slots));
            for (size_t i = 0; i < n; ++i) {
                json_t* s = json_array_get(slots, i);
                json_t* midJ = json_object_get(s, "moduleId");
                int64_t mid = (midJ && json_is_integer(midJ)) ? json_integer_value(midJ) : -1;
                int pid = static_cast<int>(json_integer_value(json_object_get(s, "paramId")));
                // _NoLock: Rack calls dataFromJson with Engine::mutex already held.
                // A -1 id clears the slot, so loading a preset onto a module drops stale mappings.
                APP->engine->updateParamHandle_NoLock(&slotHandles[i], mid >= 0 ? mid : -1, mid >= 0 ? pid : 0, true);
            }
        }
    }
};

struct DeepSynthPatchPilotWidget : ModuleWidget {
    deepsynth::ui_helpers::PromptTextField* promptField = nullptr;

    explicit DeepSynthPatchPilotWidget(DeepSynthPatchPilot* module) {
        setModule(module);
        setPanel(createPanel(asset::plugin(pluginInstance, "res/DeepSynthPatchPilot.svg")));

        addChild(createWidget<ScrewSilver>(Vec(RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewSilver>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewSilver>(Vec(RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));
        addChild(createWidget<ScrewSilver>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));

        promptField = createWidget<deepsynth::ui_helpers::PromptTextField>(mm2px(Vec(4.f, 15.f)));
        promptField->box.size = mm2px(Vec(83.44f, 11.f));
        promptField->placeholder = "darker filter, more drive";
        if (module) {
            std::lock_guard<std::mutex> lk(module->stateMutex);
            promptField->setText(module->promptText);
        } else {
            promptField->setText("darker filter, more drive");
        }
        promptField->onTextChanged = [module](const std::string& txt) {
            if (!module) return;
            std::lock_guard<std::mutex> lk(module->stateMutex);
            module->promptText = txt;
        };
        promptField->onEnterPressed = [module]() {
            if (module) module->applyRequested.store(true);
        };
        addChild(promptField);
        promptField->accent = deepsynth::ui_helpers::pal::amber();

        auto* applyBtn = createWidget<deepsynth::ui_helpers::ActionChipButton>(mm2px(Vec(4.f, 28.f)));
        applyBtn->box.size = mm2px(Vec(28.f, 7.f));
        applyBtn->accent = deepsynth::ui_helpers::pal::amber();
        applyBtn->activeFn = [module]() { return module && module->apiBusy.load(); };
        applyBtn->pulseActive = true;
        applyBtn->labelFn = []() { return "APPLY"; };
        applyBtn->onClick = [module]() {
            if (module) module->applyRequested.store(true);
        };
        addChild(applyBtn);

        auto* snapBtn = createWidget<deepsynth::ui_helpers::ActionChipButton>(mm2px(Vec(34.f, 28.f)));
        snapBtn->box.size = mm2px(Vec(26.f, 7.f));
        snapBtn->accent = deepsynth::ui_helpers::pal::inkMid();
        snapBtn->labelFn = []() { return "SNAP A"; };
        snapBtn->onClick = [module]() {
            if (!module) return;
            {
                std::lock_guard<std::mutex> lk(module->stateMutex);
                module->activePlan.active = false;
                module->activePlan.deltas.clear();
                module->statusLine = "SNAPSHOT RESET";
            }
            module->publishRtPlan({}, false, false);
        };
        addChild(snapBtn);

        auto* revBtn = createWidget<deepsynth::ui_helpers::ActionChipButton>(mm2px(Vec(62.f, 28.f)));
        revBtn->box.size = mm2px(Vec(25.44f, 7.f));
        revBtn->accent = deepsynth::ui_helpers::pal::red();
        revBtn->labelFn = []() { return "REVERT"; };
        revBtn->onClick = [module]() {
            if (!module) return;
            std::lock_guard<std::mutex> lk(module->stateMutex);
            module->pendingRevert = true;
        };
        addChild(revBtn);

        // OLED Status Display
        auto* oled = createWidget<deepsynth::ui_helpers::OledPanel>(mm2px(Vec(4.f, 37.f)));
        oled->box.size = mm2px(Vec(83.44f, 16.f));
        oled->drawFn = [module](const DrawArgs& args, const Vec& sz) {
            drawOled(args.vg, sz, module);
        };
        addChild(oled);

        // 8 Click-to-Learn ParamHandle Slots (2 columns x 4 rows)
        for (int i = 0; i < DeepSynthPatchPilot::kNumSlots; ++i) {
            int col = i % 2;
            int row = i / 2;
            auto* slotBtn = createWidget<deepsynth::ui_helpers::ActionChipButton>(
                mm2px(Vec(4.f + col * 42.22f, 58.2f + row * 6.0f)));
            slotBtn->box.size = mm2px(Vec(41.22f, 5.2f));
            slotBtn->accent = deepsynth::ui_helpers::pal::amber();
            slotBtn->fontSize = 8.4f;
            slotBtn->caption = std::to_string(i + 1);
            slotBtn->pulseActive = true;
            slotBtn->dotColorFn = [module, i]() -> NVGcolor {
                if (!module) return deepsynth::ui_helpers::pal::amber();
                return module->slotHandles[i].color;
            };
            slotBtn->dotLitFn = [module, i]() {
                return module && module->slotHandles[i].moduleId >= 0;
            };
            slotBtn->activeFn = [module, i]() {
                if (!module) return false;
                std::lock_guard<std::mutex> lk(module->stateMutex);
                return module->learningSlot == i;
            };
            slotBtn->labelFn = [module, i]() -> std::string {
                if (!module) return "SLOT";
                std::lock_guard<std::mutex> lk(module->stateMutex);
                if (module->learningSlot == i) return "TOUCH PARAM...";
                return module->slotLabels[i];
            };
            slotBtn->onClick = [module, i]() {
                if (!module) return;
                if (APP && APP->scene && APP->scene->rack) {
                    APP->scene->rack->setTouchedParam(nullptr);
                }
                std::lock_guard<std::mutex> lk(module->stateMutex);
                module->learningSlot = (module->learningSlot == i) ? -1 : i;
            };
            addChild(slotBtn);
        }

        addChild(createLightCentered<SmallLight<GreenLight>>(mm2px(Vec(82.f, 9.6f)), module, DeepSynthPatchPilot::ACTIVE_LIGHT));
        addChild(createLightCentered<SmallLight<YellowLight>>(mm2px(Vec(86.f, 9.6f)), module, DeepSynthPatchPilot::BUSY_LIGHT));

        morphKnob = createParamCentered<RoundBlackKnob>(mm2px(Vec(15.5f, kKnobY)), module, DeepSynthPatchPilot::MORPH_PARAM);
        timeKnob = createParamCentered<RoundSmallBlackKnob>(mm2px(Vec(36.f, kKnobY)), module, DeepSynthPatchPilot::MORPH_TIME_PARAM);
        addParam(morphKnob);
        addParam(timeKnob);
        addParam(createParamCentered<CKSS>(mm2px(Vec(kSwitchX, kScopeY)), module, DeepSynthPatchPilot::SCOPE_PARAM));
        addParam(createParamCentered<CKSS>(mm2px(Vec(kSwitchX, kAiY)), module, DeepSynthPatchPilot::AI_MODE_PARAM));

        addInput(createInputCentered<PJ301MPort>(mm2px(Vec(12.f, 113.8f)), module, DeepSynthPatchPilot::MORPH_CV_INPUT));
    }

    // Layout (mm). Must match res/DeepSynthPatchPilot.svg.
    static constexpr float kKnobY = 93.2f;
    static constexpr float kSwitchX = 68.2f;
    static constexpr float kScopeY = 90.6f;
    static constexpr float kAiY = 101.4f;

    ParamWidget* morphKnob = nullptr;
    ParamWidget* timeKnob = nullptr;

    static void drawOled(NVGcontext* vg, const Vec& sz, DeepSynthPatchPilot* module) {
        namespace ui = deepsynth::ui_helpers;
        namespace pal = deepsynth::ui_helpers::pal;

        std::string st = "STEERING 6 PARAMS";
        std::string planPrompt = "darker filter, more drive";
        int nDeltas = 6;
        int learning = -1;
        bool busy = false;
        bool active = true;
        bool cv = false;
        float morphT = 0.62f;
        if (module) {
            {
                std::lock_guard<std::mutex> lk(module->stateMutex);
                st = module->statusLine;
                nDeltas = static_cast<int>(module->activePlan.deltas.size());
                planPrompt = module->activePlan.active ? module->activePlan.prompt : std::string();
                learning = module->learningSlot;
            }
            busy = module->apiBusy.load();
            active = module->rtPlanActive.load(std::memory_order_acquire);
            cv = module->morphCvConnected.load(std::memory_order_relaxed);
            morphT = cv ? module->morphCvVal.load(std::memory_order_relaxed)
                        : module->params[DeepSynthPatchPilot::MORPH_PARAM].getValue();
        }
        morphT = std::clamp(morphT, 0.f, 1.f);
        const float blend = morphT * morphT * (3.f - 2.f * morphT);

        // --- Row 1: status + target count + CV/MANUAL ------------------------
        const std::string up = ui::upper(st);
        const float wave = 0.45f + 0.55f * static_cast<float>(0.5 + 0.5 * std::sin(system::getTime() * 7.0));
        const char* label = "READY";
        NVGcolor col = pal::inkMid();
        float pulse = 1.f;
        if (learning >= 0) {
            label = "TOUCH PARAM";
            col = pal::amber();
            pulse = wave;
        } else if (busy) {
            label = "PLANNING";
            col = pal::amber();
            pulse = wave;
        } else if (up.find("ERR") != std::string::npos || up.rfind("NO MATCHING", 0) == 0) {
            label = up.rfind("NO MATCHING", 0) == 0 ? "NO MATCH" : "ERR";
            col = pal::red();
        } else if (active) {
            label = "STEERING";
            col = pal::amber();
        }
        ui::drawStatusPill(vg, 6.f, 5.f, label, col, pulse);
        char tgt[32];
        std::snprintf(tgt, sizeof(tgt), "%d PARAMS", nDeltas);
        float rx = sz.x - 6.f;
        rx -= ui::drawBadge(vg, rx, 5.f, cv ? "CV" : "MANUAL", cv ? pal::cyan() : pal::inkMid(), cv, true) + 3.f;
        ui::drawBadge(vg, rx, 5.f, tgt, pal::inkHi(), false, true);

        // --- Row 2: A -> B smoothstep morph ---------------------------------
        const float barY = 25.5f;
        ui::setUiFont(vg);
        nvgFontSize(vg, 7.4f);
        nvgTextLetterSpacing(vg, 0.6f);
        nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, pal::inkMid());
        nvgText(vg, 10.f, barY + 1.5f, "A", nullptr);
        nvgFillColor(vg, active ? pal::amber() : pal::inkMid());
        const float barX = 18.f;
        const float barW = sz.x - 18.f - 44.f;
        nvgText(vg, barX + barW + 8.f, barY + 1.5f, "B", nullptr);
        ui::drawMiniBar(vg, barX, barY, barW, 3.f, active ? blend : 0.f, pal::amber());
        // Knob / CV position marker (linear) over the eased fill.
        if (active) {
            const float mx = barX + barW * morphT;
            nvgBeginPath(vg);
            nvgRect(vg, mx - 0.6f, barY - 2.5f, 1.2f, 8.f);
            nvgFillColor(vg, pal::inkHi());
            nvgFill(vg);
        }
        char pct[16];
        std::snprintf(pct, sizeof(pct), "%d%%", active ? static_cast<int>(std::round(blend * 100.f)) : 0);
        nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, pal::inkHi());
        nvgText(vg, sz.x - 6.f, barY + 1.5f, pct, nullptr);

        // --- Row 3: active plan prompt / detail -------------------------------
        nvgFontSize(vg, 6.6f);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, pal::inkLow());
        std::string detail = planPrompt.empty() ? up : ("\"" + planPrompt + "\"");
        detail = ui::fitText(vg, detail, sz.x - 12.f);
        nvgText(vg, 6.f, 39.5f, detail.c_str(), nullptr);
        nvgTextLetterSpacing(vg, 0.f);
    }

    std::vector<deepsynth::RackParamDescriptor> scanRackInventory(DeepSynthPatchPilot* mod) {
        std::vector<deepsynth::RackParamDescriptor> inv;
        if (!APP || !APP->scene || !APP->scene->rack) return inv;

        for (ModuleWidget* mw : APP->scene->rack->getModules()) {
            engine::Module* m = mw->getModule();
            if (!m || m == mod) continue;
            plugin::Model* model = mw->getModel();
            std::string pSlug = (model && model->plugin) ? model->plugin->slug : "";
            std::string mSlug = model ? model->slug : "";

            for (size_t pid = 0; pid < m->paramQuantities.size(); ++pid) {
                ParamQuantity* pq = m->paramQuantities[pid];
                if (!pq) continue;
                deepsynth::RackParamDescriptor d;
                d.moduleId = m->id;
                d.pluginSlug = pSlug;
                d.modelSlug = mSlug;
                d.paramId = static_cast<int>(pid);
                d.name = pq->name;
                d.unit = pq->unit;
                d.minVal = pq->minValue;
                d.maxVal = pq->maxValue;
                d.defaultVal = pq->defaultValue;
                d.currentVal = pq->getValue();
                d.mappedSlot = -1;
                for (int s = 0; s < DeepSynthPatchPilot::kNumSlots; ++s) {
                    if (mod->slotHandles[s].moduleId == m->id && mod->slotHandles[s].paramId == static_cast<int>(pid)) {
                        d.mappedSlot = s;
                        break;
                    }
                }
                inv.push_back(std::move(d));
            }
        }
        return inv;
    }

    void step() override {
        auto* mod = dynamic_cast<DeepSynthPatchPilot*>(this->module);
        if (!mod) {
            ModuleWidget::step();
            return;
        }
        mod->registerHandles();
        {
            std::string syncTxt;
            bool doSync = false;
            bool doAuto = false;
            {
                std::lock_guard<std::mutex> lk(mod->stateMutex);
                if (mod->promptDirtyFromJson) {
                    mod->promptDirtyFromJson = false;
                    syncTxt = mod->promptText;
                    doSync = true;
                }
                if (mod->autoTriggerPending) {
                    if (mod->autoTriggerDelayFrames > 0) {
                        --mod->autoTriggerDelayFrames;
                    } else {
                        mod->autoTriggerPending = false;
                        doAuto = true;
                    }
                }
            }
            if (doSync && promptField) {
                promptField->setText(syncTxt);
            }
            if (doAuto) {
                mod->applyRequested.store(true);
            }
        }

        // 1. Handle ParamHandle Learn click
        int learnSlot = -1;
        {
            std::lock_guard<std::mutex> lk(mod->stateMutex);
            learnSlot = mod->learningSlot;
        }
        if (learnSlot >= 0 && APP && APP->scene && APP->scene->rack && APP->engine) {
            if (ParamWidget* touched = APP->scene->rack->getTouchedParam()) {
                if (touched->module && touched->module != mod) {
                    int s = learnSlot;
                    APP->engine->updateParamHandle(&mod->slotHandles[s], touched->module->id, touched->paramId, true);
                    std::string label = "P" + std::to_string(touched->paramId);
                    if (auto* pq = touched->getParamQuantity()) {
                        if (!pq->name.empty()) label = pq->name.substr(0, 12);
                    }
                    {
                        std::lock_guard<std::mutex> lk(mod->stateMutex);
                        mod->slotLabels[s] = label;
                        mod->learningSlot = -1;
                        mod->statusLine = "LEARNED SLOT " + std::to_string(s + 1);
                    }
                    APP->scene->rack->setTouchedParam(nullptr);
                }
            }
        }

        // 2. Refresh slot labels for active handles
        if (APP && APP->engine) {
            for (int s = 0; s < DeepSynthPatchPilot::kNumSlots; ++s) {
                if (mod->slotHandles[s].moduleId >= 0) {
                    if (engine::Module* tm = APP->engine->getModule(mod->slotHandles[s].moduleId)) {
                        if (auto* pq = tm->getParamQuantity(mod->slotHandles[s].paramId)) {
                            std::lock_guard<std::mutex> lk(mod->stateMutex);
                            mod->slotLabels[s] = pq->name.empty() ? ("P" + std::to_string(mod->slotHandles[s].paramId))
                                                                : pq->name.substr(0, 12);
                        }
                    }
                }
            }
        }

        // 3. Handle Revert request
        {
            std::lock_guard<std::mutex> lk(mod->stateMutex);
            if (mod->pendingRevert && mod->activePlan.active && APP && APP->engine) {
                mod->pendingRevert = false;
                // Stop the audio-thread morph first so it cannot overwrite the reverted values.
                mod->publishRtPlan({}, false, false);
                auto* batch = new history::ComplexAction;
                batch->name = "DeepSynth PatchPilot revert";
                for (const auto& d : mod->activePlan.deltas) {
                    if (engine::Module* tm = APP->engine->getModule(d.moduleId)) {
                        if (auto* pq = tm->getParamQuantity(d.paramId)) {
                            auto* pc = new history::ParamChange;
                            pc->moduleId = d.moduleId;
                            pc->paramId = d.paramId;
                            pc->oldValue = pq->getValue();
                            pc->newValue = d.fromVal;
                            batch->push(pc);
                            pq->setValue(d.fromVal);
                        }
                    }
                }
                if (APP->history && !batch->isEmpty()) APP->history->push(batch);
                else delete batch;
                mod->activePlan.active = false;
                mod->statusLine = "REVERTED TO SNAP A";
            }
        }

        // 4. Launch planning when APPLY clicked
        if (mod->applyRequested.exchange(false) && !mod->apiBusy.load()) {
            if (mod->apiThread.joinable()) mod->apiThread.join();
            auto inv = scanRackInventory(mod);
            std::string prompt;
            {
                std::lock_guard<std::mutex> lk(mod->stateMutex);
                prompt = mod->promptText;
                mod->statusLine = "PLANNING STEERING...";
            }
            bool slotsOnly = mod->params[DeepSynthPatchPilot::SCOPE_PARAM].getValue() > 0.5f;
            bool useAi = mod->params[DeepSynthPatchPilot::AI_MODE_PARAM].getValue() > 0.5f;

            mod->apiCancel.store(false, std::memory_order_release);
            mod->apiBusy.store(true);
            mod->apiThread = std::thread([mod, inv, prompt, slotsOnly, useAi]() {
                std::vector<deepsynth::ParamDelta> deltas;
                if (useAi) {
                    std::string invJson = deepsynth::PatchPilotEngine::serializeInventoryJson(inv);
                    auto res = mod->api.steerRackParamsLlm(prompt, invJson, &mod->apiCancel);
                    if (res.ok) {
                        deepsynth::PatchPilotEngine::parseLlmSteeringJson(res.body, inv, deltas);
                    }
                }
                if (deltas.empty()) {
                    deltas = deepsynth::PatchPilotEngine::planLocalSteering(prompt, inv, slotsOnly);
                }

                std::lock_guard<std::mutex> lk(mod->stateMutex);
                if (deltas.empty()) {
                    mod->statusLine = "NO MATCHING PARAMS";
                } else {
                    mod->activePlan.prompt = prompt;
                    mod->activePlan.snapshotA = inv;
                    mod->activePlan.deltas = std::move(deltas);
                    mod->activePlan.active = true;
                    mod->pendingPlanReady = true;
                    mod->pendingUndoPush = true;
                    mod->statusLine = "STEERING " + std::to_string(mod->activePlan.deltas.size()) + " PARAMS";
                }
                mod->apiBusy.store(false);
            });
        }

        // 5. Hand off morph plan to RT audio thread & push Undo action on UI thread once settled
        bool startMorph = false;
        std::vector<deepsynth::ParamDelta> readyDeltas;
        {
            std::lock_guard<std::mutex> lk(mod->stateMutex);
            if (mod->pendingPlanReady) {
                mod->pendingPlanReady = false;
                startMorph = true;
                readyDeltas = mod->activePlan.deltas;
            }
        }
        if (startMorph) {
            float mTime = mod->params[DeepSynthPatchPilot::MORPH_TIME_PARAM].getValue();
            bool useAutoMorph = mTime > 0.02f;
            mod->params[DeepSynthPatchPilot::MORPH_PARAM].setValue(useAutoMorph ? 0.0f : 1.0f);
            mod->publishRtPlan(readyDeltas, true, useAutoMorph);
        }

        if (mod->rtPlanActive.load(std::memory_order_acquire) && APP && APP->engine) {
            float morphT = mod->morphCvConnected.load(std::memory_order_relaxed)
                               ? mod->morphCvVal.load(std::memory_order_relaxed)
                               : mod->params[DeepSynthPatchPilot::MORPH_PARAM].getValue();
            bool pushUndo = false;
            deepsynth::MorphPlan planCopy;
            {
                std::lock_guard<std::mutex> lk(mod->stateMutex);
                if (mod->pendingUndoPush && morphT >= 0.99f) {
                    mod->pendingUndoPush = false;
                    pushUndo = true;
                    planCopy = mod->activePlan;
                }
            }
            if (pushUndo) {
                auto* batch = new history::ComplexAction;
                batch->name = "DeepSynth PatchPilot steer";
                for (const auto& d : planCopy.deltas) {
                    auto* pc = new history::ParamChange;
                    pc->moduleId = d.moduleId;
                    pc->paramId = d.paramId;
                    pc->oldValue = d.fromVal;
                    pc->newValue = d.toVal;
                    batch->push(pc);
                }
                if (APP->history && !batch->isEmpty()) APP->history->push(batch);
                else delete batch;
            }
        }

        ModuleWidget::step();
    }

    void appendContextMenu(Menu* menu) override {
        auto* mod = dynamic_cast<DeepSynthPatchPilot*>(this->module);
        if (!mod) return;
        menu->addChild(new MenuSeparator);
        menu->addChild(createMenuItem("Apply Prompt Steering to Rack", "", [=]() {
            mod->applyRequested.store(true);
        }));
        deepsynth::ui_helpers::appendDeepSynthAccountMenu(menu);
    }

    void draw(const DrawArgs& args) override {
        namespace ui = deepsynth::ui_helpers;
        namespace pal = deepsynth::ui_helpers::pal;
        const NVGcolor accent = pal::amber();
        ModuleWidget::draw(args);
        ui::drawPanelHeader(args, box.size.x, box.size.y, "DEEPSYNTH PATCHPILOT", "NL RACK STEERING", accent);

        ui::drawSectionLabel(args, mm2px(4.6f), mm2px(55.3f), "PARAM SLOTS  /  CLICK, THEN TOUCH A KNOB", pal::inkLow(),
                             NVG_ALIGN_LEFT, mm2px(86.8f));

        ui::drawSmallLabel(args, mm2px(15.5f), mm2px(102.6f), "MORPH", pal::inkHi(), 7.2f);
        ui::drawSmallLabel(args, mm2px(36.f), mm2px(102.6f), "TIME", pal::inkHi(), 7.2f);

        bool slotsOnly = false;
        bool ai = false;
        if (module) {
            slotsOnly = module->params[DeepSynthPatchPilot::SCOPE_PARAM].getValue() > 0.5f;
            ai = module->params[DeepSynthPatchPilot::AI_MODE_PARAM].getValue() > 0.5f;
        }
        ui::drawSwitchLegend(args, mm2px(kSwitchX), mm2px(kScopeY), mm2px(3.6f), "ALL", "SLOTS", slotsOnly, accent);
        ui::drawSwitchLegend(args, mm2px(kSwitchX), mm2px(kAiY), mm2px(3.6f), "LOCAL", "AI", ai, accent);

        ui::setUiFont(args.vg);
        nvgFontSize(args.vg, 7.6f);
        nvgTextLetterSpacing(args.vg, 0.8f);
        nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
        nvgFillColor(args.vg, pal::inkHi());
        nvgText(args.vg, mm2px(19.f), mm2px(112.4f), "MORPH CV", nullptr);
        nvgFontSize(args.vg, 6.4f);
        nvgTextLetterSpacing(args.vg, 0.4f);
        nvgFillColor(args.vg, pal::inkLow());
        nvgText(args.vg, mm2px(19.f), mm2px(116.2f), "0-10 V, overrides the MORPH knob when patched", nullptr);
        nvgTextLetterSpacing(args.vg, 0.f);
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        ModuleWidget::drawLayer(args, layer);
        if (layer == 1) {
            deepsynth::ui_helpers::drawKnobArc(args, morphKnob, deepsynth::ui_helpers::pal::amber());
            deepsynth::ui_helpers::drawKnobArc(args, timeKnob, deepsynth::ui_helpers::pal::amber());
        }
    }
};

Model* modelDeepSynthPatchPilot = createModel<DeepSynthPatchPilot, DeepSynthPatchPilotWidget>("DeepSynthPatchPilot");
