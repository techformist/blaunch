[CmdletBinding()]
param([string]$CaptureDirectory)

$ErrorActionPreference = 'Stop'
$onWindows = if ($null -ne $IsWindows) { $IsWindows } else { $env:OS -eq 'Windows_NT' }
if (-not $onWindows -or -not [Environment]::UserInteractive) {
    throw 'Run on an interactive Windows desktop.'
}
$repoRoot = Split-Path -Parent $PSScriptRoot
$exePath = Join-Path $repoRoot 'build\BLaunch.exe'
Add-Type -AssemblyName System.Windows.Forms
Add-Type @'
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class BLaunchDesktopTest {
    [StructLayout(LayoutKind.Sequential)]
    public struct Rect { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)]
    private struct Point { public int X, Y; }
    [StructLayout(LayoutKind.Sequential)]
    private struct TrayIcon { public uint Size; public IntPtr Window; public uint Id; public Guid Guid; }
    [StructLayout(LayoutKind.Sequential)]
    private struct GuiThread {
        public uint Size, Flags;
        public IntPtr Active, Focus, Capture, MenuOwner, MoveSize, Caret;
        public Rect CaretRect;
    }
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern IntPtr FindWindow(string cls, string name);
    [DllImport("user32.dll")]
    public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")]
    public static extern bool SetForegroundWindow(IntPtr window);
    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")]
    public static extern IntPtr GetDlgItem(IntPtr window, int id);
    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr window, out Rect rect);
    [DllImport("user32.dll", EntryPoint="SendMessageW")]
    public static extern IntPtr Message(IntPtr window, int msg, IntPtr wp, IntPtr lp);
    [DllImport("user32.dll", EntryPoint="SendMessageW", CharSet=CharSet.Unicode)]
    public static extern IntPtr GetText(IntPtr window, int msg, IntPtr wp, StringBuilder text);
    [DllImport("user32.dll", EntryPoint="PostMessageW")]
    public static extern bool Post(IntPtr window, int msg, IntPtr wp, IntPtr lp);
    [DllImport("user32.dll")]
    public static extern bool AllowSetForegroundWindow(int processId);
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
    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr window, IntPtr process);
    [DllImport("user32.dll")]
    private static extern bool GetGUIThreadInfo(uint thread, ref GuiThread info);
    [DllImport("shell32.dll")]
    private static extern int Shell_NotifyIconGetRect(ref TrayIcon icon, out Rect bounds);
    [DllImport("user32.dll")]
    private static extern void keybd_event(byte key, byte scan, uint flags, UIntPtr extra);
    public static void Press(params byte[] keys) {
        foreach (byte key in keys) keybd_event(key, 0, 0, UIntPtr.Zero);
        for (int i = keys.Length - 1; i >= 0; --i)
            keybd_event(keys[i], 0, 2, UIntPtr.Zero);
    }
    public static bool TrayIsRegistered(IntPtr window) {
        var icon = new TrayIcon { Size = (uint)Marshal.SizeOf<TrayIcon>(), Window = window, Id = 1 };
        return Shell_NotifyIconGetRect(ref icon, out _) == 0;
    }
    public static bool OwnsMenu(IntPtr window) {
        var info = new GuiThread { Size = (uint)Marshal.SizeOf<GuiThread>() };
        return GetGUIThreadInfo(GetWindowThreadProcessId(window, IntPtr.Zero), ref info) &&
               info.MenuOwner == window;
    }
    public static bool ClickOwnField(IntPtr window, int x, int y) {
        var hit = WindowFromPoint(new Point { X = x, Y = y });
        if (GetAncestor(hit, 2) != window || !GetCursorPos(out var previous)) return false;
        if (!SetCursorPos(x, y)) return false;
        try {
            System.Threading.Thread.Sleep(30);
            if (GetAncestor(WindowFromPoint(new Point { X = x, Y = y }), 2) != window) return false;
            mouse_event(2, 0, 0, 0, UIntPtr.Zero);
            mouse_event(4, 0, 0, 0, UIntPtr.Zero);
            System.Threading.Thread.Sleep(30);
            return true;
        } finally { SetCursorPos(previous.X, previous.Y); }
    }
}
'@

function Wait-Until([scriptblock]$Condition, [string]$Failure, [int]$Timeout = 5000) {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    do {
        [Windows.Forms.Application]::DoEvents()
        if (& $Condition) { return }
        Start-Sleep -Milliseconds 20
    } while ($clock.ElapsedMilliseconds -lt $Timeout)
    throw $Failure
}

