<#
Compiles Lazuli from the lazuli/ folder of the FUSION2 repository. This script
only compiles. The build.ps1 at the top of the repository calls it, puts
Lazuli.exe in the same folder as the FUSION2 tools, and makes the one zip that
holds both programs.

Usage (from any folder):
  lazuli\build_scripts\build.ps1                  # Lazuli.exe, one self-contained file
  lazuli\build_scripts\build.ps1 -Config Debug    # another configuration
  lazuli\build_scripts\build.ps1 -Tests           # the unit test program
  lazuli\build_scripts\build.ps1 -Reconfigure     # start the build folder over

Everything is written under $LocalRoot, outside the source folder (default
%LOCALAPPDATA%\FUSION2_build\lazuli; the FUSION2 build script passes its own):
  build_static/      -- Lazuli.exe, linked with the x64-windows-static libraries
  build_tests/       -- the -Tests build, which uses the x64-windows DLLs,
                        because vcpkg holds gtest and yaml-cpp for that triplet
  build_result.json  -- the exe path and version of the last
                        successful build; removed when a new build starts
  logs/              -- one transcript per build

No file under version control is changed. The build ID goes into a header in
the build folder, and CMake passes its path to the compiler.
#>

param(
    [ValidateSet("Release", "Debug", "RelWithDebInfo", "MinSizeRel")]
    [string]$Config = "Release"
  , [string]$LocalRoot = (Join-Path $env:LOCALAPPDATA "FUSION2_build\lazuli")
  , [switch]$Reconfigure
  , [switch]$Tests
  # the largest number of files compiled at once; 0 means one per processor thread
  , [int]$Jobs = 0
  # yyyyMMdd_HHmmss, for a caller that gives both programs the same time
  , [string]$Timestamp = (Get-Date -Format "yyyyMMdd_HHmmss")
  )

$ErrorActionPreference = "Stop"
if ($Jobs -le 0) { $Jobs = [Environment]::ProcessorCount }

#1. set up the folders
$source_dir = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$triplet = if ($Tests) { "x64-windows" } else { "x64-windows-static" }
$build_folder_name = if ($Tests) { "build_tests" } else { "build_static" }
$target_name = if ($Tests) { "Lazuli_test" } else { "Lazuli" }
if (-not (Test-Path $LocalRoot)) { New-Item -ItemType Directory -Path $LocalRoot | Out-Null }
$LocalRoot = (Resolve-Path $LocalRoot).Path
$build_dir = Join-Path $LocalRoot $build_folder_name
$log_dir = Join-Path $LocalRoot "logs"
$result_path = Join-Path $LocalRoot "build_result.json"
if (-not (Test-Path $log_dir)) { New-Item -ItemType Directory -Path $log_dir | Out-Null }

#2. allow only one build per folder at a time
#  - an exclusive open handle, not a marker file: Windows releases it when
#    this process exits, even after a crash, so it can never be left behind
$lock_path = Join-Path $LocalRoot "$build_folder_name.lock"
$build_lock = $null
$lock_deadline = (Get-Date).AddMinutes(30)
while ($null -eq $build_lock) {
    try {
        $build_lock = [System.IO.File]::Open($lock_path, 'OpenOrCreate', 'ReadWrite', 'None')
    } catch [System.IO.IOException] {
        if ((Get-Date) -gt $lock_deadline) {
            throw "Another Lazuli build has held $lock_path for 30 minutes -- giving up."
        }
        Write-Host "Another Lazuli build is using $build_dir -- waiting for it to finish..."
        Start-Sleep -Seconds 10
    }
}
trap {
    if ($build_lock) { $build_lock.Dispose() }
    try { Stop-Transcript | Out-Null } catch { }
    break
}
if (-not $Tests -and (Test-Path $result_path)) { Remove-Item $result_path -Force }

# copy a folder's contents into another folder (no deletion of extra files in
# the destination)
function Copy-BuildFolder {
    param(
        [string]$Source
      , [string]$Destination
      )
    & robocopy $Source $Destination /E /R:5 /W:2 /NFL /NDL /NJH /NJS /NP | Out-Null
    # robocopy exit codes 0-7 mean success (with or without files copied)
    if ($LASTEXITCODE -ge 8) {
        throw "robocopy failed copying $Source to $Destination (exit code $LASTEXITCODE)."
    }
}

