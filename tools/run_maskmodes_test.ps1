param(
    [string]$Label = "after",
    [switch]$NoBuild
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$env:PATH = "C:\msys64\mingw64\bin;C:\msys64\usr\bin;" + $env:PATH
if (-not $NoBuild) {
    & cmake --build (Join-Path $root "build-agent") --target test_editor 2>&1 |
        Where-Object { $_ -match "error|FAILED" } | ForEach-Object { Write-Output $_ }
    if ($LASTEXITCODE -ne 0) {
        Write-Output "build failed ($LASTEXITCODE)"
        exit 1
    }
}
$out = Join-Path $root "reports\mask_modes\$Label"
New-Item -ItemType Directory -Force $out | Out-Null
# The editor loads plugins next to the executable: use the repository's.
& robocopy (Join-Path $root "plugins") (Join-Path $root "build-agent\tests\plugins") /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
$env:QT_PLUGIN_PATH = "C:\msys64\mingw64\share\qt6\plugins"
$env:Z_EDITOR_TESTS = "maskmodes"
$env:Z_TEST_YOLO_MODELS = Join-Path $env:LOCALAPPDATA "Z-Creative\Z\models\yolo26x-seg.onnx"
$env:Z_MASK_FOOTAGE = Join-Path $env:USERPROFILE "Videos\2026-11-06 16-42-25.mp4"
$env:Z_MASK_MODES_OUT = $out
$log = Join-Path $out "run.log"
$errorLog = Join-Path $out "run.stderr.log"
$testDir = Join-Path $root "build-agent\tests"
$process = Start-Process -FilePath (Join-Path $testDir "test_editor.exe") -WorkingDirectory $testDir `
    -NoNewWindow -Wait -PassThru -RedirectStandardOutput $log -RedirectStandardError $errorLog
$code = $process.ExitCode
Get-Content $log | Where-Object { $_ -match "^\[(MASK|PASS|FAIL|SKIP)\]|Editor tests" }
Write-Output "exit $code"
