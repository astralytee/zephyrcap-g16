#pragma once

#include <Windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace zephyrcap {

// Dual WASAPI capture: System Loopback (games + Discord) + optional Microphone,
// outputting frame-locked stereo int16 PCM per source (and optional mixed PCM)
// with live gain, mute, and RMS noise gate.
class AudioCapture {
public:
    AudioCapture() = default;
    ~AudioCapture();

    bool init(bool captureSystem, bool captureMic,
              const std::string& micDevicePref = "Microphone Array",
              uint32_t sysVolPct = 100, uint32_t micVolPct = 100, int32_t micNoiseGateDb = -80);
    bool start();
    void shutdown();

    static std::vector<std::string> enumerateCaptureDevices();

    void setVolumes(uint32_t sysVolPct, uint32_t micVolPct, int32_t micNoiseGateDb);
    void setMicMuted(bool muted) { m_micMuted.store(muted, std::memory_order_release); }
    bool isMicMuted() const { return m_micMuted.load(std::memory_order_acquire); }

    // Drains WASAPI buffers and emits synchronized int16 stereo PCM for requested tracks.
    bool readSeparatePcm16(std::vector<int16_t>& outSysPcm,
                           std::vector<int16_t>& outMicPcm,
                           std::vector<int16_t>& outMixedPcm,
                           uint32_t& outFrames,
                           bool wantSys,
                           bool wantMic,
                           bool wantMixed);

    // Discards queued WASAPI packets (e.g., while paused).
    void discardPending();

    uint32_t sampleRate() const { return m_sampleRate; }
    bool hasSystem() const { return m_sysClient != nullptr; }
    bool hasMic() const { return m_micClient != nullptr; }
    const std::string& micDeviceName() const { return m_micDeviceName; }

private:
    struct StreamInfo {
        uint32_t sampleRate = 48000;
        uint32_t channels = 2;
        uint32_t bitsPerSample = 32;
        bool isFloat = true;
    };

    bool initEndpoint(bool isLoopback,
                      const std::string& preferredName,
                      Microsoft::WRL::ComPtr<IAudioClient>& client,
                      Microsoft::WRL::ComPtr<IAudioCaptureClient>& capture,
                      StreamInfo& info,
                      std::string* outFriendlyName = nullptr);
    static void drainToStereoFloat(IAudioCaptureClient* cap, const StreamInfo& info,
                                   uint32_t targetRate, std::deque<float>& outQueue);

    Microsoft::WRL::ComPtr<IAudioClient> m_sysClient;
    Microsoft::WRL::ComPtr<IAudioCaptureClient> m_sysCapture;
    StreamInfo m_sysInfo{};

    Microsoft::WRL::ComPtr<IAudioClient> m_micClient;
    Microsoft::WRL::ComPtr<IAudioCaptureClient> m_micCapture;
    StreamInfo m_micInfo{};
    std::string m_micDeviceName;

    uint32_t m_sampleRate = 48000;
    std::atomic<float> m_sysGain{ 1.0f };
    std::atomic<float> m_micGain{ 1.0f };
    std::atomic<float> m_micGateRms{ 0.0f };
    std::atomic<bool> m_micMuted{ false };

    std::deque<float> m_sysQueue;
    std::deque<float> m_micQueue;
    std::vector<float> m_sysBlock;
    std::vector<float> m_micBlock;
};

} // namespace zephyrcap
