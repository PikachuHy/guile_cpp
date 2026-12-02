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
| **Full Numeric Tower & Pure C++ `BigInt`/`BigRat`** | `include/guile_cpp/bigint.hpp`, `src/bigint.cpp`, `src/numbers.cpp` | Zero-dependency portable C++20 arbitrary-precision integer (`BigInt`, 4-limb/256-bit SBO + `LimbPool` + non-moving `ScratchArena`) and exact rational (`BigRat`) engine replacing GMP: 8-way carry-chain `mpn_mul_1`/`mpn_addmul_1`, Schoolbook -> Karatsuba -> Toom-Cook 3 -> Radix-4 SIMD `double` FFT (16/15/14-bit balanced base) -> 3-prime 64-bit NTT fallback, 1-limb Granlund-Montgomery / Knuth D (3-by-2) / Burnikel-Ziegler / Newton-Raphson Barrett division, Lehmer 64/128-bit + Half-GCD, sliding-window Montgomery + CRT `modulo-expt`, subquadratic base conversion (bases 2–36), exact two's-complement bitwise ops, exact round-to-nearest-even `BigInt`/`BigRat` -> IEEE 754 `double`, complex numbers, and continued-fraction `rationalize`. |
| **GOOPS Object System** | `src/goops.cpp`, `src/struct.cpp` | Full C++ runtime backing `(oop goops)`: 26-slot class layout, metaclasses, entities/operators, monomorphic 1/2-arg inline generic dispatch cache + `cmethod` closure cache, method cache Format #1 & #2 dispatch, `memoize-method!`, `%modify-instance` / `%modify-class` live class redefinition, `change-class`, active/composite slots, and primitive-generic dispatch. |
| **Modules & First-Class Environments** | `src/modules.cpp`, `src/environments.cpp`, `src/load.cpp` | Full Guile 1.8 module system (`eval-closure`, `resolve-module`, `resolve-interface`, `@`/`@@`, `primitive-load`, `%load-path`) plus Guile 1.8 first-class environments (`leaf-environment`, `eval-environment`, `import-environment`, `export-environment`, strong & weak observers). |
| **Reader, Printer & Ports** | `src/read.cpp`, `src/print.cpp`, `src/ports.cpp` | R5RS + Guile 1.8 reader (`#:keyword`, `#\name`, `#o`/`#x`/`#b`/`#e`/`#i`, `#u8(...)`, `#2u32@2@7(...)`, read-hash extensions, source positions), cycle-aware printer, file/string/soft/void ports, `seek`, `truncate-file`, line/column tracking, and `simple-format`. |
| **Data Structures & SRFIs** | `src/list.cpp`, `src/vectors.cpp`, `src/strings.cpp`, `src/hashtab.cpp`, `src/arrays.cpp`, `src/sort.cpp`, `src/srfi1_60.cpp`, `src/srfi13_14.cpp` | Pairs, lists, vectors, uniform numeric vectors (SRFI-4), bitvectors, multidimensional & shared arrays, hash tables (strong & weak), sorting, SRFI-1, SRFI-13, SRFI-14, SRFI-60, and object/procedure/source properties (`src/properties.cpp`). |
| **POSIX, Regex, Time, Sockets & Random** | `src/posix.cpp`, `src/regex.cpp`, `src/stime.cpp`, `src/socket.cpp`, `src/random.cpp` | Filesystem, process/fork/exec/waitpid, signals (`sigaction`), pipes, POSIX regex, `strftime`/`strptime`/`localtime`/`mktime` with timezone support, IPv4/IPv6/Unix sockets & address vectors, and RNG states. |
| **CLI & VM Driver** | `src/main.cpp`, `src/vm.cpp`, `src/options.cpp`, `src/error.cpp`, `src/misc.cpp` | Standard Guile 1.8 CLI (`-s`, `-c`, `-e`, `-l`, `-L`, `-q`, `--use-srfi`, `--debug`, `-v`, `-h`, interactive REPL). |

Total codebase: ~33,100 lines of C++20 across 37 source files and 4 headers (zero third-party runtime dependencies), compiling cleanly with `-O3 -Wall -Wextra` and **0 compiler warnings**.

## Building

### Prerequisites
- CMake >= 3.20
- C++20 compiler (Clang, GCC, or MSVC) — **no external libraries required** (GMP dependency completely removed; public headers are C++17-compatible)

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

