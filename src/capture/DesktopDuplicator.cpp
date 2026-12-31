#include "capture/DesktopDuplicator.hpp"
#include "core/Logger.hpp"

#include <cstdio>

using Microsoft::WRL::ComPtr;

namespace zephyrcap {

DesktopDuplicator::~DesktopDuplicator() {
    shutdown();
}

bool DesktopDuplicator::init(ID3D11Device* device, IDXGIOutput1* output) {
    shutdown();
    if (!device || !output) return false;

    HRESULT hr = E_FAIL;

    // Prefer IDXGIOutput5::DuplicateOutput1 so Windows 11 OLED HDR (FP16 / 10-bit)
    // and SDR (BGRA8) surfaces are both captured seamlessly without access errors.
    ComPtr<IDXGIOutput5> output5;
    if (SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&output5))) && output5) {
        const DXGI_FORMAT formats[] = {
            DXGI_FORMAT_B8G8R8A8_UNORM,
            DXGI_FORMAT_R16G16B16A16_FLOAT,
            DXGI_FORMAT_R10G10B10A2_UNORM,
        };
        hr = output5->DuplicateOutput1(device, 0, ARRAYSIZE(formats), formats, &m_dupl);
    }

    if (FAILED(hr) || !m_dupl) {
        hr = output->DuplicateOutput(device, &m_dupl);
    }

    if (FAILED(hr) || !m_dupl) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "DuplicateOutput failed: 0x%08X", static_cast<unsigned>(hr));
        Logger::error(buf);
        return false;
    }

    m_gotInitialFrame = false;
    Logger::info("DXGI Desktop Duplication initialized (HDR-aware DuplicateOutput1).");
    return true;
}

void DesktopDuplicator::shutdown() {
    releaseFrame();
    m_dupl.Reset();
    m_gotInitialFrame = false;
}

AcquireStatus DesktopDuplicator::acquireFrame(UINT timeoutMs, ComPtr<ID3D11Texture2D>& outTexture) {
    outTexture.Reset();
    if (!m_dupl) return AcquireStatus::AccessLost;

    releaseFrame();

    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> resource;
    HRESULT hr = m_dupl->AcquireNextFrame(timeoutMs, &info, &resource);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        return AcquireStatus::NoChange;
    }
    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        return AcquireStatus::AccessLost;
    }
    if (FAILED(hr)) {
        return AcquireStatus::Error;
    }

    m_frameAcquired = true;

    if (info.LastPresentTime.QuadPart == 0 && m_gotInitialFrame) {
        releaseFrame();
        return AcquireStatus::NoChange;
    }

    hr = resource.As(&outTexture);
    if (FAILED(hr) || !outTexture) {
        releaseFrame();
        return AcquireStatus::Error;
    }

    m_gotInitialFrame = true;
    return AcquireStatus::NewFrame;
}

void DesktopDuplicator::releaseFrame() {
    if (m_frameAcquired && m_dupl) {
        m_dupl->ReleaseFrame();
    }
    m_frameAcquired = false;
}

} // namespace zephyrcap
