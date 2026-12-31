#pragma once

#include "core/ReplayBuffer.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace zephyrcap {

struct AudioSampleMeta {
    uint32_t size = 0;
    int64_t pts100ns = 0;      // Rebased (>= 0) presentation timestamp in 100ns ticks
    int64_t duration100ns = 0; // Sample duration in 100ns ticks
};

// Describes an additional AAC-LC audio track to append to an existing MP4 file.
// Provide EITHER `packets` (in-memory ReplaySnapshot) OR `rawDataPath` + `samples` (streaming ManualMp4Recorder).
struct ExtraAudioTrackInput {
    std::string name;
    uint32_t sampleRate = 48000;
    uint32_t channels = 2;
    uint32_t bitrateBps = 192000;
    std::vector<uint8_t> aacUserData;

    // Mode 1: In-memory packets (ReplaySnapshot)
    const std::vector<EncodedPacket>* packets = nullptr;
    int64_t basePts100ns = 0;

    // Mode 2: Streaming raw AAC sidecar file (ManualMp4Recorder)
    std::filesystem::path rawDataPath;
    std::vector<AudioSampleMeta> samples;
};

// Pure C++20 ISO-BMFF (ISO/IEC 14496-12) multi-track MP4 post-muxer.
// Appends extra AAC-LC audio track(s) to an IMFSinkWriter MP4 without touching existing video mdat,
// using 64-bit co64 chunk offsets (>4 GB safe), alternate_group = 0 (NLE-friendly), and hdlr track names.
class Mp4TrackAppender {
public:
    static std::vector<uint8_t> extractAudioSpecificConfig(const std::vector<uint8_t>& mfUserData,
                                                           uint32_t sampleRate,
                                                           uint32_t channels);

    static bool appendAudioTracksToMp4(const std::filesystem::path& mp4Path,
                                       const std::string& firstAudioTrackName,
                                       const std::vector<ExtraAudioTrackInput>& extraTracks,
                                       std::string* outError = nullptr);
};

} // namespace zephyrcap
