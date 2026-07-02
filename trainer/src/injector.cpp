// injector.exe - LoadLibrary-injects a DLL into a target process. Both are given as args:
//   injector.exe <dll=loader.dll> <target-process.exe>
#include <Windows.h>
#include <TlHelp32.h>
#include <cstdio>
#include <cstring>

static DWORD FindPid(const char* name) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32 pe = { sizeof(pe) };
    DWORD pid = 0;
    if (Process32First(snap, &pe)) {
        do {
            if (_stricmp(pe.szExeFile, name) == 0) { pid = pe.th32ProcessID; break; }
        } while (Process32Next(snap, &pe));
    }
    CloseHandle(snap);
    return pid;
}

int main(int argc, char** argv) {
    const char* dll  = (argc > 1) ? argv[1] : "loader.dll";
    const char* proc = (argc > 2) ? argv[2] : nullptr;
    if (!proc) { printf("usage: injector.exe <dll=loader.dll> <target-process.exe>\n"); return 1; }
    char full[MAX_PATH];
    if (!GetFullPathNameA(dll, MAX_PATH, full, nullptr)) { printf("bad dll path\n"); return 1; }
    if (GetFileAttributesA(full) == INVALID_FILE_ATTRIBUTES) { printf("DLL not found: %s\n", full); return 1; }

    DWORD pid = FindPid(proc);
    if (!pid) { printf("target process not running: %s\n", proc); return 1; }

    HANDLE h = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
    if (!h) { printf("OpenProcess failed (%lu) - run as admin?\n", GetLastError()); return 1; }

    size_t len = strlen(full) + 1;
    void* mem = VirtualAllocEx(h, nullptr, len, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) { printf("VirtualAllocEx failed\n"); CloseHandle(h); return 1; }
    WriteProcessMemory(h, mem, full, len, nullptr);

    HANDLE t = CreateRemoteThread(h, nullptr, 0, (LPTHREAD_START_ROUTINE)LoadLibraryA, mem, 0, nullptr);
    if (!t) { printf("CreateRemoteThread failed (%lu)\n", GetLastError()); VirtualFreeEx(h, mem, 0, MEM_RELEASE); CloseHandle(h); return 1; }
    WaitForSingleObject(t, INFINITE);

    DWORD code = 0; GetExitCodeThread(t, &code);
    if (code == 0) printf("LoadLibrary returned 0 - injection may have failed\n");
    else printf("injected '%s' into pid %lu (module base 0x%lX)\n", full, pid, code);

    VirtualFreeEx(h, mem, 0, MEM_RELEASE);
    CloseHandle(t); CloseHandle(h);
    return 0;
}
