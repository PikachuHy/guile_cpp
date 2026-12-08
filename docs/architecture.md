# `guile_cpp` Architecture

`guile_cpp` is a zero-dependency C++20 reimplementation of GNU Guile 1.8.8. It executes all Scheme code through a single-source 100-opcode bytecode VM and accelerates hot call clusters on Apple Silicon via an ARM64 JIT with typed mid-end IR and OSR deoptimization.

---

## 1. Execution Pipeline

```text
Scheme Source / REPL / Scripts (ice-9/boot-9.scm, oop/goops, srfi/*)
  │
  ▼
Reader & Macro Engine (src/read.cpp, src/eval.cpp, src/eval_macros.cpp)
  │  S-expressions + hygienic/memoized macro expansion
  ▼
Bytecode Compiler (src/bytecode/bc_comp*.cpp, bc_escape.cpp)
  │  100-opcode fixed-width 32-bit ISA (include/guile_cpp/bytecode_ops.def)
  ▼
Computed-Goto Bytecode VM (src/bytecode/bc_vm_loop.cpp)
  │  ▲
  │  │  OSR Deopt (src/jit/jit_deopt.cpp) — exact (bc_pc, stack_depth)
  ▼  │
ARM64 Cluster JIT [Apple Silicon macOS] (src/jit/jit_*.cpp)
  │  Build CFG IR → Type Prop → LICM → Const-Prop/DCE → Formal Verifier → ARM64
  ▼
Unified Generational GC & C++20 Runtime (src/gc*.cpp, src/bigint_*.cpp, src/*.cpp)
```

- **Bytecode VM** is the universal execution tier on all platforms and handles full Guile 1.8.8 semantics (`call/cc`, `dynamic-wind`, fluids, exceptions, GOOPS, POSIX, sockets, async signals).
- **ARM64 Cluster JIT** compiles hot closures together with their direct call graph into `MAP_JIT` W^X code clusters and side-exits cleanly to the VM on any rebound guard, overflow, type mismatch, or unspecialized call.
- **Zero External Dependencies**: Pure C++20 `BigInt`/`BigRat` numeric tower (`src/bigint_*.cpp`) replaces GMP, and a self-hosted Scheme LSP (`lsp/main.scm`) runs directly on `guile_cpp`.

---

## 2. Value Model & Unified Generational GC

### 64-bit Tagged `SCM` Encoding (`include/guile_cpp/scm.hpp`)

| Bit Pattern | Meaning | Range / Notes |
|---|---|---|
| `bits & 7 == 0` (non-zero) | Heap `Obj*` pointer | 8-byte aligned GC object with 16-bit `Obj::tag` |
| `bits & 3 == 2` | Signed fixnum | 62-bit signed integer (`int64_t(bits) >> 2`) |
| `bits & 0xFF == 0x04` | Special immediates | `#f`, `#t`, `'()`, `eof`, `undefined`, `unspecified`, `unbound` |
| `bits & 0xFF == 0x0C` | Character | 32-bit Unicode scalar (`bits >> 8`) |

### Generational Heap & Allocation Scopes

- **Shared `BumpArena` (`src/gc_alloc.cpp`)**: Immix-style 128 KB non-moving blocks with hole recycling shared by both young and old generations, decoupled from global state via `Heap::owner_vm()`.
- **`YoungAllocScope` (VM & JIT hot path)**: Allocates into `GEN_YOUNG` bump blocks collected by fast Minor GC (`src/gc_minor.cpp`) using exact VM/JIT roots, an old-to-young remembered set, and conservative C++ stack scanning.
- **`OldAllocScope` / `BcOldActGuard` (C++ runtime callouts)**: Performs an O(1) flip of active young blocks to `GEN_OLD` before entering arbitrary C++ primitives so VM-owned C++ tables (`symbol_table_`, modules, properties) never require Minor-GC scanning.
- **Major GC (`src/gc.cpp`)**: Full mark/sweep with single-source root enumeration (`VM::visit_gc_roots()`, `VM::visit_dynamic_roots()`), two-phase guardian wave marking, post-guardian-fixed-point `Heap::recycle_dead_fluids()`, weak-reference pruning, and deferred SMOB finalizers during JIT bump-refill.

