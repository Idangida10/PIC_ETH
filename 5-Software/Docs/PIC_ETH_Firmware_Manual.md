# PIC_ETH Firmware Manual

Document PIC_ETH-FW-MAN, revision D, firmware 1.1.0, protocol version 1, 2026-12-05

| Revision | Date | Change |
|---|---|---|
| A | 2026-12-01 | First release, for board Rev A (55 x 44 mm, pin headers J3 and J4) |
| B | 2026-12-04 | For board Rev B: 55 x 59 mm, J3 and J4 are 16-pole push-in terminal blocks, no programming header (the PICkit is wired into J4 terminals 11 to 15, section 4.1), status pull-up R23/R24 fitted. Firmware 1.0.0 unchanged. |
| C | 2026-12-04 | Firmware 1.0.1 for board Rev B: `BOARD_HW_REV` "B" (`discover`/`status` report `"hw":"B"`), USERID 0x1001. PICkit wired into J4 poles 11 to 16 in PICkit order (pole 16 = RF3, PICkit pin 6, unused). Terminal block CUI Devices TBL009V-254-16GY-2GY with its datasheet wire range. "Pole" for the connector positions; the host tool and GUI column is POLE / Pole. |
| D | 2026-12-05 | Firmware 1.1.0: USB-C is also a USB device, a virtual COM port (CDC-ACM, full speed) with the JSON protocol and a text terminal (`status`, `watch`, `gpio`, ...), new section 9 and `USB_Transport_Spec.md`. New command `stream` (USB only), error codes `too_long`, `not_supported`, `target`, `usb` object in `status`, self-test item 8 `usb`, `hello`/`button` events also on USB. Flash wait states 2 -> 3 (silicon errata item 38). USERID 0x1010. UDP replies unchanged apart from these additions. |

## 1. Scope

This manual describes the firmware of the PIC_ETH board, revision B: how to build it, how to load it
with a PICkit, what the board does at start-up, what the LEDs mean, how it behaves on the network,
the UDP control protocol, the USB virtual COM port, and the built-in self-test. The pin use is unchanged from Rev A, so the image also
runs on a Rev A board (it then reports `"hw":"B"` as well).

| Item | Value |
|---|---|
| Board | PIC_ETH Rev B, 55 x 59 mm, 6 layers, red solder mask, white legend |
| MCU | PIC32MZ2048EFH064-I/PT (U7), 2 MB flash, 512 KB RAM, 200 MHz |
| Ethernet | PIC32 Ethernet MAC + LAN8742A-CZ PHY (U8), RMII, 10/100 Mbit/s, MagJack J2 with PoE |
| MAC address | 24AA02E48T EUI-48 EEPROM (U9) on I2C5 |
| Power | PoE 802.3af (class 3) or USB-C 5 V, automatic selection (TPS2121, PoE has priority) |
| User I/O | J3 (lower edge) and J4 (upper edge): 16-pole push-in terminal blocks, 2.54 mm pitch, CUI Devices (now Same Sky) TBL009V-254-16GY-2GY; LEDs D8 (green) and D9 (yellow), push-button SW2, reset SW1 |
| Programming | no ICSP header: PICkit wired into J4 poles 11 to 16 in PICkit order (section 4.1) |
| USB | USB-C J1 as a USB 2.0 full-speed device: one virtual COM port (CDC-ACM), JSON protocol and text terminal (section 9) |
| Firmware | Bare-metal C, no RTOS, no Harmony, MPLAB XC32 v5.10 |
| Host software | `5-Software/tools/pic_eth.py` (CLI and library), `5-Software/GUI/pic_eth_gui.py` |

Related files in `5-Software`:

| Path | Content |
|---|---|
| `Fimware/` | Firmware sources, MPLAB X project `pic_eth.X`, `Makefile`, `build.bat`, `build.sh`, `README.md`, `PIC_ETH_FW_v1.1.0.hex` |
| `Fimware/test/` | `check_usb_desc.py` (USB descriptors in the built ELF), `host/` (protocol and USB-terminal tests on a PC) |
| `tools/` | `pic_eth.py` host tool and library, `sim_board.py` board simulator, `README.md` |
| `GUI/` | `pic_eth_gui.py` desktop front end, `README.md` |
| `Docs/` | This manual (Markdown and PDF; `md2pdf.py` regenerates the PDF, needs Python with reportlab), `USB_Transport_Spec.md` (USB port for host-software writers) |

## 2. Hardware summary for firmware

### 2.1 MCU pin use

Pin functions are taken from the PIC32MZ EF data sheet (DS60001320H, Table 2, 64-pin TQFP) and checked
against the board netlist.

| U7 pin | Port | Function | Net / use |
|---|---|---|---|
| 1, 2, 3 | RE5, RE6, RE7 | ETXEN, ETXD0, ETXD1 | RMII transmit, 22 R series at the MCU |
| 58, 61 | RE0, RE1 | ERXD1, ERXD0 | RMII receive (PHY strap pins MODE1, MODE0) |
| 62 | RE2 | ECRSDV | RMII carrier sense / data valid (PHY strap MODE2) |
| 63 | RE3 | EREFCLK | 50 MHz RMII reference from oscillator Y3 |
| 64 | RE4 | ERXERR | RMII receive error (PHY strap PHYAD0) |
| 30 | RB15 | EMDC | MDIO clock, 2.0 MHz |
| 49 | RD1 | EMDIO | MDIO data, 1k5 pull-up |
| 46 | RD0 | input (INT0 pin) | PHY_INT_B: LAN8742A nINT, active low |
| 53 | RD5 | output | PHY_RST_B: LAN8742A nRST, active low |
| 56 | RF0 | output | LED1_DRV: D8 green, active high |
| 57 | RF1 | output | LED2_DRV: D9 yellow, active high |
| 52 | RD4 | input | USER_BTN_B: SW2, active low (10 k pull-up, 100 nF) |
| 45 | RD11 | input | PWR_SRC_POE: TPS2121 status (see 2.5) |
| 41, 42 | RF4, RF5 | SDA5, SCL5 | I2C5: 24AA02E48 and J3 poles 14/15, 4k7 pull-ups |
| 31, 32 | RC12, RC15 | OSC1, OSC2 | 24 MHz crystal Y1 |
| 47, 48 | RC13, RC14 | SOSCI, SOSCO | 32.768 kHz crystal Y2 |
| 17, 18 | RB6, RB7 | PGEC2, PGED2 | PICkit programming / debug (J4 poles 15, 14) |
| 9 | MCLR | MCLR | 10 k pull-up, 470 R, 100 nF, SW1, J4 pole 11 |
| 33 | VBUS | USB VBUS sense | VBUS_USB from J1 (also feeds the TPS2121); D+ pull-up only while VBUS is valid |
| 36, 37 | D-, D+ | USB data | J1 A7/B7 and A6/B6 through ESD array U4; USB device, full speed (section 9) |
| 34 | VUSB3V3 | USB PHY supply | +3V3 |
| 28, 29 | RB13, RB14 | none | not connected; driven low as outputs |

The Ethernet pins are the PIC32MZ "default" RMII set (data sheet Table 30-2): configuration bits
`FMIIEN = OFF` (RMII) and `FETHIO = ON` (default pins).

### 2.2 Terminal-block pins (J3, J4)

J3 (GPIO A, on the lower board edge) and J4 (GPIO B, on the upper board edge) are 16-pole push-in terminal
blocks, CUI Devices (now Same Sky) TBL009V-254-16GY-2GY, 2.54 mm pitch, pole 1 at the RJ45 end. They replace
the two 1x16 2.54 mm pin headers of Rev A: pole numbers 1 to 16 are the old header pin numbers and the signals
are unchanged, so the firmware pin map is unchanged.

| Terminal block data (TBL009V-254 datasheet) | Value |
|---|---|
| Wire range | 26 to 18 AWG (UL), 0.5 to 1.0 mm2 (IEC) |
| Strip length | 11 mm |
| Rated current per contact | 5 A (UL), 6 A (IEC) |
| Clamp | push button |

Wiring is described in the user manual, section 7.1. The protocol field for a pole is still called `hdr`
(for example `J3.3` = J3 pole 3); the host tool shows it in the column POLE, the GUI in the column Pole.

All J3/J4 I/O is 3.3 V logic. Analog-capable pins are not 5 V tolerant; treat every J3/J4 pin as 3.3 V only.

