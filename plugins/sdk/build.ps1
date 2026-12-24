# build a Z plugin: .\build.ps1 my_effect.cpp [my_effect.wasm]
# needs clang with the wasm32 target and wasm-ld (lld), e.g. from llvm.org or MSYS2
param(
    [Parameter(Mandatory = $true)][string]$Source,
    [string]$Output = [System.IO.Path]::ChangeExtension($Source, '.wasm'),
    [string]$Compiler = $(if ($env:CXX) { $env:CXX } else { 'clang++' })
)
$ErrorActionPreference = 'Stop'

& $Compiler --target=wasm32 -O2 -std=c++20 -nostdlib -ffreestanding `
    -fno-exceptions -fno-rtti -fno-threadsafe-statics -mbulk-memory `
    '-Wl,--no-entry' '-Wl,--strip-all' '-Wl,-z,stack-size=1048576' `
    -I $PSScriptRoot $Source -o $Output
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Write-Host "built $Output"
