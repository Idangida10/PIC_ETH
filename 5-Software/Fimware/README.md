# PIC_ETH firmware 1.1.0

Bare-metal C firmware (no Harmony, no RTOS) for the PIC_ETH board Rev B (55 x 59 mm, 6 layers; `BOARD_HW_REV "B"`).
The pin use is unchanged from Rev A, so the image also runs on a Rev A board (it then still reports `"hw":"B"`):
PIC32MZ2048EFH064 at 200 MHz, LAN8742A 10/100 Ethernet PHY (RMII), 24AA02E48 MAC EEPROM,
PoE 802.3af / USB-C power, two 16-pole GPIO push-in terminal blocks (J3 lower edge, J4 upper edge,
CUI Devices TBL009V-254-16GY-2GY).

The full manual (build, flashing, boot behaviour, LED codes, network behaviour, UDP protocol,
USB virtual COM port, self-test) is `../Docs/PIC_ETH_Firmware_Manual.md` (and `.pdf`). Host software for
the USB port: `../Docs/USB_Transport_Spec.md`. Ready-built image: `PIC_ETH_FW_v1.1.0.hex`.
The PC tool and its library are in `../tools`, the GUI in `../GUI`.

## Features
- Clock: 24 MHz crystal -> SPLL 200 MHz, PBCLK 100 MHz, 3 flash wait states (silicon errata
  DS80000663 item 38), predictive prefetch, L1 cache (KSEG0 write-back), 1 ms core-timer tick.
- Ethernet: PIC32 EMAC in RMII mode with DMA descriptor rings in uncached RAM, LAN8742A driver
  (reset, ID check, auto-negotiation, link changes via nINT and polling).
- IPv4 stack: ARP with cache and conflict detection, ICMP echo, UDP, DHCP client with renew/rebind,
  fallback 192.168.1.200/24, link-local 169.254.x.y fallback, optional static address.
- UDP/JSON protocol: discovery on port 30303, commands on port 5000 (status, GPIO, ADC, LEDs,
  identify, self-test, settings, I2C, reboot), events (hello, button).
- Board support: user LEDs with status/fault codes, debounced user button, power-source input,
  20 I/O pins on J3/J4 (in/out/analog, pulls, open-drain), 12-bit ADC on 11 J3 pins, die
  temperature, AVDD measurement, I2C5 master shared with J3 poles 14/15.
- Settings (DHCP/static, address, host name) in the 24AA02E48 user EEPROM.
- Self-test at start-up and on request; software-enabled watchdog (about 2 s); exception record.
- USB (new in 1.1.0): USB-C is also a USB 2.0 full-speed device, one CDC-ACM virtual COM port
  (Windows 10/11 in-box `usbser.sys`, no INF; Linux `cdc_acm`; macOS). Bare-metal USBHS driver, no
  Harmony. The port carries the same JSON commands as UDP (one per line) and a text terminal
  (`help`, `status`, `watch`, `gpio`, `adc`, `led`, `identify`, `selftest`, `config`, `i2c scan`,
  `reboot`, `version`); `stream` sends periodic JSON samples. Any baud rate works (e.g. 921600 or
  3000000): the real speed is the USB full-speed bus, 12 Mbit/s. Serial number = the MAC, so each
  board keeps its COM port number. VID:PID 04D8:000A is a placeholder (see below).

## Folder structure
```
Fimware/
  README.md            this file
  Makefile             stand-alone GNU make build (POSIX shell: WSL, Linux, Git Bash, MSYS2)
  build.bat            Windows build without make
  build.sh             WSL / Linux / Git Bash build without make
  pic_eth.X/           MPLAB X v6.30 project (nbproject/project.xml, configurations.xml)
  include/             headers
    board_config.h     clocks, pin map, network defaults, build options
    version.h          firmware / protocol version
    bsp/  drivers/  net/  app/
  src/
    main.c             start-up sequence and main loop
    bsp/               config bits, clocks, tick, pins, J3/J4 I/O, ADC, reset/watchdog
    drivers/           I2C5, 24AA02E48, Ethernet MAC, LAN8742A, USB (usb_cdc.c, usb_desc.c)
    net/               Ethernet/IPv4/ICMP/UDP core, ARP, DHCP, address manager
    app/               protocol dispatcher (UDP and USB), JSON, USB lines and terminal
                       (app_usb.c, app_term.c), self-test, LEDs, settings, button/events
  test/
    check_usb_desc.py  checks the USB descriptors in build/pic_eth.elf
    host/              PC tests (MSVC): UDP replies 1.0.1 vs 1.1.0, USB lines and terminal;
                       run_host_tests.sh, results/ (last run)
  build/               output (created by the build): pic_eth.hex, .elf, .map
  PIC_ETH_FW_v1.1.0.hex  the 1.1.0 image (copy of build/pic_eth.hex)
```

