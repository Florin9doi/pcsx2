#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
# SPDX-License-Identifier: GPL-3.0+

"""Serve your own programme to "Check-i-TV" (SCPS-11011).

The game downloads a programme and plays it. A programme from the disc can be turned into a text file, edited and served.

  1. Pick a programme from the disc:   checkitv.py list game.iso
  2. Turn it into a text file:         checkitv.py extract game.iso show.yml --program 0
  3. Edit show.yml with a text editor. The comments at its top explain the format.
  4. Serve it:                         checkitv.py serve show.yml
     It is compressed on the fly. Saved changes are used the next time the game connects.
     Optional: "checkitv.py compress show.yml show.dat" writes the compressed file, which can be served as well.
  5. In PCSX2 select "i-mode Adaptor" for controller port 2 and enter the server's address and port
     (default 127.0.0.1:8080). Start the game and answer "iモード接続しますか？" with yes.
"""

# The formats and the replies were worked out from the game's code and data, there is no documentation. Needs proper
# testing beyond the programmes on the disc.

import argparse
import base64
import http.server
import os
import re
import struct
import sys
import threading
import time
import urllib.parse

try:
    import yaml
except ImportError:
    sys.exit("PyYAML is missing. Install it with: pip install pyyaml (or: apt install python3-yaml)")


class FormatError(Exception):
    pass


# ---------------------------------------------------------------------------------------------------------------------
# Disc
# ---------------------------------------------------------------------------------------------------------------------

SECTOR_SIZE = 2048

# File numbers in PRESENT.DAT of the programmes on the disc, in the order of the game's own table.
PROGRAM_FILES = [38, 37, 33, 32, 34, 30, 35, 27, 26, 23, 25, 24, 21, 36, 29, 22, 31, 28, 20, 19]


class Disc:
    """Reads files from PRESENT.DAT: "data", number of files, then offset and size of the index and of each file."""

    def __init__(self, path):
        self.base = 0
        if os.path.isdir(path):
            for name in ("data", "present.dat"):
                entry = next((entry for entry in os.listdir(path) if entry.lower() == name), None)
                if entry is None:
                    raise FormatError(f"{name} is not in {path}")
                path = os.path.join(path, entry)
        self.file = open(path, "rb")
        if self.file.read(4) != b"data":
            self.base = self._find_in_iso()
        self.file.seek(self.base)
        magic, count = struct.unpack("<4sI", self.file.read(8))
        if magic != b"data":
            raise FormatError("PRESENT.DAT has an unknown format")
        self.table = list(struct.iter_unpack("<2I", self.file.read(8 * count)))

    def _find_in_iso(self):
        self.file.seek(16 * SECTOR_SIZE)
        descriptor = self.file.read(SECTOR_SIZE)
        if descriptor[1:6] != b"CD001":
            raise FormatError("this is not an ISO image")
        extent = self._extent(descriptor[156:190])
        for name in (b"DATA", b"PRESENT.DAT"):
            extent = self._find_record(extent, name)
        return extent[0] * SECTOR_SIZE

    @staticmethod
    def _extent(record):
        return struct.unpack_from("<I", record, 2)[0], struct.unpack_from("<I", record, 10)[0]

    def _find_record(self, extent, wanted):
        self.file.seek(extent[0] * SECTOR_SIZE)
        data = self.file.read(extent[1])
        for sector in range(0, len(data), SECTOR_SIZE):
            pos = sector
            while pos < sector + SECTOR_SIZE and data[pos] != 0:
                name = data[pos + 33:pos + 33 + data[pos + 32]]
                if name.split(b";")[0].upper() == wanted:
                    return self._extent(data[pos:pos + data[pos]])
                pos += data[pos]
        raise FormatError(f"{wanted.decode()} is not on this disc, is it Check-i-TV?")

    def read_program(self, number):
        # The first entry of the table describes the index itself.
        offset, size = self.table[PROGRAM_FILES[number] + 1]
        self.file.seek(self.base + offset)
        return decompress(self.file.read(size))