# Lazuli is a windowed program and prints nothing when called directly from
# PowerShell, so send its output to a file and read it back
function Get-ExeVersion {
    param([string]$ExePath)
    $out_file = Join-Path $env:TEMP ("lazuli_version_" + [guid]::NewGuid().ToString() + ".txt")
    Start-Process -FilePath $ExePath -ArgumentList "--version" -NoNewWindow -Wait `
        -RedirectStandardOutput $out_file
    $version_text = (Get-Content $out_file -ErrorAction SilentlyContinue | Select-Object -First 1)
    Remove-Item $out_file -Force -ErrorAction SilentlyContinue
    return "$version_text".Trim()
}

#3. build ID: the version in CMakeLists.txt plus the time
$cmake_text = Get-Content (Join-Path $source_dir "CMakeLists.txt") -Raw
$version_match = [regex]::Match($cmake_text, 'project\([^\)]*VERSION\s+([0-9]+(\.[0-9]+)*)')
if (-not $version_match.Success) { throw "Could not find a VERSION in Lazuli's CMakeLists.txt." }
$build_id = "$($version_match.Groups[1].Value).$Timestamp"

$log_path = Join-Path $log_dir "${build_folder_name}_$Timestamp.txt"
Start-Transcript -Path $log_path | Out-Null
Write-Host "Building $target_name v$build_id ($Config, $triplet, $Jobs jobs)"
Write-Host "Source:            $source_dir"
Write-Host "Build folder:      $build_dir"

#4. find MSBuild, the cmake that comes with Visual Studio, the generator name,
#   and vcpkg
$find_tools = Join-Path $PSScriptRoot "find_tools.bat"
$tool_env = & cmd.exe /d /c "call `"$find_tools`" >nul && set"
if ($LASTEXITCODE -ne 0) { throw "find_tools.bat could not locate the build tools -- run it directly to see why." }
$tools = @{}
foreach ($line in $tool_env) {
    if ($line -match '^(MSBUILD|VSGEN|VSINSTALL|CMAKE|VCPKG)=(.*)$') { $tools[$Matches[1]] = $Matches[2] }
}
$vcpkg_share = Join-Path $tools.VCPKG "installed\$triplet\share"
if (-not (Test-Path $vcpkg_share)) { throw "vcpkg has no $triplet libraries under $($tools.VCPKG)\installed." }
if (-not (Test-Path (Join-Path $source_dir "src\nativefiledialog-extended\CMakeLists.txt"))) {
    throw "The file dialog library is missing. Run from the repository folder: git submodule update --init lazuli/src/nativefiledialog-extended"
}
Write-Host "Generator:         $($tools.VSGEN)"
Write-Host "MSBuild:           $($tools.MSBUILD)"

#5. stop if the exe this build replaces is running -- the linker cannot
#   replace a running exe. Copies running from other folders do not matter.
$exe_path = Join-Path $build_dir "bin\$Config\$target_name.exe"
$running = Get-Process -Name $target_name -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $exe_path }
if ($running) {
    throw "$exe_path is running (PID $($running.Id -join ', ')). Close it and build again."
}

