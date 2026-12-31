#pragma once

#include "core/Config.hpp"
#include "core/CoreOptimizer.hpp"
#include "core/ReplayBuffer.hpp"

#include <Windows.h>
#include <strmif.h>
#include <codecapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace zephyrcap {

struct VideoEncoderConfig {
    VideoCodec codec = VideoCodec::HEVC;
    RateControlMode rateControl = RateControlMode::VBR;
    uint32_t width = 2560;
    uint32_t height = 1600;
    uint32_t fps = 240;
    uint32_t bitrateKbps = 35000;
    uint32_t qualityVsSpeed = 15;
    uint32_t gopSeconds = 2;
    uint32_t adapterVendorId = 0x10DE;
    bool allowSoftwareFallback = false;
};

using PacketSinkCallback = std::function<void(const EncodedPacket&)>;

class VideoEncoder {
public:
    VideoEncoder() = default;
    ~VideoEncoder();

    bool init(const VideoEncoderConfig& cfg,
              IMFDXGIDeviceManager* dxgiManager,
              ReplayBuffer* replayBuffer,
              const CoreOptimizer* coreOptimizer);
    void shutdown();

    bool submitSample(IMFSample* sample);
    void requestKeyFrame();

    void setSecondaryPacketSink(PacketSinkCallback cb);

    std::string encoderName() const { return m_encoderName; }
    VideoCodec activeCodec() const { return m_cfg.codec; }
    bool isHardware() const { return m_isHardware; }
    bool isD3D11ZeroCopy() const { return m_isD3D11Aware; }
    uint64_t encodedFrames() const { return m_encodedFrames.load(std::memory_order_relaxed); }
    uint64_t droppedFrames() const { return m_droppedFrames.load(std::memory_order_relaxed); }
    std::vector<uint8_t> sequenceHeader() const;

private:
    bool configureCodecApi(const VideoEncoderConfig& cfg);
    bool configureMediaTypes(const VideoEncoderConfig& cfg);
    void readSequenceHeaderFromOutputType();
    void eventLoop();
    void drainOutputSample();

    VideoEncoderConfig m_cfg{};
    ReplayBuffer* m_replayBuffer = nullptr;
    const CoreOptimizer* m_coreOptimizer = nullptr;

    Microsoft::WRL::ComPtr<IMFTransform> m_mft;
    Microsoft::WRL::ComPtr<IMFMediaEventGenerator> m_eventGen;
    Microsoft::WRL::ComPtr<ICodecAPI> m_codecApi;

    std::string m_encoderName;
    bool m_isHardware = false;
    bool m_isAsync = false;
    bool m_isD3D11Aware = false;
    bool m_mftProvidesSamples = false;
    DWORD m_outputMinBufSize = 0;

    std::atomic<bool> m_running{ false };
    std::atomic<int32_t> m_needInputCount{ 0 };
    std::atomic<uint64_t> m_encodedFrames{ 0 };
    std::atomic<uint64_t> m_droppedFrames{ 0 };

    mutable std::mutex m_seqMutex;
    std::vector<uint8_t> m_cachedVps;
    std::vector<uint8_t> m_cachedSps;
    std::vector<uint8_t> m_cachedPps;
    std::vector<uint8_t> m_cachedAv1Seq;
    std::vector<uint8_t> m_publishedSeqHeader;
    bool m_seqHeaderPublished = false;

    std::mutex m_sinkMutex;
    PacketSinkCallback m_secondarySink;

    std::thread m_eventThread;
};

} // namespace zephyrcap
