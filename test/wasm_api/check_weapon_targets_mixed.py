#!/usr/bin/env python3
# This file is part of the Spring engine (GPL v2 or later), see LICENSE.html
"""Two rules-synced modules, one taking weapon searches whole (AllowWeaponTargets), one target by
target (AllowWeaponTarget): every target of every search must reach the second module too, or its
refusals would not count.

Unit A (team 0) and unit B (team 1) stand in each other's range, so their weapons search for
targets. Each module counts the targets it was asked about in a game rules param."""
from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "test/native_api_parity"))
from run_harness import blank_map_name, prepare_datadir, run_spring, write_script

GUEST = ROOT / "test/wasm_api/guests/weapon_targets_guest"
GADGET = """function gadget:GetInfo()
    return {name = "Weapon targets, mixed modules", layer = 0, enabled = true}
end
if not gadgetHandler:IsSyncedCode() then return end
function gadget:Initialize()
    assert(Spring.CreateUnit("native_api_test_unit", 128, 96, 128, 0, 0))
    assert(Spring.CreateUnit("native_api_test_unit", 228, 96, 128, 0, 1))
end
function gadget:GameFrame(frame)
    if frame < 150 then return end
    local batch = Spring.GetGameRulesParam("weapon_targets_batch") or 0
    local single = Spring.GetGameRulesParam("weapon_targets_single") or 0
    if batch > 0 and single >= batch then
        Spring.Echo(string.format("WEAPON_TARGETS_MIXED_PASS: %d targets in batches, %d asked one by one", batch, single))
    else
        Spring.Echo(string.format("WEAPON_TARGETS_MIXED_FAIL: %d targets in batches, only %d reached the per-target module", batch, single))
    end
    Spring.SendCommands("quitforce")
end
"""


def build(features: list[str]) -> bytes:
    subprocess.run(["cargo", "build", "--manifest-path", str(GUEST / "Cargo.toml"), "--locked",
                    "--release", "--target", "wasm32-unknown-unknown", *features], cwd=GUEST, check=True)
    return (GUEST / "target/wasm32-unknown-unknown/release/recoil_weapon_targets_guest.wasm").read_bytes()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--spring", type=Path, default=ROOT / "build-amd64-linux/install/spring-headless")
    parser.add_argument("--output", type=Path, default=ROOT / "test/native_api_parity/out/weapon-targets-mixed")
    options = parser.parse_args()
    single, batch = build([]), build(["--features", "batch"])
    output = options.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    args = argparse.Namespace(blank_map_x=10, blank_map_y=8, blank_map_height=96,
        blank_map_seed=424242, cases=1, tests=None, test_prefix=None,
        enable_rendering_tests=False, process_test=None, timeout=90,
        spring=options.spring.resolve(), spring_headless=options.spring.resolve())
    with tempfile.TemporaryDirectory(prefix="weapon-targets-mixed-") as directory:
        (Path(directory) / "batch.wasm").write_bytes(batch)
        datadir, _ = prepare_datadir(Path(directory), None, Path(directory) / "batch.wasm")
        game = datadir / "games/native_api_parity.sdd"
        wasm = game / "LuaRules/wasm"
        (wasm / "single.wasm").write_bytes(single)
        (wasm / "manifest.txt").write_text(
            "module(parity, LuaRules/wasm/parity.wasm, rules-synced, 0, 1.0.0)\n"
            "module(single, LuaRules/wasm/single.wasm, rules-synced, 1, 1.0.0)\n", encoding="utf-8")
        gadgets = game / "LuaRules/Gadgets"
        for path in gadgets.glob("*.lua"):
            path.unlink()
        (gadgets / "weapon_targets_mixed.lua").write_text(GADGET, encoding="utf-8")
        script = output / "script.txt"
        write_script(script, blank_map_name(args, "wasm"), "native_api_parity",
                     "wasm", True, args, 424242, "synced_gadget", None)
        code = run_spring(args, datadir, script, output, "wasm")
        shutil.rmtree(datadir, ignore_errors=True)
    log = (output / "spring.log").read_text(encoding="utf-8", errors="replace")
    missing = [line for line in ("WEAPON_TARGETS_BATCH_ASKED", "WEAPON_TARGET_SINGLE_ASKED",
                                 "WEAPON_TARGETS_MIXED_PASS") if line not in log]
    if code != 0 or missing or "WEAPON_TARGETS_MIXED_FAIL" in log or "Wasm trap" in log:
        fail = next((line for line in log.splitlines() if "WEAPON_TARGETS_MIXED_FAIL" in line), "")
        raise SystemExit(f"weapon-targets mixed-module regression failed (exit {code}, missing {missing}) "
                         f"{fail}; see {output / 'spring.log'}")
    print(next(line for line in log.splitlines() if "WEAPON_TARGETS_MIXED_PASS" in line).split("] ", 2)[-1])


if __name__ == "__main__":
    main()
