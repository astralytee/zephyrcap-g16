#include "capture/VideoScaler.hpp"
#include "core/Logger.hpp"

#include <cstdio>

using Microsoft::WRL::ComPtr;

namespace zephyrcap {

namespace {

class SlotToken : public IUnknown {
public:
    explicit SlotToken(uint32_t slot) : m_slot(slot) {}
    uint32_t slot() const { return m_slot; }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown) {
            *ppv = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --m_ref;
        if (r == 0) delete this;
        return r;
    }

private:
    std::atomic<ULONG> m_ref{ 1 };
    uint32_t m_slot = 0;
};

class SlotReleaseCallback : public IMFAsyncCallback {
public:
    explicit SlotReleaseCallback(VideoScaler* owner) : m_owner(owner) {}
    void detach() { m_owner.store(nullptr, std::memory_order_release); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IMFAsyncCallback) {
            *ppv = static_cast<IMFAsyncCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --m_ref;
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE GetParameters(DWORD* pdwFlags, DWORD* pdwQueue) override {
        if (pdwFlags) *pdwFlags = 0;
        if (pdwQueue) *pdwQueue = MFASYNC_CALLBACK_QUEUE_MULTITHREADED;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Invoke(IMFAsyncResult* pAsyncResult) override {
        if (!pAsyncResult) return S_OK;
        VideoScaler* owner = m_owner.load(std::memory_order_acquire);
        if (!owner) return S_OK;

        ComPtr<IUnknown> state;
        if (SUCCEEDED(pAsyncResult->GetState(&state)) && state) {
            auto* token = static_cast<SlotToken*>(state.Get());
            owner->releaseSlot(token->slot());
        }
        return S_OK;
    }

private:
    std::atomic<ULONG> m_ref{ 1 };
    std::atomic<VideoScaler*> m_owner{ nullptr };
};

} // namespace

VideoScaler::~VideoScaler() {
    shutdown();
}

bool VideoScaler::init(ID3D11Device* device, ID3D11DeviceContext* context,
                       uint32_t inWidth, uint32_t inHeight,
                       uint32_t outWidth, uint32_t outHeight) {
    shutdown();
    if (!device || !context) return false;

    m_device = device;
    m_context = context;
    m_inWidth = inWidth;
    m_inHeight = inHeight;
    m_outWidth = outWidth;
    m_outHeight = outHeight;

    if (FAILED(m_device.As(&m_videoDevice)) || FAILED(m_context.As(&m_videoContext))) {
        Logger::error("ID3D11VideoDevice / ID3D11VideoContext unavailable.");
        return false;
    }
    m_context.As(&m_videoContext1);

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputWidth = inWidth;
    desc.InputHeight = inHeight;
    desc.OutputWidth = outWidth;
    desc.OutputHeight = outHeight;
    desc.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;

    HRESULT hr = m_videoDevice->CreateVideoProcessorEnumerator(&desc, &m_vpEnum);
    if (FAILED(hr)) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "CreateVideoProcessorEnumerator failed: 0x%08X", static_cast<unsigned>(hr));
        Logger::error(buf);
        return false;
    }

    hr = m_videoDevice->CreateVideoProcessor(m_vpEnum.Get(), 0, &m_vp);
    if (FAILED(hr)) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "CreateVideoProcessor failed: 0x%08X", static_cast<unsigned>(hr));
        Logger::error(buf);
        return false;
    }

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE inCs{};
    inCs.Usage = 0;
    inCs.RGB_Range = 0;
    inCs.YCbCr_Matrix = 1;
    inCs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
    m_videoContext->VideoProcessorSetStreamColorSpace(m_vp.Get(), 0, &inCs);

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE outCs{};
    outCs.Usage = 0;
    outCs.RGB_Range = 1;
    outCs.YCbCr_Matrix = 1;
    outCs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    m_videoContext->VideoProcessorSetOutputColorSpace(m_vp.Get(), &outCs);
    m_videoContext->VideoProcessorSetStreamAutoProcessingMode(m_vp.Get(), 0, FALSE);

    D3D11_TEXTURE2D_DESC td{};
    td.Width = outWidth;
    td.Height = outHeight;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;

    hr = m_device->CreateTexture2D(&td, nullptr, &m_lastNv12);
    if (FAILED(hr)) {
        Logger::error("Failed to create NV12 static-frame reference texture.");
        return false;
    }

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovDesc{};
    ovDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ovDesc.Texture2D.MipSlice = 0;

    for (uint32_t i = 0; i < kPoolSize; ++i) {
        hr = m_device->CreateTexture2D(&td, nullptr, &m_pool[i].texture);
        if (FAILED(hr)) {
            Logger::error("Failed to create NV12 pool texture.");
            return false;
        }
        hr = m_videoDevice->CreateVideoProcessorOutputView(
            m_pool[i].texture.Get(), m_vpEnum.Get(), &ovDesc, &m_pool[i].outputView);
        if (FAILED(hr)) {
            Logger::error("Failed to create VideoProcessorOutputView.");
            return false;
        }
    }

    m_releaseCallback.Attach(new SlotReleaseCallback(this));
    m_freeMask.store((1u << kPoolSize) - 1u, std::memory_order_release);
    m_lastInputFormat = DXGI_FORMAT_UNKNOWN;
    m_hasLastFrame = false;

    char msg[192];
    std::snprintf(msg, sizeof(msg), "GPU VideoScaler initialized: %ux%u -> %ux%u NV12 (%s, pool=%u)",
                  inWidth, inHeight, outWidth, outHeight,
                  (inWidth == outWidth && inHeight == outHeight) ? "1:1 Source CSC" : "GPU Scale",
                  kPoolSize);
    Logger::info(msg);
    return true;
}

