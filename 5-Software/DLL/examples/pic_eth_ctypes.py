"""pic_eth_ctypes.py - use pic_eth.dll from Python with ctypes (no other packages).

    py DLL\\examples\\pic_eth_ctypes.py                 find the boards, use the only one
    py DLL\\examples\\pic_eth_ctypes.py 192.168.1.50    use this board
    py DLL\\examples\\pic_eth_ctypes.py --sim           use tools\\sim_board.py on this PC

The module can also be imported:

    from pic_eth_ctypes import PicEthDll, PicEthError
    dll = PicEthDll()                                   # DLL\\pic_eth.dll (or DLL\\x86\\ for 32-bit Python)
    with dll.open("192.168.1.50") as board:
        print(board.status()["temp_c"])
        board.gpio_mode("RG6", "out", value=0)
        board.gpio_set("RG6", 1)

(For Python programs, tools\\pic_eth.py does the same without a DLL; this file shows the DLL interface for other
languages and for tests.)
"""
import ctypes
import json
import os
import sys

OK, ERR_BOARD, ERR_TIMEOUT = 0, 1, 2
ERR_ARG, ERR_BUFFER, ERR_NETWORK, ERR_HANDLE, ERR_SEVERAL, ERR_NOT_FOUND, ERR_REPLY = -1, -2, -3, -4, -5, -6, -7
SIM = 1
REPLY_SIZE = 2048
DISCOVER_SIZE = 65536

_H = ctypes.c_void_p
_S = ctypes.c_char_p
_I = ctypes.c_int
_PI = ctypes.POINTER(ctypes.c_int)
PROTOTYPES = {                    # name: (result type, argument types) - matches pic_eth.h
    "pic_eth_version": (_S, []),
    "pic_eth_strerror": (_S, [_I]),
    "pic_eth_last_error": (_I, [_H, _S, _I]),
    "pic_eth_discover": (_I, [_S, _I, _I, _I, _S, _I, _PI]),
    "pic_eth_open": (_I, [_S, _I, _I, _I, _I, _I, ctypes.POINTER(_H)]),
    "pic_eth_open_mac": (_I, [_S, _S, _I, _I, _I, _I, ctypes.POINTER(_H)]),
    "pic_eth_set_timeout": (_I, [_H, _I, _I]),
    "pic_eth_close": (_I, [_H]),
    "pic_eth_request": (_I, [_H, _S, _S, _I]),
    "pic_eth_last_reply": (_I, [_H, _S, _I, _PI]),
    "pic_eth_status": (_I, [_H, _S, _I]),
    "pic_eth_selftest": (_I, [_H, _S, _I, _PI]),
    "pic_eth_gpio_get": (_I, [_H, _S, _S, _I, _PI]),
    "pic_eth_gpio_mode": (_I, [_H, _S, _S, _S, _I, _I, _S, _I]),
    "pic_eth_gpio_set": (_I, [_H, _S, _I, _S, _I]),
    "pic_eth_adc_read": (_I, [_H, _S, _I, _S, _I, _PI]),
    "pic_eth_led": (_I, [_H, _I, _S, _S, _I]),
    "pic_eth_identify": (_I, [_H, _I, _S, _I]),
    "pic_eth_reboot": (_I, [_H, _I, _S, _I]),
    "pic_eth_config_get": (_I, [_H, _S, _I]),
    "pic_eth_config_set": (_I, [_H, _S, _S, _S, _S, _S, _I, _S, _I]),
    "pic_eth_config_reset": (_I, [_H, _S, _I]),
    "pic_eth_i2c_scan": (_I, [_H, _S, _I]),
    "pic_eth_i2c_xfer": (_I, [_H, _I, _S, _I, _S, _I]),
    "pic_eth_json_get": (_I, [_S, _S, _S, _I]),
    "pic_eth_json_get_int": (_I, [_S, _S, _PI]),
    "pic_eth_json_get_double": (_I, [_S, _S, ctypes.POINTER(ctypes.c_double)]),
}


def _b(text):
    """str -> UTF-8 bytes (None stays None: 'not sent')."""
    return None if text is None else str(text).encode("utf-8")


class PicEthError(Exception):
    """A call returned a code other than OK. code, text and the reply (dict or None)."""

    def __init__(self, code, name, text, reply=None):
        Exception.__init__(self, "%s (%d): %s" % (name, code, text))
        self.code, self.text, self.reply = code, text, reply


