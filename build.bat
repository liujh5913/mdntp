@echo off
REM ============================================================
REM  MDNTP NTP Client - Windows 构建脚本 (MSVC)
REM ============================================================
REM  使用方法:
REM    build.bat [debug|release] [test]
REM  示例:
REM    build.bat              - Release 构建
REM    build.bat debug        - Debug 构建
REM    build.bat release test - Release 构建并运行测试
REM ============================================================

setlocal

set BUILD_TYPE=Release
set RUN_TESTS=0

:parse_args
if "%1"=="" goto args_done
if /I "%1"=="debug" (
    set BUILD_TYPE=Debug
    shift
    goto parse_args
)
if /I "%1"=="release" (
    set BUILD_TYPE=Release
    shift
    goto parse_args
)
if /I "%1"=="test" (
    set RUN_TESTS=1
    shift
    goto parse_args
)
shift
goto parse_args
:args_done

echo ========================================
echo   MDNTP NTP Client Build Script
echo   Build type: %BUILD_TYPE%
echo ========================================
echo.

REM 检查是否安装了 Visual Studio
where cl >nul 2>nul
if errorlevel 1 (
    echo [ERROR] 未找到 MSVC 编译器 (cl.exe)
    echo 请在 "Developer Command Prompt for VS" 或运行 vcvarsall.bat
    echo.
    exit /b 1
)

REM 创建构建目录
if not exist "build" mkdir build
if not exist "build\lib" mkdir build\lib
if not exist "build\bin" mkdir build\bin

set INCLUDES=/I "include"
set LIBS=ws2_32.lib advapi32.lib
set DEFINES=/D "_CRT_SECURE_NO_WARNINGS"

if /I "%BUILD_TYPE%"=="Debug" (
    set CFLAGS=/c /Zi /Od /W4 /permissive- /utf-8 /std:c++17 %DEFINES% %INCLUDES%
    set LFLAGS=/DEBUG
) else (
    set CFLAGS=/c /O2 /W4 /permissive- /utf-8 /std:c++17 /GL %DEFINES% %INCLUDES%
    set LFLAGS=/LTCG
)

echo [1/5] Compiling ntp_client.cpp ...
cl %CFLAGS% src\ntp_client.cpp /Fo"build\lib\ntp_client.obj"
if errorlevel 1 (
    echo [ERROR] Compilation failed: ntp_client.cpp
    exit /b 1
)

echo [2/6] Compiling clock_adjuster.cpp ...
cl %CFLAGS% src\clock_adjuster.cpp /Fo"build\lib\clock_adjuster.obj"
if errorlevel 1 (
    echo [ERROR] Compilation failed: clock_adjuster.cpp
    exit /b 1
)

echo [3/6] Compiling source_manager.cpp ...
cl %CFLAGS% src\source_manager.cpp /Fo"build\lib\source_manager.obj"
if errorlevel 1 (
    echo [ERROR] Compilation failed: source_manager.cpp
    exit /b 1
)

echo [4/6] Creating static library mdntp_ntp.lib ...
lib /OUT:"build\lib\mdntp_ntp.lib" build\lib\ntp_client.obj build\lib\clock_adjuster.obj build\lib\source_manager.obj
if errorlevel 1 (
    echo [ERROR] Library creation failed
    exit /b 1
)

echo [5/6] Compiling test_ntp_client.cpp ...
cl %CFLAGS% tests\test_ntp_client.cpp /Fo"build\bin\test_ntp_client.obj"
if errorlevel 1 (
    echo [ERROR] Compilation failed: test_ntp_client.cpp
    exit /b 1
)

echo.
echo Linking test_ntp_client.exe ...
link %LFLAGS% /OUT:"build\bin\test_ntp_client.exe" ^
    build\bin\test_ntp_client.obj ^
    build\lib\mdntp_ntp.lib ^
    %LIBS%
if errorlevel 1 (
    echo [ERROR] Link failed: test_ntp_client.exe
    exit /b 1
)

echo [6/6] Compiling test_clock_adjuster.cpp ...
cl %CFLAGS% tests\test_clock_adjuster.cpp /Fo"build\bin\test_clock_adjuster.obj"
if errorlevel 1 (
    echo [ERROR] Compilation failed: test_clock_adjuster.cpp
    exit /b 1
)

echo.
echo Linking test_clock_adjuster.exe ...
link %LFLAGS% /OUT:"build\bin\test_clock_adjuster.exe" ^
    build\bin\test_clock_adjuster.obj ^
    build\lib\mdntp_ntp.lib ^
    %LIBS%
if errorlevel 1 (
    echo [ERROR] Link failed: test_clock_adjuster.exe
    exit /b 1
)

echo [7/7] Compiling test_source_manager.cpp ...
cl %CFLAGS% tests\test_source_manager.cpp /Fo"build\bin\test_source_manager.obj"
if errorlevel 1 (
    echo [ERROR] Compilation failed: test_source_manager.cpp
    exit /b 1
)

echo.
echo Linking test_source_manager.exe ...
link %LFLAGS% /OUT:"build\bin\test_source_manager.exe" ^
    build\bin\test_source_manager.obj ^
    build\lib\mdntp_ntp.lib ^
    %LIBS%
if errorlevel 1 (
    echo [ERROR] Link failed: test_source_manager.exe
    exit /b 1
)

echo.
echo ========================================
echo   Build succeeded!
echo   Output:
echo     - build\bin\test_ntp_client.exe
echo     - build\bin\test_clock_adjuster.exe
echo     - build\bin\test_source_manager.exe
echo ========================================
echo.

if "%RUN_TESTS%"=="1" (
    echo Running NTP client tests...
    echo.
    build\bin\test_ntp_client.exe
    echo.
    echo ========================================
    echo Running Clock Adjuster tests...
    echo.
    build\bin\test_clock_adjuster.exe
    echo.
    echo ========================================
    echo Running Source Manager tests...
    echo.
    build\bin\test_source_manager.exe
    exit /b %ERRORLEVEL%
)

endlocal