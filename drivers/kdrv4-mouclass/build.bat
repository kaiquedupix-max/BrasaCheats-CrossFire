@echo off
setlocal

call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"

set WDK_INC=C:\Program Files (x86)\Windows Kits\10\Include\10.0.28000.0
set WDK_LIB=C:\Program Files (x86)\Windows Kits\10\Lib\10.0.28000.0\km\x64
set OUT=x64\Release

if not exist %OUT% mkdir %OUT%

cl.exe /c /O2 /Zi /GS- /nologo ^
  /D_AMD64_ /DAMD64 /D_KERNEL_MODE /DNDEBUG ^
  /I"%WDK_INC%\shared" ^
  /I"%WDK_INC%\km" ^
  /Fomc.obj ^
  driver4mc.c
if errorlevel 1 ( echo [-] compile failed & exit /b 1 )

link.exe /SUBSYSTEM:NATIVE /FIXED:NO /DRIVER /ENTRY:DriverEntry ^
  /LIBPATH:"%WDK_LIB%" ^
  /OUT:"%OUT%\kdrv4mc.sys" ^
  /DEBUG /PDB:"%OUT%\kdrv4mc.pdb" ^
  mc.obj ntoskrnl.lib hal.lib ksecdd.lib /NODEFAULTLIB /INTEGRITYCHECK
if errorlevel 1 ( echo [-] link failed & exit /b 1 )

del /q mc.obj 2>nul
echo [+] %OUT%\kdrv4mc.sys
