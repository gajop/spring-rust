#!/usr/bin/env python3
"""Refuse writes the unit change log would not see.

The change log (rts/Sim/Units/UnitChangeLog.h) is told of a change by the setter that makes
it: CUnit::SetFireState/SetMoveState, CWeapon::SetReloadStatus/SetAngleGood, the cloak update,
the command queue's changing members. A write that goes round them (an assignment, compound
assignment or increment of a tracked field, a const_cast to a queued command or a queue) is a
change no synced reader hears of, and a local write of synced state where the caller is
unsynced. This lists every such write in rts/ (outside rts/lib) that is not in the function
allowed to make it; exit 1 if there is one.

How it reads the source: comments, string and character literals are dropped, then the code
is split into tokens, so a write may span lines (`u->fireState` and `= 2;` on two lines) and
sit in parentheses (`(w->reloadStatus)++`, `++(u->angleGood)`). Braces give each token its
enclosing named function (`CUnit::SetFireState`, an inline member of a class qualified by
the class); an exemption names the file, the function and the field, so the setter may write
its own field and nothing else, and no other function in the file may.

Limits (a write this does not see):
- through a pointer or reference to the field (`int& s = u->fireState; s = 2;`,
  `Set(&u->fireState)`), through memcpy/memset or a whole-struct copy;
- through a receiver named like another struct's (OTHER_STRUCTS: `cmd`, `us`, `result`, ...):
  the field name alone decides, not the type;
- in a macro body (scanned, but attributed to no function, so never exempt) or code the
  preprocessor would join differently (`#if` branches are all read; an unbalanced brace in
  one can shift a later function's attribution: a shifted exemption shows as a new finding).
"""

from __future__ import annotations

import pathlib
import re
import sys
from dataclasses import dataclass

FIELDS = frozenset(("fireState", "moveState", "isCloaked", "reloadStatus", "angleGood"))
ASSIGN = frozenset(("=", "+=", "-=", "*=", "/=", "%=", "|=", "&=", "^=", "<<=", ">>="))
STEP = frozenset(("++", "--"))
# receivers that are other structs' fields of the same name (commands, snapshots, results)
OTHER_STRUCTS = frozenset(("cmd", "us", "result", "states", "snap", "ws", "weaponSnap"))
# a declaration with a default (`int fireState = 0;`) is no write
TYPES = frozenset(("int", "bool", "float", "int32_t", "uint32_t", "int64_t", "uint8_t", "auto"))
# (file, function, field): the functions that may write a field directly
ALLOWED = frozenset(
    (
        ("rts/Sim/Units/Unit.cpp", "CUnit::CUnit", "fireState"),  # before the unit has an id
        ("rts/Sim/Units/Unit.cpp", "CUnit::CUnit", "moveState"),
        ("rts/Sim/Units/Unit.cpp", "CUnit::SetFireState", "fireState"),
        ("rts/Sim/Units/Unit.cpp", "CUnit::SetMoveState", "moveState"),
        ("rts/Sim/Units/Unit.cpp", "CUnit::SlowUpdateCloak", "isCloaked"),  # marked after
        ("rts/Sim/Units/Unit.cpp", "CUnit::ScriptDecloak", "isCloaked"),
        ("rts/Sim/Units/Unit.cpp", "CUnit::ScriptCloak", "isCloaked"),
        ("rts/Sim/Weapons/Weapon.cpp", "CWeapon::SetAngleGood", "angleGood"),
        ("rts/Sim/Weapons/Weapon.cpp", "CWeapon::SetReloadStatus", "reloadStatus"),
        # a stunned frame in the parallel unit pass; CUnitHandler::UpdateUnits marks after it
        ("rts/Sim/Weapons/Weapon.cpp", "CWeapon::HoldReloadUnmarked", "reloadStatus"),
        # UnitDef's own fields of the same names
        ("rts/Sim/Units/UnitDef.cpp", "UnitDef::UnitDef", "fireState"),
        ("rts/Sim/Units/UnitDef.cpp", "UnitDef::UnitDef", "moveState"),
    )
)
CONST_CAST_TYPES = frozenset(("Command", "CCommandQueue"))
# CCommandAI::AllowedCommand hands AdjustGroundAttackCommand an incoming order, before it is
# queued
CONST_CAST_ALLOWED = frozenset((("rts/Sim/Units/CommandAI/CommandAI.cpp", "AdjustGroundAttackCommand"),))

TOKEN = re.compile(r"[A-Za-z_]\w*|\d[\w.]*|->|::|\+\+|--|<<=|>>=|[-+*/%|&^!=<>]=|&&|\|\||<<|>>|\S")


@dataclass(frozen=True)
class Token:
    text: str
    line: int


