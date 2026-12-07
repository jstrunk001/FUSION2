# Runs one program, waits for it to finish, and reports its peak memory.
#
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File run_with_peak_memory.ps1 <exe> <output log> <arguments...>
#
# The program's console output goes to <output log>. This script prints one
# line, "PEAK_WORKING_SET_MB=<n> EXIT_CODE=<n>", read by the R benchmarks in
# this folder. The peak is sampled every 20 ms from the process's own
# PeakWorkingSet64 counter, which Windows keeps as the maximum since start,
# so a short spike between samples is still counted.

param(
    [Parameter(Mandatory = $true, Position = 0)] [string]$ExePath
  , [Parameter(Mandatory = $true, Position = 1)] [string]$OutputLogPath
  , [Parameter(ValueFromRemainingArguments = $true)] [string[]]$ToolArguments
  )

# 1. start the program with its output sent to the log
$argumentText = ($ToolArguments | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }) -join ' '
$process = Start-Process -FilePath $ExePath -ArgumentList $argumentText -NoNewWindow -PassThru `
    -RedirectStandardOutput $OutputLogPath -RedirectStandardError "$OutputLogPath.err"

#    - open the process handle now: without it, Windows PowerShell 5.1 loses
#      the exit code of a process started with -PassThru, and ExitCode is blank
$processHandle = $process.Handle

# 2. sample the peak working set until the program exits
$peakBytes = 0
while (-not $process.HasExited) {
    try {
        $process.Refresh()
        if ($process.PeakWorkingSet64 -gt $peakBytes) {
            $peakBytes = $process.PeakWorkingSet64
        }
    } catch {
    }
    Start-Sleep -Milliseconds 20
}
$process.WaitForExit()

# 3. report
$peakMb = [Math]::Round($peakBytes / 1MB, 1)
Write-Output ("PEAK_WORKING_SET_MB={0} EXIT_CODE={1}" -f $peakMb, $process.ExitCode)
