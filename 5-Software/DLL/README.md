# pic_eth.dll

`pic_eth.dll` gives any Windows program access to PIC_ETH boards: C, C++, C#, Python, LabVIEW, VB and so on. It
speaks the board's UDP/JSON protocol v1: discovery on port 30303, commands on port 5000, and broadcast target mode
to reach a board by MAC. It works like `..\tools\pic_eth.py`: the same requests, the same retry rule and the same
error codes.

Version 1.0.1 (for firmware 1.0.1). Plain C with Winsock and the static C runtime: the DLL needs only
`KERNEL32.dll` and `WS2_32.dll`, which every Windows has. Nothing has to be installed.

| File | What it is |
|---|---|
| `pic_eth.dll`, `pic_eth.lib` | 64-bit DLL and its import library (for 64-bit programs) |
| `x86\pic_eth.dll`, `x86\pic_eth.lib` | 32-bit DLL and import library (for 32-bit programs) |
| `pic_eth.h` | C header: every function, constant and return code |
| `pic_eth.def` | export list (undecorated names) |
| `src\pic_eth_dll.c`, `src\pic_eth_dll.rc` | source and version resource |
| `build_dll.bat` | rebuilds both DLLs and the C example |
| `example_c.exe`, `x86\example_c.exe` | the C example, built (`examples\example_c.c`) |
| `examples\PicEth.cs` | C# wrapper class plus an example program |
| `examples\pic_eth_ctypes.py` | Python (ctypes) wrapper plus an example |
| `test_dll.py` | tests the DLL against the simulator and compares every answer with `tools\pic_eth.py` |

## Quick start

Try it without hardware, from the `5-Software` folder:

```
py tools\sim_board.py                 (window 1: the simulated board)
DLL\example_c.exe --sim               (window 2: every function once; prints OK at the end)
DLL\example_c.exe 192.168.1.50        a real board by IP
DLL\example_c.exe                     the only board on the network
```

C:

```c
#include "pic_eth.h"                       /* link with pic_eth.lib; pic_eth.dll next to the exe */

PIC_ETH_HANDLE h;
char reply[PIC_ETH_REPLY_SIZE], err[PIC_ETH_ERROR_SIZE];
double temp;
int level;

if (pic_eth_open("192.168.1.50", 0, 0, 0, 0, 0, &h) == PIC_ETH_OK) {
    if (pic_eth_status(h, reply, sizeof(reply)) == PIC_ETH_OK &&
        pic_eth_json_get_double(reply, "temp_c", &temp) == PIC_ETH_OK)
        printf("%.1f C\n", temp);
    pic_eth_gpio_mode(h, "RG6", "out", NULL, -1, 0, NULL, 0);      /* J4.3 as an output, low */
    pic_eth_gpio_set(h, "RG6", 1, NULL, 0);
    if (pic_eth_gpio_get(h, "RZ9", reply, sizeof(reply), &level) == PIC_ETH_ERR_BOARD) {
        pic_eth_last_error(h, err, sizeof(err));                    /* "bad_pin: unknown pin RZ9" */
        printf("%s\n", err);
    }
    pic_eth_close(h);
}
```

C#: add `examples\PicEth.cs` to the project and copy the DLL that matches the process (64-bit `pic_eth.dll`,
32-bit `x86\pic_eth.dll`) next to the exe:

```csharp
using (var board = PicEthDll.Board.Open("192.168.1.50"))
{
    double temp = PicEthDll.Board.JsonGetDouble(board.Status(), "temp_c");
    board.GpioMode("RG6", "out", null, -1, 0);
    board.GpioSet("RG6", 1);
}   // errors throw PicEthDll.PicEthException (Code, Message, Reply)
```

Python:

```python
import sys; sys.path.insert(0, r"...\5-Software\DLL\examples")
from pic_eth_ctypes import PicEthDll
with PicEthDll().open("192.168.1.50") as board:
    print(board.status()["temp_c"])
```

(Python programs can use `tools\pic_eth.py` directly; the ctypes file shows the DLL interface.)

## Conventions

- **Calling convention:** `__stdcall` (`WINAPI`). On x64 Windows there is only one calling convention, so this
  matters for 32-bit programs only. The names are exported undecorated: `pic_eth_open`, not `_pic_eth_open@28`.
  In C# use `CallingConvention.StdCall`, in Python `ctypes.WinDLL`, in LabVIEW "stdcall (WINAPI)".