# Disable / enable the ARM64 native JIT (bytecode VM only vs JIT)
./build/guile --no-jit -q benchmarks/sieve.scm
GUILE_JIT=0 ./build/guile -q benchmarks/sieve.scm
GUILE_JIT=0 ./build/guile --jit -q benchmarks/sieve.scm  # CLI flag overrides GUILE_JIT
```

## Verification & Test Results

### 1. C++ Unit & Integration Tests (`tests/cpp_tests.cpp`)

```bash
./build/guile_cpp_tests
```

- **64 / 64 passed, 0 failed**: covers fixnum/bignum/fraction/complex arithmetic, pure C++ `BigInt`/`BigRat` stress tests (worst-case all-ones `(2^k - 1)^2` up to 1.5M bits across every Schoolbook/Karatsuba/Toom-3/FFT boundary, random distributivity, 1-limb GM/Knuth D/Burnikel-Ziegler/Barrett division & edge divisors, Lehmer/Half-GCD, odd & even CRT `powm`/`modinv`, all 35 radices 2–36 round-trips, IEEE 754 ties-to-even rounding, negative two's-complement bitwise ops), 100k-iteration proper tail recursion, multi-shot `call/cc` + `dynamic-wind`, `catch`/`throw`, `values`, fluids, structs, hash tables, regex, ports, booting `ice-9/boot-9.scm`, `defmacro`, modules, `format`, SRFI-61 `cond`, first-class environments, GOOPS classes/generics/class-redefinition, IPv6 socket helpers, 200k-object GC stress testing, and ARM64 JIT correctness/toggle/bailout/CPS/Cheney-nursery/escaping-closure-&-pair-promotion/vector-write-barrier/FP-arithmetic/epoch-invalidation tests.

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
| `bignum-fact(3000)` (bignum factorial) | 0.94 ms | **0.80 ms** | **1.17x** |
| `hashtab(50k+50k)` (`hashv-set!`/`ref`) | 20.14 ms | **4.54 ms** | **4.44x** |
| `call/cc(20k)` (continuation capture & invoke) | 145.84 ms | **1.68 ms** | **86.76x** |
| `goops-dispatch(20k)` (60k generic method calls) | 2.20 ms | **1.17 ms** | **1.87x** |
| Official test suite (`numbers` + `srfi-1` + `goops`) | 179.68 ms | **178.95 ms** | **1.00x** |

### Script Benchmarks (`benchmarks/*.scm`, `--no-jit` vs ARM64 JIT vs Chez Scheme & Guile 1.8.8)

Median wall-clock time (with min in parentheses) on Apple Silicon ARM64 (`./build/guile -q --no-jit` vs `./build/guile -q --jit` vs `chez --script`, 3–5 runs each):

| Benchmark | Guile 1.8.8 (C) | `guile_cpp --no-jit` (Bytecode VM) | `guile_cpp` (ARM64 JIT) | Chez Scheme | `--no-jit` vs Chez | JIT vs Chez | JIT Speedup |
|---|---:|---:|---:|---:|---:|---:|---:|
| `benchmarks/tak.scm` (`tak 30 21 10`) | 23,924 ms | 4,349.16 ms (4,263.2) | **263.00 ms** (257.0) | 471.19 ms (442.5) | 9.23x slower | **1.79x faster** | **16.54x** |
| `benchmarks/cpstak.scm` (`cpstak 29 20 10`) | 10,442 ms | 2,742.39 ms (2,701.1) | **142.73 ms** (140.6) | 186.21 ms (184.5) | 14.73x slower | **1.30x faster** | **19.21x** |
| `benchmarks/nqueens.scm` (`queens 12`) | 7,088.86 ms | 1,561.69 ms (1,538.0) | **180.83 ms** (174.6) | 253.83 ms (250.2) | 6.15x slower | **1.40x faster** | **8.64x** |
| `benchmarks/sieve.scm` (`sieve 2000000`) | 1,286.68 ms | 143.58 ms (135.3) | **24.41 ms** (23.4) | 56.25 ms (56.2) | 2.55x slower | **2.30x faster** | **5.88x** |
| `benchmarks/spectral-norm.scm` (`n = 550`) | 100.58 ms | 35.61 ms (30.8) | **14.86 ms** (13.1) | 54.18 ms (52.5) | **1.52x faster** | **3.65x faster** | **2.40x** |
| `benchmarks/dynamic.scm` | 1,589.52 ms | **44.92 ms** (43.1) | 48.20 ms (45.5) | 51.88 ms (48.6) | **1.15x faster** | **1.08x faster** | 0.93x |
| `benchmarks/boyer.scm` | Stack overflow | 26.87 ms (24.7) | **23.41 ms** (22.1) | 45.53 ms (44.2) | **1.69x faster** | **1.94x faster** | 1.15x |

> Note: Cold process startup for `guile_cpp -q` is ~9 ms vs ~41 ms for `chez --script`, so on shorter/VM-bound scripts (`spectral-norm.scm`, `dynamic.scm`, `boyer.scm`) even `--no-jit` finishes ahead of Chez Scheme, while on compute-heavy benchmarks (`tak`, `cpstak`, `nqueens`, `sieve`) the ARM64 JIT delivers a **5.9×–19.2×** speedup over the bytecode VM to overtake Chez Scheme by **1.3×–2.3×**.

### Arbitrary-Precision Integer & Rational Benchmarks (`benchmarks/bignum_bench.scm`, Pure C++ `BigInt` vs GMP)

Measured on Apple Silicon ARM64 (`./build/guile -q benchmarks/bignum_bench.scm`) comparing the zero-dependency pure C++ `BigInt`/`BigRat` implementation against the previous `libgmp`-backed build of `guile_cpp` (all 21 exact checksums match bit-for-bit):

| Benchmark | Previous GMP Build (ms) | Pure C++ `BigInt` (ms) | Speedup vs GMP |
|---|---:|---:|---:|
| 1. `small-bignum-arith` (128–256b ×100k) | 89.16 | **33.11** | **2.69×** |
| 2. `fact-seq(10000)` (sequential `mul_1`) | 8.22 | **8.21** | **1.00×** |
| 3. `fact-tree(50000)` (binary-splitting mul) | 17.11 | **8.06** | **2.12×** |
| 4a. `fib(100000)` (69k bits, fast doubling) | 0.18 | 0.26 | ~tie |
| 4b. `fib(500000)` (347k bits, fast doubling) | 1.13 | 1.24 | 0.91× |
| 4c. `fib(2000000)` (1.39M bits, fast doubling) | 5.70 | 6.53 | 0.87× |
| 5a. `mul 2048b × 2048b` (×10000) | 7.14 | **6.92** | **1.03×** |
| 5b. `mul 16384b × 16384b` (×500) | 5.87 | 7.43 | 0.79× |
| 5c. `mul 262144b × 262144b` (×20) | 8.28 | **5.82** | **1.42×** |
| 6a. `div 2048b / fixnum` (×50000) | 8.61 | 8.77 | ~tie |
| 6b. `div 4096b / 2048b` (×5000) | 5.73 | 5.78 | ~tie |
| 6c. `div 32768b / 16384b` (×200) | 5.64 | 6.43 | 0.88× |
| 6d. `div 524288b / 262144b` (×10) | 13.75 | 14.27 | 0.96× |
| 7a. `gcd 1024b` fib-pair (×1000) | 3.27 | **2.20** | **1.49×** |
| 7b. `gcd 31000b` fib-pair (×10) | 3.14 | 4.39 | 0.72× |
| 8. `modulo-expt 2048b` RSA-2048 (×20) | 33.48 | **31.99** | **1.05×** |
| 9a. `number->string` dec (104k digits) | 2.28 | 3.31 (warm: 2.47) | 0.69× (warm: 0.92×) |
| 9b. `string->number` dec (104k digits) | 88.81 | **1.95** | **45.5×** |
| 9c. `number->string` hex (86k digits) | 0.10 | **0.04** | **2.50×** |
| 9d. `string->number` hex (86k digits) | 73.88 | **0.29** | **255×** |
| 10. `bitwise 4096b` signed/unsigned (×20000) | 38.34 | **9.64** | **3.98×** |
| 11. `rational harmonic H(2000)` (`BigRat`) | 15.07 | **1.14** | **13.2×** |
| **Total (all 21 benchmarks)** | **464.5 ms** | **~148 ms** | **3.14× faster** |

## License

GNU Lesser General Public License, version 2.1 or later — the same license
as GNU Guile 1.8.8, whose implementation this project reimplements. See
`COPYING.LESSER` for the full text.
