#include "../plugin.hpp"
#include "../core/account_session.hpp"
#include "../core/http_client.hpp"
#include "../core/installed_catalog.hpp"
#include "../core/pbir_to_vcv.hpp"
#include "ui_common.hpp"

#include <jansson.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

const char* kBuilderRoles[] = {
    "acid_bass", "kick", "closed_hat", "bass", "lead", "pad_texture", "synth_stab", "clap_snare"
};
constexpr int kNumBuilderRoles = sizeof(kBuilderRoles) / sizeof(kBuilderRoles[0]);

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

bool matchPortName(const std::string& portInfoName, const std::string& pbirPortName) {
    std::string p = toLowerAscii(portInfoName);
    std::string q = toLowerAscii(pbirPortName);
    if (p.empty() || q.empty()) return false;
    if (p.find(q) != std::string::npos) return true;
    if (q == "saw") return p.find("saw") != std::string::npos;
    if (q == "sine") return p.find("sin") != std::string::npos;
    if (q == "triangle") return p.find("tri") != std::string::npos;
    if (q == "square") return p.find("sqr") != std::string::npos || p.find("square") != std::string::npos || p.find("pulse") != std::string::npos;
    if (q == "lpf") return p.find("lp") != std::string::npos || p == "out";
    if (q == "hpf") return p.find("hp") != std::string::npos;
    if (q == "v_oct") return p.find("v/oct") != std::string::npos || p.find("pitch") != std::string::npos || p.find("voct") != std::string::npos;
    if (q == "freq_cv") return p.find("freq") != std::string::npos || p.find("cut") != std::string::npos || p.find("timbre") != std::string::npos;
    if (q == "res_cv") return p.find("res") != std::string::npos || p == "q";
    if (q == "drive_cv") return p.find("drive") != std::string::npos || p.find("gain") != std::string::npos || p.find("fold") != std::string::npos;
    if (q == "gate") return p.find("gate") != std::string::npos || p.find("trig") != std::string::npos;
    if (q == "trig") return p.find("trig") != std::string::npos || p.find("gate") != std::string::npos;
    if (q == "clock") return p.find("clock") != std::string::npos || p.find("clk") != std::string::npos || p.find("sqr") != std::string::npos;
    if (q == "reset") return p.find("reset") != std::string::npos || p.find("rst") != std::string::npos;
    if (q == "row1" || q == "row2" || q == "row3" || q == "cv") return p.find("cv") != std::string::npos || p.find("row") != std::string::npos || p.find("out") != std::string::npos;
    if (q == "fm") return p.find("fm") != std::string::npos || p.find("mod") != std::string::npos;
    if (q == "pw_cv" || q == "pwm") return p.find("pw") != std::string::npos;
    if (q == "env") return p.find("env") != std::string::npos || p == "out";
    if (q == "wet") return p.find("wet") != std::string::npos || p == "out" || p.find("mix") != std::string::npos;
    if (q == "time_cv") return p.find("time") != std::string::npos || p.find("delay") != std::string::npos;
    if (q == "feedback_cv") return p.find("fdbk") != std::string::npos || p.find("feedback") != std::string::npos;
    if (q == "tone_cv") return p.find("tone") != std::string::npos || p.find("color") != std::string::npos;
    if (q == "mix_cv") return p.find("mix") != std::string::npos;
    if (q == "ch1") return p == "in 1" || p == "ch 1" || p == "1" || p.find("in1") != std::string::npos;
    if (q == "ch2") return p == "in 2" || p == "ch 2" || p == "2" || p.find("in2") != std::string::npos;
    if (q == "ch3") return p == "in 3" || p == "ch 3" || p == "3" || p.find("in3") != std::string::npos;
    if (q == "ch4") return p == "in 4" || p == "ch 4" || p == "4" || p.find("in4") != std::string::npos;
    if (q == "in" || q == "L" || q == "R") return p == "in" || p.find("audio") != std::string::npos || p.find("in 1") != std::string::npos || p.find("left") != std::string::npos || p.find("right") != std::string::npos;
    if (q == "lin1" || q == "exp1" || q == "lin2" || q == "exp2") return p.find("cv") != std::string::npos || p.find("level") != std::string::npos;
    return false;
}

struct PendingKnobTarget {
    int64_t moduleId = -1;
    int moduleOrder = 0;
    int paramId = 0;
    float startValue = 0.0f;
    float targetValue = 0.0f;
    bool snap = false;
};

void collectSemanticParamTargets(engine::Module* mod,
                                 int moduleOrder,
                                 const std::map<std::string, float>& sem,
                                 std::vector<PendingKnobTarget>& out) {
    if (!mod || sem.empty()) return;
    auto findSem = [&](std::initializer_list<const char*> keys, float* outVal) -> bool {
        for (const char* k : keys) {
            auto it = sem.find(k);
            if (it != sem.end()) {
                *outVal = std::clamp(it->second, 0.0f, 1.0f);
                return true;
            }
        }
        return false;
    };

    for (size_t pid = 0; pid < mod->paramQuantities.size(); ++pid) {
        ParamQuantity* pq = mod->paramQuantities[pid];
        if (!pq || !pq->isBounded()) continue;
        std::string pname = toLowerAscii(pq->name);
        float norm = -1.f;

        if (pname.find("cut") != std::string::npos || pname == "frequency" || pname == "freq") {
            float v = 0.5f;
            if (findSem({"freq", "cutoff"}, &v)) norm = v;
        } else if (pname.find("res") != std::string::npos || pname == "q") {
            float v = 0.2f;
            if (findSem({"res"}, &v)) norm = v;
        } else if (pname.find("attack") != std::string::npos) {
            float v = 0.05f;
            if (findSem({"attack"}, &v)) norm = v;
        } else if (pname.find("decay") != std::string::npos) {
            float v = 0.35f;
            if (findSem({"decay"}, &v)) norm = v;
        } else if (pname.find("sustain") != std::string::npos) {
            float v = 0.4f;
            if (findSem({"sustain"}, &v)) norm = v;
        } else if (pname.find("release") != std::string::npos) {
            float v = 0.15f;
            if (findSem({"release"}, &v)) norm = v;
        } else if (pname.find("drive") != std::string::npos || pname.find("satur") != std::string::npos) {
            float v = 0.3f;
            if (findSem({"drive"}, &v)) norm = v;
        } else if (pname.find("fdbk") != std::string::npos || pname.find("feedback") != std::string::npos) {
            float v = 0.4f;
            if (findSem({"feedback"}, &v)) norm = v;
        } else if (pname.find("time") != std::string::npos || pname.find("delay") != std::string::npos) {
            float v = 0.4f;
            if (findSem({"time"}, &v)) norm = v;
        } else if (pname.find("mix") != std::string::npos || pname.find("wet") != std::string::npos) {
            float v = 0.35f;
            if (findSem({"mix"}, &v)) norm = v;
        } else if (pname.find("level") != std::string::npos) {
            float v = 0.85f;
            if (findSem({"level1", "master", "level"}, &v)) norm = v;
        } else if (pname.find("tone") != std::string::npos || pname.find("damp") != std::string::npos) {
            float v = 0.5f;
            if (findSem({"tone", "damping"}, &v)) norm = v;
        }

        if (norm >= 0.0f) {
            float scaled = pq->minValue + norm * (pq->maxValue - pq->minValue);
            out.push_back({mod->id, moduleOrder, static_cast<int>(pid), pq->getValue(), scaled, pq->snapEnabled});
        }
    }
}

void collectStandardParamTargets(engine::Module* mod,
                                 int moduleOrder,
                                 const std::string& modelSlug,
                                 const std::vector<deepsynth::VcvParamSpec>& params,
                                 std::vector<PendingKnobTarget>& out) {
    if (!mod) return;
    for (const auto& p : params) {
        if (p.paramId < 0 || static_cast<size_t>(p.paramId) >= mod->paramQuantities.size()) continue;
        ParamQuantity* pq = mod->paramQuantities[p.paramId];
        if (!pq) continue;
        float clamped = p.value;
        if (pq->isBounded()) {
            clamped = std::clamp(p.value, pq->minValue, pq->maxValue);
        }
        bool snap = pq->snapEnabled;
        if (modelSlug == "SEQ3" && (p.paramId == 1 || p.paramId == 3 || p.paramId >= 28)) snap = true;
        if (modelSlug == "VCO" && p.paramId == 1) snap = true;
        if (modelSlug == "LFO" && p.paramId == 0) snap = true;
        out.push_back({mod->id, moduleOrder, p.paramId, pq->getValue(), clamped, snap});
    }
}

void applySemanticParamsToThirdPartyModule(engine::Module* mod, const std::map<std::string, float>& sem) {
    std::vector<PendingKnobTarget> targets;
    collectSemanticParamTargets(mod, 0, sem, targets);
    if (!mod) return;
    for (const auto& t : targets) {
        if (t.paramId >= 0 && static_cast<size_t>(t.paramId) < mod->paramQuantities.size()) {
            if (ParamQuantity* pq = mod->paramQuantities[t.paramId]) {
                pq->setValue(t.targetValue);
            }
        }
    }
}

PortWidget* resolveOutputPort(ModuleWidget* mw, const deepsynth::VcvCableEdge& edge) {
    if (!mw) return nullptr;
    engine::Module* m = mw->getModule();
    bool isStd = (mw->getModel() && mw->getModel()->plugin &&
                  (mw->getModel()->plugin->slug == "Fundamental" || mw->getModel()->plugin->slug == "Core"));
    if (!isStd && m && !edge.fromPortName.empty()) {
        for (size_t i = 0; i < m->outputInfos.size(); ++i) {
            if (m->outputInfos[i] && matchPortName(m->outputInfos[i]->name, edge.fromPortName)) {
                if (PortWidget* pw = mw->getOutput(static_cast<int>(i))) return pw;
            }
        }
        if (PortWidget* pw = mw->getOutput(0)) return pw;
    }
    return mw->getOutput(edge.fromPortId);
}

PortWidget* resolveInputPort(ModuleWidget* mw, const deepsynth::VcvCableEdge& edge) {
    if (!mw) return nullptr;
    engine::Module* m = mw->getModule();
    bool isStd = (mw->getModel() && mw->getModel()->plugin &&
                  (mw->getModel()->plugin->slug == "Fundamental" || mw->getModel()->plugin->slug == "Core"));
    if (!isStd && m && !edge.toPortName.empty()) {
        for (size_t i = 0; i < m->inputInfos.size(); ++i) {
            if (m->inputInfos[i] && matchPortName(m->inputInfos[i]->name, edge.toPortName)) {
                if (PortWidget* pw = mw->getInput(static_cast<int>(i))) return pw;
            }
        }
        if (PortWidget* pw = mw->getInput(0)) return pw;
    }
    return mw->getInput(edge.toPortId);
}

} // namespace

