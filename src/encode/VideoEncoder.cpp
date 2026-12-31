#include "encode/VideoEncoder.hpp"
#include "core/BitstreamParser.hpp"
#include "core/Logger.hpp"

#include <mferror.h>

#include <algorithm>
#include <cctype>
#include <cstdio>

using Microsoft::WRL::ComPtr;

namespace zephyrcap {

namespace {

GUID codecToMfSubtype(VideoCodec c) {
    switch (c) {
        case VideoCodec::HEVC: return MFVideoFormat_HEVC;
        case VideoCodec::H264: return MFVideoFormat_H264;
        case VideoCodec::AV1:  return MFVideoFormat_AV1;
    }
    return MFVideoFormat_HEVC;
}

std::string wideToUtf8(const wchar_t* w) {
    if (!w || !*w) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string s(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), len - 1, nullptr, nullptr);
    return s;
}

std::string toLowerCopy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string getActivateString(IMFActivate* act, const GUID& key) {
    wchar_t* str = nullptr;
    UINT32 len = 0;
    if (SUCCEEDED(act->GetAllocatedString(key, &str, &len)) && str) {
        std::string res = wideToUtf8(str);
        CoTaskMemFree(str);
        return res;
    }
    return {};
}

bool setCodecUint32(ICodecAPI* api, const GUID& param, UINT32 value) {
    if (!api) return false;
    VARIANT v{};
    v.vt = VT_UI4;
    v.ulVal = value;
    return SUCCEEDED(api->SetValue(&param, &v));
}

bool setCodecBool(ICodecAPI* api, const GUID& param, bool value) {
    if (!api) return false;
    VARIANT v{};
    v.vt = VT_BOOL;
    v.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
    return SUCCEEDED(api->SetValue(&param, &v));
}

} // namespace

VideoEncoder::~VideoEncoder() {
    shutdown();
}

void VideoEncoder::setSecondaryPacketSink(PacketSinkCallback cb) {
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    m_secondarySink = std::move(cb);
}

std::vector<uint8_t> VideoEncoder::sequenceHeader() const {
    std::lock_guard<std::mutex> lock(m_seqMutex);
    return m_publishedSeqHeader;
}

