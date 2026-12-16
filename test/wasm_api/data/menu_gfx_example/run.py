#!/usr/bin/env python3
# This file is part of the Spring engine (GPL v2 or later), see LICENSE.html
"""Build the menu graphics example, run it in the engine on a private X display and check it:
the shaders compiled, the render target is shown upright, two panels of one shader keep their
own colours, and a click where the curved picture
shows the corner button (but its flat layout does not reach) lands on it."""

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
WIDTH, HEIGHT = 960, 640
# menu.rcss: the corner button's flat box, and the filter's barrel.
BUTTON = (40.0, 40.0, 200.0, 96.0)
BARREL = (0.15, 0.15)


def barrel_source(x: float, y: float) -> tuple[float, float]:
    """RmlGui::BarrelSource over the whole window (the body's border box)."""
    cx, cy = x / WIDTH * 2 - 1, y / HEIGHT * 2 - 1
    r2 = cx * cx + cy * cy
    bx = cx * (1 + BARREL[0] * r2) / (1 + BARREL[0])
    by = cy * (1 + BARREL[1] * r2) / (1 + BARREL[1])
    return (bx * 0.5 + 0.5) * WIDTH, (by * 0.5 + 0.5) * HEIGHT


def inside(x: float, y: float) -> bool:
    return BUTTON[0] <= x <= BUTTON[2] and BUTTON[1] <= y <= BUTTON[3]


def bent_click() -> tuple[int, int]:
    """A pixel outside the button's flat box that shows the button: the farthest such from it."""
    best = None
    for y in range(int(BUTTON[3]) + 30):
        for x in range(int(BUTTON[2]) + 30):
            if inside(x, y):
                continue
            sx, sy = barrel_source(x + 0.5, y + 0.5)
            if inside(sx, sy) and (sx - BUTTON[0] > 4 or sy - BUTTON[1] > 4):
                distance = max(
                    BUTTON[0] - x, BUTTON[1] - y, x - BUTTON[2], y - BUTTON[3]
                )
                if best is None or distance > best[0]:
                    best = (distance, x, y)
    if best is None:
        raise SystemExit("no pixel shows the button outside its box: check BARREL")
    return best[1], best[2]


def build() -> Path:
    subprocess.run(
        [
            "cargo",
            "build",
            "--release",
            "--target",
            "wasm32-unknown-unknown",
            "--manifest-path",
            str(HERE / "Cargo.toml"),
        ],
        check=True,
    )
    return HERE / "target/wasm32-unknown-unknown/release/menu_gfx_example.wasm"


