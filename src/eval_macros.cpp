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

// Lexical environment lookup, define desugaring, macro memoization, and copy-tree.

#include "eval_internal.hpp"
#include "guile_cpp/checked_ops.hpp"
#include <algorithm>
#include <unordered_map>

namespace guile::eval_detail {

BindingLoc lookup_binding(SCM sym, SCM env, bool definep) {
    SCM e = env;
    SCM e_slow = env;
    size_t e_step = 0;
    while (is_pair(e)) {
        SCM frame = car(e);
        if (is_pair(frame)) {
            SCM vars = car(frame);
            SCM vals = cdr(frame);
            SCM prev_val_pair = frame;
            bool is_first = true;
            SCM v_slow = vars;
            size_t v_step = 0;
            bool malformed = false;
            while (is_pair(vars)) {
                if (!is_pair(vals)) {
                    malformed = true;
                    break;
                }
                if (car(vars) == sym) {
                    return {BindingKind::LocalCar, vals};
                }
                vars = cdr(vars);
                prev_val_pair = vals;
                vals = cdr(vals);
                is_first = false;
                if (++v_step > 0 && vars == v_slow) {
                    malformed = true;
                    break;
                }
                if ((v_step & 1) == 0 && is_pair(v_slow)) v_slow = cdr(v_slow);
            }
            if (!malformed && vars == sym) {
                return {BindingKind::LocalCdr, is_first ? frame : prev_val_pair};
            }
            e = cdr(e);
            if (++e_step > 0 && e == e_slow) return {BindingKind::NotFound, SCM_BOOL_F};
            if ((e_step & 1) == 0 && is_pair(e_slow)) e_slow = cdr(e_slow);
        } else if (frame.is_null()) {
            e = cdr(e);
            if (++e_step > 0 && e == e_slow) return {BindingKind::NotFound, SCM_BOOL_F};
            if ((e_step & 1) == 0 && is_pair(e_slow)) e_slow = cdr(e_slow);
        } else {
            // Top-level eval-closure frame
            SCM var = vm().sym2var(sym, frame, definep);
            if (var.is_true()) return {BindingKind::GlobalVar, var};
            return {BindingKind::NotFound, SCM_BOOL_F};
        }
    }
    SCM var = vm().sym2var(sym, SCM_BOOL_F, definep);
    if (var.is_true()) return {BindingKind::GlobalVar, var};
    return {BindingKind::NotFound, SCM_BOOL_F};
}

SCM get_binding_value(const BindingLoc& loc, SCM sym) {
    switch (loc.kind) {
    case BindingKind::LocalCar: {
        SCM v = car(loc.cell);
        if (is_box(v)) v = as_obj<BoxObj>(v)->val;
        if (v.is_undefined()) {
            HandleScope hs(vm().heap());
            Handle h_sym = hs.create(sym);
            vm().error(vm().sym_unbound_variable, nullptr, "Variable used before given a value: ~S", vm().list1(h_sym), SCM_BOOL_F);
        }
        return v;
    }
    case BindingKind::LocalCdr: {
        SCM v = cdr(loc.cell);
        if (is_box(v)) v = as_obj<BoxObj>(v)->val;
        if (v.is_undefined()) {
            HandleScope hs(vm().heap());
            Handle h_sym = hs.create(sym);
            vm().error(vm().sym_unbound_variable, nullptr, "Variable used before given a value: ~S", vm().list1(h_sym), SCM_BOOL_F);
        }
        return v;
    }
    case BindingKind::GlobalVar: {
        SCM v = as_obj<VariableObj>(loc.cell)->value;
        if (v.is_undefined()) {
            HandleScope hs(vm().heap());
            Handle h_sym = hs.create(sym);
            vm().error(vm().sym_unbound_variable, nullptr, "Unbound variable: ~S", vm().list1(h_sym), SCM_BOOL_F);
        }
        return v;
    }
    case BindingKind::NotFound: {
        HandleScope hs(vm().heap());
        Handle h_sym = hs.create(sym);
        vm().error(vm().sym_unbound_variable, nullptr, "Unbound variable: ~S", vm().list1(h_sym), SCM_BOOL_F);
    }
    }
    return SCM_UNDEFINED;
}

SCM lookup_env_opt(SCM sym, SCM env) {
    auto loc = lookup_binding(sym, env, false);
    if (loc.kind == BindingKind::NotFound) return SCM_UNDEFINED;
    if (loc.kind == BindingKind::LocalCar) {
        SCM v = car(loc.cell);
        return is_box(v) ? as_obj<BoxObj>(v)->val : v;
    }
    if (loc.kind == BindingKind::LocalCdr) {
        SCM v = cdr(loc.cell);
        return is_box(v) ? as_obj<BoxObj>(v)->val : v;
    }
    return as_obj<VariableObj>(loc.cell)->value;
}

// Built-in syntax IDs stored in MacroObj::extra (enum class BuiltinSyntax defined in scm.hpp)
BuiltinSyntax get_builtin_syntax(SCM op_val) {
    if (is_macro(op_val) && as_obj<MacroObj>(op_val)->kind == MacroKind::BuiltinMacro) {
        return static_cast<BuiltinSyntax>(as_obj<MacroObj>(op_val)->builtin_syntax_id());
    }
    return BuiltinSyntax::None;
}

bool is_syntax_sym(SCM sym, BuiltinSyntax expected, SCM env) {
    if (is_macro(sym)) return get_builtin_syntax(sym) == expected;
    if (!is_symbol(sym)) return false;
    SCM val = lookup_env_opt(sym, env);
    return get_builtin_syntax(val) == expected;
}

// Desugar (define (f a b) body...) -> (define f (lambda (a b) body...))
// Also handles curried (define ((f a) b) body...)
void desugar_define(SCM form, SCM& out_name, SCM& out_expr, SCM* out_printable = nullptr) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_form = hs.create(form);
    SCM rest = cdr(h_form.get());
    if (!is_pair(rest)) v.error(v.sym_syntax_error, "define", "Missing expression in ~S", v.list1(h_form));
    Handle h_target = hs.create(car(rest));
    Handle h_body = hs.create(cdr(rest));
    if (is_symbol(h_target.get())) {
        out_name = h_target.get();
        if (h_body.get().is_null()) {
            out_expr = SCM_UNSPECIFIED;
        } else if (is_pair(h_body.get()) && cdr(h_body.get()).is_null()) {
            out_expr = car(h_body.get());
        } else {
            v.error(v.sym_syntax_error, "define", "Missing or extra expression in ~S", v.list1(h_form));
        }
        if (out_printable) *out_printable = out_expr;
        return;
    }
    if (is_pair(h_target.get())) {
        if (!is_pair(h_body.get()) || scm_ilength(h_body.get()) <= 0) {
            v.error(v.sym_syntax_error, "define", "Bad expression ~S", v.list1(h_form));
        }
        Handle h_tcdr = hs.create(cdr(h_target.get()));
        Handle h_inner = hs.create(v.cons(h_tcdr, h_body));
        Handle h_expr = hs.create(v.cons(RootedScm::from_rooted(v.builtin_lambda_macro), h_inner));
        Handle h_pexpr = hs.create(SCM_BOOL_F);
        if (out_printable) {
            h_inner.set(v.cons(h_tcdr, h_body));
            h_pexpr.set(v.cons(RootedScm::from_rooted(v.sym_lambda), h_inner));
        }
        Handle h_slow = hs.create(h_target.get());
        h_target.set(car(h_target.get()));
        size_t step = 0;
        while (is_pair(h_target.get())) {
            if (h_target.get() == h_slow.get()) {
                v.error(v.sym_syntax_error, "define", "Bad variable in ~S", v.list1(h_form));
            }
            if ((++step & 1) == 0 && is_pair(h_slow.get())) h_slow.set(car(h_slow.get()));
            h_tcdr.set(cdr(h_target.get()));
            h_expr.set(v.list3(RootedScm::from_rooted(v.builtin_lambda_macro), h_tcdr, h_expr));
            if (out_printable) h_pexpr.set(v.list3(RootedScm::from_rooted(v.sym_lambda), h_tcdr, h_pexpr));
            h_target.set(car(h_target.get()));
        }
        if (!is_symbol(h_target.get())) v.error(v.sym_syntax_error, "define", "Bad variable in ~S", v.list1(h_form));
        out_name = h_target.get();
        out_expr = h_expr.get();
        if (out_printable) *out_printable = h_pexpr.get();
        return;
    }
    v.error(v.sym_syntax_error, "define", "Bad variable in ~S", v.list1(h_form));
}

