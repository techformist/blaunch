[CmdletBinding()]
param(
    [string]$ExePath,
    [string]$CaptureDirectory,
    [ValidateRange(1, 500)]
    [int]$Cycles = 5,
    [ValidateRange(500, 60000)]
    [int]$TimeoutMs = 5000
)

$ErrorActionPreference = 'Stop'
$isWindowsVar = Get-Variable -Name IsWindows -ErrorAction SilentlyContinue
$onWindows = if ($null -ne $isWindowsVar) { [bool]$isWindowsVar.Value } else { $env:OS -eq 'Windows_NT' }
if (-not $onWindows -or -not [Environment]::UserInteractive) {
    throw 'Run on an interactive Windows desktop.'
}

$repoRoot = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($ExePath)) {
    $ExePath = Join-Path $repoRoot 'build\BLaunch.exe'
}
if (-not (Test-Path -LiteralPath $ExePath -PathType Leaf)) {
    throw "BLaunch executable not found: $ExePath"
}
$ExePath = (Resolve-Path -LiteralPath $ExePath).Path
$processName = [IO.Path]::GetFileNameWithoutExtension($ExePath)

# Pure ASCII constants to avoid encoding drift under Windows PowerShell 5.1.
$UiWindowClass = 'BloodUiWindowClass'
$TrayWindowClass = 'BLaunch.TrayHost'
$PaletteTitle = 'BLaunch'
$SettingsTitle = 'BLaunch ' + [char]0x2014 + ' Library & Settings'
$WM_CLOSE = 0x0010

Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;

public static class BLaunchDesktopTest {
    public sealed class WindowInfo {
        public IntPtr Handle { get; set; }
        public uint ProcessId { get; set; }
        public string ClassName { get; set; }
        public string Title { get; set; }
        public bool Visible { get; set; }
        public int Left { get; set; }
        public int Top { get; set; }
        public int Width { get; set; }
        public int Height { get; set; }
        public bool IsMessageOnly { get; set; }
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct Rect { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)]
    private struct Point { public int X, Y; }
    [StructLayout(LayoutKind.Sequential)]
    private struct TrayIcon { public uint Size; public IntPtr Window; public uint Id; public Guid Guid; }

    private delegate bool EnumWindowsProc(IntPtr hwnd, IntPtr lParam);

    private static readonly IntPtr HWND_MESSAGE = new IntPtr(-3);

