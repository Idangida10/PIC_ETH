#!/usr/bin/env python3
"""Check the USB descriptors of the PIC_ETH firmware as compiled.

Reads the descriptor tables from the linked ELF (symbol table -> bytes in the
flash image), walks them and checks the rules Windows, Linux and macOS rely on
to load their built-in CDC-ACM drivers (Windows 10/11: usbser.sys, no INF):

  device       bLength 18, bcdUSB 2.00, class EF/02/01 (IAD), EP0 64 bytes,
               bcdDevice = firmware version, string indexes 1/2/3, 1 config
  config       wTotalLength = real length, bNumInterfaces = interfaces found,
               every descriptor's bLength fits, bmAttributes bit 7 set,
               bMaxPower <= 250 (500 mA), endpoints per interface as declared,
               endpoint addresses unique, bulk 64 (FS) / 512 (HS), IAD covers
               interfaces 0..1 with class 02/02/00, CDC header / call
               management / ACM / union in the communication interface
  strings      language 0x0409, "PIC_ETH" in UTF-16LE
  board_config USB_VID/USB_PID: flags the Microchip placeholder 04D8:000A

The serial-number string is built at start-up from the MAC; its bytes and
usb_desc_get() are checked by the host tests (test/host/test_usb.c).

Usage: python3 test/check_usb_desc.py [build/pic_eth.elf]
Exit status 0 when every check passes (warnings do not fail).
"""
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FW = os.path.dirname(HERE)

fails = []
warns = []


def check(cond, what):
    if cond:
        print("  ok    " + what)
    else:
        print("  FAIL  " + what)
        fails.append(what)


def warn(what):
    print("  WARN  " + what)
    warns.append(what)


