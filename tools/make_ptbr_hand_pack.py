#!/usr/bin/env python3
"""Builds assets/translations/pt-BR-hand, the project's own Brazilian
Portuguese translation, which the launcher offers as
"Português (Brasil) - own translation" (language=13, over Spanish).

  make_ptbr_hand_pack.py <game folder> <dlc folder or -> <filled folder> [<out folder>]

Needs the xxx_unpack tool from the build (out/build/<preset>/xxx_unpack, or
the XXX_UNPACK environment variable).

<game folder> holds the game's BCGame (its own Coalesced_INT.bin and
Coalesced_ESN.bin). <dlc folder> is the DLC's 00000002 folder (the packages,
each with <DLC>/CookedXbox360/*.int), or - for no DLC text. <filled folder> is
the text export with the ptbr columns filled in (out/translation:
game/*.csv, dlc/*.csv, achievements.csv; see its README). <out folder>
defaults to the repository's assets/translations/pt-BR-hand.

What it writes:
  - BCGame/CookedXbox360/Coalesced_ESN.bin: the game's Spanish file with every
    BCGame/Engine localization string set to its ptbr cell, or to the English
    text where the cell is empty (so nothing stays in Spanish).
  - DLC/<folder>/CookedXbox360/<file>.esn for each DLC text file: the DLC's
    English <file>.int with the ptbr cells in (UTF-16 with BOM, CRLF, as the
    game's own .esn), which replaces the DLC's Spanish file when it is mounted.
  - achievements.tsv (id, name, description) from achievements.csv.
  - CREDITS.txt.
  - Pictures in English instead of Spanish (the game runs in Spanish): the
    save-warning and attention videos (the English .bik under the _ESN name),
    and in GameOverMenu_SF / TeachXenon_SF the Spanish export of GAME OVER
    and of the two tutorial pages gets the English one's data, copied into
    its own place (both are in the package, the same size). Those packages
    are written uncompressed (xxx_unpack, the summary marked so), as larger files: the launcher
    fixes the TOC (FixGameToc). The BURST button keeps the Spanish "FURIA". The title logo,
    END and "to be continued" are English in every language.
  - english_frames.txt: the packages whose banners the launcher switches to
    English itself (ENGLISH_FRAMES), from the player's own copies.

It checks each translated cell against the English one: the same <...> and
`~ / % codes, the same number of lines where the notes ask for it, and only
characters the ESN fonts have. Problems are listed; with any, nothing is written.
"""
import collections
import csv
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from make_ptbr_pack import COALESCED, STRAIGHT_QUOTES, SUBTITLE_QUOTES, parse, write  # noqa: E402

TAG = "pt-BR-hand"
TOKEN = re.compile(r"<[^<>\n]{1,40}>|`~|%[sdiuf]|%\w+%")
# Neither font has these; the subtitle font (TitleFont) lacks a few more.
BAD_ALL = set("“”‘’–—…ªº°«»#$@^{|}")
BAD_TITLE = BAD_ALL | set('"%&[\\]=<>¡')
# Letters Portuguese needs beyond ASCII (all in the ESN fonts).
PT_LETTERS = set("áàâãéêíóôõúüçÁÀÂÃÉÊÍÓÔÕÚÜÇ")


def is_title_font(file, section):
    f = file.split("-")[-1].lower()
    return f.startswith("aw_") or f in ("subtitles", "telop") or section == "Telop"


def unesc(v, real_newlines):
    """A CSV cell back to the game's text: \\n is a line break (a real one in
    Coalesced, the two characters in the DLC's ini files), \\t a tab."""
    v = v.replace("\\t", "\t")
    return v.replace("\\n", "\n") if real_newlines else v


def check(row, text, problems):
    en, notes, where = row["english"], row["notes"], row["id"]
    strip = lambda s: TOKEN.sub("", s)
    if sorted(TOKEN.findall(en)) != sorted(TOKEN.findall(text)):
        problems.append(f"{where}: codes differ from the English")
    if "keep the" in notes and en.count("\\n") != text.count("\\n"):
        problems.append(f"{where}: {text.count(chr(92) + 'n') + 1} lines, English has {en.count(chr(92) + 'n') + 1}")
    bad = BAD_TITLE if is_title_font(row["file"], row["section"]) else BAD_ALL
    body = strip(text).replace("\\n", "")
    allowed = set(en) | set(row["spanish"]) | PT_LETTERS
    for c in sorted(set(body)):
        if c in bad or (ord(c) > 126 and c not in allowed):
            problems.append(f"{where}: character {c!r} (U+{ord(c):04X}) is not in the font")


