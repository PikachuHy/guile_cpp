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

namespace guile::bc_detail {

void EscapeAnalyzer::push_formals_to(SCM formals, std::vector<SCM>& scope) {
        SCM f = formals;
        SCM slow = f;
        bool step = false;
        while (is_pair(f)) {
            if (is_symbol(car(f))) scope.push_back(car(f));
            f = cdr(f);
            if (step) slow = cdr(slow);
            step = !step;
            if (f == slow) return;
        }
        if (is_symbol(f)) scope.push_back(f);
    }

bool EscapeAnalyzer::expr_mentions(SCM sym, SCM e, int depth) noexcept {
    if (depth > 256) return true;
    if (e == sym) return true;
    if (!is_pair(e)) return false;
    SCM slow = e;
    bool step = false;
    while (is_pair(e)) {
        if (expr_mentions(sym, car(e), depth + 1)) return true;
        e = cdr(e);
        if (step) slow = cdr(slow);
        step = !step;
        if (e == slow) return true;
    }
    return e == sym;
}

// Single authoritative named-let loop-inlining eligibility check shared by EscapeAnalyzer::prescan
// and FnCompiler::can_inline_named_let. Guarantees zero drift between escape boxing and codegen.
bool EscapeAnalyzer::can_inline_named_let(SCM loop_sym, const std::vector<SCM>& param_names, SCM body,
                                          bool in_tail, const std::vector<SCM>& outer_scope) const {
    const size_t arity = param_names.size();
    auto is_user_macro_head = [&](SCM h, const std::vector<SCM>& sc) -> bool {
        if (is_macro(h)) return as_obj<MacroObj>(h)->kind != MacroKind::BuiltinMacro;
        if (!is_symbol(h) || vec_has(sc, h)) return false;
        if (is_outer_macro_ && is_outer_macro_(h)) return true;
        if (is_outer_bound_ && is_outer_bound_(h)) return false;
        bool saw_binder = false;
        SCM fv = vm().sym2var_pure(h, eval_closure_, &saw_binder);
        if (saw_binder) return true;
        return is_variable(fv) && is_macro(as_obj<VariableObj>(fv)->value) &&
               as_obj<MacroObj>(as_obj<VariableObj>(fv)->value)->kind != MacroKind::BuiltinMacro;
    };

    std::function<bool(SCM, bool, int, std::vector<SCM>&)> check_seq;
    std::function<bool(SCM, bool, int, std::vector<SCM>&)> check_expr;

    check_seq = [&](SCM seq, bool seq_tail, int rec, std::vector<SCM>& sc) -> bool {
        if (rec > 128) return false;
        std::vector<SCM> def_names;
        collect_internal_define_names(seq, sc, def_names);
        if (!def_names.empty()) {
            // Conservative: internal defines inside an inlined named-let body may shadow loop_sym
            // or special forms; fall back to letrec/closure if loop_sym is mentioned anywhere.
            return !expr_mentions(loop_sym, seq);
        }
        if (is_pair(seq) && is_pair(car(seq))) {
            SCM fh = car(car(seq));
            if (is_user_macro_head(fh, sc)) return false;
            // Match FnCompiler::compile_body's OP_EXEC_DYNAMIC_BODY triggers for leading (begin) / (begin (begin ...))
            if (resolve_bsyn_with_scope(fh, sc) == BSyn::Begin) {
                SCM b = cdr(car(seq));
                if (b.is_null() || !is_pair(b) ||
                    (is_pair(car(b)) &&
                     (is_user_macro_head(car(car(b)), sc) ||
                      resolve_bsyn_with_scope(car(car(b)), sc) == BSyn::Define ||
                      resolve_bsyn_with_scope(car(car(b)), sc) == BSyn::Begin))) {
                    return false;
                }
            }
        }
        SCM cur = seq;
        SCM slow = cur;
        bool step = false;
        while (is_pair(cur)) {
            bool is_last = cdr(cur).is_null();
            if (!check_expr(car(cur), seq_tail && is_last, rec + 1, sc)) return false;
            cur = cdr(cur);
            if (step) slow = cdr(slow);
            step = !step;
            if (cur == slow) return false;
        }
        return cur.is_null();
    };

    check_expr = [&](SCM expr, bool expr_tail, int rec, std::vector<SCM>& sc) -> bool {
        if (rec > 128) return false;
        if (expr == loop_sym) return vec_has(sc, loop_sym); // unshadowed value-position ref escapes
        if (!is_pair(expr)) return true;
        SCM head = car(expr);
        SCM args = cdr(expr);
        if (head == loop_sym && !vec_has(sc, loop_sym)) {
            if (!expr_tail) return false;
            size_t cnt = 0;
            SCM a = args;
            SCM slow = a;
            bool step = false;
            while (is_pair(a)) {
                if (!check_expr(car(a), false, rec + 1, sc)) return false;
                ++cnt;
                a = cdr(a);
                if (step) slow = cdr(slow);
                step = !step;
                if (a == slow) return false;
            }
            return a.is_null() && cnt == arity;
        }
        BSyn bs = resolve_bsyn_with_scope(head, sc);
        if (bs != BSyn::None) {
            switch (bs) {
            case BSyn::Quote:
                return true;
            case BSyn::If: {
                if (!is_pair(args) || !is_pair(cdr(args))) return false;
                if (!check_expr(car(args), false, rec + 1, sc)) return false;
                if (!check_expr(car(cdr(args)), expr_tail, rec + 1, sc)) return false;
                SCM r2 = cdr(cdr(args));
                if (is_pair(r2)) {
                    if (!cdr(r2).is_null()) return false;
                    return check_expr(car(r2), expr_tail, rec + 1, sc);
                }
                return r2.is_null();
            }
            case BSyn::Begin:
                return check_seq(args, expr_tail, rec + 1, sc);
            case BSyn::And:
            case BSyn::Or: {
                SCM cur = args;
                SCM slow = cur;
                bool step = false;
                while (is_pair(cur)) {
                    bool is_last = cdr(cur).is_null();
                    if (!check_expr(car(cur), expr_tail && is_last, rec + 1, sc)) return false;
                    cur = cdr(cur);
                    if (step) slow = cdr(slow);
                    step = !step;
                    if (cur == slow) return false;
                }
                return cur.is_null();
            }
            case BSyn::SetX: {
                if (!is_pair(args) || !is_pair(cdr(args)) || !cdr(cdr(args)).is_null()) return false;
                SCM target = car(args);
                if (target == loop_sym && !vec_has(sc, loop_sym)) return false;
                if (is_pair(target)) {
                    if (is_user_macro_head(car(target), sc)) return false;
                    if (!check_expr(target, false, rec + 1, sc)) return false;
                }
                return check_expr(car(cdr(args)), false, rec + 1, sc);
            }
            case BSyn::Let:
            case BSyn::LetStar:
            case BSyn::Letrec: {
                if (!is_pair(args) || !is_pair(cdr(args))) return false;
                SCM b = car(args);
                SCM lbody = cdr(args);
                SCM inner_loop = SCM_BOOL_F;
                bool named_shadowed = false;
                if (bs == BSyn::Let && is_symbol(b)) {
                    inner_loop = b;
                    if (b == loop_sym) named_shadowed = true;
                    if (!is_pair(lbody) || !is_pair(cdr(lbody))) return false;
                    b = car(lbody);
                    lbody = cdr(lbody);
                }
                ScopedVecLen<SCM> sc_guard(sc);
                if (bs == BSyn::Letrec) {
                    SCM p = b, p_slow = p;
                    bool p_step = false;
                    while (is_pair(p)) {
                        if (is_pair(car(p)) && is_symbol(car(car(p)))) sc.push_back(car(car(p)));
                        p = cdr(p);
                        if (p_step) p_slow = cdr(p_slow);
                        p_step = !p_step;
                        if (p == p_slow) return false;
                    }
                    if (!p.is_null()) return false;
                }
                bool shadowed = named_shadowed;
                std::vector<SCM> let_vars;
                SCM p = b, p_slow = p;
                bool p_step = false;
                while (is_pair(p)) {
                    SCM entry = car(p);
                    if (!is_pair(entry) || !is_pair(cdr(entry)) || !cdr(cdr(entry)).is_null()) return false;
                    if (bs == BSyn::LetStar && shadowed && !named_shadowed) {
                        // already shadowed for subsequent inits
                    } else if (!check_expr(car(cdr(entry)), false, rec + 1, sc)) {
                        return false;
                    }
                    if (is_symbol(car(entry))) {
                        if (car(entry) == loop_sym) shadowed = true;
                        if (bs == BSyn::LetStar) sc.push_back(car(entry));
                        else if (bs == BSyn::Let) let_vars.push_back(car(entry));
                    }
                    p = cdr(p);
                    if (p_step) p_slow = cdr(p_slow);
                    p_step = !p_step;
                    if (p == p_slow) return false;
                }
                if (!p.is_null()) return false;
                if (shadowed) return true;
                if (is_symbol(inner_loop)) {
                    // If an inner named let is NOT inlinable, it compiles as a child closure and
                    // cannot tail-jump directly to the outer inlined loop!
                    if (expr_mentions(loop_sym, lbody) &&
                        !can_inline_named_let(inner_loop, let_vars, lbody, expr_tail, sc)) {
                        return false;
                    }
                    sc.push_back(inner_loop);
                }
                for (SCM lv : let_vars) sc.push_back(lv);
                return check_seq(lbody, expr_tail, rec + 1, sc);
            }
            case BSyn::Cond: {
                auto is_kw_unbound = [&](SCM kw) -> bool {
                    if (kw == loop_sym || vec_has(sc, kw) || (is_outer_bound_ && is_outer_bound_(kw))) {
                        return false;
                    }
                    bool saw_binder = false;
                    SCM v = vm().sym2var_pure(kw, eval_closure_, &saw_binder);
                    return !saw_binder && !is_variable(v);
                };
                bool else_unbound = is_kw_unbound(vm().sym_else);
                bool arrow_unbound = is_kw_unbound(vm().sym_arrow);
                SCM c = args, c_slow = c;
                bool c_step = false;
                while (is_pair(c)) {
                    SCM cl = car(c);
                    if (!is_pair(cl)) return false;
                    if (else_unbound && car(cl) == vm().sym_else) {
                        if (!check_seq(cdr(cl), expr_tail, rec + 1, sc)) return false;
                    } else {
                        SCM cb = cdr(cl);
                        // 1-element (test) cond clause is NEVER tail position (if #f, falls through to next clause or unspecified!)
                        if (!check_expr(car(cl), false, rec + 1, sc)) return false;
                        if (arrow_unbound && is_pair(cb)) {
                            if (car(cb) == vm().sym_arrow) return false; // conservative for (test => receiver)
                            if (is_pair(cdr(cb)) && car(cdr(cb)) == vm().sym_arrow) return false; // SRFI-61
                        }
                        if (!check_seq(cb, expr_tail, rec + 1, sc)) return false;
                    }
                    c = cdr(c);
                    if (c_step) c_slow = cdr(c_slow);
                    c_step = !c_step;
                    if (c == c_slow) return false;
                }
                return c.is_null();
            }
            case BSyn::Case: {
                if (!is_pair(args)) return false;
                if (!check_expr(car(args), false, rec + 1, sc)) return false;
                SCM c = cdr(args), c_slow = c;
                bool c_step = false;
                while (is_pair(c)) {
                    SCM cl = car(c);
                    if (!is_pair(cl) || !is_pair(cdr(cl))) return false;
                    if (!check_seq(cdr(cl), expr_tail, rec + 1, sc)) return false;
                    c = cdr(c);
                    if (c_step) c_slow = cdr(c_slow);
                    c_step = !c_step;
                    if (c == c_slow) return false;
                }
                return c.is_null();
            }
            case BSyn::Quasiquote: {
                if (!is_pair(args) || !cdr(args).is_null()) return false;
                std::function<bool(SCM, int, int)> check_qq = [&](SCM qx, int qd, int qrec) -> bool {
                    if (qrec > 128) return false;
                    if (is_vector(qx)) {
                        const auto& elts = as_obj<VectorObj>(qx)->elts;
                        for (size_t i = 0; i < elts.size(); ++i) {
                            if (!check_qq(elts[i], qd, qrec + 1)) return false;
                        }
                        return true;
                    }
                    if (!is_pair(qx)) return true;
                    SCM qa = car(qx), qrest = cdr(qx);
                    if ((qa == vm().sym_unquote || qa == vm().sym_unquote_splicing) &&
                        is_pair(qrest) && cdr(qrest).is_null()) {
                        if (qd == 1) return check_expr(car(qrest), false, rec + 1, sc);
                        return check_qq(qrest, qd - 1, qrec + 1);
                    }
                    if (qa == vm().sym_quasiquote && is_pair(qrest) && cdr(qrest).is_null()) {
                        return check_qq(car(qrest), qd + 1, qrec + 1);
                    }
                    SCM cur = qx, slow = qx;
                    bool step = false;
                    while (is_pair(cur)) {
                        if (!check_qq(car(cur), qd, qrec + 1)) return false;
                        cur = cdr(cur);
                        if (step) slow = cdr(slow);
                        step = !step;
                        if (cur == slow) return false;
                    }
                    return check_qq(cur, qd, qrec + 1);
                };
                return check_qq(car(args), 1, rec + 1);
            }
            case BSyn::Do:
                // Conservative: do may contain lambdas/the-environment/delay that inspect outer env
                return false;
            case BSyn::Lambda:
                // An escaping inner lambda can inspect `(procedure-environment f)` and expect
                // `loop_sym` to be bound to a real procedure! Don't inline named-let.
                return false;
            case BSyn::TheEnvironment:
            case BSyn::Delay:
                return false;
            default:
                break;
            }
        } else {
            if (is_user_macro_head(head, sc)) return false;
        }
        // General call (not tail for head or arguments!)
        SCM cur = expr, slow = cur;
        bool step = false;
        while (is_pair(cur)) {
            if (!check_expr(car(cur), false, rec + 1, sc)) return false;
            cur = cdr(cur);
            if (step) slow = cdr(slow);
            step = !step;
            if (cur == slow) return false;
        }
        return cur.is_null();
    };

    std::vector<SCM> sc;
    sc.reserve(outer_scope.size() + param_names.size());
    for (SCM s : outer_scope) {
        if (s != loop_sym) sc.push_back(s);
    }
    for (SCM p : param_names) sc.push_back(p);
    if (vec_has(param_names, loop_sym)) return true;
    return check_seq(body, in_tail, 0, sc);
}

BSyn EscapeAnalyzer::resolve_bsyn_with_scope(SCM head, const std::vector<SCM>& extra_scope) const {
        if (is_macro(head)) return get_bsyn(head);
        if (!is_symbol(head)) return BSyn::None;
        if (vec_has(extra_scope, head) || (is_outer_bound_ && is_outer_bound_(head))) return BSyn::None;
        SCM var = vm().sym2var_pure(head, eval_closure_);
        if (!is_variable(var)) return BSyn::None;
        return get_bsyn(as_obj<VariableObj>(var)->value);
    }

void EscapeAnalyzer::collect_internal_define_names(SCM body, const std::vector<SCM>& outer_scope,
                                       std::vector<SCM>& out_names) const {
        std::function<void(SCM, int)> walk = [&](SCM seq, int depth) {
            if (depth > 256) return;
            SCM cur = seq;
            SCM slow = cur;
            bool step = false;
            while (is_pair(cur)) {
                SCM form = car(cur);
                if (!is_pair(form)) break;
                if (is_symbol(car(form)) && vec_has(out_names, car(form))) break;
                BSyn bs = resolve_bsyn_with_scope(car(form), outer_scope);
                if (bs == BSyn::Define) {
                    SCM rest = cdr(form);
                    if (is_pair(rest)) {
                        SCM t = car(rest);
                        SCM t_slow = t;
                        bool t_step = false;
                        while (is_pair(t)) {
                            t = car(t);
                            if (t_step) t_slow = car(t_slow);
                            t_step = !t_step;
                            if (t == t_slow) { t = SCM_BOOL_F; break; }
                        }
                        if (is_symbol(t)) out_names.push_back(t);
                    }
                    cur = cdr(cur);
                } else if (bs == BSyn::Begin) {
                    walk(cdr(form), depth + 1);
                    cur = cdr(cur);
                } else {
                    break;
                }
                if (step) slow = cdr(slow);
                step = !step;
                if (cur == slow) break;
            }
        };
        walk(body, 0);
    }

bool EscapeAnalyzer::is_param_call_only(SCM fn_sym, SCM formals, SCM param_sym, size_t param_idx, SCM body) const {
        auto& v = vm();
        auto check_qq = [&](auto& self_expr, auto& self_qq, SCM e, int depth, int rec,
                            const std::vector<SCM>& shadowed, bool forbid_param_ref) -> bool {
            if (rec > 256) return false;
            if (is_vector(e)) {
                auto* vo = as_obj<VectorObj>(e);
                for (SCM el : vo->elts) {
                    if (!self_qq(self_expr, self_qq, el, depth, rec + 1, shadowed, forbid_param_ref)) return false;
                }
                return true;
            }
            if (!is_pair(e)) return true;
            SCM cur = e;
            SCM slow = cur;
            bool step = false;
            while (is_pair(cur)) {
                SCM hd = car(cur);
                SCM tl = cdr(cur);
                // Match emit_qq & GNU Guile 1.8.8: quasiquote/unquote/unquote-splicing are
                // recognized structurally regardless of lexical shadowing.
                if (is_pair(tl) && cdr(tl).is_null()) {
                    if (hd == v.sym_unquote || hd == v.sym_unquote_splicing) {
                        if (depth == 1) return self_expr(self_expr, car(tl), rec + 1, shadowed, false, forbid_param_ref);
                        return self_qq(self_expr, self_qq, car(tl), depth - 1, rec + 1, shadowed, forbid_param_ref);
                    }
                    if (hd == v.sym_quasiquote) {
                        return self_qq(self_expr, self_qq, car(tl), depth + 1, rec + 1, shadowed, forbid_param_ref);
                    }
                }
                if (!self_qq(self_expr, self_qq, hd, depth, rec + 1, shadowed, forbid_param_ref)) return false;
                cur = tl;
                if (step) slow = cdr(slow);
                step = !step;
                if (cur == slow) return false;
            }
            return is_vector(cur) ? self_qq(self_expr, self_qq, cur, depth, rec + 1, shadowed, forbid_param_ref) : true;
        };
        bool saw_call = false;
        auto check_expr = [&](auto& self, SCM e, int rec, const std::vector<SCM>& shadowed,
                              bool allow_call_only_lambda, bool forbid_param_ref) -> bool {
            if (rec > 256) return false;
            if (e == param_sym) return vec_has(shadowed, param_sym);
            if (!is_pair(e)) return true;
            SCM op = car(e);
            SCM args = cdr(e);
            if (is_macro(op) || (is_symbol(op) && op != fn_sym && !vec_has(shadowed, op))) {
                BSyn bs = resolve_bsyn_with_scope(op, shadowed);
                if (bs == BSyn::Quote) return true;
                if (bs == BSyn::Quasiquote) {
                    if (!is_pair(args) || !cdr(args).is_null()) return false;
                    return check_qq(self, check_qq, car(args), 1, rec + 1, shadowed, forbid_param_ref);
                }
                if (bs == BSyn::If || bs == BSyn::Begin || bs == BSyn::And || bs == BSyn::Or) {
                    SCM c = args, slow = c;
                    bool step = false;
                    while (is_pair(c)) {
                        if (!self(self, car(c), rec + 1, shadowed, false, forbid_param_ref)) return false;
                        c = cdr(c);
                        if (step) slow = cdr(slow);
                        step = !step;
                        if (c == slow) return false;
                    }
                    return c.is_null();
                }
                if (bs == BSyn::Lambda) {
                    if (!is_pair(args)) return false;
                    std::vector<SCM> s2 = shadowed;
                    push_formals_to(car(args), s2);
                    // If this lambda is NOT in a call-only self-call argument position, it may
                    // escape: forbid any unshadowed reference (even a call!) to `param_sym` inside it.
                    bool inner_forbid = forbid_param_ref || !allow_call_only_lambda;
                    SCM c = cdr(args), slow = c;
                    bool step = false;
                    while (is_pair(c)) {
                        if (!self(self, car(c), rec + 1, s2, false, inner_forbid)) return false;
                        c = cdr(c);
                        if (step) slow = cdr(slow);
                        step = !step;
                        if (c == slow) return false;
                    }
                    return c.is_null();
                }
                if (bs == BSyn::SetX) return false;
                if (bs != BSyn::None) return false;
                // Reject non-builtin user macros: expansion may capture/escape param_sym!
                if (is_macro(op)) return false;
                if (op != param_sym && op != fn_sym) {
                    if (is_outer_macro_ && is_outer_macro_(op)) return false;
                    if (is_outer_bound_ && is_outer_bound_(op)) return false;
                    bool saw_binder = false;
                    SCM ov = v.sym2var_pure(op, eval_closure_, &saw_binder);
                    if (saw_binder ||
                        (is_variable(ov) && is_macro(as_obj<VariableObj>(ov)->value) &&
                         as_obj<MacroObj>(as_obj<VariableObj>(ov)->value)->kind != MacroKind::BuiltinMacro)) {
                        return false;
                    }
                }
            } else if (is_symbol(op) && vec_has(shadowed, op)) {
                // Unknown lexically-bound operator (e.g. a formal parameter `m` receiving a
                // dynamic MacroObj at runtime) can expand to reference and escape `param_sym`!
                return false;
            }
            bool op_is_param = (op == param_sym && !vec_has(shadowed, param_sym));
            if (op_is_param) {
                if (forbid_param_ref) return false;
                saw_call = true;
            }
            bool op_is_fn = (op == fn_sym && !vec_has(shadowed, fn_sym));
            if (!op_is_param && !self(self, op, rec + 1, shadowed, false, forbid_param_ref)) return false;
            size_t ai = 0;
            SCM c = args, slow = c;
            bool step = false;
            while (is_pair(c)) {
                SCM ae = car(c);
                if (op_is_fn && ai == param_idx && ae == param_sym && !vec_has(shadowed, param_sym)) {
                    if (forbid_param_ref) return false;
                    c = cdr(c);
                    ++ai;
                    if (step) slow = cdr(slow);
                    step = !step;
                    if (c == slow) return false;
                    continue;
                }
                bool allow_lam = (!forbid_param_ref && op_is_fn && ai == param_idx);
                if (!self(self, ae, rec + 1, shadowed, allow_lam, forbid_param_ref)) return false;
                c = cdr(c);
                ++ai;
                if (step) slow = cdr(slow);
                step = !step;
                if (c == slow) return false;
            }
            return c.is_null();
        };
        // Seed initial shadowed set with all formals OTHER than param_sym (and fn_sym if distinct),
        // so a parameter named `quote`/`if`/`lambda` cannot fool BSyn resolution!
        std::vector<SCM> init_shadowed;
        push_formals_to(formals, init_shadowed);
        init_shadowed.erase(std::remove(init_shadowed.begin(), init_shadowed.end(), param_sym),
                            init_shadowed.end());
        SCM c = body, slow = c;
        bool step = false;
        while (is_pair(c)) {
            if (!check_expr(check_expr, car(c), 0, init_shadowed, false, false)) return false;
            c = cdr(c);
            if (step) slow = cdr(slow);
            step = !step;
            if (c == slow) return false;
        }
        return c.is_null() && saw_call;
    }

uint32_t EscapeAnalyzer::compute_call_only_mask(SCM fn_sym, SCM formals, SCM body) const {
        uint32_t mask = 0;
        size_t idx = 0;
        for (SCM f = formals; is_pair(f) && idx < 32; f = cdr(f), ++idx) {
            if (is_symbol(car(f)) && car(f) != fn_sym) {
                if (is_param_call_only(fn_sym, formals, car(f), idx, body)) {
                    mask |= (1u << idx);
                }
            }
        }
        return mask;
    }

void EscapeAnalyzer::prescan_body(SCM body, bool in_inner_lambda, std::vector<SCM>& scope,
                      EscapeAnalysisResult& out, SCM self_fn_sym, uint32_t self_co_mask,
                      int depth, bool strip_docstring) const {
        vm().check_c_stack();
        if (depth > 512) { out.has_escaping_lambda = true; return; }
        if (strip_docstring && is_pair(body) && is_string(car(body)) && is_pair(cdr(body))) {
            body = cdr(body);
        }
        auto check_dynamic_head = [&](SCM form_list, const std::vector<SCM>& extra_defs) {
            if (!is_pair(form_list) || !is_pair(car(form_list))) return;
            SCM fh = car(car(form_list));
            if (is_symbol(fh) && vec_has(extra_defs, fh)) return;
            BSyn fbs = resolve_bsyn_with_scope(fh, scope);
            if (fbs == BSyn::Begin) {
                out.has_escaping_lambda = true;
            } else if ((is_macro(fh) && as_obj<MacroObj>(fh)->kind != MacroKind::BuiltinMacro) ||
                       (is_symbol(fh) && !vec_has(scope, fh) && is_outer_macro_ && is_outer_macro_(fh))) {
                out.has_escaping_lambda = true;
            } else if (is_symbol(fh) && !vec_has(scope, fh) && !(is_outer_bound_ && is_outer_bound_(fh))) {
                bool saw_binder = false;
                SCM fv = vm().sym2var_pure(fh, eval_closure_, &saw_binder);
                if (saw_binder ||
                    (is_variable(fv) && is_macro(as_obj<VariableObj>(fv)->value) &&
                     as_obj<MacroObj>(as_obj<VariableObj>(fv)->value)->kind != MacroKind::BuiltinMacro)) {
                    out.has_escaping_lambda = true;
                }
            }
        };
        std::vector<SCM> def_names;
        collect_internal_define_names(body, scope, def_names);
        // If a body begins with an unshadowed `begin` or user macro, OP_EXEC_DYNAMIC_BODY
        // may emit OP_REIFY_ENV -> ensure all locals are boxed!
        check_dynamic_head(body, {});
        size_t saved = scope.size();
        std::vector<SCM> lead_defines;
        std::vector<SCM> extra_begin_body;
        SCM cur = body;
        if (!def_names.empty()) {
            std::vector<SCM> seen_defs;
            auto record_def_name = [&](SCM form) {
                SCM rest = cdr(form);
                if (is_pair(rest)) {
                    SCM t = car(rest);
                    SCM t_slow = t;
                    bool t_step = false;
                    while (is_pair(t)) {
                        t = car(t);
                        if (t_step) t_slow = car(t_slow);
                        t_step = !t_step;
                        if (t == t_slow) return;
                    }
                    if (is_symbol(t)) seen_defs.push_back(t);
                }
            };
            std::function<void(SCM, int)> collect_lead_unshadowed = [&](SCM seq, int depth) {
                if (depth > 256) { out.has_escaping_lambda = true; return; }
                SCM p = seq;
                SCM slow = p;
                bool step = false;
                while (is_pair(p)) {
                    SCM form = car(p);
                    if (!is_pair(form)) break;
                    if (is_symbol(car(form)) && vec_has(seen_defs, car(form))) break;
                    BSyn bs = resolve_bsyn_with_scope(car(form), scope);
                    if (bs == BSyn::Define) {
                        record_def_name(form);
                        lead_defines.push_back(form);
                        p = cdr(p);
                    } else if (bs == BSyn::Begin) {
                        collect_lead_unshadowed(cdr(form), depth + 1);
                        p = cdr(p);
                    } else {
                        break;
                    }
                    if (step) slow = cdr(slow);
                    step = !step;
                    if (p == slow) { out.has_escaping_lambda = true; return; }
                }
                slow = p;
                step = false;
                while (is_pair(p)) {
                    extra_begin_body.push_back(car(p));
                    p = cdr(p);
                    if (step) slow = cdr(slow);
                    step = !step;
                    if (p == slow) { out.has_escaping_lambda = true; return; }
                }
            };
            SCM cur_slow = cur;
            bool cur_step = false;
            while (is_pair(cur)) {
                SCM form = car(cur);
                if (!is_pair(form)) break;
                if (is_symbol(car(form)) && vec_has(seen_defs, car(form))) break;
                BSyn bs = resolve_bsyn_with_scope(car(form), scope);
                if (bs == BSyn::Define) {
                    record_def_name(form);
                    lead_defines.push_back(form);
                    cur = cdr(cur);
                } else if (bs == BSyn::Begin) {
                    std::vector<SCM> sub_defs;
                    collect_internal_define_names(cdr(form), scope, sub_defs);
                    if (!sub_defs.empty()) {
                        collect_lead_unshadowed(cdr(form), 0);
                        cur = cdr(cur);
                        if (!extra_begin_body.empty()) break;
                    } else {
                        break;
                    }
                } else {
                    break;
                }
                if (cur_step) cur_slow = cdr(cur_slow);
                cur_step = !cur_step;
                if (cur == cur_slow) { out.has_escaping_lambda = true; break; }
            }
            // Also check the first non-define form after leading defines (e.g. `(define a 1) (begin (define b 2) ...)`)
            check_dynamic_head(cur, seen_defs);
            // Collect non-curried internal `(define (f ...) ...)` names; only mark `out.has_escaping_lambda = true`
            // if a function-defined helper escapes in a value position or is `set!`-mutated (or is curried)!
            std::vector<SCM> fn_def_names;
            for (SCM df : lead_defines) {
                SCM dr = cdr(df);
                if (is_pair(dr) && is_pair(car(dr))) {
                    SCM tgt = car(dr);
                    if (is_symbol(car(tgt))) {
                        fn_def_names.push_back(car(tgt));
                    } else {
                        // Curried `(define ((f x) y) ...)` returns an escaping inner closure.
                        out.has_escaping_lambda = true;
                    }
                }
            }
            for (SCM nm : def_names) scope.push_back(nm);
            for (SCM df : lead_defines) {
                prescan_define_form(cdr(df), in_inner_lambda, scope, out, self_fn_sym, self_co_mask);
            }
            for (SCM eb : extra_begin_body) {
                prescan(eb, in_inner_lambda, scope, out, self_fn_sym, self_co_mask);
            }
            if (!out.has_escaping_lambda && !fn_def_names.empty()) {
                std::function<bool(SCM, std::vector<SCM>&, int)> escapes_fn_def =
                    [&](SCM e, std::vector<SCM>& sh, int depth) -> bool {
                        if (depth > 128) return true;
                        if (is_symbol(e)) {
                            return vec_has(fn_def_names, e) && !vec_has(sh, e);
                        }
                        if (!is_pair(e)) return false;
                        SCM h = car(e);
                        SCM r = cdr(e);
                        if (is_symbol(h) && vec_has(fn_def_names, h) && !vec_has(sh, h)) {
                            // Local function shadowed a builtin syntax name (e.g. `quote`); scan args as values!
                            SCM p = r, sl = p; bool st = false;
                            while (is_pair(p)) {
                                if (escapes_fn_def(car(p), sh, depth + 1)) return true;
                                p = cdr(p); if (st) sl = cdr(sl); st = !st;
                                if (p == sl) return true;
                            }
                            return false;
                        }
                        BSyn hbs = resolve_bsyn_with_scope(h, sh);
                        if (hbs == BSyn::Quote) return false;
                        if (hbs == BSyn::Quasiquote) return true; // conservative for unquotes
                        if (hbs == BSyn::SetX) {
                            if (is_pair(r)) {
                                if (is_symbol(car(r))) {
                                    if (vec_has(fn_def_names, car(r)) && !vec_has(sh, car(r))) return true;
                                } else if (escapes_fn_def(car(r), sh, depth + 1)) {
                                    return true;
                                }
                                if (is_pair(cdr(r)) && escapes_fn_def(car(cdr(r)), sh, depth + 1)) return true;
                            }
                            return false;
                        }
                        if (hbs == BSyn::Lambda) {
                            size_t sv = sh.size();
                            if (is_pair(r)) {
                                push_formals_to(car(r), sh);
                                SCM p = cdr(r), sl = p; bool st = false;
                                while (is_pair(p)) {
                                    if (escapes_fn_def(car(p), sh, depth + 1)) { sh.resize(sv); return true; }
                                    p = cdr(p); if (st) sl = cdr(sl); st = !st;
                                    if (p == sl) { sh.resize(sv); return true; }
                                }
                            }
                            sh.resize(sv);
                            return false;
                        }
                        if (hbs == BSyn::Let || hbs == BSyn::LetStar || hbs == BSyn::Letrec) {
                            if (!is_pair(r)) return false;
                            SCM b = car(r), bd = cdr(r), lsym = SCM_BOOL_F;
                            if (hbs == BSyn::Let && is_symbol(b) && is_pair(bd)) {
                                lsym = b; b = car(bd); bd = cdr(bd);
                            }
                            size_t sv = sh.size();
                            if (hbs == BSyn::Letrec) {
                                SCM p = b, sl = p; bool st = false;
                                while (is_pair(p)) {
                                    if (is_pair(car(p)) && is_symbol(car(car(p)))) sh.push_back(car(car(p)));
                                    p = cdr(p); if (st) sl = cdr(sl); st = !st;
                                    if (p == sl) { sh.resize(sv); return true; }
                                }
                            }
                            std::vector<SCM> lvars;
                            SCM p = b, sl = p; bool st = false;
                            while (is_pair(p)) {
                                SCM ent = car(p);
                                if (is_pair(ent) && is_pair(cdr(ent))) {
                                    if (escapes_fn_def(car(cdr(ent)), sh, depth + 1)) { sh.resize(sv); return true; }
                                    if (is_symbol(car(ent))) {
                                        if (hbs == BSyn::LetStar) sh.push_back(car(ent));
                                        else if (hbs == BSyn::Let) lvars.push_back(car(ent));
                                    }
                                }
                                p = cdr(p); if (st) sl = cdr(sl); st = !st;
                                if (p == sl) { sh.resize(sv); return true; }
                            }
                            if (is_symbol(lsym)) sh.push_back(lsym);
                            for (SCM lv : lvars) sh.push_back(lv);
                            p = bd; sl = p; st = false;
                            while (is_pair(p)) {
                                if (escapes_fn_def(car(p), sh, depth + 1)) { sh.resize(sv); return true; }
                                p = cdr(p); if (st) sl = cdr(sl); st = !st;
                                if (p == sl) { sh.resize(sv); return true; }
                            }
                            sh.resize(sv);
                            return false;
                        }
                        if (hbs == BSyn::Do && is_pair(r) && is_pair(cdr(r))) {
                            size_t sv = sh.size();
                            std::vector<SCM> dvars;
                            SCM p = car(r), sl = p; bool st = false;
                            while (is_pair(p)) {
                                SCM sp = car(p);
                                if (is_pair(sp) && is_symbol(car(sp)) && is_pair(cdr(sp))) {
                                    if (escapes_fn_def(car(cdr(sp)), sh, depth + 1)) { sh.resize(sv); return true; }
                                    dvars.push_back(car(sp));
                                }
                                p = cdr(p); if (st) sl = cdr(sl); st = !st;
                                if (p == sl) { sh.resize(sv); return true; }
                            }
                            for (SCM dv : dvars) sh.push_back(dv);
                            p = car(r); sl = p; st = false;
                            while (is_pair(p)) {
                                SCM sp = car(p);
                                if (is_pair(sp) && is_pair(cdr(sp)) && is_pair(cdr(cdr(sp)))) {
                                    if (escapes_fn_def(car(cdr(cdr(sp))), sh, depth + 1)) { sh.resize(sv); return true; }
                                }
                                p = cdr(p); if (st) sl = cdr(sl); st = !st;
                                if (p == sl) { sh.resize(sv); return true; }
                            }
                            SCM tc = car(cdr(r));
                            if (is_pair(tc)) {
                                SCM tp = tc, tsl = tp; bool tst = false;
                                while (is_pair(tp)) {
                                    if (escapes_fn_def(car(tp), sh, depth + 1)) { sh.resize(sv); return true; }
                                    tp = cdr(tp); if (tst) tsl = cdr(tsl); tst = !tst;
                                    if (tp == tsl) { sh.resize(sv); return true; }
                                }
                            }
                            p = cdr(cdr(r)); sl = p; st = false;
                            while (is_pair(p)) {
                                if (escapes_fn_def(car(p), sh, depth + 1)) { sh.resize(sv); return true; }
                                p = cdr(p); if (st) sl = cdr(sl); st = !st;
                                if (p == sl) { sh.resize(sv); return true; }
                            }
                            sh.resize(sv);
                            return false;
                        }
                        if (hbs == BSyn::Cond) {
                            SCM p = r, sl = p; bool st = false;
                            while (is_pair(p)) {
                                SCM cl = car(p);
                                if (is_pair(cl)) {
                                    SCM cp = cl, csl = cp; bool cst = false;
                                    while (is_pair(cp)) {
                                        if (cp == cl && car(cp) == vm().sym_else && !vec_has(fn_def_names, vm().sym_else)) { cp = cdr(cp); continue; }
                                        if (car(cp) == vm().sym_arrow && !vec_has(fn_def_names, vm().sym_arrow)) { cp = cdr(cp); continue; }
                                        if (escapes_fn_def(car(cp), sh, depth + 1)) return true;
                                        cp = cdr(cp); if (cst) csl = cdr(csl); cst = !cst;
                                        if (cp == csl) return true;
                                    }
                                }
                                p = cdr(p); if (st) sl = cdr(sl); st = !st;
                                if (p == sl) return true;
                            }
                            return false;
                        }
                        if (hbs == BSyn::Case && is_pair(r)) {
                            if (escapes_fn_def(car(r), sh, depth + 1)) return true;
                            SCM p = cdr(r), sl = p; bool st = false;
                            while (is_pair(p)) {
                                SCM cl = car(p);
                                if (is_pair(cl)) {
                                    SCM cp = cdr(cl), csl = cp; bool cst = false;
                                    while (is_pair(cp)) {
                                        if (escapes_fn_def(car(cp), sh, depth + 1)) return true;
                                        cp = cdr(cp); if (cst) csl = cdr(csl); cst = !cst;
                                        if (cp == csl) return true;
                                    }
                                }
                                p = cdr(p); if (st) sl = cdr(sl); st = !st;
                                if (p == sl) return true;
                            }
                            return false;
                        }
                        if (hbs == BSyn::Define && is_pair(r)) {
                            SCM tgt = car(r);
                            size_t sv = sh.size();
                            if (is_pair(tgt)) {
                                SCM ct = tgt, st_t = ct; bool step_t = false;
                                while (is_pair(ct)) {
                                    push_formals_to(cdr(ct), sh);
                                    ct = car(ct); if (step_t) st_t = car(st_t); step_t = !step_t;
                                    if (ct == st_t) { sh.resize(sv); return true; }
                                }
                            }
                            SCM p = cdr(r), sl = p; bool st = false;
                            while (is_pair(p)) {
                                if (escapes_fn_def(car(p), sh, depth + 1)) { sh.resize(sv); return true; }
                                p = cdr(p); if (st) sl = cdr(sl); st = !st;
                                if (p == sl) { sh.resize(sv); return true; }
                            }
                            sh.resize(sv);
                            return false;
                        }
                        // Operator position: calling `(f arg...)` does NOT escape `f`!
                        bool head_is_target = (is_symbol(h) && vec_has(fn_def_names, h) && !vec_has(sh, h));
                        if (!head_is_target && hbs == BSyn::None) {
                            if (escapes_fn_def(h, sh, depth + 1)) return true;
                        }
                        SCM p = r, sl = p; bool st = false;
                        while (is_pair(p)) {
                            if (escapes_fn_def(car(p), sh, depth + 1)) return true;
                            p = cdr(p); if (st) sl = cdr(sl); st = !st;
                            if (p == sl) return true;
                        }
                        return false;
                    };
                std::vector<SCM> esc_sh;
                esc_sh.reserve(scope.size());
                for (SCM s : scope) {
                    if (!vec_has(fn_def_names, s)) esc_sh.push_back(s);
                }
                bool escaped = false;
                for (SCM df : lead_defines) {
                    if (escapes_fn_def(df, esc_sh, 0)) { escaped = true; break; }
                }
                if (!escaped) {
                    for (SCM eb : extra_begin_body) {
                        if (escapes_fn_def(eb, esc_sh, 0)) { escaped = true; break; }
                    }
                }
                if (!escaped) {
                    SCM tp = cur, tsl = tp; bool tst = false;
                    while (is_pair(tp)) {
                        if (escapes_fn_def(car(tp), esc_sh, 0)) { escaped = true; break; }
                        tp = cdr(tp); if (tst) tsl = cdr(tsl); tst = !tst;
                        if (tp == tsl) { escaped = true; break; }
                    }
                }
                if (escaped) out.has_escaping_lambda = true;
            }
        }
        SCM tail_slow = cur;
        bool tail_step = false;
        while (is_pair(cur)) {
            prescan(car(cur), in_inner_lambda, scope, out, self_fn_sym, self_co_mask);
            cur = cdr(cur);
            if (tail_step) tail_slow = cdr(tail_slow);
            tail_step = !tail_step;
            if (cur == tail_slow) { out.has_escaping_lambda = true; break; }
        }
        scope.resize(saved);
    }

void EscapeAnalyzer::prescan_qq(SCM x, int qq_depth, bool in_inner_lambda, std::vector<SCM>& scope,
                    EscapeAnalysisResult& out, SCM self_fn_sym, uint32_t self_co_mask) const {
        auto& v = vm();
        std::vector<SCM> ancestors;
        std::function<void(SCM, int, int)> walk = [&](SCM cur, int qd, int depth) {
            if (depth > 512) {
                out.has_escaping_lambda = true;
                return;
            }
            if (is_vector(cur)) {
                if (vec_has(ancestors, cur)) {
                    out.has_escaping_lambda = true;
                    return;
                }
                ancestors.push_back(cur);
                auto* vo = as_obj<VectorObj>(cur);
                for (SCM e : vo->elts) {
                    walk(e, qd, depth + 1);
                }
                ancestors.pop_back();
                return;
            }
            if (!is_pair(cur)) return;
            SCM slow = cur;
            bool step_slow = false;
            while (is_pair(cur)) {
                if (vec_has(ancestors, cur)) {
                    out.has_escaping_lambda = true;
                    return;
                }
                SCM a = car(cur);
                SCM d = cdr(cur);
                // Match emit_qq & GNU Guile 1.8.8: quasiquote/unquote/unquote-splicing are recognized
                // structurally regardless of lexical shadowing, and require 1 argument for qq/unquote.
                if (a == v.sym_quasiquote && is_pair(d) && cdr(d).is_null()) {
                    ancestors.push_back(cur);
                    walk(car(d), qd + 1, depth + 1);
                    ancestors.pop_back();
                    return;
                }
                if ((a == v.sym_unquote || a == v.sym_unquote_splicing) && is_pair(d) && cdr(d).is_null()) {
                    if (qd == 1) {
                        prescan(car(d), in_inner_lambda, scope, out, self_fn_sym, self_co_mask);
                        return;
                    }
                    ancestors.push_back(cur);
                    walk(car(d), qd - 1, depth + 1);
                    ancestors.pop_back();
                    return;
                }
                ancestors.push_back(cur);
                walk(a, qd, depth + 1);
                ancestors.pop_back();
                cur = d;
                if (step_slow) slow = cdr(slow);
                step_slow = !step_slow;
                if (cur == slow) {
                    out.has_escaping_lambda = true;
                    return;
                }
            }
            if (is_vector(cur)) {
                walk(cur, qd, depth + 1);
            }
        };
        walk(x, qq_depth, 0);
    }

void EscapeAnalyzer::prescan_define_form(SCM rest, bool in_inner_lambda, std::vector<SCM>& scope,
                             EscapeAnalysisResult& out, SCM self_fn_sym, uint32_t self_co_mask) const {
        if (!is_pair(rest)) return;
        SCM target = car(rest);
        SCM b = cdr(rest);
        bool fn_def = is_pair(target);
        size_t saved = scope.size();
        if (fn_def) {
            // Function-style internal `(define (f ...) ...)` is checked in `prescan_body` for value-escape
            // so non-escaping local helper definitions don't force boxing of uncaptured enclosing locals!
            SCM cur_t = target;
            SCM slow_t = cur_t;
            bool step_t = false;
            while (is_pair(cur_t)) {
                push_formals_to(cdr(cur_t), scope);
                cur_t = car(cur_t);
                if (step_t) slow_t = car(slow_t);
                step_t = !step_t;
                if (cur_t == slow_t) { out.has_escaping_lambda = true; break; }
            }
            prescan_body(b, true, scope, out, self_fn_sym, self_co_mask);
        } else {
            SCM slow_b = b;
            bool step_b = false;
            while (is_pair(b)) {
                prescan(car(b), in_inner_lambda, scope, out, self_fn_sym, self_co_mask);
                b = cdr(b);
                if (step_b) slow_b = cdr(slow_b);
                step_b = !step_b;
                if (b == slow_b) { out.has_escaping_lambda = true; break; }
            }
        }
        scope.resize(saved);
    }

void EscapeAnalyzer::prescan(SCM expr, bool in_inner_lambda, std::vector<SCM>& scope,
                 EscapeAnalysisResult& out, SCM self_fn_sym, uint32_t self_co_mask, int depth) const {
        vm().check_c_stack();
        if (depth > 512) { out.has_escaping_lambda = true; return; }
        if (is_symbol(expr)) {
            if (in_inner_lambda) vec_add(out.captured_syms, expr);
            return;
        }
        if (!is_pair(expr)) return;
        SCM head = car(expr);
        SCM rest = cdr(expr);
        BSyn bs = resolve_bsyn_with_scope(head, scope);
        if (bs == BSyn::SetX) {
            if (is_pair(rest)) {
                if (is_symbol(car(rest))) {
                    vec_add(out.mutated_syms, car(rest));
                    if (in_inner_lambda) vec_add(out.captured_syms, car(rest));
                } else if (is_pair(car(rest))) {
                    SCM th = car(car(rest));
                    if (is_macro(th) ||
                        (is_symbol(th) && (vec_has(scope, th) || (is_outer_bound_ && is_outer_bound_(th)) ||
                                           (is_outer_macro_ && is_outer_macro_(th))))) {
                        // A local/outer-bound generalized set! target may hold a macro at runtime
                        // (OP_SET_DYNAMIC requires boxed locals so mutations propagate back!)
                        out.has_escaping_lambda = true;
                    } else if (is_symbol(th)) {
                        bool saw_binder = false;
                        SCM tv = vm().sym2var_pure(th, eval_closure_, &saw_binder);
                        if (saw_binder || (is_variable(tv) && is_macro(as_obj<VariableObj>(tv)->value))) {
                            out.has_escaping_lambda = true;
                        }
                    }
                    prescan(car(rest), in_inner_lambda, scope, out, self_fn_sym, self_co_mask, depth + 1);
                }
                if (is_pair(cdr(rest))) prescan(car(cdr(rest)), in_inner_lambda, scope, out, self_fn_sym, self_co_mask, depth + 1);
            }
            return;
        }
        switch (bs) {
        case BSyn::Quote:
            return;
        case BSyn::Quasiquote:
            if (is_pair(rest)) prescan_qq(car(rest), 1, in_inner_lambda, scope, out, self_fn_sym, self_co_mask);
            return;
        case BSyn::TheEnvironment:
            out.has_escaping_lambda = true;
            return;
        case BSyn::Lambda:
            out.has_escaping_lambda = true;
            if (is_pair(rest)) {
                size_t saved = scope.size();
                push_formals_to(car(rest), scope);
                prescan_body(cdr(rest), true, scope, out, self_fn_sym, self_co_mask, depth + 1, /*strip_docstring=*/true);
                scope.resize(saved);
            }
            return;
        case BSyn::Define:
            prescan_define_form(rest, in_inner_lambda, scope, out, self_fn_sym, self_co_mask);
            return;
        case BSyn::Delay:
            out.has_escaping_lambda = true;
            if (is_pair(rest)) prescan(car(rest), true, scope, out, self_fn_sym, self_co_mask, depth + 1);
            return;
        case BSyn::Cond: {
            SCM c = rest, c_slow = c;
            bool c_step = false;
            while (is_pair(c)) {
                SCM cl = car(c);
                if (is_pair(cl)) {
                    SCM cp = cl, cp_slow = cp;
                    bool cp_step = false;
                    while (is_pair(cp)) {
                        SCM item = car(cp);
                        if (!(cp == cl && item == vm().sym_else && !vec_has(scope, item)) &&
                            !(cp != cl && item == vm().sym_arrow && !vec_has(scope, item))) {
                            prescan(item, in_inner_lambda, scope, out, self_fn_sym, self_co_mask, depth + 1);
                        }
                        cp = cdr(cp);
                        if (cp_step) cp_slow = cdr(cp_slow);
                        cp_step = !cp_step;
                        if (cp == cp_slow) { out.has_escaping_lambda = true; break; }
                    }
                }
                c = cdr(c);
                if (c_step) c_slow = cdr(c_slow);
                c_step = !c_step;
                if (c == c_slow) { out.has_escaping_lambda = true; break; }
            }
            return;
        }
        case BSyn::Case: {
            if (is_pair(rest)) {
                prescan(car(rest), in_inner_lambda, scope, out, self_fn_sym, self_co_mask, depth + 1);
                SCM c = cdr(rest), c_slow = c;
                bool c_step = false;
                while (is_pair(c)) {
                    SCM cl = car(c);
                    // Only scan clause bodies (cdr cl); NEVER scan datum labels (car cl) as code!
                    if (is_pair(cl) && is_pair(cdr(cl))) {
                        prescan_body(cdr(cl), in_inner_lambda, scope, out, self_fn_sym, self_co_mask, depth + 1);
                    }
                    c = cdr(c);
                    if (c_step) c_slow = cdr(c_slow);
                    c_step = !c_step;
                    if (c == c_slow) { out.has_escaping_lambda = true; break; }
                }
            }
            return;
        }
        case BSyn::Let:
        case BSyn::LetStar:
        case BSyn::Letrec:
            if (is_pair(rest)) {
                SCM b = car(rest);
                SCM body = cdr(rest);
                SCM loop_sym = SCM_BOOL_F;
                if (bs == BSyn::Let && is_symbol(b) && is_pair(body)) {
                    loop_sym = b;
                    b = car(body);
                    body = cdr(body);
                }
                size_t saved = scope.size();
                if (bs == BSyn::Letrec) {
                    SCM p = b;
                    SCM p_slow = p;
                    bool p_step = false;
                    while (is_pair(p)) {
                        if (is_pair(car(p)) && is_symbol(car(car(p)))) scope.push_back(car(car(p)));
                        p = cdr(p);
                        if (p_step) p_slow = cdr(p_slow);
                        p_step = !p_step;
                        if (p == p_slow) { out.has_escaping_lambda = true; break; }
                    }
                }
                std::vector<SCM> let_vars;
                SCM p = b;
                SCM p_slow = p;
                bool p_step = false;
                while (is_pair(p)) {
                    SCM entry = car(p);
                    if (is_pair(entry) && is_pair(cdr(entry))) {
                        SCM init_e = car(cdr(entry));
                        if (is_symbol(init_e) && !vec_has(scope, init_e) &&
                            !(is_outer_bound_ && is_outer_bound_(init_e))) {
                            SCM iv = vm().sym2var_pure(init_e, eval_closure_);
                            if (is_variable(iv) && is_macro(as_obj<VariableObj>(iv)->value)) {
                                // Local aliased to a global macro -> OP_MACRO_EXPAND may mutate sibling locals!
                                out.has_escaping_lambda = true;
                            }
                        }
                        prescan(init_e, in_inner_lambda, scope, out, self_fn_sym, self_co_mask, depth + 1);
                        if (is_symbol(car(entry))) {
                            if (bs == BSyn::LetStar) scope.push_back(car(entry));
                            else if (bs == BSyn::Let) let_vars.push_back(car(entry));
                        }
                    }
                    p = cdr(p);
                    if (p_step) p_slow = cdr(p_slow);
                    p_step = !p_step;
                    if (p == p_slow) { out.has_escaping_lambda = true; break; }
                }
                bool named_let_may_escape = false;
                if (is_symbol(loop_sym) && !vec_has(let_vars, loop_sym)) {
                    // Single source of truth shared with FnCompiler::can_inline_named_let!
                    if (vec_has(out.mutated_syms, loop_sym) ||
                        !can_inline_named_let(loop_sym, let_vars, body, /*in_tail=*/true, scope)) {
                        named_let_may_escape = true;
                        out.has_escaping_lambda = true;
                    }
                }
                if (is_symbol(loop_sym)) scope.push_back(loop_sym);
                for (SCM lv : let_vars) scope.push_back(lv);
                prescan_body(body, in_inner_lambda || named_let_may_escape, scope, out, self_fn_sym, self_co_mask, depth + 1);
                scope.resize(saved);
            }
            return;
        case BSyn::Do:
            if (is_pair(rest) && is_pair(cdr(rest))) {
                SCM vars = car(rest);
                SCM test_clause = car(cdr(rest));
                SCM cmds = cdr(cdr(rest));
                size_t saved = scope.size();
                std::vector<SCM> do_vars;
                SCM p = vars;
                SCM p_slow = p;
                bool p_step = false;
                while (is_pair(p)) {
                    SCM spec = car(p);
                    if (is_pair(spec) && is_symbol(car(spec)) && is_pair(cdr(spec))) {
                        prescan(car(cdr(spec)), in_inner_lambda, scope, out, self_fn_sym, self_co_mask);
                        do_vars.push_back(car(spec));
                    }
                    p = cdr(p);
                    if (p_step) p_slow = cdr(p_slow);
                    p_step = !p_step;
                    if (p == p_slow) { out.has_escaping_lambda = true; break; }
                }
                for (SCM dv : do_vars) scope.push_back(dv);
                p = vars;
                p_slow = p;
                p_step = false;
                while (is_pair(p)) {
                    SCM spec = car(p);
                    if (is_pair(spec) && is_pair(cdr(spec)) && is_pair(cdr(cdr(spec)))) {
                        prescan(car(cdr(cdr(spec))), in_inner_lambda, scope, out, self_fn_sym, self_co_mask);
                    }
                    p = cdr(p);
                    if (p_step) p_slow = cdr(p_slow);
                    p_step = !p_step;
                    if (p == p_slow) { out.has_escaping_lambda = true; break; }
                }
                if (is_pair(test_clause)) {
                    prescan(car(test_clause), in_inner_lambda, scope, out, self_fn_sym, self_co_mask);
                    if (is_pair(cdr(test_clause))) {
                        prescan_body(cdr(test_clause), in_inner_lambda, scope, out, self_fn_sym, self_co_mask);
                    }
                }
                prescan_body(cmds, in_inner_lambda, scope, out, self_fn_sym, self_co_mask);
                scope.resize(saved);
            }
            return;
        default:
            // If head is a macro constructor (procedure->macro / procedure->memoizing-macro /
            // procedure->syntax) or an unshadowed user macro (or an outer lexical macro),
            // OP_REIFY_ENV may be emitted -> require boxed locals across enclosing frames!
            if (is_macro_constructor_expr(expr) ||
                (is_macro(head) && as_obj<MacroObj>(head)->kind != MacroKind::BuiltinMacro) ||
                (is_symbol(head) && !vec_has(scope, head) && is_outer_macro_ && is_outer_macro_(head))) {
                out.has_escaping_lambda = true;
            } else if (is_symbol(head) && !vec_has(scope, head) && !(is_outer_bound_ && is_outer_bound_(head))) {
                bool saw_binder = false;
                SCM var = vm().sym2var_pure(head, eval_closure_, &saw_binder);
                if (saw_binder ||
                    (is_variable(var) && is_macro(as_obj<VariableObj>(var)->value) &&
                     as_obj<MacroObj>(as_obj<VariableObj>(var)->value)->kind != MacroKind::BuiltinMacro)) {
                    out.has_escaping_lambda = true;
                }
            }
            break;
        }
        // Desugared HOF calls (for-each/map/map-in-order/filter/filter-map/every/any/find/fold)
        // with literal lambdas are compiled into inline loops in bc_compiler.cpp —
        uint32_t co_mask = 0;
        if (is_symbol(head) && !vec_has(scope, head)) {
            if (head == self_fn_sym && self_co_mask != 0) {
                co_mask = self_co_mask;
            } else if (lookup_known_bc_) {
                SCM kbc = lookup_known_bc_(head);
                if (is_bytecode(kbc)) co_mask = as_obj<BytecodeObj>(kbc)->call_only_arg_mask;
            }
        }
        prescan(head, in_inner_lambda, scope, out, self_fn_sym, self_co_mask);
        size_t ai = 0;
        SCM cur = rest;
        SCM slow = rest;
        while (is_pair(cur)) {
            SCM arg = car(cur);
            if (ai < 32 && ((co_mask >> ai) & 1u) && is_pair(arg) &&
                resolve_bsyn_with_scope(car(arg), scope) == BSyn::Lambda && is_pair(cdr(arg))) {
                size_t saved = scope.size();
                push_formals_to(car(cdr(arg)), scope);
                prescan_body(cdr(cdr(arg)), true, scope, out, self_fn_sym, self_co_mask);
                scope.resize(saved);
            } else {
                prescan(arg, in_inner_lambda, scope, out, self_fn_sym, self_co_mask);
            }
            cur = cdr(cur);
            ++ai;
            if (cur == slow) {
                out.has_escaping_lambda = true;
                break;
            }
            if ((ai & 1) == 0 && is_pair(slow)) slow = cdr(slow);
        }
    }



} // namespace guile::bc_detail
