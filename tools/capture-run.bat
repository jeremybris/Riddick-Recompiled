@echo off
rem Starts the game with diagnostics on. In the game, press F3 to save the frame being drawn (and every thread's stack)
rem under out\build\release\capture; the log is out\build\release\logs\riddick.log.
set XBE_VERBOSE=1
set XBE_CAPTURE_DIR=capture
cd /d "%~dp0..\out\build\release"
if exist capture rmdir /s /q capture
start "" Riddick.exe
