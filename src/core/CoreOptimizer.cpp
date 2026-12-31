#include "core/CoreOptimizer.hpp"
#include "core/Logger.hpp"

#include <algorithm>
#include <cstdio>

namespace zephyrcap {

CoreOptimizer::CoreOptimizer() {
    m_plan = detectHostTopology();
}

CoreTopologyPlan CoreOptimizer::buildPlanFromCores(const std::vector<CoreDescriptor>& cores) {
    CoreTopologyPlan plan{};
    plan.physicalCoreCount = cores.size();
    if (cores.empty()) return plan;

    uint8_t maxEff = 0;
    uint8_t minEff = 255;
    for (const auto& c : cores) {
        maxEff = std::max(maxEff, c.efficiencyClass);
        minEff = std::min(minEff, c.efficiencyClass);
    }

    plan.isHybrid = (maxEff > minEff);

    if (plan.isHybrid) {
        std::vector<DWORD_PTR> eMasks;
        for (const auto& c : cores) {
            if (c.efficiencyClass == maxEff) {
                plan.pCoreMask |= c.mask;
                ++plan.pCoreCount;
            } else {
                eMasks.push_back(c.mask);
                ++plan.eCoreCount;
            }
        }

        // On Intel Core Ultra 9 285H (Arrow Lake-H), there are 10 E/LPE cores:
        // Cores 2..9 (compute-tile E-cores, 0x03FC) and Cores 14..15 (SoC-tile LPE-cores, 0xC000).
        // Use the last 2 E-cores for background flush/UI/IPC and the rest for capture/encode/audio.
        if (eMasks.size() >= 4) {
            for (size_t i = 0; i < eMasks.size() - 2; ++i) {
                plan.eCoreComputeMask |= eMasks[i];
            }
            plan.eCoreBackgroundMask = eMasks[eMasks.size() - 2] | eMasks[eMasks.size() - 1];
        } else {
            for (auto m : eMasks) {
                plan.eCoreComputeMask |= m;
                plan.eCoreBackgroundMask |= m;
            }
        }
    } else {
        // Homogeneous fallback: keep last 1-2 cores for recorder
        for (size_t i = 0; i < cores.size(); ++i) {
            if (i + 1 < cores.size()) {
                plan.pCoreMask |= cores[i].mask;
                ++plan.pCoreCount;
            }
        }
        plan.eCoreComputeMask = cores.back().mask;
        plan.eCoreBackgroundMask = cores.back().mask;
        plan.eCoreCount = 1;
    }

    return plan;
}

CoreTopologyPlan CoreOptimizer::detectHostTopology() {
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    std::vector<CoreDescriptor> cores;

    if (len > 0) {
        std::vector<uint8_t> buf(len);
        if (GetLogicalProcessorInformationEx(
                RelationProcessorCore,
                reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()),
                &len)) {
            DWORD offset = 0;
            while (offset < len) {
                auto* info = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data() + offset);
                if (info->Relationship == RelationProcessorCore && info->Processor.GroupCount > 0) {
                    if (info->Processor.GroupMask[0].Group == 0 && info->Processor.GroupMask[0].Mask != 0) {
                        CoreDescriptor cd{};
                        cd.mask = info->Processor.GroupMask[0].Mask;
                        cd.efficiencyClass = info->Processor.EfficiencyClass;
                        cores.push_back(cd);
                    }
                }
                if (info->Size == 0) break;
                offset += info->Size;
            }
        }
    }

    if (cores.empty()) {
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        DWORD n = std::min<DWORD>(si.dwNumberOfProcessors, 64);
        for (DWORD i = 0; i < n; ++i) {
            cores.push_back({ static_cast<DWORD_PTR>(1ULL) << i, 0 });
        }
    }

    return buildPlanFromCores(cores);
}

void CoreOptimizer::configureSelfProcess(bool enableOptimization) const {
    if (!enableOptimization) return;
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    Logger::info("CoreOptimizer: " + summaryString());
}

void CoreOptimizer::pinThreadToCaptureCore(HANDLE thread) const {
    if (m_plan.eCoreComputeMask != 0) {
        SetThreadAffinityMask(thread, m_plan.eCoreComputeMask);
    }
}

void CoreOptimizer::pinThreadToBackgroundCore(HANDLE thread) const {
    if (m_plan.eCoreBackgroundMask != 0) {
        SetThreadAffinityMask(thread, m_plan.eCoreBackgroundMask);
    }
}

void CoreOptimizer::enableThreadEcoQoS(HANDLE thread) {
    THREAD_POWER_THROTTLING_STATE state{};
    state.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    SetThreadInformation(thread, ThreadPowerThrottling, &state, sizeof(state));
}

std::string CoreOptimizer::summaryString() const {
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "%zuC (%s: %zuP=0x%llX, %zuE compute=0x%llX bg=0x%llX)",
                  m_plan.physicalCoreCount,
                  m_plan.isHybrid ? "Hybrid" : "Uniform",
                  m_plan.pCoreCount,
                  static_cast<unsigned long long>(m_plan.pCoreMask),
                  m_plan.eCoreCount,
                  static_cast<unsigned long long>(m_plan.eCoreComputeMask),
                  static_cast<unsigned long long>(m_plan.eCoreBackgroundMask));
    return buf;
}

} // namespace zephyrcap
