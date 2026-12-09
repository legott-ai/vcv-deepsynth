#include "../plugin.hpp"
#include "../core/account_session.hpp"
#include "../core/conductor_engine.hpp"
#include "../core/http_client.hpp"
#include "ui_common.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <string>
#include <thread>

struct DeepSynthConductor : Module {
    enum ParamId {
        BPM_SCALE_PARAM,
        SWING_PARAM,
        ENERGY_BIAS_PARAM,
        RUN_PARAM,
        RESET_PARAM,
        PARAMS_LEN
    };
    enum InputId {
        EXT_CLK_INPUT,
        EXT_RST_INPUT,
        INPUTS_LEN
    };
    enum OutputId {
        CLK_OUTPUT,
        BAR_OUTPUT,
        SECT_OUTPUT,
        ENERGY_OUTPUT,
        SWEEP_OUTPUT,
        KICK_GATE_OUTPUT,
        KICK_LVL_OUTPUT,
        HAT_GATE_OUTPUT,
        HAT_LVL_OUTPUT,
        BASS_VOCT_OUTPUT,
        BASS_GATE_OUTPUT,
        BASS_CV1_OUTPUT,
        LEAD_VOCT_OUTPUT,
        LEAD_GATE_OUTPUT,
        LEAD_CV1_OUTPUT,
        PAD_LVL_OUTPUT,
        OUTPUTS_LEN
    };
    enum LightId {
        RUN_LIGHT,
        BUSY_LIGHT,
        LIGHTS_LEN
    };

    deepsynth::ConductorEngine engine;
    deepsynth::DeepSynthApiClient api;

    mutable std::mutex stateMutex;
    std::string promptText = "128 bpm hypnotic dark techno";
    std::string statusLine = "READY (ENTER SONG PROMPT)";
    std::string rawArrangementJson;
    bool promptDirtyFromJson = false;
    bool autoTriggerPending = false;

    dsp::SchmittTrigger extClkTrig;
    dsp::SchmittTrigger extRstTrig;
    dsp::SchmittTrigger resetBtnTrig;

    std::atomic<bool> apiBusy{false};
    std::atomic<bool> apiCancel{false};
    std::thread apiThread;

    DeepSynthConductor() {
        config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, LIGHTS_LEN);
        configParam(BPM_SCALE_PARAM, 0.5f, 1.5f, 1.0f, "BPM Scale");
        configParam(SWING_PARAM, 0.f, 0.45f, 0.0f, "Swing");
        configParam(ENERGY_BIAS_PARAM, -0.5f, 0.5f, 0.0f, "Energy Bias");
        configSwitch(RUN_PARAM, 0.f, 1.f, 1.f, "Run", {"Paused", "Running"});
        configButton(RESET_PARAM, "Reset Transport");

        configInput(EXT_CLK_INPUT, "External 16th Clock");
        configInput(EXT_RST_INPUT, "External Reset");

