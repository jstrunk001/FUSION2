@echo off
REM Configures a dynamic (non-static) Lazuli build in .\build, copying the PROJ
REM files next to where the executable will be built.
REM Set VCPKG_ROOT to your vcpkg folder before running (for example, set VCPKG_ROOT=C:\vcpkg).
REM Run this file from the repository folder.

IF NOT DEFINED VCPKG_ROOT (
    ECHO VCPKG_ROOT is not set. Set it to your vcpkg folder and run this file again.
    EXIT /B 1
)
SET "vcpkg=%VCPKG_ROOT%"
SET "lazuli=%~dp0"
IF "%lazuli:~-1%"=="\" SET "lazuli=%lazuli:~0,-1%"
SET triplet=x64-windows

RMDIR /S /Q "%lazuli%\build"
mkdir "%lazuli%\build"
pushd "%lazuli%\build"

FOR %%C IN (Release Debug RelWithDebInfo MinSizeRel) DO (
    mkdir bin\%%C
    COPY "%vcpkg%\installed\%triplet%\share\proj\proj.db" bin\%%C\proj.db
    COPY "%vcpkg%\installed\%triplet%\share\proj\proj.ini" bin\%%C\proj.ini
)

cmake "%lazuli%" -DCMAKE_TOOLCHAIN_FILE="%vcpkg%\scripts\buildsystems\vcpkg.cmake" -DVCPKG_TARGET_TRIPLET=%triplet%
popd
