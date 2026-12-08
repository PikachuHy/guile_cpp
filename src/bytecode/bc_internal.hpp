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


#pragma once

#include "guile_cpp/vm.hpp"
#include "guile_cpp/bytecode_ops.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace guile {

// ============================================================================
// Fast Builtin IDs (registered once in VM::init_bytecode_builtins)
// ============================================================================

enum FastBuiltinId : uint8_t {
    FB_NONE = 0,
    // Core Arith group (11 ops, guarded by VM::fast_arith_ok)
    FB_ADD,
    FB_SUB,
    FB_MUL,
    FB_DIV,
    FB_ADD1,
    FB_SUB1,
    FB_NUMEQ,
    FB_LT,
    FB_LE,
    FB_GT,
    FB_GE,
    // Core Data/Predicate group (12 ops, guarded by VM::fast_core_ok)
    FB_EQ,
    FB_NULLP,
    FB_PAIRP,
    FB_NOT,
    FB_CAR,
    FB_CDR,
    FB_CONS,
    FB_SET_CAR,
    FB_SET_CDR,
    FB_VEC_REF,
    FB_VEC_SET,
    FB_VEC_LEN,
};

inline SCM strip_lambda_docstring(SCM lbody) noexcept {
    return (is_pair(lbody) && is_string(car(lbody)) && is_pair(cdr(lbody)))
         ? cdr(lbody) : lbody;
}


namespace bc_detail {

// ============================================================================
// Builtin Syntax IDs (single source of truth: enum class BuiltinSyntax in scm.hpp)
// ============================================================================

using BSyn = BuiltinSyntax;

inline BSyn get_bsyn(SCM val) noexcept {
    if (is_macro(val) && as_obj<MacroObj>(val)->kind == MacroKind::BuiltinMacro) {
        return static_cast<BSyn>(as_obj<MacroObj>(val)->builtin_syntax_id());
    }
    return BSyn::None;
}

inline SCM top_level_eval_closure(SCM env) noexcept {
    SCM slow = env;
    size_t step = 0;
    while (is_pair(env)) {
        SCM a = car(env);
        if (!is_pair(a)) {
            if (!a.is_null()) return a;
        }
        env = cdr(env);
        if (++step > 0 && env == slow) return SCM_BOOL_F;
        if ((step & 1) == 0 && is_pair(slow)) slow = cdr(slow);
    }
    return SCM_BOOL_F;
}


// ============================================================================
// Compiler Shared Data Structures
// ============================================================================

struct OuterEnvBinding {
    SCM sym;
    SCM cell;       // PairObj* or BoxObj* (when is_box is true)
    bool is_cdr;    // false => car(cell), true => cdr(cell)
    bool is_box = false; // true => cell is already a shared BoxObj*
    bool is_maybe_macro = false; // true => runtime outer cell currently holds a MacroObj
};

// Strongly-typed internal bytecode helper modes (replaces raw magic uint8_t constants 0..4).
enum class DynGuardPopMode : uint8_t {
    UnwindAndOptSignals = 0,      // local[0]=saved_dw, local[2]=check_signals_bool
    DeliverSignalsOnly = 1,       // deliver pending signals with full ExecAct
    UnwindNoSignals = 2,          // local[0]=target_dw (catch_unwind_helper)
    UnwindClearThrowOnEsc = 3,    // local[0]=target_dw, clear pending_throw_frames on ContinuationEscape
    LazyCatchInstallFlagReset = 4 // local[0]=dw_node, set_preunwind + push FlagReset
};

enum class ApplyThrowMode : uint8_t {
    CallFromSlot0 = 0,      // (key, targs, handler) at base_off + 0..2, non-tail
    TailCallFromSlot1 = 1,  // (key, targs, handler) at base_off + 1..3, tail
    CallFromSlot1 = 2       // (key, targs, handler) at base_off + 1..3, non-tail
};

inline constexpr uint32_t MAX_U24 = 0xFFFFFFu;
inline constexpr uint8_t dyn_guard_mode_u8(DynGuardPopMode m) noexcept { return static_cast<uint8_t>(m); }
inline constexpr uint8_t apply_throw_mode_u8(ApplyThrowMode m) noexcept { return static_cast<uint8_t>(m); }

inline bool is_macro_constructor_expr(SCM expr) noexcept {
    if (is_macro(expr)) return true;
    if (!is_pair(expr) || !is_symbol(car(expr))) return false;
    const std::string& nm = as_obj<SymbolObj>(car(expr))->name;
    if (nm.size() < 16 || nm[0] != 'p') return false;
    return nm == "procedure->macro" || nm == "procedure->memoizing-macro" ||
           nm == "procedure->syntax";
}

// RAII guards shared across compiler & analyzer passes (eliminating ad-hoc local structs & leak-prone manual restore)
struct ScopedFlag {
    bool& target;
    bool saved;
    ScopedFlag(bool& flag, bool new_val) noexcept : target(flag), saved(flag) { target = new_val; }
    ~ScopedFlag() { target = saved; }
    ScopedFlag(const ScopedFlag&) = delete;
    ScopedFlag& operator=(const ScopedFlag&) = delete;
};

template <typename T>
struct ScopedVecLen {
    std::vector<T>& vec;
    size_t saved;
    explicit ScopedVecLen(std::vector<T>& v) noexcept : vec(v), saved(v.size()) {}
    ~ScopedVecLen() { vec.resize(saved); }
    ScopedVecLen(const ScopedVecLen&) = delete;
    ScopedVecLen& operator=(const ScopedVecLen&) = delete;
};

enum class LocalBindingKind : uint8_t { Slot, InlineLoop };

struct LocalVar {
    SCM sym = SCM_BOOL_F;
    bool boxed = false;
    bool check_undef = false;
    SCM known_bc = SCM_BOOL_F; // BytecodeObj* if immutable all-lambda letrec binding
    bool is_maybe_macro = false;

