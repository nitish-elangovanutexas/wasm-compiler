# wasm-compiler

A small statically typed language, compiled to native code through its own SSA
intermediate representation and LLVM. Written in C++20. A WebAssembly backend and
browser playground are planned and **not yet implemented**.

```
struct Account { balance: int, history: [int; 4] }

fn deposit(a: Account, slot: int, amount: int) -> Account {
    a.history[slot] = amount;      // traps if slot is out of range
    a.balance = a.balance + amount;
    return a;                      // structs are values: the caller's is unchanged
}

fn main() {
    var empty = Account { balance: 0, history: [0; 4] };
    var account = empty;
    var i = 0;
    while (i < 4) {
        account = deposit(account, i, 10 * (i + 1));
        i = i + 1;
    }
    print(account.balance);        // 100
    print(empty.balance);          // 0
    print(float(account.balance) / 3.0);   // 33.333333333333336
    print(account.history[i]);     // trap: array index out of bounds at 20:26
}
```

## What is here

- Hand-written lexer and parser with error recovery; a type checker with definite
  initialisation; caret diagnostics with error codes.
- A tree-walking interpreter that serves as the reference.
- SSA IR with a verifier; inlining, constant folding, CSE, loop-invariant code
  motion and dead code elimination, each switchable.
- LLVM 18 backend producing native Linux executables that print and trap exactly
  as the interpreter does.
- Golden tests, a libFuzzer target, a random program generator and differential
  testing of native builds against the interpreter.

The behaviour of every program is fixed by [SPEC.md](SPEC.md). Design decisions
and bugs are in [WALKTHROUGH.md](WALKTHROUGH.md). Measurements
are in [bench/RESULTS.md](bench/RESULTS.md).

## Build and test

Needs CMake 3.22+, Ninja, Python 3, a C++20 compiler (GCC 13 or Clang 18) and
LLVM 18 development files. On Ubuntu 24.04:

```sh
sudo apt-get install ninja-build cmake g++ llvm-18-dev libzstd-dev zlib1g-dev
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build -j "$(nproc)" --output-on-failure
```

Without LLVM, `-DWC_LLVM=OFF` builds the front end and interpreter only.

## Use

```sh
build/wcc --run program.wc                  # interpret
build/wcc --build -o program program.wc     # compile to an executable
build/wcc --emit-ir --passes=none program.wc
build/wcc --check program.wc                # diagnostics only
```

`wcc` with no arguments lists every mode. A trap prints one line to standard error
and exits with status 101.

Differential testing and benchmarks:

```sh
build/wc_difftest --seed 1 --count 1000 --full
build/wc_difftest --print 42                # show the program for a seed
bench/run.py --wcc build/wcc                # rewrites bench/RESULTS.md
```

Last long run (2026-12-23): `--seed 100000 --count 2000 --full` compared 2000
programs, 335 of them ending in a trap, across the interpreter and 8 native
configurations, with 0 mismatches.