def read_cells(paths, problems):
    """{(file, section, key with #n): ptbr} for the filled cells."""
    cells = {}
    for path in paths:
        for row in csv.DictReader(open(path, encoding="utf-8-sig")):
            text = row["ptbr"]
            if not text:
                continue
            check(row, text, problems)
            cells[(row["file"], row["section"], row["key"])] = text
    return cells


def numbered(rows):
    """(section, key, value) rows -> (section, key as the CSVs name it: #n for the nth duplicate)."""
    seen = collections.Counter()
    for s, k, *_ in rows:
        seen[(s, k)] += 1
        n = seen[(s, k)]
        yield s, (k if n == 1 else f"{k}#{n}")


def loc_file(name):
    """(root, base) for ..\\..\\<root>\\Localization\\<LANG>\\<base>.<ext>, None for others
    (and for the _DefaultFont/_TitleFont copies, which the game doesn't read)."""
    parts = name.replace("/", "\\").split("\\")
    if "Localization" not in parts:
        return None
    i = parts.index("Localization")
    if parts[i + 1].startswith("_"):
        return None
    return parts[i - 1], parts[-1].rsplit(".", 1)[0]


def build_coalesced(cooked, cells, used):
    english = {}
    for name, sections in parse(open(os.path.join(cooked, "Coalesced_INT.bin"), "rb").read()):
        loc = loc_file(name)
        if loc:
            english[(loc[0], loc[1].lower())] = sections
    files = parse(open(os.path.join(cooked, "Coalesced_ESN.bin"), "rb").read())
    for i, (name, sections) in enumerate(files):
        loc = loc_file(name)
        if not loc:
            continue
        root, base = loc
        en_sections = english.get((root, base.lower()))
        if en_sections is None:
            sys.exit(f"Coalesced_INT.bin has no {root} {base}")
        # The CSVs name a file by its English name (Engine files: Engine-<name>).
        label = ("Engine-" if root == "Engine" else "") + base
        title = root == "BCGame" and is_title_font(base, "")
        out = [[section, [[k, v] for k, v in keys]] for section, keys in en_sections]
        # Fill in the cells (keys counted as the CSVs count them).
        seen = collections.Counter()
        for section, keys in out:
            for kv in keys:
                seen[(section, kv[0])] += 1
                n = seen[(section, kv[0])]
                key = kv[0] if n == 1 else f"{kv[0]}#{n}"
                text = cells.get((label, section, key))
                if text is not None:
                    used.add((label, section, key))
                    kv[1] = unesc(text, True)
                if kv[1]:
                    kv[1] = kv[1].translate(
                        SUBTITLE_QUOTES if title or section == "Telop" else STRAIGHT_QUOTES)
        files[i] = [name, out]
    return write(files)


def read_ini(text):
    """[(section, key, value, line index)] of an UE3 .int/.esn file."""
    rows, section = [], None
    for i, line in enumerate(text.split("\r\n")):
        s = line.strip()
        if not s or s.startswith(";"):
            continue
        if s.startswith("[") and s.endswith("]"):
            section = s[1:-1]
            continue
        if section is None or "=" not in line:
            continue
        k, v = line.split("=", 1)
        rows.append((section, k.strip(), v, i))
    return rows


def build_dlc(dlc_root, cells, used, out):
    written = []
    for path in sorted(glob.glob(os.path.join(dlc_root, "*", "*", "CookedXbox360", "*.int"))):
        folder = path.split(os.sep)[-3]
        base = os.path.basename(path)[:-4]
        label = f"DLC-{folder}-{base}"
        data = open(path, "rb").read()
        text = data.decode("utf-16")
        lines = text.split("\r\n")
        rows = read_ini(text)
        changed = 0
        title = is_title_font(base, "")
        for (section, key), (_, k, v, i) in zip(numbered(rows), rows):
            cell = cells.get((label, section, key))
            if cell is not None:
                used.add((label, section, key))
                v = unesc(cell, False)
                changed += 1
            v = v.translate(SUBTITLE_QUOTES if title or section == "Telop" else STRAIGHT_QUOTES)
            lines[i] = lines[i].split("=", 1)[0] + "=" + v
        dest = os.path.join(out, "DLC", folder, "CookedXbox360", base + ".esn")
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        open(dest, "wb").write(b"\xff\xfe" + "\r\n".join(lines).encode("utf-16-le"))
        written.append((dest, changed))
    return written


# English videos under the Spanish names (BCGame/Movies).
MOVIES = {
    "00_AutoSave_Xenon_ESN.bik": "00_AutoSave_Xenon.bik",
    "11_AttentionSentence_ESN.bik": "11_AttentionSentence.bik",
}
# Packages whose Spanish textures become the English ones: package -> names
# under <group>.ESN / <group>.Int.
ENGLISH_TEXTURES = {
    "GameOverMenu_SF": ["GameOverMenu.{}.GameOver_Text"],
    "TeachXenon_SF": ["TeachXenon.{}.Teach_S040", "TeachXenon.{}.Teach_S110"],
}


