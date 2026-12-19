#include "D3DHooks.h"
#include "Multiplayer.h"
#include "d3d9.h"
#include "scan.h"
#include "xxhash.h"
#include "Core.h"
#include "d3dcompiler.h"
#include <filesystem>
#include <fstream>
#include <algorithm>

#include "TextOverlay.inl"
namespace D3DHooks {

    bool ExtractMode = false;
    int LocalSlot = 0;
    // PC renderer used by both builds. It copies these parameters for
    // CreateDevice and every Reset, including resolution and AA changes.
    struct Renderer {
        BYTE reset, lost;
        BYTE reserved[0x158 - 2];
        BYTE windowed;
        BYTE padding[7];
        IDirect3D9* api;
        IDirect3DDevice9* device;
        D3DDEVTYPE type;
        D3DPRESENT_PARAMETERS params;
        HWND focus;
    };
    static_assert(offsetof(Renderer, device) == 0x164);
    static_assert(offsetof(Renderer, focus) == 0x1a4);
    static InlineHook createDeviceHook, presentHook, createPixelShaderHook;
    static XXH64_hash_t const seed = 0;

    static size_t GetShaderSize(const DWORD* code) {
        size_t i = 0;
        while (code[i] != D3DSIO_END) {
            i++;
        }
        return (i + 1) * sizeof(DWORD);
    }

    static std::string ReadTextFile(const std::wstring& path)
    {
        std::ifstream file(path);
        file.exceptions(std::ios::failbit | std::ios::badbit);

        return std::string(
            (std::istreambuf_iterator<char>(file)),
            std::istreambuf_iterator<char>()
        );
    }

    static HRESULT __stdcall CreatePixelShader_Hook(IDirect3DDevice9* device, DWORD* pFunction, IDirect3DPixelShader9** ppShader) {
        size_t size = GetShaderSize(pFunction);
        XXH64_hash_t hash = XXH64(pFunction, size, seed);
        std::wstring fileLoc = Core::Directory + L"\\data\\shaders\\" + std::to_wstring(hash) + L".hlsl";
        if (std::filesystem::exists(fileLoc))
        {
            std::string hlsl = ReadTextFile(fileLoc);
            ID3DBlob *compiledShader = nullptr, *errors = nullptr;
            HRESULT result = D3DCompile(hlsl.c_str(), hlsl.size(), "Shader", nullptr, nullptr, "main", "ps_3_0",
                                        0, 0, &compiledShader, &errors);
            if (errors) {
                printf("%s\n", static_cast<const char*>(errors->GetBufferPointer()));
                errors->Release();
            }
            if (SUCCEEDED(result)) {
                result = createPixelShaderHook.stdcall<HRESULT>(device, compiledShader->GetBufferPointer(), ppShader);
                compiledShader->Release();
                return result;
            }
        }
        return createPixelShaderHook.stdcall<HRESULT>(device, pFunction, ppShader);
    }

    // Keep the native A8R8G8B8 colour target. UNKNOWN can select X8R8G8B8
    // on the desktop and discard the alpha used by the world shadow pass.
    static void PrepareReset(Renderer* renderer) {
        auto& p = renderer->params;
        p.Windowed = TRUE;
        p.FullScreen_RefreshRateInHz = 0;
        p.BackBufferFormat = D3DFMT_A8R8G8B8;
        p.EnableAutoDepthStencil = TRUE;
        p.AutoDepthStencilFormat = D3DFMT_D24S8;
        if (p.MultiSampleType == D3DMULTISAMPLE_NONE) {
            p.MultiSampleQuality = 0;
            return;
        }
        D3DDEVICE_CREATION_PARAMETERS creation{};
        DWORD colour = 0, depth = 0;
        auto api = renderer->api;
        if (FAILED(renderer->device->GetCreationParameters(&creation)) ||
            FAILED(api->CheckDeviceMultiSampleType(creation.AdapterOrdinal, renderer->type,
                p.BackBufferFormat, TRUE, p.MultiSampleType, &colour)) ||
            FAILED(api->CheckDeviceMultiSampleType(creation.AdapterOrdinal, renderer->type,
                p.AutoDepthStencilFormat, TRUE, p.MultiSampleType, &depth)) || !colour || !depth) {
            p.MultiSampleType = D3DMULTISAMPLE_NONE;
            p.MultiSampleQuality = 0;
        } else {
            p.MultiSampleQuality = std::min(p.MultiSampleQuality, std::min(colour, depth) - 1);
        }
    }

