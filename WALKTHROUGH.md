# Walkthrough

How the compiler works, why it works that way, and what went wrong on the way.
`SPEC.md` is the language; `DESIGN.md` the plan.

## The path of a program

```
source ─ lexer ─ parser ─ checker ─┬─ interpreter            (oracle)
                                   └─ lower ─ SSA IR ─ passes ─ LLVM ─ executable
```

Everything left of "LLVM" is in `src/core/` and depends on neither LLVM nor the
operating system.

## Design decisions

Each with what was rejected.

**The specification fixes every behaviour, so "same output" is a fair test.**
Overflow wraps, traps are listed with their positions, evaluation is left to
right, the recursion limits are numbers, and float text is defined digit by
digit. *Rejected:* leaving stack depth to the host. A native binary and an
interpreter would then fail at different points and differential testing could
not compare them.

**Recursion limits count calls and declared frame words** (`SPEC.md` §8).
*Rejected:* a call-depth limit alone. A function with a 512 KiB array recursing
5000 times would need gigabytes of native stack, segfaulting where the
interpreter (which stores frames on the heap) carried on.

**Saturating `int(float)`.** NaN becomes 0 and out-of-range values clamp, which is
exactly `llvm.fptosi.sat` and Wasm's `trunc_sat`. *Rejected:* a fifth trap kind,
which buys nothing and needs a check in every backend.

**NaN prints as `nan`.** x86 produces a negative NaN for `0.0/0.0`, other targets
a positive one. With one spelling and no way to inspect bits, NaN sign and payload
are unobservable, so constant folding on the host is safe. *Rejected:* canonical
NaN bits after every float operation, which costs speed to preserve something no
program can see.

**Hand-written parser with a flat `else if` list** (`src/core/parser.cpp`).
*Rejected:* a parser generator (worse errors and recovery) and nesting `else if`
as an `if` inside `else`, which would make an ordinary long chain hit the nesting
limit.

**Parenthesised conditions.** *Rejected:* `if x {`, which makes `x {` ambiguous
with a struct literal and needs a context flag in the parser.

**A tree-walking interpreter with an explicit stack** (`src/core/interp.cpp`). A
task is a syntax node plus how far it has got; values, storage addresses and
frames have stacks of their own. Program recursion is bounded by memory, not by
the host stack, which matters in a browser. The first version recursed in C++ and
needed a 2 GiB thread; it was easier to read, and about twice as fast (measured
on `fib`, `sieve` and `matmul` when it was replaced). The rewrite was checked
against it on 20000 random programs and every sample program, with no
difference. *Rejected:* a bytecode VM, which would be a second compiler needing
its own oracle.

**SSA built directly from the AST** with Braun et al.'s algorithm
(`src/core/lower.cpp`). *Rejected:* emitting loads and stores and then promoting
them with dominance frontiers. That needs a second pass and more machinery for a
language whose control flow is already structured.

**Aggregates stay in memory.** Scalars are SSA values; arrays and structs are
slots addressed by `field.addr` and `elem.addr`. *Rejected:* SSA aggregate values
with insert/extract, which LLVM handles badly and which would copy whole arrays
on every element store.

**The bounds check is the address computation.** `elem.addr` traps, so a load
depends on its check through ordinary data flow and no pass can separate them.
*Rejected:* a separate `check` instruction followed by plain address arithmetic,
where every pass would have to know about the hidden ordering.

**Recursion accounting is explicit: `enter`, `call`, `leave`.** The inliner
replaces only the `call`. *Rejected:* checking inside the callee's prologue (the
check would move when inlined and would report the wrong position), or forbidding
inlining near recursion.

**No use lists.** Passes collect a replacement map and rewrite operands once
(`ir::replaceAllUses`). *Rejected:* LLVM-style use lists, a second invariant to
keep correct for a speed-up this compiler does not need.

**A verifier after lowering and after every pass** (`src/core/verifier.cpp`),
always on. It checks terminators, phi/predecessor agreement, dominance of every
use, types, and that `enter`/`leave` nest on every path.

**The backend emits no undefined behaviour** (`src/llvm/backend.cpp`), so LLVM's
own optimiser can be run on it unchanged.

## Bugs that happened

Only real ones. Differential testing has so far found **no mismatch** between the
interpreter and compiled code; the bugs below are in the tooling, the tests and
the compiler's own robustness.

### 1. Random programs differed between compilers

- **Repro:** `wc_difftest --print N` built with GCC and with Clang. All of the
  first 200 seeds differed.
- **Cause:** expressions such as `intLiteral() + " * " + intLiteral()`. C++ leaves
  operand evaluation order unspecified, and both calls draw from one random
  generator.
- **Why it mattered:** a failing seed reported by CI would not reproduce on a
  developer's machine.
- **Fix:** each draw is its own statement (`src/gen/generator.cpp`), and
  `tests/unit/generator_test.cpp` pins a hash of the output, so both CI compilers
  must agree.

### 2. The random tests could not see a broken inliner

- **Repro:** make the inliner delete `enter`/`leave` (the
  `inline-drops-depth-check` entry in `tests/mutation_check.py`). 300 random
  programs in eight configurations reported nothing.
- **Cause:** programs overflowed only inside recursive functions, which are never
  inlined. No program hit the depth limit at a call the inliner removes.
- **Fix:** the generator now often gives a recursive function a small leaf called
  at the bottom, and picks depths around the limit.
  `tests/programs/trap_recursion_leaf.wc` covers the exact case by hand.

### 3. One missing brace was reported twice

- **Repro:** `tests/golden/diag/unclosed.wc` printed `expected '}', found 'fn'`
  twice, at the same place.
- **Cause:** every block still open fails on the same token during recovery.
- **Fix:** `Diagnostics::error` drops a repeat of the previous message at the same
  position.
