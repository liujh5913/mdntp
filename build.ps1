# ============================================================
# MDNTP Build Script with MSVC Environment Setup (PowerShell)
# ============================================================

param(
    [string]$BuildType = "Release",
    [switch]$RunTests
)

$vcvarsallPath = "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat"

if (-not (Test-Path $vcvarsallPath)) {
    Write-Error "[ERROR] vcvarsall.bat not found at: $vcvarsallPath"
    exit 1
}

Write-Host "========================================" -ForegroundColor Cyan
Write-Host "  MDNTP NTP Client Build Script" -ForegroundColor Cyan
Write-Host "  Build type: $BuildType" -ForegroundColor Cyan
Write-Host "========================================" -ForegroundColor Cyan
Write-Host ""

$buildDirs = @("build", "build\lib", "build\bin")
foreach ($dir in $buildDirs) {
    if (-not (Test-Path $dir)) {
        New-Item -ItemType Directory -Path $dir -Force | Out-Null
    }
}

Write-Host "Setting up MSVC environment..." -ForegroundColor Yellow

$tempBatFile = "temp_build.bat"
$batContent = @"
@echo off
call "$vcvarsallPath" x64

set INCLUDES=/I "include"
set LIBS=ws2_32.lib advapi32.lib
set DEFINES=/D "_CRT_SECURE_NO_WARNINGS"

if /I "$BuildType"=="Debug" (
    set CFLAGS=/c /Zi /Od /W4 /permissive- /utf-8 /std:c++17 %DEFINES% %INCLUDES%
    set LFLAGS=/DEBUG
) else (
    set CFLAGS=/c /O2 /W4 /permissive- /utf-8 /std:c++17 /GL %DEFINES% %INCLUDES%
    set LFLAGS=/LTCG
)

cd /d "d:\Daniel_official\mdntp"

echo [1/7] Compiling ntp_client.cpp ...
cl %CFLAGS% src\ntp_client.cpp /Fo"build\lib\ntp_client.obj"
if errorlevel 1 exit /b 1

echo [2/7] Compiling clock_adjuster.cpp ...
cl %CFLAGS% src\clock_adjuster.cpp /Fo"build\lib\clock_adjuster.obj"
if errorlevel 1 exit /b 1

echo [3/7] Compiling source_manager.cpp ...
cl %CFLAGS% src\source_manager.cpp /Fo"build\lib\source_manager.obj"
if errorlevel 1 exit /b 1

echo [4/7] Compiling ipc_protocol.cpp ...
cl %CFLAGS% src\ipc_protocol.cpp /Fo"build\lib\ipc_protocol.obj"
if errorlevel 1 exit /b 1

echo [5/7] Compiling config.cpp ...
cl %CFLAGS% src\config.cpp /Fo"build\lib\config.obj"
if errorlevel 1 exit /b 1

echo [6/7] Compiling logger.cpp ...
cl %CFLAGS% src\logger.cpp /Fo"build\lib\logger.obj"
if errorlevel 1 exit /b 1

echo [7/7] Creating static library mdntp_ntp.lib ...
lib /OUT:"build\lib\mdntp_ntp.lib" build\lib\ntp_client.obj build\lib\clock_adjuster.obj build\lib\source_manager.obj build\lib\ipc_protocol.obj build\lib\config.obj build\lib\logger.obj
if errorlevel 1 exit /b 1

echo [6/7] Compiling mdntp_service.cpp ...
cl %CFLAGS% src\mdntp_service.cpp /Fo"build\bin\mdntp_service.obj"
if errorlevel 1 exit /b 1

echo Linking mdntp_service.exe ...
link %LFLAGS% /OUT:"build\bin\mdntp_service.exe" build\bin\mdntp_service.obj build\lib\mdntp_ntp.lib %LIBS%
if errorlevel 1 exit /b 1

echo [7/7] Compiling tests ...

echo Compiling test_ntp_client.cpp ...
cl %CFLAGS% tests\test_ntp_client.cpp /Fo"build\bin\test_ntp_client.obj"
if errorlevel 1 exit /b 1
link %LFLAGS% /OUT:"build\bin\test_ntp_client.exe" build\bin\test_ntp_client.obj build\lib\mdntp_ntp.lib %LIBS%
if errorlevel 1 exit /b 1

