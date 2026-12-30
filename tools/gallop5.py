#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
# SPDX-License-Identifier: GPL-3.0+

"""Serve the i-mode downloads of "Gallop Racer 5" (ギャロップレーサー5, SLPS-25036).

The game downloads packs with up to five horses. A horse is either one of the special horses, which are on the disc but
locked, or a new horse with its own name and abilities. 72 of the special horses can only be unlocked by a download.

  1. Start the server:                 gallop5.py serve
     With your own packs:              gallop5.py example > packs.json, edit the file, gallop5.py serve packs.json
  2. In PCSX2 select "i-mode Adaptor" for controller port 2 and enter the server's address and port
     (default 127.0.0.1:8080). The game needs a memory card with its system data. Choose NETWORK in the main menu.

  Show the special horses:             gallop5.py list

Without a file the server offers all 72 horses. The game lists the first five packs that it doesn't have yet. The file is
read again for each request. The online tournament is not supported, the game shows an error if it is selected.
"""

# The format was worked out from the game's code. The contents of the original pages are not known.

import argparse
import http.server
import json
import re
import sys
import urllib.parse

# The game skips a fixed number of bytes instead of looking for the end of the HTTP header.
HEADER_SIZE = 131
MAX_RESPONSE = 0x2800

STATUS_OK = 0
STATUS_ERROR = 8  # Shown as server maintenance.
END = "FFFF\n"

MAX_HORSES = 5
MAX_PACK = 200
NEW_HORSES = 100

MESSAGE_LINES = 6
MESSAGE_WIDTH = 22
PACK_NAME_WIDTH = 16
HORSE_NAME_WIDTH = 9

KATAKANA = ("アイウエオカキクケコサシスセソタチツテトナニヌネノハヒフヘホマミムメモヤユヨラリルレロワヲンヴ"
            "ガギグゲゴザジズゼゾダヂヅデドバビブベボパピプペポッァィゥェォャュョー")
HIRAGANA = ("あいうえおかきくけこさしすせそたちつてとなにぬねのはひふへほまみむめもやゆよらりるれろわをん"
            "がぎぐげござじずぜぞだぢづでどばびぶべぼぱぴぷぺぽっぁぃぅぇぉゃゅょ")
NAME_CODES = {char: 0x5A + i for i, char in enumerate(KATAKANA)} | {str(i): 0xBD + i for i in range(10)}
TEXT_CODES = (NAME_CODES | {char: 1 + i for i, char in enumerate(HIRAGANA)} |
              {chr(ord("A") + i): 0xC7 + i for i in range(26)} | {chr(ord("a") + i): 0xE1 + i for i in range(26)} |
              {" ": 0x59, ".": 0xB9, "-": 0xBB, "(": 0xB4, ")": 0xB5, "/": 0xB7, ":": 0xB2})

SEXES = {"male": 0, "female": 1, "gelding": 2}
# First type of each running style, from the display of the game.
STYLES = {"front": 0, "stalker": 3, "midfield": 7, "closer": 11, "any": 14}
DISTANCES = tuple(range(600, 3601 + 100, 200))[:16]

# Tables of the game's horse passwords (0x405708, 0x405730 and 0x653F10).
SCRAMBLE = bytes.fromhex("0f0916011e0b251c1f08260006211911271a04130d1812022015241b0e05220c1d17100323070a14")
KEY = bytes.fromhex("737a27115b242f0254310f1c15201e0e69524962760c13655d377445502c325714594a07400a334f")
PASSWORD_CODES = bytes.fromhex(
    "0102030405060708090a0b0c0d0f101112131415161718191a1b1c1e1f20212223252627292a2b2c2d2e2f30313233343536"
    "38393a3b3c3d3e3f4042434445475a5b5c5d5e5f6061626364656668696a6b6c6d6e6f7071727374757778797a7b7c7e7f80"
    "828384858687898a8b8c8d8e8f9092939495969798999a9c9d9e9fa1")
PASSWORD_SIZE = 40

