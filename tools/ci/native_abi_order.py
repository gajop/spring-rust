#!/usr/bin/env python3
"""Native modules index the API tables by position, and the host accepts any module of an older
minor version, so a table may only grow at its end. This check compares every table in
rts/NativeInterface (each `struct ...Api` and `struct NativeInterface`) with the recorded layout
in tools/ci/native-abi.txt: each recorded table must be a prefix of the current one, and no table
may disappear.

  tools/ci/native_abi_order.py            check
  tools/ci/native_abi_order.py --update   record the current layout (after a check passes)
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HEADERS = [ROOT / "rts/NativeInterface/NativeInterface.h", *sorted((ROOT / "rts/NativeInterface/api").glob("*.h"))]
RECORD = ROOT / "tools/ci/native-abi.txt"

TABLE = re.compile(r"^struct\s+(\w+Api|NativeInterface)\s*\{(.*?)^\};", re.S | re.M)
FUNCTION = re.compile(r"\(\s*\*\s*(\w+)\s*\)\s*\(")
POINTER = re.compile(r"^\s*const\s+\w+\s*\*\s*(\w+)\s*;")


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def tables(headers: list[Path]) -> dict[str, list[str]]:
    found: dict[str, list[str]] = {}
    for header in headers:
        for match in TABLE.finditer(strip_comments(header.read_text(encoding="utf-8"))):
            name, body = match.groups()
            fields = []
            for line in body.split(";"):
                line = line + ";"
                if function := FUNCTION.search(line):
                    fields.append(function.group(1))
                elif pointer := POINTER.search(line):
                    fields.append(pointer.group(1))
            found[name] = fields
    return found


def read_record(path: Path) -> dict[str, list[str]]:
    recorded: dict[str, list[str]] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        name, _, fields = line.partition(":")
        recorded[name.strip()] = fields.split()
    return recorded


def write_record(path: Path, current: dict[str, list[str]]) -> None:
    lines = ["# Native API table layouts, in slot order (tools/ci/native_abi_order.py --update)."]
    lines += [f"{name}: {' '.join(fields)}" for name, fields in sorted(current.items())]
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def problems(recorded: dict[str, list[str]], current: dict[str, list[str]]) -> list[str]:
    found = []
    for name, fields in recorded.items():
        now = current.get(name)
        if now is None:
            found.append(f"{name}: the table is gone")
            continue
        for slot, (was, is_) in enumerate(zip(fields, now)):
            if was != is_:
                found.append(f"{name}: slot {slot} was {was}, is now {is_} (add entries at the end)")
                break
        else:
            if len(now) < len(fields):
                found.append(f"{name}: {len(fields) - len(now)} entries removed from the end")
    return found


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--update", action="store_true", help="record the current layout")
    args = parser.parse_args()
    current = tables(HEADERS)
    if not current:
        print("native_abi_order: no tables found", file=sys.stderr)
        return 1
    recorded = read_record(RECORD) if RECORD.exists() else {}
    found = problems(recorded, current)
    for problem in found:
        print(f"native_abi_order: {problem}", file=sys.stderr)
    if found:
        return 1
    grown = sorted(name for name in current if current[name] != recorded.get(name))
    if args.update:
        write_record(RECORD, current)
        print(f"native_abi_order: recorded {len(current)} tables")
    elif grown:
        print(f"native_abi_order: OK; grown or new, record with --update: {', '.join(grown)}")
    else:
        print(f"native_abi_order: OK, {len(current)} tables")
    return 0


if __name__ == "__main__":
    sys.exit(main())