- **Bitness:** a 64-bit program loads `pic_eth.dll`, a 32-bit program loads `x86\pic_eth.dll`. A C# "Any CPU" exe runs
  64-bit on 64-bit Windows unless "Prefer 32-bit" is set.
- **Strings:** UTF-8, zero-terminated, in both directions. `NULL` for an optional text means "not sent".
- **Out buffers:** `char *out, int out_len`, where `out_len` is the buffer size including the terminating 0.
  `out` may be `NULL` (with `out_len` 0) when the reply is not needed.

  | Buffer | Size |
  |---|---|
  | any board reply (replies are at most 1472 bytes) | `PIC_ETH_REPLY_SIZE` (2048) |
  | `pic_eth_last_error` | `PIC_ETH_ERROR_SIZE` (512) |
  | `pic_eth_discover` (about 400 bytes per board) | `PIC_ETH_DISCOVER_SIZE` (65536) |

  If the buffer is too small, the call returns `PIC_ETH_ERR_BUFFER` and `out` gets "". **The command was still
  executed**, and the reply can be fetched again with `pic_eth_last_reply`.
- **Replies** are the board's JSON object, exactly as received, e.g.
  `{"v":1,"seq":5,"cmd":"gpio_get","ok":true,"pin":"RG6","hdr":"J4.3",...}`. The fields are listed in
  `..\Docs\PIC_ETH_Firmware_Manual.pdf`, section 8. `pic_eth_json_get*` read single values without a JSON library.
- **Threads:** every function may be called from any thread. Calls on one handle are serialized: one request is
  on the wire at a time, with its own seq, and the answers never mix. Different handles work in parallel.
  `pic_eth_close` waits for a call still running on another thread; after that, the handle gives
  `PIC_ETH_ERR_HANDLE` and never crashes.
- **Retries:** a command that gets no answer is sent again, up to `retries` tries in all, each waiting `timeout_ms`.
  Every try carries the **same seq**, so a board that did execute it answers from its cache and never executes it
  twice. `i2c_xfer` is always sent once.
- **Handles:** at most 1024 open at once. Each handle has its own UDP socket on a free local port.

## Return codes

The codes 0, 1 and 2 are the exit codes of `tools\pic_eth.py`.

| Code | Name | Meaning |
|---|---|---|
| 0 | `PIC_ETH_OK` | success |
| 1 | `PIC_ETH_ERR_BOARD` | the board answered `"ok":false`; `pic_eth_last_error` gives `err: msg` (e.g. `bad_pin: unknown pin RZ9`); the reply is in `out`. `pic_eth_selftest` also returns 1 when the self-test failed (CLI: exit 1). |
| 2 | `PIC_ETH_ERR_TIMEOUT` | no answer after all tries (e.g. wrong IP or port, board off, firewall); or `pic_eth_open` without an IP found no board |
| -1 | `PIC_ETH_ERR_ARG` | bad argument: NULL where text is needed, an unknown mode, invalid JSON, a request over 512 bytes (CLI: usage error, exit 2) |
| -2 | `PIC_ETH_ERR_BUFFER` | `out` too small (see above) |
| -3 | `PIC_ETH_ERR_NETWORK` | socket error, or the host name cannot be resolved |
| -4 | `PIC_ETH_ERR_HANDLE` | handle invalid or already closed, or 1024 handles open |
| -5 | `PIC_ETH_ERR_SEVERAL` | `pic_eth_open` without an IP: several boards answered (their IP and MAC are in the error text) |
| -6 | `PIC_ETH_ERR_NOT_FOUND` | `pic_eth_json_get*`: the path is not in the text |
| -7 | `PIC_ETH_ERR_REPLY` | a value has an unexpected form or type (e.g. `pic_eth_json_get_int` on text) |

`pic_eth_last_error(h, out, len)` returns the code of the last call and its text. With a handle, that is the last
call on that handle; with `NULL`, the calling thread's last call. `pic_eth_strerror(code)` gives the name.

## Functions

All functions return an `int` code from the table above, except `pic_eth_version` and `pic_eth_strerror`.
`flags` is 0 or `PIC_ETH_SIM`: talk to `tools\sim_board.py` on this PC, like the tools' `--sim` (broadcast
127.0.0.1, discovery port 30304).

### General and discovery

