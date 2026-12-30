#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
# SPDX-License-Identifier: GPL-3.0+

"""Serve the i-mode features of the three "Jitsumei Jikkyou Keiba: Dream Classic" games (実名実況競馬 ドリームクラシック).

  2001 Spring (SLPS-25021), 2001 Autumn (SLPS-25068) and 2002 (SLPS-25125). One server is enough for all of them, but
  the games can't exchange horses with each other.

  1. Start the server:                 dreamclassic.py serve
  2. In PCSX2 select "i-mode Adaptor" for controller port 2 and enter the server's address and port
     (default 127.0.0.1:8080).
  3. In the game create a file for horses once: データ管理 -> 対戦ファイル新規作成. Then choose i-mode in the main menu.

  競走馬ロビー登録 (upload a horse): choose any user ID of 4 digits and a password of 8 characters. The first
                                       upload sets the password of the ID.
  競走馬ダウンロード (download a horse): the ID of the upload. 9001 to 9016 are example horses.
  大会参加登録 (enter a tournament, 2001 Autumn): the game only asks for a user ID and password. With this server they stand
                                       for the tournament, so everybody who takes part enters the same ones.
  レースダウンロード (get the race, 2001 Autumn): the ID of the tournament. 9001 to 9999 are example races. Needs a file for
                                       races (レースファイル作成). Watch it with レース再生, Cross leaves the race card
                                       and 観戦 starts the race.

  Show the uploaded horses and races:  dreamclassic.py list

The uploads are kept in a file (--data), where the course, distance, weather and so on of a tournament can be changed.
Example horses fill up a tournament with few entries. The game itself calculates the race, always with the same result
for the same horses and conditions.
"""

# The format was worked out from the games' code. The original server and the meaning of its IDs are not known.

import argparse
import http.server
import json
import os
import random
import re
import sys
import threading
import urllib.parse

# Seven bits per character, the lowest bits first. The last characters are half-width katakana.
ALPHABET = ("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
            "ｱｲｳｴｵｶｷｸｹｺｻｼｽｾｿﾀﾁﾂﾃﾄﾅﾆﾇﾈﾉﾊﾋﾌﾍﾎﾏﾐﾑﾒﾓﾔﾕﾖﾗﾘﾙﾚﾛﾜｦﾝｧｨｩｪｫｬｭｮｯﾞﾟ()?!$_[]=").encode("cp932")

MAX_RUNNERS = 16
MIN_RUNNERS = 8
MAX_BODY = 0x4000
FIRST_EXAMPLE = 9001  # An upload with the same ID replaces the example.
EXAMPLE_HORSES = 16

NAME_SIZE = 9
NAME_END = 0xFF
# Codes from 0. A name can't start with "A", because the games take a 0 in the first byte for an empty box.
NAME_CHARS = ("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
              "ァアィイゥウヴェエォオカガキギクグケゲコゴサザシジスズセゼソゾタダチヂッツヅテデトドナニヌネノハバパヒビピフブプヘベペ"
              "ホボポマミムメモャヤュユョヨラリルレロ'ワヲン|ー0123456789"
              "ぁあぃいぅうぇえぉおかがきぎくぐけげこごさざしじすずせぜそぞただちぢっつづてでとどなにぬねのはばぱひびぴふぶぷへべぺ"
              "ほぼぽまみむめもゃやゅゆょ")

EXAMPLE_NAMES = """
デンタツホープ ミドリノカゼ アサヒロード ハヤテノツバサ ギンガノタビ コハルビヨリ ツキノシズク オオゾラキング ナミノリボーイ
ユキゲシキ ホシノカガヤキ サクラナミキ カミナリグモ タビノトチュウ モリノコダマ ヨアケノウタ
""".split()


