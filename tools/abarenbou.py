#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
# SPDX-License-Identifier: GPL-3.0+

"""Serve the i-mode download of "Abarenbou Princess" (暴れん坊プリンセス, SLPM-65054).

The game downloads 32 bits from http://aba.newtype-i.com/acc/com.php3, one for each bonus which the player earned in a
game on the phone. Each bit unlocks something that is already on the disc.

  1. Start the server:                 abarenbou.py serve
     To unlock only some bonuses:      abarenbou.py serve 0 1 28
  2. In PCSX2 select "i-mode Adaptor" for controller port 2 and enter the server's address and port
     (default 127.0.0.1:8080).
  3. Select "i-modeオマケ" in the title menu, then データ・ダウンロード (circle confirms). The game saves the bonuses to the
     memory card. The menu entry is gray until the game was finished once, or with a patch (see CLAUDE.md).

  Show the bonuses with their numbers: abarenbou.py list
"""

# The format was worked out from the game's code. The replies of the original server are not known.

import argparse
import base64
import http.server
import struct
import sys
import urllib.parse

FILE_NAME = "com.php3"

# Numbers 13-15 and 29-31 have placeholder names in the game, which ignores them.
BONUSES = {
    0: "Supporting character viewer (サブキャラ・ビューワー)",
    1: "Event viewer (イベント・ビューワー)",
    **{2 + index: f"Message from Rouge {index + 1} (ルージュの伝言)" for index in range(7)},
    **{9 + index: f"VS Lafter boss {index + 1} (ＶＳラフターボス)" for index in range(3)},
    12: "Stronger party for the score attack (強化パーティー)",
    16: "Item: wild strawberry (野イチゴ)",
    17: "Item: golden fly (金色のハエ)",
    18: "Item: sunscreen (日焼け止め)",
    19: "Item: marble (ビー玉)",
    20: "Item: toad oil (ガマの油)",
    21: "Item: headband (ハチマキ)",
    22: "Item: vodka (ウォッカ)",
    23: "Item: holy water of the paladin (聖騎士の聖水)",
    24: "Item: jumping shoes (ジャンプ靴)",
    25: "Item: morning glory seeds (アサガオの種)",
    26: "Item: ruby (ルビィ)",
    27: "Item: throat drops (美声のノド飴)",
    28: "Item: crown (王冠)",
}

# Special values instead of the bits, the game shows a message for each.
ERRORS = {
    "unregistered": 0xFFFFFFFF,  # Not registered as a user
    "no-menu": 0xFFFFFFFE,  # Not added to "My Menu" on the phone
    "not-started": 0xFFFFFFFD,  # The game on the phone was not started
}


def build_reply(value):
    text = base64.b64encode(struct.pack(">I", value))
    # The checksum is the sum of the encoded characters. The data starts after the line with the checksum.
    # Nothing may follow it, otherwise the game counts the padding as data.
    return b"LENGTH=%d\nCHKSUM=%x\n%s" % (len(text), sum(text), text)


class Handler(http.server.BaseHTTPRequestHandler):
    data = b""

    def do_GET(self):
        if urllib.parse.urlsplit(self.path).path.rpartition("/")[2] != FILE_NAME:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(self.data)))
        self.end_headers()
        self.wfile.write(self.data)


def bonus_number(text):
    number = int(text)
    if number not in BONUSES:
        raise ValueError
    return number


def command_serve(args):
    value = ERRORS[args.error] if args.error else sum(1 << number for number in set(args.numbers or BONUSES))
    Handler.data = build_reply(value)
    with http.server.ThreadingHTTPServer((args.host, args.port), Handler) as server:
        print(f"Serving on {args.host}:{args.port}. Stop with Ctrl+C.", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


def command_list(args):
    for number, name in BONUSES.items():
        print(f"{number:2} {name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True, metavar="command")

    command = commands.add_parser("serve", help="send the bonuses to the game")
    command.add_argument("numbers", nargs="*", type=bonus_number, metavar="number", help="bonuses (default: all)")
    command.add_argument("--error", choices=ERRORS, help="answer with an error instead")
    command.add_argument("--host", default="127.0.0.1", help="0.0.0.0 allows other computers (default: %(default)s)")
    command.add_argument("--port", type=int, default=8080, help="(default: %(default)s)")
    command.set_defaults(function=command_serve)

    command = commands.add_parser("list", help="show the bonuses with their numbers")
    command.set_defaults(function=command_list)

    args = parser.parse_args()
    try:
        args.function(args)
    except OSError as error:
        sys.exit(f"Error: {error}")


if __name__ == "__main__":
    main()