class PicEthDll(object):
    """pic_eth.dll loaded with the __stdcall convention (ctypes.WinDLL)."""

    def __init__(self, path=None):
        if path is None:
            here = os.path.dirname(os.path.abspath(__file__))
            sub = "" if ctypes.sizeof(ctypes.c_void_p) == 8 else "x86"
            path = os.path.normpath(os.path.join(here, "..", sub, "pic_eth.dll"))
        self.path = path
        self.lib = ctypes.WinDLL(path)
        for name, (res, args) in PROTOTYPES.items():
            func = getattr(self.lib, name)
            func.restype, func.argtypes = res, args

    def version(self):
        return self.lib.pic_eth_version().decode()

    def strerror(self, code):
        return self.lib.pic_eth_strerror(code).decode()

    def last_error(self, handle=None):
        buf = ctypes.create_string_buffer(512)
        code = self.lib.pic_eth_last_error(handle, buf, len(buf))
        return code, buf.value.decode("utf-8", "replace")

    def check(self, code, handle=None, reply=None):
        if code != OK:
            raise PicEthError(code, self.strerror(code), self.last_error(handle)[1], reply)

    def discover(self, bcast=None, disc_port=0, timeout_ms=0, sim=False):
        """List of discover dicts (each with '_src')."""
        buf, count = ctypes.create_string_buffer(DISCOVER_SIZE), ctypes.c_int(0)
        code = self.lib.pic_eth_discover(_b(bcast), disc_port, timeout_ms, SIM if sim else 0, buf, len(buf),
                                         ctypes.byref(count))
        self.check(code)
        return json.loads(buf.value.decode("utf-8"))

    def open(self, ip=None, port=0, disc_port=0, timeout_ms=0, retries=0, sim=False):
        handle = _H()
        code = self.lib.pic_eth_open(_b(ip), port, disc_port, timeout_ms, retries, SIM if sim else 0,
                                     ctypes.byref(handle))
        self.check(code)
        return Board(self, handle)

    def open_mac(self, mac, bcast=None, port=0, timeout_ms=0, retries=0, sim=False):
        handle = _H()
        code = self.lib.pic_eth_open_mac(_b(mac), _b(bcast), port, timeout_ms, retries, SIM if sim else 0,
                                         ctypes.byref(handle))
        self.check(code)
        return Board(self, handle)

    def json_get(self, text, path):
        buf = ctypes.create_string_buffer(REPLY_SIZE)
        self.check(self.lib.pic_eth_json_get(_b(text), _b(path), buf, len(buf)))
        return buf.value.decode("utf-8")


class Board(object):
    """One open handle. Every method returns the board's reply as a dict, or raises PicEthError."""

    def __init__(self, dll, handle):
        self.dll, self.lib, self.handle = dll, dll.lib, handle

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def close(self):
        if self.handle:
            self.lib.pic_eth_close(self.handle)
            self.handle = None

    def call(self, name, *args, **kw):
        """Low level: (code, reply text) of pic_eth_<name>(handle, *args, out, out_len[, *extra])."""
        buf = ctypes.create_string_buffer(kw.get("size", REPLY_SIZE))
        extra = kw.get("extra")
        tail = [ctypes.byref(extra)] if extra is not None else []
        code = getattr(self.lib, "pic_eth_" + name)(self.handle, *(list(args) + [buf, len(buf)] + tail))
        return code, buf.value.decode("utf-8", "replace")

    def _do(self, name, *args, **kw):
        code, text = self.call(name, *args, **kw)
        reply = json.loads(text) if text else None
        self.dll.check(code, self.handle, reply)
        return reply

    def request(self, req):
        return self._do("request", _b(req if isinstance(req, str) else json.dumps(req)))

    def status(self):
        return self._do("status")

    def selftest(self):
        return self._do("selftest", extra=ctypes.c_int())

    def gpio_get(self, pin=None):
        return self._do("gpio_get", _b(pin), extra=ctypes.c_int())

    def gpio_mode(self, pin, mode, pull=None, od=None, value=None):
        return self._do("gpio_mode", _b(pin), _b(mode), _b(pull), -1 if od is None else int(bool(od)),
                        -1 if value is None else int(value))

    def gpio_set(self, pin, value):
        return self._do("gpio_set", _b(pin), int(value))

    def adc_read(self, pin=None, samples=0):
        return self._do("adc_read", _b(pin), int(samples), extra=ctypes.c_int())

    def led(self, led, mode):
        return self._do("led", int(led), _b(mode))

    def identify(self, seconds=0):
        return self._do("identify", int(seconds))

    def reboot(self, delay_ms=-1):
        return self._do("reboot", int(delay_ms))

    def config_get(self):
        return self._do("config_get")

    def config_set(self, ip_mode=None, ip=None, mask=None, gw=None, name=None, apply=None):
        return self._do("config_set", _b(ip_mode), _b(ip), _b(mask), _b(gw), _b(name),
                        -1 if apply is None else int(bool(apply)))

    def config_reset(self):
        return self._do("config_reset")

    def i2c_scan(self):
        return self._do("i2c_scan")

    def i2c_xfer(self, addr, write=None, read=-1):
        return self._do("i2c_xfer", int(addr), _b(write), int(read))


def main(argv):
    sim = "--sim" in argv
    rest = [a for a in argv if a != "--sim"]
    dll = PicEthDll()
    print("pic_eth.dll %s (%s)" % (dll.version(), dll.path))
    for info in dll.discover(sim=sim):
        print("found %-20s %-15s %s  fw %s" % (info.get("name"), info.get("ip"), info.get("mac"), info.get("fw")))
    try:
        with dll.open(rest[0] if rest else None, sim=sim) as board:
            st = board.status()
            print("status: %s, %.1f C, up %s s" % (st.get("name"), st.get("temp_c", 0), st.get("uptime_s")))
            print("self-test:", "PASS" if board.selftest().get("pass") else "FAIL")
            board.gpio_mode("RG6", "out", value=0)
            board.gpio_set("RG6", 1)
            print("RG6 =", board.gpio_get("RG6").get("value"))
            print("analog:", ", ".join("%s %d mV" % (a.get("pin"), a.get("mv", 0)) for a in board.adc_read()["adc"]))
            board.led(1, "blink")
            board.identify(3)
            print("config:", board.config_get().get("cfg_mode"))
            print("raw:", board.request({"cmd": "gpio_get", "pin": "J4.3"}).get("mode"))
            try:
                board.gpio_get("RZ9")
            except PicEthError as exc:
                print("RZ9 ->", exc)
    except PicEthError as exc:
        print("error:", exc)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
