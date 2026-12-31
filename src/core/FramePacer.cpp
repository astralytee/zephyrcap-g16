#include "core/FramePacer.hpp"

#include <algorithm>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace zephyrcap {

namespace {

int64_t queryQpcFreq() {
    static int64_t freq = []() {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart > 0 ? f.QuadPart : 10000000LL;
    }();
    return freq;
}

} // namespace

int64_t FramePacer::queryQpcNow100ns() {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const int64_t freq = queryQpcFreq();
    const int64_t sec = now.QuadPart / freq;
    const int64_t rem = now.QuadPart % freq;
    return sec * 10000000LL + (rem * 10000000LL) / freq;
}

int64_t FramePacer::rationalTick100ns(int64_t start100ns, uint64_t frameIndex, uint32_t fps) {
    uint32_t safeFps = std::clamp(fps, 1u, 1000u);
    return start100ns + static_cast<int64_t>((frameIndex * 10000000ULL) / safeFps);
}

int64_t FramePacer::advanceTick100ns(int64_t nextTick, int64_t now, int64_t interval) {
    int64_t candidate = nextTick + interval;
    if (candidate + interval < now) {
        return now + interval;
    }
    return candidate;
}

FramePacer::FramePacer(uint32_t fps) {
    m_timer = CreateWaitableTimerExW(
        nullptr,
        nullptr,
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
        TIMER_ALL_ACCESS);
    if (!m_timer) {
        m_timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }
    setFps(fps);
    reset();
}

FramePacer::~FramePacer() {
    if (m_timer) {
        CloseHandle(m_timer);
        m_timer = nullptr;
    }
}

void FramePacer::setFps(uint32_t fps) {
    m_fps = std::clamp(fps, 15u, 240u);
    m_interval100ns = (10000000LL + (m_fps / 2)) / m_fps;
}

void FramePacer::reset() {
    m_start100ns = queryQpcNow100ns();
    m_frameIndex = 0;
    m_nextTick100ns = m_start100ns;
}

int64_t FramePacer::now100ns() const {
    return queryQpcNow100ns() - m_start100ns;
}

bool FramePacer::waitNextFrame(HANDLE stopEvent) {
    int64_t now = queryQpcNow100ns();
    if (m_nextTick100ns > now && m_timer) {
        LARGE_INTEGER due{};
        due.QuadPart = -(m_nextTick100ns - now);
        SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE);

        HANDLE handles[2] = { stopEvent, m_timer };
        DWORD waitCount = stopEvent ? 2u : 1u;
        DWORD res = WaitForMultipleObjects(waitCount, stopEvent ? handles : &m_timer, FALSE, INFINITE);
        if (stopEvent && res == WAIT_OBJECT_0) {
            return false;
        }
    } else if (stopEvent && WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0) {
        return false;
    }

    int64_t after = queryQpcNow100ns();
    ++m_frameIndex;
    int64_t rationalNext = rationalTick100ns(m_start100ns, m_frameIndex, m_fps);
    if (rationalNext + m_interval100ns < after) {
        // Rebase after a major sleep/stall spike (e.g., system resume or pause)
        m_start100ns = after;
        m_frameIndex = 1;
        m_nextTick100ns = rationalTick100ns(m_start100ns, 1, m_fps);
    } else {
        m_nextTick100ns = rationalNext;
    }
    return true;
}

} // namespace zephyrcap
