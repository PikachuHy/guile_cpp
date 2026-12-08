# Changelog

All notable releases of `guile_cpp` are documented in this file.

## [0.1.0] - 2026-12-08

First public release of `guile_cpp`, a zero-dependency C++20 reimplementation targeting **GNU Guile 1.8.8** compatibility.

### Highlights

- **GNU Guile 1.8.8 Compatibility**: Boots unmodified `ice-9/boot-9.scm` and standard library (`ice-9`, `oop/goops`, `srfi-1/4/9/13/14/60`, first-class environments, multi-shot `call/cc`, `dynamic-wind`, fluids, exceptions, POSIX, regex, sockets). Passes the official Guile 1.8.8 test suite with zero errors.
- **Single-Source Fixed-Width Bytecode ISA & VM**: 100% single-word 32-bit fixed-width instruction set declared once in `include/guile_cpp/bytecode_ops.def`, powering the computed-goto VM and JIT guard prologues.
- **Apple Silicon ARM64 Cluster JIT**: Hot call-cluster JIT with typed mid-end IR (`build → types → LICM → const-prop/DCE → formal verifier`) and OSR deoptimization, substantially faster than GNU Guile 1.8.8 on compute benchmarks with fast cold startup.
- **Zero-Dependency Numeric Tower**: Pure C++20 `BigInt` / `BigRat` (FFT/NTT, Karatsuba/Toom-3, Burnikel-Ziegler, Lehmer GCD, Montgomery `powm`) replacing GMP, outperforming it on `benchmarks/bignum_bench.scm`.
- **Unified Generational GC & Compile-Time Safety**: Shared Immix-style `BumpArena` + Major GC, compile-time write-barrier and rooting primitives (`GcSlot`, `GcVec`, `RootedScm`, `NoGcScope`, `CheckedViews`), verified across the full Scheme regression suite in VM/JIT/threshold-0 modes, extensive differential fuzzing (Chez + GNU Guile 1.8.8 + VM/JIT/LSP/Subsystem), `GUILE_GC_VERIFY=1`, `GUILE_GC_ZEAL=1`, and ASan+UBSan.
- **Self-Hosted Tooling & Packaging**: Built-in Scheme LSP 3.17 server (`lsp/main.scm`, `guile-lsp`), VS Code extension (`editors/vscode/`, MIT-licensed; core runtime & stdlib are LGPL-2.1+), relocatable `cmake --install` layout with `find_package(guile_cpp)` config export, `CTest`, and C++20 embedding example (`examples/embed.cpp`).

### Platform Support

| Platform | Execution Engine | Status |
|---|---|---|
| macOS (Apple Silicon, arm64) | Bytecode VM + ARM64 Cluster JIT | Primary target (full 9-gate verified) |
| Linux (x86_64 / arm64, GCC / Clang) | Bytecode VM | Supported (CI verified) |
| Windows | — | Not yet supported (POSIX runtime) |
