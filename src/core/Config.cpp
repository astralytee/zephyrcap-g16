#include "core/Config.hpp"
#include "core/HotkeyParser.hpp"

#include <Windows.h>
#include <ShlObj.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace zephyrcap {

namespace {

std::string trim(std::string s) {
    auto isSpace = [](unsigned char ch) { return std::isspace(ch) != 0; };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), [&](unsigned char c) { return !isSpace(c); }));
    s.erase(std::find_if(s.rbegin(), s.rend(), [&](unsigned char c) { return !isSpace(c); }).base(), s.end());
    return s;
}

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool parseBool(const std::string& val, bool fallback) {
    auto low = toLower(trim(val));
    if (low == "1" || low == "true" || low == "yes" || low == "on") return true;
    if (low == "0" || low == "false" || low == "no" || low == "off") return false;
    return fallback;
}

uint32_t parseU32(const std::string& val, uint32_t fallback, uint32_t minV, uint32_t maxV) {
    try {
        unsigned long v = std::stoul(trim(val));
        return std::clamp(static_cast<uint32_t>(v), minV, maxV);
    } catch (...) {
        return fallback;
    }
}

int32_t parseI32(const std::string& val, int32_t fallback, int32_t minV, int32_t maxV) {
    try {
        long v = std::stol(trim(val));
        return std::clamp(static_cast<int32_t>(v), minV, maxV);
    } catch (...) {
        return fallback;
    }
}

std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::string sanitizePrefix(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-') {
            out.push_back(c);
        }
    }
    return out.empty() ? "ZephyrCap" : out;
}

} // namespace

std::string codecToString(VideoCodec c) {
    switch (c) {
        case VideoCodec::HEVC: return "hevc";
        case VideoCodec::H264: return "h264";
        case VideoCodec::AV1: return "av1";
    }
    return "hevc";
}

VideoCodec codecFromString(const std::string& s, VideoCodec fallback) {
    auto low = toLower(trim(s));
    if (low == "hevc" || low == "h265" || low == "h.265") return VideoCodec::HEVC;
    if (low == "h264" || low == "avc" || low == "h.264") return VideoCodec::H264;
    if (low == "av1") return VideoCodec::AV1;
    return fallback;
}

std::string rateControlToString(RateControlMode rc) {
    switch (rc) {
        case RateControlMode::VBR: return "vbr";
        case RateControlMode::CBR: return "cbr";
        case RateControlMode::Quality: return "quality";
    }
    return "vbr";
}

RateControlMode rateControlFromString(const std::string& s, RateControlMode fallback) {
    auto low = toLower(trim(s));
    if (low == "vbr") return RateControlMode::VBR;
    if (low == "cbr") return RateControlMode::CBR;
    if (low == "quality" || low == "cqp") return RateControlMode::Quality;
    return fallback;
}

std::string resolutionModeToString(ResolutionMode m) {
    return (m == ResolutionMode::Source) ? "source" : "custom";
}

ResolutionMode resolutionModeFromString(const std::string& s, ResolutionMode fallback) {
    auto low = toLower(trim(s));
    if (low == "source" || low == "native" || low == "auto") return ResolutionMode::Source;
    if (low == "custom" || low == "preset") return ResolutionMode::Custom;
    return fallback;
}

std::string audioTrackModeToString(AudioTrackMode m) {
    switch (m) {
        case AudioTrackMode::Single: return "single";
        case AudioTrackMode::Separate: return "separate";
        case AudioTrackMode::MixedAndSeparate: return "mixed_and_separate";
    }
    return "separate";
}

AudioTrackMode audioTrackModeFromString(const std::string& s, AudioTrackMode fallback) {
    auto low = toLower(trim(s));
    if (low == "single" || low == "mixed" || low == "combined") return AudioTrackMode::Single;
    if (low == "separate" || low == "multi" || low == "split") return AudioTrackMode::Separate;
    if (low == "mixed_and_separate" || low == "all" || low == "three" || low == "3") return AudioTrackMode::MixedAndSeparate;
    return fallback;
}

std::wstring AppConfig::defaultOutputDir() {
    PWSTR videosPath = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &videosPath)) && videosPath) {
        std::filesystem::path p(videosPath);
        CoTaskMemFree(videosPath);
        return (p / L"ZephyrCap").wstring();
    }
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        return (std::filesystem::path(buf) / L"Videos" / L"ZephyrCap").wstring();
    }
    return L"ZephyrCapClips";
}

std::filesystem::path AppConfig::defaultIniPath() {
    wchar_t exePath[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
        std::filesystem::path p(exePath);
        return p.parent_path() / L"zephyrcap.ini";
    }
    return L"zephyrcap.ini";
}

