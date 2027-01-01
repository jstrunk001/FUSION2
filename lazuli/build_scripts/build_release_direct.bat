@echo off
REM Cross-machine MSBuild discovery (LAZULI_MSBUILD overrides).
CALL "%~dp0find_tools.bat"
IF ERRORLEVEL 1 (
    echo Build aborted: tool discovery failed.
    exit /b 1
)
SET SLN=%~dp0..\build\Lazuli.sln
SET LOGFILE=%~dp0logs\msbuild_release.txt
SET EXE=%~dp0..\build\bin\Release\Lazuli.exe
SET OUT=%~dp0..\build\bin\Release\Lazuli_1.exe

REM Ensure logs dir exists (silent no-op without it).
mkdir "%~dp0logs" 2>nul

echo Build started: %date% %time% > "%LOGFILE%"

REM Write an MSBuild response file to avoid git-bash slash mangling
SET RSP=%TEMP%\lazuli_msbuild.rsp
echo /p:Configuration=Release > "%RSP%"
echo /p:Platform=x64 >> "%RSP%"
echo /m >> "%RSP%"
echo /nologo >> "%RSP%"
echo /verbosity:minimal >> "%RSP%"

"%MSBUILD%" "%SLN%" @"%RSP%" >> "%LOGFILE%" 2>&1
SET RESULT=%ERRORLEVEL%
DEL "%RSP%" 2>nul

echo MSBuild exit: %RESULT% >> "%LOGFILE%"

IF %RESULT% EQU 0 (
    COPY /Y "%EXE%" "%OUT%" >> "%LOGFILE%" 2>&1
    echo BUILD_OK >> "%LOGFILE%"
    echo Build succeeded. Output: %OUT%
) ELSE (
    echo BUILD_FAILED >> "%LOGFILE%"
    echo Build FAILED. See log.
)
exit /b %RESULT%