bool VideoEncoder::init(const VideoEncoderConfig& cfg,
                        IMFDXGIDeviceManager* dxgiManager,
                        ReplayBuffer* replayBuffer,
                        const CoreOptimizer* coreOptimizer) {
    shutdown();
    m_cfg = cfg;
    m_replayBuffer = replayBuffer;
    m_coreOptimizer = coreOptimizer;

    MFT_REGISTER_TYPE_INFO inType = { MFMediaType_Video, MFVideoFormat_NV12 };
    MFT_REGISTER_TYPE_INFO outType = { MFMediaType_Video, codecToMfSubtype(cfg.codec) };

    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(
        MFT_CATEGORY_VIDEO_ENCODER,
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER,
        &inType,
        &outType,
        &activates,
        &count);

    char vendorTag[16];
    std::snprintf(vendorTag, sizeof(vendorTag), "ven_%04x", cfg.adapterVendorId);
    std::string targetVendorLower(vendorTag);

    ComPtr<IMFActivate> chosen;
    int bestScore = -1;

    if (SUCCEEDED(hr) && count > 0) {
        for (UINT32 i = 0; i < count; ++i) {
            std::string name = getActivateString(activates[i], MFT_FRIENDLY_NAME_Attribute);
            std::string hwVendor = toLowerCopy(getActivateString(activates[i], MFT_ENUM_HARDWARE_VENDOR_ID_Attribute));
            std::string nameLower = toLowerCopy(name);

            int score = 10;
            if (!hwVendor.empty() && hwVendor.find(targetVendorLower) != std::string::npos) {
                score += 100;
            }
            if (cfg.adapterVendorId == 0x10DE &&
                (nameLower.find("nvidia") != std::string::npos || nameLower.find("nvenc") != std::string::npos)) {
                score += 80;
            } else if (cfg.adapterVendorId == 0x8086 &&
                       (nameLower.find("intel") != std::string::npos || nameLower.find("quick sync") != std::string::npos)) {
                score += 80;
            } else if (cfg.adapterVendorId == 0x1002 &&
                       (nameLower.find("amd") != std::string::npos || nameLower.find("amf") != std::string::npos)) {
                score += 80;
            }

            if (score > bestScore) {
                bestScore = score;
                chosen = activates[i];
                m_encoderName = name.empty() ? ("Hardware " + codecToString(cfg.codec) + " MFT") : name;
                m_isHardware = true;
            }
        }
        for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
        CoTaskMemFree(activates);
    }

    if (!chosen && cfg.allowSoftwareFallback) {
        Logger::warn("No matching hardware MFT found; falling back to software MFT.");
        activates = nullptr;
        count = 0;
        hr = MFTEnumEx(
            MFT_CATEGORY_VIDEO_ENCODER,
            MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER,
            &inType,
            &outType,
            &activates,
            &count);
        if (SUCCEEDED(hr) && count > 0) {
            chosen = activates[0];
            m_encoderName = getActivateString(activates[0], MFT_FRIENDLY_NAME_Attribute) + " (SW)";
            m_isHardware = false;
            for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
            CoTaskMemFree(activates);
        }
    }

    if (!chosen) {
        Logger::error("No hardware encoder MFT available for codec: " + codecToString(cfg.codec));
        return false;
    }

    hr = chosen->ActivateObject(IID_PPV_ARGS(&m_mft));
    if (FAILED(hr) || !m_mft) {
        Logger::error("Failed to activate VideoEncoder MFT: " + m_encoderName);
        return false;
    }

    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(m_mft->GetAttributes(&attrs)) && attrs) {
        UINT32 isAsync = 0;
        if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync)) && isAsync) {
            m_isAsync = true;
            attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        }
        UINT32 d3dAware = 0;
        if (SUCCEEDED(attrs->GetUINT32(MF_SA_D3D11_AWARE, &d3dAware)) && d3dAware) {
            m_isD3D11Aware = true;
        }
    }

    if (m_isAsync) {
        if (FAILED(m_mft.As(&m_eventGen))) {
            Logger::error("Async MFT missing IMFMediaEventGenerator.");
            return false;
        }
    }

    if (dxgiManager) {
        hr = m_mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(dxgiManager));
        if (SUCCEEDED(hr)) {
            m_isD3D11Aware = true;
        } else if (m_isHardware) {
            char buf[128];
            std::snprintf(buf, sizeof(buf), "MFT_MESSAGE_SET_D3D_MANAGER failed: 0x%08X", static_cast<unsigned>(hr));
            Logger::error(buf);
            return false;
        }
    }

    m_mft.As(&m_codecApi);
    configureCodecApi(cfg);

    if (!configureMediaTypes(cfg)) {
        return false;
    }
    configureCodecApi(cfg);
    readSequenceHeaderFromOutputType();

    MFT_OUTPUT_STREAM_INFO outInfo{};
    if (SUCCEEDED(m_mft->GetOutputStreamInfo(0, &outInfo))) {
        m_mftProvidesSamples = (outInfo.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
        m_outputMinBufSize = std::max<DWORD>(outInfo.cbSize, 1024 * 1024);
    } else {
        m_outputMinBufSize = 2 * 1024 * 1024;
    }

    if (m_replayBuffer) {
        m_replayBuffer->setVideoFormat(cfg.codec, cfg.width, cfg.height, cfg.fps, cfg.bitrateKbps * 1000u);
    }

    hr = m_mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    if (FAILED(hr)) {
        Logger::error("MFT_MESSAGE_NOTIFY_BEGIN_STREAMING failed.");
        return false;
    }
    hr = m_mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    if (FAILED(hr)) {
        Logger::error("MFT_MESSAGE_NOTIFY_START_OF_STREAM failed.");
        return false;
    }

    m_encodedFrames.store(0, std::memory_order_relaxed);
    m_droppedFrames.store(0, std::memory_order_relaxed);
    m_needInputCount.store(m_isAsync ? 0 : 1, std::memory_order_release);
    m_running.store(true, std::memory_order_release);

    if (m_isAsync) {
        m_eventThread = std::thread(&VideoEncoder::eventLoop, this);
    }

    char msg[256];
    std::snprintf(msg, sizeof(msg), "VideoEncoder ready: %s [%s] %ux%u@%ufps %u kbps (zeroCopy=%s, async=%s)",
                  m_encoderName.c_str(), codecToString(cfg.codec).c_str(),
                  cfg.width, cfg.height, cfg.fps, cfg.bitrateKbps,
                  m_isD3D11Aware ? "true" : "false", m_isAsync ? "true" : "false");
    Logger::info(msg);
    return true;
}

