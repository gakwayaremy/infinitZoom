import json
import sys
from pathlib import Path

from fontTools.fontBuilder import FontBuilder
from fontTools.pens.boundsPen import BoundsPen
from fontTools.pens.transformPen import TransformPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont

ICONS = {
    "arrow.clockwise": ("regular", "arrow-clockwise"),
    "arrow.left.to.line": ("regular", "arrow-line-left"),
    "arrow.right.to.line": ("regular", "arrow-line-right"),
    "arrow.up.left.and.arrow.down.right": ("regular", "arrows-out-simple"),
    "arrow.uturn.backward": ("regular", "arrow-u-up-left"),
    "checkmark": ("bold", "check"),
    "checkmark.circle.fill": ("fill", "check-circle"),
    "chevron.down": ("bold", "caret-down"),
    "chevron.left": ("bold", "caret-left"),
    "chevron.left.forwardslash.chevron.right": ("regular", "code"),
    "chevron.right": ("bold", "caret-right"),
    "chevron.up": ("bold", "caret-up"),
    "circle": ("regular", "circle"),
    "circle.dashed": ("regular", "circle-dashed"),
    "cursorarrow.rays": ("regular", "cursor-click"),
    "doc.on.doc": ("regular", "copy"),
    "doc.text": ("regular", "file-text"),
    "eraser": ("regular", "eraser"),
    "film": ("regular", "film-strip"),
    "flashlight.on.fill": ("fill", "flashlight"),
    "globe": ("regular", "globe"),
    "list.bullet.indent": ("regular", "list-bullets"),
    "macwindow": ("regular", "browser"),
    "minus": ("bold", "minus"),
    "note.text": ("regular", "note"),
    "pause.fill": ("fill", "pause"),
    "pencil": ("regular", "pencil-simple"),
    "pencil.tip": ("regular", "pen-nib"),
    "person.crop.circle": ("regular", "user-circle"),
    "photo": ("regular", "image"),
    "photo.on.rectangle": ("regular", "images"),
    "play.fill": ("fill", "play"),
    "plus": ("bold", "plus"),
    "plus.square.on.square": ("regular", "copy-simple"),
    "record.circle": ("fill", "record"),
    "rectangle.dashed": ("regular", "selection"),
    "sidebar.left": ("regular", "sidebar-simple"),
    "slider.horizontal.3": ("regular", "sliders-horizontal"),
    "speaker.slash.fill": ("fill", "speaker-slash"),
    "speaker.wave.2.fill": ("fill", "speaker-high"),
    "square.grid.2x2": ("regular", "squares-four"),
    "stop.fill": ("fill", "stop"),
    "terminal": ("regular", "terminal"),
    "text.alignleft": ("regular", "text-align-left"),
    "text.quote": ("regular", "quotes"),
    "trash": ("regular", "trash"),
    "xmark": ("bold", "x"),
    "arrow.up.circle.fill": ("fill", "arrow-circle-up"),
    "arrow.up.right": ("bold", "arrow-up-right"),
    "text.bubble": ("regular", "chat-circle"),
}
FILES = {"regular": "Phosphor.ttf", "bold": "Phosphor-Bold.ttf", "fill": "Phosphor-Fill.ttf"}
EM = 1024
FIRST = 0xE000


def codepoints(folder, weight):
    icons = json.loads((folder / weight / "selection.json").read_text())["icons"]
    return {name.strip(): icon["properties"]["code"] for icon in icons for name in icon["properties"]["name"].split(",")}


def outline(font, code):
    glyphs, name = font.getGlyphSet(), font.getBestCmap()[code]
    bounds = BoundsPen(glyphs)
    glyphs[name].draw(bounds)
    left, bottom, right, top = bounds.bounds
    scale = EM / font["head"].unitsPerEm
    pen = TTGlyphPen(None)
    shift = (EM / 2 - (left + right) / 2 * scale, EM / 2 - (bottom + top) / 2 * scale)
    glyphs[name].draw(TransformPen(pen, (scale, 0, 0, scale, *shift)))
    return pen.glyph()


def main(source, target, table):
    folder = Path(source)
    fonts = {weight: TTFont(folder / weight / file) for weight, file in FILES.items()}
    codes = {weight: codepoints(folder, weight) for weight in FILES}
    glyphs, cmap = {".notdef": TTGlyphPen(None).glyph()}, {}
    rows = []
    for at, (name, (weight, icon)) in enumerate(ICONS.items()):
        full = icon if weight == "regular" else f"{icon}-{weight}"
        code = codes[weight].get(full, codes[weight].get(icon))
        glyph = f"icon{at}"
        glyphs[glyph] = outline(fonts[weight], code)
        cmap[FIRST + at] = glyph
        rows.append(f'        "{name}" => "\\u{{{FIRST + at:X}}}"')
    build = FontBuilder(EM, isTTF=True)
    build.setupGlyphOrder(list(glyphs))
    build.setupCharacterMap(cmap)
    build.setupGlyf(glyphs)
    build.setupHorizontalMetrics({name: (EM, 0) for name in glyphs})
    build.setupHorizontalHeader(ascent=EM, descent=0)
    build.setupNameTable({"familyName": "infinitZoom Icons", "styleName": "Regular"})
    build.setupOS2(sTypoAscender=EM, sTypoDescender=0, usWinAscent=EM, usWinDescent=0)
    build.setupPost()
    build.save(target)
    lines = "\n".join(rows)
    Path(table).write_text(
        "namespace infinitzoom.icons\n\npub fn glyph(name: str) -> str {\n    match name {\n"
        + lines
        + '\n        _ => ""\n    }\n}\n'
    )


main(*sys.argv[1:])