| J3 pole | Signal | Firmware name | ADC input |
|---|---|---|---|
| 1 | +5V | | |
| 2 | GND | | |
| 3 | RB0 | RB0 / J3.3 | AN0 |
| 4 | RB1 | RB1 / J3.4 | AN1 |
| 5 | RB2 | RB2 / J3.5 | AN2 |
| 6 | RB3 | RB3 / J3.6 | AN3 |
| 7 | RB4 | RB4 / J3.7 | AN4 |
| 8 | RB5 | RB5 / J3.8 | AN45 |
| 9 | RB8 | RB8 / J3.9 | AN48 |
| 10 | RB9 | RB9 / J3.10 | AN49 |
| 11 | RB10 | RB10 / J3.11 | AN5 |
| 12 | RB11 | RB11 / J3.12 | AN6 |
| 13 | RB12 | RB12 / J3.13 | AN7 |
| 14 | I2C_SDA (RF4) | I2C5 bus | |
| 15 | I2C_SCL (RF5) | I2C5 bus | |
| 16 | +3V3 | | |

| J4 pole | Signal | Firmware name | Note |
|---|---|---|---|
| 1 | +5V | | |
| 2 | GND | | |
| 3 | RG6 | RG6 / J4.3 | |
| 4 | RG7 | RG7 / J4.4 | |
| 5 | RG8 | RG8 / J4.5 | |
| 6 | RG9 | RG9 / J4.6 | |
| 7 | RD9 | RD9 / J4.7 | |
| 8 | RD10 | RD10 / J4.8 | |
| 9 | RD2 | RD2 / J4.9 | |
| 10 | RD3 | RD3 / J4.10 | |
| 11 | MCLR | | PICkit pin 1, wired (section 4.1) |
| 12 | +3V3 | | PICkit pin 2 (VDD sense), wired |
| 13 | GND | | PICkit pin 3, wired |
| 14 | PGED2 | | PICkit pin 4, wired (not a firmware I/O) |
| 15 | PGEC2 | | PICkit pin 5, wired (not a firmware I/O) |
| 16 | RF3 | RF3 / J4.16 | PICkit pin 6 (AUX / LVP), wired but unused; RF3 stays a user I/O |

Power-up state: the eleven J3 ADC pins are analog inputs, all other J3/J4 I/O pins are digital inputs, with
no pull-ups, no pull-downs and no open-drain. Every pin is high impedance until it is configured over the
network. RB10, RB11 and RB12 are the JTAG pins of the MCU; JTAG is disabled so they are normal I/O.
RF3 is the USBID pin; `FUSBIDIO = OFF` gives it to the port, and the firmware forces the USB module's ID
input to "device" (USBCRCON ID override).

### 2.3 Clocks

| Clock | Source | Frequency | Use |
|---|---|---|---|
| POSC | Y1 crystal, HS mode | 24 MHz | SPLL input |
| SPLL | POSC / 3 = 8 MHz x 50 = 400 MHz VCO / 2 | 200 MHz | SYSCLK, CPU (PBCLK7) |
| PBCLK1..5, 8 | SYSCLK / 2 | 100 MHz | peripherals (I2C on PBCLK2, ADC/timers on PBCLK3, ports on PBCLK4, Ethernet on PBCLK5) |
| Core timer | SYSCLK / 2 | 100 MHz | 1 ms system tick, delays |
| SOSC | Y2 crystal | 32.768 kHz | clock self-test reference (Timer1) |
| RMII REF_CLK | oscillator Y3 | 50 MHz | PHY XTAL1/CLKIN and MCU EREFCLK |
| MDC | PBCLK5 / 50 | 2.0 MHz | MDIO management clock (IEEE 802.3 max 2.5 MHz) |
| USB PLL | POSC 24 MHz (`UPLLFSEL = FREQ_24MHZ`) | 480 MHz | USB PHY; the USB module registers run on PBCLK5 |

Flash: 3 wait states with predictive prefetch. The data sheet (Table 37-13) allows 2 at 200 MHz; the silicon
errata DS80000663 item 38 asks for 3 above 184 MHz on revision B2 parts (firmware 1.0.x used 2). The cache
hides almost all of the difference. KSEG0 runs cached (write-back).
Fail-safe clock monitor and two-speed start-up are enabled.

### 2.4 Ethernet PHY straps (LAN8742A)

| Strap | Pin | Board | Result |
|---|---|---|---|
| PHYAD0 | RXER | internal pull-down only | PHY address 0 |
| MODE[2:0] | CRS_DV, RXD1, RXD0 | internal pull-ups only | 111: 10/100 half/full advertised, auto-negotiation on |
| REGOFF | LED1 | green MagJack LED to GND through 270 R | 0: internal 1.2 V regulator on; LED1 active high |
| nINTSEL | LED2 | yellow MagJack LED from +3V3 through 270 R | 1: REF_CLK In mode, pin 14 is nINT; LED2 active low |

The MCU pins on the strap lines are inputs without pulls during the PHY reset, so the PHY's own strap
resistors decide. Expected PHY ID: register 2 = 0x0007, register 3 = 0xC13x (x = silicon revision).
The MagJack LEDs are driven by the PHY: green (LED1) = link, blinking with activity; yellow (LED2) = 100 Mbit/s.

### 2.5 Power-source input

PWR_SRC_POE (RD11) comes from the TPS2121 ST output through R23 (1 k in series), with R24 (10 k) pulling the
pin up to +3V3; both resistors are fitted on Rev B (they were added during the Rev A layout). ST is an
open-drain output: released when IN1 (PoE)
powers the board, low when IN2 (USB) powers it. RD11 is therefore 3.3 V on PoE and about 0.3 V on USB
(3.3 V x 1 k / 11 k). The firmware reports:

| RD11 level | Rev B (`BSP_PWRSRC_PULLUP_FITTED = 1`, default) | Early board without the pull-up (`= 0`) |
|---|---|---|
| 1 | `poe` | `poe` |
| 0 | `usb` | `unknown` |

## 3. Building

### 3.1 Toolchain

| Tool | Version |
|---|---|
| MPLAB XC32 | v5.10 (free mode, optimisation `-O1`) |
| Device pack | PIC32MZ-EF_DFP 1.5.173 |
| MPLAB X IDE | v6.30 (optional) |

### 3.2 MPLAB X

1. File > Open Project, select `5-Software/Fimware/pic_eth.X`.
2. Project Properties > Connected Hardware Tool: select the PICkit 4 or PICkit 5. Compiler: XC32 v5.10.
   Pack: PIC32MZ-EF_DFP 1.5.173.
3. Build (F11). The image is `pic_eth.X/dist/default/production/pic_eth.X.production.hex`.

The project uses the sources in `../src` and `../include` directly. A Debug build defines `__DEBUG`,
which also disables the watchdog (section 10).

### 3.3 Command line

| Host | Command | Output |
|---|---|---|
| Windows (cmd / PowerShell) | `build.bat` | `build\pic_eth.hex` |
| WSL, Linux, Git Bash | `./build.sh` | `build/pic_eth.hex` |
| Any host with GNU make and a POSIX shell | `make` | `build/pic_eth.hex` |

`build.bat clean`, `./build.sh clean` and `make clean` delete `build/`. The paths of XC32 and the pack can be
changed with the variables `XC32_BIN` and `DFP`. From WSL, build inside the project folder on C: (the
Windows linker cannot write into the WSL file system).

Compiler options: `-mprocessor=32MZ2048EFH064 -mdfp=<pack> -O1 -g -Wall -Wextra -ffunction-sections
-fdata-sections -Iinclude`, linked with `--gc-sections`. The firmware compiles without warnings.

Memory use of firmware 1.1.0 (1.0.1 for comparison):

| Section | 1.1.0 bytes | 1.0.1 bytes | Share (1.1.0) |
|---|---|---|---|
| Program (text) | 87,721 | 57,999 | 4.2 % of 2 MB flash |
| Initialised data | 1,268 | 1,208 | |
| Zeroed data (bss) | 58,792 | 37,965 | 11.3 % of 512 KB RAM (30 KB Ethernet DMA buffers, 10 KB USB buffers, 9 KB terminal and reply buffers) |

### 3.4 Build options

Set in `include/board_config.h` (or with `-D` on the command line):

