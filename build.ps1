param(
    [string]$Zig = $env:HEIMDALL_ZIG,
    [switch]$Test,
    [string]$GameExe,
    [string]$HeroDcb,
    [string]$Output = 'build/HeimdallReflex.exe'
)
$ErrorActionPreference = 'Stop'
if (-not $Zig) { $Zig = (Get-Command zig -ErrorAction SilentlyContinue).Source }
if (-not $Zig) { throw 'Set HEIMDALL_ZIG to Zig 0.13.0 or pass -Zig.' }
$root = $PSScriptRoot
New-Item -ItemType Directory -Force -Path (Join-Path $root 'build') | Out-Null
if (-not $env:ZIG_GLOBAL_CACHE_DIR) { $env:ZIG_GLOBAL_CACHE_DIR = Join-Path $root 'build\zig-global-cache' }
if (-not $env:ZIG_LOCAL_CACHE_DIR) { $env:ZIG_LOCAL_CACHE_DIR = Join-Path $root 'build\zig-local-cache' }
Push-Location $root
try {
    $sources = @(Get-ChildItem -Path src/core/*.cpp,src/ui/*.cpp | ForEach-Object { $_.FullName })
    $arguments = @('c++', '-std=c++20', '-target', 'x86_64-windows-gnu', '-O2', '-s',
        '-Wall', '-Wextra', '-Werror', '-DUNICODE', '-D_UNICODE', '-DWINVER=0x0a00',
        '-municode', '-Wl,/subsystem:windows', '-static', '-o', $Output,
        'src/main.cpp') + $sources + @('-luser32', '-lgdi32', '-lshell32', '-ldwmapi', '-ld2d1', '-ldwrite', '-lole32')
    & $Zig @arguments
    if ($LASTEXITCODE -ne 0) { throw "Build failed ($LASTEXITCODE)." }
    Get-Item -LiteralPath $Output | Select-Object FullName,Length
    if ($Test) {
        & ./tests/run-cpp.ps1 -Zig $Zig
        if (-not $GameExe -or -not $HeroDcb) { throw '-Test requires -GameExe and -HeroDcb for native offline verification.' }
        & ./tests/run-offline.ps1 -GameExe $GameExe -HeroDcb $HeroDcb
    }
} finally { Pop-Location }