# Packages whose Flash movie picks its pictures by the game's language (a
# sprite's frames labelled INT, JPN, ..., ESN; gotoAndStop(gameLanguage)):
# listed in english_frames.txt, the launcher builds copies of the player's own
# with the labels INT and ESN swapped (src/game/translation.cpp), so the
# Spanish run shows the English frame: the battle banners (Now!/Ahora...,
# Fight Your Rival!/¡Lucha con tu rival!) and the Lost Episodes'
# MISSION CLEARED!/¡MISIÓN CUMPLIDA! (DLCCOLLABO01/02 Huds_St_SF).
ENGLISH_FRAMES = ["HudsSt_SF.xxx", "Huds_St_SF.xxx"]


def uncompressed_summary(file, body):
    """Marks the unpacked `body` of the compressed package `file` as stored
    uncompressed, as the launcher's own unpacked copies (package_unpack.cpp):
    xxx_unpack keeps the summary as it is, still flagged compressed with its
    chunk table, which the game then reads the file by (and fails, "I/O
    failure"). The table's bytes become the summary's rest, so every offset
    stays the same."""
    be = lambda d, at: struct.unpack_from(">I", d, at)[0]
    if be(file, 0) != 0x9E2A83C1 or be(file, 4) & 0xFFFF != 841:
        sys.exit("not a v841 package")
    p = 12
    folder = struct.unpack_from(">i", file, p)[0]
    p += 4 + (-folder * 2 if folder < 0 else folder)
    flags_at = p
    if not be(file, flags_at) & 0x02000000:
        return  # stored uncompressed already: unpacked as it is
    p += 4 + 6 * 4 + 4 + 3 * 4 + 4 + 16
    p += 4 + be(file, p) * 12 + 4 + 4 + 4
    chunks_at, rest = p, p + 4
    chunks = be(file, chunks_at)
    if not 0 < chunks < 4096 or be(body, chunks_at) != chunks:
        sys.exit("unexpected package summary")
    table = chunks * 16
    body_offset = be(file, rest)  # the first chunk's uncompressed offset
    if body_offset < rest or body_offset + table > len(file) or body_offset > len(body):
        sys.exit("unexpected package summary")
    body[rest:body_offset] = file[rest + table:body_offset + table]
    struct.pack_into(">I", body, flags_at, be(body, flags_at) & ~0x02000000)  # PKG_StoreCompressed
    struct.pack_into(">II", body, chunks_at - 4, 0, 0)  # compression flags, chunk count


