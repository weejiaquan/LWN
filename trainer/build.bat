@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%~dp0"
if not exist build\loader mkdir build\loader
if not exist build\payload mkdir build\payload

echo === building loader.dll (hooks + ImGui + reload) ===
cl /nologo /LD /EHsc /O2 /MT /DNDEBUG /Fobuild\loader\ ^
  /I deps\imgui /I deps\imgui\backends /I deps\minhook\include ^
  src\loader.cpp ^
  deps\imgui\imgui.cpp deps\imgui\imgui_draw.cpp deps\imgui\imgui_tables.cpp deps\imgui\imgui_widgets.cpp ^
  deps\imgui\backends\imgui_impl_dx11.cpp deps\imgui\backends\imgui_impl_win32.cpp ^
  deps\minhook\src\buffer.c deps\minhook\src\hook.c deps\minhook\src\trampoline.c deps\minhook\src\hde\hde64.c ^
  /Fe:loader.dll /link d3d11.lib dxgi.lib
if errorlevel 1 (echo LOADER BUILD FAILED & exit /b 1)

echo === building payload.dll (hot-reloadable cheats) ===
cl /nologo /LD /EHsc /O2 /MT /DNDEBUG /Fobuild\payload\ ^
  /I deps\imgui ^
  src\payload.cpp ^
  deps\imgui\imgui.cpp deps\imgui\imgui_draw.cpp deps\imgui\imgui_tables.cpp deps\imgui\imgui_widgets.cpp ^
  /Fe:payload.dll
if errorlevel 1 (echo PAYLOAD BUILD FAILED & exit /b 1)

echo === building injector.exe ===
cl /nologo /EHsc /O2 /MT /D_CRT_SECURE_NO_WARNINGS /Fobuild\ src\injector.cpp /Fe:injector.exe
if errorlevel 1 (echo INJECTOR BUILD FAILED & exit /b 1)

echo === BUILD OK ===
