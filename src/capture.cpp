// capture.cpp - DXGI Desktop Duplication.
//
// The overlay window itself is excluded from capture with
// SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE), so what we duplicate is the
// desktop *underneath* the overlay - no feedback loop in the image.  (On some
// Windows builds AcquireNextFrame still wakes when the excluded window presents;
// the caller compares incoming vs current on the GPU and drops identical frames.)
#include "capture.h"
#include <utility>

using Microsoft::WRL::ComPtr;

HRESULT DesktopCapture::Init(ID3D11Device* device, IDXGIOutput* output) {
    Release();
    device_ = device;
    device_->GetImmediateContext(&ctx_);

    HRESULT hr = E_FAIL;
    // Prefer DuplicateOutput1 (Win10 1703+): explicitly request 8-bit BGRA so an
    // HDR desktop is converted by the OS instead of failing.  Requires per-monitor
    // DPI awareness, which our manifest declares.
    ComPtr<IDXGIOutput5> out5;
    if (SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&out5)))) {
        const DXGI_FORMAT formats[] = { DXGI_FORMAT_B8G8R8A8_UNORM };
        hr = out5->DuplicateOutput1(device_.Get(), 0, 1, formats, &dup_);
    }
    if (FAILED(hr)) {
        ComPtr<IDXGIOutput1> out1;
        hr = output->QueryInterface(IID_PPV_ARGS(&out1));
        if (SUCCEEDED(hr)) hr = out1->DuplicateOutput(device_.Get(), &dup_);
    }
    if (FAILED(hr)) { dup_.Reset(); return hr; }

    DXGI_OUTDUPL_DESC desc{};
    dup_->GetDesc(&desc);
    rotation_ = desc.Rotation == DXGI_MODE_ROTATION_UNSPECIFIED ? DXGI_MODE_ROTATION_IDENTITY : desc.Rotation;
    return S_OK;
}

void DesktopCapture::Release() {
    currentSrv_.Reset();
    incomingSrv_.Reset();
    current_.Reset();
    incoming_.Reset();
    dup_.Reset();
    ctx_.Reset();
    device_.Reset();
    haveIncoming_ = false;
    hasCurrent_ = false;
    texW_ = texH_ = 0;
    fmt_ = DXGI_FORMAT_UNKNOWN;
}

bool DesktopCapture::EnsureTextures(const D3D11_TEXTURE2D_DESC& fd) {
    if (current_ && fd.Width == texW_ && fd.Height == texH_ && fd.Format == fmt_) return true;
    currentSrv_.Reset(); incomingSrv_.Reset(); current_.Reset(); incoming_.Reset();
    haveIncoming_ = false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = fd.Width;
    td.Height = fd.Height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = fd.Format;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> a, b;
    ComPtr<ID3D11ShaderResourceView> sa, sb;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &a)) || FAILED(device_->CreateTexture2D(&td, nullptr, &b)) ||
        FAILED(device_->CreateShaderResourceView(a.Get(), nullptr, &sa)) ||
        FAILED(device_->CreateShaderResourceView(b.Get(), nullptr, &sb)))
        return false;
    current_ = a;
    currentSrv_ = sa;
    incoming_ = b;
    incomingSrv_ = sb;
    hasCurrent_ = false;   // nothing valid in "current" until the first Commit()
    texW_ = fd.Width;
    texH_ = fd.Height;
    fmt_ = fd.Format;
    return true;
}

DesktopCapture::Result DesktopCapture::Acquire(unsigned timeoutMs) {
    if (!dup_) return Result::Lost;

    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> resource;
    HRESULT hr = dup_->AcquireNextFrame(timeoutMs, &info, &resource);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) return Result::NoChange;
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) return Result::DeviceLost;
    if (FAILED(hr)) return Result::Lost;  // ACCESS_LOST (mode change, secure desktop...)

    Result result = Result::NoChange;
    // LastPresentTime == 0 means only the mouse pointer changed.
    if (info.LastPresentTime.QuadPart != 0 || !hasCurrent_) {
        ComPtr<ID3D11Texture2D> frame;
        if (SUCCEEDED(resource.As(&frame))) {
            D3D11_TEXTURE2D_DESC fd{};
            frame->GetDesc(&fd);
            if (EnsureTextures(fd)) {
                ID3D11ShaderResourceView* nullSrv[4] = {};
                ctx_->PSSetShaderResources(0, 4, nullSrv);   // never write a bound resource
                ctx_->CopyResource(incoming_.Get(), frame.Get());
                haveIncoming_ = true;
                result = Result::NewFrame;
            }
        }
    }
    hr = dup_->ReleaseFrame();
    if (hr == DXGI_ERROR_ACCESS_LOST && result != Result::NewFrame) return Result::Lost;
    return result;
}

void DesktopCapture::Commit() {
    if (!haveIncoming_) return;
    std::swap(current_, incoming_);
    std::swap(currentSrv_, incomingSrv_);
    haveIncoming_ = false;
    hasCurrent_ = true;
}