# Number, name and the bytes which the game shows after the download (0-3, 5 and 6 of the 28 bytes of a horse).
SPECIAL_HORSES = """
20:パッシングショット:10297b6d2645 21:アラホウトク:112679694751 22:フレッシュボイス:000a7f6b5a13
23:タカラスチール:11047b663657 24:ブロケード:140e79683689 25:リンドシェーバー:001a7a7247aa
26:ゴールドシチー:06097a707cf3 27:ソヴィエトスター:003386742656 28:メイワキミコ:11067e7a24f4
29:シャダイカグラ:140b7a6a59fd 30:テスコガビー:1903877259c8 31:ダイナアクトレス:100983712748
32:ハッピープログレス:04067e7525ea 33:バンブーメモリー:0408806e3714 34:ロイヤルヒロイン:1136856e2556
35:コジーン:0c3387794799 36:ラストタイクーン:00378874264a 37:タケシバオー:000d8e863de5
38:ニホンピロウイナー:01028b761669 39:マルゼンスキー:000a8a7559d6 40:ニッポーテイオー:0009866e47a9
41:サッカーボーイ:060b82655911 42:グリーンデザート:003288740492 43:ステインレン:003389764783
44:デイジュール:01368c8304d2 45:ミエスク:10398d7b3796 46:ウォーニング:013b8c793779
47:ソニックレディ:103587734769 48:ヤエノムテキ:042281716972 49:キョウエイプロミス:000287717f82
50:ライトカラー:102677666914 51:ウィナーズサークル:0c0a7e6e7c54 52:ハギノカムイオー:0006816e58d1
53:バンブービギン:00287f6b8d54 54:メジロデュレン:000383698f44 55:ドクタースパート:002a7c6b6f30
56:プリティキャスト:100d80709dd0 57:コスモドリーム:102677687a38 58:メリーナイス:0403806c5a51
59:タレンティドガール:10067a6b6a51 60:カツラノハイセイコ:010284768d69 61:モンテプリンス:000088708f76
62:ヒカリデュール:010d817d7d52 63:オサイチジョージ:0107806c58a8 64:ディミニュエンド:103986737ba9
65:ベルメッツ:00348c747ca7 66:マニラ:00398c7a7b74 67:タケホープ:000486729f57 68:ミホシンザン:002286777d68
69:アンバーシャダイ:0007866c8f79 70:スーパークリーク:000387707fab 71:イナリワン:0004847c6d31
72:マックスビューティ:100884725976 73:シリウスシンボリ:000b82746c50 74:キーストン:000f82765ccb
75:タニノムーティエ:040b88706b24 76:ダイナガリバー:000c83728b96 77:カブラヤオー:010a88756ad0
78:メイズイ:040889747ab2 79:ハイセイコー:000a87876978 80:ハギノトップレディ:1106806e59d4
81:インターグロリア:1406846e5a98 82:キタノカチドキ:000987726c92 83:ギャロップダイナ:000a827c5820
84:インディアンスキマ:1c3687776968 85:アレミロード:003a8a757bb3 86:シアトリカル:00328c787b36
87:タマモクロス:0c248b717de6 88:ホウヨウボーイ:040c89728f88 89:トウメイ:100684716d85
90:グリーングラス:010987738d68 91:テンポイント:04098c727da6 92:トウショウボーイ:00088c706aaa
93:カツラギエース:01098e747ad1 94:スピードシンボリ:010a8e738dea 95:メジロラモーヌ:180685725973
96:スターロッチ:100988726a99 97:トリプティク:10398b766b24 98:トニービン:00328d796a36
99:レインボークエスト:003b8e7c7d76 100:ムトト:003590776c12 101:シンザン:000991787d78
102:シンボリルドルフ:0008907c7d77 103:クリフジ:14098a727cf8 104:ミスターシービー:012b8b747c08
105:セントライト:010b8f7e8fa5 106:ダリア:14338d7c6a35 107:アレフランス:103a8c787b97
108:リボー:003b95837aa0 109:アレッジド:003a93817bb3 110:ミルリーフ:003996846b83
111:ニジンスキー:003994845a65 112:ダンシングブレーヴ:003895835a28 113:フェートノーザン:08416c7e6a48
114:ナリタハヤブサ:00066c7c5946 115:トウケイホープ:004a677a5767 116:テツノヒリュウ:0048647625c4
117:トドロキヒリュウ:014965763789 118:チャンピオンスター:044c6b805998 119:サンオーイ:00457e82598a
120:ブライアンズタイム:013678876b4c 121:シーキングザゴール:00367b8658c6 122:フォーティナイナー:0436788848d2
123:カウンテスアップ:0149647f5889 124:テツノカチドキ:0046687a6a9c 125:ロッキータイガー:004c82856b55
126:ダイコウガルダン:004a64794af8 127:スズユウ:004b647b37b8 128:リズンスター:0139758b6a93
129:ファーディナンド:0436798c6a69 130:ウィニングカラーズ:1c3576886ac8 131:アリシーバ:003c818d6aa9
132:ノーザンダンサー:0039848e5969 133:スペクタキュラビド:0c327d8f5986 134:サンデーサイレンス:083484906a70
135:イージーゴア:043a808f5b0b 136:ドクターフェイガー:003a828f37d3 137:シアトルスルー:013980915997
138:セクレタリアト:043b849259f2 139:アファームド:0435809059c5 140:ネイティヴダンサー:0c3984905986
141:ダマスカス:003c7b9269a9 142:バックパサー:00378091485b 143:イットー:110a7566479a
144:ミスオンワード:100678645966 145:ワカクモ:1009766a3749 146:ナスノカオリ:100c766937c6
147:シャダイソフィア:140d766836a8 148:エルプス:1406756437d5 149:トキツカゼ:10097d756b48
150:ダイナナホウシュウ:000586716d8a 151:コダマ:040c887369bc 152:マーチス:040d81785998
153:ヒカルイマイ:0108876e6909 154:ハードバージ:04067b6d594c 155:カツトップエース:05067f7269ac
156:ダイナコスモス:00047d645898 157:メイヂヒカリ:000687715d49 158:ハクチカラ:040d86758da6
159:クリペロ:040f82746d99 160:カブトシロー:010584726df0 161:メジロアサマ:0c0a82785d98
162:エリモジョージ:0009836f6dd3 163:テンメイ:00067f739d1c 164:メジロティターン:0c0a7e706dfc
165:クシロキング:010a7e726dac 166:アグネスレディー:100677685987 167:ダイナカール:1005776f5975
168:オートキツ:050c7d647c8b 169:クライムカイザー:01097c725a38 170:ラッキールーラ:01037c726aa7
171:オペックホース:04067b6f6a6c 172:バンブーアトラス:000c7d716956 173:スズカコバン:01277c696a6a
174:スズパレード:00057d71597b 175:アカネテンリュウ:010c7d696c0c 176:ミナガワマンナ:000c7b737c6c
177:ホリスキー:01297a747d49 178:メアジードーツ:103a7f696a3a 179:ハーフアイスト:01397e6a5939
180:スタネーラ:14387e6b594a 181:ジュピターアイラン:0037816a6a69 182:ルグロリュー:00367f695997
183:ウメノチカラ:0109766d5998 184:アローエクスプレス:000b7366279b 185:カネミノブ:00067c696a56
186:リードホーユー:010b7c725aa5 187:アサヒエンペラー:010672687d63 188:イーグルシャトー:144d697657f4
189:サンエイソロン:000a786f5965 190:ステートジャガー:004a74785aab 191:ビンゴカンタ:000c74723c63
192:ダイシンボルガード:040d7d675d64 193:アイフル:000d7e6f7d46 194:カブトヤマ:000c7e785da8
195:シービークロス:0c09746a6a0c 196:プレストウコウ:0c0d7f6f7dfc 197:ビゼンニシキ:040874665989
198:アスワン:00067664575c 199:ダイナフェアリー:100976645847 200:ハクホウクン:0745646b4645
201:ワカオライデン:040572766a75 202:メジロイーグル:000a75675bca 203:ウインザーノット:0009776758b9
204:セントサイモン:003a987e9fd1 205:ゲイルスポート:000d737124d5 206:アラジ:04388688364a
207:ハイペリオン:04368e7f5cc6 208:エルグランセニョー:00348f76492a 209:スルーオゴールド:003671886a6c
210:ラフィアン:1139748939cb 211:ボールドルーラー:003871853897 212:ネアルコ:013a8e7e4c8a
213:アリダー:04378190592d 214:ノーザンテースト:043b8071356c 220:アバーナント:0c398d7904c5
221:ブリガデアジェラド:003693784955 222:マンノウォー:0439829369cb 223:シーバード:043c977e7b79
224:トキノミノル:0008927c6dcb
"""
SPECIAL_HORSES = {name: (int(number), bytes.fromhex(data)) for number, name, data in
                  (entry.split(":") for entry in SPECIAL_HORSES.split())}