    static LocalVar make_slot(SCM sym, uint16_t slot, bool boxed = false,
                              bool check_undef = false, SCM known_bc = SCM_BOOL_F,
                              bool is_maybe_macro = false) noexcept {
        LocalVar lv;
        lv.sym = sym;
        lv.boxed = boxed;
        lv.check_undef = check_undef;
        lv.known_bc = known_bc;
        lv.is_maybe_macro = is_maybe_macro;
        lv.kind_ = LocalBindingKind::Slot;
        lv.slot_ = slot;
        return lv;
    }

    static LocalVar make_loop(SCM sym, int loop_id) noexcept {
        assert(loop_id >= 0);
        LocalVar lv;
        lv.sym = sym;
        lv.kind_ = LocalBindingKind::InlineLoop;
        lv.loop_id_ = loop_id;
        return lv;
    }

    LocalBindingKind kind() const noexcept { return kind_; }
    bool is_loop() const noexcept { return kind_ == LocalBindingKind::InlineLoop; }
    std::optional<uint16_t> slot_if_var() const noexcept {
        return kind_ == LocalBindingKind::Slot ? std::optional<uint16_t>(slot_) : std::nullopt;
    }
    std::optional<size_t> loop_if_inline() const noexcept {
        return (kind_ == LocalBindingKind::InlineLoop && loop_id_ >= 0)
             ? std::optional<size_t>(static_cast<size_t>(loop_id_)) : std::nullopt;
    }
    uint16_t slot_checked() const noexcept {
        assert(kind_ == LocalBindingKind::Slot);
        return slot_;
    }

private:
    LocalBindingKind kind_ = LocalBindingKind::Slot;
    uint16_t slot_ = 0;
    int loop_id_ = -1;
};

struct UpvalInfo {
    SCM sym;
    UpvalKind kind;
    bool from_parent_local; // true => parent local slot; false => parent upval idx
    uint16_t parent_index;
    bool check_undef = false;
    SCM known_bc = SCM_BOOL_F;
};

struct NamedLoopInfo {
    SCM name;
    uint32_t start_pc;
    std::vector<uint16_t> param_slots;
};


// ============================================================================
// Standalone Escape & Capture Analysis Pass (implemented in bc_escape.cpp)
// ============================================================================

class EscapeAnalyzer {
public:
    using IsOuterBoundFn = std::function<bool(SCM)>;
    using LookupKnownBcFn = std::function<SCM(SCM)>;

    EscapeAnalyzer(SCM eval_cl, IsOuterBoundFn is_outer_bound, LookupKnownBcFn lookup_kbc,
                   IsOuterBoundFn is_outer_macro = {})
        : eval_closure_(eval_cl),
          is_outer_bound_(std::move(is_outer_bound)),
          lookup_known_bc_(std::move(lookup_kbc)),
          is_outer_macro_(std::move(is_outer_macro)) {}

    static bool vec_has(const std::vector<SCM>& vec, SCM s) noexcept {
        for (SCM x : vec) if (x == s) return true;
        return false;
    }
    static void vec_add(std::vector<SCM>& vec, SCM s) {
        for (SCM x : vec) if (x == s) return;
        vec.push_back(s);
    }