void VideoScaler::shutdown() {
    if (m_releaseCallback) {
        static_cast<SlotReleaseCallback*>(m_releaseCallback.Get())->detach();
        m_releaseCallback.Reset();
    }
    for (auto& slot : m_pool) {
        slot.outputView.Reset();
        slot.texture.Reset();
    }
    m_inputCopyView.Reset();
    m_inputCopyTex.Reset();
    m_lastNv12.Reset();
    m_vp.Reset();
    m_vpEnum.Reset();
    m_videoContext1.Reset();
    m_videoContext.Reset();
    m_videoDevice.Reset();
    m_context.Reset();
    m_device.Reset();
    m_freeMask.store(0, std::memory_order_release);
    m_lastInputFormat = DXGI_FORMAT_UNKNOWN;
    m_errorLogCount = 0;
    m_hasLastFrame = false;
}

void VideoScaler::configureInputColorSpaceIfNeeded(DXGI_FORMAT fmt) {
    if (fmt == m_lastInputFormat) return;
    m_lastInputFormat = fmt;
    if (!m_videoContext1 || !m_vp) return;

    if (fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        m_videoContext1->VideoProcessorSetStreamColorSpace1(m_vp.Get(), 0, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
        m_videoContext1->VideoProcessorSetOutputColorSpace1(m_vp.Get(), DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
    } else if (fmt == DXGI_FORMAT_R10G10B10A2_UNORM) {
        m_videoContext1->VideoProcessorSetStreamColorSpace1(m_vp.Get(), 0, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
        m_videoContext1->VideoProcessorSetOutputColorSpace1(m_vp.Get(), DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
    } else {
        m_videoContext1->VideoProcessorSetStreamColorSpace1(m_vp.Get(), 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        m_videoContext1->VideoProcessorSetOutputColorSpace1(m_vp.Get(), DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
    }
}

int VideoScaler::acquireFreeSlot() {
    uint32_t mask = m_freeMask.load(std::memory_order_acquire);
    while (mask != 0) {
        unsigned long idx = 0;
        _BitScanForward(&idx, mask);
        uint32_t bit = 1u << idx;
        if (m_freeMask.compare_exchange_weak(mask, mask & ~bit, std::memory_order_acq_rel)) {
            return static_cast<int>(idx);
        }
    }
    return -1;
}

void VideoScaler::releaseSlot(uint32_t slotIndex) {
    if (slotIndex < kPoolSize) {
        m_freeMask.fetch_or(1u << slotIndex, std::memory_order_release);
    }
}

ComPtr<IMFSample> VideoScaler::wrapSlotAsTrackedSample(uint32_t slotIndex,
                                                       int64_t pts100ns,
                                                       int64_t duration100ns) {
    ComPtr<IMFTrackedSample> tracked;
    if (FAILED(MFCreateTrackedSample(&tracked))) {
        releaseSlot(slotIndex);
        return nullptr;
    }

    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), m_pool[slotIndex].texture.Get(), 0, FALSE, &buffer))) {
        releaseSlot(slotIndex);
        return nullptr;
    }

    ComPtr<IMF2DBuffer> buf2d;
    if (SUCCEEDED(buffer.As(&buf2d))) {
        DWORD len = 0;
        if (SUCCEEDED(buf2d->GetContiguousLength(&len))) {
            buffer->SetCurrentLength(len);
        }
    }

    ComPtr<IMFSample> sample;
    if (FAILED(tracked.As(&sample))) {
        releaseSlot(slotIndex);
        return nullptr;
    }

    sample->AddBuffer(buffer.Get());
    sample->SetSampleTime(pts100ns);
    sample->SetSampleDuration(duration100ns);

    ComPtr<SlotToken> token;
    token.Attach(new SlotToken(slotIndex));
    if (FAILED(tracked->SetAllocator(m_releaseCallback.Get(), token.Get()))) {
        releaseSlot(slotIndex);
        return nullptr;
    }

    return sample;
}

ComPtr<IMFSample> VideoScaler::scaleToSample(ID3D11Texture2D* inputTex,
                                             int64_t pts100ns,
                                             int64_t duration100ns) {
    if (!inputTex || !m_vp) return nullptr;

    D3D11_TEXTURE2D_DESC inDesc{};
    inputTex->GetDesc(&inDesc);
    configureInputColorSpaceIfNeeded(inDesc.Format);

    // NVIDIA D3D11 drivers require a device-local texture copy (still 100% VRAM-only)
    // before CreateVideoProcessorInputView, and caching the InputView avoids 240/s COM churn.
    bool needRecreateCopy = !m_inputCopyTex || !m_inputCopyView;
    if (!needRecreateCopy) {
        D3D11_TEXTURE2D_DESC curDesc{};
        m_inputCopyTex->GetDesc(&curDesc);
        if (curDesc.Width != inDesc.Width || curDesc.Height != inDesc.Height || curDesc.Format != inDesc.Format) {
            needRecreateCopy = true;
        }
    }
    if (needRecreateCopy) {
        m_inputCopyView.Reset();
        m_inputCopyTex.Reset();
        D3D11_TEXTURE2D_DESC copyDesc{};
        copyDesc.Width = inDesc.Width;
        copyDesc.Height = inDesc.Height;
        copyDesc.MipLevels = 1;
        copyDesc.ArraySize = 1;
        copyDesc.Format = inDesc.Format;
        copyDesc.SampleDesc.Count = 1;
        copyDesc.Usage = D3D11_USAGE_DEFAULT;
        copyDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        HRESULT hr = m_device->CreateTexture2D(&copyDesc, nullptr, &m_inputCopyTex);
        if (FAILED(hr)) {
            if (m_errorLogCount++ < 3) {
                char buf[128];
                std::snprintf(buf, sizeof(buf), "VideoScaler CreateTexture2D(inputCopy) failed: 0x%08X", static_cast<unsigned>(hr));
                Logger::error(buf);
            }
            return nullptr;
        }
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivDesc{};
        ivDesc.FourCC = 0;
        ivDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        ivDesc.Texture2D.MipSlice = 0;
        hr = m_videoDevice->CreateVideoProcessorInputView(m_inputCopyTex.Get(), m_vpEnum.Get(), &ivDesc, &m_inputCopyView);
        if (FAILED(hr)) {
            if (m_errorLogCount++ < 3) {
                char buf[128];
                std::snprintf(buf, sizeof(buf), "VideoScaler CreateVideoProcessorInputView failed: 0x%08X (fmt=%u)",
                              static_cast<unsigned>(hr), static_cast<unsigned>(inDesc.Format));
                Logger::error(buf);
            }
            return nullptr;
        }
    }

    int slot = acquireFreeSlot();
    if (slot < 0) return nullptr;

    m_context->CopyResource(m_inputCopyTex.Get(), inputTex);

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = m_inputCopyView.Get();

    HRESULT hr = m_videoContext->VideoProcessorBlt(m_vp.Get(), m_pool[slot].outputView.Get(), 0, 1, &stream);
    if (FAILED(hr)) {
        if (m_errorLogCount++ < 3) {
            char buf[128];
            std::snprintf(buf, sizeof(buf), "VideoProcessorBlt failed: 0x%08X", static_cast<unsigned>(hr));
            Logger::error(buf);
        }
        releaseSlot(static_cast<uint32_t>(slot));
        return nullptr;
    }

    m_context->CopyResource(m_lastNv12.Get(), m_pool[slot].texture.Get());
    m_hasLastFrame = true;

    return wrapSlotAsTrackedSample(static_cast<uint32_t>(slot), pts100ns, duration100ns);
}

ComPtr<IMFSample> VideoScaler::reuseLastFrameSample(int64_t pts100ns, int64_t duration100ns) {
    if (!m_hasLastFrame || !m_lastNv12) return nullptr;

    int slot = acquireFreeSlot();
    if (slot < 0) return nullptr;

    m_context->CopyResource(m_pool[slot].texture.Get(), m_lastNv12.Get());
    return wrapSlotAsTrackedSample(static_cast<uint32_t>(slot), pts100ns, duration100ns);
}

bool VideoScaler::seedInitialFrameFromDesktop(uint32_t desktopW, uint32_t desktopH) {
    if (!m_device || !m_context || desktopW == 0 || desktopH == 0) return false;

    HDC screenDc = GetDC(nullptr);
    if (!screenDc) return false;
    HDC memDc = CreateCompatibleDC(screenDc);
    if (!memDc) {
        ReleaseDC(nullptr, screenDc);
        return false;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(desktopW);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(desktopH); // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (dib && bits) {
        HGDIOBJ oldObj = SelectObject(memDc, dib);
        BitBlt(memDc, 0, 0, static_cast<int>(desktopW), static_cast<int>(desktopH), screenDc, 0, 0, SRCCOPY);
        SelectObject(memDc, oldObj);

        D3D11_TEXTURE2D_DESC td{};
        td.Width = desktopW;
        td.Height = desktopH;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA initData{};
        initData.pSysMem = bits;
        initData.SysMemPitch = desktopW * 4u;

        ComPtr<ID3D11Texture2D> seedTex;
        if (SUCCEEDED(m_device->CreateTexture2D(&td, &initData, &seedTex)) && seedTex) {
            auto sample = scaleToSample(seedTex.Get(), 0, 1);
            ok = (sample != nullptr) && m_hasLastFrame;
        }
        DeleteObject(dib);
    }

    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);
    if (ok) {
        Logger::info("VideoScaler seeded initial frame from static desktop (DXGI takes over on next redraw).");
    }
    return ok;
}

} // namespace zephyrcap