# The abilities of a new horse if it has no password. Only the fields that the example names are understood.
NEW_HORSE_DATA = bytes.fromhex("00 06 70 6c 70 59 69 97 0a 62 ff 06 40 10 00 01 00 00 22 41 22 22 00 00 00 00 00 00")

EXAMPLE = {
    "message": ["ようこそ", "ギャロップレーサー5へ"],
    "packs": [
        {
            "id": 1,
            "name": "ゆめのめいば 1",
            "message": ["でんせつの うまたちです"],
            "horses": [{"special": name} for name in
                       ("セントサイモン", "ネアルコ", "ハイペリオン", "ノーザンテースト", "セクレタリアト")],
        },
        {
            "id": 2,
            "name": "あたらしいうま",
            "message": ["オリジナルの うまです"],
            "horses": [
                {
                    "slot": 0,
                    "name": "ピーシーエスツー",
                    "sex": "male",
                    "turf_weight": 62,
                    "dirt_weight": 58.5,
                    "min_distance": 1600,
                    "max_distance": 2400,
                    "style": "closer",
                },
                {
                    "slot": 1,
                    "name": "アイモードクイーン",
                    "sex": "female",
                    "turf_weight": 56,
                    "dirt_weight": 60,
                    "min_distance": 1000,
                    "max_distance": 1800,
                    "style": "front",
                },
            ],
        },
    ],
}


