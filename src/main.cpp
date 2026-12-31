#include "app/IpcServer.hpp"
#include "app/RecorderEngine.hpp"
#include "app/TrayApp.hpp"
#include "core/Config.hpp"
#include "core/Logger.hpp"
#include "encode/Mp4Muxer.hpp"

#include <Windows.h>
#include <mfapi.h>
#include <shellapi.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

using namespace zephyrcap;

namespace {

void attachConsoleForCli() {
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD fileType = (hOut && hOut != INVALID_HANDLE_VALUE) ? GetFileType(hOut) : FILE_TYPE_UNKNOWN;
    if (fileType == FILE_TYPE_DISK || fileType == FILE_TYPE_PIPE) {
        return; // Already redirected by caller (PowerShell / CI)
    }
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* fOut = nullptr;
        FILE* fErr = nullptr;
        freopen_s(&fOut, "CONOUT$", "w", stdout);
        freopen_s(&fErr, "CONOUT$", "w", stderr);
    }
}

std::string wideToUtf8(const wchar_t* w) {
    if (!w || !*w) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string s(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), len - 1, nullptr, nullptr);
    return s;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    bool smokeTest = false;
    bool queryStatus = false;
    bool sendQuit = false;
    uint32_t smokeSeconds = 4;
    std::filesystem::path iniPath = AppConfig::defaultIniPath();
    std::filesystem::path smokeOutput;
    bool overrideCodec = false;
    VideoCodec cliCodec = VideoCodec::HEVC;
    bool overrideAudioMode = false;
    AudioTrackMode cliAudioMode = AudioTrackMode::Separate;
    uint32_t cliWidth = 0;
    uint32_t cliHeight = 0;
    uint32_t cliFps = 0;
    uint32_t cliBitrate = 0;
    bool cliAllowSw = false;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--smoke-test") smokeTest = true;
        else if (arg == L"--status") queryStatus = true;
        else if (arg == L"--quit") sendQuit = true;
        else if (arg == L"--allow-sw-fallback") cliAllowSw = true;
        else if (arg == L"--config" && i + 1 < argc) iniPath = argv[++i];
        else if (arg == L"--output" && i + 1 < argc) smokeOutput = argv[++i];
        else if (arg == L"--codec" && i + 1 < argc) {
            cliCodec = codecFromString(wideToUtf8(argv[++i]), VideoCodec::HEVC);
            overrideCodec = true;
        } else if (arg == L"--audio-mode" && i + 1 < argc) {
            cliAudioMode = audioTrackModeFromString(wideToUtf8(argv[++i]), AudioTrackMode::Separate);
            overrideAudioMode = true;
        } else if (arg == L"--width" && i + 1 < argc) cliWidth = static_cast<uint32_t>(_wtoi(argv[++i]));
        else if (arg == L"--height" && i + 1 < argc) cliHeight = static_cast<uint32_t>(_wtoi(argv[++i]));
        else if (arg == L"--fps" && i + 1 < argc) cliFps = static_cast<uint32_t>(_wtoi(argv[++i]));
        else if (arg == L"--bitrate" && i + 1 < argc) cliBitrate = static_cast<uint32_t>(_wtoi(argv[++i]));
        else if (arg == L"--seconds" && i + 1 < argc) smokeSeconds = static_cast<uint32_t>(_wtoi(argv[++i]));
    }
    if (argv) LocalFree(argv);

    if (queryStatus || sendQuit) {
        attachConsoleForCli();
        std::string resp;
        bool ok = IpcServer::sendCommand(sendQuit ? "QUIT" : "STATUS", resp);
        if (ok) {
            std::printf("%s\n", resp.c_str());
            return 0;
        }
        std::fprintf(stderr, "{\"ok\":false,\"error\":\"ZephyrCap daemon is not running\"}\n");
        return 1;
    }

    auto logPath = iniPath.parent_path() / L"zephyrcap.log";
    Logger::init(logPath);

    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HRESULT hrMf = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    if (FAILED(hrMf)) {
        Logger::error("MFStartup failed.");
        Logger::shutdown();
        if (SUCCEEDED(hrCom)) CoUninitialize();
        return 2;
    }

    AppConfig cfg = AppConfig::loadFromFile(iniPath);
    if (!std::filesystem::exists(iniPath) && !smokeTest) {
        cfg.saveToFile(iniPath);
    }

    if (smokeTest) {
        attachConsoleForCli();
        if (overrideCodec) cfg.codec = cliCodec;
        if (overrideAudioMode) cfg.audioTrackMode = cliAudioMode;
        if (cliWidth > 0 && cliHeight > 0) {
            cfg.resolutionMode = ResolutionMode::Custom;
            cfg.width = cliWidth;
            cfg.height = cliHeight;
        } else {
            cfg.resolutionMode = ResolutionMode::Source;
        }
        if (cliFps > 0) cfg.fps = cliFps;
        if (cliBitrate > 0) cfg.videoBitrateKbps = cliBitrate;
        if (cliAllowSw) cfg.allowSwFallback = true;
        cfg.minFreeDiskGB = 1; // Don't block short smoke-test MP4

        RecorderEngine engine;
        if (!engine.start(cfg)) {
            std::fprintf(stderr, "SMOKE_TEST_FAIL: engine.start() failed.\n");
            MFShutdown();
            Logger::shutdown();
            if (SUCCEEDED(hrCom)) CoUninitialize();
            return 3;
        }

        std::this_thread::sleep_for(std::chrono::seconds(smokeSeconds));
        auto st = engine.status();

        if (smokeOutput.empty()) {
            std::string cs = codecToString(cfg.codec);
            std::wstring wcs(cs.begin(), cs.end());
            smokeOutput = std::filesystem::temp_directory_path() / (L"zephyrcap_smoke_" + wcs + L".mp4");
        }

        std::string saveErr;
        bool saved = engine.saveReplayToPathSync(smokeOutput, &saveErr);
        engine.stop();

        Mp4VerifyResult ver{};
        if (saved) {
            ver = Mp4Muxer::verifyMp4File(smokeOutput);
        }

        std::printf("Adapter: %s (%s)\n", st.adapterName.c_str(), st.muxMode.c_str());
        std::printf("Encoder: %s (codec=%s, hw=%s, zeroCopy=%s)\n",
                    st.encoderName.c_str(), codecToString(st.codec).c_str(),
                    st.encoderHardware ? "true" : "false",
                    st.zeroCopyD3D11 ? "true" : "false");
        std::printf("Desktop: %ux%u @ %uHz -> Target: %ux%u @ %uFPS (%u kbps)\n",
                    st.desktopWidth, st.desktopHeight, st.monitorRefreshHz,
                    st.targetWidth, st.targetHeight, st.targetFps, st.videoBitrateKbps);
        std::printf("Cores:   %s\n", st.coreSummary.c_str());
        std::printf("Audio:   mode=%s, mic=\"%s\", activeTracks=%u [",
                    audioTrackModeToString(st.audioTrackMode).c_str(),
                    st.micDeviceName.empty() ? "none" : st.micDeviceName.c_str(),
                    st.audioTrackCount);
        for (size_t i = 0; i < st.audioTrackNames.size(); ++i) {
            if (i > 0) std::printf(", ");
            std::printf("%s", st.audioTrackNames[i].c_str());
        }
        std::printf("]\n");
        std::printf("Stats:   encoded=%llu, dropped=%llu, audioPkts=%llu, buf=%.2fs, bytes=%zu\n",
                    static_cast<unsigned long long>(st.encodedVideoFrames),
                    static_cast<unsigned long long>(st.droppedVideoFrames),
                    static_cast<unsigned long long>(st.encodedAudioPackets),
                    st.bufferStats.bufferedSeconds,
                    st.bufferStats.totalBytes);
        std::printf("Verify:  saved=%s, valid=%s, mp4=%ux%u, decoded=%u, audioTracks=%u [",
                    saved ? "true" : "false",
                    ver.valid ? "true" : "false",
                    ver.width, ver.height, ver.decodedVideoFrames,
                    ver.audioStreamCount);
        bool allAudioTracksDecoded = (ver.audioStreamCount >= st.audioTrackCount);
        for (size_t i = 0; i < ver.decodedAudioSamplesPerTrack.size(); ++i) {
            if (i > 0) std::printf(", ");
            std::printf("T%zu=%u", i + 1, ver.decodedAudioSamplesPerTrack[i]);
            if (ver.decodedAudioSamplesPerTrack[i] == 0) allAudioTracksDecoded = false;
        }
        std::printf("], err=%s\n", saved ? ver.errorMessage.c_str() : saveErr.c_str());

        std::error_code ec;
        std::filesystem::remove(smokeOutput, ec);

        MFShutdown();
        Logger::shutdown();
        if (SUCCEEDED(hrCom)) CoUninitialize();
        return (saved && ver.valid && allAudioTracksDecoded) ? 0 : 4;
    }

    HANDLE singleInstance = CreateMutexW(nullptr, TRUE, L"Local\\ZephyrCapG16SingleInstance");
    if (singleInstance && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(singleInstance);
        MFShutdown();
        Logger::shutdown();
        if (SUCCEEDED(hrCom)) CoUninitialize();
        return 0;
    }

    RecorderEngine engine;
    if (!engine.start(cfg)) {
        MessageBoxW(nullptr, L"ZephyrCap G16 failed to initialize hardware capture/encoder. See zephyrcap.log.",
                    L"ZephyrCap G16", MB_OK | MB_ICONERROR);
        if (singleInstance) CloseHandle(singleInstance);
        MFShutdown();
        Logger::shutdown();
        if (SUCCEEDED(hrCom)) CoUninitialize();
        return 5;
    }

    TrayApp tray(engine, cfg, iniPath);
    int exitCode = tray.run(hInstance);

    engine.stop();
    if (singleInstance) CloseHandle(singleInstance);
    MFShutdown();
    Logger::shutdown();
    if (SUCCEEDED(hrCom)) CoUninitialize();
    return exitCode;
}
