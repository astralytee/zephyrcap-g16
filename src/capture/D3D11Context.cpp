#include "capture/D3D11Context.hpp"
#include "core/Logger.hpp"

#include <d3d10.h>

#include <cstdio>

using Microsoft::WRL::ComPtr;

namespace zephyrcap {

namespace {

std::string wideToUtf8(const wchar_t* w) {
    if (!w || !*w) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string s(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), len - 1, nullptr, nullptr);
    return s;
}

} // namespace

D3D11Context::~D3D11Context() {
    shutdown();
}

std::string D3D11Context::muxModeString() const {
    if (m_vendorId == 0x10DE) return "dGPU Direct (MUX / Advanced Optimus)";
    if (m_vendorId == 0x8086) return "iGPU Hybrid (Optimus / Battery)";
    if (m_vendorId == 0x1002) return "AMD GPU";
    return "Unknown";
}

bool D3D11Context::init() {
    shutdown();

    ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        Logger::error("CreateDXGIFactory1 failed");
        return false;
    }

    // Bind to whichever hardware DXGI adapter currently owns MONITORINFOF_PRIMARY.
    // On ROG Zephyrus G16 GU605CR:
    //  - MUX / Advanced Optimus dGPU mode -> NVIDIA RTX 5070 Ti (0x10DE)
    //  - Optimus / Battery mode           -> Intel Arc 140T (0x8086)
    ComPtr<IDXGIAdapter1> chosenAdapter;
    ComPtr<IDXGIOutput1> chosenOutput;
    DXGI_ADAPTER_DESC1 chosenAdapterDesc{};
    DXGI_OUTPUT_DESC chosenOutputDesc{};
    bool foundNvidiaPrimary = false;

    for (UINT a = 0;; ++a) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) break;

        DXGI_ADAPTER_DESC1 aDesc{};
        adapter->GetDesc1(&aDesc);
        if (aDesc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;

        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) break;

            DXGI_OUTPUT_DESC oDesc{};
            output->GetDesc(&oDesc);
            if (!oDesc.AttachedToDesktop) continue;

            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (!GetMonitorInfoW(oDesc.Monitor, &mi)) continue;
            if ((mi.dwFlags & MONITORINFOF_PRIMARY) == 0) continue;

            ComPtr<IDXGIOutput1> output1;
            if (FAILED(output.As(&output1))) continue;

            bool isNvidia = (aDesc.VendorId == 0x10DE);
            if (!chosenAdapter || (isNvidia && !foundNvidiaPrimary)) {
                chosenAdapter = adapter;
                chosenOutput = output1;
                chosenAdapterDesc = aDesc;
                chosenOutputDesc = oDesc;
                foundNvidiaPrimary = isNvidia;
            }
        }
    }

    if (!chosenAdapter || !chosenOutput) {
        Logger::error("No primary DXGI output found.");
        return false;
    }

    m_adapter = chosenAdapter;
    m_primaryOutput = chosenOutput;
    m_vendorId = chosenAdapterDesc.VendorId;
    m_adapterName = wideToUtf8(chosenAdapterDesc.Description);
    m_desktopWidth = static_cast<uint32_t>(chosenOutputDesc.DesktopCoordinates.right - chosenOutputDesc.DesktopCoordinates.left);
    m_desktopHeight = static_cast<uint32_t>(chosenOutputDesc.DesktopCoordinates.bottom - chosenOutputDesc.DesktopCoordinates.top);

    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(chosenOutputDesc.DeviceName, ENUM_CURRENT_SETTINGS, &dm)) {
        if (dm.dmPelsWidth > 0 && dm.dmPelsHeight > 0) {
            // Prefer true physical pixel dimensions over DPI-virtualized coordinates
            m_desktopWidth = dm.dmPelsWidth;
            m_desktopHeight = dm.dmPelsHeight;
        }
        m_refreshHz = dm.dmDisplayFrequency > 0 ? dm.dmDisplayFrequency : 240;
    } else {
        m_refreshHz = 240;
    }

    D3D_FEATURE_LEVEL featureLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0
    };
    D3D_FEATURE_LEVEL obtainedLevel = D3D_FEATURE_LEVEL_11_0;

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    hr = D3D11CreateDevice(
        m_adapter.Get(),
        D3D_DRIVER_TYPE_UNKNOWN,
        nullptr,
        flags,
        featureLevels,
        ARRAYSIZE(featureLevels),
        D3D11_SDK_VERSION,
        &m_device,
        &obtainedLevel,
        &m_context);

    if (FAILED(hr)) {
        hr = D3D11CreateDevice(
            m_adapter.Get(),
            D3D_DRIVER_TYPE_UNKNOWN,
            nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            featureLevels,
            ARRAYSIZE(featureLevels),
            D3D11_SDK_VERSION,
            &m_device,
            &obtainedLevel,
            &m_context);
    }

    if (FAILED(hr)) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "D3D11CreateDevice failed: 0x%08X", static_cast<unsigned>(hr));
        Logger::error(buf);
        return false;
    }

    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(m_device.As(&mt))) {
        mt->SetMultithreadProtected(TRUE);
    }

    hr = MFCreateDXGIDeviceManager(&m_resetToken, &m_dxgiManager);
    if (FAILED(hr)) {
        Logger::error("MFCreateDXGIDeviceManager failed.");
        return false;
    }
    hr = m_dxgiManager->ResetDevice(m_device.Get(), m_resetToken);
    if (FAILED(hr)) {
        Logger::error("IMFDXGIDeviceManager::ResetDevice failed.");
        return false;
    }

    char msg[256];
    std::snprintf(msg, sizeof(msg), "D3D11Context initialized: %s (0x%04X, %s) @ %ux%u %uHz",
                  m_adapterName.c_str(), m_vendorId, muxModeString().c_str(),
                  m_desktopWidth, m_desktopHeight, m_refreshHz);
    Logger::info(msg);
    return true;
}

void D3D11Context::shutdown() {
    m_dxgiManager.Reset();
    m_context.Reset();
    m_device.Reset();
    m_primaryOutput.Reset();
    m_adapter.Reset();
    m_resetToken = 0;
}

} // namespace zephyrcap