def encode_text(text, codes, limit, where):
    if not isinstance(text, str) or not text:
        raise ValueError(f"{where}: a text is needed")
    if len(text) > limit:
        raise ValueError(f"{where}: the text is too long, the limit is {limit} characters")
    for char in text:
        if char not in codes:
            raise ValueError(f"{where}: {char!r} can't be used here, only kana, digits and in texts also Latin letters")
    return bytes(codes[char] for char in text)


def encode_line(text, limit, where):
    """Two bytes per character, the first one selects the font. A zero ends the line."""
    return b"".join(bytes((0xAA, code)) for code in encode_text(text, TEXT_CODES, limit, where) + b"\0")


def encode_message(lines, where):
    if not isinstance(lines, list) or len(lines) > MESSAGE_LINES:
        raise ValueError(f"{where}: a list with at most {MESSAGE_LINES} lines is needed")
    return b"".join(encode_line(line or " ", MESSAGE_WIDTH, where) for line in lines)


class BitStream:
    """Seven bits per byte, least significant bit first."""

    def __init__(self, data=()):
        self.value = sum(byte << (7 * i) for i, byte in enumerate(data))
        self.position = 0

    def push(self, value, bits):
        self.value |= (value & ((1 << bits) - 1)) << self.position
        self.position += bits

    def pop(self, bits):
        value = self.value >> self.position & ((1 << bits) - 1)
        self.position += bits
        return value

    def get_bytes(self, count):
        return bytearray(self.value >> (7 * i) & 0x7F for i in range(count))


def crypt(data):
    for i in range(1, len(data)):
        data[i] ^= KEY[(data[0] + i) % len(data)]


# (byte, size, lowest bit, number of bits), size and lowest bit select the field in the 28 bytes of a horse.
COMMON_FIELDS = (
    (0, 1, 4, 2), (0, 1, 0, 4), (1, 1, 0, 4), (9, 1, 4, 4), (9, 1, 0, 3), (2, 1, 0, 7), (3, 1, 0, 7), (4, 1, 4, 4),
    (5, 1, 0, 8), (6, 1, 0, 8), (7, 1, 0, 8), (14, 2, 0, 13), (16, 1, 0, 8), (18, 2, 0, 16), (20, 2, 0, 16),
    (22, 2, 0, 15), (24, 4, 0, 32))
