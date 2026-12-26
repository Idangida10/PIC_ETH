# PIC_ETH host tools

`pic_eth.py` is a Python library and command-line tool for the PIC_ETH board (PIC32MZ + LAN8742A).
It speaks the board's UDP/JSON protocol v1: port 30303 for discovery and events, port 5000 for commands.
`sim_board.py` simulates a board, so you can try the tool and the GUI without hardware.

## Requirements

- Python 3.8 or newer. No extra packages (standard library only).
- Windows 10/11 or Linux. On Windows the `py` launcher is used below. On Linux use `python3`.

## Quick start

Run these from the `5-Software` folder:

```
py tools\pic_eth.py discover                  # list the boards on the network
py tools\pic_eth.py status                    # if exactly one board answers, it is used
py tools\pic_eth.py -b 192.168.1.50 status    # or name the board by IP
```

Every connection option works before or after the command:

| Option | Meaning |
|---|---|
| `-b IP`, `--board IP` | Board IP address. Without it (and without `--mac`) the tool runs a discovery. If exactly one board answers, that board is used. If several answer, they are listed and the tool exits with code 2. |
| `--mac MAC` | Broadcast target mode: requests go to the broadcast address with `"target"` set. Use it for a board whose IP is not reachable (wrong subnet, 169.254.x.y, no address yet). |
| `--port N` | Command port (default 5000). |
| `--disc-port N` | Discovery port (default 30303). |
| `--timeout S` | Seconds to wait for each try (default 0.5). |
| `--retries N` | Tries per command (default 3). Every try reuses the same `seq`, so the board never executes a command twice. `i2c xfer` is always sent once. |
| `--bcast ADDR` | Broadcast address: `255.255.255.255` (default), a subnet broadcast such as `192.168.1.255`, a list `a,b`, or `auto` (the limited broadcast plus the /24 broadcast of each local adapter). |
| `--json` | Print the raw JSON responses instead of tables. |
| `--sim` | Talk to `sim_board.py` on this PC. Same as `--bcast 127.0.0.1 --disc-port 30304`. |

Exit codes: `0` success; `1` the board answered with an error, or the self-test failed; `2` timeout, no board found, or a usage error.

## Commands

| Command | Example |
|---|---|
| Discover boards | `py tools\pic_eth.py discover` (`--wait 2` collects answers for longer) |
| Full status | `py tools\pic_eth.py status` |
| Run the self-test | `py tools\pic_eth.py selftest` |
| Read all pins / one pin | `py tools\pic_eth.py gpio get` / `py tools\pic_eth.py gpio get RB0` |
| Set a pin mode | `py tools\pic_eth.py gpio mode RB3 out --value 1` / `gpio mode RG6 in --pull up` / `gpio mode RG7 out --od` / `gpio mode RB0 analog` |
| Drive an output | `py tools\pic_eth.py gpio set RB3 0` (also `1`, `high`, `low`, `on`, `off`) |
| Read the ADC | `py tools\pic_eth.py adc` (every pin in analog mode) / `py tools\pic_eth.py adc J3.3 --samples 16` |
| User LEDs | `py tools\pic_eth.py led 1 blink` / `py tools\pic_eth.py led yellow auto` (modes: auto, on, off, blink) |
| Find the board | `py tools\pic_eth.py identify --seconds 20` |
| Reboot | `py tools\pic_eth.py reboot` (`--delay-ms 1000`) |
| Show the stored network config | `py tools\pic_eth.py config get` |
| Static address | `py tools\pic_eth.py config set --static --ip 192.168.1.60 --mask 255.255.255.0 --gw 192.168.1.1 --apply` |
| Back to DHCP, rename | `py tools\pic_eth.py config set --dhcp --name lab-board-2` (takes effect at the next reboot, or add `--apply`) |
| Erase the stored config | `py tools\pic_eth.py config reset` |
| I2C bus scan | `py tools\pic_eth.py i2c scan` (0x50..0x57 is the on-board MAC EEPROM) |
| I2C write/read | `py tools\pic_eth.py i2c xfer 0x48 --write 00 --read 2`. To 0x50..0x57 only a 1-byte address write is allowed: `i2c xfer 0x50 --write fa --read 6` reads the MAC |
| Print events | `py tools\pic_eth.py listen` (hello and button events until Ctrl-C; `--count N`, `--duration S`) |
| Any request | `py tools\pic_eth.py raw gpio_get pin=RB0` or `py tools\pic_eth.py raw "{\"cmd\":\"status\"}"` |

