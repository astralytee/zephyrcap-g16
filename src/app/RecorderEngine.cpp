#include "app/RecorderEngine.hpp"
#include "core/Logger.hpp"

#include <avrt.h>

#include <algorithm>
#include <cstdio>
#include <sstream>

using Microsoft::WRL::ComPtr;

namespace zephyrcap {

namespace {

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out.push_back(c);
    }
    return out;
}

} // namespace

std::string EngineStatus::toJson() const {
    std::ostringstream oss;
    oss << "{"
        << "\"ok\":true,"
        << "\"running\":" << (running ? "true" : "false") << ","
        << "\"paused\":" << (paused ? "true" : "false") << ","
        << "\"battery_paused\":" << (batteryPaused ? "true" : "false") << ","
        << "\"saving\":" << (saving ? "true" : "false") << ","
        << "\"manual_recording\":" << (manualRecording ? "true" : "false") << ","
        << "\"adapter_name\":\"" << jsonEscape(adapterName) << "\","
        << "\"mux_mode\":\"" << jsonEscape(muxMode) << "\","
        << "\"encoder_name\":\"" << jsonEscape(encoderName) << "\","
        << "\"codec\":\"" << codecToString(codec) << "\","
        << "\"encoder_hardware\":" << (encoderHardware ? "true" : "false") << ","
        << "\"zero_copy_d3d11\":" << (zeroCopyD3D11 ? "true" : "false") << ","
        << "\"desktop_width\":" << desktopWidth << ","
        << "\"desktop_height\":" << desktopHeight << ","
        << "\"monitor_refresh_hz\":" << monitorRefreshHz << ","
        << "\"target_width\":" << targetWidth << ","
        << "\"target_height\":" << targetHeight << ","
        << "\"target_fps\":" << targetFps << ","
        << "\"video_bitrate_kbps\":" << videoBitrateKbps << ","
        << "\"audio_active\":" << (audioActive ? "true" : "false") << ","
        << "\"mic_active\":" << (micActive ? "true" : "false") << ","
        << "\"mic_muted\":" << (micMuted ? "true" : "false") << ","
        << "\"mic_device_name\":\"" << jsonEscape(micDeviceName) << "\","
        << "\"available_mics\":[";
    for (size_t i = 0; i < availableMics.size(); ++i) {
        if (i > 0) oss << ",";
        oss << "\"" << jsonEscape(availableMics[i]) << "\"";
    }
    oss << "],"
        << "\"audio_track_mode\":\"" << audioTrackModeToString(audioTrackMode) << "\","
        << "\"audio_track_count\":" << audioTrackCount << ","
        << "\"audio_track_names\":[";
    for (size_t i = 0; i < audioTrackNames.size(); ++i) {
        if (i > 0) oss << ",";
        oss << "\"" << jsonEscape(audioTrackNames[i]) << "\"";
    }
    oss << "],"
        << "\"core_optimizer\":" << (coreOptimizerEnabled ? "true" : "false") << ","
        << "\"core_summary\":\"" << jsonEscape(coreSummary) << "\","
        << "\"encoded_video_frames\":" << encodedVideoFrames << ","
        << "\"dropped_video_frames\":" << droppedVideoFrames << ","
        << "\"encoded_audio_packets\":" << encodedAudioPackets << ","
        << "\"mux_recoveries\":" << muxRecoveries << ","
        << "\"free_disk_gb\":" << freeDiskGB << ","
        << "\"buffer_seconds\":" << bufferStats.bufferedSeconds << ","
        << "\"target_buffer_seconds\":" << bufferStats.targetSeconds << ","
        << "\"buffer_bytes\":" << bufferStats.totalBytes << ","
        << "\"max_buffer_bytes\":" << bufferStats.maxBytes << ","
        << "\"video_packets\":" << bufferStats.videoPacketCount << ","
        << "\"audio_packets\":" << bufferStats.audioPacketCount
        << "}";
    return oss.str();
}

