// loader.dll - permanent injected host. Owns D3D11/WndProc hooks + ImGui context.
// Hot-reloads payload.dll (the cheat logic) on F5. Menu toggle: END / INSERT.
#include <Windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "MinHook.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

typedef HRESULT(__stdcall* Present_t)(IDXGISwapChain*, UINT, UINT);
typedef void(*PInit_t)(ImGuiContext*, ImGuiMemAllocFunc, ImGuiMemFreeFunc, void*);
typedef void(*PRender_t)(int visible);
typedef void(*PShutdown_t)();

static Present_t oPresent = nullptr;
static WNDPROC   oWndProc = nullptr;
static HWND      g_hWnd = nullptr;
static ID3D11Device*           g_dev = nullptr;
static ID3D11DeviceContext*    g_ctx = nullptr;
static ID3D11RenderTargetView* g_rtv = nullptr;
static bool g_init = false, g_show = true, g_reload = false;

static HMODULE     g_payload = nullptr;
static PInit_t     pInit = nullptr;
static PRender_t   pRender = nullptr;
static PShutdown_t pShutdown = nullptr;
static char g_dir[MAX_PATH] = {0};   // folder loader.dll lives in

static void DoReload() {
    if (g_payload) {
        if (pShutdown) pShutdown();
        FreeLibrary(g_payload);
        g_payload = nullptr; pInit = nullptr; pRender = nullptr; pShutdown = nullptr;
    }
    char src[MAX_PATH], live[MAX_PATH];
    wsprintfA(src,  "%spayload.dll", g_dir);
    wsprintfA(live, "%spayload_live.dll", g_dir);
    CopyFileA(src, live, FALSE);                  // load a copy so payload.dll stays unlocked for rebuilds
    g_payload = LoadLibraryA(live);
    if (g_payload) {
        pInit     = (PInit_t)    GetProcAddress(g_payload, "Payload_Init");
        pRender   = (PRender_t)  GetProcAddress(g_payload, "Payload_Render");
        pShutdown = (PShutdown_t)GetProcAddress(g_payload, "Payload_Shutdown");
        if (pInit) {
            ImGuiMemAllocFunc a; ImGuiMemFreeFunc f; void* ud;
            ImGui::GetAllocatorFunctions(&a, &f, &ud);
            pInit(ImGui::GetCurrentContext(), a, f, ud);   // share our context + allocator across the DLL boundary
        }
    }
}

static LRESULT __stdcall hkWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_KEYDOWN) {
        if (w == VK_END || w == VK_INSERT) g_show = !g_show;
        if (w == VK_F5) g_reload = true;
    }
    if (g_init) {
        ImGui_ImplWin32_WndProcHandler(h, m, w, l);
        ImGuiIO& io = ImGui::GetIO();
        if (g_show && (io.WantCaptureMouse || io.WantCaptureKeyboard)) return true;
    }
    return CallWindowProc(oWndProc, h, m, w, l);
}

static HRESULT __stdcall hkPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
    if (!g_init) {
        if (SUCCEEDED(sc->GetDevice(__uuidof(ID3D11Device), (void**)&g_dev))) {
            g_dev->GetImmediateContext(&g_ctx);
            DXGI_SWAP_CHAIN_DESC sd; sc->GetDesc(&sd);
            g_hWnd = sd.OutputWindow;
            ID3D11Texture2D* bb = nullptr;
            sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb);
            if (bb) { g_dev->CreateRenderTargetView(bb, nullptr, &g_rtv); bb->Release(); }
            oWndProc = (WNDPROC)SetWindowLongPtr(g_hWnd, GWLP_WNDPROC, (LONG_PTR)hkWndProc);
            ImGui::CreateContext();
            ImGui::GetIO().IniFilename = nullptr;
            ImGui::StyleColorsDark();
            ImGui_ImplWin32_Init(g_hWnd);
            ImGui_ImplDX11_Init(g_dev, g_ctx);
            g_init = true;
            g_reload = true;                       // trigger first payload load
        } else {
            return oPresent(sc, sync, flags);
        }
    }

    if (g_reload) { DoReload(); g_reload = false; }

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    if (pRender) {
        pRender(g_show ? 1 : 0);                    // payload applies cheats every frame; draws menu only if visible
    } else if (g_show) {
        ImGui::Begin("Loader");
        ImGui::Text("no payload loaded (F5 to reload)");
        ImGui::End();
    }
    ImGui::Render();
    g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    return oPresent(sc, sync, flags);
}

static bool InstallHook() {
    WNDCLASSEXA wc = { sizeof(wc) };
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "nbt_dummy";
    RegisterClassExA(&wc);
    HWND hwnd = CreateWindowA(wc.lpszClassName, "d", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);

    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 1;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL fl;
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0 };
    IDXGISwapChain* sc = nullptr; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
    if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        levels, 1, D3D11_SDK_VERSION, &sd, &sc, &dev, &fl, &ctx))) {
        DestroyWindow(hwnd); UnregisterClassA(wc.lpszClassName, wc.hInstance); return false;
    }
    void** vtbl = *(void***)sc;
    void* presentAddr = vtbl[8];
    sc->Release(); dev->Release(); ctx->Release();
    DestroyWindow(hwnd); UnregisterClassA(wc.lpszClassName, wc.hInstance);

    if (MH_Initialize() != MH_OK) return false;
    if (MH_CreateHook(presentAddr, &hkPresent, (void**)&oPresent) != MH_OK) return false;
    if (MH_EnableHook(presentAddr) != MH_OK) return false;
    return true;
}

static DWORD WINAPI MainThread(LPVOID) {
    for (int i = 0; i < 300 && !GetModuleHandleA("GameAssembly.dll"); i++) Sleep(200);
    InstallHook();
    return 0;
}

BOOL APIENTRY DllMain(HMODULE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(h);
        // remember the folder we live in, so we can find payload.dll next to us
        GetModuleFileNameA(h, g_dir, MAX_PATH);
        char* slash = strrchr(g_dir, '\\');
        if (slash) slash[1] = '\0';
        CreateThread(nullptr, 0, MainThread, nullptr, 0, nullptr);
    }
    return TRUE;
}
