#!/usr/bin/env python3
# This file is part of the Spring engine (GPL v2 or later), see LICENSE.html
"""Build the match-return menu, run it in the engine on a private X display through two ordinary
matches and check what the menu changed while hidden: after match 1 its data binding inserted the
menu's own template (each context is updated in its owner's file domain when the match's fonts are
released), and after match 2, which it spent without a context, its document made again parses
`font-effect: bevel` (its distance-field choice lasts as long as the menu, not its contexts)."""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
TRANSITION = HERE.parent / "rml_menu_fixture/transition"
WIDTH, HEIGHT = 640, 480


def build() -> Path:
    subprocess.run(
        [
            "cargo",
            "build",
            "--locked",
            "--release",
            "--target",
            "wasm32-unknown-unknown",
            "--manifest-path",
            str(HERE / "Cargo.toml"),
        ],
        check=True,
    )
    return HERE / "target/wasm32-unknown-unknown/release/menu_match_return.wasm"


MARKERS = {
    "face": "[menu-match-return] distance-field face loaded: true",
    "match_1": "[menu-match-return] match 1: markup changed while hidden",
    "template": "[menu-match-return] after match 1: template inserted",
    "match_2": "[menu-match-return] match 2: context removed",
    "remade": "[menu-match-return] after match 2: context made again",
    "done": "[menu-match-return] done",
}


def evaluate(text: str, exited: bool, exit_code: int | None) -> dict:
    """The run's result from the engine's output and how it ended: the menu logs `done` before it
    asks to quit, so the engine must also have exited, by itself and with 0."""
    seen = {name: marker in text for name, marker in MARKERS.items()}
    returns = text.count("[RmlUiMenuTransitionGame] returning to menu")
    problems = [
        line
        for line in text.splitlines()
        if re.search(r"Failed to find template|could not be instanced|Error", line)
    ]
    return {
        "ok": all(seen.values()) and returns == 2 and not problems and exited and exit_code == 0,
        "seen": seen,
        "returns_to_menu": returns,
        "problems": problems,
        "exited": exited,
        "exit": exit_code,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--engine", type=Path, default=ROOT / "build-amd64-linux/install/spring"
    )
    parser.add_argument("--output", type=Path, required=True, help="a new directory")
    parser.add_argument(
        "--setting",
        action="append",
        default=[],
        metavar="KEY=VALUE",
        help="an engine setting for the run (a graphics preset's, say); repeatable",
    )
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)

    wasm = build()
    archive = out / "games/menu-match-return.sdd"
    archive.mkdir(parents=True)
    for name in ("modinfo.lua", "LuaMenu", "WasmMenu"):
        source = HERE / name
        (shutil.copytree if source.is_dir() else shutil.copy)(source, archive / name)
    shutil.copy(wasm, archive / "WasmMenu/menu_match_return.wasm")
    # The transition fixture's small game: it returns to the menu once it has run ten frames.
    shutil.copytree(TRANSITION / "game.sdd", out / "games/match-game.sdd")
    shutil.copy(TRANSITION / "startscript.txt", archive / "WasmMenu/match.txt")
    install = args.engine.resolve().parent
    for name in ("base", "fonts"):
        if (install / name).is_dir():
            shutil.copytree(install / name, out / name)
    write = out / "write"
    write.mkdir()
    (write / "springsettings.cfg").write_text(
        f"XResolutionWindowed = {WIDTH}\nYResolutionWindowed = {HEIGHT}\nWindowPosX = 0\nWindowPosY = 0\n"
        "Fullscreen = 0\nVSync = 0\n"
        + "".join(f"{key.strip()} = {value.strip()}\n" for key, value in (setting.split("=", 1) for setting in args.setting))
    )
    stdout = out / "engine-stdout.txt"

    # A private X display; the caller's environment chooses the GL (VirtualGL's EGL back end for
    # the GPU, or software).
    display = f":{90 + os.getpid() % 100}"
    xvfb = subprocess.Popen(
        ["Xvfb", display, "-screen", "0", f"{WIDTH}x{HEIGHT}x24", "+extension", "GLX"],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    env = {**os.environ, "DISPLAY": display, "SDL_VIDEODRIVER": "x11"}
    engine = None
    result: dict = {"ok": False}
    try:
        time.sleep(1.0)
        engine = subprocess.Popen(
            [
                str(args.engine),
                "--isolation",
                f"--isolation-dir={out}",
                f"--write-dir={write}",
                "--window",
                "--menu=Menu Match Return 1",
            ],
            env=env,
            stdout=stdout.open("w"),
            stderr=subprocess.STDOUT,
            start_new_session=True,
        )
        end = time.monotonic() + 300
        while time.monotonic() < end and engine.poll() is None:
            if "[menu-match-return] done" in stdout.read_text(errors="replace"):
                break
            time.sleep(0.5)
        exited = True
        try:
            engine.wait(timeout=60)
        except subprocess.TimeoutExpired:
            exited = False  # the cleanup below ends it
        result = evaluate(stdout.read_text(errors="replace"), exited, engine.returncode)
    finally:
        if engine is not None and engine.poll() is None:
            os.killpg(engine.pid, signal.SIGTERM)
            engine.wait(timeout=30)
        xvfb.terminate()
        xvfb.wait(timeout=10)
        (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
        # The staged archives, engine files and caches are rebuilt on every run.
        for name in ("games", "base", "fonts", "write/cache", "write/fontcache"):
            shutil.rmtree(out / name, ignore_errors=True)
    print(("PASS" if result["ok"] else "FAIL") + f": {result}")
    return 0 if result["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
