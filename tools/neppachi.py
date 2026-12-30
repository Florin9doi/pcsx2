#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
# SPDX-License-Identifier: GPL-3.0+

"""Serve the online modes of "Neppachi Gold: CR Monster Mansion" (ネッパチGold ～CRモンスターマンション～, SLPS-20212).

The game has two online modes: ネッパチタウン, a pachinko tournament with prizes, and a national ranking. Both need a
registration first.

  1. Start the server:                 neppachi.py serve
     To win quickly:                   neppachi.py serve --hits 5:7 5:7 5:7 5:8
     To keep the rankings:             neppachi.py serve --rankings file.json
  2. In PCSX2 select "i-mode Adaptor" for controller port 2 and enter the server's address and port
     (default 127.0.0.1:8080).
  3. In the game (circle confirms): 環境設定 -> ネットワーク設定 -> set 接続方法 to i-mode with left/right -> 戻る.
     Without this the online modes only show a message that the network isn't set up.
  4. 環境設定 -> ユーザー登録設定 -> 新規ユーザー登録. Any data and any serial ID (4 x 4 characters) are accepted.
     Invented data is fine, the server doesn't store it.
  5. Choose ネッパチタウン or ランキングプレイ in the main menu.

In the tournament the server decides at which spin the next jackpot comes and with which symbols. --hits sets this as
SPIN:SYMBOL for each jackpot, otherwise they are drawn with the odds of the real machine. The game ends after a jackpot
with a symbol other than 3, 7 or 10 and higher.
"""

# The pages and the protocol were worked out from the files on the disc. The replies of the original server are not known.

import argparse
import http.server
import json
import os
import random
import struct
import sys
import threading

HOST = "dk-vpachi.isao.net"

# Requests: characters are replaced with SUBSTITUTE, then shifted by a key inside of ALPHABET.
ALPHABET = bytes(code for code in range(0x21, 0x7F) if code != ord("?"))
SUBSTITUTE = (b"\0b]f{$`@B\\~sTzM%QJ24RSkwr_O'C:a\0),8(Zj7y=|6x>9i+NWeY#cdI^pVDnvtXuE*UK3h\"FmP!-/&l<G0.51};qHgoLA[")
REQUEST_KEY = bytes.fromhex(
    "de7e1a580d4a192af5576bf0c7a78b261b4b56795064c952b4fa0b707a4c30230312c574cfb5b05d40e244")

# Replies: a permutation of all bytes and a key which is added.
REPLY_TABLE = bytes.fromhex(
    "e1531f44f546fe8708280b65b098d178837cfbbce5d029d21348d85af08d2d921532c3912f3385b2ca164ddb234188f2"
    "1196ea77bee3a8c95667e4278107dacf7f31e239b59ad755b458bbf10fd5902b2e7471c4706230df1e453d4f03683569"
    "bf25196ead3689c56ba18472ee2a4a20ab1cd61b5dec120cc0dcd361f7a797b995382606a6f3a9739e2cb166ae6c0a01"
    "596451e74b4c798647c8b76a9d3b3a7594095fe9765218d98fc2faa2490ea499026034cbccc605c754b3aa7a8a22f9e6"
    "57f6de3f4eefaf04fc1d7dfd50eb0de0801a8e1014bd6f9ba3dda03e405c3c00f4ce6dfff8c1d4378242b85e9fbaed8b"
    "63177b5bcd93a5b624ac438c21e89c7e")
REPLY_KEY = bytes.fromhex(
    "fc0593a6ea35293181c6d9985bf79e659204fb3e530eb74fab6fd5a02e83b286c2cc8e4e9a")
REPLY_INVERSE = {value: index for index, value in enumerate(REPLY_TABLE)}

# Status codes in variable 834.
STATUS_OK = 100
STATUS_ERROR = 999

VAR_STATUS = 834
VAR_PRIZE_STATE = 835  # 100 normal, 200 prize won, 300 no entries left
VAR_USER_STATE = 836  # 101 the user ID is right
VAR_ENTRIES = 1477