bool VideoEncoder::configureMediaTypes(const VideoEncoderConfig& cfg) {
    ComPtr<IMFMediaType> outType;
    if (FAILED(MFCreateMediaType(&outType))) return false;

    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outType->SetGUID(MF_MT_SUBTYPE, codecToMfSubtype(cfg.codec));
    outType->SetUINT32(MF_MT_AVG_BITRATE, cfg.bitrateKbps * 1000u);
    outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, cfg.width, cfg.height);
    MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, cfg.fps, 1);
    MFSetAttributeRatio(outType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    outType->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    outType->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    outType->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    outType->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);

    if (cfg.codec == VideoCodec::H264) {
        outType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    } else if (cfg.codec == VideoCodec::HEVC) {
        outType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH265VProfile_Main_420_8);
    }

    HRESULT hr = m_mft->SetOutputType(0, outType.Get(), 0);
    if (FAILED(hr)) {
        // Retry without explicit profile/color hints in case MFT prefers defaults
        ComPtr<IMFMediaType> minimalOut;
        MFCreateMediaType(&minimalOut);
        minimalOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        minimalOut->SetGUID(MF_MT_SUBTYPE, codecToMfSubtype(cfg.codec));
        minimalOut->SetUINT32(MF_MT_AVG_BITRATE, cfg.bitrateKbps * 1000u);
        minimalOut->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(minimalOut.Get(), MF_MT_FRAME_SIZE, cfg.width, cfg.height);
        MFSetAttributeRatio(minimalOut.Get(), MF_MT_FRAME_RATE, cfg.fps, 1);
        MFSetAttributeRatio(minimalOut.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        hr = m_mft->SetOutputType(0, minimalOut.Get(), 0);
        if (FAILED(hr)) {
            char buf[128];
            std::snprintf(buf, sizeof(buf), "SetOutputType(%s %ux%u@%u) failed: 0x%08X",
                          codecToString(cfg.codec).c_str(), cfg.width, cfg.height, cfg.fps, static_cast<unsigned>(hr));
            Logger::error(buf);
            return false;
        }
    }

    ComPtr<IMFMediaType> inType;
    if (FAILED(MFCreateMediaType(&inType))) return false;
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, cfg.width, cfg.height);
    MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, cfg.fps, 1);
    MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    inType->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    inType->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    inType->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    inType->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);

    hr = m_mft->SetInputType(0, inType.Get(), 0);
    if (FAILED(hr)) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "SetInputType(NV12 %ux%u@%u) failed: 0x%08X",
                      cfg.width, cfg.height, cfg.fps, static_cast<unsigned>(hr));
        Logger::error(buf);
        return false;
    }
    return true;
}

bool VideoEncoder::configureCodecApi(const VideoEncoderConfig& cfg) {
    if (!m_codecApi) return false;

    UINT32 rcMode = eAVEncCommonRateControlMode_PeakConstrainedVBR;
    if (cfg.rateControl == RateControlMode::CBR) rcMode = eAVEncCommonRateControlMode_CBR;
    else if (cfg.rateControl == RateControlMode::Quality) rcMode = eAVEncCommonRateControlMode_Quality;

    setCodecUint32(m_codecApi.Get(), CODECAPI_AVEncCommonRateControlMode, rcMode);
    setCodecUint32(m_codecApi.Get(), CODECAPI_AVEncCommonMeanBitRate, cfg.bitrateKbps * 1000u);
    if (cfg.rateControl == RateControlMode::VBR) {
        uint64_t peak = static_cast<uint64_t>(cfg.bitrateKbps) * 1500ull;
        setCodecUint32(m_codecApi.Get(), CODECAPI_AVEncCommonMaxBitRate,
                       static_cast<UINT32>(std::min<uint64_t>(peak, 200000000ull)));
    }
    setCodecBool(m_codecApi.Get(), CODECAPI_AVLowLatencyMode, true);
    setCodecBool(m_codecApi.Get(), CODECAPI_AVEncCommonLowLatency, true);
    setCodecUint32(m_codecApi.Get(), CODECAPI_AVEncCommonQualityVsSpeed, std::clamp(cfg.qualityVsSpeed, 0u, 100u));
    setCodecUint32(m_codecApi.Get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0);
    setCodecUint32(m_codecApi.Get(), CODECAPI_AVEncMPVGOPSize, std::max(1u, cfg.fps * cfg.gopSeconds));
    if (cfg.codec == VideoCodec::H264) {
        setCodecBool(m_codecApi.Get(), CODECAPI_AVEncH264CABACEnable, true);
    }
    return true;
}

