#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
# SPDX-License-Identifier: GPL-3.0+

"""Serve the i-mode download of "Shutokou Battle 0" (首都高バトル0, SLPS-25028).

The game downloads one page, http://sb0.genki.co.jp/CGI/get.f, with a message, the winning number of the daily lottery,
and cars and parts to unlock. The cars and parts themselves are already on the disc.

  1. Start the server:                 shutokou0.py serve
     With all options:                 shutokou0.py serve --message "こんばんは" --number 1234 --cars R34RK --parts engine=5
  2. In PCSX2 select "i-mode Adaptor" for controller port 2 and enter the server's address and port
     (default 127.0.0.1:8080). Connect in the game's i-mode menu, and save the game to keep the result.

  Show the cars and parts:             shutokou0.py list

Without --number the lottery number changes every day. The more of its last digits match the number plate of the
player's car, the higher the prize. The game allows one try per day, and the day is the date which the server sends.
The game lists up to four unlocked cars or parts, but only if the page has just one of the two kinds.
"""

# The format was worked out from the game's code. The contents of the original page are not known.

import argparse
import datetime
import http.server
import random
import sys
import urllib.parse

FILE_NAME = "get.f"
MAX_TEXT = 0xCE  # Bytes. The buffers have 0xD0, and the end mark has to fit.
FLAG_ROWS = 15

# The game's internal names, in the order of its car table (0x2E0480 in RAM, 780 bytes per car).
# 11 more entries follow, the traffic. They are left out, because nothing suggests that the player can use them.
CARS = """
AE86L3 AE86T3 AE86L2 AE86T2 SW20GT SW20G A80RZ A80SZ A80RZM A80SZM XE10RS XE10AS 100TV 100TVM 100MV 100MVM S13K S13Q
PS13K PS13Q PS13KK S14K S14Q S14KM S14QM S15R S15S RPS13X RPS133 R32RV2 R32RN R32GTM R33RV R33RVM R34RV R34RVM R34GT
R34GTM Z32VS Z32ZX Y33CV Y33GTU EK9 EK9M EKC DC2 DC2M DB8 DB8M NA1 NA2 CE9A CN9A CP9A5 CP9A6 CP9A6M FC3E3 FC3X FD3RS
FD3RZ GC8K GC8S4 GC8C4 GC8S5 GC8C5 GC8S6 GC8C6 GF8W4 GF8W5 GF8W6 AP1 AP1HT 964T 964C2 S30Z S30ZG AE111RL AE111RT
UZZ30 JZZ30 NB8RS NB8RSM EG6 ST205 ST202 Z15AM Z15A Z16A DE3A N15N1 BE5 BH5B T231 W30 Y34CV Y34GU E36 N5S16M N5S16
C34M C34 S161V S161VM EF8 EF8G CH9 CL1 PP1 PG6SA EA11R EA21R JCESE A31C RF2 A187 RX3 KPGC10 R30M R30 SAGTX VGTS S30ZX
CHA CFA D32AGS ECGT BB6S NCP35 UCF30B A70GTA A70TTR CT9A TAGDA TASTI CBAEP 100TVK AP1HTK JZZ30K Z15AMK NA2K A70GTK
R34RKK Y34GUK UZZ30K R34RK Z32VSK A80RZK FD3RK NCP35K S15RK R33RK FD3RKK S13KKK Z32ZXK S14KMK Y33CVK S161VK A80RK
FC3E3K Z16AK NA1K PS13XK S15RKK JCESEK R32RNK
""".split()

# In the order of the page, with the highest type which the game accepts (0x209A44).
PARTS = {
    "aero": 5,
    "body": 5,
    "engine": 7,
    "mirror": 2,
    "muffler": 8,  # And air cleaner
    "suspension": 5,
    "tire": 9,  # And brakes and wheels
    "transmission": 4,
}


def encode_text(text):
    # The game looks for the "}" at even positions only, so everything has to be two bytes wide. \n is a line break.
    result = bytearray()
    for char in text.replace("\\n", "\n"):
        if char == "\n":
            if result.endswith(b"\\"):  # Second byte of the last character. Two backslashes would become a space.
                result += b"\x81\x40"
            result += b"\\n"
            continue
        if char == " ":
            char = "\u3000"
        elif "!" <= char <= "~":
            char = chr(ord(char) + 0xFEE0)
        try:
            encoded = char.encode("cp932")
        except UnicodeEncodeError:
            raise ValueError(f"the game can't show '{char}'") from None
        if len(encoded) != 2:
            raise ValueError(f"the game can't show '{char}', use full-width characters")
        result += encoded
    if len(result) > MAX_TEXT:
        raise ValueError(f"the text is too long, the limit is {MAX_TEXT // 2} characters")
    return bytes(result)


def build_part_flags(parts):
    # Decimal numbers, but the checksum is hexadecimal. The game reads 16 and uses 8.
    values = [parts.get(name, 0) for name in PARTS] + [0] * 8
    return "{00:" + "".join(f"{value:02d}" for value in values) + f":{sum(values) & 0xFF:02X}}}"


