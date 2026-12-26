#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
sim_board.py - PIC_ETH board simulator (UDP/JSON protocol v1), standard library only.

Lets pic_eth.py and the GUI be tried and tested without hardware.

Local mode (default, one PC, nothing leaves the loopback interface):
    commands 127.0.0.1:5000, discovery 127.0.0.1:30304, replies unicast, events -> 127.0.0.1:30303
    py tools\\sim_board.py
    py tools\\pic_eth.py --sim discover          (= --bcast 127.0.0.1 --disc-port 30304)
    py tools\\pic_eth.py -b 127.0.0.1 status
LAN mode (--lan, run it on a second PC): 0.0.0.0, ports 5000/30303, broadcast replies and events
like the real board.

Press Enter in this console to simulate a short press of SW2 (button event on board 1).
The pin map is the real board J3/J4 terminal-block map (same table as the firmware).
"""

import argparse
import json
import math
import os
import queue
import random
import re
import select
import socket
import sys
import threading
import time

# Same pin table as the firmware (Fimware/src/bsp/hdr_io.c)
PIN_MAP = [("RB0", "J3.3", "AN0"), ("RB1", "J3.4", "AN1"), ("RB2", "J3.5", "AN2"), ("RB3", "J3.6", "AN3"),
           ("RB4", "J3.7", "AN4"), ("RB5", "J3.8", "AN45"), ("RB8", "J3.9", "AN48"), ("RB9", "J3.10", "AN49"),
           ("RB10", "J3.11", "AN5"), ("RB11", "J3.12", "AN6"), ("RB12", "J3.13", "AN7"),
           ("RG6", "J4.3", None), ("RG7", "J4.4", None), ("RG8", "J4.5", None), ("RG9", "J4.6", None),
           ("RD9", "J4.7", None), ("RD10", "J4.8", None), ("RD2", "J4.9", None), ("RD3", "J4.10", None),
           ("RF3", "J4.16", None)]
ADC_BASE_MV = {"AN0": 1650, "AN1": 3300, "AN2": 0, "AN3": 1200, "AN4": 2500, "AN45": 600, "AN48": 2900,
               "AN49": 150, "AN5": 820, "AN6": 1980, "AN7": 400}
TESTS = [("clock", False), ("sosc", False), ("eeprom_mac", False), ("phy_id", False),
         ("link", True), ("adc_vref", False), ("temp", False), ("config", True)]
NAME_RE = re.compile(r"^[A-Za-z0-9](?:[A-Za-z0-9-]{0,29}[A-Za-z0-9])?$")
MAX_RESPONSE = 1472                     # one Ethernet frame (firmware RESP_MAX)


class SimError(Exception):
    def __init__(self, err, msg):
        Exception.__init__(self, msg)
        self.err, self.msg = err, msg


def log(text):
    print("%s %s" % (time.strftime("%H:%M:%S"), text))
    sys.stdout.flush()


def ip_ok(text):
    parts = str(text).split(".")
    return len(parts) == 4 and all(p.isdigit() and int(p) <= 255 for p in parts)


def ip_int(text):
    a, b, c, d = (int(p) for p in text.split("."))
    return (a << 24) | (b << 16) | (c << 8) | d


def need_int(req, key, lo, hi, default=None, allow_hex=False):
    """Integer argument check (bool is not an int here); hex string only where the spec allows it."""
    if key not in req or req[key] is None:
        if default is None:
            raise SimError("missing_arg", "%s required" % key)
        return default
    val = req[key]
    if allow_hex and isinstance(val, str) and val.lower().startswith("0x"):
        try:
            val = int(val, 16)
        except ValueError:
            raise SimError("bad_arg", "%s: bad hex" % key)
    if isinstance(val, bool) or not isinstance(val, int) or not lo <= val <= hi:
        raise SimError("bad_arg", "%s must be %d..%d" % (key, lo, hi))
    return val


def need_choice(req, key, choices, default=None):
    val = req.get(key)
    val = default if val is None else val
    if val is None:
        raise SimError("missing_arg", "%s required" % key)
    if val not in choices:
        raise SimError("bad_arg", "%s must be one of %s" % (key, "|".join(choices)))
    return val


class SimBoard(object):
    """State and command handlers of one simulated board."""

    def __init__(self, sim, index, ip, mac):
        self.sim, self.index, self.ip, self.mac = sim, index, ip, mac
        self.default_name = "pic-eth-" + mac.replace(":", "")[6:]
        self.boot("por")

    # ----------------------------------------------------------------- state
    def boot(self, reason):
        self.t0 = time.monotonic()
        self.reset = reason
        self.counters = dict(rx=0, tx=0, rx_drop=0, rx_err=0, cmds=0)
        self.pins = dict((n, dict(pin=n, hdr=h, an=a, mode="analog" if a else "in", pull="none", od=False, out=0))
                         for n, h, a in PIN_MAP)
        self.leds = {1: "auto", 2: "auto"}
        self.cache = None                       # (src, seq, time, payload) of the last response
        self.button_until = 0.0
        self.eeprom_ptr = 0
        self.cfg = self.sim.load_config(self.mac) or self.default_cfg()
        self.run_mode = self.cfg["cfg_mode"]    # network mode in use until the next apply/reboot
        self.vdd = 3297 + random.randint(-6, 6)

    def default_cfg(self):
        return dict(valid=False, cfg_mode="dhcp", static_ip="0.0.0.0", static_mask="0.0.0.0",
                    static_gw="0.0.0.0", name=self.default_name)

    def uptime(self):
        return int(time.monotonic() - self.t0)

    def lookup(self, req, key="pin"):
        name = req.get(key)
        if name is None:
            raise SimError("missing_arg", "%s required" % key)
        for p in self.pins.values():           # pin name, terminal-block pole or AN name, any case
            if str(name).upper() in (p["pin"].upper(), p["hdr"].upper(), (p["an"] or "-").upper()):
                return p
        raise SimError("bad_pin", "unknown pin %s" % name)

    def pin_obj(self, p):
        if p["mode"] == "analog":
            value = None
        elif p["mode"] == "out":
            value = p["out"]
        else:                                   # input: pulls decide, floating inputs read a fixed level
            value = 1 if p["pull"] == "up" else 0 if p["pull"] == "down" else len(p["pin"]) % 2
        return dict(pin=p["pin"], hdr=p["hdr"], an=p["an"], mode=p["mode"], pull=p["pull"], od=p["od"], value=value)

    def discover_fields(self):
        static = self.run_mode == "static"
        return dict(board="PIC_ETH", hw="B", fw="1.0.1", name=self.cfg["name"], mac=self.mac, ip=self.ip,
                    mask=self.cfg["static_mask"] if static else "255.255.255.0",
                    ip_mode=self.run_mode, link=True, power="poe" if self.index % 2 else "usb",
                    uptime_s=self.uptime())

    def selftest_result(self):
        tests, mask = [], 0
        details = {"clock": "SYSCLK 200.00 MHz (+0.01 %)", "sosc": "32768 Hz", "eeprom_mac": self.mac,
                   "phy_id": "0007:c131 at addr 0", "link": "100 Mbit/s full", "adc_vref": "AVDD %d mV" % self.vdd,
                   "temp": "%.1f C" % self.temp(), "config": "stored" if self.cfg["valid"] else "defaults in use"}
        for bit, (name, info) in enumerate(TESTS):
            ok = name not in self.sim.args.fail and (name != "config" or self.cfg["valid"])
            mask |= 0 if ok else 1 << bit
            tests.append(dict(name=name, bit=bit, **{"pass": ok, "info": info, "detail": details[name]}))
        ok_all = all(t["pass"] for t in tests if not t["info"])
        return dict(tests=tests, mask=mask, **{"pass": ok_all})

    def temp(self):
        return round(31.0 + 2.0 * math.sin(time.time() / 60.0), 1)

    # ----------------------------------------------------------------- commands
    def c_discover(self, req):
        return self.discover_fields()

    def c_status(self, req):
        st = self.selftest_result()
        gw = ".".join(self.ip.split(".")[:3] + ["1"])
        res = self.discover_fields()
        res.update(build="Dec  1 2026 12:00:00", mac_src="eeprom",
                   gw=self.cfg["static_gw"] if self.run_mode == "static" else gw, dns=gw,
                   dhcp_server=gw if self.run_mode == "dhcp" else "0.0.0.0",
                   lease_s=86400 - self.uptime() % 86400 if self.run_mode == "dhcp" else 0,
                   cfg_mode=self.cfg["cfg_mode"], speed=100, duplex="full", phy_addr=0, phy_id="0007:c131",
                   pwr_pin=1 if self.index % 2 else 0, pwr_detect=True,
                   button=1 if time.monotonic() < self.button_until else 0, temp_c=self.temp(), vdd_mv=self.vdd,
                   reset=self.reset, counters=dict(self.counters), sysclk_hz=200001200, wdt=True,
                   leds=[self.leds[1], self.leds[2]],
                   selftest={"pass": st["pass"], "mask": st["mask"],
                             "fail": [t["name"] for t in st["tests"] if not t["pass"]]})
        return res

    def c_selftest(self, req):
        time.sleep(0.15)                        # the real test takes about 150 ms
        return self.selftest_result()

    def c_gpio_get(self, req):
        if req.get("pin") is not None:
            return self.pin_obj(self.lookup(req))
        pins = [self.pin_obj(self.pins[n]) for n, _h, _a in PIN_MAP]
        # Like the firmware: the list leaves out hdr/an so it fits one Ethernet frame
        pins = [dict((k, v) for k, v in p.items() if k not in ("hdr", "an")) for p in pins]
        return dict(pins=pins)

    def c_gpio_mode(self, req):
        p = self.lookup(req)
        mode = need_choice(req, "mode", ("in", "out", "analog"))
        pull = need_choice(req, "pull", ("none", "up", "down"), "none")
        od = req.get("od", False)
        if not isinstance(od, bool) or (od and mode != "out"):
            raise SimError("bad_arg", "od must be a bool and is only valid for mode out")
        if mode == "analog" and not p["an"]:
            raise SimError("bad_arg", "%s has no analog channel" % p["pin"])
        value = req.get("value", 0)
        if value not in (0, 1):                 # 0/1 or true/false
            raise SimError("bad_arg", "value must be 0 or 1")
        p.update(mode=mode, pull=pull, od=od, out=int(value) if mode == "out" else p["out"])
        return self.pin_obj(p)

    def c_gpio_set(self, req):
        p = self.lookup(req)
        if "value" not in req:
            raise SimError("missing_arg", "value required")
        if req["value"] not in (0, 1):          # 0/1/true/false (True == 1 in Python)
            raise SimError("bad_arg", "value must be 0/1 or true/false")
        if p["mode"] != "out":
            raise SimError("pin_mode", "%s is not an output" % p["pin"])
        p["out"] = int(req["value"])
        return self.pin_obj(p)

    def c_adc_read(self, req):
        samples = need_int(req, "samples", 1, 64, default=4)
        if req.get("pin") is not None:
            p = self.lookup(req)
            if p["mode"] != "analog":
                raise SimError("pin_mode", "%s is not in analog mode" % p["pin"])
            pins = [p]
        else:
            pins = [self.pins[n] for n, h, _a in PIN_MAP if h.startswith("J3.") and self.pins[n]["mode"] == "analog"]
        out = []
        for p in pins:
            base = ADC_BASE_MV.get(p["an"], 1000)
            mv = base + (60 * math.sin(time.time() / 5.0 + len(p["an"])) if 0 < base < 3300 else 0)
            mv += random.gauss(0, 4.0 / math.sqrt(samples))
            raw = max(0, min(4095, int(round(mv * 4095.0 / self.vdd))))
            out.append(dict(pin=p["pin"], ch=p["an"], raw=raw, mv=int(round(raw * self.vdd / 4095.0))))
        return dict(vref_mv=self.vdd, adc=out)

    def c_led(self, req):
        led = need_int(req, "led", 1, 2)
        self.leds[led] = need_choice(req, "mode", ("auto", "on", "off", "blink"))
        return dict(led=led, mode=self.leds[led])

    def c_identify(self, req):
        seconds = need_int(req, "seconds", 1, 60, default=10)
        log("board %d: identify, LEDs alternate for %d s" % (self.index, seconds))
        return dict(seconds=seconds)

    def c_reboot(self, req):
        delay = need_int(req, "delay_ms", 100, 5000, default=250)
        self.sim.later(delay / 1000.0, self.do_reboot)
        return dict(delay_ms=delay)

    def do_reboot(self):
        log("board %d: software reset" % self.index)
        self.boot("sw")
        self.sim.event(self, "hello")

    def c_config_get(self, req):
        return dict(self.cfg)

    def c_config_set(self, req):
        new = dict(self.cfg)
        if "ip_mode" in req:
            new["cfg_mode"] = need_choice(req, "ip_mode", ("dhcp", "static"))
        for key, field in (("ip", "static_ip"), ("mask", "static_mask"), ("gw", "static_gw")):
            if key in req:
                if not isinstance(req[key], str) or not ip_ok(req[key]):
                    raise SimError("bad_arg", "%s must be a dotted IPv4 address" % key)
                new[field] = req[key]
        if "name" in req:
            if not isinstance(req["name"], str) or not NAME_RE.match(req["name"]):
                raise SimError("bad_arg", "name: 1..31 of [A-Za-z0-9-], no leading/trailing '-'")
            new["name"] = req["name"]
        apply = req.get("apply", False)
        if not isinstance(apply, bool):
            raise SimError("bad_arg", "apply must be true or false")
        if new["cfg_mode"] == "static":
            ip, inv = ip_int(new["static_ip"]), (~ip_int(new["static_mask"])) & 0xFFFFFFFF
            first = ip >> 24
            if ip == 0 or first in (0, 127) or first >= 224:
                raise SimError("bad_arg", "static mode needs a valid unicast ip")
            if inv == 0xFFFFFFFF or inv & (inv + 1):
                raise SimError("bad_arg", "static mode needs a contiguous mask")
        changed = any(new[k] != self.cfg[k] for k in new if k != "valid")
        new["valid"] = True
        self.cfg = new
        self.sim.save_config(self.mac, new)
        if apply:
            self.run_mode = new["cfg_mode"]
            log("board %d: config applied (simulated: reported mode %s, sockets stay on %s)"
                % (self.index, new["cfg_mode"], self.ip))
        res = dict(new)
        res["reboot_required"] = bool(changed and not apply)
        return res

    def c_config_reset(self, req):
        changed = self.cfg != self.default_cfg()
        self.cfg = self.default_cfg()
        self.sim.save_config(self.mac, None)
        res = dict(self.cfg)
        res["reboot_required"] = changed
        return res

    def c_i2c_scan(self, req):
        return dict(found=[0x48] + list(range(0x50, 0x58)))

    def c_i2c_xfer(self, req):
        addr = need_int(req, "addr", 8, 119, allow_hex=True)
        write, nread = req.get("write"), need_int(req, "read", 0, 32, default=0)
        if write is None and "read" not in req:
            raise SimError("missing_arg", "write and/or read required")
        if write is not None and (not isinstance(write, str) or len(write) % 2 or len(write) > 64
                                  or not re.match(r"^[0-9a-fA-F]*$", write)):
            raise SimError("bad_arg", "write: hex string, up to 32 bytes")
        data = bytes.fromhex(write or "")
        if 0x50 <= addr <= 0x57 and len(data) > 1:    # firmware: only a 1-byte address pointer write
            raise SimError("protected", "0x50..0x57 is the on-board MAC/settings EEPROM")
        if addr == 0x48:                         # TMP102-like sensor: pointer register + 16-bit registers
            regs = {0: int(self.temp() * 16) << 4, 1: 0x60A0, 2: 0x4B00, 3: 0x5000}
            ptr = data[0] & 3 if data else 0
            word = regs[ptr].to_bytes(2, "big")
            out = bytes(word[i % 2] for i in range(nread))
        elif 0x50 <= addr <= 0x57:               # 24AA02E48 current-address read, EUI-48 at 0xFA
            eeprom = bytearray(b"\xff" * 250) + bytes.fromhex(self.mac.replace(":", ""))
            if data:
                self.eeprom_ptr = data[0]
            out = bytes(eeprom[(self.eeprom_ptr + i) % 256] for i in range(nread))
            self.eeprom_ptr = (self.eeprom_ptr + nread) % 256
        else:
            raise SimError("i2c_nack", "no ACK from 0x%02x" % addr)
        return dict(addr=addr, written=len(data), data=out.hex())

    def c_sim_button(self, req):
        """Simulator only: behave as if SW2 was pressed."""
        self.press_button()
        return {}

    def press_button(self):
        self.button_until = time.monotonic() + 0.3
        self.sim.event(self, "button")

    # ----------------------------------------------------------------- request handling
    def handle(self, data, src):
        """Return (response, executed, targeted); response is None when the request must be ignored."""
        self.counters["rx"] += 1
        text = data.decode("utf-8", "replace")
        try:
            req = json.loads(text)
            if not isinstance(req, dict) or "\\u" in text or len(req) > 16:
                raise ValueError
            for val in req.values():
                if isinstance(val, (dict, list, float)) or (isinstance(val, str) and len(val) > 64):
                    raise ValueError
        except ValueError:
            self.counters["rx_err"] += 1
            return dict(v=1, seq=0, cmd="", ok=False, err="bad_json", msg="malformed request"), True, False
        target = req.get("target")
        if target is not None and str(target).lower() != self.mac:
            return None, False, True             # for another board
        seq = req.get("seq", 0)
        if not isinstance(seq, int) or isinstance(seq, bool) or not 0 <= seq <= 2147483647:
            seq = 0
        now = time.monotonic()
        if seq and self.cache and self.cache[0] == src and self.cache[1] == seq and now - self.cache[2] < 3.0:
            log("board %d: duplicate seq %d from %s:%d, cached response re-sent" % (self.index, seq, src[0], src[1]))
            return self.cache[3], False, target is not None
        cmd = req.get("cmd")
        resp = {"v": 1, "seq": seq, "cmd": cmd if isinstance(cmd, str) else ""}
        try:
            if req.get("v", 1) != 1:
                raise SimError("version", "protocol version 1 only")
            if not isinstance(cmd, str):
                raise SimError("missing_arg", "cmd required")
            handler = getattr(self, "c_" + cmd, None)
            if handler is None:
                raise SimError("unknown_cmd", "unknown command %s" % cmd)
            result = handler(req)
            resp["ok"] = True
            resp.update(result)
        except SimError as exc:
            resp.update(ok=False, err=exc.err, msg=exc.msg)
        self.counters["cmds"] += 1
        self.cache = (src, seq, now, resp)
        if not self.sim.args.quiet:
            log("board %d: %s seq=%s from %s:%d -> %s" % (self.index, cmd, seq, src[0], src[1],
                                                         "ok" if resp["ok"] else resp.get("err")))
        return resp, True, target is not None


class Simulator(object):
    """Sockets, timers and events for one or more simulated boards."""

    def __init__(self, args):
        self.args = args
        self.timers = []
        self.keys = queue.Queue()
        self.cfg_store = {}
        if args.config_file and os.path.exists(args.config_file):
            with open(args.config_file) as fh:
                self.cfg_store = json.load(fh)
        base = int(args.mac.replace(":", "").replace("-", ""), 16)
        self.boards = []
        for i in range(args.boards):
            mac = ":".join(re.findall("..", "%012x" % (base + i)))
            ip = args.ip or (args.host if args.host != "0.0.0.0" else self.lan_ip())
            if args.boards > 1:                  # 127.0.0.1, 127.0.0.2, ... (local mode only)
                ip = "127.0.0.%d" % (i + 1)
            board = SimBoard(self, i + 1, ip, mac)
            board.sock = self.udp(ip if args.boards > 1 else args.host, args.port)
            self.boards.append(board)
        self.disc = self.udp(args.host, args.disc_port)

    @staticmethod
    def lan_ip():
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            s.connect(("10.255.255.255", 1))     # no packet is sent; picks the outgoing interface
            return s.getsockname()[0]
        except OSError:
            return "127.0.0.1"
        finally:
            s.close()

    @staticmethod
    def udp(host, port):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        s.bind((host, port))
        return s

    def load_config(self, mac):
        return dict(self.cfg_store[mac]) if mac in self.cfg_store else None

    def save_config(self, mac, cfg):
        if cfg is None:
            self.cfg_store.pop(mac, None)
        else:
            self.cfg_store[mac] = dict(cfg)
        if self.args.config_file:
            with open(self.args.config_file, "w") as fh:
                json.dump(self.cfg_store, fh, indent=2)

    def later(self, delay, func):
        self.timers.append((time.monotonic() + delay, func))

    def send(self, sock, payload, addr, broadcast):
        """Send a response; 'broadcast' replies go to --reply-bcast unless --unicast."""
        data = json.dumps(payload, separators=(",", ":")).encode()
        if len(data) > MAX_RESPONSE:
            log("WARNING: %s response is %d bytes, above the %d byte limit of the spec"
                % (payload.get("cmd") or payload.get("event"), len(data), MAX_RESPONSE))
        dest = (self.args.reply_bcast, addr[1]) if broadcast and not self.args.unicast else addr
        try:
            sock.sendto(data, dest)
        except OSError as exc:
            log("send to %s:%d failed: %s" % (dest[0], dest[1], exc))

    def event(self, board, name):
        payload = {"v": 1, "event": name}
        payload.update(board.discover_fields())
        log("board %d: event %s -> %s:%d" % (board.index, name, self.args.event_host, self.args.event_port))
        self.send(self.disc, payload, (self.args.event_host, self.args.event_port), False)

    def on_command(self, board, data, src):
        resp, executed, targeted = board.handle(data, src)
        if resp is None:
            return
        if executed and self.args.drop_first:
            log("board %d: --drop-first: first reply for seq %s dropped" % (board.index, resp.get("seq")))
            return
        board.counters["tx"] += 1
        self.send(board.sock, resp, src, broadcast=targeted)   # target mode answers by broadcast

    def on_discover(self, data, src):
        try:
            req = json.loads(data.decode("utf-8", "replace"))
        except ValueError:
            return
        if not isinstance(req, dict) or req.get("cmd") != "discover":
            return
        for board in self.boards:
            if req.get("target") and str(req["target"]).lower() != board.mac:
                continue
            resp = {"v": 1, "seq": req.get("seq", 0) if isinstance(req.get("seq"), int) else 0,
                    "cmd": "discover", "ok": True}
            resp.update(board.discover_fields())
            self.send(self.disc, resp, src, broadcast=True)

    def stdin_reader(self):
        while True:
            line = sys.stdin.readline()
            if not line:
                return
            self.keys.put(line)

    def run(self):
        a = self.args
        for b in self.boards:
            log("board %d: %s  mac %s  commands %s:%d" % (b.index, b.cfg["name"], b.mac, b.ip, a.port))
        log("discovery on %s:%d, replies %s, events -> %s:%d"
            % (a.host, a.disc_port, "unicast" if a.unicast else "broadcast to " + a.reply_bcast,
               a.event_host, a.event_port))
        if sys.stdin and sys.stdin.isatty():
            threading.Thread(target=self.stdin_reader, daemon=True).start()
            log("press Enter to simulate a SW2 button press, Ctrl-C to quit")
        for b in self.boards:
            self.event(b, "hello")
        if a.button_every:
            self.later(a.button_every, self.periodic_button)
        socks = dict((b.sock, b) for b in self.boards)
        socks[self.disc] = None
        while True:
            now = time.monotonic()
            wait = min([t - now for t, _f in self.timers] + [0.2])
            ready = select.select(list(socks), [], [], max(0.0, wait))[0]
            for sock in ready:
                try:
                    data, src = sock.recvfrom(65535)
                except OSError:                  # e.g. Windows ICMP port-unreachable report
                    continue
                if socks[sock] is None:
                    self.on_discover(data, src)
                else:
                    self.on_command(socks[sock], data, src)
            now = time.monotonic()
            due = [t for t in self.timers if t[0] <= now]
            self.timers = [t for t in self.timers if t[0] > now]
            for _t, func in due:
                func()
            while not self.keys.empty():
                self.keys.get()
                self.boards[0].press_button()

    def periodic_button(self):
        self.boards[0].press_button()
        self.later(self.args.button_every, self.periodic_button)


def main(argv=None):
    p = argparse.ArgumentParser(description="PIC_ETH board simulator (protocol v1)")
    p.add_argument("--lan", action="store_true",
                   help="act like a real board on the LAN (0.0.0.0, 5000/30303, broadcast)")
    p.add_argument("--host", help="bind address (default 127.0.0.1, --lan: 0.0.0.0)")
    p.add_argument("--port", type=int, default=5000, help="command port (default 5000)")
    p.add_argument("--disc-port", type=int, help="discovery port (default 30304, --lan: 30303)")
    p.add_argument("--unicast", action="store_true", default=None, help="reply unicast (default in local mode)")
    p.add_argument("--broadcast", dest="unicast", action="store_false", help="reply with broadcasts like the board")
    p.add_argument("--reply-bcast", default="255.255.255.255", help="address used for broadcast replies")
    p.add_argument("--event-host", help="event destination (default 127.0.0.1, --lan: the reply broadcast)")
    p.add_argument("--event-port", type=int, default=30303, help="event destination port (default 30303)")
    p.add_argument("--boards", type=int, default=1, help="number of boards (several: 127.0.0.1, .2, ...)")
    p.add_argument("--mac", default="04:91:62:a1:b2:c3", help="MAC of board 1 (others count up)")
    p.add_argument("--ip", help="IP address to report (default: the bind address)")
    p.add_argument("--button-every", type=float, default=0, help="send a button event every S seconds")
    p.add_argument("--fail", action="append", default=[], help="make a self-test fail (e.g. --fail phy_id)")
    p.add_argument("--config-file", help="keep the stored config in this JSON file (default: memory only)")
    p.add_argument("--drop-first", action="store_true", help="drop the first reply of every command (tests retries)")
    p.add_argument("--gpio-compact", action="store_true", help=argparse.SUPPRESS)  # now always compact (as the firmware)
    p.add_argument("--quiet", action="store_true", help="do not log every command")
    args = p.parse_args(argv)
    args.host = args.host or ("0.0.0.0" if args.lan else "127.0.0.1")
    args.disc_port = args.disc_port or (30303 if args.lan else 30304)
    args.unicast = (not args.lan) if args.unicast is None else args.unicast
    args.event_host = args.event_host or (args.reply_bcast if args.lan else "127.0.0.1")
    if args.boards > 1 and not args.host.startswith("127."):
        p.error("--boards > 1 needs a 127.x bind address (local mode)")
    try:
        Simulator(args).run()
    except KeyboardInterrupt:
        log("simulator stopped")
    except OSError as exc:
        log("error: %s (port in use? try --port / --disc-port)" % exc)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
