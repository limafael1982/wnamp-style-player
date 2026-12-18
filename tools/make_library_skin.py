#!/usr/bin/env python3
"""Builds a Wnamp-native skin (.wnskn) from a classic Winamp 2 skin (.wsz).

A .wnskn is a zip, read exactly like a .wsz, plus extra files that classic skins do not have:

  library.bmp   Frame sheet for the Media Library window. Same layout as pledit.bmp (so the frame
                sprites sit at the coordinates in src/skin/SpritesPl.h), except that
                  * the title bar says "MEDIA LIBRARY" (drawn with the skin's own text.bmp font), and
                  * the bottom bar has no ADD/REM/SEL/MISC buttons or mini player; it is plain
                    (left cap + tiled bar + right cap with the resize grip), and
                  * two small buttons (clear search, folders menu) with pressed states sit below the
                    pledit.bmp area (see src/skin/SpritesLib.h). The scroll handle is pledit.bmp's own.
  libfont.bmp   The Library window's own bitmap font: 5x9 cells, white ink on black, capitals, digits and
  libfont.txt   punctuation copied from the skin's text.bmp, plus accented capitals drawn here. libfont.txt
                says which character is in which cell. The font is a copy: it does not depend on text.bmp.

Everything is derived from the source skin, so the library frame always matches its look.

Usage:  python3 tools/make_library_skin.py SRC.wsz OUT.wnskn [PREVIEW.png]        (needs Pillow)
"""
import os
import re
import sys
import zipfile
from io import BytesIO
from struct import pack, unpack

from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SPRITE_HEADERS = [os.path.join(ROOT, 'src', 'skin', n) for n in ('SpritesPl.h', 'SpritesLib.h')]

TITLE_TEXT = 'MEDIA LIBRARY'

INT_RE = re.compile(r'\b(k[A-Za-z0-9_]+)\s*=\s*(-?\d+)')
RECT_RE = re.compile(r'\b(k[A-Za-z0-9_]+)\s*\{\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*\}')


def sprite_rects():
    out = {}
    for path in SPRITE_HEADERS:
        txt = re.sub(r'//[^\n]*', '', open(path, encoding='utf-8').read())
        out.update({m.group(1): int(m.group(2)) for m in INT_RE.finditer(txt)})
        out.update({m.group(1): tuple(int(m.group(i)) for i in range(2, 6)) for m in RECT_RE.finditer(txt)})
    return out


# --------------------------------------------------------------------------
# BMP I/O (classic skins use 8-bit palettised BMPs, some RLE-compressed).
# --------------------------------------------------------------------------
def read_bmp(data):
    off = unpack('<I', data[10:14])[0]
    hs = unpack('<I', data[14:18])[0]
    w, h = unpack('<ii', data[18:26])
    bpp = unpack('<H', data[28:30])[0]
    comp = unpack('<I', data[30:34])[0]
    used = unpack('<I', data[46:50])[0]
    top_down = h < 0
    h = abs(h)
    if bpp == 8:
        pal = [(data[14 + hs + i * 4 + 2], data[14 + hs + i * 4 + 1], data[14 + hs + i * 4])
               for i in range(used or 256)]
        if comp == 0:
            stride = (w + 3) // 4 * 4
            rows = [data[off + y * stride: off + y * stride + w] for y in range(h)]
        elif comp == 1:  # RLE8
            rows = [bytearray(w) for _ in range(h)]
            x = y = 0
            p = off
            while p + 1 < len(data) and y < h:
                c, v = data[p], data[p + 1]
                p += 2
                if c:
                    for _ in range(c):
                        if x < w:
                            rows[y][x] = v
                        x += 1
                elif v == 0:
                    x, y = 0, y + 1
                elif v == 1:
                    break
                elif v == 2:
                    x, y, p = x + data[p], y + data[p + 1], p + 2
                else:
                    for i in range(v):
                        if x < w:
                            rows[y][x] = data[p + i]
                        x += 1
                    p += v + (v & 1)
        else:
            raise ValueError('unsupported BMP compression %d' % comp)
        if not top_down:  # rows are stored bottom-up (RLE row 0 is the bottom row too)
            rows = rows[::-1]
        im = Image.new('RGB', (w, h))
        px = im.load()
        for y in range(h):
            for x in range(w):
                i = rows[y][x]
                px[x, y] = pal[i] if i < len(pal) else (0, 0, 0)
        return im
    if bpp == 24:
        stride = (w * 3 + 3) // 4 * 4
        im = Image.new('RGB', (w, h))
        px = im.load()
        for y in range(h):
            base = off + (y if top_down else h - 1 - y) * stride
            for x in range(w):
                px[x, y] = (data[base + x * 3 + 2], data[base + x * 3 + 1], data[base + x * 3])
        return im
    if bpp == 32:  # BGRA (alpha ignored)
        stride = w * 4
        im = Image.new('RGB', (w, h))
        px = im.load()
        for y in range(h):
            base = off + (y if top_down else h - 1 - y) * stride
            for x in range(w):
                px[x, y] = (data[base + x * 4 + 2], data[base + x * 4 + 1], data[base + x * 4])
        return im
    raise ValueError('unsupported BMP depth %d' % bpp)