class Game:
    """Sizes and bit fields (first bit, number of bits) of the horses, which differ between the games."""

    COMMON = {
        "id": (0, 16), "body": (328, 3), "tail": (331, 3), "sex": (334, 2), "age": (344, 5), "face": (349, 3),
        "born": (352, 3), "hair": (369, 3),
    }
    SPRING = {
        "speed": (384, 6), "stamina": (390, 6), "guts": (396, 8), "power": (404, 8), "hoof": (414, 2),
        "nature": (416, 8), "gate": (424, 8), "weight": (432, 8), "health": (440, 8), "distance_low": (504, 6),
        "distance_high": (512, 6), "style": (518, 3), "distance_best": (529, 6),
        "trained_speed": (544, 8), "trained_stamina": (552, 8), "trained_guts": (560, 8), "trained_power": (568, 8),
        "trained_nature": (576, 8), "trained_gate": (584, 8), "condition": (608, 8), "trained_health": (616, 8),
        "weight_change": (648, 6),
    }
    AUTUMN = {
        "speed": (384, 5), "stamina": (389, 5), "guts": (394, 8), "hoof": (414, 2), "power": (448, 5),
        "nature": (453, 5), "gate": (458, 5), "distance_best": (512, 6), "distance_low": (518, 6),
        "distance_high": (524, 6), "weight": (530, 8), "style": (509, 3),
        "trained_speed": (544, 10), "trained_stamina": (560, 10), "trained_guts": (576, 10), "weight_change": (586, 6),
        "trained_power": (592, 8), "trained_nature": (600, 8), "trained_gate": (608, 8), "condition": (632, 8),
    }

    def __init__(self, title, base_size, abilities, race_info, race_name=0):
        self.title = title
        self.race_name = race_name
        self.base_size = base_size
        self.horse_size = base_size + 60
        self.race_size = self.horse_size * MAX_RUNNERS + 12
        self.fields = self.COMMON | abilities | {"race_style": (race_info * 8 + 2, 3), "class": (race_info * 8 + 50, 3)}

    def set_field(self, data, name, value):
        start, size = self.fields[name]
        if not 0 <= value < 1 << size:
            raise ValueError(f"{name} {value} doesn't fit")
        number = int.from_bytes(data, "little") & ~(((1 << size) - 1) << start)
        data[:] = (number | value << start).to_bytes(len(data), "little")

    def get_name(self, data):
        return data[self.base_size + 16:self.base_size + 16 + NAME_SIZE].split(b"\xff")[0]


# The directory in the URLs is the only difference between the requests of the games.
GAMES = {
    "dc2": Game("2001 Spring", 256, Game.SPRING, 232),
    "dc3": Game("2001 Autumn", 264, Game.AUTUMN, 232, 816),  # ドリームカップ
    "dc4": Game("2002", 272, Game.AUTUMN, 240),
}

COURSES = {
    "tokyo": ("turf 1400 1600 1800 2000 2200 2300 2400 2500 3200", "dirt 1200 1400 1600 2100"),
    "nakayama": ("turf 1200 1600 1800 2000 2200 2500 3600", "dirt 1000 1200 1800 2400"),
    "kyoto": ("turf 1200 1400 1600 1800 2000 2200 2400 3000 3200", "dirt 1200 1400 1800"),
    "hanshin": ("turf 1200 1400 1600 2000 2200 2500 3000", "dirt 1200 1400 1800"),
    "chukyo": ("turf 1000 1200 1700 1800 2000 2500", "dirt 1000 1600 1700 2300"),
    "fukushima": ("turf 1000 1200 1500 1800 2000 2600", "dirt 1000 1700"),
    "niigata": ("turf 1000 1200 1800 2000 2600", "dirt 1000 1700 2400"),
    "kokura": ("turf 1000 1200 1700 1800 2000 2600", "dirt 1000 1700"),
    # 1000 m on dirt is missing in 2002, 1800 m in 2001 Spring.
    "hakodate": ("turf 1000 1200 1400 1600 1800 2000 2200", "dirt 1200 1700"),
    "sapporo": ("turf 1000 1200 1700 1800 2000 2600", "dirt 1000 1700 2400"),
}
DISTANCES = (1000, 1200, 1400, 1600, 1700, 1800, 2000, 2100, 2200, 2300, 2400, 2500, 3000, 3200, 3600, 1900, 1500, 4000,
             2600, 3100)
SURFACES = ("turf", "dirt")
GATES = (12, 14, 16)
CONDITIONS = {"weather": 4, "ground": 4}


def encode(data):
    number = int.from_bytes(data, "little")
    return bytes(ALPHABET[number >> shift & 0x7F] for shift in range(0, len(data) * 8, 7))


