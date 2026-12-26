# PIC_ETH GUI

A white control window for PIC_ETH boards, version 1.0.1 (for firmware 1.0.1, protocol v1). It is built on the
library in `..\tools\pic_eth.py`.

## Run the exe

`GUI\PIC_ETH_GUI.exe` is a single file. It needs no Python and no installation. Double-click it, or start it from
a command prompt in the `5-Software` folder:

```
GUI\PIC_ETH_GUI.exe                          # find the boards on the network
GUI\PIC_ETH_GUI.exe -b 192.168.1.50          # open one board directly
GUI\PIC_ETH_GUI.exe --bcast 192.168.1.255    # several network adapters: use the subnet broadcast
GUI\PIC_ETH_GUI.exe --sim                    # the simulator on this PC (see below)
```

Other options: `--port`, `--disc-port`, `--event-port`, `--timeout` (seconds per try, default 0.5), `--retries`
(tries per command, default 3) and `--version`. `-h` shows them all in a message box. On the first start, Windows may
ask whether the program may use the network. Allow it on private networks. If no board is found, see the firewall
section in `..\tools\README.md`.

The exe shows its version in Explorer (Properties > Details: product "PIC_ETH GUI", version 1.0.1). It also carries the
icon from `pic_eth.ico`. Keep it in the `GUI` folder if you want the Help menu to find the READMEs and the manual.

## Run from source

Python 3.8 or newer from python.org (tkinter is included); no extra packages. From the `5-Software` folder:

```
py GUI\pic_eth_gui.py                    # with a console window
pyw GUI\pic_eth_gui.py                   # without one
```

The options are the same as for the exe.

## The window

The **status strip** at the top is always visible. It shows a coloured dot, the board's name, address and firmware,
and the time of its last answer:

| Dot | Meaning |
|---|---|
| grey | no board selected |
| amber | connecting |
| green | answering |
| red | not answering |

On the right of the strip, a moving bar and a short text such as "Reading pins ..." show that a request is
running. The button that started it is greyed until the answer arrives. The bar at the bottom shows the result, or a
plain-language error.

| Page | What it does |
|---|---|
| **Boards** | The first page. **Find boards** (Ctrl+F) searches the network; it also runs at start. The list shows name, IP, MAC, firmware, connection and last answer, with a status dot. Double-click a board (or select it and press Connect or Enter). The last board is opened again automatically at the next start; if only one board is found and none was used before, it is opened directly. *Add a board by IP address* adds one by hand. Tick *Reach by MAC* for a board on another subnet (broadcast target mode). Below the list, **Board events** shows the hello and button events from all boards (UDP 30303). |
| **Overview** | Tiles for power input (PoE / USB-C), 3.3 V rail, temperature, network link, IP address, uptime and last reset, self-test result and network traffic. They refresh every 2 s while *Live* is ticked. Board actions: LED 1 / LED 2 (auto, on, off, blink), Identify (blinks the LEDs for the chosen seconds) and Reboot (asks first). *Show all status fields* opens the full status list. |
| **Pins** | All 20 I/O pins, J3 (analog-capable) on the left and J4 on the right. Each row has a Mode list (Input, Output, Analog), Pull (None, Up, Down) and Open drain. For an output, the raised OFF / ON field is a switch: click it to change the level. Inputs show HIGH (green) or LOW. *Live* refreshes the page every 2 s while it is open. |
| **Analog** | Every pin in analog mode with a level bar, mV and raw counts. **Read now**, or tick *Live* and pick the rate (0.5 s to 5 s). *Samples* (1 to 64) sets the averaging. |
| **I2C** | **Scan bus** (I2C5 on J3 poles 14 / 15) fills the 0x08 to 0x77 grid. Blue means a device answered; light blue is the on-board EEPROM (0x50 to 0x57). Below it, one write / read transfer. It is sent once and never repeated automatically. |
| **Settings** | DHCP or fixed address, IP, mask, gateway and board name. Every field is checked before anything is sent (same rules as the firmware). **Save** stores the settings for the next reboot. **Save + Apply...** asks first, uses them at once, and warns when the board's IP address will change; the GUI then follows the board to its new address. **Reset to defaults...** asks first. |
| **Self-test** | One button. The result is a large PASS or FAIL, and each test is a green (pass), red (fault test failed) or amber (information only) line. |

Every button and field has a tooltip.

| Key | Action |
|---|---|
| F5 | refresh the page you are on |
| Ctrl+F | find boards |
| Ctrl+Q | quit |
| Ctrl+Tab | next page |
| Enter | connect the selected board (board list) |

**Help** opens these READMEs and the firmware manual, the shortcut list and the About box (version, protocol and
file locations).

## When a board stops answering