RecorderEngine::RecorderEngine() {
    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

RecorderEngine::~RecorderEngine() {
    stop();
    if (m_saveThread.joinable()) {
        m_saveThread.join();
    }
    if (m_stopEvent) {
        CloseHandle(m_stopEvent);
        m_stopEvent = nullptr;
    }
}

bool RecorderEngine::initVideoPipeline() {
    if (!m_d3d.init()) {
        Logger::error("RecorderEngine: D3D11Context init failed.");
        return false;
    }

    if (m_cfg.resolutionMode == ResolutionMode::Source) {
        m_activeWidth = m_d3d.desktopWidth() & ~1u;
        m_activeHeight = m_d3d.desktopHeight() & ~1u;
    } else {
        m_activeWidth = std::clamp(m_cfg.width, 320u, 3840u) & ~1u;
        m_activeHeight = std::clamp(m_cfg.height, 240u, 2160u) & ~1u;
    }

    if (!m_dupl.init(m_d3d.device(), m_d3d.primaryOutput())) {
        Logger::error("RecorderEngine: DesktopDuplicator init failed.");
        m_d3d.shutdown();
        return false;
    }

    if (!m_scaler.init(m_d3d.device(), m_d3d.context(),
                       m_d3d.desktopWidth(), m_d3d.desktopHeight(),
                       m_activeWidth, m_activeHeight)) {
        Logger::error("RecorderEngine: VideoScaler init failed.");
        m_dupl.shutdown();
        m_d3d.shutdown();
        return false;
    }

    VideoEncoderConfig encCfg{};
    encCfg.codec = m_cfg.codec;
    encCfg.rateControl = m_cfg.rateControl;
    encCfg.width = m_activeWidth;
    encCfg.height = m_activeHeight;
    encCfg.fps = m_cfg.fps;
    encCfg.bitrateKbps = m_cfg.videoBitrateKbps;
    encCfg.qualityVsSpeed = m_cfg.qualityVsSpeed;
    encCfg.gopSeconds = m_cfg.gopSeconds;
    encCfg.adapterVendorId = m_d3d.adapterVendorId();
    encCfg.allowSoftwareFallback = m_cfg.allowSwFallback;

    if (!m_videoEnc.init(encCfg, m_d3d.dxgiDeviceManager(), &m_replayBuffer, &m_coreOpt)) {
        Logger::error("RecorderEngine: VideoEncoder init failed.");
        m_scaler.shutdown();
        m_dupl.shutdown();
        m_d3d.shutdown();
        return false;
    }
    return true;
}

void RecorderEngine::shutdownVideoPipeline() {
    m_videoEnc.shutdown();
    m_scaler.shutdown();
    m_dupl.shutdown();
    m_d3d.shutdown();
}

bool RecorderEngine::recoverVideoPipeline() {
    Logger::warn("RecorderEngine: Display/MUX change detected (DXGI_ERROR_ACCESS_LOST); re-initializing pipeline...");
    shutdownVideoPipeline();
    for (int attempt = 0; attempt < 20 && m_running.load(std::memory_order_acquire); ++attempt) {
        if (WaitForSingleObject(m_stopEvent, 250) == WAIT_OBJECT_0) {
            return false;
        }
        if (initVideoPipeline()) {
            m_muxRecoveries.fetch_add(1, std::memory_order_relaxed);
            m_videoEnc.requestKeyFrame();
            Logger::info("RecorderEngine: Pipeline recovered after MUX/display switch.");
            return true;
        }
    }
    return false;
}

bool RecorderEngine::start(const AppConfig& cfg) {
    stop();
    {
        std::lock_guard<std::mutex> lock(m_cfgMutex);
        m_cfg = cfg;
    }
    m_paused.store(false, std::memory_order_release);
    m_batteryPaused.store(false, std::memory_order_release);

    m_coreOpt.configureSelfProcess(m_cfg.coreOptimizer);

    m_replayBuffer.clear();
    m_replayBuffer.configure(m_cfg.bufferSeconds, static_cast<size_t>(m_cfg.maxBufferMB) * 1024ull * 1024ull);

    if (!initVideoPipeline()) {
        return false;
    }

    m_audioInitialized = false;
    m_audioPipelines.clear();
    m_availableMics = AudioCapture::enumerateCaptureDevices();
    if (m_cfg.captureAudio || m_cfg.captureMic) {
        if (m_audioCap.init(m_cfg.captureAudio, m_cfg.captureMic, m_cfg.micDevice, m_cfg.systemVolumePct, m_cfg.micVolumePct, m_cfg.micNoiseGateDb)) {
            const bool hasSys = m_audioCap.hasSystem();
            const bool hasMic = m_audioCap.hasMic();

            auto addTrack = [&](AudioTrackRole role, const char* name) {
                auto enc = std::make_unique<AacEncoder>();
                uint32_t idx = static_cast<uint32_t>(m_audioPipelines.size());
                if (enc->init(m_audioCap.sampleRate(), m_cfg.audioBitrateKbps, &m_replayBuffer, idx, name)) {
                    AudioTrackPipeline pipe{};
                    pipe.role = role;
                    pipe.name = name;
                    pipe.encoder = std::move(enc);
                    m_audioPipelines.push_back(std::move(pipe));
                }
            };

            if (hasSys && hasMic) {
                switch (m_cfg.audioTrackMode) {
                    case AudioTrackMode::Single:
                        addTrack(AudioTrackRole::Mixed, "Mixed Audio");
                        break;
                    case AudioTrackMode::Separate:
                        addTrack(AudioTrackRole::System, "System Audio");
                        addTrack(AudioTrackRole::Mic, "Microphone");
                        break;
                    case AudioTrackMode::MixedAndSeparate:
                        addTrack(AudioTrackRole::Mixed, "Mixed Audio");
                        addTrack(AudioTrackRole::System, "System Audio");
                        addTrack(AudioTrackRole::Mic, "Microphone");
                        break;
                }
            } else if (hasSys) {
                addTrack(AudioTrackRole::System, "System Audio");
            } else if (hasMic) {
                addTrack(AudioTrackRole::Mic, "Microphone");
            }

            if (!m_audioPipelines.empty()) {
                m_audioInitialized = m_audioCap.start();
                if (!m_audioInitialized) {
                    m_audioPipelines.clear();
                    m_audioCap.shutdown();
                }
            } else {
                m_audioCap.shutdown();
            }
        }
    }

    ResetEvent(m_stopEvent);
    m_sessionStartQpc100ns = FramePacer::queryQpcNow100ns();
    m_running.store(true, std::memory_order_release);

    m_videoThread = std::thread(&RecorderEngine::videoCaptureLoop, this);
    if (m_audioInitialized) {
        m_audioThread = std::thread(&RecorderEngine::audioCaptureLoop, this);
    }

    Logger::info("RecorderEngine started.");
    return true;
}

void RecorderEngine::stop() {
    if (m_manualRecorder.isActive()) {
        stopManualRecording();
    }

    m_running.store(false, std::memory_order_release);
    if (m_stopEvent) {
        SetEvent(m_stopEvent);
    }

    if (m_videoThread.joinable()) m_videoThread.join();
    if (m_audioThread.joinable()) m_audioThread.join();

    for (auto& pipe : m_audioPipelines) {
        if (pipe.encoder) pipe.encoder->shutdown();
    }
    m_audioPipelines.clear();
    m_audioCap.shutdown();
    m_audioInitialized = false;

    shutdownVideoPipeline();
}

bool RecorderEngine::reloadConfig(const AppConfig& newCfg) {
    bool needsRestart = false;
    {
        std::lock_guard<std::mutex> lock(m_cfgMutex);
        needsRestart = !m_running.load(std::memory_order_acquire) || m_cfg.videoPipelineDiffersFrom(newCfg);
        if (!needsRestart) {
            m_cfg = newCfg;
        }
    }

    if (needsRestart) {
        Logger::info("RecorderEngine: Video/audio pipeline config changed; performing live restart.");
        return start(newCfg);
    }

    // Hot-apply non-disruptive settings immediately
    m_replayBuffer.configure(newCfg.bufferSeconds, static_cast<size_t>(newCfg.maxBufferMB) * 1024ull * 1024ull);
    m_audioCap.setVolumes(newCfg.systemVolumePct, newCfg.micVolumePct, newCfg.micNoiseGateDb);
    if (!newCfg.pauseOnBattery) {
        m_batteryPaused.store(false, std::memory_order_release);
    }
    Logger::info("RecorderEngine: Hot-reloaded config without interrupting capture.");
    return true;
}

void RecorderEngine::setPaused(bool paused) {
    bool prev = m_paused.exchange(paused, std::memory_order_acq_rel);
    if (prev != paused) {
        if (!paused) {
            m_videoEnc.requestKeyFrame();
        }
        Logger::info(paused ? "RecorderEngine paused." : "RecorderEngine resumed.");
    }
}

void RecorderEngine::setMicMuted(bool muted) {
    m_audioCap.setMicMuted(muted);
    Logger::info(muted ? "Microphone muted." : "Microphone unmuted.");
}

bool RecorderEngine::startManualRecording(std::string* outError) {
    if (!m_running.load(std::memory_order_acquire)) {
        if (outError) *outError = "Recorder is not running.";
        return false;
    }
    if (m_manualRecorder.isActive()) {
        if (outError) *outError = "Manual recording already active.";
        return false;
    }

    std::vector<ManualAudioTrackConfig> audioTracks;
    if (m_audioInitialized) {
        for (const auto& pipe : m_audioPipelines) {
            if (!pipe.encoder) continue;
            ManualAudioTrackConfig tc{};
            tc.name = pipe.name;
            tc.sampleRate = pipe.encoder->sampleRate();
            tc.channels = 2;
            tc.bitrateBps = pipe.encoder->bitrateKbps() * 1000u;
            tc.aacUserData = pipe.encoder->userData();
            audioTracks.push_back(std::move(tc));
        }
    }

    auto path = generateClipPath("_REC");
    bool ok = m_manualRecorder.start(
        path,
        m_cfg.codec, m_activeWidth, m_activeHeight, m_cfg.fps, m_cfg.videoBitrateKbps * 1000u,
        m_videoEnc.sequenceHeader(),
        audioTracks,
        m_cfg.minFreeDiskGB,
        outError);

    if (!ok) return false;

    m_videoEnc.setSecondaryPacketSink([this](const EncodedPacket& pkt) {
        m_manualRecorder.pushVideo(pkt);
    });
    if (m_audioInitialized) {
        for (size_t i = 0; i < m_audioPipelines.size(); ++i) {
            if (m_audioPipelines[i].encoder) {
                m_audioPipelines[i].encoder->setSecondaryPacketSink([this, i](const EncodedPacket& pkt) {
                    m_manualRecorder.pushAudio(i, pkt);
                });
            }
        }
    }
    m_videoEnc.requestKeyFrame();
    Logger::info("Manual recording started.");
    return true;
}

bool RecorderEngine::stopManualRecording(std::filesystem::path* outPath, std::string* outError) {
    m_videoEnc.setSecondaryPacketSink(nullptr);
    for (auto& pipe : m_audioPipelines) {
        if (pipe.encoder) pipe.encoder->setSecondaryPacketSink(nullptr);
    }
    if (!m_manualRecorder.isActive()) {
        if (outError) *outError = "No active manual recording.";
        return false;
    }
    if (outPath) *outPath = m_manualRecorder.outputPath();
    bool ok = m_manualRecorder.stop(outError);
    if (ok) Logger::info("Manual recording finalized.");
    return ok;
}

void RecorderEngine::videoCaptureLoop() {
    if (m_cfg.coreOptimizer) {
        m_coreOpt.pinThreadToCaptureCore();
    }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);

    FramePacer pacer(m_cfg.fps);
    const int64_t frameDur100ns = pacer.frameInterval100ns();
    // At 240 FPS (4.16ms budget), NEVER block 8ms inside AcquireNextFrame!
    const UINT acquireTimeoutMs = (m_cfg.fps >= 120) ? 0u : ((m_cfg.fps == m_d3d.monitorRefreshHz()) ? 4u : 0u);

    uint64_t tickCount = 0;
    uint64_t idleSeedTicks = 0;
    uint64_t acquiredCount = 0;
    uint64_t reusedCount = 0;
    uint64_t submittedCount = 0;
    const uint64_t powerCheckInterval = static_cast<uint64_t>(m_cfg.fps) * 5ull;

    while (m_running.load(std::memory_order_acquire)) {
        if (!pacer.waitNextFrame(m_stopEvent)) {
            break;
        }

        ++tickCount;
        if (m_cfg.pauseOnBattery && powerCheckInterval > 0 && (tickCount % powerCheckInterval) == 0) {
            SYSTEM_POWER_STATUS sps{};
            if (GetSystemPowerStatus(&sps)) {
                bool onBattery = (sps.ACLineStatus == 0);
                m_batteryPaused.store(onBattery, std::memory_order_release);
            }
        }

        if (m_paused.load(std::memory_order_acquire) || m_batteryPaused.load(std::memory_order_acquire)) {
            continue;
        }

        int64_t pts100ns = FramePacer::queryQpcNow100ns() - m_sessionStartQpc100ns;
        if (pts100ns < 0) pts100ns = 0;

        ComPtr<ID3D11Texture2D> desktopTex;
        UINT timeout = m_scaler.hasLastFrame() ? acquireTimeoutMs : 16u;
        AcquireStatus acq = m_dupl.acquireFrame(timeout, desktopTex);

        if (acq == AcquireStatus::AccessLost) {
            if (m_cfg.muxAutoRecover && recoverVideoPipeline()) {
                pacer.reset();
                continue;
            }
            Sleep(50);
            continue;
        }

        ComPtr<IMFSample> sample;
        if (acq == AcquireStatus::NewFrame && desktopTex) {
            ++acquiredCount;
            sample = m_scaler.scaleToSample(desktopTex.Get(), pts100ns, frameDur100ns);
            m_dupl.releaseFrame();
        } else {
            if (!m_scaler.hasLastFrame()) {
                ++idleSeedTicks;
                if (idleSeedTicks >= 10) {
                    m_scaler.seedInitialFrameFromDesktop(m_d3d.desktopWidth(), m_d3d.desktopHeight());
                }
            }
            if (m_scaler.hasLastFrame()) {
                ++reusedCount;
                sample = m_scaler.reuseLastFrameSample(pts100ns, frameDur100ns);
            }
        }

        if (sample) {
            if (m_videoEnc.submitSample(sample.Get())) {
                ++submittedCount;
            }
        }
    }

    char summary[256];
    std::snprintf(summary, sizeof(summary),
                  "VideoCaptureLoop finished: ticks=%llu acquired=%llu reused=%llu submitted=%llu encoded=%llu dropped=%llu",
                  static_cast<unsigned long long>(tickCount),
                  static_cast<unsigned long long>(acquiredCount),
                  static_cast<unsigned long long>(reusedCount),
                  static_cast<unsigned long long>(submittedCount),
                  static_cast<unsigned long long>(m_videoEnc.encodedFrames()),
                  static_cast<unsigned long long>(m_videoEnc.droppedFrames()));
    Logger::info(summary);
}

