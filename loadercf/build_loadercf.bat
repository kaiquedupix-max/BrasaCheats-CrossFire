@echo off
setlocal EnableExtensions
cd /d "%~dp0"
if errorlevel 1 exit /b 1

set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    echo [-] Visual Studio 2022 x64 build tools were not found.
    exit /b 1
)
call "%VCVARS%" >nul 2>&1
if errorlevel 1 exit /b 1
cd /d "%~dp0"
if errorlevel 1 exit /b 1

set "ROOT=%CD%\.."
set "IMGUI=%ROOT%\third_party\imgui"
if not exist "%IMGUI%\imgui.h" set "IMGUI=%ROOT%\recon\third_party\imgui"
set "IMGUI_BACK=%IMGUI%\backends"
set "LOADER_OUT=BrasaCheats_CrossFire-v1.0.5.exe"
if not "%~1"=="" set "LOADER_OUT=%~1"
set "OVERLAY_SRC=%~2"
if "%OVERLAY_SRC%"=="" if exist "..\crossfire_opencode\build\audiodg2.exe" set "OVERLAY_SRC=..\crossfire_opencode\build\audiodg2.exe"

if not exist "build" mkdir "build"
if errorlevel 1 exit /b 1
if not exist "assets\brasa_cheats_logo.png" (
    echo [-] Missing loader logo: assets\brasa_cheats_logo.png
    exit /b 1
)
if not exist "assets\brasa_cheats.ico" (
    echo [-] Missing loader icon: assets\brasa_cheats.ico
    exit /b 1
)
if not exist "..\tools\loader\nvvhci.sys" (
    echo [-] Missing signed build-4079 driver: ..\tools\loader\nvvhci.sys
    exit /b 1
)
del /q "build\crossfire_overlay.exe" "build\loadercf.res" 2>nul
del /q "build\loadercf.obj" "build\%LOADER_OUT%" 2>nul

if not "%OVERLAY_SRC%"=="" (
    if not exist "%OVERLAY_SRC%" (
        echo [-] Prebuilt overlay not found: %OVERLAY_SRC%
        exit /b 1
    )
    echo [*] Packaging the supplied CrossFire overlay...
    copy /b /y "%OVERLAY_SRC%" "build\crossfire_overlay.exe" >nul
    if errorlevel 1 exit /b 1
) else (
    echo [*] Building the CrossFire overlay from source...
    cl /nologo /W3 /O2 /MT /EHsc /utf-8 ^
        /I"..\crossfire_opencode\src" ^
        /I"%IMGUI%" ^
        /I"%IMGUI_BACK%" ^
        /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE ^
        /Fo:build\ ^
        ..\crossfire_opencode\src\drv.cpp ^
        ..\crossfire_opencode\src\reader.cpp ^
        ..\crossfire_opencode\src\esp.cpp ^
        ..\crossfire_opencode\src\aim.cpp ^
        ..\crossfire_opencode\src\menu.cpp ^
        ..\crossfire_opencode\src\features.cpp ^
        ..\crossfire_opencode\src\visapc.cpp ^
        ..\crossfire_opencode\src\vischeck.cpp ^
        ..\crossfire_opencode\src\overlay.cpp ^
        ..\crossfire_opencode\src\overlay\OwnWindowSurface.cpp ^
        ..\crossfire_opencode\src\overlay\DiscordOverlaySurface.cpp ^
        ..\crossfire_opencode\src\overlay\OverlayStateMachine.cpp ^
        ..\crossfire_opencode\src\overlay\InputCapture.cpp ^
        "%IMGUI%\imgui.cpp" ^
        "%IMGUI%\imgui_draw.cpp" ^
        "%IMGUI%\imgui_tables.cpp" ^
        "%IMGUI%\imgui_widgets.cpp" ^
        "%IMGUI_BACK%\imgui_impl_win32.cpp" ^
        "%IMGUI_BACK%\imgui_impl_dx11.cpp" ^
        "%IMGUI_BACK%\imgui_impl_dx9.cpp" ^
        /Fe:"build\crossfire_overlay.exe" ^
        /link /SUBSYSTEM:WINDOWS /MACHINE:X64 ^
        d3d11.lib d3d9.lib dxgi.lib dcomp.lib dwmapi.lib ole32.lib user32.lib advapi32.lib ^
        windowscodecs.lib winhttp.lib
    if errorlevel 1 exit /b 1
)

copy /y "..\crossfire_opencode\manequin.png" "build\manequin.png" >nul
if errorlevel 1 exit /b 1
if exist "assets\brasa_cheats_logo.png" copy /y "assets\brasa_cheats_logo.png" "build\brasa_logo.png" >nul

echo [*] Embedding overlay assets and the signed build-4079 driver...
rc /nologo /fo "build\loadercf.res" loadercf.rc
if errorlevel 1 exit /b 1

echo [*] Building the standalone original-style loader...
cl /nologo /W3 /O2 /GL /guard:cf /MT /EHsc /utf-8 ^
    /I"%IMGUI%" ^
    /I"%IMGUI_BACK%" ^
    /D_CRT_SECURE_NO_WARNINGS /D_WIN32_WINNT=0x0A00 ^
    /Fo:build\ ^
    loadercf.cpp ^
    trust.cpp ^
    cleanup.cpp ^
    "%IMGUI%\imgui.cpp" ^
    "%IMGUI%\imgui_draw.cpp" ^
    "%IMGUI%\imgui_tables.cpp" ^
    "%IMGUI%\imgui_widgets.cpp" ^
    "%IMGUI_BACK%\imgui_impl_win32.cpp" ^
    "%IMGUI_BACK%\imgui_impl_dx11.cpp" ^
    build\loadercf.res ^
    /Fe:"build\%LOADER_OUT%" ^
    /link /LTCG /GUARD:CF /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /DEBUG:NONE ^
    /SUBSYSTEM:WINDOWS /MACHINE:X64 ^
    d3d11.lib dxgi.lib windowscodecs.lib ole32.lib winhttp.lib user32.lib ^
    gdi32.lib shell32.lib advapi32.lib shlwapi.lib imm32.lib wintrust.lib crypt32.lib
if errorlevel 1 exit /b 1

echo [+] Loader: build\%LOADER_OUT%
if not "%OVERLAY_SRC%"=="" echo [+] Overlay payload: %OVERLAY_SRC%
echo [+] The package embeds signed nvvhci.sys; no mapper is used.
endlocal
