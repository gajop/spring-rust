#!/usr/bin/env python3
"""Examples for native_abi_order.py: what a table and the API's version may do."""

import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import native_abi_order as abi

OLD = (1, 35, 0)
NEW = (1, 36, 0)
BASE = {"SoundApi": ["Play"], "WeaponApi": ["Fire"]}
SOUND = {**BASE, "SoundApi": ["Play", "Stop"]}
WEAPON = {**BASE, "WeaponApi": ["Fire", "Aim"]}
BOTH = {**SOUND, "WeaponApi": WEAPON["WeaponApi"]}


def refused(record: str, version: tuple, current: dict) -> str:
    recorded, stamps = abi.read_record(record)
    found = abi.problems(recorded, current)
    if wrong := abi.version_problem(stamps, version, current):
        found.append(wrong)
    return "; ".join(found)


class Tables(unittest.TestCase):
    def test_grow_at_their_end_under_a_higher_version(self):
        record = abi.record_text(OLD, BASE)
        self.assertEqual(refused(record, OLD, BASE), "")
        self.assertEqual(refused(record, NEW, SOUND), "")
        self.assertIn("other tables", refused(record, OLD, SOUND))

    def test_never_move_or_shrink(self):
        record = abi.record_text(OLD, SOUND)
        self.assertIn("slot 0", refused(record, NEW, {**BASE, "SoundApi": ["Stop", "Play"]}))
        self.assertIn("removed", refused(record, NEW, BASE))
        self.assertIn("gone", refused(record, NEW, {"SoundApi": SOUND["SoundApi"]}))

    def test_version_never_goes_back(self):
        self.assertIn("went back", refused(abi.record_text(NEW, SOUND), OLD, SOUND))


class TwoBranchesAddedCallsUnderOneVersion(unittest.TestCase):
    def merged(self, *kept: str) -> str:
        """The two records as git merges them, with the version lines of `kept`."""
        tables = abi.record_text(NEW, BOTH).splitlines()[2:]
        return "\n".join([*(abi.record_text(NEW, k).splitlines()[1] for k in kept), *tables])

    def test_refused_whichever_line_was_kept(self):
        for kept in ((SOUND,), (WEAPON,), (SOUND, WEAPON)):
            self.assertIn("other tables", refused(self.merged(*kept), NEW, BOTH))
            self.assertEqual(refused(self.merged(*kept), (1, 37, 0), BOTH), "")

    def test_refused_with_no_version_line(self):
        self.assertIn("no version line", refused(self.merged(), NEW, BOTH))


class ThisCheckout(unittest.TestCase):
    def test_version_is_read(self):
        self.assertGreaterEqual(abi.api_version(abi.COMMON), OLD)


if __name__ == "__main__":
    unittest.main()