void RecorderEngine::audioCaptureLoop() {
    if (m_cfg.coreOptimizer) {
        m_coreOpt.pinThreadToCaptureCore();
    }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

    DWORD taskIdx = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Audio", &taskIdx);

    bool wantSys = false;
    bool wantMic = false;
    bool wantMixed = false;
    for (const auto& pipe : m_audioPipelines) {
        if (pipe.role == AudioTrackRole::System) wantSys = true;
        else if (pipe.role == AudioTrackRole::Mic) wantMic = true;
        else if (pipe.role == AudioTrackRole::Mixed) wantMixed = true;
    }

    std::vector<int16_t> sysPcm;
    std::vector<int16_t> micPcm;
    std::vector<int16_t> mixedPcm;
    while (m_running.load(std::memory_order_acquire)) {
        if (WaitForSingleObject(m_stopEvent, 10) == WAIT_OBJECT_0) {
            break;
        }
        if (m_paused.load(std::memory_order_acquire) || m_batteryPaused.load(std::memory_order_acquire)) {
            m_audioCap.discardPending();
            continue;
        }

        uint32_t frames = 0;
        if (m_audioCap.readSeparatePcm16(sysPcm, micPcm, mixedPcm, frames, wantSys, wantMic, wantMixed) && frames > 0) {
            int64_t pts100ns = FramePacer::queryQpcNow100ns() - m_sessionStartQpc100ns;
            if (pts100ns < 0) pts100ns = 0;
            for (auto& pipe : m_audioPipelines) {
                if (!pipe.encoder) continue;
                if (pipe.role == AudioTrackRole::System && !sysPcm.empty()) {
                    pipe.encoder->encodePcm16(sysPcm.data(), frames, pts100ns);
                } else if (pipe.role == AudioTrackRole::Mic && !micPcm.empty()) {
                    pipe.encoder->encodePcm16(micPcm.data(), frames, pts100ns);
                } else if (pipe.role == AudioTrackRole::Mixed && !mixedPcm.empty()) {
                    pipe.encoder->encodePcm16(mixedPcm.data(), frames, pts100ns);
                }
            }
        }
    }

    if (mmcss) {
        AvRevertMmThreadCharacteristics(mmcss);
    }
}

