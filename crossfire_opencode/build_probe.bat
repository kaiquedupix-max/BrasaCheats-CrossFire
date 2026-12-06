@echo off
setlocal
cd /d "%~dp0.."
set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
call "%VCVARS%" >nul 2>&1
cl /nologo /W3 /O2 /EHsc /utf-8 /Icrossfire_opencode\src ^
    /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE ^
    /Fo:crossfire_opencode\build\ ^
    crossfire_opencode\src\drv.cpp ^
    crossfire_opencode\src\reader.cpp ^
    crossfire_opencode\probe_live.cpp ^
    /Fe:crossfire_opencode\build\probe_live.exe ^
    /link /SUBSYSTEM:CONSOLE /MACHINE:X64 advapi32.lib user32.lib
endlocal
