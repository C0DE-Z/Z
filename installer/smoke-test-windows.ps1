param(
    [Parameter(Mandatory = $true)]
    [string]$PackageDirectory
)

$ErrorActionPreference = 'Stop'
$package = (Resolve-Path $PackageDirectory).Path
$scratch = Join-Path ([IO.Path]::GetTempPath()) ("z-smoke-" + [guid]::NewGuid().ToString())
New-Item -ItemType Directory -Path $scratch | Out-Null

try {
    $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
    $env:APPDATA = $scratch
    $env:LOCALAPPDATA = $scratch
    Remove-Item Env:QT_PLUGIN_PATH, Env:QT_QPA_PLATFORM, Env:QT_QPA_PLATFORM_PLUGIN_PATH -ErrorAction SilentlyContinue

    foreach ($check in @(
        @{ Exe = 'ffmpeg.exe'; Args = '-version'; Timeout = 30 },
        @{ Exe = 'z.exe'; Args = '--package-smoke-test'; Timeout = 45 }
    )) {
        $exe = Join-Path $package $check.Exe
        $process = New-Object System.Diagnostics.Process
        $process.StartInfo.FileName = $exe
        $process.StartInfo.Arguments = $check.Args
        $process.StartInfo.WorkingDirectory = $scratch
        $process.StartInfo.UseShellExecute = $false
        $process.StartInfo.RedirectStandardError = $true
        $process.StartInfo.RedirectStandardOutput = $true
        [void]$process.Start()
        $stderr = $process.StandardError.ReadToEndAsync()
        $stdout = $process.StandardOutput.ReadToEndAsync()
        if (-not $process.WaitForExit($check.Timeout * 1000)) {
            Stop-Process -Id $process.Id -Force
            $process.WaitForExit()
            throw "$($check.Exe) timed out."
        }
        if ($process.ExitCode -ne 0) {
            $details = $stderr.Result
            throw "$($check.Exe) failed with exit code $($process.ExitCode): $details"
        }
        Write-Host "$($check.Exe) passed the clean-environment smoke test."
    }
    Write-Host "The package smoke test initializes the editor without showing it; it does not test OpenGL rendering."
}
finally {
    Remove-Item -LiteralPath $scratch -Recurse -Force
}