EXTRA_FIELDS = ((1, 1, 4, 4), (8, 1, 0, 5), (10, 1, 0, 8), (11, 1, 0, 8), (12, 1, 4, 4), (13, 1, 4, 2))
WEIGHT_FIELDS = (2, 3)
WEIGHT_BASE = 0x5A


def encode_password(name, data):
    """The password format of the game, for horses with all abilities. name: font codes, data: 28 bytes"""
    name = name.ljust(HORSE_NAME_WIDTH, b"\xFF")
    checksum = sum(data) + sum(name)
    stream = BitStream()
    stream.push(0, 7)  # Replaced below.
    for code in name:
        stream.push(127 if code == 0xFF else code - 0x5A, 7)

    def push_fields(fields):
        for offset, size, shift, bits in fields:
            value = int.from_bytes(data[offset:offset + size], "little")
            stream.push((value - WEIGHT_BASE if offset in WEIGHT_FIELDS else value) >> shift, bits)

    push_fields(COMMON_FIELDS)
    stream.push(checksum, 4)
    push_fields(EXTRA_FIELDS)
    stream.push(checksum, 16)

    result = stream.get_bytes(PASSWORD_SIZE)
    result[0] = sum(byte * i for i, byte in enumerate(result)) % 127
    crypt(result)
    for i in range(1, PASSWORD_SIZE):
        result[i] = (result[i] + result[0]) & 0x7F
    return "".join(PASSWORD_CHARS[result[i]] for i in SCRAMBLE)


def decode_password(password, where):
    """Returns name and data. Accepts the passwords which the game shows for the player's own horses too."""
    password = re.sub(r"\s", "", password) if isinstance(password, str) else ""
    if len(password) != PASSWORD_SIZE or not set(password) <= set(PASSWORD_CHARS):
        raise ValueError(f"{where}: a password has {PASSWORD_SIZE} kana")
    for own_horse in (False, True):
        raw = bytearray(PASSWORD_SIZE)
        for position, char in zip(SCRAMBLE, password):
            raw[position] = PASSWORD_CHARS.index(char)
        for i in range(1, PASSWORD_SIZE):
            raw[i] = (raw[i] - raw[0]) & 0x7F
        crypt(raw)
        stream = BitStream(raw)
        stream.pop(7)
        name = bytes(0xFF if code == 127 else code + 0x5A for code in (stream.pop(7) for _ in range(9)))
        data = bytearray(28)

        def pop_fields(fields):
            for offset, size, shift, bits in fields:
                value = stream.pop(bits) << shift
                if offset in WEIGHT_FIELDS:
                    value += WEIGHT_BASE
                value |= int.from_bytes(data[offset:offset + size], "little")
                data[offset:offset + size] = value.to_bytes(size, "little")

        pop_fields(COMMON_FIELDS)
        if own_horse:
            extra = stream.pop(8)
            stream.pop(7)
            extra += sum(stream.pop(4) for _ in range(5))
        else:
            stream.pop(4)
            pop_fields(EXTRA_FIELDS)
            extra = 0
        if stream.pop(16) == (sum(data) + sum(name) + extra) & 0xFFFF:
            if own_horse:
                # What the game itself fills in, but as a normal horse instead of one that belongs to the player.
                data[1] |= 0x50
                data[11] = 5
            return name.split(b"\xFF")[0], data
    raise ValueError(f"{where}: the password is wrong")


def get_password_chars():
    chars = {code: char for char, code in NAME_CODES.items()} | {1 + i: char for i, char in enumerate(HIRAGANA)}
    return "".join(chars[code] for code in PASSWORD_CODES)


PASSWORD_CHARS = get_password_chars()


def get_choice(value, choices, where):
    if not isinstance(value, str) or value not in choices:
        raise ValueError(f"{where}: {value!r} is unknown, possible are: {', '.join(choices)}")
    return choices[value]


