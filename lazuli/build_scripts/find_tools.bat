@echo off
REM ============================================================
REM  find_tools.bat - cross-machine build tool discovery
REM
REM  Sets in caller's environment:
REM    MSBUILD    full path to MSBuild.exe (x64)
REM    VCVARSALL  full path to vcvarsall.bat
REM    VSGEN      CMake generator string for current VS install
REM    VSINSTALL  VS installation root
REM    CMAKE      full path to the VS-bundled cmake.exe (matches VSGEN)
REM    VCPKG      vcpkg root (LAZULI_VCPKG, else VCPKG_ROOT, else %SystemDrive%\vcpkg)
REM
REM  Env overrides (set BEFORE invoking):
REM    LAZULI_MSBUILD, LAZULI_VCVARSALL, LAZULI_VSGEN, LAZULI_CMAKE, LAZULI_VCPKG
REM
REM  Implementation notes:
REM   - Uses its own SETLOCAL/ENDLOCAL so the caller's
REM     DELAYEDEXPANSION state does not affect parsing here.
REM   - Avoids parenthesized blocks containing %VSWHERE% (the
REM     "(x86)" segment confuses cmd's paren matcher).
REM   - Final values exported via the standard
REM     "ENDLOCAL & SET" idiom: percent expansion happens at
REM     parse time of that single line, then ENDLOCAL pops the
REM     scope, then SET runs in the caller's scope with the
REM     captured values.
REM ============================================================

SETLOCAL

SET "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
SET "VS_TMP=%TEMP%\lazuli_vswhere_%RANDOM%_%RANDOM%.txt"

REM --- VCPKG ---
IF DEFINED LAZULI_VCPKG GOTO vcpkg_env
SET "_VCPKG=%SystemDrive%\vcpkg"
IF DEFINED VCPKG_ROOT SET "_VCPKG=%VCPKG_ROOT%"
GOTO vcpkg_done
:vcpkg_env
SET "_VCPKG=%LAZULI_VCPKG%"
:vcpkg_done

REM --- Discover VS install path + version ---
SET "_VSINSTALL="
SET "_VSVERSION="
SET "_VSMAJOR="

IF NOT EXIST "%VSWHERE%" GOTO discover_done

REM Filter to installs that actually carry MSBuild + the C++ workload, otherwise
REM vswhere -latest happily returns SSMS 21 or similar non-VS products that now
REM also register themselves with the VS Installer.
"%VSWHERE%" -latest -prerelease -products * -requires Microsoft.Component.MSBuild Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath > "%VS_TMP%" 2>nul
SET /P _VSINSTALL=<"%VS_TMP%"
"%VSWHERE%" -latest -prerelease -products * -requires Microsoft.Component.MSBuild Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationVersion > "%VS_TMP%" 2>nul
SET /P _VSVERSION=<"%VS_TMP%"
DEL /F /Q "%VS_TMP%" >nul 2>&1

IF NOT DEFINED _VSVERSION GOTO discover_done
FOR /F "tokens=1 delims=." %%I IN ("%_VSVERSION%") DO SET "_VSMAJOR=%%I"
:discover_done

REM --- MSBUILD ---
IF DEFINED LAZULI_MSBUILD GOTO msbuild_env
IF DEFINED _VSINSTALL SET "_MSBUILD=%_VSINSTALL%\MSBuild\Current\Bin\amd64\MSBuild.exe"
GOTO msbuild_check
:msbuild_env
SET "_MSBUILD=%LAZULI_MSBUILD%"
:msbuild_check
IF NOT DEFINED _MSBUILD GOTO msbuild_missing
IF NOT EXIST "%_MSBUILD%" GOTO msbuild_missing
GOTO msbuild_done
:msbuild_missing
ECHO [find_tools] ERROR: could not locate MSBuild.exe.
ECHO [find_tools]        Tried: "%_MSBUILD%"
ECHO [find_tools]        Set LAZULI_MSBUILD to override.
ENDLOCAL
EXIT /B 1
:msbuild_done

REM --- VCVARSALL ---
IF DEFINED LAZULI_VCVARSALL GOTO vcvars_env
IF DEFINED _VSINSTALL SET "_VCVARSALL=%_VSINSTALL%\VC\Auxiliary\Build\vcvarsall.bat"
GOTO vcvars_done
:vcvars_env
SET "_VCVARSALL=%LAZULI_VCVARSALL%"
:vcvars_done

REM --- VSGEN ---
IF DEFINED LAZULI_VSGEN GOTO vsgen_env
IF "%_VSMAJOR%"=="15" SET "_VSGEN=Visual Studio 15 2017"
IF "%_VSMAJOR%"=="16" SET "_VSGEN=Visual Studio 16 2019"
IF "%_VSMAJOR%"=="17" SET "_VSGEN=Visual Studio 17 2022"
IF "%_VSMAJOR%"=="18" SET "_VSGEN=Visual Studio 18 2026"
IF DEFINED _VSGEN GOTO vsgen_done
ECHO [find_tools] WARNING: unrecognized VS major version "%_VSMAJOR%". Defaulting to "Visual Studio 17 2022".
SET "_VSGEN=Visual Studio 17 2022"
GOTO vsgen_done
:vsgen_env
SET "_VSGEN=%LAZULI_VSGEN%"
:vsgen_done

REM --- CMAKE ---
REM The VS-bundled cmake is the only cmake guaranteed to know the matching
REM "Visual Studio NN YYYY" generator name. vcpkg's bundled cmake (3.31.10
REM as of this writing) does not know "Visual Studio 18 2026", so we must
REM not fall back to it. Outside a Developer Command Prompt, plain `cmake`
REM is typically not on PATH at all, which silently fails the configure
REM step. Discover the VS-bundled one explicitly.
IF DEFINED LAZULI_CMAKE GOTO cmake_env
IF DEFINED _VSINSTALL SET "_CMAKE=%_VSINSTALL%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
GOTO cmake_check
:cmake_env
SET "_CMAKE=%LAZULI_CMAKE%"
:cmake_check
IF NOT DEFINED _CMAKE GOTO cmake_missing
IF NOT EXIST "%_CMAKE%" GOTO cmake_missing
GOTO cmake_done
:cmake_missing
ECHO [find_tools] ERROR: could not locate cmake.exe.
ECHO [find_tools]        Tried: "%_CMAKE%"
ECHO [find_tools]        Set LAZULI_CMAKE to override.
ENDLOCAL
EXIT /B 1
:cmake_done

REM --- Export to caller scope via ENDLOCAL & SET ---
ENDLOCAL & SET "MSBUILD=%_MSBUILD%" & SET "VCVARSALL=%_VCVARSALL%" & SET "VSGEN=%_VSGEN%" & SET "VSINSTALL=%_VSINSTALL%" & SET "CMAKE=%_CMAKE%" & SET "VCPKG=%_VCPKG%"
EXIT /B 0