    static HWND positioned = nullptr;
    static DWORD checkUntil = 0;
    static bool firstPresent = true;
    static void PositionWindow(HWND gameWindow) {
        if (!LocalSlot || !IsWindow(gameWindow) || IsIconic(gameWindow))
            return;
        const DWORD now = GetTickCount();
        if (positioned == gameWindow && LONG(now - checkUntil) >= 0)
            return;
        RECT area{};
        if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0))
            return;
        const DWORD style = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
        auto ex = GetWindowLongW(gameWindow, GWL_EXSTYLE) & ~WS_EX_TOPMOST;
        RECT frame{};
        AdjustWindowRectEx(&frame, style, FALSE, ex);
        int borderX = frame.right - frame.left, borderY = frame.bottom - frame.top;
        int half = (area.right - area.left) / 2;
        int height = std::min<int>(area.bottom - area.top - borderY, (half - borderX) * 9 / 16);
        if (height <= 0) return;
        int width = height * 16 / 9 + borderX;
        height += borderY;
        int x = area.left + (LocalSlot - 1) * half + (half - width) / 2;
        int y = area.top + (area.bottom - area.top - height) / 2;
        RECT current{};
        if (positioned == gameWindow && GetWindowRect(gameWindow, &current) &&
            current.left == x && current.top == y && current.right == x + width &&
            current.bottom == y + height && (GetWindowLongW(gameWindow, GWL_STYLE) & WS_CAPTION))
            return;
        SetWindowLongW(gameWindow, GWL_STYLE, style);
        SetWindowLongW(gameWindow, GWL_EXSTYLE, ex);
        SetWindowTextW(gameWindow, LocalSlot == 1 ? L"DPLMP [1]" : L"DPLMP [2]");
        if (SetWindowPos(gameWindow, HWND_NOTOPMOST, x, y, width, height,
                         SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE) && positioned != gameWindow) {
            // Startup can restore the fullscreen style after the first resize.
            positioned = gameWindow;
            checkUntil = now + 2000;
        }
    }

    // The game ends multiple scenes per frame, including offscreen map
    // passes. Draw only on the primary swap chain just before presentation.
    static void DrawOverlay(IDirect3DDevice9* device) {
        IDirect3DSurface9* back = nullptr;
        if (FAILED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back))) return;
        IDirect3DSurface9* target = nullptr;
        if (SUCCEEDED(device->GetRenderTarget(0, &target))) {
            D3DSURFACE_DESC desc{};
            D3DVIEWPORT9 saved{};
            if (SUCCEEDED(back->GetDesc(&desc)) && SUCCEEDED(device->GetViewport(&saved)) &&
                SUCCEEDED(device->BeginScene())) {
                // Some post-processing paths leave their intermediate target
                // bound. Only draw on the swap chain, then restore the pass.
                if (target == back || SUCCEEDED(device->SetRenderTarget(0, back))) {
                    D3DVIEWPORT9 full{0, 0, desc.Width, desc.Height, 0.f, 1.f};
                    if (SUCCEEDED(device->SetViewport(&full)))
                        Overlay::render(device);
                    if (target != back)
                        device->SetRenderTarget(0, target);
                    device->SetViewport(&saved);
                }
                device->EndScene();
            }
            target->Release();
        }
        back->Release();
    }

    static void HookShaders(IDirect3DDevice9* device) {
        static bool installed = false;
        if (!installed && device) {
            auto table = *reinterpret_cast<void***>(device);
            createPixelShaderHook = InlineHook::Create(table[106], CreatePixelShader_Hook);
            installed = createPixelShaderHook.m_Result == InjectionResult::Success;
        }
    }

    static void UseWindowedMode() {
        // The game also consults this flag when sizing the viewport and
        // deciding whether to switch the monitor's display mode.
        *reinterpret_cast<BYTE*>(0x6dbd90) = 1;
    }

    static HRESULT __fastcall CreateDevice_Hook(Renderer* renderer, void*, UINT* adapter,
                                                UINT* mode, bool* windowed) {
        if (LocalSlot) {
            // Select the engine's own windowed branch before it computes
            // the back buffer, stencil format and multisample capabilities.
            UseWindowedMode();
            *windowed = true;
            positioned = nullptr;
            firstPresent = true;
            PositionWindow(renderer->focus);
        }
        HRESULT hr = createDeviceHook.thiscall<HRESULT>(renderer, adapter, mode, windowed);
        if (SUCCEEDED(hr))
            HookShaders(renderer->device);
        return hr;
    }

    // Hook the game's frame boundary. The device can already exist on
    // Steam startup, or be replaced after the initial graphics setup.
    static void __fastcall Present_Hook(Renderer* renderer, void*) {
        ExtractMode = false;
        auto device = renderer->device;
        if (device && LocalSlot) {
            auto& params = renderer->params;
            if (!params.Windowed) {
                UseWindowedMode();
                renderer->windowed = 1;
                renderer->reset = 1;
            }
            if (firstPresent || renderer->reset || renderer->lost) {
                // Device setup may take longer than the initial sizing grace period.
                checkUntil = GetTickCount() + 2000;
                firstPresent = false;
            }
            HWND window = IsWindow(params.hDeviceWindow) ? params.hDeviceWindow : renderer->focus;
            PositionWindow(window);
            if (renderer->reset || renderer->lost)
                PrepareReset(renderer);
        }
        if (device && !renderer->lost && !renderer->reset)
            DrawOverlay(device);
        Multiplayer::FinishRender();
        presentHook.thiscall(renderer);
    }

    void Initialize() {
        static bool installed = false;
        if (installed)
            return;
        presentHook = InlineHook::Create(0x5e57e2, Present_Hook);
        createDeviceHook = InlineHook::Create(0x5e5563, CreateDevice_Hook);
        installed = true;
    }
}
