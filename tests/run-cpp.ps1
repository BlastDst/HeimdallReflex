param([string]$Zig = $env:HEIMDALL_ZIG)

$ErrorActionPreference = 'Stop'
if (-not $Zig) {
    $Zig = (Get-Command zig -ErrorAction SilentlyContinue).Source
}
if (-not $Zig) {
    throw 'Set HEIMDALL_ZIG to zig.exe or put Zig 0.13.0 on PATH.'
}

$root = Split-Path -Parent $PSScriptRoot
$output = Join-Path $root 'build\tests'
New-Item -ItemType Directory -Force -Path $output | Out-Null
if (-not $env:ZIG_GLOBAL_CACHE_DIR) { $env:ZIG_GLOBAL_CACHE_DIR = Join-Path $root 'build\zig-global-cache' }
if (-not $env:ZIG_LOCAL_CACHE_DIR) { $env:ZIG_LOCAL_CACHE_DIR = Join-Path $root 'build\zig-local-cache' }

function Invoke-UnitTest(
    [string]$Name,
    [string[]]$Sources,
    [string[]]$Libraries,
    [string[]]$TestArguments
) {
    $executable = Join-Path $output "$Name.exe"
    $arguments = @('c++', '-std=c++20', '-target', 'x86_64-windows-gnu', '-O2', '-UNDEBUG',
                   '-Wall', '-Wextra', '-Werror', '-o', $executable) + $Sources + $Libraries
    Write-Host "zig $($arguments -join ' ')"
    & $Zig @arguments
    if ($LASTEXITCODE -ne 0) { throw "Building $Name failed ($LASTEXITCODE)." }
    Write-Host "$Name.exe $($TestArguments -join ' ')"
    & $executable @TestArguments
    if ($LASTEXITCODE -ne 0) { throw "$Name failed ($LASTEXITCODE)." }
}

Push-Location $root
try {
    Invoke-UnitTest -Name memory_tests `
        -Sources @('src/core/version_guard.cpp', 'src/core/patch_transaction.cpp', 'tests/cpp/memory_tests.cpp')
    Invoke-UnitTest -Name patch_engine_tests `
        -Sources @('src/core/patch_engine.cpp', 'src/core/version_guard.cpp', 'src/core/patch_transaction.cpp', 'tests/cpp/patch_engine_tests.cpp')
    Invoke-UnitTest -Name recovery_tests `
        -Sources @('src/core/process_memory.cpp', 'src/core/process_freeze.cpp', 'src/core/recovery_journal.cpp', 'src/core/patch_transaction.cpp', 'tests/cpp/recovery_tests.cpp') `
        -Libraries @('-municode') `
        -TestArguments @((Join-Path $output 'recovery-test.bin'))
    $controllerDirectory = Join-Path $output 'controller-test'
    New-Item -ItemType Directory -Force -Path $controllerDirectory | Out-Null
    Invoke-UnitTest -Name app_controller_tests `
        -Sources @('src/core/app_controller.cpp', 'src/core/patch_engine.cpp', 'src/core/version_guard.cpp',
                   'src/core/patch_transaction.cpp', 'src/core/recovery_journal.cpp', 'src/core/config_store.cpp',
                   'tests/cpp/app_controller_tests.cpp') `
        -TestArguments @($controllerDirectory)
    Invoke-UnitTest -Name config_store_tests `
        -Sources @('src/core/config_store.cpp', 'tests/cpp/config_store_tests.cpp') `
        -TestArguments @((Join-Path $output 'config-test.ini'))
    Invoke-UnitTest -Name tray_icons_tests `
        -Sources @('src/ui/tray_icons.cpp', 'tests/cpp/tray_icons_tests.cpp') `
        -Libraries @('-ld2d1', '-lgdi32', '-luser32')
    Invoke-UnitTest -Name flyout_panel_tests `
        -Sources @('src/ui/flyout_panel.cpp', 'src/ui/tray_icons.cpp', 'tests/cpp/flyout_panel_tests.cpp') `
        -Libraries @('-ld2d1', '-ldwrite', '-lgdi32', '-luser32')
} finally {
    Pop-Location
}
