@echo off
REM Builds the Release configuration. Kept for people who know this name; it
REM is the same as: build.bat Release
CALL "%~dp0build.bat" Release
EXIT /B %ERRORLEVEL%
