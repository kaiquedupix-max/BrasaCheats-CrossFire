@echo off
setlocal
cd /d "%~dp0.."
set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
call "%VCVARS%" >nul 2>&1
if errorlevel 1 (echo no vcvars & exit /b 1)

set "CFLAGS=/nologo /W3 /O2 /EHsc /utf-8 /Icrossfire_opencode\src /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE"
set "LIBS=/link /SUBSYSTEM:CONSOLE /MACHINE:X64 advapi32.lib user32.lib"

cl %CFLAGS% /Fo:crossfire_opencode\build\ crossfire_opencode\src\drv.cpp crossfire_opencode\src\reader.cpp crossfire_opencode\probe_skel.cpp /Fe:crossfire_opencode\build\probe_skel.exe %LIBS%
if errorlevel 1 (echo probe_skel failed & exit /b 1)
cl %CFLAGS% /Fo:crossfire_opencode\build\ crossfire_opencode\src\drv.cpp crossfire_opencode\src\reader.cpp crossfire_opencode\probe_bones2.cpp /Fe:crossfire_opencode\build\probe_bones2.exe %LIBS%
if errorlevel 1 (echo probe_bones2 failed & exit /b 1)
cl %CFLAGS% /Fo:crossfire_opencode\build\ crossfire_opencode\src\drv.cpp crossfire_opencode\src\reader.cpp crossfire_opencode\probe_bones3.cpp /Fe:crossfire_opencode\build\probe_bones3.exe %LIBS%
if errorlevel 1 (echo probe_bones3 failed & exit /b 1)
cl %CFLAGS% /Fo:crossfire_opencode\build\ crossfire_opencode\src\drv.cpp crossfire_opencode\src\reader.cpp crossfire_opencode\probe_bones4.cpp /Fe:crossfire_opencode\build\probe_bones4.exe %LIBS%
if errorlevel 1 (echo probe_bones4 failed & exit /b 1)
cl %CFLAGS% /Fo:crossfire_opencode\build\ crossfire_opencode\src\drv.cpp crossfire_opencode\src\reader.cpp crossfire_opencode\src\vischeck.cpp crossfire_opencode\probe_visibility.cpp /Fe:crossfire_opencode\build\probe_visibility.exe %LIBS%
if errorlevel 1 (echo probe_visibility failed & exit /b 1)
cl %CFLAGS% /Fo:crossfire_opencode\build\ crossfire_opencode\src\drv.cpp crossfire_opencode\probe_intersect.cpp /Fe:crossfire_opencode\build\probe_intersect.exe %LIBS%
if errorlevel 1 (echo probe_intersect failed & exit /b 1)
echo probes ok