def write_bmp24(im):
    im = im.convert('RGB')
    w, h = im.size
    stride = (w * 3 + 3) // 4 * 4
    px = im.load()
    body = bytearray()
    for y in range(h - 1, -1, -1):
        row = bytearray()
        for x in range(w):
            r, g, b = px[x, y]
            row += bytes((b, g, r))
        body += row + b'\0' * (stride - w * 3)
    head = b'BM' + pack('<IHHI', 54 + len(body), 0, 0, 54)
    head += pack('<IiiHHIIiiII', 40, w, h, 1, 24, 0, len(body), 2835, 2835, 0, 0)
    return head + bytes(body)


# --------------------------------------------------------------------------
# Library frame sheet
# --------------------------------------------------------------------------
def glyph_cell(char):
    """(col, row) of a character in text.bmp (5x6 cells): row 0 = A-Z, then \" @ and a space."""
    if 'A' <= char <= 'Z':
        return ord(char) - ord('A'), 0
    if char == ' ':
        return 29, 0
    raise ValueError('no glyph for %r' % char)


def text_mask(text_bmp, text):
    """Boolean pixel mask (list of (x, y)) of `text` in the skin's own bitmap font (5x6, 1px gap)."""
    px = text_bmp.load()
    pts = []
    x0 = 0
    for ch in text:
        cx, cy = glyph_cell(ch)
        for y in range(6):
            for x in range(5):
                r, g, b = px[cx * 5 + x, cy * 6 + y]
                if g > 110 and g > r + 40:   # the glyph colour (green); the cell background is black/blue
                    pts.append((x0 + x, y))
        x0 += 6
    return pts, x0 - 1  # mask points, width in pixels


def brightest(im, box):
    best = (0, (255, 255, 255))
    px = im.load()
    for y in range(box[1], box[3]):
        for x in range(box[0], box[2]):
            v = sum(px[x, y])
            if v > best[0]:
                best = (v, px[x, y])
    return best[1]


def retitle(sheet, title_rect, y_off, text_bmp, text, color, shadow):
    """Erases the baked-in title text in a title-bar piece and draws `text` there."""
    tx, ty, tw, th = title_rect
    ty += y_off
    px = sheet.load()
    gap = 5                          # a column left of the text: pure bar background
    for y in range(th):
        bg = px[tx + gap, ty + y]
        for x in range(gap, tw - gap):
            px[tx + x, ty + y] = bg
    pts, width = text_mask(text_bmp, text)
    ox = tx + (tw - width) // 2
    oy = ty + (th - 6) // 2
    for (x, y) in pts:               # shadow first, then the letters on top
        px[ox + x + 1, oy + y + 1] = shadow
    for (x, y) in pts:
        px[ox + x, oy + y] = color


