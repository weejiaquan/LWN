# LWN — Internal Game Trainer (Unity / IL2CPP)
<img width="333" height="384" alt="image" src="https://github.com/user-attachments/assets/8a18ab6c-6251-4cae-a6c8-25151f0e5f58" />

A from-scratch **internal trainer** for a single-player Unity (IL2CPP) game, built to practice
**engine-agnostic direct-memory manipulation** — AOB signature scanning, hand-derived struct
offsets, pointer resolution, in-process code patching, and function hooking — rather than relying
on engine-specific reflection tooling.

> Reference / educational project. Single-player, offline, on a game I own. No online or
> anti-cheat targets. The byte signatures and struct offsets in the source target one specific
> game build and don't identify the title.

## What it demonstrates

- **Injected DX11 overlay** — hooks `IDXGISwapChain::Present` via a dummy swap-chain vtable grab,
  stands up **Dear ImGui** on the game's own device/context, and subclasses the window proc for input.
- **Hot-reload architecture** — a permanent `loader.dll` owns the hooks + ImGui context and
  hot-reloads a `payload.dll` (all cheat logic) on **F5**, so logic can be iterated without
  re-injecting or restarting the game. The loader loads a *copy* so the source DLL stays unlocked.
- **AOB code patches** — locate functions by unique byte-pattern (mask the RIP-relative operands so
  the signature is ASLR/rebuild-stable) and patch prologues in place (e.g. force a `bool` return,
  NOP a branch), with clean enable/disable that restores the original bytes.
- **Direct struct access** — resolve the player's stats object at runtime and read/write fields at
  known offsets each frame (freeze values, scale multipliers), all SEH-guarded so a stale pointer
  degrades gracefully instead of crashing the game.
- **IL2CPP metadata interop, safely** — use only the exported `il2cpp_*` **metadata lookups**
  (`class_from_name`, etc.) to resolve a class pointer, then find live instances by scanning
  committed heap for the class header. Deliberately avoids `il2cpp_runtime_invoke` from the render
  thread (executing managed code off the engine thread crashes the process).
- **Robust instance selection** — the game can hold multiple/stale copies of the player object;
  the trainer finds and operates on all valid instances so it never latches onto a dead duplicate.

## Layout

```
trainer/
  src/
    loader.cpp     permanent host: Present + WndProc hooks, ImGui, hot-reload of payload
    payload.cpp    hot-reloadable cheat logic + ImGui menu (the interesting part)
    injector.cpp   LoadLibrary injector:  injector.exe <dll> <target-process.exe>
    trainer.cpp    standalone monolithic variant (loader+payload in one DLL)
  build.bat        MSVC build (loader.dll, payload.dll, injector.exe)
  deps/            imgui + MinHook (see Setup)
```

## Build

Requires Visual Studio 2022 (MSVC x64). Dependencies are not vendored:

```
git clone https://github.com/ocornut/imgui        trainer/deps/imgui
git clone https://github.com/TsudaKageyu/minhook   trainer/deps/minhook
trainer\build.bat
```

## Run

Launch the game first, then:

- **Double-click `injector.exe`** — a small window lists running processes; pick the game and click
  **Inject** (or double-click the row). `loader.dll`/`payload.dll` must sit next to `injector.exe`.
- **Headless (dev/F5 flow):** `injector.exe loader.dll <target-process.exe>`

In game: **END / INSERT** toggles the menu, **F5** hot-reloads `payload.dll`. If injection fails with
an access error, run as admin.

## Tech

C++ · Win32 · Direct3D 11 · [Dear ImGui](https://github.com/ocornut/imgui) ·
[MinHook](https://github.com/TsudaKageyu/minhook) · IL2CPP · x64 assembly

## License

MIT — see [LICENSE](LICENSE).
