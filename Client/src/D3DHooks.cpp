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
    static HWND gameWindow = nullptr;
    static bool positionPending = false;

    enum eD3D9 : int {
        CreateDevice = 16
    };

    enum eD3D9Device : int {
        Reset = 16,
        Present = 17,
        CreateVertexShader = 91,
        CreatePixelShader = 106,
        SetPixelShader = 107
    };

    static InlineHook createDeviceHook{};
    static InlineHook presentHook{};
    static IDirect3DDevice9* gameDevice = nullptr;
    static InlineHook createPixelShaderHook{};

    static XXH64_hash_t const seed = 0;
    static bool hookedDevice = false;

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
            ID3DBlob* compiledShader;
            ID3DBlob* errors;
            HRESULT compileResult = D3DCompile(hlsl.c_str(), hlsl.size(), "Shader", NULL, NULL, "main", "ps_3_0", 0 , 0, &compiledShader, &errors);
            if (!SUCCEEDED(compileResult)) {
                printf("Shader compilation FAILED!\n");
                printf("%s", (const char*)errors->GetBufferPointer());
                printf("\n");
            }
            HRESULT result = createPixelShaderHook.stdcall<HRESULT>(device, compiledShader->GetBufferPointer(), ppShader);
            compiledShader->Release();
            errors->Release();
            compiledShader = nullptr;
            errors = nullptr;
            return result;
        }
        return createPixelShaderHook.stdcall<HRESULT>(device, pFunction, ppShader);
    }

    static void SetWindowed(D3DPRESENT_PARAMETERS& params) {
        params.Windowed = TRUE;
        params.FullScreen_RefreshRateInHz = 0;
        params.BackBufferFormat = D3DFMT_UNKNOWN;
        params.PresentationInterval = D3DPRESENT_INTERVAL_DEFAULT;
        params.MultiSampleType = D3DMULTISAMPLE_NONE;
        params.MultiSampleQuality = 0;
    }

    static void PositionWindow() {
        RECT area{};
        if (!IsWindow(gameWindow) || !SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0))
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
        SetWindowLongW(gameWindow, GWL_STYLE, style);
        SetWindowLongW(gameWindow, GWL_EXSTYLE, ex);
        SetWindowTextW(gameWindow, LocalSlot == 1 ? L"DPLMP [1]" : L"DPLMP [2]");
        SetWindowPos(gameWindow, HWND_NOTOPMOST,
            area.left + (LocalSlot - 1) * half + (half - width) / 2,
            area.top + (area.bottom - area.top - height) / 2,
            width, height, SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE);
    }

    static InlineHook resetHook{};
    static HRESULT __stdcall Reset_Hook(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* params) {
        if (params) SetWindowed(*params);
        return resetHook.stdcall<HRESULT>(device, params);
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
            if (target == back && SUCCEEDED(back->GetDesc(&desc)) &&
                SUCCEEDED(device->GetViewport(&saved)) && SUCCEEDED(device->BeginScene())) {
                D3DVIEWPORT9 full{0, 0, desc.Width, desc.Height, 0.f, 1.f};
                if (SUCCEEDED(device->SetViewport(&full))) {
                    Overlay::render(device);
                    device->SetViewport(&saved);
                }
                device->EndScene();
            }
            target->Release();
        }
        back->Release();
    }

    static HRESULT __stdcall Present_Hook(IDirect3DDevice9* device, const RECT* src, const RECT* dst,
                                          HWND window, const RGNDATA* dirty) {
        if (device == gameDevice) {
            ExtractMode = false;
            DrawOverlay(device);
            Multiplayer::FinishRender();
            if (positionPending) {
                positionPending = false;
                PositionWindow();
            }
        }
        return presentHook.stdcall<HRESULT>(device, src, dst, window, dirty);
    }

    static void HookDevice(void** deviceVTable) {
        if (LocalSlot)
            resetHook = InlineHook::Create(deviceVTable[eD3D9Device::Reset], Reset_Hook);
        presentHook = InlineHook::Create(deviceVTable[eD3D9Device::Present], Present_Hook);
        createPixelShaderHook = InlineHook::Create(deviceVTable[eD3D9Device::CreatePixelShader], CreatePixelShader_Hook);
    }

    static HRESULT __stdcall CreateDevice_Hook(
        IDirect3D9* self,
        UINT Adapter,
        D3DDEVTYPE DeviceType,
        HWND hFocusWindow,
        DWORD BehaviorFlags,
        D3DPRESENT_PARAMETERS* pParams,
        IDirect3DDevice9** ppDevice)
    {
        if (LocalSlot && pParams) {
            gameWindow = pParams->hDeviceWindow ? pParams->hDeviceWindow : hFocusWindow;
            SetWindowed(*pParams);
            positionPending = true;
        }
        HRESULT res = createDeviceHook.stdcall<HRESULT>(self, Adapter, DeviceType, hFocusWindow, BehaviorFlags, pParams, ppDevice);

        if (!hookedDevice && SUCCEEDED(res)) {
            hookedDevice = true;
            IDirect3DDevice9* device = *ppDevice;
            void** deviceVTable = *(void***)device;
            gameDevice = device;
            HookDevice(deviceVTable);
        }

        return res;
    }

	void Initialize() {
		IDirect3D9* dummyd3d9 = Direct3DCreate9(D3D_SDK_VERSION);
		void** d3dvtable = *(void***)dummyd3d9;

        createDeviceHook = InlineHook::Create(d3dvtable[eD3D9::CreateDevice], CreateDevice_Hook);
	}
}