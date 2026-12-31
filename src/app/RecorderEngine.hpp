#pragma once

#include "capture/AudioCapture.hpp"
#include "capture/D3D11Context.hpp"
#include "capture/DesktopDuplicator.hpp"
#include "capture/VideoScaler.hpp"
#include "core/Config.hpp"
#include "core/CoreOptimizer.hpp"
#include "core/FramePacer.hpp"
#include "core/ReplayBuffer.hpp"
#include "encode/AacEncoder.hpp"
#include "encode/Mp4Muxer.hpp"
#include "encode/VideoEncoder.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace zephyrcap {

struct EngineStatus {
    bool running = false;
    bool paused = false;
    bool batteryPaused = false;
    bool saving = false;
    bool manualRecording = false;
    std::string adapterName;
    std::string muxMode;
    std::string encoderName;
    VideoCodec codec = VideoCodec::HEVC;
    bool encoderHardware = false;
    bool zeroCopyD3D11 = false;
    uint32_t desktopWidth = 0;
    uint32_t desktopHeight = 0;
    uint32_t monitorRefreshHz = 0;
    uint32_t targetWidth = 2560;
    uint32_t targetHeight = 1600;
    uint32_t targetFps = 240;
    uint32_t videoBitrateKbps = 35000;
    bool audioActive = false;
    bool micActive = false;
    bool micMuted = false;
    std::string micDeviceName;
    std::vector<std::string> availableMics;
    AudioTrackMode audioTrackMode = AudioTrackMode::Separate;
    uint32_t audioTrackCount = 0;
    std::vector<std::string> audioTrackNames;
    bool coreOptimizerEnabled = true;
    std::string coreSummary;
    uint64_t encodedVideoFrames = 0;
    uint64_t droppedVideoFrames = 0;
    uint64_t encodedAudioPackets = 0;
    uint64_t muxRecoveries = 0;
    double freeDiskGB = -1.0;
    ReplayBufferStats bufferStats{};

    std::string toJson() const;
};

class RecorderEngine {
public:
    RecorderEngine();
    ~RecorderEngine();

    bool start(const AppConfig& cfg);
    void stop();
    bool reloadConfig(const AppConfig& newCfg);

    void setPaused(bool paused);
    bool isPaused() const { return m_paused.load(std::memory_order_acquire); }
    bool isRunning() const { return m_running.load(std::memory_order_acquire); }
    bool isSaving() const { return m_saving.load(std::memory_order_acquire); }
    bool isManualRecording() const { return m_manualRecorder.isActive(); }

    void setMicMuted(bool muted);
    bool isMicMuted() const { return m_audioCap.isMicMuted(); }

    bool startManualRecording(std::string* outError = nullptr);
    bool stopManualRecording(std::filesystem::path* outPath = nullptr, std::string* outError = nullptr);

    bool saveReplayToPathSync(const std::filesystem::path& outputPath, std::string* outError = nullptr);

    using SaveCallback = std::function<void(bool success, const std::filesystem::path& path, const std::string& error)>;
    bool saveReplayAsync(SaveCallback callback = nullptr);

    std::filesystem::path generateClipPath(const std::string& suffix = "") const;
    EngineStatus status() const;
    const AppConfig& config() const { return m_cfg; }
    const CoreOptimizer* coreOptimizer() const { return &m_coreOpt; }

private:
    bool initVideoPipeline();
    void shutdownVideoPipeline();
    bool recoverVideoPipeline();

    void videoCaptureLoop();
    void audioCaptureLoop();

    mutable std::mutex m_cfgMutex;
    AppConfig m_cfg{};
    uint32_t m_activeWidth = 2560;
    uint32_t m_activeHeight = 1600;

    CoreOptimizer m_coreOpt;
    ReplayBuffer m_replayBuffer;
    D3D11Context m_d3d;
    DesktopDuplicator m_dupl;
    VideoScaler m_scaler;
    VideoEncoder m_videoEnc;
    AudioCapture m_audioCap;
    enum class AudioTrackRole : uint32_t { Mixed = 0, System = 1, Mic = 2 };
    struct AudioTrackPipeline {
        AudioTrackRole role = AudioTrackRole::Mixed;
        std::string name;
        std::unique_ptr<AacEncoder> encoder;
    };
    std::vector<AudioTrackPipeline> m_audioPipelines;
    ManualMp4Recorder m_manualRecorder;

    HANDLE m_stopEvent = nullptr;
    std::atomic<bool> m_running{ false };
    std::atomic<bool> m_paused{ false };
    std::atomic<bool> m_batteryPaused{ false };
    std::atomic<bool> m_saving{ false };
    std::atomic<uint64_t> m_muxRecoveries{ 0 };
    int64_t m_sessionStartQpc100ns = 0;

    std::thread m_videoThread;
    std::thread m_audioThread;
    std::thread m_saveThread;
    std::mutex m_saveMutex;
    bool m_audioInitialized = false;
    std::vector<std::string> m_availableMics;
};

} // namespace zephyrcap
