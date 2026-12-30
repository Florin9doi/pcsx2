#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
# SPDX-License-Identifier: GPL-3.0+

"""Serve the i-mode features of "Tamamayu Monogatari 2" (玉繭物語2 〜滅びの蟲〜, SLPS-25054).

The game has a board where players trade items, and downloads teams of monsters for the arena.

  1. Start the server with your disc:  tamamayu2.py serve game.iso
     With your own data:               tamamayu2.py example > data.json, edit the file,
                                       tamamayu2.py serve game.iso data.json
  2. In PCSX2 select "i-mode Adaptor" for controller port 2 and enter the server's address and port
     (default 127.0.0.1:8080).
  3. Register a name in the title menu (iモード登録, 新規登録).
  4. Battle teams: title menu, 時空の闘技場, ダウンロード. They are saved to a memory card.
     Item trades: the shop キキナク商会, later in the game.

  Show the items, monsters and skills: tamamayu2.py list game.iso items

The names of items, monsters and skills are read from the disc (an image, or the file SLPS_250.54). The data file is read
again for each request. Players and their trades are kept in the file given with --state. The game doesn't send anything
that identifies the player, so there is one player for each network address.
"""

# The protocol was worked out from the game's code. The contents of the original server are not known.

import argparse
import base64
import http.server
import json
import os
import struct
import sys
import threading
import time
import unicodedata
import urllib.parse

SECTOR_SIZE = 2048
GAME_FILE = b"SLPS_250.54"

# Tables of the game (address, size of an entry, number of entries). Each entry starts with the name.
ELF_OFFSET = 0xF5000
ITEMS = (0x51F8F0, 76, 666)
SPECIES = (0x4E63E0, 260, 268)
SKILLS = (0x502A80, 164, 89)
STAGE_ELEMENTS = 0x4E56D0
RECEIPT_ITEM = 490

RESULT_OK = 0
RESULT_MAINTENANCE = 4
RESULT_NOT_REGISTERED = 8
RESULT_NAME_IN_USE = 10
RESULT_ALREADY_REQUESTED = 11
RESULT_BOARD_FULL = 12
RESULT_GONE = 13  # Answer: somebody else was faster. Check: the item was confiscated.
RESULT_WAITING = 14
RESULT_TRADED = 15
RESULT_RETURNED = 16

REQUEST_NONE = 0
REQUEST_OPEN = 1
REQUEST_ACCEPTED = 2

# The game tells the player about these limits.
CLOSE_TIME = 24 * 3600
COLLECT_TIME = 48 * 3600

MAX_NEWS = 20
MAX_RESULTS = 10
MAX_REQUESTS = 1000
MAX_CATEGORIES = 10
MAX_TEAMS = 3
MAX_MONSTERS = 8
MAX_SKILLS = 5
MAX_LEVEL = 20
FIRST_OFFER_ID = 1000000

MONSTER_SIZE = 152
EMPTY_PLACE = 8
CENTRE = 4  # The player stands here.

EXAMPLE = {
    "news": ["PCSX2のサーバーへ\nようこそ！"],
    "accept_after": 5,
    "accept_name": "ゲンキ",
    "accept_message": "ありがとう！",
    "offers": [
        {"name": "カフー", "icon": 0, "wants": "ヨモギ生薬", "gives": "メルのさけ7年", "message": "よろしくね"},
        {"name": "マユ", "icon": 1, "wants": "メルのさけ1年", "gives": "アヤヨモギ生薬", "message": "おねがいします"},
    ],
    "categories": [
        {"name": "しょきゅう", "teams": [
            {"name": "ムシムシだん", "message": "かかってこい！", "monsters": [
                {"species": "ルッチ", "level": 5, "place": 1},
                {"species": "ヘルッチ", "level": 5, "place": 3},
                {"species": "ドレッチ", "level": 6, "place": 5},
                {"species": "ゲラルッチ", "level": 6, "place": 7},
            ]},
        ]},
        {"name": "じょうきゅう", "teams": [
            {"name": "さいきょうチーム", "message": "まけないよ！", "monsters": [
                {"species": "サリガラン", "level": 15, "skills": ["かしこさUP3", "体力UP3"], "place": 0},
                {"species": "ドグルーガ", "level": 15, "skills": ["ちからUP3"], "place": 2},
                {"species": "ナックルチュー", "level": 16, "place": 6},
                {"species": "デビルチュー", "level": 16, "place": 8},
            ]},
        ]},
    ],
}


