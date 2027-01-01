@echo off
REM Starts the Release build folder over and builds again. Use it when the
REM build folder no longer matches the source.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" -Reconfigure
EXIT /B %ERRORLEVEL%
