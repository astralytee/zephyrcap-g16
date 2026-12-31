#pragma once

#include <Windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace zephyrcap {

struct CoreDescriptor {
    DWORD_PTR mask = 0;
    uint8_t efficiencyClass = 0;
};

struct CoreTopologyPlan {
    size_t physicalCoreCount = 0;
    size_t pCoreCount = 0;
    size_t eCoreCount = 0;
    bool isHybrid = false;
    DWORD_PTR pCoreMask = 0;           // 0x3C03 on Core Ultra 9 285H (reserved for games)
    DWORD_PTR eCoreComputeMask = 0;    // 0x03FC on Core Ultra 9 285H (capture/encode/audio)
    DWORD_PTR eCoreBackgroundMask = 0; // 0xC000 on Core Ultra 9 285H (MP4 flush, tray, IPC)
};

class CoreOptimizer {
public:
    CoreOptimizer();
    ~CoreOptimizer() = default;

    // Pure calculation from physical core descriptors (also unit tested)
    static CoreTopologyPlan buildPlanFromCores(const std::vector<CoreDescriptor>& cores);
    static CoreTopologyPlan detectHostTopology();

    const CoreTopologyPlan& plan() const { return m_plan; }

    void configureSelfProcess(bool enableOptimization) const;
    void pinThreadToCaptureCore(HANDLE thread = GetCurrentThread()) const;
    void pinThreadToBackgroundCore(HANDLE thread = GetCurrentThread()) const;

    // Apply EcoQoS (ONLY for background flush / tray / IPC threads, NEVER capture/encode/audio)
    static void enableThreadEcoQoS(HANDLE thread = GetCurrentThread());

    std::string summaryString() const;

private:
    CoreTopologyPlan m_plan;
};

} // namespace zephyrcap
