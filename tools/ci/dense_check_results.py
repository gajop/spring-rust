#!/usr/bin/env python3
"""Judge the engine test runs of the dense unit state workflow.

Each run is the `check` target's exit status and ctest's JUnit report (`--output-junit`,
test/CMakeLists.txt). A run passes when the report is there and complete and every test
completed and passed, except testCreg: it fails without the option too (creg holes in
upstream classes), so it may fail, only as a plain failure ("Failed", not a crash, timeout or
other fault), with its "Missing member(s)" diagnostic in its output, and with the same holes
in every run compared. Runs compared must list the same tests.

    dense_check_results.py OFF=check-OFF.status:build-dense-OFF/test/ctest-junit.xml ON=...

Exit 0 when every run passes; otherwise each reason is printed and the exit is 1.
"""

from __future__ import annotations

import collections
import itertools
import re
import sys
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field

EXEMPT = "testCreg"
HOLE = re.compile(r"Missing member\(s\) in class [^\n]*")
# the parts of a hole line that move with a class's layout (sizes), not which hole it is
VOLATILE = (
    (re.compile(r"real size -?\d+, creg size -?\d+"), "real size N, creg size N"),
    (re.compile(r"~-?\d+ byte\(s\)"), "~N byte(s)"),
)


# creg::RuntimeTest's four checks (rts/System/creg/creg_runtime_tests.cpp), each opened by
# its header: the holes are allowed in Test2 (sizes) and Test3 (members) alone, as missing-member
# lines; Test1 (duplicates) and Test4 (CR_DECLARE usage) must report everything fine, and any
# other failure line in Test2/Test3 (a member past the class's end) fails the run
CREG_SECTION = re.compile(r"CREG: (Test\d) \(")
CREG_FAILURES = re.compile(
    r"Duplicated member registration|Missing member\(s\) in class|has offset=|has a vTable|hasn't a vTable"
)
CREG_HOLE_TESTS = ("Test2", "Test3")
CREG_TESTS = ("Test1", "Test2", "Test3", "Test4")


def creg_problems(output: str) -> list[str]:
    """What in the creg test's output is more than the accepted holes."""
    sections: dict[str, list[str]] = {}
    current = None
    for line in output.splitlines():
        header = CREG_SECTION.search(line)
        if header:
            current = header.group(1)
            sections[current] = []
        elif current is not None:
            sections[current].append(line)
    problems = [f"creg {test} did not run" for test in CREG_TESTS if test not in sections]
    for test, lines in sections.items():
        failures = [line.strip() for line in lines if CREG_FAILURES.search(line)]
        if test in CREG_HOLE_TESTS:
            failures = [line for line in failures if not HOLE.search(line)]
        elif not any("CREG: Everything fine" in line for line in lines):
            failures = failures or [f'no "Everything fine" in {test}']
        problems.extend(f"creg {test}: {line}" for line in failures)
    return problems


@dataclass
class Run:
    name: str
    problems: list[str] = field(default_factory=list)
    tests: set[str] = field(default_factory=set)
    holes: list[str] = field(default_factory=list)


def normalise(hole: str) -> str:
    for pattern, replacement in VOLATILE:
        hole = pattern.sub(replacement, hole)
    return hole.strip()