The dot turns red and the strip says *Not answering*. The values on the pages turn grey (they are the last known
ones), and the bottom bar says what to check. The GUI keeps asking, at a slowing rate: every 2 s at first, then 4 s,
8 s and at most 10 s. When the board answers again (for example after a power cycle), it turns green by itself and
reloads pins and settings. Nothing needs to be restarted.

## Robustness

- **One window at a time.** A second start shows "PIC_ETH GUI is already running" and exits. Only one program can
  listen for board events on UDP 30303.
- **Event port.** If UDP 30303 is taken by another program, the events panel says so and retries every few seconds;
  everything else works. *File > Restart event listener* binds it again at once. Datagrams that are not board events
  (garbage, other programs) are counted and ignored.
- **One request per board at a time.** Requests to a board wait in a short queue and are never sent in parallel.
  A refresh already waiting is not queued twice. Timeouts and retries come from `--timeout` and `--retries`; a
  retry reuses the request's sequence number, so the board never executes a command twice. I2C transfers are not
  retried.
- **Bad replies.** A reply that is not valid JSON, or that has unexpected content, gives a message in the bottom bar
  and a log entry, never a crash.
- **Unexpected errors.** An internal error is written to the log with its full details and shown in the bottom bar;
  a dialog reports it (at most one every 10 s). The window keeps running.
- **Closing** stops the listener and the background threads, saves the settings and ends the process (no
  `PIC_ETH_GUI.exe` is left in Task Manager).
- **High DPI.** The window is DPI-aware and sized for 100 % to 150 % scaling.

## Files the GUI writes

Both are in `%LOCALAPPDATA%\PIC_ETH\` (for example `C:\Users\<you>\AppData\Local\PIC_ETH`).

| File | Contents |
|---|---|
| `gui.log` | Log: start and exit, connections, boards that stop or start answering, errors with details. It rotates at 1 MB and keeps 3 old files (`gui.log.1` to `.3`). *File > Open log folder* opens the folder. |
| `gui_settings.json` | Window size and position, the board list and last board, broadcast address, *Reach by MAC*, and the Live, rate, samples and identify options. `--sim` keeps its own board list. If the file is damaged, it is renamed to `gui_settings.json.bad` and defaults are used. Delete it to start fresh. |

## Try it without hardware

```
py tools\sim_board.py                    # window 1: the simulated board (Enter = button event)
GUI\PIC_ETH_GUI.exe --sim                # window 2: the GUI (127.0.0.1, discovery port 30304)
```

`py tools\sim_board.py --boards 3` simulates three boards.

## Tests

```
py -B tools\test_gui_robustness.py       # from 5-Software; about 15 s, no window is shown
```

It checks input validation, malformed replies, the request queue, the board-silent back-off, the event listener
(garbage, busy port, restart), the settings file, single instance and the transport interface. It also runs the
whole window, hidden, against `sim_board.py` on spare ports: it connects, uses every page, stops the simulator,
waits for *Not answering*, restarts it and waits for recovery.

## Rebuild the exe

With Python 3.8+ and PyInstaller (`py -m pip install --user pyinstaller`), from the `5-Software` folder:

```
py -m PyInstaller --noconfirm --clean --onefile --windowed --name PIC_ETH_GUI ^
   --icon GUI\pic_eth.ico --add-data "GUI\pic_eth.ico;." --add-data "GUI\pic_eth_icon.png;." ^
   --paths tools --hidden-import pic_eth --version-file <version_info.txt> ^
   --distpath %TEMP%\pic_eth_build\dist --workpath %TEMP%\pic_eth_build\work --specpath %TEMP%\pic_eth_build ^
   GUI\pic_eth_gui.py
copy %TEMP%\pic_eth_build\dist\PIC_ETH_GUI.exe GUI\
```

`--version-file` takes a PyInstaller VSVersionInfo file (product "PIC_ETH GUI", version 1.0.1); leave it out if you do
not need the Explorer version details. Building in `%TEMP%` keeps `build`, `dist` and `.spec` out of this folder.

## Icon

`pic_eth.ico` holds 16, 24, 32, 48, 64, 128 and 256 px images; `pic_eth_icon.png` is the 256 px preview. The exe,
the window and the taskbar button use them. The taskbar groups the windows under the ID `Adom.PIC_ETH.GUI`.

## For developers: transports

The GUI does not open sockets itself. It asks `make_board()` for a `pic_eth.Board`, and the factory picks the
transport by the board's `via` field (today only `"udp"`, shown as *Network* in the Connection column). A USB
(CDC serial) transport will be a second `pic_eth.Transport` subclass plus one entry in `BOARD_FACTORIES`. The pages
and the request queue stay as they are. See *Transport interface* in `..\tools\README.md`.
