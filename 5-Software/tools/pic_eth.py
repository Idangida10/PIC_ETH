#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
pic_eth.py - host library and command-line tool for the PIC_ETH board
(PIC32MZ + LAN8742A), UDP/JSON protocol version 1.

Ports: 30303 = discovery and events, 5000 = commands.
Standard library only, Python 3.8 or newer, Windows and Linux.

Transports: Board speaks the protocol (seq, retries with the same seq, reply matching) over a
Transport object that only moves bytes. UdpTransport is the network link; a serial (USB CDC)
transport can be added next to it with the same methods (send, recv, drain, from_board, describe, close).

Library example:
    from pic_eth import Board, discover
    for info in discover():
        print(info["name"], info["ip"], info["mac"])
    with Board("192.168.1.50") as board:
        print(board.status()["uptime_s"])
        board.gpio_mode("RB3", "out", value=1)

Command line ("py pic_eth.py -h" for everything):
    py pic_eth.py discover
    py pic_eth.py -b 192.168.1.50 status
    py pic_eth.py --mac 04:91:62:a1:b2:c3 config get
"""

import argparse
import json
import random
import socket
import sys
import threading
import time

__version__ = "1.0.0"

DISCOVERY_PORT = 30303          # discovery requests/replies and board events
COMMAND_PORT = 5000             # commands
SIM_DISCOVERY_PORT = 30304      # sim_board.py default discovery port in local mode (see --sim)
PROTOCOL_VERSION = 1
MAX_REQUEST = 512               # largest request the board accepts (bytes)
RECV_SIZE = 65535               # receive buffer; board replies are at most 1472 bytes, we stay tolerant
DEFAULT_TIMEOUT = 0.5           # seconds per try
DEFAULT_TRIES = 3               # tries per command (same seq on every try)
NO_RETRY_CMDS = frozenset(["i2c_xfer"])   # not safe to repeat automatically (spec)
SEQ_MAX = 2147483647
LIMITED_BROADCAST = "255.255.255.255"

EXIT_OK, EXIT_BOARD, EXIT_FAIL = 0, 1, 2

LED_NAMES = {1: "green D8", 2: "yellow D9"}
LED_MODES = ("auto", "on", "off", "blink")
GPIO_MODES = ("in", "out", "analog")
GPIO_PULLS = ("none", "up", "down")


# --------------------------------------------------------------------------- errors

class PicEthError(Exception):
    """Base class of every error raised by this module."""


class BoardError(PicEthError):
    """The board answered with "ok": false. Carries err (code), msg (text), cmd and the full response."""

    def __init__(self, response):
        self.response = response
        self.err = str(response.get("err", "unknown"))
        self.msg = str(response.get("msg", "") or "")
        self.cmd = response.get("cmd")
        PicEthError.__init__(self, "%s: %s" % (self.err, self.msg) if self.msg else self.err)


class BoardTimeout(PicEthError):
    """No matching response arrived within timeout x tries."""


class UsageError(PicEthError):
    """Bad command-line usage detected after argument parsing (exit code 2)."""


# --------------------------------------------------------------------------- helpers

_seq_lock = threading.Lock()
_seq_value = random.randint(1, 1 << 20)   # random start: a restarted tool does not reuse recent seqs


def next_seq():
    """Return a new request sequence number (1..2147483647, thread safe)."""
    global _seq_value
    with _seq_lock:
        _seq_value = _seq_value + 1 if _seq_value < SEQ_MAX else 1
        return _seq_value


def normalize_mac(mac):
    """Return a MAC as 'aa:bb:cc:dd:ee:ff'. Accepts ':', '-' or '.' separators, or none."""
    digits = "".join(c for c in str(mac) if c not in ":-. ").lower()
    if len(digits) != 12 or any(c not in "0123456789abcdef" for c in digits):
        raise ValueError("invalid MAC address: %r" % (mac,))
    return ":".join(digits[i:i + 2] for i in range(0, 12, 2))


def is_ipv4(text):
    """True if text is a dotted-quad IPv4 address."""
    parts = str(text).split(".")
    return len(parts) == 4 and all(p.isdigit() and len(p) <= 3 and int(p) <= 255 for p in parts)


def to_bit(value):
    """Convert 0/1, True/False or on/off/high/low (any case) to 0 or 1."""
    if isinstance(value, bool):
        return int(value)
    if isinstance(value, int) and value in (0, 1):
        return value
    text = str(value).strip().lower()
    if text in ("1", "on", "high", "true", "yes"):
        return 1
    if text in ("0", "off", "low", "false", "no"):
        return 0
    raise ValueError("expected 0 or 1, got %r" % (value,))


def to_hex(data):
    """Convert bytes, a list of ints or a hex string ('0a1b', '0a 1b', '0x0a,0x1b') to a lowercase hex string."""
    if isinstance(data, (bytes, bytearray)):
        return bytes(data).hex()
    if isinstance(data, (list, tuple)):
        return bytes(int(b) & 0xFF for b in data).hex()
    text = str(data).lower().replace("0x", "")
    for sep in " ,:-_":
        text = text.replace(sep, "")
    if len(text) % 2 or any(c not in "0123456789abcdef" for c in text):
        raise ValueError("invalid hex data: %r" % (data,))
    return text


def encode_request(req):
    """Encode a request dict as one compact JSON datagram (UTF-8)."""
    data = json.dumps(req, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    if len(data) > MAX_REQUEST:
        raise PicEthError("request is %d bytes, the board accepts at most %d" % (len(data), MAX_REQUEST))
    return data


def decode_message(data):
    """Decode one datagram; return a dict, or None if it is not a JSON object."""
    try:
        obj = json.loads(data.decode("utf-8", "replace"))
    except ValueError:
        return None
    return obj if isinstance(obj, dict) else None


def local_ipv4_addresses():
    """Best-effort list of this host's IPv4 addresses (loopback excluded)."""
    found = set()
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            found.add(info[4][0])
    except OSError:
        pass
    return sorted(a for a in found if not a.startswith("127."))


