#!/usr/bin/env python3
"""Regenerate the bundled Mode 7 TrueType font. Requires fontTools."""

from pathlib import Path
from struct import iter_unpack

from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

# BeebEm stores 16 bits per scanline, draws 12 pixels, and prepends two blank rows.
CELL_WIDTH = 12
CELL_HEIGHT = 20
STORED_ROWS = 18
FIRST_SLOT = 32
SLOT_COUNT = 96
PIXEL_WIDTH = 50
PIXEL_HEIGHT = 55
GLYPH_ASCENT = 16 * PIXEL_HEIGHT
# Match the editor's normal line spacing without widening the Mode 7 columns.
ASCENT = 960
DESCENT = 240

# Translate UK Teletext character positions to the Unicode characters they draw.
MODE7_CHARACTERS = {
    0x23: "£",
    0x5B: "←",
    0x5C: "½",
    0x5D: "→",
    0x5E: "↑",
    0x5F: "#",
    0x60: "—",
    0x7B: "¼",
    0x7C: "‖",
    0x7D: "¾",
    0x7E: "÷",
    0x7F: "█",
}

# Supply the missing ASCII punctuation on the same grid. Each design is
# 5 × 7 before doubling, with the same two-column left margin as the source.
ASCII_PUNCTUATION = {
    "[": ("..###", "..#..", "..#..", "..#..", "..#..", "..#..", "..###"),
    "\\": ("#....", "#....", ".#...", "..#..", "...#.", "....#", "....#"),
    "]": ("###..", "..#..", "..#..", "..#..", "..#..", "..#..", "###.."),
    "^": ("..#..", ".#.#.", "#...#", ".....", ".....", ".....", "....."),
    "_": (".....", ".....", ".....", ".....", ".....", ".....", "#####"),
    "`": (".#...", "..#..", ".....", ".....", ".....", ".....", "....."),
    "{": ("...##", "..#..", "..#..", ".##..", "..#..", "..#..", "...##"),
    "|": ("..#..", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.."),
    "}": ("##...", "..#..", "..#..", "..##.", "..#..", "..#..", "##..."),
    "~": (".....", ".....", ".#..#", "#.#.#", "#..#.", ".....", "....."),
}


def read_bitmap(path: Path) -> dict[int, tuple[int, ...]]:
    """Read the raw UK Mode 7 slots and map them to Unicode."""
    data = path.read_bytes()
    if len(data) != SLOT_COUNT * STORED_ROWS * 2:
        raise ValueError("Expected 96 Mode 7 glyphs with 18 two-byte scanlines each.")
    rows = [row for (row,) in iter_unpack("<H", data)]
    cells = {}
    for index in range(SLOT_COUNT):
        slot = FIRST_SLOT + index
        character = MODE7_CHARACTERS.get(slot, chr(slot))
        first = index * STORED_ROWS
        cells[ord(character)] = (0, 0, *rows[first:first + STORED_ROWS])
    return cells


def punctuation_cell(design: tuple[str, ...]) -> tuple[int, ...]:
    """Expand one ASCII punctuation design to the emulator's cell size."""
    rows = [0, 0]
    if len(design) != 7 or any(len(row) != 5 for row in design):
        raise ValueError("ASCII punctuation designs must be 5 × 7.")
    for row in design:
        mask = int("".join("11" if pixel == "#" else "00" for pixel in row), 2)
        rows.extend((mask, mask))
    return (*rows, *(0 for _ in range(CELL_HEIGHT - len(rows))))


# Ordered edge pairs for marching squares, with foreground on the right.
# Edges are top, right, bottom, left. Diagonally touching pixels keep separate
# contours in the two ambiguous cases.
CONTOUR_EDGES = (
    (), ((0, 3),), ((1, 0),), ((1, 3),),
    ((2, 1),), ((0, 3), (2, 1)), ((2, 0),), ((2, 3),),
    ((3, 2),), ((0, 2),), ((1, 0), (3, 2)), ((1, 2),),
    ((3, 1),), ((0, 1),), ((3, 0),), (),
)


def trace_edges(rows: tuple[int, ...]) -> dict:
    """Connect half-pixel edge crossings around the bitmap's foreground."""
    def pixel(x, y):
        return int(0 <= y < CELL_HEIGHT and 0 <= x < CELL_WIDTH and
                   bool(rows[y] & (1 << (CELL_WIDTH - 1 - x))))

    edges = {}
    for y in range(-1, CELL_HEIGHT):
        for x in range(-1, CELL_WIDTH):
            pattern = (pixel(x, y) | (pixel(x + 1, y) << 1) |
                       (pixel(x + 1, y + 1) << 2) | (pixel(x, y + 1) << 3))
            points = ((2 * x + 2, 2 * y + 1), (2 * x + 3, 2 * y + 2),
                      (2 * x + 2, 2 * y + 3), (2 * x + 1, 2 * y + 2))
            for start, end in CONTOUR_EDGES[pattern]:
                edges[points[start]] = points[end]
    return edges


def contour_corners(points: list) -> list:
    """Drop intermediate points from straight edges without changing shape."""
    corners = []
    for i, point in enumerate(points):
        previous = points[i - 1]
        following = points[(i + 1) % len(points)]
        dx, dy = point[0] - previous[0], point[1] - previous[1]
        if dx * (following[1] - point[1]) != dy * (following[0] - point[0]):
            corners.append(point)
    return corners


def build_glyph(rows: tuple[int, ...]):
    """Write connected, slightly bevelled outlines and keep the Mode 7 advance."""
    pen = TTGlyphPen(None)
    edges = trace_edges(rows)
    bearing = min((x * PIXEL_WIDTH // 2 for x, _ in edges), default=0)
    while edges:
        start = next(iter(edges))
        points = [start]
        end = edges.pop(start)
        while end != start:
            points.append(end)
            end = edges.pop(end)

        # TrueType uses a bottom-up coordinate system.
        corners = [(x * PIXEL_WIDTH // 2, GLYPH_ASCENT - y * PIXEL_HEIGHT // 2)
                   for x, y in contour_corners(points)]
        pen.moveTo(corners[0])
        for point in corners[1:]:
            pen.lineTo(point)
        pen.closePath()
    return pen.glyph(), (CELL_WIDTH * PIXEL_WIDTH, bearing)


def main() -> None:
    """Write the checked-in font from the source bitmap and ASCII additions."""
    assets = Path(__file__).resolve().parents[1] / "assets"
    cells = read_bitmap(assets / "Teletext.fnt")
    for character, design in ASCII_PUNCTUATION.items():
        cells[ord(character)] = punctuation_cell(design)
    cells[0xA0] = cells[0x20]
    assert set(range(32, 127)) <= cells.keys()

    cmap = {codepoint: f"uni{codepoint:04X}" for codepoint in sorted(cells)}
    glyphs = {}
    metrics = {}
    glyphs[".notdef"], metrics[".notdef"] = build_glyph((0,) * CELL_HEIGHT)
    for codepoint, name in cmap.items():
        glyphs[name], metrics[name] = build_glyph(cells[codepoint])

    builder = FontBuilder(1000, isTTF=True)
    builder.setupGlyphOrder([".notdef", *cmap.values()])
    builder.setupCharacterMap(cmap)
    builder.setupGlyf(glyphs)
    builder.setupHorizontalMetrics(metrics)
    builder.setupHorizontalHeader(ascent=ASCENT, descent=-DESCENT)
    builder.setupNameTable({
        "familyName": "TarboEdit Mode 7",
        "styleName": "Regular",
        "uniqueFontIdentifier": "TarboEdit Mode 7 Regular 1.2",
        "fullName": "TarboEdit Mode 7 Regular",
        "psName": "TarboEditMode7-Regular",
        "version": "Version 1.2",
        "licenseDescription": (
            "TarboEdit adaptation: GNU GPL version 3 or later. "
            "Underlying BeebEm bitmap retains its upstream terms. See Mode7.txt."
        ),
        "licenseInfoURL": "https://www.gnu.org/licenses/gpl-3.0.html",
    })
    builder.setupOS2(
        sTypoAscender=ASCENT, sTypoDescender=-DESCENT, sTypoLineGap=0,
        usWinAscent=ASCENT, usWinDescent=DESCENT, fsSelection=0xC0, version=4,
    )
    builder.setupPost(isFixedPitch=1)
    # Keep regeneration deterministic.
    builder.font.recalcTimestamp = False
    builder.font["head"].fontRevision = 1.2
    builder.font["head"].created = builder.font["head"].modified = 3_880_000_000
    builder.save(assets / "mode7-smooth.ttf")


if __name__ == "__main__":
    main()