AppConfig AppConfig::defaultConfig() {
    AppConfig cfg;
    cfg.outputDir = defaultOutputDir();
    return cfg;
}

AppConfig AppConfig::parseIni(const std::string& content, AppConfig cfg) {
    std::istringstream iss(content);
    std::string line;
    while (std::getline(iss, line)) {
        auto commentPos = line.find_first_of(";#");
        if (commentPos != std::string::npos) {
            line.erase(commentPos);
        }
        line = trim(line);
        if (line.empty() || line.front() == '[') continue;

        auto eq = line.find('=');
        if (eq == std::string::npos) continue;

        std::string key = toLower(trim(line.substr(0, eq)));
        std::string val = trim(line.substr(eq + 1));

        if (key == "resolution_mode") cfg.resolutionMode = resolutionModeFromString(val, cfg.resolutionMode);
        else if (key == "width") cfg.width = parseU32(val, cfg.width, 320, 3840) & ~1u;
        else if (key == "height") cfg.height = parseU32(val, cfg.height, 240, 2160) & ~1u;
        else if (key == "fps") cfg.fps = parseU32(val, cfg.fps, 15, 240);
        else if (key == "codec") cfg.codec = codecFromString(val, cfg.codec);
        else if (key == "rate_control") cfg.rateControl = rateControlFromString(val, cfg.rateControl);
        else if (key == "video_kbps") cfg.videoBitrateKbps = parseU32(val, cfg.videoBitrateKbps, 1000, 150000);
        else if (key == "quality_vs_speed") cfg.qualityVsSpeed = parseU32(val, cfg.qualityVsSpeed, 0, 100);
        else if (key == "gop_seconds") cfg.gopSeconds = parseU32(val, cfg.gopSeconds, 1, 5);
        else if (key == "buffer_seconds") cfg.bufferSeconds = parseU32(val, cfg.bufferSeconds, 15, 1200);
        else if (key == "max_buffer_mb") cfg.maxBufferMB = parseU32(val, cfg.maxBufferMB, 256, 16384);
        else if (key == "min_free_disk_gb") cfg.minFreeDiskGB = parseU32(val, cfg.minFreeDiskGB, 1, 100);
        else if (key == "output_dir" && !val.empty()) cfg.outputDir = utf8ToWide(val);
        else if (key == "filename_prefix" && !val.empty()) cfg.filenamePrefix = sanitizePrefix(val);
        else if (key == "capture_audio") cfg.captureAudio = parseBool(val, cfg.captureAudio);
        else if (key == "capture_mic") cfg.captureMic = parseBool(val, cfg.captureMic);
        else if (key == "mic_device") cfg.micDevice = val.empty() ? "default" : val;
        else if (key == "audio_track_mode") cfg.audioTrackMode = audioTrackModeFromString(val, cfg.audioTrackMode);
        else if (key == "audio_kbps") {
            uint32_t ak = parseU32(val, cfg.audioBitrateKbps, 96, 320);
            if (ak <= 144) cfg.audioBitrateKbps = 128;
            else if (ak <= 224) cfg.audioBitrateKbps = 192;
            else if (ak <= 288) cfg.audioBitrateKbps = 256;
            else cfg.audioBitrateKbps = 320;
        }
        else if (key == "system_volume") cfg.systemVolumePct = parseU32(val, cfg.systemVolumePct, 0, 200);
        else if (key == "mic_volume") cfg.micVolumePct = parseU32(val, cfg.micVolumePct, 0, 200);
        else if (key == "mic_noise_gate_db") cfg.micNoiseGateDb = parseI32(val, cfg.micNoiseGateDb, -80, -10);
        else if (key == "play_save_chime") cfg.playSaveChime = parseBool(val, cfg.playSaveChime);
        else if (key == "hotkey_save_replay") cfg.hotkeySaveReplay = HotkeyParser::normalize(val, cfg.hotkeySaveReplay);
        else if (key == "hotkey_pause") cfg.hotkeyPause = HotkeyParser::normalize(val, cfg.hotkeyPause);
        else if (key == "hotkey_record_toggle") cfg.hotkeyRecordToggle = HotkeyParser::normalize(val, cfg.hotkeyRecordToggle);
        else if (key == "hotkey_mic_mute") cfg.hotkeyMicMute = HotkeyParser::normalize(val, cfg.hotkeyMicMute);
        else if (key == "hotkey_open_settings") cfg.hotkeyOpenSettings = HotkeyParser::normalize(val, cfg.hotkeyOpenSettings);
        else if (key == "core_optimizer") cfg.coreOptimizer = parseBool(val, cfg.coreOptimizer);
        else if (key == "mux_auto_recover") cfg.muxAutoRecover = parseBool(val, cfg.muxAutoRecover);
        else if (key == "pause_on_battery") cfg.pauseOnBattery = parseBool(val, cfg.pauseOnBattery);
        else if (key == "start_with_windows") cfg.startWithWindows = parseBool(val, cfg.startWithWindows);
        else if (key == "allow_sw_fallback") cfg.allowSwFallback = parseBool(val, cfg.allowSwFallback);
    }
    return cfg;
}