### Compile-Time Safety Contracts

GC, string-view, struct-layout, and epoch invariants are enforced in C++ types and statically locked by Gate 0 of `tools/verify_all.py`:

| Contract | Primitives | Guarantee |
|---|---|---|
| **Write Barriers** | `GcSlot`, `GcVec`, `InlineStructSlots::set_scm` / `set_u64` | No bare `SCM` fields, bare `std::vector<SCM>`, or manual `.write_barrier()` calls outside GC core; closure inline upvalues and continuation snapshots write through barrier-firing setters only. |
| **Rooting Across GC** | `RootedScm`, `HandleScope`, `ScmRootVec`, `ScmRootSpan` | Multi-`SCM` constructors/mutators reject unrooted temporaries; thrown `SchemeThrow` / `ContinuationEscape` embed `GcRootSpan`; all 797 primitive callbacks copy raw `const SCM*` args before calling back into Scheme. |
| **String Views** | `StringObj::view(const NoGcScope&)`, `PinnedStringView` | `StringObj::buf`/`data_ptr` are private; borrowed views require a compile-time `NoGcScope` witness checked statically across its full lexical block; cross-GC reads pin the buffer. |
| **Checked Views** | `runtime_views.hpp` (`ModuleView`, `Goops*View`, `VTableView`, `SoftPortView`, `MethodCacheView`, `CheckedListIter`) | Bans raw `StructObj->slots[]` access outside low-level core; prevents unboxed `'u'` slot forgery, OOB array indexing, and cyclic-list hangs. |
| **Centralized Invalidation** | `VM::invalidate_*()`, `PairObj::extra`, `BytecodeObj::compiled_fast_ids` | All module/symbol/JIT/macro/GOOPS epochs and fast-op flags mutate exclusively in `vm.hpp`; `set_car`/`set_cdr` unbypassably track obarray mutations. |
| **Control, Signals & Boundaries** | `ThreadExecStateGuard`, `DynWindTxn`, `VM::rethrow_cpp_exception_as_scheme()`, `scoped_resources.hpp`, typed enums (`HashMode`, `UpvalDesc`, ...) | Whole-struct `noexcept` thread state swaps (`sizeof(VM) < 32768`), RAII OS/dynamic-wind rollback, unified C++→Scheme exception translation, lock-free atomic signal bitmasks with `retry_eintr` on all blocking I/O, and zero-RCE sandboxed `guile-lsp`. |

---

## 3. Single-Source Bytecode ISA & VM

### Single Source of Truth (`include/guile_cpp/bytecode_ops.def`)

Every instruction in the **100-opcode, 100% single-word 32-bit fixed-width ISA** is declared once via `DEF_OP(NAME, OPERAND_KIND, POP, PUSH, GUARD_KIND, EFFECTS, FLOW_KIND, JIT_ELIGIBLE)`:

1. **`bytecode_ops.hpp`** derives `enum Op` and `constexpr OpMeta kOpMeta[OP_NUM_OPS]`.
2. **`bc_vm_loop.cpp`** auto-generates `dispatch_table[]` and compile-time locks every guarded handler with `VM_ARITH_GUARD` / `VM_CORE_GUARD`.
3. **`jit_ir_build.cpp`** derives IR stack deltas, control-flow edges, and guard metadata directly from `kOpMeta`.
4. **`jit_arm64_emit.cpp`** emits a single unified ARM64 rebound-guard prologue driven strictly by `op_guard_kind(op)` (zero per-op guard duplication; arithmetic/core guards are never elided or hoisted).

### Computed-Goto VM (`src/bytecode/bc_vm_loop.cpp`)