def broadcast_addresses(bcast=LIMITED_BROADCAST):
    """Expand a --bcast value into a list of destination addresses.

    Accepts one address, a comma-separated list, a list, or 'auto' (the limited
    broadcast plus the /24 broadcast of every local IPv4 address; this helps on
    Windows PCs with several network adapters).
    """
    items = list(bcast) if isinstance(bcast, (list, tuple)) else str(bcast).split(",")
    out = []
    for item in (str(i).strip() for i in items):
        if not item:
            continue
        if item.lower() == "auto":
            out.append(LIMITED_BROADCAST)
            out.extend(".".join(ip.split(".")[:3] + ["255"]) for ip in local_ipv4_addresses())
        else:
            out.append(item)
    unique = []
    for addr in out:
        if addr not in unique:
            unique.append(addr)
    return unique or [LIMITED_BROADCAST]


def _udp_socket(bind=("", 0), broadcast=False, reuse=False):
    """Create and bind a UDP socket."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        if reuse:
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        if broadcast:
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        sock.bind(bind)
    except OSError:
        sock.close()
        raise
    return sock


def _recv(sock, timeout):
    """recvfrom() with a timeout. Returns (data, addr), or None on timeout.

    Windows reports an ICMP 'port unreachable' caused by an earlier send as
    ConnectionResetError on the next receive; that is not fatal, so it is
    treated like 'nothing received yet' (the caller keeps waiting).
    """
    sock.settimeout(max(timeout, 0.001))
    try:
        return sock.recvfrom(RECV_SIZE)
    except socket.timeout:
        return None
    except ConnectionResetError:
        return None


# --------------------------------------------------------------------------- transports

class Transport(object):
    """How request bytes reach one board and its replies come back.

    Board does the protocol (seq numbers, retries with the same seq, reply matching, errors); a
    transport only moves bytes. Implement these methods for a new link (e.g. a USB CDC serial port,
    whose framing then lives entirely in send() and recv()):

    send(data)          send one request (bytes of one JSON object); raise PicEthError on failure
    recv(timeout)       wait up to timeout s for one message; return (bytes, source) or None
    drain()             discard messages already waiting (late answers to earlier requests)
    from_board(source)  True if a message from 'source' can be this board's reply
    describe()          short text for messages, e.g. "192.168.1.50:5000" or "COM5"
    close()             release the link; the next send() opens it again
    """

    kind = "abstract"

    def send(self, data):
        raise NotImplementedError

    def recv(self, timeout):
        raise NotImplementedError

    def drain(self):
        pass

    def from_board(self, source):
        return True

    def describe(self):
        return self.kind

    def close(self):
        pass


class UdpTransport(Transport):
    """UDP to host:port (protocol port 5000).

    broadcast=False: replies are accepted only from the host's address (normal unicast use).
    broadcast=True:  the socket may send to a broadcast address and replies are accepted from any
                     address (broadcast target mode: the board answers with a limited broadcast).
    """

    kind = "udp"

    def __init__(self, host, port=COMMAND_PORT, broadcast=False):
        self.host, self.port, self.broadcast = str(host), int(port), bool(broadcast)
        try:
            self.addr = (socket.gethostbyname(self.host), self.port)
        except OSError as exc:
            raise PicEthError("cannot resolve %r: %s" % (self.host, exc))
        self._sock = None

    def _socket(self):
        if self._sock is None:
            # Bound to ('', 0): receives unicast replies and, in target mode, the
            # limited-broadcast replies the board sends to our source port.
            self._sock = _udp_socket(broadcast=self.broadcast)
        return self._sock

    def send(self, data):
        try:
            self._socket().sendto(data, self.addr)
        except OSError as exc:
            raise PicEthError("cannot send to %s:%d: %s" % (self.addr[0], self.addr[1], exc))

    def recv(self, timeout):
        return _recv(self._socket(), timeout)

    def drain(self):
        """Discard late datagrams left over from earlier commands."""
        sock = self._socket()
        sock.settimeout(0)
        try:
            while True:
                sock.recvfrom(RECV_SIZE)
        except (BlockingIOError, socket.timeout, ConnectionResetError, InterruptedError):
            pass
        except OSError:
            pass

    def from_board(self, source):
        return self.broadcast or source[0] == self.addr[0]

    def describe(self):
        return "%s:%d" % (self.host, self.port)

    def close(self):
        if self._sock is not None:
            self._sock.close()
            self._sock = None


# --------------------------------------------------------------------------- Board

class Board(object):
    """One PIC_ETH board reached over UDP.

    ip       board IP address (or host name)
    port     command port (5000)
    timeout  seconds to wait for each try
    retries  number of tries per command (default 3; 1 = no retry). Every try of a
             command uses the same seq so the board answers from its cache instead
             of executing twice. i2c_xfer is always sent once.
    target   board MAC: adds "target" to every request (see via_broadcast()).
    transport  a Transport object to use instead of UDP to ip:port (ip and port are then
             only used for messages); see the Transport class.
    """

    def __init__(self, ip=None, port=COMMAND_PORT, timeout=DEFAULT_TIMEOUT, retries=DEFAULT_TRIES, target=None,
                 transport=None):
        self.port = int(port)
        self.timeout = float(timeout)
        self.retries = max(1, int(retries))
        self.target = normalize_mac(target) if target else None
        if transport is None:
            if ip is None:
                raise PicEthError("Board needs an IP address or a transport")
            transport = UdpTransport(ip, self.port, broadcast=self.target is not None)
        self.transport = transport
        self.ip = str(ip) if ip is not None else transport.describe()
        self._addr = getattr(transport, "addr", None)
        self._lock = threading.Lock()
        self.last_request = None
        self.last_response = None

    @classmethod
    def via_broadcast(cls, mac, bcast=LIMITED_BROADCAST, port=COMMAND_PORT, timeout=DEFAULT_TIMEOUT,
                      retries=DEFAULT_TRIES):
        """Reach a board by MAC when its IP is not reachable (wrong subnet, no address).

        Requests go to bcast:port with "target" set; only that board executes them and
        it answers with a limited broadcast to our source port.
        """
        return cls(bcast, port=port, timeout=timeout, retries=retries, target=mac)

    def __repr__(self):
        where = self.transport.describe()
        return "<Board %s>" % ("target %s via %s" % (self.target, where) if self.target else where)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def close(self):
        """Close the link (it is reopened automatically by the next command)."""
        with self._lock:
            self.transport.close()

    # ----------------------------------------------------------------- protocol

    def _match(self, data, addr, seq):
        """Return the decoded response if the message answers request 'seq', else None."""
        msg = decode_message(data)
        if msg is None or "event" in msg:
            return None
        if not self.transport.from_board(addr):
            return None          # unicast mode: only the board we talk to
        rseq = msg.get("seq", 0)
        if rseq == seq:
            return msg
        # A request the board could not parse cannot have its seq echoed.
        if rseq in (0, None) and msg.get("ok") is False and msg.get("err") in ("bad_json", "version"):
            return msg
        return None

    def transact(self, req, tries=None, check=True):
        """Send a complete request dict and return the response dict.

        req must already contain "seq" (use request() for normal commands).
        Raises BoardTimeout, or BoardError if check is true and "ok" is false.
        """
        req = dict(req)
        if self.target and "target" not in req:
            req["target"] = self.target
        if tries is None:
            tries = 1 if req.get("cmd") in NO_RETRY_CMDS else self.retries
        data = encode_request(req)
        seq = req.get("seq", 0)
        link = self.transport
        with self._lock:
            link.drain()
            for _attempt in range(max(1, tries)):
                link.send(data)
                deadline = time.monotonic() + self.timeout
                while True:
                    remaining = deadline - time.monotonic()
                    if remaining <= 0:
                        break
                    got = link.recv(remaining)
                    if not got:
                        continue
                    resp = self._match(got[0], got[1], seq)
                    if resp is None:
                        continue
                    self.last_request, self.last_response = req, resp
                    if check and resp.get("ok") is False:
                        raise BoardError(resp)
                    return resp
        how = "target %s via %s" % (self.target, link.describe()) if self.target else link.describe()
        raise BoardTimeout("no response from %s to '%s' (%d tr%s x %.2f s)"
                           % (how, req.get("cmd"), tries, "y" if tries == 1 else "ies", self.timeout))

    def request(self, cmd, tries=None, check=True, **args):
        """Send command 'cmd' with the given arguments (None values are left out)."""
        req = {"v": PROTOCOL_VERSION, "seq": next_seq(), "cmd": cmd}
        for key, value in args.items():
            if value is not None:
                req[key] = value
        return self.transact(req, tries=tries, check=check)

    def raw(self, req, check=True):
        """Send an arbitrary request dict. "seq" is added if absent (an explicit seq is kept)."""
        if not isinstance(req, dict):
            raise TypeError("raw() needs a dict")
        req = dict(req)
        if "seq" not in req:
            req["seq"] = next_seq()
        return self.transact(req, check=check)

    # ----------------------------------------------------------------- commands

    def discover_one(self):
        """The discover fields of this board (sent to the command port)."""
        return self.request("discover")

    def status(self):
        return self.request("status")

    def selftest(self):
        return self.request("selftest")

    def gpio_get(self, pin=None):
        """All pins (result key 'pins') or, with pin, one pin object at top level."""
        return self.request("gpio_get", pin=pin)

    def gpio_mode(self, pin, mode, pull=None, od=None, value=None):
        return self.request("gpio_mode", pin=pin, mode=mode, pull=pull,
                            od=None if od is None else bool(od),
                            value=None if value is None else to_bit(value))

    def gpio_set(self, pin, value):
        return self.request("gpio_set", pin=pin, value=to_bit(value))

    def adc_read(self, pin=None, samples=None):
        return self.request("adc_read", pin=pin, samples=None if samples is None else int(samples))

    def led(self, led, mode):
        """led: 1 (green D8) or 2 (yellow D9), also 'green'/'yellow'; mode: auto|on|off|blink."""
        names = {"green": 1, "yellow": 2}
        led = names.get(str(led).lower(), led)
        return self.request("led", led=int(led), mode=mode)

    def identify(self, seconds=None):
        return self.request("identify", seconds=None if seconds is None else int(seconds))

    def reboot(self, delay_ms=None):
        return self.request("reboot", delay_ms=None if delay_ms is None else int(delay_ms))

    def config_get(self):
        return self.request("config_get")

    def config_set(self, **kw):
        """Keywords (all optional): ip_mode ('dhcp'|'static'), ip, mask, gw, name, apply (bool)."""
        allowed = ("ip_mode", "ip", "mask", "gw", "name", "apply")
        unknown = [k for k in kw if k not in allowed]
        if unknown:
            raise TypeError("config_set: unknown argument(s) %s (allowed: %s)"
                            % (", ".join(unknown), ", ".join(allowed)))
        if kw.get("apply") is not None:
            kw["apply"] = bool(kw["apply"])
        return self.request("config_set", **kw)

    def config_reset(self):
        return self.request("config_reset")

    def i2c_scan(self):
        return self.request("i2c_scan")

    def i2c_xfer(self, addr, write=None, read=None):
        """Write then (repeated-start) read. addr: int or '0x48'; write: bytes, int list or hex string.
        Sent exactly once (no automatic retry), as the protocol requires."""
        if write is None and read is None:
            raise ValueError("i2c_xfer needs write data, a read count, or both")
        addr = int(addr, 0) if isinstance(addr, str) else int(addr)
        return self.request("i2c_xfer", tries=1, addr=addr,
                            write=None if write is None else to_hex(write),
                            read=None if read is None else int(read))


# --------------------------------------------------------------------------- discovery and events

def discover(timeout=1.0, bcast=LIMITED_BROADCAST, port=DISCOVERY_PORT, resend=True):
    """Broadcast a discover request and collect answers for 'timeout' seconds.

    bcast: '255.255.255.255' (default), a subnet broadcast such as '192.168.1.255',
    a comma-separated list, or 'auto' (see broadcast_addresses()).
    Returns a list of discover dicts, one per MAC, in arrival order. Each dict also has
    '_src' = the IP address the answer came from.
    """
    targets = broadcast_addresses(bcast)
    seq = next_seq()
    data = encode_request({"v": PROTOCOL_VERSION, "cmd": "discover", "seq": seq})
    found = {}
    sock = _udp_socket(broadcast=True)

    def send_all():
        errors = []
        for addr in targets:
            try:
                sock.sendto(data, (addr, int(port)))
            except OSError as exc:
                errors.append("%s: %s" % (addr, exc))
        return errors

    try:
        errors = send_all()
        if len(errors) == len(targets):
            raise PicEthError("discovery request could not be sent (%s)" % "; ".join(errors))
        start = time.monotonic()
        deadline = start + float(timeout)
        resend_at = start + min(0.3, float(timeout) / 3.0) if resend else None   # one repeat against loss
        while True:
            now = time.monotonic()
            if resend_at is not None and now >= resend_at:
                send_all()
                resend_at = None
            remaining = deadline - now
            if remaining <= 0:
                break
            wait = remaining if resend_at is None else min(remaining, resend_at - now)
            got = _recv(sock, wait)
            if not got:
                continue
            msg = decode_message(got[0])
            if not msg or "event" in msg or msg.get("cmd") != "discover" or msg.get("ok") is False:
                continue
            if msg.get("seq", 0) not in (seq, 0):
                continue
            try:
                key = normalize_mac(msg.get("mac", ""))
            except ValueError:
                continue
            if key not in found:
                msg["_src"] = got[1][0]
                found[key] = msg
    finally:
        sock.close()
    return list(found.values())


def listen_events(callback, port=DISCOVERY_PORT, stop=None, bind=""):
    """Receive board events (hello, button) and call callback(event_dict) for each.

    Binds UDP bind:port with SO_REUSEADDR (raises OSError at once if that fails).
    Runs until 'stop' (a threading.Event) is set, or forever if stop is None
    (Ctrl-C raises KeyboardInterrupt within 0.5 s). Each event dict gets '_src'.
    """
    sock = _udp_socket(bind=(bind, int(port)), reuse=True)
    try:
        while stop is None or not stop.is_set():
            got = _recv(sock, 0.5)
            if not got:
                continue
            msg = decode_message(got[0])
            if msg is None or "event" not in msg:
                continue
            msg["_src"] = got[1][0]
            callback(msg)
    finally:
        sock.close()


# --------------------------------------------------------------------------- text formatting (also used by the GUI)

def fmt_uptime(seconds):
    """93784 -> '1 d 02:03:04'."""
    try:
        sec = int(seconds)
    except (TypeError, ValueError):
        return "-"
    days, sec = divmod(sec, 86400)
    hours, sec = divmod(sec, 3600)
    minutes, sec = divmod(sec, 60)
    return ("%d d " % days if days else "") + "%02d:%02d:%02d" % (hours, minutes, sec)


def _v(value, default="-"):
    return default if value is None or value == "" else value


def selftest_summary(st):
    """Text for a selftest object/response: 'PASS (mask 0x80, failed: config)'."""
    if not isinstance(st, dict):
        return "-"
    text = "PASS" if st.get("pass") else "FAIL"
    if st.get("mask") is not None:
        text += "  (mask 0x%02x" % int(st.get("mask") or 0)
        fails = st.get("fail")
        if fails is None and isinstance(st.get("tests"), list):
            fails = [t.get("name") for t in st["tests"] if not t.get("pass")]
        text += ", failed: %s)" % ", ".join(str(f) for f in fails) if fails else ")"
    return text


def status_fields(st):
    """A status (or discover) response as a list of (label, text) pairs."""
    rows = []
    board = "%s  hw %s  fw %s" % (_v(st.get("board")), _v(st.get("hw")), _v(st.get("fw")))
    if st.get("build"):
        board += "  (build %s)" % st["build"]
    rows.append(("Board", board))
    rows.append(("Name", _v(st.get("name"))))
    mac = str(_v(st.get("mac")))
    if st.get("mac_src"):
        mac += "  (from %s)" % st["mac_src"]
    rows.append(("MAC", mac))
    rows.append(("IP address", "%s / %s  (%s)" % (_v(st.get("ip")), _v(st.get("mask")), _v(st.get("ip_mode")))))
    for key, label in (("gw", "Gateway"), ("dns", "DNS")):
        if key in st:
            rows.append((label, _v(st.get(key))))
    if "dhcp_server" in st:
        rows.append(("DHCP server", "%s  (lease %s s left)" % (_v(st.get("dhcp_server")), _v(st.get("lease_s"), 0))))
    if "cfg_mode" in st:
        rows.append(("Stored config", st["cfg_mode"]))
    link = "up" if st.get("link") else "down"
    if st.get("link") and st.get("speed"):
        link += ", %s Mbit/s %s duplex" % (st.get("speed"), _v(st.get("duplex")))
    rows.append(("Link", link))
    if "phy_id" in st or "phy_addr" in st:
        rows.append(("PHY", "addr %s, id %s" % (_v(st.get("phy_addr")), _v(st.get("phy_id")))))
    power = str(_v(st.get("power")))
    if "pwr_pin" in st:
        power += "  (PWR_SRC_POE = %s, detect %s)" % (st.get("pwr_pin"), "yes" if st.get("pwr_detect") else "no")
    rows.append(("Power", power))
    if "button" in st:
        rows.append(("Button SW2", "pressed" if st.get("button") else "released"))
    if "temp_c" in st:
        rows.append(("Die temperature", "n/a" if st["temp_c"] is None else "%.1f C" % float(st["temp_c"])))
    if "vdd_mv" in st:
        rows.append(("AVDD", "n/a" if st["vdd_mv"] is None else "%d mV" % int(st["vdd_mv"])))
    if "reset" in st:
        reset = str(st["reset"])
        if st["reset"] == "exception":
            reset += "  (ExcCode %s at EPC %s)" % (_v(st.get("exc_code")), _v(st.get("exc_epc")))
        rows.append(("Reset cause", reset))
    rows.append(("Uptime", "%s  (%s s)" % (fmt_uptime(st.get("uptime_s")), _v(st.get("uptime_s")))))
    if "selftest" in st:
        rows.append(("Self-test", selftest_summary(st["selftest"])))
    if isinstance(st.get("counters"), dict):
        c = st["counters"]
        keys = ("rx", "tx", "rx_drop", "rx_err", "cmds")
        rows.append(("Counters", "  ".join("%s %s" % (k, c[k]) for k in keys if k in c)))
    return rows


def config_fields(cfg):
    """A config_get / config_set / config_reset response as (label, text) pairs."""
    rows = [("Stored config", "valid" if cfg.get("valid") else "none (defaults in use)"),
            ("Mode", _v(cfg.get("cfg_mode"))),
            ("Static IP", _v(cfg.get("static_ip"))),
            ("Static mask", _v(cfg.get("static_mask"))),
            ("Static gateway", _v(cfg.get("static_gw"))),
            ("Name", _v(cfg.get("name")))]
    if "reboot_required" in cfg:
        rows.append(("Reboot required", "yes (or use --apply)" if cfg["reboot_required"] else "no"))
    return rows


BOARD_HEADERS = ("NAME", "IP", "MAC", "MODE", "LINK", "POWER", "FW", "UPTIME")
PIN_HEADERS = ("PIN", "POLE", "AN", "MODE", "PULL", "OD", "VALUE")   # POLE = J3/J4 terminal-block pole, e.g. J3.3
ADC_HEADERS = ("PIN", "CH", "RAW", "mV")
SELFTEST_HEADERS = ("BIT", "TEST", "CLASS", "RESULT", "DETAIL")


def board_row(d):
    return (_v(d.get("name")), _v(d.get("ip")), _v(d.get("mac")), _v(d.get("ip_mode")),
            "up" if d.get("link") else "down", _v(d.get("power")), _v(d.get("fw")), fmt_uptime(d.get("uptime_s")))


# Pin -> (terminal-block pole, analog channel), the same table as Fimware/src/bsp/hdr_io.c (k_pins).
# The firmware leaves "hdr" and "an" out of the all-pins gpio_get list (so it fits one Ethernet frame);
# the tables fill them from here.
PIN_MAP = {
    "RB0": ("J3.3", "AN0"), "RB1": ("J3.4", "AN1"), "RB2": ("J3.5", "AN2"), "RB3": ("J3.6", "AN3"),
    "RB4": ("J3.7", "AN4"), "RB5": ("J3.8", "AN45"), "RB8": ("J3.9", "AN48"), "RB9": ("J3.10", "AN49"),
    "RB10": ("J3.11", "AN5"), "RB11": ("J3.12", "AN6"), "RB12": ("J3.13", "AN7"),
    "RG6": ("J4.3", None), "RG7": ("J4.4", None), "RG8": ("J4.5", None), "RG9": ("J4.6", None),
    "RD9": ("J4.7", None), "RD10": ("J4.8", None), "RD2": ("J4.9", None), "RD3": ("J4.10", None),
    "RF3": ("J4.16", None),
}


def pin_row(p):
    pole, an = PIN_MAP.get(str(p.get("pin")).upper(), (None, None))
    hdr = p.get("hdr") if "hdr" in p else pole
    an = p.get("an") if "an" in p else an
    return (_v(p.get("pin")), _v(hdr), _v(an), _v(p.get("mode")), _v(p.get("pull")),
            "yes" if p.get("od") else "no", _v(p.get("value")))


def adc_row(a):
    return (_v(a.get("pin")), _v(a.get("ch")), _v(a.get("raw")), _v(a.get("mv")))


def selftest_row(t):
    return (_v(t.get("bit")), _v(t.get("name")), "info" if t.get("info") else "fault",
            "PASS" if t.get("pass") else "FAIL", _v(t.get("detail"), ""))


def format_table(headers, rows):
    """Aligned plain-text table with a dashed rule under the header."""
    rows = [[str(c) for c in r] for r in rows]
    widths = [len(h) for h in headers]
    for r in rows:
        widths = [max(w, len(c)) for w, c in zip(widths, r)]
    line = lambda cells: "  ".join(c.ljust(w) for c, w in zip(cells, widths)).rstrip()
    return "\n".join([line(headers), line(["-" * w for w in widths])] + [line(r) for r in rows])


def format_kv(pairs):
    """'Label : value' lines with aligned colons."""
    width = max([len(k) for k, _ in pairs] or [0])
    return "\n".join("%s : %s" % (k.ljust(width), v) for k, v in pairs)


def format_i2c_grid(found):
    """i2cdetect-style map of the 7-bit addresses 0x08..0x77."""
    found = set(int(a) for a in found)
    lines = ["    " + " ".join("%2x" % c for c in range(16))]
    for base in range(0, 0x80, 16):
        cells = []
        for addr in range(base, base + 16):
            if addr < 0x08 or addr > 0x77:
                cells.append("  ")
            else:
                cells.append("%02x" % addr if addr in found else "--")
        lines.append(("%02x: %s" % (base, " ".join(cells))).rstrip())
    return "\n".join(lines)


# --------------------------------------------------------------------------- command line

def _err(text):
    sys.stderr.write(text + "\n")
    sys.stderr.flush()


def _print_json(obj):
    print(json.dumps(obj, indent=2))


def _open_board(args):
    """Board selected by --mac, --board, or by discovery when exactly one board answers."""
    kw = dict(port=args.port, timeout=args.timeout, retries=args.retries)
    if args.mac:
        return Board.via_broadcast(args.mac, bcast=broadcast_addresses(args.bcast)[0], **kw)
    if args.board:
        return Board(args.board, **kw)
    boards = discover(timeout=1.0, bcast=args.bcast, port=args.disc_port)
    if not boards:
        raise BoardTimeout("no board answered the discovery broadcast; give --board IP or --mac MAC")
    if len(boards) > 1:
        _err(format_table(BOARD_HEADERS, [board_row(b) for b in boards]))
        raise UsageError("%d boards found, choose one with --board IP or --mac MAC" % len(boards))
    info = boards[0]
    _err("using %s at %s (%s)" % (info.get("name"), info.get("ip"), info.get("mac")))
    if info.get("ip") in (None, "", "0.0.0.0"):
        return Board.via_broadcast(info["mac"], bcast=broadcast_addresses(args.bcast)[0], **kw)
    return Board(info["ip"], **kw)


def _query(args, call, show):
    """Open the board, run call(board), print the response (raw JSON with --json) and return it."""
    with _open_board(args) as board:
        resp = call(board)
    if args.json:
        _print_json(resp)
    else:
        show(resp)
    return resp


def _run(args, call, show):
    _query(args, call, show)
    return EXIT_OK


def cmd_discover(args):
    boards = discover(timeout=args.wait, bcast=args.bcast, port=args.disc_port)
    if args.json:
        _print_json(boards)
    elif boards:
        print(format_table(BOARD_HEADERS, [board_row(b) for b in boards]))
    if not boards:
        _err("no board answered (wait %.1f s, broadcast %s, port %d). See README troubleshooting."
             % (args.wait, ",".join(broadcast_addresses(args.bcast)), args.disc_port))
        return EXIT_FAIL
    return EXIT_OK


def cmd_status(args):
    return _run(args, lambda b: b.status(), lambda r: print(format_kv(status_fields(r))))


def cmd_selftest(args):
    def show(r):
        print("Self-test: " + selftest_summary(r))
        print(format_table(SELFTEST_HEADERS, [selftest_row(t) for t in r.get("tests", [])]))
    resp = _query(args, lambda b: b.selftest(), show)
    return EXIT_OK if resp.get("pass") else EXIT_BOARD          # a failed self-test exits 1


def _show_pins(r):
    pins = r.get("pins") if isinstance(r.get("pins"), list) else [r]
    print(format_table(PIN_HEADERS, [pin_row(p) for p in pins]))


def cmd_gpio(args):
    if args.action == "get":
        return _run(args, lambda b: b.gpio_get(args.pin), _show_pins)
    if args.action == "mode":
        return _run(args, lambda b: b.gpio_mode(args.pin, args.mode, pull=args.pull,
                                                od=True if args.od else None, value=args.value), _show_pins)
    return _run(args, lambda b: b.gpio_set(args.pin, to_bit(args.value)), _show_pins)


def cmd_adc(args):
    def show(r):
        print("Vref %s mV, 12-bit (0..4095)" % _v(r.get("vref_mv")))
        if r.get("adc"):
            print(format_table(ADC_HEADERS, [adc_row(a) for a in r["adc"]]))
        else:
            print("No pin in analog mode (set one with: gpio mode PIN analog).")
    return _run(args, lambda b: b.adc_read(args.pin, args.samples), show)


def cmd_led(args):
    return _run(args, lambda b: b.led(args.led, args.mode),
                lambda r: print("LED %s (%s): %s" % (r.get("led"), LED_NAMES.get(r.get("led"), "?"), r.get("mode"))))


def cmd_identify(args):
    return _run(args, lambda b: b.identify(args.seconds),
                lambda r: print("Identify: both user LEDs alternate for %s s" % r.get("seconds")))


def cmd_reboot(args):
    return _run(args, lambda b: b.reboot(args.delay_ms),
                lambda r: print("Board reboots in %s ms" % r.get("delay_ms")))


def cmd_config(args):
    show = lambda r: print(format_kv(config_fields(r)))
    if args.action == "get":
        return _run(args, lambda b: b.config_get(), show)
    if args.action == "reset":
        return _run(args, lambda b: b.config_reset(), show)
    kw = {}
    if args.dhcp:
        kw["ip_mode"] = "dhcp"
    if args.static:
        kw["ip_mode"] = "static"
    for key in ("ip", "mask", "gw", "name"):
        if getattr(args, key) is not None:
            kw[key] = getattr(args, key)
    if args.apply:
        kw["apply"] = True
    if not kw:
        raise UsageError("config set: nothing to change (use --dhcp/--static, --ip, --mask, --gw, --name)")
    return _run(args, lambda b: b.config_set(**kw), show)


def cmd_i2c(args):
    if args.action == "scan":
        def show(r):
            found = r.get("found", [])
            print(format_i2c_grid(found))
            print("Found %d device(s): %s" % (len(found), " ".join("0x%02x" % a for a in found) or "-"))
            if any(0x50 <= a <= 0x57 for a in found):
                print("(0x50..0x57 = on-board 24AA02E48 MAC EEPROM)")
        return _run(args, lambda b: b.i2c_scan(), show)

    def show_xfer(r):
        data = str(r.get("data") or "")
        pretty = " ".join(data[i:i + 2] for i in range(0, len(data), 2)) or "-"
        print("I2C 0x%02x: wrote %s byte(s), read %d byte(s): %s"
              % (int(r.get("addr", 0)), r.get("written", 0), len(data) // 2, pretty))
    return _run(args, lambda b: b.i2c_xfer(args.addr, write=args.write, read=args.read), show_xfer)


def cmd_listen(args):
    state = {"n": 0, "end": time.monotonic() + args.duration if args.duration else None}
    stop = threading.Event()

    def on_event(evt):
        if args.json:
            print(json.dumps(evt))
        else:
            print("%s  %-6s  %-20s  %-15s  %s  (from %s)" % (time.strftime("%H:%M:%S"), evt.get("event"),
                  _v(evt.get("name")), _v(evt.get("ip")), _v(evt.get("mac")), evt.get("_src")))
        sys.stdout.flush()
        state["n"] += 1
        if args.count and state["n"] >= args.count:
            stop.set()

    def watchdog():
        while not stop.wait(0.2):
            if state["end"] is not None and time.monotonic() >= state["end"]:
                stop.set()

    threading.Thread(target=watchdog, daemon=True).start()
    if not args.json:
        _err("listening for board events on UDP %d (Ctrl-C to stop)" % args.listen_port)
    try:
        listen_events(on_event, port=args.listen_port, stop=stop)
    except KeyboardInterrupt:
        pass
    finally:
        stop.set()
    return EXIT_OK


def parse_raw(items):
    """raw arguments: one JSON object text, or 'cmd key=value ...' (values parsed as JSON when possible)."""
    text = " ".join(items).strip()
    if text.startswith("{"):
        req = json.loads(text)
        if not isinstance(req, dict):
            raise ValueError("raw request must be a JSON object")
        return req
    req = {}
    for item in items:
        if "=" not in item:
            req["cmd"] = item
            continue
        key, value = item.split("=", 1)
        try:
            req[key] = json.loads(value)
        except ValueError:
            req[key] = value          # plain text, e.g. pin=RB0 or addr=0x48
    return req


def cmd_raw(args):
    req = parse_raw(args.request)
    with _open_board(args) as board:
        resp = board.raw(req, check=False)
    _print_json(resp)
    return EXIT_OK if resp.get("ok", True) is not False else EXIT_BOARD


OPTION_DEFAULTS = dict(board=None, mac=None, port=COMMAND_PORT, disc_port=DISCOVERY_PORT, timeout=DEFAULT_TIMEOUT,
                       retries=DEFAULT_TRIES, bcast=LIMITED_BROADCAST, sim=False, json=False)

EPILOG = """examples:
  pic_eth.py discover                          find boards (broadcast)
  pic_eth.py --bcast 192.168.1.255 discover    several network adapters: use the subnet broadcast
  pic_eth.py -b 192.168.1.50 status
  pic_eth.py --mac 04:91:62:a1:b2:c3 status    board on another subnet (broadcast target mode)
  pic_eth.py gpio mode RB3 out --value 1       (one board on the network: selected automatically)
  pic_eth.py config set --static --ip 192.168.1.60 --mask 255.255.255.0 --gw 192.168.1.1 --apply
  pic_eth.py raw gpio_get pin=RB0              any request, as key=value pairs or one JSON object
  pic_eth.py --sim status                      talk to sim_board.py on this PC