MANSION, HOUSE = 1, 2  # Our parlor numbers, one for each machine.
TABLES = 32
PRIZES = 8  # For 3 to 10 jackpots in a row, the last one is the one guaranteed by a lucky symbol.
BALLS = 2000

# First variables of each ranking (RANK_FLG 1-6: balls, reaches and nails for House, then for Mansion).
TOP_BASES = (1231, 1271, 1311, 1351, 1391, 1431)
OWN_BASES = (1056, 1089, 1122, 1155, 1188, 1221)
RANKING_STATES = (1065, 1098, 1131, 1164, 1197, 1230)
TOP_ENTRIES = 5

# Variables of the game which are used as conditions in event files.
VAR_TIME, VAR_GAME_STATE, VAR_JACKPOTS, VAR_BALLS, VAR_SPINS = 39, 105, 108, 114, 186
STATE_LAST_JACKPOT_OVER, STATE_JACKPOT_OVER, STATE_OUT_OF_BALLS = 6, 24, 27
ALWAYS, EQUAL, GREATER, LESS_EQUAL, GREATER_EQUAL = 0, 1, 4, 5, 6

ODDS = {MANSION: (315.5, 63.1), HOUSE: (315.5, 63.1)}  # Normal and after a lucky symbol. House: assumed.
LUCKY_SYMBOLS = (3, 7, 10, 11, 12, 13, 14)
OTHER_SYMBOLS = (1, 2, 4, 5, 6, 8, 9)
BONUS_SYMBOL = 12  # Counts as two jackpots.


def is_lucky(symbol):
    return symbol in (3, 7) or symbol >= 10


def decode_request(data):
    result = bytearray()
    for index, code in enumerate(data):
        if code in ALPHABET:
            code = ALPHABET[(ALPHABET.index(code) - REQUEST_KEY[index % len(REQUEST_KEY)]) % len(ALPHABET)]
            code = SUBSTITUTE.index(code) + 0x20
        result.append(code)
    return bytes(result)


def encode_reply(data):
    while True:
        result = bytes((REPLY_INVERSE[code] + REPLY_KEY[index % len(REPLY_KEY)]) & 0xFF
                       for index, code in enumerate(data))
        checksum = sum(result) & 0xFF
        # The game decodes the checksum too and it becomes a part of the page. Add spaces until it is harmless there.
        if REPLY_TABLE[(checksum - REPLY_KEY[len(data) % len(REPLY_KEY)]) & 0xFF] in b"\0\t\n\r ":
            return result + bytes([checksum])
        data += b" "


def build_page(variables):
    """A page which sets variables of the game and then continues with the page which the game has put in variable 715."""
    parts = ["<html><head>"]
    for number, value in variables.items():
        if isinstance(value, int):
            value = f"#{value}"
        else:
            value = "&quot;" + value.translate(str.maketrans("", "", "\"<>&;")) + "&quot;"
        parts.append(f'<x-dc-var value="{number}={value}">')
    parts.append('<meta http-equiv="refresh" content="0;URL=&lt;&amp;715:64&gt;"></head><body></body></html>')
    return "".join(parts).encode("cp932", "replace")


def build_events(parlor, records):
    """An event file for one machine: a list of (variable, comparison, value, command)."""
    table, texts = bytearray(), bytearray()
    for variable, comparison, value, command in records:
        table += struct.pack("<3I", variable | comparison << 24, value, 4 + 12 * len(records) + len(texts))
        texts += command.encode("ascii") + b"\0"
    texts += bytes(-len(texts) % 4)
    body = struct.pack("<I", len(records)) + table + texts
    machine = 0x30 if parlor == HOUSE else 0x50
    return struct.pack("<2sHI2H", b"DK", 1, 4, machine, 0x20) + struct.pack("<2sHI", b"DK", 5, len(body)) + body + \
        struct.pack("<2sHI", b"DK", 0, 0)


