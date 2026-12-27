#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Writes main/gfx_fonts.c (heading and digit fonts) and main/gfx_icons.c
# (icons from the art below). Run from anywhere:
#   python3 -I firmware/s3/preview/mkgfx.py [MISC_FONT_DIR]
# The fonts come from X.Org's misc fonts (xfonts-base), read with Pillow:
# 8x13B (public domain) and Sony's 12x24 (Sony licence, kept in the output).
import gzip
import io
import os
import sys
from PIL import PcfFontFile

HERE = os.path.dirname(os.path.abspath(__file__))
MAIN = os.path.join(HERE, '..', 'main')
FONT_DIR = sys.argv[1] if len(sys.argv) > 1 else '/usr/share/fonts/X11/misc'

SONY = """\
 * 12x24 digits: Sony's 12x24 misc font (X.Org font-sony-misc).
 *   Copyright 1989 by Sony Corp.
 *
 *   Permission to use, copy, modify, and distribute this software and its
 *   documentation for any purpose and without fee is hereby granted, provided
 *   that the above copyright notices appear in all copies and that both those
 *   copyright notices and this permission notice appear in supporting
 *   documentation, and that the name of Sony Corp.  not be used in advertising
 *   or publicity pertaining to distribution of the software without specific,
 *   written prior permission.  Sony Corp. makes no representations about the
 *   suitability of this software for any purpose.  It is provided "as is"
 *   without express or implied warranty.
 *
 *   SONY DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE, INCLUDING ALL
 *   IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS, IN NO EVENT SHALL SONY BE
 *   LIABLE FOR ANY SPECIAL, INDIRECT OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 *   WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN ACTION
 *   OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN
 *   CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE."""


def load_pcf(name, offset=0):
    """Glyph pixel rows by character code. offset works round Pillow
    reading some fonts' encoding table one glyph off."""
    with gzip.open(os.path.join(FONT_DIR, name + '.pcf.gz')) as f:
        pcf = PcfFontFile.PcfFontFile(io.BytesIO(f.read()))
    metrics = pcf._load_metrics()
    bitmaps = pcf._load_bitmaps(metrics)
    enc = pcf._load_encoding()
    glyphs = {}
    for c in range(32, 127):
        i = enc[c]
        if i is None:
            continue
        im = bitmaps[i + offset]
        w, h = im.size
        glyphs[c] = [[1 if im.getpixel((x, y)) else 0 for x in range(w)] for y in range(h)]
    return glyphs


def columns(rows, x0, x1, y0, y1):
    """Column-major bytes, bit 0 at the top, (height + 7) / 8 per column."""
    h = y1 - y0
    bpc = (h + 7) // 8
    out = []
    for x in range(x0, x1):
        for b in range(bpc):
            v = 0
            for bit in range(8):
                y = y0 + b * 8 + bit
                if y < y1 and rows[y][x]:
                    v |= 1 << bit
            out.append(v)
    return out


def hexlines(data, indent='    ', per=16):
    lines = []
    for i in range(0, len(data), per):
        lines.append(indent + ''.join('0x%02X,' % v for v in data[i:i + per]))
    return '\n'.join(lines)


def ink_rows(glyphs):
    top, bot = 99, -1
    for rows in glyphs.values():
        for y, r in enumerate(rows):
            if any(r):
                top = min(top, y)
                bot = max(bot, y)
    return top, bot + 1


def head_font():
    """8x13B made proportional: each glyph cut to its ink, space 3 wide."""
    g = load_pcf('8x13B')
    y0, y1 = ink_rows(g)
    widths, offsets, bits = [], [], []
    for c in range(32, 127):
        rows = g[c]
        cols = [x for x in range(len(rows[0])) if any(rows[y][x] for y in range(len(rows)))]
        if not cols:
            x0, x1 = 0, 3
        else:
            x0, x1 = cols[0], cols[-1] + 1
        widths.append(x1 - x0)
        offsets.append(len(bits))
        bits += columns(rows, x0, x1, y0, y1)
    return y1 - y0, widths, offsets, bits