def digit_separator(source: str, i: int) -> bool:
    """Whether the apostrophe at `i` separates digits: inside a preprocessing number, a token
    that starts with a digit or with a dot and a digit (`1'000`, `.1'25f`)."""
    j = i
    while j > 0 and (source[j - 1].isalnum() or source[j - 1] in "_.'"):
        j -= 1
    number = source[j].isdigit() or (source[j] == "." and j + 1 < i and source[j + 1].isdigit())
    return j < i and number and i + 1 < len(source) and source[i + 1].isalnum()


def strip(source: str) -> tuple[str, list[tuple[int, str]]]:
    """Code without comments and literals (newlines kept), and the preprocessor lines apart."""
    out = []
    i, n = 0, len(source)
    while i < n:
        c = source[i]
        if source.startswith("//", i):
            j = source.find("\n", i)
            i = n if j < 0 else j
        elif source.startswith("/*", i):
            j = source.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append("\n" * source.count("\n", i, j))
            i = j
        elif c == "R" and source.startswith('R"', i):
            m = re.match(r'R"([^(\s]*)\(', source[i:])
            if m:
                end = source.find(")" + m.group(1) + '"', i)
                end = n if end < 0 else end + len(m.group(1)) + 2
                out.append(' ""' + "\n" * source.count("\n", i, end))
                i = end
            else:
                out.append(c)
                i += 1
        elif c == "'" and digit_separator(source, i):
            # 1'000, 0xFF'FF: part of the number (a character literal never follows a digit)
            out.append(c)
            i += 1
        elif c in "\"'":
            j = i + 1
            while j < n and source[j] != c and source[j] != "\n":
                j += 2 if source[j] == "\\" else 1
            out.append(" 0 ")
            # an unterminated spelling ends at the line's end: the newline stays (line numbers)
            i = j + 1 if j < n and source[j] == c else j
        else:
            out.append(c)
            i += 1
    code = "".join(out)
    # preprocessor directives (with continuations) leave the brace structure
    lines = code.split("\n")
    directives: list[tuple[int, str]] = []
    k = 0
    while k < len(lines):
        if lines[k].lstrip().startswith("#"):
            start, text = k, []
            while True:
                text.append(lines[k].rstrip("\\"))
                cont = lines[k].endswith("\\")
                lines[k] = ""
                if not cont or k + 1 >= len(lines):
                    break
                k += 1
            directives.append((start + 1, " ".join(text)))
        k += 1
    return "\n".join(lines), directives


def tokens(code: str, first_line: int = 1) -> list[Token]:
    out = []
    line = first_line
    pos = 0
    for m in TOKEN.finditer(code):
        line += code.count("\n", pos, m.start())
        pos = m.start()
        out.append(Token(m.group(), line))
    return out


IDENT = re.compile(r"[A-Za-z_]\w*")
NOT_FUNCTIONS = frozenset(("if", "for", "while", "switch", "catch", "return", "sizeof", "decltype"))


def qualified_name(header: list[Token]) -> str | None:
    """The function a header (tokens before its `{`) defines, or None if it is no function."""
    depth = 0
    for k, tok in enumerate(header):
        if tok.text == "=" and depth == 0:
            return None  # an initialiser, not a body
        if tok.text == "(" and depth == 0:
            # the name chain before the first top-level parenthesis: A::B::~C
            parts: list[str] = []
            j = k - 1
            while j >= 0 and IDENT.fullmatch(header[j].text):
                parts.append(header[j].text)
                j -= 1
                if j >= 0 and header[j].text == "~":
                    parts.append("~")
                    j -= 1
                if j >= 0 and header[j].text == "::":
                    parts.append("::")
                    j -= 1
                    continue
                break
            name = "".join(reversed(parts))
            return None if not name or name in NOT_FUNCTIONS else name
        if tok.text in ("(", "["):
            depth += 1
        elif tok.text in (")", "]"):
            depth -= 1
    return None


def class_name(header: list[Token]) -> str | None:
    texts = [t.text for t in header]
    for keyword in ("class", "struct", "union"):
        if keyword in texts:
            if "(" in texts or "=" in texts:
                return None
            rest = texts[texts.index(keyword) + 1 :]
            if ":" in rest:
                rest = rest[: rest.index(":")]
            names = [t for t in rest if re.fullmatch(r"[A-Za-z_]\w*", t) and t != "final"]
            return names[-1] if names else None
    return None


