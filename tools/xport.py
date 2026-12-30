#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
# SPDX-License-Identifier: GPL-3.0+

"""Copy saves between the PC and a PS2 memory card with Datel's X-Port or SharkPort.

This is the PC side of the USB link cable, it replaces Datel's program for Windows.

  1. In PCSX2 select "Link Cable (X-Port, SharkPort)" for a USB port and start the X-Port or SharkPort disc.
     It uses the memory card in slot 1.
  2. When the disc shows its menu:

  Show the saves on the card:           xport.py list
  Copy a save to the PC:                xport.py get BASLUS-20133ARKSFEX3
  Copy all saves to a folder:           xport.py get --all -o saves
  Copy saves to the card:               xport.py put save1.xps save2.sps
  Delete a save on the card:            xport.py delete BASLUS-20133ARKSFEX3
  Format the card, deletes all saves:   xport.py format --yes

  Show what is in a file (without PS2): xport.py show save1.xps

Writing and formatting is a lot faster if PCSX2 starts the disc with a full boot instead of a fast boot. This needs a BIOS
of the same region as the disc.

The files are the .xps and .sps files of X-Port and SharkPort, both have the same format.
"""

# The protocol was worked out from the disc's program (SLUS_200.90, version 2.23) and compared with XPort2.exe.
#
# Everything is sent in blocks of 4096 bytes, the rest of the last block is ignored. Numbers are big endian.
#   PC:  SYNC, command (1 byte), parameters, checksum
#   PS2: 0 or -1 if the checksum was wrong (4 bytes, in a block of its own), then the reply and its checksum, which
#        includes the first 4 bytes.
# A file or folder is a structure of 96 bytes (little endian), which is also used in the save files.

import argparse
import os
import re
import socket
import struct
import sys

DEFAULT_PORT = 23010
BLOCK_SIZE = 4096
SYNC = bytes.fromhex("1306197409121966")

CMD_CHECK_CARD = 2
CMD_FIRST_ENTRY = 3
CMD_NEXT_ENTRY = 4
CMD_READ_FILE = 5
CMD_DELETE_FOLDER = 8
CMD_DELETE_FILE = 9
CMD_CREATE_FOLDER = 10
CMD_CREATE_FILE = 11
CMD_FREE_SPACE = 14
CMD_FORMAT = 15

# The two bytes of the mode are swapped compared to other tools.
MODE_FILE = 0x1000
MODE_FOLDER = 0x2000

MAX_NAME = 31
CLUSTER_SIZE = 1024  # The free space is counted in these


class XPortError(Exception):
    pass


class Entry:
    """A file or folder on the memory card."""

    # Name, size (folders: number of entries), first cluster, index of the entry, mode, created, modified
    FORMAT = "<64sIIII8s8s"
    SIZE = struct.calcsize(FORMAT)

    def __init__(self, data):
        self.raw = data
        name, self.size, _, _, self.mode, self.created, self.modified = struct.unpack(self.FORMAT, data)
        self.name = name.split(b"\0")[0].decode("ascii", "replace")

    @property
    def is_folder(self):
        return bool(self.mode & MODE_FOLDER)

    @property
    def is_file(self):
        return bool(self.mode & MODE_FILE)

    @property
    def date(self):
        _, second, minute, hour, day, month, year = struct.unpack("<6BH", self.modified)
        return f"{year:04}-{month:02}-{day:02} {hour:02}:{minute:02}"


def is_valid_name(name):
    # The names become file names on the PC, and "?" and "*" are not allowed on the card.
    return bool(re.fullmatch(r"[ -~]{1,%d}" % MAX_NAME, name)) and name not in (".", "..") and not re.search(r'[/\\?*:<>|"]', name)


# The connection to the PS2


