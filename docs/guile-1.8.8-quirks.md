# GNU Guile 1.8.8 Semantic Quirks & Spec Locks

This document records the intentional **GNU Guile 1.8.8** behavioral quirks that `guile_cpp` preserves for 100% compatibility with Guile 1.8.8 (including the official `test-suite/` and `tests/scheme-regressions/`).

> **Rule for Reviewers & Agents**: Before changing any behavior listed below to match R5RS, R7RS, C99, or Chez Scheme, consult the linked spec-lock tests first. Where GNU Guile 1.8.8 diverges from R5RS/C99/Chez, `guile_cpp` **intentionally matches GNU Guile 1.8.8** (unless explicitly marked as an upstream Guile 1.8.8 bug excluded in `tools/fuzz/oracle_diff.py`).

---

## 1. Numeric Tower (`src/numbers.cpp`)

| # | Behavior (GNU Guile 1.8.8 Spec Lock) | Difference vs R5RS / C99 / Chez | Locked By |
|---:|---|---|---|
| N1 | `(abs -0.0)` returns **`-0.0`** (preserves `-0.0` and `NaN`, matching `if (xx < 0.0) return -xx; else return x;`). | R5RS/IEEE-754 `fabs(-0.0)` returns `+0.0`. | `tests/scheme-regressions/numbers-abs-minmax-generic.scm` |
| N2 | `(min 0.0 -0.0)` → **`-0.0`**, `(min -0.0 0.0)` → **`0.0`**, `(max 0.0 -0.0)` → **`-0.0`**, `(max -0.0 0.0)` → **`0.0`** (equal inexact tie keeps the later inexact operand). | IEEE-754 `minNum`/`maxNum` is commutative. | `tests/scheme-regressions/minmax-signed-zero-tie.scm`, `numbers-abs-minmax-generic.scm`, `numbers-transcendentals-complex-minmax.scm` |
| N3 | `(string->number "12.13e141414")` / `"1e400"` throws **`out-of-range`** when decimal float exponent overflows IEEE-754 double (`ERANGE && isinf(d)`). | Chez/R7RS parse overflowing decimals to `±inf.0`. | `test-suite/tests/numbers.test:1378`, `numbers-transcendentals-complex-minmax.scm` |
| N4 | `(exp re±inf.0i)` returns **`+nan.0+nan.0i`**, which preserves `boot-9.scm`'s `(expt 0 1+1i) => (exp (* 1+1i (log 0))) => +nan.0+nan.0i` (and `(expt 0 -1+1i) => +nan.0+nan.0i`). Finite-imag complex real infinities (`(exp +inf.0+0.0i) => +inf.0`) use `std::exp`. | C99 Annex G.6.3.1 defines `cexp(-inf ± inf*i) = 0+0i`. | `tests/scheme-regressions/expt-zero-base-and-soft-port-ftell.scm`, `exp-powm-complex-bignum.scm`, `numbers-transcendentals-complex-minmax.scm` |
| N5 | `(expt 0 -k)` and `(integer-expt 0 -k)` for positive exact integer `k` return exact **`0`** (matching Guile 1.8.8 `scm_integer_expt`). | R5RS/Chez raise division-by-zero error. | `tests/scheme-regressions/expt-zero-base-and-soft-port-ftell.scm` |
| N6 | `(sqrt 0)` returns inexact **`0.0`**; `sqrt` and non-real `make-rectangular` return inexact floats/complexes. | Chez returns exact `0` / exact `3+4i`. | `test-suite/tests/numbers.test:3214` |
| N7 | `(number->string 255.0625 16)` returns **`"FF.1"`** (uppercase hex digits for inexact float radix-16 output). | Exact integers use lowercase hex (`"ff"`). | `test-suite/tests/numbers.test:1276` |
| N8 | Unary `(gcd x)` accepts any real number (exact integer, fraction, float, `±inf.0`, `+nan.0`) and returns `|x|` preserving `-0.0` (per N1), rejecting non-real complexes; `(lcm -6.0)` throws **`wrong-type-arg`** (exact integer required for `lcm`). | R5RS requires integer arguments for both `gcd` and `lcm`. | `tools/fuzz/oracle_diff.py` (real Guile 1.8.8 Oracle), `tests/scheme-regressions/numbers-abs-minmax-generic.scm` |
| N9 | `(string->number "-0+0i")` → `+0.0`, `(real-part (string->number "-0+1i"))` → `+0.0`, `(string->number "-0@0")` → `+0.0` (integer `-0` without decimal point parses as exact `0` before complex coercion). | Explicit `-0.0+0i` preserves `-0.0`. | `tools/fuzz/oracle_diff.py`, `numbers-transcendentals-complex-minmax.scm` |
| N10 | `(expt 0+1i k)` for `|k| % 4 == 3` yields `-0.0` real part (matching complex binary exponentiation `(-1+0i)*(0+1i)`). | Exact axis formula with `+0.0` differs in `-0.0` sign. | `tools/fuzz/oracle_diff.py` (`num-expt-15`) |
| N11 | Upstream Guile 1.8.8 **known broken behaviors** intentionally NOT mimicked (excluded in `tools/fuzz/oracle_diff.py`): `(rational? +nan.0) => #t`, `(even? +inf.0) => #t`, `(odd? +inf.0) => #t`, `(angle +nan.0) => pi`, `(log +nan.0) => nan+pi*i`, `(atan 0±1i) => +nan.0±inf.0i`, `hash` violating `equal?` on shared arrays, and GMP `mpz_get_d` truncating bignums `> 2^53` toward zero instead of IEEE-754 round-to-nearest. | `guile_cpp` uses mathematically sound IEEE-754 / `equal?`-consistent semantics. | `tools/fuzz/oracle_diff.py` |

