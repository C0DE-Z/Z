@echo off
setlocal EnableExtensions
cd /d "%~dp0"

rem same toolchain switch as run.bat and run_tests.bat
if not defined Z_TEST_PREFIX set "Z_TEST_PREFIX=C:\msys64\mingw64"
set "MINGW=%Z_TEST_PREFIX%\bin"
set "MSYS=%Z_TEST_PREFIX%\..\usr\bin"
set "QT_BIN=%Z_TEST_PREFIX%\share\qt6\bin"
set "BUILD=build-deploy"
set "EXE=%BUILD%\bin\z.exe"
set "OUT=dist"
set "PATH=%MINGW%;%QT_BIN%;%MSYS%;%PATH%"
set "QT_PLUGIN_PATH=%Z_TEST_PREFIX%\share\qt6\plugins"

if not exist "%MINGW%\c++.exe" (
    echo ERROR: The MSYS2 compiler was not found at "%MINGW%". Set Z_TEST_PREFIX to your MSYS2 environment.
    exit /b 1
)
if not exist "%MSYS%\bash.exe" (
    echo ERROR: bash.exe was not found at "%MSYS%".
    exit /b 1
)
if not exist "%MINGW%\windeployqt6.exe" (
    echo ERROR: windeployqt6.exe was not found at "%MINGW%".
    exit /b 1
)

if exist "%BUILD%" rmdir /s /q "%BUILD%"
rem packaging only needs the app: tests are not configured or built
cmake -S . -B "%BUILD%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DZ_DEVELOPER_BUILD=OFF -DZ_BUILD_TESTS=OFF -DZ_DIRECTML=ON -DZ_DML_PACKAGE_DIR="%CD%\build-dependencies\directml" -DCMAKE_CXX_COMPILER="%MINGW%\c++.exe" -DCMAKE_PREFIX_PATH="%Z_TEST_PREFIX%"
if errorlevel 1 (
    echo ERROR: configure failed.
    exit /b 1
)

cmake --build "%BUILD%" --target z --parallel
if errorlevel 1 (
    echo ERROR: build failed.
    exit /b 1
)

if not exist "%EXE%" (
    echo ERROR: %EXE% not found after build.
    exit /b 1
)

for %%L in (DirectML.dll onnxruntime.dll onnxruntime_providers_shared.dll) do (
    if not exist "%BUILD%\bin\%%L" (
        echo ERROR: Missing %%L. Existing installation left unchanged.
        exit /b 1
    )
)
if exist %OUT% rmdir /s /q %OUT%
mkdir "%OUT%"
if errorlevel 1 exit /b 1
"%MSYS%\bash.exe" installer/package-windows.sh "%EXE%" "%OUT%"
if errorlevel 1 exit /b 1

echo.
exit /b 0
