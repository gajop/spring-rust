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


def creg(
    holes: str = "  Missing member(s) in class CUnit, real size 1704, creg size 1696\n", message: str = "Failed"
) -> str:
    return f'<testcase name="testCreg" status="fail"><failure message="{message}"/><system-out>{holes}</system-out></testcase>'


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