// Guile 1.8 semantics: MemoizingMacro (defmacro / define-macro / procedure->memoizing-macro)
// overwrites the macro call pair in-place so the macro is expanded ONCE, never again!
bool memoize_macro_in_place(SCM orig_pair, SCM expanded) {
    if (!is_pair(orig_pair) || expanded == orig_pair) return false;
    auto contains_cell = [](auto& self, SCM val, SCM target, int depth, int& steps) noexcept -> bool {
        if (val == target) return true;
        if (!is_pair(val) && !is_vector(val)) return false;
        if (depth > 128 || ++steps > 65536) return true;
        if (is_vector(val)) {
            auto* vo = as_obj<VectorObj>(val);
            for (SCM el : vo->elts) {
                if (self(self, el, target, depth + 1, steps)) return true;
            }
            return false;
        }
        SCM cur = val;
        while (is_pair(cur)) {
            if (cur == target || ++steps > 65536) return true;
            if (self(self, car(cur), target, depth + 1, steps)) return true;
            cur = cdr(cur);
        }
        return cur == target;
    };
    int steps = 0;
    if (!contains_cell(contains_cell, expanded, orig_pair, 0, steps)) {
        auto& v = vm();
        if (is_pair(expanded)) {
            HandleScope hs(v.heap());
            Handle h_orig = hs.create(orig_pair);
            Handle h_car = hs.create(car(expanded));
            Handle h_cdr = hs.create(cdr(expanded));
            set_car(h_orig, h_car);
            set_cdr(h_orig, h_cdr);
        } else {
            // Use hygienic builtin begin macro so shadowing local `begin` never breaks memoized
            // atomic expansions; procedure-source unmemoizes builtin macros back to clean symbols!
            HandleScope hs(v.heap());
            Handle h_orig = hs.create(orig_pair);
            Handle h_exp = hs.create(expanded);
            Handle h_tail = hs.create(v.list1(h_exp));
            set_car(h_orig, RootedScm::from_rooted(v.builtin_begin_macro));
            set_cdr(h_orig, h_tail);
        }
        v.invalidate_macro_memo();
        return true;
    }
    return false;
}

