@echo off
setlocal
if not exist "%~dp0output\index.html" (
    call "%~dp0render.cmd"
    if errorlevel 1 exit /b 1
)
start "" "%~dp0output\index.html"
