@echo off
rem Builds QuickJX and runs every test suite on Windows: see test.ps1.
rem Usage: test.bat [step...]
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0test.ps1" %*
exit /b %ERRORLEVEL%
