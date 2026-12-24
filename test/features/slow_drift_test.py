#!/usr/bin/env python3
"""A slowly drifting feature keeps its speed wherever it is on the map.

    test/features/slow_drift_test.py --engine INSTALL

Starts spring-headless on a blank 32,768 elmo map with a game of one feature type, written to a
temporary directory. Features drift at up to a few elmos a frame, near the map's origin and far from
it. Those under move control must have moved by their speed and still report it; those coasting
against the engine's drag must go as far as the same one near the origin. A comparison with a
tolerance relative to the coordinate took the far ones for still, and stopped them.
"""

import argparse
import re
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SIZE = 64  # the map's length, in 512 elmo squares

RULES = """
local FRAMES = 30
local cases, coasting, bad = {}, {}, 0
function GameFrame(n)
	if n == 1 then
		for _, x in ipairs({1000, 26000, 32000}) do
			for _, speed in ipairs({0.3, 2.5}) do
				local f = Spring.CreateFeature("drifter", x, 500, 500 + 200 * #cases, 0)
				Spring.SetFeatureMoveCtrl(f, true, speed, 0, 0, 0, 0, 0)
				cases[#cases + 1] = {id = f, x = x, speed = speed}
			end
			local f = Spring.CreateFeature("drifter", x, 500, 1900, 0)
			Spring.SetFeatureMoveCtrl(f, false, 1, 0, 1, 1, 1, 1, 1, 0, 1)
			Spring.SetFeatureVelocity(f, 2, 0, 0)
			coasting[#coasting + 1] = {id = f, x = x}
		end
	elseif n == 1 + FRAMES then
		for _, c in ipairs(cases) do
			local x = Spring.GetFeaturePosition(c.id)
			local vx = Spring.GetFeatureVelocity(c.id)
			local ok = math.abs(x - c.x - c.speed * FRAMES) < c.speed * 1.5 and math.abs(vx - c.speed) < 0.01
			if not ok then bad = bad + 1 end
			Spring.Echo(string.format("[slow-drift] %s from %d at %.1f a frame: moved %.1f, speed %.2f",
				ok and "ok" or "WRONG", c.x, c.speed, x - c.x, vx))
		end
		local near
		for _, c in ipairs(coasting) do
			local moved = Spring.GetFeaturePosition(c.id) - c.x
			near = near or moved
			local ok = near > FRAMES and math.abs(moved - near) < 0.5
			if not ok then bad = bad + 1 end
			Spring.Echo(string.format("[slow-drift] %s coasting from %d: moved %.1f, near the origin %.1f",
				ok and "ok" or "WRONG", c.x, moved, near))
		end
		Spring.Echo(bad == 0 and "[slow-drift] PASS" or "[slow-drift] FAIL")
	end
end
"""


def write_game(game: Path) -> None:
    (game / "LuaRules").mkdir(parents=True)
    (game / "features").mkdir()
    (game / "units").mkdir()
    (game / "modinfo.lua").write_text(
        'return { name = "Slow Drift", shortName = "SD", version = "1", game = "Slow Drift",'
        ' shortGame = "SD", modtype = 1, depend = { "Spring content v1" } }\n'
    )
    (game / "features/drifter.lua").write_text(
        'return { drifter = { description = "drifter", blocking = false, damage = 1000,'
        ' metal = 1, mass = 100, footprintX = 1, footprintZ = 1, object = "fir_tree_small.s3o" } }\n'
    )
    (game / "units/none.lua").write_text(
        'return { none = { name = "none", description = "none", maxDamage = 100,'
        ' buildCostMetal = 1, buildCostEnergy = 1, buildTime = 1, footprintX = 1, footprintZ = 1,'
        ' objectName = "fir_tree_small.s3o" } }\n'
    )
    (game / "LuaRules/main.lua").write_text(RULES)
    (game / "LuaRules/draw.lua").write_text("-- the engine refuses rules without an unsynced half\n")


SCRIPT = """[GAME]
{
	IsHost=1; OnlyLocal=1; HostIP=localhost; HostPort=0;
	MyPlayerName=Drift; MyPlayerNum=0;
	MapName=slow_drift_blank; InitBlank=1; GameType=Slow Drift 1;
	StartPosType=0; FixedRNGSeed=1; RecordDemo=0; GameStartDelay=0;
	MinSpeed=20; MaxSpeed=20;
	NumPlayers=1; NumTeams=1; NumAllyTeams=1;
	[MAPOPTIONS] { blank_map_x=%d; blank_map_y=4; blank_map_height=0; }
	[PLAYER0] { Name=Drift; Team=0; Spectator=0; }
	[TEAM0] { TeamLeader=0; AllyTeam=0; }
	[ALLYTEAM0] { NumAllies=0; }
}
"""


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    parser.add_argument("--engine", type=Path, default=REPO / "build-amd64-linux/install")
    parser.add_argument("--timeout", type=float, default=120)
    args = parser.parse_args()
    engine = args.engine.resolve()
    with tempfile.TemporaryDirectory(prefix="slow-drift-") as temporary:
        write = Path(temporary) / "write"
        write_game(write / "games/slow-drift.sdd")
        script = Path(temporary) / "script.txt"
        script.write_text(SCRIPT % SIZE)
        process = subprocess.Popen(
            [str(engine / "spring-headless"), "--isolation", "--write-dir", str(write), str(script)],
            cwd=engine, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace",
        )
        lines = []
        timer = threading.Timer(args.timeout, process.kill)
        timer.start()
        try:
            for line in process.stdout:
                lines.append(line.rstrip())
                if "[slow-drift] PASS" in line or "[slow-drift] FAIL" in line:
                    break
        finally:
            timer.cancel()
            process.kill()
            process.wait()
    result = [re.sub(r"^.*\[slow-drift\] ", "", line) for line in lines if "[slow-drift]" in line]
    print("\n".join(result))
    if not result:
        print("\n".join(line for line in lines if re.search("error|LuaRules", line, re.I)))
    return 0 if result and result[-1] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
