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


#include "bc_compiler_internal.hpp"

namespace guile::bc_detail {

bool FnCompiler::compile_expr(SCM expr, bool tail) {
    if (failed) return false;
    auto& v = vm();
    v.check_c_stack();
    if (expr.is_null()) {
        return emit_syntax_error("eval", "Illegal empty combination: ()", SCM_EOL, tail);
    }
    if (is_symbol(expr)) {
        if (!compile_var_ref(expr)) return false;
        if (tail) emit(enc0(OP_RETURN));
        return true;
    }
    if (is_variable(expr)) {
        emit(enc_u24(OP_VAR_REF, add_const(expr)));
        if (tail) emit(enc0(OP_RETURN));
        return true;
    }
    if (!is_pair(expr)) {
        if (expr.is_fixnum()) {
            int64_t n = expr.to_fixnum();
            if (n >= -32768 && n <= 32767) emit(enc_s16(OP_FIXNUM, static_cast<int16_t>(n)));
            else emit(enc_u24(OP_CONST, add_const(expr)));
        } else if (expr == SCM_BOOL_T) emit(enc0(OP_TRUE));
        else if (expr == SCM_BOOL_F) emit(enc0(OP_FALSE));
        else if (expr == SCM_UNSPECIFIED) emit(enc0(OP_UNSPEC));
        else emit(enc_u24(OP_CONST, add_const(expr)));
        if (tail) emit(enc0(OP_RETURN));
        return true;
    }

    SCM op_expr = car(expr);
    SCM arg_exprs = cdr(expr);

    // Check builtin syntax / user macros (including memoized BuiltinMacro objects in car
    // and lexically bound macro variables initialized by procedure->macro/syntax)
    if (is_symbol(op_expr) || is_macro(op_expr)) {
        if (is_symbol(op_expr) && is_lexical_maybe_macro(op_expr)) {
            emit_reify_env();
            emit(enc_u24(tail ? OP_TAIL_MACRO_EXPAND : OP_MACRO_EXPAND, add_const(expr)));
            bc->has_memo_macro = true;
            bc->compiled_memo_epoch = v.macro_memo_epoch;
            return true;
        }
        SCM mac_val = SCM_BOOL_F;
        if (is_macro(op_expr)) {
            mac_val = op_expr;
        } else if (!is_lexically_bound(op_expr)) {
            // Note: sym2var_pure returns SCM_BOOL_F if a custom module-binder is hit;
            // general call codegen then emits OP_GLOBAL_REF + OP_CHECK_MACRO to handle
            // both ordinary procedures and dynamically-provided macros without looping.
            SCM var = v.sym2var_pure(op_expr, eval_closure);
            if (is_variable(var) && is_macro(as_obj<VariableObj>(var)->value)) {
                mac_val = as_obj<VariableObj>(var)->value;
            }
        }
        if (is_macro(mac_val)) {
            auto* mac = as_obj<MacroObj>(mac_val);
            if (mac->kind != MacroKind::BuiltinMacro) {
                // User macro (Syntax / Macro / MemoizingMacro): lazy runtime expansion in live env!
                emit_reify_env();
                emit(enc_u24(tail ? OP_TAIL_MACRO_EXPAND : OP_MACRO_EXPAND, add_const(expr)));
                bc->has_memo_macro = true;
                bc->compiled_memo_epoch = v.macro_memo_epoch;
                return true;
            }
            BSyn bs = static_cast<BSyn>(mac->builtin_syntax_id());
                return compile_builtin_syntax(bs, expr, arg_exprs, tail);
            }
        }

    if (is_symbol(op_expr)) {
        // Check if calling an inlined named-let loop (already proven tail-only by can_inline_named_let!)
        int li = find_local(op_expr);
        if (li >= 0) {
          if (auto loop_id_opt = locals[static_cast<size_t>(li)].loop_if_inline()) {
            size_t loop_id = *loop_id_opt;
            std::vector<SCM> cargs;
            SCM a = arg_exprs;
            SCM a_slow = a;
            bool a_step = false;
            bool a_cyc = false;
            while (is_pair(a)) {
                cargs.push_back(car(a));
                a = cdr(a);
                if (a_step) a_slow = cdr(a_slow);
                a_step = !a_step;
                if (a == a_slow) { a_cyc = true; break; }
            }
            if (a_cyc || !a.is_null() || cargs.size() != loops[loop_id].param_slots.size()) { failed = true; return false; }
            {
                ScopedFlag td_guard(allow_top_define, false);
                for (SCM ae : cargs) {
                    if (!compile_expr(ae, false)) return false;
                }
            }
            const auto& lp = loops[loop_id];
            for (size_t i = cargs.size(); i > 0; --i) {
                uint16_t sl = lp.param_slots[i - 1];
                bool is_boxed = false;
                for (int k = static_cast<int>(locals.size()) - 1; k >= 0; --k) {
                    if (auto ksl = locals[static_cast<size_t>(k)].slot_if_var(); ksl && *ksl == sl) {
                        is_boxed = locals[static_cast<size_t>(k)].boxed;
                        break;
                    }
                }
                emit(enc_u24(OP_LOCAL_SET, sl));
                if (is_boxed) emit(enc_u24(OP_BOX_INIT, sl));
            }
            int64_t delta = static_cast<int64_t>(lp.start_pc) - static_cast<int64_t>(bc->code.size()) - 1;
            if (delta < MIN_JUMP_S24 || delta > MAX_JUMP_S24) { failed = true; return false; }
            emit(enc_s24(OP_JUMP, static_cast<int32_t>(delta)));
            return true;
          }
        }

        // Check fast inlined builtin calls!
        FastBuiltinId fb = resolve_fast_builtin(op_expr);
        if (fb != FB_NONE) {
            auto fbr = try_compile_fast_builtin(fb, expr, op_expr, arg_exprs, tail);
            if (fbr == FastBuiltinResult::Emitted) return true;
            if (fbr == FastBuiltinResult::Failed) return false;
        }
    }

    // General procedure call
    ScopedFlag call_tg(allow_top_define, false);

    std::vector<SCM> cargs;
    SCM a = arg_exprs;
    SCM a_slow = a;
    bool a_step = false;
    bool a_cyc = false;
    while (is_pair(a)) {
        cargs.push_back(car(a));
        a = cdr(a);
        if (a_step) a_slow = cdr(a_slow);
        a_step = !a_step;
        if (a == a_slow) { a_cyc = true; break; }
    }
    SCM callee_kbc = is_symbol(op_expr) ? lookup_known_bc(op_expr) : SCM_BOOL_F;
    uint32_t co_mask = is_bytecode(callee_kbc) ? as_obj<BytecodeObj>(callee_kbc)->call_only_arg_mask : 0u;
    bool op_is_lambda_lit = (is_pair(op_expr) && resolve_bsyn(car(op_expr)) == BSyn::Lambda);
    bool emit_macro_chk = !is_bytecode(callee_kbc) && !op_is_lambda_lit;
    if (emit_macro_chk && is_symbol(op_expr) && is_lexically_bound(op_expr)) {
        bc->has_param_call = true;
    }

    if (a_cyc || !a.is_null()) {
        // Improper (dotted) argument list: still dispatch dynamic macros (e.g. (m . 42)),
        // otherwise signal wrong-number-of-args!
        if (!compile_expr(op_expr, false)) return false;
        uint32_t chk_cidx = 0;
        if (emit_macro_chk && !emit_check_macro_begin(chk_cidx)) return false;
        emit(enc0(OP_WRONG_NUM_ARGS));
        if (tail) emit(enc0(OP_RETURN));
        if (emit_macro_chk) emit_check_macro_finish(chk_cidx, expr, tail);
        return true;
    }
    if (cargs.size() > MAX_U24) { failed = true; return false; }
    if (cargs.size() > max_call_args) max_call_args = static_cast<uint32_t>(cargs.size());

    if (!compile_expr(op_expr, false)) return false;
    uint32_t chk_cidx = 0;
    if (emit_macro_chk && !emit_check_macro_begin(chk_cidx)) return false;
    for (size_t i = 0; i < cargs.size(); ++i) {
        SCM ae = cargs[i];
        if (i < 32 && ((co_mask >> i) & 1u) && is_pair(ae) &&
            resolve_bsyn(car(ae)) == BSyn::Lambda && valid_lambda_formals_and_body(cdr(ae))) {
            SCM largs = cdr(ae);
            auto* child_bc = compile_lambda_proto(car(largs), cdr(largs), this, SCM_BOOL_F, nullptr, nullptr, false);
            if (!child_bc) { failed = true; return false; }
            uint32_t cidx = add_const(SCM::from_obj(child_bc));
            emit(enc_u24(OP_MAKE_CLOSURE, cidx));
        } else {
            if (!compile_expr(ae, false)) return false;
        }
    }
    emit(enc_u24(tail ? OP_TAIL_CALL : OP_CALL, static_cast<uint32_t>(cargs.size())));
    if (emit_macro_chk) emit_check_macro_finish(chk_cidx, expr, tail);
    return true;
}

FormalsErr parse_lambda_formals(SCM formals, std::vector<SCM>& out_params, bool& out_has_rest,
                                SCM* out_bad_formal) {
    out_params.clear();
    out_has_rest = false;
    if (formals.is_null()) return FormalsErr::Ok;
    if (is_symbol(formals)) {
        out_has_rest = true;
        out_params.push_back(formals);
        return FormalsErr::Ok;
    }
    if (!is_pair(formals)) return FormalsErr::BadFormals;
    SCM f = formals;
    SCM slow = f;
    bool step = false;
    std::unordered_set<uint64_t> seen_large;
    auto is_dup = [&](SCM sym) -> bool {
        if (out_params.size() <= 32) {
            for (SCM s : out_params) {
                if (s == sym) return true;
            }
            return false;
        }
        if (seen_large.empty()) {
            seen_large.reserve(out_params.size() * 2);
            for (SCM s : out_params) seen_large.insert(s.bits);
        }
        return !seen_large.insert(sym.bits).second;
    };
    while (is_pair(f)) {
        SCM sym = car(f);
        if (!is_symbol(sym)) {
            if (out_bad_formal) *out_bad_formal = sym;
            return FormalsErr::BadFormal;
        }
        if (is_dup(sym)) {
            if (out_bad_formal) *out_bad_formal = sym;
            return FormalsErr::DuplicateFormal;
        }
        out_params.push_back(sym);
        if (out_params.size() > 65500) return FormalsErr::TooMany;
        f = cdr(f);
        if (step) slow = cdr(slow);
        step = !step;
        if (f == slow) return FormalsErr::BadFormals;
    }
    if (f.is_null()) return FormalsErr::Ok;
    if (!is_symbol(f)) {
        if (out_bad_formal) *out_bad_formal = f;
        return FormalsErr::BadFormal;
    }
    if (is_dup(f)) {
        if (out_bad_formal) *out_bad_formal = f;
        return FormalsErr::DuplicateFormal;
    }
    out_has_rest = true;
    out_params.push_back(f);
    if (out_params.size() > 65500) return FormalsErr::TooMany;
    return FormalsErr::Ok;
}

bool FnCompiler::valid_lambda_formals_and_body(SCM lam_args) {
    if (!is_pair(lam_args) || !is_pair(cdr(lam_args)) || scm_ilength(cdr(lam_args)) < 0) return false;
    std::vector<SCM> params;
    bool has_rest = false;
    return parse_lambda_formals(car(lam_args), params, has_rest) == FormalsErr::Ok;
}

BytecodeObj* FnCompiler::compile_lambda_proto(SCM formals, SCM body, FnCompiler* parent_c,
                                         SCM eval_clo,
                                         const std::vector<OuterEnvBinding>* outer_env,
                                         BytecodeObj* prealloc_bc,
                                         bool capture_all_enclosing,
                                         bool force_box_locals,
                                         bool allow_internal_defines) {
    auto& v = vm();
    v.check_c_stack();
    HandleScope hs(v.heap());
    Handle h_formals = hs.create(formals);
    Handle h_body = hs.create(body);
    Handle h_eval_clo = hs.create(eval_clo);
    auto* bc = prealloc_bc ? prealloc_bc : v.heap().alloc<BytecodeObj>();
    Handle h_bc = hs.create(SCM::from_obj(bc));
    (void)h_formals; (void)h_body; (void)h_eval_clo; (void)h_bc;
    Handle h_ec = hs.create(parent_c ? parent_c->eval_closure : eval_clo);
    bc->eval_closure.set(v.heap(), bc, h_ec.get());
    bc->cached_env.set(v.heap(), bc, h_ec.get().is_true() ? v.list1(h_ec) : SCM_EOL);
    bc->is_child_closure = (parent_c != nullptr);
    if (parent_c != nullptr) {
        SCM top_root = is_bytecode(parent_c->bc->root_bc)
                     ? parent_c->bc->root_bc.get()
                     : SCM::from_obj(parent_c->bc);
        bc->root_bc.set(v.heap(), bc, top_root);
    }
    bc->source_formals.set(v.heap(), bc, formals);
    bc->source_body.set(v.heap(), bc, body);

    FnCompiler fc;
    fc.parent = parent_c;
    fc.bc = bc;
    fc.eval_closure = bc->eval_closure;
    fc.outer_env = parent_c ? parent_c->outer_env : outer_env;

    // Parse formals (single source of truth with BSyn::Lambda and valid_lambda_formals_and_body)
    std::vector<SCM> params;
    bool has_rest = false;
    if (parse_lambda_formals(formals, params, has_rest) != FormalsErr::Ok) {
        return nullptr;
    }
    bc->arity_req = static_cast<uint16_t>(has_rest ? params.size() - 1 : params.size());
    bc->has_rest = has_rest;

    SCM compile_body_expr = body;
    if (allow_internal_defines && is_pair(body) && is_string(car(body)) && is_pair(cdr(body))) {
        compile_body_expr = cdr(body);
    }

    {
        std::vector<SCM> init_scope(params.begin(), params.end());
        fc.prescan_body(compile_body_expr, false, init_scope);
    }
    fc.box_all_locals = fc.has_escaping_lambda || force_box_locals;
    bc->all_locals_boxed = fc.box_all_locals;

    for (SCM p : params) {
        uint16_t sl = fc.alloc_slot();
        bool boxed = fc.box_all_locals || vec_has(fc.mutated_syms, p);
        fc.locals.push_back(LocalVar::make_slot(p, sl, boxed));
        if (boxed) fc.emit(enc_u24(OP_BOX_INIT, sl));
    }

    if (!fc.compile_body(compile_body_expr, true, allow_internal_defines) || fc.failed) {
        return nullptr;
    }

    if (capture_all_enclosing && fc.parent != nullptr) {
        std::vector<SCM> seen_syms;
        seen_syms.reserve(fc.upvals.size() + 8);
        for (const auto& u : fc.upvals) seen_syms.push_back(u.sym);
        FnCompiler* root_fc = fc.parent;
        for (FnCompiler* anc = fc.parent; anc != nullptr; anc = anc->parent) {
            root_fc = anc;
            for (size_t i = anc->locals.size(); i > 0; --i) {
                const auto& lv = anc->locals[i - 1];
                if (vec_has(seen_syms, lv.sym)) continue;
                seen_syms.push_back(lv.sym);
                if (lv.is_loop()) continue;
                UpvalKind uk;
                bool uchk = false;
                fc.resolve_upval(lv.sym, uk, uchk);
                if (fc.failed) return nullptr;
            }
        }
        if (root_fc && root_fc->outer_env) {
            for (const auto& ob : *root_fc->outer_env) {
                if (vec_has(seen_syms, ob.sym)) continue;
                seen_syms.push_back(ob.sym);
                UpvalKind uk;
                bool uchk = false;
                fc.resolve_upval(ob.sym, uk, uchk);
                if (fc.failed) return nullptr;
            }
        }
    }

    if (fc.upvals.size() > 0xFFFFu) {
        return nullptr;
    }
    bc->max_locals = fc.max_slot;
    bc->num_upvals = static_cast<uint16_t>(fc.upvals.size());
    bc->max_stack = std::max<uint32_t>(64, static_cast<uint32_t>(bc->code.size()) + fc.max_call_args + 16);
    v.heap().charge_bytes(bc->code.capacity() * sizeof(uint32_t) +
                          (bc->consts.capacity() + bc->globals.capacity() + bc->global_syms.capacity() +
                           bc->upval_syms.capacity() + bc->upval_known_bc.capacity()) * sizeof(SCM));
    if (parent_c && bc->has_memo_macro) {
        parent_c->bc->has_memo_macro = true;
        parent_c->bc->compiled_memo_epoch = bc->compiled_memo_epoch;
    }
    return bc;
}

BytecodeObj* FnCompiler::compile_top_expr_proto(SCM expr, SCM eval_clo,
                                           const std::vector<OuterEnvBinding>* outer,
                                           bool allow_define) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_expr = hs.create(expr);
    Handle h_eval_clo = hs.create(eval_clo);
    auto* bc = v.heap().alloc<BytecodeObj>();
    Handle h_bc = hs.create(SCM::from_obj(bc));
    (void)h_expr; (void)h_eval_clo; (void)h_bc;
    bc->eval_closure.set(v.heap(), bc, h_eval_clo.get());
    bc->cached_env.set(v.heap(), bc, h_eval_clo.get().is_true() ? v.list1(h_eval_clo) : SCM_EOL);
    bc->source_formals.set(v.heap(), bc, SCM_EOL);
    bc->source_body.set(v.heap(), bc, v.list1(h_expr));
    bc->arity_req = 0;
    bc->has_rest = false;
    bc->is_internal_helper = true; // hide synthetic top-level eval wrapper from make-stack

