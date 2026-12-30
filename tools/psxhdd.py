#!/usr/bin/env python3
"""Repartition helper for the HDD of the PSX (DESR), for PCSX2's PSX BIOS support.

The PSX keeps the size of the PS2 area (the game area) and the DVR partitions above it. Its OSD rebuilds them when a flag
in the XFROM (the onboard NAND flash, `<bios>.xfrom`, 528 bytes per page) is set at boot. See
https://www.psdevwiki.com/ps2/PSX, section Repartitioning.

  psxhdd.py repartition XFROM [--game-area 40|small]   set the flag, the next boot repartitions
  psxhdd.py bootflag XFROM [TEXT]                      PSX2: show or replace BIEXEC-SYSTEM/bootflag.txt
  psxhdd.py list IMAGE [SECTOR]                        list the APA partitions of an HDD image (raw or dynamic VHD)

Typical use, on copies of the files: convert the 40 GiB dump to a larger VHD, set the flag in the XFROM next to the BIOS,
boot the BIOS once until the OSD has rebooted after the format, then put the original XFROM back. The emulator keeps
XFROM writes in memory only, so the flag stays set in the file and would repartition again at every start.

Repartitioning formats hdd0: (the game area): installed games are lost. The DVR area is rebuilt for the drive's size.

PSX2 (DESR-x500/x700, BIOS 2.10): bootflag.txt holds NUL separated KEY=value entries, keys are case-sensitive. The OSD
(StartHddRepartition) reads `repartition`: 40 gives a 40 GB game area, other values the small one. Each data page starts
with the SHA-1 of the other 492 bytes.

PSX1 (DESR-x000/x100, BIOS 1.80): the OSD only checks whether BIEXEC-SYSTEM/repartition.opt exists, the contents are not
read. With delete_game_area.opt as well, the game area is 2 GB instead of 40 GB. This tool can't create files in the
XFROM file system, it restores the deleted entry that the OSD leaves behind after a repartition (one exists in the
dumps seen so far).

The ECC of a page (spare area) is the one of pcsx2/DEV9/flash.cpp. Needs proper testing: only the 40 GB game area was
tried, on PSX1 with DESR-5000 and on PSX2 with DESR-5500, both with a 120 GiB VHD.
"""
import argparse, hashlib, re, struct, sys

PAGE = 528

XOR_TABLE = bytes.fromhex(
    '00879611a52233b4b43322a511968700c34455d266e1f07777f0e166d25544c3d25544c377f0e16666e1f077c34455d211968700b43322a5'
    'a52233b400879611e16677f044c3d25555d2c344f07766e122a5b433870011969611008733b4a52233b4a522961100878700119622a5b433'
    'f07766e155d2c34444c3d255e16677f0f07766e155d2c34444c3d255e16677f033b4a522961100878700119622a5b43322a5b43387001196'
    '9611008733b4a522e16677f044c3d25555d2c344f07766e111968700b43322a5a52233b400879611d25544c377f0e16666e1f077c34455d2'
    'c34455d266e1f07777f0e166d25544c300879611a52233b4b43322a511968700')


def ecc128(buf):
    a = b = c = 0
    for i, v in enumerate(buf):
        t = XOR_TABLE[v]
        a ^= t
        if t & 0x80:
            b ^= ~i & 0xFF
            c ^= i
    return bytes([~a & 0x77, ~b & 0x7F, ~c & 0x7F])


def page_ecc(data):
    return b''.join(ecc128(data[i * 128:(i + 1) * 128]) for i in range(4))


def set_page(img, base, data):
    if img[base + 512:base + 524] != page_ecc(img[base:base + 512]):
        print('warning: the old ECC of page %#x does not match' % base)
    img[base:base + 512] = data
    img[base + 512:base + 524] = page_ecc(data)


# PSX2: bootflag.txt


def bootflag_pages(img):
    out = []
    for m in re.finditer(rb'BOOTMODE=', img):
        base = m.start() - 20
        if base % PAGE == 0 and hashlib.sha1(img[base + 20:base + 512]).digest() == img[base:base + 20]:
            out.append(base)
    return out


def bootflag_text(img, base):
    return bytes(img[base + 20:base + 512]).rstrip(b'\0')


def write_bootflag(img, text):
    pages = bootflag_pages(img)
    if not pages:
        sys.exit('no bootflag.txt page found (not a PSX2 XFROM?)')
    if len(text) > 491:
        sys.exit('text too long')
    payload = text + bytes(492 - len(text))
    for base in pages:
        set_page(img, base, hashlib.sha1(payload).digest() + payload)
    return pages


# PSX1: .opt files (directory entries like a memory card: mode at +0, name at +0x40, one entry per page)

ENTRY_EXISTS = 0x8000


def opt_entries(img, name):
    out = []
    for m in re.finditer(re.escape(name.encode()) + b'\0', img):
        base = m.start() - 0x40
        if base % PAGE == 0:
            out.append((base, struct.unpack_from('<H', img, base)[0]))
    return out


def restore_opt(img, name):
    entries = opt_entries(img, name)
    if not entries:
        return False
    for base, mode in entries:
        if not mode & ENTRY_EXISTS:
            data = bytearray(img[base:base + 512])
            struct.pack_into('<H', data, 0, mode | ENTRY_EXISTS)
            set_page(img, base, bytes(data))
    return True