| Macro | Default | Meaning |
|---|---|---|
| `BOARD_HW_REV` | "B" | hardware revision reported as `hw` in `discover` and `status` |
| `BSP_PWRSRC_PULLUP_FITTED` | 1 | keep 1 for Rev B (R23 1 k series, R24 10 k pull-up to +3V3 fitted); 0 only for an early board without the pull-up on the TPS2121 ST output |
| `FW_WDT_ENABLE` | 1 (0 in Debug builds) | watchdog on/off |
| `NET_FALLBACK_IP`, `NET_FALLBACK_MASK` | 192.168.1.200, 255.255.255.0 | fallback address |
| `NET_DHCP_FALLBACK_S` | 20 | seconds without a DHCP lease before the fallback |
| `NET_DHCP_RETRY_S` | 30 | DHCP retry interval while on a fallback address |
| `NET_UDP_DISCOVERY_PORT`, `NET_UDP_COMMAND_PORT` | 30303, 5000 | protocol ports |
| `FW_USB_ENABLE` | 1 | 0: USB module off (as 1.0.x), USB-C is a power input only |
| `USB_HIGH_SPEED` | 0 | 1: negotiate high speed (480 Mbit/s); compiles, not yet tried on a board |
| `USB_VBUS_SENSE` | 1 | 0: D+ pull-up on without VBUS sensing (bring-up aid only, breaks the USB rule for self-powered devices) |
| `USB_VID`, `USB_PID` | 0x04D8, 0x000A | USB IDs; placeholders, see section 9.1 |
| `USB_MAX_POWER_MA` | 500 | bMaxPower reported to the host |

The firmware version is in `include/version.h`. The same value is written to the USERID configuration
field (0x1010 for 1.1.0: major x 0x1000 + minor x 0x10 + patch), so it can be read with the programmer.

## 4. Flashing with a PICkit wired to J4

### 4.1 Connection

Rev B has no ICSP header and no plug-on programming connector. The PICkit 4 / PICkit 5 is wired into J4
poles 11 to 16 with six single wires in PICkit order: PICkit pin 1 to pole 11 up to PICkit pin 6 to pole 16.

| PICkit pin | Signal | J4 pole |
|---|---|---|
| 1 | MCLR (reset) | 11 |
| 2 | VDD, target voltage sense (+3V3) | 12 |
| 3 | GND | 13 |
| 4 | PGED2, programming data | 14 |
| 5 | PGEC2, programming clock | 15 |
| 6 | AUX / LVP, unused (RF3) | 16 |

The PIC32MZ is programmed and debugged over MCLR, PGEC2 and PGED2 only, so PICkit pin 6 is not used. Pole 16
is RF3, which stays a user GPIO: leave it an input (its power-up state) while the PICkit is connected.

Wires: six wires, 15 cm or shorter, 26 AWG or thicker (TBL009V wire range 26 to 18 AWG (UL), 0.5 to 1.0 mm2
(IEC), strip length 11 mm), for example jumper wires with a 2.54 mm socket that fits the PICkit at one end.
Many jumper wires are 28 AWG, too thin for the terminals.

1. Switch the board off. Take any other wires out of J4 poles 11 to 16.
2. Insert the six wires into J4 poles 11 to 16 (press the pole's push button, insert the stripped end straight
  down, release, pull gently to check; user manual section 7.1). Connect their other ends to PICkit pins 1 to 6
  in the order of the table.
3. Check every wire against the table, then power the board from USB-C or PoE and connect the PICkit to the PC.
4. After programming, disconnect the PICkit from the PC, switch the board off and release the wires.

Rules:

- Power the board from USB-C or PoE only. The board needs about 0.3 A, more than a PICkit supplies: in
  MPLAB X / IPE leave "Power target circuit from tool" off, and do not feed any other supply into J4 pole 12:
  the board must never be powered from two sources at once.
- Keep the wires 15 cm or shorter and run them together; longer or spread-out wires can make programming
  and debugging fail.
- Check the order: PICkit pin 1 (triangle mark) goes to J4 pole 11, the programming pole nearest the RJ45
  end; PICkit pin 6 goes to pole 16.
- While programming, J4 poles 11 to 16 carry only the PICkit wires (MCLR, +3V3, GND, PGED2, PGEC2, pin 6).
- The configuration words select programming / debug channel 2 (`ICESEL = ICS_PGx2`), which matches PGEC2/PGED2.

A dedicated programming connector may be added in a later board revision.

### 4.2 MPLAB X

Select the PICkit as the hardware tool (section 3.2), then Make and Program Device (production) or
Debug Project. A Debug session builds with `__DEBUG` (watchdog off).

### 4.3 MPLAB IPE (production programming)

1. Device: PIC32MZ2048EFH064. Tool: the PICkit. Connect.
2. Settings > Advanced: Power, "Power target circuit from tool" off.
3. Browse to `pic_eth.hex` (from `build/` or `dist/default/production/`).
4. Program, then Verify.

The hex file contains the configuration words (section 4.4). The board starts the firmware when the
programmer releases MCLR.

### 4.4 Configuration words

| Word | Value | Main settings |
|---|---|---|
| DEVCFG3 | 0xBEFF1010 | USERID 0x1010, FMIIEN OFF (RMII), FETHIO ON (default pins), FUSBIDIO OFF |
| DEVCFG2 | 0xFFF9B11A | FPLLIDIV /3, FPLLRNG 5-10 MHz, FPLLICLK POSC, FPLLMULT x50, FPLLODIV /2, UPLLFSEL 24 MHz |
| DEVCFG1 | 0x5F6BFEF9 | FNOSC SPLL, POSCMOD HS, FSOSCEN ON, IESO ON, FCKSM CSECME, WDTPS 1:2048, FWDTEN OFF, FDMTEN OFF |
| DEVCFG0 | 0xFFFFF7D3 | JTAGEN OFF, ICESEL PGx2, TRCEN OFF, BOOTISA MIPS32, FECCCON OFF_UNLOCKED |
| DEVCP0 | 0xFFFFFFFF | code protection off |

## 5. Boot behaviour

| Time (approx.) | Step |
|---|---|
| 0 ms | Reset. The CPU starts on FRC and switches to the 200 MHz SPLL when the crystal and PLL are ready (two-speed start-up). |
| 1 ms | Reset cause captured, bus clocks, flash wait states, cache, interrupts. All pins set; PHY held in reset. |
| 1 ms | Lamp test: both user LEDs on for 300 ms. |
| 300 ms | I2C5 on. MAC address read from the 24AA02E48 (section 7.1). Stored settings read. ADC calibrated and started. |
| 330 ms | LAN8742A reset released, ID checked over MDIO, auto-negotiation started. Ethernet DMA started. |
| 350 ms | Network stack and UDP ports open. USB module reset (at most 20 ms) and USB interrupt on. Self-test (section 11). LEDs switch to the status patterns. Watchdog started. |
| 370 ms | With a USB host on J1: VBUS seen for 20 ms, D+ pull-up on, the host enumerates the board (section 9). |
| 2-3 s | Ethernet link up (typical auto-negotiation time). DHCP starts. |
| 2-5 s | IP address from DHCP. A "hello" event is broadcast. |
| 22 s | Without a DHCP lease: fallback address 192.168.1.200 (or link-local), section 7.3. |

The firmware is a single main loop (no RTOS). Each pass: watchdog clear, PHY link check (on PHY_INT_B or
every 250 ms), up to 8 received frames, network timers, deferred self-test step, USB (VBUS, attach/detach,
one received line, periodic output), application (button, LEDs, events, deferred reboot or re-configuration). No step blocks for more than a few milliseconds,
except the self-test clock measurement (100 ms) and settings writes (about 40 ms).

## 6. LEDs

### 6.1 Green LED D8 (status)

| Pattern | Meaning |
|---|---|
| Short flash (100 ms) every 2 s | Running, no Ethernet link |
| Fast blink, 4 Hz | Link up, no IP address yet |
| Slow blink, 1 Hz | Link up and IP address configured (normal operation) |

### 6.2 Yellow LED D9 (faults and activity)

Without a fault the yellow LED is off and flashes briefly (30 ms) for each command received.
With a fault it shows the fault code: N short blinks (200 ms on, 300 ms off), a 1.5 s pause, repeated.
If several faults are active, the lowest number is shown.

