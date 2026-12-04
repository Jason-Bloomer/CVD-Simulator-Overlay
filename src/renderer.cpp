// renderer.cpp - swap chain (DirectComposition or HWND), shaders, per-frame draw.
#include "renderer.h"
#include "screenshot.h"
#include <d3dcompiler.h>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace {

struct alignas(16) LabelConstants {
    float rect[4];    // NDC x0, y0, x1, y1
    int origin[4];    // pixel origin
    float opacity[4];
};

using PFN_D3DCompile = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR,
                                        LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);

std::wstring Widen(const char* s, size_t n) {
    std::wstring w;
    w.reserve(n);
    for (size_t i = 0; i < n && s[i]; ++i) w.push_back(static_cast<unsigned char>(s[i]));
    return w;
}

std::wstring HrText(const wchar_t* what, HRESULT hr) {
    wchar_t buf[160];
    swprintf(buf, 160, L"%ls failed (HRESULT 0x%08lX)", what, static_cast<unsigned long>(hr));
    return buf;
}

} // namespace

bool Renderer::Init(ID3D11Device* device, HWND hwnd, UINT width, UINT height, Presenter presenter,
                    const std::string& shaderSource, std::wstring* error) {
    Shutdown();
    device_ = device;
    device_->GetImmediateContext(&ctx_);
    width_ = width;
    height_ = height;

    if (!CompileShaders(shaderSource, error)) return false;
    if (!CreateSwapChain(hwnd, presenter, error)) return false;

    D3D11_BUFFER_DESC bd{};
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    bd.ByteWidth = sizeof(SimConstants);
    HRESULT hr = device_->CreateBuffer(&bd, nullptr, &simCB_);
    if (SUCCEEDED(hr)) {
        bd.ByteWidth = sizeof(LabelConstants);
        hr = device_->CreateBuffer(&bd, nullptr, &labelCB_);
    }
    if (FAILED(hr)) { if (error) *error = HrText(L"CreateBuffer", hr); return false; }

    D3D11_BLEND_DESC bl{};
    auto& rt = bl.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = D3D11_BLEND_ONE;              // premultiplied alpha
    rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOp = D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D11_BLEND_ZERO;        // keep destination alpha == 1
    rt.DestBlendAlpha = D3D11_BLEND_ONE;
    rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    hr = device_->CreateBlendState(&bl, &blendPremul_);
    if (FAILED(hr)) { if (error) *error = HrText(L"CreateBlendState", hr); return false; }

    D3D11_RASTERIZER_DESC rs{};
    rs.FillMode = D3D11_FILL_SOLID;
    rs.CullMode = D3D11_CULL_NONE;
    rs.DepthClipEnable = TRUE;
    hr = device_->CreateRasterizerState(&rs, &raster_);
    if (FAILED(hr)) { if (error) *error = HrText(L"CreateRasterizerState", hr); return false; }
    return true;
}

void Renderer::Shutdown() {
    if (ctx_) {
        ctx_->ClearState();
        ctx_->Flush();
    }
    rtv_.Reset();
    dcompVisual_.Reset();
    dcompTarget_.Reset();
    dcompDevice_.Reset();
    swap_.Reset();
    vsFull_.Reset(); vsLabel_.Reset(); psMain_.Reset(); psLabel_.Reset(); psDiff_.Reset();
    diffRtv_.Reset(); diffTex_.Reset(); diffQuery_.Reset(); diffW_ = diffH_ = 0;
    simCB_.Reset(); labelCB_.Reset(); blendPremul_.Reset(); raster_.Reset();
    ctx_.Reset();
    device_.Reset();
    width_ = height_ = 0;
}

bool Renderer::CompileShaders(const std::string& src, std::wstring* error) {
    // d3dcompiler_47.dll is an operating-system component on Windows 10/11.
    static HMODULE compilerDll = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto compile = compilerDll ? reinterpret_cast<PFN_D3DCompile>(GetProcAddress(compilerDll, "D3DCompile")) : nullptr;
    if (!compile) { if (error) *error = L"d3dcompiler_47.dll (part of Windows) could not be loaded."; return false; }

    auto build = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& code) -> bool {
        ComPtr<ID3DBlob> errors;
        HRESULT hr = compile(src.data(), src.size(), "shaders.hlsl", nullptr, nullptr, entry, target,
                             D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &errors);
        if (FAILED(hr)) {
            if (error) {
                *error = L"Shader compilation failed: ";
                if (errors) *error += Widen(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
            }
            return false;
        }
        return true;
    };
    ComPtr<ID3DBlob> b;
    if (!build("VSFullscreen", "vs_4_0", b) ||
        FAILED(device_->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &vsFull_))) return false;
    if (!build("PSMain", "ps_4_0", b) ||
        FAILED(device_->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &psMain_))) return false;
    if (!build("VSLabel", "vs_4_0", b) ||
        FAILED(device_->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &vsLabel_))) return false;
    if (!build("PSLabel", "ps_4_0", b) ||
        FAILED(device_->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &psLabel_))) return false;
    if (!build("PSDiff", "ps_4_0", b) ||
        FAILED(device_->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &psDiff_))) return false;
    return true;
}

