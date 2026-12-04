// textlabel.cpp - GDI text -> D3D11 texture (premultiplied alpha, rounded box).
#include "textlabel.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

const LabelTexture* LabelCache::Get(const std::wstring& text, const LabelStyle& st) {
    if (!device_ || text.empty()) return nullptr;
    std::wstring key = text;
    key += L'\x1F';
    key += std::to_wstring(st.pixelHeight) + L"|" + std::to_wstring(st.bold) + L"|" +
           std::to_wstring(st.monospace) + L"|" + std::to_wstring(int(st.backgroundAlpha * 1000)) +
           L"|" + std::to_wstring(st.padding);
    auto it = cache_.find(key);
    if (it != cache_.end()) return &it->second;
    Trim();
    LabelTexture tex;
    if (!Render(device_.Get(), text, st, &tex)) return nullptr;
    return &(cache_[key] = tex);
}

bool LabelCache::Render(ID3D11Device* dev, const std::wstring& text, const LabelStyle& st, LabelTexture* out) {
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    HFONT font = CreateFontW(-st.pixelHeight, 0, 0, 0, st.bold ? FW_SEMIBOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                             (st.monospace ? FIXED_PITCH : VARIABLE_PITCH) | FF_DONTCARE,
                             st.monospace ? L"Consolas" : L"Segoe UI");
    HGDIOBJ oldFont = SelectObject(dc, font);

    RECT rc{ 0, 0, 0, 0 };
    const UINT fmt = DT_NOPREFIX | DT_LEFT | DT_TOP | DT_EXPANDTABS;
    DrawTextW(dc, text.c_str(), -1, &rc, fmt | DT_CALCRECT);
    const int pad = st.padding;
    const int w = std::max<LONG>(1, rc.right) + 2 * pad;
    const int h = std::max<LONG>(1, rc.bottom) + 2 * pad;

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (bmp && bits) {
        HGDIOBJ oldBmp = SelectObject(dc, bmp);
        std::fill_n(static_cast<uint32_t*>(bits), size_t(w) * h, 0u);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT tr{ pad, pad, w - pad, h - pad };
        DrawTextW(dc, text.c_str(), -1, &tr, fmt);
        GdiFlush();

        // GDI leaves alpha undefined: derive coverage from the (grey) text and
        // composite white text over a translucent black rounded box.
        std::vector<uint32_t> px(size_t(w) * h);
        const uint32_t* src = static_cast<const uint32_t*>(bits);
        const float radius = std::min(6.0f, std::min(w, h) * 0.5f);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                uint32_t s = src[size_t(y) * w + x];
                float cov = float(std::max({ (s >> 16) & 0xFFu, (s >> 8) & 0xFFu, s & 0xFFu })) / 255.0f;
                // rounded-corner mask for the background box
                float bg = st.backgroundAlpha;
                float cx = std::clamp(x + 0.5f, radius, w - radius);
                float cy = std::clamp(y + 0.5f, radius, h - radius);
                float d = std::hypot(x + 0.5f - cx, y + 0.5f - cy);
                bg *= std::clamp(radius + 0.5f - d, 0.0f, 1.0f);
                float a = cov + (1.0f - cov) * bg;       // premultiplied alpha
                uint32_t c8 = uint32_t(std::lround(cov * 255.0f));
                uint32_t a8 = uint32_t(std::lround(a * 255.0f));
                px[size_t(y) * w + x] = (a8 << 24) | (c8 << 16) | (c8 << 8) | c8;   // BGRA
            }
        }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{ px.data(), UINT(w * 4), 0 };
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
        if (SUCCEEDED(dev->CreateTexture2D(&td, &init, &tex)) &&
            SUCCEEDED(dev->CreateShaderResourceView(tex.Get(), nullptr, &out->srv))) {
            out->width = w;
            out->height = h;
            ok = true;
        }
        SelectObject(dc, oldBmp);
    }
    if (bmp) DeleteObject(bmp);
    SelectObject(dc, oldFont);
    DeleteObject(font);
    DeleteDC(dc);
    return ok;
}

bool CreatePixelTexture(ID3D11Device* dev, int w, int h, const unsigned int* bgra, LabelTexture* out) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{ bgra, UINT(w * 4), 0 };
    Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
    if (FAILED(dev->CreateTexture2D(&td, &init, &tex)) ||
        FAILED(dev->CreateShaderResourceView(tex.Get(), nullptr, &out->srv)))
        return false;
    out->width = w;
    out->height = h;
    return true;
}
