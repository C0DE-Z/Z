# Samples memory of bench_export.exe (and its FFmpeg child) plus total CPU
# load every few seconds until the process exits. Usage:
#   powershell -File tests/bench/monitor_process.ps1 <out.csv> [intervalSeconds]
param(
    [Parameter(Mandatory = $true)][string]$OutCsv,
    [int]$IntervalSeconds = 3
)
$ci = [Globalization.CultureInfo]::InvariantCulture
"t_s,bench_ws_mb,bench_private_mb,bench_threads,ffmpeg_ws_mb,cpu_total_pct" | Set-Content $OutCsv
$deadline = (Get-Date).AddSeconds(60)
while (-not (Get-Process bench_export -ErrorAction SilentlyContinue)) {
    if ((Get-Date) -gt $deadline) { "bench_export never started"; exit 1 }
    Start-Sleep -Milliseconds 200
}
$t0 = Get-Date
while ($true) {
    $bench = Get-Process bench_export -ErrorAction SilentlyContinue
    if (-not $bench) { break }
    $ffmpeg = (Get-Process ffmpeg -ErrorAction SilentlyContinue | Measure-Object WorkingSet64 -Sum).Sum
    $cpu = (Get-Counter '\Processor(_Total)\% Processor Time').CounterSamples.CookedValue
    $t = ((Get-Date) - $t0).TotalSeconds
    [string]::Format($ci, "{0:F1},{1:F1},{2:F1},{3},{4:F1},{5:F1}", $t, $bench.WorkingSet64 / 1MB,
        $bench.PrivateMemorySize64 / 1MB, $bench.Threads.Count, $ffmpeg / 1MB, $cpu) | Add-Content $OutCsv
    Start-Sleep -Seconds $IntervalSeconds
}
"done"
