@echo off
setlocal
cd /d "%~dp0..\.."
if errorlevel 1 exit /b 1

set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" exit /b 1
call "%VCVARS%" >nul 2>&1
if errorlevel 1 exit /b 1
cd /d "%~dp0..\.."
if errorlevel 1 exit /b 1

cl /nologo /W3 /O2 /EHsc /utf-8 ^
    /Icrossfire_opencode\src ^
    /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE ^
    /Fo:crossfire_opencode\build\ ^
    crossfire_opencode\tools\live_diagnose.cpp ^
    crossfire_opencode\src\drv.cpp ^
    crossfire_opencode\src\reader.cpp ^
    /Fe:crossfire_opencode\build\live_diagnose.exe ^
    /link /SUBSYSTEM:CONSOLE /MACHINE:X64 user32.lib
if errorlevel 1 exit /b 1

echo [+] crossfire_opencode\build\live_diagnose.exe
endlocal
