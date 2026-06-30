@echo off
cd /d "d:\Daniel_official\mdntp"
echo Uninstalling old service...
sc delete MDNTP 2>nul
echo.
echo Installing MDNTP service...
mdntp_service.exe --install
echo.
echo Starting service...
sc start MDNTP
echo.
echo Waiting 5 seconds...
timeout /t 5 /nobreak >nul
echo.
echo Checking service status...
sc query MDNTP
echo.
echo Checking logs directory...
dir "C:\ProgramData\MDNTP\logs"
echo.
echo Service output:
echo ================
