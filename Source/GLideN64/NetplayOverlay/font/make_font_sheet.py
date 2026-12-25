#!/usr/bin/env python3
# Builds the letter sheet for the netplay high-score text that GLideN64 draws over the game picture.
#
# Dev-time tool only (Python 3 + Pillow with FreeType); the plugin itself needs no new library.
# Output: ../NetplayOverlayFontData.cpp, a C++ file with the letter pictures (run-length packed) and
# their measurements. Commit that file; do not commit the font itself.
#
# Font: M PLUS Rounded 1c ExtraBold (SIL Open Font License 1.1, see OFL.txt next to this script).
# The script downloads it into font/cache/ (not committed) unless --font points at a local copy.
#
#   python3 make_font_sheet.py            # regenerate NetplayOverlayFontData.cpp
#   python3 make_font_sheet.py --preview sheet.png   # also save the biggest sheet as a picture
#
# What is in the sheet
#   Six letter sizes on the 640x480 grid (see SIZES below), each drawn at 1x, 2x and 4x so the plugin can
#   pick the one nearest to the window size and stay sharp.
#   Every letter is stored as one byte per pixel that packs two things: how much of the pixel is covered by
#   the letter with its outline (values 0..128) and how much by the letter alone (129..255).
#   The plugin splits them again and colours them when it draws, so one sheet serves every colour.

import argparse
import hashlib
import math
import os
import sys
import urllib.request

from PIL import Image, ImageChops, ImageDraw, ImageFont

FONT_URL = "https://raw.githubusercontent.com/google/fonts/main/ofl/mplusrounded1c/MPLUSRounded1c-ExtraBold.ttf"
FONT_SHA256 = "990f04475a93ef0c7a3fadbaa3307d449172c75ca7c0f9bd754c614b93190e15"

# Letter sizes in grid pixels, outline width in grid pixels, characters. Keep in step with NetplayOverlayFont.h.
TEXT_CHARS = (
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    "abcdefghijklmnopqrstuvwxyz"
    "0123456789"
    " .,'\"!-:;?"            # '?' also stands in for any character that is not in the sheet
)
SIZES = [
    (22, 2.0, TEXT_CHARS),  # block layout: score
    (18, 2.0, TEXT_CHARS),  # block layout: rank and nickname
    (16, 2.0, TEXT_CHARS),  # line layout: score and unit; "No scores yet"
    (14, 2.0, TEXT_CHARS),  # block layout: heading
    (13, 2.0, TEXT_CHARS),  # units in the block layout; heading and nicknames in the line layout
    (9, 1.5, "NEW!"),       # the red tag beside a row set in this match
]
LEVELS = [1, 2, 4]          # sheet scales
SUPERSAMPLE = 4             # the outline is worked out on a picture this many times finer
GAP = 2                     # empty texels between letters so neighbours never bleed when filtered

HERE = os.path.dirname(os.path.abspath(__file__))


def get_font_path(arg):
    if arg:
        return arg
    cache = os.path.join(HERE, "cache")
    path = os.path.join(cache, "MPLUSRounded1c-ExtraBold.ttf")
    if not os.path.exists(path):
        os.makedirs(cache, exist_ok=True)
        print("downloading", FONT_URL)
        urllib.request.urlretrieve(FONT_URL, path)
    return path


def check_font(path):
    digest = hashlib.sha256(open(path, "rb").read()).hexdigest()
    if digest != FONT_SHA256:
        print("warning: font file differs from the one the committed sheet was made from (sha256 %s)" % digest)


def grow(picture, radius):
    """Grey-scale widening of a picture by a round brush of the given radius (pixels).

    The outline is made this way, from the letter itself, instead of with FreeType's stroker: at the small
    sizes the stroker leaves pin holes inside tight letters such as "a" and "e".
    """
    # windows[k] = brightest pixel of each horizontal run of 2^k pixels starting at that pixel
    windows = [picture]
    while (1 << len(windows)) <= 2 * radius + 1:
        prev = windows[-1]
        windows.append(ImageChops.lighter(prev, ImageChops.offset(prev, -(1 << (len(windows) - 1)), 0)))
    out = Image.new("L", picture.size, 0)
    for dy in range(-radius, radius + 1):
        half = int(math.sqrt(radius * radius - dy * dy))
        length = 2 * half + 1
        k = length.bit_length() - 1
        row = windows[k]
        if length != (1 << k):
            row = ImageChops.lighter(row, ImageChops.offset(row, -(length - (1 << k)), 0))
        out = ImageChops.lighter(out, ImageChops.offset(row, half, dy))
    return out