## Toolchain
- MPLAB XC32 v5.10 (free mode, `-O1`)
- Device pack PIC32MZ-EF_DFP 1.5.173 (installed with MPLAB X v6.30)
- MPLAB X IDE v6.30 (optional)

## Build
**MPLAB X:** File > Open Project > `pic_eth.X`. Select your programmer under
Project Properties > Connected Hardware Tool (PICkit 4 or PICkit 5), then Build (F11) or
Make and Program Device. Output: `pic_eth.X/dist/default/production/pic_eth.X.production.hex`.

**Windows command line:** `build.bat` (or `build.bat clean`). Output: `build\pic_eth.hex`.

**WSL / Linux / Git Bash:** `./build.sh`, or `make` if GNU make is installed.
From WSL the Windows XC32 install is used through `/mnt/c`; build inside this folder on C:
(the Windows linker cannot write into the WSL file system).

All three builds use the same flags: `-mprocessor=32MZ2048EFH064 -mdfp=<pack> -O1 -g -Wall -Wextra
-ffunction-sections -fdata-sections -Iinclude` and link with `--gc-sections`.
The code builds without warnings.

Size of 1.1.0 (XC32 v5.10, -O1): text 87,721 B (4.2 % of 2 MB flash), data 1,268 B,
bss 58,792 B (11.3 % of 512 KB RAM: 30 KB Ethernet DMA buffers, 10 KB USB buffers, 9 KB terminal
and reply buffers). 1.0.1 was text 57,999 B, data 1,208 B, bss 37,965 B.

