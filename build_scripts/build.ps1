<#
Builds Lazuli in a folder outside the repository, then puts the latest build in
two places: a runnable copy outside the repository and a runnable copy plus a
versioned release zip inside it. With -Release, it also publishes the zip as a
GitHub release and keeps only the newest three releases.

Usage:
  .\build_scripts\build.ps1                    # Release-configuration build
  .\build_scripts\build.ps1 -Config Debug      # other configuration
  .\build_scripts\build.ps1 -Reconfigure       # wipe and re-run CMake configure
  .\build_scripts\build.ps1 -Static -Release   # static single exe, publish to GitHub

Layout this script maintains:
  Outside the repository ($LocalRoot, default %LOCALAPPDATA%\Lazuli_build):
    build/     -- CMake configure + compile output (large, regenerable)
    bin/       -- runnable copy of the latest build (run Lazuli from here)
    logs/      -- one transcript per build
  Inside the repository (gitignored):
    bin/           -- runnable copy of the latest build
    dist/          -- the current versioned release zip only
    dist/archive/  -- previous release zips, moved here when a new one is made

Why compile outside the repository: a compile writes over a gigabyte of
intermediate files, which a cloud-synced repository folder would try to upload
on every build, and sync filters can slow the launch of executables stored
under them.

-Release requires -Static (only the statically linked single exe is published),
the Release configuration, the GitHub command-line tool (gh) signed in with
access to the repository, and a clean git working tree apart from the build
stamp. The release is tagged v<build id>. Afterward, every release beyond the
newest three is deleted, along with its tag.

Worktrees: a checkout under <repo>\worktrees\Lazuli_<short>\ builds
Lazuli_<short>.exe into its own $LocalRoot (Lazuli_build_<short>), so main and
feature-branch builds never share a build folder.
#>

param(
    [ValidateSet("Release", "Debug", "RelWithDebInfo", "MinSizeRel")]
    [string]$Config = "Release"
  , [string]$LocalRoot = ""
  , [switch]$Reconfigure
  , [switch]$Static
  , [switch]$Release
  , [int]$KeepReleases = 3
  )

$ErrorActionPreference = "Stop"
if ($Release -and -not $Static) { throw "-Release publishes only the static single exe. Add -Static." }
if ($Release -and $Config -ne "Release") { throw "-Release requires -Config Release." }
$repo_root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$triplet = if ($Static) { "x64-windows-static" } else { "x64-windows" }

