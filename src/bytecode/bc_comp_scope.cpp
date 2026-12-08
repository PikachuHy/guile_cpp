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

uint32_t FnCompiler::add_const(SCM v) {
    auto it = const_map.find(v.bits);
    if (it != const_map.end()) return it->second;
    if (bc->consts.size() > MAX_U24) { failed = true; return 0; }
    uint32_t idx = static_cast<uint32_t>(bc->consts.size());
    bc->consts.push_back(vm().heap(), bc, v);
    const_map.emplace(v.bits, idx);
    return idx;
}

bool FnCompiler::emit_syntax_error(const char* subr, const char* msg, SCM irritants, bool tail) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_irr = hs.create(irritants);
    Handle h_s = hs.create(subr ? v.make_string(subr) : SCM_BOOL_F);
    Handle h_m = hs.create(v.make_string(msg));
    auto* vec = v.heap().alloc<VectorObj>(3, SCM_BOOL_F);
    vec->elts.set(v.heap(), vec, 0, h_s.get());
    vec->elts.set(v.heap(), vec, 1, h_m.get());
    vec->elts.set(v.heap(), vec, 2, h_irr.get());
    emit(enc_u24(OP_SYNTAX_ERROR, add_const(SCM::from_obj(vec))));
    if (tail) emit(enc0(OP_RETURN));
    return true;
}

bool FnCompiler::emit_syntax_error_1(const char* subr, const char* msg, SCM a, bool tail) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_a = hs.create(a);
    return emit_syntax_error(subr, msg, v.list1(h_a), tail);
}

bool FnCompiler::emit_syntax_error_2(const char* subr, const char* msg, SCM a, SCM b, bool tail) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_a = hs.create(a);
    Handle h_b = hs.create(b);
    return emit_syntax_error(subr, msg, v.list2(h_a, h_b), tail);
}

// Unified reified-environment descriptor builder shared by OP_REIFY_ENV & OP_CHECK_MACRO:
// Always captures all unshadowed enclosing bindings from parent compilers and outer_env first!
SCM FnCompiler::build_reified_env_desc() {
    auto& v = vm();
    {
        std::vector<SCM> seen;
        for (const auto& lv : locals) seen.push_back(lv.sym);
        for (const auto& uv : upvals) seen.push_back(uv.sym);
        FnCompiler* root_fc = this;
        for (FnCompiler* anc = parent; anc != nullptr; anc = anc->parent) {
            root_fc = anc;
            for (size_t i = anc->locals.size(); i > 0; --i) {
                const auto& lv = anc->locals[i - 1];
                if (vec_has(seen, lv.sym)) continue;
                seen.push_back(lv.sym);
                if (lv.is_loop()) continue;
                UpvalKind uk;
                bool uchk = false;
                resolve_upval(lv.sym, uk, uchk);
            }
        }
        if (root_fc->outer_env) {
            for (const auto& ob : *root_fc->outer_env) {
                if (vec_has(seen, ob.sym)) continue;
                seen.push_back(ob.sym);
                UpvalKind uk;
                bool uchk = false;
                resolve_upval(ob.sym, uk, uchk);
            }
        }
    }
    std::vector<SCM> seen;
    ScmRootVec desc(v.heap());
    // Innermost locals first
    for (size_t i = locals.size(); i > 0; --i) {
        const auto& lv = locals[i - 1];
        if (vec_has(seen, lv.sym)) continue;
        seen.push_back(lv.sym);
        auto sl = lv.slot_if_var();
        if (!sl) continue;
        desc.push_back(lv.sym);
        desc.push_back(ReifiedBindingTag{ReifiedBindingKind::Local, *sl}.encode());
    }
    // Then ALL upvalues (including CellCar / CellCdr, since CompactClosures lack cl->env!)
    for (size_t i = 0; i < upvals.size(); ++i) {
        if (i > 0xFFFFu) { failed = true; break; }
        const auto& uv = upvals[i];
        if (vec_has(seen, uv.sym)) continue;
        seen.push_back(uv.sym);
        ReifiedBindingKind kind = ReifiedBindingKind::Upval;
        if (uv.kind == UpvalKind::CellCar) kind = ReifiedBindingKind::CellCar;
        else if (uv.kind == UpvalKind::CellCdr) kind = ReifiedBindingKind::CellCdr;
        desc.push_back(uv.sym);
        desc.push_back(ReifiedBindingTag{kind, static_cast<uint16_t>(i)}.encode());
    }
    return desc.empty() ? SCM_EOL : v.heap().alloc_vector(desc);
}

