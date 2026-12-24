# wasm-compiler

A compiler for a small statically typed language, written in C++20: its own SSA
intermediate representation and optimization passes, a native backend through
LLVM, a WebAssembly backend written from scratch, and a playground that runs the
whole compiler in the browser.

**[Try it in your browser](https://nitish-elangovanutexas.github.io/wasm-compiler/)**

![The playground: a program on the left, and on the right the IR after
bounds-check elimination, with the changed line highlighted](docs/playground.png)

Every program behaves the same way everywhere. [SPEC.md](SPEC.md) fixes every
case, including overflow, run-time traps with their positions, recursion limits
and the digits of a printed float, and random programs check that the
interpreter, the native code and the Wasm agree byte for byte.

## The language

```
struct Vec { x: float, y: float }
struct Body { at: Vec, speed: Vec }

fn step(b: Body, dt: float) -> Body {
    b.at.x = b.at.x + b.speed.x * dt;        // `b` is a copy
    b.at.y = b.at.y + b.speed.y * dt;
    return b;
}

fn fib(n: int) -> int {
    if (n < 2) {
        return n;
    } else if (n > 90) {
        return -1;
    }
    return fib(n - 1) + fib(n - 2);
}

fn main() {
    var start = Body { at: Vec { x: 0.0, y: 0.0 }, speed: Vec { x: 1.0, y: 2.0 } };
    var later = step(start, 0.5);
    print(later.at.y);                       // 1.0
    print(start.at.y);                       // 0.0: unchanged

    var squares = [0; 5];                    // type is [int; 5]
    var i = 0;
    while (i < 5) {
        squares[i] = i * i;
        i = i + 1;
    }
    var copy = squares;                      // copies all five
    copy[4] = 100;
    print(squares[4]);                       // 16
    print(fib(20));                          // 6765
    print(float(squares[3]) / 2.0);          // 4.5: conversions are explicit
    print(int(-7.9));                        // -7
    print(9223372036854775807 + 1);          // -9223372036854775808: wraps
    print(squares[i]);                       // trap: array index out of bounds at 38:18
}
```

- Types: `int` (64-bit), `float` (double), `bool`, fixed-size arrays, structs.
- Arrays and structs are values: assigning or passing one copies it.
- Every variable must be assigned before it is read, on every path.
- Division by zero, overflow in division, out-of-bounds indexing and more than
  5000 active calls stop the program with a trap naming the line and column.
- Not included: strings, a heap, closures, generics, `for`, `break`.

## How it works

```mermaid
flowchart LR
  src[source] --> lex[lexer] --> parse[parser] --> check[type checker]
  check --> interp[interpreter<br/><i>the reference</i>]
  check --> lower[lowering] --> ir[SSA IR] --> passes[passes]
  passes --> llvm[LLVM 18] --> exe[Linux executable]
  passes --> emit[Wasm emitter] --> wasm[.wasm module]
  wasm --> host[Node or browser]
```

Everything but the box marked LLVM is this repository's own code. The front end,
the IR, the passes and the Wasm emitter need neither LLVM nor the operating
system, which is why the same code runs in the browser.

| Pass | What it does |
|---|---|
| `inline` | replaces calls to small functions with their bodies |
| `promote` | turns struct fields and constant-index elements into SSA values |
| `constfold` | evaluates and simplifies constant expressions and branches |
| `cse` | reuses a value already computed |
| `licm` | moves invariant computations out of loops |
| `bce` | proves array indices in range with an interval analysis |
| `frames` | removes recursion-limit bookkeeping that cannot make a difference |
| `dce` | removes what is never used |

No pass may remove, duplicate or reorder a print or a trap. A verifier runs after
lowering and after every pass. Each pass can be switched on by itself
(`--passes=licm,dce`), which is how they are tested and measured.

## How it is tested

- Golden tests for tokens, syntax trees, diagnostics, IR and program output, the
  last repeated natively and in Wasm with each pass alone, none and all.
- Differential testing: a generator writes random programs, including ones that
  trap, and every build must print the same bytes and stop the same way as the
  interpreter.
- Every Wasm module in those runs is checked by `wasm-validate` (wabt), and the
  text output is assembled by `wat2wasm` and compared with the binary.
- A libFuzzer target and AddressSanitizer/UBSan builds in CI.
- Planted bugs (`tests/mutation_check.py`) to show that the random programs can
  fail.
- The playground is driven in headless Chrome.

Last long run of the Wasm backend (2026-12-23, `gh workflow run differential`):
100,000 random programs, each in 10 configurations, so 1,000,000 modules
validated and run, with **0 mismatches**. 20,048 of the programs ended in a trap:
14,222 out of bounds, 2,944 division by zero, 1,885 stack overflow and 997
integer overflow.

The native backend, on the same code: 10,000 programs (seeds from 2000000), each
in 11 configurations including LLVM -O2, with 0 mismatches; 1,982 of them ended
in a trap.

## Measurements

Seven programs, seven runs each, best time, on a GitHub-hosted runner (AMD EPYC
9V74, 2 logical processors, a shared virtual machine; Node 24, LLVM 18). All
tables, the spread between runs and the method are in
[bench/RESULTS.md](bench/RESULTS.md).

Seconds with all our passes (Wasm excludes Node's start-up):

| build | calls | fib | invariant | matmul | nbody | sieve | vectors |
|---|---|---|---|---|---|---|---|
| native | 0.770 | 0.562 | 0.493 | 0.904 | 0.357 | 0.461 | 0.588 |
| native + LLVM -O2 | 0.740 | 0.387 | 0.159 | 0.098 | 0.264 | 0.165 | 0.088 |
| Wasm in Node | 0.799 | 0.739 | 0.547 | 0.175 | 0.752 | 0.720 | 0.403 |

Speed-up over no passes, geometric mean of the seven:

| | inline | promote | constfold | cse | licm | bce | frames | dce | all |
|---|---|---|---|---|---|---|---|---|---|
| native, LLVM optimisation off | 1.00 | 1.02 | 1.00 | 1.12 | 1.00 | 1.12 | 1.07 | 1.00 | **1.41** |
| Wasm in Node | 1.08 | 1.08 | 1.02 | 1.11 | 1.01 | 1.11 | 1.09 | 0.99 | **1.86** |

- **LLVM -O2 is far ahead:** 3.76x over no passes, against our 1.41x. The native
  backend generates code at -O0, which keeps values in memory, and no pass of
  ours changes that. `fib`, `invariant`, `matmul` and `sieve` gain nothing
  natively.
- The passes work together more than alone. On `vectors`, natively, `inline`
  alone gives 0.93x and `promote` alone 1.15x, but all passes give 2.87x.
- Adding `promote`, `bce` and `frames` made native code 1.26x faster than the
  compiler with the first five passes, nearly all of it on `vectors` (3.15x),
  `calls` (1.40x) and `nbody` (1.16x).
- Much of the Wasm speed-up depends on the engine. With Node forced to use only
  its optimising compiler (`--no-liftoff`) the passes give 1.68x, almost all
  from `vectors`; the other six programs gain between nothing and 13%.
- Front end and passes take 11 to 13 ms including process start, the passes under
  2 ms of that. Emitting Wasm adds under 1 ms. A native executable takes
  59 to 67 ms to build.
- The interpreter became **1.9 to 2.7 times slower** when it was rewritten to
  keep program recursion off the host stack, which the playground needs.

## Build

Needs CMake 3.22+, Ninja, Python 3, a C++20 compiler (GCC 13 or Clang 18) and,
for the native backend, LLVM 18. On Ubuntu 24.04:

```sh
sudo apt-get install ninja-build cmake g++ llvm-18-dev libzstd-dev zlib1g-dev
cmake -S . -B build -G Ninja          # -DWC_LLVM=OFF: without the native backend
cmake --build build
ctest --test-dir build -j "$(nproc)" --output-on-failure
```

The Wasm tests are included when Node and wabt are installed
(`sudo apt-get install nodejs wabt`; CI uses Node 24).

```sh
build/wcc --run program.wc                    # interpret
build/wcc --build -o program program.wc       # native executable
build/wcc --emit-wasm -o program.wasm program.wc
node tools/wasm_host.mjs program.wasm         # run the module
build/wcc --emit-wat program.wc               # Wasm text
build/wcc --emit-ir --passes=none program.wc
build/wcc --check program.wc                  # diagnostics only
```

The playground needs [Emscripten](https://emscripten.org):

```sh
emcmake cmake -S . -B build-web
cmake --build build-web
python3 -m http.server -d build-web/site      # then open localhost:8000
```

`.github/workflows/pages.yml` publishes it to
[GitHub Pages](https://nitish-elangovanutexas.github.io/wasm-compiler/) on every
push to `main`, then tests the live page in Chrome.

## Limitations

- A Wasm module relies on the engine for call-stack space, and engines give
  different amounts. A program that recurses very deeply with large frames can
  exceed a browser's stack; the playground then runs it in the interpreter. The
  Node runner asks for a 256 MiB stack.
- Without `--llvm-O2`, native code is generated at -O0.
- The interpreter is a tree walker, written to be obviously right rather than
  fast.

## Layout

| Path | Contents |
|---|---|
| `src/core/` | front end, interpreter, IR and passes |
| `src/wasm/` | Wasm emitter, binary and text writers |
| `src/llvm/`, `src/runtime/` | native backend and what programs link with |
| `src/web/`, `web/` | the playground |
| `src/gen/`, `tools/`, `tests/`, `fuzz/`, `bench/` | testing and measuring |

[DESIGN.md](DESIGN.md) is the plan, [WALKTHROUGH.md](WALKTHROUGH.md) records
design decisions and the bugs that happened.

## License

[MIT](LICENSE)