function Get-Palette { [BLaunchDesktopTest]::FindWindow('BLaunch.Palette', 'BLaunch') }
function Get-FirstResult {
    $list = [BLaunchDesktopTest]::GetDlgItem($palette, 12)
    $text = [Text.StringBuilder]::new(512)
    if ([BLaunchDesktopTest]::GetText($list, 0x189, [IntPtr]::Zero, $text).ToInt64() -ge 0) {
        $text.ToString()
    }
}
function Focus-Target {
    $form.Activate()
    [BLaunchDesktopTest]::SetForegroundWindow($form.Handle) | Out-Null
    $inputBox.Focus() | Out-Null
    [Windows.Forms.Application]::DoEvents()
    $clicked = $false
    if ([BLaunchDesktopTest]::GetForegroundWindow() -ne $form.Handle) {
        $point = $inputBox.PointToScreen([Drawing.Point]::new(10, 10))
        $clicked = [BLaunchDesktopTest]::ClickOwnField($form.Handle, $point.X, $point.Y)
    }
    try {
        Wait-Until { [BLaunchDesktopTest]::GetForegroundWindow() -eq $form.Handle } 'The test text field could not take focus.'
    } catch {
        throw "The test text field could not take focus (own window: $($form.Handle), foreground: $([BLaunchDesktopTest]::GetForegroundWindow()), clicked: $clicked)."
    }
}
function Wait-Palette {
    Wait-Until { [BLaunchDesktopTest]::GetForegroundWindow() -eq $palette } 'The global shortcut did not open BLaunch.'
}
function Type-Palette([string]$Value) {
    if ([BLaunchDesktopTest]::GetForegroundWindow() -ne $palette) { throw 'BLaunch lost focus before typing.' }
    [Windows.Forms.SendKeys]::SendWait($Value)
}
function Open-TrayMenu {
    Focus-Target
    [BLaunchDesktopTest]::AllowSetForegroundWindow($app.Id) | Out-Null
    $point = $form.Location
    $coords = [IntPtr]((($point.Y -band 0xffff) -shl 16) -bor ($point.X -band 0xffff))
    $contextMenuEvent = [IntPtr]0x1007b
    if (-not [BLaunchDesktopTest]::Post($palette, 0x8001, $coords, $contextMenuEvent)) {
        throw 'Could not deliver the tray context-menu event.'
    }
    Wait-Until { [BLaunchDesktopTest]::OwnsMenu($palette) } 'The tray menu did not appear.'
}
function Save-Palette([string]$Name) {
    if (-not $CaptureDirectory) { return }
    Wait-Palette
    Start-Sleep -Milliseconds 150
    $rect = [BLaunchDesktopTest+Rect]::new()
    if (-not [BLaunchDesktopTest]::GetWindowRect($palette, [ref]$rect)) { throw 'Could not locate the palette for capture.' }
    $image = [Drawing.Bitmap]::new(($rect.Right - $rect.Left), ($rect.Bottom - $rect.Top))
    try {
        $graphics = [Drawing.Graphics]::FromImage($image)
        try { $graphics.CopyFromScreen($rect.Left, $rect.Top, 0, 0, $image.Size) }
        finally { $graphics.Dispose() }
        $image.Save((Join-Path $CaptureDirectory $Name), [Drawing.Imaging.ImageFormat]::Png)
    } finally { $image.Dispose() }
}

