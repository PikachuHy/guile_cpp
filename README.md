# `guile_cpp` — GNU Guile 1.8.8 in C++20

![logo](logo.svg)

A zero-dependency **C++20** reimplementation of **GNU Guile 1.8.8** (`libguile_cpp` + `guile` CLI + self-hosted `guile-lsp`). It boots GNU Guile 1.8.8's unmodified `ice-9/boot-9.scm` and standard library (`ice-9`, `oop/goops`, `srfi/*`), passes the official Guile 1.8.8 Scheme test suite, and is differentially verified against real **GNU Guile 1.8.8** and **Chez Scheme**.

## Highlights

- **Full Guile 1.8.8 Compatibility**: Modules, GOOPS, SRFI-1/4/9/13/14/60, first-class environments, multi-shot `call/cc`, `dynamic-wind`, fluids, exceptions, POSIX, regex, and sockets — **11,915 passes / 0 errors** on the official Guile 1.8.8 test suite.
- **Fast Execution**: 100-opcode fixed-width 32-bit bytecode (`bytecode_ops.def` single source of truth) + computed-goto VM + Apple Silicon ARM64 cluster JIT with typed IR & OSR deopt — **~13 ms** cold startup and **9×–62× faster than GNU Guile 1.8.8** on compute benchmarks.
- **Zero External Dependencies**: Pure C++20 `BigInt`/`BigRat` numeric tower replacing GMP (**~2.8× faster** overall on `benchmarks/bignum_bench.scm`).
- **Unified Generational GC & Compile-Time Safety**: Shared Immix-style `BumpArena` + Major GC, compile-time write barriers (`GcSlot`/`GcVec`/`InlineStructSlots`), and `GUILE_GC_VERIFY=1` / `GUILE_GC_ZEAL=1` / ASan+UBSan verification.
- **Self-Hosted Tooling**: Built-in Scheme LSP server (`lsp/main.scm`) and VS Code extension (`editors/vscode/package.json`).

## Building

Requires **CMake >= 3.20** and a **C++20** compiler (Clang or GCC).

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8
```

Outputs `build/libguile_cpp.a`, `build/guile`, and `build/guile_cpp_tests` (0 compiler warnings with `-O3 -Wall -Wextra`).

## Usage

```bash
# Interactive REPL
./build/guile

# Evaluate an expression or script
./build/guile -c '(display (+ 1/3 1/6)) (newline)'
./build/guile --use-srfi=1 -c '(display (fold + 0 (list 1 2 3 4 5))) (newline)'
./build/guile -s path/to/script.scm

# Select execution engine (ARM64 JIT vs Bytecode VM)
./build/guile --no-jit -q benchmarks/sieve.scm
./build/guile --engine=vm -q benchmarks/sieve.scm
```

## Verification

Run the automated 9-gate verification pipeline (static invariants, Release build, 180 C++ tests, 446×3 Scheme regressions, 24 LSP E2E tests, GC Zeal, official Guile 1.8.8 suite, Chez & GNU Guile 1.8.8 dual-oracle + subsystem/LSP fuzzing, JIT benchmarks, and ASan+UBSan):

```bash
python3 tools/verify_all.py --asan --require-oracle
```

## Benchmarks

Measured on Apple Silicon (arm64, macOS, Clang `-O3`; top-level scripts including startup: `7 ms` Guile 1.8.8, `11 ms` Guile 3.0.12 cached `.go` [428/196 ms on `tak`/`cpstak` with `#:declarative? #t`], `13 ms` `guile_cpp`, `23 ms` Chez 10.4.1 `-O3`):

| Benchmark | Guile 1.8.8 | `guile_cpp --no-jit` | `guile_cpp` (JIT) | Guile 3.0.12 (JIT, `.go`) | Chez 10.4.1 (`-O3`) |
|---|---:|---:|---:|---:|---:|
| `benchmarks/tak.scm` | 11,028 ms | 4,624 ms | **179 ms** | 740 ms | 234 ms |
| `benchmarks/cpstak.scm` | 4,666 ms | 1,890 ms | **104 ms** | 747 ms | 99 ms |
| `benchmarks/nqueens.scm` | 3,866 ms | 1,662 ms | **370 ms** | 228 ms | 142 ms |
| `benchmarks/sieve.scm` | 740 ms | 98 ms | **23 ms** | 36 ms | 46 ms |
| `benchmarks/spectral-norm.scm` | 50 ms | 41 ms | **27 ms** | 20 ms | 34 ms |
| `benchmarks/boyer.scm` | Stack overflow | 25 ms | **16 ms** | 16 ms | 27 ms |
| `benchmarks/dynamic.scm` | 740 ms | 57 ms | **84 ms** | 204 ms | 28 ms |
| `benchmarks/bignum_bench.scm` | 422 ms (GMP) | 158 ms | **152 ms** | 225 ms | — |

## Documentation

- [docs/architecture.md](docs/architecture.md) — Module map, GC & write-barrier contracts, bytecode/JIT pipeline, and verification gates.
- [docs/guile-1.8.8-quirks.md](docs/guile-1.8.8-quirks.md) — Intentional GNU Guile 1.8.8 specification behaviors and excluded upstream bugs.

## License

GNU Lesser General Public License v2.1 or later (same as GNU Guile 1.8.8). See `COPYING.LESSER`.