def render_glyph(font, ch, level, ascent, outline_width):
    """Returns (cell picture, bx, by, pack error): packed byte picture and its offset from the pen on the baseline."""
    stroke = int(math.ceil(outline_width * level))
    pad = stroke + 3            # also keeps the wrap-around of ImageChops.offset away from the ink
    adv = int(font.getlength(ch) + 0.999)
    w = adv + 2 * pad + 4
    h = ascent + int(font.size * 0.5) + 2 * pad
    fill = Image.new("L", (w, h), 0)
    pen = (pad, pad + ascent)
    ImageDraw.Draw(fill).text(pen, ch, font=font, fill=255, anchor="ls")
    if fill.getbbox() is None:
        return None, 0, 0, 0
    big = fill.resize((w * SUPERSAMPLE, h * SUPERSAMPLE), Image.BICUBIC)
    # A pixel that the letter covers by a third or more counts as solid for the outline, so thin tips
    # get a full-strength outline too
    big = big.point(lambda v: min(255, v * 3))
    outline = grow(big, int(round(outline_width * level * SUPERSAMPLE))).reduce(SUPERSAMPLE)
    box = outline.getbbox()
    box = (max(box[0] - 1, 0), max(box[1] - 1, 0), min(box[2] + 1, w), min(box[3] + 1, h))
    o = outline.crop(box).tobytes()
    f = fill.crop(box).tobytes()
    packed = bytearray(len(o))
    worst = 0
    for i in range(len(o)):
        ov = max(o[i], f[i])
        p = (128 * ov + 127 * f[i] + 127) // 255
        packed[i] = p
        # what the plugin will get back
        o2 = min(p, 128) * 255 // 128
        f2 = max(p - 128, 0) * 255 // 127
        worst = max(worst, abs(o2 - ov), abs(f2 - f[i]))
    cell = Image.frombytes("L", (box[2] - box[0], box[3] - box[1]), bytes(packed))
    return cell, box[0] - pen[0], box[1] - pen[1], worst


def rle(data):
    """Control byte c: c < 128 copies the next c + 1 bytes, c >= 128 repeats the next byte c - 126 times."""
    out = bytearray()
    i = 0
    n = len(data)
    while i < n:
        run = 1
        while i + run < n and run < 129 and data[i + run] == data[i]:
            run += 1
        if run >= 2:
            out.append(run + 126)
            out.append(data[i])
            i += run
            continue
        start = i
        i += 1
        while i < n and i - start < 128:
            if i + 1 < n and data[i] == data[i + 1]:
                break
            i += 1
        out.append(i - start - 1)
        out += data[start:i]
    return bytes(out)


