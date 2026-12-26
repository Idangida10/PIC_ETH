"""test_dll.py - tests pic_eth.dll against tools\\sim_board.py and compares it with tools\\pic_eth.py.

    py -B DLL\\test_dll.py          (from 5-Software; about 30 s; 64-bit Python tests DLL\\pic_eth.dll,
                                   32-bit Python tests DLL\\x86\\pic_eth.dll)

Three simulators run on spare ports (5410, 5420, 5430), so a simulator or GUI on the usual ports is not disturbed:
  A  normal board                         - every command, DLL and CLI side by side
  B  --drop-first (first reply is lost)   - a retry reuses the seq; i2c_xfer is sent once
  C  two boards, self-test fails          - several boards found; failed self-test gives code 1
"""
import ctypes
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
import unittest

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
SOFT = os.path.dirname(HERE)
TOOLS = os.path.join(SOFT, "tools")
sys.path.insert(0, os.path.join(HERE, "examples"))
import pic_eth_ctypes as pe  # noqa: E402

MAC = "04:91:62:a1:b2:c3"
A = dict(port=5410, disc=30414, events=30413)
B = dict(port=5420, disc=30424, events=30423)
C = dict(port=5430, disc=30434, events=30433)
VOLATILE = ("seq", "uptime_s", "temp_c", "counters", "avdd_mv", "vref_mv", "mv", "raw", "rx", "tx", "detail")


def strip(obj):
    """Remove values that change between two calls (seq, uptime, measurements)."""
    if isinstance(obj, dict):
        return dict((k, strip(v)) for k, v in obj.items() if k not in VOLATILE)
    if isinstance(obj, list):
        return [strip(v) for v in obj]
    return obj


class Sim(object):
    def __init__(self, ports, *extra):
        self.ports, self.extra = ports, extra
        self.log = tempfile.NamedTemporaryFile(prefix="sim_", suffix=".log", delete=False)
        self.log.close()

    def start(self):
        out = open(self.log.name, "w")
        self.proc = subprocess.Popen([sys.executable, "-B", os.path.join(TOOLS, "sim_board.py"),
                                      "--port", str(self.ports["port"]), "--disc-port", str(self.ports["disc"]),
                                      "--event-port", str(self.ports["events"])] + list(self.extra),
                                     stdin=subprocess.DEVNULL, stdout=out, stderr=subprocess.STDOUT)
        out.close()
        end = time.monotonic() + 5
        while time.monotonic() < end:
            if "discovery on" in self.text():
                time.sleep(0.2)
                return
            time.sleep(0.1)
        raise RuntimeError("simulator did not start: " + self.text())

    def text(self):
        with open(self.log.name, encoding="utf-8", errors="replace") as f:
            return f.read()

    def stop(self):
        self.proc.terminate()
        self.proc.wait(5)
        os.unlink(self.log.name)


def cli(ports, *args):
    """(exit code, parsed --json output or None, stderr) of tools\\pic_eth.py --sim on the given simulator."""
    cmd = [sys.executable, "-B", os.path.join(TOOLS, "pic_eth.py"), "--sim", "--port", str(ports["port"]),
           "--disc-port", str(ports["disc"]), "--json"] + list(args)
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
    try:
        data = json.loads(p.stdout) if p.stdout.strip() else None
    except ValueError:
        data = None
    return p.returncode, data, p.stderr


class DllTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dll = pe.PicEthDll()
        cls.sims = [Sim(A, "--quiet"), Sim(B, "--drop-first"), Sim(C, "--quiet", "--boards", "2", "--fail", "phy_id")]
        for s in cls.sims:
            s.start()
        cls.a = cls.dll.open("127.0.0.1", port=A["port"], timeout_ms=500, retries=3)

    @classmethod
    def tearDownClass(cls):
        cls.a.close()
        for s in cls.sims:
            s.stop()

    # ------------------------------------------------------------------ the same answers as the CLI
    def test_01_version_and_exports(self):
        self.assertEqual(self.dll.version(), "1.0.1")
        self.assertEqual(self.dll.strerror(2), "PIC_ETH_ERR_TIMEOUT")
        for name in pe.PROTOTYPES:
            self.assertTrue(hasattr(self.dll.lib, name), name)

    def test_02_discover(self):
        boards = self.dll.discover(disc_port=A["disc"], timeout_ms=800, sim=True)
        code, ref, _ = cli(A, "discover", "--wait", "0.8")
        self.assertEqual(code, 0)
        self.assertEqual([b["mac"] for b in boards], [b["mac"] for b in ref])
        self.assertEqual(strip(boards), strip(ref))
        self.assertEqual(boards[0]["_src"], "127.0.0.1")
        two = self.dll.discover(disc_port=C["disc"], timeout_ms=800, sim=True)
        self.assertEqual(len(two), 2)
        none = self.dll.discover(disc_port=30499, timeout_ms=300, sim=True)    # nobody there: OK, empty list
        self.assertEqual(none, [])

    def test_03_status_selftest_config(self):
        for name, args in (("status", ("status",)), ("selftest", ("selftest",)), ("config_get", ("config", "get"))):
            mine = getattr(self.a, name)()
            code, ref, _ = cli(A, "-b", "127.0.0.1", *args)
            self.assertEqual(code, 0, name)
            self.assertEqual(strip(mine), strip(ref), name)
        self.assertTrue(self.a.selftest()["pass"])

    def test_04_gpio(self):
        code, ref, _ = cli(A, "-b", "127.0.0.1", "gpio", "get")
        self.assertEqual(strip(self.a.gpio_get()), strip(ref))
        self.assertEqual(len(self.a.gpio_get()["pins"]), 20)
        # J4.3 = RG6: mode out with the DLL, read back with the CLI and the other way round
        self.a.gpio_mode("J4.3", "out", value=0)
        code, ref, _ = cli(A, "-b", "127.0.0.1", "gpio", "get", "J4.3")
        self.assertEqual((code, ref["pin"], ref["mode"], ref["value"]), (0, "RG6", "out", 0))
        code, _, _ = cli(A, "-b", "127.0.0.1", "gpio", "set", "RG6", "1")
        self.assertEqual(code, 0)
        value = ctypes.c_int(-5)
        code, text = self.a.call("gpio_get", b"RG6", extra=value)
        self.assertEqual((code, value.value), (0, 1))
        self.assertEqual(strip(json.loads(text)), strip(cli(A, "-b", "127.0.0.1", "gpio", "get", "RG6")[1]))
        self.a.gpio_set("RG6", 0)
        self.assertEqual(self.a.gpio_get("RG6")["value"], 0)
        self.a.gpio_mode("RG6", "in", pull="up")
        self.assertEqual((self.a.gpio_get("RG6")["mode"], self.a.gpio_get("RG6")["pull"]), ("in", "up"))
        self.a.gpio_mode("RG6", "in", pull="none")

    def test_05_adc_led_identify_raw(self):
        mv = ctypes.c_int(-5)
        code, text = self.a.call("adc_read", None, 8, extra=mv)
        self.assertEqual(code, 0)
        ref = cli(A, "-b", "127.0.0.1", "adc", "--samples", "8")[1]
        self.assertEqual(strip(json.loads(text)), strip(ref))
        self.assertEqual(mv.value, json.loads(text)["adc"][0]["mv"])
        for args, call in ((("led", "1", "blink"), lambda: self.a.led(1, "blink")),
                           (("led", "1", "auto"), lambda: self.a.led(1, "auto")),
                           (("identify", "--seconds", "3"), lambda: self.a.identify(3))):
            mine = call()
            code, ref, _ = cli(A, "-b", "127.0.0.1", *args)
            self.assertEqual((code, strip(mine)), (0, strip(ref)), args)
        mine = self.a.request('{ "cmd" : "gpio_get", "pin" : "RB0" }')            # spaces are fine
        code, ref, _ = cli(A, "-b", "127.0.0.1", "raw", "gpio_get", "pin=RB0")
        self.assertEqual((code, strip(mine)), (0, strip(ref)))
        self.assertEqual(self.a.request({"cmd": "status", "seq": 777})["seq"], 777)     # explicit seq kept

    def test_06_i2c(self):
        self.assertIn(0x48, self.a.i2c_scan()["found"])
        self.assertEqual(self.a.i2c_xfer(0x50, "fa", 6)["data"], MAC.replace(":", ""))
        code, ref, _ = cli(A, "-b", "127.0.0.1", "i2c", "xfer", "0x50", "--write", "0xfa", "--read", "6")
        self.assertEqual((code, ref["data"]), (0, MAC.replace(":", "")))
        with self.assertRaises(pe.PicEthError) as ctx:
            self.a.i2c_xfer(0x50, "fa 00", 1)                   # 2 bytes to the EEPROM: refused by the board
        self.assertEqual((ctx.exception.code, ctx.exception.reply["err"]), (pe.ERR_BOARD, "protected"))

    # ------------------------------------------------------------------ return codes, same as the CLI exit codes
    def test_07_board_error(self):
        with self.assertRaises(pe.PicEthError) as ctx:
            self.a.gpio_get("RZ9")
        code, ref, _ = cli(A, "-b", "127.0.0.1", "gpio", "get", "RZ9")
        self.assertEqual((ctx.exception.code, code), (pe.ERR_BOARD, 1))
        self.assertEqual(ctx.exception.reply["err"], ref["err"])
        self.assertTrue(ctx.exception.text.startswith("bad_pin"))
        with self.assertRaises(pe.PicEthError) as ctx:
            self.a.gpio_set("RB0", 1)                           # analog pin: not an output
        self.assertEqual((ctx.exception.code, ctx.exception.reply["err"]), (pe.ERR_BOARD, "pin_mode"))

    def test_08_timeout(self):
        t0 = time.monotonic()
        with self.dll.open("127.0.0.1", port=A["port"] + 1, timeout_ms=200, retries=2) as bad:
            code, text = bad.call("status")
            self.assertEqual(code, pe.ERR_TIMEOUT)
            self.assertEqual(self.dll.last_error(bad.handle),
                             (2, "no response from 127.0.0.1:5411 to 'status' (2 tries x 0.20 s)"))
        self.assertLess(time.monotonic() - t0, 1.5)
        code, _, err = cli(A, "-b", "127.0.0.1", "--port", "5411", "--timeout", "0.2", "--retries", "2", "status")
        self.assertEqual(code, 2)
        self.assertIn("2 tries x 0.20 s", err)

    def test_09_usage_errors(self):
        for name, args in (("gpio_mode", (b"RG6", b"fast", None, -1, -1)), ("gpio_mode", (None, b"in", None, -1, -1)),
                           ("gpio_set", (b"RG6", 2)), ("led", (1, b"dim")), ("config_set", (b"auto", None, None, None,
                                                                                            None, -1)),
                           ("i2c_xfer", (0x48, b"xyz", 1)), ("i2c_xfer", (0x48, None, -1)),
                           ("request", (b"not json",)), ("request", (b"[1,2]",)),
                           ("request", (json.dumps({"cmd": "status", "pad": "x" * 600}).encode(),))):
            code, _ = self.a.call(name, *args)
            self.assertEqual(code, pe.ERR_ARG, (name, args))
        self.assertEqual(cli(A, "-b", "127.0.0.1", "gpio", "mode", "RG6", "fast")[0], 2)    # CLI: usage = 2

    def test_10_buffer_and_last_reply(self):
        code, text = self.a.call("status", size=16)
        self.assertEqual((code, text), (pe.ERR_BUFFER, ""))
        buf, needed = ctypes.create_string_buffer(2048), ctypes.c_int()
        self.assertEqual(self.a.lib.pic_eth_last_reply(self.a.handle, buf, 2048, ctypes.byref(needed)), 0)
        self.assertEqual(needed.value, len(buf.value) + 1)
        self.assertEqual(json.loads(buf.value)["cmd"], "status")
        self.assertEqual(self.a.lib.pic_eth_status(self.a.handle, None, 0), 0)        # out NULL: reply not wanted

    def test_11_handles(self):
        h = ctypes.c_void_p()
        self.assertEqual(self.dll.lib.pic_eth_open(b"127.0.0.1", A["port"], 0, 0, 0, 0, ctypes.byref(h)), 0)
        self.assertEqual(self.dll.lib.pic_eth_close(h), 0)
        self.assertEqual(self.dll.lib.pic_eth_close(h), pe.ERR_HANDLE)                # twice
        self.assertEqual(self.dll.lib.pic_eth_status(h, None, 0), pe.ERR_HANDLE)      # after close
        self.assertEqual(self.dll.lib.pic_eth_status(None, None, 0), pe.ERR_HANDLE)
        self.assertEqual(self.dll.lib.pic_eth_status(ctypes.c_void_p(12345), None, 0), pe.ERR_HANDLE)
        self.assertEqual(self.dll.lib.pic_eth_open(b"no.such.host.invalid", 0, 0, 0, 0, 0, ctypes.byref(h)),
                         pe.ERR_NETWORK)

    # ------------------------------------------------------------------ open without IP, by MAC, several boards
    def test_12_open_modes(self):
        with self.dll.open(None, port=A["port"], disc_port=A["disc"], sim=True) as b:     # the only board
            self.assertEqual(b.status()["mac"], MAC)
        with self.dll.open_mac("04-91-62-A1-B2-C3", port=A["port"], sim=True) as b:   # target mode
            mine = b.status()
        code, ref, _ = cli(A, "--mac", MAC, "status")
        self.assertEqual((code, strip(mine)), (0, strip(ref)))
        with self.assertRaises(pe.PicEthError) as ctx:
            self.dll.open(None, port=C["port"], disc_port=C["disc"], sim=True)
        self.assertEqual(ctx.exception.code, pe.ERR_SEVERAL)
        self.assertIn("2 boards found", ctx.exception.text)
        self.assertEqual(cli(C, "status")[0], 2)
        with self.assertRaises(pe.PicEthError) as ctx:
            self.dll.open(None, port=A["port"], disc_port=30499, sim=True)                # nobody answers
        self.assertEqual(ctx.exception.code, pe.ERR_TIMEOUT)
        with self.assertRaises(pe.PicEthError) as ctx:
            self.dll.open_mac("04:91:62", sim=True)
        self.assertEqual(ctx.exception.code, pe.ERR_ARG)

    def test_13_failed_selftest(self):
        with self.dll.open("127.0.0.1", port=C["port"]) as b:
            passed = ctypes.c_int(-5)
            code, text = b.call("selftest", extra=passed)
        cli_code, ref, _ = cli(C, "-b", "127.0.0.1", "selftest")
        self.assertEqual((code, passed.value, cli_code), (pe.ERR_BOARD, 0, 1))
        self.assertEqual(strip(json.loads(text)), strip(ref))

    # ------------------------------------------------------------------ the retry rule
    def test_14_retry_reuses_seq_and_i2c_once(self):
        sim = self.sims[1]
        with self.dll.open("127.0.0.1", port=B["port"], timeout_ms=300, retries=3) as b:
            st = b.status()                                    # first reply dropped, the retry gets the cached one
            seq = st["seq"]
            log = sim.text()
            self.assertIn("duplicate seq %d" % seq, log)
            self.assertEqual(log.count("status seq=%d " % seq), 1)        # executed once
            code, _ = b.call("i2c_xfer", 0x48, b"00", 2)                   # sent once: the dropped reply is final
            self.assertEqual(code, pe.ERR_TIMEOUT)
            self.assertIn("(1 try x 0.30 s)", self.dll.last_error(b.handle)[1])
        log = sim.text()
        self.assertEqual(log.count("i2c_xfer seq="), 1)
        self.assertNotIn("duplicate seq %d" % (seq + 1), log)
        code, _, err = cli(B, "-b", "127.0.0.1", "--timeout", "0.3", "i2c", "xfer", "0x48", "--write", "00",
                           "--read", "2")
        self.assertEqual(code, 2)

    # ------------------------------------------------------------------ threads
    def test_15_threads(self):
        errors, codes = [], []
        lock = threading.Lock()

        def shared(n):                     # one handle, many threads: calls are serialized
            for _ in range(n):
                code, text = self.a.call("status")
                with lock:
                    codes.append(code)
                    if code or json.loads(text)["cmd"] != "status":
                        errors.append((code, text[:80]))

        def own(n):                        # one handle per thread
            with self.dll.open("127.0.0.1", port=A["port"]) as b:
                for _ in range(n):
                    try:
                        b.gpio_get("RB0")
                    except pe.PicEthError as exc:
                        with lock:
                            errors.append(str(exc))
        threads = [threading.Thread(target=shared, args=(25,)) for _ in range(8)]
        threads += [threading.Thread(target=own, args=(25,)) for _ in range(4)]
        t0 = time.monotonic()
        for t in threads:
            t.start()
        for t in threads:
            t.join(60)
        self.assertEqual(errors, [])
        self.assertEqual(len(codes), 200)
        print("\n    300 requests from 12 threads in %.2f s" % (time.monotonic() - t0), end=" ")

        # closing a handle while another thread uses it: only OK or ERR_HANDLE, never a crash
        b = self.dll.open("127.0.0.1", port=A["port"])
        seen = set()

        def user():
            for _ in range(200):
                seen.add(self.dll.lib.pic_eth_status(b.handle, None, 0))
        t = threading.Thread(target=user)
        t.start()
        time.sleep(0.05)
        self.dll.lib.pic_eth_close(b.handle)
        t.join(30)
        self.assertTrue(seen <= {0, pe.ERR_HANDLE} and pe.ERR_HANDLE in seen, seen)

    # ------------------------------------------------------------------ JSON helpers
    def test_16_json_helpers(self):
        lib = self.dll.lib
        text = json.dumps({"a": {"b": [1, {"c": "xé\"y"}]}, "t": True, "f": 1.5, "n": None,
                           "k": "😀"}).encode()
        buf = ctypes.create_string_buffer(64)
        self.assertEqual(lib.pic_eth_json_get(text, b"a.b[1].c", buf, 64), 0)
        self.assertEqual(buf.value.decode("utf-8"), "xé\"y")
        self.assertEqual(lib.pic_eth_json_get(text, b"k", buf, 64), 0)
        self.assertEqual(buf.value.decode("utf-8"), "\U0001f600")
        self.assertEqual(lib.pic_eth_json_get(text, b"a.b", buf, 64), 0)
        self.assertEqual(json.loads(buf.value), [1, {"c": "xé\"y"}])
        self.assertEqual(lib.pic_eth_json_get(text, b"n", buf, 64), 0)
        self.assertEqual(buf.value, b"null")
        self.assertEqual(lib.pic_eth_json_get(text, b"a.zz", buf, 64), pe.ERR_NOT_FOUND)
        self.assertEqual(lib.pic_eth_json_get(text, b"a.b[9]", buf, 64), pe.ERR_NOT_FOUND)
        self.assertEqual(lib.pic_eth_json_get(b"{bad", b"a", buf, 64), pe.ERR_ARG)
        self.assertEqual(lib.pic_eth_json_get(text, b"a", buf, 4), pe.ERR_BUFFER)
        v, d = ctypes.c_int(), ctypes.c_double()
        self.assertEqual(lib.pic_eth_json_get_int(text, b"t", ctypes.byref(v)), 0)
        self.assertEqual(v.value, 1)
        self.assertEqual(lib.pic_eth_json_get_int(text, b"f", ctypes.byref(v)), pe.ERR_REPLY)
        self.assertEqual(lib.pic_eth_json_get_double(text, b"f", ctypes.byref(d)), 0)
        self.assertEqual(d.value, 1.5)
        self.assertEqual(lib.pic_eth_json_get(b"[" * 100 + b"]" * 100, b"[0]", buf, 64), pe.ERR_ARG)   # too deep
        for bad in (b'{"a":01}', b'{"a":1,}', b'{"a":"\x01"}', b"{'a':1}", b'{"a":NaN}', b'"\\ud800"'):
            code = lib.pic_eth_json_get(bad, b"a", buf, 64)
            self.assertIn(code, (pe.ERR_ARG, pe.ERR_NOT_FOUND, pe.ERR_REPLY), bad)


if __name__ == "__main__":
    print("pic_eth.dll test, %d-bit Python %s" % (ctypes.sizeof(ctypes.c_void_p) * 8, sys.version.split()[0]))
    unittest.main(verbosity=2)
