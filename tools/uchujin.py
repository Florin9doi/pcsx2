#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
# SPDX-License-Identifier: GPL-3.0+

"""Serve the i-mode download of "Uchuujin tte Naani?" (うちゅ〜じんってなぁに？, SLPM-62070).

The game downloads an alien and its owner: looks, phrases, the owner's profile, a gift and two questions for the player.
After the game was finished with this alien, the player's answers to the questions can be uploaded.

  1. Start the server:                 uchujin.py serve
     With your own alien:              uchujin.py example > alien.json, edit the file, uchujin.py serve alien.json
     With all bonus items:             uchujin.py serve --unlock all
  2. In PCSX2 select "i-mode Adaptor" for controller port 2 and enter the server's address and port
     (default 127.0.0.1:8080). Choose "i-modeをつなげる" in the game's title menu.

  Show the foods and bonus items:      uchujin.py list

The file is read again for each download. The uploaded answers are added to the votes until the server is stopped, and
the same answers are only accepted once.
"""

# The format was worked out from the game's code. The contents of the original pages are not known.

import argparse
import http.server
import json
import re
import sys
import threading
import urllib.parse

# The game skips a fixed number of bytes instead of looking for the end of the HTTP header.
HEADER_SIZE = 143

FIRST_LINE = "kawakami"
LAST_LINE = "seiji"
# The game says that the data was already uploaded. The zero is needed, the game doesn't clear the rest of its buffer.
UPLOAD_REPEATED = b"upload error!\0"
UPLOAD_OK = b"OK\0"

# Item numbers of the game (table at 0x22DF30 in RAM, 44 bytes per item). The empty ones are not used.
FOODS = dict(enumerate("""
ジュース きのこ 笑いダケ にんじん ピーマン ジャガイモ - はくさい かぼちゃ セロリ 中ジョッキ 青い汁 コーラ飲料 牛乳 コーヒー お酒 -
酢 サラダ油 マヨネーズ - ラーメン 食パン ナン おにぎり ホットドック ハンバーガー サンドイッチ 肉まん チーズ - ドリアン すいか もも
レモン バナナ カプセル剤 栄養ドリンク 寿司 鯛 マグロ ちくわ カレー 豆腐 鳥の丸焼き 梅干 肉の丸焼き ぎょうざ しゅうまい プリン
アイスキャンディー ガラナチョコ スナック菓子 バースデーケーキ ジャンボエクレア
""".split(), 1))
FOODS = {name: number for number, name in FOODS.items() if name != "-"}

# The gift is unlocked too. The game uses the number as an index without a check, so nothing else is allowed.
GIFTS = {name: number for number, name in enumerate("""
とうもろこし ねぎ ゴーヤ お茶 うどん たこ焼き 広島焼き りんご みかん ぶどう 笹だんご 牛タン 神戸牛 ふぐさし めんたいこ さつまあげ
かつお クレープ 温泉饅頭 ういろう カステラ
""".split(), 56)}

# In the order of the page.
BONUS_ITEMS = """
宇宙肉 宇宙ビスケット 宇宙ゴハン 宇宙パン 宇宙ドリンク（赤） 宇宙ドリンク（白） 宇宙ドリンク（ロゼ）
宇宙鉱石α 宇宙鉱石β 宇宙鉱石γ 宇宙鉱石δ 宇宙鉱石ε 宇宙鉱石ζ 宇宙鉱石η 宇宙ペット
""".split()

LOOKS = 9  # Types of eyes, mouths and skins. The eyes decide the character, the mouth which type of person it likes.

# The start values which the game itself uses for each type (0x257358, 0x257368 and 0x257378).
EYES_VALUES = (40, 45, 50, 55, 60, 65, 70, 75, 80)
MOUTH_VALUES = EYES_VALUES
SKIN_VALUES = EYES_VALUES[::-1]

PROFILE_ENTRIES = 8

