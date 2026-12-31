#pragma once

#include <d3d11_1.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>

namespace zephyrcap {

// Fixed-function D3D11 VideoProcessor converter/scaler (BGRA8 or HDR FP16 -> NV12 BT.709).
// Uses a 12-slot GPU texture pool (50 ms headroom @ 240 FPS) tracked via IMFTrackedSample.
class VideoScaler {
public:
    static constexpr uint32_t kPoolSize = 12;

    VideoScaler() = default;
    ~VideoScaler();

    bool init(ID3D11Device* device, ID3D11DeviceContext* context,
              uint32_t inWidth, uint32_t inHeight,
              uint32_t outWidth, uint32_t outHeight);
    void shutdown();

    Microsoft::WRL::ComPtr<IMFSample> scaleToSample(ID3D11Texture2D* inputTex,
                                                    int64_t pts100ns,
                                                    int64_t duration100ns);
    Microsoft::WRL::ComPtr<IMFSample> reuseLastFrameSample(int64_t pts100ns,
                                                           int64_t duration100ns);
    bool seedInitialFrameFromDesktop(uint32_t desktopW, uint32_t desktopH);

    bool hasLastFrame() const { return m_hasLastFrame; }
    void releaseSlot(uint32_t slotIndex);

private:
    struct PoolSlot {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> outputView;
    };

    int acquireFreeSlot();
    void configureInputColorSpaceIfNeeded(DXGI_FORMAT fmt);
    Microsoft::WRL::ComPtr<IMFSample> wrapSlotAsTrackedSample(uint32_t slotIndex,
                                                              int64_t pts100ns,
                                                              int64_t duration100ns);

    Microsoft::WRL::ComPtr<ID3D11Device> m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> m_videoDevice;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> m_videoContext;
    Microsoft::WRL::ComPtr<ID3D11VideoContext1> m_videoContext1;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> m_vpEnum;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> m_vp;

    std::array<PoolSlot, kPoolSize> m_pool{};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_inputCopyTex;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> m_inputCopyView;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_lastNv12;
    Microsoft::WRL::ComPtr<IMFAsyncCallback> m_releaseCallback;

    std::atomic<uint32_t> m_freeMask{ 0 };
    uint32_t m_inWidth = 0;
    uint32_t m_inHeight = 0;
    uint32_t m_outWidth = 0;
    uint32_t m_outHeight = 0;
    DXGI_FORMAT m_lastInputFormat = DXGI_FORMAT_UNKNOWN;
    uint32_t m_errorLogCount = 0;
    bool m_hasLastFrame = false;
};

} // namespace zephyrcap