void FnCompiler::emit_reify_env() {
    SCM desc_scm = build_reified_env_desc();
    emit(enc_u24(OP_REIFY_ENV, add_const(desc_scm)));
}

bool FnCompiler::emit_check_macro_begin(uint32_t& out_cidx) {
    if (bc->consts.size() > MAX_U24) { failed = true; return false; }
    out_cidx = static_cast<uint32_t>(bc->consts.size());
    bc->consts.push_back(vm().heap(), bc, SCM_BOOL_F);
    emit(enc_u24(OP_CHECK_MACRO, out_cidx));
    return true;
}

void FnCompiler::emit_check_macro_finish(uint32_t chk_cidx, SCM orig_expr, bool tail) {
    auto& v = vm();
    uint32_t skip_pc = static_cast<uint32_t>(bc->code.size());
    HandleScope hs_chk(v.heap());
    Handle h_expr_chk = hs_chk.create(orig_expr);
    SCM desc_scm = build_reified_env_desc();
    Handle h_desc_chk = hs_chk.create(desc_scm);
    ScmRootVec info_vec(v.heap());
    info_vec.assign({
        h_expr_chk.get(),
        h_desc_chk.get(),
        SCM::from_bool(tail),
        SCM::from_fixnum(static_cast<int64_t>(skip_pc)),
        is_pair(h_expr_chk.get()) ? car(h_expr_chk.get()) : SCM_BOOL_F
    });
    SCM info_scm = v.heap().alloc_vector(info_vec);
    bc->consts.set(v.heap(), bc, chk_cidx, info_scm);
}

uint32_t FnCompiler::add_global(SCM sym, FastBuiltinId fb) {
    auto it = global_map.find(sym.bits);
    if (it != global_map.end()) {
        if (fb != FB_NONE && it->second < bc->compiled_fast_ids.size()) {
            bc->compiled_fast_ids[it->second] = static_cast<uint8_t>(fb);
        }
        return it->second;
    }
    if (bc->global_syms.size() > MAX_U24) { failed = true; return 0; }
    uint32_t idx = static_cast<uint32_t>(bc->global_syms.size());
    bc->global_syms.push_back(vm().heap(), bc, sym);
    SCM var = vm().sym2var_pure(sym, eval_closure);
    bc->globals.push_back(vm().heap(), bc, is_variable(var) ? var : SCM_BOOL_F);
    bc->global_epochs.push_back(is_symbol(sym) ? as_obj<SymbolObj>(sym)->def_epoch : 0);
    bc->compiled_fast_ids.push_back(static_cast<uint8_t>(fb));
    bc->globals_mod_epoch = vm().module_epoch;
    global_map.emplace(sym.bits, idx);
    return idx;
}

// Lookup symbol in current locals (returns index in locals, or -1)
int FnCompiler::find_local(SCM sym) const {
    for (int i = static_cast<int>(locals.size()) - 1; i >= 0; --i) {
        if (locals[static_cast<size_t>(i)].sym == sym) return i;
    }
    return -1;
}

bool FnCompiler::is_lexically_bound(SCM sym) const {
    if (find_local(sym) >= 0) return true;
    if (parent) return parent->is_lexically_bound(sym);
    if (outer_env) {
        for (const auto& b : *outer_env) if (b.sym == sym) return true;
    }
    return false;
}

