@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"

del /q driver_fix.obj x64\Release\driver_fix.sys 2>nul

cl.exe /c /O2 /Zi /nologo /D_AMD64_ /DAMD64 /D_KERNEL_MODE /DNDEBUG ^
  /I"C:\Program Files (x86)\Windows Kits\10\Include\10.0.28000.0\shared" ^
  /I"C:\Program Files (x86)\Windows Kits\10\Include\10.0.28000.0\km" ^
  /Fodriver_fix.obj driver.c
if errorlevel 1 exit /b 1

link.exe /SUBSYSTEM:NATIVE /FIXED:NO /DRIVER /ENTRY:DriverEntry ^
  /LIBPATH:"C:\Program Files (x86)\Windows Kits\10\Lib\10.0.28000.0\km\x64" ^
  /OUT:"x64\Release\driver_fix.sys" driver_fix.obj ntoskrnl.lib hal.lib /NODEFAULTLIB
if errorlevel 1 exit /b 1

echo [+] Build successful: x64\Release\driver_fix.sys