# --------------------------------------------------------------------------
# Minimal ELF32 little-endian reader: symbols -> bytes
# --------------------------------------------------------------------------
class Elf:
    def __init__(self, path):
        with open(path, "rb") as f:
            self.b = f.read()
        b = self.b
        if b[:4] != b"\x7fELF" or b[4] != 1 or b[5] != 1:
            raise SystemExit(f"{path}: not an ELF32 little-endian file")
        (e_shoff,) = struct.unpack_from("<I", b, 0x20)
        e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", b, 0x2E)
        self.sh = []
        for i in range(e_shnum):
            name, typ, flags, addr, off, size, link, info, align, entsize = struct.unpack_from(
                "<IIIIIIIIII", b, e_shoff + i * e_shentsize)
            self.sh.append(dict(name=name, type=typ, addr=addr, off=off, size=size, link=link, entsize=entsize))
        shstr = self.sh[e_shstrndx]
        for s in self.sh:
            s["sname"] = self._str(shstr["off"], s["name"])
        self.syms = {}
        for s in self.sh:
            if s["type"] == 2:              # SHT_SYMTAB
                strtab = self.sh[s["link"]]
                for k in range(s["size"] // 16):
                    st_name, st_value, st_size, st_info, st_other, st_shndx = struct.unpack_from(
                        "<IIIBBH", b, s["off"] + k * 16)
                    if st_name:
                        self.syms[self._str(strtab["off"], st_name)] = (st_value, st_size, st_shndx)

    def _str(self, off, idx):
        e = self.b.index(b"\0", off + idx)
        return self.b[off + idx:e].decode("latin-1")

    def data(self, sym):
        if sym not in self.syms:
            return None
        value, size, shndx = self.syms[sym]
        for s in self.sh:
            if s["type"] == 1 and s["addr"] <= value < s["addr"] + s["size"]:   # SHT_PROGBITS
                o = s["off"] + value - s["addr"]
                return self.b[o:o + size]
        return None                         # .bss (RAM, filled at run time)


def header_define(path, name):
    with open(path, encoding="utf-8") as f:
        m = re.search(r"#define\s+" + name + r"\s+\(?\s*(0x[0-9A-Fa-f]+|\d+)", f.read())
    return int(m.group(1), 0) if m else None


# --------------------------------------------------------------------------
def check_device(d, version_bcd, vid, pid):
    print("device descriptor: " + d.hex(" "))
    check(len(d) == 18 and d[0] == 18 and d[1] == 1, "bLength 18, bDescriptorType 1")
    check(struct.unpack_from("<H", d, 2)[0] == 0x0200, "bcdUSB 2.00")
    check(tuple(d[4:7]) == (0xEF, 0x02, 0x01), "class EF/02/01 (Miscellaneous, IAD) -> composite driver + usbser.sys")
    check(d[7] == 64, "bMaxPacketSize0 64")
    dv, dp = struct.unpack_from("<HH", d, 8)
    check((dv, dp) == (vid, pid), f"idVendor:idProduct {dv:04X}:{dp:04X} = board_config.h")
    if (dv, dp) == (0x04D8, 0x000A):
        warn("VID:PID 04D8:000A is Microchip's example CDC ID (placeholder): use an assigned PID before production")
    check(struct.unpack_from("<H", d, 12)[0] == version_bcd, f"bcdDevice 0x{version_bcd:04X} = firmware version")
    check(tuple(d[14:17]) == (1, 2, 3), "iManufacturer 1, iProduct 2, iSerialNumber 3")
    check(d[17] == 1, "bNumConfigurations 1")


def walk(c):
    out = []
    i = 0
    while i < len(c):
        n = c[i]
        if n < 2 or i + n > len(c):
            return out, False
        out.append(c[i:i + n])
        i += n
    return out, True


def check_config(c, speed, bulk_mps, notify_interval):
    print(f"configuration ({speed}): " + c.hex(" "))
    descs, ok = walk(c)
    check(ok, f"{speed}: every bLength >= 2 and inside the table")
    check(c[1] == 2, f"{speed}: bDescriptorType 2")
    total = struct.unpack_from("<H", c, 2)[0]
    check(total == len(c) == 75, f"{speed}: wTotalLength {total} = table length {len(c)} = 75")
    check(c[5] == 1, f"{speed}: bConfigurationValue 1")
    check((c[7] & 0x80) != 0 and (c[7] & 0x1F) == 0, f"{speed}: bmAttributes 0x{c[7]:02X} (bit 7 set, reserved 0)")
    check((c[7] & 0x20) == 0, f"{speed}: no remote wake-up (errata: not supported)")
    check(1 <= c[8] <= 250, f"{speed}: bMaxPower {c[8] * 2} mA <= 500 mA")
    lens = {1: 18, 2: 9, 4: 9, 5: 7, 11: 8}
    for d in descs:
        if d[1] in lens:
            check(d[0] == lens[d[1]], f"{speed}: type {d[1]} bLength {d[0]} = {lens[d[1]]}")
    # IAD must come before the interfaces it groups
    iads = [d for d in descs if d[1] == 11]
    check(len(iads) == 1, f"{speed}: one interface association descriptor")
    if iads:
        a = iads[0]
        check(descs.index(a) == 1, f"{speed}: IAD right after the configuration descriptor")
        check(a[2] == 0 and a[3] == 2, f"{speed}: IAD bFirstInterface 0, bInterfaceCount 2")
        check(tuple(a[4:6]) == (2, 2), f"{speed}: IAD function class 02/02 (CDC ACM)")
        check(a[6] == 0, f"{speed}: IAD protocol 00 (not an AT modem: no ModemManager probing on Linux)")
    # interfaces and their endpoints
    ifs = {}
    cur = None
    eps = []
    for d in descs:
        if d[1] == 4:
            cur = (d[2], d[3])
            ifs[cur] = dict(desc=d, eps=[], cs=[])
        elif d[1] == 5 and cur is not None:
            ifs[cur]["eps"].append(d)
            eps.append(d)
        elif d[1] == 0x24 and cur is not None:
            ifs[cur]["cs"].append(d)
    check(c[4] == len({k[0] for k in ifs}) == 2, f"{speed}: bNumInterfaces {c[4]} = interfaces found")
    for k, v in sorted(ifs.items()):
        check(v["desc"][4] == len(v["eps"]), f"{speed}: interface {k[0]} bNumEndpoints {v['desc'][4]} = endpoints found")
    addrs = [e[2] for e in eps]
    check(len(addrs) == len(set(addrs)), f"{speed}: endpoint addresses unique {['0x%02X' % a for a in addrs]}")
    comm = ifs.get((0, 0))
    data = ifs.get((1, 0))
    check(comm is not None and tuple(comm["desc"][5:8]) == (2, 2, 0),
          f"{speed}: interface 0 class 02/02/00 -> usbser.inf compatible ID USB\\Class_02&SubClass_02")
    check(data is not None and tuple(data["desc"][5:8]) == (0x0A, 0, 0), f"{speed}: interface 1 class 0A/00/00")
    if comm:
        subs = [d[2] for d in comm["cs"]]
        check(subs[:1] == [0x00], f"{speed}: CDC header first")
        hdr = comm["cs"][0]
        check(struct.unpack_from("<H", hdr, 3)[0] == 0x0110, f"{speed}: bcdCDC 1.10")
        check(0x01 in subs and 0x02 in subs and 0x06 in subs, f"{speed}: call management, ACM, union present")
        for d in comm["cs"]:
            if d[2] == 0x01:
                check(d[4] == 1, f"{speed}: call management data interface 1")
            if d[2] == 0x02:
                check((d[3] & 0x02) != 0, f"{speed}: ACM bmCapabilities line coding + control line state (0x{d[3]:02X})")
            if d[2] == 0x06:
                check(d[3] == 0 and d[4] == 1, f"{speed}: union control 0, subordinate 1")
        check(len(comm["eps"]) == 1 and comm["eps"][0][2] == 0x82 and (comm["eps"][0][3] & 3) == 3,
              f"{speed}: notification endpoint 0x82 interrupt")
        if comm["eps"]:
            e = comm["eps"][0]
            check(struct.unpack_from("<H", e, 4)[0] == 16 and e[6] == notify_interval,
                  f"{speed}: notification wMaxPacketSize 16, bInterval {e[6]}")
    if data:
        dirs = sorted((e[2], e[3] & 3, struct.unpack_from("<H", e, 4)[0]) for e in data["eps"])
        check(dirs == [(0x01, 2, bulk_mps), (0x81, 2, bulk_mps)], f"{speed}: bulk 0x01 OUT and 0x81 IN, {bulk_mps} bytes")


def check_strings(lang, name):
    print("string 0: " + lang.hex(" "))
    check(lang == bytes([4, 3, 0x09, 0x04]), "language ID 0x0409")
    print("string 1/2: " + name.hex(" "))
    check(name[0] == len(name) and name[1] == 3, "string bLength / type")
    check(name[2:].decode("utf-16-le") == "PIC_ETH", "manufacturer = product = \"PIC_ETH\"")


def main():
    elf_path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(FW, "build", "pic_eth.elf")
    bc = os.path.join(FW, "include", "board_config.h")
    vh = os.path.join(FW, "include", "version.h")
    vid = header_define(bc, "USB_VID")
    pid = header_define(bc, "USB_PID")
    hs_build = header_define(bc, "USB_HIGH_SPEED")
    maj, mnr, pat = (header_define(vh, n) for n in ("FW_VERSION_MAJOR", "FW_VERSION_MINOR", "FW_VERSION_PATCH"))
    version_bcd = (maj << 8) | (mnr << 4) | pat
    print(f"ELF {elf_path}\nfirmware {maj}.{mnr}.{pat}, USB_HIGH_SPEED {hs_build}")
    elf = Elf(elf_path)

    dev = elf.data("usb_desc_device")
    cfs = elf.data("usb_desc_config_fs")
    chs = elf.data("usb_desc_config_hs")
    qual = elf.data("usb_desc_qualifier")
    lang = elf.data("usb_desc_lang")
    name = elf.data("usb_desc_str_name")
    check(None not in (dev, cfs, lang, name), "descriptor tables found in the ELF")
    if None in (dev, cfs, lang, name):
        return 1
    check("usb_desc_serial" in elf.syms and elf.syms["usb_desc_serial"][1] == 26, "serial descriptor buffer 26 bytes (RAM)")
    check_device(dev, version_bcd, vid, pid)
    check_config(cfs, "full speed", 64, 16)
    if chs is not None:
        check_config(chs, "high speed", 512, 8)
    elif hs_build:
        check(False, "high-speed configuration present in a USB_HIGH_SPEED build")
    else:
        print("high-speed configuration and device qualifier: not linked (full-speed build)")
    if qual is not None:
        print("device qualifier: " + qual.hex(" "))
        check(len(qual) == 10 and qual[0] == 10 and qual[1] == 6 and tuple(qual[4:7]) == (0xEF, 2, 1)
              and qual[7] == 64 and qual[8] == 1, "device qualifier")
    check_strings(lang, name)
    print(f"\n{len(fails)} failed, {len(warns)} warning(s)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
