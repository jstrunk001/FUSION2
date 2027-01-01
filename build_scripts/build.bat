@echo off
SETLOCAL ENABLEDELAYEDEXPANSION
REM ============================================================
REM  Lazuli build script
REM  Usage: build.bat [Debug|Release|RelWithDebInfo]
REM  Default config: Debug
REM  Output: build_scripts\logs\build_YYYYMMDD_HHMMSS.txt
REM
REM  IMPORTANT: Uses MSBuild directly ÃƒÂ¢Ã¢â€šÂ¬Ã¢â‚¬Â do NOT replace with
REM  "cmake --build". cmake --build reads CMakeCache.txt which
REM  may point to Ninja (broken when worktrees run cmake), and
REM  git-bash mangles /p: flags passed through cmake.
REM ============================================================

REM Derive repo root from location of this script (works in any worktree)
SET lazuli=%~dp0..
SET triplet=x64-windows

REM Discover MSBuild / vcvarsall / VS generator / vcpkg root.
REM Honors LAZULI_MSBUILD / LAZULI_VCVARSALL / LAZULI_VSGEN / LAZULI_VCPKG env overrides
REM so a machine with a non-standard install can still build.
CALL "%~dp0find_tools.bat"
IF ERRORLEVEL 1 (
    ECHO Build aborted: tool discovery failed.
    ENDLOCAL & exit /b 1
)
SET vcpkg=%VCPKG%
SET config=%1
IF "!config!"=="" SET config=Debug

FOR /f "usebackq" %%I IN (`powershell -NoProfile -Command "Get-Date -Format 'yyyyMMdd_HHmmss'"`) DO SET timestamp=%%I
IF "!timestamp!"=="" SET timestamp=unknown
SET buildid=1.0.!timestamp!
REM Ensure the logs directory exists. If missing, every subsequent
REM `> "!logfile!"` redirect emits "system cannot find the path specified"
REM AND `CALL :doBuild >> "!logfile!" 2>&1` is silently skipped by cmd,
REM so the script falls through to "Build succeeded" without actually
REM building anything. mkdir -p equivalent: 2>nul suppresses the error
REM if the directory already exists.
mkdir "%~dp0logs" 2>nul
SET logfile=!lazuli!\build_scripts\logs\build_!timestamp!.txt
SET exepath=!lazuli!\build\bin\!config!\Lazuli.exe
SET archivedir=!lazuli!\build_scripts\archive
SET binroot=!lazuli!\build\bin
SET releasedir=!lazuli!\build\bin\!config!
SET zipname=Lazuli_v!buildid!_release.zip
SET zippath=!binroot!\!zipname!

ECHO Build started: %date% %time% > "!logfile!"
ECHO Config: !config! >> "!logfile!"
ECHO Build ID: !buildid! >> "!logfile!"
ECHO. >> "!logfile!"

REM --- Step 1: Archive the current (pre-build) exe before anything else.
REM             This copy succeeds even when Lazuli is running because we are
REM             copying FROM the exe, not writing TO it.
IF EXIST "!exepath!" (
    mkdir "!archivedir!" 2>nul
    COPY "!exepath!" "!archivedir!\Lazuli_!buildid!_prev.exe" >nul 2>&1
    IF !ERRORLEVEL! EQU 0 (
        ECHO [archive] Previous exe archived to Lazuli_!buildid!_prev.exe >> "!logfile!"
    ) ELSE (
        ECHO [archive] WARNING: Could not archive previous exe. >> "!logfile!"
    )
)

REM --- Step 2: Check if the exe is locked (app is running).
REM             If locked, the linker will fail with LNK1168.
REM             STOP and tell the user ÃƒÂ¢Ã¢â€šÂ¬Ã¢â‚¬Â do not proceed silently.
SET exeLocked=0
IF EXIST "!exepath!" (
    DEL /F "!exepath!" >nul 2>&1
    IF !ERRORLEVEL! NEQ 0 (
        SET exeLocked=1
        ECHO [lock-check] ERROR: Lazuli.exe is in use ^(application is running^). >> "!logfile!"
        ECHO BUILD_BLOCKED_EXE_LOCKED >> "!logfile!"
        ECHO.
        ECHO ERROR: Lazuli.exe is currently running and cannot be overwritten.
        ECHO Please close the application, then re-run build.bat.
        ECHO If you need a parallel build, specify a different output name or use Release config.
        ECHO.
        ENDLOCAL & exit /b 2
    ) ELSE (
        ECHO [lock-check] Lazuli.exe is not in use. Proceeding with build. >> "!logfile!"
    )
)

REM Run the actual build inside a subroutine so all its output is captured
CALL :doBuild >> "!logfile!" 2>&1
SET buildresult=!ERRORLEVEL!