bool Renderer::CreateSwapChain(HWND hwnd, Presenter presenter, std::wstring* error) {
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    HRESULT hr = device_.As(&dxgiDevice);
    if (SUCCEEDED(hr)) hr = dxgiDevice->GetAdapter(&adapter);
    if (SUCCEEDED(hr)) hr = adapter->GetParent(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) { if (error) *error = HrText(L"DXGI factory lookup", hr); return false; }

    // Keep latency to a single queued frame.
    ComPtr<IDXGIDevice1> dxgiDevice1;
    if (SUCCEEDED(device_.As(&dxgiDevice1))) dxgiDevice1->SetMaximumFrameLatency(1);

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = width_;
    sd.Height = height_;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;

    if (presenter == Presenter::DirectComposition) {
        // Flip-model swap chain composed by DWM through DirectComposition, on a
        // WS_EX_NOREDIRECTIONBITMAP window: no redirection surface, no extra copy.
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        sd.Scaling = DXGI_SCALING_STRETCH;
        sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;   // we always write alpha = 1
        hr = factory->CreateSwapChainForComposition(device_.Get(), &sd, nullptr, &swap_);
        if (SUCCEEDED(hr)) hr = DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(&dcompDevice_));
        if (SUCCEEDED(hr)) hr = dcompDevice_->CreateTargetForHwnd(hwnd, TRUE, &dcompTarget_);
        if (SUCCEEDED(hr)) hr = dcompDevice_->CreateVisual(&dcompVisual_);
        if (SUCCEEDED(hr)) hr = dcompVisual_->SetContent(swap_.Get());
        if (SUCCEEDED(hr)) hr = dcompTarget_->SetRoot(dcompVisual_.Get());
        if (SUCCEEDED(hr)) hr = dcompDevice_->Commit();
        if (FAILED(hr)) { if (error) *error = HrText(L"DirectComposition swap chain", hr); return false; }
    } else {
        // Fallback presenter for a classic redirected layered window
        // (SetLayeredWindowAttributes + WS_EX_TRANSPARENT).  The bit-block-transfer
        // model is the long-established, universally supported path for those.
        sd.Scaling = DXGI_SCALING_STRETCH;
        sd.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        sd.BufferCount = 1;
        hr = factory->CreateSwapChainForHwnd(device_.Get(), hwnd, &sd, nullptr, nullptr, &swap_);
        if (FAILED(hr)) {
            sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            sd.BufferCount = 2;
            sd.Scaling = DXGI_SCALING_NONE;
            sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
            hr = factory->CreateSwapChainForHwnd(device_.Get(), hwnd, &sd, nullptr, nullptr, &swap_);
        }
        if (FAILED(hr)) { if (error) *error = HrText(L"CreateSwapChainForHwnd", hr); return false; }
        factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    }

    ComPtr<ID3D11Texture2D> back;
    hr = swap_->GetBuffer(0, IID_PPV_ARGS(&back));
    if (SUCCEEDED(hr)) hr = device_->CreateRenderTargetView(back.Get(), nullptr, &rtv_);
    if (FAILED(hr)) { if (error) *error = HrText(L"Back buffer view", hr); return false; }
    return true;
}