def judge(name: str, status: str | None, report: str | None) -> Run:
    """One run: its `check` exit status text and its JUnit report text (None: missing)."""
    run = Run(name)
    try:
        exit_status = int((status or "").strip())
    except ValueError:
        run.problems.append(f"{name}: no exit status")
        exit_status = None
    if report is None:
        run.problems.append(f"{name}: no test report (the build or ctest did not finish)")
        return run
    try:
        root = ET.fromstring(report)
    except ET.ParseError as error:
        run.problems.append(f"{name}: test report unreadable ({error})")
        return run
    for case in root.iter("testcase"):
        test = case.get("name", "")
        run.tests.add(test)
        failure = case.find("failure")
        error = case.find("error")
        skipped = case.find("skipped")
        output = "".join(t.text or "" for t in case.iter("system-out"))
        if skipped is not None or case.get("status") in ("notrun", "disabled"):
            run.problems.append(f"{name}: {test} did not run")
        elif failure is None and error is None:
            continue
        elif test == EXEMPT:
            message = (failure if failure is not None else error).get("message", "")
            run.holes = sorted(normalise(h) for h in HOLE.findall(output))
            if message != "Failed":
                run.problems.append(f"{name}: {test} ended with {message!r}, not a plain failure")
            elif not run.holes:
                run.problems.append(f"{name}: {test} failed without its missing-member diagnostic")
            run.problems.extend(f"{name}: {problem}" for problem in creg_problems(output))
        else:
            message = (failure if failure is not None else error).get("message", "failed")
            run.problems.append(f"{name}: {test}: {message}")
    if not run.tests:
        run.problems.append(f"{name}: the report lists no tests")
    declared = root.get("tests")
    if declared is not None and declared.isdigit() and int(declared) != len(run.tests):
        run.problems.append(f"{name}: the report declares {declared} tests, lists {len(run.tests)}")
    # ctest fails exactly when a test did; any other exit is the build or ctest failing
    failures = failed_names(root)
    if exit_status == 0 and failures:
        run.problems.append(f"{name}: exit status 0 beside failed tests {sorted(failures)}")
    if exit_status not in (None, 0) and not failures:
        run.problems.append(f"{name}: exit status {exit_status} with every test passed")
    return run


def failed_names(root: ET.Element) -> set[str]:
    return {
        case.get("name", "")
        for case in root.iter("testcase")
        if case.find("failure") is not None or case.find("error") is not None
    }


def compare(runs: list[Run]) -> list[str]:
    problems = [p for run in runs for p in run.problems]
    for a, b in itertools.pairwise(runs):
        if a.tests != b.tests:
            problems.append(
                f"{a.name} and {b.name} ran different tests: only {a.name} {sorted(a.tests - b.tests)}, "
                f"only {b.name} {sorted(b.tests - a.tests)}"
            )
        if a.holes != b.holes:
            problems.append(f"creg holes more often in {a.name}: {surplus(a.holes, b.holes)}")
            problems.append(f"creg holes more often in {b.name}: {surplus(b.holes, a.holes)}")
    return problems


def surplus(holes: list[str], other: list[str]) -> list[str]:
    """Each hole `holes` reports more often than `other`, with how many more (a repeat counts)."""
    more = collections.Counter(holes) - collections.Counter(other)
    return [f"{hole} (x{count})" for hole, count in sorted(more.items())]


def read(path: str) -> str | None:
    try:
        with open(path, errors="replace") as file:
            return file.read()
    except OSError:
        return None


def baseline(path: str) -> list[str] | None:
    """The reviewed holes: one normalised line each, `#` comments and blank lines left out."""
    text = read(path)
    if text is None:
        return None
    return sorted(line for line in text.splitlines() if line.strip() and not line.startswith("#"))


def against(runs: list[Run], holes: list[str]) -> list[str]:
    """Each run's holes are exactly the reviewed ones: a single run has no pair to differ from."""
    problems = []
    for run in runs:
        if run.holes != holes:
            if extra := surplus(run.holes, holes):
                problems.append(f"{run.name}: creg holes not in the baseline: {extra}")
            if gone := surplus(holes, run.holes):
                problems.append(f"{run.name}: baseline creg holes not reported: {gone}")
    return problems


def main(argv: list[str]) -> int:
    runs = []
    args = argv[1:]
    holes = None
    if len(args) >= 2 and args[0] == "--holes":
        holes = baseline(args[1])
        if holes is None:
            print(f"creg holes baseline {args[1]} unreadable")
            return 1
        args = args[2:]
    for arg in args:
        name, _, paths = arg.partition("=")
        status_path, _, report_path = paths.partition(":")
        run = judge(name, read(status_path), read(report_path))
        print(f"{name}: {len(run.tests)} tests, creg holes {len(run.holes)}, problems {len(run.problems)}")
        runs.append(run)
    problems = compare(runs)
    if holes is not None:
        problems += against(runs, holes)
    for problem in problems:
        print(problem)
    return 1 if problems or not runs else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