def get_number(value, first, last, where):
    if isinstance(value, bool) or not isinstance(value, int) or not first <= value <= last:
        raise ValueError(f"{where}: a number from {first} to {last} is needed")
    return value


def get_weight(value, where):
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not 50 <= value <= 76 or value * 2 % 1:
        raise ValueError(f"{where}: a weight from 50 to 76 in steps of 0.5 is needed")
    return int(value * 2)


def get_distance(value, where):
    if value not in DISTANCES:
        raise ValueError(f"{where}: a distance from {DISTANCES[0]} to {DISTANCES[-1]} in steps of 200 is needed")
    return DISTANCES.index(value)


def build_special_horse(name):
    number, shown = get_choice(name, SPECIAL_HORSES, "special")
    # The game takes everything else from the disc. The rest is only needed for the list after the download.
    data = bytearray(NEW_HORSE_DATA)
    data[0:4], data[5:7] = shown[:4], shown[4:]
    data[10] = number
    return name, data


def build_new_horse(horse):
    name = horse.get("name")
    if "password" in horse:
        codes, data = decode_password(horse["password"], "password")
        if name is None:
            name = "".join(char for code in codes for char, value in NAME_CODES.items() if value == code)
    else:
        if name is None:
            raise ValueError("horses: special, password or name is needed")
        data = bytearray(NEW_HORSE_DATA)
    data[10] = 0xFF  # Not locked.
    where = f"horse {name}, "
    if "sex" in horse:
        data[0] = data[0] & 0x0F | get_choice(horse["sex"], SEXES, where + "sex") << 4
    if "turf_weight" in horse:
        data[2] = get_weight(horse["turf_weight"], where + "turf_weight")
    if "dirt_weight" in horse:
        data[3] = get_weight(horse["dirt_weight"], where + "dirt_weight")
    if "min_distance" in horse:
        data[5] = data[5] & 0x0F | get_distance(horse["min_distance"], where + "min_distance") << 4
    if "max_distance" in horse:
        data[5] = data[5] & 0xF0 | get_distance(horse["max_distance"], where + "max_distance")
    if data[5] >> 4 > data[5] & 0x0F:
        raise ValueError(where + "min_distance: larger than max_distance")
    if "style" in horse:
        data[6] = data[6] & 0x0F | get_choice(horse["style"], STYLES, where + "style") << 4
    return name, data


def get_packs(document):
    packs = document["packs"]
    if not isinstance(packs, list):
        raise ValueError("packs: a list is needed")
    result = {}
    slots = set()
    for pack in packs:
        number = get_number(pack["id"], 1, MAX_PACK, "pack, id")
        if number in result:
            raise ValueError(f"pack, id: {number} is used twice")
        if not isinstance(pack["horses"], list) or not 1 <= len(pack["horses"]) <= MAX_HORSES:
            raise ValueError(f"pack {number}, horses: a list with 1 to {MAX_HORSES} horses is needed")
        for horse in pack["horses"]:
            if "special" not in horse:
                slot = get_number(horse["slot"], 0, NEW_HORSES - 1, "horse, slot")
                if slot in slots:
                    raise ValueError(f"horse, slot: {slot} is used twice, the horses would replace each other")
                slots.add(slot)
        result[number] = pack
    return result


def format_line(data, size=1):
    return ",".join(data[i:i + size].hex().upper() for i in range(0, len(data), size)) + "\n"


def build_error(name, lines):
    # The end mark is needed in any case, the game searches it without a limit.
    return build_response(STATUS_ERROR, format_line(encode_message(lines, "error"), 2 if name == "dl2.cgi" else 1) + END)


def build_pack_list(document):
    lines = [encode_message(document.get("message", []), "message")]
    for number, pack in get_packs(document).items():
        lines.append(bytes((0, number)) + encode_line(pack["name"], PACK_NAME_WIDTH, f"pack {number}, name"))
    return "".join(format_line(line) for line in lines) + END


def build_pack(document, number):
    pack = get_packs(document)[number]
    message = encode_message(pack.get("message", []), f"pack {number}, message")
    result = format_line(message, 2)
    for horse in pack["horses"]:
        special = "special" in horse
        name, data = build_special_horse(horse["special"]) if special else build_new_horse(horse)
        password = encode_password(encode_text(name, NAME_CODES, HORSE_NAME_WIDTH, "horse, name"), data)
        result += f"{int(special):02X}{0 if special else horse['slot']:02X}{password}\n"
    return result + END