# Mostly the texts of the game's own alien.
EXAMPLE = {
    "alien": {
        "name": "ピピ",
        "eyes": 0,
        "mouth": 2,
        "skin": 4,
        "greeting": "ハロー",
        "ending": "ぴょん",
        "happy": "はっぴー",
        "angry": "ムカツク",
        "tasty": "オイシー",
        "favourite_foods": ["ラーメン", "プリン", "すいか"],
    },
    "owner": {
        "name": "管理人",
        "home": "東京都",
        "sex": "女性",
        "gift": "たこ焼き",
        "profile": [
            ["趣味は", "テニスです。"],
            ["仕事は", "ＯＬです。"],
            ["ヒマな時は", "ショッピングしてます。"],
            ["ヒミツは", "あの…言えません。"],
            ["気になる事は", "自分のプロポーションです。"],
            ["最近、良かったこと", "懸賞で車が当たったよ！"],
            ["哀しい出来事は", "飼ってる犬が元気がないの…。"],
            ["好きな季節は", "秋です。"],
        ],
    },
    "questions": [
        {
            "number": 1,
            "title": "生まれ変わったら何になる？",
            "text": "地球人には生まれ変わる説があるけど、生まれ変わるとしたら「魚」か「鳥」、どっちになりたい？",
            "answers": [
                {"text": "やっぱ魚でしょ！", "votes": 12, "reasons": ["海が大好きだから！", "お魚食べ放題だもん！"]},
                {"text": "やっぱ鳥でしょ！", "votes": 34,
                 "reasons": ["空が自由に飛べるから。", "海外へタダで行けそうだから。"]},
            ],
        },
        {
            "number": 2,
            "title": "地球人の祖先はなぁに？",
            "text": "地球人の祖先は「猿」か「宇宙人」のどっちだと思う？",
            "answers": [
                {"text": "猿が祖先！", "votes": 56,
                 "reasons": ["人間に似てるサルが先祖だと思う。", "親父がサルっぽいから。"]},
                {"text": "宇宙人が祖先！", "votes": 78,
                 "reasons": ["先祖は未来の宇宙人だ！", "宇宙人の方が夢が広がる。"]},
            ],
        },
    ],
    "unlock": [],
}


def encode_text(text, limit, where):
    # The game copies the texts into fixed buffers without a check.
    if not isinstance(text, str):
        raise ValueError(f"{where}: a text is needed")
    result = bytearray()
    for char in text:
        if char == " ":
            char = "\u3000"
        elif "!" <= char <= "~":
            char = chr(ord(char) + 0xFEE0)
        char = {"\u301C": "\uFF5E", "\u2212": "\uFF0D"}.get(char, char)
        try:
            encoded = char.encode("cp932")
        except UnicodeEncodeError:
            encoded = b""
        if len(encoded) != 2:
            raise ValueError(f"{where}: the game can't show {char!r}, use full-width characters")
        result += encoded
    if len(result) > limit * 2:
        raise ValueError(f"{where}: the text is too long, the limit is {limit} characters")
    return bytes(result)


def get_number(value, first, last, where):
    if isinstance(value, bool) or not isinstance(value, int) or not first <= value <= last:
        raise ValueError(f"{where}: a number from {first} to {last} is needed")
    return value


def get_item(name, items, where):
    if not isinstance(name, str) or name not in items:
        raise ValueError(f"{where}: unknown item {name!r}, see the list command")
    return items[name]


def get_list(value, count, where):
    if not isinstance(value, list) or len(value) != count:
        raise ValueError(f"{where}: a list with {count} entries is needed")
    return value


def build_page(data, unlock=(), votes=None):
    """votes: {(question number, answer index): number of uploads}"""
    alien, owner = data["alien"], data["owner"]
    eyes = get_number(alien["eyes"], 0, LOOKS - 1, "alien, eyes")
    mouth = get_number(alien["mouth"], 0, LOOKS - 1, "alien, mouth")
    skin = get_number(alien["skin"], 0, LOOKS - 1, "alien, skin")
    foods = get_list(alien["favourite_foods"], 3, "favourite_foods")

    unlock = set(unlock) | set(data.get("unlock", []))
    for name in unlock:
        get_item(name, dict.fromkeys(BONUS_ITEMS), "unlock")

    lines = [
        FIRST_LINE,
        encode_text(owner["name"], 4, "owner, name"),
        encode_text(owner["home"], 4, "owner, home"),
        encode_text(owner["sex"], 3, "owner, sex"),
        encode_text(alien["name"], 4, "alien, name"),
        eyes,
        mouth,
        skin,
        *(get_item(food, FOODS, "favourite_foods") for food in foods),
        EYES_VALUES[eyes],
        MOUTH_VALUES[mouth],
        SKIN_VALUES[skin],
        get_item(owner["gift"], GIFTS, "owner, gift"),
        *(int(name in unlock) for name in BONUS_ITEMS),
        *(encode_text(alien[key], 8, f"alien, {key}") for key in ("greeting", "ending", "happy", "angry", "tasty")),
    ]
    for entry in get_list(owner["profile"], PROFILE_ENTRIES, "owner, profile"):
        lines += [encode_text(text, 16, "owner, profile") for text in get_list(entry, 2, "owner, profile")]

    questions = get_list(data["questions"], 2, "questions")
    if questions[0]["number"] == questions[1]["number"]:
        raise ValueError("questions: the numbers have to be different")
    for question in questions:
        # The number is one digit in the upload.
        number = get_number(question["number"], 0, 9, "question, number")
        answers = get_list(question["answers"], 2, "question, answers")
        reasons = [get_list(answer["reasons"], 2, "answer, reasons") for answer in answers]
        lines += [
            number,
            encode_text(question["title"], 16, "question, title"),
            encode_text(question["text"], 60, "question, text"),
            *(encode_text(answer["text"], 8, "answer, text") for answer in answers),
            # The game has a bug: for the second answer of the first question it shows the votes of the second question.
            *(min(get_number(answer["votes"], 0, 9999, "answer, votes") + (votes or {}).get((number, index), 0), 9999)
              for index, answer in enumerate(answers)),
            *(encode_text(reasons[answer][index], 32, "answer, reasons") for index in range(2) for answer in range(2)),
        ]
    lines.append(LAST_LINE)
    # No \r, it would become a part of the texts.
    return b"".join((line if isinstance(line, bytes) else str(line).encode()) + b"\n" for line in lines)