        configOutput(CLK_OUTPUT, "16th Clock");
        configOutput(BAR_OUTPUT, "Bar Pulse");
        configOutput(SECT_OUTPUT, "Section Pulse");
        configOutput(ENERGY_OUTPUT, "Energy CV");
        configOutput(SWEEP_OUTPUT, "Sweep CV");
        configOutput(KICK_GATE_OUTPUT, "Kick Gate");
        configOutput(KICK_LVL_OUTPUT, "Kick Level CV");
        configOutput(HAT_GATE_OUTPUT, "Hat Gate");
        configOutput(HAT_LVL_OUTPUT, "Hat Level CV");
        configOutput(BASS_VOCT_OUTPUT, "Bass V/Oct");
        configOutput(BASS_GATE_OUTPUT, "Bass Gate");
        configOutput(BASS_CV1_OUTPUT, "Bass CV1");
        configOutput(LEAD_VOCT_OUTPUT, "Lead V/Oct");
        configOutput(LEAD_GATE_OUTPUT, "Lead Gate");
        configOutput(LEAD_CV1_OUTPUT, "Lead CV1");
        configOutput(PAD_LVL_OUTPUT, "Pad Level CV");
    }

    ~DeepSynthConductor() override {
        apiCancel.store(true, std::memory_order_release);
        if (apiThread.joinable()) {
            apiThread.join();
        }
    }

    void triggerGenerate() {
        if (apiBusy.load()) return;
        if (apiThread.joinable()) apiThread.join();

        if (api.isCustomerGateway()) {
            auto& acct = deepsynth::AccountSession::instance();
            if (!acct.isSignedIn()) {
                if (!acct.isPendingApproval()) {
                    deepsynth::ui_helpers::triggerBrowserSignIn();
                } else {
                    acct.pollSessionOnce(nullptr);
                }
                if (!acct.isSignedIn()) {
                    std::string code = acct.approvalCode();
                    if (!code.empty()) {
                        deepsynth::ui_helpers::copyToClipboard(code);
                    }
                    std::lock_guard<std::mutex> lk(stateMutex);
                    statusLine = code.empty()
                                     ? "SIGN IN REQUIRED (50 FREE/DAY)"
                                     : ("CODE " + code + " (COPIED · DEEPSYNTH.AI)");
                    return;
                }
            }
        }

        std::string prompt;
        {
            std::lock_guard<std::mutex> lk(stateMutex);
            prompt = promptText;
            statusLine = "COMPOSING ARRANGEMENT...";
        }
        apiCancel.store(false, std::memory_order_release);
        apiBusy.store(true);
        apiThread = std::thread([this, prompt]() {
            auto res = api.generateArrangement(prompt, 1.0, "lite", &apiCancel);
            if (!res.ok) {
                std::lock_guard<std::mutex> lk(stateMutex);
                if (res.status == 401) {
                    statusLine = "SIGN IN REQUIRED (50 FREE/DAY)";
                } else if (res.status == 402) {
                    statusLine = "DAILY LIMIT 0/50 (RESETS 00:00 UTC)";
                } else {
                    statusLine = "API ERR: " + res.error;
                }
                apiBusy.store(false);
                return;
            }
            deepsynth::ArrangementPlan plan;
            std::string parseErr;
            if (!deepsynth::ConductorEngine::parseArrangementJson(res.body, plan, parseErr)) {
                std::lock_guard<std::mutex> lk(stateMutex);
                statusLine = "PARSE ERR: " + parseErr;
                apiBusy.store(false);
                return;
            }
            engine.setArrangement(plan);
            engine.requestReset();
            {
                std::lock_guard<std::mutex> lk(stateMutex);
                rawArrangementJson = res.body;
                statusLine = "PLAYING (" + std::to_string(plan.sections.size()) + " SECTS)";
            }
            apiBusy.store(false);
        });
    }

    void process(const ProcessArgs& args) override {
        engine.setRunning(params[RUN_PARAM].getValue() > 0.5f);
        bool extClkRising = extClkTrig.process(inputs[EXT_CLK_INPUT].getVoltage(), 0.1f, 1.0f);
        bool extRstRising = extRstTrig.process(inputs[EXT_RST_INPUT].getVoltage(), 0.1f, 1.0f) ||
                            resetBtnTrig.process(params[RESET_PARAM].getValue());

        auto out = engine.step(args.sampleTime,
                               extClkRising,
                               extRstRising,
                               inputs[EXT_CLK_INPUT].isConnected(),
                               params[BPM_SCALE_PARAM].getValue(),
                               params[SWING_PARAM].getValue(),
                               params[ENERGY_BIAS_PARAM].getValue());

        outputs[CLK_OUTPUT].setVoltage(out.clkOut);
        outputs[BAR_OUTPUT].setVoltage(out.barOut);
        outputs[SECT_OUTPUT].setVoltage(out.sectionOut);
        outputs[ENERGY_OUTPUT].setVoltage(out.energyCv);
        outputs[SWEEP_OUTPUT].setVoltage(out.sweepCv);
        outputs[KICK_GATE_OUTPUT].setVoltage(out.kickGate);
        outputs[KICK_LVL_OUTPUT].setVoltage(out.kickLevelCv);
        outputs[HAT_GATE_OUTPUT].setVoltage(out.hatGate);
        outputs[HAT_LVL_OUTPUT].setVoltage(out.hatLevelCv);
        outputs[BASS_VOCT_OUTPUT].setVoltage(out.bassVOct);
        outputs[BASS_GATE_OUTPUT].setVoltage(out.bassGate);
        outputs[BASS_CV1_OUTPUT].setVoltage(out.bassCv1);
        outputs[LEAD_VOCT_OUTPUT].setVoltage(out.leadVOct);
        outputs[LEAD_GATE_OUTPUT].setVoltage(out.leadGate);
        outputs[LEAD_CV1_OUTPUT].setVoltage(out.leadCv1);
        outputs[PAD_LVL_OUTPUT].setVoltage(out.padLevelCv);

        lights[RUN_LIGHT].setBrightness(engine.isRunning() ? 1.f : 0.1f);
        lights[BUSY_LIGHT].setBrightness(apiBusy.load() ? 1.f : 0.f);
    }

    json_t* dataToJson() override {
        json_t* root = json_object();
        std::lock_guard<std::mutex> lk(stateMutex);
        json_object_set_new(root, "prompt", json_string(promptText.c_str()));
        json_object_set_new(root, "extClkDiv", json_integer(engine.extClkDiv()));
        if (!rawArrangementJson.empty()) {
            json_object_set_new(root, "arrangementJson", json_string(rawArrangementJson.c_str()));
        }
        return root;
    }

    void dataFromJson(json_t* root) override {
        std::lock_guard<std::mutex> lk(stateMutex);
        if (json_t* p = json_object_get(root, "prompt"); p && json_is_string(p)) {
            promptText = json_string_value(p);
            promptDirtyFromJson = true;
        }
        if (json_t* ed = json_object_get(root, "extClkDiv"); ed && json_is_integer(ed)) {
            engine.setExtClkDiv(static_cast<int>(json_integer_value(ed)));
        }
        if (json_t* aj = json_object_get(root, "arrangementJson"); aj && json_is_string(aj)) {
            rawArrangementJson = json_string_value(aj);
            deepsynth::ArrangementPlan plan;
            std::string err;
            if (deepsynth::ConductorEngine::parseArrangementJson(rawArrangementJson, plan, err)) {
                engine.setArrangement(plan);
                engine.requestReset();
                statusLine = "LOADED (" + std::to_string(plan.sections.size()) + " SECTS)";
            }
        }
        if (json_t* at = json_object_get(root, "autoTrigger"); at && json_is_true(at)) {
            autoTriggerPending = true;
        }
    }
};

