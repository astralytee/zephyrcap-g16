#pragma once

#include "core/ReplayBuffer.hpp"
#include "encode/VideoEncoder.hpp"

#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace zephyrcap {

class AacEncoder {
public:
    AacEncoder() = default;
    ~AacEncoder();

    bool init(uint32_t sampleRate, uint32_t bitrateKbps, ReplayBuffer* replayBuffer);
    void shutdown();

    void encodePcm16(const int16_t* stereoSamples, uint32_t frameCount, int64_t pts100ns);
    void setSecondaryPacketSink(PacketSinkCallback cb);

    uint64_t encodedPackets() const { return m_encodedPackets.load(std::memory_order_relaxed); }
    std::vector<uint8_t> userData() const;

private:
    void drainOutput();

    ReplayBuffer* m_replayBuffer = nullptr;
    Microsoft::WRL::ComPtr<IMFTransform> m_mft;
    uint32_t m_sampleRate = 48000;
    uint32_t m_bitrateKbps = 192;
    DWORD m_outBufSize = 8192;
    std::vector<uint8_t> m_userData;
    std::atomic<uint64_t> m_encodedPackets{ 0 };

    std::mutex m_sinkMutex;
    PacketSinkCallback m_secondarySink;
};

} // namespace zephyrcap