| Function | Does |
|---|---|
| `const char *pic_eth_version(void)` | `"1.0.1"` |
| `const char *pic_eth_strerror(int code)` | `"PIC_ETH_ERR_TIMEOUT"` and so on |
| `pic_eth_last_error(h, out, out_len)` | code and text of the last call (see above) |
| `pic_eth_discover(bcast, disc_port, timeout_ms, flags, out, out_len, int *count)` | Broadcasts a discover request and collects answers for `timeout_ms` (0 = 1000). `out` gets a JSON array with one object per board (MAC): `board`, `hw`, `fw`, `name`, `mac`, `ip`, `link`, ... plus `_src` (the sender address). `bcast`: `NULL` = 255.255.255.255; a subnet broadcast `"192.168.1.255"`; a list `"a,b"`; or `"auto"` (255.255.255.255 plus the /24 broadcast of each local address). `disc_port` 0 = 30303. Returns OK with `count` 0 when nobody answered. |

### Open and close

| Function | Does |
|---|---|
| `pic_eth_open(ip, port, disc_port, timeout_ms, retries, flags, PIC_ETH_HANDLE *h)` | Opens a board by IP address or host name. `ip` `NULL` or "" runs a 1 s discovery and uses the only board that answers, like the CLI without `-b`: none gives `PIC_ETH_ERR_TIMEOUT`, several give `PIC_ETH_ERR_SEVERAL`. `port` 0 = 5000; `disc_port` (for that discovery) 0 = 30303; `timeout_ms` per try, 0 = 500; `retries` = tries per command, 0 = 3. No packet is sent when an IP is given; the first command shows whether the board answers. |
| `pic_eth_open_mac(mac, bcast, port, timeout_ms, retries, flags, PIC_ETH_HANDLE *h)` | Opens a board by MAC (`"04:91:62:a1:b2:c3"`, `-`, `.` or no separators) in broadcast target mode. Requests go to the broadcast address with `"target"`; only that board executes them and answers with a broadcast. Use it when the IP is not reachable: other subnet, 169.254.x.y, or no address yet. `bcast` `NULL` = 255.255.255.255. |
| `pic_eth_set_timeout(h, timeout_ms, retries)` | changes them; 0 keeps the old value |
| `pic_eth_close(h)` | closes the handle and its socket |

### Commands

Each sends one command and copies the reply to `out`.