def build_car_flags(cars):
    # One bit per car, with a checksum for each row and column. The game uses the first two rows.
    flags = bytearray(FLAG_ROWS * 16)
    for car in cars:
        flags[car >> 3] |= 1 << (car & 7)
    rows = [flags[start:start + 16] for start in range(0, len(flags), 16)]
    columns = bytes(sum(column) & 0xFF for column in zip(*rows))
    lines = [f"{index * 16:02X}:{row.hex().upper()}:{sum(row) & 0xFF:02X}" for index, row in enumerate(rows)]
    total = (sum(sum(row) & 0xFF for row in rows) + sum(columns)) & 0xFF
    return "{" + "".join(lines) + f"SM:{columns.hex().upper()}:{total:02X}}}"


def build_page(date, number, message, admin_message, parts, cars):
    if number is None:
        number = random.Random(date.toordinal()).randrange(1, 10000)
    # [S] (any letter except A) makes the game skip a "}" which is the second byte of a character.
    fields = (
        ("DATE", f"{{{date:%Y/%m/%d}}}".encode()),
        ("NUMBER", f"{{{number:04d}}}".encode()),
        ("TODAYMESSAGE", b"[S]{" + message + b"}"),
        ("FLAG1", build_part_flags(parts).encode()),
        ("FLAG2", build_car_flags(cars).encode()),
        ("ADMINMESSAGE", b"[S]{" + admin_message + b"}" if admin_message else b"{\\}"),  # A backslash: no message.
    )
    return b"<HTML>\r\n" + b"".join(name.encode() + data + b"\r\n" for name, data in fields) + b"</HTML>\r\n"


class Handler(http.server.BaseHTTPRequestHandler):
    options = None

    def do_GET(self):
        if urllib.parse.urlsplit(self.path).path.rpartition("/")[2] != FILE_NAME:
            self.send_error(404)
            return
        options = self.options
        data = build_page(options.date or datetime.date.today(), options.number, options.message, options.admin_message,
                          dict(options.parts), options.cars)
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def text_argument(text):
    try:
        return encode_text(text)
    except ValueError as error:
        raise argparse.ArgumentTypeError(str(error)) from None


def number_argument(text):
    if not (text.isascii() and text.isdigit() and len(text) <= 4):
        raise argparse.ArgumentTypeError("the number has to be 0 to 9999")
    return int(text)


def date_argument(text):
    try:
        return datetime.date.fromisoformat(text)
    except ValueError:
        raise argparse.ArgumentTypeError("the date has to look like 2001-04-30") from None


def car_argument(text):
    try:
        return CARS.index(text.upper())
    except ValueError:
        raise argparse.ArgumentTypeError(f"unknown car '{text}', see the list command") from None


def part_argument(text):
    name, _, value = text.partition("=")
    limit = PARTS.get(name.lower())
    if limit is None:
        raise argparse.ArgumentTypeError(f"unknown part '{name}', see the list command")
    if not (value.isascii() and value.isdigit() and int(value) <= limit):
        raise argparse.ArgumentTypeError(f"use {name}=0 to {name}={limit}")
    return name.lower(), int(value)


def command_serve(args):
    Handler.options = args
    with http.server.ThreadingHTTPServer((args.host, args.port), Handler) as server:
        print(f"Serving on {args.host}:{args.port}. Stop with Ctrl+C.", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


def command_list(args):
    print("Parts and their highest type:")
    print("  " + ", ".join(f"{name}={limit}" for name, limit in PARTS.items()))
    print("Cars:")
    for start in range(0, len(CARS), 10):
        print("  " + " ".join(f"{name:7}" for name in CARS[start:start + 10]).rstrip())


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True, metavar="command")

    command = commands.add_parser("serve", help="send the page to the game")
    command.add_argument("--message", type=text_argument, default="ようこそ！", help="today's message, \\n is a line break")
    command.add_argument("--admin-message", type=text_argument, default="", help="message from the administrator")
    command.add_argument("--number", type=number_argument, help="lottery number, 0 for no lottery (default: random)")
    command.add_argument("--date", type=date_argument, help="YYYY-MM-DD (default: today)")
    command.add_argument("--cars", nargs="+", type=car_argument, default=[], metavar="car", help="cars to unlock")
    command.add_argument("--parts", nargs="+", type=part_argument, default=[], metavar="part=type",
                         help="parts to unlock, up to this type")
    command.add_argument("--host", default="127.0.0.1", help="0.0.0.0 allows other computers (default: %(default)s)")
    command.add_argument("--port", type=int, default=8080, help="(default: %(default)s)")
    command.set_defaults(function=command_serve)

    command = commands.add_parser("list", help="show the cars and parts which can be unlocked")
    command.set_defaults(function=command_list)

    args = parser.parse_args()
    try:
        args.function(args)
    except (OSError, ValueError) as error:
        sys.exit(f"Error: {error}")


if __name__ == "__main__":
    main()