    [DllImport("user32.dll")]
    private static extern bool EnumWindows(EnumWindowsProc callback, IntPtr lParam);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr FindWindowEx(IntPtr parent, IntPtr childAfter, string cls, string title);
    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetClassName(IntPtr window, StringBuilder text, int maxCount);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetWindowText(IntPtr window, StringBuilder text, int maxCount);
    [DllImport("user32.dll")]
    public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")]
    public static extern bool SetForegroundWindow(IntPtr window);
    [DllImport("user32.dll")]
    public static extern bool IsWindow(IntPtr window);
    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr window, out Rect rect);
    [DllImport("user32.dll", EntryPoint = "PostMessageW")]
    public static extern bool Post(IntPtr window, uint msg, IntPtr wp, IntPtr lp);
    [DllImport("user32.dll")]
    private static extern bool GetCursorPos(out Point point);
    [DllImport("user32.dll")]
    private static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")]
    private static extern IntPtr WindowFromPoint(Point point);
    [DllImport("user32.dll")]
    private static extern IntPtr GetAncestor(IntPtr window, uint flags);
    [DllImport("user32.dll")]
    private static extern void mouse_event(uint flags, uint x, uint y, uint data, UIntPtr extra);
    [DllImport("shell32.dll")]
    private static extern int Shell_NotifyIconGetRect(ref TrayIcon icon, out Rect bounds);
    [DllImport("user32.dll")]
    private static extern void keybd_event(byte key, byte scan, uint flags, UIntPtr extra);

    public static string ReadClassName(IntPtr window) {
        if (window == IntPtr.Zero) return string.Empty;
        var buf = new StringBuilder(256);
        int len = GetClassName(window, buf, buf.Capacity);
        return len > 0 ? buf.ToString() : string.Empty;
    }

    public static string ReadWindowTitle(IntPtr window) {
        if (window == IntPtr.Zero) return string.Empty;
        var buf = new StringBuilder(512);
        int len = GetWindowText(window, buf, buf.Capacity);
        return len > 0 ? buf.ToString() : string.Empty;
    }

    private static WindowInfo InspectWindow(IntPtr hwnd, uint pid, bool isMessageOnly) {
        Rect r;
        int left = 0, top = 0, width = 0, height = 0;
        if (GetWindowRect(hwnd, out r)) {
            left = r.Left;
            top = r.Top;
            width = r.Right - r.Left;
            height = r.Bottom - r.Top;
        }
        return new WindowInfo {
            Handle = hwnd,
            ProcessId = pid,
            ClassName = ReadClassName(hwnd),
            Title = ReadWindowTitle(hwnd),
            Visible = IsWindowVisible(hwnd),
            Left = left,
            Top = top,
            Width = width,
            Height = height,
            IsMessageOnly = isMessageOnly
        };
    }

    public static WindowInfo[] GetProcessWindows(int processId, bool includeMessageOnly) {
        uint targetPid = (uint)processId;
        var results = new List<WindowInfo>();
        var seen = new HashSet<IntPtr>();

        EnumWindows(delegate (IntPtr hwnd, IntPtr lParam) {
            uint pid;
            GetWindowThreadProcessId(hwnd, out pid);
            if (pid == targetPid && seen.Add(hwnd)) {
                results.Add(InspectWindow(hwnd, pid, false));
            }
            return true;
        }, IntPtr.Zero);

        if (includeMessageOnly) {
            IntPtr child = IntPtr.Zero;
            while (true) {
                child = FindWindowEx(HWND_MESSAGE, child, null, null);
                if (child == IntPtr.Zero) break;
                uint pid;
                GetWindowThreadProcessId(child, out pid);
                if (pid == targetPid && seen.Add(child)) {
                    results.Add(InspectWindow(child, pid, true));
                }
            }
        }

        return results.ToArray();
    }

    public static void Press(params byte[] keys) {
        foreach (byte key in keys) keybd_event(key, 0, 0, UIntPtr.Zero);
        for (int i = keys.Length - 1; i >= 0; --i) {
            keybd_event(keys[i], 0, 2, UIntPtr.Zero);
        }
    }

    public static bool TrayIsRegistered(IntPtr window) {
        if (window == IntPtr.Zero) return false;
        var icon = new TrayIcon {
            Size = (uint)Marshal.SizeOf(typeof(TrayIcon)),
            Window = window,
            Id = 1
        };
        Rect bounds;
        return Shell_NotifyIconGetRect(ref icon, out bounds) == 0;
    }

    public static bool ClickOwnField(IntPtr window, int x, int y) {
        IntPtr hit = WindowFromPoint(new Point { X = x, Y = y });
        Point previous;
        if (GetAncestor(hit, 2) != window || !GetCursorPos(out previous)) return false;
        if (!SetCursorPos(x, y)) return false;
        try {
            System.Threading.Thread.Sleep(30);
            if (GetAncestor(WindowFromPoint(new Point { X = x, Y = y }), 2) != window) return false;
            mouse_event(2, 0, 0, 0, UIntPtr.Zero);
            mouse_event(4, 0, 0, 0, UIntPtr.Zero);
            System.Threading.Thread.Sleep(30);
            return true;
        } finally {
            SetCursorPos(previous.X, previous.Y);
        }
    }
}
'@

function Wait-Until {
    param(
        [Parameter(Mandatory = $true)][scriptblock]$Condition,
        [Parameter(Mandatory = $true)][string]$Failure,
        [int]$Timeout = $TimeoutMs,
        [int]$PollMs = 15
    )
    $clock = [Diagnostics.Stopwatch]::StartNew()
    do {
        [Windows.Forms.Application]::DoEvents()
        if (& $Condition) { return }
        Start-Sleep -Milliseconds $PollMs
    } while ($clock.ElapsedMilliseconds -lt $Timeout)
    throw $Failure
}

function Format-WindowSummary {
    param($Window)
    if ($null -eq $Window) { return '<none>' }
    $kind = if ($Window.IsMessageOnly) { 'msg-only' } else { 'top-level' }
    return "hwnd=0x$($Window.Handle.ToString('X')) class='$($Window.ClassName)' title='$($Window.Title)' visible=$($Window.Visible) size=$($Window.Width)x$($Window.Height) $kind"
}

