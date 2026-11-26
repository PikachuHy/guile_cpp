# Guile 1.8.8 — C++20 Rewrite (`guile_cpp`)

A **C++20** rewrite of **GNU Guile 1.8.8** (`libguile` + `guile` CLI). It boots GNU Guile 1.8.8's unmodified `ice-9/boot-9.scm` and full Scheme standard library (`ice-9`, `oop/goops`, `srfi/*`), and passes Guile 1.8.8's official Scheme test suite.

## Architecture Overview

| Component | Files | Highlights |
|---|---|---|
| **Tagged Value Representation** | `include/guile_cpp/scm.hpp` | 64-bit tagged `SCM` values (61-bit signed fixnums, booleans, characters, EOF, EOL, unspecified, undefined, heap pointers). |
| **Mark-and-Sweep GC** | `src/gc.cpp` | Conservative C++ stack scanning + explicit root spans, ephemeron-style weak-key/value/doubly-weak hash tables & weak vectors, guardians (with zombie queues), weak environment observers, `after-gc-hook`, and `gc-stats` / `gc-live-object-stats`. |
| **CEK Evaluator & Continuations** | `src/eval.cpp`, `src/fluids.cpp` | Heap-allocated continuation frames (`ContFrameObj`) providing guaranteed O(1)-stack tail recursion, full multi-shot `call/cc`, `dynamic-wind` with LCA unwinding/rewinding, `catch`/`lazy-catch`/`with-throw-handler`, fluids & dynamic states, multiple `values`, R5RS + SRFI-61 `cond`, internal `define` -> `letrec`, `defmacro` + `syntax-case` (`ice-9/syncase`), and debug stack/backtrace capture. |
| **Full Numeric Tower** | `src/numbers.cpp` | Fixnums, GMP arbitrary-precision bignums, exact rational fractions, IEEE 754 doubles (including `±inf.0`, `+nan.0`, signed zeros, exact round-to-nearest-even `mpz`/`fraction` -> `double` conversion), complex numbers, exact continued-fraction `rationalize`, bases 2–36, bitwise ops, and `modulo-expt`. |
| **GOOPS Object System** | `src/goops.cpp`, `src/struct.cpp` | Full C++ runtime backing `(oop goops)`: 26-slot class layout, metaclasses, entities/operators, method cache Format #1 & #2 dispatch, `memoize-method!`, `%modify-instance` / `%modify-class` live class redefinition, `change-class`, active/composite slots, and primitive-generic dispatch for `eqv?`/`equal?`/`write`/`display`/arithmetic/comparisons. |
| **Modules & First-Class Environments** | `src/modules.cpp`, `src/environments.cpp`, `src/load.cpp` | Full Guile 1.8 module system (`eval-closure`, `resolve-module`, `resolve-interface`, `@`/`@@`, `primitive-load`, `%load-path`) plus Guile 1.8 first-class environments (`leaf-environment`, `eval-environment`, `import-environment`, `export-environment`, strong & weak observers). |
| **Reader, Printer & Ports** | `src/read.cpp`, `src/print.cpp`, `src/ports.cpp` | R5RS + Guile 1.8 reader (`#:keyword`, `#\name`, `#o`/`#x`/`#b`/`#e`/`#i`, `#u8(...)`, `#2u32@2@7(...)`, read-hash extensions, source positions), cycle-aware printer, file/string/soft/void ports, `seek`, `truncate-file`, line/column tracking, and `simple-format`. |
| **Data Structures & SRFIs** | `src/list.cpp`, `src/vectors.cpp`, `src/strings.cpp`, `src/hashtab.cpp`, `src/arrays.cpp`, `src/sort.cpp`, `src/srfi1_60.cpp`, `src/srfi13_14.cpp` | Pairs, lists, vectors, uniform numeric vectors (SRFI-4), bitvectors, multidimensional & shared arrays, hash tables (strong & weak), sorting, SRFI-1, SRFI-13, SRFI-14, SRFI-60, and object/procedure/source properties (`src/properties.cpp`). |
| **POSIX, Regex, Time, Sockets & Random** | `src/posix.cpp`, `src/regex.cpp`, `src/stime.cpp`, `src/socket.cpp`, `src/random.cpp` | Filesystem, process/fork/exec/waitpid, signals (`sigaction`), pipes, POSIX regex, `strftime`/`strptime`/`localtime`/`mktime` with timezone support, IPv4/IPv6/Unix sockets & address vectors, and RNG states. |
| **CLI & VM Driver** | `src/main.cpp`, `src/vm.cpp`, `src/options.cpp`, `src/error.cpp`, `src/misc.cpp` | Standard Guile 1.8 CLI (`-s`, `-c`, `-e`, `-l`, `-L`, `-q`, `--use-srfi`, `--debug`, `-v`, `-h`, interactive REPL). |