## Build options (`include/board_config.h`)
| Macro | Default | Meaning |
|---|---|---|
| `BSP_PWRSRC_PULLUP_FITTED` | 1 | Rev B has the pull-up on the TPS2121 ST output (R24 10k to +3V3, R23 1k series; also on Rev A as built): PWR_SRC_POE (RD11) high = PoE, low = USB. 0 only for an early board without it |
| `FW_WDT_ENABLE` | 1 in production builds, 0 when `__DEBUG` is defined | software-enabled watchdog |
| `NET_FALLBACK_IP` / `NET_FALLBACK_MASK` | 192.168.1.200 / 255.255.255.0 | address used when DHCP gives no lease |
| `NET_DHCP_FALLBACK_S` | 20 | seconds after link-up before the fallback address is taken |
| `NET_UDP_DISCOVERY_PORT` / `NET_UDP_COMMAND_PORT` | 30303 / 5000 | protocol ports |
| `FW_USB_ENABLE` | 1 | 0: USB module off (PMD), USB-C power only, as 1.0.x |
| `USB_HIGH_SPEED` | 0 | 1: high speed 480 Mbit/s (compiles, untried on a board) |
| `USB_VBUS_SENSE` | 1 | 0: D+ pull-up always on (bring-up aid only) |
| `USB_VID` / `USB_PID` | 0x04D8 / 0x000A | **placeholder** (Microchip's CDC example ID): get a sublicensed PID or own VID before production |
| `USB_MAX_POWER_MA` | 500 | bMaxPower |

## Programming
There is no ICSP header. The PICkit 4/5 is wired into J4 poles 11 to 16 in PICkit order, one single wire per pole:

| PICkit pin | Signal | J4 pole |
|---|---|---|
| 1 | MCLR | 11 |
| 2 | VDD, +3V3 sense | 12 |
| 3 | GND | 13 |
| 4 | PGED2 | 14 |
| 5 | PGEC2 | 15 |
| 6 | AUX/LVP, unused (RF3) | 16 |

PIC32MZ programming does not use PICkit pin 6; RF3 stays a user GPIO, keep it an input (the power-up state)
while the PICkit is connected. Wires 15 cm or shorter, 26 AWG or thicker (TBL009V wire range: 26-18 AWG (UL),
0.5-1.0 mm2 (IEC), strip length 11 mm).
Power the board from USB-C or PoE only; leave "Power target circuit from tool" off and feed no other supply
into J4 pole 12: the board must never be powered from two sources at once.
The PGEC2/PGED2 programming channel is selected in the configuration bits (`ICESEL = ICS_PGx2`).
See the manual, section 4 "Flashing with a PICkit wired to J4".

## What was checked, and against what
- Pin functions of every used U7 pin: PIC32MZ EF data sheet DS60001320H Table 2 (64-pin TQFP)
  against `design/netlist.json`. The Ethernet pins are the default set (Table 30-2, RMII,
  `FMIIEN = OFF`, `FETHIO = ON`).
- Configuration words: names/values from the device pack ATDF (PIC32MZ2048EFH064.atdf); the
  built words were dumped from the ELF and decoded (DEVCFG0..3 = 0xFFFFF7D3, 0x5F6BFEF9,
  0xFFF9B11A, 0xBEFF1010; USERID 0x1010 = version 1.1.0).
- Clocks: PLL input 5..64 MHz, VCO 350..700 MHz (Table 37-19), PBCLK limits (Table 37-18), flash
  wait states (Table 37-13), clock distribution (Table 8-1), MIIM divider (Table 30-7).
- ADC: activation sequence (section 28.1), alternate inputs AN45/AN48/AN49 (Figure 28-2),
  AICPMPEN = 0 for VDD >= 2.5 V, IVREF 1.194..1.206 V (D305), temperature sensor (Table 37-41).
- I2C baud rate: TLO = THI = TPBCLK2 x (BRG + 2) (IM10/IM11).
- Ethernet DMA descriptor layout and the EMAC set-up sequence: PIC32 FRM section 35 as implemented
  by Microchip's Harmony 3 ETHMAC driver (drv_ethmac_lists.h, drv_ethmac_lib.c).
- LAN8742A: straps (section 3.7), reset timing (Table 5.11), register map (Table 4.2), ID 0x0007/0xC13x,
  interrupt and special status registers (4.2.20..4.2.22).
- 24AA02E48: control code 1010 with A2..A0 don't care, EUI-48 at 0xFA..0xFF, upper half write
  protected, 8-byte pages, 5 ms write (DS20002124).
- TPS2121 ST output behaviour (SLVSEA3F section 9.5, Recommended Operating Conditions RST).
- Firmware 1.0.x was compiled three ways (build.sh, the Makefile, and MPLAB X's own generated makefiles
  from `pic_eth.X`), all producing the same image without warnings. 1.1.0 was built with build.sh; the
  Makefile and `pic_eth.X` list the same source and header files (checked by script).
- USB (1.1.0): register names and bits from the device header (`p32mz2048efh064.h`), checked with
  `_Static_assert` against PIC32 FRM DS60001326B section 51 (the header's non-indexed
  `_USBEnCSR1_SENDSTALL/SENTSTALL` masks are the TX positions; the RX bits come from `_USBIENCSR1_*`);
  silicon errata DS80000663 rev Q items 9 (USBSSEN), 16 (no remote wake-up), 35 (no LPM), 38 (flash
  wait states), 40 (TX FIFO flush); control-endpoint sequence as the MUSB core needs it (address set
  after the status stage). Descriptors checked from the ELF by `test/check_usb_desc.py`; USB lines,
  terminal and JSON dispatch tested on a PC by `test/host` (204 checks), and the UDP replies of 1.1.0
  compared byte for byte with 1.0.1 (62 requests: identical apart from the version string, the new
  `usb` object in `status`, the new self-test item and `stream` = `not_supported`). Variants
  `FW_USB_ENABLE=0`, `USB_HIGH_SPEED=1` and `USB_VBUS_SENSE=0` also compile without warnings.
- Not tested on hardware (no board yet), the USB driver included. The PC tool was tested against its
  simulator only.

## Open items (need the hardware or a decision)
1. **Power-source detection (fitted on Rev B).** The TPS2121 ST pin is open-drain; Rev B has R23 1 kOhm in series from ST
   to PWR_SRC_POE (RD11) and R24 10 kOhm from RD11 to +3V3 (added during the Rev A layout), so RD11 is 3.3 V on PoE
   and about 0.3 V on USB. The default build (`BSP_PWRSRC_PULLUP_FITTED=1`) reports `"power":"poe"` or `"usb"`.
2. PHY address 0 is expected from the straps; the driver scans 0..31 if address 0 does not answer.
3. 4 us ADC sampling time is used for all inputs. Very high-impedance sources on J3
   (> 50 kOhm) need a buffer or a capacitor at the pin.
4. The die temperature is the uncalibrated on-chip sensor (+-5 C class).
5. No authentication on the UDP protocol: use it on a trusted network segment.
6. USB: enumeration has not been tried on a board; first-board check in the manual, section 9.10.
   VID:PID 04D8:000A must be replaced before production. The board does not cut its current when the
   host suspends the bus.
7. Dual configuration words (alternate/boot-flash 2) are not used; production parts can be locked with
   `CP = ON` in `src/bsp/config_bits.c` if read-out protection is wanted.