void VideoEncoder::readSequenceHeaderFromOutputType() {
    if (!m_mft) return;
    ComPtr<IMFMediaType> curOut;
    if (FAILED(m_mft->GetOutputCurrentType(0, &curOut)) || !curOut) return;

    UINT32 blobSize = 0;
    if (SUCCEEDED(curOut->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &blobSize)) && blobSize > 0) {
        std::vector<uint8_t> seq(blobSize);
        if (SUCCEEDED(curOut->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, seq.data(), blobSize, &blobSize))) {
            {
                std::lock_guard<std::mutex> lock(m_seqMutex);
                m_publishedSeqHeader = seq;
                m_seqHeaderPublished = true;
            }
            if (m_replayBuffer) {
                m_replayBuffer->setVideoSequenceHeader(std::move(seq));
            }
        }
    }
}

void VideoEncoder::shutdown() {
    bool wasRunning = m_running.exchange(false, std::memory_order_acq_rel);
    if (wasRunning && m_mft) {
        m_mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        m_mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        ComPtr<IMFShutdown> sd;
        if (SUCCEEDED(m_mft.As(&sd)) && sd) {
            sd->Shutdown();
        }
    }
    if (m_eventThread.joinable()) {
        m_eventThread.join();
    }
    m_codecApi.Reset();
    m_eventGen.Reset();
    m_mft.Reset();
    m_isAsync = false;
    m_isHardware = false;
    m_isD3D11Aware = false;
    m_needInputCount.store(0, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(m_seqMutex);
        m_cachedVps.clear();
        m_cachedSps.clear();
        m_cachedPps.clear();
        m_cachedAv1Seq.clear();
        m_publishedSeqHeader.clear();
        m_seqHeaderPublished = false;
    }
}

void VideoEncoder::requestKeyFrame() {
    if (m_codecApi) {
        setCodecUint32(m_codecApi.Get(), CODECAPI_AVEncVideoForceKeyFrame, 1);
    }
}

