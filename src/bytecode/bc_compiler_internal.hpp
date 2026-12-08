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


#include "bc_internal.hpp"
#include <optional>

namespace guile::bc_detail {

struct FnCompiler {
    FnCompiler* parent = nullptr;
    BytecodeObj* bc = nullptr;
    SCM eval_closure = SCM_BOOL_F;
    const std::vector<OuterEnvBinding>* outer_env = nullptr;

    std::vector<LocalVar> locals;
    std::vector<UpvalInfo> upvals;
    std::vector<NamedLoopInfo> loops;
    std::vector<SCM> mutated_syms;  // any sym targeted by set! anywhere in subtree
    std::vector<SCM> captured_syms; // any sym referenced inside an inner lambda
    std::unordered_map<uint64_t, uint32_t> const_map;
    std::unordered_map<uint64_t, uint32_t> global_map;
    uint16_t next_slot = 0;
    uint16_t max_slot = 0;
    uint32_t max_call_args = 0;
    bool has_escaping_lambda = false;
    bool box_all_locals = false;
    bool allow_top_define = false;
    bool is_top_thunk = false;
    bool failed = false;

    static constexpr int32_t MIN_JUMP_S24 = -(1 << 23);
    static constexpr int32_t MAX_JUMP_S24 = (1 << 23) - 1;
    static constexpr uint32_t MAX_U24 = (1u << 24) - 1u;

    static bool vec_has(const std::vector<SCM>& vec, SCM s) noexcept {
        for (SCM x : vec) if (x == s) return true;
        return false;
    }
    static void vec_add(std::vector<SCM>& vec, SCM s) {
        for (SCM x : vec) if (x == s) return;
        vec.push_back(s);
    }

    uint16_t alloc_slot() {
        if (next_slot >= 0xFFFFu) { failed = true; return 0; }
        uint16_t s = next_slot++;
        if (next_slot > max_slot) max_slot = next_slot;
        return s;
    }

    void emit(uint32_t insn) { bc->code.push_back(insn); }

    void emit_clear_locals(uint16_t start, uint16_t count) {
        while (count > 0) {
            uint8_t chunk = (count > 255) ? static_cast<uint8_t>(255) : static_cast<uint8_t>(count);
            emit(enc_ab(OP_CLEAR_LOCALS, chunk, start));
            start = static_cast<uint16_t>(start + chunk);
            count = static_cast<uint16_t>(count - chunk);
        }
    }

    uint32_t emit_jump(Op op) {
        uint32_t idx = static_cast<uint32_t>(bc->code.size());
        emit(enc_s24(op, 0));
        return idx;
    }

    bool patch_jump(uint32_t idx) {
        int64_t delta = static_cast<int64_t>(bc->code.size()) - static_cast<int64_t>(idx) - 1;
        if (delta < MIN_JUMP_S24 || delta > MAX_JUMP_S24) { failed = true; return false; }
        Op op = static_cast<Op>(dec_op(bc->code[idx]));
        bc->code[idx] = enc_s24(op, static_cast<int32_t>(delta));
        return true;
    }


    struct ScopeGuard {
        FnCompiler& fc;
        size_t saved_locals;
        uint16_t saved_slot;
        size_t saved_loops;
        explicit ScopeGuard(FnCompiler& c) noexcept
            : fc(c), saved_locals(c.locals.size()), saved_slot(c.next_slot), saved_loops(c.loops.size()) {}
        ~ScopeGuard() {
            fc.locals.resize(saved_locals);
            fc.next_slot = saved_slot;
            fc.loops.resize(saved_loops);
        }
        ScopeGuard(const ScopeGuard&) = delete;
        ScopeGuard& operator=(const ScopeGuard&) = delete;
    };

    enum class FastBuiltinResult { Emitted, NotMatched, Failed };

    // Scope, upvalue, loop-inlining, variable & body helpers (bc_comp_scope.cpp)
    uint32_t add_const(SCM v);
    bool emit_syntax_error(const char* subr, const char* msg, SCM irritants, bool tail);
    bool emit_syntax_error_1(const char* subr, const char* msg, SCM a, bool tail);
    bool emit_syntax_error_2(const char* subr, const char* msg, SCM a, SCM b, bool tail);
    SCM build_reified_env_desc();
    void emit_reify_env();
    bool emit_check_macro_begin(uint32_t& out_cidx);
    void emit_check_macro_finish(uint32_t chk_cidx, SCM orig_expr, bool tail);
    uint32_t add_global(SCM sym, FastBuiltinId fb = FB_NONE);
    int find_local(SCM sym) const;
    bool is_lexically_bound(SCM sym) const;
    int resolve_upval(SCM sym, UpvalKind& out_kind, bool& out_chk, SCM* out_known_bc = nullptr);
    SCM lookup_known_bc(SCM sym) const;
    bool is_lexical_maybe_macro(SCM sym) const noexcept;
    bool expr_may_produce_macro(SCM expr, int depth = 0) const noexcept;
    EscapeAnalyzer make_escape_analyzer() const;
    uint32_t compute_call_only_mask(SCM fn_sym, SCM formals, SCM body) const;
    BSyn resolve_bsyn(SCM sym) const;
    FastBuiltinId resolve_fast_builtin(SCM sym);
    BSyn resolve_bsyn_with_scope(SCM head, const std::vector<SCM>& extra_scope) const;
    void prescan_body(SCM body, bool in_inner_lambda, std::vector<SCM>& scope);
    void collect_internal_define_names(SCM body, const std::vector<SCM>& outer_scope, std::vector<SCM>& out_names) const;
    bool can_inline_named_let(SCM loop_sym, const std::vector<SCM>& param_names, SCM body, bool in_tail) const;
    bool in_top_env() const noexcept;
    void emit_top_begin(SCM forms, bool tail);
    bool compile_body(SCM body, bool tail, bool allow_internal_defines = true);
    bool compile_var_ref(SCM sym);
    bool compile_var_set(SCM sym);

    // Special syntax forms (bc_comp_forms.cpp)
    bool compile_builtin_syntax(BSyn bs, SCM expr, SCM arg_exprs, bool tail);

    // Guarded fast builtin opcodes & HOF loop inlining (bc_comp_builtins.cpp)
    FastBuiltinResult try_compile_fast_builtin(FastBuiltinId fb, SCM orig_expr, SCM op_expr, SCM arg_exprs, bool tail);

    // Main expression compiler & prototype entry points (bc_compiler.cpp)
    bool compile_expr(SCM expr, bool tail);
    static bool valid_lambda_formals_and_body(SCM lam_args);
    static BytecodeObj* compile_lambda_proto(SCM formals, SCM body, FnCompiler* parent_c,
                                             SCM eval_clo = SCM_BOOL_F,
                                             const std::vector<OuterEnvBinding>* outer_env = nullptr,
                                             BytecodeObj* prealloc_bc = nullptr,
                                             bool capture_all_enclosing = true,
                                             bool force_box_locals = false,
                                             bool allow_internal_defines = true);
    static BytecodeObj* compile_top_expr_proto(SCM expr, SCM eval_clo,
                                               const std::vector<OuterEnvBinding>* outer,
                                               bool allow_define);
};

} // namespace guile::bc_detail