exit codes: 0 ok, 1 board error (or failed self-test), 2 timeout / usage error"""


def build_parser():
    """argparse parser. Connection options are accepted before or after the command."""
    common = argparse.ArgumentParser(add_help=False)
    g = common.add_argument_group("connection and output options")
    S = argparse.SUPPRESS      # defaults are filled in later so both positions work
    g.add_argument("-b", "--board", metavar="IP", default=S, help="board IP address (default: discover)")
    g.add_argument("--mac", metavar="MAC", default=S, help="reach the board by MAC via broadcast target mode")
    g.add_argument("--port", type=int, default=S, help="command port (default %d)" % COMMAND_PORT)
    g.add_argument("--disc-port", type=int, default=S, help="discovery port (default %d)" % DISCOVERY_PORT)
    g.add_argument("--timeout", type=float, default=S, help="seconds per try (default %.1f)" % DEFAULT_TIMEOUT)
    g.add_argument("--retries", type=int, default=S, help="tries per command (default %d; i2c xfer: 1)" % DEFAULT_TRIES)
    g.add_argument("--bcast", metavar="ADDR", default=S,
                   help="broadcast address(es): 255.255.255.255 (default), e.g. 192.168.1.255, a,b list, or auto")
    g.add_argument("--sim", action="store_true", default=S,
                   help="use sim_board.py on this PC (= --bcast 127.0.0.1 --disc-port %d)" % SIM_DISCOVERY_PORT)
    g.add_argument("--json", action="store_true", default=S, help="print raw JSON responses")

    parser = argparse.ArgumentParser(prog="pic_eth.py", parents=[common], epilog=EPILOG,
                                     description="PIC_ETH board tool (UDP/JSON protocol v%d)" % PROTOCOL_VERSION,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--version", action="version", version="%(prog)s " + __version__)
    sub = parser.add_subparsers(dest="command", metavar="COMMAND")
    sub.required = True

    def add(container, name, text, func=None):
        p = container.add_parser(name, help=text, description=text, parents=[common])
        if func:
            p.set_defaults(func=func)
        return p

    def actions(p):
        s = p.add_subparsers(dest="action", metavar="ACTION")
        s.required = True
        return s

    p = add(sub, "discover", "find boards on the network", cmd_discover)
    p.add_argument("--wait", type=float, default=1.0, help="seconds to collect answers (default 1.0)")
    add(sub, "status", "full board status", cmd_status)
    add(sub, "selftest", "run the self-test now", cmd_selftest)

    a = actions(add(sub, "gpio", "I/O pins on the J3/J4 terminal blocks", cmd_gpio))
    add(a, "get", "read all pins or one").add_argument("pin", nargs="?", help="pin name (RB0) or terminal-block pole (J3.3)")
    p = add(a, "mode", "set a pin mode")
    p.add_argument("pin")
    p.add_argument("mode", choices=GPIO_MODES)
    p.add_argument("--pull", choices=GPIO_PULLS, help="pull resistor (board default none)")
    p.add_argument("--od", action="store_true", help="open-drain output")
    p.add_argument("--value", type=int, choices=(0, 1), help="initial output level (board default 0)")
    p = add(a, "set", "set an output pin")
    p.add_argument("pin")
    p.add_argument("value", help="0/1, low/high, off/on")

    p = add(sub, "adc", "read analog pins", cmd_adc)
    p.add_argument("pin", nargs="?", help="pin, terminal-block pole (J3.3) or AN name; default all analog pins")
    p.add_argument("--samples", type=int, help="1..64 samples averaged (board default 4)")
    p = add(sub, "led", "set a user LED", cmd_led)
    p.add_argument("led", help="1 = green D8, 2 = yellow D9 (or green/yellow)")
    p.add_argument("mode", choices=LED_MODES)
    p = add(sub, "identify", "blink both LEDs to find the board", cmd_identify)
    p.add_argument("--seconds", type=int, help="1..60 (board default 10)")
    p = add(sub, "reboot", "software reset", cmd_reboot)
    p.add_argument("--delay-ms", type=int, help="100..5000 (board default 250)")

    a = actions(add(sub, "config", "stored network configuration", cmd_config))
    add(a, "get", "show the stored configuration")
    p = add(a, "set", "change the stored configuration")
    m = p.add_mutually_exclusive_group()
    m.add_argument("--dhcp", action="store_true", help="use DHCP")
    m.add_argument("--static", action="store_true", help="use the static address")
    p.add_argument("--ip")
    p.add_argument("--mask")
    p.add_argument("--gw")
    p.add_argument("--name", help="host name, 1..31 of A-Z a-z 0-9 -")
    p.add_argument("--apply", action="store_true", help="apply now instead of at the next reboot")
    add(a, "reset", "erase the stored configuration (DHCP, default name)")

    a = actions(add(sub, "i2c", "I2C5 bus on J3 poles 14/15", cmd_i2c))
    add(a, "scan", "probe addresses 0x08..0x77")
    p = add(a, "xfer", "write and/or read (sent once, never retried)")
    p.add_argument("addr", help="7-bit address, e.g. 0x48 or 72")
    p.add_argument("--write", metavar="HEX", help="bytes to write, e.g. 0a1b (max 32)")
    p.add_argument("--read", metavar="N", type=int, help="bytes to read (0..32)")

    p = add(sub, "listen", "print board events until Ctrl-C", cmd_listen)
    p.add_argument("--listen-port", type=int, default=DISCOVERY_PORT, help="UDP port (default %d)" % DISCOVERY_PORT)
    p.add_argument("--count", type=int, default=0, help="stop after N events")
    p.add_argument("--duration", type=float, default=0, help="stop after S seconds")
    p = add(sub, "raw", "send any request; prints the JSON response", cmd_raw)
    p.add_argument("request", nargs="+", help="'{\"cmd\":\"status\"}' or: cmd key=value ...")
    return parser


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)
    given = set(vars(args))
    for key, value in OPTION_DEFAULTS.items():
        if key not in given:
            setattr(args, key, value)
    if args.sim:
        if "bcast" not in given:
            args.bcast = "127.0.0.1"
        if "disc_port" not in given:
            args.disc_port = SIM_DISCOVERY_PORT
    if args.retries < 1 or args.timeout <= 0:
        parser.error("--retries must be >= 1 and --timeout > 0")
    try:
        return args.func(args)
    except BoardError as exc:
        if args.json:
            _print_json(exc.response)
        _err("board error: %s" % exc)
        return EXIT_BOARD
    except BoardTimeout as exc:
        _err("timeout: %s" % exc)
        _err("hint: check the IP and cable, allow UDP for Python in the firewall, "
             "use --bcast <subnet broadcast> with several adapters, or --mac MAC for a board on another subnet")
        return EXIT_FAIL
    except (PicEthError, ValueError, TypeError, OSError) as exc:
        _err("error: %s" % exc)
        return EXIT_FAIL
    except KeyboardInterrupt:
        _err("interrupted")
        return EXIT_FAIL


if __name__ == "__main__":
    sys.exit(main())
