@echo off
setlocal
cd /d "%~dp0\..\.."
set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    echo [-] vcvars64.bat not found
    exit /b 1
)
call "%VCVARS%" >nul 2>&1
if errorlevel 1 exit /b 1
if not exist "crossfire_opencode\build" mkdir "crossfire_opencode\build"
cl /nologo /W3 /EHsc /utf-8 /D_CRT_SECURE_NO_WARNINGS ^
   /Icrossfire_opencode\src ^
   crossfire_opencode\tools\test_projection.cpp ^
   /Fe:crossfire_opencode\build\test_projection.exe
if errorlevel 1 exit /b 1
crossfire_opencode\build\test_projection.exe
endlocal