| Function | Command and arguments |
|---|---|
| `pic_eth_request(h, json_request, out, out_len)` | Any request as one JSON object, e.g. `{"cmd":"gpio_get","pin":"RB0"}`. `"v":1` is added if absent, `"seq"` if absent (an explicit `seq` is kept), and `"target"` in MAC mode. Returns 1 if the reply has `"ok":false`. |
| `pic_eth_last_reply(h, out, out_len, int *needed)` | The last reply on the handle again (also after codes 1 and -2). `needed` = its size + 1, or 0 if none. |
| `pic_eth_status(h, out, out_len)` | `status`: name, IP, link, power input, rails, temperature, uptime, reset cause, self-test summary, counters |
| `pic_eth_selftest(h, out, out_len, int *passed)` | `selftest`: `passed` = 1 if every fault test passed. Returns 1 when it failed (the reply lists each test). |
| `pic_eth_gpio_get(h, pin, out, out_len, int *value)` | `gpio_get`: `pin` `NULL` = all 20 pins (`"pins"`), else one pin by name (`"RG6"`) or terminal (`"J4.3"`); `value` = its level 0/1, or -1 for an analog pin / all pins |
| `pic_eth_gpio_mode(h, pin, mode, pull, od, value, out, out_len)` | `gpio_mode`: `mode` `"in"`, `"out"`, `"analog"`; `pull` `NULL` (not sent), `"none"`, `"up"`, `"down"`; `od` (open drain) and `value` (output level) -1 = not sent, 0 or 1 |
| `pic_eth_gpio_set(h, pin, value, out, out_len)` | `gpio_set`: drives an output, `value` 0 or 1 (a pin not in `"out"` gives code 1, err `pin_mode`) |
| `pic_eth_adc_read(h, pin, samples, out, out_len, int *mv)` | `adc_read`: `pin` `NULL` = every analog pin; `samples` 0 = board default (4), else 1 to 64 averaged; `mv` = millivolts of the first entry |
| `pic_eth_led(h, led, mode, out, out_len)` | `led`: `led` 1 (green D8) or 2 (yellow D9); `mode` `"auto"`, `"on"`, `"off"`, `"blink"` |
| `pic_eth_identify(h, seconds, out, out_len)` | `identify`: both LEDs blink; `seconds` 0 = board default (10) |
| `pic_eth_reboot(h, delay_ms, out, out_len)` | `reboot`: the board answers, then restarts; `delay_ms` -1 = board default (250) |
| `pic_eth_config_get(h, out, out_len)` | `config_get`: the stored network settings |
| `pic_eth_config_set(h, ip_mode, ip, mask, gw, name, apply, out, out_len)` | `config_set`: `NULL` texts are not sent (kept); `ip_mode` `"dhcp"` or `"static"`; `apply` -1 = not sent, 0 = at the next reboot, 1 = at once (the board may move to a new IP) |
| `pic_eth_config_reset(h, out, out_len)` | `config_reset`: erases the stored settings |
| `pic_eth_i2c_scan(h, out, out_len)` | `i2c_scan`: `"found"` = addresses 0x08 to 0x77 that answered |
| `pic_eth_i2c_xfer(h, addr, write_hex, read_len, out, out_len)` | `i2c_xfer`: write `write_hex` (`NULL` = none; `"00"`, `"0a 1b"`, `"0x0a,0x1b"`), then read `read_len` bytes (-1 = none, up to 32). **Sent once, never retried.** To 0x50..0x57 (the board's EEPROM) only a 1-byte address write is allowed. |

### JSON helpers

`path`: keys separated by `.`, array items as `[n]`. Examples: `"temp_c"`, `"selftest.pass"`, `"pins[3].mode"`,
`"adc[0].mv"`, `"[0].ip"` (discover list).

| Function | Gives |
|---|---|
| `pic_eth_json_get(json, path, out, out_len)` | text: strings without quotes (unescaped UTF-8), numbers as written, `true` / `false` / `null`, objects and arrays as JSON |
| `pic_eth_json_get_int(json, path, int *value)` | integers; `true` = 1, `false` = 0 |
| `pic_eth_json_get_double(json, path, double *value)` | numbers; `true` = 1, `false` = 0 |

## Tests

```
py -B DLL\test_dll.py                 (from 5-Software, about 20 s, no hardware needed)
```

The test starts three simulators on spare ports (5410, 5420, 5430) and runs each command through the DLL and
through `tools\pic_eth.py --json`; the answers must be the same. It covers:

- discover; open by IP, by MAC, and without an IP (one board, several boards, none);
- status, selftest, config, gpio get / mode / set, adc, led, identify, I2C scan and transfer, raw requests;
- each return code: board error, timeout on a wrong port, usage errors, buffer too small, closed handles;
- the retry rule: with `--drop-first`, the retry reuses the seq and the simulator executes the command once,
  while `i2c_xfer` is not retried;
- 300 requests from 12 threads, and a handle closed while another thread uses it;
- the JSON helpers, including invalid JSON.

64-bit Python tests `pic_eth.dll`. The 32-bit DLL is tested by `x86\example_c.exe --sim` and the C# example
built for x86.

C# example: `%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe /platform:x64 /define:PIC_ETH_EXAMPLE
examples\PicEth.cs` (or `/platform:x86` with the 32-bit DLL), copy the DLL next to `PicEth.exe`, and run
`PicEth.exe --sim`.

## Rebuild

`build_dll.bat` (double-click it, or run it from any folder) builds both DLLs, the import libraries and
`example_c.exe` with Microsoft C/C++. It needs Visual Studio 2017 or newer, or the free Build Tools for Visual
Studio, with the workload "Desktop development with C++". It finds Visual Studio with `vswhere` and uses the newest
MSVC toolset that has the x64 and x86 libraries. It compiles in `%TEMP%\pic_eth_dll_build` and copies only the
results here.

Compiler options: `/O2 /W4 /MT` (static C runtime), exports from `pic_eth.def`, linked with `ws2_32.lib`.

## Network and firewall

Discovery answers, MAC-mode answers and events arrive as UDP broadcasts. Windows Defender Firewall drops them
unless the program may receive UDP. Your program (the exe that loads the DLL) needs that permission, just as
Python does for the tools. See *Windows firewall* in `..\tools\README.md`. Commands to a known IP get unicast answers,
which usually pass without a rule.

## Transports (for developers)

Inside `src\pic_eth_dll.c`, the protocol code (seq, retries, matching) talks to a transport through a small table of
functions: send, recv, drain, from_board, describe, close and destroy. UDP is the only transport today. A USB CDC
(virtual COM port) transport can be added next to it with its own framing, without changing the protocol code or
the exported functions. The same split exists in `tools\pic_eth.py` (`Transport`) and in the GUI.
