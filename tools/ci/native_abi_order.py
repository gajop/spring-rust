#!/usr/bin/env python3
"""Native modules index the API tables by position, and the host accepts any module of an older
minor version, so a table may only grow at its end. This check compares every table in
rts/NativeInterface (each `struct ...Api` and `struct NativeInterface`) with the recorded layout
in tools/ci/native-abi.txt: each recorded table must be a prefix of the current one, and no table
may disappear.

A module tells by the API's version which calls a host has, so two hosts of one version must have
the same tables. The record's `version` line holds the version with a digest of the tables it was
recorded with: tables that grew need a higher version, and so do two branches that each added calls
under the same one, once they are merged, whichever of their two `version` lines the merge kept.
(A record put back to that of an older version cannot tell; take the branch's one that landed.)

  tools/ci/native_abi_order.py            check
  tools/ci/native_abi_order.py --update   record the current layout (after a check passes)
"""

from __future__ import annotations

import argparse
import hashlib
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HEADERS = [ROOT / "rts/NativeInterface/NativeInterface.h", *sorted((ROOT / "rts/NativeInterface/api").glob("*.h"))]
RECORD = ROOT / "tools/ci/native-abi.txt"

COMMON = ROOT / "rts/NativeInterface/api/Common.h"

VERSION = re.compile(r"^#define\s+NATIVE_API_CURRENT_VERSION\s+NATIVE_API_VERSION\((\d+),\s*(\d+),\s*(\d+)\)", re.M)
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


def api_version(header: Path) -> tuple[int, ...]:
    found = VERSION.search(header.read_text(encoding="utf-8"))
    if not found:
        raise SystemExit(f"native_abi_order: no NATIVE_API_CURRENT_VERSION in {header}")
    return tuple(int(part) for part in found.groups())


def digest(layout: dict[str, list[str]]) -> str:
    text = "\n".join(f"{name}: {' '.join(fields)}" for name, fields in sorted(layout.items()))
    return hashlib.sha256(text.encode()).hexdigest()[:16]


def dotted(version: tuple[int, ...]) -> str:
    return ".".join(map(str, version))


Stamp = tuple[tuple[int, ...], str]


def read_record(text: str) -> tuple[dict[str, list[str]], list[Stamp]]:
    """The recorded tables and `version` lines: one, or two where a merge kept both."""
    recorded: dict[str, list[str]] = {}
    stamps: list[Stamp] = []
    for line in text.splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        name, _, fields = line.partition(":")
        if name == "version":
            version, tables_digest = fields.split()
            stamps.append((tuple(int(part) for part in version.split(".")), tables_digest))
        else:
            recorded[name.strip()] = fields.split()
    return recorded, stamps


def record_text(version: tuple[int, ...], current: dict[str, list[str]]) -> str:
    lines = [
        "# Native API table layouts, in slot order (tools/ci/native_abi_order.py --update).",
        f"version: {dotted(version)} {digest(current)}",
    ]
    lines += [f"{name}: {' '.join(fields)}" for name, fields in sorted(current.items())]
    return "\n".join(lines) + "\n"


def version_problem(stamps: list[Stamp], version: tuple[int, ...], current: dict[str, list[str]]) -> str | None:
    """What is wrong with the API's version, given those recorded: a version's tables never change."""
    if not stamps:
        return f"{RECORD.name} has no version line: take the file from the branch this one lands on"
    now = digest(current)
    for was, tables_digest in stamps:
        if version < was:
            return f"the API's version went back from {dotted(was)} to {dotted(version)}"
        if version == was and tables_digest != now:
            return (
                f"version {dotted(version)} was recorded with other tables: raise NATIVE_API_CURRENT_VERSION "
                f"({COMMON.name}) and record with --update. If only this branch has {dotted(version)}, take "
                f"{RECORD.name} from the branch it lands on and record again"
            )
    return None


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
    version = api_version(COMMON)
    recorded, stamps = read_record(RECORD.read_text(encoding="utf-8")) if RECORD.exists() else ({}, None)
    found = problems(recorded, current)
    if stamps is not None and (wrong := version_problem(stamps, version, current)):
        found.append(wrong)
    wanted = record_text(version, current)
    if not found and not args.update and (not RECORD.exists() or RECORD.read_text(encoding="utf-8") != wanted):
        found.append(f"{RECORD.name} does not record version {dotted(version)} and its tables: run with --update")
    for problem in found:
        print(f"native_abi_order: {problem}", file=sys.stderr)
    if found:
        return 1
    if args.update:
        RECORD.write_text(wanted, encoding="utf-8")
        print(f"native_abi_order: recorded {len(current)} tables of version {dotted(version)}")
    else:
        print(f"native_abi_order: OK, {len(current)} tables of version {dotted(version)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
