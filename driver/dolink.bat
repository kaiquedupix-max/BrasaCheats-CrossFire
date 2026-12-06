@echo off
setlocal enabledelayedexpansion
cd /d "%~dp0"
if not exist x64\Release mkdir x64\Release
rem Defect: never allow the previous image to survive a failed link and be packaged as fresh.
del /q x64\Release\driver.sys 2>nul
"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64\link.exe" driver\x64\Release\driver.obj /ENTRY:DriverEntry /NODEFAULTLIB /SUBSYSTEM:NATIVE /FIXED:NO /DRIVER /OUT:x64\Release\driver.sys /LIBPATH:"C:\Program Files (x86)\Windows Kits\10\Lib\10.0.28000.0\km\x64" ntoskrnl.lib hal.lib Cng.lib
if errorlevel 1 (
  set "LINK_RESULT=%ERRORLEVEL%"
  echo [-] driver link failed with error !LINK_RESULT!
  exit /b !LINK_RESULT!
)
if exist x64\Release\driver.sys (
  echo [+] driver.sys created successfully
  exit /b 0
) else (
  echo [-] Failed to create driver.sys
  exit /b 1
)
