#include "capture/AudioCapture.hpp"
#include "core/Logger.hpp"

#include <ksmedia.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

using Microsoft::WRL::ComPtr;

namespace zephyrcap {

namespace {

bool parseWaveFormat(const WAVEFORMATEX* wf, uint32_t& rate, uint32_t& ch, uint32_t& bits, bool& isFloat) {
    if (!wf) return false;
    rate = wf->nSamplesPerSec;
    ch = wf->nChannels;
    bits = wf->wBitsPerSample;
    isFloat = false;
    if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        isFloat = true;
    } else if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
        if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) {
            isFloat = true;
        }
    }
    return rate > 0 && ch > 0;
}

float readSampleAsFloat(const uint8_t* ptr, uint32_t bits, bool isFloat) {
    if (isFloat && bits == 32) {
        float v = 0.0f;
        std::memcpy(&v, ptr, sizeof(float));
        return v;
    }
    if (!isFloat && bits == 16) {
        int16_t v = 0;
        std::memcpy(&v, ptr, sizeof(int16_t));
        return static_cast<float>(v) / 32768.0f;
    }
    if (!isFloat && bits == 32) {
        int32_t v = 0;
        std::memcpy(&v, ptr, sizeof(int32_t));
        return static_cast<float>(v) / 2147483648.0f;
    }
    return 0.0f;
}

} // namespace

AudioCapture::~AudioCapture() {
    shutdown();
}

void AudioCapture::setVolumes(uint32_t sysVolPct, uint32_t micVolPct, int32_t micNoiseGateDb) {
    m_sysGain.store(std::clamp(sysVolPct, 0u, 200u) / 100.0f, std::memory_order_release);
    m_micGain.store(std::clamp(micVolPct, 0u, 200u) / 100.0f, std::memory_order_release);
    if (micNoiseGateDb <= -79) {
        m_micGateRms.store(0.0f, std::memory_order_release);
    } else {
        float lin = std::pow(10.0f, static_cast<float>(micNoiseGateDb) / 20.0f);
        m_micGateRms.store(lin, std::memory_order_release);
    }
}

bool AudioCapture::initEndpoint(bool isLoopback,
                                ComPtr<IAudioClient>& client,
                                ComPtr<IAudioCaptureClient>& capture,
                                StreamInfo& info) {
    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
    if (FAILED(hr)) return false;

    ComPtr<IMMDevice> device;
    hr = enumerator->GetDefaultAudioEndpoint(isLoopback ? eRender : eCapture, eConsole, &device);
    if (FAILED(hr) || !device) return false;

    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf()));
    if (FAILED(hr) || !client) return false;

    WAVEFORMATEX* mixFmt = nullptr;
    hr = client->GetMixFormat(&mixFmt);
    if (FAILED(hr) || !mixFmt) return false;

    bool ok = parseWaveFormat(mixFmt, info.sampleRate, info.channels, info.bitsPerSample, info.isFloat);
    if (!ok) {
        CoTaskMemFree(mixFmt);
        return false;
    }

    DWORD flags = isLoopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0;
    const REFERENCE_TIME bufDur = 1000000; // 100 ms ring
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, bufDur, 0, mixFmt, nullptr);
    CoTaskMemFree(mixFmt);
    if (FAILED(hr)) {
        client.Reset();
        return false;
    }

    hr = client->GetService(IID_PPV_ARGS(&capture));
    if (FAILED(hr) || !capture) {
        client.Reset();
        return false;
    }
    return true;
}

bool AudioCapture::init(bool captureMic, uint32_t sysVolPct, uint32_t micVolPct, int32_t micNoiseGateDb) {
    shutdown();
    setVolumes(sysVolPct, micVolPct, micNoiseGateDb);

    if (!initEndpoint(true, m_sysClient, m_sysCapture, m_sysInfo)) {
        Logger::warn("WASAPI system loopback unavailable.");
        return false;
    }
    m_sampleRate = m_sysInfo.sampleRate;

    if (captureMic) {
        if (!initEndpoint(false, m_micClient, m_micCapture, m_micInfo)) {
            Logger::warn("WASAPI microphone unavailable; continuing with system audio only.");
        }
    }

    char msg[160];
    std::snprintf(msg, sizeof(msg), "WASAPI AudioCapture initialized: %u Hz (sys=%u ch, mic=%s)",
                  m_sampleRate, m_sysInfo.channels, m_micClient ? "active" : "off");
    Logger::info(msg);
    return true;
}

bool AudioCapture::start() {
    if (!m_sysClient) return false;
    if (FAILED(m_sysClient->Start())) return false;
    if (m_micClient) {
        m_micClient->Start();
    }
    return true;
}

