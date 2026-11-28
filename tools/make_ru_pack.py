#!/usr/bin/env python3
"""Builds assets/translations/ru, the Russian translation the launcher offers
as "Русский".

The translation is void2012's Russian fan translation of the PS3 release
(found on Russian forums, e.g. rutracker). It is in the PS3 game's English
(INT) files, so the game runs in English (user_language 1) and these files
take the place of the game's own (src/game/translation.cpp).

  make_ru_pack.py <PS3 COOKEDPS3 folder> [<Xbox game folder> [<out folder>]]

<PS3 COOKEDPS3 folder> is the translated PS3 game's USRDIR/BCGAME/COOKEDPS3.
<Xbox game folder> (default: the repository's extracted/) holds BCGame. <out
folder> defaults to the repository's assets/translations/ru.

The patch draws Russian with the game's own fonts: it redrew the Latin-1
letters of UI_Fonts.MediumFont/TitleFont as Cyrillic ones (CYRILLIC below)
and wrote the text with those code points. It changed three files:
  - Coalesced_INT.bin: the text. The pack keeps the Xbox file (its .ini
    settings are the Xbox 360's) with the Russian localization (.int) in it.
  - Startup_LOC_INT.xxx: the redrawn fonts. Converted to the Xbox 360's
    texture layout (tiled, 16-bit swapped DXT) here.
  - Startup.xxx: the Scaleform font library renamed so the menus use the UE3
    fonts above. The pack does the same with GFxUI.int's [FontLib] instead.
The menus' pictures are the same as the English ones.

What it adds: "True Episode 18" (left in English) in Russian, and
achievements.tsv in real Unicode Cyrillic for the launcher and the toast.
The Episode 19-22 DLC's subtitles are not in these files (the patch left them
in English): they come with the DLC.
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import asset_extract as ax  # noqa: E402  (the UE3 package reader)
import make_ptbr_pack as ptbr  # noqa: E402  (Coalesced parse/write)

COALESCED = "BCGame/CookedXbox360/Coalesced_INT.bin"
FONTS = "BCGame/CookedXbox360/Startup_LOC_INT.xxx"

# The patch's letters: each Cyrillic letter -> the code point whose glyph it
# drew it in (read off the fonts' atlases). Ё is written as Е, Щ as Ш.
CYRILLIC = {
    "А": "A", "Б": "È", "В": "B", "Г": "É", "Д": "Ä", "Е": "E", "Ё": "E", "Ж": "Æ",
    "З": "3", "И": "Ü", "Й": "Û", "К": "K", "Л": "À", "М": "M", "Н": "H", "О": "O",
    "П": "Á", "Р": "P", "С": "C", "Т": "T", "У": "Ý", "Ф": "Ô", "Х": "X", "Ц": "Ù",
    "Ч": "Ú", "Ш": "Ã", "Щ": "Ã", "Ъ": "õ", "Ы": "Å", "Ь": "Ê", "Э": "Ë", "Ю": "Ó",
    "Я": "Â",
    "а": "à", "б": "á", "в": "â", "г": "ã", "д": "ä", "е": "e", "ё": "e", "ж": "æ",
    "з": "ð", "и": "è", "й": "é", "к": "ê", "л": "ë", "м": "Ð", "н": "ò", "о": "o",
    "п": "ó", "р": "p", "с": "c", "т": "ô", "у": "y", "ф": "Ç", "х": "x", "ц": "ù",
    "ч": "ú", "ш": "Õ", "щ": "Õ", "ъ": "õ", "ы": "Ñ", "ь": "å", "э": "ç", "ю": "Ö",
    "я": "ö",
}
# Back to Unicode: only the code points that stand for nothing else (plain
# ASCII lookalikes stay, which is what they read as anyway).
UNICODE = {v: k for k, v in CYRILLIC.items() if not v.isascii() and k not in "ЁёЩщ"}


def encode(text):
    return "".join(CYRILLIC.get(c, c) for c in text)


_LOOKALIKE = {"A": "А", "B": "В", "C": "С", "E": "Е", "H": "Н", "K": "К", "M": "М", "O": "О",
              "P": "Р", "T": "Т", "X": "Х", "a": "а", "c": "с", "e": "е", "o": "о", "p": "р",
              "x": "х", "y": "у"}


def decode(text):
    """The patch's text -> Unicode. Latin letters that look like Cyrillic ones
    are Cyrillic in a Russian line, unless their word has other Latin letters
    (<Assault>, names in Latin)."""
    if not any(c in UNICODE for c in text):
        return text
    out = []
    for word in _split(text):
        letters = [c for c in word if c.isascii() and c.isalpha()]
        russian = all(c in _LOOKALIKE for c in letters)
        chars = []
        for i, c in enumerate(word):
            if c == "3" and i + 1 < len(word) and word[i + 1].isalpha():
                chars.append("З")
            elif c.isascii():
                chars.append(_LOOKALIKE.get(c, c) if russian else c)
            else:
                chars.append(UNICODE.get(c, c))
        out.append("".join(chars))
    return "".join(out)


def _split(text):
    """Words and the whitespace between them, in order."""
    parts, cur = [], ""
    for c in text:
        if (c.isspace()) != (cur[-1:].isspace() if cur else c.isspace()):
            parts.append(cur)
            cur = ""
        cur += c
    if cur:
        parts.append(cur)
    return parts


# Lines the patch left in English: (file, section, key) -> Russian.
FIXES = {
    ("common.int", "Number", "N18_B"): "Эпизод истины 18",  # as the patch's S205Open calls it
}


# --- Coalesced -------------------------------------------------------------

def build_coalesced(ps3_path, xbox_path):
    ru = ptbr.parse(open(ps3_path, "rb").read())
    xbox = ptbr.parse(open(xbox_path, "rb").read())
    russian = {}
    for name, sections in ru:
        if "\\localization\\" in name.lower():
            russian.setdefault(name.lower(), []).append(sections)
    used = {}
    pending = dict(FIXES)
    for entry in xbox:
        name = entry[0]
        key = name.lower()
        if key not in russian:
            continue
        n = used.get(key, 0)
        used[key] = n + 1
        entry[1] = russian[key][min(n, len(russian[key]) - 1)]
        base = key.rsplit("\\", 1)[-1]
        for section, keys in entry[1]:
            for kv in keys:
                fix = pending.pop((base, section, kv[0]), None)
                if fix is not None:
                    kv[1] = encode(fix)
                # The patch's way to keep the menus off the Scaleform font
                # library (which has no Cyrillic): the UE3 fonts instead.
                if base == "gfxui.int" and kv[1] == "Fonts.gfxfontlib":
                    kv[1] = "Fonts.xxxxxxxxxx"
    if pending:
        sys.exit(f"not in the Russian Coalesced: {sorted(pending)}")
    if not used:
        sys.exit(f"{ps3_path}: no localization files")
    return xbox


def achievements(files):
    prizes = {}
    for name, sections in files:
        if name.lower().endswith("\\collection.int") and "\\localization\\" in name.lower():
            for section, keys in sections:
                if section == "PrizeMenu":
                    prizes.update({k: v for k, v in keys})

    def one_line(s):
        return " ".join(decode(s).replace("\t", " ").split())

    rows = ["id\tname\tdescription"]
    for n in range(1, 46):  # Xbox achievement N is trophy N - 1
        key = f"{n - 1:02d}"
        rows.append(f"{n}\t{one_line(prizes['Prize' + key])}\t{one_line(prizes['PrizeExplan' + key])}")
    return "\n".join(rows) + "\n"


# --- Fonts: PS3 package -> Xbox 360 ------------------------------------------

def tile(linear, width_blocks, height_blocks, bpb):
    """Inverse of asset_extract.untile: linear blocks -> Xbox 360 tiled."""
    log_bpb = bpb.bit_length() - 1
    pitch = (width_blocks + 31) & ~31
    rows = (height_blocks + 31) & ~31
    out = bytearray(pitch * rows * bpb)
    for y in range(height_blocks):
        for x in range(width_blocks):
            dst = ax.tiled_offset(x, y, pitch, log_bpb)
            src = (y * width_blocks + x) * bpb
            out[dst:dst + bpb] = linear[src:src + bpb]
    return bytes(out)


def export_table(pkg):
    """File position of each export's (SerialSize, SerialOffset) pair."""
    data = pkg.data
    r = ax.Reader(data, 12)
    r.fstring()
    r.u32()
    r.i32(); r.i32()
    export_count, export_offset = r.i32(), r.i32()
    r.p = export_offset
    positions = []
    for _ in range(export_count):
        r.p += 4 * 3 + 8 + 4 + 8
        positions.append(r.p)
        r.p += 4 + 4 + 4
        net = r.i32()
        r.p += 4 * net + 16 + 4
    return positions


