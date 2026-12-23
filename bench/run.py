#!/usr/bin/env python3
"""Measures the programs in this directory and writes RESULTS.md.

usage: bench/run.py --wcc build/wcc [--runs 7] [--node node]
                    [--baseline OLD_WCC] [--output FILE]

Run-time configurations are measured round-robin, so slow drift of the machine
affects all of them alike. Every run's output is checked against the unoptimised
native build. Speed-ups compare the best of N runs: the programs are
deterministic and CPU bound, so interference can only make a run slower.
"""
import argparse
import datetime
import os
import pathlib
import platform
import statistics
import subprocess
import sys
import tempfile
import time

BENCH = pathlib.Path(__file__).resolve().parent
HOST = BENCH.parent / "tools" / "wasm_host.mjs"
PASSES = ["inline", "promote", "constfold", "cse", "licm", "bce", "frames", "dce"]


def without(name):
    return ",".join(p for p in PASSES if p != name)


# name -> --passes value
PASS_SETS = {"none": "none"}
PASS_SETS.update({p: p for p in PASSES})
PASS_SETS["all"] = "all"
PASS_SETS.update({f"all-{p}": without(p) for p in PASSES})

# name -> wcc --build options
NATIVE = {name: [f"--passes={s}"] for name, s in PASS_SETS.items()}
NATIVE["llvm-O2"] = ["--passes=none", "--llvm-O2"]
NATIVE["all+llvm-O2"] = ["--passes=all", "--llvm-O2"]

# name -> (passes, node options). Node compiles Wasm with a quick compiler
# (Liftoff) and recompiles hot functions with an optimising one (TurboFan); a
# function already running is not replaced. The two flags pin one compiler.
WASM = {name: (s, []) for name, s in PASS_SETS.items()}
for flag in ["--liftoff-only", "--no-liftoff"]:
    for passes in ["none", "all"]:
        WASM[f"{passes} {flag}"] = (passes, [flag])


def timed(command):
    start = time.perf_counter()
    result = subprocess.run(command, capture_output=True, check=True)
    return time.perf_counter() - start, result


def cpu_model():
    try:
        for line in open("/proc/cpuinfo"):
            if line.startswith("model name"):
                return line.split(":", 1)[1].strip()
    except OSError:
        pass
    return platform.processor() or "unknown"


def version(command):
    try:
        return subprocess.run(command, capture_output=True, text=True,
                              check=True).stdout.split("\n")[0].strip()
    except (OSError, subprocess.CalledProcessError):
        return "unknown"


def table(header, rows):
    lines = ["| " + " | ".join(header) + " |", "|" + "---|" * len(header)]
    lines += ["| " + " | ".join(row) + " |" for row in rows]
    return "\n".join(lines) + "\n"


def spread(values):
    """best, median, max in seconds, and the relative standard deviation."""
    deviation = statistics.stdev(values) / statistics.mean(values) \
        if len(values) > 1 else 0.0
    return [f"{min(values):.3f}", f"{statistics.median(values):.3f}",
            f"{max(values):.3f}", f"{deviation * 100:.0f}%"]


class Program:
    """One benchmark: builds every configuration, then samples their times."""

    def __init__(self, args, source, directory):
        self.args = args
        self.source = source
        self.name = source.stem
        self.directory = pathlib.Path(directory)
        self.expected = None
        self.runs = {}     # configuration -> command
        self.samples = {}  # configuration -> [seconds]
        self.compile = {}  # (configuration, measure) -> median seconds
        self.size = {}     # configuration -> module bytes

    def median_time(self, command):
        return statistics.median(
            timed(command)[0] for _ in range(self.args.runs))

    def build_native(self):
        wcc = self.args.wcc
        for config, options in NATIVE.items():
            binary = self.directory / f"{self.name}.{config}"
            build = [wcc, "--build", "-o", binary, *options, self.source]
            if config in ("none", "all", "llvm-O2", "all+llvm-O2"):
                self.compile[config, "build"] = self.median_time(build)
            else:
                timed(build)
            self.runs["native", config] = [binary]
        for config in ["none", "all"]:
            self.compile[config, "ir"] = self.median_time(
                [wcc, "--emit-ir", f"--passes={config}", self.source])
        if self.args.baseline:
            binary = self.directory / f"{self.name}.baseline"
            timed([self.args.baseline, "--build", "-o", binary,
                   "--passes=all", self.source])
            self.runs["native", "baseline"] = [binary]

    def build_wasm(self):
        for config, (passes, flags) in WASM.items():
            module = self.directory / f"{self.name}.{config.split()[0]}.wasm"
            build = [self.args.wcc, "--emit-wasm", "-o", module,
                     f"--passes={passes}", self.source]
            if config in ("none", "all"):
                self.compile[config, "wasm"] = self.median_time(build)
            else:
                timed(build)
            self.size[config] = module.stat().st_size
            self.runs["wasm", config] = [
                self.args.node, *flags, HOST, "--time", module]

    def sample(self):
        for _ in range(self.args.runs):
            for key, command in self.runs.items():
                seconds, result = timed(command)
                if key[0] == "wasm":
                    # The time inside Node, without its start-up.
                    last = result.stderr.decode().strip().split("\n")[-1]
                    self.samples.setdefault(("process", key[1]), []).append(seconds)
                    seconds = float(last.split()[1]) / 1000
                self.expected = self.expected or result.stdout
                if result.stdout != self.expected:
                    sys.exit(f"{self.name} {key}: wrong output")
                self.samples.setdefault(key, []).append(seconds)

    def best(self, backend, config):
        return min(self.samples[backend, config])