bool VideoEncoder::submitSample(IMFSample* sample) {
    if (!m_running.load(std::memory_order_acquire) || !m_mft || !sample) return false;

    if (m_isAsync) {
        int32_t avail = m_needInputCount.load(std::memory_order_acquire);
        while (avail > 0) {
            if (m_needInputCount.compare_exchange_weak(avail, avail - 1, std::memory_order_acq_rel)) {
                HRESULT hr = m_mft->ProcessInput(0, sample, 0);
                if (FAILED(hr)) {
                    m_droppedFrames.fetch_add(1, std::memory_order_relaxed);
                    return false;
                }
                return true;
            }
        }
        m_droppedFrames.fetch_add(1, std::memory_order_relaxed);
        return false;
    } else {
        HRESULT hr = m_mft->ProcessInput(0, sample, 0);
        if (FAILED(hr)) {
            m_droppedFrames.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        drainOutputSample();
        return true;
    }
}

void VideoEncoder::eventLoop() {
    if (m_coreOptimizer) {
        m_coreOptimizer->pinThreadToCaptureCore();
    }
    // Keep MFT event draining snappy at 240 FPS (4.16ms/frame)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

    while (m_running.load(std::memory_order_acquire)) {
        ComPtr<IMFMediaEvent> ev;
        HRESULT hr = m_eventGen->GetEvent(0, &ev);
        if (FAILED(hr) || !ev) {
            break;
        }

        MediaEventType evType = MEUnknown;
        ev->GetType(&evType);

        if (evType == METransformNeedInput) {
            m_needInputCount.fetch_add(1, std::memory_order_acq_rel);
        } else if (evType == METransformHaveOutput) {
            drainOutputSample();
        } else if (evType == METransformDrainComplete || evType == MEError) {
            break;
        }
    }
}

void VideoEncoder::drainOutputSample() {
    if (!m_mft) return;

    MFT_OUTPUT_DATA_BUFFER outBuf{};
    outBuf.dwStreamID = 0;

    ComPtr<IMFSample> localSample;
    if (!m_mftProvidesSamples) {
        if (FAILED(MFCreateSample(&localSample))) return;
        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(MFCreateMemoryBuffer(m_outputMinBufSize, &buf))) return;
        localSample->AddBuffer(buf.Get());
        outBuf.pSample = localSample.Get();
    }

    DWORD status = 0;
    HRESULT hr = m_mft->ProcessOutput(0, 1, &outBuf, &status);
    if (outBuf.pEvents) {
        outBuf.pEvents->Release();
        outBuf.pEvents = nullptr;
    }

    ComPtr<IMFSample> produced;
    if (m_mftProvidesSamples && outBuf.pSample) {
        produced.Attach(outBuf.pSample);
    } else if (localSample) {
        produced = localSample;
    }

    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
        ComPtr<IMFMediaType> newType;
        if (SUCCEEDED(m_mft->GetOutputAvailableType(0, 0, &newType)) && newType) {
            m_mft->SetOutputType(0, newType.Get(), 0);
            readSequenceHeaderFromOutputType();
        }
        return;
    }
    if (FAILED(hr) || !produced) return;

    ComPtr<IMFMediaBuffer> contiguous;
    if (FAILED(produced->ConvertToContiguousBuffer(&contiguous)) || !contiguous) return;

    BYTE* raw = nullptr;
    DWORD curLen = 0;
    if (FAILED(contiguous->Lock(&raw, nullptr, &curLen)) || !raw || curLen == 0) {
        if (raw) contiguous->Unlock();
        return;
    }

    auto payload = std::make_shared<std::vector<uint8_t>>(raw, raw + curLen);
    contiguous->Unlock();

    UINT32 cleanPoint = 0;
    bool mfKey = SUCCEEDED(produced->GetUINT32(MFSampleExtension_CleanPoint, &cleanPoint)) && cleanPoint != 0;

    auto bs = BitstreamParser::inspect(m_cfg.codec, payload->data(), payload->size());

    if (!m_seqHeaderPublished) {
        std::vector<uint8_t> seqToPublish;
        {
            std::lock_guard<std::mutex> lock(m_seqMutex);
            if (!bs.vps.empty()) m_cachedVps = bs.vps;
            if (!bs.sps.empty()) m_cachedSps = bs.sps;
            if (!bs.pps.empty()) m_cachedPps = bs.pps;
            if (!bs.av1SeqHeaderObu.empty()) m_cachedAv1Seq = bs.av1SeqHeaderObu;

            seqToPublish = BitstreamParser::buildSequenceHeader(
                m_cfg.codec, m_cachedVps, m_cachedSps, m_cachedPps, m_cachedAv1Seq);
            if (!seqToPublish.empty()) {
                m_publishedSeqHeader = seqToPublish;
                m_seqHeaderPublished = true;
            }
        }
        if (!seqToPublish.empty() && m_replayBuffer) {
            m_replayBuffer->setVideoSequenceHeader(std::move(seqToPublish));
        }
    }

    LONGLONG pts = 0;
    LONGLONG dur = 0;
    produced->GetSampleTime(&pts);
    if (FAILED(produced->GetSampleDuration(&dur)) || dur <= 0) {
        dur = 10000000LL / std::max(1u, m_cfg.fps);
    }

    EncodedPacket pkt{};
    pkt.data = std::move(payload);
    pkt.pts100ns = pts;
    pkt.duration100ns = dur;
    pkt.isKeyFrame = mfKey || bs.isKeyFrame;

    m_encodedFrames.fetch_add(1, std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> lock(m_sinkMutex);
        if (m_secondarySink) {
            m_secondarySink(pkt);
        }
    }

    if (m_replayBuffer) {
        m_replayBuffer->pushVideo(std::move(pkt));
    }
}

} // namespace zephyrcap
