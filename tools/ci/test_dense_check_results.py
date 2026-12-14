#!/usr/bin/env python3
"""Examples for dense_check_results.py (one real ctest JUnit report in testdata/)."""

import pathlib
import sys
import unittest

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import dense_check_results as dense

# ctest 3.28's report of a segfault, the creg test's plain failure, a pass and a timeout
FAULTS = (HERE / "testdata" / "ctest-junit-faults.xml").read_text()


def report(*cases: str) -> str:
    return f'<testsuite tests="{len(cases)}">{"".join(cases)}</testsuite>'


def passed(name: str) -> str:
    return f'<testcase name="{name}" status="run"><system-out>ok</system-out></testcase>'


HOLE = "  Missing member(s) in class CUnit, real size 1704, creg size 1696\n"


def creg(holes: str = HOLE, message: str = "Failed", duplicates: str = "") -> str:
    """The creg test's output: its four checks, the holes in Test2."""
    first = duplicates + "CREG Results: 1 of 9 classes are broken\n" if duplicates else "CREG: Everything fine\n"
    output = (
        "CREG: Test1 (Duplicated Members)\n"
        + first
        + "CREG: Test2 (Class' Sizes)\n"
        + holes
        + "CREG: Test3 (Missing Class Members)\nCREG: Everything fine\n"
        + "CREG: Test4 (Incorrect Usage of CR_DECLARE vs. CR_DECLARE_STRUCT)\nCREG: Everything fine\n"
    )
    return (
        f'<testcase name="testCreg" status="fail"><failure message="{message}"/>'
        f"<system-out>{output}</system-out></testcase>"
    )


def judged(*runs):
    return dense.compare([dense.judge(name, status, text) for name, status, text in runs])


