#pragma once

#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <mfapi.h>
#include <mfobjects.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>

namespace zephyrcap {

class D3D11Context {
public:
    D3D11Context() = default;
    ~D3D11Context();

    bool init();
    void shutdown();

    ID3D11Device* device() const { return m_device.Get(); }
    ID3D11DeviceContext* context() const { return m_context.Get(); }
    IDXGIOutput1* primaryOutput() const { return m_primaryOutput.Get(); }
    IMFDXGIDeviceManager* dxgiDeviceManager() const { return m_dxgiManager.Get(); }
    UINT resetToken() const { return m_resetToken; }

    uint32_t adapterVendorId() const { return m_vendorId; }
    std::string adapterName() const { return m_adapterName; }
    std::string muxModeString() const;
    uint32_t desktopWidth() const { return m_desktopWidth; }
    uint32_t desktopHeight() const { return m_desktopHeight; }
    uint32_t monitorRefreshHz() const { return m_refreshHz; }

private:
    Microsoft::WRL::ComPtr<IDXGIAdapter1> m_adapter;
    Microsoft::WRL::ComPtr<IDXGIOutput1> m_primaryOutput;
    Microsoft::WRL::ComPtr<ID3D11Device> m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> m_dxgiManager;
    UINT m_resetToken = 0;

    uint32_t m_vendorId = 0;
    std::string m_adapterName;
    uint32_t m_desktopWidth = 2560;
    uint32_t m_desktopHeight = 1600;
    uint32_t m_refreshHz = 240;
};

} // namespace zephyrcap