def build_response(status, data):
    result = f"{status:08X}\n".encode() + data.encode("euc_jp")
    if HEADER_SIZE + len(result) > MAX_RESPONSE:
        raise ValueError("too much data, use fewer packs or shorter messages")
    return result


def build_default():
    names = [name for name, (number, _) in SPECIAL_HORSES.items() if 143 <= number <= 214]
    groups = [names[i:i + MAX_HORSES] for i in range(0, len(names), MAX_HORSES)]
    return {"packs": [{"id": i, "name": f"ダウンロード {i}", "horses": [{"special": name} for name in group]}
                      for i, group in enumerate(groups, 1)]}


def load_file(path):
    if path is None:
        return build_default()
    with open(path, encoding="utf-8-sig") as file:
        return json.load(file)


def check_document(path):
    """Loads the file and builds everything once, to report all mistakes."""
    try:
        document = load_file(path)
        build_response(STATUS_OK, build_pack_list(document))
        for number in get_packs(document):
            build_response(STATUS_OK, build_pack(document, number))
        return document
    except KeyError as error:
        raise ValueError(f"{error} is missing") from None
    except (TypeError, AttributeError):
        raise ValueError("the file doesn't have the structure of the example") from None


def build_content_type(body_size):
    # PCSX2 builds the header which the game sees (BuildResponse in IModeHttp.cpp) and only the type is under our control.
    header = f"HTTP/1.0 200 OK\r\nContent-Type: \r\nContent-Length: {body_size}\r\n\r\n"
    content_type = "text/plain; padding="
    return content_type.ljust(HEADER_SIZE - len(header), "x")


class Handler(http.server.BaseHTTPRequestHandler):
    path_to_file = None

    def do_GET(self):
        # Always send a page in the game's format. It doesn't check anything and crashes with other pages.
        data = self.build_page()
        self.send_response(200)
        self.send_header("Content-Type", build_content_type(len(data)))
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def build_page(self):
        url = urllib.parse.urlsplit(self.path)
        name = url.path.rpartition("/")[2]
        query = dict(urllib.parse.parse_qsl(url.query))
        try:
            if name == "dl1.cgi" and "id" not in query:
                return build_response(STATUS_OK, build_pack_list(check_document(self.path_to_file)))
            if name == "dl2.cgi":
                number = int(query.get("packid", ""), 16)
                document = check_document(self.path_to_file)
                if number not in get_packs(document):
                    raise ValueError(f"there is no pack {number}")
                return build_response(STATUS_OK, build_pack(document, number))
        except (OSError, ValueError) as error:
            self.log_error("%s", error)
            return build_error(name, ["サーバーで エラーが", "おきました"])
        self.log_error("%s is not supported", name)
        return build_error(name, ["このサーバーでは", "ダウンロードだけ つかえます"])


def command_serve(args):
    check_document(args.file)  # Report mistakes at once.
    Handler.path_to_file = args.file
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
    for name, (number, _) in SPECIAL_HORSES.items():
        print(f"{number:3} {name}{'  (download only)' if 143 <= number <= 214 else ''}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True, metavar="command")

    command = commands.add_parser("serve", help="send horses to the game")
    command.add_argument("file", nargs="?", help="JSON file with the packs (default: all horses that need a download)")
    command.add_argument("--host", default="127.0.0.1", help="0.0.0.0 allows other computers (default: %(default)s)")
    command.add_argument("--port", type=int, default=8080, help="(default: %(default)s)")
    command.set_defaults(function=command_serve)

    command = commands.add_parser("example", help="print the example file")
    command.set_defaults(function=command_example)

    command = commands.add_parser("list", help="show the special horses")
    command.set_defaults(function=command_list)

    args = parser.parse_args()
    try:
        args.function(args)
    except (OSError, ValueError) as error:
        sys.exit(f"Error: {error}")


if __name__ == "__main__":
    main()