def unrle(data, size):
    out = bytearray()
    i = 0
    while i < len(data):
        c = data[i]
        i += 1
        if c < 128:
            out += data[i:i + c + 1]
            i += c + 1
        else:
            out += bytes([data[i]]) * (c - 126)
            i += 1
    assert len(out) == size
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--font", help="path to MPLUSRounded1c-ExtraBold.ttf (default: download into font/cache)")
    ap.add_argument("--out", default=os.path.join(HERE, "..", "NetplayOverlayFontData.cpp"))
    ap.add_argument("--preview", help="save the largest sheet as a PNG for a look")
    args = ap.parse_args()

    font_path = get_font_path(args.font)
    check_font(font_path)

    lines = []
    w = lines.append
    w("// GENERATED by font/make_font_sheet.py - do not edit by hand, run the script again instead.")
    w("//")
    w("// Letter sheet for the netplay high-score text: M PLUS Rounded 1c ExtraBold,")
    w("// Copyright 2016 The Rounded M+ Project Authors, SIL Open Font License 1.1 (font/OFL.txt).")
    w("")
    w('#include "NetplayOverlayFont.h"')
    w("")
    w("namespace NetplayOverlayFont")
    w("{")
    w("")

    # Measurements shared by all levels, in grid pixels. Taken from the 4x rendering so they do not
    # depend on hinting at small sizes.
    ref = LEVELS[-1]
    w("const SIZE_METRICS g_Sizes[SIZE_COUNT] =")
    w("{")
    for size, outline_width, chars in SIZES:
        font = ImageFont.truetype(font_path, size * ref)
        ascent, descent = font.getmetrics()
        cap = font.getbbox("H", anchor="ls")
        cap_height = -cap[1] / ref
        adv = []
        for code in range(128):
            ch = chr(code)
            adv.append(font.getlength(ch) / ref if ch in chars else 0.0)
        w("    {")
        w("        %d.0f, %.4ff, %.4ff, %.4ff," % (size, ascent / ref, descent / ref, cap_height))
        w("        {")
        for row in range(0, 128, 8):
            w("            " + " ".join("%.4ff," % a for a in adv[row:row + 8]))
        w("        },")
        w("    },")
    w("};")
    w("")

    total_packed = 0
    level_names = []
    for level in LEVELS:
        sheet_w = 512 * level
        cells = []          # (size index, code, picture, bx, by)
        worst = 0
        for si, (size, outline_width, chars) in enumerate(SIZES):
            font = ImageFont.truetype(font_path, size * level)
            ascent = font.getmetrics()[0]
            for ch in chars:
                cell, bx, by, err = render_glyph(font, ch, level, ascent, outline_width)
                if cell is None:
                    continue
                worst = max(worst, err)
                cells.append((si, ord(ch), cell, bx, by))
        # shelf packing, tallest first
        order = sorted(range(len(cells)), key=lambda i: (-cells[i][2].size[1], cells[i][0], cells[i][1]))
        x = y = GAP
        shelf = 0
        place = {}
        for i in order:
            cw, ch_ = cells[i][2].size
            if x + cw + GAP > sheet_w:
                x = GAP
                y += shelf + GAP
                shelf = 0
            place[i] = (x, y)
            x += cw + GAP
            shelf = max(shelf, ch_)
        sheet_h = (y + shelf + GAP + 3) // 4 * 4
        sheet = Image.new("L", (sheet_w, sheet_h), 0)
        for i, (px, py) in place.items():
            sheet.paste(cells[i][2], (px, py))
        raw = sheet.tobytes()
        packed = rle(raw)
        assert unrle(packed, len(raw)) == raw
        total_packed += len(packed)
        print("level %dx: sheet %dx%d, %d letters, %d bytes packed (%d raw), pack error %d/255"
              % (level, sheet_w, sheet_h, len(cells), len(packed), len(raw), worst))
        if args.preview and level == LEVELS[-1]:
            sheet.save(args.preview)

        name = "Level%d" % level
        level_names.append((name, level, sheet_w, sheet_h, len(packed)))
        w("static const GLYPH g_%sGlyphs[SIZE_COUNT][128] =" % name)
        w("{")
        for si in range(len(SIZES)):
            table = {}
            for i, c in enumerate(cells):
                if c[0] == si:
                    table[c[1]] = (place[i][0], place[i][1], c[2].size[0], c[2].size[1], c[3], c[4])
            w("    {")
            for row in range(0, 128, 4):
                w("        " + " ".join("{%d,%d,%d,%d,%d,%d}," % table.get(code, (0, 0, 0, 0, 0, 0))
                                        for code in range(row, row + 4)))
            w("    },")
        w("};")
        w("")
        w("static const unsigned char g_%sPacked[%d] =" % (name, len(packed)))
        w("{")
        for row in range(0, len(packed), 32):
            w("    " + ",".join("%d" % b for b in packed[row:row + 32]) + ",")
        w("};")
        w("")

    w("const LEVEL g_Levels[LEVEL_COUNT] =")
    w("{")
    for name, level, sw, sh, plen in level_names:
        w("    { %d, %d, %d, %d, g_%sPacked, &g_%sGlyphs[0] }," % (level, sw, sh, plen, name, name))
    w("};")
    w("")
    w("} // namespace NetplayOverlayFont")
    text = "\n".join(lines) + "\n"
    with open(args.out, "w", newline="\n") as f:
        f.write(text)
    print("wrote %s (%d bytes of source, %d bytes of packed letters)" % (os.path.normpath(args.out), len(text), total_packed))
    return 0


if __name__ == "__main__":
    sys.exit(main())
