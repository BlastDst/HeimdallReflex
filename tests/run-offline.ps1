param(
    [Parameter(Mandatory)][string]$GameExe,
    [Parameter(Mandatory)][string]$HeroDcb,
    [string]$Python = 'python'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
    & $Python tools/inspect_baseline.py --exe $GameExe --dcb $HeroDcb
    if ($LASTEXITCODE -ne 0) { throw 'Baseline inspection failed.' }
    & $Python tests/offline_emu/test_assets.py --exe $GameExe --dcb $HeroDcb -v
    if ($LASTEXITCODE -ne 0) { throw 'Asset schema checks failed.' }
    & $Python tests/offline_emu/probe_block.py --exe $GameExe -v
    if ($LASTEXITCODE -ne 0) { throw 'Block registration feasibility checks failed.' }
    & $Python tests/offline_emu/test_parry.py --exe $GameExe --dcb $HeroDcb -v
    if ($LASTEXITCODE -ne 0) { throw 'Native parry acceptance checks failed.' }
} finally {
    Pop-Location
}
