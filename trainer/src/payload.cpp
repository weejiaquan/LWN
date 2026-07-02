// payload.dll - hot-reloadable cheat logic + ImGui menu. No hooks, no D3D, no MinHook.
// The loader owns the hooks + ImGui context; we just draw and poke memory.
//
// Player stats/magic all live on the player's CharacterBaseData (found by class + isPlayer),
// which is a self-resolving, restart-proof anchor. Jump/aggro are AOB code patches.
#include <Windows.h>
#include <cstdint>
#include <cstring>
#include "imgui.h"

// ---- cheat toggles (reset on each reload; that's fine for iteration) ----
static bool  g_god = false, g_infMP = false, g_infSP = false, g_infJump = false, g_noAggro = false;
static bool  g_fireRate = false;       // pin magic cooldowns -> always ready
static bool  g_persistUlt = false;     // pin charge meter to max
static bool  g_ultSpeed = false;       // scale charge speed
static float g_ultMult = 3.0f;

static uintptr_t GAbase() { return (uintptr_t)GetModuleHandleA("GameAssembly.dll"); }

// ---- il2cpp class lookup (metadata only - never executes managed code) ----
// GameAssembly.dll exports the standard il2cpp_* C API. We ONLY use metadata-lookup functions
// (resolve a class pointer by name). These are pure table lookups - no C#, no GC - so they are
// safe from any thread. We deliberately do NOT use il2cpp_runtime_invoke: executing managed
// code on the render thread crashes the game.
typedef void*       (*t_domain_get)();
typedef void**      (*t_domain_get_assemblies)(void* domain, size_t* count);
typedef void*       (*t_assembly_get_image)(void* assembly);
typedef const char* (*t_image_get_name)(void* image);
typedef void*       (*t_class_from_name)(void* image, const char* ns, const char* name);

static struct {
    t_domain_get            domain_get;
    t_domain_get_assemblies domain_get_assemblies;
    t_assembly_get_image    assembly_get_image;
    t_image_get_name        image_get_name;
    t_class_from_name       class_from_name;
    bool ok;
} il2;

static void Il2Init() {
    if (il2.ok) return;
    HMODULE ga = GetModuleHandleA("GameAssembly.dll");
    if (!ga) return;
    il2.domain_get            = (t_domain_get)            GetProcAddress(ga, "il2cpp_domain_get");
    il2.domain_get_assemblies = (t_domain_get_assemblies) GetProcAddress(ga, "il2cpp_domain_get_assemblies");
    il2.assembly_get_image    = (t_assembly_get_image)    GetProcAddress(ga, "il2cpp_assembly_get_image");
    il2.image_get_name        = (t_image_get_name)        GetProcAddress(ga, "il2cpp_image_get_name");
    il2.class_from_name       = (t_class_from_name)       GetProcAddress(ga, "il2cpp_class_from_name");
    il2.ok = il2.domain_get && il2.domain_get_assemblies && il2.assembly_get_image
          && il2.image_get_name && il2.class_from_name;
}
static void* Il2Image(const char* dllName) {
    void* domain = il2.domain_get(); if (!domain) return nullptr;
    size_t count = 0;
    void** asms = il2.domain_get_assemblies(domain, &count);
    for (size_t i = 0; i < count; i++) {
        void* img = il2.assembly_get_image(asms[i]);
        const char* n = il2.image_get_name(img);
        if (n && strcmp(n, dllName) == 0) return img;
    }
    return nullptr;
}
static void* Il2Class(const char* dll, const char* ns, const char* name) {
    void* img = Il2Image(dll);
    return img ? il2.class_from_name(img, ns, name) : nullptr;
}

// ---- player CharacterBaseData finder ------------------------------------------------
// CharacterBaseData is the stats object every character has; the PLAYER's has isPlayer==true.
// We resolve the class by name, scan committed heap for objects whose header (+0) is that class,
// and pick the one with isPlayer==1 and a sane HP block (rejects an uninitialised template that
// also has isPlayer set). Pure reads: cannot crash. Cache it, revalidate cheaply each frame,
// rescan (throttled) only when the cached object goes away (scene change / reload).
//
// CharacterBaseData field offsets (verified live):
//   +0x18 g_fHealthPoints  +0x1C g_fHPMax  +0x20 g_fHP
//   +0x24 g_fManaPoints    +0x28 g_fMPMax  +0x2C g_fMP
//   +0x30 g_fStaminaPoints +0x34 g_fSPMax  +0x38 g_fSP
//   +0x54 g_fChargeMax     +0x58 g_fCharge +0x6C g_fChargeSpeed
//   +0x70..0x7C  magic cooldowns Null/Ice/Fire/Lightning (g_fCDMax = 100 = ready)
//   +0x90 isPlayer (bool)
static void*  g_cbdClass = nullptr;
static const int MAXCBD = 8;
static void*  g_cbds[MAXCBD];       // every live player CBD (the game may keep duplicates)
static int    g_cbdN = 0;
static int    g_cbdScanCd = 0;      // throttle rescans when the list is stale
static int    g_cbdCandidates = 0;  // diagnostics
static float  g_ultBase = 0.0f;     // stock g_fChargeSpeed, for restore
static bool   g_ultBaseOk = false;

