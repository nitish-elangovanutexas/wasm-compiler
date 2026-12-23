#!/usr/bin/env python3
"""Checks that differential testing can fail: plants a known bug in a copy of the
compiler, then counts the random programs that expose it. Slow; not part of CI.

usage: tests/mutation_check.py [--count 300] [--only NAME]
"""
import argparse
import pathlib
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent

# name -> (file, original text, broken text)
MUTANTS = {
    "divisions-never-trap": (
        "src/core/ir.cpp",
        "return !(constant(d) && d->intValue != 0 && d->intValue != -1);",
        "return false;",
    ),
    "cse-numbers-loads": (
        "src/core/cse.cpp",
        "  case Opcode::ElemAddr:\n    return true;",
        "  case Opcode::ElemAddr:\n  case Opcode::Load:\n    return true;",
    ),
    "licm-ignores-memory-writes": (
        "src/core/licm.cpp",
        "return i.op != Opcode::Load || !loopWritesMemory;",
        "return true || loopWritesMemory;",
    ),
    "bce-off-by-one": (
        "src/core/bce.cpp",
        "if (!r.empty() && r.lo >= 0 && r.hi < length) {",
        "if (!r.empty() && r.lo >= 0 && r.hi <= length) {",
    ),
    "promote-never-spills": (
        "src/core/promote.cpp",
        "    if (variableAt(address) != kNone)\n      storeObject(",
        "    if (false)\n      storeObject(",
    ),
    "frames-trusts-recursion": (
        "src/core/frames.cpp",
        "        atEntry_[i] = kUnbounded;",
        "        atEntry_[i] = Level{};",
    ),
    "inline-drops-depth-check": (
        "src/core/inline.cpp",
        "  ir::removeUnreachableBlocks(caller);\n}",
        "  for (auto &b : caller.blocks)\n"
        "    std::erase_if(b->instrs, [](auto &i) {\n"
        "      return i->op == Opcode::Enter || i->op == Opcode::Leave;\n"
        "    });\n"
        "  ir::removeUnreachableBlocks(caller);\n}",
    ),
}


def run(command, **options):
    return subprocess.run(command, capture_output=True, text=True, **options)


def check(name, count, work):
    for part in ["CMakeLists.txt", "src", "tools", "tests", "fuzz"]:
        source = ROOT / part
        copy = shutil.copytree if source.is_dir() else shutil.copy
        copy(source, work / part)
    path, original, broken = MUTANTS[name]
    text = (work / path).read_text()
    if original not in text:
        sys.exit(f"{name}: the code to mutate is no longer in {path}")
    (work / path).write_text(text.replace(original, broken, 1))

    build = work / "build"
    for command in (["cmake", "-S", work, "-B", build, "-G", "Ninja"],
                    ["cmake", "--build", build, "--target", "wc_difftest"]):
        result = run(command)
        if result.returncode != 0:
            sys.exit(f"{name}: build failed\n{result.stdout}{result.stderr}")
    result = run([build / "wc_difftest", "--seed", "1", "--count", str(count),
                  "--full", "--target", "native", "--keep", build])
    found = result.stdout.count("MISMATCH")
    print(f"{name}: {found} of {count} programs expose it", flush=True)
    return found > 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--count", type=int, default=300)
    parser.add_argument("--only", choices=sorted(MUTANTS))
    args = parser.parse_args()
    caught = []
    for name in [args.only] if args.only else MUTANTS:
        with tempfile.TemporaryDirectory() as directory:
            caught.append(check(name, args.count, pathlib.Path(directory)))
    sys.exit(0 if all(caught) else "some planted bugs went unnoticed")


if __name__ == "__main__":
    main()
