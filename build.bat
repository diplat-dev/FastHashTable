@echo off
setlocal EnableExtensions

where python >NUL 2>NUL
if %ERRORLEVEL% EQU 0 (
    set "PYTHON_CMD=python"
) else (
    set "PYTHON_CMD=py -3"
)

%PYTHON_CMD% "%~dp0scripts\build_bench.py" %*
exit /b %ERRORLEVEL%