class Results(unittest.TestCase):
    def test_both_settings_pass_with_the_same_creg_holes(self):
        good = report(passed("testA"), creg())
        self.assertEqual(judged(("OFF", "8", good), ("ON", "8", good)), [])

    def test_sizes_may_differ_but_not_holes(self):
        off = report(passed("testA"), creg("  Missing member(s) in class CUnit, real size 1704, creg size 1696\n"))
        on = report(passed("testA"), creg("  Missing member(s) in class CUnit, real size 1512, creg size 1500\n"))
        self.assertEqual(judged(("OFF", "8", off), ("ON", "8", on)), [])
        other = report(passed("testA"), creg("  Missing member(s) in class CUnit2, real size 1, creg size 0\n"))
        self.assertNotEqual(judged(("OFF", "8", off), ("ON", "8", other)), [])

    def test_a_crash_or_timeout_is_refused_even_of_the_creg_test(self):
        problems = judged(("ON", "8", FAULTS))
        self.assertTrue(any("testSeg: SEGFAULT" in p for p in problems), problems)
        self.assertTrue(any("testSlow: Timeout" in p for p in problems), problems)
        self.assertFalse(any("testCreg" in p for p in problems), problems)
        crashed = report(passed("testA"), creg(message="SEGFAULT"))
        self.assertTrue(any("not a plain failure" in p for p in judged(("ON", "8", crashed))))

    def test_the_engines_creg_output_is_holes_alone(self):
        # spring-headless --test-creg of this branch (ON), as ctest captures it
        output = (HERE / "testdata" / "creg-runtime-output.txt").read_text()
        self.assertEqual(dense.creg_problems(output), [])
        self.assertEqual(len(dense.HOLE.findall(output)), 5)
        with_duplicate = output.replace(
            "CREG: Test1 (Duplicated Members)\n",
            "CREG: Test1 (Duplicated Members)\n[t=0] Warning:   Duplicated member registration CUnit::x CSolidObject\n",
        )
        self.assertTrue(dense.creg_problems(with_duplicate))

    def test_another_creg_failure_beside_the_holes_is_refused(self):
        off = report(passed("testA"), creg())
        on = report(passed("testA"), creg(duplicates="  Duplicated member registration CUnit::x CSolidObject\n"))
        problems = judged(("OFF", "8", off), ("ON", "8", on))
        self.assertTrue(any("Duplicated member registration" in p for p in problems), problems)
        past_end = HOLE + "  Member x of class CUnit (typeSize=4) has offset=9 greater than classSize=8\n"
        self.assertTrue(any("has offset=" in p for p in judged(("ON", "8", report(passed("testA"), creg(past_end))))))
        truncated = (
            '<testcase name="testCreg" status="fail"><failure message="Failed"/>'
            f"<system-out>CREG: Test2 (Sizes)\n{HOLE}</system-out></testcase>"
        )
        self.assertTrue(any("did not run" in p for p in judged(("ON", "8", report(passed("testA"), truncated)))))

    def test_a_single_run_is_held_to_the_baseline(self):
        base = [dense.normalise(HOLE.strip())]
        alone = dense.judge("ARM64", "8", report(passed("testA"), creg()))
        self.assertEqual(dense.compare([alone]) + dense.against([alone], base), [])
        # one more ordinary hole, the sections otherwise fine: no pair to differ from, the
        # baseline catches it
        extra = HOLE + "  Missing member(s) in class CArm, after x, ~4 byte(s)\n"
        more = dense.judge("ARM64", "8", report(passed("testA"), creg(extra)))
        self.assertEqual(dense.compare([more]), [])
        self.assertTrue(any("not in the baseline" in p for p in dense.against([more], base)))
        # the same hole twice (the second with other sizes, which normalising drops):
        # the same set, one more than the baseline
        twice = HOLE + HOLE.replace("1704", "1712")
        repeated = dense.judge("ARM64", "8", report(passed("testA"), creg(twice)))
        self.assertEqual(sorted(set(repeated.holes)), base)
        problems = dense.against([repeated], base)
        self.assertTrue(any("not in the baseline" in p and "(x1)" in p for p in problems), problems)
        self.assertTrue(dense.compare([alone, repeated]))
        # the checked-in baseline is this branch's real output's holes
        output = (HERE / "testdata" / "creg-runtime-output.txt").read_text()
        real = sorted(dense.normalise(h) for h in dense.HOLE.findall(output))
        self.assertEqual(dense.baseline(str(HERE / "creg-holes.txt")), real)

    def test_the_creg_failure_needs_its_diagnostic(self):
        quiet = report(passed("testA"), creg(holes="assertion failed\n"))
        self.assertTrue(any("without its missing-member" in p for p in judged(("ON", "8", quiet))))

    def test_a_missing_or_incomplete_run_is_refused(self):
        self.assertTrue(judged(("ON", "2", None)))
        self.assertTrue(judged(("ON", "0", '<testsuite tests="3">' + passed("testA"))))
        self.assertTrue(judged(("ON", "0", '<testsuite tests="3">' + passed("testA") + "</testsuite>")))
        self.assertTrue(judged(("ON", "0", "<testsuite></testsuite>")))
        self.assertTrue(judged(("ON", "", report(passed("testA")))))

    def test_runs_must_list_the_same_tests(self):
        problems = judged(("OFF", "0", report(passed("testA"), passed("testB"))), ("ON", "0", report(passed("testA"))))
        self.assertTrue(any("different tests" in p for p in problems), problems)

    def test_the_exit_status_must_agree_with_the_report(self):
        self.assertTrue(judged(("ON", "2", report(passed("testA")))))
        self.assertTrue(judged(("ON", "0", report(passed("testA"), creg()))))
        self.assertEqual(judged(("ON", "0", report(passed("testA")))), [])

    def test_a_skipped_test_is_refused(self):
        skipped = '<testcase name="testB" status="notrun"><skipped/></testcase>'
        self.assertTrue(judged(("ON", "0", report(passed("testA"), skipped))))


if __name__ == "__main__":
    unittest.main()
