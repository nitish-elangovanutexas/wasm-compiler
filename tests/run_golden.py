#!/usr/bin/env python3
"""Golden tests: run wcc on each *.wc file of a suite and compare with *.out.

An expected file holds stdout, then, only if non-empty or non-zero, the stderr
text and the exit code. `--update` rewrites the expected files; review the diff.
"""
import argparse
import difflib
import pathlib
import subprocess
import sys

TESTS = pathlib.Path(__file__).resolve().parent

# suite -> (directory, wcc arguments)
SUITES = {
    "tokens": ("golden/tokens", ["--dump-tokens"]),
    "ast": ("golden/ast", ["--dump-ast"]),
    "diag": ("golden/diag", ["--check"]),
    "run": ("programs", ["--run"]),
}


def actual_output(wcc, arguments, source):
    result = subprocess.run(
        [wcc, *arguments, source.name],
        cwd=source.parent,
        capture_output=True,
        timeout=300,
    )
    out = result.stdout
    if result.stderr:
        out += b"--- stderr ---\n" + result.stderr
    if result.returncode != 0:
        out += b"--- exit %d ---\n" % result.returncode
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wcc", required=True, type=pathlib.Path)
    parser.add_argument("--suite", required=True, choices=sorted(SUITES))
    parser.add_argument("--update", action="store_true")
    args = parser.parse_args()

    directory, arguments = SUITES[args.suite]
    sources = sorted((TESTS / directory).glob("*.wc"))
    if not sources:
        sys.exit(f"no tests in {directory}")

    failed = 0
    for source in sources:
        expected_path = source.with_suffix(".out")
        actual = actual_output(args.wcc.resolve(), arguments, source)
        if args.update:
            expected_path.write_bytes(actual)
            continue
        expected = expected_path.read_bytes() if expected_path.exists() else b""
        if actual != expected:
            failed += 1
            print(f"FAIL {source.relative_to(TESTS)}")
            diff = difflib.unified_diff(
                expected.decode(errors="replace").splitlines(True),
                actual.decode(errors="replace").splitlines(True),
                "expected",
                "actual",
            )
            sys.stdout.writelines(list(diff)[:40])

    verb = "updated" if args.update else "checked"
    print(f"{args.suite}: {verb} {len(sources)} files, {failed} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