    static void push_formals_to(SCM formals, std::vector<SCM>& scope);
    static bool expr_mentions(SCM sym, SCM e, int depth = 0) noexcept;
    void collect_internal_define_names(SCM body, const std::vector<SCM>& outer_scope, std::vector<SCM>& out) const;
    bool can_inline_named_let(SCM loop_sym, const std::vector<SCM>& param_names, SCM body,
                              bool in_tail, const std::vector<SCM>& outer_scope = {}) const;
    uint32_t compute_call_only_mask(SCM fn_sym, SCM formals, SCM body) const;
    void prescan_body(SCM body, bool in_inner_lambda, std::vector<SCM>& scope,
                      EscapeAnalysisResult& out, SCM self_fn_sym = SCM_BOOL_F, uint32_t self_co_mask = 0,
                      int depth = 0, bool strip_docstring = false) const;
    void prescan(SCM expr, bool in_inner_lambda, std::vector<SCM>& scope,
                 EscapeAnalysisResult& out, SCM self_fn_sym = SCM_BOOL_F, uint32_t self_co_mask = 0,
                 int depth = 0) const;

private:
    BSyn resolve_bsyn_with_scope(SCM head, const std::vector<SCM>& extra_scope) const;
    bool is_param_call_only(SCM fn_sym, SCM formals, SCM param_sym, size_t param_idx, SCM body) const;
    void prescan_qq(SCM x, int qq_depth, bool in_inner_lambda, std::vector<SCM>& scope,
                    EscapeAnalysisResult& out, SCM self_fn_sym, uint32_t self_co_mask) const;
    void prescan_define_form(SCM rest, bool in_inner_lambda, std::vector<SCM>& scope,
                             EscapeAnalysisResult& out, SCM self_fn_sym, uint32_t self_co_mask) const;

    SCM eval_closure_ = SCM_BOOL_F;
    IsOuterBoundFn is_outer_bound_;
    LookupKnownBcFn lookup_known_bc_;
    IsOuterBoundFn is_outer_macro_;
};

// ============================================================================
enum class FormalsErr : uint8_t { Ok, BadFormals, BadFormal, DuplicateFormal, TooMany };

FormalsErr parse_lambda_formals(SCM formals, std::vector<SCM>& out_params, bool& out_has_rest,
                                SCM* out_bad_formal = nullptr);

// Compiler Entry Points (implemented in bc_compiler.cpp)
// ============================================================================

BytecodeObj* compile_lambda_proto_entry(SCM formals, SCM body, SCM eval_clo,
                                        const std::vector<OuterEnvBinding>* outer_env = nullptr,
                                        BytecodeObj* pre_bc = nullptr,
                                        bool force_box_locals = false);

BytecodeObj* compile_top_expr_entry(SCM expr, SCM eval_clo,
                                    const std::vector<OuterEnvBinding>* outer,
                                    bool allow_define = false);

// ============================================================================
// Bytecode VM Execution Engine State & Helpers
// ============================================================================

struct VmFrame {
    SCM closure;
    SCM bytecode;
    const uint32_t* pc;
    uint32_t base_off;
    uint32_t ret_slot;
};

struct BytecodeEngine {
    std::vector<SCM> stack;
    std::vector<VmFrame> frames;
    size_t active_sp = 0;
    size_t active_fp = 0;
    uint32_t active_base = 0;
    SCM active_cl = SCM_BOOL_F;
    SCM active_bc = SCM_BOOL_F;
    std::vector<SCM> saved_active_cls;
    std::vector<SCM> saved_active_bcs;
    SCM dynwind_helper = SCM_BOOL_F;
    SCM call_with_values_helper = SCM_BOOL_F;
    SCM dyn_guard_helper = SCM_BOOL_F;
    SCM unblock_async_helper = SCM_BOOL_F;
    SCM catch_unwind_helper = SCM_BOOL_F;
    SCM stack_id_helper = SCM_BOOL_F;
    SCM force_helper = SCM_BOOL_F;
    SCM catch_helper = SCM_BOOL_F;
    SCM rethrow_after_helper = SCM_BOOL_F;
    SCM pre_unwind_after_helper = SCM_BOOL_F;
    SCM macro_expand_helper = SCM_BOOL_F;
    SCM macro_wb_helper0 = SCM_BOOL_F;
    SCM macro_wb_helper2 = SCM_BOOL_F;
    SCM macro_wb_helper4 = SCM_BOOL_F;
    SCM top_begin_helper = SCM_BOOL_F;
    SCM eval_xform_helper = SCM_BOOL_F;
    SCM eval_mod_guard_helper = SCM_BOOL_F;
    SCM eval_compile_guard_helper = SCM_BOOL_F;
    SCM apply_special_helper = SCM_BOOL_F;
    SCM sig_resume_apply_helper = SCM_BOOL_F;
    SCM lazy_catch_after_helper = SCM_BOOL_F;
    SCM memv_bool_helper = SCM_BOOL_F;

    bool stack_torture = false;

    BytecodeEngine() {
        size_t init_stk = 131072;
        if (const char* e = std::getenv("GUILE_BC_STACK_INIT")) {
            char* end = nullptr;
            unsigned long long v = std::strtoull(e, &end, 10);
            if (end && end != e && v >= 16) {
                init_stk = static_cast<size_t>(std::min<unsigned long long>(v, 131072ULL));
                stack_torture = true;
            }
        }
        stack.resize(init_stk, SCM_UNSPECIFIED);
        frames.resize(16384);
    }

