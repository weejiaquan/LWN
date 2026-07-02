// injector.exe - injects a DLL into a target process.
//   Double-click:  a GUI window lists running processes; pick one and Inject
//                  (or double-click the row). The DLL defaults to loader.dll next
//                  to this exe.
//   Command line:  injector.exe <dll=loader.dll> <target-process.exe>   (headless, for F5 dev flow)
#include <Windows.h>
#include <TlHelp32.h>
#include <string>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

// ---- core injection ------------------------------------------------------------------
static DWORD FindPid(const char* name) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32 pe = { sizeof(pe) };
    DWORD pid = 0;
    if (Process32First(snap, &pe)) {
        do { if (_stricmp(pe.szExeFile, name) == 0) { pid = pe.th32ProcessID; break; } }
        while (Process32Next(snap, &pe));
    }
    CloseHandle(snap);
    return pid;
}

// loader.dll sitting next to this executable (so double-click works regardless of cwd)
static std::string DefaultDllPath() {
    char buf[MAX_PATH]; GetModuleFileNameA(nullptr, buf, MAX_PATH);
    std::string p(buf); size_t s = p.find_last_of("\\/");
    return (s == std::string::npos ? std::string() : p.substr(0, s + 1)) + "loader.dll";
}

// returns "" on success, else a human-readable error
static std::string Inject(DWORD pid, const std::string& dll) {
    char full[MAX_PATH];
    if (!GetFullPathNameA(dll.c_str(), MAX_PATH, full, nullptr)) return "bad dll path";
    if (GetFileAttributesA(full) == INVALID_FILE_ATTRIBUTES)     return std::string("DLL not found:\n") + full;

    HANDLE h = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
    if (!h) return "OpenProcess failed (" + std::to_string(GetLastError()) + ") - try running as admin.";

    size_t len = strlen(full) + 1;
    void* mem = VirtualAllocEx(h, nullptr, len, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) { CloseHandle(h); return "VirtualAllocEx failed"; }
    WriteProcessMemory(h, mem, full, len, nullptr);

    HANDLE t = CreateRemoteThread(h, nullptr, 0, (LPTHREAD_START_ROUTINE)LoadLibraryA, mem, 0, nullptr);
    if (!t) { VirtualFreeEx(h, mem, 0, MEM_RELEASE); CloseHandle(h);
              return "CreateRemoteThread failed (" + std::to_string(GetLastError()) + ")"; }
    WaitForSingleObject(t, INFINITE);
    DWORD code = 0; GetExitCodeThread(t, &code);
    VirtualFreeEx(h, mem, 0, MEM_RELEASE); CloseHandle(t); CloseHandle(h);
    return code == 0 ? std::string("LoadLibrary returned 0 - injection may have failed") : std::string();
}

// ---- GUI process picker --------------------------------------------------------------
struct Proc { DWORD pid; std::string name; };
static HWND g_list;
static std::vector<Proc> g_procs;
static std::string g_dll;

static std::vector<Proc> EnumProcs() {
    std::vector<Proc> v;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return v;
    PROCESSENTRY32 pe = { sizeof(pe) };
    if (Process32First(snap, &pe)) {
        do { if (pe.th32ProcessID > 4) v.push_back({ pe.th32ProcessID, pe.szExeFile }); }
        while (Process32Next(snap, &pe));
    }
    CloseHandle(snap);
    return v;
}

static void Populate() {
    SendMessageA(g_list, LB_RESETCONTENT, 0, 0);
    g_procs = EnumProcs();
    for (size_t i = 0; i < g_procs.size(); i++) {
        char line[320];
        wsprintfA(line, "%-32s  (pid %u)", g_procs[i].name.c_str(), g_procs[i].pid);
        int idx = (int)SendMessageA(g_list, LB_ADDSTRING, 0, (LPARAM)line);
        SendMessageA(g_list, LB_SETITEMDATA, idx, (LPARAM)i);
    }
}

static void InjectSelected(HWND hwnd) {
    int sel = (int)SendMessageA(g_list, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR) { MessageBoxA(hwnd, "Select a process first.", "LWN Injector", MB_ICONINFORMATION); return; }
    size_t i = (size_t)SendMessageA(g_list, LB_GETITEMDATA, sel, 0);
    std::string err = Inject(g_procs[i].pid, g_dll);
    if (err.empty()) {
        MessageBoxA(hwnd, ("Injected into " + g_procs[i].name + ".\nIn game: END/INSERT toggles the menu.").c_str(),
                    "LWN Injector", MB_ICONINFORMATION);
        PostQuitMessage(0);
    } else {
        MessageBoxA(hwnd, err.c_str(), "LWN Injector - failed", MB_ICONERROR);
    }
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_COMMAND:
        if (LOWORD(w) == 1)                                    InjectSelected(hwnd);   // Inject
        else if (LOWORD(w) == 2)                               Populate();             // Refresh
        else if (LOWORD(w) == 3 && HIWORD(w) == LBN_DBLCLK)    InjectSelected(hwnd);   // dbl-click row
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcA(hwnd, m, w, l);
}

static int RunPicker(HINSTANCE hInst) {
    const char* CLS = "LWNInjectorWnd";
    WNDCLASSA wc = { 0 };
    wc.lpfnWndProc = WndProc; wc.hInstance = hInst; wc.lpszClassName = CLS;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassA(&wc);

    HWND hwnd = CreateWindowA(CLS, "LWN Injector - pick target process",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 440, 400, nullptr, nullptr, hInst, nullptr);
    CreateWindowA("STATIC", "Launch the game first, select its process, then Inject (or double-click):",
        WS_CHILD | WS_VISIBLE, 12, 8, 412, 18, hwnd, nullptr, hInst, nullptr);
    g_list = CreateWindowA("LISTBOX", nullptr,
        WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_SORT,
        12, 30, 412, 288, hwnd, (HMENU)3, hInst, nullptr);
    CreateWindowA("BUTTON", "Inject", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
        12, 326, 110, 30, hwnd, (HMENU)1, hInst, nullptr);
    CreateWindowA("BUTTON", "Refresh", WS_CHILD | WS_VISIBLE,
        134, 326, 110, 30, hwnd, (HMENU)2, hInst, nullptr);

    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    EnumChildWindows(hwnd, [](HWND c, LPARAM f) -> BOOL { SendMessageA(c, WM_SETFONT, (WPARAM)f, TRUE); return TRUE; },
                     (LPARAM)font);

    Populate();
    ShowWindow(hwnd, SW_SHOW);
    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0)) {
        if (!IsDialogMessageA(hwnd, &msg)) { TranslateMessage(&msg); DispatchMessage(&msg); }
    }
    return 0;
}

// ---- entry: GUI on double-click, headless when given a process-name argument ---------
int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int) {
    int argc = __argc; char** argv = __argv;
    g_dll = (argc > 1 && argv[1][0]) ? std::string(argv[1]) : DefaultDllPath();

    if (argc > 2) {   // headless: injector.exe <dll> <target-process.exe>
        DWORD pid = FindPid(argv[2]);
        std::string err = pid ? Inject(pid, g_dll) : std::string("target process not running: ") + argv[2];
        MessageBoxA(nullptr, err.empty() ? "Injected." : err.c_str(),
                    "LWN Injector", err.empty() ? MB_ICONINFORMATION : MB_ICONERROR);
        return err.empty() ? 0 : 1;
    }
    return RunPicker(hInst);   // double-click / no target given -> GUI picker
}
