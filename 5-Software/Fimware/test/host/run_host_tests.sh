#!/usr/bin/env bash
# Host tests of the protocol code (no hardware). Builds with MSVC (cl.exe)
# through cmd.exe in a Windows temp folder:
#   udp_old.exe : 1.0.1 app_proto.c/json.c + stubs + udp_main.c
#   udp_new.exe : 1.1.0 sources            + stubs + udp_main.c
#   test_usb.exe: 1.1.0 sources + USB stub + test_usb.c
# then compares the UDP replies (compare_udp.py) and runs the USB tests.
# Usage: ./run_host_tests.sh [path of the 1.0.1 firmware tree]
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
FW="$(cd "$HERE/../.." && pwd)"
OLD="${1:-$HOME/project/pic_eth/fw_bak_1205_prev_usb}"
WTMP="/mnt/c/Users/Idan/AppData/Local/Temp/pic_eth_host_tests"
VCVARS='C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat'
OUT="$HERE/results"

mkdir -p "$WTMP" "$OUT"
rm -rf "/mnt/c/Users/Idan/AppData/Local/Temp/pic_eth_host_tests/old" "/mnt/c/Users/Idan/AppData/Local/Temp/pic_eth_host_tests/new"
mkdir -p "$WTMP/old/src/app" "$WTMP/new/src/app"
cp -r "$OLD/include" "$WTMP/old/include"
cp "$OLD/src/app/app_proto.c" "$OLD/src/app/json.c" "$WTMP/old/src/app/"
cp -r "$FW/include" "$WTMP/new/include"
cp "$FW/src/app/app_proto.c" "$FW/src/app/json.c" "$FW/src/app/app_usb.c" "$FW/src/app/app_term.c" "$WTMP/new/src/app/"
mkdir -p "$WTMP/new/src/drivers"
cp "$FW/src/drivers/usb_desc.c" "$WTMP/new/src/drivers/"
cp "$HERE"/*.c "$HERE"/*.h "$WTMP/"
# ip_to_str ... ip_is_unicast_host, as they are in the firmware
awk '/^static void put_dec/{f=1} /Init \/ binding/{f=0} f' "$FW/src/net/net.c" > "$WTMP/net_strings.inc"
cmp -s <(awk '/^static void put_dec/{f=1} /Init \/ binding/{f=0} f' "$OLD/src/net/net.c") "$WTMP/net_strings.inc" \
    || { echo "net.c string helpers differ between 1.0.1 and 1.1.0"; exit 1; }

CL='cl /nologo /std:c11 /W3 /wd4996 /D_CRT_SECURE_NO_WARNINGS /FIhost_compat.h /I. /Fo:obj\'
cat > "$WTMP/build.bat" <<BAT
@echo off
call "$VCVARS" -vcvars_ver=14.44 >nul || exit /b 1
if exist obj rmdir /s /q obj
mkdir obj
$CL /Iold\\include /Fe:udp_old.exe udp_main.c host_stubs.c old\\src\\app\\app_proto.c old\\src\\app\\json.c || exit /b 1
rmdir /s /q obj & mkdir obj
$CL /Inew\\include /Fe:udp_new.exe udp_main.c host_stubs.c host_usb_stub.c new\\src\\app\\app_proto.c new\\src\\app\\json.c new\\src\\app\\app_usb.c new\\src\\app\\app_term.c || exit /b 1
rmdir /s /q obj & mkdir obj
$CL /Inew\\include /Fe:test_usb.exe test_usb.c host_stubs.c host_usb_stub.c new\\src\\app\\app_proto.c new\\src\\app\\json.c new\\src\\app\\app_usb.c new\\src\\app\\app_term.c new\\src\\drivers\\usb_desc.c || exit /b 1
BAT
cd "$WTMP"
echo "== build (MSVC)"
/mnt/c/Windows/System32/cmd.exe /c build.bat 2>&1 | tr -d '\r' | grep -v '^[a-z_]*\.c$' | tee "$OUT/build_log.txt"
[ -f udp_old.exe ] && [ -f udp_new.exe ] && [ -f test_usb.exe ] || { echo "build failed"; exit 1; }
if grep -qi "warning" "$OUT/build_log.txt"; then echo "build has warnings"; fi

echo "== UDP replies: 1.0.1 vs 1.1.0"
./udp_old.exe > udp_old.raw
./udp_new.exe > udp_new.raw
tr -d '\r' < udp_old.raw > "$OUT/udp_old.txt"
tr -d '\r' < udp_new.raw > "$OUT/udp_new.txt"
python3 "$HERE/compare_udp.py" "$OUT/udp_old.txt" "$OUT/udp_new.txt" | tee "$OUT/udp_compare.txt"
udp_rc=${PIPESTATUS[0]}

echo "== USB front end"
set +e
./test_usb.exe > test_usb.raw
usb_rc=$?
set -e
tr -d '\r' < test_usb.raw > "$OUT/test_usb.txt"
cp transcript.txt "$OUT/transcript.txt"
grep -E "^FAIL|checks passed|worst-case status:|stalled host:" "$OUT/test_usb.txt"
echo "results in $OUT"
[ "$udp_rc" -eq 0 ] && [ "$usb_rc" -eq 0 ]
