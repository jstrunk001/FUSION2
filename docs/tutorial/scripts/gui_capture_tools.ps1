# Helper functions for taking screenshots of the Lazuli window and clicking in it.
# Dot-source this file (. .\gui_capture_tools.ps1), then call the functions below.
# Used to make the screenshots in docs/tutorial/. Windows only.

Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms

Add-Type @"
using System;
using System.Runtime.InteropServices;
public class LazuliWin {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool MoveWindow(IntPtr h, int x, int y, int w, int hgt, bool repaint);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] public static extern void mouse_event(uint flags, uint dx, uint dy, uint data, UIntPtr extra);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
}
"@

[void][LazuliWin]::SetProcessDPIAware()

# get the main window handle of the running Lazuli process
function Get-LazuliHandle {
    $proc = Get-Process -Name Lazuli -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
    if ($null -eq $proc) { throw "No Lazuli window found." }
    return $proc.MainWindowHandle
}

# place the Lazuli window at a fixed position and size so screenshots are repeatable
function Set-LazuliWindow {
    param([int]$X = 40, [int]$Y = 40, [int]$Width = 1500, [int]$Height = 950)
    $h = Get-LazuliHandle
    [void][LazuliWin]::ShowWindow($h, 9)
    [void][LazuliWin]::MoveWindow($h, $X, $Y, $Width, $Height, $true)
    [void][LazuliWin]::SetForegroundWindow($h)
    Start-Sleep -Milliseconds 700
}

# save a PNG of the Lazuli window
function Save-LazuliShot {
    param([string]$Path)
    $h = Get-LazuliHandle
    [void][LazuliWin]::SetForegroundWindow($h)
    Start-Sleep -Milliseconds 400
    $r = New-Object LazuliWin+RECT
    [void][LazuliWin]::GetWindowRect($h, [ref]$r)
    $w = $r.Right - $r.Left
    $hgt = $r.Bottom - $r.Top
    $bmp = New-Object System.Drawing.Bitmap $w, $hgt
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($r.Left, $r.Top, 0, 0, $bmp.Size)
    $g.Dispose()
    $bmp.Save($Path, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    Write-Output "saved $Path ($w x $hgt)"
}

# click at a position given relative to the window's upper-left corner
function Click-Lazuli {
    param([int]$X, [int]$Y)
    $h = Get-LazuliHandle
    $r = New-Object LazuliWin+RECT
    [void][LazuliWin]::GetWindowRect($h, [ref]$r)
    [void][LazuliWin]::SetCursorPos($r.Left + $X, $r.Top + $Y)
    Start-Sleep -Milliseconds 150
    [LazuliWin]::mouse_event(0x0002, 0, 0, 0, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 80
    [LazuliWin]::mouse_event(0x0004, 0, 0, 0, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 500
}

# scroll the mouse wheel at a position given relative to the window's upper-left corner
# (positive Notches zoom in on a map)
function Scroll-Lazuli {
    param([int]$X, [int]$Y, [int]$Notches = 1)
    $h = Get-LazuliHandle
    $r = New-Object LazuliWin+RECT
    [void][LazuliWin]::GetWindowRect($h, [ref]$r)
    [void][LazuliWin]::SetCursorPos($r.Left + $X, $r.Top + $Y)
    Start-Sleep -Milliseconds 150
    for ($n = 0; $n -lt [math]::Abs($Notches); $n++) {
        [LazuliWin]::mouse_event(0x0800, 0, 0, [uint32]([math]::Sign($Notches) * 120), [UIntPtr]::Zero)
        Start-Sleep -Milliseconds 120
    }
    Start-Sleep -Milliseconds 500
}
