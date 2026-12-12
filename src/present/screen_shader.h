#pragma once

#include "screen_shader_settings.h"

#include <array>
#include <memory>
#include <wrl/client.h>

namespace moonsr {

class GpuDevice;

// Renders a full, output-sized, SDR BGRA scene into the back buffer. The input
// SRV must expose the stored sRGB values through its ordinary UNORM view.
class ScreenShaderPass {
public:
    static std::unique_ptr<ScreenShaderPass> Create(GpuDevice& gpu, std::wstring& error);

    bool Draw(ID3D11ShaderResourceView* source, ID3D11RenderTargetView* target, Size output,
              RectI content, Size capturedGrid, const ScreenShaderSettings& settings);
    bool DrawStack(ID3D11ShaderResourceView* source, ID3D11RenderTargetView* target, Size output,
                   RectI content, Size capturedGrid, const ScreenShaderStack& stack);
    ID3D11ShaderResourceView* ViewFor(ID3D11Texture2D* source);
    void ResetViews();

private:
    bool EnsureScratch(Size output, DXGI_FORMAT format, size_t count);

    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> constants_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> linear_;
    Size lastOutput_, lastGrid_;
    RectI lastContent_;
    ScreenShaderSettings lastSettings_;
    struct InputView {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> source;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
    };
    // A scene can alternate between unfiltered, AA and relief output.
    std::array<InputView, 3> inputViews_;
    size_t nextInputView_ = 0;
    struct ScratchTarget {
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
    };
    std::array<ScratchTarget, 2> scratch_;
    Size scratchSize_;
    DXGI_FORMAT scratchFormat_ = DXGI_FORMAT_UNKNOWN;
};

} // namespace moonsr