function Describe-Foreground {
    $fg = [BLaunchDesktopTest]::GetForegroundWindow()
    if ($fg -eq [IntPtr]::Zero) { return '<none>' }
    $cls = [BLaunchDesktopTest]::ReadClassName($fg)
    $title = [BLaunchDesktopTest]::ReadWindowTitle($fg)
    return "hwnd=0x$($fg.ToString('X')) class='$cls' title='$title'"
}

function Get-BLaunchWindows {
    param(
        [Parameter(Mandatory = $true)][int]$ProcessId,
        [switch]$IncludeMessageOnly
    )
    return @([BLaunchDesktopTest]::GetProcessWindows($ProcessId, [bool]$IncludeMessageOnly))
}

function Get-BLaunchTrayWindow {
    param([Parameter(Mandatory = $true)][int]$ProcessId)
    $windows = Get-BLaunchWindows -ProcessId $ProcessId -IncludeMessageOnly
    $match = $windows | Where-Object { $_.ClassName -eq $TrayWindowClass } | Select-Object -First 1
    return $match
}

function Test-IsSettingsWindow {
    param($Window, [IntPtr]$ExcludeHandle = [IntPtr]::Zero)
    if ($null -eq $Window -or $Window.IsMessageOnly) { return $false }
    if ($Window.ClassName -eq $TrayWindowClass) { return $false }
    if ($ExcludeHandle -ne [IntPtr]::Zero -and $Window.Handle -eq $ExcludeHandle) { return $false }
    if ($Window.Title -eq $SettingsTitle) { return $true }
    if ($Window.Title -match 'Library|Settings') { return $true }
    return $false
}

function Get-BLaunchPaletteWindow {
    param(
        [Parameter(Mandatory = $true)][int]$ProcessId,
        [switch]$VisibleOnly
    )
    $windows = Get-BLaunchWindows -ProcessId $ProcessId
    $candidates = @($windows | Where-Object {
        -not $_.IsMessageOnly -and
        $_.ClassName -ne $TrayWindowClass -and
        (-not $VisibleOnly -or $_.Visible) -and
        -not (Test-IsSettingsWindow -Window $_)
    })

    # Prefer pkg/ui window class + exact title, then class match, then fallback visible top-level window.
    $exact = $candidates | Where-Object { $_.ClassName -eq $UiWindowClass -and $_.Title -eq $PaletteTitle } | Select-Object -First 1
    if ($null -ne $exact) { return $exact }

    $byClass = $candidates | Where-Object { $_.ClassName -eq $UiWindowClass } | Select-Object -First 1
    if ($null -ne $byClass) { return $byClass }

    $byTitle = $candidates | Where-Object { $_.Title -eq $PaletteTitle -and $_.Visible } | Select-Object -First 1
    if ($null -ne $byTitle) { return $byTitle }

    return ($candidates | Where-Object { $_.Visible -and $_.Width -gt 0 -and $_.Height -gt 0 } | Select-Object -First 1)
}

function Get-BLaunchSettingsWindow {
    param(
        [Parameter(Mandatory = $true)][int]$ProcessId,
        [IntPtr]$PaletteHandle = [IntPtr]::Zero,
        [switch]$VisibleOnly
    )
    $windows = Get-BLaunchWindows -ProcessId $ProcessId
    $candidates = @($windows | Where-Object {
        (-not $VisibleOnly -or $_.Visible) -and
        (Test-IsSettingsWindow -Window $_ -ExcludeHandle $PaletteHandle)
    })

    $exact = $candidates | Where-Object { $_.ClassName -eq $UiWindowClass -and $_.Title -eq $SettingsTitle } | Select-Object -First 1
    if ($null -ne $exact) { return $exact }

    $byClass = $candidates | Where-Object { $_.ClassName -eq $UiWindowClass } | Select-Object -First 1
    if ($null -ne $byClass) { return $byClass }

    return ($candidates | Select-Object -First 1)
}

function Get-VisibleUiWindows {
    param([Parameter(Mandatory = $true)][int]$ProcessId)
    $windows = Get-BLaunchWindows -ProcessId $ProcessId
    return @($windows | Where-Object {
        -not $_.IsMessageOnly -and
        $_.ClassName -ne $TrayWindowClass -and
        $_.Visible -and
        $_.Width -gt 0 -and
        $_.Height -gt 0
    })
}

