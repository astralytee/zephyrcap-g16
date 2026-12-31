#include "capture/AudioCapture.hpp"
#include "core/Logger.hpp"

#include <ksmedia.h>
#include <propsys.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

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

constexpr PROPERTYKEY kPkeyDeviceFriendlyName = {
    { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } },
    14
};

std::string wideToUtf8(const wchar_t* w) {
    if (!w || !*w) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), len - 1, nullptr, nullptr);
    return out;
}

std::string toLowerCopy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string getDeviceFriendlyName(IMMDevice* device) {
    if (!device) return {};
    ComPtr<IPropertyStore> props;
    if (FAILED(device->OpenPropertyStore(STGM_READ, &props)) || !props) return {};
    PROPVARIANT pv;
    PropVariantInit(&pv);
    std::string name;
    if (SUCCEEDED(props->GetValue(kPkeyDeviceFriendlyName, &pv))) {
        if (pv.vt == VT_LPWSTR && pv.pwszVal) {
            name = wideToUtf8(pv.pwszVal);
        }
        PropVariantClear(&pv);
    }
    return name;
}

} // namespace

std::vector<std::string> AudioCapture::enumerateCaptureDevices() {
    std::vector<std::string> names;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) || !enumerator) {
        return names;
    }
    ComPtr<IMMDeviceCollection> col;
    if (FAILED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &col)) || !col) {
        return names;
    }
    UINT count = 0;
    if (FAILED(col->GetCount(&count))) return names;
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> dev;
        if (SUCCEEDED(col->Item(i, &dev)) && dev) {
            std::string n = getDeviceFriendlyName(dev.Get());
            if (!n.empty()) names.push_back(std::move(n));
        }
    }
    return names;
}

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
                                const std::string& preferredName,
                                ComPtr<IAudioClient>& client,
                                ComPtr<IAudioCaptureClient>& capture,
                                StreamInfo& info,
                                std::string* outFriendlyName) {
    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
    if (FAILED(hr)) return false;

    ComPtr<IMMDevice> device;
    std::string prefLow = toLowerCopy(preferredName);
    if (!isLoopback && !prefLow.empty() && prefLow != "default" && prefLow != "auto") {
        ComPtr<IMMDeviceCollection> col;
        if (SUCCEEDED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &col)) && col) {
            UINT count = 0;
            col->GetCount(&count);
            ComPtr<IMMDevice> substringMatch;
            for (UINT i = 0; i < count; ++i) {
                ComPtr<IMMDevice> cand;
                if (FAILED(col->Item(i, &cand)) || !cand) continue;
                std::string candName = getDeviceFriendlyName(cand.Get());
                std::string candLow = toLowerCopy(candName);
                if (candLow == prefLow) {
                    device = cand;
                    break;
                }
                if (!substringMatch && candLow.find(prefLow) != std::string::npos) {
                    substringMatch = cand;
                }
            }
            if (!device && substringMatch) {
                device = substringMatch;
            }
            if (!device) {
                Logger::warn("Preferred microphone '" + preferredName + "' not found; falling back to Windows default microphone.");
            }
        }
    }

    if (!device) {
        hr = enumerator->GetDefaultAudioEndpoint(isLoopback ? eRender : eCapture, eConsole, &device);
        if (FAILED(hr) || !device) return false;
    }

    if (outFriendlyName) {
        *outFriendlyName = getDeviceFriendlyName(device.Get());
    }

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

