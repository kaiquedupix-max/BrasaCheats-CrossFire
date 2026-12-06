@echo off
setlocal
:: Map the kernel driver used by the whole kdrv project (kdmapper, same image
:: as recon\stage21\load.bat). Already loaded? The call is a no-op for you.
cd /d "%~dp0.."
if errorlevel 1 exit /b 1

call "recon\stage21\load.bat"
endlocal