struct DeepSynthConductorWidget : ModuleWidget {
    deepsynth::ui_helpers::PromptTextField* promptField = nullptr;

    explicit DeepSynthConductorWidget(DeepSynthConductor* module) {
        setModule(module);
        setPanel(createPanel(asset::plugin(pluginInstance, "res/DeepSynthConductor.svg")));

        addChild(createWidget<ScrewSilver>(Vec(RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewSilver>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewSilver>(Vec(RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));
        addChild(createWidget<ScrewSilver>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));

        promptField = createWidget<deepsynth::ui_helpers::PromptTextField>(mm2px(Vec(4.f, 15.f)));
        promptField->box.size = mm2px(Vec(72.f, 11.f));
        promptField->placeholder = "128 bpm hypnotic dark techno";
        if (module) {
            std::lock_guard<std::mutex> lk(module->stateMutex);
            promptField->setText(module->promptText);
        } else {
            promptField->setText("128 bpm hypnotic dark techno");
        }
        promptField->onTextChanged = [module](const std::string& txt) {
            if (!module) return;
            std::lock_guard<std::mutex> lk(module->stateMutex);
            module->promptText = txt;
        };
        promptField->onEnterPressed = [module]() {
            if (module) module->triggerGenerate();
        };
        addChild(promptField);
        promptField->accent = deepsynth::ui_helpers::pal::cyan();

        auto* genBtn = createWidget<deepsynth::ui_helpers::ActionChipButton>(mm2px(Vec(78.f, 15.f)));
        genBtn->box.size = mm2px(Vec(19.6f, 11.f));
        genBtn->accent = deepsynth::ui_helpers::pal::cyan();
        genBtn->fontSize = 10.f;
        genBtn->labelFn = []() { return "GEN"; };
        genBtn->activeFn = [module]() { return module && module->apiBusy.load(); };
        genBtn->pulseActive = true;
        genBtn->onClick = [module]() {
            if (module) module->triggerGenerate();
        };
        addChild(genBtn);

        // OLED song timeline display
        auto* oled = createWidget<deepsynth::ui_helpers::OledPanel>(mm2px(Vec(4.f, 28.f)));
        oled->box.size = mm2px(Vec(93.6f, 23.6f));
        oled->drawFn = [module](const DrawArgs& args, const Vec& sz) {
            drawOled(args.vg, sz, module);
        };
        addChild(oled);

        addChild(createLightCentered<SmallLight<GreenLight>>(mm2px(Vec(90.f, 9.6f)), module, DeepSynthConductor::RUN_LIGHT));
        addChild(createLightCentered<SmallLight<YellowLight>>(mm2px(Vec(94.f, 9.6f)), module, DeepSynthConductor::BUSY_LIGHT));

        // Transport strip + clock inputs
        addParam(createParamCentered<CKSS>(mm2px(Vec(10.f, kTransportY)), module, DeepSynthConductor::RUN_PARAM));
        addParam(createParamCentered<TL1105>(mm2px(Vec(20.5f, kTransportY)), module, DeepSynthConductor::RESET_PARAM));
        knobs[0] = createParamCentered<RoundSmallBlackKnob>(mm2px(Vec(kKnobX[0], kTransportY)), module, DeepSynthConductor::BPM_SCALE_PARAM);
        knobs[1] = createParamCentered<RoundSmallBlackKnob>(mm2px(Vec(kKnobX[1], kTransportY)), module, DeepSynthConductor::SWING_PARAM);
        knobs[2] = createParamCentered<RoundSmallBlackKnob>(mm2px(Vec(kKnobX[2], kTransportY)), module, DeepSynthConductor::ENERGY_BIAS_PARAM);
        for (ParamWidget* k : knobs) addParam(k);
        addInput(createInputCentered<PJ301MPort>(mm2px(Vec(76.f, kTransportY)), module, DeepSynthConductor::EXT_CLK_INPUT));
        addInput(createInputCentered<PJ301MPort>(mm2px(Vec(90.f, kTransportY)), module, DeepSynthConductor::EXT_RST_INPUT));

        // 16 outputs grouped in 4 bands (positions only; output ids unchanged)
        for (int i = 0; i < 16; ++i) {
            const Slot& s = kSlots[i];
            addOutput(createOutputCentered<PJ301MPort>(mm2px(Vec(kColX[s.col], kBandY[s.band])), module, i));
        }
    }

    // Layout (mm). Must match res/DeepSynthConductor.svg.
    static constexpr float kTransportY = 59.4f;
    static constexpr float kKnobX[3] = {33.f, 46.f, 59.f};
    static constexpr float kBandY[4] = {74.8f, 87.3f, 99.8f, 112.3f};
    static constexpr float kColX[5] = {25.f, 40.f, 55.f, 70.f, 85.f};
    struct Slot {
        int band;
        int col;
        const char* label;
    };
    // Indexed by OutputId.
    static constexpr Slot kSlots[16] = {
        {0, 0, "CLK"},  {0, 1, "BAR"},   {0, 2, "SECT"},  {0, 3, "NRG"},
        {0, 4, "SWEEP"}, {1, 0, "KICK G"}, {1, 1, "KICK L"}, {1, 2, "HAT G"},
        {1, 3, "HAT L"}, {2, 0, "V/OCT"}, {2, 1, "GATE"},  {2, 2, "CV1"},
        {3, 0, "V/OCT"}, {3, 1, "GATE"},  {3, 2, "CV1"},   {3, 3, "PAD L"},
    };

    std::array<ParamWidget*, 3> knobs{};

    static void drawOled(NVGcontext* vg, const Vec& sz, DeepSynthConductor* module) {
        namespace ui = deepsynth::ui_helpers;
        namespace pal = deepsynth::ui_helpers::pal;

        deepsynth::ConductorSnapshot snap;
        std::string st = "PLAYING (6 SECTS)";
        bool busy = false;
        if (module) {
            snap = module->engine.snapshot();
            busy = module->apiBusy.load();
            std::lock_guard<std::mutex> lk(module->stateMutex);
            st = module->statusLine;
        } else {
            snap.hasArrangement = true;
            snap.sectionName = "drop";
            snap.currentBar = 4;
            snap.currentStep16 = 6;
            snap.energy = 0.72f;
            snap.sweep = 0.45f;
        }

        // --- Row 1: status + BPM / KEY / BAR -------------------------------
        const std::string up = ui::upper(st);
        const char* label = "READY";
        NVGcolor col = pal::inkMid();
        float pulse = 1.f;
        const bool isSignInNotice = (up.rfind("SIGN IN", 0) == 0 || up.rfind("CODE", 0) == 0);
        const bool isDailyLimit = (up.rfind("DAILY LIMIT", 0) == 0);
        const bool isErrorState = (up.find("ERR") != std::string::npos);
        if (isSignInNotice) {
            label = "SIGN IN";
            col = pal::amber();
            pulse = 0.45f + 0.55f * static_cast<float>(0.5 + 0.5 * std::sin(system::getTime() * 7.0));
        } else if (isDailyLimit) {
            label = "0/50";
            col = pal::amber();
        } else if (isErrorState) {
            label = "ERR";
            col = pal::red();
        } else if (busy) {
            label = "COMPOSING";
            col = pal::amber();
            pulse = 0.45f + 0.55f * static_cast<float>(0.5 + 0.5 * std::sin(system::getTime() * 7.0));
        } else if (snap.hasArrangement && snap.running) {
            label = "PLAYING";
            col = pal::cyan();
        } else if (snap.hasArrangement) {
            label = "PAUSED";
            col = pal::inkMid();
        }
        ui::drawStatusPill(vg, 6.f, 5.f, label, col, pulse);

        char bar[32];
        char key[32];
        char bpm[32];
        std::snprintf(bar, sizeof(bar), "BAR %d/%d", snap.currentBar + 1, std::max(1, snap.totalBars));
        std::snprintf(key, sizeof(key), "KEY %s", ui::upper(snap.key).c_str());
        std::snprintf(bpm, sizeof(bpm), "%.1f BPM", snap.bpm);
        float rx = sz.x - 6.f;
        rx -= ui::drawBadge(vg, rx, 5.f, bar, pal::inkHi(), false, true) + 3.f;
        rx -= ui::drawBadge(vg, rx, 5.f, key, pal::inkMid(), false, true) + 3.f;
        ui::drawBadge(vg, rx, 5.f, bpm, pal::cyan(), false, true);

        // --- Row 2: section badge + 16-step playhead -----------------------
        const float row2Y = 22.f;
        ui::setUiFont(vg);
        nvgFontSize(vg, 6.6f);
        std::string sect = ui::fitText(vg, ui::upper(snap.sectionName), 60.f);
        float sectW = ui::drawBadge(vg, 6.f, row2Y, sect.c_str(), pal::cyan(), true);

        const float stripX = std::max(6.f + sectW + 8.f, 80.f);
        const float stripW = sz.x - 6.f - stripX;
        const float gap = 2.f;
        const float padW = (stripW - gap * 15.f) / 16.f;
        const float padH = 10.f;
        const int cur = std::clamp(snap.currentStep16, 0, 15);
        for (int i = 0; i < 16; ++i) {
            const float px = stripX + i * (padW + gap);
            const bool beat = (i % 4) == 0;
            const bool on = snap.hasArrangement && i == cur;
            const bool past = snap.hasArrangement && i < cur;
            if (beat) {
                nvgBeginPath(vg);
                nvgRect(vg, px, row2Y - 2.5f, padW, 1.f);
                nvgFillColor(vg, pal::inkLow());
                nvgFill(vg);
            }
            nvgBeginPath(vg);
            nvgRoundedRect(vg, px, row2Y, padW, padH, 1.5f);
            if (on) {
                nvgFillColor(vg, pal::cyan());
            } else if (past) {
                nvgFillColor(vg, pal::withAlpha(pal::cyan(), 0.22f));
            } else {
                nvgFillColor(vg, beat ? nvgRGB(0x1c, 0x22, 0x2d) : pal::track());
            }
            nvgFill(vg);
            if (on) ui::drawGlow(vg, px + padW * 0.5f, row2Y + padH * 0.5f, padW * 0.6f, pal::cyan(), 0.35f);
        }

        // --- Row 3: energy + sweep meters ----------------------------------
        const float row3Y = 44.f;
        const float half = (sz.x - 12.f - 10.f) * 0.5f;
        const struct {
            const char* name;
            float v;
            NVGcolor c;
        } meters[2] = {{"ENERGY", snap.energy, pal::emerald()}, {"SWEEP", snap.sweep, pal::violet()}};
        for (int m = 0; m < 2; ++m) {
            const float mx = 6.f + m * (half + 10.f);
            ui::setUiFont(vg);
            nvgFontSize(vg, 6.4f);
            nvgTextLetterSpacing(vg, 0.9f);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, pal::inkLow());
            nvgText(vg, mx, row3Y, meters[m].name, nullptr);
            char pct[16];
            std::snprintf(pct, sizeof(pct), "%d%%", static_cast<int>(std::round(std::clamp(meters[m].v, 0.f, 1.f) * 100.f)));
            nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, pal::inkHi());
            nvgText(vg, mx + half, row3Y, pct, nullptr);
            nvgTextLetterSpacing(vg, 0.f);
            ui::drawMiniBar(vg, mx, row3Y + 6.f, half, 3.f, meters[m].v, meters[m].c);
        }
        if (isSignInNotice || isDailyLimit || isErrorState) {
            ui::setUiFont(vg);
            nvgFontSize(vg, 6.4f);
            nvgTextLetterSpacing(vg, 0.3f);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, isErrorState ? pal::red() : pal::amber());
            std::string notice = ui::fitText(vg, st, sz.x - 12.f);
            nvgText(vg, 6.f, sz.y - 6.f, notice.c_str(), nullptr);
            nvgTextLetterSpacing(vg, 0.f);
        }
        (void)sz;
    }

    void step() override {
        auto* mod = dynamic_cast<DeepSynthConductor*>(this->module);
        if (mod) {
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
                    mod->autoTriggerPending = false;
                    doAuto = true;
                }
            }
            if (doSync && promptField) {
                promptField->setText(syncTxt);
            }
            if (doAuto) {
                mod->triggerGenerate();
            }
        }
        ModuleWidget::step();
    }

    void appendContextMenu(Menu* menu) override {
        auto* mod = dynamic_cast<DeepSynthConductor*>(this->module);
        if (!mod) return;
        menu->addChild(new MenuSeparator);
        menu->addChild(createMenuItem("Generate Arrangement from Prompt", "", [=]() {
            mod->triggerGenerate();
        }));
        menu->addChild(createSubmenuItem("External Clock PPQN", "", [=](Menu* sub) {
            const struct { int div; const char* label; } opts[] = {
                {1, "4 PPQN (16th, /1)"},
                {2, "8 PPQN (/2)"},
                {3, "12 PPQN (/3)"},
                {6, "24 PPQN (MIDI Clock, /6)"},
            };
            int cur = mod->engine.extClkDiv();
            for (const auto& o : opts) {
                sub->addChild(createCheckMenuItem(
                    o.label, "",
                    [=]() { return cur == o.div; },
                    [=]() { mod->engine.setExtClkDiv(o.div); }));
            }
        }));
        deepsynth::ui_helpers::appendDeepSynthAccountMenu(menu);
    }

    void draw(const DrawArgs& args) override {
        namespace ui = deepsynth::ui_helpers;
        namespace pal = deepsynth::ui_helpers::pal;
        ModuleWidget::draw(args);
        ui::drawPanelHeader(args, box.size.x, box.size.y, "DEEPSYNTH CONDUCTOR", "16-LANE SONG DIRECTOR", pal::cyan());

        const float ly = mm2px(66.2f);
        bool running = true;
        if (module) running = module->params[DeepSynthConductor::RUN_PARAM].getValue() > 0.5f;
        ui::drawSmallLabel(args, mm2px(10.f), ly, "RUN", running ? pal::cyan() : pal::inkLow(), 6.8f);
        ui::drawSmallLabel(args, mm2px(20.5f), ly, "RST", pal::inkMid(), 6.8f);
        const char* knobNames[3] = {"SPD", "SWG", "NRG"};
        for (int i = 0; i < 3; ++i) ui::drawSmallLabel(args, mm2px(kKnobX[i]), ly, knobNames[i], pal::inkHi(), 6.8f);
        ui::drawJackLabel(args, mm2px(76.f), ly, "CLK IN");
        ui::drawJackLabel(args, mm2px(90.f), ly, "RST IN");

        // Band headers (tinted pills live in the SVG; text here).
        const struct {
            const char* l1;
            const char* l2;
            NVGcolor c;
        } bands[4] = {
            {"CLOCK", "MACRO", pal::cyan()},
            {"DRUMS", nullptr, pal::rose()},
            {"BASS", nullptr, pal::emerald()},
            {"LEAD", "PAD", pal::violet()},
        };
        for (int b = 0; b < 4; ++b) {
            const float cx = mm2px(11.5f);
            const float cy = mm2px(kBandY[b] + 0.4f);
            if (bands[b].l2) {
                ui::drawSmallLabel(args, cx, cy - 4.6f, bands[b].l1, bands[b].c, 6.2f);
                ui::drawSmallLabel(args, cx, cy + 4.6f, bands[b].l2, bands[b].c, 6.2f);
            } else {
                ui::drawSmallLabel(args, cx, cy, bands[b].l1, bands[b].c, 6.2f);
            }
        }
        for (int i = 0; i < 16; ++i) {
            const Slot& s = kSlots[i];
            ui::drawJackLabel(args, mm2px(kColX[s.col]), mm2px(kBandY[s.band] + 5.4f), s.label, true, bands[s.band].c);
        }
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        ModuleWidget::drawLayer(args, layer);
        if (layer == 1) {
            const NVGcolor c = deepsynth::ui_helpers::pal::cyan();
            deepsynth::ui_helpers::drawKnobArc(args, knobs[0], c, true);  // SPD: 0.5..1.5, centre = 1x
            deepsynth::ui_helpers::drawKnobArc(args, knobs[1], c, false); // SWG
            deepsynth::ui_helpers::drawKnobArc(args, knobs[2], c, true);  // NRG: -0.5..+0.5
        }
    }
};

Model* modelDeepSynthConductor = createModel<DeepSynthConductor, DeepSynthConductorWidget>("DeepSynthConductor");