bool AudioCapture::init(bool captureSystem, bool captureMic,
                        const std::string& micDevicePref,
                        uint32_t sysVolPct, uint32_t micVolPct, int32_t micNoiseGateDb) {
    shutdown();
    setVolumes(sysVolPct, micVolPct, micNoiseGateDb);

    if (captureSystem) {
        if (!initEndpoint(true, "", m_sysClient, m_sysCapture, m_sysInfo)) {
            Logger::warn("WASAPI system loopback unavailable.");
        }
    }

    if (captureMic) {
        if (!initEndpoint(false, micDevicePref, m_micClient, m_micCapture, m_micInfo, &m_micDeviceName)) {
            m_micDeviceName.clear();
            Logger::warn("WASAPI microphone unavailable; continuing without microphone.");
        }
    }

    if (!m_sysClient && !m_micClient) {
        Logger::warn("WASAPI AudioCapture: no audio endpoints available.");
        return false;
    }

    uint32_t rawRate = m_sysClient ? m_sysInfo.sampleRate : m_micInfo.sampleRate;
    m_sampleRate = (rawRate == 44100u) ? 44100u : 48000u;

    char msg[256];
    std::snprintf(msg, sizeof(msg), "WASAPI AudioCapture initialized: %u Hz (sys=%s/%u ch, mic=%s/%u ch [%s])",
                  m_sampleRate,
                  m_sysClient ? "active" : "off", m_sysClient ? m_sysInfo.channels : 0u,
                  m_micClient ? "active" : "off", m_micClient ? m_micInfo.channels : 0u,
                  m_micDeviceName.empty() ? "none" : m_micDeviceName.c_str());
    Logger::info(msg);
    return true;
}

bool AudioCapture::start() {
    if (!m_sysClient && !m_micClient) return false;
    if (m_sysClient && FAILED(m_sysClient->Start())) {
        Logger::warn("WASAPI system loopback Start() failed.");
        m_sysCapture.Reset();
        m_sysClient.Reset();
    }
    if (m_micClient && FAILED(m_micClient->Start())) {
        Logger::warn("WASAPI microphone Start() failed.");
        m_micCapture.Reset();
        m_micClient.Reset();
    }
    return (m_sysClient != nullptr) || (m_micClient != nullptr);
}

void AudioCapture::shutdown() {
    if (m_sysClient) m_sysClient->Stop();
    if (m_micClient) m_micClient->Stop();
    m_sysCapture.Reset();
    m_sysClient.Reset();
    m_micCapture.Reset();
    m_micClient.Reset();
    m_micDeviceName.clear();
    m_sysQueue.clear();
    m_micQueue.clear();
    m_sysBlock.clear();
    m_micBlock.clear();
}

void AudioCapture::drainToStereoFloat(IAudioCaptureClient* cap, const StreamInfo& info,
                                      uint32_t targetRate, std::deque<float>& outQueue) {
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

        const double ratio = static_cast<double>(info.sampleRate) / static_cast<double>(targetRate);
        const uint32_t outCount = (info.sampleRate == targetRate)
            ? numFrames
            : static_cast<uint32_t>(std::max<double>(1.0, std::round(numFrames / ratio)));

        if (silent) {
            outQueue.insert(outQueue.end(), static_cast<size_t>(outCount) * 2, 0.0f);
        } else {
            for (uint32_t i = 0; i < outCount; ++i) {
                uint32_t srcIdx = (info.sampleRate == targetRate)
                    ? i
                    : std::min<uint32_t>(numFrames - 1, static_cast<uint32_t>(i * ratio));
                const uint8_t* fptr = data + static_cast<size_t>(srcIdx) * frameStride;
                float l = readSampleAsFloat(fptr, info.bitsPerSample, info.isFloat);
                float r = (info.channels >= 2)
                    ? readSampleAsFloat(fptr + bytesPerSample, info.bitsPerSample, info.isFloat)
                    : l;
                outQueue.push_back(l);
                outQueue.push_back(r);
            }
        }
        cap->ReleaseBuffer(numFrames);
    }
}

void AudioCapture::discardPending() {
    if (m_sysCapture) {
        drainToStereoFloat(m_sysCapture.Get(), m_sysInfo, m_sampleRate, m_sysQueue);
    }
    if (m_micCapture) {
        drainToStereoFloat(m_micCapture.Get(), m_micInfo, m_sampleRate, m_micQueue);
    }
    m_sysQueue.clear();
    m_micQueue.clear();
}