void Renderer::Draw(ID3D11RenderTargetView* rtv, const SimConstants& sim, ID3D11ShaderResourceView* desktop,
                    const std::vector<LabelDraw>& labels) {
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(ctx_->Map(simCB_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        std::memcpy(m.pData, &sim, sizeof(sim));
        ctx_->Unmap(simCB_.Get(), 0);
    }

    D3D11_VIEWPORT vp{ 0.0f, 0.0f, float(width_), float(height_), 0.0f, 1.0f };
    ctx_->RSSetViewports(1, &vp);
    ctx_->RSSetState(raster_.Get());
    ctx_->OMSetRenderTargets(1, &rtv, nullptr);
    ctx_->IASetInputLayout(nullptr);

    // Pass 1: simulation (one full-screen triangle, opaque).
    ctx_->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx_->VSSetShader(vsFull_.Get(), nullptr, 0);
    ctx_->PSSetShader(psMain_.Get(), nullptr, 0);
    ID3D11Buffer* cb0 = simCB_.Get();
    ctx_->PSSetConstantBuffers(0, 1, &cb0);
    ctx_->PSSetShaderResources(0, 1, &desktop);
    ctx_->Draw(3, 0);

    // Pass 2: HUD labels (premultiplied alpha).
    if (!labels.empty()) {
        ctx_->OMSetBlendState(blendPremul_.Get(), nullptr, 0xFFFFFFFF);
        ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx_->VSSetShader(vsLabel_.Get(), nullptr, 0);
        ctx_->PSSetShader(psLabel_.Get(), nullptr, 0);
        ID3D11Buffer* cb1 = labelCB_.Get();
        ctx_->VSSetConstantBuffers(1, 1, &cb1);
        ctx_->PSSetConstantBuffers(1, 1, &cb1);
        for (const LabelDraw& l : labels) {
            if (!l.tex || !l.tex->srv) continue;
            LabelConstants lc{};
            float x0 = float(l.x), y0 = float(l.y);
            float x1 = x0 + l.tex->width, y1 = y0 + l.tex->height;
            lc.rect[0] = x0 / width_ * 2.0f - 1.0f;
            lc.rect[1] = 1.0f - y0 / height_ * 2.0f;
            lc.rect[2] = x1 / width_ * 2.0f - 1.0f;
            lc.rect[3] = 1.0f - y1 / height_ * 2.0f;
            lc.origin[0] = l.x;
            lc.origin[1] = l.y;
            lc.opacity[0] = l.opacity;
            if (SUCCEEDED(ctx_->Map(labelCB_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                std::memcpy(m.pData, &lc, sizeof(lc));
                ctx_->Unmap(labelCB_.Get(), 0);
            }
            ID3D11ShaderResourceView* srv = l.tex->srv.Get();
            ctx_->PSSetShaderResources(1, 1, &srv);
            ctx_->Draw(4, 0);
        }
    }

    ID3D11ShaderResourceView* nulls[2] = { nullptr, nullptr };
    ctx_->PSSetShaderResources(0, 2, nulls);
}

HRESULT Renderer::DrawAndPresent(const SimConstants& sim, ID3D11ShaderResourceView* desktop,
                                 const std::vector<LabelDraw>& labels) {
    if (!swap_ || !rtv_) return E_UNEXPECTED;
    Draw(rtv_.Get(), sim, desktop, labels);
    return swap_->Present(1, 0);
}

bool Renderer::FramesDiffer(ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, UINT w, UINT h) {
    if (!a || !b || !psDiff_ || w == 0 || h == 0) return true;
    if (!diffRtv_ || diffW_ != w || diffH_ != h) {
        diffRtv_.Reset();
        diffTex_.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(device_->CreateTexture2D(&td, nullptr, &diffTex_)) ||
            FAILED(device_->CreateRenderTargetView(diffTex_.Get(), nullptr, &diffRtv_))) {
            diffRtv_.Reset();
            diffTex_.Reset();
            return true;
        }
        diffW_ = w;
        diffH_ = h;
    }
    if (!diffQuery_) {
        D3D11_QUERY_DESC qd{ D3D11_QUERY_OCCLUSION, 0 };
        if (FAILED(device_->CreateQuery(&qd, &diffQuery_))) return true;
    }
    D3D11_VIEWPORT vp{ 0.0f, 0.0f, float(w), float(h), 0.0f, 1.0f };
    ctx_->RSSetViewports(1, &vp);
    ctx_->RSSetState(raster_.Get());
    ID3D11RenderTargetView* rtv = diffRtv_.Get();
    ctx_->OMSetRenderTargets(1, &rtv, nullptr);
    ctx_->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    ctx_->IASetInputLayout(nullptr);
    ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx_->VSSetShader(vsFull_.Get(), nullptr, 0);
    ctx_->PSSetShader(psDiff_.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srvs[2] = { a, b };
    ctx_->PSSetShaderResources(2, 2, srvs);
    ctx_->Begin(diffQuery_.Get());
    ctx_->Draw(3, 0);
    ctx_->End(diffQuery_.Get());
    ID3D11ShaderResourceView* nulls[2] = { nullptr, nullptr };
    ctx_->PSSetShaderResources(2, 2, nulls);

    UINT64 samples = 0;
    const ULONGLONG start = GetTickCount64();
    HRESULT hr;
    while ((hr = ctx_->GetData(diffQuery_.Get(), &samples, sizeof(samples), 0)) == S_FALSE) {
        if (GetTickCount64() - start > 50) return true;   // don't stall: assume changed
        SwitchToThread();
    }
    return FAILED(hr) || samples > 0;
}

bool Renderer::SaveScreenshot(const SimConstants& sim, ID3D11ShaderResourceView* desktop,
                              const std::vector<LabelDraw>& labels, const std::wstring& path) {
    if (!device_) return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = width_;
    td.Height = height_;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> target, staging;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &target))) return false;
    if (FAILED(device_->CreateRenderTargetView(target.Get(), nullptr, &rtv))) return false;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &staging))) return false;

    Draw(rtv.Get(), sim, desktop, labels);
    ctx_->CopyResource(staging.Get(), target.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    bool ok = SavePngBGRA(path, static_cast<const uint8_t*>(m.pData), int(width_), int(height_), int(m.RowPitch));
    ctx_->Unmap(staging.Get(), 0);
    return ok;
}