---

## 2. Reader, Printer & Options (`src/read.cpp`, `src/print.cpp`, `src/options.cpp`)

| # | Behavior (GNU Guile 1.8.8 Spec Lock) | Locked By |
|---:|---|---|
| R1 | `print-options` `'quote-keywordish-symbols` is a 3-state option (`#f` / `'reader` / `'always`), modeled strongly as `enum class QuoteKeywordish { Never, Reader, Always }`. | `tests/scheme-regressions/read-print-props-options.scm` |
| R2 | Uniform array literals `#<rank>[tag][@lb][:len](...)` always require `(` immediately after the dimension/tag header (never arbitrary non-list datums). | `test-suite/tests/unif.test:528-549`, `read-print-props-options.scm` |
| R3 | Keywords containing backslashes print as `#:dir\file` verbatim; extended symbols escape backslashes. | `tests/scheme-regressions/write-keyword-backslash.scm`, `extended-symbol-literal-backslashes.scm` |
| R4 | Declined `#|` / `#;` / `#!` read-hash hooks inside lists or dotted tails skip as comments (never terminating list reading prematurely or producing `EOF`), modeled via `struct ReadItem`. | `tests/scheme-regressions/read-block-comment-with-hook.scm`, `read-print-props-options.scm` |
| R5 | Rank-1 zero-based non-empty arrays omit the rank digit `1` when printed (`#a(#\a #\b)`, `#(1 2)`, `#u8(1 2)`, `#b(#t #f)`); shifted or empty arrays include `1` (`#1@1(0 0)`, `#1a@1(#\x)`). | `tools/fuzz/oracle_diff.py` (`cross-repr-equiv-srfi1-hash`), `ports-posix-socket-read-print.scm` |

---

## 3. Control Flow, Asyncs, Hooks & Debug Stacks (`src/eval.cpp`, `src/bytecode/bc_vm_loop.cpp`, `src/vm.cpp`)

| # | Behavior (GNU Guile 1.8.8 Spec Lock) | Locked By |
|---:|---|---|
| C1 | `call-with-blocked-asyncs` accumulates `after-gc-hook` invocations **without coalescing** (2 GCs while blocked → hook runs 2 times upon unblock); re-entrancy inside `after-gc-hook` itself is guarded via `ScopedAfterGcGuard`. | `tests/scheme-regressions/after-gc-hook-blocked-count.scm`, `gc-guardians-goops.scm` |
| C2 | `with-throw-handler` runs pre-unwind without unwinding the stack; if the handler returns normally (or via resumed `call/cc`), it re-throws the original exception rather than resuming after `(throw ...)`. | `tests/scheme-regressions/control-callcc-vm.scm`, `test-suite/tests/exceptions.test` |
| C3 | `lazy-catch` runs its handler before unwinding inner frames, and if the handler returns normally, re-throws to enclosing handlers; escaping via `call/cc` clears `pending_throw_frames`. | `tests/scheme-regressions/control-callcc-vm.scm`, `lazy-catch-and-throw-handler-escapes.scm` |
| C4 | `dynamic-wind` unwinding of a `catch` frame clears `DW_FLAG_UNWINDING`, so a throw from an after-thunk escapes to the enclosing `catch` rather than re-entering the already-unwinding inner `catch`. | `tests/scheme-regressions/control-callcc-vm.scm` |

---

## 4. Ports & CLI (`src/ports.cpp`, `src/main.cpp`, `src/options.cpp`)

| # | Behavior (GNU Guile 1.8.8 Spec Lock) | Locked By |
|---:|---|---|
| P1 | `(ftell soft-port)` throws **`misc-error`** (not `system-error` `EBADF`). | `tests/scheme-regressions/expt-zero-base-and-soft-port-ftell.scm` |
| P2 | `(exit n)` normalizes non-zero status values whose low 8 bits are zero (e.g., `(exit 256)`) to process exit code `1` via `VM::normalize_exit_status`. | `src/options.cpp`, `src/main.cpp` |
| P3 | `1+` and `1-` report subr names `"1+"` and `"1-"` (not `"+"`/`"-"`) in `wrong-type-arg` errors. | `tests/scheme-regressions/numbers-abs-minmax-generic.scm` |
