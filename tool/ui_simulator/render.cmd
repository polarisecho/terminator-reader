@echo off
setlocal
pushd "%~dp0..\.."
set "UI_PYTHON=%USERPROFILE%\.cache\codex-runtimes\codex-primary-runtime\dependencies\python\python.exe"
if not exist "%UI_PYTHON%" set "UI_PYTHON=python"
"%UI_PYTHON%" "%~dp0run.py" %*
set "UI_RESULT=%ERRORLEVEL%"
popd
if not "%UI_RESULT%"=="0" pause
exit /b %UI_RESULT%