def digit_font():
    """Sony 12x24, space to ':' (digits, clock and number marks), fixed 12."""
    g = load_pcf('12x24', offset=-1)
    sub = {c: g[c] for c in range(32, 59)}
    # Rows of the digits and colon; taller marks like '/' are cut to them.
    y0, y1 = ink_rows({c: g[c] for c in range(48, 59)})
    bits = []
    for c in range(32, 59):
        bits += columns(sub[c], 0, 12, y0, y1)
    return y1 - y0, bits


def write_fonts():
    hh, hw, ho, hb = head_font()
    dh, db = digit_font()
    out = []
    out.append('// SPDX-License-Identifier: GPL-3.0-or-later')
    out.append('// Made by firmware/s3/preview/mkgfx.py, don\'t edit.')
    out.append('/*')
    out.append(' * Heading font: 8x13B from X.Org\'s misc-fixed fonts, cut to')
    out.append(' * proportional widths. "Public domain font.  Share and enjoy."')
    out.append(' *')
    out.append(SONY)
    out.append(' */')
    out.append('#include "gfx.h"')
    out.append('')
    out.append('static const uint8_t head_widths[95] = {')
    out.append(hexlines(hw))
    out.append('};')
    out.append('static const uint16_t head_offsets[95] = {')
    for i in range(0, 95, 12):
        out.append('    ' + ' '.join('%d,' % v for v in ho[i:i + 12]))
    out.append('};')
    out.append('static const uint8_t head_bits[%d] = {' % len(hb))
    out.append(hexlines(hb))
    out.append('};')
    out.append('const gfx_font gfx_font_head = {')
    out.append('    .first = 32, .count = 95, .height = %d, .width = 0, .spacing = 1,' % hh)
    out.append('    .widths = head_widths, .offsets = head_offsets, .bits = head_bits,')
    out.append('};')
    out.append('')
    out.append('static const uint8_t digit_bits[%d] = {' % len(db))
    out.append(hexlines(db))
    out.append('};')
    out.append('// Space to \':\' only: digits, + - . / % and the clock\'s colon.')
    out.append('const gfx_font gfx_font_digits = {')
    out.append('    .first = 32, .count = 27, .height = %d, .width = 12, .spacing = 0,' % dh)
    out.append('    .widths = 0, .offsets = 0, .bits = digit_bits,')
    out.append('};')
    with open(os.path.join(MAIN, 'gfx_fonts.c'), 'w') as f:
        f.write('\n'.join(out) + '\n')


