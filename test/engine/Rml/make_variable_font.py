#!/usr/bin/env python3
# This file is part of the Spring engine (GPL v2 or later), see LICENSE.html
"""Writes variable.ttf beside this file, the variable font TestFontEngineSelect.cpp loads: family
"Variable", one letter A (a box), a weight axis from 400 to 700 and two named instances. The box
and its advance are 500 units at weight 400 and 1000 at 700."""

import struct
from pathlib import Path

NARROW, WIDE, HEIGHT = 500, 1000, 700


def fixed(value):
    return struct.pack(">i", int(value * 65536))


box = struct.pack(">hhhhh", 1, 0, 0, NARROW, HEIGHT) + struct.pack(">HH", 3, 0)
box += bytes([1, 1, 1, 1])  # on the curve, each coordinate two bytes
box += struct.pack(">hhhh", 0, 0, NARROW, 0) + struct.pack(">hhhh", 0, HEIGHT, 0, -HEIGHT)
box += b"\0" * (-len(box) % 4)
names = ["Variable", "Regular", "Bold"]  # name ids 1, 2 and 256
strings = [name.encode("utf-16-be") for name in names]
records, storage = b"", b""
for name_id, text in zip((1, 2, 256), strings):
    records += struct.pack(">HHHHHH", 3, 1, 0x409, name_id, len(text), len(storage))
    storage += text
cmap = struct.pack(">HHHHHHH", 4, 32, 0, 4, 4, 1, 0)  # two segments: A, and the end
cmap += struct.pack(">HH", 0x41, 0xFFFF) + struct.pack(">H", 0)
cmap += struct.pack(">HH", 0x41, 0xFFFF) + struct.pack(">HH", 0x10000 - 0x40, 1)
cmap += struct.pack(">HH", 0, 0)
# The four corners, then the phantom points of the origin, the advance, the top and the bottom.
delta = WIDE - NARROW
moves = bytes([0x40 | 7]) + struct.pack(">8h", 0, 0, delta, delta, 0, delta, 0, 0) + bytes([0x80 | 7])
variation = b"\0" + moves  # every point
glyph = struct.pack(">HHHHh", 1, 10, len(variation), 0x8000 | 0x2000, 1 << 14) + variation
glyph += b"\0" * (len(glyph) % 2)
# The advances again: FreeType before 2.9 takes unscaled ones from here only.
regions = struct.pack(">HH", 1, 1) + struct.pack(">3h", 0, 1 << 14, 1 << 14)
advances = struct.pack(">HHHH", 2, 1, 1, 0) + struct.pack(">2h", delta, delta)
store = struct.pack(">HIHI", 1, 12, 1, 12 + len(regions)) + regions + advances

tables = {
    "HVAR": struct.pack(">HHIIII", 1, 0, 20, 0, 0, 0) + store,
    "OS/2": struct.pack(">HhHHH", 4, NARROW, 400, 5, 0) + b"\0" * 86,
    "cmap": struct.pack(">HHHHI", 0, 1, 3, 1, 12) + cmap,
    "fvar": struct.pack(">HHHHHHHH", 1, 0, 16, 2, 1, 20, 2, 8)
    + b"wght" + fixed(400) + fixed(400) + fixed(700) + struct.pack(">HH", 0, 256)
    + struct.pack(">HH", 2, 0) + fixed(400) + struct.pack(">HH", 256, 0) + fixed(700),
    "glyf": box,
    "gvar": struct.pack(">HHHHIHHI", 1, 0, 1, 0, 26, 2, 0, 26)
    + struct.pack(">HHH", 0, 0, len(glyph) // 2) + glyph,
    "head": struct.pack(">IIIIHH", 0x10000, 0x10000, 0, 0x5F0F3CF5, 0, 1000) + b"\0" * 16
    + struct.pack(">hhhhHHhhh", 0, 0, WIDE, HEIGHT, 0, 8, 2, 0, 0),
    "hhea": struct.pack(">Ihhh", 0x10000, 800, -200, 0) + struct.pack(">H", WIDE) + b"\0" * 22
    + struct.pack(">H", 2),
    "hmtx": struct.pack(">HhHh", NARROW, 0, NARROW, 0),
    "loca": struct.pack(">HHH", 0, 0, len(box) // 2),
    "maxp": struct.pack(">IHHH", 0x10000, 2, 4, 1) + b"\0" * 22,
    "name": struct.pack(">HHH", 0, len(names), 6 + len(records)) + records + storage,
}
directory = struct.pack(">IHHHH", 0x10000, len(tables), 128, 3, len(tables) * 16 - 128)
offset = len(directory) + 16 * len(tables)
body = b""
for tag, data in sorted(tables.items()):
    directory += tag.encode() + struct.pack(">III", 0, offset + len(body), len(data))
    body += data + b"\0" * (-len(data) % 4)
Path(__file__).with_name("variable.ttf").write_bytes(directory + body)
