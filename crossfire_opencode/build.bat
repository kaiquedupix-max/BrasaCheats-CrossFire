@echo off
setlocal
:: Build from the kdrv root (this script lives in crossfire_opencode\).
cd /d "%~dp0.."
if errorlevel 1 exit /b 1

set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    echo [!] vcvars64.bat not found
    exit /b 1
)
call "%VCVARS%" >nul 2>&1
if errorlevel 1 exit /b 1
cd /d "%~dp0.."
if errorlevel 1 exit /b 1

set "OUT_NAME=audiodg2.exe"
if not "%~1"=="" set "OUT_NAME=%~1"

if not exist "crossfire_opencode\build" mkdir "crossfire_opencode\build"

set "IMGUI=third_party\imgui"
if not exist "%IMGUI%\imgui.h" set "IMGUI=recon\third_party\imgui"
set "IMGUI_BACK=%IMGUI%\backends"

echo [*] Building crossfire_opencode\%OUT_NAME%

cl /nologo /W3 /O2 /MT /EHsc /utf-8 ^
    /Icrossfire_opencode\src ^
    /I"%IMGUI%" ^
    /I"%IMGUI_BACK%" ^
    /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE ^
    /Fo:crossfire_opencode\build\ ^
    crossfire_opencode\src\drv.cpp ^
    crossfire_opencode\src\reader.cpp ^
    crossfire_opencode\src\esp.cpp ^
    crossfire_opencode\src\aim.cpp ^
    crossfire_opencode\src\menu.cpp ^
    crossfire_opencode\src\features.cpp ^
    crossfire_opencode\src\visapc.cpp ^
    crossfire_opencode\src\vischeck.cpp ^
    crossfire_opencode\src\overlay.cpp ^
    crossfire_opencode\src\overlay\OwnWindowSurface.cpp ^
    crossfire_opencode\src\overlay\DiscordOverlaySurface.cpp ^
    crossfire_opencode\src\overlay\OverlayStateMachine.cpp ^
    crossfire_opencode\src\overlay\InputCapture.cpp ^
    "%IMGUI%\imgui.cpp" ^
    "%IMGUI%\imgui_draw.cpp" ^
    "%IMGUI%\imgui_tables.cpp" ^
    "%IMGUI%\imgui_widgets.cpp" ^
    "%IMGUI_BACK%\imgui_impl_win32.cpp" ^
    "%IMGUI_BACK%\imgui_impl_dx11.cpp" ^
    "%IMGUI_BACK%\imgui_impl_dx9.cpp" ^
    /Fe:crossfire_opencode\build\%OUT_NAME% ^
    /link /SUBSYSTEM:WINDOWS /MACHINE:X64 ^
    d3d11.lib d3d9.lib dxgi.lib dcomp.lib dwmapi.lib ole32.lib user32.lib advapi32.lib ^
    windowscodecs.lib winhttp.lib

if errorlevel 1 (
    echo [-] Build failed
    exit /b 1
)

echo [+] crossfire_opencode\build\%OUT_NAME%
echo [+] Run as Administrator. INSERT = menu, END = close overlay.
endlocal
