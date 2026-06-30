@echo off
REM ============================================================
REM  MDNTP Build Script with MSVC Environment Setup
REM ============================================================

REM 设置 MSVC 环境
set VCVARSALL="C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat"
if not exist %VCVARSALL% (
    echo [ERROR] vcvarsall.bat not found
    exit /b 1
)

echo Setting up MSVC environment...
call %VCVARSALL% x64

REM 调用主构建脚本
call build.bat %*