def english_textures(unpack, cooked, out):
    """Writes each ENGLISH_TEXTURES package uncompressed with its Spanish
    exports holding a copy of the English ones' data."""
    import asset_extract  # tools/asset_extract.py
    dest_dir = os.path.join(out, "BCGame", "CookedXbox360")
    os.makedirs(dest_dir, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        for package, names in ENGLISH_TEXTURES.items():
            subprocess.run([unpack, tmp, os.path.join(cooked, package + ".xxx")], check=True,
                           stdout=subprocess.DEVNULL)
            path = os.path.join(tmp, package + ".upk")
            pkg = asset_extract.Package(path)
            data = bytearray(pkg.data)
            by_path = {pkg.full_path(e): e for e in pkg.exports}
            for name in names:
                es, en = by_path.get(name.format("ESN")), by_path.get(name.format("Int"))
                if es is None or en is None:
                    sys.exit(f"{package}: no {name.format('ESN')} / {name.format('Int')}")
                if es["size"] != en["size"]:
                    sys.exit(f"{package}: {name} differs in size between ESN and Int")
                # The English data copied into the Spanish export's own place:
                # the export table and the file's order stay as they are (the
                # game's seek-free loader reads the exports in order; two
                # exports sharing one place stop it, "I/O failure"). Its
                # inline bulk data records where it sits in the file (the
                # position right after that field): moved with it.
                at, src, size = es["offset"], en["offset"], en["size"]
                fields = [r for r in range(size - 3)
                          if struct.unpack_from(">I", data, src + r)[0] == src + r + 4]
                mine = [r for r in range(size - 3)
                        if struct.unpack_from(">I", data, at + r)[0] == at + r + 4]
                if not fields or fields != mine:
                    sys.exit(f"{package}: {name}'s bulk data isn't as expected")
                data[at:at + size] = data[src:src + size]
                for r in fields:
                    struct.pack_into(">I", data, at + r, at + r + 4)
            if len(data) != len(pkg.data):
                sys.exit(f"{package}: size changed")
            uncompressed_summary(open(os.path.join(cooked, package + ".xxx"), "rb").read(), data)
            open(os.path.join(dest_dir, package + ".xxx"), "wb").write(bytes(data))

def main():
    args = sys.argv[1:]
    if len(args) not in (3, 4):
        sys.exit(__doc__)
    game, dlc_root, filled = args[:3]
    repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    out = args[3] if len(args) == 4 else os.path.join(repo, "assets", "translations", TAG)
    cooked = os.path.join(game, "BCGame", "CookedXbox360")
    for f in ("Coalesced_INT.bin", "Coalesced_ESN.bin"):
        if not os.path.isfile(os.path.join(cooked, f)):
            sys.exit(f"{game}: no BCGame/CookedXbox360/{f}")

    problems = []
    csvs = sorted(glob.glob(os.path.join(filled, "game", "*.csv")) + glob.glob(os.path.join(filled, "engine", "*.csv")))
    dlc_csvs = sorted(glob.glob(os.path.join(filled, "dlc", "*.csv")))
    if not csvs:
        sys.exit(f"{filled}: no game/*.csv")
    cells = read_cells(csvs + dlc_csvs, problems)

    achievements = []
    ach_path = os.path.join(filled, "achievements.csv")
    for row in csv.DictReader(open(ach_path, encoding="utf-8-sig")):
        name = row["ptbr_name"] or row["english_name"]
        desc = row["ptbr_description"] or row["english_description"]
        for c in sorted(set(name + desc)):
            if c in BAD_ALL or (ord(c) > 126 and c not in PT_LETTERS and c not in row["english_name"] + row["english_description"]):
                problems.append(f"achievement {row['id']}: character {c!r}")
        achievements.append((row["id"], name, desc))
    if problems:
        print("\n".join(problems))
        sys.exit(f"{len(problems)} problems: nothing written")

    unpack = os.environ.get("XXX_UNPACK") or next(
        iter(sorted(glob.glob(os.path.join(repo, "out", "build", "*", "xxx_unpack")))), None)
    if not unpack or not os.path.isfile(unpack):
        sys.exit("no xxx_unpack: build it, or set XXX_UNPACK")

    if os.path.isdir(out):
        shutil.rmtree(out)  # the pack is all generated: start clean
    used = set()
    coalesced = build_coalesced(cooked, cells, used)
    os.makedirs(os.path.dirname(os.path.join(out, COALESCED)), exist_ok=True)
    open(os.path.join(out, COALESCED), "wb").write(coalesced)
    movies = os.path.join(game, "BCGame", "Movies")
    os.makedirs(os.path.join(out, "BCGame", "Movies"), exist_ok=True)
    for name, english in MOVIES.items():
        shutil.copyfile(os.path.join(movies, english), os.path.join(out, "BCGame", "Movies", name))
    english_textures(unpack, cooked, out)
    open(os.path.join(out, "english_frames.txt"), "w", newline="\n").write("".join(n + "\n" for n in ENGLISH_FRAMES))
    dlc = build_dlc(dlc_root, cells, used, out) if dlc_root != "-" else []
    unused = sorted(set(cells) - used)
    if dlc_root == "-":
        unused = [u for u in unused if not u[0].startswith("DLC-")]
    for u in unused:
        print("not in the game's files:", "|".join(u))

    one_line = lambda s: " ".join(s.replace("\\n", " ").replace("\t", " ").split())
    open(os.path.join(out, "achievements.tsv"), "w", encoding="utf-8", newline="\n").write(
        "id\tname\tdescription\n" + "".join(f"{i}\t{one_line(n)}\t{one_line(d)}\n" for i, n, d in achievements))
    open(os.path.join(out, "CREDITS.txt"), "w", encoding="utf-8", newline="\n").write(
        "Asura's Wrath - Tradução PT-BR própria do Asura's Wrath Recompiled\n"
        "\n"
        "Baseada no texto em inglês do jogo (jogo base, Parte IV, Episódios Perdidos 1 e 2\n"
        "e conquistas).\n"
        "Nomes, créditos de pessoas e as imagens com texto ficam como no jogo.\n"
        "\n"
        "Built by tools/make_ptbr_hand_pack.py from out/translation (see its README).\n")
    print(f"{out}: Coalesced_ESN.bin ({len(used) - sum(n for _, n in dlc)} strings translated), "
          f"{len(dlc)} DLC files ({sum(n for _, n in dlc)} strings), English videos {len(MOVIES)} and "
          f"packages {len(ENGLISH_TEXTURES)}, achievements.tsv, CREDITS.txt")
    if unused:
        sys.exit(f"{len(unused)} filled cells not in the game's files")


if __name__ == "__main__":
    main()
