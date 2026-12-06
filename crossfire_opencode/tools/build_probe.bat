@echo off
setlocal
cd /d "%~dp0..\.."
set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
call "%VCVARS%" >nul 2>&1
if not exist "crossfire_opencode\build" mkdir "crossfire_opencode\build"
cl /nologo /W3 /O2 /EHsc /utf-8 /D_CRT_SECURE_NO_WARNINGS /Fo:crossfire_opencode\build\ ^
   crossfire_opencode\tools\probe.cpp crossfire_opencode\src\drv.cpp ^
   /Fe:crossfire_opencode\build\probe.exe /link /SUBSYSTEM:CONSOLE /MACHINE:X64 user32.lib
if errorlevel 1 exit /b 1
echo [+] crossfire_opencode\build\probe.exe
endlocal