// Resolve as upvalue (recursively capturing through parent compilers or reified outer env bindings)
// Returns upval index in `upvals`, or -1 if global
int FnCompiler::resolve_upval(SCM sym, UpvalKind& out_kind, bool& out_chk, SCM* out_known_bc) {
    for (size_t i = 0; i < upvals.size(); ++i) {
        if (upvals[i].sym == sym) {
            out_kind = upvals[i].kind;
            out_chk = upvals[i].check_undef;
            if (out_known_bc) *out_known_bc = upvals[i].known_bc;
            return static_cast<int>(i);
        }
    }
    if (parent) {
        int pl = parent->find_local(sym);
        if (pl >= 0) {
            const auto& lv = parent->locals[static_cast<size_t>(pl)];
            auto pl_slot = lv.slot_if_var();
            if (!pl_slot) {
                // An inlined named-let loop has no closure slot; cannot be captured as an upvalue!
                failed = true;
                return -1;
            }
            if (upvals.size() >= 0xFFFFu) { failed = true; return -1; }
            UpvalKind k = lv.boxed ? UpvalKind::Box : UpvalKind::Val;
            int idx = static_cast<int>(upvals.size());
            upvals.push_back({sym, k, true, *pl_slot, lv.check_undef, lv.known_bc});
            bc->upval_descs.push_back({*pl_slot, UpvalSrcKind::ParentLocal});
            bc->upval_syms.push_back(vm().heap(), bc, sym);
            bc->upval_kinds.push_back(k);
            bc->upval_known_bc.push_back(vm().heap(), bc, lv.known_bc);
            out_kind = k;
            out_chk = lv.check_undef;
            if (out_known_bc) *out_known_bc = lv.known_bc;
            return idx;
        }
        UpvalKind pk;
        bool pchk = false;
        SCM pknown = SCM_BOOL_F;
        int pu = parent->resolve_upval(sym, pk, pchk, &pknown);
        if (pu >= 0) {
            if (static_cast<uint32_t>(pu) > 0xFFFFu || upvals.size() >= 0xFFFFu) {
                failed = true;
                return -1;
            }
            int idx = static_cast<int>(upvals.size());
            upvals.push_back({sym, pk, false, static_cast<uint16_t>(pu), pchk, pknown});
            bc->upval_descs.push_back({static_cast<uint16_t>(pu), UpvalSrcKind::ParentUpval});
            bc->upval_syms.push_back(vm().heap(), bc, sym);
            bc->upval_kinds.push_back(pk);
            bc->upval_known_bc.push_back(vm().heap(), bc, pknown);
            out_kind = pk;
            out_chk = pchk;
            if (out_known_bc) *out_known_bc = pknown;
            return idx;
        }
        return -1;
    }
    if (outer_env) {
        for (size_t i = 0; i < outer_env->size(); ++i) {
            if ((*outer_env)[i].sym == sym) {
                if (i > 0xFFFFu || upvals.size() >= 0xFFFFu) {
                    failed = true;
                    return -1;
                }
                bool chk = (*outer_env)[i].is_box;
                UpvalKind k = (*outer_env)[i].is_box
                            ? UpvalKind::Box
                            : ((*outer_env)[i].is_cdr ? UpvalKind::CellCdr : UpvalKind::CellCar);
                int idx = static_cast<int>(upvals.size());
                upvals.push_back({sym, k, false, static_cast<uint16_t>(i), chk, SCM_BOOL_F});
                bc->upval_descs.push_back({static_cast<uint16_t>(i), UpvalSrcKind::OuterEnv});
                bc->upval_syms.push_back(vm().heap(), bc, sym);
                bc->upval_kinds.push_back(k);
                bc->upval_known_bc.push_back(vm().heap(), bc, SCM_BOOL_F);
                out_kind = k;
                out_chk = chk;
                if (out_known_bc) *out_known_bc = SCM_BOOL_F;
                return idx;
            }
        }
    }
    return -1;
}

// Resolve known_bc for a local or upvalue symbol (used for call-only escape analysis).
// Never trusts mutable outer_env bindings!
SCM FnCompiler::lookup_known_bc(SCM sym) const {
    if (!is_symbol(sym)) return SCM_BOOL_F;
    int l = find_local(sym);
    if (l >= 0) return locals[static_cast<size_t>(l)].known_bc;
    for (const auto& u : upvals) {
        if (u.sym == sym) return u.known_bc;
    }
    if (parent) return parent->lookup_known_bc(sym);
    return SCM_BOOL_F;
}

bool FnCompiler::is_lexical_maybe_macro(SCM sym) const noexcept {
    if (!is_symbol(sym)) return false;
    for (size_t i = locals.size(); i > 0; --i) {
        if (locals[i - 1].sym == sym) return locals[i - 1].is_maybe_macro;
    }
    if (parent) return parent->is_lexical_maybe_macro(sym);
    if (outer_env) {
        for (const auto& ob : *outer_env) {
            if (ob.sym == sym) return ob.is_maybe_macro;
        }
    }
    return false;
}

