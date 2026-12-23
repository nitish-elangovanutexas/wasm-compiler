# Language specification

This document is normative. The interpreter (`src/core/interp.cpp`) implements it
directly and is the oracle for differential testing. A native or Wasm build of a
program must write exactly the same bytes to standard output, stop with the same
trap (if any) and exit with the same code.

## 1. Lexical structure

Source files are byte strings. Outside comments only ASCII is allowed.

- Whitespace: space, tab, carriage return, newline.
- Comments: `//` to the end of the line. There are no block comments.
- Identifiers: `[A-Za-z_][A-Za-z0-9_]*`, excluding keywords.
- Keywords: `fn struct var if else while return true false int float bool`.
- Integer literals: `[0-9]+`. Value must be at most 2^63 - 1. The single
  exception is `9223372036854775808` written directly after a unary minus.
- Float literals: `[0-9]+ '.' [0-9]+ ([eE] [+-]? [0-9]+)?` or
  `[0-9]+ [eE] [+-]? [0-9]+`. The value is the nearest IEEE-754 double
  (round-half-even). A literal that rounds to infinity is an error.
- A number immediately followed by a letter, digit or `_` is an error.
- Punctuation: `( ) { } [ ] , ; : . -> = == != < <= > >= + - * / % ! && ||`

Line and column numbers start at 1. Columns count bytes.

## 2. Grammar

```ebnf
program     = { struct_decl | fn_decl } ;
struct_decl = "struct" IDENT "{" field { "," field } [ "," ] "}" ;
field       = IDENT ":" type ;
fn_decl     = "fn" IDENT "(" [ param { "," param } [ "," ] ] ")" [ "->" type ] block ;
param       = IDENT ":" type ;
type        = "int" | "float" | "bool" | IDENT | "[" type ";" INT "]" ;

block       = "{" { statement } "}" ;
statement   = "var" IDENT [ ":" type ] [ "=" expr ] ";"
            | "if" "(" expr ")" block { "else" "if" "(" expr ")" block } [ "else" block ]
            | "while" "(" expr ")" block
            | "return" [ expr ] ";"
            | block
            | place "=" expr ";"
            | call ";" ;
place       = IDENT { "[" expr "]" | "." IDENT } ;

expr        = or ;
or          = and { "||" and } ;
and         = equality { "&&" equality } ;
equality    = relation [ ( "==" | "!=" ) relation ] ;
relation    = additive [ ( "<" | "<=" | ">" | ">=" ) additive ] ;
additive    = term { ( "+" | "-" ) term } ;
term        = unary { ( "*" | "/" | "%" ) unary } ;
unary       = ( "-" | "!" ) unary | postfix ;
postfix     = primary { "[" expr "]" | "." IDENT } ;
primary     = INT | FLOAT | "true" | "false" | IDENT | call
            | IDENT "{" IDENT ":" expr { "," IDENT ":" expr } [ "," ] "}"
            | ( "int" | "float" ) "(" expr ")"
            | "[" expr { "," expr } [ "," ] "]"
            | "[" expr ";" INT "]"
            | "(" expr ")" ;
call        = IDENT "(" [ expr { "," expr } [ "," ] ] ")" ;
```

Binary operators are left associative. Equality and relational operators do not
associate: `a < b < c` is a syntax error. Conditions are parenthesised and bodies
are braced, so there is no dangling `else` and no ambiguity between a block and a
struct literal.

## 3. Types

| Type | Values | Size in words |
|---|---|---|
| `int` | 64-bit two's-complement integers | 1 |
| `float` | IEEE-754 binary64 | 1 |
| `bool` | `true`, `false` | 1 |
| `[T; N]` | exactly `N >= 1` values of `T` | `N * words(T)` |
| `struct S` | one value per field | sum of field words |

Array types are equal when element type and length are equal. Struct types are
nominal. A struct may not contain itself, directly or through arrays or other
structs.

**Value semantics.** Assigning, passing, returning and storing an array or struct
copies the whole value. There are no references or pointers, so no two names ever
alias.

**No implicit conversions.** Both operands of an operator have the same type.
`float(e)` converts an `int` (rounding to nearest, ties to even). `int(e)`
converts a `float`, truncating toward zero and saturating: NaN gives 0, values
at or above 2^63 give 2^63 - 1, values at or below -2^63 give -2^63.

## 4. Names and declarations

Structs, functions and variables live in three separate namespaces; syntax
determines which is meant. Structs and functions are visible everywhere in the
file, in any order. There is no overloading. `print` is built in and cannot be
redefined.

A variable is visible from the end of its declaration to the end of the enclosing
block. A nested block may shadow an outer variable; redeclaring a name in the same
block is an error. Function parameters belong to the outermost block of the body
and are mutable copies.

`var x: T = e;` declares and initialises, `var x = e;` takes the type from `e`,
`var x: T;` declares without a value.

A program must define `fn main()` with no parameters and no return type.

## 5. Static flow rules

A statement **falls through** unless it is one of:

- `return`;
- `if` with an `else` where no branch falls through;
- `while (true)` with the literal `true` as condition (there is no `break`);
- a block containing a statement that does not fall through.

Rules:

1. A statement after one that does not fall through, in the same block, is an
   error (unreachable).
2. The body of a function with a return type must not fall through.
3. **Definite initialisation.** A variable must be assigned on every path before
   it is read. After `if`, a variable is initialised if it is initialised at the
   end of every branch that falls through (an absent `else` is a branch that does
   nothing). Assignments inside a `while` body do not count after the loop.
