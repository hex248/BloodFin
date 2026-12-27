#!/usr/bin/env -S uv run --script
# /// script
# dependencies = ["fonttools==4.69.1"]
# ///
"""Rebuilds the bundled icon and password fonts, and app/icons.blood, from an unpacked lucide-static 1.96.0.

usage: scripts/icons.py path/to/lucide-static
"""
import json
import pathlib
import sys

from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.subset import Options, Subsetter
from fontTools.ttLib import TTFont, newTable
from fontTools.ttLib.tables._c_m_a_p import CmapSubtable

ICONS = """arrow-down arrow-left arrow-up audio-lines captions check chevron-down chevron-left chevron-right circle-alert clock dices film
heart house key-round layers list-plus list-video log-out maximize minimize minus pause play plus refresh-cw rotate-ccw rotate-cw
search server settings shuffle skip-back skip-forward square star trash-2 tv user users volume-1 volume-2 volume-x x""".split()

root = pathlib.Path(__file__).resolve().parent.parent
source = pathlib.Path(sys.argv[1]) / "font"
codepoints = json.loads((source / "codepoints.json").read_text())


def rename(font, family):
    for record in font["name"].names:
        if record.nameID in (1, 4, 6, 16):
            record.string = family.replace(" ", "") if record.nameID == 6 else family


icons = TTFont(source / "lucide.ttf")
# its ligatures spell icon names, are malformed, and are not used here.
del icons["GSUB"]
subsetter = Subsetter(Options(layout_features=[], name_IDs=["*"], notdef_outline=True))
subsetter.populate(unicodes=[codepoints[name] for name in ICONS])
subsetter.subset(icons)
# its left margins are all recorded as 0, and freetype would move every icon left to match.
for name, (advance, _) in icons["hmtx"].metrics.items():
    glyph = icons["glyf"][name]
    glyph.expand(icons["glyf"])
    glyph.recalcBounds(icons["glyf"])
    icons["hmtx"][name] = (advance, glyph.xMin)
rename(icons, "BloodFin Icons")
icons.save(root / "assets/fonts/BloodFinIcons.ttf")

lines = ["/// Glyphs of the bundled `BloodFin Icons` font. Written by `scripts/icons.py`.", "namespace bloodfin.icon", ""]
for name in ICONS:
    lines.append(f'pub const {name.replace("-", "_").upper()}: str = "\\u{{{codepoints[name]:x}}}"')
(root / "app/icons.blood").write_text("\n".join(lines) + "\n")

# every character is the same bullet, so a password field never draws what was typed.
UPM, WIDTH, RADIUS = 1000, 520, 150
pen = TTGlyphPen(None)
cx, cy, k = WIDTH / 2, 350, RADIUS
pen.moveTo((cx + k, cy))
for a, b in (((k, -k), (0, -k)), ((-k, -k), (-k, 0)), ((-k, k), (0, k)), ((k, k), (k, 0))):
    pen.qCurveTo((cx + a[0], cy + a[1]), (cx + b[0], cy + b[1]))
pen.closePath()
bullet = pen.glyph()
builder = FontBuilder(UPM, isTTF=True)
builder.setupGlyphOrder([".notdef", "bullet"])
# a character left out here would be drawn readable by a fallback font, so the map has no gaps.
everything = CmapSubtable.newSubtable(13)
everything.platformID, everything.platEncID, everything.language = 3, 10, 0
everything.format, everything.reserved, everything.length, everything.nGroups = 13, 0, 0, 0
everything.cmap = {code: "bullet" for code in range(0x20, 0x110000)}
cmap = newTable("cmap")
cmap.tableVersion, cmap.tables = 0, [everything]
builder.font["cmap"] = cmap
builder.setupGlyf({".notdef": bullet, "bullet": bullet})
builder.setupHorizontalMetrics({".notdef": (WIDTH, int(cx - k)), "bullet": (WIDTH, int(cx - k))})
builder.setupHorizontalHeader(ascent=900, descent=-200)
builder.setupNameTable({"familyName": "BloodFin Mask", "styleName": "Regular"})
builder.setupOS2(sTypoAscender=900, sTypoDescender=-200, usWinAscent=900, usWinDescent=200, sCapHeight=700, sxHeight=500)
builder.setupPost()
builder.save(root / "assets/fonts/BloodFinMask.ttf")
