#!/usr/bin/env bash
# -----------------------------------------------------------------------------
# PIC_ETH firmware - build from WSL / Linux / Git Bash without make.
#   ./build.sh          -> build/pic_eth.hex (+ .elf, .map), sizes
#   ./build.sh clean
# Uses the Windows XC32 v5.10 install through /mnt/c when run from WSL.
# Note (WSL): build inside the Windows file system (this folder is on C:),
# the Windows linker cannot write into the WSL file system (\\wsl$ paths).
# -----------------------------------------------------------------------------
set -euo pipefail
cd "$(dirname "$0")"

if [[ "${1:-}" == "clean" ]]; then rm -rf build; echo "Cleaned."; exit 0; fi

if [[ -z "${XC32_BIN:-}" ]]; then
    if [[ -x "/mnt/c/Program Files/Microchip/xc32/v5.10/bin/xc32-gcc.exe" ]]; then
        XC32_BIN="/mnt/c/Program Files/Microchip/xc32/v5.10/bin"
    else
        XC32_BIN="C:/Program Files/Microchip/xc32/v5.10/bin"
    fi
fi
EXE="${EXE-.exe}"
DFP="${DFP:-C:/Program Files/Microchip/MPLABX/v6.30/packs/Microchip/PIC32MZ-EF_DFP/1.5.173}"
OPT="${OPT:--O1}"

mkdir -p build
mapfile -t SRCS < <(find src -name '*.c' | sort)

echo "Compiling and linking ${#SRCS[@]} files..."
rm -f build/pic_eth.elf build/pic_eth.hex
set +e
"$XC32_BIN/xc32-gcc$EXE" -mprocessor=32MZ2048EFH064 "-mdfp=$DFP" $OPT -g \
    -Wall -Wextra -Wno-unused-parameter -ffunction-sections -fdata-sections \
    -Iinclude "${SRCS[@]}" -o build/pic_eth.elf \
    -Wl,--gc-sections,-Map=build/pic_eth.map,--report-mem > build/build.log 2>&1
rc=$?
set -e
grep -v '^Info: Loading file' build/build.log || true
if [[ $rc -ne 0 || ! -f build/pic_eth.elf ]]; then echo "BUILD FAILED"; exit 1; fi
"$XC32_BIN/xc32-bin2hex$EXE" build/pic_eth.elf
"$XC32_BIN/xc32-size$EXE" build/pic_eth.elf
echo "OK: build/pic_eth.hex"