def speedup_table(programs, backend, configs, base="none"):
    rows = []
    for config in configs:
        ratios = [p.best(backend, base) / p.best(backend, config)
                  for p in programs]
        rows.append([config] + [f"{r:.2f}" for r in ratios]
                    + [f"{statistics.geometric_mean(ratios):.2f}"])
    return table(["configuration", *[p.name for p in programs], "geomean"], rows)


def interpreter_section(args):
    if not args.baseline:
        return ""
    rows = []
    for source in sorted((BENCH / "interp").glob("*.wc")):
        times = {"before": [], "after": []}
        outputs = set()
        for _ in range(args.runs):
            for label, wcc in [("before", args.baseline), ("after", args.wcc)]:
                seconds, result = timed([wcc, "--run", source])
                times[label].append(seconds)
                outputs.add(result.stdout)
        if len(outputs) != 1:
            sys.exit(f"interp {source.stem}: outputs differ")
        for label, values in times.items():
            rows.append([source.stem, label, *spread(values)])
    return ("\n## Interpreter, before and after it stopped using the host stack\n\n"
            "Smaller programs than the others (`bench/interp/`).\n\n"
            + table(["program", "", "best s", "median s", "max s", "rsd"], rows))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wcc", required=True, type=pathlib.Path)
    parser.add_argument("--baseline", type=pathlib.Path,
                        help="wcc from before the later optimisation work")
    parser.add_argument("--node", default="node")
    parser.add_argument("--runs", type=int, default=7)
    parser.add_argument("--note", default="", help="a line about the machine")
    parser.add_argument("--output", type=pathlib.Path,
                        default=BENCH / "RESULTS.md")
    args = parser.parse_args()
    args.wcc = args.wcc.resolve()
    if args.baseline:
        args.baseline = args.baseline.resolve()

    programs = []
    with tempfile.TemporaryDirectory() as directory:
        for source in sorted(BENCH.glob("*.wc")):
            print(source.stem, file=sys.stderr, flush=True)
            program = Program(args, source, directory)
            program.build_native()
            program.build_wasm()
            program.sample()
            programs.append(program)
        interpreter = interpreter_section(args)

    names = [p.name for p in programs]
    report = f"""# Benchmark results

Generated by `bench/run.py --runs {args.runs}` on {datetime.date.today()}.
Do not edit by hand.

## Machine and method

- CPU: {cpu_model()}, {os.cpu_count()} logical processors
- Kernel: {platform.release()}
- LLVM {version(["llvm-config-18", "--version"])}, Node {version([args.node, "--version"])}
{f"- {args.note}" if args.note else ""}
- {args.runs} runs of each configuration, interleaved round-robin. Speed-ups are
  ratios of the **best** run of each: the programs are deterministic and CPU
  bound, so interference only ever adds time. "rsd" is the relative standard
  deviation over the runs. Compile times are medians.
- Native times are wall clock for the whole process. Wasm times are measured
  inside Node around compiling, instantiating and running the module, so they
  exclude Node's start-up (the last table of run times gives the whole process).
- "LLVM optimisation off" means no LLVM IR passes and code generation at -O0.
  Every native row except the two `llvm-O2` rows is built that way. V8 always
  optimises Wasm in its own way.

## Run time without our passes

"""
    rows = []
    for p in programs:
        rows.append([p.name, "native", *spread(p.samples["native", "none"])])
        rows.append([p.name, "wasm", *spread(p.samples["wasm", "none"])])
    report += table(["program", "backend", "best s", "median s", "max s", "rsd"], rows)

    report += "\n## Native: speed-up from one pass alone (LLVM optimisation off)\n\n"
    report += "Time with no passes divided by time with the pass. Above 1 is faster.\n\n"
    report += speedup_table(programs, "native", PASSES + ["all"])
    report += "\n## Native: leaving one pass out of the full pipeline\n\n"
    report += "Same ratio. A row below `all` shows what that pass contributes.\n\n"
    report += speedup_table(programs, "native", ["all"] + [f"all-{p}" for p in PASSES])
    report += "\n## Native: against LLVM -O2\n\n"
    report += speedup_table(programs, "native", ["all", "llvm-O2", "all+llvm-O2"])

    report += "\n## Wasm: speed-up from one pass alone, default Node\n\n"
    report += "Over Wasm with no passes.\n\n"
    report += speedup_table(programs, "wasm", PASSES + ["all"])
    report += "\n## Wasm: leaving one pass out, default Node\n\n"
    report += speedup_table(programs, "wasm", ["all"] + [f"all-{p}" for p in PASSES])
    report += "\n## Wasm: our passes under each V8 compiler\n\n"
    report += "Speed-up of all passes over none, with the same Node option.\n\n"
    rows = []
    for label, suffix in [("default", ""), ("Liftoff only", " --liftoff-only"),
                          ("TurboFan only", " --no-liftoff")]:
        ratios = [p.best("wasm", "none" + suffix) / p.best("wasm", "all" + suffix)
                  for p in programs]
        rows.append([label] + [f"{r:.2f}" for r in ratios]
                    + [f"{statistics.geometric_mean(ratios):.2f}"])
    report += table(["V8", *names, "geomean"], rows)

    report += "\n## All backends with all passes, seconds (best)\n\n"
    rows = []
    for label, key in [
            ("native", ("native", "all")),
            ("native + LLVM -O2", ("native", "all+llvm-O2")),
            ("Wasm, default Node", ("wasm", "all")),
            ("Wasm, TurboFan only", ("wasm", "all --no-liftoff")),
            ("Wasm, whole Node process", ("process", "all"))]:
        rows.append([label] + [f"{p.best(*key):.3f}" for p in programs])
    report += table(["build", *names], rows)

    if args.baseline:
        report += "\n## Before and after the later optimisation work (native)\n\n"
        report += ("\"before\" is the compiler at the end of the native backend milestone, with all\n"
                   "its passes (inline, constfold, cse, licm, dce). \"after\" adds promote, bce and\n"
                   "frames. Both with LLVM optimisation off.\n\n")
        rows = []
        for p in programs:
            before = p.best("native", "baseline")
            after = p.best("native", "all")
            rows.append([p.name, f"{before:.3f}", f"{after:.3f}",
                         f"{before / after:.2f}"])
        geo = statistics.geometric_mean(
            p.best("native", "baseline") / p.best("native", "all")
            for p in programs)
        rows.append(["geomean", "", "", f"{geo:.2f}"])
        report += table(["program", "before s", "after s", "speed-up"], rows)
    report += interpreter

    report += "\n## Compile time in milliseconds (median)\n\n"
    report += ("`build`: source to native executable, with linking. `ir`: front end, lowering\n"
               "and our passes. `wasm`: source to `.wasm` file. All include process start.\n\n")
    rows = []
    for config, measure in [("none", "ir"), ("all", "ir"), ("none", "wasm"),
                            ("all", "wasm"), ("none", "build"), ("all", "build"),
                            ("llvm-O2", "build"), ("all+llvm-O2", "build")]:
        rows.append([config, measure]
                    + [f"{p.compile[config, measure] * 1000:.1f}" for p in programs])
    report += table(["passes", "measure", *names], rows)

    report += "\n## Wasm module size in bytes\n\n"
    report += table(["passes", *names],
                    [[c] + [str(p.size[c]) for p in programs]
                     for c in ["none", "all"]])
    args.output.write_text(report)
    print(report)


if __name__ == "__main__":
    main()
