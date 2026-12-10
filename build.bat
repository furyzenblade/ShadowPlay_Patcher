@echo off
setlocal EnableExtensions DisableDelayedExpansion
cd /d "%~dp0" || exit /b 1
set "ARCH=%PROCESSOR_ARCHITECTURE%"
if defined PROCESSOR_ARCHITEW6432 set "ARCH=%PROCESSOR_ARCHITEW6432%"
if /i not "%ARCH%"=="AMD64" (
    echo Error: This project targets Windows x64 only.
    exit /b 1
)
docker info --format "{{.OSType}}" 2>nul | findstr /i /x "linux" >nul
if errorlevel 1 (
    echo Error: Start Docker Desktop in Linux container mode.
    exit /b 1
)
docker buildx version >nul 2>&1
if errorlevel 1 (
    echo Error: Docker Buildx is required.
    exit /b 1
)
set "TOKEN=%RANDOM%-%RANDOM%-%RANDOM%"
set "BUILDER=shadowplay-build-%TOKEN%"
set "OUT=%TEMP%\%BUILDER%"
set "RC=1"
set "CREATED="
mkdir "%OUT%" || exit /b 1
docker buildx create --name "%BUILDER%" --driver docker-container >nul
if errorlevel 1 goto cleanup
set "CREATED=1"
docker buildx build --builder "%BUILDER%" --platform linux/amd64 --no-cache --output "type=local,dest=%OUT%" .
if errorlevel 1 goto cleanup
if not exist "%OUT%\ShadowPlay_Patcher.exe" (
    echo Error: Build did not export an executable.
    goto cleanup
)
copy /y "%OUT%\ShadowPlay_Patcher.exe" "%~dp0ShadowPlay_Patcher.exe" >nul
if errorlevel 1 goto cleanup
set "RC=0"

:cleanup
if defined CREATED (
    docker buildx rm "%BUILDER%"
    if errorlevel 1 set "RC=1"
)
if exist "%OUT%" (
    rmdir /s /q "%OUT%"
    if exist "%OUT%" set "RC=1"
)
if "%RC%"=="0" (
    echo Built "%~dp0ShadowPlay_Patcher.exe"
) else (
    echo Build or cleanup failed.
)
exit /b %RC%
