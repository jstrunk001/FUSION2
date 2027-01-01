# Takes a screenshot of the FUSION2 Pipeline tab showing one run folder, without clicking, typing, or
# bringing any window to the front. Starts its own Lazuli, captures only that window, and closes only that
# program. Example:
#   .\capture_pipeline_tab.ps1 -Exe C:\build\Lazuli.exe -RunFolder D:\out -Image C:\temp\tab.png
param(
    [Parameter(Mandatory)][string]$Exe,
    [Parameter(Mandatory)][string]$RunFolder,
    [Parameter(Mandatory)][string]$Image,
    [int]$Width = 1300,
    [int]$Height = 900,
    [int]$WaitSeconds = 4
)

Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
public class PipelineTabWindow {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int hgt, uint flags);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
}
"@
[void][PipelineTabWindow]::SetProcessDPIAware()

# 1. start Lazuli on the run folder
$env:LAZULI_PIPELINE_RUN_FOLDER = $RunFolder
$proc = Start-Process -FilePath $Exe -ArgumentList "--gui" -WorkingDirectory (Split-Path $Exe) -PassThru
try {
    $deadline = (Get-Date).AddSeconds(20)
    do {
        Start-Sleep -Milliseconds 200
        $proc.Refresh()
    } while ($proc.MainWindowHandle -eq 0 -and -not $proc.HasExited -and (Get-Date) -lt $deadline)
    if ($proc.HasExited -or $proc.MainWindowHandle -eq 0) { throw "Lazuli did not open a window." }

    # 2. size it, without making it the active window (0x14: keep the order, do not activate)
    $h = $proc.MainWindowHandle
    [void][PipelineTabWindow]::SetWindowPos($h, [IntPtr]::Zero, 40, 40, $Width, $Height, 0x14)
    Start-Sleep -Seconds $WaitSeconds

    # 3. copy the window's own picture, even when other windows cover it
    $r = New-Object PipelineTabWindow+RECT
    [void][PipelineTabWindow]::GetWindowRect($h, [ref]$r)
    $bmp = New-Object System.Drawing.Bitmap ($r.Right - $r.Left), ($r.Bottom - $r.Top)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $dc = $g.GetHdc()
    [void][PipelineTabWindow]::PrintWindow($h, $dc, 2)
    $g.ReleaseHdc($dc)
    $g.Dispose()
    $bmp.Save($Image, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    Write-Output "saved $Image"
}
finally {
    # 4. close only the program started above
    if (-not $proc.HasExited) {
        [void]$proc.CloseMainWindow()
        if (-not $proc.WaitForExit(5000)) { Stop-Process -Id $proc.Id }
    }
    Remove-Item Env:\LAZULI_PIPELINE_RUN_FOLDER
}