AppConfig AppConfig::loadFromFile(const std::filesystem::path& path) {
    AppConfig cfg = defaultConfig();
    std::ifstream ifs(path);
    if (!ifs.is_open()) return cfg;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return parseIni(oss.str(), cfg);
}

std::string AppConfig::serializeIni() const {
    std::ostringstream oss;
    oss << "; ZephyrCap G16 Configuration (ASUS ROG Zephyrus G16 GU605CR)\n"
        << "[video]\n"
        << "resolution_mode=" << resolutionModeToString(resolutionMode) << "\n"
        << "width=" << width << "\n"
        << "height=" << height << "\n"
        << "fps=" << fps << "\n"
        << "codec=" << codecToString(codec) << "\n"
        << "rate_control=" << rateControlToString(rateControl) << "\n"
        << "video_kbps=" << videoBitrateKbps << "\n"
        << "quality_vs_speed=" << qualityVsSpeed << "\n"
        << "gop_seconds=" << gopSeconds << "\n"
        << "\n[replay]\n"
        << "buffer_seconds=" << bufferSeconds << "\n"
        << "max_buffer_mb=" << maxBufferMB << "\n"
        << "min_free_disk_gb=" << minFreeDiskGB << "\n"
        << "output_dir=" << wideToUtf8(outputDir) << "\n"
        << "filename_prefix=" << filenamePrefix << "\n"
        << "\n[audio]\n"
        << "capture_audio=" << (captureAudio ? "true" : "false") << "\n"
        << "capture_mic=" << (captureMic ? "true" : "false") << "\n"
        << "mic_device=" << (micDevice.empty() ? "default" : micDevice) << "\n"
        << "audio_track_mode=" << audioTrackModeToString(audioTrackMode) << "\n"
        << "audio_kbps=" << audioBitrateKbps << "\n"
        << "system_volume=" << systemVolumePct << "\n"
        << "mic_volume=" << micVolumePct << "\n"
        << "mic_noise_gate_db=" << micNoiseGateDb << "\n"
        << "play_save_chime=" << (playSaveChime ? "true" : "false") << "\n"
        << "\n[hotkeys]\n"
        << "hotkey_save_replay=" << hotkeySaveReplay << "\n"
        << "hotkey_pause=" << hotkeyPause << "\n"
        << "hotkey_record_toggle=" << hotkeyRecordToggle << "\n"
        << "hotkey_mic_mute=" << hotkeyMicMute << "\n"
        << "hotkey_open_settings=" << hotkeyOpenSettings << "\n"
        << "\n[tuning]\n"
        << "core_optimizer=" << (coreOptimizer ? "true" : "false") << "\n"
        << "mux_auto_recover=" << (muxAutoRecover ? "true" : "false") << "\n"
        << "pause_on_battery=" << (pauseOnBattery ? "true" : "false") << "\n"
        << "start_with_windows=" << (startWithWindows ? "true" : "false") << "\n"
        << "allow_sw_fallback=" << (allowSwFallback ? "true" : "false") << "\n";
    return oss.str();
}

bool AppConfig::saveToFile(const std::filesystem::path& path) const {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    auto tmpPath = path;
    tmpPath += L".tmp";
    {
        std::ofstream ofs(tmpPath, std::ios::trunc | std::ios::binary);
        if (!ofs.is_open()) return false;
        ofs << serializeIni();
        if (!ofs.good()) return false;
    }
    if (!MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmpPath, ec);
        return false;
    }
    return true;
}

bool AppConfig::videoPipelineDiffersFrom(const AppConfig& o) const {
    return resolutionMode != o.resolutionMode ||
           width != o.width ||
           height != o.height ||
           fps != o.fps ||
           codec != o.codec ||
           rateControl != o.rateControl ||
           videoBitrateKbps != o.videoBitrateKbps ||
           qualityVsSpeed != o.qualityVsSpeed ||
           gopSeconds != o.gopSeconds ||
           captureAudio != o.captureAudio ||
           captureMic != o.captureMic ||
           micDevice != o.micDevice ||
           audioTrackMode != o.audioTrackMode ||
           audioBitrateKbps != o.audioBitrateKbps ||
           allowSwFallback != o.allowSwFallback;
}

} // namespace zephyrcap