if ((Get-Palette) -ne [IntPtr]::Zero) {
    throw 'Exit any running BLaunch instance from the tray before running the desktop test.'
}
if ($CaptureDirectory) { New-Item -ItemType Directory -Path $CaptureDirectory -Force | Out-Null }
$config = Join-Path ([IO.Path]::GetTempPath()) ('blaunch-smoke-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $config | Out-Null
$savedConfig = $env:BLAUNCH_CONFIG_DIR
$env:BLAUNCH_CONFIG_DIR = $config
$app = $form = $null
try {
    $utf8 = [Text.UTF8Encoding]::new($false)
    $unicode = 'caf' + [char]0xe9 + ' ' + [char]::ConvertFromUtf32(0x1F680)
    $fixture = ";verify`tHello, $unicode!\nSecond line"
    $snippetFile = Join-Path $config 'snippets.tsv'
    [IO.File]::WriteAllText($snippetFile, $fixture, $utf8)

    $clock = [Diagnostics.Stopwatch]::StartNew()
    $app = Start-Process -FilePath $exePath -PassThru
    Wait-Until { (Get-Palette) -ne [IntPtr]::Zero -and (Test-Path (Join-Path $config 'shortcuts.ini')) } 'BLaunch did not start.'
    $palette = Get-Palette
    if ([BLaunchDesktopTest]::IsWindowVisible($palette)) { throw 'BLaunch opened a window on initial startup.' }
    Wait-Until { [BLaunchDesktopTest]::TrayIsRegistered($palette) } 'The Windows Shell did not register the BLaunch tray icon.'
    "Started with palette hidden in $($clock.ElapsedMilliseconds) ms"

    $form = [Windows.Forms.Form]::new()
    $form.Text = 'BLaunch smoke test'
    $form.TopMost = $true
    $form.StartPosition = 'CenterScreen'
    $form.Size = [Drawing.Size]::new(420, 180)
    $inputBox = [Windows.Forms.TextBox]::new()
    $inputBox.Multiline = $true
    $inputBox.Dock = 'Fill'
    $form.Controls.Add($inputBox)
    $form.Show()
    Focus-Target

    [BLaunchDesktopTest]::Press(0x10, 0x1b)
    Wait-Palette
    Type-Palette 'character map'
    Wait-Until { (Get-FirstResult) -eq 'Character Map' } 'Character Map was not the top launcher result.' 12000
    Save-Palette 'app-launcher.png'
    Type-Palette 'zzqxzqx'
    Wait-Until { -not (Get-FirstResult) } 'A query with no matches should clear the results.'
    [BLaunchDesktopTest]::Press(0x11, 0x41)
    Type-Palette 'character map'
    Wait-Until { (Get-FirstResult) -eq 'Character Map' } 'The launcher did not recover from a query with no matches.'
    $existing = @(Get-Process -Name charmap -ErrorAction SilentlyContinue | ForEach-Object Id)
    if ($existing.Count) { throw 'Close Character Map before testing app launch.' }
    [BLaunchDesktopTest]::Press(0x0d)
    Wait-Until { Get-Process -Name charmap -ErrorAction SilentlyContinue } 'Windows did not launch the selected app.'
    Get-Process -Name charmap | Stop-Process
    Wait-Until { -not [BLaunchDesktopTest]::IsWindowVisible($palette) } 'The launcher did not dismiss after Enter.'
    'Global app shortcut, filtering, and launching Character Map passed'

    Focus-Target
    [BLaunchDesktopTest]::Press(0x11, 0x12, 0x45)
    Wait-Palette
    Type-Palette 'verify'
    Wait-Until { (Get-FirstResult) -eq ';verify' } 'The saved snippet could not be found by trigger.'
    Save-Palette 'text-expander.png'
    [BLaunchDesktopTest]::Press(0x0d)
    $expected = "Hello, $unicode!`r`nSecond line"
    Wait-Until { $inputBox.Text -ceq $expected } 'The original text field did not receive the exact multiline Unicode text.'
    "Global snippet shortcut, trigger search, focus restore, and multiline Unicode insertion passed"

    [BLaunchDesktopTest]::Press(0x11, 0x12, 0x45)
    Wait-Palette
    [BLaunchDesktopTest]::Press(0x1b)
    Wait-Until { -not [BLaunchDesktopTest]::IsWindowVisible($palette) } 'Esc did not dismiss the snippet picker.'
    if ($inputBox.Text -cne $expected) { throw 'Dismissing the picker changed the target text.' }
    'Esc dismissed the picker without inserting'

    [IO.File]::WriteAllText($snippetFile, ";fresh`tReloaded text", $utf8)
    [IO.File]::WriteAllText((Join-Path $config 'shortcuts.ini'), "launcher=Ctrl+Alt+L`nsnippets=Ctrl+Shift+9", $utf8)
    Open-TrayMenu
    [BLaunchDesktopTest]::Press(0x23)
    [BLaunchDesktopTest]::Press(0x26)
    [BLaunchDesktopTest]::Press(0x0d)
    Wait-Until { -not [BLaunchDesktopTest]::OwnsMenu($palette) } 'The tray menu did not finish reloading.'
    $inputBox.Clear()
    Focus-Target
    [BLaunchDesktopTest]::Press(0x11, 0x10, 0x39)
    Wait-Palette
    Type-Palette 'fresh'
    Wait-Until { (Get-FirstResult) -eq ';fresh' } 'The reloaded snippet was not found.'
    [BLaunchDesktopTest]::Press(0x0d)
    Wait-Until { $inputBox.Text -ceq 'Reloaded text' } 'The remapped shortcut did not insert the reloaded snippet.'
    'Tray configuration reload and a remapped global shortcut passed'

    Open-TrayMenu
    [BLaunchDesktopTest]::Press(0x23)
    [BLaunchDesktopTest]::Press(0x0d)
    Wait-Until { $app.HasExited } 'Exit BLaunch did not stop the tray app.'
    if ($app.ExitCode -ne 0) { throw "BLaunch exit code: $($app.ExitCode)" }
    'Tray exit passed'
} finally {
    if ($app -and -not $app.HasExited) { Stop-Process -Id $app.Id }
    if ($form) { $form.Dispose() }
    $env:BLAUNCH_CONFIG_DIR = $savedConfig
    Remove-Item -LiteralPath $config -Recurse -Force
}
