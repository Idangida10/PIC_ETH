@echo off
rem build_dll.bat - builds pic_eth.dll (x64 here, x86 in x86\) and example_c.exe with Microsoft C/C++.
rem Needs Visual Studio 2017 or newer (or the Build Tools) with "Desktop development with C++".
rem Object files go to %TEMP%\pic_eth_dll_build, so this folder only receives the results.
setlocal
set "HERE=%~dp0"
set "WORK=%TEMP%\pic_eth_dll_build"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo vswhere.exe not found: install Visual Studio or the Build Tools with the C++ workload.
  exit /b 1
)
set "VS="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (
  echo No Visual Studio with the C++ tools was found.
  exit /b 1
)
rem The newest MSVC toolset that has the static C runtime for x64 and x86 (a toolset can be partly installed).
set "VCVER="
for /f "delims=" %%v in ('dir /b /ad /o-n "%VS%\VC\Tools\MSVC"') do (
  if not defined VCVER if exist "%VS%\VC\Tools\MSVC\%%v\lib\x64\libcmt.lib" if exist "%VS%\VC\Tools\MSVC\%%v\lib\x86\libcmt.lib" if exist "%VS%\VC\Tools\MSVC\%%v\bin\Hostx64\x86\cl.exe" set "VCVER=%%v"
)
if not defined VCVER (
  echo No MSVC toolset with the x64 and x86 libraries was found in %VS%.
  exit /b 1
)
echo Visual Studio: %VS%, MSVC %VCVER%
call :build x64 x64 "%HERE%" || exit /b 1
call :build x64_x86 x86 "%HERE%x86\" || exit /b 1
echo.
echo Built: %HERE%pic_eth.dll, pic_eth.lib, example_c.exe (x64) and %HERE%x86\ (x86)
exit /b 0

:build
setlocal
set "VCARCH=%~1"
set "ARCH=%~2"
set "DEST=%~3"
set "T=%WORK%\%ARCH%"
if exist "%T%" rd /s /q "%T%"
mkdir "%T%" || exit /b 1
if not exist "%DEST%" mkdir "%DEST%"
call "%VS%\VC\Auxiliary\Build\vcvarsall.bat" %VCARCH% -vcvars_ver=%VCVER% >nul || exit /b 1
echo --- %ARCH%
rc /nologo /fo "%T%\pic_eth_dll.res" "%HERE%src\pic_eth_dll.rc" || exit /b 1
cl /nologo /O2 /W4 /MT /LD /I "%HERE%." /Fo"%T%\\" "%HERE%src\pic_eth_dll.c" "%T%\pic_eth_dll.res" /Fe"%T%\pic_eth.dll" /link /DEF:"%HERE%pic_eth.def" /IMPLIB:"%T%\pic_eth.lib" ws2_32.lib || exit /b 1
cl /nologo /O2 /W4 /MT /I "%HERE%." /Fo"%T%\\" "%HERE%examples\example_c.c" "%T%\pic_eth.lib" /Fe"%T%\example_c.exe" || exit /b 1
copy /y "%T%\pic_eth.dll" "%DEST%" >nul || exit /b 1
copy /y "%T%\pic_eth.lib" "%DEST%" >nul || exit /b 1
copy /y "%T%\example_c.exe" "%DEST%" >nul || exit /b 1
endlocal & exit /b 0
