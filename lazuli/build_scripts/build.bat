@echo off
REM Runs build.ps1. Usage: build.bat [Debug|Release|RelWithDebInfo|MinSizeRel]
REM (default Release). It only compiles; the build.ps1 at the top of the
REM repository puts Lazuli beside the FUSION2 tools and makes the zip.
SETLOCAL
SET "config=%~1"
IF "%config%"=="" SET "config=Release"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" -Config %config%
EXIT /B %ERRORLEVEL%