class Link:
    def __init__(self, host, port):
        try:
            self.socket = socket.create_connection((host, port), timeout=5)
        except OSError as e:
            raise XPortError(f"Can't connect to {host}:{port} ({e}). Is the link cable selected and the disc running?") from e
        self.socket.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.buffer = b""
        self.sum = 0

    def close(self):
        self.socket.close()

    @staticmethod
    def add_checksum(total, data):
        for byte in data:
            total = (total * 2 + byte) & 0xFFFFFFFF
        return total

    def receive(self, size):
        result = bytearray()
        while len(result) < size:
            if not self.buffer:
                self.buffer = self.receive_block()
            part = self.buffer[: size - len(result)]
            self.buffer = self.buffer[len(part) :]
            result += part
        self.sum = self.add_checksum(self.sum, result)
        return bytes(result)

    def receive_block(self):
        block = bytearray()
        while len(block) < BLOCK_SIZE:
            try:
                data = self.socket.recv(BLOCK_SIZE - len(block))
            except socket.timeout:
                raise XPortError("The PS2 doesn't answer. Does the disc show its menu?") from None
            except OSError as e:
                raise XPortError(f"The connection was lost ({e}).") from e
            if not data:
                raise XPortError("The emulator has closed the connection.")
            block += data
        return bytes(block)

    def receive_int(self):
        return struct.unpack(">i", self.receive(4))[0]

    def command(self, command, parameters=b"", timeout=30):
        """Sends a command. The caller has to read the reply and call finish(), if the command has one."""
        data = bytes([command]) + parameters
        data = SYNC + data + struct.pack(">I", self.add_checksum(0, SYNC + data))
        data += bytes(-len(data) % BLOCK_SIZE)
        self.socket.settimeout(timeout)
        try:
            self.socket.sendall(data)
        except OSError as e:
            raise XPortError(f"The connection was lost ({e}).") from e

        self.sum = 0
        self.buffer = b""
        if self.receive_int() != 0:
            raise XPortError("The PS2 has received wrong data.")
        self.buffer = b""

    def finish(self):
        expected = self.sum
        if self.receive_int() & 0xFFFFFFFF != expected:
            raise XPortError("Wrong checksum in the reply of the PS2.")
        self.buffer = b""


class Card:
    def __init__(self, link):
        self.link = link
        self.check_card()

    def check_card(self):
        # Makes the PS2 read the card again. The result is 0 even for an unformatted card.
        self.link.command(CMD_CHECK_CARD)
        self.link.receive_int()
        self.link.finish()

    def check_formatted(self):
        if self.get_free_space()[0] <= 0:
            raise XPortError("There is no formatted PS2 memory card in slot 1.")

    def format(self):
        self.link.command(CMD_FORMAT, b"FORMAT 8MEG".ljust(16, b"\0"), timeout=300)
        result = self.link.receive_int()
        self.link.finish()
        # The PS2 reports success even if it did nothing, that's the case with a card which was never formatted.
        self.check_card()
        if result != 0 or self.get_free_space()[0] <= 0:
            raise XPortError("The PS2 can't format this memory card. Use the PS2 browser for a new card.")

    def get_free_space(self):
        """Returns the size of the card in MB (0 if it isn't formatted) and the free space in KB."""
        self.link.command(CMD_FREE_SPACE)
        result = self.link.receive_int(), self.link.receive_int()
        self.link.finish()
        return result

    def get_entries(self, folder=""):
        result = []
        self.link.command(CMD_FIRST_ENTRY, folder.encode("ascii").ljust(64, b"\0"))
        while True:
            found = self.link.receive_int()
            entry = Entry(self.link.receive(Entry.SIZE))
            self.link.finish()
            if found != 0:
                return result
            if entry.name not in (".", ".."):
                result.append(entry)
            self.link.command(CMD_NEXT_ENTRY)

    def read_file(self, entry):
        self.link.command(CMD_READ_FILE, entry.raw)
        data = self.link.receive(entry.size)
        self.link.finish()
        return data

    def delete(self, entry):
        # This also deletes the files in a folder. Never delete these first: the PS2 toggles the bits which mark
        # files and clusters as used, so deleting them a second time marks the clusters as used again.
        if entry.is_folder:
            files = self.get_entries(entry.name)
            if any(file.is_folder for file in files):
                raise XPortError(f"{entry.name} contains another folder, this is not supported.")
            # The size counts all entries with "." and "..". The PS2 doesn't show deleted and protected files, but would
            # also toggle these. The clusters of a deleted file may already belong to another save.
            if entry.size != len(files) + 2:
                raise XPortError(f"{entry.name} contains deleted or protected files, X-Port could damage other saves "
                    "when it deletes this folder. Delete it in the PS2 browser.")
        self.link.command(CMD_DELETE_FOLDER if entry.is_folder else CMD_DELETE_FILE, entry.raw)
        result = self.link.receive_int()
        self.link.finish()
        if result != 0:
            raise XPortError(f"The PS2 can't delete {entry.name}.")

    # The results of the next two commands can't be used: after a fast boot the PS2 reports every write as failed.
    # The BIOS sets the terminator byte of the memory card to 5Ah, without that the disc doesn't notice the end of an erase.

    def create_folder(self, name):
        self.link.command(CMD_CREATE_FOLDER, name.encode("ascii").ljust(32, b"\0"))
        self.link.receive_int()
        self.link.finish()

    def create_file(self, folder, name, data):
        parameters = folder.raw + name.encode("ascii").ljust(32, b"\0") + struct.pack(">I", len(data)) + data
        self.link.command(CMD_CREATE_FILE, parameters, timeout=60 + len(data) / 5000)
        self.link.receive_int()
        self.link.finish()

    def is_same(self, save):
        """Reads a save from the card and compares it."""
        files = [entry for entry in self.get_entries(save.folder.name) if entry.is_file]
        if [(entry.name, entry.size) for entry in files] != [(entry.name, len(data)) for entry, data in save.files]:
            return False
        return all(self.read_file(entry) == data for entry, (_, data) in zip(files, save.files))

    def find(self, name):
        for entry in self.get_entries():
            if entry.name == name:
                return entry
        return None