# Icons: '#' lit, '.' dark. Rows give the size.
ICONS = [
    ('wifi_0', """
........
........
........
........
........
........
........
#.#.#.#."""),
    ('wifi_1', """
........
........
........
........
........
........
#.......
#.#.#.#."""),
    ('wifi_2', """
........
........
........
........
..#.....
..#.....
#.#.....
#.#.#.#."""),
    ('wifi_3', """
........
........
....#...
....#...
..#.#...
..#.#...
#.#.#...
#.#.#.#."""),
    ('wifi_4', """
......#.
......#.
....#.#.
....#.#.
..#.#.#.
..#.#.#.
#.#.#.#.
#.#.#.#."""),
    ('ir', """
###.....
#..#....
#..##...
#..###..
#..###..
#..##...
#..#....
###....."""),
    ('ir_wave_0', """
###.........
#..#........
#..##..#....
#..###..#...
#..###..#...
#..##..#....
#..#........
###........."""),
    ('ir_wave_1', """
###.........
#..#.....#..
#..##..#..#.
#..###..#..#
#..###..#..#
#..##..#..#.
#..#.....#..
###........."""),
    ('ir_wave_2', """
###.........
#..#.....#..
#..##.....#.
#..###.....#
#..###.....#
#..##.....#.
#..#.....#..
###........."""),
    ('ir_host', """
###.........
#..#...#####
#..##..#...#
#..###.#####
#..###...#..
#..##..#####
#..#........
###........."""),
    ('phone', """
###.....
###.....
##......
##......
.##.....
.###.###
..######
....###."""),
    ('usb', """
...##...
..####..
...##...
#..##.##
#..##.##
.#.##.#.
..####..
...##..."""),
    ('computer', """
########
#......#
#......#
#......#
########
...##...
.######.
........"""),
    ('file_prc', """
#####...
#...##..
#....##.
#.#.#.#.
#.....#.
#.#.#.#.
#.....#.
#######."""),
    ('file_pdb', """
.#####..
#.....#.
.#####..
#.....#.
.#####..
#.....#.
#.....#.
.#####.."""),
    ('file_vcf', """
..###...
.#####..
.#####..
..###...
........
.#####..
#######.
#######."""),
    ('file_txt', """
#####...
#...##..
#....##.
#.###.#.
#.....#.
#.###.#.
#.....#.
#######."""),
    ('file_other', """
#####...
#...##..
#....##.
#.....#.
#.....#.
#.....#.
#.....#.
#######."""),
    ('lock', """
..###...
.#...#..
.#...#..
#######.
###.###.
###.###.
#######.
........"""),
    ('clock', """
..###...
.#.#.#..
#..#..#.
#..##.#.
#.....#.
.#...#..
..###...
........"""),
    ('battery_0', """
###############.
#.............#.
#.............##
#.............##
#.............##
#.............##
#.............#.
###############."""),
    ('battery_1', """
###############.
#.............#.
#.##..........##
#.##..........##
#.##..........##
#.##..........##
#.............#.
###############."""),
    ('battery_2', """
###############.
#.............#.
#.##.##.......##
#.##.##.......##
#.##.##.......##
#.##.##.......##
#.............#.
###############."""),
    ('battery_3', """
###############.
#.............#.
#.##.##.##....##
#.##.##.##....##
#.##.##.##....##
#.##.##.##....##
#.............#.
###############."""),
    ('battery_4', """
###############.
#.............#.
#.##.##.##.##.##
#.##.##.##.##.##
#.##.##.##.##.##
#.##.##.##.##.##
#.............#.
###############."""),
    ('globe', """
..###...
.#.#.#..
#..#..#.
#######.
#..#..#.
.#.#.#..
..###...
........"""),
    ('term', """
#######.
#.....#.
#.#...#.
#..#..#.
#.#.###.
#.....#.
#######.
........"""),
    ('inbox', """
...#....
...#....
.#.#.#..
..###...
#..#..#.
#.....#.
#######.
........"""),
    ('outbox', """
...#....
..###...
.#.#.#..
...#....
#..#..#.
#.....#.
#######.
........"""),
    ('right', """
..#..
...#.
#####
...#.
..#.."""),
    ('up', """
..#..
.###.
#####"""),
    ('down', """
#####
.###.
..#.."""),
    ('check', """
........
......##
.....##.
#...##..
##.##...
.###....
..#.....
........"""),
    ('gear', """
..#.#..
.#####.
##...##
.#...#.
##...##
.#####.
..#.#.."""),
    ('stick', """
........
...#####
####...#
#.##...#
####...#
...#####
........
........"""),
    ('folder', """
........
.###....
#...####
#......#
#......#
#......#
########
........"""),
    ('cross', """
........
##...##.
.##.##..
..###...
..###...
.##.##..
##...##.
........"""),
]


def write_icons():
    out = []
    out.append('// SPDX-License-Identifier: GPL-3.0-or-later')
    out.append('// Made by firmware/s3/preview/mkgfx.py, don\'t edit. Rows top first,')
    out.append('// (w + 7) / 8 bytes a row, bit 7 on the left.')
    out.append('#include "gfx_icons.h"')
    out.append('')
    for name, art in ICONS:
        rows = [r for r in art.strip('\n').split('\n')]
        w, h = len(rows[0]), len(rows)
        assert all(len(r) == w for r in rows), name
        data = []
        for r in rows:
            for b in range(0, w, 8):
                v = 0
                for i, ch in enumerate(r[b:b + 8]):
                    if ch == '#':
                        v |= 0x80 >> i
                data.append(v)
        out.append('static const uint8_t %s_bits[] = { %s };' % (
            name, ', '.join('0x%02X' % v for v in data)))
        out.append('const gfx_icon icon_%s = { %d, %d, %s_bits };' % (name, w, h, name))
    for group, n in (('wifi', 5), ('ir_wave', 3), ('battery', 5)):
        out.append('const gfx_icon *const icon_%s[%d] = { %s };' % (
            group, n, ', '.join('&icon_%s_%d' % (group, i) for i in range(n))))
    with open(os.path.join(MAIN, 'gfx_icons.c'), 'w') as f:
        f.write('\n'.join(out) + '\n')


write_fonts()
write_icons()
