#pragma once

#include "core/ReplayBuffer.hpp"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

namespace zephyrcap {

struct Mp4VerifyResult {
    bool valid = false;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t fpsNum = 0;
    uint32_t fpsDen = 1;
    uint32_t decodedVideoFrames = 0;
    bool hasAudioStream = false;
    std::string errorMessage;
};

class Mp4Muxer {
public:
    static double queryFreeDiskGB(const std::filesystem::path& dir);

    // Zero-reencode pass-through MP4 muxing via IMFSinkWriter with free-space preflight guard.
    static bool writeSnapshotToMp4(const ReplaySnapshot& snap,
                                   const std::filesystem::path& outputPath,
                                   uint32_t minFreeDiskGB = 10,
                                   std::string* outError = nullptr);

    // Verification helper using Media Foundation IMFSourceReader to prove decodability.
    static Mp4VerifyResult verifyMp4File(const std::filesystem::path& mp4Path);
};

// Streaming pass-through MP4 recorder for manual Start/Stop recording (Alt+F8).
class ManualMp4Recorder {
public:
    ManualMp4Recorder() = default;
    ~ManualMp4Recorder();

    bool start(const std::filesystem::path& outputPath,
               VideoCodec codec, uint32_t width, uint32_t height, uint32_t fps, uint32_t videoBitrateBps,
               const std::vector<uint8_t>& videoSeqHeader,
               bool hasAudio, uint32_t audioSampleRate, uint32_t audioBitrateBps,
               const std::vector<uint8_t>& aacUserData,
               uint32_t minFreeDiskGB = 10,
               std::string* outError = nullptr);

    void pushVideo(const EncodedPacket& pkt);
    void pushAudio(const EncodedPacket& pkt);
    bool stop(std::string* outError = nullptr);
    bool isActive() const { return m_active; }
    std::filesystem::path outputPath() const { return m_finalPath; }

private:
    std::mutex m_mutex;
    Microsoft::WRL::ComPtr<IMFSinkWriter> m_writer;
    DWORD m_videoStreamIdx = 0;
    DWORD m_audioStreamIdx = 0;
    bool m_hasAudio = false;
    bool m_active = false;
    bool m_sawKeyFrame = false;
    int64_t m_basePts100ns = -1;
    int64_t m_lastVideoPts = -1;
    int64_t m_lastAudioPts = -1;
    std::filesystem::path m_tmpPath;
    std::filesystem::path m_finalPath;
};

} // namespace zephyrcap
