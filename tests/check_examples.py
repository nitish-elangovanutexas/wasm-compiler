#!/usr/bin/env python3
"""Every playground example behaves as web/examples/index.json says.

usage: check_examples.py --wcc build/wcc
"""
import argparse
import json
import pathlib
import subprocess
import sys

EXAMPLES = pathlib.Path(__file__).resolve().parent.parent / "web" / "examples"
STATUS = {"ok": 0, "trap": 101, "error": 1}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wcc", required=True, type=pathlib.Path)
    args = parser.parse_args()
    listed = json.loads((EXAMPLES / "index.json").read_text())
    failed = sorted(p.name for p in EXAMPLES.glob("*.wc")
                    if p.name not in [e["file"] for e in listed])
    for name in failed:
        print(f"{name} is not listed in index.json")
    for example in listed:
        name, expect = example["file"], example["expect"]
        command = [args.wcc.resolve(), "--run", EXAMPLES / name]
        try:
            limit = 2 if expect == "endless" else 60
            status = subprocess.run(command, capture_output=True,
                                    timeout=limit).returncode
            ok = expect != "endless" and status == STATUS[expect]
        except subprocess.TimeoutExpired:
            status, ok = "timeout", expect == "endless"
        if not ok:
            failed.append(name)
            print(f"{name}: expected {expect}, got {status}")
    print(f"checked {len(listed)} examples, {len(failed)} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