def paste_tiled(sheet, src, src_rect, dst_x, dst_y, dst_w):
    sx, sy, sw, sh = src_rect
    tile = src.crop((sx, sy, sx + sw, sy + sh))
    for x in range(dst_x, dst_x + dst_w, sw):
        w = min(sw, dst_x + dst_w - x)
        sheet.paste(tile.crop((0, 0, w, sh)), (x, dst_y))


GLYPH_CLEAR = ['1000001', '0100010', '0010100', '0001000', '0010100', '0100010', '1000001']
GLYPH_MENU = ['000010000', '010111010', '001111100', '011000110', '111000111', '011000110', '001111100',
              '010111010', '000010000']


def make_button(pledit, glyph, pressed):
    """18x18 button cut from the classic ADD button: its left/right bevel plus a text-free middle column."""
    px = pledit.load()
    y0, rows = 80, 18
    left, mid, right = (14, 15, 16), 32, (33, 34, 35)
    cols = list(left) + [mid] * 12 + list(right)
    btn = Image.new('RGB', (18, rows))
    bp = btn.load()
    for x, sx in enumerate(cols):
        for y in range(rows):
            bp[x, y] = px[sx, y0 + y]
    ink = min((px[x, y] for x in range(17, 32) for y in range(84, 92)), key=sum)   # the label colour
    if pressed:
        for x in range(18):
            for y in range(rows):
                bp[x, y] = tuple(int(c * 0.8) for c in bp[x, y])
    gw, gh = len(glyph[0]), len(glyph)
    ox, oy = (18 - gw) // 2 + int(pressed), (rows - gh) // 2 + int(pressed)
    for gy, line in enumerate(glyph):
        for gx, c in enumerate(line):
            if c == '1':
                bp[ox + gx, oy + gy] = ink
    return btn


# --------------------------------------------------------------------------
# The Library's own bitmap font (libfont.bmp + libfont.txt)
# --------------------------------------------------------------------------
FONT_CELL_W, FONT_CELL_H, FONT_SPACING, FONT_CAP_TOP = 5, 9, 1, 2   # capitals sit in rows 2..7; accents above, tails below

# Where each character lives in text.bmp (5x6 cells; rows: A-Z " @ / digits and punctuation / A-umlaut etc.).
TEXT_BMP_CELLS = {'"': (26, 0), '@': (27, 0), '\u2026': (10, 1), '.': (11, 1), ':': (12, 1), '(': (13, 1), ')': (14, 1),
                  '-': (15, 1), "'": (16, 1), '!': (17, 1), '_': (18, 1), '+': (19, 1), '\\': (20, 1), '/': (21, 1),
                  '[': (22, 1), ']': (23, 1), '^': (24, 1), '&': (25, 1), '%': (26, 1), ',': (27, 1), '=': (28, 1),
                  '$': (29, 1), '#': (30, 1), '?': (3, 2), '*': (4, 2)}