def texture_layout(pkg, blob):
    """(properties, end of properties, [(bulk header position, data size)])."""
    props, end = ax.read_properties(pkg, blob, 4)
    bulks = []
    p = end

    def bulk(p):
        flags, _, size, _ = struct.unpack_from(">IiiI", blob, p)
        inline = size > 0 and not flags & 0x21
        bulks.append((p, size if inline else 0))
        return p + 16 + (size if inline else 0)

    p = bulk(p)
    (mips,) = struct.unpack_from(">i", blob, p)
    p += 4
    for _ in range(mips):
        p = bulk(p) + 8
    return props, end, bulks, mips


def set_int_property(pkg, blob, name, value):
    """Overwrites an IntProperty's value in place (False if it isn't there)."""
    r = ax.Reader(blob, 4)
    while True:
        pname = pkg.name(r.i32(), r.i32())
        if pname == "None":
            return False
        ptype = pkg.name(r.i32(), r.i32())
        size, _ = r.i32(), r.i32()
        if ptype == "BoolProperty":
            r.p += 1
            continue
        if ptype in ("StructProperty", "ByteProperty"):
            r.p += 8
        if pname == name and ptype == "IntProperty":
            struct.pack_into(">i", blob, r.p, value)
            return True
        r.p += size


def convert_texture(pkg, blob, xbox_tail):
    """A PS3 Texture2D export (linear little-endian DXT) as the Xbox's: tiled,
    16-bit swapped, padded to whole 32x32-block tiles (the bulk data grows)."""
    blob = bytearray(blob)
    props, end, bulks, mips = texture_layout(pkg, bytes(blob))
    fmt = props.get("Format")
    if fmt not in ("PF_DXT1", "PF_DXT3", "PF_DXT5") or mips != 1:
        raise ValueError(f"format {fmt}, {mips} mips")
    bpb = ax.TEXTURE_FORMATS[fmt][0]
    pos, size = bulks[1]
    w, h = struct.unpack_from(">ii", blob, pos + 16 + size)
    wb, hb = (w + 3) // 4, (h + 3) // 4
    if size != wb * hb * bpb:
        raise ValueError(f"{w}x{h}: {size} bytes")
    tiled = tile(ax.swap16(bytes(blob[pos + 16:pos + 16 + size])), wb, hb, bpb)
    struct.pack_into(">ii", blob, pos + 4, len(tiled), len(tiled))
    blob[pos + 16:pos + 16 + size] = tiled
    if not set_int_property(pkg, blob, "MipTailBaseIdx", xbox_tail):
        raise ValueError("no MipTailBaseIdx")
    return bytes(blob)