struct DeepSynthRackBuilder : Module {
    enum ParamId {
        PARAMS_LEN
    };
    enum InputId {
        INPUTS_LEN
    };
    enum OutputId {
        OUTPUTS_LEN
    };
    enum LightId {
        BUSY_LIGHT,
        READY_LIGHT,
        LIGHTS_LEN
    };

    deepsynth::DeepSynthApiClient api;

    mutable std::mutex stateMutex;
    std::string promptText = "acid 303 bassline";
    int roleIndex = 0;
    int paletteIndex = 2; // 0=Fundamental, 1=Studio Pro, 2=My Modules (installed plugins)
    std::string brandFilter;
    uint32_t buildSeed = 1;
    deepsynth::InstalledCatalog installedCatalog;
    bool catalogScanned = false;
    std::string statusLine = "READY (BUILD ON RACK)";
    std::string detailLine = "Select Role + Build With Installed Modules";
    deepsynth::VcvBuildPlan pendingPlan;
    bool hasPendingPlan = false;
    deepsynth::VcvBuildPlan lastPlan;
    std::vector<int64_t> lastCreatedModuleIds;
    std::vector<int64_t> lastCreatedCableIds;
    bool clearLastRequested = false;
    bool exportRequested = false;
    bool promptDirtyFromJson = false;
    bool autoTriggerPending = false;
    int autoTriggerDelayFrames = 90;

    std::string snapshotPath;
    double snapshotDelaySec = 3.0;
    bool autoCloseAfterSnapshot = false;
    bool snapshotPending = false;
    int snapshotStage = 0;
    int snapshotFrames = 0;
    std::chrono::steady_clock::time_point snapshotStartTime;

    std::atomic<bool> apiBusy{false};
    std::atomic<bool> animActive{false};
    std::atomic<bool> apiCancel{false};
    // Mirror of lastPlan.ok for process(): lastPlan itself is guarded by stateMutex.
    std::atomic<bool> lastPlanOk{false};
    std::thread apiThread;

    // Choreographed live-patching settings & OLED live-build progress mirrors.
    bool animatedBuild = true;
    int oledVisibleModules = -1;
    int oledVisibleCables = -1;
    float oledDialProgress = -1.f;

    // Opt-in batch capture / choreography options (parsed in dataFromJson, not persisted).
    bool typePromptFromEmpty = false;
    bool autoZoomDuringBuild = false;
    double moduleIntervalSec = 0.24;
    double cableIntervalSec = 0.18;
    double knobSweepSec = 1.35;
    std::string captureFramesDir;
    double captureFps = 15.0;
    double captureHoldSec = 2.6;
    bool autoCloseAfterCapture = false;

    DeepSynthRackBuilder() {
        config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, LIGHTS_LEN);
    }

    ~DeepSynthRackBuilder() override {
        apiCancel.store(true, std::memory_order_release);
        if (apiThread.joinable()) apiThread.join();
    }

    void refreshCatalogOnUiThread() {
        auto cat = deepsynth::InstalledCatalog::scanFromRackPlugins();
        std::lock_guard<std::mutex> lk(stateMutex);
        installedCatalog = std::move(cat);
        catalogScanned = true;
    }

    void triggerBuild(bool fromTypingAnim = false) {
        if (apiBusy.load() || (!fromTypingAnim && animActive.load())) return;
        if (apiThread.joinable()) apiThread.join();

        if (!fromTypingAnim && api.isCustomerGateway()) {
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
                    statusLine = code.empty() ? "SIGN IN REQUIRED" : ("CODE " + code);
                    detailLine = code.empty()
                                     ? "Sign in at deepsynth.ai (50 free/day)"
                                     : ("Code " + code + " copied · Paste at deepsynth.ai");
                    return;
                }
            }
        }

        if (!catalogScanned && APP) {
            refreshCatalogOnUiThread();
        }

        std::string prompt;
        std::string role;
        int palIdx = 2;
        std::string filterCopy;
        uint32_t seedCopy = 1;
        deepsynth::InstalledCatalog catalogCopy;
        {
            std::lock_guard<std::mutex> lk(stateMutex);
            prompt = promptText;
            role = kBuilderRoles[std::clamp(roleIndex, 0, kNumBuilderRoles - 1)];
            palIdx = paletteIndex;
            filterCopy = brandFilter;
            seedCopy = buildSeed;
            catalogCopy = installedCatalog;
            statusLine = "FETCHING ROLE PATCH...";
        }
        apiCancel.store(false, std::memory_order_release);
        apiBusy.store(true);
        apiThread = std::thread([this, prompt, role, palIdx, filterCopy, seedCopy, catalogCopy]() {
            auto res = api.generateRole(prompt, role, "lite", &apiCancel);
            if (!res.ok) {
                std::lock_guard<std::mutex> lk(stateMutex);
                if (res.status == 401) {
                    statusLine = "SIGN IN REQUIRED";
                } else if (res.status == 402) {
                    statusLine = "DAILY LIMIT 0/50";
                } else {
                    statusLine = "API ERR";
                }
                detailLine = res.error;
                apiBusy.store(false);
                return;
            }
            json_error_t err;
            json_t* root = json_loads(res.body.c_str(), 0, &err);
            if (!root) {
                std::lock_guard<std::mutex> lk(stateMutex);
                statusLine = "BAD JSON";
                apiBusy.store(false);
                return;
            }
            json_t* rawDsl = json_object_get(root, "raw_dsl");
            std::string pbir = (rawDsl && json_is_string(rawDsl)) ? json_string_value(rawDsl) : "";
            std::string patchJson;
            if (json_t* patchObj = json_object_get(root, "patch"); json_is_object(patchObj)) {
                char* dumped = json_dumps(patchObj, JSON_COMPACT);
                if (dumped) {
                    patchJson = dumped;
                    std::free(dumped);
                }
            }
            json_decref(root);

            auto pal = deepsynth::VcvPalette::FUNDAMENTAL;
            if (palIdx == 1) pal = deepsynth::VcvPalette::STUDIO_PRO;
            else if (palIdx == 2) pal = deepsynth::VcvPalette::MY_MODULES;

            const deepsynth::InstalledCatalog* catPtr = (pal == deepsynth::VcvPalette::MY_MODULES && catalogCopy.moduleCount() > 0)
                                                            ? &catalogCopy
                                                            : nullptr;
            deepsynth::VcvBuildPlan plan = !pbir.empty()
                                               ? deepsynth::PbirToVcvTranslator::translatePbir01(pbir, pal, catPtr, filterCopy, seedCopy)
                                               : deepsynth::PbirToVcvTranslator::translatePatchJson(patchJson, pal, catPtr, filterCopy, seedCopy);
            std::lock_guard<std::mutex> lk(stateMutex);
            if (!plan.ok) {
                statusLine = "TRANSLATE ERR: " + plan.error;
            } else {
                pendingPlan = plan;
                lastPlan = plan;
                lastPlanOk.store(true, std::memory_order_release);
                hasPendingPlan = true;
                statusLine = "BUILDING " + std::to_string(plan.modules.size()) + "M / " +
                             std::to_string(plan.cables.size()) + "C";
            }
            apiBusy.store(false);
        });
    }

    void process(const ProcessArgs&) override {
        lights[BUSY_LIGHT].setBrightness((apiBusy.load() || animActive.load()) ? 1.f : 0.f);
        lights[READY_LIGHT].setBrightness(lastPlanOk.load(std::memory_order_acquire) ? 1.f : 0.1f);
    }

    json_t* dataToJson() override {
        json_t* root = json_object();
        std::lock_guard<std::mutex> lk(stateMutex);
        json_object_set_new(root, "prompt", json_string(promptText.c_str()));
        json_object_set_new(root, "roleIndex", json_integer(roleIndex));
        json_object_set_new(root, "paletteIndex", json_integer(paletteIndex));
        json_object_set_new(root, "brandFilter", json_string(brandFilter.c_str()));
        json_object_set_new(root, "buildSeed", json_integer(static_cast<json_int_t>(buildSeed)));
        json_object_set_new(root, "animatedBuild", json_boolean(animatedBuild));
        return root;
    }

    void dataFromJson(json_t* root) override {
        std::lock_guard<std::mutex> lk(stateMutex);
        if (json_t* p = json_object_get(root, "prompt"); p && json_is_string(p)) {
            promptText = json_string_value(p);
            promptDirtyFromJson = true;
        }
        if (json_t* ri = json_object_get(root, "roleIndex"); ri && json_is_integer(ri)) {
            roleIndex = std::clamp(static_cast<int>(json_integer_value(ri)), 0, kNumBuilderRoles - 1);
        }
        if (json_t* pi = json_object_get(root, "paletteIndex"); pi && json_is_integer(pi)) {
            paletteIndex = std::clamp(static_cast<int>(json_integer_value(pi)), 0, 2);
        }
        if (json_t* bf = json_object_get(root, "brandFilter"); bf && json_is_string(bf)) {
            brandFilter = json_string_value(bf);
        }
        if (json_t* bs = json_object_get(root, "buildSeed"); bs && json_is_integer(bs)) {
            buildSeed = static_cast<uint32_t>(json_integer_value(bs));
        }
        if (json_t* ab = json_object_get(root, "animatedBuild"); ab && json_is_boolean(ab)) {
            animatedBuild = json_is_true(ab);
        }
        if (json_t* tp = json_object_get(root, "typePromptFromEmpty"); tp && json_is_boolean(tp)) {
            typePromptFromEmpty = json_is_true(tp);
        }
        if (json_t* az = json_object_get(root, "autoZoomDuringBuild"); az && json_is_boolean(az)) {
            autoZoomDuringBuild = json_is_true(az);
        }
        if (json_t* mi = json_object_get(root, "moduleIntervalSec"); mi && json_is_number(mi)) {
            moduleIntervalSec = std::clamp(json_number_value(mi), 0.05, 2.0);
        }
        if (json_t* ci = json_object_get(root, "cableIntervalSec"); ci && json_is_number(ci)) {
            cableIntervalSec = std::clamp(json_number_value(ci), 0.04, 2.0);
        }
        if (json_t* ks = json_object_get(root, "knobSweepSec"); ks && json_is_number(ks)) {
            knobSweepSec = std::clamp(json_number_value(ks), 0.2, 5.0);
        }
        if (json_t* cfd = json_object_get(root, "captureFramesDir"); cfd && json_is_string(cfd)) {
            const char* s = json_string_value(cfd);
            captureFramesDir = s ? s : "";
        }
        if (json_t* cf = json_object_get(root, "captureFps"); cf && json_is_number(cf)) {
            captureFps = std::clamp(json_number_value(cf), 5.0, 30.0);
        }
        if (json_t* ch = json_object_get(root, "captureHoldSec"); ch && json_is_number(ch)) {
            captureHoldSec = std::clamp(json_number_value(ch), 0.5, 15.0);
        }
        if (json_t* acf = json_object_get(root, "autoCloseAfterCapture"); acf && json_is_boolean(acf)) {
            autoCloseAfterCapture = json_is_true(acf);
        }
        if (json_t* at = json_object_get(root, "autoTrigger"); at && json_is_true(at)) {
            autoTriggerPending = true;
            autoTriggerDelayFrames = typePromptFromEmpty ? 12 : 90;
        }
        if (json_t* sd = json_object_get(root, "snapshotDelaySec"); sd && json_is_number(sd)) {
            snapshotDelaySec = std::clamp(json_number_value(sd), 0.5, 60.0);
        }
        if (json_t* ac = json_object_get(root, "autoCloseAfterSnapshot"); ac && json_is_boolean(ac)) {
            autoCloseAfterSnapshot = json_is_true(ac);
        }
        if (json_t* sp = json_object_get(root, "snapshotPath"); sp && json_is_string(sp)) {
            const char* s = json_string_value(sp);
            if (s && s[0] != '\0') {
                snapshotPath = s;
                snapshotPending = true;
                snapshotStage = 0;
                snapshotFrames = 0;
                snapshotStartTime = std::chrono::steady_clock::now();
            }
        }
    }
};

