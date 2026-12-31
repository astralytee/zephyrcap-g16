#pragma once

#include <Windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <vector>

namespace zephyrcap {

// Dual WASAPI capture: System Loopback (games + Discord) + optional Microphone,
// mixed in stereo float32 with live gain, mute, and RMS noise gate, outputting int16 PCM.
class AudioCapture {
public:
    AudioCapture() = default;
    ~AudioCapture();

    bool init(bool captureMic, uint32_t sysVolPct = 100, uint32_t micVolPct = 100, int32_t micNoiseGateDb = -80);
    bool start();
    void shutdown();

    void setVolumes(uint32_t sysVolPct, uint32_t micVolPct, int32_t micNoiseGateDb);
    void setMicMuted(bool muted) { m_micMuted.store(muted, std::memory_order_release); }
    bool isMicMuted() const { return m_micMuted.load(std::memory_order_acquire); }

    bool readMixedPcm16(std::vector<int16_t>& outStereoPcm, uint32_t& outFrames);

    uint32_t sampleRate() const { return m_sampleRate; }
    bool hasMic() const { return m_micClient != nullptr; }

private:
    struct StreamInfo {
        uint32_t sampleRate = 48000;
        uint32_t channels = 2;
        uint32_t bitsPerSample = 32;
        bool isFloat = true;
    };

    bool initEndpoint(bool isLoopback,
                      Microsoft::WRL::ComPtr<IAudioClient>& client,
                      Microsoft::WRL::ComPtr<IAudioCaptureClient>& capture,
                      StreamInfo& info);
    static void drainToStereoFloat(IAudioCaptureClient* cap, const StreamInfo& info,
                                   uint32_t targetRate, std::vector<float>& outStereo);

    Microsoft::WRL::ComPtr<IAudioClient> m_sysClient;
    Microsoft::WRL::ComPtr<IAudioCaptureClient> m_sysCapture;
    StreamInfo m_sysInfo{};

    Microsoft::WRL::ComPtr<IAudioClient> m_micClient;
    Microsoft::WRL::ComPtr<IAudioCaptureClient> m_micCapture;
    StreamInfo m_micInfo{};

    uint32_t m_sampleRate = 48000;
    std::atomic<float> m_sysGain{ 1.0f };
    std::atomic<float> m_micGain{ 1.0f };
    std::atomic<float> m_micGateRms{ 0.0f };
    std::atomic<bool> m_micMuted{ false };

    std::vector<float> m_sysScratch;
    std::vector<float> m_micScratch;
};

} // namespace zephyrcap