The `key=value` form of `raw` avoids quoting trouble in cmd and Windows PowerShell 5.
Values are read as JSON when possible (`samples=8` is a number, `od=true` is a boolean); anything else is sent as text.

## Library

```python
import sys
sys.path.insert(0, r"C:\path\to\PIC_ETH\5-Software\tools")
from pic_eth import Board, BoardError, BoardTimeout, discover, listen_events

for info in discover(timeout=1.0):                  # list of dicts, one per MAC
    print(info["name"], info["ip"], info["mac"], info["link"])

with Board("192.168.1.50", timeout=0.5, retries=3) as board:
    print(board.status()["temp_c"])
    board.gpio_mode("RB3", "out", value=1)
    board.gpio_set("RB3", 0)
    print(board.adc_read("AN0", samples=16)["adc"])
    try:
        board.gpio_get("RZ9")
    except BoardError as exc:                       # the board answered "ok": false
        print(exc.err, exc.msg)                     # bad_pin ...
    print(board.i2c_xfer(0x48, write=b"\x00", read=2)["data"])   # sent once, never retried

far = Board.via_broadcast("04:91:62:a1:b2:c3")      # board on another subnet
far.config_set(ip_mode="static", ip="192.168.1.60", mask="255.255.255.0", gw="192.168.1.1", apply=True)

listen_events(lambda evt: print(evt["event"], evt["name"]))   # blocks; pass stop=threading.Event()
```

Every command has its own method: `status`, `selftest`, `gpio_get`, `gpio_mode`, `gpio_set`, `adc_read`, `led`, `identify`, `reboot`, `config_get`, `config_set`, `config_reset`, `i2c_scan`, `i2c_xfer`, `discover_one`, and `raw(dict)` for anything else.
A timeout raises `BoardTimeout`. The formatting helpers that the CLI and the GUI share are `status_fields`, `pin_row`, `adc_row` and `format_table`.

## Transport interface

`Board` does the protocol: `seq` numbers, retries with the same `seq`, reply matching and errors. The bytes travel
through a transport object. Today there is one, `UdpTransport` (the network, port 5000). A USB CDC (virtual COM port)
transport will be added next to it once the USB framing is fixed. It needs no change in `Board`, the CLI or the GUI
pages.

A transport is a subclass of `pic_eth.Transport` with these methods:

| Method | Does |
|---|---|
| `send(data)` | send one request (the bytes of one JSON object); raise `PicEthError` on failure |
| `recv(timeout)` | wait up to `timeout` s for one message; return `(bytes, source)` or `None` |
| `drain()` | discard messages already waiting (late answers to earlier requests) |
| `from_board(source)` | `True` if a message from `source` can be this board's reply |
| `describe()` | short text for messages, e.g. `192.168.1.50:5000` or `COM5` |
| `close()` | release the link; the next `send()` opens it again |

```python
from pic_eth import Board, UdpTransport
board = Board(transport=UdpTransport("192.168.1.50", 5000))      # what Board("192.168.1.50") does
far = Board(target="04:91:62:a1:b2:c3", transport=UdpTransport("255.255.255.255", 5000, broadcast=True))
```

A serial transport would put its framing in `send()` and `recv()`, return `"COM5"` from `describe()` and `True` from
`from_board()`. The GUI picks the transport through `BOARD_FACTORIES` in `GUI\pic_eth_gui.py`, and the DLL has
the same split inside `DLL\src\pic_eth_dll.c` (see `DLL\README.md`).