bool FnCompiler::expr_may_produce_macro(SCM expr, int depth) const noexcept {
    if (depth > 8) return true;
    if (is_macro_constructor_expr(expr)) return true;
    if (is_symbol(expr)) {
        if (is_lexical_maybe_macro(expr)) return true;
        if (!is_lexically_bound(expr)) {
            SCM var = vm().sym2var_pure(expr, eval_closure);
            if (is_variable(var) && is_macro(as_obj<VariableObj>(var)->value)) {
                return true;
            }
        }
        return false;
    }
    if (!is_pair(expr)) return false;
    SCM h = car(expr);
    auto& v = vm();
    if (!is_macro(h) &&
        h != v.sym_if && h != v.sym_begin && h != v.sym_and && h != v.sym_or &&
        h != v.sym_cond && h != v.sym_let && h != v.sym_let_star && h != v.sym_letrec) {
        return false;
    }
    BSyn bs = resolve_bsyn(h);
    auto scan_list = [&](SCM lst) -> bool {
        SCM p = lst, slow = lst;
        bool step = false;
        while (is_pair(p)) {
            if (expr_may_produce_macro(car(p), depth + 1)) return true;
            p = cdr(p);
            if (step) slow = cdr(slow);
            step = !step;
            if (p == slow) return true;
        }
        return false;
    };
    if (bs == BSyn::If || bs == BSyn::Begin || bs == BSyn::And || bs == BSyn::Or) {
        return scan_list(cdr(expr));
    } else if (bs == BSyn::Cond) {
        SCM p = cdr(expr), slow = p;
        bool step = false;
        while (is_pair(p)) {
            if (is_pair(car(p))) {
                if (expr_may_produce_macro(car(car(p)), depth + 1)) return true;
                if (scan_list(cdr(car(p)))) return true;
            }
            p = cdr(p);
            if (step) slow = cdr(slow);
            step = !step;
            if (p == slow) return true;
        }
    } else if (bs == BSyn::Let || bs == BSyn::LetStar || bs == BSyn::Letrec) {
        if (is_pair(cdr(expr))) {
            SCM rest_l = cdr(expr);
            if (bs == BSyn::Let && is_symbol(car(rest_l)) && is_pair(cdr(rest_l))) rest_l = cdr(rest_l);
            SCM b = car(rest_l), b_slow = b;
            bool b_step = false;
            while (is_pair(b)) {
                SCM entry = car(b);
                if (is_pair(entry) && is_pair(cdr(entry)) && expr_may_produce_macro(car(cdr(entry)), depth + 1)) {
                    return true;
                }
                b = cdr(b);
                if (b_step) b_slow = cdr(b_slow);
                b_step = !b_step;
                if (b == b_slow) return true;
            }
            return scan_list(cdr(rest_l));
        }
    }
    return false;
}

EscapeAnalyzer FnCompiler::make_escape_analyzer() const {
    return EscapeAnalyzer(
        eval_closure,
        [this](SCM s) { return is_lexically_bound(s); },
        [this](SCM s) { return lookup_known_bc(s); },
        [this](SCM s) { return is_lexical_maybe_macro(s); });
}

uint32_t FnCompiler::compute_call_only_mask(SCM fn_sym, SCM formals, SCM body) const {
    return make_escape_analyzer().compute_call_only_mask(fn_sym, formals, body);
}

// Lookup global syntax (returns BSyn::None if lexically shadowed or not a builtin macro)
BSyn FnCompiler::resolve_bsyn(SCM sym) const {
    if (is_macro(sym)) return get_bsyn(sym);
    if (!is_symbol(sym)) return BSyn::None;
    if (is_lexically_bound(sym)) return BSyn::None;
    SCM var = vm().sym2var_pure(sym, eval_closure);
    if (!is_variable(var)) return BSyn::None;
    return get_bsyn(as_obj<VariableObj>(var)->value);
}