4. Aggregates are initialised as a whole. `a[i] = e` and `s.f = e` require `a`
   or `s` to be initialised already.

## 6. Evaluation

Evaluation is strictly **left to right**: binary operands, call arguments, array
elements, struct literal fields (in the order written, not declared), and base
before index.

- `&&` and `||` evaluate the right operand only if needed.
- For `place = e`, the place is evaluated first, including every index and its
  bounds check, then `e`, then the store.
- `[v; N]` evaluates `v` once and copies it `N` times.
- An index is bounds checked immediately after it is evaluated.
- A call evaluates all arguments, then checks the recursion limits (section 8),
  then runs the body.

## 7. Operators

| Operator | Operand types | Result | Notes |
|---|---|---|---|
| `+ - *` | int | int | wraps modulo 2^64 |
| `/` | int | int | truncates toward zero; traps (section 8) |
| `%` | int | int | sign of the dividend; `x % -1` is 0; traps on 0 |
| `+ - * /` | float | float | IEEE-754, round-to-nearest-even; no traps |
| unary `-` | int, float | same | `-(-9223372036854775808)` wraps to itself |
| `== !=` | int, float, bool | bool | |
| `< <= > >=` | int, float | bool | |
| `! && \|\|` | bool | bool | |

Float comparisons follow IEEE-754: every comparison with NaN is false except
`!=`, and `0.0 == -0.0`. Each float operation is rounded on its own; fused
multiply-add contraction and reassociation are not permitted. NaN sign and payload
bits are not observable by any program.

## 8. Traps

A trap stops the program immediately. Output written before the trap stays.
The message below is written to standard error and the exit code is **101**.

```
trap: <kind> at <line>:<column>
```

| Kind | Cause | Reported position |
|---|---|---|
| `integer division by zero` | `/` or `%` with right operand 0 | the operator |
| `integer overflow` | `/` with `-9223372036854775808 / -1` | the operator |
| `array index out of bounds` | index `< 0` or `>= N` | the `[` |
| `stack overflow` | a recursion limit is exceeded | the function name at the call |

A constant out-of-range index or constant division by zero is not a compile error;
it traps when executed.

**Recursion limits.** Each function has a static *frame size* in words: the sizes
of its parameters and declared variables, plus the size of every array literal,
struct literal and aggregate-returning call written in its body. A call traps with
`stack overflow` if, counting the new call,

- more than **5000** calls would be active (`main` counts as one), or
- the frame sizes of all active calls would add up to more than **4194304** words.

These limits are part of the language, so every implementation traps at the same
call.

## 9. Output

`print(e);` takes one `int`, `float` or `bool`, writes its text and a newline.
It has no value and is only a statement.

- `int`: decimal, `-` for negatives.
- `bool`: `true` or `false`.
- `float`:
  - NaN (any sign or payload): `nan`. Infinities: `inf`, `-inf`.
  - Zero: `0.0` or `-0.0`.
  - Otherwise take the shortest decimal digit string `d1...dk` that rounds back to
    the same double (closest to the true value if several are equally short), with
    `n` such that the value is `0.d1...dk * 10^n`. If `-6 < n <= 21`, write it
    positionally with at least one digit on each side of the point (`100.0`,
    `0.000001`, `3.25`). Otherwise write `d1`, then `.d2...dk` if `k > 1`, then
    `e`, a sign and `n - 1` (`1e+21`, `1.5e-7`).

The digits and the positional/exponential switch are those of ECMAScript
`Number.prototype.toString`; the differences are `.0` on integral values, `-0.0`,
`nan` and `inf`.

## 10. Implementation limits

Exceeding one is a compile error.

| Limit | Value |
|---|---|
| Nesting depth of expressions, statements and types | 200 |
| Syntax nodes in one function | 10000 |
| Array length | 65536 |
| Size of any type, in words | 65536 |
| Frame size of one function, in words | 65536 |
| Source file size | 16 MiB |

The nesting depth of an expression is the height of its syntax tree, so a long
chain such as `a + b + c + ...` counts one level per operator. `else if` chains
do not add depth.

## 11. Diagnostics

Errors are reported as `file:line:column: error[CODE]: message`, followed by the
source line and a caret marker. Several errors are reported per run (at most 50).
Type checking runs only if parsing succeeded.

| Code | Meaning |
|---|---|
| E0101 | invalid character |
| E0102 | malformed number literal |
| E0103 | integer literal out of range |
| E0104 | float literal out of range |
| E0201 | unexpected token |
| E0202 | nesting too deep |
| E0203 | chained comparison |
| E0204 | expression statement is not a call |
| E0205 | invalid assignment target |
| E0206 | invalid array length |
| E0301 | unknown variable |
| E0302 | unknown function |
| E0303 | unknown type |
| E0304 | duplicate definition |
| E0305 | unknown field |
| E0306 | reserved name |
| E0307 | missing or malformed `main` |
| E0401 | mismatched types |
| E0402 | operator not defined for this type |
| E0403 | wrong number of arguments |
| E0404 | indexing a non-array |
| E0405 | field access on a non-struct |
| E0406 | struct literal has a missing or repeated field |
| E0407 | call without a value used as a value |
| E0408 | variable needs a type or an initialiser |
| E0409 | recursive struct |
| E0410 | implementation limit exceeded |
| E0411 | invalid conversion |
| E0501 | variable may be uninitialised |
| E0502 | missing return |
| E0503 | unreachable statement |
