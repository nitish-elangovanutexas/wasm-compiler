# wasm-compiler

A small statically typed language: C++20 compiler with an interpreter, its own
SSA IR and passes, and an LLVM 18 native backend. A Wasm backend comes later.
`SPEC.md` is normative; `DESIGN.md` is the plan and milestones;
`WALKTHROUGH.md` records decisions and real bugs.

## Commands

```sh
cmake -S . -B build -G Ninja -DWC_WERROR=ON      # -DWC_LLVM=OFF: no backend
cmake --build build
ctest --test-dir build -j "$(nproc)" --output-on-failure

# after an intended change in output, then read the diff
python3 tests/run_golden.py --wcc build/wcc --suite run --update  # tokens|ast|diag|run|ir

build/wc_difftest --seed 1 --count 1000 --full   # interpreter vs native, 8 variants
build/wc_difftest --print 42                     # the program for a seed
tests/mutation_check.py                          # can the random tests fail? (slow)
bench/run.py --wcc build/wcc                     # rewrites bench/RESULTS.md; idle machine

# sanitizers and fuzzing (seconds as the second argument)
cmake -S . -B build-fuzz -G Ninja -DWC_FUZZ=ON -DCMAKE_CXX_COMPILER=clang++-18
cmake --build build-fuzz && ctest --test-dir build-fuzz -j "$(nproc)"
fuzz/run.sh build-fuzz 60
```

## Layout

- `src/core/`: front end, interpreter, IR (`ir`, `lower`, `verifier`,
  `dominators`) and passes (`constfold`, `cse`, `licm`, `inline`, `dce`,
  `pipeline`). No LLVM, no OS calls.
- `src/llvm/`: LLVM backend and linking.
- `src/runtime/`: `shared.{h,cpp}` (trap messages, limits, number formatting) is
  used by the interpreter and native programs; `native.cpp` is the runtime.
- `src/gen/`: random program generator.
- `tools/`: `wcc` and `wc_difftest`. OS-specific code lives here and in the
  runtime and linker.
- `tests/programs/`: sample programs; `tests/golden/`: tokens, AST, diagnostics,
  IR; `tests/unit/`: C++ tests with their own tiny harness.
- `fuzz/`, `bench/`.

## Invariants

- The interpreter is the oracle. Change `SPEC.md` first when changing behaviour.
- No pass may remove, duplicate or reorder a trap or a print. Ask
  `ir::mayTrap` and check memory effects before moving or deleting.
- Calls are bracketed by `enter`/`leave`; inlining keeps them.
- Every recursive walk over syntax or types is bounded by `src/core/limits.h`.
  Hostile input gives a diagnostic, never a crash.
- The interpreter keeps program recursion on the heap (task, value, place and
  frame stacks). Never make it recurse on the host for a program call or a
  syntax node; a unit test runs the deepest recursion on a 256 KiB thread.
- Native programs run on a 2 GiB stack.
- Limits in `SPEC.md` section 8 are language semantics, not tuning knobs.
- Float ops are never contracted or reassociated (`-ffp-contract=off`).
- In `src/gen/`, never draw from the random source twice in one expression:
  C++ operand order is unspecified. A unit test pins the output hash.

## Conventions

- C++20, `namespace wc`, two-space indent, `camelCase` functions, members end `_`.
- Warnings are errors in CI. No external test dependencies.
- Small logical commits, pushed to `main`.
- Publish only measured numbers.

## Status

- Part 1 (front end, interpreter): done.
- Part 2 (SSA IR, passes, native backend, differential testing, benchmarks):
  done.
- Part 3 (Wasm emitter, playground): not started.

CI (`.github/workflows/ci.yml`): GCC, Clang, and ASan/UBSan with a 60 s fuzz
run; a few minutes in total. Check with `gh run list`.

Next ideas, by benchmark impact: promote aggregate slots and register-friendly
code at -O0, bounds-check elimination, removing redundant `enter`/`leave`.
