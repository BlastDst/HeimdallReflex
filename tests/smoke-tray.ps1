param([string]$Executable = '')

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Executable) { $Executable = Join-Path $root 'build\HeimdallReflex.exe' }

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
    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")]
    static extern IntPtr SetWinEventHook(uint first, uint last, IntPtr module, WinEvent callback,
        uint process, uint thread, uint flags);
    [DllImport("user32.dll")]
    static extern bool UnhookWinEvent(IntPtr hook);
    delegate void WinEvent(IntPtr hook, uint evt, IntPtr hwnd, int obj, int child, uint thread, uint time);
    [StructLayout(LayoutKind.Sequential)]
    struct Msg { public IntPtr hwnd; public uint msg; public UIntPtr wParam; public IntPtr lParam;
        public uint time; public int x, y; public uint extra; }
    [DllImport("user32.dll")]
    static extern bool PeekMessageW(out Msg msg, IntPtr hwnd, uint first, uint last, uint remove);
    [DllImport("user32.dll")]
    static extern bool TranslateMessage(ref Msg msg);
    [DllImport("user32.dll")]
    static extern IntPtr DispatchMessageW(ref Msg msg);
    static IntPtr menuHook;
    static WinEvent callback = (hook, evt, hwnd, obj, child, thread, time) => { MenuCount++; };
    public static int MenuCount;
    public static void BeginMenus(uint pid) {
        menuHook = SetWinEventHook(0x0006, 0x0006, IntPtr.Zero, callback, pid, 0, 0);
        if (menuHook == IntPtr.Zero) throw new System.ComponentModel.Win32Exception();
    }
    public static void EndMenus() { UnhookWinEvent(menuHook); }
    public static void Pump(int ms) {
        var until = Environment.TickCount + ms;
        do {
            Msg msg;
            while (PeekMessageW(out msg, IntPtr.Zero, 0, 0, 1)) {
                TranslateMessage(ref msg); DispatchMessageW(ref msg);
            }
            System.Threading.Thread.Sleep(5);
        } while (unchecked(Environment.TickCount - until) < 0);
    }
    [StructLayout(LayoutKind.Sequential)]
    public struct Rect { public int left, top, right, bottom; }
    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr hwnd, out Rect rect);
    [StructLayout(LayoutKind.Sequential)]
    struct MonitorInfo { public int size; public Rect monitor, work; public uint flags; }
    [DllImport("user32.dll")]
    static extern IntPtr MonitorFromWindow(IntPtr hwnd, uint flags);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern bool GetMonitorInfoW(IntPtr monitor, ref MonitorInfo info);
    public static Rect WorkArea(IntPtr hwnd) {
        var info = new MonitorInfo { size = Marshal.SizeOf(typeof(MonitorInfo)) };
        if (!GetMonitorInfoW(MonitorFromWindow(hwnd, 2), ref info))
            throw new System.ComponentModel.Win32Exception();
        return info.work;
    }
    [DllImport("user32.dll")]
    static extern IntPtr SendMessageTimeoutW(IntPtr hwnd, uint msg, IntPtr wParam, ref Rect rect,
        uint flags, uint timeout, out IntPtr result);
    public static void ChangeDpi(IntPtr hwnd, int dpi) {
        var rect = new Rect { left = 100000, top = 100000, right = 100001, bottom = 100001 };
        IntPtr result;
        if (SendMessageTimeoutW(hwnd, 0x02E0, (IntPtr)(dpi | (dpi << 16)), ref rect,
            2, 2000, out result) == IntPtr.Zero) throw new System.ComponentModel.Win32Exception();
    }
}
'@

