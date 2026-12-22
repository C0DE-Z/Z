@echo off
setlocal EnableExtensions DisableDelayedExpansion
pushd "%~dp0" || exit /b 1

rem launch the source build, not a possibly older packaged release
if not defined Z_TEST_PREFIX set "Z_TEST_PREFIX=C:\msys64\mingw64"
if not defined Z_TEST_JOBS set "Z_TEST_JOBS=4"
if exist "%Z_TEST_PREFIX%\bin\cmake.exe" set "PATH=%Z_TEST_PREFIX%\bin;%Z_TEST_PREFIX%\..\usr\bin;%PATH%"
if exist "%Z_TEST_PREFIX%\share\qt6\plugins\platforms" set "QT_PLUGIN_PATH=%Z_TEST_PREFIX%\share\qt6\plugins"
set "out=%CD%\build-tests"
set "editor=%out%\bin\z.exe"
if exist "%out%\build.ninja" goto build

rem use the same offline configuration as the windows test runner on first launch
set "dml=OFF"
set "cache=%CD%\build-dependencies\directml"
if exist "%cache%\microsoft.ai.directml.zip" if exist "%cache%\microsoft.ml.onnxruntime.directml.zip" set "dml=ON"
cmake -S . -B "%out%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DZ_BUILD_TESTS=ON -DZ_DEVELOPER_BUILD=OFF -DZ_DIRECTML=%dml% "-DZ_DML_PACKAGE_DIR=%cache%" || goto failed

:build
cmake --build "%out%" --target z --parallel "%Z_TEST_JOBS%" || goto failed
if not exist "%editor%" goto failed
echo [Z] Launching "%editor%"
if /i "%~1"=="--smoke-test" goto smoke
start "" "%editor%" || goto failed
popd
exit /b 0

:smoke
set "Z_AUDIO_MUTED=1"
set "TEMP=%out%"
set "TMP=%out%"
start "" /wait "%editor%" --smoke-test
set "rc=%errorlevel%"
popd
exit /b %rc%

:failed
echo [Z] Could not build or start the editor. See the error above and the Building section of README.md.
if /i not "%~1"=="--smoke-test" pause
popd
exit /b 1