def mip_tail_index(w, h):
    # As the Xbox 360 packages have them: the level where the smaller side
    # reaches 16 texels (256x256 -> 4, 256x128 -> 3, 256x32 -> 1).
    return max(min(w, h).bit_length() - 1 - 4, 0)


def build_fonts(ps3_package):
    ps3 = ax.Package(ps3_package)
    blobs = []
    for e in ps3.exports:
        blob = ps3.blob(e)
        old = e["offset"]
        if ps3.class_name(e) == "Texture2D":
            path = ps3.full_path(e)
            props, _, bulks, _ = texture_layout(ps3, blob)
            try:
                blob = convert_texture(ps3, blob, mip_tail_index(props["SizeX"], props["SizeY"]))
            except ValueError as why:
                sys.exit(f"{path}: cannot convert ({why})")
        blobs.append((e, blob, old))

    data = bytearray(ps3.data[:min(e["offset"] for e in ps3.exports)])
    positions = export_table(ps3)
    for (e, blob, old), table in sorted(zip(blobs, positions), key=lambda t: t[0][0]["offset"]):
        new = len(data)
        blob = bytearray(blob)
        if ps3.class_name(e) == "Texture2D":
            _, _, bulks, _ = texture_layout(ps3, bytes(blob))
            for pos, _ in bulks:  # inline bulk data records its file offset
                (at,) = struct.unpack_from(">i", blob, pos + 12)
                if at == old + pos + 16:
                    struct.pack_into(">i", blob, pos + 12, new + pos + 16)
        struct.pack_into(">ii", data, table, len(blob), new)
        data += blob
    return bytes(data)


def main():
    args = sys.argv[1:]
    if not 1 <= len(args) <= 3:
        sys.exit(__doc__)
    repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ps3 = args[0]
    game = args[1] if len(args) > 1 else os.path.join(repo, "extracted")
    out = args[2] if len(args) > 2 else os.path.join(repo, "assets", "translations", "ru")
    ps3_coalesced = os.path.join(ps3, "COALESCED_INT.BIN")
    ps3_fonts = os.path.join(ps3, "STARTUP_LOC_INT.XXX")
    for f in (ps3_coalesced, ps3_fonts, os.path.join(game, COALESCED)):
        if not os.path.isfile(f):
            sys.exit(f"missing {f}")

    files = build_coalesced(ps3_coalesced, os.path.join(game, COALESCED))
    os.makedirs(os.path.dirname(os.path.join(out, COALESCED)), exist_ok=True)
    open(os.path.join(out, COALESCED), "wb").write(ptbr.write(files))

    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        ps3_body = os.path.join(tmp, "ps3.upk")
        with open(ps3_fonts, "rb") as f:
            raw = f.read()
        if struct.unpack_from(">I", raw, 4)[0] & 0xFFFF != 841:
            sys.exit(f"{ps3_fonts}: compressed; expected the patch's plain package")
        open(ps3_body, "wb").write(raw)
        package = build_fonts(ps3_body)
    open(os.path.join(out, FONTS), "wb").write(package)

    open(os.path.join(out, "achievements.tsv"), "w", encoding="utf-8", newline="\n").write(
        achievements(files))
    open(os.path.join(out, "CREDITS.txt"), "w", encoding="utf-8", newline="\n").write(
        "Asura's Wrath - русский перевод (PS3)\n"
        "Перевод: void2012\n"
        "\n"
        "Russian fan translation of the PS3 release by void2012, found on Russian\n"
        "forums. Used by Asura's Wrath Recompiled as the launcher's \"Русский\"\n"
        "language: the text and the redrawn fonts, converted to the Xbox 360's\n"
        "files (tools/make_ru_pack.py). The Episode 19-22 DLC was not translated.\n")
    print(f"{out}: 2 game files, achievements.tsv, CREDITS.txt")


if __name__ == "__main__":
    main()
