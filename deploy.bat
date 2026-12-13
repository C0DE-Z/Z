@echo off
setlocal EnableExtensions
cd /d "%~dp0"

set "MINGW=C:\msys64\mingw64\bin"
set "MSYS=C:\msys64\usr\bin"
set "QT_BIN=C:\msys64\mingw64\share\qt6\bin"
set "BUILD=build-deploy"
set "EXE=%BUILD%\bin\z.exe"
set "OUT=dist"
set "PATH=%MINGW%;%QT_BIN%;%MSYS%;%PATH%"
set "QT_PLUGIN_PATH=C:\msys64\mingw64\share\qt6\plugins"

if not exist "%MINGW%\c++.exe" (
    echo ERROR: MSYS2 MinGW64 compiler was not found at "%MINGW%".
    exit /b 1
)
if not exist "%MINGW%\windeployqt6.exe" (
    echo ERROR: windeployqt6.exe was not found at "%MINGW%".
    exit /b 1
)

echo === Building latest Z Video Editor ===
if exist "%BUILD%" rmdir /s /q "%BUILD%"
cmake -S . -B "%BUILD%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DZ_DEVELOPER_BUILD=OFF -DCMAKE_CXX_COMPILER="%MINGW%\c++.exe" -DCMAKE_PREFIX_PATH="C:\msys64\mingw64"
if errorlevel 1 (
    echo ERROR: configure failed.
    exit /b 1
)

cmake --build "%BUILD%" --parallel
if errorlevel 1 (
    echo ERROR: build failed.
    exit /b 1
)

if not exist "%EXE%" (
    echo ERROR: %EXE% not found after build.
    exit /b 1
)

echo === Bundling Z Video Editor with all required DLLs ===
if exist %OUT% rmdir /s /q %OUT%
mkdir "%OUT%"
if errorlevel 1 exit /b 1
"%MSYS%\bash.exe" installer/package-windows.sh "%EXE%" "%OUT%"
if errorlevel 1 exit /b 1

echo.
echo === Done! Fresh distributable build is in: %OUT%\ ===
exit /b 0