IF !buildresult! NEQ 0 (
    ECHO BUILD_FAILED >> "!logfile!"
    ECHO Build FAILED. See: !logfile!
    ENDLOCAL & exit /b 1
)
ECHO BUILD_OK >> "!logfile!"

REM --- Step 3: Archive the FRESH build exe with build ID in the filename.
IF EXIST "!exepath!" (
    mkdir "!archivedir!" 2>nul
    COPY "!exepath!" "!archivedir!\Lazuli_!buildid!.exe" >nul 2>&1
    IF !ERRORLEVEL! EQU 0 (
        ECHO [archive] Fresh build archived to Lazuli_!buildid!.exe >> "!logfile!"
        ECHO [archive] Fresh build archived: Lazuli_!buildid!.exe
    ) ELSE (
        ECHO [archive] WARNING: Could not archive fresh build. >> "!logfile!"
    )
) ELSE (
    ECHO [archive] WARNING: Lazuli.exe not found ÃƒÂ¢Ã¢â€šÂ¬Ã¢â‚¬Â archive skipped. >> "!logfile!"
)

REM --- Step 3b: Rotate any existing zip(s) in build\bin\ into the archive,
REM             then package a FRESH release zip into build\bin\. The zip is a
REM             REQUIRED deployment artifact ÃƒÂ¢Ã¢â€šÂ¬Ã¢â‚¬Â if it is missing, treat the
REM             build as failed even when MSBuild returned 0.
mkdir "!archivedir!" 2>nul
IF EXIST "!binroot!\*.zip" (
    FOR %%Z IN ("!binroot!\*.zip") DO (
        MOVE /Y "%%~fZ" "!archivedir!\%%~nxZ" >nul 2>&1
        IF !ERRORLEVEL! EQU 0 (
            ECHO [rotate] Moved %%~nxZ to archive >> "!logfile!"
        ) ELSE (
            ECHO [rotate] WARNING: Could not move %%~nxZ >> "!logfile!"
        )
    )
)
IF EXIST "!releasedir!\Lazuli.exe" (
    ECHO [release] Staging release zip: !zipname! >> "!logfile!"
    powershell -NoProfile -Command ^
        "$stage = Join-Path $env:TEMP ('lazuli_release_stage_' + (Get-Date -Format yyyyMMdd_HHmmss));" ^
        "New-Item $stage -ItemType Directory -Force | Out-Null;" ^
        "$session = @('imgui.ini','lazulirecent.ini','lazulirecent.ini.bak');" ^
        "Get-ChildItem '!releasedir!' | Where-Object { $_.Extension -ne '.bak' -and $_.Name -notin $session } | ForEach-Object {" ^
        "  try { Copy-Item $_.FullName $stage -Recurse -Force -ErrorAction Stop } catch { Write-Warning ('[zip-stage] Skipped (locked): ' + $_.Name) }" ^
        "};" ^
        "Compress-Archive -Path (Join-Path $stage '*') -DestinationPath '!zippath!' -Force;" ^
        "Remove-Item $stage -Recurse -Force -ErrorAction SilentlyContinue" >> "!logfile!" 2>&1
    IF EXIST "!zippath!" (
        ECHO [release] Zip: !zippath!
        ECHO [release] Zip written: !zippath! >> "!logfile!"
    ) ELSE (
        ECHO [release] ERROR: release zip was NOT produced at !zippath!
        ECHO [release] ERROR: release zip was NOT produced at !zippath! >> "!logfile!"
        ECHO BUILD_FAILED_NO_ZIP >> "!logfile!"
        ENDLOCAL & exit /b 3
    )
) ELSE (
    ECHO [release] WARNING: release dir missing or exe not found ÃƒÂ¢Ã¢â€šÂ¬Ã¢â‚¬Â zip skipped. >> "!logfile!"
)

REM --- Step 4: Verify the build version by running --version
REM             The build stamps LAZULI_BUILD_ID into build_stamp.hpp BEFORE MSBuild.
REM             If the produced exe reports a different version, MSBuild silently
REM             produced no fresh binary (or the exe was somehow not relinked) and
REM             we MUST NOT report success. Empty output is also a failure.
SET expectedver=Lazuli v!buildid!
IF NOT EXIST "!exepath!" (
    ECHO [version-check] ERROR: Lazuli.exe not found at !exepath! after build. >> "!logfile!"
    ECHO BUILD_FAILED_NO_EXE >> "!logfile!"
    ECHO ERROR: Lazuli.exe not found after build. See: !logfile!
    ENDLOCAL & exit /b 4
)
SET gotver=
FOR /f "usebackq delims=" %%V IN (`"!exepath!" --version 2^>nul`) DO SET gotver=%%V
IF "!gotver!"=="" (
    ECHO [version-check] ERROR: --version returned no output from !exepath!. >> "!logfile!"
    ECHO BUILD_FAILED_VERSION_EMPTY >> "!logfile!"
    ECHO ERROR: --version returned no output. See: !logfile!
    ENDLOCAL & exit /b 4
)
ECHO [version-check] Reported: !gotver! >> "!logfile!"
ECHO [version-check] Expected: !expectedver! >> "!logfile!"
IF /I NOT "!gotver!"=="!expectedver!" (
    ECHO [version-check] ERROR: stamped buildid not present in built exe. >> "!logfile!"
    ECHO [version-check] MSBuild reported success but the binary on disk is stale. >> "!logfile!"
    ECHO BUILD_FAILED_STALE_EXE >> "!logfile!"
    ECHO ERROR: Built exe reports "!gotver!" but expected "!expectedver!".
    ECHO ERROR: MSBuild succeeded but produced no fresh binary. See: !logfile!
    ENDLOCAL & exit /b 4
)
ECHO [version-check] !gotver!

