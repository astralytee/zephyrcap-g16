#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace zephyrcap {

enum class VideoCodec : uint32_t {
    HEVC = 0,
    H264 = 1,
    AV1 = 2,
};

enum class RateControlMode : uint32_t {
    VBR = 0,     // Peak-Constrained VBR
    CBR = 1,     // Constant Bitrate
    Quality = 2, // Quality-driven VBR
};

enum class ResolutionMode : uint32_t {
    Source = 0, // Native panel resolution (2560x1600 on Zephyrus G16)
    Custom = 1, // Explicit width x height (e.g., 2560x1280, 2560x1440, 1920x1080)
};

enum class AudioTrackMode : uint32_t {
    Single = 0,           // 1 mixed stereo track (System + Mic)
    Separate = 1,         // 2 separate tracks: Track 1 = System Audio, Track 2 = Microphone
    MixedAndSeparate = 2, // 3 tracks: Track 1 = Mixed, Track 2 = System Audio, Track 3 = Microphone
};

std::string codecToString(VideoCodec c);
VideoCodec codecFromString(const std::string& s, VideoCodec fallback = VideoCodec::HEVC);
std::string rateControlToString(RateControlMode rc);
RateControlMode rateControlFromString(const std::string& s, RateControlMode fallback = RateControlMode::VBR);
std::string resolutionModeToString(ResolutionMode m);
ResolutionMode resolutionModeFromString(const std::string& s, ResolutionMode fallback = ResolutionMode::Source);
std::string audioTrackModeToString(AudioTrackMode m);
AudioTrackMode audioTrackModeFromString(const std::string& s, AudioTrackMode fallback = AudioTrackMode::Separate);

struct AppConfig {
    // Video
    ResolutionMode resolutionMode = ResolutionMode::Source;
    uint32_t width = 2560;
    uint32_t height = 1600;
    uint32_t fps = 240;                // 15..240
    VideoCodec codec = VideoCodec::HEVC;
    RateControlMode rateControl = RateControlMode::VBR;
    uint32_t videoBitrateKbps = 35000; // 1000..150000
    uint32_t qualityVsSpeed = 15;      // 0..100 (15 = P1/P2 fast 240fps)
    uint32_t gopSeconds = 2;           // 1..5

    // Replay & Storage
    uint32_t bufferSeconds = 300;      // 15..1200 (up to 20 minutes)
    uint32_t maxBufferMB = 6144;       // 256..16384 MB (32 GB LPDDR5X host)
    uint32_t minFreeDiskGB = 10;       // 1..100 GB free-space guard
    std::wstring outputDir;            // Default: %USERPROFILE%\Videos\ZephyrCap
    std::string filenamePrefix = "ZephyrCap";

    // Audio
    bool captureAudio = true;
    bool captureMic = true;
    std::string micDevice = "Microphone Array"; // "default" or device friendly name / substring
    AudioTrackMode audioTrackMode = AudioTrackMode::Separate;
    uint32_t audioBitrateKbps = 192;   // 128, 192, 256, 320
    uint32_t systemVolumePct = 100;    // 0..200
    uint32_t micVolumePct = 100;       // 0..200
    int32_t micNoiseGateDb = -80;      // -80 (off) .. -10 dB
    bool playSaveChime = true;

    // Hotkeys (non-conflicting with NVIDIA App defaults Alt+Z / Alt+F9)
    std::string hotkeySaveReplay = "Alt+F10";
    std::string hotkeyPause = "Ctrl+Alt+F9";
    std::string hotkeyRecordToggle = "Ctrl+Alt+F8";
    std::string hotkeyMicMute = "Ctrl+Alt+M";
    std::string hotkeyOpenSettings = "Ctrl+Alt+Z";

    // Zephyrus G16 Tuning
    bool coreOptimizer = true;
    bool muxAutoRecover = true;
    bool pauseOnBattery = false;
    bool startWithWindows = false;
    bool allowSwFallback = false;

    static AppConfig defaultConfig();
    static std::filesystem::path defaultIniPath();
    static std::wstring defaultOutputDir();

    static AppConfig loadFromFile(const std::filesystem::path& path);
    static AppConfig parseIni(const std::string& content, AppConfig base = defaultConfig());
    bool saveToFile(const std::filesystem::path& path) const;
    std::string serializeIni() const;

    bool videoPipelineDiffersFrom(const AppConfig& other) const;
};

} // namespace zephyrcap