# Accent marks in cell coordinates (rows 0-1 above the capitals, row 8 below them).
ACCENTS = {
    'grave': [(1, 0), (2, 1)], 'acute': [(3, 0), (2, 1)], 'circ': [(2, 0), (1, 1), (3, 1)],
    'tilde': [(1, 0), (2, 0), (4, 0), (0, 1), (3, 1)], 'diaer': [(1, 0), (3, 0)],
    'ring': [(1, 0), (2, 0), (3, 0), (1, 1), (3, 1)], 'caron': [(1, 0), (3, 0), (2, 1)],
    'dot': [(2, 1)], 'cedil': [(2, 8)], 'slash': [(4, 3), (3, 4), (2, 5), (1, 6)],
}
ACCENTED = {
    '\u00c0': ('A', 'grave'), '\u00c1': ('A', 'acute'), '\u00c2': ('A', 'circ'), '\u00c3': ('A', 'tilde'),
    '\u00c4': ('A', 'diaer'), '\u00c5': ('A', 'ring'), '\u00c7': ('C', 'cedil'), '\u00c8': ('E', 'grave'),
    '\u00c9': ('E', 'acute'), '\u00ca': ('E', 'circ'), '\u00cb': ('E', 'diaer'), '\u00cc': ('I', 'grave'),
    '\u00cd': ('I', 'acute'), '\u00ce': ('I', 'circ'), '\u00cf': ('I', 'diaer'), '\u00d1': ('N', 'tilde'),
    '\u00d2': ('O', 'grave'), '\u00d3': ('O', 'acute'), '\u00d4': ('O', 'circ'), '\u00d5': ('O', 'tilde'),
    '\u00d6': ('O', 'diaer'), '\u00d8': ('O', 'slash'), '\u00d9': ('U', 'grave'), '\u00da': ('U', 'acute'),
    '\u00db': ('U', 'circ'), '\u00dc': ('U', 'diaer'), '\u00dd': ('Y', 'acute'), '\u0178': ('Y', 'diaer'),
    '\u0160': ('S', 'caron'), '\u017d': ('Z', 'caron'), '\u010c': ('C', 'caron'), '\u0106': ('C', 'acute'),
    '\u015a': ('S', 'acute'), '\u0179': ('Z', 'acute'), '\u0143': ('N', 'acute'), '\u017b': ('Z', 'dot'),
}
# One line per row of cells in libfont.bmp, one character per cell (the space is not stored: it is blank).
FONT_ROWS = [
    'ABCDEFGHIJKLMNOPQRSTUVWXYZ',
    '0123456789',
    '\u2026.:()-\'!_+\\/[]^&%,=$#"@?*;<>|~',
    '\u00c0\u00c1\u00c2\u00c3\u00c4\u00c5\u00c7\u00c8\u00c9\u00ca\u00cb\u00cc\u00cd\u00ce\u00cf\u00d1\u00d2\u00d3'
    '\u00d4\u00d5\u00d6\u00d8\u00d9\u00da\u00db\u00dc\u00dd\u0178',
    '\u0160\u017d\u010c\u0106\u015a\u0179\u0143\u017b',
]


def text_bmp_glyph(text_bmp, col, row, bg):
    """Ink pixels (x, y in 0..4, 0..5) of one 5x6 text.bmp cell."""
    px = text_bmp.load()
    pts = set()
    for y in range(6):
        for x in range(5):
            c = px[col * 5 + x, row * 6 + y]
            if sum(abs(a - b) for a, b in zip(c, bg)) > 150:
                pts.add((x, y))
    return pts


def build_font(text_bmp):
    """Returns (libfont.bmp image, libfont.txt text)."""
    bg = text_bmp.getpixel((30 * 5, 2 * 6))              # an empty cell: the background colour
    base = {}
    for i, ch in enumerate('ABCDEFGHIJKLMNOPQRSTUVWXYZ'):
        base[ch] = text_bmp_glyph(text_bmp, i, 0, bg)
    for i, ch in enumerate('0123456789'):
        base[ch] = text_bmp_glyph(text_bmp, i, 1, bg)
    for ch, (col, row) in TEXT_BMP_CELLS.items():
        base[ch] = text_bmp_glyph(text_bmp, col, row, bg)
    # characters text.bmp lacks, drawn here (glyph coordinates: 5 wide, 6 tall)
    base[';'] = base[':'] | {(2, 5), (1, 6)}
    base['<'] = {(3, 1), (2, 2), (1, 3), (2, 4), (3, 5)}
    base['>'] = {(1, 1), (2, 2), (3, 3), (2, 4), (1, 5)}
    base['|'] = {(2, y) for y in range(7)}
    base['~'] = {(0, 3), (1, 2), (2, 3), (3, 2), (4, 3)}

    def cell_pixels(ch):
        if ch in ACCENTED:
            letter, accent = ACCENTED[ch]
            return {(x, y + FONT_CAP_TOP) for (x, y) in base[letter]} | set(ACCENTS[accent])
        return {(x, y + FONT_CAP_TOP) for (x, y) in base[ch]}

    columns = max(len(r) for r in FONT_ROWS)
    sheet = Image.new('RGB', (columns * FONT_CELL_W, len(FONT_ROWS) * FONT_CELL_H), (0, 0, 0))
    px = sheet.load()
    lines = ['[Font]', 'CellWidth=%d' % FONT_CELL_W, 'CellHeight=%d' % FONT_CELL_H, 'Spacing=%d' % FONT_SPACING]
    for row, chars in enumerate(FONT_ROWS):
        lines.append('Row%d=%s' % (row, chars))
        for col, ch in enumerate(chars):
            for (x, y) in cell_pixels(ch):
                px[col * FONT_CELL_W + x, row * FONT_CELL_H + y] = (255, 255, 255)
    return sheet, '\n'.join(lines) + '\n'