echo Compiling test_clock_adjuster.cpp ...
cl %CFLAGS% tests\test_clock_adjuster.cpp /Fo"build\bin\test_clock_adjuster.obj"
if errorlevel 1 exit /b 1
link %LFLAGS% /OUT:"build\bin\test_clock_adjuster.exe" build\bin\test_clock_adjuster.obj build\lib\mdntp_ntp.lib %LIBS%
if errorlevel 1 exit /b 1

echo Compiling test_source_manager.cpp ...
cl %CFLAGS% tests\test_source_manager.cpp /Fo"build\bin\test_source_manager.obj"
if errorlevel 1 exit /b 1
link %LFLAGS% /OUT:"build\bin\test_source_manager.exe" build\bin\test_source_manager.obj build\lib\mdntp_ntp.lib %LIBS%
if errorlevel 1 exit /b 1

echo Compiling precision_test.cpp ...
cl %CFLAGS% tests\precision_test.cpp /Fo"build\bin\precision_test.obj"
if errorlevel 1 exit /b 1
link %LFLAGS% /OUT:"build\bin\precision_test.exe" build\bin\precision_test.obj build\lib\mdntp_ntp.lib %LIBS%
if errorlevel 1 exit /b 1

echo Compiling integration_test.cpp ...
cl %CFLAGS% tests\integration_test.cpp /Fo"build\bin\integration_test.obj"
if errorlevel 1 exit /b 1
link %LFLAGS% /OUT:"build\bin\integration_test.exe" build\bin\integration_test.obj build\lib\mdntp_ntp.lib %LIBS%
if errorlevel 1 exit /b 1

exit /b 0
"@

Set-Content -Path $tempBatFile -Value $batContent -Encoding ASCII

Write-Host "Starting compilation..." -ForegroundColor Yellow
$result = Start-Process -FilePath "cmd.exe" -ArgumentList "/c", $tempBatFile -NoNewWindow -Wait -PassThru

Remove-Item $tempBatFile -Force

if ($result.ExitCode -eq 0) {
    Write-Host ""
    Write-Host "========================================" -ForegroundColor Green
    Write-Host "  Build succeeded!" -ForegroundColor Green
    Write-Host "  Output:" -ForegroundColor Green
    Write-Host "    - build\bin\mdntp_service.exe (main service)" -ForegroundColor Green
    Write-Host "    - build\bin\test_ntp_client.exe" -ForegroundColor Green
    Write-Host "    - build\bin\test_clock_adjuster.exe" -ForegroundColor Green
    Write-Host "    - build\bin\test_source_manager.exe" -ForegroundColor Green
    Write-Host "    - build\bin\precision_test.exe" -ForegroundColor Green
    Write-Host "    - build\bin\integration_test.exe" -ForegroundColor Green
    Write-Host "========================================" -ForegroundColor Green
    Write-Host ""

    if ($RunTests) {
        Write-Host "Running tests..." -ForegroundColor Yellow
        Write-Host ""

        Write-Host "Running NTP client tests..." -ForegroundColor Cyan
        & "build\bin\test_ntp_client.exe"

        Write-Host ""
        Write-Host "========================================" -ForegroundColor Cyan
        Write-Host "Running Clock Adjuster tests..." -ForegroundColor Cyan
        & "build\bin\test_clock_adjuster.exe"

        Write-Host ""
        Write-Host "========================================" -ForegroundColor Cyan
        Write-Host "Running Source Manager tests..." -ForegroundColor Cyan
        & "build\bin\test_source_manager.exe"

        Write-Host ""
        Write-Host "========================================" -ForegroundColor Cyan
        Write-Host "Running Precision tests..." -ForegroundColor Cyan
        & "build\bin\precision_test.exe" --measure

        Write-Host ""
        Write-Host "========================================" -ForegroundColor Cyan
        Write-Host "Running Integration tests..." -ForegroundColor Cyan
        & "build\bin\integration_test.exe" --rounds=2

        exit $LASTEXITCODE
    }
} else {
    Write-Error "[ERROR] Build failed with exit code: $($result.ExitCode)"
    exit $result.ExitCode
}