#!/usr/bin/env python3
"""Golden tests: run wcc on each *.wc file of a suite and compare with *.out.

An expected file holds stdout, then, only if non-empty or non-zero, the stderr
text and the exit code. `--update` rewrites the expected files; review the diff.

The `native` suite compiles each program and runs the executable against the
same expected files as the `run` suite, so it can never be updated. The `ir`
suite takes extra wcc arguments from a "// wcc:" first line.
"""
import argparse
import difflib
import pathlib
import subprocess
import sys
import tempfile

TESTS = pathlib.Path(__file__).resolve().parent

# suite -> (directory, wcc arguments)
SUITES = {
    "tokens": ("golden/tokens", ["--dump-tokens"]),
    "ast": ("golden/ast", ["--dump-ast"]),
    "diag": ("golden/diag", ["--check"]),
    "run": ("programs", ["--run"]),
    "native": ("programs", []),
    "ir": ("golden/ir", ["--emit-ir"]),
}


def execute(command, cwd):
    return subprocess.run(command, cwd=cwd, capture_output=True, timeout=300)


def combined(result):
    out = result.stdout
    if result.stderr:
        out += b"--- stderr ---\n" + result.stderr
    if result.returncode != 0:
        out += b"--- exit %d ---\n" % result.returncode
    return out


def actual_output(wcc, suite, arguments, source):
    if suite == "native":
        with tempfile.TemporaryDirectory() as directory:
            program = pathlib.Path(directory) / source.stem
            build = execute(
                [wcc, "--build", "-o", program, *arguments, source.name],
                source.parent,
            )
            if build.returncode != 0:
                return b"BUILD FAILED\n" + combined(build)
            return combined(execute([program], directory))
    if suite == "ir":
        first = source.read_text().splitlines()[0]
        if first.startswith("// wcc:"):
            arguments = arguments + first.removeprefix("// wcc:").split()
    return combined(execute([wcc, *arguments, source.name], source.parent))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wcc", required=True, type=pathlib.Path)
    parser.add_argument("--suite", required=True, choices=sorted(SUITES))
    parser.add_argument("--update", action="store_true")
    parser.add_argument("--passes", help="native suite: passed to wcc")
    parser.add_argument("--llvm-O2", action="store_true", help="native suite")
    args = parser.parse_args()

    directory, arguments = SUITES[args.suite]
    if args.passes:
        arguments = arguments + ["--passes=" + args.passes]
    if args.llvm_O2:
        arguments = arguments + ["--llvm-O2"]
    if args.update and args.suite == "native":
        sys.exit("expected output comes from the interpreter; update 'run'")
    sources = sorted((TESTS / directory).glob("*.wc"))
    if not sources:
        sys.exit(f"no tests in {directory}")

    failed = 0
    for source in sources:
        expected_path = source.with_suffix(".out")
        actual = actual_output(args.wcc.resolve(), args.suite, arguments, source)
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
