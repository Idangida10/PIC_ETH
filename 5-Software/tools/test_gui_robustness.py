#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
test_gui_robustness.py - automated tests of the PIC_ETH GUI and library, no screen needed.

    py -B tools\\test_gui_robustness.py            (from the 5-Software folder; about 40 s)
    py -B tools\\test_gui_robustness.py -k Sim     (only the tests whose name contains "Sim")

What it covers:
- input checks (config, board address, broadcast, pin modes, I2C), reply checks (malformed JSON content),
  plain-language error texts, Overview tiles;
- the per-board worker queue (no overlapping requests, clear, stop), the not-answering back-off (2 -> 10 s),
  the event listener (garbage datagrams, busy port, restart), the settings file (corrupt file tolerated),
  window geometry restore, the single-instance lock;
- the transport interface of pic_eth.py (a fake transport, retries reuse the seq);
- against tools/sim_board.py on spare ports (5300 / 30354 / events 30353): a board that disappears is
  reported and found again when the simulator restarts;
- the whole window, created but never shown (withdrawn Tk root, dialogs replaced by stubs): find, connect,
  Overview tiles, Pins mode and ON/OFF, Analog, I2C, Self-test, Settings validation, simulator killed and
  restarted, garbage on the event port, request coalescing, an internal error, clean shutdown.