struct DeepSynthRackBuilderWidget : ModuleWidget {
    deepsynth::ui_helpers::PromptTextField* promptField = nullptr;

    explicit DeepSynthRackBuilderWidget(DeepSynthRackBuilder* module) {
        setModule(module);
        setPanel(createPanel(asset::plugin(pluginInstance, "res/DeepSynthRackBuilder.svg")));

        addChild(createWidget<ScrewSilver>(Vec(RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewSilver>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
        addChild(createWidget<ScrewSilver>(Vec(RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));
        addChild(createWidget<ScrewSilver>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));

        promptField = createWidget<deepsynth::ui_helpers::PromptTextField>(mm2px(Vec(4.f, 15.f)));
        promptField->box.size = mm2px(Vec(73.28f, 11.f));
        promptField->placeholder = "acid 303 bassline";
        if (module) {
            std::lock_guard<std::mutex> lk(module->stateMutex);
            promptField->setText(module->promptText);
        } else {
            promptField->setText("acid 303 bassline");
        }
        promptField->onTextChanged = [module](const std::string& txt) {
            if (!module) return;
            std::lock_guard<std::mutex> lk(module->stateMutex);
            module->promptText = txt;
        };
        promptField->onEnterPressed = [module]() {
            if (module) module->triggerBuild();
        };
        addChild(promptField);
        promptField->accent = deepsynth::ui_helpers::pal::violet();

        auto* roleBtn = createWidget<deepsynth::ui_helpers::ActionChipButton>(mm2px(Vec(4.f, 28.f)));
        roleBtn->box.size = mm2px(Vec(34.f, 7.f));
        roleBtn->caption = "ROLE";
        roleBtn->leftAlign = true;
        roleBtn->accent = deepsynth::ui_helpers::pal::violet();
        roleBtn->labelFn = [module]() -> std::string {
            if (!module) return "acid_bass";
            std::lock_guard<std::mutex> lk(module->stateMutex);
            return kBuilderRoles[std::clamp(module->roleIndex, 0, kNumBuilderRoles - 1)];
        };
        roleBtn->onClick = [module]() {
            if (!module) return;
            std::lock_guard<std::mutex> lk(module->stateMutex);
            module->roleIndex = (module->roleIndex + 1) % kNumBuilderRoles;
        };
        addChild(roleBtn);

        auto* buildBtn = createWidget<deepsynth::ui_helpers::ActionChipButton>(mm2px(Vec(40.f, 28.f)));
        buildBtn->box.size = mm2px(Vec(37.28f, 7.f));
        buildBtn->accent = deepsynth::ui_helpers::pal::violet();
        buildBtn->activeFn = [module]() { return module && (module->apiBusy.load() || module->animActive.load()); };
        buildBtn->pulseActive = true;
        buildBtn->labelFn = []() { return "BUILD ON RACK"; };
        buildBtn->onClick = [module]() {
            if (module) module->triggerBuild();
        };
        addChild(buildBtn);

        // OLED Status Display
        auto* oled = createWidget<deepsynth::ui_helpers::OledPanel>(mm2px(Vec(4.f, 37.f)));
        oled->box.size = mm2px(Vec(73.28f, 55.f));
        oled->drawFn = [module](const DrawArgs& args, const Vec& sz) {
            drawOled(args.vg, sz, module);
        };
        addChild(oled);

        // Palette toggle + Account / 50-Daily-Credit badge split row.
        auto* palBtn = createWidget<deepsynth::ui_helpers::ActionChipButton>(mm2px(Vec(4.f, 96.6f)));
        palBtn->box.size = mm2px(Vec(42.f, 7.f));
        palBtn->accent = deepsynth::ui_helpers::pal::violet();
        palBtn->caption = "MODS";
        palBtn->leftAlign = true;
        palBtn->dotColorFn = [module]() -> NVGcolor {
            int p = 2;
            if (module) {
                std::lock_guard<std::mutex> lk(module->stateMutex);
                p = module->paletteIndex;
            }
            if (p == 2) return deepsynth::ui_helpers::pal::emerald();
            if (p == 1) return deepsynth::ui_helpers::pal::violet();
            return deepsynth::ui_helpers::pal::inkMid();
        };
        palBtn->labelFn = [module]() -> std::string {
            if (!module) return "MY MODULES";
            std::lock_guard<std::mutex> lk(module->stateMutex);
            if (module->paletteIndex == 2) return "MY MODULES";
            if (module->paletteIndex == 1) return "STUDIO PRO";
            return "FUNDAMENTAL";
        };
        palBtn->onClick = [module]() {
            if (!module) return;
            module->refreshCatalogOnUiThread();
            std::lock_guard<std::mutex> lk(module->stateMutex);
            module->paletteIndex = (module->paletteIndex + 1) % 3;
            const std::string upStatus = deepsynth::ui_helpers::upper(module->statusLine);
            const bool keepNotice = (upStatus.rfind("SIGN IN", 0) == 0 ||
                                     upStatus.rfind("CODE", 0) == 0 ||
                                     upStatus.rfind("DAILY LIMIT", 0) == 0 ||
                                     upStatus.rfind("API ERR", 0) == 0 ||
                                     upStatus.rfind("TRANSLATE ERR", 0) == 0);
            if (!keepNotice) {
                if (module->paletteIndex == 2) {
                    module->detailLine = "My Modules (" + std::to_string(module->installedCatalog.pluginCount()) + " plugins)";
                } else if (module->paletteIndex == 1) {
                    module->detailLine = "PBIR -> Bogaudio + Mutable";
                } else {
                    module->detailLine = "PBIR -> VCV Fundamental";
                }
            }
        };
        addChild(palBtn);

        auto* acctBtn = createWidget<deepsynth::ui_helpers::ActionChipButton>(mm2px(Vec(47.2f, 96.6f)));
        acctBtn->box.size = mm2px(Vec(30.08f, 7.f));
        acctBtn->accent = deepsynth::ui_helpers::pal::cyan();
        acctBtn->dotColorFn = []() -> NVGcolor {
            auto s = deepsynth::AccountSession::instance().snapshot();
            if (s.envOverrideActive || s.backend == deepsynth::ApiBackend::LOCAL) return deepsynth::ui_helpers::pal::inkMid();
            if (s.pendingApproval) return deepsynth::ui_helpers::pal::amber();
            if (s.signedIn) return s.dailyRemaining > 0 ? deepsynth::ui_helpers::pal::emerald() : deepsynth::ui_helpers::pal::red();
            return deepsynth::ui_helpers::pal::amber();
        };
        acctBtn->labelFn = []() -> std::string {
            return deepsynth::AccountSession::instance().hudBadgeText();
        };
        acctBtn->onClick = [module]() {
            auto& acct = deepsynth::AccountSession::instance();
            auto s = acct.snapshot();
            if (s.envOverrideActive || s.backend == deepsynth::ApiBackend::LOCAL) {
                if (module) {
                    std::lock_guard<std::mutex> lk(module->stateMutex);
                    module->statusLine = "LOCAL API MODE";
                    module->detailLine = s.effectiveBaseUrl;
                }
                return;
            }
            if (s.pendingApproval) {
                std::string err;
                bool ok = acct.pollSessionOnce(&err);
                if (!ok) {
                    deepsynth::ui_helpers::copyToClipboard(s.approvalCode);
                    std::string pendingUrl = acct.pendingSignInUrl();
                    if (!pendingUrl.empty()) {
                        rack::system::openBrowser(pendingUrl);
                    }
                }
                if (module) {
                    std::lock_guard<std::mutex> lk(module->stateMutex);
                    module->statusLine = ok ? "SIGNED IN (50/DAY)" : ("CODE " + s.approvalCode);
                    module->detailLine = ok
                                             ? "Ready to generate with 50/day credits"
                                             : ("Code " + s.approvalCode + " copied · Paste at deepsynth.ai");
                }
                return;
            }
            if (!s.signedIn) {
                deepsynth::ui_helpers::triggerBrowserSignIn();
                if (module) {
                    std::string code = acct.approvalCode();
                    std::lock_guard<std::mutex> lk(module->stateMutex);
                    module->statusLine = code.empty() ? "SIGN IN REQUIRED" : ("CODE " + code);
                    module->detailLine = code.empty()
                                             ? "Approve sign-in at deepsynth.ai"
                                             : ("Code " + code + " copied · Paste at deepsynth.ai");
                }
                return;
            }
            if (module) {
                std::lock_guard<std::mutex> lk(module->stateMutex);
                module->statusLine = "CREDITS " + std::to_string(s.dailyRemaining) + "/" + std::to_string(s.dailyLimit);
                module->detailLine = "Resets 00:00 UTC (Right-click for options)";
            }
        };
        addChild(acctBtn);

        auto* clearBtn = createWidget<deepsynth::ui_helpers::ActionChipButton>(mm2px(Vec(6.f, 108.2f)));
        clearBtn->box.size = mm2px(Vec(34.14f, 8.f));
        clearBtn->accent = deepsynth::ui_helpers::pal::red();
        clearBtn->labelFn = []() { return "CLEAR LAST"; };
        clearBtn->onClick = [module]() {
            if (!module) return;
            std::lock_guard<std::mutex> lk(module->stateMutex);
            module->clearLastRequested = true;
        };
        addChild(clearBtn);

        auto* expBtn = createWidget<deepsynth::ui_helpers::ActionChipButton>(mm2px(Vec(41.14f, 108.2f)));
        expBtn->box.size = mm2px(Vec(34.14f, 8.f));
        expBtn->accent = deepsynth::ui_helpers::pal::amber();
        expBtn->labelFn = []() { return "EXPORT .vcv"; };
        expBtn->onClick = [module]() {
            if (!module) return;
            std::lock_guard<std::mutex> lk(module->stateMutex);
            module->exportRequested = true;
        };
        addChild(expBtn);

        addChild(createLightCentered<SmallLight<GreenLight>>(mm2px(Vec(72.f, 9.6f)), module, DeepSynthRackBuilder::READY_LIGHT));
        addChild(createLightCentered<SmallLight<YellowLight>>(mm2px(Vec(76.f, 9.6f)), module, DeepSynthRackBuilder::BUSY_LIGHT));
    }

    struct DiagramNode {
        int col = 0;
        int row = 0;
        std::string slug;
    };
    struct DiagramEdge {
        int from = -1;
        int to = -1;
    };

    static NVGcolor nodeColor(const std::string& slugLower) {
        namespace pal = deepsynth::ui_helpers::pal;
        auto has = [&](const char* s) { return slugLower.find(s) != std::string::npos; };
        if (has("vco") || has("osc") || has("plaits") || has("braids") || has("noise")) return pal::emerald();
        if (has("vcf") || has("filt") || has("ripples") || has("svf")) return pal::cyan();
        if (has("vca")) return pal::amber();
        if (has("adsr") || has("env") || has("rampage")) return pal::violet();
        if (has("lfo")) return pal::rose();
        if (has("seq") || has("clock") || has("clk")) return nvgRGB(0xf9, 0x73, 0x16);
        if (has("delay") || has("verb") || has("clouds") || has("rings")) return nvgRGB(0x2d, 0xd4, 0xbf);
        return pal::inkMid();
    }

    static void drawOled(NVGcontext* vg, const Vec& sz, DeepSynthRackBuilder* module) {
        namespace ui = deepsynth::ui_helpers;
        namespace pal = deepsynth::ui_helpers::pal;

        const auto acctSnap = module ? deepsynth::AccountSession::instance().snapshot() : deepsynth::AccountSnapshot{};
        const bool hasPendingCode = acctSnap.pendingApproval && !acctSnap.approvalCode.empty();

        std::string st = "BUILT 6 MODS / 7 CABLES";
        std::string det = "My Modules -> Installed Rack Plugins";
        int nm = 6, nc = 7, notes = 0;
        int visMods = -1, visCables = -1;
        float dialProg = -1.f;
        int palIdx = 2;
        bool busy = false;
        std::vector<DiagramNode> nodes;
        std::vector<DiagramEdge> edges;
        if (module) {
            busy = module->apiBusy.load();
            std::lock_guard<std::mutex> lk(module->stateMutex);
            st = module->statusLine;
            det = module->detailLine;
            palIdx = module->paletteIndex;
            visMods = module->oledVisibleModules;
            visCables = module->oledVisibleCables;
            dialProg = module->oledDialProgress;
            nm = static_cast<int>(module->lastPlan.modules.size());
            nc = static_cast<int>(module->lastPlan.cables.size());
            notes = static_cast<int>(module->lastPlan.mappingNotes.size());
            nodes.reserve(module->lastPlan.modules.size());
            for (const auto& m : module->lastPlan.modules) {
                nodes.push_back({m.col, m.row, m.modelSlug.empty() ? m.refName : m.modelSlug});
            }
            edges.reserve(module->lastPlan.cables.size());
            for (const auto& c : module->lastPlan.cables) {
                edges.push_back({c.fromModuleIdx, c.toModuleIdx});
            }
        } else {
            nodes = {{0, 0, "LFO"}, {0, 1, "VCO"}, {1, 0, "ADSR"}, {1, 1, "VCF"}, {2, 1, "VCA"}, {3, 1, "AudioInterface2"}};
            edges = {{0, 3}, {1, 3}, {2, 4}, {3, 4}, {4, 5}, {0, 1}, {2, 3}};
        }
        const int drawnMods = (visMods >= 0) ? std::min(visMods, static_cast<int>(nodes.size())) : static_cast<int>(nodes.size());
        const int drawnCables = (visCables >= 0) ? std::min(visCables, static_cast<int>(edges.size())) : static_cast<int>(edges.size());
        const int displayMods = (visMods >= 0) ? visMods : nm;
        const int displayCables = (visCables >= 0) ? visCables : nc;

        // --- Row 1: status + palette -----------------------------------------
        const std::string up = ui::upper(st);
        const float wave = 0.45f + 0.55f * static_cast<float>(0.5 + 0.5 * std::sin(system::getTime() * 7.0));
        const char* label = "READY";
        NVGcolor col = pal::inkMid();
        float pulse = 1.f;
        const bool isSignInNotice = (hasPendingCode || up.rfind("SIGN IN", 0) == 0 || up.rfind("CODE", 0) == 0);
        const bool isDailyLimit = (up.rfind("DAILY LIMIT", 0) == 0);
        const bool isErrorState = (up.find("ERR") != std::string::npos || up.find("FAILED") != std::string::npos || up.rfind("BAD", 0) == 0);
        if (hasPendingCode) {
            label = "APPROVE";
            col = pal::amber();
            pulse = wave;
        } else if (isSignInNotice) {
            label = "SIGN IN";
            col = pal::amber();
            pulse = wave;
        } else if (isDailyLimit) {
            label = "0/50";
            col = pal::amber();
        } else if (isErrorState) {
            label = "ERR";
            col = pal::red();
        } else if (up.rfind("TYPING", 0) == 0) {
            label = "PROMPT";
            col = pal::cyan();
            pulse = wave;
        } else if (up.rfind("LOAD", 0) == 0) {
            label = "MODULES";
            col = pal::violet();
            pulse = wave;
        } else if (up.rfind("PATCHING", 0) == 0) {
            label = "CABLES";
            col = pal::cyan();
            pulse = wave;
        } else if (up.rfind("DIALING", 0) == 0) {
            label = "KNOBS";
            col = pal::emerald();
            pulse = wave;
        } else if (busy) {
            label = "FETCHING";
            col = pal::amber();
            pulse = wave;
        } else if (up.rfind("BUILDING", 0) == 0) {
            label = "BUILDING";
            col = pal::violet();
            pulse = wave;
        } else if (up.rfind("BUILT", 0) == 0) {
            label = "BUILT";
            col = pal::violet();
        } else if (up.rfind("SAVED", 0) == 0) {
            label = "SAVED";
            col = pal::emerald();
        } else if (up.rfind("CLEARED", 0) == 0) {
            label = "CLEARED";
        } else if (up.rfind("SIGNED", 0) == 0 || up.rfind("CREDITS", 0) == 0) {
            label = "ACCOUNT";
            col = pal::emerald();
        }
        ui::drawStatusPill(vg, 6.f, 5.f, label, col, pulse);
        const char* badgeTxt = (palIdx == 2) ? "MY MODULES" : (palIdx == 1 ? "STUDIO PRO" : "FUNDAMENTAL");
        NVGcolor badgeCol = (palIdx == 2) ? pal::emerald() : (palIdx == 1 ? pal::violet() : pal::inkMid());
        ui::drawBadge(vg, sz.x - 6.f, 5.f, badgeTxt, badgeCol, palIdx != 0, true);

        // --- Row 2: counters -------------------------------------------------
        const struct {
            const char* name;
            int v;
            NVGcolor c;
        } stats[3] = {
            {"MODS", displayMods, pal::inkHi()},
            {"CABLES", displayCables, pal::inkHi()},
            {"FALLBACKS", notes, notes > 0 ? pal::amber() : pal::inkHi()},
        };
        const float statW = (sz.x - 12.f) / 3.f;
        for (int i = 0; i < 3; ++i) {
            const float sx = 6.f + statW * i;
            if (i > 0) {
                nvgBeginPath(vg);
                nvgRect(vg, sx - 0.5f, 21.f, 0.7f, 21.f);
                nvgFillColor(vg, pal::oledRim());
                nvgFill(vg);
            }
            const float tx = sx + (i > 0 ? 5.f : 0.f);
            ui::setUiFont(vg);
            nvgFontSize(vg, 6.2f);
            nvgTextLetterSpacing(vg, 1.f);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
            nvgFillColor(vg, pal::inkLow());
            nvgText(vg, tx, 21.f, stats[i].name, nullptr);
            nvgTextLetterSpacing(vg, 0.f);
            ui::setMonoFont(vg);
            nvgFontSize(vg, 17.f);
            nvgFillColor(vg, stats[i].c);
            char num[16];
            std::snprintf(num, sizeof(num), "%02d", std::clamp(stats[i].v, 0, 99));
            nvgText(vg, tx, 27.f, num, nullptr);
        }

        // --- Row 3: schematic ------------------------------------------------
        const float ax = 6.f;
        const float ay = 48.f;
        const float aw = sz.x - 12.f;
        const float ah = sz.y - ay - 16.f;
        nvgBeginPath(vg);
        nvgRoundedRect(vg, ax, ay, aw, ah, 2.f);
        nvgFillColor(vg, nvgRGB(0x0a, 0x0d, 0x13));
        nvgFill(vg);
        // Dot grid.
        nvgBeginPath(vg);
        for (float gy = ay + 6.f; gy < ay + ah - 2.f; gy += 8.f) {
            for (float gx = ax + 6.f; gx < ax + aw - 2.f; gx += 8.f) {
                nvgRect(vg, gx, gy, 0.8f, 0.8f);
            }
        }
        nvgFillColor(vg, pal::oledGrid());
        nvgFill(vg);

        if (nodes.empty()) {
            ui::setUiFont(vg);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            if (hasPendingCode) {
                // Rendered exclusively by the pending approval code card below.
            } else if (isSignInNotice) {
                const float cy = ay + ah * 0.5f;
                nvgFontSize(vg, 8.2f);
                nvgTextLetterSpacing(vg, 0.9f);
                nvgFillColor(vg, pal::amber());
                nvgText(vg, ax + aw * 0.5f, cy - 13.f, "SIGN IN REQUIRED", nullptr);
                nvgTextLetterSpacing(vg, 0.3f);
                nvgFontSize(vg, 7.0f);
                nvgFillColor(vg, pal::inkHi());
                nvgText(vg, ax + aw * 0.5f, cy, "Click SIGN IN below (50 free/day)", nullptr);
                nvgFontSize(vg, 6.4f);
                nvgFillColor(vg, pal::inkMid());
                nvgText(vg, ax + aw * 0.5f, cy + 12.f, "Or Right-Click -> API Backend -> Local", nullptr);
            } else if (isDailyLimit || isErrorState) {
                const float cy = ay + ah * 0.5f;
                nvgFontSize(vg, 7.8f);
                nvgTextLetterSpacing(vg, 0.8f);
                nvgFillColor(vg, isDailyLimit ? pal::amber() : pal::red());
                nvgText(vg, ax + aw * 0.5f, cy - 7.f, isDailyLimit ? "DAILY LIMIT REACHED" : "BUILD ERROR", nullptr);
                nvgTextLetterSpacing(vg, 0.2f);
                nvgFontSize(vg, 6.8f);
                nvgFillColor(vg, pal::inkHi());
                std::string msg = ui::fitText(vg, det.empty() ? st : det, aw - 12.f);
                nvgText(vg, ax + aw * 0.5f, cy + 6.f, msg.c_str(), nullptr);
            } else {
                nvgFontSize(vg, 7.f);
                nvgTextLetterSpacing(vg, 0.8f);
                nvgFillColor(vg, pal::inkFaint());
                nvgText(vg, ax + aw * 0.5f, ay + ah * 0.5f, "NO PATCH YET  -  ENTER A PROMPT, THEN BUILD", nullptr);
            }
            nvgTextLetterSpacing(vg, 0.f);
        } else {
            // Grid from the translator's col/row; fall back to a 4-wide wrap.
            int maxCol = 0;
            int maxRow = 0;
            for (const auto& n : nodes) {
                maxCol = std::max(maxCol, n.col);
                maxRow = std::max(maxRow, n.row);
            }
            const bool useGrid = (maxCol > 0 || maxRow > 0) && maxCol < 12 && maxRow < 8;
            const int n = static_cast<int>(nodes.size());
            const int cols = useGrid ? maxCol + 1 : std::min(n, 4);
            const int rows = useGrid ? maxRow + 1 : (n + 3) / 4;
            const float cellW = aw / std::max(1, cols);
            const float cellH = ah / std::max(1, rows);
            const float nw = std::min(cellW - 6.f, 40.f);
            const float nh = std::min(cellH - 6.f, 14.f);
            std::vector<math::Vec> centers(nodes.size());
            std::vector<NVGcolor> colors(nodes.size());
            for (int i = 0; i < n; ++i) {
                const int c = useGrid ? nodes[i].col : i % 4;
                const int r = useGrid ? nodes[i].row : i / 4;
                centers[i] = math::Vec(ax + cellW * (c + 0.5f), ay + cellH * (r + 0.5f));
                std::string lower = nodes[i].slug;
                for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                colors[i] = nodeColor(lower);
            }
            // Traces (only up to drawnCables and connecting already-visible modules).
            for (int ei = 0; ei < drawnCables; ++ei) {
                const auto& e = edges[ei];
                if (e.from < 0 || e.to < 0 || e.from >= drawnMods || e.to >= drawnMods) continue;
                const math::Vec a = centers[e.from].plus(math::Vec(nw * 0.5f, 0.f));
                const math::Vec b = centers[e.to].minus(math::Vec(nw * 0.5f, 0.f));
                const float bend = std::max(10.f, std::fabs(b.x - a.x) * 0.5f);
                nvgBeginPath(vg);
                nvgMoveTo(vg, a.x, a.y);
                nvgBezierTo(vg, a.x + bend, a.y, b.x - bend, b.y, b.x, b.y);
                nvgStrokeWidth(vg, (visCables >= 0 && ei == drawnCables - 1) ? 1.8f : 1.1f);
                nvgStrokeColor(vg, pal::withAlpha(colors[e.from], (visCables >= 0 && ei == drawnCables - 1) ? 0.95f : 0.55f));
                nvgStroke(vg);
            }
            // Nodes (only up to drawnMods).
            ui::setUiFont(vg);
            nvgFontSize(vg, std::min(6.4f, nh * 0.55f));
            nvgTextLetterSpacing(vg, 0.5f);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            for (int i = 0; i < drawnMods; ++i) {
                const math::Vec c = centers[i];
                const bool highlight = (visMods >= 0 && i == drawnMods - 1);
                nvgBeginPath(vg);
                nvgRoundedRect(vg, c.x - nw * 0.5f, c.y - nh * 0.5f, nw, nh, 2.f);
                nvgFillColor(vg, pal::mix(pal::oledBg(), colors[i], highlight ? 0.34f : 0.16f));
                nvgFill(vg);
                nvgStrokeWidth(vg, highlight ? 1.5f : 0.9f);
                nvgStrokeColor(vg, pal::withAlpha(colors[i], highlight ? 1.0f : 0.8f));
                nvgStroke(vg);
                std::string name = ui::fitText(vg, ui::upper(nodes[i].slug), nw - 4.f);
                nvgFillColor(vg, colors[i]);
                nvgText(vg, c.x, c.y + 0.3f, name.c_str(), nullptr);
            }
            if (dialProg >= 0.f) {
                const float barW = aw - 12.f;
                const float barX = ax + 6.f;
                const float barY = ay + ah - 7.f;
                nvgBeginPath(vg);
                nvgRoundedRect(vg, barX, barY, barW, 3.2f, 1.5f);
                nvgFillColor(vg, nvgRGBA(0x1e, 0x29, 0x3b, 220));
                nvgFill(vg);
                nvgBeginPath(vg);
                nvgRoundedRect(vg, barX, barY, barW * std::clamp(dialProg, 0.f, 1.f), 3.2f, 1.5f);
                nvgFillColor(vg, pal::emerald());
                nvgFill(vg);
            }
            nvgTextLetterSpacing(vg, 0.f);
        }

        if (hasPendingCode) {
            if (!nodes.empty()) {
                nvgBeginPath(vg);
                nvgRoundedRect(vg, ax, ay, aw, ah, 2.f);
                nvgFillColor(vg, nvgRGBA(0x0a, 0x0d, 0x13, 232));
                nvgFill(vg);
            }
            const float cy = ay + ah * 0.5f;
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            ui::setUiFont(vg);
            nvgFontSize(vg, 6.8f);
            nvgTextLetterSpacing(vg, 0.8f);
            nvgFillColor(vg, pal::amber());
            nvgText(vg, ax + aw * 0.5f, cy - 17.f, "ENTER CODE AT DEEPSYNTH.AI", nullptr);
            ui::setMonoFont(vg);
            nvgFontSize(vg, 18.5f);
            nvgTextLetterSpacing(vg, 2.0f);
            nvgFillColor(vg, pal::inkHi());
            nvgText(vg, ax + aw * 0.5f, cy, acctSnap.approvalCode.c_str(), nullptr);
            nvgTextLetterSpacing(vg, 0.f);
            ui::setUiFont(vg);
            nvgFontSize(vg, 6.3f);
            nvgTextLetterSpacing(vg, 0.2f);
            nvgFillColor(vg, pal::emerald());
            nvgText(vg, ax + aw * 0.5f, cy + 16.f, "Copied to clipboard (Cmd+V)", nullptr);
            nvgTextLetterSpacing(vg, 0.f);
        }

        // --- Footer: detail line --------------------------------------------
        if (hasPendingCode && det.find(acctSnap.approvalCode) == std::string::npos) {
            det = "Code " + acctSnap.approvalCode + " copied · Paste at deepsynth.ai";
        }
        ui::setUiFont(vg);
        nvgFontSize(vg, 6.6f);
        nvgTextLetterSpacing(vg, 0.4f);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
        if (isSignInNotice || isDailyLimit) {
            nvgFillColor(vg, pal::amber());
        } else if (isErrorState) {
            nvgFillColor(vg, pal::red());
        } else {
            nvgFillColor(vg, pal::inkLow());
        }
        std::string detail = ui::fitText(vg, det, sz.x - 12.f);
        nvgText(vg, 6.f, sz.y - 8.f, detail.c_str(), nullptr);
        nvgTextLetterSpacing(vg, 0.f);
    }

    enum class AnimPhase {
        IDLE = 0,
        TYPING_PROMPT,
        WAITING_API,
        SPAWNING_MODULES,
        PATCHING_CABLES,
        DIALING_KNOBS,
        CAPTURE_HOLD
    };

    AnimPhase animPhase = AnimPhase::IDLE;
    deepsynth::VcvBuildPlan animPlan;
    std::vector<int64_t> animModuleIds;
    std::vector<PendingKnobTarget> animKnobTargets;
    size_t animDialedCount = 0;
    float rowCursorX[2] = {0.f, 0.f};
    history::ComplexAction* animBatch = nullptr;
    size_t animModIdx = 0;
    size_t animCableIdx = 0;
    size_t animPatchedCount = 0;
    double animElapsed = 0.0;
    double animNextTick = 0.0;
    std::string typingTargetText;
    size_t typingCharIdx = 0;
    bool typingHoldDone = false;
    std::chrono::steady_clock::time_point lastWallStep{};

    bool pendingSecondZoom = false;
    math::Rect pendingZoomBound{};
    bool startupZoomDone = false;
    int startupFrames = 0;

    bool captureActive = false;
    bool capturePhaseEven = false;
    bool captureRenderReady = false;
    int captureFrameIdx = 0;
    int captureWaitFrames = 0;
    int typingStartFrame = 1;
    int typingEndFrame = 1;
    int modulesStartFrame = 1;
    int cablesStartFrame = 1;
    int knobsStartFrame = 1;
    int holdStartFrame = 1;

    ~DeepSynthRackBuilderWidget() override {
        if (animBatch) {
            delete animBatch;
            animBatch = nullptr;
        }
    }

    static void dismissNonCoreScenePopups() {
        if (!APP || !APP->scene) return;
        for (widget::Widget* child : APP->scene->children) {
            if (!child) continue;
            if (child == APP->scene->rackScroll || child == APP->scene->menuBar || child == APP->scene->browser) {
                continue;
            }
            child->requestDelete();
        }
    }

    void requestZoomBound(const math::Rect& b) {
        if (!APP || !APP->scene || !APP->scene->rackScroll) return;
        APP->scene->rackScroll->zoomToBound(b);
        pendingSecondZoom = true;
        pendingZoomBound = b;
    }

    math::Rect computeBuiltBounds() const {
        math::Rect r = this->box;
        if (!APP || !APP->scene || !APP->scene->rack) return r.grow(Vec(36.f, 36.f));
        for (int64_t mid : animModuleIds) {
            if (mid < 0) continue;
            if (ModuleWidget* mw = APP->scene->rack->getModule(mid)) {
                r = r.expand(mw->box);
            }
        }
        return r.grow(Vec(36.f, 36.f));
    }

    static bool isKnobTargetSnapOnly(const PendingKnobTarget& t) {
        return t.snap;
    }

    void finalizeOrCancelAnim(DeepSynthRackBuilder* mod, bool snapFinalKnobs) {
        if (snapFinalKnobs && APP && APP->scene && APP->scene->rack) {
            for (const auto& t : animKnobTargets) {
                if (ModuleWidget* mw = APP->scene->rack->getModule(t.moduleId)) {
                    if (engine::Module* m = mw->getModule()) {
                        if (t.paramId >= 0 && static_cast<size_t>(t.paramId) < m->paramQuantities.size()) {
                            if (ParamQuantity* pq = m->paramQuantities[t.paramId]) {
                                pq->setValue(t.targetValue);
                            }
                        }
                    }
                }
            }
        }
        if (animBatch) {
            if (APP && APP->history && !animBatch->isEmpty()) {
                APP->history->push(animBatch);
            } else {
                delete animBatch;
            }
            animBatch = nullptr;
        }
        animModuleIds.clear();
        animKnobTargets.clear();
        animPhase = AnimPhase::IDLE;
        if (mod) {
            mod->animActive.store(false, std::memory_order_release);
            std::lock_guard<std::mutex> lk(mod->stateMutex);
            mod->oledVisibleModules = -1;
            mod->oledVisibleCables = -1;
            mod->oledDialProgress = -1.f;
        }
    }

    bool spawnSingleModule(DeepSynthRackBuilder* mod, size_t idx, bool deferKnobs) {
        if (!APP || !APP->scene || !APP->scene->rack || idx >= animPlan.modules.size()) return false;
        const auto& node = animPlan.modules[idx];
        plugin::Model* model = plugin::getModel(node.pluginSlug, node.modelSlug);
        if (!model && !node.fallbackModelSlug.empty()) {
            model = plugin::getModel(node.fallbackPluginSlug, node.fallbackModelSlug);
        }
        if (!model) return false;

        engine::Module* newMod = model->createModule();
        ModuleWidget* newMw = model->createModuleWidget(newMod);
        if (!newMw) {
            delete newMod;
            return false;
        }
        if (newMod && APP->engine) {
            APP->engine->addModule(newMod);
        }
        bool isStd = (model->plugin && (model->plugin->slug == "Fundamental" || model->plugin->slug == "Core"));
        if (isStd) {
            collectStandardParamTargets(newMod, static_cast<int>(idx), model->slug, node.params, animKnobTargets);
        } else {
            collectSemanticParamTargets(newMod, static_cast<int>(idx), node.semanticParams, animKnobTargets);
        }
        if (!deferKnobs) {
            for (const auto& t : animKnobTargets) {
                if (t.moduleOrder == static_cast<int>(idx) && newMod &&
                    t.paramId >= 0 && static_cast<size_t>(t.paramId) < newMod->paramQuantities.size()) {
                    if (ParamQuantity* pq = newMod->paramQuantities[t.paramId]) {
                        pq->setValue(t.targetValue);
                    }
                }
            }
        }
        math::Vec origin = box.pos.plus(Vec(box.size.x + RACK_GRID_WIDTH * 2, 0.f));
        const int r = (rowCursorX[0] <= rowCursorX[1]) ? 0 : 1;
        APP->scene->rack->addModule(newMw);
        APP->scene->rack->setModulePosNearest(newMw, origin.plus(Vec(rowCursorX[r], static_cast<float>(r) * RACK_GRID_HEIGHT)));
        rowCursorX[r] = std::max(rowCursorX[r] + newMw->box.size.x, (newMw->box.pos.x - origin.x) + newMw->box.size.x) + RACK_GRID_WIDTH;
        if (idx < animModuleIds.size() && newMod) {
            animModuleIds[idx] = newMod->id;
        }
        if (newMod) {
            mod->lastCreatedModuleIds.push_back(newMod->id);
        }
        if (animBatch) {
            auto* ma = new history::ModuleAdd;
            ma->setModule(newMw);
            animBatch->push(ma);
        }
        {
            std::lock_guard<std::mutex> lk(mod->stateMutex);
            mod->oledVisibleModules = static_cast<int>(idx + 1);
            mod->oledVisibleCables = 0;
            mod->statusLine = "LOAD MOD " + std::to_string(idx + 1) + "/" + std::to_string(animPlan.modules.size());
            mod->detailLine = (model->plugin ? model->plugin->slug : std::string("?")) + "::" + model->slug;
        }
        return true;
    }

    bool patchSingleCable(DeepSynthRackBuilder* mod, size_t idx) {
        if (!APP || !APP->scene || !APP->scene->rack || idx >= animPlan.cables.size()) return false;
        const auto& edge = animPlan.cables[idx];
        if (edge.fromModuleIdx < 0 || edge.toModuleIdx < 0) return false;
        if (static_cast<size_t>(edge.fromModuleIdx) >= animModuleIds.size() ||
            static_cast<size_t>(edge.toModuleIdx) >= animModuleIds.size()) return false;

        ModuleWidget* srcMw = APP->scene->rack->getModule(animModuleIds[edge.fromModuleIdx]);
        ModuleWidget* dstMw = APP->scene->rack->getModule(animModuleIds[edge.toModuleIdx]);
        if (!srcMw || !dstMw) return false;

        PortWidget* outPw = resolveOutputPort(srcMw, edge);
        PortWidget* inPw = resolveInputPort(dstMw, edge);
        if (!outPw || !inPw) return false;
        if (!APP->scene->rack->getCablesOnPort(inPw).empty()) return false;

        auto* cw = new CableWidget;
        cw->color = APP->scene->rack->getNextCableColor();
        cw->outputPort = outPw;
        cw->inputPort = inPw;
        cw->updateCable();
        APP->scene->rack->addCable(cw);
        if (cw->cable) {
            mod->lastCreatedCableIds.push_back(cw->cable->id);
        }
        if (animBatch) {
            auto* ca = new history::CableAdd;
            ca->setCable(cw);
            animBatch->push(ca);
        }
        ++animPatchedCount;
        {
            std::lock_guard<std::mutex> lk(mod->stateMutex);
            mod->oledVisibleCables = static_cast<int>(idx + 1);
            mod->statusLine = "PATCHING " + std::to_string(idx + 1) + "/" + std::to_string(animPlan.cables.size());
            mod->detailLine = edge.debugLabel.empty() ? "Wiring signal cable" : edge.debugLabel;
        }
        return true;
    }

    void snapDiscreteTargets() {
        if (!APP || !APP->scene || !APP->scene->rack) return;
        for (const auto& t : animKnobTargets) {
            if (!isKnobTargetSnapOnly(t)) continue;
            if (ModuleWidget* mw = APP->scene->rack->getModule(t.moduleId)) {
                if (engine::Module* m = mw->getModule()) {
                    if (t.paramId >= 0 && static_cast<size_t>(t.paramId) < m->paramQuantities.size()) {
                        if (ParamQuantity* pq = m->paramQuantities[t.paramId]) {
                            pq->setValue(t.targetValue);
                        }
                    }
                }
            }
        }
    }

    void applyDialProgress(DeepSynthRackBuilder* mod, float progress01) {
        if (!APP || !APP->scene || !APP->scene->rack) return;
        const int numMods = std::max(1, static_cast<int>(animPlan.modules.size()));
        for (const auto& t : animKnobTargets) {
            if (isKnobTargetSnapOnly(t)) continue;
            float tStart = (numMods > 1) ? 0.45f * (static_cast<float>(t.moduleOrder) / static_cast<float>(numMods - 1)) : 0.f;
            float u = std::clamp((progress01 - tStart) / 0.55f, 0.0f, 1.0f);
            float ease = u * u * (3.0f - 2.0f * u);
            float val = t.startValue + (t.targetValue - t.startValue) * ease;
            if (ModuleWidget* mw = APP->scene->rack->getModule(t.moduleId)) {
                if (engine::Module* m = mw->getModule()) {
                    if (t.paramId >= 0 && static_cast<size_t>(t.paramId) < m->paramQuantities.size()) {
                        if (ParamQuantity* pq = m->paramQuantities[t.paramId]) {
                            pq->setValue(val);
                        }
                    }
                }
            }
        }
        std::lock_guard<std::mutex> lk(mod->stateMutex);
        mod->oledDialProgress = progress01;
        mod->statusLine = "DIALING KNOBS " + std::to_string(static_cast<int>(std::round(progress01 * 100.f))) + "%";
        mod->detailLine = "Tuning filter resonance, envelopes & levels";
    }

    void writeCaptureManifest(const DeepSynthRackBuilder* mod, const std::string& dir, double fps) const {
        if (dir.empty()) return;
        json_t* root = json_object();
        json_object_set_new(root, "fps", json_real(fps));
        json_object_set_new(root, "total_frames", json_integer(captureFrameIdx));
        json_object_set_new(root, "typing_start", json_integer(typingStartFrame));
        json_object_set_new(root, "typing_end", json_integer(typingEndFrame));
        json_object_set_new(root, "modules_start", json_integer(modulesStartFrame));
        json_object_set_new(root, "cables_start", json_integer(cablesStartFrame));
        json_object_set_new(root, "knobs_start", json_integer(knobsStartFrame));
        json_object_set_new(root, "hold_start", json_integer(holdStartFrame));
        json_object_set_new(root, "modules_spawned", json_integer(static_cast<json_int_t>(mod->lastCreatedModuleIds.size())));
        json_object_set_new(root, "cables_patched", json_integer(static_cast<json_int_t>(mod->lastCreatedCableIds.size())));
        json_object_set_new(root, "knobs_dialed", json_integer(static_cast<json_int_t>(animDialedCount)));
        json_object_set_new(root, "prompt", json_string(typingTargetText.c_str()));
        std::string mpath = dir + "/capture_manifest.json";
        json_dump_file(root, mpath.c_str(), JSON_INDENT(2));
        json_decref(root);
    }

    void step() override {
        auto* mod = dynamic_cast<DeepSynthRackBuilder*>(this->module);
        if (!mod) {
            ModuleWidget::step();
            return;
        }

        if (pendingSecondZoom && APP && APP->scene && APP->scene->rackScroll) {
            pendingSecondZoom = false;
            APP->scene->rackScroll->zoomToBound(pendingZoomBound);
        }

        // Snapshot local choreography settings cleanly under lock.
        std::string captureDirCopy;
        double captureFpsCopy = 15.0;
        double captureHoldCopy = 2.6;
        double modInterval = 0.24;
        double cabInterval = 0.18;
        double knobSweep = 1.35;
        bool typeFromEmpty = false;
        bool autoZoom = false;
        bool animEnabled = true;
        bool autoCloseCap = false;
        {
            std::lock_guard<std::mutex> lk(mod->stateMutex);
            captureDirCopy = mod->captureFramesDir;
            captureFpsCopy = mod->captureFps;
            captureHoldCopy = mod->captureHoldSec;
            modInterval = mod->moduleIntervalSec;
            cabInterval = mod->cableIntervalSec;
            knobSweep = mod->knobSweepSec;
            typeFromEmpty = mod->typePromptFromEmpty;
            autoZoom = mod->autoZoomDuringBuild;
            animEnabled = mod->animatedBuild;
            autoCloseCap = mod->autoCloseAfterCapture;
        }

        const bool inCaptureMode = !captureDirCopy.empty();
        if (inCaptureMode && !captureActive) {
            captureActive = true;
            std::error_code ec;
            std::filesystem::create_directories(captureDirCopy, ec);
            dismissNonCoreScenePopups();
        }
        if (inCaptureMode) {
            ++startupFrames;
            if (startupFrames <= 10) {
                dismissNonCoreScenePopups();
            }
            if (autoZoom && !startupZoomDone && startupFrames >= 3) {
                startupZoomDone = true;
                requestZoomBound(box.grow(Vec(34.f, 34.f)));
            }
        }

        // Handle Clear Last (cancels any active animation first so Undo remains consistent).
        bool doClear = false;
        {
            std::lock_guard<std::mutex> lk(mod->stateMutex);
            if (mod->clearLastRequested) {
                mod->clearLastRequested = false;
                doClear = true;
            }
        }
        if (doClear && APP && APP->scene && APP->scene->rack) {
            finalizeOrCancelAnim(mod, false);
            for (int64_t mid : mod->lastCreatedModuleIds) {
                if (ModuleWidget* mw = APP->scene->rack->getModule(mid)) {
                    mw->removeAction();
                }
            }
            mod->lastCreatedCableIds.clear();
            mod->lastCreatedModuleIds.clear();
            std::lock_guard<std::mutex> lk(mod->stateMutex);
            mod->statusLine = "CLEARED BUILT PATCH";
            mod->detailLine = "Ready to build a fresh modular patch";
        }

        // Sync prompt text from loaded JSON & trigger auto-build when scheduled.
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
                if (typeFromEmpty) {
                    promptField->setText("");
                    typingTargetText = syncTxt;
                } else {
                    promptField->setText(syncTxt);
                }
            }
            if (doAuto) {
                if (typeFromEmpty && promptField) {
                    if (typingTargetText.empty()) {
                        std::lock_guard<std::mutex> lk(mod->stateMutex);
                        typingTargetText = mod->promptText;
                    }
                    promptField->setText("");
                    typingCharIdx = 0;
                    typingHoldDone = false;
                    animElapsed = 0.0;
                    animNextTick = 0.10;
                    animPhase = AnimPhase::TYPING_PROMPT;
                    mod->animActive.store(true, std::memory_order_release);
                    typingStartFrame = captureFrameIdx + 1;
                    {
                        std::lock_guard<std::mutex> lk(mod->stateMutex);
                        mod->statusLine = "TYPING PROMPT...";
                        mod->detailLine = "\"_\"";
                        mod->oledVisibleModules = 0;
                        mod->oledVisibleCables = 0;
                        mod->oledDialProgress = -1.f;
                    }
                } else {
                    mod->triggerBuild();
                    if (inCaptureMode) {
                        animPhase = AnimPhase::WAITING_API;
                        mod->animActive.store(true, std::memory_order_release);
                    }
                }
            }
        }

        // Handle Export .vcv JSON.
        bool doExport = false;
        deepsynth::VcvBuildPlan exportPlan;
        {
            std::lock_guard<std::mutex> lk(mod->stateMutex);
            if (mod->exportRequested && mod->lastPlan.ok) {
                mod->exportRequested = false;
                doExport = true;
                exportPlan = mod->lastPlan;
            }
        }
        if (doExport) {
            std::string jsonStr = deepsynth::PbirToVcvTranslator::exportVcvPatchJson(exportPlan);
            std::string path = asset::user("patches/deepsynth_built.vcv");
            std::ofstream ofs(path);
            if (ofs.is_open()) {
                ofs << jsonStr;
                std::lock_guard<std::mutex> lk(mod->stateMutex);
                mod->statusLine = "SAVED .VCV PATCH";
                mod->detailLine = path;
            } else {
                std::lock_guard<std::mutex> lk(mod->stateMutex);
                mod->statusLine = "EXPORT WRITE FAILED";
            }
        }

        // Pick up completed API plan if we are IDLE or WAITING_API.
        if (animPhase == AnimPhase::IDLE || animPhase == AnimPhase::WAITING_API) {
            bool gotPlan = false;
            deepsynth::VcvBuildPlan plan;
            {
                std::lock_guard<std::mutex> lk(mod->stateMutex);
                if (mod->hasPendingPlan) {
                    mod->hasPendingPlan = false;
                    gotPlan = true;
                    plan = mod->pendingPlan;
                }
            }
            if (gotPlan && APP && APP->scene && APP->scene->rack) {
                if (!animEnabled) {
                    // Instant single-frame path (user toggled animated build off).
                    auto* batch = new history::ComplexAction;
                    batch->name = "DeepSynth RackBuilder patch";
                    mod->lastCreatedModuleIds.clear();
                    mod->lastCreatedCableIds.clear();
                    animPlan = plan;
                    animBatch = batch;
                    animModuleIds.assign(plan.modules.size(), -1);
                    animKnobTargets.clear();
                    animDialedCount = 0;
                    rowCursorX[0] = 0.f;
                    rowCursorX[1] = 0.f;
                    for (size_t i = 0; i < plan.modules.size(); ++i) {
                        spawnSingleModule(mod, i, false);
                    }
                    for (size_t j = 0; j < plan.cables.size(); ++j) {
                        patchSingleCable(mod, j);
                    }
                    finalizeOrCancelAnim(mod, true);
                    std::lock_guard<std::mutex> lk(mod->stateMutex);
                    mod->statusLine = "BUILT " + std::to_string(mod->lastCreatedModuleIds.size()) + " MODS / " +
                                      std::to_string(mod->lastCreatedCableIds.size()) + " CABLES";
                    mod->detailLine = plan.mappingNotes.empty() ? "Exact Fundamental mapping" : plan.mappingNotes.front();
                    if (inCaptureMode) {
                        requestZoomBound(computeBuiltBounds());
                        holdStartFrame = captureFrameIdx + 1;
                        animElapsed = 0.0;
                        animPhase = AnimPhase::CAPTURE_HOLD;
                    }
                } else {
                    if (animBatch) {
                        delete animBatch;
                        animBatch = nullptr;
                    }
                    animBatch = new history::ComplexAction;
                    animBatch->name = "DeepSynth RackBuilder patch";
                    mod->lastCreatedModuleIds.clear();
                    mod->lastCreatedCableIds.clear();
                    animPlan = plan;
                    animModuleIds.assign(plan.modules.size(), -1);
                    animKnobTargets.clear();
                    animDialedCount = 0;
                    rowCursorX[0] = 0.f;
                    rowCursorX[1] = 0.f;
                    animModIdx = 0;
                    animCableIdx = 0;
                    animPatchedCount = 0;
                    animElapsed = 0.0;
                    animNextTick = 0.12;
                    modulesStartFrame = captureFrameIdx + 1;
                    animPhase = AnimPhase::SPAWNING_MODULES;
                    mod->animActive.store(true, std::memory_order_release);
                    {
                        std::lock_guard<std::mutex> lk(mod->stateMutex);
                        mod->oledVisibleModules = 0;
                        mod->oledVisibleCables = 0;
                        mod->oledDialProgress = -1.f;
                        mod->statusLine = "LOAD MOD 0/" + std::to_string(plan.modules.size());
                        mod->detailLine = "Preparing modules on Eurorack rails";
                    }
                }
            } else if (animPhase == AnimPhase::WAITING_API && !mod->apiBusy.load()) {
                // API failed cleanly without producing a pending plan.
                finalizeOrCancelAnim(mod, false);
                if (inCaptureMode && autoCloseCap && APP && APP->window) {
                    writeCaptureManifest(mod, captureDirCopy, captureFpsCopy);
                    APP->window->close();
                }
            }
        }

        // Advance step-by-step live patching state machine.
        auto nowWall = std::chrono::steady_clock::now();
        double wallDt = (lastWallStep.time_since_epoch().count() == 0)
                            ? (1.0 / 60.0)
                            : std::clamp(std::chrono::duration<double>(nowWall - lastWallStep).count(), 0.0, 0.08);
        lastWallStep = nowWall;

        bool advanceAnimNow = false;
        double dt = wallDt;
        bool writeCaptureFrameNow = false;
        if (inCaptureMode && animPhase != AnimPhase::IDLE) {
            if (!capturePhaseEven) {
                advanceAnimNow = true;
                dt = 1.0 / captureFpsCopy;
                capturePhaseEven = true;
            } else {
                // Frame was stepped cleanly on previous tick and rendered; capture it now unless waiting long on API.
                if (animPhase == AnimPhase::WAITING_API && captureWaitFrames >= static_cast<int>(captureFpsCopy * 0.6)) {
                    writeCaptureFrameNow = false;
                } else {
                    writeCaptureFrameNow = true;
                    if (animPhase == AnimPhase::WAITING_API) ++captureWaitFrames;
                }
                capturePhaseEven = false;
            }
        } else if (animPhase != AnimPhase::IDLE) {
            advanceAnimNow = true;
        }

        if (advanceAnimNow) {
            animElapsed += dt;
            if (animPhase == AnimPhase::TYPING_PROMPT) {
                while (!typingHoldDone && animElapsed >= animNextTick && typingCharIdx < typingTargetText.size()) {
                    ++typingCharIdx;
                    std::string shown = typingTargetText.substr(0, typingCharIdx);
                    if (promptField) promptField->setText(shown);
                    {
                        std::lock_guard<std::mutex> lk(mod->stateMutex);
                        mod->statusLine = "TYPING PROMPT...";
                        mod->detailLine = "\"" + shown + "_\"";
                    }
                    animNextTick += 0.055;
                }
                if (!typingHoldDone && typingCharIdx >= typingTargetText.size()) {
                    typingHoldDone = true;
                    animNextTick = animElapsed + 0.35;
                    std::lock_guard<std::mutex> lk(mod->stateMutex);
                    mod->detailLine = "\"" + typingTargetText + "\"";
                }
                if (typingHoldDone && animElapsed >= animNextTick) {
                    typingEndFrame = captureFrameIdx;
                    captureWaitFrames = 0;
                    animPhase = AnimPhase::WAITING_API;
                    mod->triggerBuild(true);
                }
            } else if (animPhase == AnimPhase::SPAWNING_MODULES) {
                if (animModIdx < animPlan.modules.size()) {
                    if (animElapsed >= animNextTick) {
                        spawnSingleModule(mod, animModIdx, true);
                        ++animModIdx;
                        if (autoZoom) {
                            requestZoomBound(computeBuiltBounds());
                        }
                        animNextTick = animElapsed + modInterval;
                    }
                } else if (animElapsed >= animNextTick + 0.12) {
                    cablesStartFrame = captureFrameIdx + 1;
                    animCableIdx = 0;
                    animElapsed = 0.0;
                    animNextTick = 0.06;
                    animPhase = AnimPhase::PATCHING_CABLES;
                }
            } else if (animPhase == AnimPhase::PATCHING_CABLES) {
                if (animCableIdx < animPlan.cables.size()) {
                    if (animElapsed >= animNextTick) {
                        // Advance through any skipped cable until one attaches or the list finishes.
                        while (animCableIdx < animPlan.cables.size()) {
                            bool plugged = patchSingleCable(mod, animCableIdx);
                            ++animCableIdx;
                            if (plugged) break;
                        }
                        animNextTick = animElapsed + cabInterval;
                    }
                } else if (animElapsed >= animNextTick + 0.14) {
                    knobsStartFrame = captureFrameIdx + 1;
                    snapDiscreteTargets();
                    animElapsed = 0.0;
                    animPhase = AnimPhase::DIALING_KNOBS;
                }
            } else if (animPhase == AnimPhase::DIALING_KNOBS) {
                float p = static_cast<float>(std::clamp(animElapsed / std::max(0.2, knobSweep), 0.0, 1.0));
                applyDialProgress(mod, p);
                if (p >= 1.0f) {
                    size_t builtMods = mod->lastCreatedModuleIds.size();
                    size_t builtCabs = mod->lastCreatedCableIds.size();
                    animDialedCount = animKnobTargets.size();
                    std::string detMsg = animPlan.mappingNotes.empty() ? "Exact Fundamental mapping" : animPlan.mappingNotes.front();
                    finalizeOrCancelAnim(mod, true);
                    {
                        std::lock_guard<std::mutex> lk(mod->stateMutex);
                        mod->statusLine = "BUILT " + std::to_string(builtMods) + " MODS / " +
                                          std::to_string(builtCabs) + " CABLES";
                        mod->detailLine = detMsg;
                    }
                    if (inCaptureMode) {
                        holdStartFrame = captureFrameIdx + 1;
                        animElapsed = 0.0;
                        animPhase = AnimPhase::CAPTURE_HOLD;
                    }
                }
            } else if (animPhase == AnimPhase::CAPTURE_HOLD) {
                if (animElapsed >= captureHoldCopy) {
                    writeCaptureManifest(mod, captureDirCopy, captureFpsCopy);
                    animPhase = AnimPhase::IDLE;
                    mod->animActive.store(false, std::memory_order_release);
                    if (autoCloseCap && APP && APP->window) {
                        APP->window->close();
                    }
                }
            }
        }

        if (writeCaptureFrameNow && APP && APP->window) {
            ++captureFrameIdx;
            char fname[64];
            std::snprintf(fname, sizeof(fname), "/frame_%05d.png", captureFrameIdx);
            std::string fpath = captureDirCopy + fname;
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
            APP->window->screenshot(fpath);
#ifdef __clang__
#pragma clang diagnostic pop
#endif
        }

        // 4. Handle Scheduled Single-Rack Snapshot & Clean Auto-Close
        bool snapDoZoom = false;
        bool snapDoCapture = false;
        bool snapDoClose = false;
        std::string snapPathCopy;
        {
            std::lock_guard<std::mutex> lk(mod->stateMutex);
            if (mod->snapshotPending) {
                ++mod->snapshotFrames;
                if (mod->snapshotStage == 0) {
                    double elapsed = std::chrono::duration<double>(
                        std::chrono::steady_clock::now() - mod->snapshotStartTime).count();
                    if (mod->snapshotFrames >= 15 && elapsed >= mod->snapshotDelaySec) {
                        mod->snapshotStage = 1;
                        mod->snapshotFrames = 0;
                        snapDoZoom = true;
                    }
                } else if (mod->snapshotStage == 1) {
                    // Wait 3 frames so RackScrollWidget::step() updates internal->oldZoom,
                    // then call zoomToModules() again with zoom == oldZoom so offset stays centered.
                    if (mod->snapshotFrames >= 3) {
                        mod->snapshotStage = 2;
                        mod->snapshotFrames = 0;
                        snapDoZoom = true;
                    }
                } else if (mod->snapshotStage == 2) {
                    if (mod->snapshotFrames >= 4) {
                        mod->snapshotStage = 3;
                        mod->snapshotFrames = 0;
                        snapDoCapture = true;
                        snapPathCopy = mod->snapshotPath;
                    }
                } else if (mod->snapshotStage == 3) {
                    if (mod->snapshotFrames >= 3) {
                        mod->snapshotPending = false;
                        snapDoClose = mod->autoCloseAfterSnapshot;
                    }
                }
            }
        }
        if (snapDoZoom && APP && APP->scene && APP->scene->rackScroll) {
            APP->scene->rackScroll->zoomToModules();
        }
        if (snapDoCapture && APP && APP->window && !snapPathCopy.empty()) {
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
            APP->window->screenshot(snapPathCopy);
#ifdef __clang__
#pragma clang diagnostic pop
#endif
            INFO("DeepSynth snapshot saved: %s", snapPathCopy.c_str());
        }
        if (snapDoClose && APP && APP->window) {
            APP->window->close();
        }

        ModuleWidget::step();
    }

    void appendContextMenu(Menu* menu) override {
        auto* mod = dynamic_cast<DeepSynthRackBuilder*>(this->module);
        if (!mod) return;
        mod->refreshCatalogOnUiThread();
        menu->addChild(new MenuSeparator);
        menu->addChild(createMenuItem("Build Generated Patch on Rack", "", [=]() {
            mod->triggerBuild();
        }));
        menu->addChild(createCheckMenuItem(
            "Animated Live Patching (Step-by-Step)", "",
            [=]() {
                std::lock_guard<std::mutex> lk(mod->stateMutex);
                return mod->animatedBuild;
            },
            [=]() {
                std::lock_guard<std::mutex> lk(mod->stateMutex);
                mod->animatedBuild = !mod->animatedBuild;
                mod->detailLine = mod->animatedBuild ? "Mode: Step-by-Step Animated" : "Mode: Instant Patch";
            }));
        menu->addChild(createMenuItem("Shuffle My Modules Selection", "", [=]() {
            {
                std::lock_guard<std::mutex> lk(mod->stateMutex);
                mod->buildSeed = (mod->buildSeed == 0) ? 2 : (mod->buildSeed * 1664525U + 1013904223U);
                mod->paletteIndex = 2;
            }
            mod->triggerBuild();
        }));
        menu->addChild(createSubmenuItem("Module Palette", "", [=](Menu* sub) {
            int cur = 2;
            {
                std::lock_guard<std::mutex> lk(mod->stateMutex);
                cur = mod->paletteIndex;
            }
            sub->addChild(createCheckMenuItem(
                "My Installed Modules (Auto-Scan)", "",
                [=]() { return cur == 2; },
                [=]() {
                    std::lock_guard<std::mutex> lk(mod->stateMutex);
                    mod->paletteIndex = 2;
                    mod->detailLine = "My Modules (" + std::to_string(mod->installedCatalog.pluginCount()) + " plugins)";
                }));
            sub->addChild(createCheckMenuItem(
                "Studio Pro (Bogaudio + Mutable)", "",
                [=]() { return cur == 1; },
                [=]() {
                    std::lock_guard<std::mutex> lk(mod->stateMutex);
                    mod->paletteIndex = 1;
                    mod->detailLine = "PBIR -> Bogaudio + Mutable";
                }));
            sub->addChild(createCheckMenuItem(
                "Fundamental (Safe)", "",
                [=]() { return cur == 0; },
                [=]() {
                    std::lock_guard<std::mutex> lk(mod->stateMutex);
                    mod->paletteIndex = 0;
                    mod->detailLine = "PBIR -> VCV Fundamental";
                }));
        }));
        menu->addChild(createSubmenuItem("Preferred Installed Brand", "", [=](Menu* sub) {
            std::string curBrand;
            std::vector<std::string> brands;
            {
                std::lock_guard<std::mutex> lk(mod->stateMutex);
                curBrand = mod->brandFilter;
                brands = mod->installedCatalog.availableBrands();
            }
            sub->addChild(createCheckMenuItem(
                "All Installed Plugins", "",
                [=]() { return curBrand.empty(); },
                [=]() {
                    std::lock_guard<std::mutex> lk(mod->stateMutex);
                    mod->brandFilter.clear();
                    mod->paletteIndex = 2;
                    mod->detailLine = "Brand: All Installed";
                }));
            size_t cap = std::min<size_t>(brands.size(), 18);
            for (size_t i = 0; i < cap; ++i) {
                std::string b = brands[i];
                sub->addChild(createCheckMenuItem(
                    b, "",
                    [=]() { return curBrand == b; },
                    [=]() {
                        std::lock_guard<std::mutex> lk(mod->stateMutex);
                        mod->brandFilter = b;
                        mod->paletteIndex = 2;
                        mod->detailLine = "Brand: " + b;
                    }));
            }
        }));
        menu->addChild(createMenuItem("Save Rack PNG", "", [=]() {
            if (!APP || !APP->window) return;
            std::string path = asset::user("deepsynth_rack_snapshot.png");
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
            APP->window->screenshot(path);
#ifdef __clang__
#pragma clang diagnostic pop
#endif
            std::lock_guard<std::mutex> lk(mod->stateMutex);
            mod->statusLine = "SAVED RACK PNG";
            mod->detailLine = path;
        }));
        deepsynth::ui_helpers::appendDeepSynthAccountMenu(menu);
    }

    void draw(const DrawArgs& args) override {
        ModuleWidget::draw(args);
        deepsynth::ui_helpers::drawPanelHeader(args, box.size.x, box.size.y, "RACK BUILDER", "PBIR TO VCV CANVAS",
                                               deepsynth::ui_helpers::pal::violet());
    }
};

Model* modelDeepSynthRackBuilder = createModel<DeepSynthRackBuilder, DeepSynthRackBuilderWidget>("DeepSynthRackBuilder");