std::filesystem::path RecorderEngine::generateClipPath(const std::string& suffix) const {
    SYSTEMTIME st{};
    GetLocalTime(&st);

    std::lock_guard<std::mutex> lock(m_cfgMutex);
    std::wstring prefix(m_cfg.filenamePrefix.begin(), m_cfg.filenamePrefix.end());
    if (prefix.empty()) prefix = L"ZephyrCap";
    std::wstring wsuffix(suffix.begin(), suffix.end());

    wchar_t name[160];
    std::swprintf(name, ARRAYSIZE(name), L"%ls_%04u%02u%02u_%02u%02u%02u%ls.mp4",
                  prefix.c_str(), st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                  wsuffix.c_str());

    return std::filesystem::path(m_cfg.outputDir) / name;
}

bool RecorderEngine::saveReplayToPathSync(const std::filesystem::path& outputPath, std::string* outError) {
    ReplaySnapshot snap = m_replayBuffer.snapshot();
    uint32_t minFreeGB = 10;
    {
        std::lock_guard<std::mutex> lock(m_cfgMutex);
        minFreeGB = m_cfg.minFreeDiskGB;
    }
    return Mp4Muxer::writeSnapshotToMp4(snap, outputPath, minFreeGB, outError);
}

bool RecorderEngine::saveReplayAsync(SaveCallback callback) {
    if (m_saving.exchange(true, std::memory_order_acq_rel)) {
        return false;
    }

    ReplaySnapshot snap = m_replayBuffer.snapshot();
    auto outPath = generateClipPath();
    uint32_t minFreeGB = 10;
    bool coreOpt = true;
    {
        std::lock_guard<std::mutex> lock(m_cfgMutex);
        minFreeGB = m_cfg.minFreeDiskGB;
        coreOpt = m_cfg.coreOptimizer;
    }

    std::lock_guard<std::mutex> lock(m_saveMutex);
    if (m_saveThread.joinable()) {
        m_saveThread.join();
    }

    m_saveThread = std::thread([this, snap = std::move(snap), outPath, minFreeGB, coreOpt, cb = std::move(callback)]() {
        if (coreOpt) {
            m_coreOpt.pinThreadToBackgroundCore();
        }
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
        CoreOptimizer::enableThreadEcoQoS();

        std::string err;
        bool ok = Mp4Muxer::writeSnapshotToMp4(snap, outPath, minFreeGB, &err);

        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
        m_saving.store(false, std::memory_order_release);

        if (cb) {
            cb(ok, outPath, err);
        }
    });
    return true;
}

