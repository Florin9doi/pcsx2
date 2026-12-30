#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
# SPDX-License-Identifier: GPL-3.0+

"""Serve the i-mode download of "America Oudan Ultra Quiz" (アメリカ横断ウルトラクイズ, SLPS-25106).

The game downloads one small file, http://www.pg-net.co.jp/imode/uq_imode.dat. It is a list of questions which the game
must not ask any more, because they are faulty or outdated. Any valid download also unlocks 50 additional true/false
questions, which are already on the disc.

  1. Start the server:                 ultraquiz.py serve
     To block questions as well:       ultraquiz.py serve 111 444
  2. In PCSX2 select "i-mode Adaptor" for controller port 2 and enter the server's address and port
     (default 127.0.0.1:8080). Select NETWORK in the game's menu and connect. The game saves the list to the memory card.

  Show the questions with a word:      ultraquiz.py list game.iso ラクダ
"""

# The format was worked out from the game's code. The contents of the original file are not known.

import argparse
import http.server
import struct
import sys
import urllib.parse

FILE_NAME = "uq_imode.dat"
MAX_QUESTIONS = 1023  # The save data has room for 1024 numbers, one is needed for the end mark.

# Faulty questions which the game blocks from the start (table at 0x1A22A0 in SLPS_251.06). A download overwrites this
# list, so they have to be sent again.
DEFAULT_NUMBERS = (
    395, 413, 556, 730, 943, 1112, 1170, 1734, 1781, 1925, 2179, 2439, 2714, 2932, 2968, 3056, 3074, 3140, 3257,
    3298, 3358, 3368, 3376, 6149, 3927, 4016, 114, 911, 1232, 1285, 2108, 2317, 2375, 3606, 4163, 4398, 4437,
    4641, 4703, 5188, 5281, 5329, 5520, 5847, 6006, 6059, 6365, 6667, 148, 818, 1047, 2395, 3253, 3272, 5267,
    5298, 5577, 5737, 1137, 1588, 4152, 4255, 4546, 4556, 4647, 4981, 5166, 5234, 789, 1672, 3240, 2064,
)

SECTOR_SIZE = 2048
VOLUME_NAME = b"UQ.VOL;1"
QUESTION_FILES = {  # Name: size of one question
    "STGMFDAT\\QZ\\MARUBATU.DAT": 0xCC,  # True/false
    "STGMFDAT\\QZ\\GOTAKU.DAT": 0xFC,  # Five choices
    "STGMFDAT\\QZ\\TATOU.DAT": 0x150,  # Several answers
    "STGMFDAT\\QZ\\SANTAKU.DAT": 0xFC,  # Three choices
}


def build_file(numbers):
    # The game copies as many numbers as the file has over the old list, and a zero ends the list.
    # Without the zero the rest of a longer old list would stay.
    numbers = list(dict.fromkeys((*DEFAULT_NUMBERS, *numbers)))
    if len(numbers) > MAX_QUESTIONS:
        raise ValueError(f"too many questions, the limit is {MAX_QUESTIONS} including the {len(DEFAULT_NUMBERS)} "
                         "which the game blocks itself")
    numbers.append(0)
    return b"UQIM" + struct.pack(f"<H{len(numbers)}HH", len(numbers), *numbers, 0xFFFF)


def read_questions(path):
    """Yields (number, text) for all questions on the disc."""
    with open(path, "rb") as disc:
        def read(position, size):
            disc.seek(position)
            data = disc.read(size)
            if len(data) != size:
                raise ValueError("the image is too short")
            return data

        descriptor = read(16 * SECTOR_SIZE, SECTOR_SIZE)
        if descriptor[1:6] != b"CD001":
            raise ValueError("not an ISO image")
        root_sector, root_size = struct.unpack_from("<I4xI", descriptor, 158)
        directory = read(root_sector * SECTOR_SIZE, root_size)
        name = directory.find(VOLUME_NAME)
        if name < 33:
            raise ValueError("UQ.VOL not found, not the disc of this game")
        volume = struct.unpack_from("<I", directory, name - 31)[0] * SECTOR_SIZE

        # "_PKT", header size, 4 bytes, then 64 bytes per file: name, position
        magic, header_size = struct.unpack("<4sI", read(volume, 8))
        if magic != b"_PKT":
            raise ValueError("unknown format of UQ.VOL")
        header = read(volume, header_size)
        files = []
        for entry in range(12, header_size - 63, 64):
            files.append((header[entry:entry + 60].split(b"\0")[0].decode("ascii", "replace"),
                          struct.unpack_from("<I", header, entry + 60)[0]))

        for (name, start), (_, end) in zip(files, files[1:]):
            size = QUESTION_FILES.get(name.upper())
            if size is None:
                continue
            data = read(volume + header_size + start, end - start)
            for question in range(0, len(data) - size + 1, size):
                text = data[question + 3:question + 0x69].split(b"\0")[0]
                yield struct.unpack_from("<H", data, question)[0], text.decode("cp932", "replace")


class Handler(http.server.BaseHTTPRequestHandler):
    data = b""

    def do_GET(self):
        if urllib.parse.urlsplit(self.path).path.rpartition("/")[2] != FILE_NAME:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", "application/x-binary")
        self.send_header("Content-Length", str(len(self.data)))
        self.end_headers()
        self.wfile.write(self.data)


def question_number(text):
    number = int(text)
    if not 0 < number < 0xFFFF:
        raise ValueError
    return number


def command_serve(args):
    Handler.data = build_file(args.numbers)
    with http.server.ThreadingHTTPServer((args.host, args.port), Handler) as server:
        print(f"Serving on {args.host}:{args.port}. Stop with Ctrl+C.", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


def command_list(args):
    for number, text in read_questions(args.disc):
        if args.text in text:
            print(number, text)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True, metavar="command")

    command = commands.add_parser("serve", help="send the file to the game")
    command.add_argument("numbers", nargs="*", type=question_number, metavar="number", help="questions to block")
    command.add_argument("--host", default="127.0.0.1", help="0.0.0.0 allows other computers (default: %(default)s)")
    command.add_argument("--port", type=int, default=8080, help="(default: %(default)s)")
    command.set_defaults(function=command_serve)

    command = commands.add_parser("list", help="show the questions on the disc with their numbers")
    command.add_argument("disc", help="ISO image, or the drive (/dev/sr0)")
    command.add_argument("text", nargs="?", default="", help="only questions which contain this text")
    command.set_defaults(function=command_list)

    args = parser.parse_args()
    try:
        args.function(args)
    except (OSError, ValueError) as error:
        sys.exit(f"Error: {error}")


if __name__ == "__main__":
    main()