// Lookup fast builtin op for a global call (only if not shadowed & root var matches!)
FastBuiltinId FnCompiler::resolve_fast_builtin(SCM sym) {
    if (!is_symbol(sym) || is_lexically_bound(sym)) return FB_NONE;
    if (vm().fast_builtin_sym_flags.find(sym) == vm().fast_builtin_sym_flags.end()) return FB_NONE;
    bool saw_binder = false;
    SCM var = vm().sym2var_pure(sym, eval_closure, &saw_binder);
    if (saw_binder || !is_variable(var)) return FB_NONE;
    auto it = vm().fast_builtin_vars.find(var);
    if (it == vm().fast_builtin_vars.end()) return FB_NONE;
    // Reject cross-builtin aliasing (e.g. module binding `<` to root `=`)!
    auto vsit = vm().fast_builtin_var_syms.find(var);
    if (vsit == vm().fast_builtin_var_syms.end() || vsit->second != sym) return FB_NONE;
    bc->fast_sym_epoch = vm().fast_sym_epoch;
    return static_cast<FastBuiltinId>(it->second);
}

BSyn FnCompiler::resolve_bsyn_with_scope(SCM head, const std::vector<SCM>& extra_scope) const {
    if (is_macro(head)) return get_bsyn(head);
    if (!is_symbol(head)) return BSyn::None;
    if (vec_has(extra_scope, head) || is_lexically_bound(head)) return BSyn::None;
    SCM var = vm().sym2var_pure(head, eval_closure);
    if (!is_variable(var)) return BSyn::None;
    return get_bsyn(as_obj<VariableObj>(var)->value);
}

void FnCompiler::prescan_body(SCM body, bool in_inner_lambda, std::vector<SCM>& scope) {
    EscapeAnalysisResult res;
    res.has_escaping_lambda = has_escaping_lambda;
    res.mutated_syms = std::move(mutated_syms);
    res.captured_syms = std::move(captured_syms);
    make_escape_analyzer().prescan_body(body, in_inner_lambda, scope, res);
    has_escaping_lambda = res.has_escaping_lambda;
    mutated_syms = std::move(res.mutated_syms);
    captured_syms = std::move(res.captured_syms);
}

void FnCompiler::collect_internal_define_names(SCM body, const std::vector<SCM>& outer_scope, std::vector<SCM>& out_names) const {
    make_escape_analyzer().collect_internal_define_names(body, outer_scope, out_names);
}

// Single source of truth: delegate directly to EscapeAnalyzer::can_inline_named_let!
bool FnCompiler::can_inline_named_let(SCM loop_sym, const std::vector<SCM>& param_names, SCM body, bool in_tail) const {
    if (vec_has(mutated_syms, loop_sym)) return false;
    return make_escape_analyzer().can_inline_named_let(loop_sym, param_names, body, in_tail);
}

bool FnCompiler::in_top_env() const noexcept {
    return allow_top_define && parent == nullptr && locals.empty() && (!outer_env || outer_env->empty());
}

void FnCompiler::emit_top_begin(SCM forms, bool tail) {
    // Snapshot top-level begin forms into an immutable VectorObj so macros mutating
    // the source pair list mid-evaluation cannot cause SIGSEGV or cycle hangs.
    ScmRootVec forms_snap(vm().heap());
    for (SCM cur = forms; is_pair(cur); cur = cdr(cur)) {
        forms_snap.push_back(car(cur));
    }
    SCM forms_vec = vm().heap().alloc_vector(forms_snap);
    emit(enc_u24(tail ? OP_TAIL_TOP_BEGIN : OP_TOP_BEGIN, add_const(forms_vec)));
}