struct CopyTreeBudget {
    size_t nodes_copied = 0;
    static constexpr size_t MAX_NODES = 1u << 20; // 1M copied nodes safety bound for exponential DAGs
    std::unordered_map<const Obj*, size_t> quote_memo;
    ScmRootVec quote_vals;
    explicit CopyTreeBudget(Heap& h) noexcept : quote_vals(h) {}
};

static SCM copy_tree_preserving_source_props_rec(VM& v, SCM x, ScmRootVec& ancestors, CopyTreeBudget& budget, int depth, bool in_quote) {
    v.check_c_stack();
    if (depth > 2048 || budget.nodes_copied > CopyTreeBudget::MAX_NODES) {
        HandleScope hs(v.heap());
        Handle h_x = hs.create(x);
        v.error(v.sym_syntax_error, "eval", "Circular or too deeply nested expression", v.list1(h_x), SCM_BOOL_F);
    }
    if (!x.is_heap()) return x;
    if (in_quote && (is_pair(x) || is_vector(x))) {
        auto mit = budget.quote_memo.find(x.to_obj());
        if (mit != budget.quote_memo.end()) return budget.quote_vals[mit->second];
    }
    if (is_vector(x)) {
        for (size_t i = 0; i < ancestors.size(); ++i) {
            if (ancestors[i] == x) {
                HandleScope hs(v.heap());
                Handle h_x = hs.create(x);
                v.error(v.sym_syntax_error, "eval", "Circular structure in expression", v.list1(h_x), SCM_BOOL_F);
            }
        }
        HandleScope hs(v.heap());
        Handle h_x = hs.create(x);
        ancestors.push_back(h_x.get());
        struct PopGuard { ScmRootVec& v; ~PopGuard() { v.pop_back(); } } pg{ancestors};
        size_t n = as_obj<VectorObj>(h_x.get())->elts.size();
        budget.nodes_copied += n + 1;
        ScmRootVec copied(v.heap(), n);
        for (size_t i = 0; i < n; ++i) {
            SCM el = as_obj<VectorObj>(h_x.get())->elts[i];
            copied.push_back(copy_tree_preserving_source_props_rec(v, el, ancestors, budget, depth + 1, in_quote));
        }
        SCM res = v.heap().alloc_vector(copied);
        if (in_quote) {
            size_t idx = budget.quote_vals.size();
            budget.quote_vals.push_back(res);
            budget.quote_memo[h_x.get().to_obj()] = idx;
        }
        return res;
    }
    if (!is_pair(x)) return x;
    // Check spine for cycles with Floyd's tortoise-and-hare before copying
    {
        SCM slow = x, fast = cdr(x);
        size_t step = 0;
        while (is_pair(fast)) {
            if (fast == slow) {
                HandleScope hs(v.heap());
                Handle h_x = hs.create(x);
                v.error(v.sym_syntax_error, "eval", "Circular structure in expression", v.list1(h_x), SCM_BOOL_F);
            }
            fast = cdr(fast);
            if ((++step & 1) == 0) slow = cdr(slow);
        }
    }
    for (size_t i = 0; i < ancestors.size(); ++i) {
        if (ancestors[i] == x) {
            HandleScope hs(v.heap());
            Handle h_x = hs.create(x);
            v.error(v.sym_syntax_error, "eval", "Circular structure in expression", v.list1(h_x), SCM_BOOL_F);
        }
    }
    HandleScope hs(v.heap());
    Handle h_x = hs.create(x);
    ancestors.push_back(h_x.get());
    struct PopGuard { ScmRootVec& v; ~PopGuard() { v.pop_back(); } } pg{ancestors};
    bool has_pos = !v.src_pos_map.empty();
    bool has_tbl = is_hashtable(v.src_props_table) && as_obj<HashTableObj>(v.src_props_table)->count > 0;
    Handle h_head = hs.create(SCM_EOL);
    Handle h_tail = hs.create(SCM_EOL);
    Handle h_cur = hs.create(h_x.get());
    Handle h_a = hs.create(SCM_BOOL_F);
    Handle h_nc = hs.create(SCM_EOL);
    bool is_quote_form = (!in_quote && car(h_x.get()) == v.sym_quote && is_pair(cdr(h_x.get())) && cdr(cdr(h_x.get())).is_null());
    while (is_pair(h_cur.get())) {
        if (in_quote && h_cur.get() != h_x.get()) {
            auto mit = budget.quote_memo.find(h_cur.get().to_obj());
            if (mit != budget.quote_memo.end()) {
                Handle h_m = hs.create(budget.quote_vals[mit->second]);
                set_cdr(h_tail, h_m);
                h_cur.set(SCM_EOL);
                break;
            }
        }
        if (++budget.nodes_copied > CopyTreeBudget::MAX_NODES) {
            v.error(v.sym_syntax_error, "eval", "Circular or too deeply nested expression", v.list1(h_x), SCM_BOOL_F);
        }
        bool child_in_quote = in_quote || (is_quote_form && h_cur.get() != h_x.get());
        h_a.set(copy_tree_preserving_source_props_rec(v, car(h_cur.get()), ancestors, budget, depth + 1, child_in_quote));
        h_nc.set(v.cons(h_a, SCM_EOL_R));
        if (has_pos) {
            auto it = v.src_pos_map.find(h_cur.get().to_obj());
            if (it != v.src_pos_map.end()) {
                auto entry = it->second; // copy before insert (insert may rehash & invalidate `it`!)
                Obj* po = h_nc.get().to_obj();
                v.src_pos_map[po] = entry;
                if (Heap::is_young_obj(po) || Heap::is_young_scm(entry.filename)) {
                    v.src_pos_has_young = true;
                }
            }
        }
        if (has_tbl) {
            SCM h = hash_get_handle(v.src_props_table, h_cur.get(), HashMode::Eq);
            if (is_pair(h)) hash_set(v.src_props_table, h_nc.get(), cdr(h), HashMode::Eq);
        }
        if (h_head.get().is_null()) { h_head.set(h_nc.get()); h_tail.set(h_nc.get()); }
        else { set_cdr(h_tail, h_nc); h_tail.set(h_nc.get()); }
        h_cur.set(cdr(h_cur.get()));
    }
    if (!h_cur.get().is_null()) {
        h_a.set(copy_tree_preserving_source_props_rec(v, h_cur.get(), ancestors, budget, depth + 1, in_quote));
        set_cdr(h_tail, h_a);
    }
    if (in_quote) {
        size_t idx = budget.quote_vals.size();
        budget.quote_vals.push_back(h_head.get());
        budget.quote_memo[h_x.get().to_obj()] = idx;
    }
    return h_head.get();
}

