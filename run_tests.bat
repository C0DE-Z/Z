@echo off
setlocal EnableExtensions DisableDelayedExpansion
pushd "%~dp0" || exit /b 1
set "mode=all"
set "target=z_tests"
set "filter="
set "Z_EDITOR_TESTS="
if not "%~2"=="" goto usage
if /i "%~1"=="--help" goto help
if /i "%~1"=="/?" goto help
if /i "%~1"=="keys" (
    set "mode=keys"
    set "Z_EDITOR_TESTS=cutkeys,shortcuts"
) else if /i "%~1"=="editor" (
    set "mode=editor"
) else if /i "%~1"=="quick" (
    set "mode=quick"
    set "filter=-LE gpu"
) else if not "%~1"=="" if /i not "%~1"=="all" goto usage
if "%mode%"=="keys" goto editor
if not "%mode%"=="editor" goto prepare
:editor
set "target=test_editor"
set "filter=-R EditorTests"

:prepare
if not defined Z_TEST_PREFIX set "Z_TEST_PREFIX=C:\msys64\mingw64"
if not defined Z_TEST_JOBS set "Z_TEST_JOBS=4"
if exist "%Z_TEST_PREFIX%\bin\cmake.exe" set "PATH=%Z_TEST_PREFIX%\bin;%Z_TEST_PREFIX%\..\usr\bin;%PATH%"
if exist "%Z_TEST_PREFIX%\share\qt6\plugins\platforms" set "QT_PLUGIN_PATH=%Z_TEST_PREFIX%\share\qt6\plugins"
for %%T in (cmake ctest ninja c++ pkg-config ffmpeg ffprobe) do (
    where /q %%T.exe || (
        echo Missing %%T. Check PATH and Z_TEST_PREFIX. See the Building section of README.md.
        goto failed
    )
)
ffmpeg -hide_banner -encoders 2>nul | findstr /i /c:" libx264 " >nul || (
    echo FFmpeg with the libx264 encoder is required for the video fixtures.
    goto failed
)

rem keep the test build independent of installers and deployed runtimes
set "out=%CD%\build-tests"
set "dml=OFF"
set "cache=%CD%\build-dependencies\directml"
if exist "%cache%\microsoft.ai.directml.zip" if exist "%cache%\microsoft.ml.onnxruntime.directml.zip" set "dml=ON"
set "Z_AUDIO_MUTED=1"
set "Z_EDITOR_KEEP_OUTPUTS="
set "Z_EDITOR_SCREENSHOTS="
set "Z_UX_SHOTS="
set "Z_POLISH_SHOTS="
set "Z_TEST_HF_DOWNLOAD="
echo [Z] Release tests: %mode%   DirectML cache: %dml%
cmake -S . -B "%out%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DZ_BUILD_TESTS=ON -DZ_DEVELOPER_BUILD=OFF -DZ_DIRECTML=%dml% "-DZ_DML_PACKAGE_DIR=%cache%" || goto failed
set "TEMP=%out%"
set "TMP=%out%"
cmake --build "%out%" --target %target% --parallel "%Z_TEST_JOBS%" || goto failed
ctest --test-dir "%out%" --output-on-failure --no-tests=error %filter% || goto failed
if /i not "%mode%"=="all" goto passed
where /q node.exe || (
    echo [SKIP] Install Node.js 20 or newer to also check the website.
    goto passed
)
node --test js\releases.test.js || goto failed
:passed
echo [Z] Passed %mode%. CTest log: "%out%\Testing\Temporary\LastTest.log"
popd
exit /b 0

:failed
echo [Z] Tests or setup failed. See the output above.
popd
exit /b 1
:usage
call :showHelp
popd
exit /b 2
:help
call :showHelp
popd
exit /b 0
:showHelp
echo Usage: run_tests.bat [all^|quick^|editor^|keys]
echo   all     All CTest suites and, if Node.js is installed, release-site tests. Default.
echo   quick   Exclude tests labelled gpu.
echo   editor  Run the full Qt editor integration suite.
echo   keys    Check keyboard edits, shortcut upgrades and tooltips.
exit /b 0
