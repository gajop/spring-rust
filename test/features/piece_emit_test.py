#!/usr/bin/env python3
"""A model's pieces answer the same questions after their geometry has left main memory.

    test/features/piece_emit_test.py --engine INSTALL

The engine frees a model's vertices and indices once they are in the GPU's buffers. A piece's emit
point and direction come from its first two vertices, and whether it is empty from its indices, for
as long as the match runs. Starts spring-headless with one feature whose model, written here, has a
piece with a triangle, one with a single vertex and one with none, and asks after the upload.
"""

import argparse
import re
import struct
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

from slow_drift_test import REPO, SCRIPT, write_game

RULES = """
local f
local wanted = {
	mesh  = {503, 505, 507, 1, 2, 2, false},
	point = {500, 520, 500, 4, 5, 6, true},
	none  = {500, 540, 500, 0, 0, 1, true},
}
function GameFrame(n)
	if n == 1 then
		f = Spring.CreateFeature("drifter", 500, 500, 500, 0)
		Spring.SetFeatureMoveCtrl(f, true, 0, 0, 0, 0, 0, 0)
	elseif n == 10 then
		local bad, seen = 0, 0
		for name, piece in pairs(Spring.GetFeaturePieceMap(f)) do
			local want, got = wanted[name], {Spring.GetFeaturePiecePosDir(f, piece)}
			got[7] = Spring.GetFeaturePieceInfo(f, piece).isEmpty
			local ok = got[7] == want[7]
			for i = 1, 6 do ok = ok and math.abs(got[i] - want[i]) < 0.01 end
			seen = seen + 1
			if not ok then bad = bad + 1 end
			Spring.Echo(string.format("[piece-emit] %s %s: from %.1f %.1f %.1f along %.1f %.1f %.1f, empty %s",
				ok and "ok" or "WRONG", name, got[1], got[2], got[3], got[4], got[5], got[6], tostring(got[7])))
		end
		Spring.Echo((bad == 0 and seen == 3) and "[piece-emit] PASS" or "[piece-emit] FAIL")
	end
end
"""


def s3o() -> bytes:
    """Root `mesh` (a triangle) with the children `point` (one vertex) and `none`."""
    pieces = [
        ("mesh", (0, 0, 0), [(3, 5, 7), (4, 7, 9), (9, 5, 7)], [0, 1, 2]),
        ("point", (0, 20, 0), [(4, 5, 6)], []),
        ("none", (0, 40, 0), [], []),
    ]
    head, record = 52, 52
    data, records = bytearray(), []
    at = head + record * len(pieces)

    def put(blob: bytes) -> int:
        place = at + len(data)
        data.extend(blob)
        return place

    for index, (name, offset, vertices, indices) in enumerate(pieces):
        children = [head + record * i for i in (1, 2)] if index == 0 else []
        records.append(struct.pack(
            "<10i3f",
            put(name.encode() + b"\0"), len(children), put(struct.pack(f"<{len(children)}i", *children)),
            len(vertices), put(b"".join(struct.pack("<8f", *v, 0, 1, 0, 0, 0) for v in vertices)), 0,
            0, len(indices), put(struct.pack(f"<{len(indices)}i", *indices)), 0, *offset,
        ))
    texture = put(b"\0")
    header = b"Spring unit\0" + struct.pack("<i5f4i", 0, 10, 10, 0, 5, 0, head, 0, texture, texture)
    return header + b"".join(records) + bytes(data)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    parser.add_argument("--engine", type=Path, default=REPO / "build-amd64-linux/install")
    parser.add_argument("--timeout", type=float, default=60)
    args = parser.parse_args()
    engine = args.engine.resolve()
    with tempfile.TemporaryDirectory(prefix="piece-emit-") as temporary:
        write = Path(temporary) / "write"
        game = write / "games/piece-emit.sdd"
        write_game(game)
        (game / "LuaRules/main.lua").write_text(RULES)
        (game / "objects3d").mkdir()
        (game / "objects3d/pieces.s3o").write_bytes(s3o())
        feature = game / "features/drifter.lua"
        feature.write_text(feature.read_text().replace("fir_tree_small", "pieces"))
        script = Path(temporary) / "script.txt"
        script.write_text(SCRIPT % 4)
        log = Path(temporary) / "log.txt"
        with log.open("w") as out:
            process = subprocess.Popen(
                [str(engine / "spring-headless"), "--isolation", "--write-dir", str(write), str(script)],
                cwd=engine, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace",
            )
            timer = threading.Timer(args.timeout, process.kill)
            timer.start()
            try:
                for line in process.stdout:
                    out.write(line)
                    if re.search(r"\[piece-emit\] (PASS|FAIL)|\[f=0000300\]", line):
                        break
            finally:
                timer.cancel()
                process.kill()
                process.wait()
        lines = log.read_text().splitlines()
    result = [re.sub(r"^.*\[piece-emit\] ", "", line) for line in lines if "[piece-emit]" in line]
    print("\n".join(result))
    if not result:
        print("\n".join(line for line in lines if re.search("error|LuaRules|pieces.s3o", line, re.I)))
    return 0 if result and result[-1] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
