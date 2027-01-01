param(
    [Parameter(Mandatory)][string]$Version,
    [string]$Zig = $env:HEIMDALL_ZIG,
    [string]$OutDir = 'build/release'
)

$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrWhiteSpace($Version)) {
    throw 'Version must not be empty (e.g. v1.0.0).'
}

$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
    $resolvedOutDir = if ([System.IO.Path]::IsPathRooted($OutDir)) { $OutDir } else { Join-Path $root $OutDir }
    $packageName = "HeimdallReflex-$Version-win-x64"
    $stageRoot = Join-Path $resolvedOutDir 'staging'
    $compileDir = Join-Path $stageRoot 'bin'
    $stageDir = Join-Path $stageRoot $packageName
    $zipPath = Join-Path $resolvedOutDir "$packageName.zip"
    $releaseChecksumsPath = Join-Path $resolvedOutDir 'SHA256SUMS.txt'

    if (Test-Path -LiteralPath $stageRoot) {
        Remove-Item -LiteralPath $stageRoot -Recurse -Force
    }
    New-Item -ItemType Directory -Force -Path $compileDir, $stageDir | Out-Null

    $compiledExe = Join-Path $compileDir 'HeimdallReflex.exe'
    & (Join-Path $root 'build.ps1') -Zig $Zig -Output $compiledExe
    if ($LASTEXITCODE -ne 0) {
        throw "Build failed ($LASTEXITCODE)."
    }

    $exePath = Join-Path $stageDir 'HeimdallReflex.exe'
    Copy-Item -LiteralPath $compiledExe -Destination $exePath -Force

    foreach ($doc in @('README.md', 'LICENSE')) {
        $src = Join-Path $root $doc
        if (-not (Test-Path -LiteralPath $src)) {
            throw "Missing required release file: $doc"
        }
        Copy-Item -LiteralPath $src -Destination (Join-Path $stageDir $doc) -Force
    }

    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    $innerEntries = foreach ($name in @('HeimdallReflex.exe', 'README.md', 'LICENSE')) {
        $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $stageDir $name)).Hash.ToLowerInvariant()
        "$hash  $name"
    }
    [System.IO.File]::WriteAllText(
        (Join-Path $stageDir 'SHA256SUMS.txt'),
        (($innerEntries -join "`n") + "`n"),
        $utf8NoBom
    )

    if (Test-Path -LiteralPath $zipPath) {
        Remove-Item -LiteralPath $zipPath -Force
    }
    Compress-Archive -LiteralPath $stageDir -DestinationPath $zipPath -CompressionLevel Optimal -Force

    $zipHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $zipPath).Hash.ToLowerInvariant()
    $exeHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $exePath).Hash.ToLowerInvariant()
    $outerEntries = @(
        "$zipHash  $packageName.zip"
        "$exeHash  $packageName/HeimdallReflex.exe"
    )
    [System.IO.File]::WriteAllText(
        $releaseChecksumsPath,
        (($outerEntries -join "`n") + "`n"),
        $utf8NoBom
    )

    Remove-Item -LiteralPath $stageRoot -Recurse -Force

    Write-Output "Packaged: $zipPath"
    Write-Output "Checksums: $releaseChecksumsPath"
    Get-Item -LiteralPath $zipPath, $releaseChecksumsPath | Select-Object FullName, Length
} finally {
    Pop-Location
}