#6. configure CMake when the build folder is new, was made from another copy
#   of the source, or -Reconfigure was given
$cache_path = Join-Path $build_dir "CMakeCache.txt"
$is_other_source = $false
if (Test-Path $cache_path) {
    $home_line = Select-String -Path $cache_path -Pattern '^CMAKE_HOME_DIRECTORY:INTERNAL=(.*)$' | Select-Object -First 1
    $is_other_source = $home_line -and
        ($home_line.Matches[0].Groups[1].Value.Replace('/', '\') -ne $source_dir)
    if ($is_other_source) { Write-Host "The build folder was made from another copy of the source -- starting it over." }
}
if (($Reconfigure -or $is_other_source) -and (Test-Path $build_dir)) {
    Remove-Item -Recurse -Force $build_dir -Confirm:$false
}
#  - cmake prints ordinary messages on stderr; Windows PowerShell 5.1 would
#    treat those as errors under "Stop", so native tools run under "Continue"
#    and are judged by their exit code
$ErrorActionPreference = "Continue"
$stamp_path = Join-Path $build_dir "generated\build_stamp.hpp"
if (-not (Test-Path (Join-Path $build_dir "Lazuli.sln"))) {
    Write-Host "Configuring CMake..."
    $skip_tests = if ($Tests) { "OFF" } else { "ON" }
    # VCPKG_MANIFEST_MODE=OFF: use the libraries already installed in vcpkg,
    # never the vcpkg.json that belongs to the FUSION2 tools
    $cmake_args = @(
        $source_dir, "-G", $tools.VSGEN, "-A", "x64", "-B", $build_dir,
        "-DCMAKE_TOOLCHAIN_FILE=$($tools.VCPKG)\scripts\buildsystems\vcpkg.cmake",
        "-DVCPKG_TARGET_TRIPLET=$triplet",
        "-DVCPKG_MANIFEST_MODE=OFF",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DLAZULI_SKIP_TESTS=$skip_tests",
        "-DPROJ_DB_PATH=$vcpkg_share\proj\proj.db"
    )
    if (-not $Tests) {
        $cmake_args += "-DLAZULI_BUILD_STAMP_FILE=$stamp_path"
        $bundle_path = Join-Path $build_dir "runtime_bundle.bin"
        & powershell -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "pack_runtime_bundle.ps1") `
            -VcpkgShareDir $vcpkg_share -OutputFile $bundle_path
        if ($LASTEXITCODE -ne 0) { throw "pack_runtime_bundle.ps1 failed." }
        # xtl is header-only, so one copy serves every triplet. When it is not
        # installed for the static triplet, stage the x64-windows copy in a
        # private folder (headers + cmake config only) so no other headers of
        # the DLL build reach the static include path.
        if (-not (Test-Path (Join-Path $vcpkg_share "xtl"))) {
            $dyn_root = Join-Path $tools.VCPKG "installed\x64-windows"
            $xtl_overlay = Join-Path $LocalRoot "xtl_overlay"
            if (-not (Test-Path (Join-Path $dyn_root "share\xtl\xtlConfig.cmake"))) {
                throw "xtl is not installed for $triplet or x64-windows. Run: vcpkg install xtl:$triplet"
            }
            New-Item -ItemType Directory -Path (Join-Path $xtl_overlay "include"), (Join-Path $xtl_overlay "share") -Force | Out-Null
            Copy-BuildFolder (Join-Path $dyn_root "include\xtl") (Join-Path $xtl_overlay "include\xtl")
            Copy-BuildFolder (Join-Path $dyn_root "share\xtl") (Join-Path $xtl_overlay "share\xtl")
            $cmake_args += "-Dxtl_DIR=$xtl_overlay\share\xtl"
        }
        $cmake_args += "-DLAZULI_STATIC_BUILD=ON"
        $cmake_args += "-DLAZULI_RUNTIME_BUNDLE=$bundle_path"
    }
    if ($env:LAZULI_USE_MIMALLOC -eq "0") { $cmake_args += "-DLAZULI_USE_MIMALLOC=OFF" }
    & $tools.CMAKE @cmake_args
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed -- see the output above." }
}

#7. write the build ID into the header shown in the title bar and by --version
if (-not $Tests) {
    New-Item -ItemType Directory -Path (Split-Path $stamp_path -Parent) -Force | Out-Null
    "#pragma once`r`n#define LAZULI_BUILD_ID `"$build_id`"" | Set-Content $stamp_path -Encoding ASCII
}

#8. compile with MSBuild directly
#  - the three process-count settings hold the whole build, not each project,
#    to $Jobs compilers; nodeReuse:false leaves no MSBuild processes behind
Write-Host "Compiling..."
$msbuild_args = @(
    (Join-Path $build_dir "$target_name.vcxproj")
    "/p:Configuration=$Config"
    "/p:Platform=x64"
    "/p:UseMultiToolTask=true"
    "/p:EnforceProcessCountAcrossBuilds=true"
    "/p:MultiProcMaxCount=$Jobs"
    "/m:$Jobs"
    "/nodeReuse:false"
    "/nologo"
    "/verbosity:minimal"
)
& $tools.MSBUILD @msbuild_args
$msbuild_exit = $LASTEXITCODE
$ErrorActionPreference = "Stop"
if ($msbuild_exit -ne 0) { throw "MSBuild failed (exit code $msbuild_exit) -- see the output above." }
if (-not (Test-Path $exe_path)) { throw "The build did not produce $exe_path." }

#9. confirm the new exe reports this build's ID -- a mismatch means MSBuild
#    reported success without relinking, and the exe on disk is stale
if (-not $Tests) {
    $expected_version = "Lazuli v$build_id"
    $reported_version = Get-ExeVersion $exe_path
    if ($reported_version -ne $expected_version) {
        throw "Built exe reports '$reported_version' but expected '$expected_version' -- stale binary."
    }

    #10. record the result for the script that packages both programs
    @{ exe_path = $exe_path; version = $build_id; config = $Config; triplet = $triplet } |
        ConvertTo-Json | Set-Content $result_path -Encoding ASCII
}

Write-Host ""
Write-Host "BUILD_OK  $target_name v$build_id"
Write-Host "Program:           $exe_path"
Write-Host "Log:               $log_path"
Stop-Transcript | Out-Null
$build_lock.Dispose()