class Server:
    def __init__(self, args):
        self.args = args
        self.lock = threading.Lock()
        self.entries = {}  # serial ID: entries left
        self.winners = set()
        self.names = {}  # user ID: nickname, only sent by the registration
        self.rankings = [{} for _ in TOP_BASES]  # user ID: [name, first score, second score]
        if args.rankings and os.path.exists(args.rankings):
            with open(args.rankings, encoding="utf-8") as file:
                data = json.load(file)
            if not isinstance(data, dict) or len(data.get("rankings", ())) != len(TOP_BASES):
                raise ValueError(f"{args.rankings} is not a file of this tool")
            self.names, self.rankings = data.get("names", {}), data["rankings"]

    def save(self):
        if self.args.rankings:
            with open(self.args.rankings, "w", encoding="utf-8") as file:
                json.dump({"names": self.names, "rankings": self.rankings}, file, ensure_ascii=False, indent=1)

    def handle(self, name, fields):
        function = getattr(self, "on_" + name, None)
        if function is None:
            return build_page({VAR_STATUS: STATUS_ERROR})
        with self.lock:
            result = function(fields)
        return result if isinstance(result, bytes) else build_page({VAR_STATUS: STATUS_OK, **result})

    def user_state(self, fields):
        serial = fields.get("SERIAL_ID", "")
        if "NICK_NAME" in fields:
            self.names[fields.get("V_ID", "")] = fields["NICK_NAME"]
            self.save()
        # Variables 837-839 are checked if the serial ID is registered again.
        return {VAR_PRIZE_STATE: 100, VAR_USER_STATE: 101, 837: 100, 838: 100, 839: 100,
                VAR_ENTRIES: self.entries.setdefault(serial, self.args.entries)}

    # Registration. Nobody is refused, so it doesn't matter if the server was restarted.
    on_auth_vpachi_user = on_regist_user_product_event = on_update_user_product_event = on_update_vpwd = user_state

    def on_get_user_product_event(self, fields):
        result = self.user_state(fields)
        # The game needs this state once after a win. Later it would refuse to play with this serial ID.
        if fields.get("SERIAL_ID") in self.winners:
            self.winners.remove(fields["SERIAL_ID"])
            result[VAR_PRIZE_STATE] = 200
        return result

    # Both modes.
    def on_get_start_info(self, fields):
        return {
            598: "未定",  # Next maintenance
            607: 0,  # Text of an urgent message
            1033: 1,  # Number of the tournament (1-6), selects the set of prizes
            1198: 1,  # Number of the ranking
            1044: 1,  # Not the last ranking
            1034: "2002/01/01", 1039: "2099/12/31",  # Start and end, at most 10 characters
            1045: "未定", 1050: "未定",  # The next one
        }

    # Tournament.
    def on_get_parlor_info(self, fields):
        # The machine of a parlor is 1 for Mansion and 0 for House.
        return {2235: MANSION, 2236: HOUSE, 2238: 1, 2239: 0}

    def on_get_bonus_info(self, fields):
        result = {1033: 1}
        for index in range(PRIZES):
            result[843 + 3 * index] = index + 1
            remaining = 844 + 3 * index if index < PRIZES - 1 else 841
            result.update({remaining: 10, remaining + 1: 10})
        return result

    def on_get_ptable_info(self, fields):
        # The same tables for the whole day would be more correct, but these numbers are only for show.
        result = {}
        for index in range(TABLES):
            result.update({
                865 + 5 * index: random.randrange(20),  # Jackpots today
                866 + 5 * index: random.randrange(5, 30),  # Jackpots yesterday
                867 + 5 * index: str(random.randrange(100, 200)),  # Nail layout, mm_nt100.tbl to mm_nt199.tbl
                868 + 5 * index: random.randrange(600),  # Spins since the last jackpot
                869 + 5 * index: index + 1,  # Table number for the server
            })
        return result

    def on_get_ptable_detail_all(self, fields):
        serial = fields.get("SERIAL_ID", "")
        left = self.entries.get(serial, self.args.entries)
        if fields.get("ENTRY_FLG") == "1":
            left -= 1
        # The entries are never used up.
        self.entries[serial] = left if left > 0 else self.args.entries
        return {VAR_ENTRIES: left, 388: self.args.balls, 389: self.args.balls}

    def on_dk_get_game_event_file(self, fields):
        # The game itself only asks for the first file. The other fields are from the addresses in our files.
        parlor = HOUSE if fields.get("PARLOR_ID") == str(HOUSE) else MANSION
        jackpot = int(fields.get("JACKPOT") or 0)  # Finished jackpots
        streak = int(fields.get("STREAK") or 0)  # The same with the bonus symbol counted twice
        symbol = int(fields.get("SYMBOL") or 0)  # Of the running jackpot

        def update(**values):
            text = "".join(f"&{name}={value}" for name, value in values.items())
            return f"upd://{HOST}/cgi-bin/dk_get_game_event_file.cgi?PARLOR_ID={parlor}{text}"

        # There are two files for each jackpot, one for the spins before it and one until its end. With a single file the
        # game would still be in the state "jackpot over" when it gets the next file, and end the next jackpot at once.
        pages = "http:///rfm_root/town/nt_parlo.arc#"
        records = [
            (VAR_GAME_STATE, EQUAL, STATE_OUT_OF_BALLS, pages + "0nt_empt.htm"),
            (VAR_TIME, LESS_EQUAL, 0, pages + "0nt_tovr.htm"),
        ]
        if symbol:
            if is_lucky(symbol):
                streak += 2 if symbol == BONUS_SYMBOL else 1
                if streak >= 2:
                    # "Take the prize or continue?" The lucky symbol guarantees one more, so 2 jackpots already win the
                    # prize for 3.
                    records.append((VAR_GAME_STATE, EQUAL, STATE_JACKPOT_OVER, "exit:"))
                records.append((VAR_GAME_STATE, EQUAL, STATE_JACKPOT_OVER, update(JACKPOT=jackpot + 1, STREAK=streak)))
            else:
                records.append((VAR_GAME_STATE, EQUAL, STATE_LAST_JACKPOT_OVER, pages + "0nt_nhig.htm"))
            return build_events(parlor, records)

        if jackpot < len(self.args.hits):
            spin, symbol = self.args.hits[jackpot]
        else:
            spin = int(random.expovariate(1 / ODDS[parlor][jackpot > 0])) + 1
            symbol = random.choice(random.choice((LUCKY_SYMBOLS, OTHER_SYMBOLS)))
            if symbol == BONUS_SYMBOL and streak + 2 > PRIZES + 1:
                symbol = 7  # There is no prize for so many.
        print(f"  Jackpot {jackpot + 1}: spin {spin}, symbol {symbol}", flush=True)
        records += [
            (0, ALWAYS, 0, f"var:2258=#{spin};2259=#{symbol}"),
            # Not EQUAL, spins may pass while the game downloads the file.
            (VAR_SPINS, GREATER_EQUAL, spin, f"bighit:{symbol}"),
            (VAR_JACKPOTS, GREATER, streak, update(JACKPOT=jackpot, STREAK=streak, SYMBOL=symbol)),
            (VAR_BALLS, LESS_EQUAL, 100, "telop2::7:"),
        ]
        return build_events(parlor, records)

    def on_regist_game_ended(self, fields):
        self.winners.add(fields.get("SERIAL_ID"))
        print(f"  Prize {fields.get('BONUS_ID')} won with {fields.get('HIT_NUM')} jackpots", flush=True)
        return {}

    # Ranking.
    def on_auth_game_user_ranking(self, fields):
        return {**self.user_state(fields), **dict.fromkeys(RANKING_STATES, 100)}

    def on_get_game_ranking_info(self, fields):
        return {}

    def on_regist_game_user_ranking(self, fields):
        flag = int(fields.get("RANK_FLG") or 0)
        if not 1 <= flag <= len(self.rankings):
            return {VAR_STATUS: STATUS_ERROR}
        user = fields.get("V_ID", "")
        scores = [int(fields.get(name) or 0) for name in ("SCORE1", "SCORE2")]
        ranking = self.rankings[flag - 1]
        if user not in ranking or self.score_key(scores) > self.score_key(ranking[user][1:]):
            ranking[user] = [self.names.get(user, user), *scores]
            self.save()
        return {}

    @staticmethod
    def score_key(scores):
        # The second value (number of spins, or the error for the nails) is better if it's lower.
        return scores[0], -scores[1]

    def sort_ranking(self, ranking):
        return sorted(ranking.items(), key=lambda entry: self.score_key(entry[1][1:]), reverse=True)

    def on_get_game_top_ranking(self, fields):
        result = {}
        for base, ranking in zip(TOP_BASES, self.rankings):
            for index, (_, (name, first, second)) in enumerate(self.sort_ranking(ranking)[:TOP_ENTRIES]):
                # The name has 6 variables of 4 bytes with the final zero.
                name = name.encode("cp932", "replace")[:20].decode("cp932", "ignore")
                result.update({base + 8 * index: name, base + 8 * index + 6: first, base + 8 * index + 7: second})
        return result

    def on_get_game_user_ranking(self, fields):
        result = {}
        for base, ranking in zip(OWN_BASES, self.rankings):
            result[base] = len(ranking)
            for index, (user, (_, first, second)) in enumerate(self.sort_ranking(ranking)):
                if user == fields.get("V_ID"):
                    result.update({base + 1: index + 1, base + 2: first, base + 3: second})
        return result


