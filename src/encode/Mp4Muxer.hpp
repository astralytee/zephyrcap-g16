#pragma once

#include "core/Mp4TrackAppender.hpp"
#include "core/ReplayBuffer.hpp"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

namespace zephyrcap {

struct Mp4VerifyResult {
    bool valid = false;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t fpsNum = 0;
    uint32_t fpsDen = 1;
    uint32_t decodedVideoFrames = 0;
    bool hasAudioStream = false;
    uint32_t audioStreamCount = 0;
    std::vector<uint32_t> decodedAudioSamplesPerTrack;
    std::string errorMessage;
};

struct ManualAudioTrackConfig {
    std::string name;
    uint32_t sampleRate = 48000;
    uint32_t channels = 2;
    uint32_t bitrateBps = 192000;
    std::vector<uint8_t> aacUserData;
};

class Mp4Muxer {
public:
    static double queryFreeDiskGB(const std::filesystem::path& dir);

    // Zero-reencode pass-through MP4 muxing via IMFSinkWriter + ISO-BMFF multi-track audio appender.
    static bool writeSnapshotToMp4(const ReplaySnapshot& snap,
                                   const std::filesystem::path& outputPath,
                                   uint32_t minFreeDiskGB = 10,
                                   std::string* outError = nullptr);

    // Verification helper using Media Foundation IMFSourceReader to prove video + all audio tracks decode.
    static Mp4VerifyResult verifyMp4File(const std::filesystem::path& mp4Path);
};

// Streaming pass-through multi-track MP4 recorder for manual Start/Stop recording (Ctrl+Alt+F8).
class ManualMp4Recorder {
public:
    ManualMp4Recorder() = default;
    ~ManualMp4Recorder();

    bool start(const std::filesystem::path& outputPath,
               VideoCodec codec, uint32_t width, uint32_t height, uint32_t fps, uint32_t videoBitrateBps,
               const std::vector<uint8_t>& videoSeqHeader,
               const std::vector<ManualAudioTrackConfig>& audioTracks,
               uint32_t minFreeDiskGB = 10,
               std::string* outError = nullptr);

    void pushVideo(const EncodedPacket& pkt);
    void pushAudio(size_t trackIndex, const EncodedPacket& pkt);
    bool stop(std::string* outError = nullptr);
    bool isActive() const { return m_active; }
    std::filesystem::path outputPath() const { return m_finalPath; }

private:
    struct ExtraAudioStream {
        ManualAudioTrackConfig cfg;
        std::filesystem::path sidecarPath;
        std::ofstream file;
        std::vector<AudioSampleMeta> samples;
        int64_t lastPts = -1;
    };

    void cleanupSidecars();

    std::mutex m_mutex;
    Microsoft::WRL::ComPtr<IMFSinkWriter> m_writer;
    DWORD m_videoStreamIdx = 0;
    DWORD m_audioStreamIdx = 0;
    bool m_hasPrimaryAudio = false;
    std::string m_primaryAudioName;
    std::vector<ExtraAudioStream> m_extraAudioStreams;
    bool m_active = false;
    bool m_sawKeyFrame = false;
    int64_t m_basePts100ns = -1;
    int64_t m_lastVideoPts = -1;
    int64_t m_lastPrimaryAudioPts = -1;
    std::filesystem::path m_tmpPath;
    std::filesystem::path m_finalPath;
};

} // namespace zephyrcap