    FnCompiler fc;
    fc.parent = nullptr;
    fc.bc = bc;
    fc.eval_closure = eval_clo;
    fc.outer_env = outer;
    fc.allow_top_define = allow_define;
    fc.is_top_thunk = allow_define;

    {
        std::vector<SCM> init_scope;
        fc.prescan_body(bc->source_body, false, init_scope);
    }
    fc.box_all_locals = fc.has_escaping_lambda;
    bc->all_locals_boxed = fc.box_all_locals;

    if (!fc.compile_expr(expr, true) || fc.failed) {
        return nullptr;
    }
    if (fc.upvals.size() > 0xFFFFu) {
        return nullptr;
    }
    bc->max_locals = fc.max_slot;
    bc->num_upvals = static_cast<uint16_t>(fc.upvals.size());
    bc->max_stack = std::max<uint32_t>(64, static_cast<uint32_t>(bc->code.size()) + fc.max_call_args + 16);
    v.heap().charge_bytes(bc->code.capacity() * sizeof(uint32_t) +
                          (bc->consts.capacity() + bc->globals.capacity() + bc->global_syms.capacity() +
                           bc->upval_syms.capacity() + bc->upval_known_bc.capacity()) * sizeof(SCM));
    return bc;
}

BytecodeObj* compile_lambda_proto_entry(SCM formals, SCM body, SCM eval_clo,
                                        const std::vector<OuterEnvBinding>* outer_env,
                                        BytecodeObj* pre_bc,
                                        bool force_box_locals) {
    OldAllocScope old_scope(vm().heap());
    return FnCompiler::compile_lambda_proto(formals, body, nullptr, eval_clo, outer_env, pre_bc, true, force_box_locals);
}

BytecodeObj* compile_top_expr_entry(SCM expr, SCM eval_clo,
                                    const std::vector<OuterEnvBinding>* outer,
                                    bool allow_define) {
    OldAllocScope old_scope(vm().heap());
    return FnCompiler::compile_top_expr_proto(expr, eval_clo, outer, allow_define);
}

} // namespace guile::bc_detail