## Windows firewall

Discovery replies, target-mode replies and events reach the PC as UDP broadcasts.
Windows Defender Firewall drops them unless Python may receive inbound UDP:

- The first time the tool or the GUI runs, Windows may ask whether Python may communicate on networks. Allow it on **Private networks**.
- If you dismissed that prompt, open an administrator command prompt and add a rule:
  `netsh advfirewall firewall add rule name="PIC_ETH Python UDP" dir=in action=allow protocol=UDP profile=private program="<python.exe>"`.
  `py -c "import sys; print(sys.executable)"` prints the path to use for `<python.exe>`.
- A board wired straight to the PC often appears as an "Unidentified network". Windows treats that as **Public**.
  Either allow Python on Public networks too, or change that network to Private.

Commands sent to a known IP (`-b IP`) get unicast replies, which usually pass even without the rule.

The GUI exe (`GUI\PIC_ETH_GUI.exe`) and programs that use `DLL\pic_eth.dll` are separate programs for the firewall.
Allow each one the same way: answer the prompt, or add a rule with `program="<full path of the exe>"`.

## Simulator

```
py tools\sim_board.py                         # local mode: 127.0.0.1, commands 5000, discovery 30304
py tools\pic_eth.py --sim discover
py tools\pic_eth.py -b 127.0.0.1 status
py tools\pic_eth.py --sim listen              # press Enter in the simulator window = button press
```

Local mode replies unicast, because loopback carries broadcasts poorly, and it sends events to 127.0.0.1:30303.
Useful options:

- `--boards 3`: three boards at 127.0.0.1, 127.0.0.2 and 127.0.0.3.
- `--button-every 5`: a periodic button event.
- `--fail phy_id`: forces a self-test failure.
- `--config-file sim_cfg.json`: keeps the stored config across restarts. The default is memory only.
- `--drop-first`: loses the first reply of each command, to watch the retries and the `seq` de-duplication.
- `--lan`: runs on a second PC like a real board (0.0.0.0, ports 5000/30303, broadcast replies).

The simulator implements every command, the `seq` cache (3 s per source IP:port), target mode and events.
Like the firmware, it allows only a 1-byte address-pointer write to the EEPROM at 0x50..0x57, and returns the MAC at
0xFA.
It also accepts the simulator-only command `sim_button`.
Its pin map is the board's real J3/J4 pin map (same table as the firmware).

Size note: like the firmware, the simulator leaves `hdr` and `an` out of the `gpio_get` list (all 20 pins)
so the reply fits in one Ethernet frame; `gpio get <pin>` returns the full pin object.
Replies larger than 1472 bytes are logged as a warning.

## Tests

```
py -B tools\test_gui_robustness.py       # GUI and transport tests; starts sim_board.py on spare ports
```

The tests need no hardware and show no window. `GUI\README.md` lists what they cover.

## Troubleshooting

| Symptom | What to do |
|---|---|
| `discover` finds nothing | Check the firewall (above). With several network adapters (Wi-Fi + Ethernet, VPN, Hyper-V, WSL), the limited broadcast may leave on the wrong adapter. Use the subnet broadcast of the board's adapter (`--bcast 192.168.1.255`) or `--bcast auto`. |
| The board is listed but commands time out | Its IP is on another subnet (e.g. fallback 192.168.1.200 or 169.254.x.y while the PC uses 10.x). Use `--mac MAC` (broadcast target mode), then set a fitting address: `config set --static --ip ... --apply`. |
| `several boards found` | Choose one with `-b IP` or `--mac MAC`. |
| `listen` / GUI: event port in use | Another program listens on UDP 30303. Close it; events are optional, everything else works. |
| Reply arrives late after a reboot | The board needs a DHCP lease, or 20 s before it falls back to 192.168.1.200. Watch `listen` for its hello event. |