// Check for leading internal defines (including macros expanding to define) in a body
bool FnCompiler::compile_body(SCM body, bool tail, bool allow_internal_defines) {
    auto& v = vm();
    v.check_c_stack();
    if (!is_pair(body) || scm_ilength(body) < 0) {
        return emit_syntax_error_1("eval", "Bad expression ~S", body, tail);
    }
    if (!allow_internal_defines) {
        if (in_top_env() && !cdr(body).is_null()) {
            emit_top_begin(body, tail);
            return true;
        }
        SCM cur = body;
        while (is_pair(cur)) {
            bool is_last = cdr(cur).is_null();
            if (!compile_expr(car(cur), tail && is_last)) return false;
            if (!is_last) emit(enc0(OP_POP));
            cur = cdr(cur);
        }
        return true;
    }
    auto is_expanding_user_macro = [&](SCM op, const std::vector<SCM>& extra_defs) -> bool {
        SCM mv = SCM_BOOL_F;
        if (is_macro(op)) mv = op;
        else if (is_symbol(op) && !vec_has(extra_defs, op)) {
            if (is_lexically_bound(op)) {
                if (is_lexical_maybe_macro(op)) return true;
            } else {
                SCM var = v.sym2var_pure(op, eval_closure);
                if (is_variable(var) && is_macro(as_obj<VariableObj>(var)->value)) {
                    mv = as_obj<VariableObj>(var)->value;
                }
            }
        }
        if (!is_macro(mv)) return false;
        MacroKind k = as_obj<MacroObj>(mv)->kind;
        return k == MacroKind::Macro || k == MacroKind::MemoizingMacro;
    };
    auto emit_dynamic_body = [&]() -> bool {
        emit_reify_env();
        emit(enc_u24(tail ? OP_TAIL_EXEC_DYNAMIC_BODY : OP_EXEC_DYNAMIC_BODY, add_const(body)));
        bc->has_memo_macro = true;
        bc->compiled_memo_epoch = v.macro_memo_epoch;
        return true;
    };

    SCM first = car(body);
    std::vector<SCM> empty_defs;
    if (is_pair(first) && is_expanding_user_macro(car(first), empty_defs)) {
        return emit_dynamic_body();
    }
    if (is_pair(first) && (is_symbol(car(first)) || is_macro(car(first)))) {
        BSyn bs = resolve_bsyn(car(first));
        if (bs == BSyn::Define) {
            // Fast static desugar when all leading defines are clean and followed by non-macro/non-begin exprs;
            // otherwise defer to runtime OP_EXEC_DYNAMIC_BODY (handles macros, begin-define, and exact syntax errors).
            HandleScope hs_def(v.heap());
            Handle h_body = hs_def.create(body);
            Handle h_cur = hs_def.create(body);
            Handle h_bindings_rev = hs_def.create(SCM_EOL);
            Handle h_pbindings_rev = hs_def.create(SCM_EOL);
            Handle h_target = hs_def.create(SCM_BOOL_F);
            Handle h_dbody = hs_def.create(SCM_BOOL_F);
            Handle h_ex = hs_def.create(SCM_BOOL_F);
            Handle h_pex = hs_def.create(SCM_BOOL_F);
            Handle h_nm = hs_def.create(SCM_BOOL_F);
            Handle h_tcdr = hs_def.create(SCM_BOOL_F);
            Handle h_inner = hs_def.create(SCM_BOOL_F);
            Handle h_slow_t = hs_def.create(SCM_BOOL_F);
            Handle h_bind_tmp = hs_def.create(SCM_BOOL_F);
            std::vector<SCM> defined_names;
            bool static_ok = true;
            while (is_pair(h_cur.get()) && is_pair(car(h_cur.get())) &&
                   (is_symbol(car(car(h_cur.get()))) || is_macro(car(car(h_cur.get())))) &&
                   !(is_symbol(car(car(h_cur.get()))) && vec_has(defined_names, car(car(h_cur.get())))) &&
                   resolve_bsyn(car(car(h_cur.get()))) == BSyn::Define) {
                SCM form = car(h_cur.get());
                SCM rest = cdr(form);
                if (!is_pair(rest)) { static_ok = false; break; }
                h_target.set(car(rest));
                h_dbody.set(cdr(rest));
                h_nm.set(SCM_BOOL_F);
                h_ex.set(SCM_BOOL_F);
                h_pex.set(SCM_BOOL_F);
                if (is_symbol(h_target.get())) {
                    h_nm.set(h_target.get());
                    if (h_dbody.get().is_null()) h_ex.set(SCM_UNSPECIFIED);
                    else if (is_pair(h_dbody.get()) && cdr(h_dbody.get()).is_null()) h_ex.set(car(h_dbody.get()));
                    else { static_ok = false; break; }
                    h_pex.set(h_ex.get());
                } else if (is_pair(h_target.get())) {
                    if (!is_pair(h_dbody.get()) || scm_ilength(h_dbody.get()) <= 0) { static_ok = false; break; }
                    h_tcdr.set(cdr(h_target.get()));
                    h_inner.set(v.cons(h_tcdr, h_dbody));
                    h_ex.set(v.cons(RootedScm::from_rooted(v.builtin_lambda_macro), h_inner));
                    h_inner.set(v.cons(h_tcdr, h_dbody));
                    h_pex.set(v.cons(RootedScm::from_rooted(v.sym_lambda), h_inner));
                    h_target.set(car(h_target.get()));
                    h_slow_t.set(h_target.get());
                    bool step_t = false;
                    while (is_pair(h_target.get())) {
                        h_tcdr.set(cdr(h_target.get()));
                        h_ex.set(v.list3(RootedScm::from_rooted(v.builtin_lambda_macro), h_tcdr, h_ex));
                        h_pex.set(v.list3(RootedScm::from_rooted(v.sym_lambda), h_tcdr, h_pex));
                        h_target.set(car(h_target.get()));
                        if (step_t) h_slow_t.set(car(h_slow_t.get()));
                        step_t = !step_t;
                        if (h_target.get() == h_slow_t.get()) { static_ok = false; break; }
                    }
                    if (!static_ok || !is_symbol(h_target.get())) { static_ok = false; break; }
                    h_nm.set(h_target.get());
                } else {
                    static_ok = false; break;
                }
                defined_names.push_back(h_nm.get());
                h_bind_tmp.set(v.list2(h_nm, h_ex));
                h_bindings_rev.set(v.cons(h_bind_tmp, h_bindings_rev));
                h_bind_tmp.set(v.list2(h_nm, h_pex));
                h_pbindings_rev.set(v.cons(h_bind_tmp, h_pbindings_rev));
                h_cur.set(cdr(h_cur.get()));
            }
            if (!static_ok || !is_pair(h_cur.get())) {
                body = h_body.get();
                return emit_dynamic_body();
            }
            // If remaining body starts with an unshadowed `begin` (containing define/begin/macro) or user macro, handle dynamically!
            if (is_pair(car(h_cur.get()))) {
                SCM nh = car(car(h_cur.get()));
                if (is_expanding_user_macro(nh, defined_names)) {
                    body = h_body.get();
                    return emit_dynamic_body();
                }
                if ((is_symbol(nh) && !vec_has(defined_names, nh)) || is_macro(nh)) {
                    if (resolve_bsyn(nh) == BSyn::Begin) {
                        SCM b = cdr(car(h_cur.get()));
                        if (b.is_null() || !is_pair(b) ||
                            (is_pair(car(b)) &&
                             (is_expanding_user_macro(car(car(b)), defined_names) ||
                              resolve_bsyn_with_scope(car(car(b)), defined_names) == BSyn::Define ||
                              resolve_bsyn_with_scope(car(car(b)), defined_names) == BSyn::Begin))) {
                            body = h_body.get();
                            return emit_dynamic_body();
                        }
                    }
                }
            }
            Handle h_rev_b = hs_def.create(scm_reverse(h_bindings_rev.get()));
            Handle h_lr_tail = hs_def.create(v.cons(h_rev_b, h_cur));
            Handle h_letrec_form = hs_def.create(v.cons(RootedScm::from_rooted(v.builtin_letrec_macro), h_lr_tail));
            if (h_body.get() == bc->source_body) {
                Handle h_rev_p = hs_def.create(scm_reverse(h_pbindings_rev.get()));
                Handle h_plr_tail = hs_def.create(v.cons(h_rev_p, h_cur));
                Handle h_pletrec = hs_def.create(v.cons(RootedScm::from_rooted(v.sym_letrec), h_plr_tail));
                SCM sbl = v.list1(h_pletrec);
                bc->source_body.set(v.heap(), bc, sbl);
            } else if (is_pair(bc->source_body) && is_string(car(bc->source_body)) && cdr(bc->source_body) == h_body.get()) {
                Handle h_doc = hs_def.create(car(bc->source_body));
                Handle h_rev_p = hs_def.create(scm_reverse(h_pbindings_rev.get()));
                Handle h_plr_tail = hs_def.create(v.cons(h_rev_p, h_cur));
                Handle h_pletrec = hs_def.create(v.cons(RootedScm::from_rooted(v.sym_letrec), h_plr_tail));
                SCM sbl = v.list2(h_doc, h_pletrec);
                bc->source_body.set(v.heap(), bc, sbl);
            }
            return compile_expr(h_letrec_form.get(), tail);
        }
        if (bs == BSyn::Begin) {
            SCM b = cdr(first);
            if (b.is_null() || !is_pair(b) ||
                (is_pair(car(b)) &&
                 (is_expanding_user_macro(car(car(b)), empty_defs) ||
                  resolve_bsyn(car(car(b))) == BSyn::Define ||
                  resolve_bsyn(car(car(b))) == BSyn::Begin))) {
                return emit_dynamic_body();
            }
        }
    }
    SCM cur = body;
    while (is_pair(cur)) {
        bool is_last = cdr(cur).is_null();
        if (!compile_expr(car(cur), tail && is_last)) return false;
        if (!is_last) emit(enc0(OP_POP));
        cur = cdr(cur);
    }
    return true;
}

