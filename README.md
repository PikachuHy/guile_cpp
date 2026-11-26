# Guile 1.8.8 — C++20 Rewrite (`guile_cpp`)

A **C++20** rewrite of **GNU Guile 1.8.8** (`libguile` + `guile` CLI). It boots GNU Guile 1.8.8's unmodified `ice-9/boot-9.scm` and full Scheme standard library (`ice-9`, `oop/goops`, `srfi/*`), and passes Guile 1.8.8's official Scheme test suite.

## Architecture Overview

| Component | Files | Highlights |
|---|---|---|
| **Tagged Value Representation** | `include/guile_cpp/scm.hpp` | 64-bit tagged `SCM` values (61-bit signed fixnums, booleans, characters, EOF, EOL, unspecified, undefined, heap pointers). |
| **Slab Allocator & Mark-and-Sweep GC** | `include/guile_cpp/vm.hpp`, `src/gc.cpp` | Contiguous `SlabPool` freelist allocators (no vtable overhead on `Obj`) for pairs, continuation frames, closures, variables, numbers, boxes, and eval closures; conservative C++ stack scanning + precise bytecode VM stack/frame roots, ephemeron-style weak tables & weak vectors, guardians, weak environment observers, `after-gc-hook`, and `gc-stats` / `gc-live-object-stats`. |
| **Tiered Bytecode Compiler & Computed-Goto VM** | `src/bytecode.cpp`, `include/guile_cpp/bytecode_ops.hpp` | 32-bit fixed-width bytecode compiler with persistent flat value/frame stacks, computed-goto dispatch, zero-allocation named-`let`/`do` loops, fused loop super-instructions, depth-1 `quasiquote`/`case`, inline-cached globals, inline closure upvalues (`inline_upvals[4]`), native `call/cc` & `dynamic-wind` VM opcodes, native `apply`/`map`/`for-each`, guarded inlined arithmetic/core/vector/struct/hash opcodes, and tiered compilation threshold for one-shot thunks. |
| **ARM64 Native JIT Compiler** | `src/jit_arm64.cpp` | Tier-2 macOS/Apple Silicon ARM64 bytecode-to-native cluster JIT compiler (`MAP_JIT` W^X arena): CFG abstract-stack verification, zero-frame leaf/pure-tail-call mode (`x0..x5, x7..x14`) + frame mode with shrink-wrapped leaf early-exit, closed 2×2 MB exact Cheney copying nursery for closures, pairs (`cons`), and IEEE 754 doubles (`RealObj`) with bump-pointer allocation (`x26`/`x27`) and automatic heap promotion for escaping objects, PC-relative literal pool & pairwise `stp` init, intra-basic-block copy propagation + parallel-move tail-calls, fused comparison/branch peepholes & branchless `csel` `abs`, direct cluster/global/`letrec` calls with lazy callee clustering, 9-instruction `ldp` indirect closure dispatch, direct tagged 62-bit fixnum & IEEE 754 FP arithmetic (`+`/`-`/`*`/`/`/`abs`/multi-arg `+`), inline `vector-ref`/`vector-set!` (with nursery write barrier and non-restarting slow-op trampoline for side-effecting functions) + `make-vector`, immediate call-1 JIT compilation for loop-bearing functions, and automatic deoptimization to bytecode VM on repeated bailouts. |
| **CEK Evaluator & Continuations** | `src/eval.cpp`, `src/fluids.cpp` | Heap-allocated continuation frames (`ContFrameObj` with inline `SmallScmVec`) providing guaranteed O(1)-stack tail recursion, full multi-shot `call/cc`, `dynamic-wind` with LCA unwinding/rewinding, `catch`/`lazy-catch`/`with-throw-handler`, fluids & dynamic states, multiple `values`, R5RS + SRFI-61 `cond`, internal `define` -> `letrec`, `defmacro` + `syntax-case` (`ice-9/syncase`), and debug stack/backtrace capture. |
| **Full Numeric Tower** | `src/numbers.cpp` | Fixnums, GMP arbitrary-precision bignums (with single-limb `mpz_mul_si` fast path and raw-varargs primitives), exact rational fractions, IEEE 754 doubles (including `±inf.0`, `+nan.0`, signed zeros, exact round-to-nearest-even `mpz`/`fraction` -> `double` conversion), complex numbers, exact continued-fraction `rationalize`, bases 2–36, bitwise ops, and `modulo-expt`. |
| **GOOPS Object System** | `src/goops.cpp`, `src/struct.cpp` | Full C++ runtime backing `(oop goops)`: 26-slot class layout, metaclasses, entities/operators, monomorphic 1/2-arg inline generic dispatch cache + `cmethod` closure cache, method cache Format #1 & #2 dispatch, `memoize-method!`, `%modify-instance` / `%modify-class` live class redefinition, `change-class`, active/composite slots, and primitive-generic dispatch. |
| **Modules & First-Class Environments** | `src/modules.cpp`, `src/environments.cpp`, `src/load.cpp` | Full Guile 1.8 module system (`eval-closure`, `resolve-module`, `resolve-interface`, `@`/`@@`, `primitive-load`, `%load-path`) plus Guile 1.8 first-class environments (`leaf-environment`, `eval-environment`, `import-environment`, `export-environment`, strong & weak observers). |
| **Reader, Printer & Ports** | `src/read.cpp`, `src/print.cpp`, `src/ports.cpp` | R5RS + Guile 1.8 reader (`#:keyword`, `#\name`, `#o`/`#x`/`#b`/`#e`/`#i`, `#u8(...)`, `#2u32@2@7(...)`, read-hash extensions, source positions), cycle-aware printer, file/string/soft/void ports, `seek`, `truncate-file`, line/column tracking, and `simple-format`. |
| **Data Structures & SRFIs** | `src/list.cpp`, `src/vectors.cpp`, `src/strings.cpp`, `src/hashtab.cpp`, `src/arrays.cpp`, `src/sort.cpp`, `src/srfi1_60.cpp`, `src/srfi13_14.cpp` | Pairs, lists, vectors, uniform numeric vectors (SRFI-4), bitvectors, multidimensional & shared arrays, hash tables (strong & weak), sorting, SRFI-1, SRFI-13, SRFI-14, SRFI-60, and object/procedure/source properties (`src/properties.cpp`). |
| **POSIX, Regex, Time, Sockets & Random** | `src/posix.cpp`, `src/regex.cpp`, `src/stime.cpp`, `src/socket.cpp`, `src/random.cpp` | Filesystem, process/fork/exec/waitpid, signals (`sigaction`), pipes, POSIX regex, `strftime`/`strptime`/`localtime`/`mktime` with timezone support, IPv4/IPv6/Unix sockets & address vectors, and RNG states. |
| **CLI & VM Driver** | `src/main.cpp`, `src/vm.cpp`, `src/options.cpp`, `src/error.cpp`, `src/misc.cpp` | Standard Guile 1.8 CLI (`-s`, `-c`, `-e`, `-l`, `-L`, `-q`, `--use-srfi`, `--debug`, `-v`, `-h`, interactive REPL). |

