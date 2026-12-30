param([string]$Executable = '')

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Executable) { $Executable = Join-Path $root 'build\HeimdallReflex.exe' }
$directory = Split-Path -Parent $Executable
$logPath = Join-Path $directory 'HeimdallReflex.log'
Remove-Item $logPath -Force -ErrorAction SilentlyContinue

Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class Win32Smoke {
    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern IntPtr FindWindowW(string cls, string title);
    [DllImport("user32.dll")]
    public static extern bool PostMessageW(IntPtr hwnd, uint msg, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr hwnd);
}
'@

$process = Start-Process -FilePath $Executable -WorkingDirectory $directory -PassThru
try {
    $window = [IntPtr]::Zero
    for ($i = 0; $i -lt 40 -and $window -eq [IntPtr]::Zero; $i++) {
        if ($process.HasExited) { throw "HeimdallReflex exited early with code $($process.ExitCode)" }
        $window = [Win32Smoke]::FindWindowW('HeimdallReflex_TrayHost', 'HeimdallReflex')
        Start-Sleep -Milliseconds 100
    }
    if ($window -eq [IntPtr]::Zero) { throw 'Tray host window was not created' }
    # WM_APP + 2 triggers flyout show(), exercising Win10 RGN and D2D painting.
    [void][Win32Smoke]::PostMessageW($window, 0x8002, [IntPtr]::Zero, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 500
    if ($process.HasExited) { throw "HeimdallReflex crashed during flyout show: $($process.ExitCode)" }
    if (-not [Win32Smoke]::IsWindowVisible($window)) { throw 'Flyout window was not shown' }
    [void][Win32Smoke]::PostMessageW($window, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero)
    if (-not $process.WaitForExit(5000)) { throw 'WM_CLOSE did not terminate HeimdallReflex within 5s' }
    if ($process.ExitCode -ne 0) { throw "Expected exit code 0, got $($process.ExitCode)" }
    if (Test-Path $logPath) { throw "Unexpected crash log: $(Get-Content $logPath -Raw)" }
    Write-Host 'PASS tray cold start, flyout show and WM_CLOSE exit code 0 without log'
} finally {
    if (-not $process.HasExited) {
        Stop-Process -Id $process.Id -Force
        $process.WaitForExit()
    }
}