# Save files


class Save:
    """A folder of the memory card in an .xps or .sps file."""

    MAGIC = b"SharkPortSave"
    # Size of the header, entry, zero, number of files (1 for files), created, title in ASCII and in Shift-JIS, zero
    HEADER = "<H96sII8s64s64s8x"
    HEADER_SIZE = struct.calcsize(HEADER)

    def __init__(self, folder, files, title="", date="", comment=""):
        self.folder = folder
        self.files = files  # Pairs of entry and data
        self.title = title
        self.date = date
        self.comment = comment

    @staticmethod
    def checksum(data):
        total = 0
        for byte in data:
            total = (total + (byte << (total % 24))) & 0xFFFFFFFF
        return total

    @classmethod
    def load(cls, path):
        with open(path, "rb") as f:
            data = f.read()
        position = 0

        def read(size):
            nonlocal position
            if size > len(data) - position:
                raise XPortError(f"{path} is damaged, it ends too early.")
            position += size
            return data[position - size : position]

        def read_int():
            return struct.unpack("<I", read(4))[0]

        def read_header():
            size = struct.unpack("<H", read(2))[0]
            if size < 2 + Entry.SIZE:
                raise XPortError(f"{path} is damaged.")
            entry = Entry(read(size - 2)[: Entry.SIZE])
            if not is_valid_name(entry.name):
                raise XPortError(f"{path} contains the name {entry.name!r}, which is not allowed.")
            return entry

        if data[:4] != struct.pack("<I", len(cls.MAGIC)) or data[4 : 4 + len(cls.MAGIC)] != cls.MAGIC:
            raise XPortError(f"{path} is not an X-Port or SharkPort save.")
        read(4 + len(cls.MAGIC))
        if read_int() != 0:
            raise XPortError(f"{path} is not a PS2 save.")
        texts = [read(read_int()).decode("cp1252", "replace") for _ in range(3)]

        contents = read(read_int())
        if read_int() != cls.checksum(contents):
            raise XPortError(f"{path} is damaged, the checksum is wrong.")

        position -= len(contents) + 4
        folder = read_header()
        if not folder.is_folder:
            raise XPortError(f"{path} doesn't start with a folder.")
        files = []
        for _ in range(max(folder.size - 2, 0)):  # Without "." and ".."
            entry = read_header()
            if not entry.is_file:
                raise XPortError(f"{path} contains the folder {entry.name}, this is not supported.")
            files.append((entry, read(entry.size)))
        return cls(folder, files, *texts)

    def write(self, path):
        title = get_title_bytes(dict((entry.name, data) for entry, data in self.files).get("icon.sys", b""))
        ascii_title = title.decode("shift_jis", "replace").translate(FULL_WIDTH).encode("ascii", "replace")

        def pack(entry, count, name, long_name):
            return struct.pack(self.HEADER, self.HEADER_SIZE, entry.raw, 0, count, entry.created, name, long_name)

        # The PS2 doesn't report the protected files, so the size of the folder can be too high.
        raw = bytearray(self.folder.raw)
        struct.pack_into("<I", raw, 64, len(self.files) + 2)
        contents = pack(Entry(bytes(raw)), len(self.files), ascii_title[:63], title[:63])
        for entry, data in self.files:
            contents += pack(entry, 1, entry.name.encode("ascii"), b"") + data

        result = struct.pack("<I", len(self.MAGIC)) + self.MAGIC + struct.pack("<I", 0)
        for text in (self.title, self.date, self.comment):
            text = text.encode("cp1252", "replace")
            result += struct.pack("<I", len(text)) + text
        result += struct.pack("<I", len(contents)) + contents + struct.pack("<I", self.checksum(contents))
        with open(path, "wb") as f:
            f.write(result)