if ([Win32Smoke]::FindWindowW('HeimdallReflex_TrayHost', 'HeimdallReflex') -ne [IntPtr]::Zero) {
    throw 'An existing HeimdallReflex instance is running; smoke test left it untouched'
}
$directory = Join-Path $root ("build\tests\tray-smoke-" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $directory | Out-Null
$testExe = Join-Path $directory 'HeimdallReflex.exe'
Copy-Item -LiteralPath $Executable -Destination $testExe
$logPath = Join-Path $directory 'HeimdallReflex.log'
$process = Start-Process -FilePath $testExe -WorkingDirectory $directory -WindowStyle Hidden -PassThru
$passed = $false
try {
    $window = [IntPtr]::Zero
    for ($i = 0; $i -lt 40 -and $window -eq [IntPtr]::Zero; $i++) {
        if ($process.HasExited) { throw "HeimdallReflex exited early with code $($process.ExitCode)" }
        $window = [Win32Smoke]::FindWindowW('HeimdallReflex_TrayHost', 'HeimdallReflex')
        Start-Sleep -Milliseconds 100
    }
    if ($window -eq [IntPtr]::Zero) { throw 'Tray host window was not created' }
    $ownerPid = [uint32]0
    [void][Win32Smoke]::GetWindowThreadProcessId($window, [ref]$ownerPid)
    if ($ownerPid -ne $process.Id) { throw 'Tray window belongs to another process; no messages sent' }
    # WM_APP + 2 triggers flyout show(), exercising Win10 RGN and D2D painting.
    [void][Win32Smoke]::PostMessageW($window, 0x8002, [IntPtr]::Zero, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 500
    if ($process.HasExited) { throw "HeimdallReflex crashed during flyout show: $($process.ExitCode)" }
    if (-not [Win32Smoke]::IsWindowVisible($window)) { throw 'Flyout window was not shown' }
    if (Test-Path $logPath) { throw "Tray initialization failed: $(Get-Content $logPath -Raw)" }
    foreach ($dpi in @(96, 120, 144, 192)) {
        [Win32Smoke]::ChangeDpi($window, $dpi)
        $rect = New-Object Win32Smoke+Rect
        if (-not [Win32Smoke]::GetWindowRect($window, [ref]$rect)) { throw 'GetWindowRect failed' }
        if (($rect.right - $rect.left) -ne (312 * $dpi / 96) -or
            ($rect.bottom - $rect.top) -ne (376 * $dpi / 96)) { throw "Wrong flyout dimensions at $dpi DPI" }
        $work = [Win32Smoke]::WorkArea($window)
        $margin = [int][Math]::Round(10 * $dpi / 96, [MidpointRounding]::AwayFromZero)
        $width = $rect.right - $rect.left
        $height = $rect.bottom - $rect.top
        if ($rect.left -lt $work.left -or $rect.top -lt $work.top -or
            (($work.right - $work.left) -ge $width -and $rect.right -gt $work.right) -or
            (($work.bottom - $work.top) -ge $height -and $rect.bottom -gt $work.bottom)) {
            throw "Flyout was not clamped to work area at $dpi DPI"
        }
        if (($work.right - $work.left) -ge $width + 2 * $margin -and
            ($rect.left -lt $work.left + $margin -or $rect.right -gt $work.right - $margin)) {
            throw "Wrong horizontal margin at $dpi DPI"
        }
        if (($work.bottom - $work.top) -ge $height + 2 * $margin -and
            ($rect.top -lt $work.top + $margin -or $rect.bottom -gt $work.bottom - $margin)) {
            throw "Wrong vertical margin at $dpi DPI"
        }
    }
    Write-Host 'PASS WM_DPICHANGED dimensions and off-screen suggestion clamping at 96/120/144/192 DPI'
    [Win32Smoke]::BeginMenus($process.Id)
    try {
        foreach ($events in @(@(0x0205, 0x007B), @(0x007B, 0x0205), @(0x0205), @(0x007B))) {
            [Win32Smoke]::Pump(100)
            [Win32Smoke]::MenuCount = 0
            foreach ($event in $events) {
                [void][Win32Smoke]::PostMessageW($window, 0x8001, [IntPtr]::Zero, [IntPtr]$event)
            }
            [Win32Smoke]::Pump(200)
            if ([Win32Smoke]::MenuCount -ne 1) { throw "Expected one popup for $events, got $([Win32Smoke]::MenuCount)" }
            [void][Win32Smoke]::PostMessageW($window, 0x001F, [IntPtr]::Zero, [IntPtr]::Zero)
            [Win32Smoke]::Pump(200)
            if ([Win32Smoke]::MenuCount -ne 1) { throw "Duplicate popup after dismissal for $events" }
        }
    } finally { [Win32Smoke]::EndMenus() }
    Write-Host 'PASS right-click callback pairs and isolated WM_RBUTTONUP/WM_CONTEXTMENU open once'
    [void][Win32Smoke]::PostMessageW($window, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero)
    if (-not $process.WaitForExit(5000)) { throw 'WM_CLOSE did not terminate HeimdallReflex within 5s' }
    if ($process.ExitCode -ne 0) { throw "Expected exit code 0, got $($process.ExitCode)" }
    if (Test-Path $logPath) { throw "Unexpected crash log: $(Get-Content $logPath -Raw)" }
    Write-Host 'PASS tray cold start, flyout show and WM_CLOSE exit code 0 without log'
    $passed = $true
} finally {
    if (-not $process.HasExited) {
        Stop-Process -Id $process.Id -Force
        $process.WaitForExit()
    }
    if ($passed) {
        $resolvedDirectory = (Resolve-Path -LiteralPath $directory).Path
        $testsRoot = (Resolve-Path -LiteralPath (Join-Path $root 'build\tests')).Path.TrimEnd('\') + '\'
        if (-not $resolvedDirectory.StartsWith($testsRoot, [StringComparison]::OrdinalIgnoreCase)) {
            throw 'Refusing to remove a smoke directory outside build\tests'
        }
        Remove-Item -LiteralPath $resolvedDirectory -Recurse -Force
    }
}