ECHO Build succeeded: !logfile!
ENDLOCAL & exit /b 0

:doBuild
REM --- Configure if needed ---
IF NOT EXIST "%lazuli%\build\Lazuli.sln" (
    ECHO [configure] CMake configuring with Visual Studio generator...
    mkdir "%lazuli%\build" 2>nul
    mkdir "%lazuli%\build\bin\%config%" 2>nul
    COPY "%vcpkg%\installed\%triplet%\share\proj\proj.db" "%lazuli%\build\bin\%config%\proj.db" >nul 2>&1
    COPY "%vcpkg%\installed\%triplet%\share\proj\proj.ini" "%lazuli%\build\bin\%config%\proj.ini" >nul 2>&1
    xcopy /E /I /Y /Q "%vcpkg%\installed\%triplet%\share\gdal" "%lazuli%\build\bin\%config%\gdal-data" >nul 2>&1
    "%CMAKE%" "%lazuli%" -G "%VSGEN%" -A x64 -B "%lazuli%\build" ^
        -DCMAKE_TOOLCHAIN_FILE="%vcpkg%\scripts\buildsystems\vcpkg.cmake" ^
        -DVCPKG_TARGET_TRIPLET=%triplet% ^
        -DLAZULI_SKIP_TESTS=ON ^
        -DPROJ_DB_PATH="%vcpkg%\installed\%triplet%\share\proj\proj.db"
    IF errorlevel 1 (
        ECHO CMAKE_CONFIGURE_FAILED
        exit /b 1
    )
    ECHO CMAKE_CONFIGURE_OK
) ELSE (
    ECHO [configure] Skipped ^(Lazuli.sln exists^)
)

REM Always ensure runtime data files are present next to the exe
mkdir "%lazuli%\build\bin\%config%" 2>nul
COPY "%vcpkg%\installed\%triplet%\share\proj\proj.db" "%lazuli%\build\bin\%config%\proj.db" >nul 2>&1
COPY "%vcpkg%\installed\%triplet%\share\proj\proj.ini" "%lazuli%\build\bin\%config%\proj.ini" >nul 2>&1
xcopy /E /I /Y /Q "%vcpkg%\installed\%triplet%\share\gdal" "%lazuli%\build\bin\%config%\gdal-data" >nul 2>&1

REM --- Copy VC++ runtime DLLs for app-local deployment ---
REM Enumerate the MSVC redist version folder dynamically so this survives VS updates.
REM VSINSTALL was set by find_tools.bat to the active VS installation root.
SET VC_REDIST_BASE=%VSINSTALL%\VC\Redist\MSVC
FOR /D %%V IN ("%VC_REDIST_BASE%\*") DO (
    FOR /D %%C IN ("%%V\x64\Microsoft.VC1*.CRT") DO (
        xcopy /Y /Q "%%C\*.dll" "%lazuli%\build\bin\%config%\" >nul 2>&1
        ECHO [runtime] VC++ CRT DLLs copied from %%~nxC ^(%%~nxV^)
    )
)

REM Stamp the build ID into a generated header so it appears in the title bar
ECHO #pragma once > "%lazuli%\src\build_stamp.hpp"
ECHO #define LAZULI_BUILD_ID "%buildid%" >> "%lazuli%\src\build_stamp.hpp"

REM --- Build via MSBuild directly (NOT cmake --build) ---
REM Write flags to a response file to prevent git-bash from mangling /p: /m /nologo
SET RSP=%TEMP%\lazuli_msbuild_%config%.rsp
ECHO /p:Configuration=%config% > "%RSP%"
ECHO /p:Platform=x64 >> "%RSP%"
ECHO /m >> "%RSP%"
ECHO /nologo >> "%RSP%"
ECHO /verbosity:minimal >> "%RSP%"

ECHO [build] Building %config% (build ID: %buildid%) via MSBuild...
"%MSBUILD%" "%lazuli%\build\Lazuli.sln" @"%RSP%"
SET msbuildresult=%ERRORLEVEL%
DEL "%RSP%" 2>nul
exit /b %msbuildresult%
