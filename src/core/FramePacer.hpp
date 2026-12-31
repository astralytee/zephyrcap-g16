#pragma once

#include <Windows.h>
#include <cstdint>

namespace zephyrcap {

// High-precision zero-spin frame pacer using CREATE_WAITABLE_TIMER_HIGH_RESOLUTION.
// NEVER calls timeBeginPeriod(1). Uses exact rational frame indexing so 240 FPS
// (10,000,000 / 240 = 41666.666... 100ns ticks) has zero cumulative rounding drift.
class FramePacer {
public:
    explicit FramePacer(uint32_t fps = 240);
    ~FramePacer();

    FramePacer(const FramePacer&) = delete;
    FramePacer& operator=(const FramePacer&) = delete;

    void reset();
    void setFps(uint32_t fps);
    uint32_t fps() const { return m_fps; }
    int64_t frameInterval100ns() const { return m_interval100ns; }

    // Waits until next scheduled tick (or returns early if stopEvent is signaled).
    bool waitNextFrame(HANDLE stopEvent);

    // Current monotonic timestamp in 100-ns Media Foundation units since reset().
    int64_t now100ns() const;

    // Pure math helpers for unit testing rational schedule & spike clamping.
    static int64_t rationalTick100ns(int64_t start100ns, uint64_t frameIndex, uint32_t fps);
    static int64_t advanceTick100ns(int64_t nextTick, int64_t now, int64_t interval);

    static int64_t queryQpcNow100ns();

private:
    HANDLE m_timer = nullptr;
    uint32_t m_fps = 240;
    int64_t m_interval100ns = 41667;
    int64_t m_start100ns = 0;
    uint64_t m_frameIndex = 0;
    int64_t m_nextTick100ns = 0;
};

} // namespace zephyrcap