void AudioCapture::shutdown() {
    if (m_sysClient) m_sysClient->Stop();
    if (m_micClient) m_micClient->Stop();
    m_sysCapture.Reset();
    m_sysClient.Reset();
    m_micCapture.Reset();
    m_micClient.Reset();
    m_sysScratch.clear();
    m_micScratch.clear();
}

void AudioCapture::drainToStereoFloat(IAudioCaptureClient* cap, const StreamInfo& info,
                                      uint32_t targetRate, std::vector<float>& outStereo) {
    if (!cap) return;
    UINT32 packetFrames = 0;
    while (SUCCEEDED(cap->GetNextPacketSize(&packetFrames)) && packetFrames > 0) {
        BYTE* data = nullptr;
        UINT32 numFrames = 0;
        DWORD flags = 0;
        if (FAILED(cap->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr))) break;

        const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || !data;
        const uint32_t bytesPerSample = info.bitsPerSample / 8;
        const uint32_t frameStride = bytesPerSample * info.channels;

        // Fast linear resample if mic rate differs from loopback rate
        const double ratio = static_cast<double>(info.sampleRate) / static_cast<double>(targetRate);
        const uint32_t outCount = (info.sampleRate == targetRate)
            ? numFrames
            : static_cast<uint32_t>(std::max<double>(1.0, std::round(numFrames / ratio)));

        size_t base = outStereo.size();
        outStereo.resize(base + static_cast<size_t>(outCount) * 2, 0.0f);

        if (!silent) {
            for (uint32_t i = 0; i < outCount; ++i) {
                uint32_t srcIdx = (info.sampleRate == targetRate)
                    ? i
                    : std::min<uint32_t>(numFrames - 1, static_cast<uint32_t>(i * ratio));
                const uint8_t* fptr = data + static_cast<size_t>(srcIdx) * frameStride;
                float l = readSampleAsFloat(fptr, info.bitsPerSample, info.isFloat);
                float r = (info.channels >= 2)
                    ? readSampleAsFloat(fptr + bytesPerSample, info.bitsPerSample, info.isFloat)
                    : l;
                outStereo[base + static_cast<size_t>(i) * 2 + 0] = l;
                outStereo[base + static_cast<size_t>(i) * 2 + 1] = r;
            }
        }
        cap->ReleaseBuffer(numFrames);
    }
}

bool AudioCapture::readMixedPcm16(std::vector<int16_t>& outStereoPcm, uint32_t& outFrames) {
    outStereoPcm.clear();
    outFrames = 0;
    if (!m_sysCapture) return false;

    m_sysScratch.clear();
    m_micScratch.clear();

    drainToStereoFloat(m_sysCapture.Get(), m_sysInfo, m_sampleRate, m_sysScratch);
    if (m_micCapture) {
        drainToStereoFloat(m_micCapture.Get(), m_micInfo, m_sampleRate, m_micScratch);
    }

    size_t sysFrames = m_sysScratch.size() / 2;
    size_t micFrames = m_micScratch.size() / 2;
    size_t totalFrames = std::max(sysFrames, micFrames);
    if (totalFrames == 0) return false;

    const float sysGain = m_sysGain.load(std::memory_order_acquire);
    const bool micMuted = m_micMuted.load(std::memory_order_acquire);
    float micGain = micMuted ? 0.0f : m_micGain.load(std::memory_order_acquire);

    // Optional RMS noise gate for mic
    const float gateRms = m_micGateRms.load(std::memory_order_acquire);
    if (micGain > 0.0f && gateRms > 0.0f && micFrames > 0) {
        double sumSq = 0.0;
        for (float s : m_micScratch) sumSq += static_cast<double>(s) * s;
        float rms = static_cast<float>(std::sqrt(sumSq / static_cast<double>(m_micScratch.size())));
        if (rms < gateRms) {
            micGain = 0.0f;
        }
    }

    outStereoPcm.resize(totalFrames * 2);
    for (size_t i = 0; i < totalFrames; ++i) {
        float sl = (i < sysFrames) ? m_sysScratch[i * 2 + 0] * sysGain : 0.0f;
        float sr = (i < sysFrames) ? m_sysScratch[i * 2 + 1] * sysGain : 0.0f;
        float ml = (i < micFrames) ? m_micScratch[i * 2 + 0] * micGain : 0.0f;
        float mr = (i < micFrames) ? m_micScratch[i * 2 + 1] * micGain : 0.0f;

        float l = std::clamp(sl + ml, -1.0f, 1.0f);
        float r = std::clamp(sr + mr, -1.0f, 1.0f);
        outStereoPcm[i * 2 + 0] = static_cast<int16_t>(l * 32767.0f);
        outStereoPcm[i * 2 + 1] = static_cast<int16_t>(r * 32767.0f);
    }

    outFrames = static_cast<uint32_t>(totalFrames);
    return true;
}

} // namespace zephyrcap