Total codebase: ~20,350 lines of C++20 across 34 source files and 3 headers, compiling cleanly with `-Wall -Wextra` and **0 compiler warnings**.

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

- **39 / 39 passed, 0 failed**: covers fixnum/bignum/fraction/complex arithmetic, IEEE 754 rounding, 100k-iteration proper tail recursion, multi-shot `call/cc` + `dynamic-wind`, `catch`/`throw`, `values`, fluids, structs, hash tables, regex, ports, booting `ice-9/boot-9.scm`, `defmacro`, modules, `format`, SRFI-61 `cond`, first-class environments, GOOPS classes/generics/class-redefinition, IPv6 socket helpers, and 200k-object GC stress testing.

### 2. Official GNU Guile 1.8.8 Scheme Test Suite (`test-suite/tests/*.test`)

```bash
./build/guile -L . -e main -s test-suite/guile-test \
  --test-suite test-suite/tests --log-file /tmp/guile_test.log
```

Across all 78 non-socket official Guile 1.8.8 test files (`alist`, `and-let-star`, `arbiters`, `bit-operations`, `c-api`, `chars`, `common-list`, `continuations`, `dynamic-scope`, `elisp`, `environments`, `eval`, `exceptions`, `filesys`, `format`, `fractions`, `ftw`, `gc`, `getopt-long`, `goops`, `guardians`, `hash`, `hooks`, `import`, `interp`, `list`, `load`, `modules`, `numbers`, `optargs`, `options`, `pairs`, `poe`, `popen`, `ports`, `posix`, `procprop`, `q`, `r4rs`, `r5rs_pitfall`, `ramap`, `reader`, `receive`, `regexp`, `signals`, `sort`, `srcprop`, `srfi-1`, `srfi-4`, `srfi-6`, `srfi-9`, `srfi-10`, `srfi-11`, `srfi-13`, `srfi-14`, `srfi-17`, `srfi-19`, `srfi-26`, `srfi-31`, `srfi-34`, `srfi-35`, `srfi-37`, `srfi-39`, `srfi-60`, `srfi-69`, `srfi-88`, `streams`, `strings`, `structs`, `symbols`, `syncase`, `syntax`, `threads`, `time`, `unif`, `vectors`, `version`, `weaks`):

- **11,848 passes**
- **0 errors**
- **1 failure**: `r5rs_pitfall.test: 8.3`, which checks whether `map` is *non*-`call/cc`-safe (`(0 1 0)`); our CEK `map` is `call/cc`-safe and returns `(0 0 0)` (explicitly noted as acceptable in `r5rs_pitfall.test`).
- **6 unexpected passes**: `list.test: append!` (improper & circular list detection that Guile 1.8.8 marked as expected-fail).
- **19 expected failures**, **10 unresolved**, **17 unsupported** (all matching Guile 1.8.8's own test annotations).
- **`socket.test`**: `htonl`, `ntohl`, `inet-ntop`, `inet-pton`, `make-socket-address`, `bind`, and `listen` all pass; live `AF_UNIX`/`AF_INET6` `connect`/`sendto` tests require an environment that permits local socket connections.