| Code | Fault |
|---|---|
| 1 | MAC EEPROM (24AA02E48) not readable; the PIC32 factory MAC (or a derived one) is used |
| 2 | Ethernet PHY not answering on MDIO, or wrong PHY ID |
| 3 | Clock fault: not running from the SPLL, SYSCLK off by more than 1 %, or the 32.768 kHz oscillator not running |
| 4 | ADC fault: ADC not ready, or AVDD outside 3.0 to 3.6 V, or die temperature outside -40 to 125 C |
| 5 | No DHCP lease: fallback 192.168.1.200 or a link-local address is in use |
| 6 | The last reset was a watchdog or CPU-exception reset (shown for the first 60 s after start-up) |

### 6.3 Both LEDs

| Pattern | Meaning |
|---|---|
| Both on, 300 ms | Lamp test at start-up |
| Alternating green/yellow, 4 Hz | Identify (command `identify`, or 1 s after a short press of SW2) |
| Both on steadily while SW2 is held | SW2 held for 5 s or more: releasing it erases the stored network settings and reboots |

The user LEDs can also be forced on, off or blinking with the `led` command; mode `auto` returns to the patterns above.

### 6.4 Other LEDs

| LED | Meaning |
|---|---|
| D7 green (power) | +3V3 present (hardware) |
| MagJack green | Ethernet link, blinks with traffic (PHY) |
| MagJack yellow | Link at 100 Mbit/s (PHY) |

## 7. Network behaviour

### 7.1 MAC address

1. The EUI-48 in the 24AA02E48 (addresses 0xFA to 0xFF, factory programmed, Microchip OUI). Normal case.
2. If the EEPROM does not answer or holds an invalid value: the address the PIC32 loads from its factory
   area into the EMAC station address registers at reset (also a Microchip address). Fault code 1 is shown.
3. If that is also invalid: a locally administered address 02:xx:xx:xx:xx:xx made from the device serial number.

`status` reports the source as `mac_src` = `eeprom`, `mcu` or `derived`.

### 7.2 Host name

Default `pic-eth-xxxxxx`, the last three MAC bytes in hex (for example `pic-eth-a1b2c3`). It can be changed
with `config_set` (1 to 31 characters, letters, digits and '-'). It is sent to the DHCP server (option 12) and
shown in discovery replies.

### 7.3 IPv4 address

Stored mode DHCP (default):

1. Link up: DHCP DISCOVER at once, repeated after 4, 8 and 16 s, then every 30 s. The previous address is
   asked for again (option 50).
2. Lease: the address, mask, router and DNS are used. Two gratuitous ARP announcements are sent and a
   "hello" event is broadcast. The lease is renewed at T1 (default half the lease, unicast to the server)
   and rebound at T2 (default 7/8 of the lease, broadcast). When it expires the address is dropped and
   DHCP starts again.
3. No lease 20 s after link-up: the board probes 192.168.1.200 with three ARP probes (RFC 5227). If nobody
   answers within 1 s it uses 192.168.1.200/24 (no gateway). If the address is taken, the board takes a
   link-local address 169.254.x.y/16 derived from its MAC, probed the same way (up to 10 candidates).
   Several boards on a network without DHCP therefore end up with different addresses.
4. DHCP keeps running in the background while a fallback address is in use and replaces it as soon as a
   lease arrives. Fault code 5 is shown while a fallback address is in use.

Stored mode static: the stored address, mask and gateway are used as soon as the link is up, announced with
gratuitous ARP. DHCP is not used.

The address is dropped when the link goes down and configured again when it comes back. A conflict on a
fallback or link-local address moves the board to another link-local address; a conflict on a DHCP or
static address is answered with a gratuitous ARP (defence) and the address is kept.

### 7.4 Supported protocols

| Protocol | Support |
|---|---|
| Ethernet II | unicast to the board's MAC and broadcast; multicast is filtered out by the MAC; frames with CRC errors and runts are rejected |
| ARP | requests, replies, 8-entry cache (300 s), probes and announcements |
| IPv4 | header checksum checked; fragments and IP options are not supported (dropped); DF set on transmit, TTL 64 |
| ICMP | echo reply (ping) to the board's unicast address, up to 1472 data bytes; broadcast pings are ignored |
| UDP | checksum checked when present and always generated; ports 68 (DHCP client), 30303, 5000 |
| DHCP | client, see 7.3 |
| TCP, IPv6, multicast, IGMP | not supported |

### 7.5 Recovery

- Board not found: run `py tools\pic_eth.py discover`. Discovery replies are broadcast, so the board is
  found even when its address is on another subnet.
- Board found but not reachable (wrong subnet): use broadcast target mode, `--mac <board MAC>`, for
  example `py tools\pic_eth.py --mac 04:91:62:a1:b2:c3 config set --dhcp --apply`.
- Settings unusable: hold SW2 for 5 s (both LEDs go on), then release. The stored settings are erased and
  the board reboots with DHCP and the default name.

## 8. UDP protocol (version 1)

### 8.1 Transport

- UDP over IPv4. One JSON object per datagram, ASCII, no framing bytes. A trailing newline is allowed.
- Requests: at most 512 bytes. Responses: at most 1472 bytes (one Ethernet frame).
- Discovery port 30303, command port 5000.

Discovery (port 30303):

