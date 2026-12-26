# PIC_ETH USB Transport Specification

Document PIC_ETH-USB-SPEC, revision A, firmware 1.1.0, protocol version 1, 2026-12-05

| Revision | Date | Change |
|---|---|---|
| A | 2026-12-05 | First release, firmware 1.1.0 |

## 1. Scope

From firmware 1.1.0 the USB-C connector J1 of the PIC_ETH board is also a USB device: one virtual COM
port (USB CDC-ACM). The port carries two things at the same time:

- the JSON protocol of the UDP interface (firmware manual, section 8), one request and one reply per line,
  for programs;
- a text terminal (`help`, `status`, `watch`, `gpio`, ...) for a person with PuTTY, Tera Term or any other
  serial terminal.

This document is for people who write host software for the USB port: how to find the port, how to open
it, the framing, timeouts, and how to tell replies, events and terminal text apart. The commands
themselves are the ones of the UDP protocol and are described in the firmware manual.

Status: the USB driver is new in 1.1.0 and has not yet been tried on a board. Everything above the USB
driver (line handling, terminal, JSON dispatch) was tested on a PC with the driver replaced by a model
(`Fimware/test/host`). See section 11.

## 2. USB identity

| Item | Value |
|---|---|
| USB version | 2.0, full speed (12 Mbit/s). High speed is a build option (`USB_HIGH_SPEED`), off and untried |
| Vendor ID / Product ID | 0x04D8 / 0x000A (see the note below) |
| bcdDevice | firmware version as BCD: 0x0110 for 1.1.0 |
| Manufacturer string | `PIC_ETH` |
| Product string | `PIC_ETH` |
| Serial number string | the board MAC address as 12 upper-case hex digits, e.g. `049162A1B2C3` |
| Device class | 0xEF / 0x02 / 0x01 (interface association) |
| Function | CDC ACM, interfaces 0 and 1, grouped by an interface association descriptor |
| Interface 0 | communication class 0x02 / 0x02 (ACM) / 0x00, interrupt IN 0x82 (16 bytes, never sends) |
| Interface 1 | data class 0x0A, bulk IN 0x81 and bulk OUT 0x01, 64 bytes |
| Configuration | one; bMaxPower 500 mA; self-powered flag set while the board runs from PoE |
| Remote wake-up | not supported (PIC32MZ EF silicon errata) |

**VID / PID note.** 0x04D8:0x000A is Microchip's ID for its CDC serial example code. It is a placeholder:
it is shared by many products and must not be shipped. Before production, get a product ID (a Microchip
sublicensed PID for the 0x04D8 vendor ID, free for PIC32 customers, or your own USB-IF vendor ID) and
change `USB_VID` / `USB_PID` in `Fimware/include/board_config.h`; nothing else depends on them. Host
software should find the board by the product string `PIC_ETH` and the serial number (the MAC), not only
by VID/PID. A PC where a Microchip CDC driver package was once installed may show the port under that
package's name; it is still the same `usbser.sys` driver.

The bInterfaceProtocol 0x00 ("no protocol", not an AT-command modem) keeps Linux ModemManager (default
filter policy) from probing the port as a modem. Windows does not care: its `usbser.inf` matches the compatible IDs
`USB\Class_02&SubClass_02` and `USB\Class_02`.

## 3. Operating systems

| System | Driver | Port name |
|---|---|---|
| Windows 10 and 11 | in-box `usbser.sys`, loaded automatically (no INF, no download) | `COMn`, "USB Serial Device (COMn)" |
| Windows 7 / 8.1 | needs an INF that points to `usbser.sys` (not supplied) | `COMn` |
| Linux | `cdc_acm` | `/dev/ttyACMn`, stable name `/dev/serial/by-id/usb-PIC_ETH_PIC_ETH_<serial>-if00` |
| macOS | `AppleUSBACM` | `/dev/cu.usbmodem<...>` |

Windows remembers the COM number per board (per serial number): the same board gets the same COM port
on that PC every time, a second board gets another number. On Linux the user needs access to
`/dev/ttyACMn` (group `dialout` on most distributions).

Windows Device Manager shows:

| Where | Entry |
|---|---|
| Ports (COM & LPT) | USB Serial Device (COMn) |
| Universal Serial Bus controllers | USB Composite Device (the parent) |
| Port > Properties > Details > Hardware Ids | `USB\VID_04D8&PID_000A&REV_0110&MI_00`, `USB\VID_04D8&PID_000A&MI_00` |
| Port > Properties > Details > Parent | `USB\VID_04D8&PID_000A\049162A1B2C3` (the serial number = MAC) |
| Port > Properties > Details > Bus reported device description | `PIC_ETH` |

## 4. Finding the port

### 4.1 Python (pyserial 3.5 or later)

pyserial reads the serial number of a composite device from its parent, so `serial_number` is the MAC:

```
from serial.tools import list_ports

def find_pic_eth(mac=None):
    """COM port names of PIC_ETH boards; mac like "04:91:62:a1:b2:c3" picks one board."""
    want = mac.replace(":", "").replace("-", "").upper() if mac else None
    ports = []
    for p in list_ports.comports():
        if p.vid is None:
            continue
        if p.product != "PIC_ETH" and (p.vid, p.pid) != (0x04D8, 0x000A):
            continue
        if want and (p.serial_number or "").upper() != want:
            continue
        ports.append(p.device)
    return ports
```