def normalize(name):
    """Accept full and half width characters, the game mostly uses full width."""
    return unicodedata.normalize("NFKC", str(name)).strip()


def get_number(value, first, last, where):
    if isinstance(value, bool) or not isinstance(value, int) or not first <= value <= last:
        raise ValueError(f"{where}: expected a number from {first} to {last}, not {value!r}")
    return value


def check_text(text, limit, where):
    """Return the text with full width characters. The game shows nothing and hangs if there are half width characters."""
    if not isinstance(text, str):
        raise ValueError(f"{where}: expected a text, not {text!r}")
    text = unicodedata.normalize("NFKC", text)
    text = text.translate({code: code + 0xFEE0 for code in range(0x21, 0x7F)} | {0x20: 0x3000})
    try:
        size = len(text.encode("cp932"))
    except UnicodeEncodeError as error:
        raise ValueError(f"{where}: the game doesn't have the character {text[error.start]!r}") from None
    if size > limit:
        raise ValueError(f"{where}: {text!r} is too long, {size} of {limit} bytes (each character needs two)")
    return text


class Disc:
    """The tables in the game's program."""

    def __init__(self, path):
        with open(path, "rb") as file:
            data = file.read(4)
            file.seek(0)
            self.data = file.read() if data == b"\x7fELF" else self._read_program(file)
        if self.get_name(ITEMS, RECEIPT_ITEM) != "依頼書":
            raise ValueError(f"{path} is not Tamamayu Monogatari 2 (SLPS-25054)")
        self.numbers = {}
        for table in (ITEMS, SPECIES, SKILLS):
            names = self.numbers[table] = {}
            for number in range(table[2]):
                names.setdefault(normalize(self.get_name(table, number)), number)

    @staticmethod
    def _read_program(file):
        file.seek(16 * SECTOR_SIZE)
        descriptor = file.read(SECTOR_SIZE)
        if descriptor[1:6] != b"CD001":
            raise ValueError(f"{file.name} is not an ISO image")
        file.seek(struct.unpack_from("<I", descriptor, 158)[0] * SECTOR_SIZE)
        directory = file.read(struct.unpack_from("<I", descriptor, 166)[0])
        for sector in range(0, len(directory), SECTOR_SIZE):
            pos = sector
            while pos < min(sector + SECTOR_SIZE, len(directory)) and directory[pos] != 0:
                name = directory[pos + 33:pos + 33 + directory[pos + 32]]
                if name.split(b";")[0].upper() == GAME_FILE:
                    file.seek(struct.unpack_from("<I", directory, pos + 2)[0] * SECTOR_SIZE)
                    return file.read(struct.unpack_from("<I", directory, pos + 10)[0])
                pos += directory[pos]
        raise ValueError(f"{file.name} is not Tamamayu Monogatari 2 (SLPS-25054)")

    def unpack(self, layout, address):
        try:
            return struct.unpack_from("<" + layout, self.data, address - ELF_OFFSET)
        except struct.error:
            raise ValueError("the game's program is too small") from None

    def get_raw_name(self, table, number):
        return self.unpack("20s", table[0] + number * table[1])[0].split(b"\0")[0]

    def get_name(self, table, number):
        return self.get_raw_name(table, number).decode("cp932", "replace")

    def find(self, table, value, where):
        """Return the number for a name or a number."""
        if isinstance(value, str):
            number = self.numbers[table].get(normalize(value))
            if number is None:
                raise ValueError(f"{where}: {value!r} is unknown, see the list command")
            return number
        return get_number(value, 0, table[2] - 1, where)

    def build_monster(self, species, level, skills):
        """Build a monster like the game does for its own teams (0x16B9C0), without the random differences."""
        entry = SPECIES[0] + species * SPECIES[1]
        base = self.unpack("7i", entry + 40)
        growth = self.unpack("7i", entry + 68)
        abilities = [self.unpack("2h", entry + 112 + 4 * i) for i in range(19)]
        percent = [100] * 7
        extra = [0] * 7
        for skill in skills:
            address = SKILLS[0] + skill * SKILLS[1]
            kind = self.unpack("i", address + 24)[0]
            if kind == 1:
                for i in range(19):
                    ability = self.unpack("2h", address + 44 + 4 * i)
                    if abilities[i][0] == 0 or ability[1] > abilities[i][1]:
                        abilities[i] = ability
            elif kind in (2, 3):
                values = percent if kind == 2 else extra
                for i, value in enumerate(self.unpack("7i", address + 120)):
                    values[i] += value
        stats = [min((base[i] + growth[i] * (level - 1)) // 100, 999) for i in range(7)]
        stats = [max(0, min(stats[i] * percent[i] // 100 + extra[i], 999)) for i in range(7)]
        stage, element = self.unpack("i", entry + 36)[0], self.unpack("i", entry + 192)[0]
        elements = [value if value in (-1, 1, 20) else value + element
                    for value in self.unpack("5i", STAGE_ELEMENTS + 20 * stage)]
        return struct.pack("<20shhb3xibxhh7h19h19h4h5h5bx", self.get_raw_name(SPECIES, species),
                           self.unpack("h", entry + 24)[0], species, stage, 5, level, -100 if level < 10 else -200,
                           self.unpack("h", entry + 252)[0], *stats, *(ability[0] for ability in abilities),
                           *(ability[1] for ability in abilities), *self.unpack("4i", entry + 96),
                           *(skills + [-1] * (MAX_SKILLS - len(skills))), *elements)


def read_team(disc, team, where):
    """Return name, message and a list of (species, level, skills, place)."""
    name = check_text(team.get("name", ""), 16, f"{where}, name")
    message = check_text(team.get("message", ""), 32, f"{where}, message")
    entries = team.get("monsters") or []
    if not 1 <= len(entries) <= MAX_MONSTERS:
        raise ValueError(f"{where}: a team has 1 to {MAX_MONSTERS} monsters")
    monsters = []
    places = set()
    for number, entry in enumerate(entries, 1):
        position = f"{where}, monster {number}"
        species = disc.find(SPECIES, entry.get("species"), position)
        level = get_number(entry.get("level"), 1, MAX_LEVEL, f"{position}, level")
        skills = [disc.find(SKILLS, skill, position) for skill in entry.get("skills", [])]
        if len(skills) > MAX_SKILLS:
            raise ValueError(f"{position}: more than {MAX_SKILLS} skills")
        place = get_number(entry.get("place"), 0, 8, f"{position}, place")
        if place == CENTRE or place in places:
            raise ValueError(f"{position}: place {place} is taken")
        places.add(place)
        monsters.append((species, level, skills, place))
    return name, message, monsters


def build_team(disc, team):
    name, _, monsters = team
    formation = [EMPTY_PLACE] * 9
    data = b""
    for number, (species, level, skills, place) in enumerate(monsters):
        formation[place] = number
        data += disc.build_monster(species, level, skills)
    data = data.ljust(9 * MONSTER_SIZE, b"\xff")
    return struct.pack("<20s16x", name.encode("cp932")) + data + struct.pack("<b9b6x", len(monsters), *formation)


class Data:
    """The checked contents of the data file."""

    def __init__(self, disc, document):
        if not isinstance(document, dict):
            raise ValueError("the data file has to contain an object")
        self.news = [check_text(text, 119, "news") for text in document.get("news", [])]
        if len(self.news) > MAX_NEWS or any(text.count("\n") > 6 for text in self.news):
            raise ValueError(f"news: at most {MAX_NEWS} texts with 7 lines each")

        self.accept_after = document.get("accept_after")
        if self.accept_after is not None:
            self.accept_after = get_number(self.accept_after, 0, CLOSE_TIME // 60 - 1, "accept_after") * 60
        self.accept_name = check_text(document.get("accept_name", ""), 12, "accept_name")
        self.accept_message = check_text(document.get("accept_message", ""), 64, "accept_message")

        self.offers = []
        for number, offer in enumerate(document.get("offers", []), 1):
            where = f"offer {number}"
            self.offers.append({
                "id": FIRST_OFFER_ID + number,
                "name": check_text(offer.get("name", ""), 12, f"{where}, name"),
                "icon": get_number(offer.get("icon", 0), 0, 255, f"{where}, icon"),
                "wants": disc.find(ITEMS, offer.get("wants"), where),
                "gives": disc.find(ITEMS, offer.get("gives"), where),
                "message": check_text(offer.get("message", ""), 64, f"{where}, message"),
            })

        self.categories = []
        for category in document.get("categories", []):
            name = check_text(category.get("name", ""), 32, "name of a category")
            teams = [read_team(disc, team, f"category {name}, team {number}")
                     for number, team in enumerate(category.get("teams", []), 1)]
            if not 1 <= len(teams) <= MAX_TEAMS:
                raise ValueError(f"category {name}: a category has 1 to {MAX_TEAMS} teams")
            self.categories.append((name, teams))
        if len(self.categories) > MAX_CATEGORIES:
            raise ValueError(f"at most {MAX_CATEGORIES} categories")


def load_data(disc, path):
    if not path:
        return Data(disc, EXAMPLE)
    with open(path, encoding="utf-8-sig") as file:
        try:
            return Data(disc, json.load(file))
        except (AttributeError, TypeError) as error:
            raise ValueError(f"{path} has a wrong structure ({error})") from None


class State:
    """The players and their requests. A player has at most one request."""

    def __init__(self, path):
        self.path = path
        self.players = {}
        self.next_id = 1
        if os.path.exists(path):
            with open(path, encoding="utf-8") as file:
                document = json.load(file)
            self.players = document["players"]
            self.next_id = document["next_id"]

    def save(self):
        temporary = self.path + ".tmp"
        with open(temporary, "w", encoding="utf-8") as file:
            json.dump({"next_id": self.next_id, "players": self.players}, file, ensure_ascii=False, indent=2)
        os.replace(temporary, self.path)

    def update(self, data, now):
        """Let the server accept requests that nobody else has accepted."""
        for player in self.players.values():
            request = player.get("request")
            if request and "accepted" not in request and data.accept_after is not None:
                if data.accept_after <= now - request["time"]:
                    request["accepted"] = {"name": data.accept_name, "icon": 0, "message": data.accept_message}

    def get_open_requests(self, now):
        return [player for player in self.players.values()
                if player.get("request") and "accepted" not in player["request"] and
                now - player["request"]["time"] < CLOSE_TIME]


def escape(text):
    # The game removes white space from the reply, and replaces these with a space and a new line.
    return text.replace("\\", "").replace(" ", "\\\\").replace("\r", "").replace("\n", "\\n")


def unescape(text):
    return text.replace("\\\\", " ").replace("\\n", "\n").replace("\\r", "").replace("\\t", " ").replace("\\", "")


def build_reply(fields):
    # The game skips three bytes between the name and the value.
    lines = "".join(f"{name}[A]\r\n{{{escape(str(value))}}}\r\n" for name, value in fields.items())
    return f"<CGI-RECEIVE-FST>\r\n{lines}<CGI-RECEIVE-END>\r\n".encode("cp932", "replace")


class Service:
    def __init__(self, disc, data_path, state_path):
        self.disc = disc
        self.data_path = data_path
        self.data = load_data(disc, data_path)
        self.state = State(state_path)
        self.lock = threading.Lock()

    def handle(self, address, query):
        """Return the fields of the reply to a request."""
        command = query.get("com", "")
        function = getattr(self, "command_" + command, None)
        if not function:
            raise ValueError(f"unknown command {command!r}")
        with self.lock:
            self.data = load_data(self.disc, self.data_path)
            now = int(time.time())
            self.state.update(self.data, now)
            player = self.state.players.get(address)
            fields = {"com": command, "ret": RESULT_OK, "prm": "", "rid": player["id"] if player else 0}
            if not player and command not in ("inf", "ure", "dwh", "dwf"):
                return fields | {"ret": RESULT_NOT_REGISTERED}
            fields |= self.build_player(player, now)
            result = function(address, player, query, now)
            self.state.save()
        return fields | result

    @staticmethod
    def build_player(player, now):
        # mym: the monthly fee for the service is paid. This makes the game skip the registration at DoCoMo.
        fields = {"mym": 1, "ent": 1 if player else 0, "tm0": now, "tm1": now, "afg": REQUEST_NONE,
                  "aw0": 0, "aw1": COLLECT_TIME, "mny": 0, "rnk": 0}
        if not player:
            return fields
        fields |= {"rid": player["id"], "hnm": player["name"], "uic": player["icon"], "ct0": 0,
                   "ct1": player["requested"], "ct2": player["completed"], "ct3": 0}
        request = player.get("request")
        if request:
            fields |= {"afg": REQUEST_OPEN, "bit": request["wants"], "rit": request["gives"],
                       "bms": request["message"], "atm": request["time"]}
            accepted = request.get("accepted")
            if accepted:
                fields |= {"afg": REQUEST_ACCEPTED, "rhn": accepted["name"], "rui": accepted["icon"],
                           "rms": accepted["message"]}
        return fields

    def command_inf(self, address, player, query, now):
        fields = {"inf_mes_num": len(self.data.news), "mtf": 0}
        return fields | {f"inf_mes_{number:02}": text for number, text in enumerate(self.data.news)}

    def set_name(self, address, query):
        name = check_text(unescape(query.get("hnm", "")).strip(), 12, "hnm")
        if not name:
            raise ValueError("the name is empty")
        if any(key != address and player["name"] == name for key, player in self.state.players.items()):
            return {"ret": RESULT_NAME_IN_USE}
        player = self.state.players.get(address)
        if not player:
            player = self.state.players[address] = {"id": self.state.next_id, "requested": 0, "completed": 0}
            self.state.next_id += 1
        player |= {"name": name, "icon": int(query.get("uic", 0))}
        return {"rid": player["id"], "ent": 1, "hnm": name, "uic": player["icon"]}

    def command_ure(self, address, player, query, now):
        return self.set_name(address, query)

    def command_uch(self, address, player, query, now):
        return self.set_name(address, query)

    def command_urd(self, address, player, query, now):
        del self.state.players[address]
        return {"ent": 0}

    def command_ehi(self, address, player, query, now):
        """Put a request on the board."""
        request = player.get("request")
        if request and ("accepted" in request or now - request["time"] < COLLECT_TIME):
            return {"ret": RESULT_ALREADY_REQUESTED}
        if len(self.state.get_open_requests(now)) >= MAX_REQUESTS:
            return {"ret": RESULT_BOARD_FULL}
        wants = get_number(int(query["bit"]), 0, ITEMS[2] - 1, "bit")
        gives = get_number(int(query["rit"]), 0, ITEMS[2] - 1, "rit")
        player["request"] = {"wants": wants, "gives": gives, "message": unescape(query.get("bms", "")), "time": now}
        player["requested"] += 1
        return self.build_player(player, now)

    def command_awd(self, address, player, query, now):
        """Accept a request of somebody else."""
        number = int(query["aid"])
        if any(offer["id"] == number for offer in self.data.offers):
            return {}
        for owner in self.state.get_open_requests(now):
            if owner["id"] == number and owner is not player:
                owner["request"]["accepted"] = {"name": player["name"], "icon": player["icon"],
                                                "message": unescape(query.get("rms", ""))}
                return {}
        return {"ret": RESULT_GONE}

    def command_chk(self, address, player, query, now):
        """Check the own request, or cancel it."""
        request = player.get("request")
        if not request:
            return {"ret": RESULT_GONE}
        age = now - request["time"]
        if age >= COLLECT_TIME:
            result = RESULT_GONE
        elif "accepted" in request:
            result = RESULT_TRADED
            player["completed"] += 1
        elif age >= CLOSE_TIME or query.get("bht") == "1":
            result = RESULT_RETURNED
        else:
            return {"ret": RESULT_WAITING}
        # The game hands out the item when it gets this reply, and then uses the new state for its menu.
        del player["request"]
        return {"ret": result, "afg": REQUEST_NONE, "anl": request["gives"]}

    def command_sch(self, address, player, query, now):
        """Search the board for requests with an item, or a range of items."""
        key = "gives" if query.get("stp") == "1" else "wants"
        items = range(int(query["sfs"]), int(query["sed"]) + 1)
        entries = [offer | {"time": now, "requested": 0, "completed": 0} for offer in self.data.offers]
        entries += [owner | owner["request"] for owner in self.state.get_open_requests(now) if owner is not player]
        entries = [entry for entry in entries if entry[key] in items]
        entries = sorted(entries, key=lambda entry: entry["time"])[:MAX_RESULTS]
        fields = {"fnm": len(entries)}
        for number, entry in enumerate(entries):
            values = {"rid": entry["id"], "hnm": entry["name"], "uic": entry["icon"], "ct0": 0,
                      "ct1": entry["requested"], "ct2": entry["completed"], "ct3": 0, "bit": entry["wants"],
                      "rit": entry["gives"], "bms": entry["message"], "atm": entry["time"]}
            fields |= {f"fdt_{number:02}_{name}": value for name, value in values.items()}
        return fields

    def command_dwh(self, address, player, query, now):
        """List the teams."""
        fields = {"dwf": "team", "cat_num": len(self.data.categories)}
        for i, (category, teams) in enumerate(self.data.categories):
            fields |= {f"c{i:02}_defs": category, f"c{i:02}_team": len(teams)}
            for j, (name, message, monsters) in enumerate(teams):
                prefix = f"c{i:02}_t{j:02}_"
                fields |= {prefix + "name": name, prefix + "actr": 0, prefix + "mess": message,
                           prefix + "snum": len(monsters)}
                for k, (species, level, _, _) in enumerate(monsters):
                    fields |= {f"{prefix}sp{k:02}": species, f"{prefix}rk{k:02}": level}
        return fields

    def command_dwf(self, address, player, query, now):
        """Send a team."""
        category = get_number(int(query["dct"]), 0, len(self.data.categories) - 1, "dct")
        teams = self.data.categories[category][1]
        team = teams[get_number(int(query["dtm"]), 0, len(teams) - 1, "dtm")]
        return {"dat": base64.b64encode(build_team(self.disc, team)).decode()}


class Handler(http.server.BaseHTTPRequestHandler):
    service = None

    def do_POST(self):
        body = self.rfile.read(min(int(self.headers.get("Content-Length") or 0), 0x10000)).decode("ascii", "replace")
        if urllib.parse.urlsplit(self.path).path.rpartition("/")[2] != "ps2_imode.f":
            self.send_error(404)
            return
        query = dict(urllib.parse.parse_qsl(body, encoding="cp932", errors="replace"))
        try:
            fields = self.service.handle(self.client_address[0], query)
        except (KeyError, OSError, ValueError) as error:
            self.log_error("%s: %r", query.get("com"), error)
            fields = {"com": query.get("com", ""), "ret": RESULT_MAINTENANCE}
        self.log_message("%s: result %s", query.get("com"), fields["ret"])
        data = build_reply(fields)
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def command_serve(args):
    Handler.service = Service(Disc(args.disc), args.file, args.state)
    with http.server.ThreadingHTTPServer((args.host, args.port), Handler) as server:
        print(f"Serving on {args.host}:{args.port}. Stop with Ctrl+C.", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


def command_example(args):
    sys.stdout.reconfigure(encoding="utf-8")
    print(json.dumps(EXAMPLE, ensure_ascii=False, indent=2))


def command_list(args):
    sys.stdout.reconfigure(encoding="utf-8")
    disc = Disc(args.disc)
    table = {"items": ITEMS, "monsters": SPECIES, "skills": SKILLS}[args.table]
    for number in range(table[2]):
        print(f"{number:3} {disc.get_name(table, number)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True, metavar="command")
    disc_help = "ISO image, or the file SLPS_250.54 from the disc"

    command = commands.add_parser("serve", help="run the trade board and send battle teams to the game")
    command.add_argument("disc", help=disc_help)
    command.add_argument("file", nargs="?", help="JSON file with news, trades and teams (default: the example)")
    command.add_argument("--state", default="tamamayu2-players.json",
                         help="file for the players and their trades (default: %(default)s)")
    command.add_argument("--host", default="127.0.0.1", help="0.0.0.0 allows other computers (default: %(default)s)")
    command.add_argument("--port", type=int, default=8080, help="(default: %(default)s)")
    command.set_defaults(function=command_serve)

    command = commands.add_parser("example", help="print the example file")
    command.set_defaults(function=command_example)

    command = commands.add_parser("list", help="show the names that can be used in the file")
    command.add_argument("disc", help=disc_help)
    command.add_argument("table", choices=("items", "monsters", "skills"), help="names to show")
    command.set_defaults(function=command_list)

    args = parser.parse_args()
    try:
        args.function(args)
    except (OSError, ValueError) as error:
        sys.exit(f"Error: {error}")


if __name__ == "__main__":
    main()
