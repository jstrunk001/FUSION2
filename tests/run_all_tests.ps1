<#
Builds and runs the unit tests of both programs, side by side, and prints a
short summary.

  FUSION2 tools:  fusion_tests.exe  (MinGW, as in build.ps1)
  Lazuli:         Lazuli_test.exe   (Visual Studio; needs the vcpkg libraries
                  gtest and yaml-cpp for x64-windows, and Rscript on PATH with
                  the R packages lidR, terra, and yaml)

Usage:
  tests\run_all_tests.ps1                 # both programs
  tests\run_all_tests.ps1 -Jobs 12        # compile at most 12 files at once
  tests\run_all_tests.ps1 -SkipLazuli     # the FUSION2 tests only

The exit code is 0 only when every requested test program was built, ran, and
passed. A test program that cannot be built or started counts as a failure.
Logs and the Lazuli result table (XML) go to <LocalRoot>\test_results\.
#>

param(
    # the same default as build.ps1, so the compiled files are reused
    [string]$LocalRoot = (Join-Path $env:LOCALAPPDATA "FUSION2_build")
  , [int]$Jobs = 0
  , [switch]$SkipLazuli
  , [int]$BuildTimeoutMinutes = 90
  , [int]$TestTimeoutMinutes = 45
  )

$ErrorActionPreference = "Stop"
$repo_root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
if ($Jobs -le 0) { $Jobs = [Environment]::ProcessorCount }
if (-not (Test-Path $LocalRoot)) { New-Item -ItemType Directory -Path $LocalRoot | Out-Null }
$LocalRoot = (Resolve-Path $LocalRoot).Path
$result_dir = Join-Path $LocalRoot ("test_results\" + (Get-Date -Format "yyyyMMdd_HHmmss"))
New-Item -ItemType Directory -Path $result_dir -Force | Out-Null

# starts a program in the background with its output in log files
function Start-Logged {
    param(
        [string]$FilePath
      , [string]$Arguments
      , [string]$WorkingDirectory
      , [string]$LogName
      )
    $start_args = @{
        FilePath = $FilePath
        WorkingDirectory = $WorkingDirectory
        NoNewWindow = $true
        PassThru = $true
        RedirectStandardOutput = Join-Path $result_dir "$LogName.txt"
        RedirectStandardError = Join-Path $result_dir "${LogName}_errors.txt"
    }
    if ($Arguments) { $start_args.ArgumentList = $Arguments }
    $process = Start-Process @start_args
    # reading the handle now keeps the exit code available after the process ends
    $null = $process.Handle
    return $process
}

#1. describe the test programs: how to build each one and how to run it
$lazuli_root = Join-Path $LocalRoot "lazuli"
$lazuli_xml = Join-Path $result_dir "lazuli_results.xml"
$suite_count = if ($SkipLazuli) { 1 } else { 2 }
$jobs_each = [math]::Max(1, [math]::Floor($Jobs / $suite_count))
$suites = @(
    @{
        name = "FUSION2"
        build_script = Join-Path $repo_root "build.ps1"
        build_options = "-CompileOnly -Jobs $jobs_each -LocalRoot `"$LocalRoot`""
        test_exe = Join-Path $LocalRoot "build\fusion_tests.exe"
        test_options = ""
        run_dir = Join-Path $result_dir "FUSION2_run"
    }
)
if (-not $SkipLazuli) {
    $suites += @{
        name = "Lazuli"
        build_script = Join-Path $repo_root "lazuli\build_scripts\build.ps1"
        build_options = "-Tests -Jobs $jobs_each -LocalRoot `"$lazuli_root`""
        test_exe = Join-Path $lazuli_root "build_tests\bin\Release\Lazuli_test.exe"
        test_options = "--gtest_output=`"xml:$lazuli_xml`""
        # these tests look for proj.db in the folder they run in, and the build
        # puts it beside the exe
        run_dir = Join-Path $lazuli_root "build_tests\bin\Release"
    }
}

#2. start both builds
foreach ($suite in $suites) {
    Write-Host "Building the $($suite.name) tests ($jobs_each jobs)..."
    $suite.process = Start-Logged -FilePath "powershell.exe" -WorkingDirectory $repo_root `
        -Arguments "-NoProfile -ExecutionPolicy Bypass -File `"$($suite.build_script)`" $($suite.build_options)" `
        -LogName "$($suite.name)_build"
    $suite.stage = "build"
    $suite.deadline = (Get-Date).AddMinutes($BuildTimeoutMinutes)
    $suite.outcome = ""
}

#3. run each test program as soon as its own build ends, until both are done
while (@($suites | Where-Object { $_.stage -ne "done" }).Count -gt 0) {
    Start-Sleep -Milliseconds 500
    foreach ($suite in @($suites | Where-Object { $_.stage -ne "done" })) {

        # A. stop a step that runs past its time limit, with the programs it started
        if (-not $suite.process.HasExited) {
            if ((Get-Date) -gt $suite.deadline) {
                & taskkill.exe /PID $suite.process.Id /T /F | Out-Null
                $suite.outcome = "FAILED: the $($suite.stage) step ran past its time limit"
                $suite.stage = "done"
            }
            continue
        }

        # B. a finished build: start the test program
        $exit_code = $suite.process.ExitCode
        if ($suite.stage -eq "build") {
            if ($exit_code -ne 0) {
                $suite.outcome = "FAILED: the tests did not build (exit code $exit_code), so none were run"
                $suite.stage = "done"
                continue
            }
            New-Item -ItemType Directory -Path $suite.run_dir -Force | Out-Null
            Write-Host "Running the $($suite.name) tests..."
            $suite.process = Start-Logged -FilePath $suite.test_exe -Arguments $suite.test_options `
                -WorkingDirectory $suite.run_dir -LogName "$($suite.name)_tests"
            $suite.stage = "test"
            $suite.deadline = (Get-Date).AddMinutes($TestTimeoutMinutes)
            continue
        }

        # C. a finished test program: its exit code decides the outcome
        $suite.outcome = if ($exit_code -eq 0) { "passed" } else { "FAILED: exit code $exit_code" }
        $suite.stage = "done"
    }
}

#4. print the summary, with the failing tests by name
Write-Host ""
Write-Host "Test summary"
$is_all_passed = $true
foreach ($suite in $suites) {
    $test_log = Join-Path $result_dir "$($suite.name)_tests.txt"
    $detail = ""
    $problem_lines = @()
    if ($suite.name -eq "Lazuli" -and (Test-Path $lazuli_xml)) {
        $totals = ([xml](Get-Content $lazuli_xml -Raw)).testsuites
        $detail = " ($($totals.tests) tests, $([int]$totals.failures + [int]$totals.errors) failed, $($totals.disabled) disabled)"
        $problem_lines = @(Select-String -Path $test_log -Pattern '^\[  (FAILED|SKIPPED) +\] \S+' |
            ForEach-Object { $_.Line -replace ' \(\d+ ms\)$', '' } |
            Where-Object { $_ -notmatch '\d+ tests?, listed below' } | Select-Object -Unique)
        if ([int]$totals.tests -eq 0) { $suite.outcome = "FAILED: the program ran no tests" }
    } elseif ($suite.name -eq "FUSION2" -and (Test-Path $test_log)) {
        $detail = " ($(@(Select-String -Path $test_log -Pattern 'passed$').Count) groups passed)"
        $problem_lines = @(Select-String -Path $test_log -Pattern 'FAIL' | ForEach-Object { $_.Line })
    }
    if ($suite.outcome -ne "passed") { $is_all_passed = $false }
    Write-Host "  $($suite.name): $($suite.outcome)$detail"
    $problem_lines | Select-Object -First 40 | ForEach-Object { Write-Host "    $_" }
    if ($problem_lines.Count -gt 40) { Write-Host "    ... and $($problem_lines.Count - 40) more, see the log" }
}
if ($SkipLazuli) { Write-Host "  Lazuli: NOT RUN (-SkipLazuli)" }
Write-Host "Logs: $result_dir"
if (-not $is_all_passed) { exit 1 }
exit 0
