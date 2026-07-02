// trainer.dll - internal D3D11 + ImGui trainer (standalone monolithic variant)
// Cheats: God Mode (HP), Infinite MP, Infinite Stamina, Infinite Jump.
#include <Windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <cstdint>
#include <cstring>
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "MinHook.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

// ---- globals ----
typedef HRESULT(__stdcall* Present_t)(IDXGISwapChain*, UINT, UINT);
static Present_t oPresent = nullptr;
static WNDPROC   oWndProc = nullptr;
static HWND      g_hWnd = nullptr;
static ID3D11Device*           g_pDevice = nullptr;
static ID3D11DeviceContext*    g_pContext = nullptr;
static ID3D11RenderTargetView* g_pRTV = nullptr;
static bool g_init = false;
static bool g_showMenu = true;

// cheat toggles
static bool g_godMode = false, g_infMP = false, g_infStamina = false, g_infJump = false;

// ---- game memory helpers ----
static uintptr_t GAbase() { return (uintptr_t)GetModuleHandleA("GameAssembly.dll"); }

static uintptr_t ResolvePlayerObj() {
    uintptr_t base = GAbase();
    if (!base) return 0;
    __try { return *(uintptr_t*)(base + 0x20CC070); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static void ApplyStatFreezes() {
    uintptr_t obj = ResolvePlayerObj();
    if (obj < 0x100000) return;                       // not in gameplay yet
    __try {
        if (g_godMode)    *(float*)(obj + 0x390) = *(float*)(obj + 0x38C); // HP  = maxHP
        if (g_infMP)      *(float*)(obj + 0x39C) = *(float*)(obj + 0x398); // MP  = maxMP
        if (g_infStamina) *(float*)(obj + 0x3A8) = *(float*)(obj + 0x3A4); // SP  = maxSP
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static size_t ModuleSize(uintptr_t base) {
    auto dos = (IMAGE_DOS_HEADER*)base;
    auto nt  = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    return nt->OptionalHeader.SizeOfImage;
}

static uintptr_t PatternScan(uintptr_t base, size_t size, const uint8_t* pat, const char* mask) {
    size_t plen = strlen(mask);
    for (size_t i = 0; i + plen <= size; i++) {
        bool ok = true;
        for (size_t j = 0; j < plen; j++)
            if (mask[j] == 'x' && ((uint8_t*)base)[i + j] != pat[j]) { ok = false; break; }
        if (ok) return base + i;
    }
    return 0;
}

static void WriteBytes(uintptr_t addr, const uint8_t* bytes, size_t n) {
    DWORD old;
    VirtualProtect((void*)addr, n, PAGE_EXECUTE_READWRITE, &old);
    memcpy((void*)addr, bytes, n);
    VirtualProtect((void*)addr, n, old, &old);
}

// ---- infinite jump code patch ----
static uintptr_t jDispatch = 0, jGrounded = 0;
static uint8_t   jDispatchOrig[3], jGroundedOrig[6];
static bool      jScanned = false;

static void ScanJump() {
    uintptr_t base = GAbase();
    if (!base) return;
    size_t size = ModuleSize(base);
    const uint8_t p1[] = { 0x8B,0x43,0x70,0x83,0xF8,0x06,0x0F,0x8E };
    jDispatch = PatternScan(base, size, p1, "xxxxxxxx");
    const uint8_t p2[] = { 0x38,0x41,0x44,0x0F,0x85,0,0,0,0,0x45,0x33,0xC0,0x8D,0x50,0x05 };
    uintptr_t g = PatternScan(base, size, p2, "xxxxx????xxxxxx");
    jGrounded = g ? g + 3 : 0;                         // the jne after cmp [rcx+44],al
    if (jDispatch) memcpy(jDispatchOrig, (void*)jDispatch, 3);
    if (jGrounded) memcpy(jGroundedOrig, (void*)jGrounded, 6);
    jScanned = true;
}

static void SetInfJump(bool on) {
    if (!jScanned) ScanJump();
    if (!jDispatch || !jGrounded) return;
    if (on) {
        const uint8_t patch1[3] = { 0x31,0xC0,0x90 };  // xor eax,eax ; nop
        const uint8_t patch2[6] = { 0x90,0x90,0x90,0x90,0x90,0x90 };
        WriteBytes(jDispatch, patch1, 3);
        WriteBytes(jGrounded, patch2, 6);
    } else {
        WriteBytes(jDispatch, jDispatchOrig, 3);
        WriteBytes(jGrounded, jGroundedOrig, 6);
    }
}

// ---- window proc hook ----
static LRESULT __stdcall hkWndProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    if (uMsg == WM_KEYDOWN && (wParam == VK_INSERT || wParam == VK_END)) g_showMenu = !g_showMenu;
    if (g_init) {
        ImGui_ImplWin32_WndProcHandler(hWnd, uMsg, wParam, lParam);
        ImGuiIO& io = ImGui::GetIO();
        if (g_showMenu && (io.WantCaptureMouse || io.WantCaptureKeyboard)) return true;
    }
    return CallWindowProc(oWndProc, hWnd, uMsg, wParam, lParam);
}

// ---- present hook ----
static HRESULT __stdcall hkPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
    if (!g_init) {
        if (SUCCEEDED(sc->GetDevice(__uuidof(ID3D11Device), (void**)&g_pDevice))) {
            g_pDevice->GetImmediateContext(&g_pContext);
            DXGI_SWAP_CHAIN_DESC sd; sc->GetDesc(&sd);
            g_hWnd = sd.OutputWindow;
            ID3D11Texture2D* bb = nullptr;
            sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb);
            if (bb) { g_pDevice->CreateRenderTargetView(bb, nullptr, &g_pRTV); bb->Release(); }
            oWndProc = (WNDPROC)SetWindowLongPtr(g_hWnd, GWLP_WNDPROC, (LONG_PTR)hkWndProc);
            ImGui::CreateContext();
            ImGui::GetIO().IniFilename = nullptr;
            ImGui::StyleColorsDark();
            ImGui_ImplWin32_Init(g_hWnd);
            ImGui_ImplDX11_Init(g_pDevice, g_pContext);
            g_init = true;
        } else {
            return oPresent(sc, sync, flags);
        }
    }

    ApplyStatFreezes();

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    if (g_showMenu) {
        ImGui::SetNextWindowSize(ImVec2(300, 0), ImGuiCond_FirstUseEver);
        ImGui::Begin("LWN Trainer");
        ImGui::TextColored(ImVec4(0.6f, 0.9f, 1.0f, 1.0f), "LWN");
        ImGui::Separator();
        ImGui::Checkbox("God Mode (HP)", &g_godMode);
        ImGui::Checkbox("Infinite MP", &g_infMP);
        ImGui::Checkbox("Infinite Stamina", &g_infStamina);
        if (ImGui::Checkbox("Infinite Jump", &g_infJump)) SetInfJump(g_infJump);
        ImGui::Separator();
        ImGui::TextDisabled("END / INSERT: toggle menu");
        {
            uintptr_t obj = ResolvePlayerObj();
            if (obj > 0x100000) ImGui::Text("player obj: %p", (void*)obj);
            else ImGui::TextDisabled("not in gameplay");
        }
        ImGui::End();
    }
    ImGui::Render();
    g_pContext->OMSetRenderTargets(1, &g_pRTV, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    return oPresent(sc, sync, flags);
}

// ---- hook installation (find Present via dummy swapchain) ----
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
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        levels, 1, D3D11_SDK_VERSION, &sd, &sc, &dev, &fl, &ctx);
    if (FAILED(hr)) { DestroyWindow(hwnd); UnregisterClassA(wc.lpszClassName, wc.hInstance); return false; }

    void** vtbl = *(void***)sc;
    void* presentAddr = vtbl[8];                       // IDXGISwapChain::Present
    sc->Release(); dev->Release(); ctx->Release();
    DestroyWindow(hwnd); UnregisterClassA(wc.lpszClassName, wc.hInstance);

    if (MH_Initialize() != MH_OK) return false;
    if (MH_CreateHook(presentAddr, &hkPresent, (void**)&oPresent) != MH_OK) return false;
    if (MH_EnableHook(presentAddr) != MH_OK) return false;
    return true;
}

static DWORD WINAPI MainThread(LPVOID) {
    for (int i = 0; i < 300 && !GAbase(); i++) Sleep(200);   // wait for game module
    InstallHook();
    return 0;
}

BOOL APIENTRY DllMain(HMODULE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(h);
        CreateThread(nullptr, 0, MainThread, nullptr, 0, nullptr);
    }
    return TRUE;
}