def build_library_sheet(pledit, text_bmp):
    r = sprite_rects()
    sheet = Image.new('RGB', (pledit.width, r['kSheetHeightWithButtons']), (0, 0, 0))
    sheet.paste(pledit.crop((0, 0, pledit.width, r['kBottomLeft'][1] + r['kBottomLeft'][3])), (0, 0))

    # 1. Title bars (active and inactive) say MEDIA LIBRARY in the skin's text.bmp font.
    active = brightest(pledit, (r['kTitleActive'][0] + 5, 3, r['kTitleActive'][0] + 95, 14))
    inactive_y = r['kTitleInactive'][1] - r['kTitleActive'][1]
    inactive = brightest(pledit, (r['kTitleInactive'][0] + 5, 24, r['kTitleInactive'][0] + 95, 35))
    dark = tuple(max(0, c // 4) for c in active)
    retitle(sheet, r['kTitleActive'], 0, text_bmp, TITLE_TEXT, active, dark)
    retitle(sheet, r['kTitleActive'], inactive_y, text_bmp, TITLE_TEXT, inactive,
            tuple(max(0, c // 4) for c in inactive))

    # 2. Bottom bar: no buttons. Left cap + tiled bar; tiled bar + right cap (with the resize grip).
    bl, br, bt = r['kBottomLeft'], r['kBottomRight'], r['kBottomTile']
    cap_l, cap_r = 11, 20
    paste_tiled(sheet, pledit, bt, bl[0] + cap_l, bl[1], bl[2] - cap_l)
    paste_tiled(sheet, pledit, bt, br[0], br[1], br[2] - cap_r)
    right_cap = pledit.crop((br[0] + br[2] - cap_r, br[1], br[0] + br[2], br[1] + br[3]))
    sheet.paste(right_cap, (br[0] + br[2] - cap_r, br[1]))
    # (the left cap is already in place: the first 11 columns of the original bottom-left piece)

    # 3. Search-box buttons (clear, folders menu), normal and pressed.
    for name, glyph, pressed in (('kClearBtn', GLYPH_CLEAR, False), ('kClearBtnDown', GLYPH_CLEAR, True),
                                 ('kMenuBtn', GLYPH_MENU, False), ('kMenuBtnDown', GLYPH_MENU, True)):
        x, y, w, h = r[name]
        sheet.paste(make_button(pledit, glyph, pressed), (x, y))
    return sheet


def main():
    if len(sys.argv) not in (3, 4):
        print(__doc__)
        return 2
    src, out = sys.argv[1], sys.argv[2]
    zin = zipfile.ZipFile(src)
    names = {n.lower(): n for n in zin.namelist() if not n.endswith('/')}
    pledit = read_bmp(zin.read(names['pledit.bmp']))
    text_bmp = read_bmp(zin.read(names['text.bmp']))
    sheet = build_library_sheet(pledit, text_bmp)

    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as zout:
        for info in zin.infolist():
            if info.filename.endswith('/') or os.path.basename(info.filename).lower() in ('library.bmp', 'libfont.bmp', 'libfont.txt'):
                continue
            zout.writestr(info.filename, zin.read(info.filename))
        zout.writestr('LIBRARY.BMP', write_bmp24(sheet))
        font_img, font_txt = build_font(text_bmp)
        zout.writestr('LIBFONT.BMP', write_bmp24(font_img))
        zout.writestr('LIBFONT.TXT', font_txt.encode('utf-8'))
    if len(sys.argv) == 4:
        sheet.save(sys.argv[3])  # the frame sheet, for a look
    print('wrote', out)
    return 0


if __name__ == '__main__':
    sys.exit(main())
