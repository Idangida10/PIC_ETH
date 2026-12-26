@echo off
rem ---------------------------------------------------------------------------
rem PIC_ETH firmware - Windows command-line build (no make needed)
rem   build.bat          -> build\pic_eth.hex, build\pic_eth.elf, build\pic_eth.map
rem   build.bat clean    -> delete build\
rem Toolchain: MPLAB XC32 v5.10 + PIC32MZ-EF_DFP 1.5.173 (MPLAB X v6.30).
rem Set XC32_BIN / DFP before calling to use other install locations.
rem ---------------------------------------------------------------------------
setlocal enabledelayedexpansion
cd /d "%~dp0"

if "%XC32_BIN%"=="" set "XC32_BIN=C:\Program Files\Microchip\xc32\v5.10\bin"
if "%DFP%"==""      set "DFP=C:/Program Files/Microchip/MPLABX/v6.30/packs/Microchip/PIC32MZ-EF_DFP/1.5.173"
if "%OPT%"==""      set "OPT=-O1"

if /i "%1"=="clean" (
    if exist build rmdir /s /q build
    echo Cleaned.
    exit /b 0
)

if not exist "%XC32_BIN%\xc32-gcc.exe" (
    echo ERROR: XC32 not found in "%XC32_BIN%"
    exit /b 2
)
if not exist build mkdir build

set "SRCS="
for /r src %%f in (*.c) do set "SRCS=!SRCS! "%%f""

echo Compiling and linking...
"%XC32_BIN%\xc32-gcc.exe" -mprocessor=32MZ2048EFH064 "-mdfp=%DFP%" %OPT% -g ^
    -Wall -Wextra -Wno-unused-parameter -ffunction-sections -fdata-sections ^
    -Iinclude %SRCS% -o build\pic_eth.elf ^
    -Wl,--gc-sections,-Map=build\pic_eth.map,--report-mem
if errorlevel 1 (
    echo BUILD FAILED
    exit /b 1
)

"%XC32_BIN%\xc32-bin2hex.exe" build\pic_eth.elf
if errorlevel 1 exit /b 1
"%XC32_BIN%\xc32-size.exe" build\pic_eth.elf
echo.
echo OK: build\pic_eth.hex
exit /b 0
