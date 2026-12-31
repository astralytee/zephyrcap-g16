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
#include <string>
#include <vector>

namespace zephyrcap {

class AacEncoder {
public:
    AacEncoder() = default;
    ~AacEncoder();

    bool init(uint32_t sampleRate, uint32_t bitrateKbps, ReplayBuffer* replayBuffer,
              uint32_t trackIndex = 0, std::string trackName = "Audio");
    void shutdown();

    void encodePcm16(const int16_t* stereoSamples, uint32_t frameCount, int64_t pts100ns);
    void setSecondaryPacketSink(PacketSinkCallback cb);

    uint64_t encodedPackets() const { return m_encodedPackets.load(std::memory_order_relaxed); }
    uint32_t trackIndex() const { return m_trackIndex; }
    const std::string& trackName() const { return m_trackName; }
    uint32_t sampleRate() const { return m_sampleRate; }
    uint32_t bitrateKbps() const { return m_bitrateKbps; }
    std::vector<uint8_t> userData() const;

private:
    void drainOutput();

    ReplayBuffer* m_replayBuffer = nullptr;
    Microsoft::WRL::ComPtr<IMFTransform> m_mft;
    uint32_t m_trackIndex = 0;
    std::string m_trackName = "Audio";
    uint32_t m_sampleRate = 48000;
    uint32_t m_bitrateKbps = 192;
    DWORD m_outBufSize = 8192;
    std::vector<uint8_t> m_userData;
    std::atomic<uint64_t> m_encodedPackets{ 0 };

    std::mutex m_sinkMutex;
    PacketSinkCallback m_secondarySink;
};

} // namespace zephyrcap
