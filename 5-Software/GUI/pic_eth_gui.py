#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
pic_eth_gui.py - PIC_ETH Control, the window for PIC_ETH boards (UDP/JSON protocol v1).

Uses the library in ../tools/pic_eth.py. Standard library only, Python 3.8+.
    py GUI\\pic_eth_gui.py               boards on the network
    py GUI\\pic_eth_gui.py --sim         tools\\sim_board.py running on this PC
    py GUI\\pic_eth_gui.py -b 192.168.1.50
    GUI\\PIC_ETH_GUI.exe [options]       the same program as a stand-alone Windows exe

Pages: Boards (find, connect, events), Overview (status tiles, LEDs, identify, reboot), Pins (mode per pin,
ON/OFF for outputs), Analog (live values), I2C (scan, write/read), Settings (network), Self-test.
A status strip at the top always shows the connection; F5 refreshes the page, Ctrl+F finds boards,
Ctrl+Q quits.

How it stays robust:
- Every board has its own worker thread and queue, so requests to one board never overlap; periodic
  refreshes are coalesced (one pending at most). Discovery runs on a separate worker.
- A board that stops answering is shown as "not answering" and polled with a back-off (2 s up to 10 s)
  until it answers again; then the window recovers by itself.
- Replies with unexpected content are reported in plain words, never raised; all input is checked
  before it is sent (the firmware's own rules).
- Unexpected exceptions are written to %LOCALAPPDATA%\\PIC_ETH\\gui.log and shown, never silent.
- One instance per Windows session (named mutex); window, options and board list are kept in
  %LOCALAPPDATA%\\PIC_ETH\\gui_settings.json (a corrupt file is set aside and defaults are used).
- Boards are reached through pic_eth transports (UDP today); see BOARD_FACTORIES for adding USB.
"""

import argparse
import io
import json
import logging
import logging.handlers
import os
import platform
import queue
import re
import socket
import subprocess
import sys
import threading
import time
import traceback

TOOLS_DIR = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
if TOOLS_DIR not in sys.path:
    sys.path.insert(0, TOOLS_DIR)
import pic_eth  # noqa: E402

import tkinter as tk  # noqa: E402
from tkinter import font as tkfont  # noqa: E402
from tkinter import messagebox, ttk  # noqa: E402

APP_NAME = "PIC_ETH GUI"
APP_VERSION = "1.0.1"                 # matches firmware 1.0.1
APP_ID = "Adom.PIC_ETH.GUI"           # Windows AppUserModelID (own taskbar icon and group)
WINDOW_TITLE = "PIC_ETH Control"
MUTEX_NAME = "Local\\PIC_ETH_GUI_single_instance"
SETTINGS_VERSION = 1

STATUS_INTERVAL = 2.0                 # s between status polls while the board answers
BACKOFF_MAX = 10.0                    # s between polls of a board that does not answer
ADC_INTERVAL = 1.0
MAX_PENDING = 20                      # queued user requests per board before new ones are refused
LOG_BYTES, LOG_FILES = 1000000, 3

# Light theme colours
BG = "#ffffff"
PANEL = "#f4f5f7"
TEXT = "#1f2937"
MUTED = "#6b7280"
BORDER = "#d0d4da"
ACCENT = "#1d4ed8"
ACCENT_DARK = "#1e3a8a"
SELECT = "#dbeafe"
PASS_BG = "#dcfce7"
FAIL_BG = "#fee2e2"
INFO_BG = "#fef3c7"
OK_FG = "#15803d"
ERR_FG = "#b91c1c"
STALE_FG = "#9ca3af"

NAME_RE = re.compile(r"^[A-Za-z0-9](?:[A-Za-z0-9-]{0,29}[A-Za-z0-9])?$")
HOST_RE = re.compile(r"^(?=.{1,253}$)[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?"
                     r"(?:\.[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?)*$")
GEOM_RE = re.compile(r"^(\d+)x(\d+)\+(-?\d+)\+(-?\d+)$")

log = logging.getLogger("pic_eth_gui")
log.addHandler(logging.NullHandler())


# --------------------------------------------------------------------------- paths

def app_dir():
    """Folder of the exe (frozen) or of this script."""
    if getattr(sys, "frozen", False):
        return os.path.dirname(os.path.abspath(sys.executable))
    return os.path.dirname(os.path.abspath(__file__))


def resource_path(name):
    """A file shipped with the program: inside the PyInstaller bundle when frozen, else next to the script."""
    for base in (getattr(sys, "_MEIPASS", None), app_dir()):
        if base and os.path.exists(os.path.join(base, name)):
            return os.path.join(base, name)
    return os.path.join(app_dir(), name)


def software_dir():
    """The 5-Software folder (parent of GUI)."""
    return os.path.normpath(os.path.join(app_dir(), ".."))


def data_dir():
    """Per-user folder for the log and settings files."""
    if sys.platform == "win32":
        base = os.environ.get("LOCALAPPDATA") or os.path.join(os.path.expanduser("~"), "AppData", "Local")
    else:
        base = os.environ.get("XDG_STATE_HOME") or os.path.join(os.path.expanduser("~"), ".local", "state")
    return os.path.join(base, "PIC_ETH")


def doc_paths():
    """(label, path) of the documents the Help menu and the About box point to."""
    sw = software_dir()
    return [("GUI README", os.path.join(sw, "GUI", "README.md")),
            ("Tools README (protocol, firewall)", os.path.join(sw, "tools", "README.md")),
            ("Firmware manual (PDF)", os.path.join(sw, "Docs", "PIC_ETH_Firmware_Manual.pdf"))]


def open_path(path):
    """Open a file or folder with the system default program. Returns an error text or None."""
    try:
        if not os.path.exists(path):
            return "not found: %s" % path
        if sys.platform == "win32":
            os.startfile(path)                                     # noqa: S606 (user-chosen local file)
        else:
            subprocess.Popen(["open" if sys.platform == "darwin" else "xdg-open", path])
        return None
    except OSError as exc:
        return "cannot open %s: %s" % (path, exc)


# --------------------------------------------------------------------------- logging and error hooks

_ui_post = [None]          # set by App: callable(kind, text) that hands a message to the Tk thread


def setup_logging(folder=None):
    """Rotating log file (1 MB x 3) in the data folder. Returns its path, or None if it cannot be written."""
    folder = folder or data_dir()
    log.setLevel(logging.INFO)
    try:
        os.makedirs(folder, exist_ok=True)
        handler = logging.handlers.RotatingFileHandler(os.path.join(folder, "gui.log"), maxBytes=LOG_BYTES,
                                                       backupCount=LOG_FILES, encoding="utf-8", delay=True)
    except OSError:
        return None
    handler.setFormatter(logging.Formatter("%(asctime)s %(levelname)-7s [%(threadName)s] %(message)s"))
    log.addHandler(handler)
    return handler.baseFilename


def install_exception_hooks():
    """Uncaught exceptions in any thread go to the log and the window, not into a silent exit."""
    def report(where, exc_type, exc, tb):
        text = "".join(traceback.format_exception(exc_type, exc, tb))
        log.error("unhandled exception in %s\n%s", where, text)
        post = _ui_post[0]
        if post is not None:
            post("crash", "%s: %s: %s" % (where, exc_type.__name__, exc))

    def sys_hook(exc_type, exc, tb):
        if issubclass(exc_type, KeyboardInterrupt):
            return sys.__excepthook__(exc_type, exc, tb)
        report("main thread", exc_type, exc, tb)

    def thread_hook(args):
        if args.exc_type is SystemExit:
            return
        report("thread %s" % (args.thread.name if args.thread else "?"), args.exc_type, args.exc_value,
               args.exc_traceback)

    sys.excepthook = sys_hook
    if hasattr(threading, "excepthook"):
        threading.excepthook = thread_hook


def show_message(title, text, error=False):
    """A message box that works before (or without) a Tk window."""
    log.info("message box: %s: %s", title, text.replace("\n", " "))
    if sys.platform == "win32":
        try:
            import ctypes
            ctypes.windll.user32.MessageBoxW(None, text, title, 0x10 if error else 0x40)   # MB_ICONERROR / INFO
            return
        except Exception:
            pass
    try:
        root = tk.Tk()
        root.withdraw()
        (messagebox.showerror if error else messagebox.showinfo)(title, text, parent=root)
        root.destroy()
    except tk.TclError:
        sys.__stderr__ and sys.__stderr__.write(text + "\n")


# --------------------------------------------------------------------------- helpers without Tk (unit tested)

class ReplyError(Exception):
    """The board's reply does not have the expected content."""


def describe_error(label, exc):
    """One-line status-bar text for an exception raised by a job."""
    if isinstance(exc, pic_eth.BoardError):
        return "%s: board error %s" % (label, exc)
    if isinstance(exc, pic_eth.BoardTimeout):
        return "%s: no answer (%s)" % (label, exc)
    if isinstance(exc, ReplyError):
        return "%s: unexpected reply (%s)" % (label, exc)
    return "%s: %s" % (label, exc)


def is_not_answering(exc):
    """True for errors that mean the board did not answer (a board error reply means it did)."""
    if isinstance(exc, pic_eth.BoardError):
        return False
    if isinstance(exc, (pic_eth.BoardTimeout, OSError)):
        return True
    return isinstance(exc, pic_eth.PicEthError) and str(exc).startswith("cannot send")


def short(value, limit=160):
    """Compact text of any reply value, cut to 'limit' characters."""
    text = value if isinstance(value, str) else json.dumps(value, default=str)
    return text if len(text) <= limit else text[:limit - 3] + "..."


def event_text(evt):
    """One log line for a board event."""
    return "%s  %-6s  %-20s  %-15s  %s" % (time.strftime("%H:%M:%S"), short(evt.get("event", "?"), 12),
                                           short(evt.get("name", "-"), 32), short(evt.get("ip", "-"), 15),
                                           short(evt.get("mac", "-"), 17))


def selftest_tag(test):
    """Row colour tag of one self-test entry: pass, fail (fault test) or info (informational test failed)."""
    if test.get("pass"):
        return "pass"
    return "info" if test.get("info") else "fail"


def pin_tag(pin):
    if pin.get("mode") == "analog":
        return "analog"
    if pin.get("mode") == "out":
        return "high" if pin.get("value") else "out"
    return ""


def ip_value(text):
    """Dotted IPv4 text -> 32-bit int, or None."""
    text = str(text).strip()
    if not pic_eth.is_ipv4(text):
        return None
    a, b, c, d = (int(p) for p in text.split("."))
    return (a << 24) | (b << 16) | (c << 8) | d


def ip_text(value):
    return ".".join(str((value >> s) & 0xFF) for s in (24, 16, 8, 0))


def mask_ok(mask):
    """Contiguous mask /1 .. /31 (the firmware refuses /0 and /32)."""
    inv = ~mask & 0xFFFFFFFF
    return mask not in (0, 0xFFFFFFFF) and (inv & (inv + 1)) == 0


def prefix_len(mask):
    return bin(mask).count("1")


def unicast_host(ip, mask):
    """Firmware rule: not 0.x / 127.x / multicast / reserved, not the network or broadcast address."""
    first = ip >> 24
    if first in (0, 127) or first >= 224:
        return False
    if mask_ok(mask):
        host = ip & ~mask & 0xFFFFFFFF
        if host in (0, ~mask & 0xFFFFFFFF):
            return False
    return True


def validate_config(mode, ip, mask, gw, name):
    """Check the Config tab fields with the firmware's rules.

    Returns (kwargs for Board.config_set, None) or (None, error text). An empty gateway means none (0.0.0.0);
    an empty name keeps the board's name.
    """
    if mode not in ("dhcp", "static"):
        return None, "Address mode must be DHCP or Static"
    kw = {"ip_mode": mode}
    if mode == "static":
        ip, mask, gw = str(ip).strip(), str(mask).strip(), str(gw).strip()
        if not ip:
            return None, "IP address: required for a static address (for example 192.168.1.60)"
        ipv = ip_value(ip)
        if ipv is None:
            return None, "IP address '%s' is not a valid IPv4 address (for example 192.168.1.60)" % ip
        if not mask:
            return None, "Mask: required for a static address (for example 255.255.255.0)"
        mv = ip_value(mask)
        if mv is None:
            return None, "Mask '%s' is not a valid IPv4 address (for example 255.255.255.0)" % mask
        if not mask_ok(mv):
            return None, "Mask %s is not a contiguous subnet mask between /1 and /31 (for example 255.255.255.0)" % mask
        if not unicast_host(ipv, mv):
            return None, ("IP address %s cannot be used: it is 0.x, 127.x, multicast/reserved, or the network or "
                          "broadcast address of %s/%d" % (ip, ip_text(ipv & mv), prefix_len(mv)))
        gv = ip_value(gw or "0.0.0.0")
        if gv is None:
            return None, "Gateway '%s' is not a valid IPv4 address (leave it empty for no gateway)" % gw
        if gv:
            if (gv & mv) != (ipv & mv) or not unicast_host(gv, mv):
                return None, ("Gateway %s is not a host in the board's subnet %s/%d (leave it empty for no gateway)"
                              % (gw, ip_text(ipv & mv), prefix_len(mv)))
            if gv == ipv:
                return None, "Gateway %s is the board's own address; enter the router's address or leave it empty" % gw
        kw.update(ip=ip_text(ipv), mask=ip_text(mv), gw=ip_text(gv))
    name = str(name).strip()
    if name:
        if len(name) > 31:
            return None, "Name is %d characters long; at most 31 are allowed" % len(name)
        if not NAME_RE.match(name):
            return None, "Name '%s': use only A-Z a-z 0-9 and '-', and do not start or end with '-'" % name
        kw["name"] = name
    return kw, None


def validate_board_address(text):
    """Board IP (or host name) typed by the user -> (address, None) or (None, error text)."""
    text = str(text).strip()
    if not text:
        return None, "Type the board's IP address first (for example 192.168.1.50)"
    if all(c.isdigit() or c == "." for c in text):
        value = ip_value(text)
        if value is None:
            return None, "'%s' is not a valid IPv4 address (four numbers 0..255, e.g. 192.168.1.50)" % text
        if value in (0, 0xFFFFFFFF) or value >> 24 >= 224:
            return None, "'%s' cannot be a board address" % text
        return ip_text(value), None
    if HOST_RE.match(text):
        return text, None
    return None, "'%s' is neither an IPv4 address nor a host name" % text


def validate_bcast(text, default=pic_eth.LIMITED_BROADCAST):
    """Broadcast field -> (cleaned value, None) or (None, error). Accepts addresses, 'a,b' lists and 'auto'."""
    text = str(text).strip()
    if not text:
        return default, None
    items = [i.strip() for i in text.split(",") if i.strip()]
    for item in items:
        if item.lower() != "auto" and ip_value(item) is None:
            return None, ("Broadcast '%s' is not valid: use an IPv4 address such as 192.168.1.255, a list a,b, "
                          "or auto" % item)
    return ",".join("auto" if i.lower() == "auto" else ip_text(ip_value(i)) for i in items), None


def check_pin_mode(pin, mode, pull, od, init):
    """GPIO tab: pin object + chosen settings -> (gpio_mode kwargs, None) or (None, error text)."""
    name = str(pin.get("pin", ""))
    if mode not in pic_eth.GPIO_MODES:
        return None, "Mode must be one of %s" % ", ".join(pic_eth.GPIO_MODES)
    if pull not in pic_eth.GPIO_PULLS:
        return None, "Pull must be one of %s" % ", ".join(pic_eth.GPIO_PULLS)
    an = pin.get("an") if "an" in pin else pic_eth.PIN_MAP.get(name.upper(), (None, None))[1]
    if mode == "analog" and not an:
        return None, "%s has no analog input; only the J3 pins RB0..RB12 can be analog" % name
    kw = {"mode": mode, "pull": None if mode == "analog" else pull, "od": None, "value": None}
    if mode == "out":
        if str(init) not in ("0", "1"):
            return None, "Initial level must be 0 or 1"
        kw["od"], kw["value"] = bool(od), int(init)
    return kw, None


def reply_dict(resp, what):
    if not isinstance(resp, dict):
        raise ReplyError("%s: the reply is not a JSON object (%s)" % (what, short(resp, 60)))
    return resp


def reply_list(resp, key, what, required=False):
    """resp[key] as a list of objects. Returns (items, number of entries dropped because they are not objects)."""
    reply_dict(resp, what)
    value = resp.get(key)
    if value is None:
        if required:
            raise ReplyError("%s: '%s' is missing in the reply" % (what, key))
        return [], 0
    if not isinstance(value, list):
        raise ReplyError("%s: '%s' is not a list (%s)" % (what, key, short(value, 60)))
    good = [v for v in value if isinstance(v, dict)]
    return good, len(value) - len(good)


def clean_pins(resp):
    """gpio_get (all pins) reply -> (pin objects with a name, dropped count)."""
    pins, bad = reply_list(resp, "pins", "GPIO", required=True)
    named = [p for p in pins if isinstance(p.get("pin"), str) and p.get("pin")]
    return named, bad + len(pins) - len(named)


def clean_pin(resp):
    """One pin object (gpio_get pin / gpio_mode / gpio_set reply)."""
    reply_dict(resp, "GPIO")
    if not isinstance(resp.get("pin"), str) or not resp.get("pin"):
        raise ReplyError("GPIO: the reply has no pin name")
    return resp


def status_rows(st):
    """status reply -> (rows, warning or None). Unexpected value types fall back to a raw key/value list."""
    reply_dict(st, "Status")
    try:
        return pic_eth.status_fields(st), None
    except Exception as exc:                                   # a value of an unexpected type
        rows = [(str(k), short(v)) for k, v in st.items() if k not in ("v", "seq", "cmd", "ok")]
        return rows, "unexpected values in the reply (%s); shown raw" % exc


def selftest_view(res):
    """selftest reply -> (tests, passed, mask text, dropped count)."""
    tests, bad = reply_list(res, "tests", "Self-test")
    try:
        mask = "mask 0x%02x" % int(res.get("mask") or 0)
    except (TypeError, ValueError):
        mask = "mask ?"
    return tests, bool(res.get("pass")), mask, bad


class Health(object):
    """Answer/no-answer state of the selected board and the poll interval that goes with it.

    Answering: poll every 'base' s. After the first missed answer the board is 'offline' and the interval
    doubles per miss up to 'limit' (2 -> 4 -> 8 -> 10 s). The first answer resets everything.
    """

    def __init__(self, base=STATUS_INTERVAL, limit=BACKOFF_MAX):
        self.base, self.limit = float(base), float(limit)
        self.failures = 0
        self.since = None

    @property
    def offline(self):
        return self.failures > 0

    def interval(self):
        if not self.failures:
            return self.base
        return min(self.limit, self.base * (2 ** self.failures))

    def failure(self, now=None):
        """Record a missed answer. Returns True when this one made the board offline."""
        self.failures += 1
        if self.since is None:
            self.since = time.time() if now is None else now
        return self.failures == 1

    def success(self, now=None):
        """Record an answer. Returns the seconds the board was silent if it was offline, else None."""
        if not self.failures:
            return None
        down = (time.time() if now is None else now) - (self.since or 0)
        self.failures, self.since = 0, None
        return max(0.0, down)


class Worker(object):
    """One background thread with its own queue: runs jobs in order, posts ("job", tag, ok, result)."""

    def __init__(self, results, name="pic_eth-worker"):
        self.jobs = queue.Queue()
        self.results = results
        self.name = name
        self._stopped = False
        self.thread = threading.Thread(target=self._run, name=name)
        self.thread.daemon = True
        self.thread.start()

    def submit(self, func, tag):
        if self._stopped:
            return False
        self.jobs.put((func, tag))
        return True

    def pending(self):
        return self.jobs.qsize()

    def clear(self):
        """Drop the jobs that have not started yet; returns their tags."""
        dropped = []
        while True:
            try:
                item = self.jobs.get_nowait()
            except queue.Empty:
                return dropped
            if item is not None:
                dropped.append(item[1])

    def stop(self):
        self._stopped = True
        self.clear()
        self.jobs.put(None)

    def join(self, timeout=None):
        self.thread.join(timeout)

    def alive(self):
        return self.thread.is_alive()

    def _run(self):
        while True:
            item = self.jobs.get()
            if item is None:
                return
            func, tag = item
            try:
                outcome = (True, func())
            except Exception as exc:          # reported in the status bar, never as a traceback
                outcome = (False, exc)
            self.results.put(("job", tag) + outcome)


class EventListener(object):
    """Receives board events (hello, button) on UDP 'port' in a thread.

    Survives a busy port (retries every retry_s), socket errors (binds again) and datagrams that are not
    board events (counted, logged, ignored). restart() closes the socket and binds again at once.
    on_event(event_dict) and on_state(state, text) are called from the listener thread.
    """

    def __init__(self, port, on_event, on_state, bind="", retry_s=5.0):
        self.port, self.bind, self.retry_s = int(port), bind, float(retry_s)
        self.on_event, self.on_state = on_event, on_state
        self.events = 0
        self.ignored = 0
        self.state = "stopped"
        self._stop = threading.Event()
        self._wake = threading.Event()
        self._thread = None
        self._last_note = 0.0
        self._noted = 0              # ignored count last shown

    def start(self):
        if self._thread is not None and self._thread.is_alive():
            return
        self._stop.clear()
        self._thread = threading.Thread(target=self._run, name="pic_eth-events")
        self._thread.daemon = True
        self._thread.start()

    def stop(self):
        self._stop.set()
        self._wake.set()

    def restart(self):
        if self._thread is None or not self._thread.is_alive():
            self.start()
        else:
            self._wake.set()

    def join(self, timeout=None):
        if self._thread is not None:
            self._thread.join(timeout)

    def alive(self):
        return self._thread is not None and self._thread.is_alive()

    def _set(self, state, text):
        if state != self.state:
            log.info("event listener: %s", text)
        self.state = state
        try:
            self.on_state(state, text)
        except Exception:
            log.exception("event listener state callback failed")

    def _open(self):
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            sock.bind((self.bind, self.port))
            sock.settimeout(0.5)
        except OSError:
            sock.close()
            raise
        return sock

    def _run(self):
        while not self._stop.is_set():
            self._wake.clear()
            try:
                sock = self._open()
            except OSError as exc:
                self._set("busy", "UDP %d is busy or blocked (%s); retrying every %d s. Another program probably "
                                  "uses it; everything else works." % (self.port, exc, self.retry_s))
                self._wake.wait(self.retry_s)
                continue
            self._set("listening", self._listening_text())
            try:
                while not self._stop.is_set() and not self._wake.is_set():
                    try:
                        data, addr = sock.recvfrom(65535)
                    except socket.timeout:
                        if self._noted != self.ignored:        # show a count the throttle held back
                            self._noted = self.ignored
                            self._set("listening", self._listening_text())
                        continue
                    except ConnectionResetError:     # Windows: ICMP report of an earlier send
                        continue
                    except OSError as exc:
                        if self._stop.is_set():
                            break
                        self._set("error", "socket error on UDP %d (%s); listening again" % (self.port, exc))
                        self._wake.wait(1.0)
                        break
                    self._datagram(data, addr)
            finally:
                sock.close()
        self._set("stopped", "event listener stopped")

    def _listening_text(self):
        text = "Listening on UDP %d" % self.port
        if self.ignored:
            text += "; %d datagram(s) ignored (not board events)" % self.ignored
        return text

    def _datagram(self, data, addr):
        try:
            msg = pic_eth.decode_message(data)
        except Exception:                          # e.g. RecursionError on absurdly nested JSON
            msg = None
        if msg is None or not isinstance(msg.get("event"), str):
            self.ignored += 1
            if self.ignored <= 5 or self.ignored % 100 == 0:
                log.info("event port: ignored a %d-byte datagram from %s:%s (not a board event; %d so far): %r",
                         len(data), addr[0], addr[1], self.ignored, data[:60])
            now = time.monotonic()
            if now - self._last_note >= 0.5:
                self._last_note = now
                self._noted = self.ignored
                self._set("listening", self._listening_text())
            return
        msg["_src"] = addr[0]
        self.events += 1
        try:
            self.on_event(msg)
        except Exception:
            log.exception("event callback failed")


# --------------------------------------------------------------------------- settings and single instance

def settings_path():
    return os.path.join(data_dir(), "gui_settings.json")


def load_settings(path):
    """Settings dict; {} if the file is missing. A corrupt file is renamed to *.bad and {} is returned."""
    try:
        with open(path, "r", encoding="utf-8") as fh:
            data = json.load(fh)
        if not isinstance(data, dict):
            raise ValueError("not a JSON object")
        return data
    except FileNotFoundError:
        return {}
    except Exception as exc:                      # bad JSON, bad encoding, unreadable ...
        log.warning("settings file %s is unusable (%s); defaults are used and the file is kept as .bad", path, exc)
        try:
            os.replace(path, path + ".bad")
        except OSError:
            pass
        return {}


def save_settings(path, data):
    """Write the settings atomically (temp file + rename). Returns True on success; errors are logged."""
    try:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        tmp = path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as fh:
            json.dump(data, fh, indent=2)
        os.replace(tmp, path)
        return True
    except (OSError, TypeError, ValueError) as exc:
        log.warning("cannot save settings to %s: %s", path, exc)
        return False


def sget(d, key, kind, default):
    """d[key] if d is a dict and the value has the expected type, else default."""
    if not isinstance(d, dict) or key not in d:
        return default
    value = d[key]
    if kind is bool:
        return value if isinstance(value, bool) else default
    if kind is int:
        return value if isinstance(value, int) and not isinstance(value, bool) else default
    return value if isinstance(value, kind) else default


def fit_geometry(geom, screen, min_size):
    """Saved 'WxH+X+Y' -> geometry to use, or None. screen = (x, y, w, h) of the virtual desktop.

    The size is kept within the screen and at least min_size; the position is kept only if at least
    120 x 80 px of the window would be on the screen (a monitor may have been removed).
    """
    m = GEOM_RE.match(str(geom or "").strip())
    if not m:
        return None
    w, h, x, y = (int(g) for g in m.groups())
    sx, sy, sw, sh = screen
    w = max(min_size[0], min(w, sw))
    h = max(min_size[1], min(h, sh))
    visible_w = min(x + w, sx + sw) - max(x, sx)
    visible_h = min(y + h, sy + sh) - max(y, sy)
    if visible_w < 120 or visible_h < 80:
        return "%dx%d" % (w, h)
    return "%dx%d+%d+%d" % (w, h, x, y)


_instance_locks = []


def acquire_single_instance(name=MUTEX_NAME):
    """True if this is the only instance (the lock is held until exit), False if another one runs."""
    if sys.platform == "win32":
        try:
            import ctypes
            from ctypes import wintypes
            k32 = ctypes.WinDLL("kernel32", use_last_error=True)
            k32.CreateMutexW.argtypes = (ctypes.c_void_p, wintypes.BOOL, wintypes.LPCWSTR)
            k32.CreateMutexW.restype = wintypes.HANDLE
            k32.CloseHandle.argtypes = (wintypes.HANDLE,)
            handle = k32.CreateMutexW(None, False, name)
            err = ctypes.get_last_error()
        except Exception as exc:
            log.warning("single-instance check not available: %s", exc)
            return True
        if not handle:
            return True
        if err == 183:                             # ERROR_ALREADY_EXISTS
            k32.CloseHandle(handle)
            return False
        _instance_locks.append(("mutex", handle, k32))
        return True
    try:
        import fcntl
        os.makedirs(data_dir(), exist_ok=True)
        fh = open(os.path.join(data_dir(), re.sub(r"[^A-Za-z0-9_.-]", "_", name) + ".lock"), "w")
        try:
            fcntl.flock(fh, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            fh.close()
            return False
        _instance_locks.append(("file", fh, None))
    except (ImportError, OSError) as exc:
        log.warning("single-instance check not available: %s", exc)
    return True


def release_single_instance():
    while _instance_locks:
        kind, obj, k32 = _instance_locks.pop()
        try:
            if kind == "mutex":
                k32.CloseHandle(obj)
            else:
                obj.close()
        except Exception:
            pass


def virtual_screen(root):
    """(x, y, w, h) of the whole desktop (all monitors) in pixels."""
    if sys.platform == "win32":
        try:
            import ctypes
            gsm = ctypes.windll.user32.GetSystemMetrics
            rect = (gsm(76), gsm(77), gsm(78), gsm(79))      # SM_X/Y/CX/CYVIRTUALSCREEN
            if rect[2] > 0 and rect[3] > 0:
                return rect
        except Exception:
            pass
    return 0, 0, root.winfo_screenwidth(), root.winfo_screenheight()


def windows_setup():
    """High-DPI awareness (sharp at 125 %) and our own AppUserModelID (own taskbar icon). Before any window."""
    if sys.platform != "win32":
        return
    import ctypes
    try:
        ctypes.windll.shcore.SetProcessDpiAwareness(1)            # system DPI aware
    except Exception:
        try:
            ctypes.windll.user32.SetProcessDPIAware()
        except Exception:
            pass
    try:
        ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID(APP_ID)
    except Exception as exc:
        log.warning("cannot set the AppUserModelID: %s", exc)


def set_window_icon(root):
    """The PIC_ETH icon for this window, its dialogs and the taskbar."""
    ico, png = resource_path("pic_eth.ico"), resource_path("pic_eth_icon.png")
    try:
        if sys.platform == "win32" and os.path.exists(ico):
            root.iconbitmap(default=ico)
        elif os.path.exists(png):
            img = tk.PhotoImage(file=png)
            root.iconphoto(True, img)
            root._pic_eth_icon = img
    except tk.TclError as exc:
        log.warning("cannot set the window icon: %s", exc)


# --------------------------------------------------------------------------- options

def parse_args(argv=None):
    p = argparse.ArgumentParser(prog="PIC_ETH_GUI", description="PIC_ETH board GUI %s" % APP_VERSION)
    p.add_argument("-b", "--board", metavar="IP", help="add this board at start (no discovery needed)")
    p.add_argument("--port", type=int, default=pic_eth.COMMAND_PORT, help="command port (default 5000)")
    p.add_argument("--disc-port", type=int, help="discovery port (default 30303)")
    p.add_argument("--event-port", type=int, default=pic_eth.DISCOVERY_PORT, help="event port (default 30303)")
    p.add_argument("--bcast", help="broadcast address(es) for Discover (default 255.255.255.255)")
    p.add_argument("--timeout", type=float, default=pic_eth.DEFAULT_TIMEOUT, help="seconds per try (default 0.5)")
    p.add_argument("--retries", type=int, default=pic_eth.DEFAULT_TRIES, help="tries per command (default 3)")
    p.add_argument("--sim", action="store_true", help="use sim_board.py on this PC (127.0.0.1, discovery port 30304)")
    p.add_argument("--version", action="version", version="%s %s" % (APP_NAME, APP_VERSION))
    args = p.parse_args(argv)
    if args.retries < 1 or not 0 < args.timeout <= 30:
        p.error("--retries must be >= 1 and --timeout between 0 and 30 s")
    for name in ("port", "event_port", "disc_port"):
        value = getattr(args, name)
        if value is not None and not 1 <= value <= 65535:
            p.error("--%s must be 1..65535" % name.replace("_", "-"))
    if args.bcast is not None:
        value, err = validate_bcast(args.bcast)
        if err:
            p.error(err)
        args.bcast = value
    if args.disc_port is None:
        args.disc_port = pic_eth.SIM_DISCOVERY_PORT if args.sim else pic_eth.DISCOVERY_PORT
    return args


def parse_args_safe(argv=None):
    """parse_args() that also works in the windowless exe (no console): help and errors go to a message box.
    Returns (options, None) or (None, exit code)."""
    windowless = sys.stdout is None or sys.stderr is None
    if not windowless:
        try:
            return parse_args(argv), None
        except SystemExit as exc:
            return None, exc.code if isinstance(exc.code, int) else 2
    buf = io.StringIO()
    sys.stdout = sys.stderr = buf
    try:
        return parse_args(argv), None
    except SystemExit as exc:
        code = exc.code if isinstance(exc.code, int) else 2
        show_message(APP_NAME, buf.getvalue().strip() or "invalid options", error=bool(code))
        return None, code
    finally:
        sys.stdout = sys.stderr = open(os.devnull, "w")       # never None again in the windowless exe


# --------------------------------------------------------------------------- plain-language texts (unit tested)

ERROR_TEXT = {
    "bad_pin": "that pin does not exist on the board",
    "pin_mode": "the pin is not in the right mode for this (set it to Output first)",
    "i2c_nack": "no I2C device answered at that address",
    "i2c_error": "the I2C bus reported an error or a time-out (check the wiring and the pull-up resistors)",
    "protected": "the on-board EEPROM (0x50..0x57) is write-protected; only a 1-byte address write is allowed",
    "eeprom": "the board could not store the settings (EEPROM write failed)",
    "busy": "the board is busy; please try again",
    "bad_arg": "the board refused a value",
    "missing_arg": "a required value was missing",
    "unknown_cmd": "the board firmware does not know this command (older firmware?)",
    "bad_json": "the board could not read the request",
    "version": "the board speaks another protocol version",
}
RESET_TEXT = {"por": "power-on", "bor": "brown-out", "mclr": "reset pin (MCLR)", "wdt": "watchdog",
              "sw": "software reboot", "cfg": "configuration error", "dmt": "deadman timer",
              "exception": "CPU exception", "other": "other"}
TEST_TEXT = {"clock": "System clock (200 MHz)", "sosc": "32.768 kHz crystal", "eeprom_mac": "MAC address EEPROM",
             "phy_id": "Ethernet PHY (LAN8742A)", "link": "Ethernet link", "adc_vref": "Analog reference (AVDD)",
             "temp": "Die temperature", "config": "Stored network settings"}
POWER_TEXT = {"poe": "PoE", "usb": "USB-C", "unknown": "Unknown"}
IP_MODE_TEXT = {"dhcp": "DHCP", "static": "static", "fallback": "fallback address", "linklocal": "link-local",
                "none": "no address"}
MODE_LABELS = (("in", "Input"), ("out", "Output"), ("analog", "Analog"))
PULL_LABELS = (("none", "None"), ("up", "Pull-up"), ("down", "Pull-down"))
ANALOG_RATES = (("0.5 s", 0.5), ("1 s", 1.0), ("2 s", 2.0), ("5 s", 5.0))
TILE_KEYS = (("power", "Power input"), ("rail", "3.3 V rail (AVDD)"), ("temp", "Temperature"),
             ("link", "Network link"), ("ip", "IP address"), ("uptime", "Uptime"), ("selftest", "Self-test"),
             ("traffic", "Network traffic"))


def friendly_error(label, exc):
    """Plain-language text for a failed request; the technical detail goes to the log file."""
    if isinstance(exc, pic_eth.BoardError):
        base = ERROR_TEXT.get(exc.err)
        if base is None:
            return "%s: the board reported '%s'%s." % (label, exc.err, (" (%s)" % exc.msg) if exc.msg else "")
        if exc.err in ("bad_arg", "missing_arg") and exc.msg:
            return "%s: %s: %s." % (label, base, exc.msg)
        return "%s: %s." % (label, base)
    if isinstance(exc, pic_eth.BoardTimeout):
        return ("%s: the board did not answer. Check that it is powered and connected and that its address is "
                "right." % label)
    if isinstance(exc, ReplyError):
        return "%s: the board sent an answer this program does not understand (details in the log file)." % label
    if isinstance(exc, OSError):
        return "%s: network problem: %s." % (label, exc.strerror or exc)
    if isinstance(exc, (pic_eth.PicEthError, ValueError)):
        return "%s: %s." % (label, str(exc).rstrip("."))
    return "%s: unexpected problem (%s); the details are in the log file." % (label, type(exc).__name__)


def fmt_age(seconds):
    if seconds is None:
        return "-"
    seconds = max(0, int(seconds))
    if seconds < 60:
        return "%d s" % seconds
    if seconds < 3600:
        return "%d min" % (seconds // 60)
    return "%d h %02d min" % (seconds // 3600, seconds % 3600 // 60)


def _num(d, key):
    value = d.get(key)
    return value if isinstance(value, (int, float)) and not isinstance(value, bool) else None


def overview_tiles(st):
    """status reply -> {key: (value, detail, state)} for the Overview tiles; state ok / warn / bad / none."""
    reply_dict(st, "Status")
    tiles = {}
    power = str(st.get("power", "unknown"))
    detail = "PWR_SRC_POE = %s" % st.get("pwr_pin") if "pwr_pin" in st else ""
    if st.get("pwr_detect") is False:
        detail = "this build cannot tell USB from PoE"
    tiles["power"] = (POWER_TEXT.get(power, power), detail, "ok" if power in ("poe", "usb") else "none")
    vdd = _num(st, "vdd_mv")
    tiles["rail"] = ("%.3f V" % (vdd / 1000.0) if vdd is not None else "n/a", "measured by the MCU",
                     "none" if vdd is None else ("ok" if 3000 <= vdd <= 3600 else "bad"))
    temp = _num(st, "temp_c")
    tiles["temp"] = ("%.1f °C" % temp if temp is not None else "n/a", "MCU die, about ±5 °C",
                     "none" if temp is None else ("ok" if temp < 85 else ("warn" if temp < 105 else "bad")))
    link, speed = bool(st.get("link")), _num(st, "speed")
    if link and speed:
        value = "%d Mbit/s" % speed
        detail = "%s duplex" % st.get("duplex", "?")
    else:
        value, detail = ("Up" if link else "Down"), ("" if link else "no cable or no switch port")
    tiles["link"] = (value, detail, "ok" if link else "bad")
    mode = str(st.get("ip_mode", ""))
    mask = ip_value(st.get("mask", "")) if isinstance(st.get("mask"), str) else None
    detail = IP_MODE_TEXT.get(mode, mode)
    if mask:
        detail = "/%d, %s" % (prefix_len(mask), detail)
    tiles["ip"] = (short(st.get("ip", "-"), 20), detail,
                   "ok" if mode in ("dhcp", "static") else ("warn" if mode in ("fallback", "linklocal") else "bad"))
    up = _num(st, "uptime_s")
    reset = str(st.get("reset", ""))
    tiles["uptime"] = (pic_eth.fmt_uptime(up) if up is not None else "-",
                       "last reset: %s" % RESET_TEXT.get(reset, reset or "-"),
                       "warn" if reset in ("wdt", "exception", "bor", "dmt", "cfg") else "ok")
    sel = st.get("selftest")
    if isinstance(sel, dict):
        fails = [TEST_TEXT.get(str(f), str(f)) for f in sel.get("fail", []) or []] if isinstance(
            sel.get("fail", []), list) else []
        tiles["selftest"] = ("PASS" if sel.get("pass") else "FAIL",
                             (("info: " if sel.get("pass") else "failed: ") + ", ".join(fails))
                             if fails else "all tests passed",
                             "ok" if sel.get("pass") else "bad")
    else:
        tiles["selftest"] = ("-", "", "none")
    c = st.get("counters")
    if isinstance(c, dict):
        tiles["traffic"] = ("rx %s / tx %s" % (c.get("rx", "-"), c.get("tx", "-")),
                            "dropped %s, errors %s, commands %s" % (c.get("rx_drop", "-"), c.get("rx_err", "-"),
                                                                   c.get("cmds", "-")),
                            "warn" if (_num(c, "rx_err") or 0) > 0 else "ok")
    else:
        tiles["traffic"] = ("-", "", "none")
    return tiles


def adc_entries(resp):
    """adc_read reply -> (entries [{pin, label, raw, mv}], vref text, dropped count)."""
    items, bad = reply_list(resp, "adc", "ADC")
    out = []
    for a in items:
        raw, mv = _num(a, "raw"), _num(a, "mv")
        name = a.get("pin")
        if raw is None or not isinstance(name, str):
            bad += 1
            continue
        pole = pic_eth.PIN_MAP.get(name.upper(), (None, None))[0]
        label = " · ".join(str(x) for x in (pole, a.get("ch")) if x)
        out.append(dict(pin=name, label=label, raw=int(max(0, min(4095, raw))), mv=mv))
    vref = _num(resp, "vref_mv")
    return out, "Vref %s mV" % (int(vref) if vref is not None else "-"), bad


def clean_adc(resp):
    """adc_read reply -> (table rows, vref text, dropped count) (used by the text table and the tests)."""
    entries, vref, bad = adc_entries(resp)
    rows = []
    for e in entries:
        n = int(round(e["raw"] / 4095.0 * 30))
        rows.append((e["pin"], e["label"], e["raw"], "-" if e["mv"] is None else e["mv"], "#" * n + "." * (30 - n)))
    return rows, vref, bad


def validate_i2c(addr, write, read):
    """I2C tab fields -> (kwargs for Board.i2c_xfer, None) or (None, error text)."""
    try:
        a = int(str(addr).strip(), 0)
    except ValueError:
        return None, "Address '%s' is not a number; use 7-bit hex such as 0x48" % str(addr).strip()
    if not 0x08 <= a <= 0x77:
        return None, "Address 0x%02x is outside the 7-bit range 0x08..0x77" % a
    data = None
    if str(write).strip():
        try:
            data = pic_eth.to_hex(str(write).strip())
        except ValueError:
            return None, "Write bytes: use hex pairs such as '00 1a' or '001a'"
        if len(data) // 2 > 32:
            return None, "Write bytes: at most 32 bytes (%d given)" % (len(data) // 2)
    count = None
    if str(read).strip():
        try:
            count = int(str(read).strip())
        except ValueError:
            return None, "Read: a whole number 0..32"
        if not 0 <= count <= 32:
            return None, "Read: a whole number 0..32"
    if data is None and not count:
        return None, "Give bytes to write, a number of bytes to read, or both"
    if 0x50 <= a <= 0x57 and data is not None and len(data) > 2:
        return None, "0x50..0x57 is the on-board EEPROM: only a 1-byte address write is allowed (it is write-protected)"
    return dict(addr=a, write=data, read=count), None


# --------------------------------------------------------------------------- transports for the board list

def _udp_board(info, opts, bcast, by_mac):
    kw = dict(port=opts.port, timeout=opts.timeout, retries=opts.retries)
    addr = info.get("_addr") or info.get("ip")
    if by_mac or not addr or addr == "0.0.0.0":
        dest = pic_eth.broadcast_addresses(bcast)[0]
        return pic_eth.Board.via_broadcast(info["mac"], bcast=dest, **kw), "by MAC via %s" % dest
    return pic_eth.Board(addr, **kw), addr


# Board list entries carry "via". Network (UDP) is the only link today; a USB (CDC serial) entry will add
# its factory here, building pic_eth.Board(transport=<serial transport>) with the same protocol on top.
BOARD_FACTORIES = {"udp": _udp_board}
VIA_TEXT = {"udp": "Network"}


def make_board(info, opts, bcast, by_mac=False):
    """(pic_eth.Board, address text) for one board-list entry."""
    via = info.get("via", "udp")
    factory = BOARD_FACTORIES.get(via)
    if factory is None:
        raise ValueError("this version cannot reach boards via '%s'" % via)
    return factory(info, opts, bcast, by_mac)


# --------------------------------------------------------------------------- small Tk helpers

class Tooltip(object):
    """A small dark hint that appears when the mouse rests on a widget."""

    def __init__(self, widget, text, wrap=360, delay=550):
        self.widget, self.text, self.wrap, self.delay = widget, text, wrap, delay
        self._after = None
        self._tip = None
        widget.bind("<Enter>", self._schedule, add="+")
        widget.bind("<Leave>", self._hide, add="+")
        widget.bind("<ButtonPress>", self._hide, add="+")
        widget.bind("<Destroy>", self._hide, add="+")

    def _schedule(self, _event=None):
        self._cancel()
        try:
            self._after = self.widget.after(self.delay, self._show)
        except tk.TclError:
            self._after = None

    def _cancel(self):
        if self._after is not None:
            try:
                self.widget.after_cancel(self._after)
            except tk.TclError:
                pass
            self._after = None

    def _show(self):
        self._after = None
        text = self.text() if callable(self.text) else self.text
        if not text or self._tip is not None:
            return
        try:
            x, y = self.widget.winfo_pointerxy()
            tip = tk.Toplevel(self.widget)
            tip.wm_overrideredirect(True)
            tk.Label(tip, text=text, justify="left", background="#1f2937", foreground="#ffffff", padx=8, pady=5,
                     wraplength=self.wrap).pack()
            tip.wm_geometry("+%d+%d" % (x + 14, y + 18))
            self._tip = tip
        except tk.TclError:
            self._tip = None

    def _hide(self, _event=None):
        self._cancel()
        if self._tip is not None:
            try:
                self._tip.destroy()
            except tk.TclError:
                pass
            self._tip = None


def dot_image(master, colour, size):
    """A filled circle (transparent outside) as a PhotoImage, for status LEDs."""
    img = tk.PhotoImage(master=master, width=size, height=size)
    c = (size - 1) / 2.0
    r2 = (size / 2.0 - 0.25) ** 2
    rows = []
    for y in range(size):
        rows.append("{" + " ".join(colour for _x in range(size)) + "}")
    img.put(" ".join(rows))
    for y in range(size):
        for x in range(size):
            if (x - c) ** 2 + (y - c) ** 2 > r2:
                master.tk.call(img.name, "transparency", "set", x, y, 1)
    return img


# --------------------------------------------------------------------------- the window

class App(object):
    LED_COLOURS = {"green": "#16a34a", "red": "#dc2626", "amber": "#f59e0b", "grey": "#c4c9d0"}
    STATE_COLOURS = {"ok": "#16a34a", "warn": "#f59e0b", "bad": "#dc2626", "none": "#d0d4da"}

    def __init__(self, root, opts, settings=None, settings_file=None, log_path=None):
        self.root, self.opts = root, opts
        self.settings = settings if isinstance(settings, dict) else {}
        self.settings_file = settings_file
        self.log_path = log_path
        self.profile = "sim" if opts.sim else "net"
        self.results = queue.Queue()
        self.net_worker = Worker(self.results, "pic_eth-net")      # discovery and Add
        self.workers = {}            # mac -> Worker of that board (requests to one board never overlap)
        self.board = None            # pic_eth.Board of the connected board
        self.selected_mac = None
        self.where = ""
        self.boards = {}             # mac -> discover dict (+ "via", "_addr")
        self.seen = {}               # mac -> time.time() of its last answer in this session
        self.pins = {}               # pin name -> pin object
        self.pin_rows = {}           # pin name -> widgets of its row on the Pins tab
        self.pin_busy = set()
        self.adc_rows = {}
        self.busy = {}               # label -> gen while a coalesced job is queued
        self.inflight = {}           # job id -> label, for the busy indicator
        self.job_seq = 0
        self.gen = 0                 # bumped on every board change; stale answers are dropped
        self.health = Health()
        self.last_reply = None
        self.next_status_at = 0.0
        self.next_adc_at = 0.0
        self.next_pins_at = 0.0
        self.closing = False
        self.last_dialog = -1e9
        self.dialog_open = False
        self.about_win = None
        self.cfg_dirty = False
        self.title_base = "No board connected"
        prof = sget(sget(self.settings, "profiles", dict, {}), self.profile, dict, {})
        self.last_selected = sget(prof, "selected", str, None)
        if opts.bcast is None:                       # not given: last session's value, else the default
            default = "127.0.0.1" if opts.sim else pic_eth.LIMITED_BROADCAST
            saved, err = validate_bcast(sget(prof, "bcast", str, ""), default)
            opts.bcast = default if err else saved
        _ui_post[0] = lambda kind, text: self.results.put((kind, text))
        root.report_callback_exception = self._tk_error
        self._setup_style()
        self.dots = dict((name, dot_image(root, colour, self.px(12))) for name, colour in self.LED_COLOURS.items())
        self._build()
        self._restore(prof)
        self._update_strip()
        root.protocol("WM_DELETE_WINDOW", self.close)
        root.after(50, self._poll)
        root.after(500, self._timer)
        self.listener = EventListener(opts.event_port, lambda evt: self.results.put(("event", evt)),
                                      lambda state, text: self.results.put(("listener", state, text)))
        self.listener.start()
        if opts.board:
            self.ip_var.set(opts.board)
            root.after(100, self.add_ip)
        else:
            root.after(200, self.discover)

    # ----------------------------------------------------------------- look
    def _setup_style(self):
        root = self.root
        self.scale = max(1.0, root.winfo_fpixels("1i") / 96.0)
        family = "Segoe UI" if sys.platform == "win32" else tkfont.nametofont("TkDefaultFont").actual("family")
        for name in ("TkDefaultFont", "TkTextFont", "TkMenuFont", "TkHeadingFont", "TkCaptionFont", "TkTooltipFont"):
            try:
                tkfont.nametofont(name).configure(family=family, size=10)
            except tk.TclError:
                pass
        self.f_small = (family, 9)
        self.f_bold = (family, 10, "bold")
        self.f_title = (family, 13, "bold")
        self.f_big = (family, 17, "bold")
        self.f_huge = (family, 24, "bold")
        self.f_mono = tkfont.nametofont("TkFixedFont")
        try:
            self.f_mono.configure(size=10)
        except tk.TclError:
            pass
        root.configure(background=BG)
        for opt, val in (("*TCombobox*Listbox.background", BG), ("*TCombobox*Listbox.foreground", TEXT),
                         ("*TCombobox*Listbox.selectBackground", SELECT),
                         ("*TCombobox*Listbox.selectForeground", TEXT)):
            root.option_add(opt, val)
        st = ttk.Style(root)
        try:
            st.theme_use("clam")      # fully colourable on every platform
        except tk.TclError:
            pass
        st.configure(".", background=BG, foreground=TEXT, fieldbackground=BG, bordercolor=BORDER,
                     lightcolor=BG, darkcolor=BORDER, troughcolor=PANEL, focuscolor=SELECT,
                     selectbackground=SELECT, selectforeground=TEXT, insertcolor=TEXT)
        st.configure("TButton", padding=(12, 5), background=PANEL)
        st.map("TButton", background=[("disabled", PANEL), ("pressed", "#dfe3e8"), ("active", "#e9ecf0")],
               foreground=[("disabled", STALE_FG)])
        st.configure("Accent.TButton", background=ACCENT, foreground="#ffffff", bordercolor=ACCENT)
        st.map("Accent.TButton", background=[("disabled", "#93a7d9"), ("pressed", ACCENT_DARK), ("active", "#2563eb")],
               foreground=[("disabled", "#eef2ff")])
        st.configure("Big.TButton", background=ACCENT, foreground="#ffffff", bordercolor=ACCENT, font=self.f_title,
                     padding=(26, 10))
        st.map("Big.TButton", background=[("disabled", "#93a7d9"), ("pressed", ACCENT_DARK), ("active", "#2563eb")],
               foreground=[("disabled", "#eef2ff")])
        st.configure("TLabelframe", background=BG, bordercolor=BORDER)
        st.configure("TLabelframe.Label", background=BG, foreground=TEXT, font=self.f_bold)
        st.configure("TNotebook", background=BG, bordercolor=BORDER, tabmargins=(0, 4, 0, 0))
        st.configure("TNotebook.Tab", background=PANEL, foreground=TEXT, padding=(16, 6), bordercolor=BORDER)
        st.map("TNotebook.Tab", background=[("selected", BG)], foreground=[("selected", ACCENT)])
        st.configure("Treeview", background=BG, fieldbackground=BG, foreground=TEXT, bordercolor=BORDER,
                     rowheight=int(tkfont.nametofont("TkDefaultFont").metrics("linespace") * 1.6))
        st.configure("Treeview.Heading", background=PANEL, foreground=TEXT, font=self.f_bold, relief="flat")
        st.map("Treeview.Heading", background=[("active", "#e9ecf0")])
        # An explicit map also fixes the Tk 8.6.9 bug that hides tag background colours.
        st.map("Treeview", background=[("selected", SELECT)], foreground=[("selected", TEXT)])
        for name in ("TCombobox", "TSpinbox"):
            st.map(name, fieldbackground=[("readonly", BG), ("disabled", PANEL)],
                   selectbackground=[("readonly", BG)], selectforeground=[("readonly", TEXT)],
                   foreground=[("disabled", STALE_FG)])
        st.map("TEntry", fieldbackground=[("disabled", PANEL)], foreground=[("disabled", MUTED)])
        for name in ("TCheckbutton", "TRadiobutton"):
            st.map(name, background=[("active", BG)], indicatorbackground=[("pressed", SELECT), ("!disabled", BG)])
        st.configure("TScrollbar", background=PANEL, arrowcolor=MUTED)
        for name, colour in (("Level", ACCENT), ("Busy", ACCENT)):
            st.configure("%s.Horizontal.TProgressbar" % name, troughcolor=PANEL, background=colour,
                         bordercolor=BORDER, lightcolor=colour, darkcolor=colour)
        st.configure("Muted.TLabel", foreground=MUTED)
        st.configure("Small.TLabel", foreground=MUTED, font=self.f_small)
        st.configure("Bold.TLabel", font=self.f_bold)
        st.configure("Warn.TLabel", foreground=ERR_FG)
        st.configure("Title.TLabel", font=self.f_title)
        st.configure("Offline.TLabel", font=self.f_title, foreground=ERR_FG)
        st.configure("Pass.TLabel", font=self.f_huge, foreground=OK_FG)
        st.configure("Fail.TLabel", font=self.f_huge, foreground=ERR_FG)
        st.configure("Idle.TLabel", font=self.f_huge, foreground=STALE_FG)
        st.configure("Value.TLabel", font=self.f_title)
        st.configure("Strip.TFrame", background=PANEL)
        st.configure("Strip.TLabel", background=PANEL)
        st.configure("StripBold.TLabel", background=PANEL, font=self.f_bold)
        st.configure("StripMuted.TLabel", background=PANEL, foreground=MUTED)
        st.configure("Status.TLabel", background=PANEL, padding=(12, 5))
        st.configure("Error.TLabel", background=PANEL, foreground=ERR_FG, padding=(12, 5))

    def px(self, n):
        return int(n * self.scale)

    def tip(self, widget, text):
        Tooltip(widget, text, wrap=self.px(380))
        return widget

    def _tree(self, parent, columns, height=10, tree_col=None):
        """A scrolled Treeview; columns = [(key, title, width), ...]; tree_col = (title, width) shows #0."""
        frame = ttk.Frame(parent)
        frame.pack(fill="both", expand=True)
        tree = ttk.Treeview(frame, columns=[c[0] for c in columns], show="tree headings" if tree_col else "headings",
                            height=height, selectmode="browse")
        if tree_col:
            tree.heading("#0", text=tree_col[0], anchor="w")
            tree.column("#0", width=self.px(tree_col[1]), minwidth=self.px(60), anchor="w", stretch=True)
        for key, title, width in columns:
            tree.heading(key, text=title, anchor="w")
            tree.column(key, width=self.px(width), minwidth=self.px(30), anchor="w", stretch=True)
        bar = ttk.Scrollbar(frame, orient="vertical", command=tree.yview)
        tree.configure(yscrollcommand=bar.set)
        tree.pack(side="left", fill="both", expand=True)
        bar.pack(side="right", fill="y")
        for tag, colour in (("pass", PASS_BG), ("fail", FAIL_BG), ("info", INFO_BG), ("high", PASS_BG)):
            tree.tag_configure(tag, background=colour)
        tree.tag_configure("analog", foreground=MUTED)
        tree.tag_configure("stale", foreground=STALE_FG, background=BG)
        return tree

    @staticmethod
    def _fill(tree, rows, tags=None, iids=None):
        """Show rows in a Treeview, updating items in place (keeps scroll position and selection)."""
        tags = tags or [""] * len(rows)
        iids = iids or ["r%d" % i for i in range(len(rows))]
        existing = list(tree.get_children())
        if existing != list(iids):
            tree.delete(*existing)
            for iid in iids:
                tree.insert("", "end", iid=iid)
        for iid, row, tag in zip(iids, rows, tags):
            tree.item(iid, values=[str(v) for v in row], tags=(tag,) if tag else ())

    @staticmethod
    def _enable(widget, on):
        try:
            if isinstance(widget, ttk.Widget):
                widget.state(["!disabled"] if on else ["disabled"])
            else:
                widget.configure(state="normal" if on else "disabled")
        except tk.TclError:
            pass

    # ----------------------------------------------------------------- layout
    def _build(self):
        root = self.root
        root.title(WINDOW_TITLE)
        root.geometry("%dx%d" % (self.px(1180), self.px(780)))
        root.minsize(self.px(960), self.px(620))
        self._build_menu()
        P = self.px(10)
        strip = ttk.Frame(root, style="Strip.TFrame", padding=(self.px(14), self.px(7)))
        strip.pack(side="top", fill="x")
        self.strip_dot = ttk.Label(strip, image=self.dots["grey"], style="Strip.TLabel")
        self.strip_dot.pack(side="left")
        self.conn_var = tk.StringVar(value="No board")
        ttk.Label(strip, textvariable=self.conn_var, style="StripBold.TLabel").pack(side="left", padx=(8, 14))
        self.board_var = tk.StringVar(value="")
        ttk.Label(strip, textvariable=self.board_var, style="Strip.TLabel").pack(side="left")
        self.reply_var = tk.StringVar(value="")
        ttk.Label(strip, textvariable=self.reply_var, style="StripMuted.TLabel").pack(side="left", padx=(16, 0))
        self.busy_var = tk.StringVar(value="")
        ttk.Label(strip, textvariable=self.busy_var, style="StripMuted.TLabel").pack(side="right")
        self.busy_bar = ttk.Progressbar(strip, mode="indeterminate", length=self.px(90),
                                        style="Busy.Horizontal.TProgressbar")
        self.busy_shown = False
        self.tip(strip, "Connection to the board: green = answering, amber = connecting, red = not answering, "
                        "grey = no board. 'last answer' is the time of the board's last reply.")
        tk.Frame(root, height=1, background=BORDER).pack(side="top", fill="x")
        self.status_var = tk.StringVar(value="Ready")
        self.status_label = ttk.Label(root, textvariable=self.status_var, style="Status.TLabel", anchor="w")
        self.status_label.pack(side="bottom", fill="x")
        tk.Frame(root, height=1, background=BORDER).pack(side="bottom", fill="x")
        self.nb = ttk.Notebook(root)
        self.nb.pack(fill="both", expand=True, padx=P, pady=(P, self.px(6)))
        self.nb.enable_traversal()
        self.tab_boards = self._build_boards_tab()
        self.tab_overview = self._build_overview_tab()
        self.tab_pins = self._build_pins_tab()
        self.tab_analog = self._build_analog_tab()
        self.tab_i2c = self._build_i2c_tab()
        self.tab_settings = self._build_settings_tab()
        self.tab_selftest = self._build_selftest_tab()
        self.nb.bind("<<NotebookTabChanged>>", self._tab_changed)
        for seq, func in (("<F5>", self.refresh_current), ("<Control-f>", self.find_boards),
                          ("<Control-F>", self.find_boards), ("<Control-q>", self.close), ("<Control-Q>", self.close)):
            root.bind_all(seq, lambda _e, f=func: (f(), "break")[1])

    def _build_menu(self):
        menubar = tk.Menu(self.root)
        filem = tk.Menu(menubar, tearoff=0)
        filem.add_command(label="Open log folder", command=self.open_log_folder)
        filem.add_command(label="Restart event listener", command=self.restart_listener)
        filem.add_separator()
        filem.add_command(label="Exit", accelerator="Ctrl+Q", command=self.close)
        menubar.add_cascade(label="File", menu=filem)
        boardm = tk.Menu(menubar, tearoff=0)
        boardm.add_command(label="Find boards", accelerator="Ctrl+F", command=self.find_boards)
        boardm.add_command(label="Refresh this page", accelerator="F5", command=self.refresh_current)
        boardm.add_separator()
        boardm.add_command(label="Identify (blink the LEDs)", command=self.identify)
        boardm.add_command(label="Reboot...", command=self.reboot)
        menubar.add_cascade(label="Board", menu=boardm)
        helpm = tk.Menu(menubar, tearoff=0)
        for label, path in doc_paths():
            helpm.add_command(label=label, command=lambda p=path: self._open(p))
        helpm.add_separator()
        helpm.add_command(label="Keyboard shortcuts", command=lambda: messagebox.showinfo(
            "Keyboard shortcuts", "F5\tRefresh the page you are on\nCtrl+F\tFind boards\nCtrl+Q\tQuit\n"
            "Ctrl+Tab\tNext page\nEnter\tConnect the selected board (board list)", parent=self.root))
        helpm.add_command(label="About %s" % APP_NAME, command=self.about)
        menubar.add_cascade(label="Help", menu=helpm)
        self.root.configure(menu=menubar)

    def _tab(self, title):
        tab = ttk.Frame(self.nb, padding=(self.px(14), self.px(12)))
        self.nb.add(tab, text=title)
        return tab

    def _card(self, parent, title):
        return ttk.Labelframe(parent, text=title, padding=(self.px(12), self.px(8)))

    # ----- Boards (first page)
    def _build_boards_tab(self):
        tab = self._tab("Boards")
        head = ttk.Frame(tab)
        head.pack(fill="x")
        self.find_btn = self.tip(ttk.Button(head, text="Find boards", style="Big.TButton", command=self.find_boards),
                                 "Search the network for PIC_ETH boards (one UDP broadcast, answers within 1 s). "
                                 "Shortcut: Ctrl+F.")
        self.find_btn.pack(side="left")
        text = ttk.Frame(head)
        text.pack(side="left", padx=(self.px(18), 0), fill="x", expand=True)
        ttk.Label(text, text="Find PIC_ETH boards on your network", style="Title.TLabel").pack(anchor="w")
        ttk.Label(text, text="Double-click a board, or select it and press Connect. The last board is opened again "
                             "automatically.", style="Muted.TLabel").pack(anchor="w")
        bc = ttk.Frame(head)
        bc.pack(side="right")
        ttk.Label(bc, text="Broadcast address").pack(anchor="w")
        self.bcast_var = tk.StringVar(value=self.opts.bcast)
        self.tip(ttk.Entry(bc, textvariable=self.bcast_var, width=20),
                 "Where the search is sent. 255.255.255.255 reaches the local network. With several network "
                 "adapters use the subnet broadcast of the board's adapter (e.g. 192.168.1.255), a list a,b, or "
                 "'auto'.").pack(anchor="w")

        card = self._card(tab, "Boards")
        card.pack(fill="both", expand=True, pady=(self.px(14), 0))
        self.board_tree = self._tree(card, (("ip", "IP address", 130), ("mac", "MAC address", 150),
                                            ("fw", "Firmware", 80), ("via", "Connection", 110),
                                            ("seen", "Last answer", 110)), height=7, tree_col=("Board", 230))
        self.board_tree.bind("<Double-1>", lambda _e: self.connect_selected())
        self.board_tree.bind("<Return>", lambda _e: self.connect_selected())
        self.board_tree.bind("<<TreeviewSelect>>", lambda _e: self._board_buttons())
        self.tip(self.board_tree, "Green dot: the board answered. Red: the connected board stopped answering. Grey: "
                                  "known from last time, not seen yet. Double-click to connect.")
        row = ttk.Frame(card)
        row.pack(fill="x", pady=(self.px(8), 0))
        self.connect_btn = self.tip(ttk.Button(row, text="Connect", style="Accent.TButton",
                                               command=self.connect_selected),
                                    "Open the selected board (or double-click it in the list).")
        self.connect_btn.pack(side="left")
        self.forget_btn = self.tip(ttk.Button(row, text="Remove from list", command=self.forget_selected),
                                   "Remove the selected board from this list. It comes back when it answers a search.")
        self.forget_btn.pack(side="left", padx=(self.px(8), 0))
        self.mac_mode = tk.BooleanVar(value=False)
        self.tip(ttk.Checkbutton(row, text="Reach by MAC (board on another subnet)", variable=self.mac_mode,
                                 command=self._reconnect),
                 "Send requests as broadcasts addressed to the board's MAC. Use it when the board has an address "
                 "your PC cannot reach (other subnet, 169.254.x.y).").pack(side="right")
        add = ttk.Frame(card)
        add.pack(fill="x", pady=(self.px(8), 0))
        ttk.Label(add, text="Add a board by IP address").pack(side="left")
        self.ip_var = tk.StringVar()
        entry = self.tip(ttk.Entry(add, textvariable=self.ip_var, width=18),
                         "The board's IP address, e.g. 192.168.1.50 (useful when the search cannot reach it).")
        entry.pack(side="left", padx=(self.px(8), self.px(6)))
        entry.bind("<Return>", lambda _e: self.add_ip())
        self.add_btn = self.tip(ttk.Button(add, text="Add", command=self.add_ip),
                                "Ask that address directly and add the board to the list.")
        self.add_btn.pack(side="left")

        ev = self._card(tab, "Board events (UDP %d)" % self.opts.event_port)
        ev.pack(fill="x", pady=(self.px(12), 0))
        side = ttk.Frame(ev)
        side.pack(side="right", fill="y", padx=(self.px(8), 0))
        self.tip(ttk.Button(side, text="Clear", command=self._clear_events), "Empty the event list.").pack(fill="x")
        self.tip(ttk.Button(side, text="Restart listener", command=self.restart_listener),
                 "Close and reopen the event port, e.g. after another program released it.").pack(fill="x",
                                                                                                pady=(4, 0))
        self.ev_state_var = tk.StringVar(value="Starting the event listener ...")
        self.ev_state = ttk.Label(ev, textvariable=self.ev_state_var, style="Small.TLabel", anchor="w")
        self.ev_state.pack(side="bottom", fill="x", pady=(4, 0))
        self.events = tk.Text(ev, height=4, wrap="none", font=self.f_mono, background=BG, foreground=TEXT,
                              relief="flat", highlightthickness=1, highlightbackground=BORDER,
                              highlightcolor=BORDER, state="disabled")
        sb = ttk.Scrollbar(ev, orient="vertical", command=self.events.yview)
        self.events.configure(yscrollcommand=sb.set)
        sb.pack(side="right", fill="y")
        self.events.pack(fill="both", expand=True)
        self.tip(self.events, "Boards announce themselves here: 'hello' when they get an address, 'button' when SW2 "
                              "is pressed briefly.")
        self._board_buttons()
        return tab

    # ----- Overview
    def _build_overview_tab(self):
        tab = self._tab("Overview")
        top = ttk.Frame(tab)
        top.pack(fill="x", pady=(0, self.px(10)))
        self.title_var = tk.StringVar(value=self.title_base)
        self.title_label = ttk.Label(top, textvariable=self.title_var, style="Title.TLabel")
        self.title_label.pack(side="left")
        self.auto_status = tk.BooleanVar(value=True)
        self.tip(ttk.Checkbutton(top, text="Live (every 2 s)", variable=self.auto_status),
                 "Read the status every 2 s. A board that stops answering is retried less often (up to 10 s) "
                 "until it answers again.").pack(side="right")
        self.status_btn = self.tip(ttk.Button(top, text="Refresh", command=self.refresh_status),
                                   "Read the board status now (F5).")
        self.status_btn.pack(side="right", padx=self.px(8))
        grid = ttk.Frame(tab)
        grid.pack(fill="x")
        self.tiles = {}
        tips = {"power": "Where the board takes its power from: PoE (Ethernet) or USB-C.",
                "rail": "The 3.3 V supply as the microcontroller measures it (normal 3.0 .. 3.6 V).",
                "temp": "Temperature of the microcontroller chip (uncalibrated, about +-5 C).",
                "link": "Ethernet link speed and duplex as negotiated with the switch.",
                "ip": "The board's current address, subnet size and how it got it.",
                "uptime": "Time since the board started, and why it last restarted.",
                "selftest": "Result of the last self-test (run it again on the Self-test page).",
                "traffic": "Frames received/sent since start-up, plus dropped and faulty frames."}
        for i, (key, caption) in enumerate(TILE_KEYS):
            outer = tk.Frame(grid, background=BG, highlightthickness=1, highlightbackground=BORDER)
            outer.grid(row=i // 4, column=i % 4, sticky="nsew", padx=self.px(5), pady=self.px(5))
            accent = tk.Frame(outer, width=self.px(5), background=self.STATE_COLOURS["none"])
            accent.pack(side="left", fill="y")
            body = tk.Frame(outer, background=BG)
            body.pack(side="left", fill="both", expand=True, padx=self.px(12), pady=self.px(9))
            tk.Label(body, text=caption, background=BG, foreground=MUTED, font=self.f_small, anchor="w").pack(fill="x")
            value = tk.Label(body, text="-", background=BG, foreground=TEXT, font=self.f_big, anchor="w")
            value.pack(fill="x")
            detail = tk.Label(body, text="", background=BG, foreground=MUTED, font=self.f_small, anchor="w")
            detail.pack(fill="x")
            for w in (outer, body, value, detail):
                self.tip(w, tips[key])
            self.tiles[key] = (accent, value, detail)
        for c in range(4):
            grid.columnconfigure(c, weight=1, uniform="tiles")

        act = self._card(tab, "Board actions")
        act.pack(fill="x", pady=(self.px(12), 0))
        self.led_vars = {}
        for led, col in ((1, 0), (2, 2)):
            ttk.Label(act, text="LED %d (%s)" % (led, pic_eth.LED_NAMES[led])).grid(row=0, column=col, sticky="w",
                                                                                    padx=(0 if col == 0 else self.px(24), 6))
            self.led_vars[led] = tk.StringVar(value="auto")
            cb = ttk.Combobox(act, textvariable=self.led_vars[led], values=pic_eth.LED_MODES, state="readonly", width=7)
            cb.grid(row=0, column=col + 1, sticky="w")
            cb.bind("<<ComboboxSelected>>", lambda _e, n=led: self.set_led(n))
            self.tip(cb, "auto = the firmware shows its status codes; on / off / blink (2 Hz) = set by you until the "
                         "next reboot. The board does not report this, so the list shows what was set from here.")
        ttk.Label(act, text="Identify for").grid(row=0, column=4, sticky="e", padx=(self.px(24), 6))
        self.id_secs = tk.StringVar(value="10")
        self.tip(ttk.Spinbox(act, from_=1, to=60, textvariable=self.id_secs, width=4),
                 "How long both LEDs alternate (1 .. 60 s).").grid(row=0, column=5)
        ttk.Label(act, text="s").grid(row=0, column=6, padx=(4, 8))
        self.identify_btn = self.tip(ttk.Button(act, text="Blink LEDs", command=self.identify),
                                     "Both user LEDs alternate at 4 Hz so you can find this board in the rack.")
        self.identify_btn.grid(row=0, column=7)
        self.reboot_btn = self.tip(ttk.Button(act, text="Reboot...", command=self.reboot),
                                   "Restart the board (asks first). It is unreachable for a few seconds.")
        self.reboot_btn.grid(row=0, column=8, padx=(self.px(24), 0))
        act.columnconfigure(9, weight=1)

        det = ttk.Frame(tab)
        det.pack(fill="both", expand=True, pady=(self.px(10), 0))
        self.details_shown = False
        self.details_btn = self.tip(ttk.Button(det, text="Show all status fields", command=self._toggle_details),
                                    "Show or hide the complete status reply as a table.")
        self.details_btn.pack(anchor="w")
        self.details_frame = ttk.Frame(det)
        self.status_tree = self._tree(self.details_frame, (("field", "Field", 160), ("value", "Value", 560)), height=8)
        return tab

    def _toggle_details(self):
        self.details_shown = not self.details_shown
        if self.details_shown:
            self.details_frame.pack(fill="both", expand=True, pady=(self.px(6), 0))
        else:
            self.details_frame.pack_forget()
        self.details_btn.configure(text="Hide status fields" if self.details_shown else "Show all status fields")

    # ----- Pins
    def _build_pins_tab(self):
        tab = self._tab("Pins")
        top = ttk.Frame(tab)
        top.pack(fill="x", pady=(0, self.px(10)))
        self.pins_btn = self.tip(ttk.Button(top, text="Refresh", command=self.refresh_gpio),
                                 "Read all pins now (F5).")
        self.pins_btn.pack(side="left")
        self.auto_pins = tk.BooleanVar(value=True)
        self.tip(ttk.Checkbutton(top, text="Live (every 2 s while this page is open)", variable=self.auto_pins),
                 "Keep the input levels up to date.").pack(side="left", padx=self.px(14))
        ttk.Label(top, text="Choose a mode per pin. Outputs: click OFF / ON to switch them.",
                  style="Muted.TLabel").pack(side="right")
        body = ttk.Frame(tab)
        body.pack(fill="both", expand=True)
        cards = {"J3": self._card(body, "J3 terminal block - analog-capable pins"),
                 "J4": self._card(body, "J4 terminal block - digital pins")}
        cards["J3"].grid(row=0, column=0, sticky="nsew", padx=(0, self.px(6)))
        cards["J4"].grid(row=0, column=1, sticky="nsew", padx=(self.px(6), 0))
        body.columnconfigure(0, weight=1, uniform="pins")
        body.columnconfigure(1, weight=1, uniform="pins")
        body.rowconfigure(0, weight=1)
        rows = {"J3": 1, "J4": 1}
        for card in cards.values():
            for col, title in enumerate(("Pin", "Terminal", "Mode", "Pull", "Open drain", "Level")):
                ttk.Label(card, text=title, style="Small.TLabel").grid(row=0, column=col, sticky="w",
                                                                      padx=(0, self.px(10)), pady=(0, 4))
        for name, (pole, an) in pic_eth.PIN_MAP.items():
            block = pole.split(".")[0]
            card, r = cards[block], rows[block]
            rows[block] += 1
            ttk.Label(card, text=name, style="Bold.TLabel").grid(row=r, column=0, sticky="w", padx=(0, self.px(10)))
            ttk.Label(card, text=pole + ("  " + an if an else ""), style="Muted.TLabel").grid(
                row=r, column=1, sticky="w", padx=(0, self.px(10)))
            modes = [label for key, label in MODE_LABELS if an or key != "analog"]
            mode_cb = ttk.Combobox(card, values=modes, state="readonly", width=8)
            mode_cb.state(["disabled"])
            mode_cb.grid(row=r, column=2, sticky="w", padx=(0, self.px(10)), pady=self.px(2))
            mode_cb.bind("<<ComboboxSelected>>", lambda _e, n=name: self._pin_changed(n))
            pull_cb = ttk.Combobox(card, values=[label for _k, label in PULL_LABELS], state="readonly", width=9)
            pull_cb.state(["disabled"])
            pull_cb.grid(row=r, column=3, sticky="w", padx=(0, self.px(10)))
            pull_cb.bind("<<ComboboxSelected>>", lambda _e, n=name: self._pin_changed(n))
            od_var = tk.BooleanVar(value=False)
            od_cb = ttk.Checkbutton(card, variable=od_var, command=lambda n=name: self._pin_changed(n))
            od_cb.grid(row=r, column=4)
            od_cb.state(["disabled"])
            level = tk.Label(card, text="-", width=6, background=PANEL, foreground=STALE_FG, font=self.f_bold,
                             padx=4, pady=2)
            level.grid(row=r, column=5, sticky="w")
            level.bind("<Button-1>", lambda _e, n=name: self._pin_level_click(n))
            self.tip(mode_cb, "%s: Input reads the level, Output drives it%s." % (
                name, ", Analog measures the voltage (Analog page)" if an else " (no analog input on J4)"))
            self.tip(pull_cb, "Internal resistor: pull-up to 3.3 V, pull-down to 0 V, or none (not in Analog mode).")
            self.tip(od_cb, "Open drain: the output only pulls low; high is left floating (needs an external "
                            "pull-up). Outputs only.")
            self.tip(level, "Inputs: the level read from the pin. Outputs: click to switch OFF / ON.")
            self.pin_rows[name] = dict(mode=mode_cb, pull=pull_cb, od=od_cb, od_var=od_var, level=level, an=an)
        return tab

    # ----- Analog
    def _build_analog_tab(self):
        tab = self._tab("Analog")
        top = ttk.Frame(tab)
        top.pack(fill="x", pady=(0, self.px(10)))
        self.adc_btn = self.tip(ttk.Button(top, text="Read now", style="Accent.TButton", command=self.read_adc),
                                "Read every pin in Analog mode once (F5).")
        self.adc_btn.pack(side="left")
        self.auto_adc = tk.BooleanVar(value=True)
        self.tip(ttk.Checkbutton(top, text="Live", variable=self.auto_adc),
                 "Keep reading while this page is open.").pack(side="left", padx=(self.px(14), 4))
        ttk.Label(top, text="every").pack(side="left")
        self.rate_var = tk.StringVar(value="1 s")
        self.tip(ttk.Combobox(top, textvariable=self.rate_var, values=[r[0] for r in ANALOG_RATES], state="readonly",
                              width=6), "How often the values are read in Live mode.").pack(side="left", padx=4)
        ttk.Label(top, text="Samples").pack(side="left", padx=(self.px(14), 4))
        self.samples_var = tk.StringVar(value="4")
        self.tip(ttk.Spinbox(top, from_=1, to=64, textvariable=self.samples_var, width=4),
                 "Conversions averaged per reading (1 .. 64). More = steadier.").pack(side="left")
        self.vref_var = tk.StringVar(value="Vref -")
        self.tip(ttk.Label(top, textvariable=self.vref_var, style="Muted.TLabel"),
                 "Reference used to convert counts to mV: the measured 3.3 V rail.").pack(side="right")
        card = self._card(tab, "Analog inputs (0 .. 3.3 V, 12 bit)")
        card.pack(fill="both", expand=True)
        self.adc_body = ttk.Frame(card)
        self.adc_body.pack(fill="both", expand=True)
        self.adc_empty = ttk.Frame(card)
        ttk.Label(self.adc_empty, text="No pin is in Analog mode.", style="Title.TLabel").pack(anchor="w")
        ttk.Label(self.adc_empty, text="Set one or more J3 pins to Analog on the Pins page; they appear here.",
                  style="Muted.TLabel").pack(anchor="w", pady=(2, 8))
        ttk.Button(self.adc_empty, text="Open the Pins page",
                   command=lambda: self.nb.select(self.tab_pins)).pack(anchor="w")
        self.adc_empty.pack(fill="x")
        return tab

    # ----- I2C
    def _build_i2c_tab(self):
        tab = self._tab("I2C")
        scan = self._card(tab, "Bus scan (I2C5 on J3 poles 14 / 15)")
        scan.pack(fill="x")
        row = ttk.Frame(scan)
        row.pack(fill="x")
        self.i2c_scan_btn = self.tip(ttk.Button(row, text="Scan bus", style="Accent.TButton", command=self.i2c_scan),
                                     "Probe the addresses 0x08 .. 0x77 and show which devices answer (F5).")
        self.i2c_scan_btn.pack(side="left")
        self.i2c_found_var = tk.StringVar(value="Not scanned yet.")
        ttk.Label(row, textvariable=self.i2c_found_var).pack(side="left", padx=self.px(14))
        grid = ttk.Frame(scan)
        grid.pack(anchor="w", pady=(self.px(8), 0))
        self.i2c_cells = {}
        for col in range(16):
            ttk.Label(grid, text="%x" % col, style="Small.TLabel", width=3, anchor="center").grid(row=0, column=col + 1)
        for base in range(0, 0x80, 16):
            ttk.Label(grid, text="%02x" % base, style="Small.TLabel").grid(row=base // 16 + 1, column=0, padx=(0, 6))
            for col in range(16):
                addr = base + col
                if 0x08 <= addr <= 0x77:
                    cell = tk.Label(grid, text="--", width=3, font=self.f_mono, background=BG, foreground=STALE_FG)
                    cell.grid(row=base // 16 + 1, column=col + 1, padx=1, pady=1)
                    self.i2c_cells[addr] = cell
        ttk.Label(scan, text="Blue: a device answered. Light blue 0x50 .. 0x57: the on-board MAC / settings EEPROM.",
                  style="Muted.TLabel").pack(anchor="w", pady=(self.px(6), 0))

        xfer = self._card(tab, "Write / read (sent once, never repeated automatically)")
        xfer.pack(fill="x", pady=(self.px(12), 0))
        self.i2c_addr = tk.StringVar(value="0x48")
        self.i2c_write = tk.StringVar(value="")
        self.i2c_read = tk.StringVar(value="2")
        for col, (label, var, width, hint) in enumerate((
                ("Address", self.i2c_addr, 7, "7-bit device address, e.g. 0x48 (0x08 .. 0x77)."),
                ("Write bytes (hex)", self.i2c_write, 24, "Bytes to send first, e.g. '00' or '01 a0' (up to 32). "
                                                          "Leave empty to only read."),
                ("Read bytes", self.i2c_read, 4, "How many bytes to read back after a repeated start (0 .. 32)."))):
            ttk.Label(xfer, text=label).grid(row=0, column=col * 2, sticky="w", padx=(0 if col == 0 else self.px(16), 6))
            self.tip(ttk.Entry(xfer, textvariable=var, width=width), hint).grid(row=0, column=col * 2 + 1, sticky="w")
        self.i2c_send_btn = self.tip(ttk.Button(xfer, text="Send", style="Accent.TButton", command=self.i2c_xfer),
                                     "Do the transfer once. I2C transfers are never retried automatically.")
        self.i2c_send_btn.grid(row=0, column=6, padx=(self.px(16), 0))
        self.i2c_result = tk.StringVar(value="")
        ttk.Label(xfer, textvariable=self.i2c_result, font=self.f_mono).grid(row=1, column=0, columnspan=8, sticky="w",
                                                                             pady=(self.px(8), 0))
        ttk.Label(xfer, text="The on-board EEPROM (0x50 .. 0x57) is write-protected: only a 1-byte address write "
                             "followed by a read is allowed.", style="Muted.TLabel").grid(
            row=2, column=0, columnspan=8, sticky="w", pady=(self.px(4), 0))
        return tab

    # ----- Settings
    def _build_settings_tab(self):
        tab = self._tab("Settings")
        card = self._card(tab, "Network settings (stored in the board)")
        card.pack(fill="x")
        self.cfg_mode = tk.StringVar(value="dhcp")
        ttk.Label(card, text="Address").grid(row=0, column=0, sticky="w", pady=4)
        modes = ttk.Frame(card)
        modes.grid(row=0, column=1, sticky="w")
        for text, value, hint in (("Automatic (DHCP)", "dhcp", "Get the address from the network's DHCP server "
                                                               "(falls back to 192.168.1.200 after 20 s)."),
                                  ("Fixed (static)", "static", "Always use the address entered below.")):
            self.tip(ttk.Radiobutton(modes, text=text, value=value, variable=self.cfg_mode,
                                     command=self._cfg_mode_changed), hint).pack(side="left", padx=(0, 16))
        self.cfg_vars, self.cfg_entries = {}, {}
        for row, (key, label, hint) in enumerate((("ip", "IP address", "for example 192.168.1.60"),
                                                  ("mask", "Subnet mask", "for example 255.255.255.0"),
                                                  ("gw", "Gateway", "router address; empty = none"),
                                                  ("name", "Board name", "1 .. 31 of A-Z a-z 0-9 -")), start=1):
            ttk.Label(card, text=label).grid(row=row, column=0, sticky="w", pady=4, padx=(0, 12))
            self.cfg_vars[key] = tk.StringVar()
            self.cfg_vars[key].trace_add("write", lambda *_a: setattr(self, "cfg_dirty", True))
            self.cfg_entries[key] = self.tip(ttk.Entry(card, textvariable=self.cfg_vars[key], width=24),
                                             "%s (%s)." % (label, hint))
            self.cfg_entries[key].grid(row=row, column=1, sticky="w")
            ttk.Label(card, text=hint, style="Muted.TLabel").grid(row=row, column=2, sticky="w", padx=(10, 0))
        buttons = ttk.Frame(tab)
        buttons.pack(fill="x", pady=self.px(12))
        self.cfg_load_btn = self.tip(ttk.Button(buttons, text="Load from board", command=self.load_config),
                                     "Read the stored settings again (F5); unsaved edits are replaced.")
        self.cfg_load_btn.pack(side="left")
        self.cfg_save_btn = self.tip(ttk.Button(buttons, text="Save", command=lambda: self.save_config(False)),
                                     "Store the settings; they take effect at the next reboot.")
        self.cfg_save_btn.pack(side="left", padx=(12, 4))
        self.cfg_apply_btn = self.tip(ttk.Button(buttons, text="Save + Apply...", style="Accent.TButton",
                                                 command=lambda: self.save_config(True)),
                                      "Store the settings and use them now (asks first; the board may move to a new "
                                      "address).")
        self.cfg_apply_btn.pack(side="left", padx=4)
        self.cfg_reset_btn = self.tip(ttk.Button(buttons, text="Reset to defaults...", command=self.reset_config),
                                      "Erase the stored settings (asks first): DHCP and the default name from the "
                                      "next reboot.")
        self.cfg_reset_btn.pack(side="left", padx=(12, 0))
        self.cfg_info = tk.StringVar(value="")
        ttk.Label(tab, textvariable=self.cfg_info, font=self.f_bold).pack(anchor="w")
        ttk.Label(tab, text="Save stores the settings in the board's EEPROM; they take effect at the next reboot.\n"
                            "Save + Apply uses them right away; the board list is refreshed afterwards.\n"
                            "Lost the board after a change? Hold SW2 for 5 s: it returns to DHCP and its default name.",
                  style="Muted.TLabel", justify="left").pack(anchor="w", pady=(8, 0))
        self._cfg_mode_changed()
        return tab

    # ----- Self-test
    def _build_selftest_tab(self):
        tab = self._tab("Self-test")
        top = ttk.Frame(tab)
        top.pack(fill="x", pady=(0, self.px(12)))
        self.st_btn = self.tip(ttk.Button(top, text="Run self-test", style="Big.TButton", command=self.run_selftest),
                               "Run all board tests now (about 0.2 s). F5 runs it again.")
        self.st_btn.pack(side="left")
        self.st_result = ttk.Label(top, text="-", style="Idle.TLabel")
        self.st_result.pack(side="left", padx=self.px(22))
        self.st_mask = tk.StringVar(value="Press the button to test the board.")
        ttk.Label(top, textvariable=self.st_mask, style="Muted.TLabel").pack(side="left")
        ttk.Label(tab, text="Green: passed. Red: a fault test failed. Amber: an information test did not pass "
                            "(no Ethernet link, or no stored settings); it does not make the result FAIL.",
                  style="Muted.TLabel").pack(side="bottom", anchor="w", pady=(6, 0))
        self.st_tree = self._tree(tab, (("result", "Result", 80), ("test", "Test", 230), ("class", "Kind", 90),
                                        ("detail", "Detail", 420)))
        return tab

    # ----------------------------------------------------------------- settings
    def _restore(self, prof):
        s = self.settings
        min_size = (self.px(960), self.px(620))
        geom = fit_geometry(sget(s, "geometry", str, ""), virtual_screen(self.root), min_size)
        if geom:
            self.root.geometry(geom)
        if sget(s, "zoomed", bool, False) and sys.platform == "win32":
            try:
                self.root.state("zoomed")
            except tk.TclError:
                pass
        self.auto_status.set(sget(s, "auto_status", bool, True))
        self.auto_adc.set(sget(s, "auto_adc", bool, True))
        self.auto_pins.set(sget(s, "auto_pins", bool, True))
        rate = sget(s, "analog_rate", str, "1 s")
        self.rate_var.set(rate if rate in [r[0] for r in ANALOG_RATES] else "1 s")
        samples = sget(s, "samples", int, 4)
        self.samples_var.set(str(samples if 1 <= samples <= 64 else 4))
        secs = sget(s, "identify_s", int, 10)
        self.id_secs.set(str(secs if 1 <= secs <= 60 else 10))
        self.mac_mode.set(sget(prof, "mac_mode", bool, False))
        if sget(s, "details", bool, False):
            self._toggle_details()
        for info in sget(prof, "boards", list, [])[:50]:
            if not isinstance(info, dict):
                continue
            try:
                mac = pic_eth.normalize_mac(info.get("mac", ""))
            except ValueError:
                continue
            keep = dict((k, info[k]) for k in ("name", "ip", "_addr", "fw", "via") if isinstance(info.get(k), str))
            keep["mac"] = mac
            if keep.get("via", "udp") not in BOARD_FACTORIES:
                keep["via"] = "udp"
            self.boards[mac] = keep
            self._board_row(mac)
        if self.boards:
            self.set_status("%d board(s) from the last session (grey until they answer); searching ..."
                            % len(self.boards))

    def _collect_settings(self):
        data = dict(self.settings)
        data["version"] = SETTINGS_VERSION
        try:
            zoomed = self.root.state() == "zoomed"
        except tk.TclError:
            zoomed = False
        data["zoomed"] = zoomed
        if not zoomed:
            data["geometry"] = self.root.wm_geometry()
        data["auto_status"] = bool(self.auto_status.get())
        data["auto_adc"] = bool(self.auto_adc.get())
        data["auto_pins"] = bool(self.auto_pins.get())
        data["analog_rate"] = self.rate_var.get()
        data["details"] = bool(self.details_shown)
        for key, var, default, lo, hi in (("samples", self.samples_var, 4, 1, 64),
                                          ("identify_s", self.id_secs, 10, 1, 60)):
            try:
                value = int(str(var.get()).strip())
            except ValueError:
                value = default
            data[key] = value if lo <= value <= hi else default
        profiles = dict(sget(data, "profiles", dict, {}))
        boards = [dict((k, v) for k, v in info.items() if k in ("name", "ip", "mac", "_addr", "fw", "via")
                       and isinstance(v, str)) for info in self.boards.values()]
        profiles[self.profile] = {"bcast": self.bcast_var.get().strip(), "mac_mode": bool(self.mac_mode.get()),
                                  "boards": boards[-50:], "selected": self.selected_mac or self.last_selected}
        data["profiles"] = profiles
        return data

    def save_settings_now(self):
        if self.settings_file:
            data = self._collect_settings()
            if save_settings(self.settings_file, data):
                self.settings = data

    # ----------------------------------------------------------------- jobs and results
    def set_status(self, text, error=False):
        self.status_var.set(text)
        self.status_label.configure(style="Error.TLabel" if error else "Status.TLabel")

    def _board_worker(self):
        worker = self.workers.get(self.selected_mac)
        if worker is None:
            worker = Worker(self.results, "pic_eth-%s" % str(self.selected_mac).replace(":", "")[-6:])
            self.workers[self.selected_mac] = worker
        return worker

    def call(self, label, func, on_ok=None, need_board=True, quiet=False, once=False, widgets=(), on_done=None):
        """Run func(board) on the connected board's worker (or func() on the network worker).

        quiet: no busy indicator / no 'OK' message (background polls). once: coalesce with the same queued job.
        widgets are disabled until the answer arrives; on_done() runs after every answer (ok or not).
        Returns True if the job was queued.
        """
        if self.closing:
            return False
        if need_board and self.board is None:
            self.set_status("Connect to a board first: press Find boards (Ctrl+F) and double-click a board.",
                            error=True)
            return False
        worker = self._board_worker() if need_board else self.net_worker
        if once:
            if self.busy.get(label) == self.gen:
                return False                           # the same refresh is already queued: coalesce
            self.busy[label] = self.gen
        elif worker.pending() >= MAX_PENDING:
            self.set_status("%s: the board still has %d requests waiting; please wait a moment."
                            % (label, worker.pending()), error=True)
            return False
        self.job_seq += 1
        tag = dict(id=self.job_seq, label=label, on_ok=on_ok, quiet=quiet, once=once, gen=self.gen,
                   need_board=need_board, widgets=tuple(widgets), on_done=on_done)
        for w in tag["widgets"]:
            self._enable(w, False)
        if not quiet:
            self.inflight[tag["id"]] = label
            self._busy_update()
        board = self.board
        worker.submit((lambda: func(board)) if need_board else func, tag)
        return True

    def _busy_update(self):
        if self.inflight:
            labels = list(self.inflight.values())
            self.busy_var.set("%s ...%s" % (labels[-1], "  (+%d)" % (len(labels) - 1) if len(labels) > 1 else ""))
            if not self.busy_shown:              # (winfo_ismapped lags behind pack: use a flag)
                self.busy_shown = True
                self.busy_bar.pack(side="right", padx=(0, self.px(8)))
                self.busy_bar.start(12)
        else:
            self.busy_var.set("")
            if self.busy_shown:
                self.busy_shown = False
                self.busy_bar.stop()
                self.busy_bar.pack_forget()

    def _poll(self):
        try:
            for _ in range(200):                       # bounded: the window stays responsive under a flood
                try:
                    item = self.results.get_nowait()
                except queue.Empty:
                    break
                try:
                    self._handle(item)
                except Exception:
                    self._tk_error(*sys.exc_info())
        finally:
            if not self.closing:
                self.root.after(50, self._poll)

    def _handle(self, item):
        kind = item[0]
        if kind == "event":
            self._on_event(item[1])
            return
        if kind == "listener":
            self._listener_state(item[1], item[2])
            return
        if kind == "crash":
            self._crash_notice(item[1])
            return
        _kind, job, ok, payload = item
        if job["once"] and self.busy.get(job["label"]) == job["gen"]:
            del self.busy[job["label"]]
        if self.inflight.pop(job.get("id"), None) is not None:
            self._busy_update()
        for w in job.get("widgets", ()):
            self._enable(w, True)
        try:
            self._handle_result(job, ok, payload)
        finally:
            if job.get("on_done"):
                job["on_done"]()

    def _handle_result(self, job, ok, payload):
        if job["need_board"] and job["gen"] != self.gen:
            return                                     # answer for a board that is no longer connected
        silent = not ok and job["need_board"] and is_not_answering(payload)
        if silent:
            self._board_silent(job, payload)
        elif job["need_board"]:
            self._board_answered()                     # an error reply still means the board is there
        if job["label"] == "Status":                   # next poll counted from this answer (or miss)
            self.next_status_at = time.monotonic() + self.health.interval()
        if silent:
            return
        if not ok:
            log.warning("%s failed: %r", job["label"], payload)
            self.set_status(friendly_error(job["label"], payload), error=True)
            return
        if not job["quiet"]:
            self.set_status(job["label"] + ": done")
        if job["on_ok"]:
            try:
                job["on_ok"](payload)
            except ReplyError as exc:
                log.warning("%s: unexpected reply: %s; reply: %s", job["label"], exc, short(payload, 400))
                self.set_status(friendly_error(job["label"], exc), error=True)
            except Exception as exc:                   # unexpected data from the board
                log.warning("%s: cannot show the reply (%r): %s\n%s", job["label"], exc, short(payload, 400),
                            traceback.format_exc())
                self.set_status(friendly_error(job["label"], ReplyError(str(exc))), error=True)

    def _timer(self):
        try:
            now = time.monotonic()
            if self.board is not None and not self.closing:
                current = self.nb.select()
                if (self.auto_status.get() or self.health.offline) and now >= self.next_status_at:
                    self.next_status_at = now + self.health.interval()
                    self.refresh_status(quiet=True)
                if not self.health.offline:
                    if current == str(self.tab_analog) and self.auto_adc.get() and now >= self.next_adc_at:
                        self.next_adc_at = now + dict(ANALOG_RATES).get(self.rate_var.get(), 1.0)
                        self.read_adc(quiet=True)
                    if current == str(self.tab_pins) and self.auto_pins.get() and now >= self.next_pins_at \
                            and not self.pin_busy:
                        self.next_pins_at = now + STATUS_INTERVAL
                        self.refresh_gpio(quiet=True)
            self._update_strip()
        finally:
            if not self.closing:
                self.root.after(500, self._timer)

    # ----------------------------------------------------------------- connection state
    def _board_name(self):
        info = self.boards.get(self.selected_mac, {})
        return str(info.get("name") or self.selected_mac or "board")

    def _update_strip(self):
        if self.board is None:
            dot, state = "grey", "No board"
            text = "Press Find boards (Ctrl+F) to search the network"
            reply = ""
        else:
            if self.health.offline:
                dot, state = "red", "Not answering"
            elif self.last_reply is None:
                dot, state = "amber", "Connecting ..."
            else:
                dot, state = "green", "Connected"
            info = self.boards.get(self.selected_mac, {})
            fw = info.get("fw")
            text = "%s   %s%s" % (self._board_name(), self.where, ("   FW %s" % fw) if fw else "")
            reply = ("last answer %s (%s ago)" % (time.strftime("%H:%M:%S", time.localtime(self.last_reply)),
                                                  fmt_age(time.time() - self.last_reply))
                     if self.last_reply else "waiting for the first answer")
        self.strip_dot.configure(image=self.dots[dot])
        self.conn_var.set(state)
        self.board_var.set(text)
        self.reply_var.set(reply)

    def _board_silent(self, job, exc):
        went_offline = self.health.failure()
        if went_offline:
            log.warning("%s (%s) is not answering: %s", self._board_name(), self.selected_mac, exc)
            self._offline_look(True)
        since = time.strftime("%H:%M:%S", time.localtime(self.health.since))
        self.set_status("%s is not answering (since %s). Retrying every %d s. Check power, cable and IP address; "
                        "'Reach by MAC' on the Boards page helps for another subnet."
                        % (self._board_name(), since, self.health.interval()), error=True)
        self._update_strip()

    def _board_answered(self):
        now = time.time()
        self.last_reply = now
        if self.selected_mac:
            self.seen[self.selected_mac] = now
        down = self.health.success()
        if down is None:
            self._update_strip()
            return
        log.info("%s (%s) answers again after %.0f s", self._board_name(), self.selected_mac, down)
        self._offline_look(False)
        self.set_status("%s answers again (no answer for %.0f s)." % (self._board_name(), down))
        self.next_status_at = 0.0
        self.refresh_gpio(quiet=True)                  # it may have rebooted: reload what we show
        if not self.cfg_dirty:
            self.load_config(quiet=True)
        self._update_strip()

    def _offline_look(self, offline, board_row=True):
        self.title_label.configure(style="Offline.TLabel" if offline else "Title.TLabel")
        self.title_var.set(self.title_base + ("   - not answering" if offline else ""))
        if offline:
            for iid in self.status_tree.get_children():
                self.status_tree.item(iid, tags=("stale",))
            for accent, value, detail in self.tiles.values():
                accent.configure(background=self.STATE_COLOURS["none"])
                value.configure(foreground=STALE_FG)
        for name in self.pin_rows:
            self._pin_row_update(name)
        for row in self.adc_rows.values():
            row["mv"].configure(foreground=STALE_FG if offline else TEXT)
        if board_row and self.selected_mac:
            self._board_row(self.selected_mac)

    # ----------------------------------------------------------------- errors
    def _tk_error(self, exc_type, exc, tb):
        text = "".join(traceback.format_exception(exc_type, exc, tb))
        log.error("unexpected error in the window code\n%s", text)
        self._crash_notice("%s: %s" % (exc_type.__name__, exc))

    def _crash_notice(self, text):
        if self.closing:
            return
        self.set_status("Something went wrong inside the program; it keeps running. The details are in the log "
                        "file (File > Open log folder).", error=True)
        now = time.monotonic()
        if self.dialog_open or now - self.last_dialog < 10:
            return
        self.last_dialog, self.dialog_open = now, True
        try:
            messagebox.showerror("%s - unexpected problem" % APP_NAME,
                                 "Something went wrong inside the program (%s).\n\nIt keeps running. The details "
                                 "were written to\n%s" % (text.split(":")[0], self.log_path or "(no log file)"),
                                 parent=self.root)
        finally:
            self.dialog_open = False

    # ----------------------------------------------------------------- events
    def restart_listener(self):
        self.ev_state_var.set("Restarting the event listener ...")
        self.listener.restart()

    def _listener_state(self, state, text):
        self.ev_state_var.set(text)
        self.ev_state.configure(style="Small.TLabel" if state == "listening" else "Warn.TLabel")
        if state in ("busy", "error") and self.status_var.get() in ("Ready", ""):
            self.set_status("Board events: " + text, error=True)

    def log(self, text):
        self.events.configure(state="normal")
        self.events.insert("end", text + "\n")
        lines = int(self.events.index("end-1c").split(".")[0])
        if lines > 500:
            self.events.delete("1.0", "%d.0" % (lines - 500))
        self.events.configure(state="disabled")
        self.events.see("end")

    def _clear_events(self):
        self.events.configure(state="normal")
        self.events.delete("1.0", "end")
        self.events.configure(state="disabled")

    def _on_event(self, evt):
        self.log(event_text(evt))
        mac = self._upsert_board(evt) if evt.get("mac") else None
        if mac:
            self.seen[mac] = time.time()
            self._board_row(mac)
        name = short(evt.get("name") or evt.get("mac") or "a board", 40)
        if evt.get("event") == "button":
            self.set_status("Button SW2 was pressed on %s." % name)
        elif evt.get("event") == "hello":
            self.set_status("%s is on the network at %s." % (name, short(evt.get("ip", "?"), 20)))

    # ----------------------------------------------------------------- board list
    def find_boards(self):
        self.nb.select(self.tab_boards)
        self.discover()

    def discover(self):
        bcast, err = validate_bcast(self.bcast_var.get(), "127.0.0.1" if self.opts.sim else pic_eth.LIMITED_BROADCAST)
        if err:
            self.set_status(err, error=True)
            return
        self.bcast_var.set(bcast)
        port = self.opts.disc_port
        self.call("Searching for boards", lambda: pic_eth.discover(timeout=1.0, bcast=bcast, port=port),
                  self._discovered, need_board=False, once=True, widgets=(self.find_btn,))

    def _discovered(self, boards):
        if not isinstance(boards, list):
            raise ReplyError("discovery result is not a list")
        now = time.time()
        found = [mac for mac in (self._upsert_board(info) for info in boards if isinstance(info, dict)) if mac]
        for mac in found:
            self.seen[mac] = now
            self._board_row(mac)
        if not found:
            self.set_status("No board answered. Check that the board is powered and cabled, allow this program in "
                            "the Windows firewall, try the subnet broadcast (e.g. 192.168.1.255), or add the board "
                            "by its IP address.", error=True)
        else:
            self.set_status("%d board(s) found. Double-click one to connect." % len(found))
        if self.selected_mac is None:
            if self.last_selected in found:
                pick = self.last_selected
            elif len(found) == 1 and not self.last_selected:
                pick = found[0]
            elif not found and self.last_selected in self.boards:   # last session's board: try it (it may be off)
                pick = self.last_selected
            else:
                pick = None
            if pick:
                self.board_tree.selection_set(pick)
                self._connect(pick)
        self.save_settings_now()

    def add_ip(self):
        ip, err = validate_board_address(self.ip_var.get())
        if err:
            self.set_status(err, error=True)
            return
        opts = self.opts

        def job():
            with pic_eth.Board(ip, port=opts.port, timeout=opts.timeout, retries=opts.retries) as board:
                info = board.discover_one()
            reply_dict(info, "Add")
            info["_addr"] = ip
            return info

        def done(info):
            mac = self._upsert_board(info)
            if not mac:
                raise ReplyError("the reply has no valid MAC address")
            self.seen[mac] = time.time()
            self.board_tree.selection_set(mac)
            self._connect(mac, user=True)
        self.call("Asking %s" % ip, job, done, need_board=False, widgets=(self.add_btn,))

    def _upsert_board(self, info):
        try:
            mac = pic_eth.normalize_mac(info.get("mac", ""))
        except ValueError:
            return None
        old = self.boards.get(mac, {})
        merged = dict(old)
        merged.update(dict((k, v) for k, v in info.items() if k in ("name", "ip", "mac", "link", "power", "fw",
                                                                    "ip_mode", "uptime_s", "_addr")))
        merged["mac"] = mac
        merged.setdefault("via", "udp")
        self.boards[mac] = merged
        self._board_row(mac)
        if mac == self.selected_mac and old.get("ip") and old.get("ip") != merged.get("ip") and not merged.get("_addr"):
            self._connect(mac)                         # the board got a new address
        return mac

    def _board_row(self, mac):
        info = self.boards.get(mac, {})
        if mac == self.selected_mac and self.health.offline:
            dot = "red"
        elif mac in self.seen:
            dot = "green"
        else:
            dot = "grey"
        seen = time.strftime("%H:%M:%S", time.localtime(self.seen[mac])) if mac in self.seen else "not yet"
        via = VIA_TEXT.get(info.get("via", "udp"), info.get("via", "?"))
        if mac == self.selected_mac and self.mac_mode.get():
            via += " (by MAC)"
        name = "  " + short(info.get("name", "-"), 40) + ("   (connected)" if mac == self.selected_mac else "")
        values = (short(info.get("_addr") or info.get("ip", "-"), 40), mac, short(info.get("fw", "-"), 12), via, seen)
        if self.board_tree.exists(mac):
            self.board_tree.item(mac, text=name, image=self.dots[dot], values=values,
                                 tags=() if dot != "grey" else ("stale",))
        else:
            self.board_tree.insert("", "end", iid=mac, text=name, image=self.dots[dot], values=values,
                                   tags=() if dot != "grey" else ("stale",))

    def _board_buttons(self):
        sel = self.board_tree.selection()
        for w in (self.connect_btn, self.forget_btn):
            self._enable(w, bool(sel))

    def connect_selected(self):
        sel = self.board_tree.selection()
        if not sel:
            self.set_status("Select a board in the list first (or press Find boards).", error=True)
            return
        self._connect(sel[0], user=True)

    def forget_selected(self):
        sel = self.board_tree.selection()
        if not sel:
            return
        mac = sel[0]
        if mac == self.selected_mac:
            self.set_status("This board is connected; connect another board before removing it.", error=True)
            return
        self.boards.pop(mac, None)
        self.seen.pop(mac, None)
        self.board_tree.delete(mac)
        if self.last_selected == mac:
            self.last_selected = None
        self._board_buttons()
        self.save_settings_now()

    def _reconnect(self):
        if self.selected_mac:
            self._connect(self.selected_mac)

    def _connect(self, mac, user=False):
        info = self.boards.get(mac, {"mac": mac})
        bcast, err = validate_bcast(self.bcast_var.get())
        try:
            if err:
                raise ValueError(err)
            board, where = make_board(info, self.opts, bcast, by_mac=self.mac_mode.get())
        except (pic_eth.PicEthError, ValueError, KeyError) as exc:
            self.set_status(friendly_error("Connect", exc), error=True)
            return
        old_board, old_mac = self.board, self.selected_mac
        if old_board is not None:
            old_worker = self.workers.get(old_mac)
            if old_worker is not None:
                old_worker.clear()                     # its queued requests were for the old board
                old_worker.submit(old_board.close, dict(id=0, label="close", on_ok=None, quiet=True, once=False,
                                                        gen=-1, need_board=True, widgets=(), on_done=None))
        self.board, self.selected_mac, self.where = board, mac, where
        self.last_selected = mac
        self.gen += 1
        self.health = Health()
        self.last_reply = None
        self.next_status_at = time.monotonic() + self.health.interval()
        self.pins, self.pin_busy = {}, set()
        self.cfg_dirty = False
        self.title_base = "%s  (%s)" % (short(info.get("name", mac), 40), where)
        self._offline_look(False, board_row=False)
        if old_mac and old_mac != mac:
            self._board_row(old_mac)
        self._board_row(mac)
        self._fill(self.status_tree, [])
        self._fill(self.st_tree, [])
        self._show_adc_entries([])
        for accent, value, detail in self.tiles.values():
            accent.configure(background=self.STATE_COLOURS["none"])
            value.configure(text="-", foreground=TEXT)
            detail.configure(text="")
        self._update_strip()
        log.info("connected to %s (%s) at %s", info.get("name"), mac, where)
        self.refresh_status()
        self.refresh_gpio(quiet=True)
        self.load_config(quiet=True)
        if user:
            self.nb.select(self.tab_overview)

    # ----------------------------------------------------------------- page refresh
    def _tab_changed(self, _event=None):
        if self.board is None or self.closing:
            return
        current = self.nb.select()
        if current == str(self.tab_pins):
            self.refresh_gpio(quiet=True)
        elif current == str(self.tab_analog):
            self.next_adc_at = 0.0
            self.read_adc(quiet=True)
        elif current == str(self.tab_settings) and not self.cfg_dirty:
            self.load_config(quiet=True)

    def refresh_current(self):
        current = self.nb.select()
        if current == str(self.tab_boards):
            self.discover()
        elif current == str(self.tab_pins):
            self.refresh_gpio()
        elif current == str(self.tab_analog):
            self.read_adc()
        elif current == str(self.tab_i2c):
            self.i2c_scan()
        elif current == str(self.tab_settings):
            self.load_config()
        elif current == str(self.tab_selftest):
            self.run_selftest()
        else:
            self.refresh_status()

    # ----------------------------------------------------------------- overview
    def refresh_status(self, quiet=False):
        self.call("Reading status", lambda b: b.status(), self._show_status, quiet=quiet, once=True,
                  widgets=() if quiet else (self.status_btn,))

    def _show_status(self, st):
        rows, warning = status_rows(st)
        self._fill(self.status_tree, rows)
        mac = self._upsert_board(st)
        if mac:
            self.seen[mac] = time.time()
            self._board_row(mac)
        try:
            tiles = overview_tiles(st)
        except ReplyError:
            raise
        except Exception as exc:
            tiles = {}
            warning = warning or "unexpected values in the reply (%s)" % exc
        for key, (accent, value, detail) in self.tiles.items():
            v, d, state = tiles.get(key, ("-", "", "none"))
            accent.configure(background=self.STATE_COLOURS.get(state, self.STATE_COLOURS["none"]))
            value.configure(text=v, foreground=ERR_FG if state == "bad" else TEXT)
            detail.configure(text=d)
        if warning:
            log.warning("status: %s; reply: %s", warning, short(st, 400))
            self.set_status("Status: some values could not be read (details in the log file).", error=True)

    def reboot(self):
        if self.board is None:
            self.set_status("Connect to a board first.", error=True)
            return
        if messagebox.askyesno("Reboot board", "Reboot %s now?\n\nIt is unreachable for a few seconds while it "
                               "restarts and gets its address." % self._board_name(), icon="warning",
                               parent=self.root):
            self.call("Rebooting", lambda b: b.reboot(),
                      lambda r: self.set_status("The board restarts in %s ms and answers again once it has an "
                                                "address (watch for its hello event)."
                                                % reply_dict(r, "Reboot").get("delay_ms")),
                      widgets=(self.reboot_btn,))

    def identify(self):
        secs = self._int(self.id_secs, 1, 60, "Identify seconds")
        if secs is not None:
            self.call("Identify", lambda b: b.identify(secs),
                      lambda r: self.set_status("Both LEDs alternate for %s s." % reply_dict(r, "Identify").get("seconds")),
                      widgets=(self.identify_btn,))

    def set_led(self, led):
        mode = self.led_vars[led].get()
        if mode not in pic_eth.LED_MODES:
            self.set_status("LED mode must be one of %s." % ", ".join(pic_eth.LED_MODES), error=True)
            return
        self.call("LED %d" % led, lambda b: b.led(led, mode),
                  lambda r: self.set_status("LED %s (%s) is now '%s'." % (reply_dict(r, "LED").get("led"),
                                                                         pic_eth.LED_NAMES.get(led), r.get("mode"))))

    def _int(self, var, lo, hi, label):
        try:
            value = int(str(var.get()).strip())
            if lo <= value <= hi:
                return value
        except ValueError:
            pass
        self.set_status("%s: enter a whole number from %d to %d." % (label, lo, hi), error=True)
        return None

    # ----------------------------------------------------------------- pins
    def refresh_gpio(self, quiet=False):
        self.call("Reading pins", lambda b: b.gpio_get(), self._show_pins, quiet=quiet, once=True,
                  widgets=() if quiet else (self.pins_btn,))

    def _show_pins(self, resp):
        pins, bad = clean_pins(resp)
        for pin in pins:
            self._store_pin(pin)
        for name in self.pin_rows:
            self._pin_row_update(name)
        if bad:
            log.warning("gpio_get: %d entries without a pin name ignored; reply: %s", bad, short(resp, 400))
            self.set_status("Pins: %d unexpected entries in the reply were ignored." % bad, error=True)

    def _store_pin(self, pin):
        merged = dict(self.pins.get(pin.get("pin"), {}))
        merged.update(pin)                             # keeps hdr/an if a reply leaves them out
        self.pins[pin.get("pin")] = merged

    def _pin_row_update(self, name):
        row = self.pin_rows.get(name)
        if row is None:
            return
        pin = self.pins.get(name)
        usable = pin is not None and self.board is not None and not self.health.offline and name not in self.pin_busy
        mode = pin.get("mode") if pin else None
        if pin:
            row["mode"].set(dict(MODE_LABELS).get(mode, str(mode)))
            row["pull"].set(dict(PULL_LABELS).get(pin.get("pull"), str(pin.get("pull"))))
            row["od_var"].set(bool(pin.get("od")))
        else:
            row["mode"].set("")
            row["pull"].set("")
            row["od_var"].set(False)
        self._enable(row["mode"], usable)
        self._enable(row["pull"], usable and mode != "analog")
        self._enable(row["od"], usable and mode == "out")
        level = row["level"]
        if pin is None or self.health.offline:
            text, bg, fg = ("-" if pin is None else level.cget("text")), PANEL, STALE_FG
        elif name in self.pin_busy:
            text, bg, fg = "...", PANEL, MUTED
        elif mode == "out":
            on = bool(pin.get("value"))
            text, bg, fg = ("ON", "#16a34a", "#ffffff") if on else ("OFF", "#e5e7eb", TEXT)
        elif mode == "in":
            high = bool(pin.get("value"))
            text, bg, fg = ("HIGH", PASS_BG, OK_FG) if high else ("LOW", PANEL, MUTED)
        else:
            text, bg, fg = "analog", BG, MUTED
        switch = bool(pin) and usable and mode == "out" and not self.health.offline
        level.configure(text=text, background=bg, foreground=fg, relief="raised" if switch else "flat",
                        cursor="hand2" if switch else "")

    def _pin_send(self, name, label, func):
        self.pin_busy.add(name)
        self._pin_row_update(name)

        def done():
            self.pin_busy.discard(name)
            self._pin_row_update(name)
        if not self.call(label, func, self._pin_updated, on_done=done):
            done()

    def _pin_changed(self, name):
        row, pin = self.pin_rows[name], self.pins.get(name)
        if pin is None or name in self.pin_busy:
            return
        mode = dict((label, key) for key, label in MODE_LABELS).get(row["mode"].get())
        pull = dict((label, key) for key, label in PULL_LABELS).get(row["pull"].get(), "none")
        init = pin.get("value") if pin.get("mode") == "out" and pin.get("value") in (0, 1) else 0
        kw, err = check_pin_mode(pin, mode, pull, row["od_var"].get(), init)
        if err:
            self.set_status("Pins: " + err, error=True)
            self._pin_row_update(name)
            return
        self._pin_send(name, "Setting %s to %s" % (name, row["mode"].get().lower()),
                       lambda b: b.gpio_mode(name, kw["mode"], pull=kw["pull"], od=kw["od"], value=kw["value"]))

    def _pin_level_click(self, name):
        pin = self.pins.get(name)
        if pin is None or self.board is None or name in self.pin_busy or self.health.offline:
            return
        if pin.get("mode") != "out":
            self.set_status("%s is an %s; set its Mode to Output to switch it." % (
                name, "analog input" if pin.get("mode") == "analog" else "input"), error=True)
            return
        value = 0 if pin.get("value") else 1
        self._pin_send(name, "Switching %s %s" % (name, "ON" if value else "OFF"), lambda b: b.gpio_set(name, value))

    def _pin_updated(self, pin):
        clean_pin(pin)
        self._store_pin(pin)
        self._pin_row_update(pin.get("pin"))
        mode = dict(MODE_LABELS).get(pin.get("mode"), pin.get("mode"))
        state = {None: "", 0: ", OFF", 1: ", ON"}.get(pin.get("value"), "") if pin.get("mode") == "out" else ""
        self.set_status("%s is now %s%s." % (pin.get("pin"), mode, state))

    # ----------------------------------------------------------------- analog
    def read_adc(self, quiet=False):
        samples = self._int(self.samples_var, 1, 64, "Samples")
        if samples is not None:
            self.call("Reading analog inputs", lambda b: b.adc_read(samples=samples), self._show_adc, quiet=quiet,
                      once=True, widgets=() if quiet else (self.adc_btn,))

    def _show_adc(self, resp):
        entries, vref, bad = adc_entries(resp)
        self.vref_var.set(vref)
        self._show_adc_entries(entries)
        if bad:
            log.warning("adc_read: %d unexpected entries ignored; reply: %s", bad, short(resp, 400))
            self.set_status("Analog: %d unexpected entries in the reply were ignored." % bad, error=True)

    def _show_adc_entries(self, entries):
        names = [e["pin"] for e in entries]
        if names != list(self.adc_rows):
            for row in self.adc_rows.values():
                for w in row.values():
                    w.destroy()
            self.adc_rows = {}
            for r, e in enumerate(entries):
                row = dict(name=ttk.Label(self.adc_body, text=e["pin"], style="Bold.TLabel"),
                           label=ttk.Label(self.adc_body, text=e["label"], style="Muted.TLabel"),
                           bar=ttk.Progressbar(self.adc_body, maximum=4095, length=self.px(380),
                                               style="Level.Horizontal.TProgressbar"),
                           mv=ttk.Label(self.adc_body, text="", style="Value.TLabel", width=9, anchor="e"),
                           raw=ttk.Label(self.adc_body, text="", style="Muted.TLabel", width=10))
                row["name"].grid(row=r, column=0, sticky="w", padx=(0, self.px(10)), pady=self.px(4))
                row["label"].grid(row=r, column=1, sticky="w", padx=(0, self.px(14)))
                row["bar"].grid(row=r, column=2, sticky="ew", padx=(0, self.px(14)))
                row["mv"].grid(row=r, column=3, sticky="e")
                row["raw"].grid(row=r, column=4, sticky="w", padx=(self.px(10), 0))
                self.tip(row["bar"], "%s: 0 .. 4095 counts = 0 .. Vref." % e["pin"])
                self.adc_rows[e["pin"]] = row
            self.adc_body.columnconfigure(2, weight=1)
        for e in entries:
            row = self.adc_rows[e["pin"]]
            row["bar"].configure(value=e["raw"])
            row["mv"].configure(text="-" if e["mv"] is None else "%d mV" % e["mv"], foreground=TEXT)
            row["raw"].configure(text="raw %d" % e["raw"])
        if entries:
            self.adc_empty.pack_forget()
        elif not self.adc_empty.winfo_ismapped():
            self.adc_empty.pack(fill="x")

    # ----------------------------------------------------------------- I2C
    def i2c_scan(self):
        self.call("Scanning the I2C bus", lambda b: b.i2c_scan(), self._show_i2c_scan, widgets=(self.i2c_scan_btn,))

    def _show_i2c_scan(self, resp):
        reply_dict(resp, "I2C scan")
        found = resp.get("found")
        if not isinstance(found, list):
            raise ReplyError("'found' is not a list")
        found = sorted(set(a for a in found if isinstance(a, int) and not isinstance(a, bool)))
        for addr, cell in self.i2c_cells.items():
            if addr in found:
                eeprom = 0x50 <= addr <= 0x57
                cell.configure(text="%02x" % addr, background=SELECT if eeprom else ACCENT,
                               foreground=ACCENT_DARK if eeprom else "#ffffff")
            else:
                cell.configure(text="--", background=BG, foreground=STALE_FG)
        others = [a for a in found if not 0x50 <= a <= 0x57]
        text = "%d device(s) answered" % len(found)
        if others:
            text += ": " + ", ".join("0x%02x" % a for a in others)
        if any(0x50 <= a <= 0x57 for a in found):
            text += "  (plus the on-board EEPROM at 0x50 .. 0x57)" if others else "  (the on-board EEPROM, 0x50 .. 0x57)"
        self.i2c_found_var.set(text)

    def i2c_xfer(self):
        kw, err = validate_i2c(self.i2c_addr.get(), self.i2c_write.get(), self.i2c_read.get())
        if err:
            self.set_status("I2C: " + err, error=True)
            self.i2c_result.set("")
            return
        self.i2c_result.set("")

        def show(r):
            reply_dict(r, "I2C")
            data = r.get("data") if isinstance(r.get("data"), str) else ""
            pretty = " ".join(data[i:i + 2] for i in range(0, len(data), 2)) or "-"
            self.i2c_result.set("0x%02x: wrote %s byte(s), read %d byte(s): %s"
                                % (kw["addr"], r.get("written", 0), len(data) // 2, pretty))
        self.call("I2C transfer", lambda b: b.i2c_xfer(kw["addr"], write=kw["write"], read=kw["read"]), show,
                  widgets=(self.i2c_send_btn,))

    # ----------------------------------------------------------------- self-test
    def run_selftest(self):
        self.st_result.configure(text="...", style="Idle.TLabel")
        self.st_mask.set("Testing ...")
        self.call("Running the self-test", lambda b: b.selftest(), self._show_selftest, widgets=(self.st_btn,))

    def _show_selftest(self, res):
        tests, passed, mask, bad = selftest_view(res)
        rows = [("PASS" if t.get("pass") else ("info" if t.get("info") else "FAIL"),
                 TEST_TEXT.get(str(t.get("name")), str(t.get("name"))),
                 "information" if t.get("info") else "fault test", short(t.get("detail", "") or "", 120))
                for t in tests]
        self._fill(self.st_tree, rows, [selftest_tag(t) for t in tests])
        self.st_result.configure(text="PASS" if passed else "FAIL", style="Pass.TLabel" if passed else "Fail.TLabel")
        failed = [TEST_TEXT.get(str(t.get("name")), str(t.get("name"))) for t in tests
                  if not t.get("pass") and not t.get("info")]
        self.st_mask.set(("All fault tests passed (%s, %s)." % (mask, time.strftime("%H:%M:%S"))) if passed else
                         ("Failed: %s (%s)." % (", ".join(failed) or "?", mask)))
        if bad:
            self.set_status("Self-test: %d unexpected entries in the reply were ignored." % bad, error=True)

    # ----------------------------------------------------------------- settings
    def _cfg_mode_changed(self):
        state = "normal" if self.cfg_mode.get() == "static" else "disabled"
        for key in ("ip", "mask", "gw"):
            self.cfg_entries[key].configure(state=state)

    def load_config(self, quiet=False):
        self.call("Reading settings", lambda b: b.config_get(), self._show_config, quiet=quiet, once=True,
                  widgets=() if quiet else (self.cfg_load_btn,))

    def _show_config(self, cfg):
        reply_dict(cfg, "Settings")
        mode = cfg.get("cfg_mode")
        self.cfg_mode.set(mode if mode in ("dhcp", "static") else "dhcp")
        for key, field in (("ip", "static_ip"), ("mask", "static_mask"), ("gw", "static_gw"), ("name", "name")):
            value = cfg.get(field, "")
            if key == "gw" and value == "0.0.0.0":
                value = ""
            self.cfg_vars[key].set(value if isinstance(value, str) else "")
        self.cfg_dirty = False
        self._cfg_mode_changed()
        info = "Stored settings: %s" % ("yes" if cfg.get("valid") else "none (defaults in use)")
        if "reboot_required" in cfg:
            info += "      Reboot needed to use them: %s" % ("yes" if cfg["reboot_required"] else "no")
        self.cfg_info.set(info)

    def save_config(self, apply):
        if self.board is None:
            self.set_status("Connect to a board first.", error=True)
            return
        kw, err = validate_config(self.cfg_mode.get(), *[self.cfg_vars[k].get() for k in ("ip", "mask", "gw", "name")])
        if err:
            self.set_status("Settings: " + err, error=True)
            messagebox.showwarning("Settings", err, parent=self.root)
            return
        info = self.boards.get(self.selected_mac, {})
        current = info.get("_addr") or info.get("ip") or "?"
        if apply:
            text = "Store these settings in the board and use them now?\n\n"
            if kw["ip_mode"] == "static" and kw["ip"] != current:
                text += ("The board moves from %s to %s. The program follows it there; this PC must be on the same "
                         "subnet (%s/%d) to reach it, otherwise use 'Reach by MAC'."
                         % (current, kw["ip"], ip_text(ip_value(kw["ip"]) & ip_value(kw["mask"])),
                            prefix_len(ip_value(kw["mask"]))))
            elif kw["ip_mode"] == "dhcp":
                text += "The board asks the DHCP server again and may get a different address; the program " \
                        "searches for it 3 s later."
            else:
                text += "The board keeps the address %s." % current
            if not messagebox.askyesno("Save + Apply", text, icon="warning", parent=self.root):
                return
        kw["apply"] = apply
        mac = self.selected_mac

        def done(cfg):
            self._show_config(cfg)
            if not apply:
                self.set_status("Settings stored; they take effect at the next reboot.")
                return
            log.info("settings applied to %s: %s", mac, kw)
            if kw["ip_mode"] == "static" and not self.mac_mode.get() and mac in self.boards:
                entry = self.boards[mac]
                entry["_addr" if entry.get("_addr") else "ip"] = kw["ip"]
                self.root.after(1500, lambda: self._connect(mac) if self.selected_mac == mac else None)
            self.set_status("Settings stored and applied; searching for the board again in 3 s.")
            self.root.after(3000, self.discover)
        self.call("Saving settings", lambda b: b.config_set(**kw), done,
                  widgets=(self.cfg_save_btn, self.cfg_apply_btn, self.cfg_reset_btn))

    def reset_config(self):
        if self.board is None:
            self.set_status("Connect to a board first.", error=True)
            return
        if messagebox.askyesno("Reset to defaults", "Erase the stored network settings of %s?\n\n"
                               "From the next reboot the board uses DHCP and its default name again."
                               % self._board_name(), icon="warning", parent=self.root):
            self.call("Resetting settings", lambda b: b.config_reset(), self._show_config,
                      widgets=(self.cfg_save_btn, self.cfg_apply_btn, self.cfg_reset_btn))

    # ----------------------------------------------------------------- menu actions
    def _open(self, path):
        err = open_path(path)
        if err:
            self.set_status(err, error=True)

    def open_log_folder(self):
        self._open(os.path.dirname(self.log_path) if self.log_path else data_dir())

    def about(self):
        if self.about_win is not None and self.about_win.winfo_exists():
            self.about_win.lift()
            return
        win = self.about_win = tk.Toplevel(self.root)
        win.title("About %s" % APP_NAME)
        win.configure(background=BG)
        win.transient(self.root)
        win.resizable(False, False)
        frame = ttk.Frame(win, padding=self.px(16))
        frame.pack(fill="both", expand=True)
        head = ttk.Frame(frame)
        head.pack(fill="x")
        try:
            img = tk.PhotoImage(file=resource_path("pic_eth_icon.png"))
            img = img.subsample(max(1, int(round(img.width() / float(self.px(64))))))
            win._img = img
            ttk.Label(head, image=img).pack(side="left", padx=(0, 14))
        except tk.TclError:
            pass
        text = ttk.Frame(head)
        text.pack(side="left", fill="x")
        ttk.Label(text, text=APP_NAME, style="Title.TLabel").pack(anchor="w")
        ttk.Label(text, text="Version %s, for PIC_ETH firmware %s (UDP/JSON protocol v%d)"
                             % (APP_VERSION, APP_VERSION, pic_eth.PROTOCOL_VERSION)).pack(anchor="w")
        ttk.Label(text, text="pic_eth library %s, Python %s, Tk %s%s"
                             % (pic_eth.__version__, platform.python_version(), tk.TkVersion,
                                ", stand-alone exe" if getattr(sys, "frozen", False) else ""),
                  style="Muted.TLabel").pack(anchor="w")
        docs = self._card(frame, "Documents and files")
        docs.pack(fill="x", pady=(14, 0))
        rows = list(doc_paths()) + [("Log file", self.log_path or os.path.join(data_dir(), "gui.log")),
                                    ("Settings file", self.settings_file or settings_path())]
        for r, (label, path) in enumerate(rows):
            folder = r >= len(rows) - 2
            target = os.path.dirname(path) if folder else path
            ttk.Label(docs, text=label).grid(row=r, column=0, sticky="w", padx=(0, 10), pady=2)
            ttk.Label(docs, text=path, style="Muted.TLabel").grid(row=r, column=1, sticky="w")
            btn = ttk.Button(docs, text="Open folder" if folder else "Open", command=lambda p=target: self._open(p))
            btn.grid(row=r, column=2, sticky="e", padx=(10, 0), pady=2)
            if not os.path.exists(target):
                btn.state(["disabled"])
        ttk.Button(frame, text="Close", style="Accent.TButton", command=win.destroy).pack(anchor="e", pady=(14, 0))

    # ----------------------------------------------------------------- shutdown
    def close(self):
        """Save settings, stop the listener and the workers, close sockets, destroy the window."""
        if self.closing:
            return
        self.closing = True
        log.info("closing")
        try:
            self.save_settings_now()
        except Exception:
            log.exception("saving settings failed")
        try:
            self.root.withdraw()                       # gone from the screen at once
        except tk.TclError:
            pass
        self.listener.stop()
        workers = list(self.workers.values()) + [self.net_worker]
        for worker in workers:
            worker.stop()
        deadline = time.monotonic() + 2.0
        for thing in workers + [self.listener]:
            thing.join(max(0.05, deadline - time.monotonic()))
        board_worker = self.workers.get(self.selected_mac)
        if self.board is not None and (board_worker is None or not board_worker.alive()):
            try:
                self.board.close()
            except Exception:
                pass
        stuck = [w.name for w in workers if w.alive()] + (["events"] if self.listener.alive() else [])
        if stuck:
            log.info("threads still finishing a request at exit (daemon, ended with the process): %s", stuck)
        _ui_post[0] = None
        self.root.destroy()


def main(argv=None):
    log_path = setup_logging()
    install_exception_hooks()
    opts, code = parse_args_safe(argv)
    if opts is None:
        return code
    log.info("start %s %s (python %s, %s, args %s)", APP_NAME, APP_VERSION, platform.python_version(),
             "exe" if getattr(sys, "frozen", False) else "script", sys.argv[1:] if argv is None else argv)
    windows_setup()
    if not acquire_single_instance():
        log.warning("another instance is running; this one exits")
        show_message(APP_NAME, "PIC_ETH GUI is already running.\n\nOnly one copy can run at a time, because both "
                               "would listen on UDP %d for board events. Use the open '%s' window."
                     % (opts.event_port, WINDOW_TITLE))
        return 3
    try:
        root = tk.Tk()
    except tk.TclError as exc:
        log.error("cannot open the window: %s", exc)
        show_message(APP_NAME, "Cannot open the window: %s" % exc, error=True)
        return 1
    set_window_icon(root)
    settings_file = settings_path()
    try:
        app = App(root, opts, load_settings(settings_file), settings_file, log_path)
    except Exception:
        log.exception("start-up failed")
        show_message(APP_NAME, "The program could not start. The details were written to\n%s" % log_path,
                     error=True)
        return 1
    try:
        root.mainloop()
    except KeyboardInterrupt:
        app.close()
    release_single_instance()
    log.info("exit")
    logging.shutdown()
    return 0


if __name__ == "__main__":
    sys.exit(main())