FULL_WIDTH = {0x3000: " ", **{0xFEE0 + i: chr(i) for i in range(0x21, 0x7F)}}


def get_title_bytes(icon_sys):
    if icon_sys[:4] != b"PS2D":
        return b""
    return icon_sys[0xC0 : 0xC0 + 68].split(b"\0")[0]


def get_title(icon_sys):
    data = get_title_bytes(icon_sys)
    split = struct.unpack_from("<H", icon_sys, 6)[0] if data else 0
    lines = [part.decode("shift_jis", "replace").translate(FULL_WIDTH).strip() for part in (data[:split], data[split:])]
    return " ".join(line for line in lines if line)


# Commands


def list_saves(card):
    for folder in card.get_entries():
        if not folder.is_folder:
            print(f"{folder.name:<32} {folder.size:>8}  {folder.date}  (file)")
            continue
        files = card.get_entries(folder.name)
        icon = next((file for file in files if file.name == "icon.sys" and file.size < 4096), None)
        title = get_title(card.read_file(icon)) if icon else ""
        print(f"{folder.name:<32} {sum(file.size for file in files):>8}  {folder.date}  {title}")
    size, free = card.get_free_space()
    print(f"{free} KB free on the {size} MB card")


def get_saves(card, names, output, overwrite):
    folders = [entry for entry in card.get_entries() if entry.is_folder]
    if names:
        missing = set(names) - {folder.name for folder in folders}
        if missing:
            raise XPortError(f"Not on the memory card: {', '.join(sorted(missing))}")
        folders = [folder for folder in folders if folder.name in names]

    os.makedirs(output, exist_ok=True)
    for folder in folders:
        if not is_valid_name(folder.name):
            print(f"Skipped {folder.name!r}, the name can't be used for a file.", file=sys.stderr)
            continue
        path = os.path.join(output, folder.name + ".xps")
        if os.path.exists(path) and not overwrite:
            raise XPortError(f"{path} already exists, use --overwrite to replace it.")

        files = []
        for entry in card.get_entries(folder.name):
            if not entry.is_file:
                raise XPortError(f"{folder.name} contains the folder {entry.name}, this is not supported.")
            files.append((entry, card.read_file(entry)))
        title = get_title(next((data for entry, data in files if entry.name == "icon.sys"), b""))
        Save(folder, files, title or folder.name, folder.date).write(path)
        print(f"{folder.name} -> {path}")