// A valid player CBD: header is the class, isPlayer==1, and a real HP block. The floor of 10
// on HP-max rejects the uninitialised "template" CharacterBaseData (HP-max ~0) that also has
// isPlayer set - a real player's max HP is always well above this.
static bool ValidCBD(void* o) {
    if (!o) return false;
    __try {
        if (*(void**)o != g_cbdClass) return false;
        if (*(uint8_t*)((uintptr_t)o + 0x90) != 1) return false;     // isPlayer
        float hpMax = *(float*)((uintptr_t)o + 0x1C);
        float hp    = *(float*)((uintptr_t)o + 0x20);
        if (!(hpMax >= 10.0f && hpMax < 100000.0f)) return false;
        if (!(hp >= 0.0f && hp <= hpMax + 1.0f))    return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    return true;
}
// Collect EVERY valid player CBD. The game can hold more than one (scene/skin transitions),
// and only one is the live player - so we freeze them all; writing to a stale duplicate is
// harmless, and the live one is always covered.
static void ScanAllPlayerCBD() {
    int hits = 0; g_cbdN = 0;
    SYSTEM_INFO si; GetSystemInfo(&si);
    uintptr_t addr    = (uintptr_t)si.lpMinimumApplicationAddress;
    uintptr_t maxAddr = (uintptr_t)si.lpMaximumApplicationAddress;
    MEMORY_BASIC_INFORMATION mbi;
    while (addr < maxAddr && VirtualQuery((void*)addr, &mbi, sizeof(mbi))) {
        uintptr_t base = (uintptr_t)mbi.BaseAddress;
        uintptr_t end  = base + mbi.RegionSize;
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE &&
            (mbi.Protect & PAGE_READWRITE) && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
            __try {
                for (uintptr_t p = base; p + 0x94 <= end; p += 8) {
                    if (*(void**)p == g_cbdClass) {
                        hits++;
                        if (g_cbdN < MAXCBD && ValidCBD((void*)p)) g_cbds[g_cbdN++] = (void*)p;
                    }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        addr = end;
    }
    g_cbdCandidates = hits;
}
static bool ListStale() {
    if (g_cbdN == 0) return true;
    for (int i = 0; i < g_cbdN; i++) if (!ValidCBD(g_cbds[i])) return true;
    return false;
}
static void RefreshPlayers() {
    Il2Init();
    if (!il2.ok) return;
    if (!g_cbdClass) g_cbdClass = Il2Class("Assembly-CSharp.dll", "", "CharacterBaseData");
    if (!g_cbdClass) return;
    if (!ListStale()) return;                          // list fully valid -> never scan (no stutter)
    if (g_cbdScanCd > 0) { g_cbdScanCd--; return; }    // list stale/empty: throttle the (heavy) rescan
    ScanAllPlayerCBD();                                // one-off: only when the object set changed
    g_cbdScanCd = (g_cbdN == 0) ? 120 : 20;            // 2s backoff if still nothing; small guard otherwise
    if (g_cbdN == 0) g_ultBaseOk = false;
}

// ---- apply the CharacterBaseData-driven cheats (every frame, to every player CBD) ----
static void ApplyToCBD(uintptr_t P) {
    __try {
        if (g_god)   { float m = *(float*)(P + 0x1C); *(float*)(P + 0x18) = m; *(float*)(P + 0x20) = m; }
        if (g_infMP) { float m = *(float*)(P + 0x28); *(float*)(P + 0x24) = m; *(float*)(P + 0x2C) = m; }
        if (g_infSP) { float m = *(float*)(P + 0x34); *(float*)(P + 0x30) = m; *(float*)(P + 0x38) = m; }
        if (g_fireRate) {                                   // cooldowns: 100 = ready
            *(float*)(P + 0x70) = 100.0f; *(float*)(P + 0x74) = 100.0f;
            *(float*)(P + 0x78) = 100.0f; *(float*)(P + 0x7C) = 100.0f;
        }
        if (g_persistUlt) { *(float*)(P + 0x58) = *(float*)(P + 0x54); }   // charge = chargeMax
        if (g_ultSpeed && g_ultBaseOk) { float m = g_ultMult < 0.1f ? 0.1f : g_ultMult; *(float*)(P + 0x6C) = g_ultBase * m; }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
static void RestoreUltSpeed() {
    if (!g_ultBaseOk) return;
    for (int i = 0; i < g_cbdN; i++) {
        __try { *(float*)((uintptr_t)g_cbds[i] + 0x6C) = g_ultBase; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}
static void ApplyPlayerCheats() {
    RefreshPlayers();
    if (g_cbdN == 0) return;
    if (!g_ultBaseOk) {                                 // capture stock charge speed (shared config)
        __try { g_ultBase = *(float*)((uintptr_t)g_cbds[0] + 0x6C); g_ultBaseOk = true; }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    for (int i = 0; i < g_cbdN; i++) ApplyToCBD((uintptr_t)g_cbds[i]);
}

// clear cached discovery so the next frame re-resolves the class + rescans for the player
static void ResetScan() {
    if (g_ultSpeed) RestoreUltSpeed();
    g_cbdN = 0;
    g_cbdClass = nullptr;
    g_cbdScanCd = 0;
    g_cbdCandidates = 0;
    g_ultBaseOk = false;
}

// ---- code-patch helpers (jump / aggro) ----
static size_t ModuleSize(uintptr_t base) {
    auto dos = (IMAGE_DOS_HEADER*)base;
    auto nt  = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    return nt->OptionalHeader.SizeOfImage;
}
static uintptr_t Scan(uintptr_t base, size_t size, const uint8_t* pat, const char* mask) {
    size_t plen = strlen(mask);
    for (size_t i = 0; i + plen <= size; i++) {
        bool ok = true;
        for (size_t j = 0; j < plen; j++)
            if (mask[j] == 'x' && ((uint8_t*)base)[i + j] != pat[j]) { ok = false; break; }
        if (ok) return base + i;
    }
    return 0;
}
static void Poke(uintptr_t a, const uint8_t* b, size_t n) {
    DWORD old; VirtualProtect((void*)a, n, PAGE_EXECUTE_READWRITE, &old);
    memcpy((void*)a, b, n); VirtualProtect((void*)a, n, old, &old);
}

// ---- infinite jump code patch ----
static uintptr_t jDisp = 0, jGnd = 0;
static uint8_t   jDispOrig[3], jGndOrig[6];
static bool      jScanned = false;
static void ScanJump() {
    uintptr_t base = GAbase(); if (!base) return;
    size_t size = ModuleSize(base);
    const uint8_t p1[] = { 0x8B,0x43,0x70,0x83,0xF8,0x06,0x0F,0x8E };
    jDisp = Scan(base, size, p1, "xxxxxxxx");
    const uint8_t p2[] = { 0x38,0x41,0x44,0x0F,0x85,0,0,0,0,0x45,0x33,0xC0,0x8D,0x50,0x05 };
    uintptr_t g = Scan(base, size, p2, "xxxxx????xxxxxx");
    jGnd = g ? g + 3 : 0;
    if (jDisp) memcpy(jDispOrig, (void*)jDisp, 3);
    if (jGnd)  memcpy(jGndOrig,  (void*)jGnd, 6);
    jScanned = true;
}
static void SetJump(bool on) {
    if (!jScanned) ScanJump();
    if (!jDisp || !jGnd) return;
    if (on) {
        const uint8_t a[3] = { 0x31,0xC0,0x90 };
        const uint8_t b[6] = { 0x90,0x90,0x90,0x90,0x90,0x90 };
        Poke(jDisp, a, 3); Poke(jGnd, b, 6);
    } else {
        Poke(jDisp, jDispOrig, 3); Poke(jGnd, jGndOrig, 6);
    }
}

// ---- enemy "ignore me" (no aggro) code patch ----
// AI_NPC::FindPlayer (RVA 0x183A800) is the non-virtual sight check every enemy/boss inherits.
// It returns bool in eax; true is the only thing that pushes an enemy from Patrol into the
// Confirming->Track->Fighting aggro chain. Force it to return false -> nothing ever "sees" the
// player. One patch at the shared base method covers all enemies.
static uintptr_t fpAddr = 0;
static uint8_t   fpOrig[3];
static bool      fpScanned = false;
static void ScanFindPlayer() {
    uintptr_t base = GAbase(); if (!base) return;
    size_t size = ModuleSize(base);
    const uint8_t p[] = { 0x40,0x55,0x53,0x41,0x56,0x48,0x8D,0x6C,0x24,0xB9,
                          0x48,0x81,0xEC,0xE0,0x00,0x00,0x00,
                          0x80,0x3D,0x00,0x00,0x00,0x00,0x00,
                          0x4C,0x8B,0xF2,0x48,0x8B,0xD9,0x75,0x13 };
    const char* m = "xxxxxxxxxx" "xxxxxxx" "xx????x" "xxxxxxxx";  // mask the rip-relative disp32
    fpAddr = Scan(base, size, p, m);
    if (fpAddr) memcpy(fpOrig, (void*)fpAddr, 3);
    fpScanned = true;
}
static void SetNoAggro(bool on) {
    if (!fpScanned) ScanFindPlayer();
    if (!fpAddr) return;
    if (on) {
        const uint8_t a[3] = { 0x31,0xC0,0xC3 };   // xor eax,eax ; ret  -> return false
        Poke(fpAddr, a, 3);
    } else {
        Poke(fpAddr, fpOrig, 3);
    }
}

// ---- menu theme: dark charcoal + purple accent, rounded (applied on each load) ----
static const ImVec4 kAccent   = ImVec4(0.68f, 0.40f, 0.87f, 1.00f);
static void ApplyTheme() {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 10.0f; s.ChildRounding = 8.0f;  s.FrameRounding = 6.0f;
    s.PopupRounding  = 6.0f;  s.GrabRounding  = 6.0f;  s.ScrollbarRounding = 8.0f;
    s.WindowBorderSize = 0.0f; s.FrameBorderSize = 0.0f;
    s.WindowPadding = ImVec2(16, 14); s.FramePadding = ImVec2(10, 6);
    s.ItemSpacing   = ImVec2(10, 9);  s.ItemInnerSpacing = ImVec2(8, 6);
    s.ScrollbarSize = 12.0f; s.GrabMinSize = 12.0f; s.IndentSpacing = 18.0f;
    s.SeparatorTextBorderSize = 2.0f; s.SeparatorTextPadding = ImVec2(16, 6);

    const ImVec4 hi = ImVec4(0.78f, 0.52f, 0.95f, 1.00f);
    const ImVec4 lo = ImVec4(0.40f, 0.24f, 0.55f, 1.00f);
    ImVec4* c = s.Colors;
    c[ImGuiCol_Text]                = ImVec4(0.88f, 0.88f, 0.92f, 1.00f);
    c[ImGuiCol_TextDisabled]        = ImVec4(0.45f, 0.45f, 0.52f, 1.00f);
    c[ImGuiCol_WindowBg]            = ImVec4(0.09f, 0.09f, 0.11f, 0.98f);
    c[ImGuiCol_ChildBg]             = ImVec4(0.12f, 0.12f, 0.14f, 1.00f);
    c[ImGuiCol_PopupBg]             = ImVec4(0.10f, 0.10f, 0.13f, 0.98f);
    c[ImGuiCol_Border]              = ImVec4(0.20f, 0.20f, 0.24f, 0.50f);
    c[ImGuiCol_FrameBg]             = ImVec4(0.16f, 0.16f, 0.19f, 1.00f);
    c[ImGuiCol_FrameBgHovered]      = ImVec4(0.22f, 0.20f, 0.28f, 1.00f);
    c[ImGuiCol_FrameBgActive]       = ImVec4(0.26f, 0.22f, 0.34f, 1.00f);
    c[ImGuiCol_TitleBg]             = ImVec4(0.09f, 0.09f, 0.11f, 1.00f);
    c[ImGuiCol_TitleBgActive]       = ImVec4(0.11f, 0.10f, 0.14f, 1.00f);
    c[ImGuiCol_CheckMark]           = kAccent;
    c[ImGuiCol_SliderGrab]          = kAccent;
    c[ImGuiCol_SliderGrabActive]    = hi;
    c[ImGuiCol_Button]              = ImVec4(0.18f, 0.17f, 0.22f, 1.00f);
    c[ImGuiCol_ButtonHovered]       = lo;
    c[ImGuiCol_ButtonActive]        = kAccent;
    c[ImGuiCol_Header]              = ImVec4(0.24f, 0.20f, 0.32f, 1.00f);
    c[ImGuiCol_HeaderHovered]       = lo;
    c[ImGuiCol_HeaderActive]        = kAccent;
    c[ImGuiCol_Separator]           = ImVec4(0.24f, 0.20f, 0.32f, 1.00f);
    c[ImGuiCol_SeparatorHovered]    = lo;
    c[ImGuiCol_SeparatorActive]     = kAccent;
    c[ImGuiCol_ScrollbarBg]         = ImVec4(0.09f, 0.09f, 0.11f, 0.60f);
    c[ImGuiCol_ScrollbarGrab]       = ImVec4(0.24f, 0.24f, 0.28f, 1.00f);
    c[ImGuiCol_ScrollbarGrabHovered]= lo;
    c[ImGuiCol_ScrollbarGrabActive] = kAccent;
    c[ImGuiCol_ResizeGrip]          = ImVec4(0.24f, 0.20f, 0.32f, 0.60f);
    c[ImGuiCol_ResizeGripHovered]   = lo;
    c[ImGuiCol_ResizeGripActive]    = kAccent;
}

// ---- exports called by the loader ----
extern "C" __declspec(dllexport) void Payload_Init(ImGuiContext* ctx, ImGuiMemAllocFunc a, ImGuiMemFreeFunc f, void* ud) {
    ImGui::SetAllocatorFunctions(a, f, ud);   // share the loader's allocator...
    ImGui::SetCurrentContext(ctx);            // ...and its context, so our ImGui:: calls render through the loader
    ApplyTheme();                             // re-applied on every hot-reload
}

extern "C" __declspec(dllexport) void Payload_Render(int visible) {
    ApplyPlayerCheats();                       // runs every frame, even when the menu is hidden
    if (!visible) return;

    ImGui::SetNextWindowSize(ImVec2(360, 0), ImGuiCond_FirstUseEver);
    ImGui::Begin("LWN Trainer");

    ImGui::PushStyleColor(ImGuiCol_Text, kAccent);
    ImGui::TextUnformatted("L W N   T R A I N E R");
    ImGui::PopStyleColor();
    ImGui::Spacing();

    ImGui::SeparatorText("Survivability");
    ImGui::Checkbox("God Mode (HP)", &g_god);
    ImGui::Checkbox("Infinite MP", &g_infMP);
    ImGui::Checkbox("Infinite Stamina", &g_infSP);

    ImGui::SeparatorText("Movement");
    if (ImGui::Checkbox("Infinite Jump", &g_infJump)) SetJump(g_infJump);

    ImGui::SeparatorText("Combat");
    if (ImGui::Checkbox("Enemy Ignore Me (No Aggro)", &g_noAggro)) SetNoAggro(g_noAggro);
    ImGui::Checkbox("Fire Rate (no magic cooldown)", &g_fireRate);

    ImGui::SeparatorText("Ult / Charge");
    ImGui::Checkbox("Persistent Ult (always charged)", &g_persistUlt);
    if (ImGui::Checkbox("Ult Charge Speed", &g_ultSpeed)) { if (!g_ultSpeed) RestoreUltSpeed(); }
    ImGui::SetNextItemWidth(-60.0f);
    ImGui::SliderFloat("ult x", &g_ultMult, 1.0f, 10.0f, "%.1fx");

    ImGui::SeparatorText("Status");
    if (ImGui::Button("Reset Scan", ImVec2(-1.0f, 0.0f))) ResetScan();
    {
        void* p = (g_cbdN > 0) ? g_cbds[0] : nullptr;
        if (p) {
            uintptr_t P = (uintptr_t)p;
            ImGui::Text("player CBDs=%d (freezing all)", g_cbdN);
            ImGui::Text("HP %.0f/%.0f  MP %.0f/%.0f  SP %.0f/%.0f",
                *(float*)(P + 0x20), *(float*)(P + 0x1C),
                *(float*)(P + 0x2C), *(float*)(P + 0x28),
                *(float*)(P + 0x38), *(float*)(P + 0x34));
            ImGui::Text("charge %.1f/%.1f  spd %.1f  CD %.0f/%.0f/%.0f/%.0f",
                *(float*)(P + 0x58), *(float*)(P + 0x54), *(float*)(P + 0x6C),
                *(float*)(P + 0x70), *(float*)(P + 0x74), *(float*)(P + 0x78), *(float*)(P + 0x7C));
        } else {
            ImGui::TextDisabled("player not found (enter gameplay, or Reset Scan)  cand=%d", g_cbdCandidates);
        }
    }
    ImGui::Spacing();
    ImGui::TextDisabled("END / INSERT: menu    F5: reload");
    ImGui::End();
}

extern "C" __declspec(dllexport) void Payload_Shutdown() {
    if (g_infJump)  SetJump(false);            // undo code patches before we get unloaded
    if (g_noAggro)  SetNoAggro(false);
    if (g_ultSpeed) RestoreUltSpeed();         // undo charge-speed scaling
}