    template <typename Fn>
    void for_each_helper_root(Fn&& fn) {
        fn(dynwind_helper);
        fn(call_with_values_helper);
        fn(dyn_guard_helper);
        fn(unblock_async_helper);
        fn(catch_unwind_helper);
        fn(stack_id_helper);
        fn(force_helper);
        fn(catch_helper);
        fn(rethrow_after_helper);
        fn(pre_unwind_after_helper);
        fn(macro_expand_helper);
        fn(macro_wb_helper0);
        fn(macro_wb_helper2);
        fn(macro_wb_helper4);
        fn(top_begin_helper);
        fn(eval_xform_helper);
        fn(eval_mod_guard_helper);
        fn(eval_compile_guard_helper);
        fn(apply_special_helper);
        fn(sig_resume_apply_helper);
        fn(lazy_catch_after_helper);
        fn(memv_bool_helper);
    }

    template <typename Fn>
    void for_each_helper_root(Fn&& fn) const {
        const_cast<BytecodeEngine*>(this)->for_each_helper_root(
            [&](SCM& r) { fn(static_cast<SCM>(r)); });
    }

    SCM make_internal_helper(uint16_t arity, uint16_t max_locals, uint16_t max_stack,
                             std::vector<uint32_t> code,
                             bool stack_id_barrier = false, bool catch_h = false) {
        auto& v = vm();
        OldAllocScope old_scope(v.heap());
        HandleScope hs(v.heap());
        auto* hbc = v.heap().alloc<BytecodeObj>();
        Handle h_bc = hs.create(SCM::from_obj(hbc));
        hbc->arity_req = arity;
        hbc->has_rest = false;
        hbc->max_locals = max_locals;
        hbc->max_stack = max_stack;
        hbc->num_upvals = 0;
        hbc->is_internal_helper = true;
        hbc->is_stack_id_barrier = stack_id_barrier;
        hbc->is_catch_helper = catch_h;
        hbc->code = std::move(code);
        auto* hcl = v.heap().alloc<ClosureObj>(SCM_EOL, SCM_EOL, SCM_EOL);
        hcl->bytecode.set(v.heap(), hcl, h_bc.get());
        return SCM::from_obj(hcl);
    }

    SCM get_dynwind_helper() {
        if (is_closure(dynwind_helper)) return dynwind_helper;
        // 0=before, 1=thunk, 2=after, 3=dw, 4=res
        dynwind_helper = make_internal_helper(3, 5, 8, {
            enc_u24(OP_LOCAL_REF, 0),
            enc_u24(OP_CALL, 0),
            enc0(OP_POP),
            enc0(OP_DYNWIND_PUSH),
            enc_u24(OP_LOCAL_REF, 1),
            enc_u24(OP_CALL, 0),
            enc_u24(OP_LOCAL_SET, 4),
            enc0(OP_DYNWIND_POP),
            enc_u24(OP_LOCAL_REF, 2),
            enc_u24(OP_CALL, 0),
            enc0(OP_POP),
            enc_u24(OP_LOCAL_REF, 4),
            enc0(OP_RETURN),
        });
        return dynwind_helper;
    }

    SCM get_call_with_values_helper() {
        if (is_closure(call_with_values_helper)) return call_with_values_helper;
        // 0=producer, 1=consumer
        call_with_values_helper = make_internal_helper(2, 2, 8, {
            enc_u24(OP_LOCAL_REF, 1),
            enc_u24(OP_LOCAL_REF, 0),
            enc_u24(OP_CALL, 0),
            enc0(OP_TAIL_CALL_VALUES),
        });
        return call_with_values_helper;
    }

    SCM get_dyn_guard_helper() {
        if (is_closure(dyn_guard_helper)) return dyn_guard_helper;
        // 0=saved_dw, 1=thunk, 2=check_signals_bool
        dyn_guard_helper = make_internal_helper(3, 3, 8, {
            enc_u24(OP_LOCAL_REF, 1),
            enc_u24(OP_CALL, 0),
            enc_ab(OP_DYN_GUARD_POP, dyn_guard_mode_u8(DynGuardPopMode::UnwindAndOptSignals), 0),
            enc0(OP_RETURN),
        });
        return dyn_guard_helper;
    }

    SCM get_unblock_async_helper() {
        if (is_closure(unblock_async_helper)) return unblock_async_helper;
        // 0=saved_dw, 1=thunk, 2=check_signals_bool(#f)
        unblock_async_helper = make_internal_helper(3, 3, 8, {
            enc_ab(OP_DYN_GUARD_POP, dyn_guard_mode_u8(DynGuardPopMode::DeliverSignalsOnly), 0),
            enc_u24(OP_LOCAL_REF, 1),
            enc_u24(OP_CALL, 0),
            enc_ab(OP_DYN_GUARD_POP, dyn_guard_mode_u8(DynGuardPopMode::UnwindAndOptSignals), 0),
            enc0(OP_RETURN),
        });
        return unblock_async_helper;
    }