`p.product` is the product string on Linux and macOS; on Windows pyserial leaves it empty (its
`description` is the driver's name, "USB Serial Device (COM7)"), so there the VID/PID test is the one
that matches. Keep the
serial-number test: other products also use 0x04D8:0x000A.

`py -m serial.tools.list_ports -v` lists all ports with VID:PID and serial number.

### 4.2 Windows SetupAPI (C, C#, ...)

1. `SetupDiGetClassDevs(&GUID_DEVINTERFACE_COMPORT, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE)`.
2. For each device: `SetupDiGetDeviceRegistryProperty(..., SPDRP_HARDWAREID, ...)` gives a multi-string;
   keep the device if it contains `VID_04D8&PID_000A` and `MI_00`.
3. `CM_Get_Parent(&parent, devinfo.DevInst, 0)` and `CM_Get_Device_ID(parent, ...)` give
   `USB\VID_04D8&PID_000A\<serial>`: the part after the last `\` is the MAC as 12 hex digits.
4. `SetupDiOpenDevRegKey(..., DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ)` and the value `PortName` give `COMn`.
   Open it as `\\.\COMn` (needed for COM10 and above).

PowerShell, for a quick look:

```
Get-CimInstance Win32_PnPEntity | Where-Object { $_.PNPDeviceID -like 'USB\VID_04D8&PID_000A*' } |
    Select-Object Name, PNPDeviceID
```

### 4.3 Linux

`/dev/serial/by-id/usb-PIC_ETH_PIC_ETH_049162A1B2C3-if00` is a stable link to the right `ttyACMn`.
`udevadm info /dev/ttyACM0` shows `ID_SERIAL_SHORT=049162A1B2C3`.

## 5. Opening the port

| Setting | Value |
|---|---|
| Baud rate | any value; it is stored and returned to the host but has no effect. e.g. 921600 or 3000000. The real speed is the USB full-speed bus, 12 Mbit/s |
| Data bits, parity, stop bits | any; 8N1 is the usual choice |
| Flow control | none (the USB protocol already stops the sender when the board's 2 KB input buffer is full: no byte is lost) |
| DTR | **on**. DTR tells the board that a program has the port open (section 6). pyserial, PuTTY and Tera Term set it by default; .NET `SerialPort` does not (`DtrEnable = true`) |
| RTS | ignored |
| Break | accepted, no effect |

What the board does when DTR goes on (port opened):

1. Output not yet read by the host from an earlier session is discarded.
2. The banner line `PIC_ETH <name> FW 1.1.0 - type help` is sent, then the prompt `pic_eth> `.

When DTR goes off (port closed): a running `watch` or `stream` stops, a half-typed line and a pending y/N
question are dropped. Events stop until the next open.

Without DTR the replies to requests still come, but there is no banner, no discard of old output, no
events, and a `stream` is not stopped when the program closes the port.

The board needs no USB re-enumeration between sessions. When the board resets (reboot command,
watchdog, power), the port disappears from the host and comes back within about a second with the same
name; a program has to close and reopen it.

## 6. Framing

### 6.1 Host to board

Bytes are collected into lines. CR, LF and CR LF each end a line (CR LF counts as one end). NUL bytes
are ignored. A line holds at most 512 bytes.

| First character of the line | Line type | Board behaviour |
|---|---|---|
| `{` | JSON request | not echoed; answered with one JSON reply line |
| anything else | terminal command | echoed as typed; answered with text and the prompt |

Rules for JSON request lines:

- The same JSON object as a UDP datagram (manual section 8.2): `{"v":1,"seq":N,"cmd":"...",...}`.
  Send the `{` as the first character. A line with spaces (or edits) before the `{` is treated as typed
  by a person: it is echoed and answered with the JSON reply followed by the prompt.
- Longer than 512 bytes: the board reads up to the line end and answers
  `{"v":1,"seq":0,"ok":false,"err":"too_long","msg":"request longer than 512 bytes"}`.
- `target` is optional. If it is given and is not the board's MAC the answer is error `target`
  (UDP stays silent instead); if it is not a string the answer is error `bad_arg`.
- Every request gets exactly one reply, errors included (`bad_json`, `missing_arg`, ...). UDP drops some
  malformed datagrams silently; USB always answers.
- No duplicate filter: the same `seq` sent twice is executed twice (USB does not lose data, so there are
  no retransmissions to filter).
- At most one line is executed per pass of the board's main loop (well under 1 ms when idle), so several
  requests in one write are answered one after the other, in order.

Terminal lines: Backspace (0x08) and Delete (0x7F) erase the last character, Ctrl-U erases the line,
Ctrl-C drops the line (`^C` and a new prompt), Tab counts as a space, ESC sequences (arrow and function
keys) are ignored. Characters beyond 512 are not echoed and the line gets `error: line too long`.

### 6.2 Board to host

Every line ends with CR LF. Line types:

| Line starts with | Content | Sent |
|---|---|---|
| `{"v":1,"seq":` | reply to a JSON request: has `cmd` and `ok` | only as answer to a request line |
| `{"v":1,"event":` | event: `hello`, `button`, `stream` | asynchronous (section 7) |
| anything else | terminal text: banner, echo, prompt, command output, `watch` lines | |

A JSON line always starts at the beginning of a line: if the prompt or a half-typed input is on the
current line, the board first sends CR LF. The prompt `pic_eth> ` has no line end; after a JSON line
the board does not send a prompt (after an event it redraws the prompt and the half-typed input, if
the prompt was showing).

A program therefore reads line by line and:

1. ignores every line that does not start with `{` (and the partial prompt line);
2. parses the JSON line; if it has `"event"` it is an event; otherwise it is the reply whose `seq` equals
   the request's `seq`.

Use a different `seq` (1 to 2147483647) for each request so a late reply cannot be taken for the next one.

### 6.3 Reply sizes

| Message | Largest size |
|---|---|
| Request line | 512 bytes plus the line end |
| Reply line | 1472 bytes plus CR LF (the UDP limit; `status` is about 1.1 KB at most) |
| `stream` event with `"full":true` | at most 2048 bytes plus CR LF (about 1.5 KB in practice) |

## 7. Events and periodic data

### 7.1 hello and button

The `hello` and `button` events of the UDP protocol (manual section 8.1) are also sent on USB, as one
JSON line each, while the port is open (DTR on): `{"v":1,"event":"button",...}` followed by the
`discover` fields. They are sent even when there is no Ethernet link.

### 7.2 stream (JSON, for programs)

Request: `{"cmd":"stream","period_ms":N}` with N = 100 to 3600000 (default 1000), or 0 to stop.
`"full":true` adds the whole `status` object to each event. Reply:
`{"v":1,"seq":S,"cmd":"stream","ok":true,"period_ms":N,"full":false}`. The first event follows at
once, then one every N ms. `stream` is a USB-only command: over UDP it returns error `not_supported`.

Event fields:

| Field | Meaning |
|---|---|
| `v`, `event` | 1, `"stream"` |
| `n` | sample counter, 0 for the first event; a gap means samples were dropped |
| `t_ms` | board time in ms (wraps after 49 days) |
| `uptime_s` | seconds since start-up |
| `power` | `poe`, `usb` or `unknown` |
| `link`, `speed`, `duplex` | Ethernet link (bool), 0/10/100, `full`/`half`/`none` |
| `ip`, `ip_mode` | current address and mode (as in `status`) |
| `temp_c`, `vdd_mv` | die temperature, AVDD (null if not available) |
| `io` | bit mask of the input levels of the 20 J3/J4 pins, bit 0 = RB0 (J3.3) ... bit 10 = RB12 (J3.13), bit 11 = RG6 (J4.3) ... bit 18 = RD3 (J4.10), bit 19 = RF3 (J4.16); 0 for analog pins |
| `analog` | bit mask (same bit order) of the pins in analog mode |
| `adc` | `{"RB0":1650,...}` millivolts of the analog pins, 4 samples averaged; null if none |
| `status` | only with `full`: the `status` reply object without `v`, `seq`, `cmd`, `ok` |
| `drops` | total output lines dropped since start-up (section 8) |

A stream stops on `period_ms` 0, when the port is closed (DTR off), on a new USB session, and when
`watch` is started on the terminal. A `stream` request while a stream runs replaces it.

### 7.3 watch (text, for people)

`watch [ms] [full]` on the terminal prints one status line every ms (default 1000, minimum 100);
`watch ... full` prints the whole `status` block each time. Any key stops it: Enter, space, `q` and
control keys are used up; any other character also begins the next line, so `watch off`, `status` or a
JSON request sent during a watch still runs complete.

## 8. Flow, buffers and timeouts

| Item | Value |
|---|---|
| Board input buffer | 2 KB; when full the board answers the host's OUT packets with NAK until there is room (no loss) |
| Board output buffer | 8 KB |
| Replies and echo | queued if they fit in the free space |
| Events, stream, watch | queued only if 1600 bytes stay free afterwards, so a reply always fits; otherwise dropped and counted (`drops` in `status.usb` and in each stream event) |
| Reply time | normally under 5 ms after the line end; `selftest` about 150 ms; `config_set` / `config_reset` about 40 ms (EEPROM) |
| Recommended timeout | 1 s per request (2 s for `selftest`) |

The board never waits for the host: a program that stops reading only loses events and stream samples,
and the board keeps working. If the host does not read at all, the 8 KB fill with replies, and further
replies are dropped too until it reads again.

Throughput: at full speed a CDC port typically moves several hundred KB/s; the board's output is limited
by its main loop and by the line sizes above (a 100 ms stream is about 5 KB/s).

## 9. Differences between USB and UDP

| Topic | UDP | USB |
|---|---|---|
| Framing | one datagram = one request | one line = one request |
| Discovery | port 30303 broadcast | not needed: the port belongs to one board; `discover` works and returns the same fields |
| `target` | foreign MAC: silent | foreign MAC: error `target` |
| Malformed requests | some are ignored silently | always answered |
| Duplicate `seq` | cached reply within 3 s | executed again |
| `stream` | `not_supported` | supported |
| Events | broadcast to port 30303 | lines while DTR is on |
| Overlong request | ignored | error `too_long` |

Apart from the cases in this table, a request gets the same reply on both transports: same fields in the
same order (checked byte for byte against firmware 1.0.1 by `Fimware/test/host`).

## 10. Status fields for USB

`status` (both transports) ends with a `usb` object:

| Field | Meaning |
|---|---|
| `enabled` | false in a firmware built with `FW_USB_ENABLE = 0`; then no other field follows |
| `vbus` | a host supplies VBUS (debounced 20 ms) |
| `attached` | the board has switched its D+ pull-up on (only while VBUS is present) |
| `configured` | the host has configured the device (driver loaded) |
| `suspended` | the host has suspended the bus |
| `dtr` | a program has the port open |
| `speed` | `none` (not configured), `full` or `high` |
| `baud` | last baud rate set by the host (no effect) |
| `rx`, `tx` | bytes received and sent on the data endpoints since start-up |
| `drops` | output lines dropped because the host did not read |

Example: `"usb":{"enabled":true,"vbus":true,"attached":true,"configured":true,"suspended":false,
"dtr":true,"speed":"full","baud":921600,"rx":20,"tx":1485,"drops":0}`.

The self-test has an informational item `usb` (bit 8): `clock ok, no VBUS (no host)`,
`clock ok, VBUS, not configured`, `clock ok, configured, port open` / `port closed`; it fails with
`soft reset time-out (USB clock?)` if the USB module did not come out of its reset at start-up.

## 11. Terminal programs

### 11.1 PuTTY

1. Session: Connection type **Serial**, Serial line `COMn` (Device Manager), Speed `921600` (any value works).
2. Connection > Serial: 8 data bits, 1 stop bit, parity None, flow control **None**.
3. Terminal: Local echo **Force off**, Local line editing **Force off** (the board echoes and edits).
4. Window: Columns **132** or more for `watch` lines (131 characters).
5. Open. Press Enter if the banner was missed: the prompt `pic_eth> ` appears.

PuTTY sends CR for Enter and DEL (0x7F) for Backspace; the board accepts both.

### 11.2 Tera Term

1. File > New connection > **Serial**, port `COMn: USB Serial Device (COMn)`.
2. Setup > Serial port: Speed `921600` (or any), 8 bit, none, 1 bit, Flow control **none**.
3. Setup > Terminal: New-line Receive **CR** (the board sends CR LF) or **AUTO**, Transmit **CR**;
   Local echo **off**; terminal size 132 x 40 for `watch`.

### 11.3 Example session

Captured from the host test (`Fimware/test/host`, simulated board values; a real board shows its own
values). The `watch` lines are 131 characters wide.

```
PIC_ETH pic-eth-a1b2c3 FW 1.1.0 - type help
pic_eth> version
PIC_ETH firmware 1.1.0 (build Dec  5 2026 12:39:16), protocol 1, board hw B
USB 04d8:000a CDC-ACM, full speed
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
pic_eth> adc AN1
  vref 3301 mV
  pin   header ch     raw    mV
  RB1   J3.4   AN1    44     35
pic_eth> watch 500
watch every 500 ms - press any key to stop
   uptime s power   link ip               temp  avdd  J3 3..13     J4 3..16   RB0  RB1  RB2  RB3  RB4  RB5  RB8  RB9 RB10 RB11 RB12
     3723.0 poe     100F 192.168.1.57     41.5  3301  aaaaaaaaaaa  100000000    6   35   65   95  125 1348 1437 1467  155  185  214
     3723.5 poe     100F 192.168.1.57     41.5  3301  aaaaaaaaaaa  100000000    6   35   65   95  125 1348 1437 1467  155  185  214
     3724.0 poe     100F 192.168.1.57     41.5  3301  aaaaaaaaaaa  100000000    6   35   65   95  125 1348 1437 1467  155  185  214
watch stopped
pic_eth> 
{"v":1,"seq":1,"cmd":"gpio_get","ok":true,"pin":"RG6","hdr":"J4.3","an":null,"mode":"out","pull":"none","od":false,"value":1}
```

The last line is the answer to `{"cmd":"gpio_get","pin":"J4.3","seq":1}` typed at the prompt (a line
that starts with `{` is not echoed). In the `watch` line, J3 and J4 show one character per pole in
pole order (`0`/`1` = input level, `a` = analog mode), followed by the millivolts of the 11 J3 analog
pins (`-` for a pin in digital mode).

## 12. Example program (Python)

```
import json, time, serial

def open_board(port):
    s = serial.Serial(port, 921600, timeout=0.1)    # DTR on by default
    time.sleep(0.2)
    s.reset_input_buffer()                           # banner and prompt
    return s

def request(s, cmd, seq, timeout=1.0, **args):
    s.write((json.dumps(dict(v=1, seq=seq, cmd=cmd, **args)) + "\n").encode())
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        line = s.readline().decode(errors="replace").strip()
        if not line.startswith("{"):
            continue                                 # prompt, echo, terminal text
        msg = json.loads(line)
        if "event" in msg:
            continue                                 # or hand it to an event handler
        if msg.get("seq") == seq:
            return msg
    raise TimeoutError(cmd)

s = open_board("COM7")
print(request(s, "status", 1)["usb"])
request(s, "stream", 2, period_ms=200)
for _ in range(5):
    line = s.readline()
    if line.startswith(b'{"v":1,"event":"stream"'):
        print(json.loads(line)["adc"])
request(s, "stream", 3, period_ms=0)
s.close()
```

Command line check without a program (Windows PowerShell):

```
$p = New-Object System.IO.Ports.SerialPort COM7,921600
$p.DtrEnable = $true; $p.NewLine = "`r`n"; $p.ReadTimeout = 1000; $p.Open()
Start-Sleep -Milliseconds 200; $null = $p.ReadExisting()
$p.WriteLine('{"cmd":"status","seq":1}'); Start-Sleep -Milliseconds 100; $p.ReadExisting(); $p.Close()
```
