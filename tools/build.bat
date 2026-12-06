@echo off
rem Non-interactive build: configure if needed, then compile. Output in out\build\release, log in build-log.txt.
setlocal
cd /d "%~dp0.."
call "%~dp0env.bat" cmd /c "(if not exist out\build\release\build.ninja cmake --preset release) && cmake --build out\build\release" > build-log.txt 2>&1
if errorlevel 1 (echo BUILD FAILED, see build-log.txt & exit /b 1)
rem The exe takes a DLL older than itself, or one whose stamp names another exe, for stale and rebuilds it on start
rem (minutes). Ninja has just made both current, so the stamp goes and the DLL is marked newer than the exe.
if exist out\build\release\Riddick_built.txt del out\build\release\Riddick_built.txt
powershell -NoProfile -Command "(Get-Item 'out\build\release\Riddick.dll').LastWriteTime = Get-Date"
echo BUILD OK