    SCM get_catch_unwind_helper() {
        if (is_closure(catch_unwind_helper)) return catch_unwind_helper;
        // 0=target_dw, 1=key, 2=targs, 3=handler_proc
        catch_unwind_helper = make_internal_helper(4, 4, 8, {
            enc_ab(OP_DYN_GUARD_POP, dyn_guard_mode_u8(DynGuardPopMode::UnwindNoSignals), 0),
            enc_ab(OP_APPLY_THROW_ARGS, apply_throw_mode_u8(ApplyThrowMode::TailCallFromSlot1), 0),
        });
        return catch_unwind_helper;
    }

    SCM get_stack_id_helper() {
        if (is_closure(stack_id_helper)) return stack_id_helper;
        // 0=saved_dw, 1=thunk, 2=check_signals_bool (marked as stack-id barrier!)
        stack_id_helper = make_internal_helper(3, 3, 8, {
            enc_u24(OP_LOCAL_REF, 1),
            enc_u24(OP_CALL, 0),
            enc_ab(OP_DYN_GUARD_POP, dyn_guard_mode_u8(DynGuardPopMode::UnwindAndOptSignals), 0),
            enc0(OP_RETURN),
        }, true, false);
        return stack_id_helper;
    }

    SCM get_force_helper() {
        if (is_closure(force_helper)) return force_helper;
        // 0=promise, 1=thunk
        force_helper = make_internal_helper(2, 2, 8, {
            enc_u24(OP_LOCAL_REF, 1),
            enc_u24(OP_CALL, 0),
            enc0(OP_FORCE_FINISH),
            enc0(OP_RETURN),
        });
        return force_helper;
    }

    SCM get_catch_helper() {
        if (is_closure(catch_helper)) return catch_helper;
        // 0=dw_node (Catch/LazyCatch/ThrowHandler), 1=thunk
        catch_helper = make_internal_helper(2, 2, 8, {
            enc_u24(OP_LOCAL_REF, 1),
            enc_u24(OP_CALL, 0),
            enc0(OP_CATCH_POP),
            enc0(OP_RETURN),
        }, false, true);
        return catch_helper;
    }

    SCM get_rethrow_after_helper() {
        if (is_closure(rethrow_after_helper)) return rethrow_after_helper;
        // 0=key, 1=throw_args, 2=handler_proc
        rethrow_after_helper = make_internal_helper(3, 3, 8, {
            enc_ab(OP_APPLY_THROW_ARGS, apply_throw_mode_u8(ApplyThrowMode::CallFromSlot0), 0),
            enc0(OP_POP),
            enc0(OP_RETHROW),
        });
        return rethrow_after_helper;
    }

    SCM get_pre_unwind_after_helper() {
        if (is_closure(pre_unwind_after_helper)) return pre_unwind_after_helper;
        // 0=key, 1=throw_args, 2=pre_unwind_proc, 3=dw_node
        pre_unwind_after_helper = make_internal_helper(4, 4, 8, {
            enc_ab(OP_APPLY_THROW_ARGS, apply_throw_mode_u8(ApplyThrowMode::CallFromSlot0), 0),
            enc0(OP_POP),
            enc0(OP_PRE_UNWIND_FINISH),
        });
        return pre_unwind_after_helper;
    }

    SCM get_macro_expand_helper() {
        if (is_closure(macro_expand_helper)) return macro_expand_helper;
        // 0=transformer, 1=orig_expr, 2=env, 3=mac_obj
        macro_expand_helper = make_internal_helper(4, 4, 8, {
            enc_u24(OP_LOCAL_REF, 0),
            enc_u24(OP_LOCAL_REF, 1),
            enc_u24(OP_LOCAL_REF, 2),
            enc_u24(OP_CALL, 2),
            enc0(OP_EVAL_FINISH_MACRO),
        });
        return macro_expand_helper;
    }

    SCM get_macro_wb_helper0() {
        if (is_closure(macro_wb_helper0)) return macro_wb_helper0;
        // 0=wb_vec, 1=thunk
        macro_wb_helper0 = make_internal_helper(2, 2, 6, {
            enc_u24(OP_LOCAL_REF, 1),
            enc_u24(OP_CALL, 0),
            enc0(OP_MACRO_WB_FINISH),
            enc0(OP_RETURN),
        });
        return macro_wb_helper0;
    }

    SCM get_macro_wb_helper2() {
        if (is_closure(macro_wb_helper2)) return macro_wb_helper2;
        // 0=wb_vec, 1=fn, 2=a0, 3=a1
        macro_wb_helper2 = make_internal_helper(4, 4, 8, {
            enc_u24(OP_LOCAL_REF, 1),
            enc_u24(OP_LOCAL_REF, 2),
            enc_u24(OP_LOCAL_REF, 3),
            enc_u24(OP_CALL, 2),
            enc0(OP_MACRO_WB_FINISH),
            enc0(OP_RETURN),
        });
        return macro_wb_helper2;
    }