def wait_for(
    log: Path, pattern: str, process: subprocess.Popen, seconds: float
) -> re.Match | None:
    found = re.compile(pattern)
    end = time.monotonic() + seconds
    while time.monotonic() < end and process.poll() is None:
        if log.is_file():
            match = found.search(log.read_text(errors="replace"))
            if match:
                return match
        time.sleep(0.2)
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--engine", type=Path, default=ROOT / "build-amd64-linux/install/spring"
    )
    parser.add_argument("--output", type=Path, required=True, help="a new directory")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)

    wasm = build()
    archive = out / "games/menu-gfx-example.sdd"
    archive.mkdir(parents=True)
    for name in ("modinfo.lua", "LuaMenu", "WasmMenu"):
        source = HERE / name
        (shutil.copytree if source.is_dir() else shutil.copy)(source, archive / name)
    shutil.copy(wasm, archive / "WasmMenu/menu_gfx_example.wasm")
    install = args.engine.resolve().parent
    for name in ("base", "fonts"):
        if (install / name).is_dir():
            shutil.copytree(install / name, out / name)
    write = out / "write"
    write.mkdir()
    (write / "springsettings.cfg").write_text(
        f"XResolutionWindowed = {WIDTH}\nYResolutionWindowed = {HEIGHT}\nWindowPosX = 0\nWindowPosY = 0\n"
        "Fullscreen = 0\nVSync = 0\n"
    )

    # The engine's own output: written as it goes (the infolog file is flushed later).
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
    result = {"ok": False}
    try:
        time.sleep(1.0)
        engine = subprocess.Popen(
            [
                str(args.engine),
                "--isolation",
                f"--isolation-dir={out}",
                f"--write-dir={write}",
                "--window",
                "--menu=Menu Graphics Example 1",
            ],
            env=env,
            stdout=stdout.open("w"),
            stderr=subprocess.STDOUT,
            start_new_session=True,
        )
        # A fresh write directory builds its font cache first (half a minute on some machines).
        ready = wait_for(stdout, r"\[menu-gfx-example\] ready (\d+)x(\d+)", engine, 180)
        if ready is None:
            print("FAIL: the menu never drew its frame", file=sys.stderr)
            return 1
        x, y = bent_click()
        subprocess.run(["xdotool", "mousemove", str(x), str(y)], env=env, check=True)
        time.sleep(0.3)
        subprocess.run(["xdotool", "mousedown", "1"], env=env, check=True)
        time.sleep(0.2)
        subprocess.run(["xdotool", "mouseup", "1"], env=env, check=True)
        clicked = (
            wait_for(stdout, r"\[menu-gfx-example\] clicked corner", engine, 10)
            is not None
        )
        text = stdout.read_text(errors="replace")
        compiled = len(
            re.findall(r"\[RmlUi\] glsl (decorator|filter) '[^']+' compiled", text)
        )
        errors = [
            line
            for line in text.splitlines()
            if re.search(r"Error|\[RmlUi\].*(not found|glsl .*:)", line)
            and "compiled" not in line
        ]

        from PIL import Image, ImageStat  # only to read the engine's picture

        picture = Image.open(write / "menu-gfx-example.png").convert("RGB")
        # The render target's element: right 6%, top 30%, 20% x 40%; its top half is the lighter.
        left, top = int(WIDTH * 0.74), int(HEIGHT * 0.30)
        w, h = int(WIDTH * 0.20), int(HEIGHT * 0.40)

        def mean(box):
            return sum(ImageStat.Stat(picture.crop(box)).mean) / 3

        upper = mean((left + w // 4, top + h // 8, left + 3 * w // 4, top + h // 2))
        lower = mean((left + w // 4, top + h // 2, left + 3 * w // 4, top + 7 * h // 8))
        # The two panels (top 30%, 25% x 40%; left 8% and 40%): the same shader and first colour,
        # the one's lines orange and the other's blue.
        def red_over_blue(left_share):
            x0, y0 = WIDTH * left_share, HEIGHT * 0.30
            box = (x0 + WIDTH * 0.05, y0 + h // 4, x0 + WIDTH * 0.20, y0 + 3 * h // 4)
            red, _, blue = ImageStat.Stat(picture.crop(tuple(map(int, box)))).mean
            return red - blue

        orange, blue = red_over_blue(0.08), red_over_blue(0.40)
        result = {
            "ok": clicked
            and compiled >= 2
            and not errors
            and upper > lower + 5
            and orange > blue + 40,
            "click": [x, y],
            "click_shows": list(barrel_source(x + 0.5, y + 0.5)),
            "clicked": clicked,
            "shaders_compiled": compiled,
            "errors": errors,
            "target_upper_mean": round(upper, 1),
            "target_lower_mean": round(lower, 1),
            "orange_panel_red_over_blue": round(orange, 1),
            "blue_panel_red_over_blue": round(blue, 1),
        }
    finally:
        if engine is not None and engine.poll() is None:
            os.killpg(engine.pid, signal.SIGTERM)
            engine.wait(timeout=30)
        xvfb.terminate()
        xvfb.wait(timeout=10)
        (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
        # The staged archive, engine files and caches are rebuilt on every run.
        for name in ("games", "base", "fonts", "write/cache", "write/fontcache"):
            shutil.rmtree(out / name, ignore_errors=True)
    print(("PASS" if result["ok"] else "FAIL") + f": {result}")
    return 0 if result["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
