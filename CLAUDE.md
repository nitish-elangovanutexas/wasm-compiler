# wasm-compiler

A small statically typed language: C++20 compiler with an interpreter, its own
SSA IR and passes, an LLVM 18 native backend, its own WebAssembly emitter and a
browser playground. `SPEC.md` is normative; `DESIGN.md` is the plan and
milestones; `WALKTHROUGH.md` records decisions and real bugs.

## Commands

```sh
cmake -S . -B build -G Ninja -DWC_WERROR=ON      # -DWC_LLVM=OFF: no native backend
cmake --build build
ctest --test-dir build -j "$(nproc)" --output-on-failure   # Wasm tests need node and wabt

# after an intended change in output, then read the diff
python3 tests/run_golden.py --wcc build/wcc --suite run --update  # tokens|ast|diag|run|ir
python3 tests/check_examples.py --wcc build/wcc  # playground examples

build/wc_difftest --seed 1 --count 1000 --full   # --target native|wasm without one of them
build/wc_difftest --print 42                     # the program for a seed
tests/mutation_check.py                          # can the random tests fail? (slow)

# sanitizers and fuzzing (seconds as the second argument)
cmake -S . -B build-fuzz -G Ninja -DWC_FUZZ=ON -DCMAKE_CXX_COMPILER=clang++-18
cmake --build build-fuzz && ctest --test-dir build-fuzz -j "$(nproc)"
fuzz/run.sh build-fuzz 60

# playground (needs Emscripten; CI does this and drives it in Chrome)
emcmake cmake -S . -B build-web && cmake --build build-web
node tests/web/browser_test.mjs --site build-web/site --wcc build/wcc --screenshots shots

# GitHub: benchmarks and a 100000-program Wasm differential run
gh workflow run bench          # then: gh run download <id> -n results -D bench
gh workflow run differential
```

## Layout

- `src/core/`: front end, interpreter, IR (`ir`, `lower`, `verifier`,
  `dominators`, `callgraph`) and passes (`inline`, `promote`, `constfold`, `cse`,
  `licm`, `bce`, `frames`, `dce`, ordered in `pipeline`). No LLVM, no OS calls.
- `src/wasm/`: IR to Wasm (`emit`), binary (`encode`) and text (`text`) writers.
  No LLVM.
- `src/llvm/`: LLVM backend and linking.
- `src/runtime/`: `shared.{h,cpp}` (trap messages, limits, number formatting) is
  used by the interpreter and native programs; `native.cpp` is the runtime.
- `src/web/`: what the playground shows (`playground.cpp`) and its Emscripten
  exports. `web/`: the static page, worker, examples, and `runtime.js`, the Wasm
  host also used by `tools/wasm_host.mjs`.
- `src/gen/`: random program generator.
- `tools/`: `wcc`, `wc_difftest`, `wasm_host.mjs`. OS-specific code lives here
  and in the runtime and linker.
- `tests/programs/`: sample programs; `tests/golden/`: tokens, AST, diagnostics,
  IR; `tests/unit/`: C++ tests with their own tiny harness; `tests/wasm/`,
  `tests/web/`.
- `fuzz/`, `bench/`.

## Invariants

- The interpreter is the oracle. Change `SPEC.md` first when changing behaviour.
- No pass may remove, duplicate or reorder a trap or a print. Ask
  `ir::mayTrap` and check memory effects before moving or deleting.
- An `elem.addr` marked `proven` must not move: the proof holds only where it is.
- Calls are bracketed by `enter`/`leave`; inlining keeps them. Only `frames`
  removes them, and it runs after the passes that move code.
- Every recursive walk over syntax or types is bounded by `src/core/limits.h`.
  Hostile input gives a diagnostic, never a crash.
- The interpreter keeps program recursion on the heap (task, value, place and
  frame stacks). Never make it recurse on the host for a program call or a
  syntax node; a unit test runs the deepest recursion on a 256 KiB thread.
- Native programs run on a 2 GiB stack; Wasm relies on the host's (the Node
  runner asks for 256 MiB, the playground falls back to the interpreter).
- `web/runtime.js` formats floats and traps as `src/runtime/shared.cpp` does;
  the `format-js` test compares them.
- Limits in `SPEC.md` section 8 are language semantics, not tuning knobs.
- Float ops are never contracted or reassociated (`-ffp-contract=off`).
- In `src/gen/`, never draw from the random source twice in one expression:
  C++ operand order is unspecified. A unit test pins the output hash.

## Conventions

- C++20, `namespace wc`, two-space indent, `camelCase` functions, members end `_`.
- Warnings are errors in CI. No external test dependencies, and none for the page.
- Small logical commits, pushed to `main`.
- Publish only measured numbers. `bench/RESULTS.md` is generated.

## Status

All three milestones are done: front end and interpreter; IR, passes, native
backend; Wasm emitter, playground, benchmarks. The playground is live at
https://nitish-elangovanutexas.github.io/wasm-compiler/; `pages.yml` deploys it
on each push to `main` and tests the live page.

CI (`.github/workflows/ci.yml`): GCC (with a 5000-program Wasm differential run),
Clang, ASan/UBSan with a 60 s fuzz run, and the playground in Chrome. Check with
`gh run list`.

Ideas not taken up: register-friendly native code at -O0, packing the two
recursion counters into one, block merging before emission.