#1. work out the exe name: "Lazuli" for the main checkout, the folder name
#   for a worktree under <repo>\worktrees\ (matches Lazuli.cmake's
#   LAZULI_OUTPUT_NAME convention)
if ($Release) {
    $dirty_lines = & git -C $repo_root status --porcelain | Where-Object { $_ -notmatch 'src/build_stamp\.hpp$' }
    if ($dirty_lines) { throw "-Release needs a clean git working tree. Commit or set aside:`n$($dirty_lines -join "`n")" }
}
$repo_leaf = Split-Path $repo_root -Leaf
$repo_parent_leaf = Split-Path (Split-Path $repo_root -Parent) -Leaf
if ($repo_parent_leaf -eq "worktrees") {
    $exe_name = $repo_leaf
} else {
    $exe_name = "Lazuli"
}
if (-not $LocalRoot) {
    if ($exe_name -eq "Lazuli") {
        $LocalRoot = Join-Path $env:LOCALAPPDATA "Lazuli_build"
    } else {
        $LocalRoot = Join-Path $env:LOCALAPPDATA ("Lazuli_build_" + ($exe_name -replace '^Lazuli_', ''))
    }
}
$build_dir = Join-Path $LocalRoot "build"
$local_bin_dir = Join-Path $LocalRoot "bin"
$log_dir = Join-Path $LocalRoot "logs"
$repo_bin_dir = Join-Path $repo_root "bin"
$repo_dist_dir = Join-Path $repo_root "dist"
$repo_archive_dir = Join-Path $repo_dist_dir "archive"
foreach ($dir_i in @($LocalRoot, $log_dir)) {
    if (-not (Test-Path $dir_i)) { New-Item -ItemType Directory -Path $dir_i | Out-Null }
}

#2. allow only one build per build folder at a time
#  - an exclusive open handle, not a marker file: Windows releases it when
#    this process exits, even after a crash, so it can never be left behind
$lock_path = Join-Path $LocalRoot "build.lock"
$build_lock = $null
$lock_deadline = (Get-Date).AddMinutes(30)
while ($null -eq $build_lock) {
    try {
        $build_lock = [System.IO.File]::Open($lock_path, 'OpenOrCreate', 'ReadWrite', 'None')
    } catch [System.IO.IOException] {
        if ((Get-Date) -gt $lock_deadline) {
            throw "Another build.ps1 has held $lock_path for 30 minutes -- giving up."
        }
        Write-Host "Another build.ps1 is using $LocalRoot -- waiting for it to finish..."
        Start-Sleep -Seconds 10
    }
}
trap {
    if ($build_lock) { $build_lock.Dispose() }
    try { Stop-Transcript | Out-Null } catch { }
    break
}

# a freshly written exe/dll is sometimes briefly locked by antivirus
# scanning right after it is closed -- retry a few times instead of failing
function Invoke-WithRetry {
    param(
        [scriptblock]$Action
      , [int]$MaxAttempts = 5
      , [int]$DelaySeconds = 2
      )
    for ($attempt = 1; $attempt -le $MaxAttempts; $attempt++) {
        try {
            & $Action
            return
        } catch {
            if ($attempt -eq $MaxAttempts) { throw }
            Write-Host "  (attempt $attempt failed: $($_.Exception.Message) -- retrying)"
            Start-Sleep -Seconds $DelaySeconds
        }
    }
}

# copy a folder's contents into another folder (no deletion of extra files
# in the destination), leaving out per-user session files
function Copy-BuildFolder {
    param(
        [string]$Source
      , [string]$Destination
      )
    & robocopy $Source $Destination /E /R:5 /W:2 /NFL /NDL /NJH /NJS /NP `
        /XF imgui.ini lazulirecent.ini lazulirecent.ini.bak *.bak | Out-Null
    # robocopy exit codes 0-7 mean success (with or without files copied)
    if ($LASTEXITCODE -ge 8) {
        throw "robocopy failed copying $Source to $Destination (exit code $LASTEXITCODE)."
    }
}

# GUI-subsystem exes print nothing when called directly from PowerShell,
# so send stdout to a file and read it back
function Get-ExeVersion {
    param([string]$ExePath)
    $out_file = Join-Path $env:TEMP ("lazuli_version_" + [guid]::NewGuid().ToString() + ".txt")
    Start-Process -FilePath $ExePath -ArgumentList "--version" -NoNewWindow -Wait `
        -RedirectStandardOutput $out_file
    $version_text = (Get-Content $out_file -ErrorAction SilentlyContinue | Select-Object -First 1)
    Remove-Item $out_file -Force -ErrorAction SilentlyContinue
    return "$version_text".Trim()
}

#3. build ID: project VERSION from CMakeLists.txt + timestamp (+ worktree suffix)
$cmake_text = Get-Content (Join-Path $repo_root "CMakeLists.txt") -Raw
$version_match = [regex]::Match($cmake_text, 'project\([^\)]*VERSION\s+([0-9]+(\.[0-9]+)*)')
if (-not $version_match.Success) { throw "Could not find a VERSION in CMakeLists.txt's project() call." }
$project_version = $version_match.Groups[1].Value
$timestamp = Get-Date -Format "yyyyMMdd_HHmmss"
$variant = ""
if ($exe_name -ne "Lazuli") {
    $tail = $exe_name -replace '^Lazuli_', ''
    $variant = "_" + $tail.Substring(0, 1).ToUpper() + $tail.Substring(1)
}
$build_id = "$project_version.$timestamp$variant"

$log_path = Join-Path $log_dir "build_$timestamp.txt"
Start-Transcript -Path $log_path | Out-Null
Write-Host "Building $exe_name v$build_id ($Config)"
Write-Host "Source:            $repo_root"
Write-Host "Build (local):     $build_dir"

#4. find MSBuild, the VS-bundled cmake, the VS generator name and vcpkg,
#   reusing find_tools.bat so both build scripts discover tools the same way
$find_tools = Join-Path $PSScriptRoot "find_tools.bat"
$tool_env = & cmd.exe /d /c "call `"$find_tools`" >nul && set"
if ($LASTEXITCODE -ne 0) { throw "find_tools.bat could not locate the build tools -- run it directly to see why." }
$tools = @{}
foreach ($line in $tool_env) {
    if ($line -match '^(MSBUILD|VSGEN|VSINSTALL|CMAKE|VCPKG)=(.*)$') { $tools[$Matches[1]] = $Matches[2] }
}
Write-Host "Generator:         $($tools.VSGEN)"
Write-Host "MSBuild:           $($tools.MSBUILD)"

#5. stop if a copy of this exe that the build overwrites is running -- the
#   linker and the copy steps below cannot replace a running exe. A copy
#   running from anywhere else (for example a stable release folder) does
#   not block the build.
$exe_paths_overwritten = @(
    (Join-Path $build_dir "bin\$Config\$exe_name.exe")
    , (Join-Path $local_bin_dir "$exe_name.exe")
    , (Join-Path $repo_bin_dir "$exe_name.exe")
)
$running_all = Get-Process -Name $exe_name -ErrorAction SilentlyContinue
$running = $running_all | Where-Object {
    $exe_paths_overwritten -contains $_.Path
}
if ($running) {
    throw "$exe_name.exe is running from a folder this build overwrites (PID $($running.Id -join ', ')). Close it and re-run the build."
}

#6. configure CMake (only when the build folder is new, or -Reconfigure)
#  - the build folder is regenerable compile output outside the repository, so a
#    reconfigure starts it over from scratch
if ($Reconfigure -and (Test-Path $build_dir)) {
    Remove-Item -Recurse -Force $build_dir -Confirm:$false
}
#  - cmake prints informational lines (e.g. "Inside Lazuli.cmake") on stderr;
#    Windows PowerShell 5.1 would treat those as errors under "Stop", so
#    native tools run under "Continue" and are judged by their exit code
$ErrorActionPreference = "Continue"
if (-not (Test-Path (Join-Path $build_dir "Lazuli.sln"))) {
    Write-Host "Configuring CMake..."
    $cmake_args = @(
        $repo_root, "-G", $tools.VSGEN, "-A", "x64", "-B", $build_dir,
        "-DCMAKE_TOOLCHAIN_FILE=$($tools.VCPKG)\scripts\buildsystems\vcpkg.cmake",
        "-DVCPKG_TARGET_TRIPLET=$triplet",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DLAZULI_SKIP_TESTS=ON",
        "-DPROJ_DB_PATH=$($tools.VCPKG)\installed\$triplet\share\proj\proj.db",
        "-DLAZULI_OUTPUT_NAME=$exe_name"
    )
    if ($Static) {
        $bundle_path = Join-Path $build_dir "runtime_bundle.bin"
        $vcpkg_share_cfg = Join-Path $tools.VCPKG "installed\$triplet\share"
        & powershell -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "pack_runtime_bundle.ps1") `
            -VcpkgShareDir $vcpkg_share_cfg -OutputFile $bundle_path
        if ($LASTEXITCODE -ne 0) { throw "pack_runtime_bundle.ps1 failed." }
        # xtl is header-only, so one copy serves every triplet. When it is not
        # installed for the static triplet, stage the x64-windows copy in a
        # private overlay (headers + cmake config only) so no other dynamic
        # headers leak onto the static include path.
        if (-not (Test-Path (Join-Path $tools.VCPKG "installed\$triplet\share\xtl"))) {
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

#7. stamp the build ID into the generated header shown in the title bar
#   and printed by --version
"#pragma once`r`n#define LAZULI_BUILD_ID `"$build_id`"" |
    Set-Content (Join-Path $repo_root "src\build_stamp.hpp") -Encoding ASCII

#8. compile with MSBuild directly (not "cmake --build"; see build.bat)
Write-Host "Compiling..."
$rsp_path = Join-Path $env:TEMP "lazuli_msbuild_$timestamp.rsp"
@("/p:Configuration=$Config", "/p:Platform=x64", "/m", "/nologo", "/verbosity:minimal") |
    Set-Content $rsp_path -Encoding ASCII
& $tools.MSBUILD (Join-Path $build_dir "Lazuli.sln") "@$rsp_path"
$msbuild_exit = $LASTEXITCODE
Remove-Item $rsp_path -Force -ErrorAction SilentlyContinue
$ErrorActionPreference = "Stop"
if ($msbuild_exit -ne 0) { throw "MSBuild failed (exit code $msbuild_exit) -- see the output above." }

#9. put the runtime files Lazuli needs next to the exe
#  - PROJ database and settings, GDAL data folder
#  - Visual C++ runtime DLLs, so the folder runs on a machine without the
#    VC++ redistributable installed (newest numeric version folder only;
#    the "v14x" alias folders carry no CRT DLLs)
$release_dir = Join-Path $build_dir "bin\$Config"
$exe_path = Join-Path $release_dir "$exe_name.exe"
if (-not (Test-Path $exe_path)) { throw "Build did not produce $exe_path." }
if (-not $Static) {
    $vcpkg_share = Join-Path $tools.VCPKG "installed\$triplet\share"
    Copy-Item (Join-Path $vcpkg_share "proj\proj.db") $release_dir -Force
    Copy-Item (Join-Path $vcpkg_share "proj\proj.ini") $release_dir -Force
    Copy-BuildFolder (Join-Path $vcpkg_share "gdal") (Join-Path $release_dir "gdal-data")
    $redist_version_dir = Get-ChildItem (Join-Path $tools.VSINSTALL "VC\Redist\MSVC") -Directory |
        Where-Object { $_.Name -match '^\d' } | Sort-Object Name -Descending | Select-Object -First 1
    $crt_dirs = Get-ChildItem (Join-Path $redist_version_dir.FullName "x64") -Directory -Filter "Microsoft.VC1*.CRT"
    if (-not $crt_dirs) { throw "No Visual C++ runtime DLLs found under $($redist_version_dir.FullName)\x64." }
    foreach ($crt_dir in $crt_dirs) {
        Copy-Item (Join-Path $crt_dir.FullName "*.dll") $release_dir -Force
    }
}

#10. confirm the new exe reports this build's ID -- a mismatch means MSBuild
#    reported success without relinking, and the exe on disk is stale
$expected_version = "Lazuli v$build_id"
$reported_version = Get-ExeVersion $exe_path
if ($reported_version -ne $expected_version) {
    throw "Built exe reports '$reported_version' but expected '$expected_version' -- stale binary."
}
Write-Host "Version check OK:  $reported_version"

#10b. a static exe carries proj.db, proj.ini and gdal-data inside itself, so it is
#    shipped alone. Stage only the exe; the build folder may still hold loose
#    runtime files from earlier builds, and those must not be copied or zipped.
if ($Static) {
    $ship_dir = Join-Path $env:TEMP "lazuli_static_ship_$timestamp"
    New-Item -ItemType Directory -Path $ship_dir -Force | Out-Null
    Copy-Item $exe_path $ship_dir -Force
    $release_dir = $ship_dir
}

#11. copy the runnable build outside the repository, then into the repo's bin\
Invoke-WithRetry { Copy-BuildFolder $release_dir $local_bin_dir }
Invoke-WithRetry { Copy-BuildFolder $release_dir $repo_bin_dir }

#12. move earlier release zips to dist\archive\, then zip the new build
#    into dist\ (staged in a temp folder so session files are left out)
foreach ($dir_i in @($repo_dist_dir, $repo_archive_dir)) {
    if (-not (Test-Path $dir_i)) { New-Item -ItemType Directory -Path $dir_i | Out-Null }
}
Get-ChildItem $repo_dist_dir -Filter "*.zip" -File | ForEach-Object {
    Move-Item $_.FullName (Join-Path $repo_archive_dir $_.Name) -Force
    Write-Host "Archived previous zip: $($_.Name)"
}
$zip_name = "${exe_name}_v${build_id}_$Config.zip"
$zip_path = Join-Path $repo_dist_dir $zip_name
$stage_dir = Join-Path $env:TEMP "lazuli_release_stage_$timestamp"
Copy-BuildFolder $release_dir $stage_dir
Invoke-WithRetry { Compress-Archive -Path (Join-Path $stage_dir "*") -DestinationPath $zip_path -Force }

#13. check the zip holds every staged file, including the exe
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip_reader = [System.IO.Compression.ZipFile]::OpenRead($zip_path)
$zipped_names = $zip_reader.Entries | ForEach-Object { $_.FullName -replace '/', '\' }
$zip_reader.Dispose()
$staged_names = Get-ChildItem $stage_dir -Recurse -File |
    ForEach-Object { $_.FullName.Substring($stage_dir.Length + 1) }
$missing_names = $staged_names | Where-Object { $zipped_names -notcontains $_ }
if ($missing_names) { throw "Release zip is missing: $($missing_names -join ', ')" }
if ($zipped_names -notcontains "$exe_name.exe") { throw "Release zip has no $exe_name.exe." }
Remove-Item $stage_dir -Recurse -Force -ErrorAction SilentlyContinue

#14. report where everything went
$zip_mb = [math]::Round((Get-Item $zip_path).Length / 1MB, 1)
Write-Host ""
Write-Host "BUILD_OK  $reported_version"
Write-Host "Run (outside repo): $(Join-Path $local_bin_dir "$exe_name.exe")"
Write-Host "Copy in repo:      $(Join-Path $repo_bin_dir "$exe_name.exe")"
Write-Host "Release zip:       $zip_path ($zip_mb MB, $($staged_names.Count) files)"
Write-Host "Log:               $log_path"

#15. publish a GitHub release and keep only the newest $KeepReleases
if ($Release) {
    $gh = Get-Command gh -ErrorAction SilentlyContinue
    if (-not $gh) { throw "The GitHub command-line tool (gh) is not installed or not on PATH." }
    $release_tag = "v$build_id"
    $release_notes = "Lazuli $build_id (static single executable). See CHANGELOG.md for changes."

    # A. commit the build stamp and push, so the release points at the source it was built from
    & git -C $repo_root add src/build_stamp.hpp
    & git -C $repo_root commit -m "build: stamp release $build_id" -- src/build_stamp.hpp
    if ($LASTEXITCODE -ne 0) { throw "git commit of the build stamp failed." }
    & git -C $repo_root pull --rebase
    if ($LASTEXITCODE -ne 0) { throw "git pull --rebase failed before the push." }
    & git -C $repo_root push
    if ($LASTEXITCODE -ne 0) { throw "git push failed." }
    $release_commit = (& git -C $repo_root rev-parse HEAD)

    # B. create the release and upload the zip
    & gh release create $release_tag $zip_path --title "Lazuli $build_id" --notes $release_notes --target $release_commit
    if ($LASTEXITCODE -ne 0) { throw "gh release create failed." }

    # C. list releases newest first and delete those beyond the newest $KeepReleases
    $release_json = & gh release list --limit 200 --json tagName,createdAt
    $all_releases = $release_json | ConvertFrom-Json | Sort-Object createdAt -Descending
    $old_releases = $all_releases | Select-Object -Skip $KeepReleases
    foreach ($old_i in $old_releases) {
        Write-Host "Deleting old release $($old_i.tagName)"
        & gh release delete $old_i.tagName --yes --cleanup-tag
        if ($LASTEXITCODE -ne 0) { throw "gh release delete failed for $($old_i.tagName)." }
    }
    Write-Host "Published release $release_tag; kept the newest $KeepReleases."
}

Stop-Transcript | Out-Null
$build_lock.Dispose()