- The dispatch loop is a single C++ function that `#include`s four `.inc` opcode slices (`core`, `calls`, `data`, `meta`) to keep VM state in hardware registers with zero-overhead computed-goto dispatch.
- `VmControlState` (`src/bytecode/bc_control_state.hpp`) self-roots the activation stack, `dynamic-wind` chain, and `catch`/`with-throw-handler`/`lazy-catch` frames so multi-shot `call/cc` captures and restores exact VM frames cleanly.

---

## 4. Apple Silicon ARM64 Cluster JIT

### Cluster Compilation & Typed Mid-End IR

When a bytecode function crosses the hotness threshold on Apple Silicon macOS (`__aarch64__ && __APPLE__`), `jit_try_compile()` collects its reachable direct call cluster, lowers each member to a typed CFG/SSA-lite IR (`IrPassStage`: `Raw` → `Typed` → `LicmDone` → `Lowered`), and runs four verification-backed passes:

1. **CFG Build (`jit_ir_build.cpp`)**: Lifts bytecode and `PrepassInfo` abstract stack depths into basic blocks with explicit `DeoptState(bc_pc, sd)`.
2. **Pass 1 — CFG Type Propagation (`jit_ir_types.cpp`)**: Forward dataflow with edge-sensitive predicate refinement (`pair?`, `null?`, `not`, comparisons) to elide redundant type checks and dominated cluster-validity guards.
3. **Pass 2 — LICM (`jit_ir_licm.cpp`)**: Computes dominators and natural loops; hoists strictly loop-invariant cluster guards, slot-type guards (`is_hoistable_slot_type()`), and global/upvalue loads into unique preheaders.
4. **Pass 3 — Constant Propagation & Peephole DCE (`jit_ir_opt.cpp`)**: Folds proven immediate locals (`OP_LOCAL_REF`) and eliminates pure push+`OP_POP` pairs (`run_pass_copy_dce`).
5. **Pass 4 — Formal IR Verifier (`jit_ir_verify.cpp`)**: Runs pre- and post-opt under `GUILE_JIT_VERIFY_IR=1` to lock CFG edges, stack-depth balance, type/guard-elision soundness, LICM dominance/invariance, and operand bounds before emission.

### OSR Deoptimization & Single-Semantic-Source Policy

- **Unified Helpers**: ARM64 codegen routes heap-tag checks (`emit_check_heap_tag`), generational write barriers (`emit_young_wb_branch`), nursery bump allocation (`emit_bump_alloc_reserve`), signal polls (`emit_signal_poll`), and external-entry restore (`emit_ext_entry_restore`) through single-source helpers checked with typed operand decoders (`dec_local_slot`, `dec_global_idx`, etc.) and `static_assert(offsetof(JitCtx, ...))`.
- **OSR Side-Exit (`jit_deopt.cpp`)**: Any rebound guard failure, fixnum overflow, type mismatch, or unspecialized call jumps to `jit_deopt_c()`, reconstructs the exact VM frame at `(bc_pc, sd)`, and resumes transparently in the bytecode VM.
- **Single-Semantic-Source Rule**: Complex or mutating operations (all `SubrDirect` calls via `SLOW_CALL_SUBR`, hash-table writes, rest-arg packing, printing, numeric tower) remain single-source in C++ rather than duplicating semantic mirrors in assembly.

---

## 5. Module Map

All modules in `include/guile_cpp/`, `src/bytecode/`, `src/jit/`, `lsp/guile-lsp/`, and `tools/fuzz/` are freshness-checked by Gate 0 of `tools/verify_all.py`.