"""

import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
SOFTWARE = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(SOFTWARE, "GUI"))

import pic_eth  # noqa: E402
import pic_eth_gui as gui  # noqa: E402

SIM_PORT, SIM_DISC, SIM_EVENTS = 5300, 30354, 30353
SIM_MAC = "04:91:62:a1:b2:c3"


def free_udp_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def send_udp(port, data):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.sendto(data, ("127.0.0.1", port))
    s.close()


def wait_for(cond, timeout, step=0.02, pump=None):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if pump:
            pump()
        if cond():
            return True
        time.sleep(step)
    return cond()


class Sim(object):
    """tools/sim_board.py on spare ports, started and stopped by this test only."""

    def __init__(self):
        self.proc = None

    def start(self):
        self.proc = subprocess.Popen([sys.executable, "-B", os.path.join(HERE, "sim_board.py"), "--quiet",
                                      "--port", str(SIM_PORT), "--disc-port", str(SIM_DISC),
                                      "--event-port", str(SIM_EVENTS)],
                                     stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        board = pic_eth.Board("127.0.0.1", port=SIM_PORT, timeout=0.2, retries=1)
        ok = wait_for(lambda: self._answers(board), 5.0, step=0.1)
        board.close()
        if not ok:
            raise RuntimeError("simulator did not start")

    @staticmethod
    def _answers(board):
        try:
            board.status()
            return True
        except pic_eth.PicEthError:
            return False

    def stop(self):
        if self.proc is not None:
            self.proc.terminate()
            self.proc.wait(5)
            self.proc = None


# --------------------------------------------------------------------------- pure helpers

class TestValidation(unittest.TestCase):
    def test_config_rules(self):
        ok, err = gui.validate_config("static", "192.168.1.60", "255.255.255.0", "192.168.1.1", "lab-1")
        self.assertIsNone(err)
        self.assertEqual(ok, {"ip_mode": "static", "ip": "192.168.1.60", "mask": "255.255.255.0",
                              "gw": "192.168.1.1", "name": "lab-1"})
        ok, err = gui.validate_config("static", "192.168.001.060", "255.255.255.0", "", "")
        self.assertEqual((ok["ip"], ok["gw"]), ("192.168.1.60", "0.0.0.0"))      # canonical, empty gw = none
        bad = [("static", "", "255.255.255.0", "", "", "required"),
               ("static", "192.168.1.300", "255.255.255.0", "", "", "not a valid IPv4"),
               ("static", "192.168.1.60", "255.0.255.0", "", "", "contiguous"),
               ("static", "192.168.1.60", "255.255.255.255", "", "", "contiguous"),
               ("static", "192.168.1.0", "255.255.255.0", "", "", "network or broadcast"),
               ("static", "192.168.1.255", "255.255.255.0", "", "", "network or broadcast"),
               ("static", "127.0.0.5", "255.0.0.0", "", "", "cannot be used"),
               ("static", "224.0.0.5", "255.255.255.0", "", "", "cannot be used"),
               ("static", "192.168.1.60", "255.255.255.0", "192.168.2.1", "", "not a host in the board's subnet"),
               ("static", "192.168.1.60", "255.255.255.0", "192.168.1.60", "", "own address"),
               ("dhcp", "", "", "", "x" * 32, "at most 31"),
               ("dhcp", "", "", "", "lab_1", "use only"),
               ("dhcp", "", "", "", "-lab", "use only"),
               ("auto", "", "", "", "", "DHCP or Static")]
        for mode, ip, mask, gw, name, text in bad:
            kw, err = gui.validate_config(mode, ip, mask, gw, name)
            self.assertIsNone(kw, (mode, ip, mask, gw, name))
            self.assertIn(text, err)
        kw, err = gui.validate_config("dhcp", "garbage", "ignored", "x", "")
        self.assertEqual(kw, {"ip_mode": "dhcp"})                                  # static fields ignored

    def test_address_and_broadcast(self):
        self.assertEqual(gui.validate_board_address(" 192.168.1.50 "), ("192.168.1.50", None))
        self.assertEqual(gui.validate_board_address("pic-eth-a1b2c3.local")[0], "pic-eth-a1b2c3.local")
        for text in ("", "192.168.1", "300.1.1.1", "0.0.0.0", "255.255.255.255", "239.1.1.1", "a b", "-x"):
            self.assertIsNone(gui.validate_board_address(text)[0], text)
        self.assertEqual(gui.validate_bcast(""), (pic_eth.LIMITED_BROADCAST, None))
        self.assertEqual(gui.validate_bcast("AUTO, 192.168.1.255"), ("auto,192.168.1.255", None))
        self.assertIsNone(gui.validate_bcast("192.168.1.256")[0])

    def test_pin_modes(self):
        kw, err = gui.check_pin_mode({"pin": "RB0"}, "analog", "up", True, "1")
        self.assertEqual(kw, {"mode": "analog", "pull": None, "od": None, "value": None})
        kw, err = gui.check_pin_mode({"pin": "RG6"}, "analog", "none", False, "0")
        self.assertIn("no analog input", err)
        kw, err = gui.check_pin_mode({"pin": "RG6"}, "out", "none", True, 1)
        self.assertEqual(kw, {"mode": "out", "pull": "none", "od": True, "value": 1})
        self.assertIsNotNone(gui.check_pin_mode({"pin": "RG6"}, "out", "none", False, "2")[1])
        self.assertIsNotNone(gui.check_pin_mode({"pin": "RG6"}, "fast", "none", False, "0")[1])
        self.assertIsNotNone(gui.check_pin_mode({"pin": "RG6"}, "in", "sideways", False, "0")[1])

    def test_i2c(self):
        self.assertEqual(gui.validate_i2c("0x48", "00 1a", "2"), ({"addr": 0x48, "write": "001a", "read": 2}, None))
        self.assertEqual(gui.validate_i2c("72", "", "4")[0]["addr"], 72)
        for args, text in ((("0x07", "", "1"), "outside"), (("zz", "", "1"), "not a number"),
                           (("0x48", "0g", "1"), "hex"), (("0x48", "00" * 33, ""), "at most 32"),
                           (("0x48", "", "33"), "0..32"), (("0x48", "", ""), "Give bytes"),
                           (("0x50", "00 01", "1"), "write-protected")):
            kw, err = gui.validate_i2c(*args)
            self.assertIsNone(kw, args)
            self.assertIn(text, err)
        self.assertIsNone(gui.validate_i2c("0x50", "fa", "6")[1])          # 1-byte pointer write is allowed


class TestReplies(unittest.TestCase):
    def test_malformed_replies(self):
        for bad in (None, [], "x", 5):
            self.assertRaises(gui.ReplyError, gui.clean_pins, bad)
            self.assertRaises(gui.ReplyError, gui.status_rows, bad)
            self.assertRaises(gui.ReplyError, gui.overview_tiles, bad)
        self.assertRaises(gui.ReplyError, gui.clean_pins, {"pins": "nope"})
        self.assertRaises(gui.ReplyError, gui.clean_pins, {"ok": True})
        pins, dropped = gui.clean_pins({"pins": [{"pin": "RB0", "mode": "in"}, 7, {"mode": "out"}, {"pin": ""}]})
        self.assertEqual(([p["pin"] for p in pins], dropped), (["RB0"], 3))
        self.assertRaises(gui.ReplyError, gui.clean_pin, {"mode": "out"})
        entries, vref, dropped = gui.adc_entries({"vref_mv": 3300, "adc": [{"pin": "RB0", "ch": "AN0", "raw": 9999,
                                                                            "mv": 3300}, {"pin": "RB1", "raw": "x"},
                                                                           "junk"]})
        self.assertEqual((len(entries), entries[0]["raw"], vref, dropped), (1, 4095, "Vref 3300 mV", 2))
        rows, warning = gui.status_rows({"board": "PIC_ETH", "temp_c": "hot", "uptime_s": 5})
        self.assertTrue(rows)
        self.assertIsNotNone(warning)                       # odd value types: shown raw, not raised
        tests, passed, mask, dropped = gui.selftest_view({"pass": True, "mask": "x", "tests": [{"name": "clock"}, 3]})
        self.assertEqual((len(tests), passed, mask, dropped), (1, True, "mask ?", 1))

    def test_overview_tiles(self):
        st = {"power": "poe", "pwr_pin": 1, "vdd_mv": 3298, "temp_c": 29.3, "link": True, "speed": 100,
              "duplex": "full", "ip": "192.168.1.57", "mask": "255.255.255.0", "ip_mode": "dhcp", "uptime_s": 93784,
              "reset": "wdt", "selftest": {"pass": False, "mask": 3, "fail": ["clock", "sosc"]},
              "counters": {"rx": 4, "tx": 3, "rx_drop": 0, "rx_err": 1, "cmds": 3}}
        t = gui.overview_tiles(st)
        self.assertEqual(t["power"][0], "PoE")
        self.assertEqual(t["rail"][:1] + t["rail"][2:], ("3.298 V", "ok"))
        self.assertEqual(t["link"][0], "100 Mbit/s")
        self.assertEqual(t["ip"][1], "/24, DHCP")
        self.assertEqual((t["uptime"][0], t["uptime"][2]), ("1 d 02:03:04", "warn"))
        self.assertEqual((t["selftest"][0], t["selftest"][2]), ("FAIL", "bad"))
        self.assertIn("32.768 kHz crystal", t["selftest"][1])
        self.assertEqual(t["traffic"][2], "warn")
        empty = gui.overview_tiles({})
        self.assertEqual(empty["temp"][0], "n/a")

    def test_friendly_errors(self):
        err = pic_eth.BoardError({"ok": False, "err": "bad_pin", "msg": "unknown pin RZ9", "cmd": "gpio_get"})
        self.assertEqual(gui.friendly_error("Pins", err), "Pins: that pin does not exist on the board.")
        err = pic_eth.BoardError({"ok": False, "err": "bad_arg", "msg": "samples must be 1..64"})
        self.assertIn("samples must be 1..64", gui.friendly_error("Analog", err))
        self.assertIn("did not answer", gui.friendly_error("Status", pic_eth.BoardTimeout("x")))
        self.assertIn("log file", gui.friendly_error("X", KeyError("k")))
        self.assertNotIn("Traceback", gui.friendly_error("X", RuntimeError("boom")))
        self.assertTrue(gui.is_not_answering(pic_eth.BoardTimeout("x")))
        self.assertTrue(gui.is_not_answering(OSError(10051, "unreachable")))
        self.assertTrue(gui.is_not_answering(pic_eth.PicEthError("cannot send to 1.2.3.4:5000: x")))
        self.assertFalse(gui.is_not_answering(err))


# --------------------------------------------------------------------------- building blocks

class TestBuildingBlocks(unittest.TestCase):
    def test_health_backoff(self):
        h = gui.Health(2.0, 10.0)
        self.assertEqual((h.offline, h.interval()), (False, 2.0))
        self.assertTrue(h.failure(now=100.0))
        seq = [h.interval()]
        for _ in range(4):
            self.assertFalse(h.failure(now=101.0))
            seq.append(h.interval())
        self.assertEqual(seq, [4.0, 8.0, 10.0, 10.0, 10.0])
        self.assertEqual(h.success(now=112.5), 12.5)
        self.assertEqual((h.offline, h.interval(), h.success()), (False, 2.0, None))

    def test_worker_queue(self):
        import queue
        results = queue.Queue()
        spans, lock = [], threading.Lock()

        def job(name):
            def run():
                t0 = time.monotonic()
                time.sleep(0.03)
                with lock:
                    spans.append((name, t0, time.monotonic()))
                return name
            return run
        a, b = gui.Worker(results, "a"), gui.Worker(results, "b")
        for i in range(5):
            a.submit(job("a%d" % i), {"i": i})
            b.submit(job("b%d" % i), {"i": i})
        self.assertTrue(wait_for(lambda: results.qsize() == 10, 3))
        for prefix in "ab":
            mine = sorted((s for s in spans if s[0][0] == prefix), key=lambda s: s[1])
            self.assertEqual([s[0] for s in mine], ["%s%d" % (prefix, i) for i in range(5)])   # in order
            for first, second in zip(mine, mine[1:]):
                self.assertLessEqual(first[2], second[1] + 1e-6)                                # never overlap
        started = threading.Event()
        a.submit(lambda: (started.set(), time.sleep(0.2)), {"slow": 1})
        self.assertTrue(started.wait(2))
        for i in range(6):
            a.submit(lambda: None, {"i": i})
        self.assertEqual(len(a.clear()), 6)                       # queued jobs dropped (e.g. board changed)
        a.submit(lambda: 1 / 0, {"boom": 1})
        self.assertTrue(wait_for(lambda: results.qsize() >= 12, 2))
        items = [results.get() for _ in range(results.qsize())]
        self.assertTrue(any(i[2] is False and isinstance(i[3], ZeroDivisionError) for i in items))
        for w in (a, b):
            w.stop()
            w.join(2)
            self.assertFalse(w.alive())
        self.assertFalse(a.submit(lambda: None, {}))

    def test_event_listener(self):
        port = free_udp_port()
        events, states, texts = [], [], []
        lis = gui.EventListener(port, events.append, lambda s, t: (states.append(s), texts.append(t)),
                                bind="127.0.0.1", retry_s=0.3)
        lis.start()
        self.assertTrue(wait_for(lambda: lis.state == "listening", 3))
        for junk in (b"\x00\xff not json", b"[1, 2]", b'{"no_event": 1}', b"[" * 60000, b'{"event": 5}'):
            send_udp(port, junk)
        send_udp(port, json.dumps({"v": 1, "event": "button", "name": "b1", "mac": SIM_MAC}).encode())
        self.assertTrue(wait_for(lambda: events and lis.ignored == 5, 3), (events, lis.ignored))
        self.assertTrue(wait_for(lambda: any("5 datagram(s) ignored" in t for t in texts), 3), texts[-3:])
        self.assertEqual((events[0]["event"], events[0]["_src"]), ("button", "127.0.0.1"))
        lis.restart()
        self.assertTrue(wait_for(lambda: states.count("listening") >= 2, 3))
        send_udp(port, b'{"event": "hello", "mac": "x"}')
        self.assertTrue(wait_for(lambda: len(events) == 2, 3))
        lis.stop()
        lis.join(2)
        self.assertFalse(lis.alive())

    def test_event_listener_busy_port(self):
        port = free_udp_port()
        blocker = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        if hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
            blocker.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        blocker.bind(("", port))
        states = []
        lis = gui.EventListener(port, lambda e: None, lambda s, t: states.append(s), retry_s=0.3)
        lis.start()
        self.assertTrue(wait_for(lambda: "busy" in states, 3))
        blocker.close()
        self.assertTrue(wait_for(lambda: lis.state == "listening", 3))     # recovers by itself
        lis.stop()
        lis.join(2)

    def test_settings_file(self):
        folder = tempfile.mkdtemp(prefix="pic_eth_test_")
        try:
            path = os.path.join(folder, "sub", "gui_settings.json")
            self.assertEqual(gui.load_settings(path), {})
            data = {"version": 1, "geometry": "800x600+10+10", "profiles": {"net": {"selected": SIM_MAC}}}
            self.assertTrue(gui.save_settings(path, data))
            self.assertEqual(gui.load_settings(path), data)
            for corrupt in ("{not json", "[1, 2]", "\xff\xfe"):
                with open(path, "w", encoding="latin-1") as fh:
                    fh.write(corrupt)
                self.assertEqual(gui.load_settings(path), {})
                self.assertTrue(os.path.exists(path + ".bad"))
                self.assertFalse(os.path.exists(path))
            self.assertFalse(gui.save_settings(path, {"bad": object()}))
            self.assertEqual(gui.sget({"a": True}, "a", int, 3), 3)              # bool is not an int here
            self.assertEqual(gui.sget({"a": "x"}, "a", str, None), "x")
        finally:
            shutil.rmtree(folder, ignore_errors=True)

    def test_geometry(self):
        screen, min_size = (0, 0, 1920, 1080), (900, 600)
        self.assertEqual(gui.fit_geometry("1200x800+100+50", screen, min_size), "1200x800+100+50")
        self.assertEqual(gui.fit_geometry("1200x800+5000+50", screen, min_size), "1200x800")
        self.assertEqual(gui.fit_geometry("300x200+10+10", screen, min_size), "900x600+10+10")
        self.assertEqual(gui.fit_geometry("1200x800+-8+-8", screen, min_size), "1200x800+-8+-8")
        self.assertIsNone(gui.fit_geometry("garbage", screen, min_size))

    def test_single_instance(self):
        name = "Local\\PIC_ETH_test_%d" % os.getpid()
        self.assertTrue(gui.acquire_single_instance(name))
        self.assertFalse(gui.acquire_single_instance(name))        # a second copy is refused
        gui.release_single_instance()
        self.assertTrue(gui.acquire_single_instance(name))
        gui.release_single_instance()


class LoopTransport(pic_eth.Transport):
    """A fake link: answers every request itself (drops the first answer when asked)."""
    kind = "loop"

    def __init__(self, drop_first=False):
        self.sent, self.inbox, self.drop_first = [], [], drop_first

    def send(self, data):
        req = json.loads(data.decode())
        self.sent.append(req)
        if self.drop_first and len(self.sent) == 1:
            return
        resp = {"v": 1, "seq": req.get("seq", 0), "cmd": req.get("cmd"), "ok": True, "pin": req.get("pin")}
        self.inbox.append((json.dumps(resp).encode(), "loop"))

    def recv(self, timeout):
        if self.inbox:
            return self.inbox.pop(0)
        time.sleep(min(timeout, 0.01))
        return None

    def describe(self):
        return "LOOP"


class SilentTransport(LoopTransport):
    """A link where nothing ever answers."""

    def send(self, data):
        self.sent.append(data)


class TestTransport(unittest.TestCase):
    def test_pluggable_transport(self):
        link = LoopTransport(drop_first=True)
        board = pic_eth.Board(transport=link, timeout=0.05, retries=3)
        self.assertEqual(board.gpio_get("RB0")["pin"], "RB0")
        self.assertEqual(len(link.sent), 2)
        self.assertEqual(link.sent[0]["seq"], link.sent[1]["seq"])          # retry reuses the seq
        silent = pic_eth.Board(transport=SilentTransport(), timeout=0.05, retries=2)
        with self.assertRaises(pic_eth.BoardTimeout) as ctx:
            silent.status()
        self.assertIn("LOOP", str(ctx.exception))
        self.assertIn("udp", gui.BOARD_FACTORIES)
        self.assertRaises(ValueError, gui.make_board, {"mac": SIM_MAC, "via": "usb"}, None, "", False)


# --------------------------------------------------------------------------- against the simulator

class TestSimulator(unittest.TestCase):
    def test_board_disappears_and_returns(self):
        import queue
        sim = Sim()
        sim.start()
        try:
            results = queue.Queue()
            board = pic_eth.Board("127.0.0.1", port=SIM_PORT, timeout=0.2, retries=2)
            worker, health = gui.Worker(results, "sim"), gui.Health()

            def poll():
                worker.submit(board.status, {})
                _kind, _tag, ok, payload = results.get(timeout=5)
                if ok:
                    return health.success()
                self.assertTrue(gui.is_not_answering(payload), payload)
                health.failure()
                return "miss"
            self.assertIsNone(poll())
            sim.stop()
            self.assertEqual(poll(), "miss")
            self.assertTrue(health.offline)
            self.assertEqual(poll(), "miss")
            self.assertEqual(health.interval(), 8.0)
            sim.start()
            down = poll()
            self.assertIsInstance(down, float)                                  # recovered
            self.assertFalse(health.offline)
            worker.stop()
            board.close()
        finally:
            sim.stop()


class TestWindow(unittest.TestCase):
    """The whole window against the simulator; the Tk root is withdrawn at once and never shown."""

    def setUp(self):
        self.tk = gui.tk
        self.folder = tempfile.mkdtemp(prefix="pic_eth_gui_test_")
        self.log_path = gui.setup_logging(self.folder)
        self.dialogs = []
        mb = gui.messagebox
        self.saved = (mb.showwarning, mb.askyesno, mb.showerror, mb.showinfo)
        mb.showwarning = lambda *a, **k: self.dialogs.append(("warning", a))
        mb.showerror = lambda *a, **k: self.dialogs.append(("error", a))
        mb.showinfo = lambda *a, **k: self.dialogs.append(("info", a))
        mb.askyesno = lambda *a, **k: self.dialogs.append(("ask", a)) or False
        self.sim = Sim()
        self.sim.start()
        self.root = self.tk.Tk()
        self.root.withdraw()

    def tearDown(self):
        mb = gui.messagebox
        mb.showwarning, mb.askyesno, mb.showerror, mb.showinfo = self.saved
        for handler in list(gui.log.handlers):
            if getattr(handler, "baseFilename", "").startswith(self.folder):
                gui.log.removeHandler(handler)
                handler.close()
        self.sim.stop()
        try:
            self.root.destroy()
        except self.tk.TclError:
            pass
        shutil.rmtree(self.folder, ignore_errors=True)

    def pump(self):
        self.root.update()

    def until(self, cond, timeout, what):
        self.assertTrue(wait_for(cond, timeout, pump=self.pump), "timed out waiting for: " + what)

    def test_window_against_simulator(self):
        opts = gui.parse_args(["--sim", "--port", str(SIM_PORT), "--disc-port", str(SIM_DISC),
                               "--event-port", str(SIM_EVENTS), "--timeout", "0.3", "--retries", "2"])
        settings_file = os.path.join(self.folder, "gui_settings.json")
        app = gui.App(self.root, opts, {}, settings_file, self.log_path)
        self.assertFalse(self.root.winfo_viewable())
        # find + connect (one board, nothing remembered: connected automatically)
        self.until(lambda: app.board is not None and app.last_reply, 8, "connect")
        self.assertEqual(app.conn_var.get(), "Connected")
        self.until(lambda: app.tiles["power"][1].cget("text") == "PoE", 5, "Overview tiles")
        self.assertIn("V", app.tiles["rail"][1].cget("text"))
        self.assertEqual(app.board_tree.item(SIM_MAC, "values")[2], "1.0.1")
        self.until(lambda: len(app.pins) == 20, 5, "pins")
        # Pins: RG6 -> Output, then ON
        app.pin_rows["RG6"]["mode"].set("Output")
        app._pin_changed("RG6")
        self.until(lambda: app.pins["RG6"].get("mode") == "out" and not app.pin_busy, 5, "RG6 output")
        app._pin_level_click("RG6")
        self.until(lambda: app.pins["RG6"].get("value") == 1 and not app.pin_busy, 5, "RG6 on")
        self.assertEqual(app.pin_rows["RG6"]["level"].cget("text"), "ON")
        app._pin_level_click("RG7")                                       # an input: refused with a message
        self.assertIn("set its Mode to Output", app.status_var.get())
        # Analog
        app.nb.select(app.tab_analog)
        app.read_adc()
        self.until(lambda: app.adc_rows, 5, "analog rows")
        self.assertTrue(app.adc_rows["RB0"]["mv"].cget("text").endswith("mV"))
        # I2C
        app.i2c_scan()
        self.until(lambda: "answered" in app.i2c_found_var.get(), 5, "I2C scan")
        app.i2c_addr.set("0x99")
        app.i2c_xfer()
        self.assertIn("outside", app.status_var.get())
        app.i2c_addr.set("0x50")
        app.i2c_write.set("fa")
        app.i2c_read.set("6")
        app.i2c_xfer()
        self.until(lambda: "read 6 byte" in app.i2c_result.get(), 5, "I2C transfer")
        self.assertIn(SIM_MAC.replace(":", " ").lower(), app.i2c_result.get().lower())   # EUI-48 at 0xFA
        app.i2c_write.set("fa00")                                 # 2 bytes to the EEPROM: refused by the board
        app.i2c_xfer()
        self.until(lambda: "write-protected" in app.status_var.get(), 5, "EEPROM protection message")
        # Self-test
        app.run_selftest()
        self.until(lambda: app.st_result.cget("text") in ("PASS", "FAIL"), 5, "self-test")
        self.assertEqual(len(app.st_tree.get_children()), 8)
        # Settings: invalid input is refused before sending
        app.cfg_mode.set("static")
        for ip, mask, text in (("192.168.1.300", "255.255.255.0", "not a valid IPv4"),
                               ("192.168.1.60", "255.0.255.0", "contiguous")):
            app.cfg_vars["ip"].set(ip)
            app.cfg_vars["mask"].set(mask)
            app.save_config(False)
            self.assertIn(text, app.status_var.get())
            self.assertIn(text, self.dialogs[-1][1][1])
        app.reset_config()                                                # confirmation declined: nothing sent
        self.assertEqual(self.dialogs[-1][0], "ask")
        app.cfg_mode.set("dhcp")
        app.cfg_vars["name"].set("lab-2")
        app.save_config(False)
        self.until(lambda: "Reboot needed" in app.cfg_info.get(), 5, "settings saved")
        # coalescing: a burst of refreshes queues one request
        for _ in range(10):
            app.refresh_status(quiet=True)
        self.assertLessEqual(app.workers[SIM_MAC].pending(), 2)
        # the board disappears ...
        self.sim.stop()
        app.next_status_at = 0.0
        self.until(lambda: app.health.offline, 6, "not answering")
        self.assertEqual(app.conn_var.get(), "Not answering")
        self.assertIn("not answering", app.title_var.get())
        self.assertIn("not answering", app.status_var.get())
        self.assertTrue(app.pin_rows["RG6"]["mode"].instate(["disabled"]))
        self.until(lambda: app.health.interval() >= 8.0, 12, "back-off")
        # ... and comes back
        self.sim.start()
        self.until(lambda: not app.health.offline, 14, "recovered")
        self.assertEqual(app.conn_var.get(), "Connected")
        self.assertIn("answers again", app.status_var.get())
        # garbage and a real event on the event port
        for junk in (b"garbage", b"[]", b'{"cmd":"status"}'):
            send_udp(SIM_EVENTS, junk)
        send_udp(SIM_EVENTS, json.dumps({"v": 1, "event": "button", "name": "pic-eth-a1b2c3", "mac": SIM_MAC,
                                         "ip": "127.0.0.1"}).encode())
        self.until(lambda: app.listener.ignored >= 3 and "button" in app.events.get("1.0", "end"), 5, "events")
        self.until(lambda: "ignored" in app.ev_state_var.get(), 3, "ignored note")
        # an internal error is reported, not fatal
        try:
            raise RuntimeError("test error")
        except RuntimeError:
            app._tk_error(*sys.exc_info())
        self.assertIn("Something went wrong", app.status_var.get())
        self.assertNotIn("Traceback", app.status_var.get())
        self.assertEqual(self.dialogs[-1][0], "error")
        # clean shutdown
        workers = list(app.workers.values()) + [app.net_worker]
        app.close()
        self.assertFalse(app.listener.alive())
        self.assertFalse(any(w.alive() for w in workers))
        saved = gui.load_settings(settings_file)
        self.assertEqual(saved["profiles"]["sim"]["selected"], SIM_MAC)
        with open(self.log_path, encoding="utf-8") as fh:
            text = fh.read()
        self.assertIn("is not answering", text)
        self.assertIn("answers again", text)


if __name__ == "__main__":
    unittest.main(verbosity=2)
