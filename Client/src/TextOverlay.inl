#include "TextOverlay.h"
#include <map>
#include <memory>
namespace Overlay {
// Cache white antialiased glyph coverage. Colour and position change without
// rebuilding a label. Managed textures survive a D3D9 device reset.
struct Texture {
    IDirect3DTexture9 *image = nullptr;
    int w = 0, h = 0;
    ~Texture() {
        if (image)
            image->Release();
    }
    bool create(IDirect3DDevice9 *device, const Label &label) {
        WCHAR str[257]{};
        int len = MultiByteToWideChar(CP_UTF8, 0, label.text.data(), int(label.text.size()), str, 256);
        if (len <= 0)
            return false;
        HDC dc = CreateCompatibleDC(nullptr);
        if (!dc)
            return false;
        HFONT font = CreateFontW(-label.size, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH,
                                 L"Segoe UI");
        auto old = SelectObject(dc, font);
        SIZE bounds{};
        GetTextExtentPoint32W(dc, str, len, &bounds);
        w = std::min(2048, int(bounds.cx) + 4);
        h = std::min(128, int(bounds.cy) + 4);
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
        void *bits = nullptr;
        auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bitmap && bits) {
            auto previous = SelectObject(dc, bitmap);
            PatBlt(dc, 0, 0, w, h, BLACKNESS);
            SetTextColor(dc, RGB(255, 255, 255));
            SetBkMode(dc, TRANSPARENT);
            TextOutW(dc, 2, 2, str, len);
            GdiFlush();
            if (SUCCEEDED(
                    device->CreateTexture(w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &image, nullptr))) {
                D3DLOCKED_RECT lock{};
                if (SUCCEEDED(image->LockRect(0, &lock, nullptr, 0))) {
                    for (int y = 0; y < h; ++y) {
                        auto row =
                            reinterpret_cast<DWORD *>(static_cast<char *>(lock.pBits) + y * lock.Pitch);
                        for (int x = 0; x < w; ++x)
                            row[x] = 0xffffff | (static_cast<DWORD *>(bits)[y * w + x] << 24);
                    }
                    image->UnlockRect(0);
                } else {
                    image->Release();
                    image = nullptr;
                }
            }
            SelectObject(dc, previous);
            DeleteObject(bitmap);
        }
        SelectObject(dc, old);
        DeleteObject(font);
        DeleteDC(dc);
        return image != nullptr;
    }
};
// State blocks store render states but not the depth/stencil binding.
// Keep UI draws off the game's shadow surface. This runs only at Present,
// after the last world pass, since unbinding can discard transient depth.
struct OverlayState {
    IDirect3DDevice9 *device;
    IDirect3DStateBlock9 *block = nullptr;
    IDirect3DSurface9 *depth = nullptr;
    DWORD stencil = FALSE;
    bool captured = false;

    bool capture() {
        if (FAILED(device->CreateStateBlock(D3DSBT_ALL, &block)) || FAILED(block->Capture()) ||
            FAILED(device->GetRenderState(D3DRS_STENCILENABLE, &stencil)))
            return false;
        auto result = device->GetDepthStencilSurface(&depth);
        captured = result == D3DERR_NOTFOUND ||
                   (SUCCEEDED(result) && SUCCEEDED(device->SetDepthStencilSurface(nullptr)));
        return captured;
    }
    ~OverlayState() {
        if (captured) {
            if (depth)
                device->SetDepthStencilSurface(depth);
            block->Apply();
            device->SetRenderState(D3DRS_STENCILENABLE, stencil);
        }
        if (depth)
            depth->Release();
        if (block)
            block->Release();
    }
};
void render(IDirect3DDevice9 *d) {
    D3DVIEWPORT9 vp{};
    if (FAILED(d->GetViewport(&vp)))
        return;
    width = vp.Width;
    height = vp.Height;
    using Key = std::pair<int, std::string>;
    static std::map<Key, std::unique_ptr<Texture>> cache;
    if (labels.empty()) {
        cache.clear();
        return;
    }
    OverlayState state{d};
    if (!state.capture())
        return;
    if (cache.size() > 192)
        cache.clear();
    d->SetVertexShader(nullptr);
    d->SetPixelShader(nullptr);
    d->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    for (auto key :
         {D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ALPHATESTENABLE, D3DRS_FOGENABLE, D3DRS_LIGHTING,
          D3DRS_SCISSORTESTENABLE, D3DRS_STENCILENABLE, D3DRS_SEPARATEALPHABLENDENABLE})
        d->SetRenderState(key, FALSE);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 15);
    // Preserve subpixel motion of projected labels regardless of the
    // sampler last used by the game.
    d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    d->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    d->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    for (auto k : {D3DTSS_COLORARG1, D3DTSS_ALPHAARG1})
        d->SetTextureStageState(0, k, D3DTA_TEXTURE);
    for (auto k : {D3DTSS_COLORARG2, D3DTSS_ALPHAARG2})
        d->SetTextureStageState(0, k, D3DTA_DIFFUSE);
    d->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
    d->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    struct Vertex {
        float x, y, z, w;
        DWORD color;
        float u, v;
    };
    for (auto &l : labels) {
        if (l.width > 0) {
            float x = l.x - .5f, y = l.y - .5f, r = x + l.width, b = y + l.height;
            DWORD c = l.color;
            Vertex v[] = {
                {x, y, 0, 1, c, 0, 0}, {r, y, 0, 1, c, 1, 0}, {x, b, 0, 1, c, 0, 1}, {r, b, 0, 1, c, 1, 1}};
            d->SetTexture(0, nullptr);
            for (auto k : {D3DTSS_COLOROP, D3DTSS_ALPHAOP})
                d->SetTextureStageState(0, k, D3DTOP_SELECTARG2);
            d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(Vertex));
            for (auto k : {D3DTSS_COLOROP, D3DTSS_ALPHAOP})
                d->SetTextureStageState(0, k, D3DTOP_MODULATE);
            continue;
        }
        float left = l.x, top = l.y;
        if (l.entity && (!projectEntity || !projectEntity(l, left, top)))
            continue;
        auto &tex = cache[{l.size, l.text}];
        if (!tex) {
            tex = std::make_unique<Texture>();
            tex->create(d, l);
        }
        if (!tex->image)
            continue;
        d->SetTexture(0, tex->image);
        for (int i = 1; i >= 0; --i) {
            DWORD c = i ? l.color & 0xff000000 : l.color;
            float x = (left - (l.center ? tex->w * .5f : 0)) + i - .5f, y = top + i - .5f;
            float r = x + tex->w, b = y + tex->h;
            Vertex v[] = {
                {x, y, 0, 1, c, 0, 0}, {r, y, 0, 1, c, 1, 0}, {x, b, 0, 1, c, 0, 1}, {r, b, 0, 1, c, 1, 1}};
            d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(Vertex));
        }
    }
}
} // namespace Overlay
