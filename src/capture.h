// capture.h - DXGI Desktop Duplication of one output into GPU textures.
#pragma once
#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

class DesktopCapture {
public:
    enum class Result { NoChange, NewFrame, Lost, DeviceLost };

    // Returns S_OK or a failure HRESULT (E_ACCESSDENIED while a secure desktop
    // is shown, DXGI_ERROR_NOT_CURRENTLY_AVAILABLE if too many duplications...).
    HRESULT Init(ID3D11Device* device, IDXGIOutput* output);
    void Release();

    // Waits up to timeoutMs for a desktop update and copies it into the
    // *incoming* texture.  Call Commit() to make it the current image, or skip
    // it (e.g. when it is pixel-identical to the current image).
    Result Acquire(unsigned timeoutMs);
    void Commit();
    void Discard() { haveIncoming_ = false; }

    bool HasImage() const { return hasCurrent_; }
    bool HasIncoming() const { return haveIncoming_; }
    ID3D11ShaderResourceView* SRV() const { return hasCurrent_ ? currentSrv_.Get() : nullptr; }
    ID3D11ShaderResourceView* IncomingSRV() const { return haveIncoming_ ? incomingSrv_.Get() : nullptr; }
    ID3D11Texture2D* IncomingTexture() const { return haveIncoming_ ? incoming_.Get() : nullptr; }
    UINT TexWidth() const { return texW_; }
    UINT TexHeight() const { return texH_; }
    DXGI_MODE_ROTATION Rotation() const { return rotation_; }

private:
    bool EnsureTextures(const D3D11_TEXTURE2D_DESC& fd);

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx_;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> dup_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> current_, incoming_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> currentSrv_, incomingSrv_;
    bool haveIncoming_ = false;
    bool hasCurrent_ = false;
    UINT texW_ = 0, texH_ = 0;
    DXGI_FORMAT fmt_ = DXGI_FORMAT_UNKNOWN;
    DXGI_MODE_ROTATION rotation_ = DXGI_MODE_ROTATION_IDENTITY;
};
