#include "encode/AacEncoder.hpp"
#include "core/Logger.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace zephyrcap {

AacEncoder::~AacEncoder() {
    shutdown();
}

void AacEncoder::setSecondaryPacketSink(PacketSinkCallback cb) {
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    m_secondarySink = std::move(cb);
}

std::vector<uint8_t> AacEncoder::userData() const {
    return m_userData;
}

bool AacEncoder::init(uint32_t sampleRate, uint32_t bitrateKbps, ReplayBuffer* replayBuffer,
                      uint32_t trackIndex, std::string trackName) {
    shutdown();
    m_replayBuffer = replayBuffer;
    m_trackIndex = trackIndex;
    m_trackName = trackName.empty() ? ("Audio " + std::to_string(trackIndex + 1)) : std::move(trackName);
    m_sampleRate = (sampleRate == 44100 || sampleRate == 48000) ? sampleRate : 48000;
    // Microsoft AAC MFT supports 96, 128, 160, 192 kbps (192 kbps is max in inbox mfAACEnc.dll)
    m_bitrateKbps = (bitrateKbps >= 192) ? 192u : ((bitrateKbps >= 160) ? 160u : 128u);

    MFT_REGISTER_TYPE_INFO inInfo = { MFMediaType_Audio, MFAudioFormat_PCM };
    MFT_REGISTER_TYPE_INFO outInfo = { MFMediaType_Audio, MFAudioFormat_AAC };

    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(
        MFT_CATEGORY_AUDIO_ENCODER,
        MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER,
        &inInfo,
        &outInfo,
        &activates,
        &count);

    if (FAILED(hr) || count == 0) {
        Logger::error("Microsoft AAC Encoder MFT not found.");
        return false;
    }

    hr = activates[0]->ActivateObject(IID_PPV_ARGS(&m_mft));
    for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
    CoTaskMemFree(activates);

    if (FAILED(hr) || !m_mft) {
        Logger::error("Failed to activate AAC Encoder MFT.");
        return false;
    }

    ComPtr<IMFMediaType> inType;
    MFCreateMediaType(&inType);
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    inType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    inType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    inType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, m_sampleRate);
    inType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    inType->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
    inType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, m_sampleRate * 4);
    if (FAILED(m_mft->SetInputType(0, inType.Get(), 0))) {
        Logger::error("AAC MFT SetInputType failed.");
        return false;
    }

    ComPtr<IMFMediaType> outType;
    MFCreateMediaType(&outType);
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    outType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    outType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    outType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, m_sampleRate);
    outType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    outType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, (m_bitrateKbps * 1000u) / 8u);
    outType->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0); // Raw AAC frames for MP4
    outType->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29);

    if (FAILED(m_mft->SetOutputType(0, outType.Get(), 0))) {
        Logger::error("AAC MFT SetOutputType failed.");
        return false;
    }

    ComPtr<IMFMediaType> curOut;
    if (SUCCEEDED(m_mft->GetOutputCurrentType(0, &curOut)) && curOut) {
        UINT32 userDataLen = 0;
        if (SUCCEEDED(curOut->GetBlobSize(MF_MT_USER_DATA, &userDataLen)) && userDataLen > 0) {
            m_userData.resize(userDataLen);
            curOut->GetBlob(MF_MT_USER_DATA, m_userData.data(), userDataLen, &userDataLen);
        }
    }

    MFT_OUTPUT_STREAM_INFO osi{};
    if (SUCCEEDED(m_mft->GetOutputStreamInfo(0, &osi)) && osi.cbSize > 0) {
        m_outBufSize = std::max<DWORD>(osi.cbSize, 8192);
    }

    if (m_replayBuffer) {
        m_replayBuffer->setAudioTrackFormat(m_trackIndex, m_trackName, m_sampleRate, 2, m_bitrateKbps * 1000u, m_userData);
    }

    m_mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    m_mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    m_encodedPackets.store(0, std::memory_order_relaxed);

    char msg[192];
    std::snprintf(msg, sizeof(msg), "AAC Encoder [Track %u: %s] initialized: %u Hz stereo @ %u kbps",
                  m_trackIndex + 1, m_trackName.c_str(), m_sampleRate, m_bitrateKbps);
    Logger::info(msg);
    return true;
}

void AacEncoder::shutdown() {
    if (m_mft) {
        m_mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        m_mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        m_mft.Reset();
    }
    m_userData.clear();
}

void AacEncoder::encodePcm16(const int16_t* stereoSamples, uint32_t frameCount, int64_t pts100ns) {
    if (!m_mft || !stereoSamples || frameCount == 0) return;

    const DWORD bytes = frameCount * 4u;
    ComPtr<IMFSample> sample;
    ComPtr<IMFMediaBuffer> buf;
    if (FAILED(MFCreateSample(&sample)) || FAILED(MFCreateMemoryBuffer(bytes, &buf))) return;

    BYTE* dst = nullptr;
    if (SUCCEEDED(buf->Lock(&dst, nullptr, nullptr)) && dst) {
        std::memcpy(dst, stereoSamples, bytes);
        buf->Unlock();
        buf->SetCurrentLength(bytes);
    }

    sample->AddBuffer(buf.Get());
    sample->SetSampleTime(pts100ns);
    sample->SetSampleDuration(static_cast<LONGLONG>(frameCount) * 10000000LL / m_sampleRate);

    if (SUCCEEDED(m_mft->ProcessInput(0, sample.Get(), 0))) {
        drainOutput();
    }
}

void AacEncoder::drainOutput() {
    while (true) {
        ComPtr<IMFSample> outSample;
        ComPtr<IMFMediaBuffer> outBuf;
        if (FAILED(MFCreateSample(&outSample)) || FAILED(MFCreateMemoryBuffer(m_outBufSize, &outBuf))) break;
        outSample->AddBuffer(outBuf.Get());

        MFT_OUTPUT_DATA_BUFFER odb{};
        odb.dwStreamID = 0;
        odb.pSample = outSample.Get();

        DWORD status = 0;
        HRESULT hr = m_mft->ProcessOutput(0, 1, &odb, &status);
        if (odb.pEvents) {
            odb.pEvents->Release();
            odb.pEvents = nullptr;
        }
        if (FAILED(hr)) break;

        ComPtr<IMFMediaBuffer> contig;
        if (FAILED(outSample->ConvertToContiguousBuffer(&contig)) || !contig) continue;

        BYTE* raw = nullptr;
        DWORD len = 0;
        if (FAILED(contig->Lock(&raw, nullptr, &len)) || !raw || len == 0) {
            if (raw) contig->Unlock();
            continue;
        }

        auto payload = std::make_shared<std::vector<uint8_t>>(raw, raw + len);
        contig->Unlock();

        LONGLONG pts = 0;
        LONGLONG dur = 0;
        outSample->GetSampleTime(&pts);
        if (FAILED(outSample->GetSampleDuration(&dur)) || dur <= 0) {
            dur = 1024LL * 10000000LL / m_sampleRate;
        }

        EncodedPacket pkt{};
        pkt.data = std::move(payload);
        pkt.pts100ns = pts;
        pkt.duration100ns = dur;
        pkt.isKeyFrame = true;

        m_encodedPackets.fetch_add(1, std::memory_order_relaxed);

        {
            std::lock_guard<std::mutex> lock(m_sinkMutex);
            if (m_secondarySink) {
                m_secondarySink(pkt);
            }
        }
        if (m_replayBuffer) {
            m_replayBuffer->pushAudio(m_trackIndex, std::move(pkt));
        }
    }
}

} // namespace zephyrcap