| Subsystem | Modules | Responsibility |
|---|---|---|
| **Public Headers** | `include/guile_cpp/scm.hpp`, `include/guile_cpp/gc_heap.hpp`, `include/guile_cpp/gc_safety.hpp`, `include/guile_cpp/vm.hpp`, `include/guile_cpp/runtime_views.hpp`, `include/guile_cpp/bigint.hpp`, `include/guile_cpp/bytecode_ops.def`, `include/guile_cpp/bytecode_ops.hpp`, `include/guile_cpp/bytecode_api.hpp`, `include/guile_cpp/checked_ops.hpp`, `include/guile_cpp/runtime_options.hpp`, `include/guile_cpp/scoped_resources.hpp` | Tagged `SCM`, GC heap & safety types, VM API, checked runtime views, `BigInt`/`BigRat`, single-source 100-op ISA, checked OS/C conversions, and RAII resource guards. |
| **Generational GC** | `src/gc_internal.hpp`, `src/gc.cpp`, `src/gc_alloc.cpp`, `src/gc_minor.cpp` | Immix `BumpArena` allocator, Minor GC & barrier verifier, Major GC mark/sweep/guardians/fluid recycling. |
| **Bytecode Compiler** | `src/bytecode/bc_compiler_internal.hpp`, `src/bytecode/bc_compiler.cpp`, `src/bytecode/bc_comp_scope.cpp`, `src/bytecode/bc_comp_forms.cpp`, `src/bytecode/bc_comp_builtins.cpp`, `src/bytecode/bc_escape.cpp` | Lexical/upvalue/escape analysis, special forms, guarded core builtins, and 32-bit bytecode emission. |
| **Bytecode VM** | `src/bytecode/bc_internal.hpp`, `src/bytecode/bc_control_state.hpp`, `src/bytecode/bc_vm_loop.cpp`, `src/bytecode/bc_ops_core.inc`, `src/bytecode/bc_ops_calls.inc`, `src/bytecode/bc_ops_data.inc`, `src/bytecode/bc_ops_meta.inc`, `src/bytecode/bc_helpers.cpp`, `src/bytecode/bc_runtime.cpp` | Computed-goto dispatch loop, control/continuation state, `BcActGuard`/`BcOldActGuard`, and fast-op binding guards. |
| **ARM64 JIT — Analysis & IR** | `src/jit/jit_internal.hpp`, `src/jit/jit_cluster.cpp`, `src/jit/jit_analysis.cpp`, `src/jit/jit_ir.hpp`, `src/jit/jit_ir_build.cpp`, `src/jit/jit_ir_types.cpp`, `src/jit/jit_ir_licm.cpp`, `src/jit/jit_ir_opt.cpp`, `src/jit/jit_ir_verify.cpp`, `src/jit/jit_slot_state.hpp` | Cluster lifecycle & invalidation, abstract-stack prepass, typed CFG IR passes, and formal verifier. |
| **ARM64 JIT — Codegen & Runtime** | `src/jit/arm64_asm.hpp`, `src/jit/jit_arm64_tramps.cpp`, `src/jit/jit_arm64_emitter.hpp`, `src/jit/jit_arm64_frame.cpp`, `src/jit/jit_arm64_ops_core.cpp`, `src/jit/jit_arm64_ops_data.cpp`, `src/jit/jit_arm64_emit.cpp`, `src/jit/jit_trampolines.cpp`, `src/jit/jit_deopt.cpp`, `src/jit/jit_runtime.cpp` | ARM64 assembler, shared trampolines, frame/slot emitter, C++ callout trampolines, OSR deopt, and JIT entry driver. |
| **Numeric Tower** | `src/bigint_internal.hpp`, `src/bigint_core.cpp`, `src/bigint_fft.cpp`, `src/bigint_mul_div.cpp`, `src/bigint_nt.cpp`, `src/bigint_conv.cpp`, `src/numbers_internal.hpp`, `src/numbers.cpp`, `src/numbers_trans.cpp`, `src/numbers_parse.cpp`, `src/random.cpp` | Pure C++20 `BigInt`/`BigRat` (FFT/NTT, Toom-3, Burnikel-Ziegler, Lehmer GCD, Montgomery `powm`) and R5RS/Guile 1.8.8 numerics. |
| **Core Runtime & Stdlib** | `src/eval_internal.hpp`, `src/eval.cpp`, `src/eval_macros.cpp`, `src/vm.cpp`, `src/error.cpp`, `src/modules.cpp`, `src/environments.cpp`, `src/fluids.cpp`, `src/load.cpp`, `src/options.cpp`, `src/list.cpp`, `src/vectors.cpp`, `src/strings.cpp`, `src/chars.cpp`, `src/symbols.cpp`, `src/eq.cpp`, `src/hashtab.cpp`, `src/properties.cpp`, `src/arrays.cpp`, `src/sort.cpp`, `src/struct.cpp`, `src/goops_internal.hpp`, `src/goops.cpp`, `src/goops_meta.cpp`, `src/srfi1_60.cpp`, `src/srfi13.cpp`, `src/srfi14.cpp`, `src/ho_prims.cpp`, `src/read.cpp`, `src/print.cpp`, `src/ports.cpp`, `src/posix.cpp`, `src/stime.cpp`, `src/regex.cpp`, `src/socket.cpp`, `src/misc.cpp`, `src/main.cpp` | Evaluator/macros, modules, GOOPS, containers, SRFIs, reader/printer/ports, POSIX/regex/sockets, and CLI driver. |
| **Self-Hosted LSP** | `lsp/main.scm`, `lsp/guile-lsp/compat.scm`, `lsp/guile-lsp/server.scm`, `lsp/guile-lsp/analyzer.scm`, `lsp/guile-lsp/parser.scm`, `lsp/guile-lsp/workspace.scm`, `lsp/guile-lsp/builtins.scm`, `lsp/guile-lsp/json.scm`, `lsp/guile-lsp/format.scm` | Pure-Guile LSP 3.17 server (`tests/test_guile_lsp.py`, VS Code client in `editors/vscode/`). |
| **Verification & Fuzzing** | `tools/verify_all.py`, `tools/fuzz/gen.py`, `tools/fuzz/grammar_gen.py`, `tools/fuzz/jit_diff_fuzz.py`, `tools/fuzz/oracle_diff.py`, `tools/fuzz/chez_oracle_diff.py`, `tools/fuzz/subsystem_fuzz.py`, `tools/fuzz/lsp_fuzz.py`, `tools/fuzz/reduce.py`, `tools/fuzz/run.py` | 9-gate CI pipeline, VM/JIT/Pass differential fuzzers, dual external oracles, and adversarial subsystem/LSP fuzzers. |

