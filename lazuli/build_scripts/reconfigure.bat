@echo off
REM Reconfigure cmake from scratch using Visual Studio generator.
REM Run this whenever the build directory gets out of sync with the source tree
REM (e.g. after worktree cmake runs pollute the shared build/ folder).

SET lazuli=%~dp0..
SET triplet=x64-windows
SET builddir=%lazuli%\build
SET LOGFILE=%~dp0logs\reconfigure.txt

REM Ensure logs dir exists (silent no-op without it).
mkdir "%~dp0logs" 2>nul

REM Cross-machine discovery: honors LAZULI_MSBUILD / LAZULI_VCVARSALL / LAZULI_VSGEN / LAZULI_CMAKE / LAZULI_VCPKG overrides.
CALL "%~dp0find_tools.bat"
IF ERRORLEVEL 1 (
    echo Reconfigure aborted: tool discovery failed.
    exit /b 1
)
SET vcpkg=%VCPKG%

call "%VCVARSALL%" x64 > "%LOGFILE%" 2>&1

echo Deleting CMakeCache.txt and CMakeFiles... >> "%LOGFILE%"
DEL /F "%builddir%\CMakeCache.txt" >> "%LOGFILE%" 2>&1
RMDIR /S /Q "%builddir%\CMakeFiles" >> "%LOGFILE%" 2>&1

echo Reconfiguring with Visual Studio generator... >> "%LOGFILE%"
"%CMAKE%" "%lazuli%" ^
  -G "%VSGEN%" ^
  -A x64 ^
  -B "%builddir%" ^
  -DCMAKE_TOOLCHAIN_FILE="%vcpkg%\scripts\buildsystems\vcpkg.cmake" ^
  -DVCPKG_TARGET_TRIPLET=%triplet% ^
  -DLAZULI_SKIP_TESTS=ON ^
  -DPROJ_DB_PATH="%vcpkg%\installed\%triplet%\share\proj\proj.db" ^
  >> "%LOGFILE%" 2>&1

IF %ERRORLEVEL% EQU 0 (
    echo CMAKE_CONFIGURE_OK >> "%LOGFILE%"
    echo Reconfigure succeeded. See: %LOGFILE%
) ELSE (
    echo CMAKE_CONFIGURE_FAILED >> "%LOGFILE%"
    echo Reconfigure FAILED. See: %LOGFILE%
)
exit /b %ERRORLEVEL%