bool FnCompiler::compile_var_ref(SCM sym) {
    int li = find_local(sym);
    if (li >= 0) {
        const auto& lv = locals[static_cast<size_t>(li)];
        auto sl = lv.slot_if_var();
        if (!sl) { failed = true; return false; }
        if (lv.boxed) emit(enc_u24(lv.check_undef ? OP_BOX_REF_CHK : OP_BOX_REF, *sl));
        else emit(enc_u24(lv.check_undef ? OP_LOCAL_REF_CHK : OP_LOCAL_REF, *sl));
        return true;
    }
    UpvalKind uk;
    bool uchk = false;
    int ui = resolve_upval(sym, uk, uchk);
    if (ui >= 0) {
        switch (uk) {
        case UpvalKind::Val: emit(enc_u24(OP_UPVAL_REF, static_cast<uint32_t>(ui))); break;
        case UpvalKind::Box: emit(enc_u24(uchk ? OP_UPVAL_BOX_REF_CHK : OP_UPVAL_BOX_REF, static_cast<uint32_t>(ui))); break;
        case UpvalKind::CellCar: emit(enc_u24(OP_CELL_CAR_REF, static_cast<uint32_t>(ui))); break;
        case UpvalKind::CellCdr: emit(enc_u24(OP_CELL_CDR_REF, static_cast<uint32_t>(ui))); break;
        }
        return true;
    }
    uint32_t gi = add_global(sym);
    if (failed) return false;
    emit(enc_u24(OP_GLOBAL_REF, gi));
    return true;
}