# ---------------------------------------------------------------------------------------------------------------------
# Compression: BWT, move to front, zero run lengths, Huffman, and a checksum after every 0x200 bytes
# ---------------------------------------------------------------------------------------------------------------------

BLOCK_SIZE = 0x200
END = 256  # Huffman symbol


def checksum(block):
    block += b"\0" * (len(block) & 1)
    total = sum(struct.unpack(f"<{len(block) // 2}H", block))
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return ~total & 0xFFFF


def touch(table, index):
    """The game's variant of move to front: only the second entry can become the first one."""
    if index == 1:
        table[0], table[1] = table[1], table[0]
    elif index > 1:
        table.insert(1, table.pop(index))


def mtf_encode(data):
    table = list(range(256))
    result = bytearray()
    for value in data:
        index = table.index(value)
        result.append(index)
        touch(table, index)
    return result


def mtf_decode(data):
    table = list(range(256))
    result = bytearray()
    for index in data:
        result.append(table[index])
        touch(table, index)
    return result


def rle_encode(data):
    return re.sub(rb"\0{1,255}", lambda match: bytes((0, len(match[0]))), bytes(data))


def rle_decode(data, size=None):
    """Returns the data and the number of bytes used. Stops at the given size."""
    result = bytearray()
    pos = 0
    while (pos < len(data)) if size is None else (len(result) < size):
        if data[pos] == 0:
            result += bytes(data[pos + 1])
            pos += 2
        else:
            result.append(data[pos])
            pos += 1
    return result, pos


def huffman_tree(frequencies):
    """Has to pick the same nodes as the game. Returns the root and the children of each inner node."""
    nodes = list(frequencies) + [1]  # the end symbol
    children = {}
    while True:
        used = sorted((value, index) for index, value in enumerate(nodes) if value)
        if len(used) == 1:
            return used[0][1], children
        (value1, node1), (value2, node2) = used[:2]
        nodes[node1] = nodes[node2] = 0
        children[len(nodes)] = (node2, node1)
        nodes.append(value1 + value2)


def sorted_rotations(data):
    size = len(data)
    rank = list(data)
    step = 1
    while True:
        keys = [rank[i] * (size + 256) + rank[(i + step) % size] for i in range(size)]
        rows = sorted(range(size), key=keys.__getitem__)
        rank = [0] * size
        for previous, row in zip(rows, rows[1:]):
            rank[row] = rank[previous] + (keys[previous] != keys[row])
        if rank[rows[-1]] == size - 1 or step >= size:
            return rows
        step *= 2