EngineStatus RecorderEngine::status() const {
    std::lock_guard<std::mutex> lock(m_cfgMutex);
    EngineStatus st{};
    st.running = m_running.load(std::memory_order_acquire);
    st.paused = m_paused.load(std::memory_order_acquire);
    st.batteryPaused = m_batteryPaused.load(std::memory_order_acquire);
    st.saving = m_saving.load(std::memory_order_acquire);
    st.manualRecording = m_manualRecorder.isActive();
    st.adapterName = m_d3d.adapterName();
    st.muxMode = m_d3d.muxModeString();
    st.encoderName = m_videoEnc.encoderName();
    st.codec = m_cfg.codec;
    st.encoderHardware = m_videoEnc.isHardware();
    st.zeroCopyD3D11 = m_videoEnc.isD3D11ZeroCopy();
    st.desktopWidth = m_d3d.desktopWidth();
    st.desktopHeight = m_d3d.desktopHeight();
    st.monitorRefreshHz = m_d3d.monitorRefreshHz();
    st.targetWidth = m_activeWidth;
    st.targetHeight = m_activeHeight;
    st.targetFps = m_cfg.fps;
    st.videoBitrateKbps = m_cfg.videoBitrateKbps;
    st.audioActive = m_audioInitialized;
    st.micActive = m_audioCap.hasMic();
    st.micMuted = m_audioCap.isMicMuted();
    st.micDeviceName = m_audioCap.micDeviceName();
    st.availableMics = m_availableMics;
    st.audioTrackMode = m_cfg.audioTrackMode;
    st.audioTrackCount = static_cast<uint32_t>(m_audioPipelines.size());
    st.audioTrackNames.reserve(m_audioPipelines.size());
    uint64_t totalAudioPkts = 0;
    for (const auto& pipe : m_audioPipelines) {
        st.audioTrackNames.push_back(pipe.name);
        if (pipe.encoder) totalAudioPkts += pipe.encoder->encodedPackets();
    }
    st.coreOptimizerEnabled = m_cfg.coreOptimizer;
    st.coreSummary = m_coreOpt.summaryString();
    st.encodedVideoFrames = m_videoEnc.encodedFrames();
    st.droppedVideoFrames = m_videoEnc.droppedFrames();
    st.encodedAudioPackets = totalAudioPkts;
    st.muxRecoveries = m_muxRecoveries.load(std::memory_order_relaxed);
    st.freeDiskGB = Mp4Muxer::queryFreeDiskGB(m_cfg.outputDir);
    st.bufferStats = m_replayBuffer.stats();
    return st;
}

} // namespace zephyrcap
