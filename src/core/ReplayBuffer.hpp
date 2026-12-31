#pragma once

#include "core/Config.hpp"

#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

namespace zephyrcap {

// Immutable shared packet payload: snapshot() copies shared_ptr handles only (~3ms,
// ZERO multi-gigabyte RAM duplication spike when saving a 20-minute 240fps replay!).
struct EncodedPacket {
    std::shared_ptr<const std::vector<uint8_t>> data;
    int64_t pts100ns = 0;
    int64_t duration100ns = 0;
    bool isKeyFrame = false;

    size_t byteSize() const { return data ? data->size() : 0; }
};

struct ReplaySnapshot {
    std::vector<EncodedPacket> videoPackets;
    std::vector<EncodedPacket> audioPackets;
    std::vector<uint8_t> videoSequenceHeader; // Annex-B VPS+SPS+PPS / SPS+PPS / AV1 SeqHeader
    std::vector<uint8_t> aacUserData;         // MF_MT_USER_DATA (HEAACWAVEINFO + ASC)
    VideoCodec videoCodec = VideoCodec::HEVC;
    uint32_t videoWidth = 2560;
    uint32_t videoHeight = 1600;
    uint32_t videoFps = 240;
    uint32_t videoBitrateBps = 35000000;
    uint32_t audioSampleRate = 48000;
    uint32_t audioChannels = 2;
    uint32_t audioBitrateBps = 192000;
    int64_t basePts100ns = 0;
    size_t estimatedPayloadBytes = 0;
};

struct ReplayBufferStats {
    size_t videoPacketCount = 0;
    size_t audioPacketCount = 0;
    size_t totalBytes = 0;
    size_t maxBytes = 0;
    double bufferedSeconds = 0.0;
    uint32_t targetSeconds = 300;
};

class ReplayBuffer {
public:
    ReplayBuffer(uint32_t bufferSeconds = 300, size_t maxBytes = 6144ull * 1024 * 1024);

    void configure(uint32_t bufferSeconds, size_t maxBytes);
    void setVideoFormat(VideoCodec codec, uint32_t width, uint32_t height, uint32_t fps, uint32_t bitrateBps);
    void setAudioFormat(uint32_t sampleRate, uint32_t channels, uint32_t bitrateBps);
    void setVideoSequenceHeader(std::vector<uint8_t> seqHeader);
    void setAacUserData(std::vector<uint8_t> userData);

    void pushVideo(EncodedPacket pkt);
    void pushAudio(EncodedPacket pkt);
    void clear();

    ReplaySnapshot snapshot() const;
    ReplayBufferStats stats() const;

private:
    void evictLocked();

    mutable std::mutex m_mutex;
    uint32_t m_targetSeconds = 300;
    int64_t m_targetDuration100ns = 300LL * 10000000LL;
    int64_t m_keepDuration100ns = 305LL * 10000000LL; // +5s GOP slack
    size_t m_maxBytes = 6144ull * 1024 * 1024;
    size_t m_currentBytes = 0;

    std::deque<EncodedPacket> m_video;
    std::deque<EncodedPacket> m_audio;

    std::vector<uint8_t> m_videoSeqHeader;
    std::vector<uint8_t> m_aacUserData;

    VideoCodec m_codec = VideoCodec::HEVC;
    uint32_t m_width = 2560;
    uint32_t m_height = 1600;
    uint32_t m_fps = 240;
    uint32_t m_videoBitrateBps = 35000000;
    uint32_t m_audioSampleRate = 48000;
    uint32_t m_audioChannels = 2;
    uint32_t m_audioBitrateBps = 192000;
};

} // namespace zephyrcap
