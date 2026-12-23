# wasm-compiler

A small statically typed language: C++20 compiler with an interpreter, and (in
progress) an SSA IR, LLVM 18 native backend and later a Wasm backend.
`SPEC.md` is normative; `DESIGN.md` is the plan and milestones.

## Commands

```sh
cmake -S . -B build -G Ninja -DWC_WERROR=ON
cmake --build build
ctest --test-dir build --output-on-failure

# after an intended change in output, then read the diff
python3 tests/run_golden.py --wcc build/wcc --suite run --update   # tokens|ast|diag|run

# sanitizers
cmake -S . -B build-asan -G Ninja -DWC_SANITIZE=ON -DCMAKE_CXX_COMPILER=clang++-18

# fuzzing (seconds as the second argument)
cmake -S . -B build-fuzz -G Ninja -DWC_FUZZ=ON -DCMAKE_CXX_COMPILER=clang++-18
cmake --build build-fuzz && fuzz/run.sh build-fuzz 60
```

## Layout

- `src/core/`: front end and interpreter. No LLVM, no OS calls.
- `src/runtime/shared.{h,cpp}`: trap messages, limits and number formatting used
  by both the interpreter and native programs.
- `tools/`: `wcc` command line. OS-specific code lives only here.
- `tests/programs/`: sample programs; `tests/golden/`: tokens, AST, diagnostics;
  `tests/unit/`: C++ tests with their own tiny harness.
- `fuzz/`: libFuzzer target and dictionary.

## Invariants

- The interpreter is the oracle. Change `SPEC.md` first when changing behaviour.
- Every recursive walk over syntax or types is bounded by `src/core/limits.h`.
  Hostile input gives a diagnostic, never a crash.
- The interpreter recurses on the host stack. `tools/big_stack.h` reserves 1 GiB;
  `tests/programs/deepest_stack.wc` uses about 480 MB in release and 690 MB under
  ASan. Rerun it if `evaluate` or its callees get bigger frames.
- Limits in `SPEC.md` section 8 are language semantics, not tuning knobs.
- Float ops are never contracted or reassociated (`-ffp-contract=off`).

## Conventions

- C++20, `namespace wc`, two-space indent, `camelCase` functions, members end `_`.
- Warnings are errors in CI. No external test dependencies.
- Small logical commits, pushed to `main`.

## Status

Part 1 (milestone Dec 23-29: front end and interpreter): implemented, tests pass.

CI: `.github/workflows/ci.yml` exists locally but is **not pushed**: the `gh`
token lacks the `workflow` scope. Fix with
`gh auth refresh -h github.com -s workflow`, then commit and push that directory.

Part 2 (SSA IR, native code, passes): not started.