def cmd_repartition(args):
    img = bytearray(open(args.xfrom, 'rb').read())
    if bootflag_pages(img):
        old = bootflag_text(img, bootflag_pages(img)[0])
        entries = [e for e in old.split(b'\0') if e and not e.startswith(b'repartition=')]
        entries.append(b'repartition=' + (b'40' if args.game_area == '40' else b'2'))
        write_bootflag(img, b'\0'.join(entries))
        print('PSX2: bootflag.txt =', b'\0'.join(entries))
    elif opt_entries(img, 'repartition.opt'):
        restore_opt(img, 'repartition.opt')
        if args.game_area != '40' and not restore_opt(img, 'delete_game_area.opt'):
            sys.exit('PSX1: no entry of delete_game_area.opt to restore, only the 40 GB game area is possible')
        for base, mode in opt_entries(img, 'delete_game_area.opt') if args.game_area == '40' else []:
            if mode & ENTRY_EXISTS:
                sys.exit('PSX1: delete_game_area.opt exists, the game area would be 2 GB')
        print('PSX1: repartition.opt restored, game area', '40 GB' if args.game_area == '40' else '2 GB')
    else:
        sys.exit('neither bootflag.txt (PSX2) nor a repartition.opt entry (PSX1) found')
    open(args.xfrom, 'wb').write(img)


def cmd_bootflag(args):
    img = bytearray(open(args.xfrom, 'rb').read())
    pages = bootflag_pages(img)
    if not pages:
        sys.exit('no bootflag.txt page found (not a PSX2 XFROM?)')
    if args.text is None:
        for base in pages:
            print('%#x' % base, bootflag_text(img, base))
        return
    text = args.text.encode('latin1').decode('unicode_escape').encode('latin1')
    write_bootflag(img, text)
    open(args.xfrom, 'wb').write(img)
    print('written:', text)


# APA listing


class Disk:
    def __init__(self, path):
        self.f = open(path, 'rb')
        self.f.seek(-512, 2)
        foot = self.f.read(512)
        self.vhd = foot[:8] == b'conectix'
        if self.vhd:
            if struct.unpack('>I', foot[60:64])[0] != 3:
                sys.exit('only dynamic VHDs are supported')
            self.f.seek(struct.unpack('>Q', foot[16:24])[0])
            h = self.f.read(1024)
            bat = struct.unpack('>Q', h[16:24])[0]
            self.entries, self.bsize = struct.unpack('>II', h[28:36])
            self.f.seek(bat)
            self.bat = struct.unpack('>%dI' % self.entries, self.f.read(4 * self.entries))
            self.bitmap = ((self.bsize // 512 + 7) // 8 + 511) // 512 * 512

    def read(self, lba, n=1):
        if not self.vhd:
            self.f.seek(lba * 512)
            return self.f.read(n * 512).ljust(n * 512, b'\0')
        out = b''
        for s in range(lba, lba + n):
            blk, off = divmod(s * 512, self.bsize)
            if blk >= self.entries or self.bat[blk] == 0xFFFFFFFF:
                out += bytes(512)
            else:
                self.f.seek(self.bat[blk] * 512 + self.bitmap + off)
                out += self.f.read(512)
        return out


def list_apa(disk, start):
    h = disk.read(start)
    # the PS2 area is little endian, the DVR area (written by the DVRP) big endian
    e = '>' if struct.unpack('>I', h[4:8])[0] == 0x00415041 else '<'
    lba, seen = start, set()
    while lba not in seen:
        seen.add(lba)
        h = disk.read(lba)
        magic, nxt = struct.unpack(e + 'II', h[4:12])
        if magic != 0x00415041:
            print('  %#011x: no APA header' % lba)
            return
        name = h[16:48].split(b'\0')[0].decode('latin1') or '(empty)'
        pstart, length = struct.unpack(e + 'II', h[0x40:0x48])
        print('  %#011x - %#011x  %8.2f GiB  %s' % (pstart, pstart + length, length / 2097152, name))
        if nxt < start:
            return
        lba = nxt


def cmd_list(args):
    disk = Disk(args.image)
    if disk.vhd:
        print('dynamic VHD, %.2f GiB' % (disk.entries * disk.bsize / 2 ** 30))
    for s in [int(args.sector, 0)] if args.sector else [0, 40_000_000_000 // 512]:
        print('APA at %#x:' % s)
        list_apa(disk, s)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest='cmd', required=True)
    r = sub.add_parser('repartition', help='set the repartition flag in an XFROM image')
    r.add_argument('xfrom')
    r.add_argument('--game-area', choices=['40', 'small'], default='40')
    r.set_defaults(func=cmd_repartition)
    b = sub.add_parser('bootflag', help='PSX2: show or replace bootflag.txt (\\x00 separates entries)')
    b.add_argument('xfrom')
    b.add_argument('text', nargs='?')
    b.set_defaults(func=cmd_bootflag)
    l = sub.add_parser('list', help='list the APA partitions of an HDD image')
    l.add_argument('image')
    l.add_argument('sector', nargs='?')
    l.set_defaults(func=cmd_list)
    args = p.parse_args()
    args.func(args)


main()