def put_saves(card, paths, overwrite):
    # Check all files first
    saves = [(path, Save.load(path)) for path in paths]
    for path, save in saves:
        name = save.folder.name
        existing = card.find(name)
        if existing and not overwrite:
            raise XPortError(f"{name} is already on the memory card, use --overwrite to replace it.")

        def get_clusters(sizes):
            # The files, and the entries of the files and the folder (two in a cluster, with "." and "..")
            return sum(-(-size // CLUSTER_SIZE) for size in sizes) + (len(sizes) + 1) // 2 + 2

        needed = get_clusters([entry.size for entry, _ in save.files])
        _, free = card.get_free_space()
        if existing:
            free += sum(-(-entry.size // CLUSTER_SIZE) for entry in card.get_entries(name))
        if needed > free:
            raise XPortError(f"{name} needs {needed} KB, but only {free} KB are free on the memory card.")

        if existing:
            card.delete(existing)
        card.create_folder(name)
        for entry, data in save.files:
            # The number of files in the folder changes, so its entry has to be read again.
            folder = card.find(name)
            if not folder:
                raise XPortError(f"The PS2 didn't create the folder {name}.")
            card.create_file(folder, entry.name, data)
        if not card.is_same(save):
            raise XPortError(f"{name} was not written correctly to the memory card.")
        print(f"{path} -> {name}")


def delete_saves(card, names):
    entries = [(name, card.find(name)) for name in names]
    missing = [name for name, entry in entries if not entry]
    if missing:
        raise XPortError(f"Not on the memory card: {', '.join(missing)}")
    for name, entry in entries:
        card.delete(entry)
        print(f"Deleted {name}")


def show_file(path):
    save = Save.load(path)
    print(f"{path}: {save.folder.name}")
    for text in (save.title, save.date, save.comment):
        if text.strip():
            print("  " + " ".join(text.split()))
    for entry, _ in save.files:
        print(f"  {entry.name:<32} {entry.size:>8}  {entry.date}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host", default="127.0.0.1", help="address of the emulator (default: %(default)s)")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT, help="port of the link cable (default: %(default)s)")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("list", help="show the saves on the memory card")
    get = commands.add_parser("get", help="copy saves from the memory card to files")
    get.add_argument("names", nargs="*", metavar="NAME")
    get.add_argument("--all", action="store_true", help="copy all saves")
    get.add_argument("-o", "--output", default=".", help="folder for the files (default: the current one)")
    get.add_argument("--overwrite", action="store_true", help="replace files which already exist")
    put = commands.add_parser("put", help="copy save files to the memory card")
    put.add_argument("files", nargs="+", metavar="FILE")
    put.add_argument("--overwrite", action="store_true", help="replace saves which are already on the card")
    delete = commands.add_parser("delete", help="delete saves on the memory card")
    delete.add_argument("names", nargs="+", metavar="NAME")
    format_card = commands.add_parser("format", help="format the memory card (8 MB), this deletes all saves")
    format_card.add_argument("--yes", action="store_true", required=True, help="confirm that all saves will be deleted")
    show = commands.add_parser("show", help="show the contents of save files")
    show.add_argument("files", nargs="+", metavar="FILE")
    args = parser.parse_args()

    if args.command == "get" and bool(args.names) == args.all:
        parser.error("get needs either names or --all")

    try:
        if args.command == "show":
            for path in args.files:
                show_file(path)
            return 0

        link = Link(args.host, args.port)
        try:
            card = Card(link)
            if args.command == "format":
                card.format()
                print("The memory card was formatted.")
                return 0
            card.check_formatted()
            if args.command == "list":
                list_saves(card)
            elif args.command == "get":
                get_saves(card, args.names, args.output, args.overwrite)
            elif args.command == "put":
                put_saves(card, args.files, args.overwrite)
            elif args.command == "delete":
                delete_saves(card, args.names)
        finally:
            link.close()
    except (XPortError, OSError) as e:
        print(f"Error: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
