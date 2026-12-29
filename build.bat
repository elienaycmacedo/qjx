@echo off
rem Runs `zig build` with Zig 0.17.1: the zig on the PATH when it is that version, otherwise one
rem downloaded once to output\tmp\ (the PyPI wheel of Zig, checked by its SHA-256). The arguments
rem go to zig build as they are:
rem
rem   build.bat                  qjts, qjtx and tuxpo, into output\bin\
rem   build.bat test             every test suite, with a log in output\log\
rem   build.bat test -- engine   some of them (see build.zig for the steps)
rem
rem The download uses curl, certutil and tar, which Windows 10 and later ship.
setlocal
cd /d "%~dp0"

set ZIG_VERSION=0.17.1
set URL=https://files.pythonhosted.org/packages/c8/6c/2013114fa780f0cf490cdc98bdd5bf7dce706a5dbd86e50ec4132cf7d4b1/ziglang-0.17.1-py3-none-win_amd64.whl
set SHA256=69c3dfc3aff6a297ec4017aa904782c0e450eb988982d7f675d83edce27526fb

set ZIG=
for /f "delims=" %%v in ('zig version 2^>nul') do if "%%v"=="%ZIG_VERSION%" set ZIG=zig
if defined ZIG goto run

set DIR=output\tmp\zig-%ZIG_VERSION%
set ZIG=%DIR%\ziglang\zig.exe
if exist "%ZIG%" goto run
echo build.bat: downloading Zig %ZIG_VERSION% to %DIR%
if not exist "%DIR%" mkdir "%DIR%"
curl -fsSL --retry 3 -o "%DIR%\zig.whl.part" "%URL%" || goto fail
set HASH=
for /f "skip=1 delims=" %%h in ('certutil -hashfile "%DIR%\zig.whl.part" SHA256') do if not defined HASH set "HASH=%%h"
set "HASH=%HASH: =%"
if /i not "%HASH%"=="%SHA256%" (
    echo build.bat: the Zig download has the wrong SHA-256
    del "%DIR%\zig.whl.part"
    goto fail
)
move /y "%DIR%\zig.whl.part" "%DIR%\zig.zip" >nul
tar -xf "%DIR%\zig.zip" -C "%DIR%" || goto fail
del "%DIR%\zig.zip"

:run
rem for suites/run.js
set TUXPO_ZIG=%ZIG%
"%ZIG%" build %*
exit /b %errorlevel%

:fail
exit /b 1