def decode(text, size):
    number = 0
    for index, char in enumerate(text[:(size * 8 + 6) // 7]):
        value = ALPHABET.find(char)
        if value < 0:
            raise ValueError("the data has unknown characters")
        number |= value << index * 7
    if len(text) * 7 < size * 8:
        raise ValueError("the data is too short")
    return (number & (1 << size * 8) - 1).to_bytes(size, "little")


def encode_name(name):
    return bytes(NAME_CHARS.index(char) for char in name)


def decode_name(data):
    return "".join(NAME_CHARS[code] if code < len(NAME_CHARS) else "?" for code in data)


def build_example_horse(game, index):
    """All example horses are made up. The abilities are the same for each game."""
    rng = random.Random(index)
    horse = bytearray(game.horse_size)
    low = rng.choice((10, 12, 14, 16, 18, 20))
    high = min(low + rng.randint(6, 14), 36)
    values = {
        "id": 0x8000, "sex": rng.randint(0, 1), "age": rng.randint(3, 6), "hair": rng.randint(0, 5),
        "speed": rng.randint(8, 31), "stamina": rng.randint(8, 31), "guts": rng.randint(100, 200),
        "power": rng.randint(8, 31), "nature": rng.randint(8, 31), "gate": rng.randint(8, 31),
        "hoof": rng.randint(0, 3), "weight": rng.randint(60, 120), "weight_change": 32, "style": rng.randint(0, 4),
        "distance_low": low, "distance_high": high, "distance_best": (low + high) // 2,
        "condition": rng.randint(128, 255), "race_style": rng.randint(0, 4), "class": 5,
    }
    for name in ("speed", "stamina", "guts", "power", "nature", "gate"):
        values["trained_" + name] = rng.randint(100, 220)
    for name, value in values.items():
        game.set_field(horse, name, value)
    # Farm, stable, horse, father and mother.
    offset = game.base_size
    names = ("レンシュウ", "レンシュウ", EXAMPLE_NAMES[index - 1], "レンシュウノチチ", "レンシュウノハハ")
    for size, name in zip((8, 8, 12, 12, 12), names):
        horse[offset:offset + size] = encode_name(name).ljust(size, bytes([NAME_END]))
        offset += size
    return bytes(horse)


def choose_conditions(rng):
    course = rng.choice(list(COURSES))
    surface = rng.choice(SURFACES)
    distance = rng.choice(COURSES[course][SURFACES.index(surface)].split()[1:])
    return {"course": course, "surface": surface, "distance": int(distance), "weather": rng.randint(0, 1), "ground": 0,
            "month": rng.randint(1, 12), "day": rng.randint(1, 28)}


def check_conditions(race):
    if race["course"] not in COURSES or race["surface"] not in SURFACES:
        raise ValueError(f"the course {race['course']} ({race['surface']}) is not known")
    if str(race["distance"]) not in COURSES[race["course"]][SURFACES.index(race["surface"])].split():
        raise ValueError(f"{race['course']} has no {race['surface']} race of {race['distance']} m")
    for name, count in CONDITIONS.items():
        if race[name] not in range(count):
            raise ValueError(f"{name} has to be from 0 to {count - 1}")
    if race["month"] not in range(1, 13) or race["day"] not in range(1, 32):
        raise ValueError("the date is not valid")


def build_race(game, number, race, horses):
    check_conditions(race)
    horses = list(horses[:MAX_RUNNERS])
    for index in range(EXAMPLE_HORSES):
        if len(horses) >= MIN_RUNNERS:
            break
        horses.append(build_example_horse(game, index + 1))
    gate = next(index for index, count in enumerate(GATES) if count >= len(horses))
    values = (
        (race.get("name", game.race_name), 16), (len(horses), 8), (list(COURSES).index(race["course"]), 6), (race["weather"], 2),
        (0, 6), (race["ground"], 2),  # Weights by age and sex
        (DISTANCES.index(race["distance"]), 5), (gate, 2), (SURFACES.index(race["surface"]), 1),
        (race.get("class", 0), 4), (race.get("age", 0), 2), (race.get("sex", 0), 2), (0, 4), (race["month"], 4),
        (race["day"], 5), (number % 31 + 1, 5), (race.get("round", 1), 4), (number % 500 + 1, 9), (0, 9),
    )
    header = shift = 0
    for value, size in values:
        if not 0 <= value < 1 << size:
            raise ValueError("a value of the race is too high")
        header |= value << shift
        shift += size
    return b"".join(horses).ljust(game.horse_size * MAX_RUNNERS, b"\0") + header.to_bytes(12, "little")


class Store:
    """The uploads in a JSON file: {game: {"horses" or "races": {ID: {...}}}}."""

    def __init__(self, path):
        self.path = path
        self.lock = threading.Lock()

    def load(self):
        try:
            with open(self.path, encoding="utf-8") as file:
                return json.load(file)
        except FileNotFoundError:
            return {}

    def save(self, document):
        temporary = self.path + ".tmp"
        with open(temporary, "w", encoding="utf-8") as file:
            json.dump(document, file, ensure_ascii=False, indent=1)
        os.replace(temporary, self.path)

    def get(self, game_id, kind, number):
        with self.lock:
            return self.load().get(game_id, {}).get(kind, {}).get(number)

    def add(self, game_id, kind, number, password, horse):
        """Returns False if the ID belongs to someone with another password."""
        with self.lock:
            document = self.load()
            entries = document.setdefault(game_id, {}).setdefault(kind, {})
            entry = entries.get(number)
            if entry is None:
                entry = entries[number] = {"password": password}
                if kind == "races":
                    entry.update(choose_conditions(random.Random()), horses=[])
            if entry["password"] != password:
                return False
            if kind == "horses":
                entry["horse"] = horse.hex()
            else:
                # A horse with the same name replaces the last entry.
                game = GAMES[game_id]
                name = game.get_name(horse)
                horses = [old for old in entry["horses"] if game.get_name(bytes.fromhex(old)) != name]
                if len(horses) >= MAX_RUNNERS:
                    raise ValueError(f"the tournament {number} is full")
                entry["horses"] = horses + [horse.hex()]
            self.save(document)
            return True


class Service:
    def __init__(self, store):
        self.store = store

    def get_horse(self, game_id, number):
        game = GAMES[game_id]
        entry = self.store.get(game_id, "horses", f"{number:04}")
        if entry:
            return bytes.fromhex(entry["horse"])
        index = number - FIRST_EXAMPLE + 1
        return build_example_horse(game, index) if 1 <= index <= EXAMPLE_HORSES else None

    def get_race(self, game_id, number):
        game = GAMES[game_id]
        entry = self.store.get(game_id, "races", f"{number:04}")
        if entry:
            return build_race(game, number, entry, [bytes.fromhex(horse) for horse in entry["horses"]])
        return build_race(game, number, choose_conditions(random.Random(number)), []) if number >= FIRST_EXAMPLE else None

    def upload(self, game_id, page, query, body):
        game = GAMES[game_id]
        number, password = query.get("id", ""), query.get("pass", "")
        if not re.fullmatch("[0-9]{4}", number):
            return "ID:NG PASS:OK"
        match = re.search(b"<HTML>(.*?)</HTML>", body, re.DOTALL)
        if not match:
            raise ValueError("the upload has no data")
        horse = decode(match[1], game.horse_size)
        kind = "horses" if page == "hrsreg.cgi" else "races"
        return "ID:OK PASS:OK" if self.store.add(game_id, kind, number, password, horse) else "ID:OK PASS:NG"


class Handler(http.server.BaseHTTPRequestHandler):
    service = None

    def do_GET(self):
        match = re.fullmatch(r"/(dc[234])/(downhrs/hs|downrace/rc)([0-9]{6})\.htm", urllib.parse.urlsplit(self.path).path)
        try:
            data = None
            if match:
                get = self.service.get_horse if match[2] == "downhrs/hs" else self.service.get_race
                data = get(match[1], int(match[3]))
        except (KeyError, OSError, TypeError, ValueError) as error:
            self.log_error("%r", error)
        self.reply(encode(data) if data else None)

    def do_POST(self):
        body = self.rfile.read(min(int(self.headers.get("Content-Length") or 0), MAX_BODY))
        url = urllib.parse.urlsplit(self.path)
        match = re.fullmatch(r"/cgi-bin/(dc[234])/(hrsreg\.cgi|compereg\.cgi)", url.path)
        text = None
        try:
            if match:
                text = self.service.upload(match[1], match[2], dict(urllib.parse.parse_qsl(url.query)), body).encode()
        except (KeyError, OSError, TypeError, ValueError) as error:
            # Without "PASS:" in the reply the game shows an error.
            self.log_error("%r", error)
            text = b"ERROR"
        self.reply(text)

    def reply(self, text):
        # The game looks for the "Not" of "404 Not Found" in the status line.
        if text is None:
            self.send_error(404)
            return
        data = b"<HTML>" + text + b"</HTML>"
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def command_serve(args):
    Handler.service = Service(Store(args.data))
    with http.server.ThreadingHTTPServer((args.host, args.port), Handler) as server:
        print(f"Serving on {args.host}:{args.port}. Stop with Ctrl+C.", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


def command_list(args):
    for game_id, kinds in Store(args.data).load().items():
        game = GAMES[game_id]
        for number, entry in sorted(kinds.get("horses", {}).items()):
            print(f"{game.title}: horse {number} {decode_name(game.get_name(bytes.fromhex(entry['horse'])))}")
        for number, race in sorted(kinds.get("races", {}).items()):
            names = [decode_name(game.get_name(bytes.fromhex(horse))) for horse in race["horses"]]
            print(f"{game.title}: tournament {number} {race['course']} {race['surface']} {race['distance']} m, {', '.join(names)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True, metavar="command")
    command = commands.add_parser("serve", help="answer the requests of the games")
    command.add_argument("--data", default="dreamclassic.json", help="file for the uploads (default: %(default)s)")
    command.add_argument("--host", default="127.0.0.1", help="0.0.0.0 allows other computers (default: %(default)s)")
    command.add_argument("--port", type=int, default=8080, help="(default: %(default)s)")
    command.set_defaults(function=command_serve)

    command = commands.add_parser("list", help="show the uploaded horses and tournaments")
    command.add_argument("--data", default="dreamclassic.json", help="file with the uploads (default: %(default)s)")
    command.set_defaults(function=command_list)

    args = parser.parse_args()
    try:
        args.function(args)
    except (OSError, ValueError) as error:
        sys.exit(f"Error: {error}")


if __name__ == "__main__":
    main()
