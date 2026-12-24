# wasm-compiler design

## Goal

A small statically typed language with a compiler written in C++, producing native binaries and WebAssembly, plus a browser playground.

## Language

Types: int, float, bool, fixed-size arrays and structs. Functions, recursion, local variables, if, while, return and a built-in print. No garbage collector, closures or generics in version one.

## Pipeline

| Stage | Output |
|---|---|
| Lexer and hand-written parser | AST with source locations |
| Name resolution and type checker | Typed AST with clear error messages |
| Lowering | Own SSA-form intermediate representation |
| Optimization passes | Constant folding, dead code elimination, common subexpression elimination, inlining, loop-invariant code motion, slot promotion, bounds-check elimination, recursion-check removal |
| LLVM backend | Native binary |
| Own WebAssembly emitter | Wasm module |

The WebAssembly path does not depend on LLVM, so the compiler itself can be built with Emscripten and run entirely in the browser.

## Testing

Golden tests for every stage, a suite of sample programs with expected output, and differential testing: random programs must print the same result with passes on, passes off, native and Wasm.

## Milestones

| Dates | Done when |
|---|---|
| Dec 23-29 | Parser and type checker pass golden tests; an interpreter runs sample programs |
| Dec 30-Jan 5 | SSA IR, LLVM native code, first optimization passes |
| Jan 6-11 | Wasm emitter, playground, fuzzing, benchmarks, README |

Change from the first plan: front-end fuzzing, the native benchmarks and the
README moved from the third milestone into the first two, so that each part is
tested and measured when it lands. The third keeps the Wasm emitter, the
playground and their tests. Exact language semantics are in `SPEC.md`.

## Measurements to publish

Runtime speedup from each pass with LLVM optimization off, comparison with LLVM -O2, compile time, and the number of fuzzed programs checked.

## Out of scope

Modules, a standard library, a debugger, editor tooling.