bool AudioCapture::readSeparatePcm16(std::vector<int16_t>& outSysPcm,
                                     std::vector<int16_t>& outMicPcm,
                                     std::vector<int16_t>& outMixedPcm,
                                     uint32_t& outFrames,
                                     bool wantSys,
                                     bool wantMic,
                                     bool wantMixed) {
    outSysPcm.clear();
    outMicPcm.clear();
    outMixedPcm.clear();
    outFrames = 0;
    if (!m_sysCapture && !m_micCapture) return false;

    if (m_sysCapture) {
        drainToStereoFloat(m_sysCapture.Get(), m_sysInfo, m_sampleRate, m_sysQueue);
    }
    if (m_micCapture) {
        drainToStereoFloat(m_micCapture.Get(), m_micInfo, m_sampleRate, m_micQueue);
    }

    size_t sysFrames = m_sysQueue.size() / 2;
    size_t micFrames = m_micQueue.size() / 2;

    size_t emitFrames = 0;
    const size_t silenceThresholdFrames = std::max<size_t>(1, m_sampleRate / 33); // ~30 ms
    const size_t maxLeadFrames = std::max<size_t>(1, m_sampleRate / 10);          // ~100 ms

    if (m_sysCapture && m_micCapture) {
        if (sysFrames > 0 && micFrames > 0) {
            emitFrames = std::min(sysFrames, micFrames);
            // If one queue ran far ahead (>100ms), emit more so latency never drifts
            if (sysFrames > micFrames + maxLeadFrames) {
                emitFrames = sysFrames - silenceThresholdFrames;
            } else if (micFrames > sysFrames + maxLeadFrames) {
                emitFrames = micFrames - silenceThresholdFrames;
            }
        } else if (sysFrames == 0 && micFrames >= silenceThresholdFrames) {
            // System loopback is silent (WASAPI loopback stops delivering packets during silence)
            emitFrames = micFrames;
        } else if (micFrames == 0 && sysFrames >= silenceThresholdFrames) {
            // Microphone temporarily delivered no packets
            emitFrames = sysFrames;
        } else {
            return false;
        }
    } else if (m_sysCapture) {
        emitFrames = sysFrames;
    } else {
        emitFrames = micFrames;
    }

    if (emitFrames == 0) return false;

    const size_t emitSamples = emitFrames * 2;
    m_sysBlock.assign(emitSamples, 0.0f);
    m_micBlock.assign(emitSamples, 0.0f);

    const size_t takeSys = std::min(m_sysQueue.size(), emitSamples);
    for (size_t i = 0; i < takeSys; ++i) {
        m_sysBlock[i] = m_sysQueue.front();
        m_sysQueue.pop_front();
    }

    const size_t takeMic = std::min(m_micQueue.size(), emitSamples);
    for (size_t i = 0; i < takeMic; ++i) {
        m_micBlock[i] = m_micQueue.front();
        m_micQueue.pop_front();
    }

    const float sysGain = m_sysGain.load(std::memory_order_acquire);
    const bool micMuted = m_micMuted.load(std::memory_order_acquire);
    float micGain = micMuted ? 0.0f : m_micGain.load(std::memory_order_acquire);

    // Optional RMS noise gate for mic
    const float gateRms = m_micGateRms.load(std::memory_order_acquire);
    if (micGain > 0.0f && gateRms > 0.0f && takeMic > 0) {
        double sumSq = 0.0;
        for (size_t i = 0; i < takeMic; ++i) {
            double s = static_cast<double>(m_micBlock[i]);
            sumSq += s * s;
        }
        float rms = static_cast<float>(std::sqrt(sumSq / static_cast<double>(takeMic)));
        if (rms < gateRms) {
            micGain = 0.0f;
        }
    }

    if (wantSys) outSysPcm.resize(emitSamples);
    if (wantMic) outMicPcm.resize(emitSamples);
    if (wantMixed) outMixedPcm.resize(emitSamples);

    for (size_t i = 0; i < emitSamples; ++i) {
        float s = m_sysBlock[i] * sysGain;
        float m = m_micBlock[i] * micGain;
        if (wantSys) {
            outSysPcm[i] = static_cast<int16_t>(std::clamp(s, -1.0f, 1.0f) * 32767.0f);
        }
        if (wantMic) {
            outMicPcm[i] = static_cast<int16_t>(std::clamp(m, -1.0f, 1.0f) * 32767.0f);
        }
        if (wantMixed) {
            outMixedPcm[i] = static_cast<int16_t>(std::clamp(s + m, -1.0f, 1.0f) * 32767.0f);
        }
    }

    outFrames = static_cast<uint32_t>(emitFrames);
    return true;
}

} // namespace zephyrcap