bool FnCompiler::compile_var_set(SCM sym) {
    // Value is on top of stack; leaves SCM_UNSPECIFIED on stack
    int li = find_local(sym);
    if (li >= 0) {
        const auto& lv = locals[static_cast<size_t>(li)];
        auto sl = lv.slot_if_var();
        if (!sl) { failed = true; return false; }
        if (lv.boxed) emit(enc_u24(OP_BOX_SET, *sl));
        else emit(enc_u24(OP_LOCAL_SET, *sl));
        emit(enc0(OP_UNSPEC));
        return true;
    }
    UpvalKind uk;
    bool uchk = false;
    int ui = resolve_upval(sym, uk, uchk);
    if (ui >= 0) {
        switch (uk) {
        case UpvalKind::Box: emit(enc_u24(OP_UPVAL_BOX_SET, static_cast<uint32_t>(ui))); break;
        case UpvalKind::CellCar: emit(enc_u24(OP_CELL_CAR_SET, static_cast<uint32_t>(ui))); break;
        case UpvalKind::CellCdr: emit(enc_u24(OP_CELL_CDR_SET, static_cast<uint32_t>(ui))); break;
        case UpvalKind::Val: failed = true; return false; // shouldn't happen since prescan boxes mutated+captured
        }
        emit(enc0(OP_UNSPEC));
        return true;
    }
    uint32_t gi = add_global(sym);
    if (failed) return false;
    emit(enc_u24(OP_GLOBAL_SET, gi));
    emit(enc0(OP_UNSPEC));
    return true;
}

} // namespace guile::bc_detail
