@echo off
title Building Dekubi (Clang + Ninja)...
echo ====================================================
echo Building Dekubi with Clang-cl and Ninja (Release)...
echo ====================================================

powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\build_clang_dekubi.ps1"

if %ERRORLEVEL% EQU 0 (
    echo.
    echo ====================================================
    echo SUCCESS: Dekubi built and deployed to Dekubi_Ally!
    echo ====================================================
) else (
    echo.
    echo ====================================================
    echo ERROR: Build failed with error code %ERRORLEVEL%.
    echo ====================================================
)
pause