- The host sends `{"v":1,"cmd":"discover","seq":N}` to 255.255.255.255:30303 (or a subnet broadcast, or the
  board's address).
- Each board answers with the `discover` response as an IPv4 limited broadcast (destination 255.255.255.255,
  destination MAC ff:ff:ff:ff:ff:ff) to the request's source port, from port 30303. This reaches the host even
  when the board's address is on another subnet. A board without an address answers from 0.0.0.0.
- Other datagrams on port 30303 (other commands, non-JSON) are ignored.

Commands (port 5000):

- The host sends the request to board_ip:5000. The board answers to the request's source address and port,
  from port 5000, using the Ethernet source address of the request (no ARP lookup).
- Broadcast requests to port 5000 are executed only if they carry `"target":"<board MAC>"`. The answer is then
  a limited broadcast to the request's source port. Requests with a `target` that is not the board's MAC are ignored.
- Retransmissions: the board keeps the last response. A request with the same non-zero `seq` from the same
  source address and port within 3 s gets the stored response again and is not executed again. Use a new
  `seq` for every new command and the same `seq` for retries.

Events (board to host, unsolicited): limited broadcast to port 30303, from port 30303.

- `{"v":1,"event":"hello", ...discover fields}` each time the board gets an address.
- `{"v":1,"event":"button", ...discover fields}` on a short press of SW2.

A host that wants events binds UDP 0.0.0.0:30303 (with SO_REUSEADDR) and listens. From firmware 1.1.0 the
same events are also sent on the USB port while it is open (section 9.5).

### 8.2 Message format

Request:

```
{"v":1, "seq":17, "cmd":"<name>", "target":"aa:bb:cc:dd:ee:ff", ...arguments}
```

| Field | Rules |
|---|---|
| `v` | optional integer; if present it must be 1 (else error `version`) |
| `seq` | optional integer 0 to 2147483647, echoed in the response (0 if absent) |
| `cmd` | required string |
| `target` | optional MAC `xx:xx:xx:xx:xx:xx` (`:` or `-`, any case); a foreign MAC makes the board ignore the request |

The board accepts one flat JSON object: values are strings (escapes `\" \\ \/ \b \f \n \r \t`, no `\u`),
integers, `true`, `false` or `null`. Nested objects or arrays, floating-point numbers, more than 16 keys,
keys over 23 characters or strings over 64 characters give error `bad_json`. Unknown keys are ignored.
Where an argument is an integer, a decimal string or a `"0x.."` hex string is also accepted.
Where it is a boolean, 0 and 1 are also accepted.

Response:

```
{"v":1, "seq":17, "cmd":"<name>", "ok":true, ...result fields}
{"v":1, "seq":17, "cmd":"<name>", "ok":false, "err":"<code>", "msg":"<text>"}
```

Responses may contain nested objects and arrays.

| Error code | Meaning |
|---|---|
| `bad_json` | the request is not a flat JSON object within the limits |
| `version` | `v` is not 1 |
| `unknown_cmd` | unknown `cmd` |
| `missing_arg` | a required argument is missing |
| `bad_arg` | an argument has the wrong type or value |
| `bad_pin` | unknown pin name |
| `pin_mode` | the pin is not in the mode the command needs |
| `i2c_nack` | the I2C device did not acknowledge |
| `i2c_error` | I2C bus error or time-out |
| `protected` | I2C write to the on-board EEPROM refused |
| `eeprom` | settings could not be written |
| `busy` | ADC not ready, conversion time-out, or response too large |
| `too_long` | USB only: request line longer than 512 bytes (UDP ignores such datagrams) |
| `not_supported` | the command is not available on this transport (`stream` over UDP) |
| `target` | USB only: `target` is not this board's MAC (UDP ignores such requests) |

### 8.3 Commands

#### discover

No arguments. Result:

| Field | Example | Meaning |
|---|---|---|
| `board` | `"PIC_ETH"` | board type |
| `hw` | `"B"` | hardware revision compiled into the firmware (`BOARD_HW_REV`); `"B"` from firmware 1.0.1 (1.0.0 reported `"A"`) |
| `fw` | `"1.1.0"` | firmware version |
| `name` | `"pic-eth-a1b2c3"` | host name |
| `mac` | `"04:91:62:a1:b2:c3"` | MAC address |
| `ip`, `mask` | `"192.168.1.57"` | current address ("0.0.0.0" if none) |
| `ip_mode` | `"dhcp"` | `dhcp`, `static`, `fallback`, `linklocal` or `none` |
| `link` | `true` | Ethernet link |
| `power` | `"unknown"` | `poe`, `usb` or `unknown` (section 2.5) |
| `uptime_s` | `1234` | seconds since start-up |

`discover` is also accepted on port 5000.

#### status

No arguments. Result: the `discover` fields plus:

| Field | Meaning |
|---|---|
| `build` | compile date and time |
| `mac_src` | `eeprom`, `mcu` or `derived` (section 7.1) |
| `gw`, `dns`, `dhcp_server` | addresses ("0.0.0.0" if none) |
| `lease_s` | remaining DHCP lease in seconds (0 if not DHCP; 4294967295 = infinite) |
| `cfg_mode` | stored mode, `dhcp` or `static` |
| `speed` | 0, 10 or 100 |
| `duplex` | `full`, `half` or `none` |
| `phy_addr`, `phy_id` | MDIO address and ID, e.g. `"0007:c131"` |
| `pwr_pin` | raw level of PWR_SRC_POE (0 or 1) |
| `pwr_detect` | true if the build can tell USB from PoE (`BSP_PWRSRC_PULLUP_FITTED`) |
| `button` | 1 while SW2 is pressed |
| `temp_c` | die temperature, one decimal, about +-5 C; null if the ADC is not available |
| `vdd_mv` | AVDD measured against the internal 1.2 V reference; null if not available |
| `sysclk_hz` | SYSCLK measured against the 32.768 kHz crystal at the last self-test (0 = not measured) |
| `reset` | cause of the last reset: `por`, `bor`, `mclr`, `wdt`, `sw`, `cfg`, `dmt`, `exception` or `other` |
| `exc_code`, `exc_epc` | only when `reset` is `exception`: CP0 Cause.ExcCode and the faulting address |
| `wdt` | true if the watchdog is running |
| `selftest` | `{"pass": bool, "mask": int, "fail": [names]}` (section 11) |
| `counters` | `{"rx": frames received, "tx": frames sent, "rx_drop": frames/packets dropped, "rx_err": frames with CRC/code errors, "cmds": commands executed}` |
| `leds` | modes of LED 1 and LED 2, e.g. `["auto","auto"]` |
| `usb` | from 1.1.0, the last field: `{"enabled", "vbus", "attached", "configured", "suspended", "dtr", "speed", "baud", "rx", "tx", "drops"}`; only `enabled` (false) in a build without USB. `speed` is `none`, `full` or `high`; `baud` is the last value the host set (no effect); `rx`/`tx` are data bytes; `drops` counts output lines dropped because the host did not read (section 9.5) |

#### selftest

No arguments. Runs the self-test now (about 150 ms) and returns `pass` (all fault-class tests passed),
`mask` (bit set = test failed, all tests) and `tests`: an array of
`{"name", "bit", "pass", "info", "detail"}` objects (section 11).

#### gpio_get

Optional argument `pin`. With `pin`, the result is one pin object:

```
{"pin":"RB0","hdr":"J3.3","an":"AN0","mode":"analog","pull":"none","od":false,"value":null}
```

Without `pin`, the result is `pins`: an array with all 20 J3/J4 I/O pins in the short form (no `hdr` and `an`,
so the reply fits in one frame): `{"pin","mode","pull","od","value"}`.

| Field | Values |
|---|---|
| `pin` | port name (RB0 ... RF3) |
| `hdr` | terminal-block pole (J3.3 ... J4.16) |
| `an` | ADC input name, or null |
| `mode` | `in`, `out` or `analog` |
| `pull` | `none`, `up` or `down` |
| `od` | open-drain output |
| `value` | pin level read from the port (0/1), null in analog mode |

Pin arguments accept the port name (`RB0`), the terminal-block pole (`J3.3`) or the ADC name (`AN0`), in any case.

#### gpio_mode

Arguments: `pin` (required); `mode` (required: `in`, `out`, or `analog` for pins with an ADC input);
`pull` (`none`, `up`, `down`; default `none`; ignored in analog mode); `od` (open drain, only for `out`);
`value` (initial output level for `out`, default 0). Result: the pin object.

#### gpio_set

Arguments: `pin`, `value` (0/1 or true/false). The pin must be in mode `out` (else `pin_mode`).
Result: the pin object.

#### adc_read

Arguments: optional `pin`; optional `samples` (1 to 64, default 4, averaged). Without `pin`, every J3 pin in
analog mode is converted. Result: `vref_mv` (the reference used for the conversion to millivolts: the
measured AVDD if it is between 3.0 and 3.6 V, else 3300) and `adc`: an array of
`{"pin":"RB0","ch":"AN0","raw":2048,"mv":1650}` (12-bit, 0 to 4095). Error `pin_mode` if the pin is not in
analog mode.

#### led

Arguments: `led` (1 = green D8, 2 = yellow D9), `mode` (`auto`, `on`, `off`, `blink` at 2 Hz).
Result: `led`, `mode`. Not stored; after a reboot both LEDs are in `auto`.

#### identify

Argument: optional `seconds` (1 to 60, default 10). Both user LEDs alternate at 4 Hz. Result: `seconds`.

#### reboot

Argument: optional `delay_ms` (100 to 5000, default 250). The response is sent first, then the board resets.
Result: `delay_ms`.

#### config_get

No arguments. Result: `valid` (settings found in the EEPROM), `cfg_mode` (`dhcp` or `static`),
`static_ip`, `static_mask`, `static_gw`, `name`.

#### config_set

Arguments (all optional; only those given change): `ip_mode` (`dhcp` or `static`), `ip`, `mask`, `gw`
(dotted strings), `name`, `apply` (boolean, default false). Static mode needs a valid unicast `ip`, a
contiguous `mask`, and a `gw` that is 0.0.0.0 or a host in the same subnet. The settings are written to the
EEPROM. With `apply` the address configuration restarts right after the response (the board may then be
at a new address); without it they take effect at the next reboot. Result: the `config_get` fields plus
`reboot_required`.

#### config_reset

No arguments. The stored settings are erased (DHCP, default name at the next start-up). Result: the
`config_get` fields plus `reboot_required` (true).

#### i2c_scan

No arguments. Probes 7-bit addresses 0x08 to 0x77 on I2C5 (J3 poles 14/15). Result: `found`, an array of
integers. The on-board 24AA02E48 answers on all of 0x50 to 0x57 (its address pins are not used).

#### i2c_xfer

Arguments: `addr` (8 to 119, or `"0x08"` to `"0x77"`), `write` (hex string, up to 32 bytes, optional), `read`
(0 to 32 bytes, optional); at least one of `write` and `read`. The board writes, then reads after a
repeated start. To 0x50 to 0x57 (the on-board MAC and settings EEPROM) only a one-byte write (address
pointer) is allowed; anything longer gives `protected`. Result: `addr`, `written` (bytes), `data` (hex string
of the bytes read). I2C errors: `i2c_nack`, `i2c_error`. This command is not retried automatically by the tool.

#### stream

USB only (over UDP: error `not_supported`). Arguments: `period_ms` (100 to 3600000, default 1000; 0 stops),
`full` (boolean, default false). Result: `period_ms`, `full`. The first event follows at once, then one
every `period_ms`, as a line `{"v":1,"event":"stream","n":N,...}` with: `n` (sample counter from 0), `t_ms`,
`uptime_s`, `power`, `link`, `speed`, `duplex`, `ip`, `ip_mode`, `temp_c`, `vdd_mv`, `io` (bit mask of the
input levels: bit 0 = RB0/J3.3 ... bit 10 = RB12/J3.13, bit 11 = RG6/J4.3 ... bit 19 = RF3/J4.16), `analog`
(bit mask of the pins in analog mode), `adc` (`{"RB0":mV,...}` for the analog pins, or null), with `full` the
`status` object, and `drops`. A new `stream` request replaces the running one; closing the port stops it.

### 8.4 Examples

```
> {"v":1,"seq":5,"cmd":"gpio_mode","pin":"RG6","mode":"out","value":1}
< {"v":1,"seq":5,"cmd":"gpio_mode","ok":true,"pin":"RG6","hdr":"J4.3","an":null,"mode":"out","pull":"none","od":false,"value":1}

> {"v":1,"seq":6,"cmd":"adc_read","pin":"J3.3","samples":16}
< {"v":1,"seq":6,"cmd":"adc_read","ok":true,"vref_mv":3312,"adc":[{"pin":"RB0","ch":"AN0","raw":2047,"mv":1656}]}

> {"v":1,"seq":7,"cmd":"gpio_set","pin":"RB0","value":1}
< {"v":1,"seq":7,"cmd":"gpio_set","ok":false,"err":"pin_mode","msg":"pin is not in mode out (use gpio_mode)"}
```

A quick test without the tool (Linux): `echo '{"cmd":"status"}' | nc -u -w1 192.168.1.57 5000`.

## 9. USB virtual COM port

From firmware 1.1.0 the USB-C connector J1 is also a USB device: one virtual COM port (USB CDC-ACM, full
speed, 12 Mbit/s). The port carries the JSON protocol of section 8 (one request and one reply per line) and
a text terminal for a person, at the same time. The board still takes its power from USB-C or PoE as
before (section 2.5); the data function does not change the power path.

`Docs/USB_Transport_Spec.md` is the full description for writers of host software (finding the port by
serial number with pyserial or SetupAPI, framing, timeouts, replies versus events, an example program).
This section is the summary.

### 9.1 Device identity

| Item | Value |
|---|---|
| Vendor ID / Product ID | 0x04D8 / 0x000A (placeholder, see below) |
| Manufacturer / product string | `PIC_ETH` / `PIC_ETH` |
| Serial number string | the board MAC as 12 upper-case hex digits, e.g. `049162A1B2C3` |
| bcdDevice | firmware version, 0x0110 for 1.1.0 |
| Classes | device EF/02/01 (interface association); interface 0 CDC ACM 02/02/00, interface 1 CDC data 0A/00/00 |
| Endpoints | EP0 64 bytes; bulk IN 0x81 and OUT 0x01, 64 bytes; interrupt IN 0x82 (16 bytes, never sends) |
| Power | bMaxPower 500 mA; self-powered flag set while the board runs from PoE |

**VID / PID.** 0x04D8:0x000A is Microchip's ID for its CDC serial example and is shared by many products.
It is a placeholder for development and must be replaced before the board is sold: request a sublicensed
product ID from Microchip for the 0x04D8 vendor ID (free for PIC32 users) or use your own USB-IF vendor ID,
then change `USB_VID` / `USB_PID` in `include/board_config.h`. Host software should identify the board by
the product string and the serial number (the MAC), not by VID/PID alone.

The serial number gives every board its own, stable COM port number on a PC.

### 9.2 Host drivers

| System | Driver | Port |
|---|---|---|
| Windows 10 / 11 | in-box `usbser.sys`, no INF, no download | "USB Serial Device (COMn)" under Ports (COM & LPT); the parent is a "USB Composite Device" |
| Windows 7 / 8.1 | needs an INF for `usbser.sys` (not supplied) | `COMn` |
| Linux | `cdc_acm` | `/dev/ttyACMn`, `/dev/serial/by-id/usb-PIC_ETH_PIC_ETH_<serial>-if00` |
| macOS | `AppleUSBACM` | `/dev/cu.usbmodem...` |

The interface protocol is 0 (not an AT-command modem), so Linux ModemManager does not probe the port.

### 9.3 Port settings and sessions

Any baud rate, data bits, parity and stop bits are accepted: the values are stored and returned to the host
but have no effect, the data always moves at the USB bus speed. Any baud works, e.g. 921600 or 3000000; the
real speed is USB full speed, 12 Mbit/s. Use no flow control. DTR must be on (pyserial, PuTTY and Tera Term
set it; .NET `SerialPort` needs `DtrEnable = true`).

| Event | Board behaviour |
|---|---|
| VBUS appears (host cable plugged) | after 20 ms the D+ pull-up goes on and the host enumerates the board |
| Port opened (DTR 0 -> 1) | old unread output is discarded; banner `PIC_ETH <name> FW 1.1.0 - type help` and the prompt `pic_eth> ` |
| Port closed (DTR 1 -> 0) | `watch` and `stream` stop, events stop |
| VBUS gone, board reset | the port disappears from the host; it comes back with the same name |

Without DTR, requests are still answered, but there is no banner and there are no events.

### 9.4 Line format

Host to board: lines end with CR, LF or CR LF; at most 512 bytes.

| Line starts with | Treated as | Answer |
|---|---|---|
| `{` | JSON request, as over UDP (section 8.2) | one JSON reply line, no echo, no prompt |
| anything else | terminal command (section 9.6) | echo while typing, text, prompt |

Board to host: every line ends with CR LF. A JSON line always starts at the beginning of a line (the
board inserts CR LF after a prompt). Replies start with `{"v":1,"seq":`, events with `{"v":1,"event":`;
lines that do not start with `{` are terminal text and a program skips them.

JSON over USB differs from UDP only in these points:

| Topic | USB behaviour |
|---|---|
| Request longer than 512 bytes | reply `{"v":1,"seq":0,"ok":false,"err":"too_long",...}` |
| Malformed request | always answered (`bad_json`, `missing_arg`, ...) |
| `target` | optional; a foreign MAC gives error `target`, a non-string `bad_arg` |
| Duplicate `seq` | executed again (no retransmission cache: USB does not lose data) |
| `stream` | supported (USB only) |
| Order | one line is executed per main-loop pass; several requests in one write are answered in order |

The replies themselves are the same bytes as over UDP.

### 9.5 Events, stream, buffers

The `hello` and `button` events (section 8.1) are also sent as JSON lines while the port is open.
`{"cmd":"stream","period_ms":N}` (section 8.3) sends a `stream` event line every N ms with the live values;
it is meant for programs that log or plot.

The board has a 2 KB input buffer (when it is full the host is held off by the USB protocol, nothing is
lost) and an 8 KB output buffer. Replies and echo use the free space; events, `stream` and `watch` lines are
only queued if 1600 bytes stay free, so a reply always fits even while a stream runs into a host that does
not read. Lines that do not fit are dropped and counted (`drops`); the board never waits for the host.

### 9.6 Terminal

Typing: the board echoes every character. Backspace and Delete erase, Ctrl-U erases the line, Ctrl-C
cancels it, arrow keys are ignored. Enter (CR, LF or CR LF) executes. Commands and pin names are not case
sensitive. Every text command builds the same JSON request a program would send and shows the reply as
text, so both give the same results.

| Command | Action |
|---|---|
| `help` | command list |
| `status` | board status, one item per line (the `status` reply as text) |
| `watch [ms] [full]` | one status line every ms (default 1000, minimum 100); `full`: the whole status block each time; any key stops |
| `gpio` | table of all J3/J4 pins |
| `gpio <pin>` | one pin (`J3.3`, `RB0`, `AN0`, ...) |
| `gpio <pin> in\|out\|an [up\|down\|none] [od] [0\|1]` | set the mode (as `gpio_mode`) |
| `gpio <pin> 0\|1` | drive an output (as `gpio_set`) |
| `adc [pin]` | analog inputs in mV |
| `led`, `led 1\|2 auto\|on\|off\|blink` | LED modes |
| `identify [s]` | blink both LEDs (default 10 s) |
| `selftest` | run the self-test, table of results |
| `config` | stored network settings |
| `config set <key> <value> ... [apply]` | keys `ip_mode dhcp\|static`, `ip`, `mask`, `gw`, `name` (as `config_set`) |
| `config reset` | erase the settings, asks `[y/N]` |
| `i2c scan` | I2C5 addresses that answer |
| `reboot` | restart the board, asks `[y/N]` |
| `version` | firmware, protocol and USB IDs |

A JSON request can also be typed at the prompt; it is answered as JSON.

`watch` prints a legend and then one line per period (131 characters: set the terminal to 132 columns):
uptime in seconds, power source, link (`100F` = 100 Mbit/s full duplex), IP address, die temperature, AVDD
in mV, the J3 and J4 pole levels in pole order (`0`/`1`, `a` = analog mode) and the millivolts of the 11 J3
analog pins (`-` for a pin in digital mode). Enter, space, `q` or any control key stops it; typing another
command also stops it and the command runs (e.g. `watch off`, `status`).

### 9.7 PuTTY and Tera Term

| Program | Settings |
|---|---|
| PuTTY | Connection type Serial, Serial line `COMn`, Speed 921600 (any value); Connection > Serial: 8 data bits, 1 stop bit, parity None, flow control None; Terminal: Local echo and Local line editing "Force off"; Window: 132 columns for `watch` |
| Tera Term | File > New connection > Serial, port `COMn`; Setup > Serial port: 921600 (any), 8 bit, none, 1 bit, flow control none; Setup > Terminal: New-line Receive CR (or AUTO), Transmit CR, local echo off, 132 x 40 |

If the banner was missed (port opened before the board was ready), press Enter: the prompt appears.

### 9.8 Example session

Captured from the host test (`Fimware/test/host`) with simulated board values; a real board shows its own
values. `watch` lines are shortened here after the RB3 column; on the terminal they continue to RB12.

```
PIC_ETH pic-eth-a1b2c3 FW 1.1.0 - type help
pic_eth> status
PIC_ETH pic-eth-a1b2c3   hw B   FW 1.1.0   build Dec  5 2026 12:39:15
  power      poe   (PWR_SRC_POE pin 1)
  ethernet   link up, 100 Mbit/s full duplex   PHY addr 0 id 0007:c131
  mac        04:91:62:a1:b2:c3 (eeprom)
  ipv4       192.168.1.57 / 255.255.255.0   gw 192.168.1.1   dns 192.168.1.1
  ip mode    dhcp (stored: dhcp)   server 192.168.1.1   lease 3500 s
  usb        full speed, port open (DTR), baud 921600 (any value works)
             rx 20 B   tx 1485 B   dropped lines 0
  temp       41.5 C   avdd 3301 mV   sysclk 200.00 MHz
  uptime     0d 01:02:03 (3723 s)
  reset      por   watchdog on
  selftest   PASS   (fail mask 0x0000)
  counters   frames rx 1234 tx 567   dropped 1   errors 0   commands 44
  leds       1 green auto   2 yellow blink   button released
pic_eth> gpio J4.3 out 1
  pin   header adc   mode    pull  od   value
  RG6   J4.3   -     out     none  no   1
pic_eth> selftest
  selftest PASS   (fail mask 0x0000)
  bit  test        class  result  detail
    0  clock       fault  pass    sysclk 200.00 MHz
    ...
    8  usb         info   yes     clock ok, configured, port open
pic_eth> watch 500
watch every 500 ms - press any key to stop
   uptime s power   link ip               temp  avdd  J3 3..13     J4 3..16   RB0  RB1  RB2  RB3 ...
     3723.0 poe     100F 192.168.1.57     41.5  3301  aaaaaaaaaaa  100000000    6   35   65   95 ...
     3723.5 poe     100F 192.168.1.57     41.5  3301  aaaaaaaaaaa  100000000    6   35   65   95 ...
watch stopped
pic_eth> 
{"v":1,"seq":1,"cmd":"gpio_get","ok":true,"pin":"RG6","hdr":"J4.3","an":null,"mode":"out","pull":"none","od":false,"value":1}
```

The last line answers `{"cmd":"gpio_get","pin":"J4.3","seq":1}` typed at the prompt (not echoed).

### 9.9 Driver notes

The USB driver (`src/drivers/usb_cdc.c`) is bare-metal (no Harmony) and runs the control endpoint and the
data endpoints in the USB interrupt (priority 1, shadow register set 2); the main loop moves data through
the two buffers. Nothing in it waits without a bound, so the 2 s watchdog is never at risk. Items of the
PIC32MZ EF silicon errata (DS80000663) and the reference manual (DS60001326) taken into account:

| Item | Handling |
|---|---|
| USB module in Sleep (errata) | `USBSSEN` kept 0 (Sleep is not used) |
| Remote wake-up not supported (errata) | not offered in the descriptors, `SET_FEATURE` refused |
| LPM not supported (errata) | USB 2.00 without a BOS descriptor, so hosts do not use LPM |
| TX FIFO flush (errata) | FLUSH written together with TXPKTRDY = 0, twice, and only while a packet is loaded |
| Flash wait states at 200 MHz (errata item 38) | 3 wait states |
| Persistent interrupts (FRM) | the module flags are read first, then the interrupt flag is cleared |
| USB ID pin not used (FUSBIDIO = OFF) | ID forced to device mode in USBCRCON |
| SET_ADDRESS | the new address is applied after the status stage |
| VBUS rule | D+ pull-up only while VBUS is valid (`USB_VBUS_SENSE`) |

The driver has not yet run on a board: see section 9.10.

### 9.10 First-board check

The USB driver has not yet run on a board. On the first board:

1. Without a USB cable, over Ethernet: `status` shows `"usb":{"enabled":true,"vbus":false,...}` and the
   self-test item `usb` says `clock ok, no VBUS (no host)`. If it says `soft reset time-out (USB clock?)`,
   note it and go on: the firmware then releases the module reset itself.
2. Connect J1 to a Windows 10/11 PC. Device Manager shows "USB Serial Device (COMn)" under Ports (COM &
   LPT); its Properties > Details > Parent is `USB\VID_04D8&PID_000A\<MAC as 12 hex digits>` and Bus reported
   device description is `PIC_ETH`. "Unknown USB Device (Device Descriptor Request Failed)" means the
   enumeration failed: read the `usb` object of `status` over Ethernet and report it.
3. Open COMn in PuTTY (section 9.7): banner and prompt. Try `help`, `status`, `watch 200` and a key to stop.
4. JSON from a program: the command below (Python with pyserial, typed in cmd.exe; replace COMn) prints the
   `status` reply line.
5. Unplug and replug J1 with the port open; run the board from USB only, then from PoE with USB connected:
   the port comes back each time and `status` shows no watchdog reset.
6. `{"cmd":"stream","period_ms":100}` for a few minutes with a program reading, then with the program
   stopped (no read): the board keeps answering over Ethernet and `drops` grows.

Command for step 4:

```
py -c "import serial,time; s=serial.Serial('COMn',921600,timeout=1); time.sleep(.2); s.reset_input_buffer(); s.write(b'{\"cmd\":\"status\",\"seq\":1}\n'); print(s.read_until(b'}\r\n').strip().decode())"
```

## 10. Watchdog and fault handling

- Watchdog: clocked from the internal LPRC, post-scaler 1:2048, time-out about 2 s. It is off in the
  configuration words (`FWDTEN = OFF`) and switched on by the firmware at the end of start-up, in production
  builds only (`FW_WDT_ENABLE`; Debug builds leave it off so a halted debugger does not reset the board).
  The main loop clears it on every pass. The longest blocking step is the 100 ms clock measurement.
- CPU exceptions: the general exception handler stores the exception code and address in a RAM record that
  survives a software reset, then resets the board. After the restart `status` reports `"reset":"exception"`
  with `exc_code` and `exc_epc`, and the yellow LED shows code 6 for 60 s.
- Clock failure: the fail-safe clock monitor switches to the internal oscillator if the crystal stops; the
  self-test then reports a clock fault (code 3).
- The reset cause (`por`, `bor`, `mclr`, `wdt`, `sw`, `exception`, ...) is read from RCON at start-up and
  reported in `status`.

## 11. Self-test

The self-test runs at every start-up and on the `selftest` command. Results are reported in `status`
(`selftest`), in the `selftest` response, and as yellow LED fault codes.

| Bit | Name | Class | Check | LED code |
|---|---|---|---|---|
| 0 | `clock` | fault | CPU runs from the SPLL, no clock-fail flag, and SYSCLK measured against the 32.768 kHz crystal is within +-1 % of 200 MHz | 3 |
| 1 | `sosc` | fault | 32.768 kHz oscillator ready and counting | 3 |
| 2 | `eeprom_mac` | fault | EUI-48 read from the 24AA02E48 (3 attempts) and valid (not all 0 or all 1, unicast) | 1 |
| 3 | `phy_id` | fault | LAN8742A answers on MDIO with ID 0x0007 / 0xC13x | 2 |
| 4 | `link` | info | Ethernet link up (follows the live link state) | - |
| 5 | `adc_vref` | fault | ADC ready and AVDD from the internal reference between 3.0 and 3.6 V | 4 |
| 6 | `temp` | fault | die temperature between -40 and 125 C | 4 |
| 7 | `config` | info | network settings stored in the EEPROM (fails = defaults in use) | - |
| 8 | `usb` | info | from 1.1.0: the USB module came out of its reset at start-up (USB clock running); the detail also tells `no VBUS (no host)`, `VBUS, not configured` or `configured, port open/closed`; `disabled in this build` with `FW_USB_ENABLE = 0` | - |

`pass` is true when all fault-class tests pass; informational tests do not count. `mask` has a bit set for
every test that did not pass, including the informational ones.

Clock measurement: Timer1 counts the 32.768 kHz crystal while the core timer (SYSCLK/2) runs; 3277 crystal
periods (100 ms) are compared with the core timer count. Both crystals are +-50 ppm, so the +-1 % limit only
trips on real faults (wrong PLL setting, switch to the internal oscillator, dead crystal). The 32.768 kHz
crystal can take up to about 2 s to start; if it is not ready during the start-up self-test, the clock tests
are completed in the main loop as soon as it is, or marked failed 3 s after start-up.

Reading the results with the tool:

```
py tools\pic_eth.py selftest          # runs it now, exit code 1 if a fault-class test fails
py tools\pic_eth.py status            # last result in the "Self-test" line
```

## 12. Settings storage

The settings are stored in the user half (0x00 to 0x7F) of the 24AA02E48; the EUI-48 lives in the
write-protected upper half and is never written.

| Address | Size | Content |
|---|---|---|
| 0x00 | 2 | magic "PE" |
| 0x02 | 1 | layout version (1) |
| 0x03 | 1 | record length (0x34) |
| 0x04 | 1 | IP mode: 0 = DHCP, 1 = static |
| 0x08 | 4 | static IP (big-endian) |
| 0x0C | 4 | static mask |
| 0x10 | 4 | static gateway |
| 0x14 | 32 | host name, NUL terminated |
| 0x34 | 2 | CRC-16/CCITT-FALSE over 0x00 to 0x33 |

A blank or corrupt record means defaults: DHCP and the default name. A stored static record with an unusable
address is ignored (DHCP is used). Writes use 8-byte pages and ACK polling (about 40 ms in total).

## 13. Host software

`5-Software/tools/pic_eth.py` (Python 3.8+, standard library only) implements the protocol as a library
(`Board` class, `discover()`, `listen_events()`) and a command-line tool. Examples, from the `5-Software` folder:

```
py tools\pic_eth.py discover
py tools\pic_eth.py status
py tools\pic_eth.py -b 192.168.1.57 gpio mode RG6 out --value 1
py tools\pic_eth.py gpio set RG6 0
py tools\pic_eth.py adc --samples 16
py tools\pic_eth.py selftest
py tools\pic_eth.py config set --static --ip 192.168.1.60 --mask 255.255.255.0 --gw 192.168.1.1 --apply
py tools\pic_eth.py --mac 04:91:62:a1:b2:c3 config set --dhcp --apply
py tools\pic_eth.py listen
```

`5-Software/GUI/pic_eth_gui.py` is a tkinter window over the same library (boards, status, GPIO, ADC, LEDs,
self-test, settings, events). `tools/sim_board.py` simulates a board on the PC for trying both without
hardware. See the `README.md` files in those folders. On Windows, allow Python through the firewall for
private networks, otherwise discovery replies are blocked.

The USB port needs no special software: any serial terminal (section 9.7) for a person, and any serial
library for a program (`USB_Transport_Spec.md` has a Python example with pyserial).

## 14. Known limitations and open items

1. Power source: Rev B reports `poe` or `usb` (section 2.5). The pull-up on the TPS2121 status output
   (R24 10 k to +3V3, R23 1 k in series) was added during the Rev A layout and is fitted on Rev B; a board
   without it must be built with `BSP_PWRSRC_PULLUP_FITTED = 0`.
2. USB (firmware 1.1.0) has not yet run on a board. It was compiled, its descriptors were checked in the
   built image, and everything above the USB driver was tested on a PC (`Fimware/test`). Check the first
   board as in section 9.10.
3. USB IDs: 0x04D8:0x000A is a placeholder (section 9.1); replace it before production. High speed
   (`USB_HIGH_SPEED = 1`) compiles but is untried. The board does not reduce its current when the host
   suspends the bus (a USB rule for bus-powered devices); Windows does not suspend `usbser.sys` ports by
   default.
4. No authentication on the UDP protocol. Use the board on a trusted network segment.
5. ADC sampling time is 4 us per conversion; sources above about 50 kOhm need a buffer or a capacitor at the pin.
   Accuracy is limited by AVDD (3.3 V from the board regulator; the measured value is used as reference).
6. The die temperature is the uncalibrated on-chip sensor (about +-5 C).
7. No TCP, IPv6, multicast or IP fragment support.
8. Not yet verified on hardware: the first boards should be checked with the self-test, `status`, ping,
   DHCP, a fallback test (network without DHCP) and the USB check of item 2 before production use.
9. Hardware revision: firmware 1.0.1 and later report `"hw":"B"` (`BOARD_HW_REV` in `include/board_config.h`). The
   firmware cannot read the board revision, so a Rev A board running it also reports `"B"`; firmware 1.0.0
   reported `"A"` on every board.
10. Programming: Rev B has no ICSP header; the PICkit is wired into J4 poles 11 to 16 in PICkit order
   (section 4.1).

## Appendix A. Source files

| File | Content |
|---|---|
| `src/main.c` | start-up sequence, main loop |
| `src/bsp/config_bits.c` | configuration words |
| `src/bsp/sysclk.c` | bus clocks, flash wait states, cache, interrupt mode, unused modules off |
| `src/bsp/systick.c` | 1 ms tick (core timer interrupt), delays |
| `src/bsp/board.c` | on-board pins: LEDs, button, power source, PHY control, Ethernet pins |
| `src/bsp/hdr_io.c` | J3/J4 I/O pins |
| `src/bsp/adc.c` | ADC, AVDD and temperature |
| `src/bsp/reset.c` | reset cause, software reset, watchdog, exception handler |
| `src/drivers/i2c5.c` | I2C5 master with bus recovery |
| `src/drivers/eeprom_24aa02e48.c` | EUI-48 and user EEPROM |
| `src/drivers/eth_mac.c` | Ethernet MAC, DMA descriptor rings, MDIO |
| `src/drivers/lan8742a.c` | PHY driver |
| `src/drivers/usb_cdc.c` | USB device driver, CDC-ACM virtual COM port (bare metal) |
| `src/drivers/usb_desc.c` | USB descriptors, serial number from the MAC |
| `src/net/net.c` | Ethernet, IPv4, ICMP, UDP |
| `src/net/arp.c` | ARP and ARP cache |
| `src/net/dhcp.c` | DHCP client |
| `src/net/ipconfig.c` | address management, fallback, conflict detection |
| `src/app/app_proto.c` | protocol dispatcher for UDP and USB |
| `src/app/json.c` | JSON parser and writer, reader for nested replies |
| `src/app/app_usb.c` | USB port: lines, echo, prompt, events, `stream`, `watch` |
| `src/app/app_term.c` | terminal commands |
| `src/app/selftest.c` | self-test |
| `src/app/led_status.c` | LED patterns |
| `src/app/config_store.c` | settings in the EEPROM |
| `src/app/app.c` | button, events, deferred actions |
| `include/board_config.h` | board constants and build options |
| `include/version.h` | firmware and protocol version |
| `test/check_usb_desc.py` | checks the USB descriptors in the built ELF |
| `test/host/` | PC tests: UDP replies 1.0.1 against 1.1.0, USB line handling and terminal (`run_host_tests.sh`) |