    SCM get_macro_wb_helper4() {
        if (is_closure(macro_wb_helper4)) return macro_wb_helper4;
        // 0=wb_vec, 1=fn, 2=a0, 3=a1, 4=a2, 5=a3
        macro_wb_helper4 = make_internal_helper(6, 6, 10, {
            enc_u24(OP_LOCAL_REF, 1),
            enc_u24(OP_LOCAL_REF, 2),
            enc_u24(OP_LOCAL_REF, 3),
            enc_u24(OP_LOCAL_REF, 4),
            enc_u24(OP_LOCAL_REF, 5),
            enc_u24(OP_CALL, 4),
            enc0(OP_MACRO_WB_FINISH),
            enc0(OP_RETURN),
        });
        return macro_wb_helper4;
    }

    SCM get_top_begin_helper() {
        if (is_closure(top_begin_helper)) return top_begin_helper;
        // 0=forms_vec (immutable snapshot), 1=idx_fixnum, 2=env, 3=track_ec
        top_begin_helper = make_internal_helper(4, 4, 8, {
            enc0(OP_TOP_BEGIN_STEP),
            enc0(OP_POP),
            enc_s24(OP_JUMP, -3),
        });
        return top_begin_helper;
    }

    SCM get_eval_xform_helper() {
        if (is_closure(eval_xform_helper)) return eval_xform_helper;
        // 0=xform, 1=form, 2=env
        eval_xform_helper = make_internal_helper(3, 3, 8, {
            enc_u24(OP_LOCAL_REF, 0),
            enc_u24(OP_LOCAL_REF, 1),
            enc_u24(OP_CALL, 1),
            enc_ab(OP_EVAL_XFORM_FINISH, 1, 2), // tail=1, env_slot=2
        });
        return eval_xform_helper;
    }

    SCM get_eval_mod_guard_helper() {
        if (is_closure(eval_mod_guard_helper)) return eval_mod_guard_helper;
        // 0=saved_dw, 1=xform, 2=form, 3=env, 4=check_signals_bool(#f)
        // Note: OP_DYN_GUARD_POP reads local[0] = saved_dw and local[2] = check_signals_bool!
        // So lay out locals as: 0=saved_dw, 1=xform, 2=check_signals(#f), 3=form, 4=env
        eval_mod_guard_helper = make_internal_helper(5, 5, 8, {
            enc_u24(OP_LOCAL_REF, 1),
            enc_u24(OP_LOCAL_REF, 3),
            enc_u24(OP_CALL, 1),
            enc_ab(OP_EVAL_XFORM_FINISH, 0, 4), // tail=0, env_slot=4
            enc_ab(OP_DYN_GUARD_POP, dyn_guard_mode_u8(DynGuardPopMode::UnwindAndOptSignals), 0),
            enc0(OP_RETURN),
        });
        return eval_mod_guard_helper;
    }

    SCM get_eval_compile_guard_helper() {
        if (is_closure(eval_compile_guard_helper)) return eval_compile_guard_helper;
        // 0=saved_dw, 1=form, 2=check_signals(#f), 3=env
        eval_compile_guard_helper = make_internal_helper(4, 4, 8, {
            enc_u24(OP_LOCAL_REF, 1),
            enc_ab(OP_EVAL_XFORM_FINISH, 0, 3), // tail=0, env_slot=3
            enc_ab(OP_DYN_GUARD_POP, dyn_guard_mode_u8(DynGuardPopMode::UnwindAndOptSignals), 0),
            enc0(OP_RETURN),
        });
        return eval_compile_guard_helper;
    }

    SCM get_apply_special_helper() {
        if (is_closure(apply_special_helper)) return apply_special_helper;
        // 0=proc, 1=args_list
        apply_special_helper = make_internal_helper(2, 2, 16, {
            enc0(OP_APPLY_SPECIAL_TRAMP),
        });
        return apply_special_helper;
    }

    SCM get_sig_resume_apply_helper() {
        if (is_closure(sig_resume_apply_helper)) return sig_resume_apply_helper;
        // 0=callee, 1=args_list
        sig_resume_apply_helper = make_internal_helper(2, 2, 16, {
            enc_ab(OP_DYN_GUARD_POP, dyn_guard_mode_u8(DynGuardPopMode::DeliverSignalsOnly), 0),
            enc0(OP_APPLY_SPECIAL_TRAMP),
        });
        return sig_resume_apply_helper;
    }