Total codebase: ~25,600 lines of C++20 across 36 source files and 4 headers, compiling cleanly with `-O3 -Wall -Wextra` and **0 compiler warnings**.

## Building

### Prerequisites
- CMake >= 3.20
- C++20 compiler (Clang or GCC)
- GMP (`libgmp`)

### Build Commands

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j8
```

This produces:
- `build/libguile_cpp.a` — static runtime library
- `build/guile` — standalone Guile 1.8.8 CLI / REPL executable
- `build/guile_cpp_tests` — C++ unit & integration test binary

## Usage

```bash
# Interactive REPL
./build/guile

# Evaluate an expression
./build/guile -c '(display (+ 1/3 1/6)) (newline)'

# Run a Scheme script with SRFI modules
./build/guile --use-srfi=1 -c '(display (fold + 0 (list 1 2 3 4 5))) (newline)'

# Run a script file
./build/guile -s path/to/script.scm
```

## Verification & Test Results

### 1. C++ Unit & Integration Tests (`tests/cpp_tests.cpp`)

```bash
./build/guile_cpp_tests
```

- **50 / 50 passed, 0 failed**: covers fixnum/bignum/fraction/complex arithmetic, IEEE 754 rounding, 100k-iteration proper tail recursion, multi-shot `call/cc` + `dynamic-wind`, `catch`/`throw`, `values`, fluids, structs, hash tables, regex, ports, booting `ice-9/boot-9.scm`, `defmacro`, modules, `format`, SRFI-61 `cond`, first-class environments, GOOPS classes/generics/class-redefinition, IPv6 socket helpers, 200k-object GC stress testing, and ARM64 JIT correctness/bailout/CPS/Cheney-nursery/escaping-closure-&-pair-promotion/vector-write-barrier/FP-arithmetic/epoch-invalidation tests.

### 2. Official GNU Guile 1.8.8 Scheme Test Suite (`test-suite/tests/*.test`)

```bash
./build/guile -L . -e main -s test-suite/guile-test \
  --test-suite test-suite/tests --log-file /tmp/guile_test.log
```

Across all 78 non-socket official Guile 1.8.8 test files (`alist`, `and-let-star`, `arbiters`, `bit-operations`, `c-api`, `chars`, `common-list`, `continuations`, `dynamic-scope`, `elisp`, `environments`, `eval`, `exceptions`, `filesys`, `format`, `fractions`, `ftw`, `gc`, `getopt-long`, `goops`, `guardians`, `hash`, `hooks`, `import`, `interp`, `list`, `load`, `modules`, `numbers`, `optargs`, `options`, `pairs`, `poe`, `popen`, `ports`, `posix`, `procprop`, `q`, `r4rs`, `r5rs_pitfall`, `ramap`, `reader`, `receive`, `regexp`, `signals`, `sort`, `srcprop`, `srfi-1`, `srfi-4`, `srfi-6`, `srfi-9`, `srfi-10`, `srfi-11`, `srfi-13`, `srfi-14`, `srfi-17`, `srfi-19`, `srfi-26`, `srfi-31`, `srfi-34`, `srfi-35`, `srfi-37`, `srfi-39`, `srfi-60`, `srfi-69`, `srfi-88`, `streams`, `strings`, `structs`, `symbols`, `syncase`, `syntax`, `threads`, `time`, `unif`, `vectors`, `version`, `weaks`):

- **11,845 passes** (~0.8s total user CPU time for all 78 files)
- **0 errors**
- **1 failure**: `r5rs_pitfall.test: 8.3`, which checks whether `map` is *non*-`call/cc`-safe (`(0 1 0)`); our `map` is `call/cc`-safe and returns `(0 0 0)` (explicitly noted as acceptable in `r5rs_pitfall.test`).
- **6 unexpected passes**: `list.test: append!` (improper & circular list detection that Guile 1.8.8 marked as expected-fail).
- **19 expected failures**, **13 unresolved**, **17 unsupported** (matching Guile 1.8.8's own test annotations).
- **`socket.test`**: `htonl`, `ntohl`, `inet-ntop`, `inet-pton`, `make-socket-address`, `bind`, and `listen` all pass; live `AF_UNIX`/`AF_INET6` `connect`/`sendto` tests require an environment that permits local socket connections.

## Performance Benchmarks (vs Original GNU Guile 1.8.8)

Measured on Apple Silicon (arm64, macOS, Clang `-O3`) using median of 5–15 warmed runs with microsecond `gettimeofday` / `perf_counter` timing against Homebrew GNU Guile 1.8.8 (C):

| Benchmark | Original GNU Guile 1.8.8 (C) | `guile_cpp` (C++20) | Speedup |
|---|---:|---:|---:|
| Cold startup (`-q -c '(exit 0)'`) | 7.76 ms | **8.14 ms** | ~1.0x |
| `fib(28)` (recursive fixnum) | 66.12 ms | **10.32 ms** | **6.41x** |
| `tail-loop(1M)` (named-`let` sum) | 77.51 ms | **12.64 ms** | **6.13x** |
| `cons+reverse(500k)` (allocation + GC) | 62.37 ms | **18.18 ms** | **3.43x** |
| `bignum-fact(3000)` (GMP factorial) | 0.94 ms | **0.80 ms** | **1.17x** |
| `hashtab(50k+50k)` (`hashv-set!`/`ref`) | 20.14 ms | **4.54 ms** | **4.44x** |
| `call/cc(20k)` (continuation capture & invoke) | 145.84 ms | **1.68 ms** | **86.76x** |
| `goops-dispatch(20k)` (60k generic method calls) | 2.20 ms | **1.17 ms** | **1.87x** |
| Official test suite (`numbers` + `srfi-1` + `goops`) | 179.68 ms | **178.95 ms** | **1.00x** |

### Script Benchmarks (`benchmarks/*.scm`, vs Guile 1.8.8 & Chez Scheme)

| Benchmark | Reference | `guile_cpp` (C++20 + ARM64 JIT) | Speedup |
|---|---|---:|---:|
| `benchmarks/tak.scm` (`tak 30 21 10`) | **Chez Scheme**: 444.09 ms (Guile 1.8.8: 23,924 ms) | **253.98 ms** (min 253.56 ms) | **1.75x vs Chez** (**94.2x vs Guile 1.8.8**) |
| `benchmarks/cpstak.scm` (`cpstak 29 20 10`) | **Chez Scheme**: 184.05 ms (Guile 1.8.8: 10,442 ms) | **137.80 ms** (min 133.07 ms) | **1.34x vs Chez** (**75.8x vs Guile 1.8.8**) |
| `benchmarks/nqueens.scm` (`queens 12`) | **Chez Scheme**: 238.50 ms (Guile 1.8.8: 7,088.86 ms) | **171.60 ms** (min 167.71 ms) | **1.39x vs Chez** (**41.3x vs Guile 1.8.8**) |
| `benchmarks/sieve.scm` (`sieve 2000000`) | **Chez Scheme**: 57.76 ms (Guile 1.8.8: 1,286.68 ms) | **23.64 ms** (min 22.29 ms) | **2.44x vs Chez** (**54.4x vs Guile 1.8.8**) |
| `benchmarks/spectral-norm.scm` (`n = 550`) | **Chez Scheme**: 55.03 ms (Guile 1.8.8: 100.58 ms) | **12.09 ms** (min 11.42 ms) | **4.55x vs Chez** (**8.32x vs Guile 1.8.8**) |
| `benchmarks/dynamic.scm` | Guile 1.8.8: 1,589.52 ms | **46.12 ms** (min 43.77 ms) | **34.5x vs Guile 1.8.8** |
| `benchmarks/boyer.scm` | Guile 1.8.8: Stack overflow | **21.41 ms** (min 20.39 ms) | — |