---

## 6. Verification Gates & Compatibility

`python3 tools/verify_all.py --asan --require-oracle` enforces 9 automated gates on every change:

| Gate | Scope |
|---:|---|
| **0** | Static architectural invariants (`GcSlot`/`GcVec`, callback stack-arg UAF across all 797 primitives, `NoGcScope` lexical hygiene, checked views, centralized epoch/cache invalidation, banned retired fast paths, doc path freshness) |
| **1** | Clean Release build (`-O3 -Wall -Wextra`, 0 warnings) |
| **2** | 180 C++ unit tests (`build/guile_cpp_tests`) |
| **3** | 446 Scheme regressions × 3 modes (`--engine=vm`, `--engine=jit`, `GUILE_JIT_THRESHOLD=0`) + 24 `guile-lsp` E2E tests |
| **4** | `GUILE_GC_ZEAL=1` stress (2,832 official tests + 9 zeal regressions) |
| **5** | Official GNU Guile 1.8.8 test suite (11,915 passes / 0 errors) + 40 GC stress tests |
| **6** | Differential fuzzing (250+25+15 VM/JIT seeds, 300 O0-vs-Opt IR seeds), Chez 3-way R5RS oracle (60 AST seeds), GNU Guile 1.8.8 oracle (508 cases × 2 engines), subsystem fuzz (15×4), and LSP fuzz (50 iterations) |
| **7** | 8 Apple Silicon ARM64 JIT benchmarks (best of 3 solo runs) |
| **8** | ASan + UBSan build (`STACK_INIT=64`) running C++ tests, JIT regressions, and hardening suites |

Intentional GNU Guile 1.8.8 behavioral quirks and excluded upstream Guile 1.8.8 bugs are documented in [`docs/guile-1.8.8-quirks.md`](guile-1.8.8-quirks.md) and continuously checked by `tools/fuzz/oracle_diff.py`.
