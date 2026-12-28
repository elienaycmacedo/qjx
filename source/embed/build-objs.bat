@echo off
rem quickjs-ng + quickts static linking: builds the 7 Win64 objects that Free Pascal links with {$L}.
rem Output in %OUT% (default: %TEMP%\wirch-qjsng-build):
rem   quickjs.obj, dtoa.obj, libregexp.obj, libunicode.obj,
rem   qts_shim.obj, qts_rt.obj, qts_int128.obj
setlocal enableextensions enabledelayedexpansion
pushd "%~dp0..\.."

where clang-cl >nul 2>nul
if errorlevel 1 (
    if exist "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" (
        call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
        set "PATH=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\Llvm\x64\bin;!PATH!"
    )
)
where clang-cl >nul 2>nul || (echo clang-cl not found on PATH & goto :fail)

set /p QTS_VERSION=<VERSION
if not defined OUT set "OUT=%TEMP%\wirch-qjsng-build"
if exist "%OUT%\*.obj" del /q "%OUT%\*.obj"
if not exist "%OUT%\check" mkdir "%OUT%\check"

set CFLAGS=/nologo /c /O2 /Gy- /Gw- /GF- /MD /Zl /GS- /W0 /clang:-std=gnu11 /Isource\engine /Isource\ts /FIsource\embed\qts_static.h -D_CRT_SECURE_NO_WARNINGS -D_NO_CRT_STDIO_INLINE -DWIN32_LEAN_AND_MEAN "-DCONFIG_VERSION=\"%QTS_VERSION%\""

set LRE_RENAME=-Dlre_realloc=wirch_qjs_lre_realloc -Dlre_check_stack_overflow=wirch_qjs_lre_check_stack_overflow -Dlre_check_timeout=wirch_qjs_lre_check_timeout -Dlre_hash_key=wirch_qjs_lre_hash_key
echo quickjs.c
clang-cl %CFLAGS% %LRE_RENAME% source\engine\quickjs.c /Fo"%OUT%\quickjs.obj" || goto :fail
for %%f in (libregexp libunicode dtoa) do (
    echo %%f.c
    clang-cl %CFLAGS% source\engine\%%f.c /Fo"%OUT%\%%f.obj" || goto :fail
)
echo qts_shim.c
clang-cl %CFLAGS% source\embed\qts_shim.c /Fo"%OUT%\qts_shim.obj" || goto :fail
echo qts_rt.c
clang-cl /nologo /c /O2 /Gy- /Gw- /GF- /Zl /GS- /W3 source\embed\qts_rt.c /Fo"%OUT%\qts_rt.obj" || goto :fail
echo qts_int128.c
clang-cl /nologo /c /O2 /Gy- /Gw- /GF- /Zl /GS- /W3 source\embed\qts_int128.c /Fo"%OUT%\qts_int128.obj" || goto :fail

rem unique section symbol names (required for the FPC internal COFF linker)
clang-cl /nologo /c /O2 /W3 -D_CRT_SECURE_NO_WARNINGS source\embed\qts_coffsym.c /Fo"%OUT%\check\qts_coffsym.obj" || goto :fail
clang-cl /nologo "%OUT%\check\qts_coffsym.obj" /Fe"%OUT%\check\qts_coffsym.exe" || goto :fail
for %%o in ("%OUT%\*.obj") do (
    "%OUT%\check\qts_coffsym.exe" "%%~fo" || goto :fail
)

set OBJS=
for %%o in ("%OUT%\*.obj") do (
    set OBJS=!OBJS! "%%~fo"
)

rem closure check: every symbol the objects need must be defined among them
clang-cl /nologo /c /O2 /Zl /GS- /W3 source\embed\qts_closure.c /Fo"%OUT%\check\qts_closure.obj" || goto :fail
set LINKER=link
where lld-link >nul 2>nul && set LINKER=lld-link
echo closure check (%LINKER%)
%LINKER% /nologo /dll /noentry /nodefaultlib /out:"%OUT%\closure-check.dll" %OBJS% "%OUT%\check\qts_closure.obj" > "%OUT%\closure-check.txt" 2>&1
set CLOSURE=%errorlevel%
del /q "%OUT%\closure-check.dll" "%OUT%\closure-check.lib" "%OUT%\closure-check.exp" 2>nul
if not "%CLOSURE%"=="0" (
    type "%OUT%\closure-check.txt"
    echo.
    echo closure check failed: the symbols above are missing
    goto :fail
)

echo.
echo built %OUT% (%QTS_VERSION%), closure check passed
popd
exit /b 0

:fail
echo build failed
popd
exit /b 1
