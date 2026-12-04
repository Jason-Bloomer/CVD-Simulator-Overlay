// textlabel.h - HUD text rendered once with GDI into a premultiplied-alpha texture.
#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <string>
#include <unordered_map>

struct LabelStyle {
    int pixelHeight = 16;
    bool bold = true;
    bool monospace = false;
    float backgroundAlpha = 0.72f;
    int padding = 8;
    bool operator==(const LabelStyle& o) const {
        return pixelHeight == o.pixelHeight && bold == o.bold && monospace == o.monospace &&
               backgroundAlpha == o.backgroundAlpha && padding == o.padding;
    }
};

struct LabelTexture {
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
    int width = 0;
    int height = 0;
};

// Creates an immutable texture from top-down premultiplied BGRA pixels.
bool CreatePixelTexture(ID3D11Device* dev, int w, int h, const unsigned int* bgra, LabelTexture* out);

// Caches label textures by (text, style).  Rebuilt only when the text changes.
class LabelCache {
public:
    void SetDevice(ID3D11Device* device) { device_ = device; cache_.clear(); }
    void Clear() { cache_.clear(); device_.Reset(); }
    const LabelTexture* Get(const std::wstring& text, const LabelStyle& style);
    void Trim(size_t maxEntries = 64) { if (cache_.size() > maxEntries) cache_.clear(); }

private:
    static bool Render(ID3D11Device* dev, const std::wstring& text, const LabelStyle& st, LabelTexture* out);
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    std::unordered_map<std::wstring, LabelTexture> cache_;
};