SCM copy_tree_preserving_source_props(VM& v, SCM x) {
    ScmRootVec ancestors(v.heap());
    CopyTreeBudget budget(v.heap());
    return copy_tree_preserving_source_props_rec(v, x, ancestors, budget, 0, false);
}

// Check for internal definitions at the start of a body; if present, wrap in (letrec (...) rest...).
// Expands each leading macro AT MOST ONCE (never re-expands on scan vs transform),
// memoizes chained MemoizingMacro expansions into the root pair in place, keeps non-memoizing
// macros unmemoized for future calls via `out_memo_expr`, and roots all temporary vectors across GC.
bool transform_internal_defines(SCM& body, SCM env, SCM& out_expr,
                                SCM* out_printable, SCM* out_memo_expr) {
    if (!is_pair(body)) return false;
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_body = hs.create(body);
    Handle h_env = hs.create(env);
    ScmRootVec defined_names(v.heap());
    auto is_defined_locally = [&](SCM sym) -> bool {
        for (size_t i = 0; i < defined_names.size(); ++i) if (defined_names[i] == sym) return true;
        return false;
    };
    auto is_unshadowed_syntax = [&](SCM head, BuiltinSyntax expected) -> bool {
        if (is_symbol(head) && is_defined_locally(head)) return false;
        return is_syntax_sym(head, expected, h_env.get());
    };
    auto maybe_expand_macro = [&](SCM form_in, bool& out_used_nonmemo) -> SCM {
        out_used_nonmemo = false;
        HandleScope mhs(v.heap());
        Handle h_f = mhs.create(form_in);
        Handle h_memo_root = mhs.create(is_pair(form_in) ? form_in : SCM_BOOL_F);
        Handle h_prev = mhs.create(SCM_BOOL_F);
        bool all_memoizing = true;
        int limit = 256;
        while (limit-- > 0 && is_pair(h_f.get()) && (is_symbol(car(h_f.get())) || is_macro(car(h_f.get())))) {
            if (is_symbol(car(h_f.get())) && is_defined_locally(car(h_f.get()))) break;
            SCM op = is_symbol(car(h_f.get())) ? lookup_env_opt(car(h_f.get()), h_env.get()) : car(h_f.get());
            if (is_macro(op) && as_obj<MacroObj>(op)->kind != MacroKind::BuiltinMacro &&
                as_obj<MacroObj>(op)->kind != MacroKind::Syntax) {
                bool is_memo = (as_obj<MacroObj>(op)->kind == MacroKind::MemoizingMacro);
                h_prev.set(h_f.get());
                SCM expanded = v.call2(as_obj<MacroObj>(op)->transformer, h_f.get(), h_env.get());
                if (is_memo) {
                    if (all_memoizing && is_pair(h_memo_root.get())) {
                        bool did_memo = memoize_macro_in_place(h_memo_root.get(), expanded);
                        if (did_memo && is_pair(expanded)) {
                            h_f.set(h_memo_root.get());
                            continue;
                        }
                    } else {
                        memoize_macro_in_place(h_prev.get(), expanded);
                    }
                } else {
                    all_memoizing = false;
                    out_used_nonmemo = true;
                }
                h_f.set(expanded);
            } else {
                break;
            }
        }
        return h_f.get();
    };

    ScmRootVec queue(v.heap());
    {
        SCM cur = h_body.get();
        SCM slow = cur;
        size_t step = 0;
        while (is_pair(cur)) {
            queue.push_back(car(cur));
            cur = cdr(cur);
            if (++step > 0 && cur == slow) {
                v.error(v.sym_syntax_error, "eval", "Bad expression ~S", v.list1(h_body));
            }
            if ((step & 1) == 0 && is_pair(slow)) slow = cdr(slow);
        }
        if (!cur.is_null()) {
            v.error(v.sym_syntax_error, "eval", "Bad expression ~S", v.list1(h_body));
        }
    }

    bool queue_modified = false;
    bool first_body_used_nonmemo = false;
    Handle h_first_body_raw = hs.create(SCM_UNDEFINED);
    Handle h_bindings_exec_rev = hs.create(SCM_EOL);
    Handle h_bindings_print_rev = hs.create(SCM_EOL);
    Handle h_raw = hs.create(SCM_EOL);
    Handle h_form = hs.create(SCM_EOL);
    Handle h_rebuilt = hs.create(SCM_EOL);
    Handle h_tmp_bind = hs.create(SCM_BOOL_F);
    bool any_def_used_nonmemo = false;
    size_t idx = 0;
    size_t expand_steps = 0;
    constexpr size_t MAX_INTERNAL_DEF_EXPANSIONS = 4096;
    while (idx < queue.size()) {
        v.check_pending_signals();
        if (++expand_steps > MAX_INTERNAL_DEF_EXPANSIONS) {
            v.error(v.sym_syntax_error, "begin", "Internal define expansion limit exceeded", SCM_EOL);
        }
        h_raw.set(queue[idx]);
        bool used_nm = false;
        h_form.set(maybe_expand_macro(h_raw.get(), used_nm));
        if (h_form.get() != h_raw.get()) queue_modified = true;
        if (is_pair(h_form.get()) && is_unshadowed_syntax(car(h_form.get()), BuiltinSyntax::Define)) {
            if (used_nm) any_def_used_nonmemo = true;
            SCM def_roots[3] = {SCM_BOOL_F, SCM_BOOL_F, SCM_BOOL_F};
            ScmRootSpan def_span(v.heap(), def_roots, 3);
            SCM& nm = def_roots[0];
            SCM& ex_exec = def_roots[1];
            SCM& ex_print = def_roots[2];
            desugar_define(h_form.get(), nm, ex_exec, out_printable ? &ex_print : nullptr);
            defined_names.push_back(nm);
            h_tmp_bind.set(v.list2(def_span.rooted(0), def_span.rooted(1)));
            h_bindings_exec_rev.set(v.cons(h_tmp_bind, h_bindings_exec_rev));
            if (out_printable) {
                h_tmp_bind.set(v.list2(def_span.rooted(0), def_span.rooted(2)));
                h_bindings_print_rev.set(v.cons(h_tmp_bind, h_bindings_print_rev));
            }
            ++idx;
        } else if (is_pair(h_form.get()) && is_unshadowed_syntax(car(h_form.get()), BuiltinSyntax::Begin)) {
            SCM sub = cdr(h_form.get());
            if (sub.is_null()) {
                if (used_nm) any_def_used_nonmemo = true;
                queue_modified = true; ++idx; continue;
            }
            ScmRootVec spliced(v.heap());
            SCM sub_slow = sub;
            size_t sub_step = 0;
            while (is_pair(sub)) {
                spliced.push_back(car(sub));
                sub = cdr(sub);
                if (++sub_step > 0 && sub == sub_slow) {
                    v.error(v.sym_syntax_error, "begin", "Bad expression ~S", v.list1(h_form));
                }
                if ((sub_step & 1) == 0 && is_pair(sub_slow)) sub_slow = cdr(sub_slow);
            }
            if (!sub.is_null()) {
                v.error(v.sym_syntax_error, "begin", "Bad expression ~S", v.list1(h_form));
            }
            if (!spliced.empty()) {
                SCM first_raw = spliced[0];
                bool sub_nm = false;
                HandleScope shs(v.heap());
                Handle h_first_sub = shs.create(maybe_expand_macro(first_raw, sub_nm));
                if (h_first_sub.get() != first_raw) queue_modified = true;
                if (is_pair(h_first_sub.get()) &&
                    (is_unshadowed_syntax(car(h_first_sub.get()), BuiltinSyntax::Define) ||
                     is_unshadowed_syntax(car(h_first_sub.get()), BuiltinSyntax::Begin))) {
                    if (used_nm || sub_nm) any_def_used_nonmemo = true;
                    spliced[0] = h_first_sub.get();
                    queue.erase(queue.begin() + static_cast<ptrdiff_t>(idx));
                    queue.insert(queue.begin() + static_cast<ptrdiff_t>(idx), spliced.begin(), spliced.end());
                    queue_modified = true;
                    continue;
                }
                spliced[0] = h_first_sub.get();
                h_rebuilt.set(SCM_EOL);
                for (size_t i = spliced.size(); i > 0; --i) h_rebuilt.set(v.cons(spliced.rooted(i - 1), h_rebuilt));
                h_tmp_bind.set(car(h_form.get()));
                queue[idx] = v.cons(h_tmp_bind, h_rebuilt);
                if (used_nm || sub_nm) {
                    first_body_used_nonmemo = true;
                    h_first_body_raw.set(h_raw.get());
                }
            }
            break;
        } else {
            if (used_nm) {
                first_body_used_nonmemo = true;
                h_first_body_raw.set(h_raw.get());
            }
            queue[idx] = h_form.get();
            break;
        }
    }
    if (h_bindings_exec_rev.get().is_null()) {
        // Rebuild the full remaining queue (preserving spliced nested begin forms and
        // avoiding double-expanding any leading non-define macro during this call).
        if (queue_modified) {
            if (idx < queue.size()) {
                Handle h_rebuilt_body = hs.create(SCM_EOL);
                for (size_t i = queue.size(); i > idx; --i) {
                    h_rebuilt_body.set(v.cons(queue.rooted(i - 1), h_rebuilt_body));
                }
                body = h_rebuilt_body.get();
            } else {
                // All leading forms expanded to empty (begin)s — do not re-expand them!
                Handle h_empty_begin = hs.create(v.list1(RootedScm::from_rooted(v.builtin_begin_macro)));
                body = v.list1(h_empty_begin);
            }
        } else {
            body = h_body.get();
        }
        return false;
    }
    Handle h_rem_body = hs.create(SCM_EOL);
    for (size_t i = queue.size(); i > idx; --i) {
        h_rem_body.set(v.cons(queue.rooted(i - 1), h_rem_body));
    }
    if (h_rem_body.get().is_null()) {
        v.error(v.sym_syntax_error, "define", "Missing body expression in ~S", v.list1(h_body));
    }
    Handle h_rem_body_memo = hs.create(h_rem_body.get());
    if (first_body_used_nonmemo && !h_first_body_raw.get().is_undefined()) {
        Handle h_rem_cdr = hs.create(cdr(h_rem_body.get()));
        h_rem_body_memo.set(v.cons(h_first_body_raw, h_rem_cdr));
    }
    Handle h_rev_exec = hs.create(scm_reverse(h_bindings_exec_rev.get()));
    Handle h_out_tail = hs.create(v.cons(h_rev_exec, h_rem_body));
    Handle h_out_expr = hs.create(v.cons(RootedScm::from_rooted(v.builtin_letrec_macro), h_out_tail));
    Handle h_out_memo = hs.create(SCM_UNDEFINED);
    if (out_memo_expr) {
        if (any_def_used_nonmemo) {
            h_out_memo.set(SCM_UNDEFINED);
        } else if (h_rem_body_memo.get() == h_rem_body.get()) {
            h_out_memo.set(h_out_expr.get());
        } else {
            Handle h_memo_tail = hs.create(v.cons(h_rev_exec, h_rem_body_memo));
            h_out_memo.set(v.cons(RootedScm::from_rooted(v.builtin_letrec_macro), h_memo_tail));
        }
    }
    if (out_printable) {
        Handle h_rev_print = hs.create(scm_reverse(h_bindings_print_rev.get()));
        Handle h_print_tail = hs.create(v.cons(h_rev_print, h_rem_body_memo));
        *out_printable = v.cons(RootedScm::from_rooted(v.sym_letrec), h_print_tail);
    }
    body = h_body.get();
    out_expr = h_out_expr.get();
    if (out_memo_expr) *out_memo_expr = h_out_memo.get();
    return true;
}

} // namespace guile::eval_detail
