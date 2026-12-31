#pragma once

#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <cstdint>

namespace zephyrcap {

enum class AcquireStatus {
    NewFrame,
    NoChange,
    AccessLost,
    Error,
};

class DesktopDuplicator {
public:
    DesktopDuplicator() = default;
    ~DesktopDuplicator();

    bool init(ID3D11Device* device, IDXGIOutput1* output);
    void shutdown();

    AcquireStatus acquireFrame(UINT timeoutMs, Microsoft::WRL::ComPtr<ID3D11Texture2D>& outTexture);
    void releaseFrame();

private:
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> m_dupl;
    bool m_frameAcquired = false;
    bool m_gotInitialFrame = false;
};

} // namespace zephyrcap
