// renderer.h - Direct3D 11 presentation of the simulated desktop.
#pragma once
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <wrl/client.h>
#include <string>
#include <vector>
#include "textlabel.h"

enum class Presenter { DirectComposition = 0, Hwnd = 1 };

// Mirrors cbuffer SimParams in shaders.hlsl (480 bytes, 16-byte aligned).
struct alignas(16) SimConstants {
    float rowsA[12][4];
    float rowsB[12][4];
    float normal[4][4];
    int layout, divider, rotation, transfer;
    int outW, outH, texW, texH;
};
static_assert(sizeof(SimConstants) == 480, "cbuffer layout mismatch");

struct LabelDraw {
    const LabelTexture* tex = nullptr;
    int x = 0, y = 0;
    float opacity = 1.0f;
};

class Renderer {
public:
    bool Init(ID3D11Device* device, HWND hwnd, UINT width, UINT height, Presenter presenter,
              const std::string& shaderSource, std::wstring* error);
    void Shutdown();

    UINT Width() const { return width_; }
    UINT Height() const { return height_; }

    // Draws into the swap chain back buffer and presents.  Returns the Present HRESULT.
    HRESULT DrawAndPresent(const SimConstants& sim, ID3D11ShaderResourceView* desktop,
                           const std::vector<LabelDraw>& labels);
    // True if the two desktop images differ in at least one pixel (GPU occlusion
    // query).  Errs on the side of "different".
    bool FramesDiffer(ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, UINT w, UINT h);
    // Renders the same frame off-screen and writes it to a PNG file.
    bool SaveScreenshot(const SimConstants& sim, ID3D11ShaderResourceView* desktop,
                        const std::vector<LabelDraw>& labels, const std::wstring& path);

private:
    bool CreateSwapChain(HWND hwnd, Presenter presenter, std::wstring* error);
    bool CompileShaders(const std::string& src, std::wstring* error);
    void Draw(ID3D11RenderTargetView* rtv, const SimConstants& sim, ID3D11ShaderResourceView* desktop,
              const std::vector<LabelDraw>& labels);

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_;
    Microsoft::WRL::ComPtr<IDCompositionDevice> dcompDevice_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> dcompTarget_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> dcompVisual_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vsFull_, vsLabel_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> psMain_, psLabel_, psDiff_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> diffTex_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> diffRtv_;
    Microsoft::WRL::ComPtr<ID3D11Query> diffQuery_;
    UINT diffW_ = 0, diffH_ = 0;
    Microsoft::WRL::ComPtr<ID3D11Buffer> simCB_, labelCB_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> blendPremul_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster_;
    UINT width_ = 0, height_ = 0;
};