def build_content_type(body_size):
    # PCSX2 builds the header which the game sees (BuildResponse in IModeHttp.cpp) and only the type is under our control.
    header = f"HTTP/1.0 200 OK\r\nContent-Type: \r\nContent-Length: {body_size}\r\n\r\n"
    content_type = "text/plain; padding="
    return content_type.ljust(HEADER_SIZE - len(header), "x")


def load_file(path):
    if path is None:
        return EXAMPLE
    with open(path, encoding="utf-8-sig") as file:
        return json.load(file)


def build_from_file(args, votes=None):
    try:
        return build_page(load_file(args.file), args.unlock, votes)
    except KeyError as error:
        raise ValueError(f"{error} is missing") from None
    except (TypeError, AttributeError):
        raise ValueError("the file doesn't have the structure of the example") from None


class Handler(http.server.BaseHTTPRequestHandler):
    options = None
    lock = threading.Lock()
    uploads = set()
    votes = {}

    def parse_request(self):
        # The upload has Shift-JIS text in the URL without any encoding, and some of the bytes look like spaces.
        self.raw_requestline = re.sub(rb"[\x80-\xFF]", lambda match: b"%%%02X" % match[0][0], self.raw_requestline)
        return super().parse_request()

    def do_GET(self):
        url = urllib.parse.urlsplit(self.path)
        name = url.path.rpartition("/")[2]
        if name == "dnload.cgi":
            try:
                with self.lock:
                    data = build_from_file(self.options, self.votes)
            except (OSError, ValueError) as error:
                self.log_error("%s", error)
                self.send_error(500)
                return
        elif name == "upload.cgi":
            data = self.receive_upload(url.query)
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", build_content_type(len(data)))
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def receive_upload(self, query):
        fields = dict(urllib.parse.parse_qsl(query, encoding="cp932", errors="replace"))
        with self.lock:
            if query in self.uploads:
                print("The same answers again, not counted.", flush=True)
                return UPLOAD_REPEATED
            self.uploads.add(query)
            print(f"Answers from {fields.get('myname', '?')!r} about the alien {fields.get('uname', '?')!r}:")
            for letter in "AB":
                number, answer = fields.get("type" + letter, ""), fields.get("check" + letter, "")
                print(f"  question {number}: answer {answer}, reason {fields.get('mes' + letter, '')!r}", flush=True)
                if re.fullmatch("[0-9]", number) and answer in ("0", "1"):
                    key = int(number), int(answer)
                    self.votes[key] = self.votes.get(key, 0) + 1
        return UPLOAD_OK


def unlock_argument(text):
    if text != "all" and text not in BONUS_ITEMS:
        raise argparse.ArgumentTypeError(f"unknown item '{text}', see the list command")
    return text


def command_serve(args):
    if "all" in args.unlock:
        args.unlock = BONUS_ITEMS
    build_from_file(args)  # Report mistakes at once.
    Handler.options = args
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
    for title, names in (("Favourite foods:", FOODS), ("Gifts:", GIFTS), ("Bonus items:", BONUS_ITEMS)):
        names = list(names)
        print(title)
        for start in range(0, len(names), 8):
            print("  " + " ".join(names[start:start + 8]))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True, metavar="command")

    command = commands.add_parser("serve", help="send an alien to the game and receive the answers")
    command.add_argument("file", nargs="?", help="JSON file with the alien (default: the example)")
    command.add_argument("--unlock", nargs="+", type=unlock_argument, default=[], metavar="item",
                         help="bonus items to unlock, or all")
    command.add_argument("--host", default="127.0.0.1", help="0.0.0.0 allows other computers (default: %(default)s)")
    command.add_argument("--port", type=int, default=8080, help="(default: %(default)s)")
    command.set_defaults(function=command_serve)

    command = commands.add_parser("example", help="print the example file")
    command.set_defaults(function=command_example)

    command = commands.add_parser("list", help="show the foods and bonus items")
    command.set_defaults(function=command_list)

    args = parser.parse_args()
    try:
        args.function(args)
    except (OSError, ValueError) as error:
        sys.exit(f"Error: {error}")


if __name__ == "__main__":
    main()