function Invoke-BLaunchCli {
    param([Parameter(Mandatory = $true)][string[]]$Arguments)
    $helper = Start-Process -FilePath $ExePath -ArgumentList $Arguments -PassThru
    if (-not $helper.WaitForExit($TimeoutMs)) {
        Stop-Process -Id $helper.Id -Force -ErrorAction SilentlyContinue
        throw "BLaunch CLI helper ($($Arguments -join ' ')) did not exit within $TimeoutMs ms."
    }
    if ($helper.ExitCode -ne 0) {
        throw "BLaunch CLI helper ($($Arguments -join ' ')) exited with code $($helper.ExitCode)."
    }
}

function Focus-Target {
    param($Form, $InputBox)
    $Form.Activate()
    [BLaunchDesktopTest]::SetForegroundWindow($Form.Handle) | Out-Null
    $InputBox.Focus() | Out-Null
    [Windows.Forms.Application]::DoEvents()
    $clicked = $false
    if ([BLaunchDesktopTest]::GetForegroundWindow() -ne $Form.Handle) {
        $point = $InputBox.PointToScreen([Drawing.Point]::new(10, 10))
        $clicked = [BLaunchDesktopTest]::ClickOwnField($Form.Handle, $point.X, $point.Y)
    }
    try {
        Wait-Until -Condition { [BLaunchDesktopTest]::GetForegroundWindow() -eq $Form.Handle } `
            -Failure 'The test text field could not take focus.'
    } catch {
        throw "The test text field could not take focus (own: 0x$($Form.Handle.ToString('X')), foreground: $(Describe-Foreground), clicked: $clicked)."
    }
}

function Save-WindowCapture {
    param(
        [Parameter(Mandatory = $true)]$Window,
        [Parameter(Mandatory = $true)][string]$FileName
    )
    if ([string]::IsNullOrWhiteSpace($CaptureDirectory)) { return }
    $rect = New-Object BLaunchDesktopTest+Rect
    if (-not [BLaunchDesktopTest]::GetWindowRect($Window.Handle, [ref]$rect)) {
        throw "Could not read window rect for capture: $(Format-WindowSummary $Window)"
    }
    $width = $rect.Right - $rect.Left
    $height = $rect.Bottom - $rect.Top
    if ($width -le 0 -or $height -le 0) {
        throw "Window has empty bounds for capture: $(Format-WindowSummary $Window)"
    }
    $image = New-Object Drawing.Bitmap($width, $height)
    try {
        $graphics = [Drawing.Graphics]::FromImage($image)
        try {
            $graphics.CopyFromScreen($rect.Left, $rect.Top, 0, 0, $image.Size)
        } finally {
            $graphics.Dispose()
        }
        $dest = Join-Path $CaptureDirectory $FileName
        $image.Save($dest, [Drawing.Imaging.ImageFormat]::Png)
        Write-Host "  Captured: $dest ($($width)x$($height))"
    } finally {
        $image.Dispose()
    }
}

function Get-LatencyStats {
    param([double[]]$Samples)
    if ($null -eq $Samples -or $Samples.Length -eq 0) {
        return $null
    }
    $sorted = @($Samples | Sort-Object)
    $n = $sorted.Length
    $mid = [int][Math]::Floor($n / 2)
    if (($n % 2) -eq 0) {
        $median = ($sorted[$mid - 1] + $sorted[$mid]) / 2.0
    } else {
        $median = $sorted[$mid]
    }
    $p95Idx = [int][Math]::Ceiling(0.95 * $n) - 1
    if ($p95Idx -lt 0) { $p95Idx = 0 }
    if ($p95Idx -ge $n) { $p95Idx = $n - 1 }
    return [pscustomobject]@{
        Count  = $n
        Min    = [Math]::Round($sorted[0], 1)
        Median = [Math]::Round($median, 1)
        P95    = [Math]::Round($sorted[$p95Idx], 1)
        Max    = [Math]::Round($sorted[$n - 1], 1)
    }
}

function Write-LatencyLine {
    param(
        [Parameter(Mandatory = $true)][string]$Label,
        [double[]]$Samples
    )
    $stats = Get-LatencyStats -Samples $Samples
    if ($null -eq $stats) {
        Write-Host ("  {0,-20} no samples" -f $Label)
        return
    }
    Write-Host ("  {0,-20} n={1}  min={2} ms  median={3} ms  p95={4} ms  max={5} ms" -f $Label, $stats.Count, $stats.Min, $stats.Median, $stats.P95, $stats.Max)
}

$existing = @(Get-Process -Name $processName -ErrorAction SilentlyContinue)
if ($existing.Count -gt 0) {
    $pids = ($existing | ForEach-Object { $_.Id }) -join ', '
    throw "Exit any running $processName instance (PID: $pids) from the tray before running the desktop test."
}

if (-not [string]::IsNullOrWhiteSpace($CaptureDirectory)) {
    New-Item -ItemType Directory -Path $CaptureDirectory -Force | Out-Null
}

$config = Join-Path ([IO.Path]::GetTempPath()) ('blaunch-smoke-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $config | Out-Null
$savedConfig = $env:BLAUNCH_CONFIG_DIR
$env:BLAUNCH_CONFIG_DIR = $config
$app = $null
$form = $null
$inputBox = $null
$paletteHandle = [IntPtr]::Zero
$fallbackClassSeen = $false

$openVisibleMs = New-Object 'System.Collections.Generic.List[double]'
$openFocusedMs = New-Object 'System.Collections.Generic.List[double]'
$closeHideMs = New-Object 'System.Collections.Generic.List[double]'
$restoreMs = New-Object 'System.Collections.Generic.List[double]'
$openNoFocusCount = 0
$restoreFailCount = 0
$settingsOpenMs = $null
$settingsFocused = $false

try {
    $utf8 = New-Object Text.UTF8Encoding($false)
    $unicode = 'caf' + [char]0x00E9 + ' ' + [char]::ConvertFromUtf32(0x1F680)
    $fixture = ";verify`tHello, $unicode!\nSecond line"
    [IO.File]::WriteAllText((Join-Path $config 'snippets.tsv'), $fixture, $utf8)

    Write-Host "BLaunch desktop smoke test"
    Write-Host "  Executable: $ExePath"
    Write-Host "  Config dir: $config"
    Write-Host "  Cycles:     $Cycles"

    # 1. Cold start into tray (hidden).
    $startClock = [Diagnostics.Stopwatch]::StartNew()
    $app = Start-Process -FilePath $ExePath -PassThru
    Wait-Until -Condition {
        if ($app.HasExited) { throw "BLaunch exited early with code $($app.ExitCode)." }
        $trayWnd = Get-BLaunchTrayWindow -ProcessId $app.Id
        return ($null -ne $trayWnd) -and
            (Test-Path (Join-Path $config 'shortcuts.ini')) -and
            (Test-Path (Join-Path $config 'settings.ini'))
    } -Failure 'BLaunch did not start and initialize its tray host/config.'

    $tray = Get-BLaunchTrayWindow -ProcessId $app.Id
    Wait-Until -Condition { [BLaunchDesktopTest]::TrayIsRegistered($tray.Handle) } `
        -Failure "Windows Shell did not register the BLaunch tray icon ($(Format-WindowSummary $tray))."
    $startupMs = $startClock.Elapsed.TotalMilliseconds

    Start-Sleep -Milliseconds 250
    $startupVisible = Get-VisibleUiWindows -ProcessId $app.Id
    if ($startupVisible.Count -gt 0) {
        $summary = ($startupVisible | ForEach-Object { Format-WindowSummary $_ }) -join '; '
        throw "BLaunch opened visible window(s) on initial tray startup: $summary"
    }
    Write-Host ("[PASS] Tray startup (PID={0}, {1:N1} ms, {2})" -f $app.Id, $startupMs, (Format-WindowSummary $tray))

    # Sacrificial foreground target for focus handoff & restoration checks.
    $form = New-Object Windows.Forms.Form
    $form.Text = 'BLaunch desktop smoke target'
    $form.TopMost = $true
    $form.StartPosition = 'CenterScreen'
    $form.Size = New-Object Drawing.Size(420, 180)
    $inputBox = New-Object Windows.Forms.TextBox
    $inputBox.Multiline = $true
    $inputBox.Dock = 'Fill'
    $form.Controls.Add($inputBox)
    $form.Show()

    # 2. Repeated CLI --open / Esc close cycles measuring visibility, focus, and restoration.
    for ($i = 1; $i -le $Cycles; $i++) {
        if ($app.HasExited) { throw "BLaunch exited unexpectedly before cycle $i (code $($app.ExitCode))." }

        # Ensure palette starts hidden.
        $preVisible = Get-BLaunchPaletteWindow -ProcessId $app.Id -VisibleOnly
        if ($null -ne $preVisible) {
            [BLaunchDesktopTest]::SetForegroundWindow($preVisible.Handle) | Out-Null
            [BLaunchDesktopTest]::Press(0x1B)
            Wait-Until -Condition { $null -eq (Get-BLaunchPaletteWindow -ProcessId $app.Id -VisibleOnly) } `
                -Failure "Cycle ${i}: could not dismiss pre-existing palette window."
        }

        Focus-Target -Form $form -InputBox $inputBox

        $openClock = [Diagnostics.Stopwatch]::StartNew()
        Invoke-BLaunchCli -Arguments @('--open')

        $visibleAt = $null
        $focusedAt = $null
        $pal = $null
        Wait-Until -Condition {
            if ($app.HasExited) { throw "BLaunch exited unexpectedly during --open in cycle $i." }
            $cand = Get-BLaunchPaletteWindow -ProcessId $app.Id -VisibleOnly
            if ($null -ne $cand -and $cand.Width -gt 0 -and $cand.Height -gt 0) {
                $visibleAt = $openClock.Elapsed.TotalMilliseconds
                $pal = $cand
                return $true
            }
            return $false
        } -Failure "Cycle ${i}: CLI --open did not show BLaunch palette owned by PID $($app.Id) (fg=$(Describe-Foreground))." -Timeout $TimeoutMs -PollMs 10

        $openVisibleMs.Add([double]$visibleAt)

        # Wait briefly (up to min(1000, TimeoutMs) ms) for foreground focus if not immediate.
        $focusWaitMs = [Math]::Min(1000, $TimeoutMs)
        $focusDeadline = $openClock.Elapsed.TotalMilliseconds + $focusWaitMs
        while ($openClock.Elapsed.TotalMilliseconds -lt $focusDeadline) {
            [Windows.Forms.Application]::DoEvents()
            if ([BLaunchDesktopTest]::GetForegroundWindow() -eq $pal.Handle) {
                $focusedAt = $openClock.Elapsed.TotalMilliseconds
                break
            }
            Start-Sleep -Milliseconds 10
        }
        if ($null -ne $focusedAt) {
            $openFocusedMs.Add([double]$focusedAt)
        } else {
            $openNoFocusCount++
            Write-Host "  [WARN] Cycle ${i}: palette became visible without foreground focus ($(Format-WindowSummary $pal), fg=$(Describe-Foreground))"
        }

        if ($pal.ClassName -ne $UiWindowClass -and -not $fallbackClassSeen) {
            $fallbackClassSeen = $true
            Write-Host "  [WARN] Palette matched via PID fallback rather than '$UiWindowClass': $(Format-WindowSummary $pal)"
        }
        $paletteHandle = $pal.Handle

        # Confirm single-instance handoff left exactly one BLaunch process running.
        $running = @(Get-Process -Name $processName -ErrorAction SilentlyContinue)
        if ($running.Count -ne 1 -or $running[0].Id -ne $app.Id) {
            $pids = ($running | ForEach-Object { $_.Id }) -join ', '
            throw "Cycle ${i}: expected single process PID $($app.Id), found PIDs: $pids"
        }

        # Dismiss palette with Esc (or WM_CLOSE if it never took focus) and check hide + restore.
        $closeClock = [Diagnostics.Stopwatch]::StartNew()
        $hadFocus = ([BLaunchDesktopTest]::GetForegroundWindow() -eq $pal.Handle)
        if ($hadFocus) {
            [BLaunchDesktopTest]::Press(0x1B)
        } else {
            [BLaunchDesktopTest]::Post($pal.Handle, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
        }

        $hiddenAt = $null
        $restoredAt = $null
        Wait-Until -Condition {
            $stillOpen = Get-BLaunchPaletteWindow -ProcessId $app.Id -VisibleOnly
            if ($null -eq $stillOpen) {
                $hiddenAt = $closeClock.Elapsed.TotalMilliseconds
                return $true
            }
            return $false
        } -Failure "Cycle ${i}: closing palette did not hide it ($(Format-WindowSummary $pal), hadFocus=$hadFocus, fg=$(Describe-Foreground))." -Timeout $TimeoutMs -PollMs 10

        $closeHideMs.Add([double]$hiddenAt)

        $restoreWaitMs = [Math]::Min(1000, $TimeoutMs)
        $restoreDeadline = $closeClock.Elapsed.TotalMilliseconds + $restoreWaitMs
        while ($closeClock.Elapsed.TotalMilliseconds -lt $restoreDeadline) {
            [Windows.Forms.Application]::DoEvents()
            if ([BLaunchDesktopTest]::GetForegroundWindow() -eq $form.Handle) {
                $restoredAt = $closeClock.Elapsed.TotalMilliseconds
                break
            }
            Start-Sleep -Milliseconds 10
        }
        if ($null -ne $restoredAt) {
            $restoreMs.Add([double]$restoredAt)
        } else {
            $restoreFailCount++
            Write-Host "  [WARN] Cycle ${i}: foreground did not restore to target 0x$($form.Handle.ToString('X')) (fg=$(Describe-Foreground))"
        }
    }

    Write-LatencyLine -Label 'Open -> Visible' -Samples $openVisibleMs.ToArray()
    Write-LatencyLine -Label 'Open -> Focused' -Samples $openFocusedMs.ToArray()
    Write-LatencyLine -Label 'Esc  -> Hidden'  -Samples $closeHideMs.ToArray()
    Write-LatencyLine -Label 'Esc  -> Restored' -Samples $restoreMs.ToArray()
    Write-Host "  Focus anomalies:     opened-without-focus=$openNoFocusCount  restore-failures=$restoreFailCount"
    if ($openNoFocusCount -gt 0 -or $restoreFailCount -gt 0) {
        throw "Focus handoff check failed across $Cycles cycles (opened-without-focus=$openNoFocusCount, restore-failures=$restoreFailCount)."
    }
    Write-Host "[PASS] Single-instance CLI --open / Esc cycles ($Cycles/$Cycles)"

    # Optional palette screenshot outside the measured loop.
    if (-not [string]::IsNullOrWhiteSpace($CaptureDirectory)) {
        Focus-Target -Form $form -InputBox $inputBox
        Invoke-BLaunchCli -Arguments @('--open')
        $capPal = $null
        Wait-Until -Condition {
            $cand = Get-BLaunchPaletteWindow -ProcessId $app.Id -VisibleOnly
            if ($null -ne $cand -and [BLaunchDesktopTest]::GetForegroundWindow() -eq $cand.Handle) {
                $capPal = $cand
                return $true
            }
            return $false
        } -Failure 'Could not open and focus palette for screenshot capture.'
        Start-Sleep -Milliseconds 150
        Save-WindowCapture -Window $capPal -FileName 'palette.png'
        [BLaunchDesktopTest]::Press(0x1B)
        Wait-Until -Condition { $null -eq (Get-BLaunchPaletteWindow -ProcessId $app.Id -VisibleOnly) } `
            -Failure 'Could not dismiss palette after screenshot capture.'
    }

    # 3. CLI --settings opens a distinct Settings window on the same PID; closing leaves tray alive.
    Focus-Target -Form $form -InputBox $inputBox
    $settingsClock = [Diagnostics.Stopwatch]::StartNew()
    Invoke-BLaunchCli -Arguments @('--settings')

    $settingsWnd = $null
    Wait-Until -Condition {
        if ($app.HasExited) { throw "BLaunch exited unexpectedly during --settings." }
        $cand = Get-BLaunchSettingsWindow -ProcessId $app.Id -PaletteHandle $paletteHandle -VisibleOnly
        if ($null -ne $cand -and $cand.Width -gt 0 -and $cand.Height -gt 0) {
            $settingsWnd = $cand
            return $true
        }
        return $false
    } -Failure "CLI --settings did not open a distinct visible Settings window owned by PID $($app.Id)."

    $settingsOpenMs = [Math]::Round($settingsClock.Elapsed.TotalMilliseconds, 1)
    if ($paletteHandle -ne [IntPtr]::Zero -and $settingsWnd.Handle -eq $paletteHandle) {
        throw "Settings window reused the palette HWND ($(Format-WindowSummary $settingsWnd))."
    }
    $settingsFocused = ([BLaunchDesktopTest]::GetForegroundWindow() -eq $settingsWnd.Handle)

    if (-not [string]::IsNullOrWhiteSpace($CaptureDirectory)) {
        Start-Sleep -Milliseconds 150
        Save-WindowCapture -Window $settingsWnd -FileName 'settings.png'
    }

    if (-not [BLaunchDesktopTest]::Post($settingsWnd.Handle, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)) {
        throw "Could not post WM_CLOSE to Settings window ($(Format-WindowSummary $settingsWnd))."
    }
    Wait-Until -Condition {
        $stillSettings = Get-BLaunchSettingsWindow -ProcessId $app.Id -PaletteHandle $paletteHandle -VisibleOnly
        return $null -eq $stillSettings
    } -Failure "Closing Settings window did not hide/destroy it ($(Format-WindowSummary $settingsWnd))."

    if ($app.HasExited) {
        throw "Closing Settings terminated the BLaunch tray process (exit code $($app.ExitCode))."
    }
    $trayAfter = Get-BLaunchTrayWindow -ProcessId $app.Id
    if ($null -eq $trayAfter -or -not [BLaunchDesktopTest]::TrayIsRegistered($trayAfter.Handle)) {
        throw "Tray icon/host missing after closing Settings ($(Format-WindowSummary $trayAfter))."
    }
    $focusNote = if ($settingsFocused) { 'focused=true' } else { 'focused=false' }
    Write-Host "[PASS] CLI --settings distinct window & close keeps tray alive ($settingsOpenMs ms, $focusNote, $(Format-WindowSummary $settingsWnd))"

    # 4. Post-Settings palette sanity check.
    Focus-Target -Form $form -InputBox $inputBox
    Invoke-BLaunchCli -Arguments @('--open')
    Wait-Until -Condition {
        $cand = Get-BLaunchPaletteWindow -ProcessId $app.Id -VisibleOnly
        return ($null -ne $cand) -and ([BLaunchDesktopTest]::GetForegroundWindow() -eq $cand.Handle)
    } -Failure 'Palette did not reopen and focus after closing Settings.'
    [BLaunchDesktopTest]::Press(0x1B)
    Wait-Until -Condition { $null -eq (Get-BLaunchPaletteWindow -ProcessId $app.Id -VisibleOnly) } `
        -Failure 'Palette did not dismiss after post-Settings check.'
    Write-Host '[PASS] Palette reopen & dismiss after Settings close'

    # 5. Clean shutdown via CLI --quit.
    Invoke-BLaunchCli -Arguments @('--quit')
    Wait-Until -Condition { $app.HasExited } -Failure 'CLI --quit did not stop the BLaunch tray process.'
    if ($app.ExitCode -ne 0) {
        throw "BLaunch exited with non-zero code after --quit: $($app.ExitCode)"
    }
    Write-Host '[PASS] CLI --quit exited cleanly (exit code 0)'

    # 6. Explicit skipped checks where pkg/ui exposes no classic Win32 child HWNDs.
    Write-Host ''
    Write-Host 'Skipped checks (pkg/ui D3D12/DirectWrite exposes no Win32 child Edit/ListBox HWNDs):'
    Write-Host '  [SKIP] Legacy GetDlgItem(..., 12) / LB_GETTEXT result-list read (removed).'
    Write-Host '  [SKIP] Query input -> first-result match assertion (requires UI Automation or in-app test hook).'
    Write-Host '  [SKIP] Clipboard copy verification (skipped without mutating user clipboard).'
    Write-Host '  [SKIP] Multiline Unicode snippet expansion into target field (requires verified pkg/ui row selection).'
    Write-Host '  [SKIP] Tray context-menu reload & remapped global hotkey round-trip (manual interactive check).'
} finally {
    if ($null -ne $app -and -not $app.HasExited) {
        Stop-Process -Id $app.Id -Force -ErrorAction SilentlyContinue
        Start-Sleep -Milliseconds 150
    }
    if ($null -ne $inputBox) { $inputBox.Dispose() }
    if ($null -ne $form) { $form.Dispose() }
    $env:BLAUNCH_CONFIG_DIR = $savedConfig
    if (Test-Path -LiteralPath $config) {
        Remove-Item -LiteralPath $config -Recurse -Force -ErrorAction SilentlyContinue
    }
}