class Handler(http.server.BaseHTTPRequestHandler):
    server_data = None

    def do_POST(self):
        name = self.path.partition("?")[0].rpartition("/")[2]
        text = decode_request(self.rfile.read(int(self.headers.get("Content-Length") or 0)))
        # Nothing is escaped, the game replaces the special characters with full-width ones.
        fields = dict(field.partition("=")[::2] for field in text.decode("cp932", "replace").split("&"))
        try:
            data = self.server_data.handle(name.removesuffix(".cgi"), fields)
        except (ValueError, OSError) as error:
            self.log_error("%s", error)
            data = build_page({VAR_STATUS: STATUS_ERROR})
        data = encode_reply(data)
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def hit_argument(text):
    spin, _, symbol = text.partition(":")
    if not (spin.isdecimal() and symbol.isdecimal() and int(spin) > 0 and 1 <= int(symbol) <= max(LUCKY_SYMBOLS)):
        raise argparse.ArgumentTypeError(f"'{text}' is not SPIN:SYMBOL, with a symbol from 1 to {max(LUCKY_SYMBOLS)}")
    return int(spin), int(symbol)


def number_argument(text):
    if not text.isdecimal() or not 1 <= int(text) <= 9999:
        raise argparse.ArgumentTypeError(f"'{text}' is not a number from 1 to 9999")
    return int(text)


def command_serve(args):
    Handler.server_data = Server(args)
    with http.server.ThreadingHTTPServer((args.host, args.port), Handler) as server:
        print(f"Serving on {args.host}:{args.port}. Stop with Ctrl+C.", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True, metavar="command")

    command = commands.add_parser("serve", help="answer the requests of the game")
    command.add_argument("--hits", nargs="+", type=hit_argument, default=[], metavar="SPIN:SYMBOL",
                         help="the jackpots of a tournament game (default: random)")
    command.add_argument("--balls", type=number_argument, default=BALLS, help="balls at the start (default: %(default)s)")
    command.add_argument("--entries", type=number_argument, default=5,
                         help="tournament entries, start again when they are used up (default: %(default)s)")
    command.add_argument("--rankings", metavar="FILE", help="JSON file which keeps the rankings")
    command.add_argument("--host", default="127.0.0.1", help="0.0.0.0 allows other computers (default: %(default)s)")
    command.add_argument("--port", type=int, default=8080, help="(default: %(default)s)")
    command.set_defaults(function=command_serve)

    args = parser.parse_args()
    try:
        args.function(args)
    except (OSError, ValueError) as error:
        sys.exit(f"Error: {error}")


if __name__ == "__main__":
    main()