def scopes(toks: list[Token]) -> list[str | None]:
    """The enclosing named function of each token (None: none)."""
    owner: list[str | None] = []
    # frames: ("namespace"|"class"|"function"|"block", name)
    stack: list[tuple[str, str | None]] = []
    header: list[Token] = []
    for tok in toks:
        function = next((name for kind, name in reversed(stack) if kind == "function"), None)
        owner.append(function)
        if tok.text == "{":
            if function is not None:
                stack.append(("block", None))
            else:
                texts = [t.text for t in header]
                cls = class_name(header)
                name = None if cls else qualified_name(header)
                if "namespace" in texts or texts[-1:] == ["extern"]:
                    stack.append(("namespace", None))
                elif cls:
                    stack.append(("class", cls))
                elif name:
                    if "::" not in name:
                        enclosing = [n for kind, n in stack if kind == "class"]
                        name = "::".join(enclosing + [name])
                    stack.append(("function", name))
                else:
                    stack.append(("block", None))
            header = []
        elif tok.text == "}":
            if stack:
                stack.pop()
            header = []
        elif tok.text == ";" or (tok.text == ":" and header and header[-1].text in ("public", "private", "protected")):
            header = []
        else:
            header.append(tok)
    return owner


def writes(toks: list[Token]) -> list[tuple[int, str, int]]:
    """(token index, field, line) of each write of a tracked field."""
    found = []
    for k, tok in enumerate(toks):
        if tok.text not in FIELDS:
            continue
        # receiver: the token before `->` / `.`
        j = k - 1
        receiver = None
        if j >= 0 and toks[j].text in ("->", "."):
            if j - 1 >= 0:
                receiver = toks[j - 1].text
            # skip the receiver chain back to its start for a prefix ++/--
            j -= 1
            depth = 0
            while j >= 0:
                t = toks[j].text
                if t in (")", "]"):
                    depth += 1
                elif t in ("(", "[") and depth > 0:
                    depth -= 1
                elif depth == 0 and not (re.fullmatch(r"\w+", t) or t in ("->", ".", "::", "*")):
                    break
                j -= 1
        elif j >= 0 and toks[j].text in TYPES:
            continue  # a declaration
        elif j >= 0 and toks[j].text == "::":
            receiver = None
        if receiver in OTHER_STRUCTS:
            continue
        # after: closing parentheses, then an assignment or a step
        after = k + 1
        while after < len(toks) and toks[after].text == ")":
            after += 1
        before = j
        while before >= 0 and toks[before].text == "(":
            before -= 1
        written = (after < len(toks) and (toks[after].text in ASSIGN or toks[after].text in STEP)) or (
            before >= 0 and toks[before].text in STEP
        )
        if written:
            found.append((k, tok.text, tok.line))
    return found


def const_casts(toks: list[Token]) -> list[int]:
    found = []
    for k, tok in enumerate(toks):
        if tok.text != "const_cast" or k + 1 >= len(toks) or toks[k + 1].text != "<":
            continue
        j = k + 2
        if j < len(toks) and toks[j].text == "const":
            j += 1
        if j < len(toks) and toks[j].text in CONST_CAST_TYPES:
            found.append(k)
    return found


def scan(source: str, rel: str, used: set | None = None) -> list[str]:
    """The writes past their setters in one file; `used` collects the exemptions that applied."""
    code, directives = strip(source)
    toks = tokens(code)
    owner = scopes(toks)
    bad = []
    used = set() if used is None else used
    for k, field, line in writes(toks):
        if (rel, owner[k], field) in ALLOWED:
            used.add((rel, owner[k], field))
        else:
            where = owner[k] or "no function"
            bad.append(f"{rel}:{line}: {field} written past its setter (in {where})")
    for k in const_casts(toks):
        if (rel, owner[k]) in CONST_CAST_ALLOWED:
            used.add((rel, owner[k]))
        else:
            bad.append(f"{rel}:{toks[k].line}: const_cast of a command or queue (in {owner[k] or 'no function'})")
    for line, text in directives:
        dtoks = tokens(text, line)
        for _, field, _ in writes(dtoks):
            bad.append(f"{rel}:{line}: {field} written in a preprocessor line")
        if const_casts(dtoks):
            bad.append(f"{rel}:{line}: const_cast of a command or queue in a preprocessor line")
    return bad


def main(argv: list[str]) -> int:
    # the checkout (or another tree holding rts/, as the first argument)
    root = pathlib.Path(argv[1]) if len(argv) > 1 else pathlib.Path(__file__).resolve().parents[2]
    bad: list[str] = []
    used: set = set()
    for path in sorted((root / "rts").rglob("*")):
        if path.suffix not in (".cpp", ".c", ".h", ".hpp", ".inl") or "rts/lib/" in path.as_posix():
            continue
        rel = path.relative_to(root).as_posix()
        try:
            source = path.read_text(errors="replace")
        except OSError:
            continue
        bad.extend(scan(source, rel, used))
    # an exemption nothing uses is stale (a renamed setter, a moved write): refused too, so an
    # exemption cannot outlive the function it names
    for entry in sorted(map(str, (ALLOWED | CONST_CAST_ALLOWED) - used)):
        bad.append(f"unused exemption {entry}")
    for entry in bad:
        print(entry)
    print(f"change-log writes: {len(bad)} past their setters")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
