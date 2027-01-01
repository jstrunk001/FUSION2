<#
Measures how fast a Lazuli run reads input and how many CPU cores it keeps busy,
sampled at a fixed interval, so two builds can be compared on the same input.

Two ways to use it:
  1. Launch a run and stop it after a time limit:
       .\measure_lazuli_throughput.ps1 -ExePath <Lazuli.exe> -IniFile <run.ini> `
           -Label baseline -Minutes 20 -OutDir <folder for the csv>
  2. Watch a run that is already going (never stops it):
       .\measure_lazuli_throughput.ps1 -ProcessId 1234 -Label live -Minutes 20 -OutDir <folder>

Output: <OutDir>\<Label>_throughput.csv with one row per sample:
elapsed minutes, cores busy since the last sample, megabytes read since the last
sample, memory (GB), and thread count.
A process this script launched is stopped by its own process id at the time
limit. A process it only watches is left running.
#>

param(
    [string]$ExePath = ""
  , [string]$IniFile = ""
  , [int]$ProcessId = 0
  , [string]$Label = "run"
  , [int]$Minutes = 20
  , [int]$IntervalSeconds = 30
  , [string]$OutDir = "."
  )

$ErrorActionPreference = "Stop"

# 1. start the run, or attach to the one already running
$did_launch = $false
if ($ProcessId -gt 0) {
    $proc = Get-Process -Id $ProcessId
} else {
    $arguments = @("--nodefault", "--ini-file=$IniFile")
    $proc = Start-Process -FilePath $ExePath -ArgumentList $arguments -PassThru -WindowStyle Minimized
    $did_launch = $true
}

# 2. sample the process counters until the time limit or the process ends
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$csv_path = Join-Path $OutDir ($Label + "_throughput.csv")
$start_time = Get-Date
$prev_cpu_seconds = $proc.TotalProcessorTime.TotalSeconds
$prev_read_bytes = (Get-CimInstance Win32_Process -Filter "ProcessId=$($proc.Id)").ReadTransferCount
$prev_time = $start_time
$rows = @()

while (((Get-Date) - $start_time).TotalMinutes -lt $Minutes) {
    Start-Sleep -Seconds $IntervalSeconds
    $proc.Refresh()
    if ($proc.HasExited) { break }
    $now = Get-Date
    $cpu_seconds = $proc.TotalProcessorTime.TotalSeconds
    $wmi = Get-CimInstance Win32_Process -Filter "ProcessId=$($proc.Id)"
    $read_bytes = $wmi.ReadTransferCount
    $span_seconds = ($now - $prev_time).TotalSeconds
    $rows += [pscustomobject]@{
        elapsed_min = [math]::Round(($now - $start_time).TotalMinutes, 1)
        cores_busy = [math]::Round(($cpu_seconds - $prev_cpu_seconds) / $span_seconds, 2)
        mb_read = [math]::Round(($read_bytes - $prev_read_bytes) / 1MB, 1)
        memory_gb = [math]::Round($proc.WorkingSet64 / 1GB, 1)
        threads = $proc.Threads.Count
    }
    $prev_cpu_seconds = $cpu_seconds
    $prev_read_bytes = $read_bytes
    $prev_time = $now
    $rows | Export-Csv -Path $csv_path -NoTypeInformation
}

# 3. stop only a process this script started
if ($did_launch -and -not $proc.HasExited) {
    Stop-Process -Id $proc.Id
}
$rows | Export-Csv -Path $csv_path -NoTypeInformation
Write-Output "wrote $csv_path"