    SCM get_lazy_catch_after_helper() {
        if (is_closure(lazy_catch_after_helper)) return lazy_catch_after_helper;
        // 0=target_dw (LazyCatch node), 1=key, 2=throw_args, 3=handler_proc
        lazy_catch_after_helper = make_internal_helper(4, 4, 8, {
            enc_ab(OP_DYN_GUARD_POP, dyn_guard_mode_u8(DynGuardPopMode::UnwindClearThrowOnEsc), 0),
            enc_ab(OP_DYN_GUARD_POP, dyn_guard_mode_u8(DynGuardPopMode::LazyCatchInstallFlagReset), 0),
            enc_ab(OP_APPLY_THROW_ARGS, apply_throw_mode_u8(ApplyThrowMode::CallFromSlot1), 0),
            enc0(OP_POP),
            enc_ab(OP_RETHROW, 1, 0),
        });
        return lazy_catch_after_helper;
    }

    SCM get_memv_bool_helper() {
        if (is_closure(memv_bool_helper)) return memv_bool_helper;
        auto& v = vm();
        OldAllocScope old_scope(v.heap());
        HandleScope hs(v.heap());
        Handle h_pairp = hs.create(v.make_subr("%memv-pair?", 1, 0, false,
            [](const SCM* a, size_t) -> SCM { return SCM::from_bool(is_pair(a[0])); }));
        Handle h_car = hs.create(v.make_subr("%memv-car", 1, 0, false,
            [](const SCM* a, size_t) -> SCM { return car(a[0]); }));
        Handle h_cdr = hs.create(v.make_subr("%memv-cdr", 1, 0, false,
            [](const SCM* a, size_t) -> SCM { return cdr(a[0]); }));
        // 0=key, 1=cur_list, 2=eqv_subr; consts: 0=%memv-pair?, 1=%memv-car, 2=%memv-cdr
        memv_bool_helper = make_internal_helper(3, 3, 8, {
            /* 0  */ enc_u24(OP_CONST, 0),
            /* 1  */ enc_u24(OP_LOCAL_REF, 1),
            /* 2  */ enc_u24(OP_CALL, 1),
            /* 3  */ enc_s24(OP_JUMP_IF_FALSE, 14), // -> 18
            /* 4  */ enc_u24(OP_LOCAL_REF, 2),
            /* 5  */ enc_u24(OP_LOCAL_REF, 0),
            /* 6  */ enc_u24(OP_CONST, 1),
            /* 7  */ enc_u24(OP_LOCAL_REF, 1),
            /* 8  */ enc_u24(OP_CALL, 1),
            /* 9  */ enc_u24(OP_CALL, 2),
            /* 10 */ enc_s24(OP_JUMP_IF_FALSE, 2),  // -> 13
            /* 11 */ enc0(OP_TRUE),
            /* 12 */ enc0(OP_RETURN),
            /* 13 */ enc_u24(OP_CONST, 2),
            /* 14 */ enc_u24(OP_LOCAL_REF, 1),
            /* 15 */ enc_u24(OP_CALL, 1),
            /* 16 */ enc_u24(OP_LOCAL_SET, 1),
            /* 17 */ enc_s24(OP_JUMP, -18),         // -> 0
            /* 18 */ enc0(OP_FALSE),
            /* 19 */ enc0(OP_RETURN),
        });
        auto* hbc = as_obj<BytecodeObj>(as_obj<ClosureObj>(memv_bool_helper)->bytecode);
        hbc->consts.push_back(v.heap(), hbc, h_pairp.get());
        hbc->consts.push_back(v.heap(), hbc, h_car.get());
        hbc->consts.push_back(v.heap(), hbc, h_cdr.get());
        return memv_bool_helper;
    }

    void ensure_stack(size_t needed) {
        if (needed >= stack.size()) {
            size_t new_sz = stack_torture ? std::max(needed + 1, stack.size() + 32)
                                          : (stack.size() * 2);
            while (new_sz <= needed) new_sz *= 2;
            if (stack_torture) {
                std::vector<SCM> fresh(new_sz, SCM_UNSPECIFIED);
                std::copy(stack.begin(), stack.end(), fresh.begin());
                stack.swap(fresh);
            } else {
                stack.resize(new_sz, SCM_UNSPECIFIED);
            }
        }
    }