def compress(data):
    rows = sorted_rotations(data)
    symbols = rle_encode(mtf_encode(data[row - 1] for row in rows))
    counts = [symbols.count(value) for value in range(256)]
    frequencies = [count and max(1, count * 255 // max(counts)) for count in counts]

    root, children = huffman_tree(frequencies)
    codes = {}
    pending = [(root, "")]
    while pending:
        node, code = pending.pop()
        if node > END:
            pending += [(children[node][0], code + "0"), (children[node][1], code + "1")]
        else:
            codes[node] = code
    bits = "".join(codes[symbol] for symbol in symbols) + codes[END]
    bits += "0" * (-len(bits) % 8)

    packed = struct.pack("<I", len(data)) + rle_encode(mtf_encode(frequencies)) + struct.pack("<I", rows.index(0))
    packed += int(bits, 2).to_bytes(len(bits) // 8, "big")
    blocks = [packed[i:i + BLOCK_SIZE] for i in range(0, len(packed), BLOCK_SIZE)]
    return b"".join(block + struct.pack("<H", checksum(block)) for block in blocks)


def decompress(data):
    packed = b""
    for pos in range(0, len(data), BLOCK_SIZE + 2):
        block = data[pos:pos + BLOCK_SIZE + 2]
        if struct.pack("<H", checksum(block[:-2])) != block[-2:]:
            raise FormatError("bad checksum in the compressed data")
        packed += block[:-2]

    size, = struct.unpack_from("<I", packed)
    frequencies, used = rle_decode(packed[4:], 256)
    first_row, = struct.unpack_from("<I", packed, 4 + used)
    root, children = huffman_tree(mtf_decode(frequencies))
    bits = (byte >> shift & 1 for byte in packed[8 + used:] for shift in range(7, -1, -1))
    symbols = bytearray()
    while True:
        node = root
        while node > END:
            node = children[node][next(bits)]
        if node == END:
            break
        symbols.append(node)

    last_column = mtf_decode(rle_decode(symbols)[0])
    if len(last_column) != size:
        raise FormatError("the compressed data is damaged")
    order = sorted(range(size), key=last_column.__getitem__)
    result = bytearray()
    row = first_row
    for _ in range(size):
        row = order[row]
        result.append(last_column[row])
    return bytes(result)


# ---------------------------------------------------------------------------------------------------------------------
# Text: EUC-JP, zero terminated. 01h starts a two byte control code, 01 32 is a line break.
# ---------------------------------------------------------------------------------------------------------------------

LINE_BREAK = 0x32


def decode_text(data):
    result = ""
    for part in re.findall(rb"\x01.|[^\x01]+", data, re.DOTALL):
        if part[0] != 1:
            result += part.decode("euc_jp")
        elif part[1] == LINE_BREAK:
            result += "\n"
        else:
            result += f"<{part[1]:02x}>"
    return result


def encode_text(text):
    result = b""
    for part in re.findall(r"<[0-9a-fA-F]{2}>|.", str(text), re.DOTALL):
        if part == "\n":
            result += bytes((1, LINE_BREAK))
        elif len(part) == 4:
            code = int(part[1:3], 16)
            if code == 0:
                raise FormatError("<00> is not a control code")
            result += bytes((1, code))
        else:
            # The font only has full width characters.
            if part == " ":
                part = "\u3000"
            elif "!" <= part <= "~":
                part = chr(ord(part) + 0xFEE0)
            try:
                result += part.encode("euc_jp")
            except UnicodeEncodeError:
                raise FormatError(f"the game has no character '{part}' (in the text '{text}')") from None
    return result


def read_string(pool, offset):
    if not 0 <= offset < len(pool):
        raise FormatError("text offset out of range")
    return decode_text(pool[offset:pool.index(b"\0", offset)])


def align(data, fill=b"\0"):
    return data + fill * (-len(data) % 16)


# ---------------------------------------------------------------------------------------------------------------------
# Sections of a programme
# ---------------------------------------------------------------------------------------------------------------------

# Commands of the text track. The names are from the game's symbols, except for "bubble" (InaRqFkds).
TEXT_COMMANDS = (
    "wait bubble SetFkdsTail RqMask SetMaskPos RqBelt rqmodel settext setloop killmodel SSRqNega setautoloop setspeed "
    "nextpage RqScroll SetScrollPos rqnull setpos SetFkdsPos SetFkdsSize ranking textcolor lcolor lvector ambient "
    "modeldisp SetFkdsPageMode modelpos modelrot modelsize modelpos2 modelrot2 modelsize2 SetFkdsPageModeWaitTime "
    "RqBoard RqGraph SetGraphItem modelcolor modelcolor2 SetBoardPos pikapika SetBoardColor SetGraphItem2 sound cmtext "
    "modeltiming SetFkdsStartPos").split()

# Which one of the six parameters is a text.
TEXT_PARAMETER = {"bubble": 5, "RqMask": 4, "RqBelt": 4, "settext": 4, "nextpage": 4, "RqScroll": 4, "RqBoard": 4,
                  "SetGraphItem": 4, "SetGraphItem2": 4, "cmtext": 4}

STAGE_COMMANDS = (
    "display motion image setTiming bindCamera CameraPan CameraHold fadeIn fadeOut CameraIntpl SetAmbient "
    "StageCameraAdd StageLightAdd bindLight StageChangeTex effectDispatch LoadCommonData translate scale SetTexInScript "
    "SwitchMdlLighting StageMatrixBind2Chara StageObjChgTex StageObjChgTex2 InitBindRender SetObjZClamp ObjDuplicate "
    "fadeSetColor").split()
STAGE_END = 0xFF

QUESTION_TYPES = ["choice", "word", "free"]


def command_number(names, name):
    if name not in names:
        raise FormatError(f"unknown command '{name}'")
    return names.index(name)


def parse_text_track(data):
    magic, pool_size, count, _ = struct.unpack_from("<4s3I", data)
    if magic != b"ITB\0":
        raise FormatError("not a text track")
    pool = data[16:16 + pool_size]
    start = 16 + pool_size + (-pool_size % 16)
    commands = []
    for i in range(count):
        number, frame, *args = struct.unpack_from("<2H6h", data, start + 16 * i)
        command = {"at": frame, "do": TEXT_COMMANDS[number], "args": args}
        if command["do"] in TEXT_PARAMETER:
            command["text"] = read_string(pool, args.pop(TEXT_PARAMETER[command["do"]]))
        commands.append(command)
    return commands


def build_text_track(commands):
    pool = b"\0" if commands else b""
    records = b""
    for command in commands:
        name = command["do"]
        args = list(command["args"])
        if name in TEXT_PARAMETER:
            text = encode_text(command.get("text") or "")
            args.insert(TEXT_PARAMETER[name], len(pool) if text else 0)
            if text:
                pool += text + b"\0"
        if len(pool) > 0x7FFF:
            raise FormatError("too much text in one corner")
        if len(args) != 6:
            raise FormatError(f"'{name}' at frame {command['at']} has the wrong number of args")
        records += struct.pack("<2H6h", command_number(TEXT_COMMANDS, name), command["at"], *args)
    return struct.pack("<4s3I", b"ITB\0", len(pool), len(commands), 0) + align(pool, b"w") + records


def parse_stage_track(data):
    lines = []
    pos = 0
    while data[pos + 2] != STAGE_END:
        frame, number, length = struct.unpack_from("<HBB", data, pos)
        pos += 4
        lines.append(f"{frame} {STAGE_COMMANDS[number]} {data[pos:pos + length].hex()}".strip())
        pos += length
    # The end command is followed by a table with commands that are repeated, which is not decoded.
    return {"commands": lines, "end": data[pos:].hex()}


def build_stage_track(track):
    data = b""
    for line in track["commands"]:
        frame, name, *args = line.split()
        args = bytes.fromhex("".join(args))
        data += struct.pack("<HBB", int(frame), command_number(STAGE_COMMANDS, name), len(args)) + args
    return data + bytes.fromhex(track["end"])


def parse_quiz(data):
    magic, number, pool_size, unknown1, unknown2, unknown3, count, unknown4, year, month, day, image = \
        struct.unpack_from("<4sI2H2hHhH2Bh", data)
    if magic != b"QTB\0":
        raise FormatError("not a quiz")
    pool = data[32:32 + pool_size]
    pos = 32 + pool_size + (-pool_size % 16)
    questions = []
    for _ in range(count):
        kind, unknown5, text, note = struct.unpack_from("<4H", data, pos)
        question = {"type": QUESTION_TYPES[kind], "unknown": unknown5, "text": read_string(pool, text)}
        if note:
            question["note"] = read_string(pool, note)
        pos += 16
        if kind == 0:
            multiple, choices = struct.unpack_from("<2H", data, pos)
            question["multiple"] = multiple
            question["choices"] = [read_string(pool, offset)
                                   for offset in struct.unpack_from(f"<{choices}H", data, pos + 4)]
            pos += 4 + 2 * choices + (-(4 + 2 * choices) % 16)
        questions.append(question)
    quiz = {"id": number, "date": f"{year}-{month:02}-{day:02}", "unknown": [unknown1, unknown2, unknown3, unknown4]}
    if image >= 0:
        quiz["image"] = pool[image:pool.index(b"\0", image)].decode("ascii")
    quiz["questions"] = questions
    return quiz


def build_quiz(quiz):
    pool = b""

    def add(text):
        nonlocal pool
        pool += text + b"\0"
        return len(pool) - len(text) - 1

    image = add(quiz["image"].encode("ascii")) if quiz.get("image") else -1
    records = b""
    for question in quiz["questions"]:
        kind = command_number(QUESTION_TYPES, question["type"])
        text = add(encode_text(question["text"]))
        note = add(encode_text(question["note"])) if question.get("note") else 0
        records += struct.pack("<4H8x", kind, question["unknown"], text, note)
        if kind == 0:
            choices = [add(encode_text(choice)) for choice in question["choices"]]
            records += align(struct.pack(f"<2H{len(choices)}H", question["multiple"], len(choices), *choices), b"w")
    year, month, day = (int(part) for part in str(quiz["date"]).split("-"))
    unknown = quiz["unknown"]
    header = struct.pack("<4sI2H2hHhH2Bh6x", b"QTB\0", quiz["id"], len(pool), *unknown[:3], len(quiz["questions"]),
                         unknown[3], year, month, day, image)
    return header + align(pool, b"w") + records


def to_yaml(data, parse=None, build=None):
    """Falls back to base64 if the data can't be described in a way that means exactly the same."""
    if parse:
        try:
            value = parse(data)
            rebuilt = build(value)
            if parse(rebuilt) == value and len(align(rebuilt)) <= len(align(data)):
                return value
        except (FormatError, IndexError, ValueError, struct.error):
            pass
    return "\n".join(re.findall(".{1,100}", base64.b64encode(data).decode()))


def from_yaml(value, build=None):
    return base64.b64decode(value) if isinstance(value, str) else build(value)


# ---------------------------------------------------------------------------------------------------------------------
# Programme
# ---------------------------------------------------------------------------------------------------------------------

HEADER_SIZE = 0x90
MAX_CORNERS = 16
MAX_PROGRAM_SIZE = 0x20000  # the game's buffer

YAML_HELP = """\
# A programme of Check-i-TV. To play it: checkitv.py serve <this file>
#
# It consists of "corners", scenes which are played one after another. Each has a length in frames (60 per second) and
# three tracks: characters (not decoded, base64), stage (camera, light, objects) and texts. You can remove or reorder
# corners, or copy them from other programmes.
#
# texts: a list of commands. "at" is the frame it starts at, keep them in this order. The easiest thing to change is
#   - at: 180
#     do: bubble                 speech bubble, args: speaker, style, ?, length in frames, ?
#     args: [4, 1, 4, 180, -1]
#     text: |-
#       Up to 3 lines
#       of 10 characters.
#   The letters appear one by one, so a long text needs a longer bubble.
#   Codes like <04> in a text change its color or size, <01> returns to the normal color. ASCII is converted to the
#   full width characters of the game's font.
# stage: "frame command parameters", the parameters are not decoded (hexadecimal).
# textures: TIM2 images (base64), used by the corners of the same programme.
# quizzes: surveys of the contribution corner (投稿コーナー). Without any, its list is empty and the game asks for the image
# of a survey that doesn't exist. Only the programmes 0, 4 and 6 have some, copy this section from them.
# The type is "choice", "word" (hiragana) or "free" (any text). "multiple: 1" allows several choices.
# messages: texts which are shown in between.
"""


def parse_program(data):
    corners, textures, quizzes, messages = struct.unpack_from("<4I", data)
    frames = struct.unpack_from("<16I", data, 0x10)
    ids = struct.unpack_from("<16h", data, 0x50)
    fades = struct.unpack_from("<16h", data, 0x70)
    offsets = struct.unpack_from(f"<{corners * 4 + textures + quizzes + messages}I", data, HEADER_SIZE)
    ends = sorted(set(offsets) | {len(data)})
    sections = [data[offset:ends[ends.index(offset) + 1]] if offset else None for offset in offsets]

    program = {"corners": []}
    for i in range(corners):
        characters, stage, texts, unused = sections[i * 4:i * 4 + 4]
        if unused:
            raise FormatError("unknown fourth track")
        corner = {"frames": frames[i], "id": ids[i], "fade": fades[i]}
        if texts:
            corner["texts"] = to_yaml(texts, parse_text_track, build_text_track)
        if stage:
            corner["stage"] = to_yaml(stage, parse_stage_track, build_stage_track)
        if characters:
            corner["characters"] = to_yaml(characters)
        program["corners"].append(corner)
    rest = sections[corners * 4:]
    program["textures"] = [to_yaml(section) for section in rest[:textures]]
    program["quizzes"] = [to_yaml(section, parse_quiz, build_quiz) for section in rest[textures:textures + quizzes]]
    program["messages"] = [to_yaml(section, parse_text_track, build_text_track)
                           for section in rest[textures + quizzes:]]
    return program


def build_program(program):
    corners = program["corners"]
    if not 1 <= len(corners) <= MAX_CORNERS:
        raise FormatError(f"a programme needs 1 to {MAX_CORNERS} corners")

    sections = []
    for number, corner in enumerate(corners, 1):
        try:
            for name, build in (("characters", None), ("stage", build_stage_track), ("texts", build_text_track)):
                sections.append(from_yaml(corner[name], build) if corner.get(name) is not None else None)
        except FormatError as error:
            raise FormatError(f"corner {number}, {name}: {error}") from None
        sections.append(None)
    lists = [(program.get(name) or [], build) for name, build in
             (("textures", None), ("quizzes", build_quiz), ("messages", build_text_track))]
    for values, build in lists:
        sections += [from_yaml(value, build) for value in values]

    def table(name, fill):
        return [corner[name] for corner in corners] + [fill] * (MAX_CORNERS - len(corners))

    header = struct.pack("<4I", len(corners), *(len(values) for values, _ in lists))
    header += struct.pack("<16I16h16h", *table("frames", 0), *table("id", -1), *table("fade", 0))
    start = HEADER_SIZE + 4 * len(sections)
    start += -start % 16
    offsets = []
    body = b""
    for section in sections:
        offsets.append(start + len(body) if section else 0)
        body += align(section or b"")
    data = (header + struct.pack(f"<{len(offsets)}I", *offsets)).ljust(start, b"\xff") + body
    if len(data) > MAX_PROGRAM_SIZE:
        raise FormatError(f"the programme is too large: {len(data)} of {MAX_PROGRAM_SIZE} bytes")
    return data


class Dumper(yaml.SafeDumper):
    def ignore_aliases(self, data):
        return True


def represent_str(dumper, value):
    return dumper.represent_scalar("tag:yaml.org,2002:str", value, style="|" if "\n" in value else None)


def represent_list(dumper, value):
    return dumper.represent_sequence("tag:yaml.org,2002:seq", value,
                                     flow_style=bool(value) and all(isinstance(item, int) for item in value))


def represent_dict(dumper, value):
    # One line per command, unless it has a text.
    return dumper.represent_mapping("tag:yaml.org,2002:map", value.items(),
                                    flow_style="do" in value and "text" not in value)


Dumper.add_representer(str, represent_str)
Dumper.add_representer(list, represent_list)
Dumper.add_representer(dict, represent_dict)


def save_program(program, path):
    with open(path, "w", encoding="utf-8") as file:
        file.write(YAML_HELP)
        yaml.dump(program, file, Dumper=Dumper, allow_unicode=True, sort_keys=False, width=1000)


def load_program(path):
    """Returns the compressed programme. Accepts a text file or an already compressed one."""
    if not path.lower().endswith((".yml", ".yaml")):
        with open(path, "rb") as file:
            data = file.read()
        try:
            parse_program(decompress(data))
        except (FormatError, IndexError, StopIteration, ValueError, struct.error) as error:
            raise FormatError(f"not a .yml file and not a compressed programme: {error}") from None
        return check_size(data)
    try:
        with open(path, encoding="utf-8") as file:
            data = compress(build_program(yaml.safe_load(file)))
    except KeyError as error:
        raise FormatError(f"{error} is missing") from None
    except yaml.YAMLError as error:
        raise FormatError(f"not valid YAML: {error}") from None
    except (AttributeError, TypeError, ValueError, struct.error) as error:
        raise FormatError(f"invalid value: {error}") from None
    return check_size(data)


def check_size(data):
    if len(data) > MAX_PARTS * MAX_PART_SIZE:
        raise FormatError(f"the programme is too large: {len(data)} of {MAX_PARTS * MAX_PART_SIZE} bytes, compressed")
    return data


# ---------------------------------------------------------------------------------------------------------------------
# Server
# ---------------------------------------------------------------------------------------------------------------------

# The game receives header and body in a buffer of 0x2FFC bytes. It counts the parts with a single digit.
MAX_PART_SIZE = 0x2C00
MAX_PARTS = 9

WEEKDAYS = ["Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"]
MONTHS = ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"]


class ProgramFile:
    def __init__(self, path):
        self.path = path
        self.lock = threading.Lock()
        self.time = None
        self.data = None

    def update(self):
        """Loads the file if it has changed."""
        with self.lock:
            changed = os.stat(self.path).st_mtime_ns
            if changed == self.time:
                return
            self.time = changed
            self.data = load_program(self.path)
            print(f"Loaded {self.path}, {len(self.data)} bytes compressed", flush=True)
            if not parse_program(decompress(self.data))["quizzes"]:
                print("Note: it has no quizzes, the contribution corner (投稿コーナー) will be empty and fail", flush=True)

    def try_update(self):
        try:
            self.update()
        except (OSError, FormatError) as error:
            print(f"Can't load {self.path}, using the previous version: {error}", flush=True)


def lines(*values):
    return "".join(value + "\r\n" for value in values).encode("ascii")


class Handler(http.server.BaseHTTPRequestHandler):
    program = None

    def do_GET(self):
        self.reply()

    def do_POST(self):
        self.reply()

    def reply(self):
        url = urllib.parse.urlsplit(self.path)
        query = dict(urllib.parse.parse_qsl(url.query))
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        if body:
            fields = urllib.parse.parse_qsl(body.decode("ascii", "replace"), encoding="shift_jis", errors="replace")
            print("  form:", dict(fields), flush=True)

        page = getattr(self, "page_" + url.path.removeprefix("/cgi/"), None) if url.path.startswith("/cgi/") else None
        if page is None:
            self.send_error(404)
            return
        data = page(query)
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def page_timeget(self, query):
        now = time.localtime()
        # Not strftime, the names must not depend on the locale.
        return lines(f"{WEEKDAYS[now.tm_wday]} {MONTHS[now.tm_mon - 1]} {now.tm_mday} "
                     f"{now.tm_hour:02}:{now.tm_min:02}:{now.tm_sec:02} {now.tm_year}")

    def page_psauth(self, query):
        # Other possible answers: PresentAuth-NG, PresentAuth-END.
        return lines("adminflag=0x0", "point=100", "member_no=0000000001", "reserve1=0")

    def page_getprog(self, query):
        """One part of the programme: position (First, Middle, Last, Only), type, data."""
        number = query.get("number", "")
        if number == "1":
            # Only here, the parts of a download must not be mixed up.
            self.program.try_update()
        data = self.program.data
        parts = [data[i:i + MAX_PART_SIZE] for i in range(0, len(data), MAX_PART_SIZE)]
        if not number.isdecimal() or not 1 <= int(number) <= len(parts):
            return lines("Program-NG")
        number = int(number)
        position = b"O" if len(parts) == 1 else b"F" if number == 1 else b"L" if number == len(parts) else b"M"
        return position + b"0" + parts[number - 1]

    def page_putusrinfo(self, query):
        return lines("Userinfo-OK")

    def page_putenquete(self, query):
        return lines("Enquete-OK")


# ---------------------------------------------------------------------------------------------------------------------
# Command line
# ---------------------------------------------------------------------------------------------------------------------

def command_list(args):
    disc = Disc(args.disc)
    for number in range(len(PROGRAM_FILES)):
        program = parse_program(disc.read_program(number))
        corners = program["corners"]
        texts = [command["text"] for corner in corners if isinstance(corner.get("texts"), list)
                 for command in corner["texts"] if command["do"] == "bubble" and command["text"]]
        first = " / ".join(re.sub(r"<..>|\s+", " ", text).strip() for text in texts[:3])
        minutes = sum(corner["frames"] for corner in corners) / 3600
        print(f"{number:2}: {len(corners):2} corners, {minutes:4.1f} min, {len(texts):3} speech bubbles  {first[:70]}")


def command_extract(args):
    if os.path.exists(args.file) and not args.force:
        raise FormatError(f"{args.file} exists already, use --force to overwrite it")
    save_program(parse_program(Disc(args.disc).read_program(args.program)), args.file)
    print(f"Wrote programme {args.program} to {args.file}. Edit it, then run: checkitv.py serve {args.file}")


def command_compress(args):
    if os.path.exists(args.output) and not args.force:
        raise FormatError(f"{args.output} exists already, use --force to overwrite it")
    data = load_program(args.file)
    with open(args.output, "wb") as file:
        file.write(data)
    print(f"Wrote {args.output}, {len(data)} bytes")


def command_serve(args):
    Handler.program = ProgramFile(args.file)
    Handler.program.update()
    server = http.server.ThreadingHTTPServer((args.host, args.port), Handler)
    print(f"Serving on {args.host}:{args.port}. Stop with Ctrl+C.", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True, metavar="command")
    disc_help = "ISO image, or the directory of the mounted disc"

    command = commands.add_parser("serve", help="send a programme to the game")
    command.add_argument("file", help="YAML file, or a compressed file")
    command.add_argument("--host", default="127.0.0.1", help="0.0.0.0 allows other computers (default: %(default)s)")
    command.add_argument("--port", type=int, default=8080, help="(default: %(default)s)")
    command.set_defaults(run=command_serve)

    command = commands.add_parser("list", help="show the programmes on the disc")
    command.add_argument("disc", help=disc_help)
    command.set_defaults(run=command_list)

    command = commands.add_parser("extract", help="write a programme from the disc to a text file")
    command.add_argument("disc", help=disc_help)
    command.add_argument("file", help="YAML file to write")
    command.add_argument("--program", type=int, default=0, choices=range(len(PROGRAM_FILES)), metavar="0-19",
                         help="number of the programme, see the list command (default: %(default)s)")
    command.add_argument("--force", action="store_true", help="overwrite the file")
    command.set_defaults(run=command_extract)

    command = commands.add_parser("compress", help="optional: write the compressed file")
    command.add_argument("file", help="YAML file")
    command.add_argument("output", help="compressed file to write, not named .yml")
    command.add_argument("--force", action="store_true", help="overwrite the file")
    command.set_defaults(run=command_compress)

    args = parser.parse_args()
    try:
        args.run(args)
    except (OSError, FormatError) as error:
        sys.exit(f"Error: {error}")


if __name__ == "__main__":
    main()
