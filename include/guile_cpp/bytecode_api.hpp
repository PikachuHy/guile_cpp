#pragma once

// guile_cpp -- a C++20 reimplementation of GNU Guile 1.8.8.
//
// Copyright (C) 2026 PikachuHy
//
// This library is free software; you can redistribute it and/or modify it
// under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation; either version 2.1 of the License, or (at
// your option) any later version.
//
// This library is distributed in the hope that it will be useful, but
// WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
// General Public License for more details.
//
// You should have received a copy of the GNU Lesser General Public License
// along with this library; if not, write to the Free Software Foundation,
// Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301 USA

// Public interface between the VM, Bytecode Compiler/Interpreter (src/bytecode/),
// and Native ARM64 JIT Compiler (src/jit/).

#include "guile_cpp/scm.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace guile {

class VM;
struct ScmRootVec;

// Bytecode Compiler & VM (src/bytecode/)
struct EscapeAnalysisResult {
    uint32_t call_only_arg_mask = 0;
    bool has_escaping_lambda = false;
    std::vector<SCM> mutated_syms;
    std::vector<SCM> captured_syms;
};

EscapeAnalysisResult bytecode_analyze_escape(SCM fn_sym, SCM formals, SCM body, SCM eval_closure);
bool bytecode_compile_closure(ClosureObj* cl, bool force_box_locals = false);
ClosureObj* bytecode_compile_top_expr(SCM expr, SCM env);
SCM bytecode_run_closure(ClosureObj* cl, const SCM* args, size_t nargs);
SCM bytecode_apply_special_subr(SCM proc, const SCM* args, size_t nargs);

struct BytecodeDeoptFrame {
    ClosureObj* cl = nullptr;
    BytecodeObj* bc = nullptr;
    uint32_t pc_off = 0;
    const SCM* locals_and_stack = nullptr;
    size_t num_locals = 0;
    size_t stack_depth = 0;
};

struct BytecodeDeoptResume {
    // Ordered outermost -> innermost (frames[num_frames - 1] is the deopting frame)
    const BytecodeDeoptFrame* frames = nullptr;
    size_t num_frames = 0;
};

SCM bytecode_resume_from_deopt(const BytecodeDeoptResume& req);
SCM bytecode_resume_continuation(ContinuationObj* k, SCM ret_val, bool switch_dw = false);
void bytecode_mark_roots(std::function<void(SCM)>& mark);
void bytecode_scan_roots(void (*fn)(SCM, void*), void* ud) noexcept;
void bytecode_reset_engine() noexcept;
void jit_reset_state() noexcept;
void jit_reset_after_fork() noexcept;
void jit_forget_bytecode(BytecodeObj* bc) noexcept;
void jit_invalidate_bytecode(BytecodeObj* bc) noexcept;

// Native ARM64 JIT Compiler (src/jit/)
inline constexpr uint64_t JIT_BAILOUT     = 1ULL;
inline constexpr uint64_t JIT_DEOPT       = 3ULL;
inline constexpr uint64_t JIT_SIG_BAILOUT = 5ULL;
bool jit_try_compile(ClosureObj* cl, BytecodeObj* bc, bool force_osr = false);
uint64_t jit_invoke(ClosureObj* cl, BytecodeObj* bc, const SCM* args, size_t nargs);

// Shared fast bucket modulo helper (single source of truth for Bytecode VM & JIT;
// MUST match scm_ihashq/scm_ihashv in hashtab.cpp).
inline size_t fast_mod_bucket(uint64_t h, size_t sz) noexcept {
    switch (sz) {
    case 31:   return static_cast<size_t>(h % 31ULL);
    case 61:   return static_cast<size_t>(h % 61ULL);
    case 113:  return static_cast<size_t>(h % 113ULL);
    case 223:  return static_cast<size_t>(h % 223ULL);
    case 431:  return static_cast<size_t>(h % 431ULL);
    case 883:  return static_cast<size_t>(h % 883ULL);
    case 1759: return static_cast<size_t>(h % 1759ULL);
    case 3517: return static_cast<size_t>(h % 3517ULL);
    default:
        if ((sz & (sz - 1)) == 0) return static_cast<size_t>(h & (sz - 1));
        return static_cast<size_t>(h % sz);
    }
}

} // namespace guile