    void ensure_frames(size_t needed) {
        while (needed >= frames.size()) {
            frames.resize(frames.size() * 2);
        }
    }
};


BytecodeEngine& bc_engine();


// Hash table operations in VM & JIT delegate directly to single-source hash_ref / hash_set in src/hashtab.cpp.

// Out-of-line slow apply/eval from run_bytecode_loop with ExecAct registration so neither
// ExecAct nor dead return SCMs linger on run_bytecode_loop's C++ stack frame across GC!


inline bool bc_global_cache_valid(const VM& v, const BytecodeObj* bc, uint32_t gi) noexcept {
    if (!is_variable(bc->globals[gi])) return false;
    if (bc->globals_mod_epoch != v.module_epoch) return false;
    SCM sym = bc->global_syms[gi];
    return !is_symbol(sym) || bc->global_epochs[gi] == as_obj<SymbolObj>(sym)->def_epoch;
}

inline void bc_global_cache_store(VM& v, BytecodeObj* bc, uint32_t gi, SCM gv) noexcept {
    if (bc->globals_mod_epoch != v.module_epoch) {
        bc->globals.fill(v.heap(), bc, SCM_BOOL_F);
        bc->globals_mod_epoch = v.module_epoch;
    }
    bc->globals.set(v.heap(), bc, gi, gv);
    SCM sym = bc->global_syms[gi];
    bc->global_epochs[gi] = is_symbol(sym) ? as_obj<SymbolObj>(sym)->def_epoch : 0;
}

// Out-of-line slow global call so SCM args[3] never lingers on run_bytecode_loop's C++ stack frame across GC!


// Strongly-typed tag for reified lexical environment descriptors (OP_REIFY_ENV / OP_CHECK_MACRO)
enum class ReifiedBindingKind : uint16_t {
    Local   = 0,
    Upval   = 1,
    CellCar = 2,
    CellCdr = 3,
};

struct ReifiedBindingTag {
    ReifiedBindingKind kind = ReifiedBindingKind::Local;
    uint16_t idx = 0;

    constexpr SCM encode() const noexcept {
        return SCM::from_fixnum(static_cast<int64_t>(
            (static_cast<uint32_t>(kind) << 16) | static_cast<uint32_t>(idx)));
    }
    static constexpr ReifiedBindingTag decode(SCM s) noexcept {
        uint32_t raw = static_cast<uint32_t>(s.to_fixnum());
        return {static_cast<ReifiedBindingKind>(raw >> 16), static_cast<uint16_t>(raw & 0xFFFFu)};
    }
};

// Out-of-line slow helpers (implemented in bc_helpers.cpp)
[[gnu::noinline]] SCM bc_slow_apply_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off, bool is_tail,
    SCM callee, const SCM* args, size_t nargs);

[[gnu::noinline]] SCM bc_module_ref_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off,
    SCM pair_arg, bool is_priv);

[[gnu::noinline]] SCM bc_sym2var_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off,
    SCM sym, SCM eval_closure, bool define_p, bool* cacheable_out = nullptr);

[[gnu::noinline]] SCM bc_lookup_env_opt_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off,
    SCM sym, SCM env);

[[gnu::noinline]] bool bc_eqv_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off,
    SCM a, SCM b);

[[gnu::noinline]] SCM bc_prepare_dynamic_body_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off, bool is_tail,
    SCM body_expr, SCM reified_env);

[[gnu::noinline]] SCM bc_prepare_dynamic_set_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off, bool is_tail,
    SCM set_expr, SCM reified_env);

[[gnu::noinline]] bool bc_check_fast_sym_epoch(VM& v, ClosureObj* cl, BytecodeObj*& bc, bool allow_recompile = true);

[[gnu::noinline]] SCM bc_slow_global_call_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off, bool is_tail,
    uint16_t gi, SCM a0, SCM a1, SCM a2, size_t na, ResumeAction resume_action = ResumeAction::push_value());

[[gnu::noinline]] SCM bc_slow_global_call_n(VM& v, BytecodeObj* bc, uint16_t gi,
                                            const SCM* args_p, size_t na);

[[gnu::noinline]] SCM bc_slow_global_call_n_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off,
    uint16_t gi, const SCM* args, size_t na);

[[gnu::noinline]] uint64_t bc_jit_invoke_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off, bool is_tail,
    ClosureObj* tcl, BytecodeObj* tbc, const SCM* args, size_t nargs);

[[gnu::noinline]] void bc_deliver_signals_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off);

[[gnu::noinline]] void bc_switch_dynwind_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off,
    SCM target_dw, bool do_switch, bool check_sig);

[[gnu::noinline]] SCM bc_goops_resolve_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off, bool is_tail,
    SCM callee, const SCM* args, size_t nargs, bool& is_clo);

[[gnu::noinline]] SCM call_subr_padded(VM& v, SubrObj* sb, const SCM* args, size_t nargs);
SCM reify_env_from_desc(VM& v, BytecodeEngine& eng, size_t base_off, SCM desc_scm,
                        ClosureObj* cl, bool record_wb = false, ScmRootVec* wb_elts = nullptr);

[[gnu::noinline]] SCM bc_call_subr_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off, bool is_tail,
    SubrObj* sb, const SCM* args, size_t nargs);

// Main VM execution loop (implemented in bc_vm_loop.cpp)
SCM run_bytecode_loop(ClosureObj* entry_cl, const SCM* entry_args, size_t entry_nargs,
                      ContinuationObj* resume_k = nullptr, SCM resume_val = SCM_UNSPECIFIED,
                      const BytecodeDeoptResume* deopt = nullptr, bool switch_dw_on_resume = false);

} // namespace bc_detail

} // namespace guile
