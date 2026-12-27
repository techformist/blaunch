[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
Add-Type @'
using System;
using System.Runtime.InteropServices;
public class BLaunchPlacementTest {
    public delegate bool Callback(IntPtr hwnd, IntPtr data);
    [StructLayout(LayoutKind.Sequential)] public struct Rect {
        public int Left, Top, Right, Bottom;
        public override string ToString() { return string.Format("{0},{1}–{2},{3}", Left, Top, Right, Bottom); }
    }
    [DllImport("user32.dll")] static extern bool EnumWindows(Callback cb, IntPtr data);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr hwnd, System.Text.StringBuilder text, int size);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr hwnd, out Rect rect);
    [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr hwnd);
    public static IntPtr Find(uint pid) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((hwnd, data) => {
            uint owner; GetWindowThreadProcessId(hwnd, out owner);
            if (owner != pid || !IsWindowVisible(hwnd)) return true;
            var title = new System.Text.StringBuilder(64);
            GetWindowText(hwnd, title, title.Capacity);
            if (title.ToString() != "BLaunch") return true;
            found = hwnd; return false;
        }, IntPtr.Zero);
        return found;
    }
    public static Rect Bounds(IntPtr hwnd) {
        Rect rect;
        if (!GetWindowRect(hwnd, out rect)) throw new InvalidOperationException("GetWindowRect failed");
        return rect;
    }
}
'@

if (Get-Process BLaunch -ErrorAction SilentlyContinue) { throw 'Exit BLaunch before running this test.' }
$exe = (Resolve-Path (Join-Path $PSScriptRoot '../build/BLaunch.exe')).Path
$root = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$profile = Join-Path $root ('blaunch-placement-' + [guid]::NewGuid().ToString('N'))
$previous = $env:BLAUNCH_CONFIG_DIR
$app = $null

function Get-Placement([string]$mode, [int]$x = -1, [int]$y = -1) {
    $settings = "start_with_windows=false`nstart_hidden_in_tray=false`nposition_mode=$mode`nlast_x=$x`nlast_y=$y`n"
    [IO.File]::WriteAllText((Join-Path $profile 'settings.ini'), $settings, [Text.UTF8Encoding]::new($false))
    try {
        $script:app = Start-Process $exe -PassThru
        $timer = [Diagnostics.Stopwatch]::StartNew()
        do {
            Start-Sleep -Milliseconds 30
            $window = [BLaunchPlacementTest]::Find($app.Id)
        } while ($window -eq [IntPtr]::Zero -and !$app.HasExited -and $timer.ElapsedMilliseconds -lt 10000)
        if ($window -eq [IntPtr]::Zero) { throw "No visible palette for $mode." }
        Start-Sleep -Milliseconds 250
        $rect = [BLaunchPlacementTest]::Bounds($window)
        [pscustomobject]@{ Mode = $mode; Rect = $rect; Dpi = [BLaunchPlacementTest]::GetDpiForWindow($window) }
    } finally {
        if ($app -and !$app.HasExited) { Stop-Process -Id $app.Id; $app.WaitForExit() }
        $script:app = $null
    }
}

try {
    New-Item -ItemType Directory $profile | Out-Null
    $env:BLAUNCH_CONFIG_DIR = $profile
    $upper = Get-Placement upper
    $center = Get-Placement center
    if ($center.Rect.Top -le $upper.Rect.Top) { throw 'Center should be below upper placement.' }
    $upper, $center | Format-Table Mode, Dpi, Rect
    if ($center.Dpi -eq 96) {
        $x = $center.Rect.Left + 20
        $y = $center.Rect.Top + 20
        $remember = Get-Placement remember $x $y
        if ([math]::Abs($remember.Rect.Left - $x) -gt 2 -or [math]::Abs($remember.Rect.Top - $y) -gt 2) {
            throw 'Remembered position was not restored.'
        }
        $remember | Format-Table Mode, Dpi, Rect
    } else {
        'Remembered coordinate assertion skipped on scaled displays.'
    }
    $fallback = Get-Placement remember 1000000 1000000
    if ($fallback.Rect.Left -eq 1000000 -or $fallback.Rect.Top -eq 1000000) { throw 'Off-screen fallback failed.' }
    'Window placement checks passed.'
} finally {
    $env:BLAUNCH_CONFIG_DIR = $previous
    $resolved = [IO.Path]::GetFullPath($profile)
    if ((Split-Path $resolved -Parent).TrimEnd('\') -eq $root.TrimEnd('\') -and
        (Split-Path $resolved -Leaf) -match '^blaunch-placement-[0-9a-f]{32}$' -and (Test-Path -LiteralPath $resolved)) {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
