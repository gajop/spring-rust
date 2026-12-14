#!/usr/bin/env python3
"""Refuse writes the unit change log would not see.

The change log (rts/Sim/Units/UnitChangeLog.h) is told of a change by the setter that makes
it: CUnit::SetFireState/SetMoveState, CWeapon::SetReloadStatus/SetAngleGood, the cloak update,
the command queue's changing members. A write that goes round them (a plain assignment of a
tracked field, a const_cast to a queued command or a queue) is a change no synced reader
hears of, and a local write of synced state where the caller is unsynced. This lists every
such write in rts/ outside the setters themselves; exit 1 if there is one.
"""

import pathlib
import re
import sys

# the checkout (or another tree holding rts/, as the first argument)
ROOT = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path(__file__).resolve().parents[2]
FIELDS = ("fireState", "moveState", "isCloaked", "reloadStatus", "angleGood")
FIELD = "|".join(FIELDS)
OP = r"(?:=(?!=)|\+\+|--|[-+*/|&^]=)"
# a write: [receiver -> or .] field op, or ++/-- [receiver -> or .] field
WRITE = re.compile(
    rf"(?:(?P<recv>[\w\]\)]+)\s*(?:->|\.)\s*)?\b(?P<field>{FIELD})\s*{OP}"
    rf"|(?:\+\+|--)\s*\(?\s*(?:(?P<recv2>\w+)\s*(?:->|\.)\s*)?\b(?P<field2>{FIELD})\b"
)
# receivers that are other structs' fields of the same name (commands, snapshots, results)
OTHER_STRUCTS = {"cmd", "us", "result", "states", "snap", "ws", "weaponSnap"}
# a declaration with a default (`int fireState = 0;`) is no write
DECLARATION = re.compile(rf"\b(?:int|bool|float|std::u?int\d+_t)\s+(?:{FIELD})\s*=")
# where a bare (receiver-less) write is the setter or initialises what the log sees created
BARE_ALLOWED = {
    "rts/Sim/Units/Unit.cpp": (
        "fireState = FIRESTATE_FIREATWILL;",  # constructor, before the unit has an id
        "moveState = MOVESTATE_MANEUVER;",
        "fireState = state;",  # SetFireState
        "moveState = state;",  # SetMoveState
        "isCloaked = newCloak;",  # SlowUpdateCloak, marked after
        "isCloaked = false;",  # ScriptDecloak, marked after
        "isCloaked = true;",  # ScriptCloak (#if 0)
    ),
    "rts/Sim/Weapons/Weapon.cpp": ("angleGood = good;", "reloadStatus = frame;"),
    "rts/Sim/Units/UnitDef.cpp": ("fireState =", "moveState ="),  # UnitDef's own fields
}
CONST_CASTS = re.compile(r"const_cast\s*<\s*(?:const\s+)?(?:Command|CCommandQueue)\b")
# CCommandAI::ExecuteStateCommand's caller hands it an incoming order, not a queued one
CONST_CAST_ALLOWED = {"rts/Sim/Units/CommandAI/CommandAI.cpp": ("Command& cc = const_cast<Command&>(c);",)}


def code(line: str) -> str:
    return line.split("//", 1)[0]


def main() -> int:
    bad = []
    for path in sorted((ROOT / "rts").rglob("*")):
        if path.suffix not in (".cpp", ".h", ".hpp", ".inl") or "/lib/" in path.as_posix():
            continue
        rel = path.relative_to(ROOT).as_posix()
        try:
            lines = path.read_text(errors="replace").splitlines()
        except OSError:
            continue
        for number, raw in enumerate(lines, 1):
            line = code(raw)
            stripped = line.strip()
            if CONST_CASTS.search(line) and stripped not in CONST_CAST_ALLOWED.get(rel, ()):
                bad.append(f"{rel}:{number}: const_cast of a command or queue: {stripped}")
            if DECLARATION.search(line):
                continue
            for match in WRITE.finditer(line):
                receiver = match.group("recv") or match.group("recv2")
                if receiver is not None:
                    if receiver in OTHER_STRUCTS:
                        continue
                elif any(stripped.startswith(allowed) for allowed in BARE_ALLOWED.get(rel, ())):
                    continue
                field = match.group("field") or match.group("field2")
                bad.append(f"{rel}:{number}: {field} written past its setter: {stripped}")
    for entry in bad:
        print(entry)
    print(f"change-log writes: {len(bad)} past their setters")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
