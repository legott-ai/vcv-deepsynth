#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace deepsynth {

struct NoteStep {
    bool gate = false;
    float vOct = 0.0f;      // VCV 1V/oct relative to C4 (MIDI 60 = 0V)
    float velocity = 0.8f;  // 0..1
    int lengthSteps = 1;    // 1..16
};

struct SectionLaneData {
    std::array<bool, 16> kickGates{};
    std::array<bool, 16> hatGates{};
    std::array<NoteStep, 16> bassSteps{};
    std::array<NoteStep, 16> leadSteps{};

    float kickLevelStart = 0.8f, kickLevelEnd = 0.8f;
    float hatLevelStart = 0.6f, hatLevelEnd = 0.6f;
    float bassLevelStart = 0.8f, bassLevelEnd = 0.8f;
    float leadLevelStart = 0.7f, leadLevelEnd = 0.7f;
    float padLevelStart = 0.3f, padLevelEnd = 0.3f;

    float bassCv1Start = 0.5f, bassCv1End = 0.5f;
    float leadCv1Start = 0.5f, leadCv1End = 0.5f;
    // ENERGY CV ramps from `energy` (section start) to `energyEnd` (section end).
    float energy = 0.5f;
    float energyEnd = 0.5f;
};

struct ArrangementSection {
    std::string name;
    int startBar = 0;
    int bars = 4;
    SectionLaneData lanes;
};

struct ArrangementPlan {
    std::string patchId;
    std::string key = "C:min";
    double bpm = 128.0;
    int totalBars = 16;
    std::vector<ArrangementSection> sections;
};

struct ConductorOutputs {
    float clkOut = 0.0f;
    float barOut = 0.0f;
    float sectionOut = 0.0f;
    float energyCv = 0.0f;
    float sweepCv = 0.0f;

    float kickGate = 0.0f;
    float kickLevelCv = 0.0f;
    float hatGate = 0.0f;
    float hatLevelCv = 0.0f;

    float bassVOct = 0.0f;
    float bassGate = 0.0f;
    float bassCv1 = 0.0f;

    float leadVOct = 0.0f;
    float leadGate = 0.0f;
    float leadCv1 = 0.0f;
    float padLevelCv = 0.0f;
};

struct ConductorSnapshot {
    bool hasArrangement = false;
    bool running = true;
    double bpm = 128.0;
    std::string key = "C:min";
    std::string sectionName = "idle";
    int currentBar = 0;
    int totalBars = 16;
    int currentStep16 = 0;
    float energy = 0.0f;
    float sweep = 0.0f;
};

class ConductorEngine {
public:
    ConductorEngine();

    static bool parseArrangementJson(const std::string& jsonStr, ArrangementPlan& outPlan, std::string& outErr);

    void setArrangement(const ArrangementPlan& plan);
    void setRunning(bool running);
    bool isRunning() const;
    void reset();
    void requestReset();
    void setExtClkDiv(int div);
    int extClkDiv() const;

    // Real-time audio-thread step (zero heap allocation, zero blocking locks).
    ConductorOutputs step(float dt,
                          bool extClkRising,
                          bool extResetRising,
                          bool useExtClk,
                          float bpmScale = 1.0f,
                          float swing = 0.0f,
                          float energyBias = 0.0f);

    ConductorSnapshot snapshot() const;
    std::string serializeArrangementJson() const;

private:
    void advanceStep16();

    // Canonical single-atomic permutation triple-buffer handoff: reader owns readPlanIdx_,
    // writer owns writePlanIdx_ under writeMutex_, and middlePlanState_ holds the spare slot
    // index (bits 0..1) + dirty bit (0x4). Reader and writer never touch the same slot.
    std::array<ArrangementPlan, 3> plans_;
    int readPlanIdx_{0};
    int writePlanIdx_{2};
    std::atomic<uint8_t> middlePlanState_{1};
    mutable std::mutex writeMutex_;
    std::string rawArrangementJson_;

    // Metadata copy of the last published plan for snapshot() (UI thread, under writeMutex_),
    // so the UI never reads plans_ while a writer refills a slot.
    std::string metaKey_{"C:min"};
    double metaBpm_{128.0};
    int metaTotalBars_{16};
    std::vector<std::string> metaSectionNames_;

    std::atomic<bool> running_{true};
    bool primedAtReset_{true};
    double phase16_{0.0};
    int globalStep16_{0};
    int currentBar_{0};
    int currentSectionIdx_{-1};
    int extClkSubCounter_{0};
    double timeSinceLastExtClk_{0.0};
    double measuredStep16Sec_{0.0};
    bool hasMeasuredExtClk_{false};

    std::atomic<int> extClkDiv_{1};
    std::atomic<bool> pendingReset_{false};

    float clkPulseTimer_{0.0f};
    float barPulseTimer_{0.0f};
    float sectionPulseTimer_{0.0f};

    float bassGateTimer_{0.0f};
    float leadGateTimer_{0.0f};
    float kickGateTimer_{0.0f};
    float hatGateTimer_{0.0f};

    float heldBassVOct_{-1.0f};
    float heldLeadVOct_{0.0f};

    std::atomic<int> snapBar_{0};
    std::atomic<int> snapStep_{0};
    std::atomic<int> snapSectionIdx_{0};
    std::atomic<float> snapEnergy_{0.0f};
    std::atomic<float> snapSweep_{0.0f};
    std::atomic<bool> hasPlan_{false};
};

} // namespace deepsynth
