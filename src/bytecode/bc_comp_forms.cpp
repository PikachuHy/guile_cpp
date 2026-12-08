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
#include <unordered_set>

namespace guile::bc_detail {

bool FnCompiler::compile_builtin_syntax(BSyn bs, SCM expr, SCM arg_exprs, bool tail) {
    auto& v = vm();
    (void)v;
    switch (bs) {
        case BSyn::Quote: {
            if (!is_pair(arg_exprs) || !cdr(arg_exprs).is_null()) {
                return emit_syntax_error_1("quote", "Missing or extra expression in ~S", expr, tail);
            }
            SCM q = car(arg_exprs);
            if (q.is_null()) emit(enc0(OP_NIL));
            else if (q == SCM_BOOL_T) emit(enc0(OP_TRUE));
            else if (q == SCM_BOOL_F) emit(enc0(OP_FALSE));
            else emit(enc_u24(OP_CONST, add_const(q)));
            if (tail) emit(enc0(OP_RETURN));
            return true;
        }
        case BSyn::Quasiquote: {
            if (!is_pair(arg_exprs) || !cdr(arg_exprs).is_null()) {
                return emit_syntax_error_1("quasiquote", "Missing or extra expression in ~S", expr, tail);
            }
            ScopedFlag qtg(allow_top_define, false);

            HandleScope qq_hs(v.heap());
            Handle h_qq_expr = qq_hs.create(expr);
            Handle h_qq_tmpl = qq_hs.create(car(arg_exprs));
            ScmRootVec qq_ancestors(v.heap());
            auto has_qq_ancestor = [&](SCM node) -> bool {
                for (SCM anc : qq_ancestors) {
                    if (anc == node) return true;
                }
                return false;
            };
            std::function<bool(SCM, int)> is_const_qq = [&](SCM x, int steps) -> bool {
                if (steps > 512) return false;
                if (is_vector(x)) return false;
                if (!is_pair(x)) return true;
                SCM a = car(x);
                if (a == v.sym_unquote || a == v.sym_unquote_splicing || a == v.sym_quasiquote) return false;
                return is_const_qq(a, steps + 1) && is_const_qq(cdr(x), steps + 1);
            };
            auto emit_qq_lit = [&](SCM x) {
                if (x.is_null()) emit(enc0(OP_NIL));
                else if (x == SCM_BOOL_T) emit(enc0(OP_TRUE));
                else if (x == SCM_BOOL_F) emit(enc0(OP_FALSE));
                else if (x.is_fixnum() && x.to_fixnum() >= -32768 && x.to_fixnum() <= 32767)
                    emit(enc_s16(OP_FIXNUM, static_cast<int16_t>(x.to_fixnum())));
                else emit(enc_u24(OP_CONST, add_const(x)));
            };
            std::function<bool(SCM, int)> emit_qq = [&](SCM x_in, int depth) -> bool {
                v.check_c_stack();
                HandleScope hs(v.heap());
                Handle h_x = hs.create(x_in);
                if (is_vector(h_x.get())) {
                    if (has_qq_ancestor(h_x.get())) {
                        return emit_syntax_error_1("quasiquote", "Cyclic quasiquote template in ~S",
                                                 h_qq_expr.get(), false);
                    }
                    qq_ancestors.push_back(h_x.get());
                    struct AncPop { ScmRootVec& a; ~AncPop() { a.pop_back(); } } pop{qq_ancestors};
                    size_t n = as_obj<VectorObj>(h_x.get())->elts.size();
                    std::vector<uint8_t> is_splice(n, 0);
                    // Emit elements left-to-right to preserve evaluation and error order without O(n) C++ recursion.
                    for (size_t i = 0; i < n; ++i) {
                        SCM el = as_obj<VectorObj>(h_x.get())->elts[i];
                        if (is_pair(el) && car(el) == v.sym_unquote_splicing) {
                            if (!is_pair(cdr(el)) || !cdr(cdr(el)).is_null()) {
                                return emit_syntax_error_1("quasiquote", "Missing or extra expression in ~S",
                                                         el, false);
                            }
                            if (depth == 0) {
                                if (!compile_expr(car(cdr(el)), false)) return false;
                                emit(enc0(OP_PRIM_QQ_CHECK));
                                is_splice[i] = 1;
                            } else {
                                emit_qq_lit(v.sym_unquote_splicing);
                                if (!emit_qq(cdr(el), depth - 1)) return false;
                                emit(enc0(OP_PRIM_CONS));
                            }
                        } else {
                            if (!emit_qq(el, depth)) return false;
                        }
                    }
                    emit(enc0(OP_NIL));
                    for (size_t i = n; i-- > 0; ) {
                        emit(enc0(is_splice[i] ? OP_PRIM_APPEND2 : OP_PRIM_CONS));
                    }
                    emit(enc0(OP_PRIM_LIST_TO_VEC));
                    return true;
                }
                if (!is_pair(h_x.get())) {
                    emit_qq_lit(h_x.get());
                    return true;
                }
                if (has_qq_ancestor(h_x.get())) {
                    return emit_syntax_error_1("quasiquote", "Cyclic quasiquote template in ~S",
                                             h_qq_expr.get(), false);
                }
                SCM a = car(h_x.get());
                SCM d = cdr(h_x.get());
                if (a == v.sym_unquote) {
                    if (!is_pair(d) || !cdr(d).is_null()) {
                        return emit_syntax_error_1("quasiquote", "Missing or extra expression in ~S",
                                                 h_x.get(), false);
                    }
                    if (depth == 0) {
                        return compile_expr(car(d), false);
                    }
                    qq_ancestors.push_back(h_x.get());
                    struct AncPop { ScmRootVec& a; ~AncPop() { a.pop_back(); } } pop{qq_ancestors};
                    emit_qq_lit(v.sym_unquote);
                    if (!emit_qq(cdr(h_x.get()), depth - 1)) return false;
                    emit(enc0(OP_PRIM_CONS));
                    return true;
                }
                if (a == v.sym_unquote_splicing) {
                    if (depth == 0) {
                        if (!is_pair(d) || !cdr(d).is_null()) {
                            return emit_syntax_error_1("quasiquote", "Missing or extra expression in ~S",
                                                     h_x.get(), false);
                        }
                        return emit_syntax_error_1("quasiquote", "Invalid unquote-splicing in ~S",
                                                 h_x.get(), false);
                    }
                    qq_ancestors.push_back(h_x.get());
                    struct AncPop { ScmRootVec& a; ~AncPop() { a.pop_back(); } } pop{qq_ancestors};
                    emit_qq_lit(v.sym_unquote_splicing);
                    if (!emit_qq(cdr(h_x.get()), depth - 1)) return false;
                    emit(enc0(OP_PRIM_CONS));
                    return true;
                }
                if (a == v.sym_quasiquote && is_pair(d) && cdr(d).is_null()) {
                    qq_ancestors.push_back(h_x.get());
                    struct AncPop { ScmRootVec& a; ~AncPop() { a.pop_back(); } } pop{qq_ancestors};
                    emit_qq_lit(v.sym_quasiquote);
                    if (!emit_qq(car(cdr(h_x.get())), depth + 1)) return false;
                    emit(enc0(OP_NIL));
                    emit(enc0(OP_PRIM_CONS));
                    emit(enc0(OP_PRIM_CONS));
                    return true;
                }
                if (is_pair(a) && car(a) == v.sym_unquote_splicing) {
                    if (!is_pair(cdr(a)) || !cdr(cdr(a)).is_null()) {
                        return emit_syntax_error_1("quasiquote", "Missing or extra expression in ~S",
                                                 a, false);
                    }
                    qq_ancestors.push_back(h_x.get());
                    struct AncPop { ScmRootVec& a; ~AncPop() { a.pop_back(); } } pop{qq_ancestors};
                    if (depth == 0) {
                        if (!compile_expr(car(cdr(car(h_x.get()))), false)) return false;
                        emit(enc0(OP_PRIM_QQ_CHECK));
                        SCM d_now = cdr(h_x.get());
                        if (d_now.is_null()) emit(enc0(OP_NIL));
                        else if (!emit_qq(d_now, 0)) return false;
                        emit(enc0(OP_PRIM_APPEND2));
                        return true;
                    }
                    emit_qq_lit(v.sym_unquote_splicing);
                    if (!emit_qq(cdr(car(h_x.get())), depth - 1)) return false;
                    emit(enc0(OP_PRIM_CONS));
                    if (!emit_qq(cdr(h_x.get()), depth)) return false;
                    emit(enc0(OP_PRIM_CONS));
                    return true;
                }
                if (is_const_qq(h_x.get(), 0)) {
                    emit(enc_u24(OP_CONST, add_const(h_x.get())));
                    return true;
                }
                qq_ancestors.push_back(h_x.get());
                struct AncPop { ScmRootVec& a; ~AncPop() { a.pop_back(); } } pop{qq_ancestors};
                if (!emit_qq(car(h_x.get()), depth)) return false;
                if (!emit_qq(cdr(h_x.get()), depth)) return false;
                emit(enc0(OP_PRIM_CONS));
                return true;
            };
            if (!emit_qq(h_qq_tmpl.get(), 0)) return false;
            if (tail) emit(enc0(OP_RETURN));
            return true;
        }
        case BSyn::If: {
            if (!is_pair(arg_exprs) || !is_pair(cdr(arg_exprs))) {
                return emit_syntax_error_1("if", "Missing or extra expression in ~S", expr, tail);
            }
            SCM test_e = car(arg_exprs);
            SCM conseq = car(cdr(arg_exprs));
            SCM rest2 = cdr(cdr(arg_exprs));
            bool has_alt = false;
            SCM alt = SCM_UNSPECIFIED;
            if (is_pair(rest2)) {
                if (!cdr(rest2).is_null()) {
                    return emit_syntax_error_1("if", "Missing or extra expression in ~S", expr, tail);
                }
                alt = car(rest2);
                has_alt = true;
            } else if (!rest2.is_null()) {
                return emit_syntax_error_1("if", "Bad expression ~S", expr, tail);
            }

            if (!compile_expr(test_e, false)) return false;
            uint32_t jf_idx = emit_jump(OP_JUMP_IF_FALSE);
            if (!compile_expr(conseq, tail)) return false;
            uint32_t jend = 0;
            if (!tail) jend = emit_jump(OP_JUMP);
            if (!patch_jump(jf_idx)) return false;
            if (has_alt) {
                if (!compile_expr(alt, tail)) return false;
            } else {
                emit(enc0(OP_UNSPEC));
                if (tail) emit(enc0(OP_RETURN));
            }
            if (!tail && !patch_jump(jend)) return false;
            return true;
        }
        case BSyn::Begin: {
            if (arg_exprs.is_null()) {
                emit(enc0(OP_UNSPEC));
                if (tail) emit(enc0(OP_RETURN));
                return true;
            }
            if (!is_pair(arg_exprs) || scm_ilength(arg_exprs) < 0) {
                return emit_syntax_error_1("begin", "Bad expression ~S", expr, tail);
            }
            if (in_top_env()) {
                if (cdr(arg_exprs).is_null()) {
                    return compile_expr(car(arg_exprs), tail);
                }
                emit_top_begin(arg_exprs, tail);
                return true;
            }
            return compile_body(arg_exprs, tail, false);
        }
        case BSyn::SetX: {
            if (!is_pair(arg_exprs) || !is_pair(cdr(arg_exprs)) || !cdr(cdr(arg_exprs)).is_null()) {
                return emit_syntax_error_1("set!", "Missing or extra expression in ~S", expr, tail);
            }
            ScopedFlag stg(allow_top_define, false);

            SCM target = car(arg_exprs);
            SCM val_expr = car(cdr(arg_exprs));
            if (is_symbol(target)) {
                if (!compile_expr(val_expr, false)) return false;
                if (!compile_var_set(target)) return false;
                if (tail) emit(enc0(OP_RETURN));
                return true;
            }
            if (is_variable(target)) {
                if (!compile_expr(val_expr, false)) return false;
                emit(enc_u24(OP_VAR_SET, add_const(target)));
                emit(enc0(OP_UNSPEC));
                if (tail) emit(enc0(OP_RETURN));
                return true;
            }
            if (is_pair(target)) {
                SCM th = car(target);
                bool target_is_macro = false;
                if (is_macro(th) || (is_symbol(th) && is_lexical_maybe_macro(th))) {
                    target_is_macro = true;
                } else if (is_symbol(th) && !is_lexically_bound(th)) {
                    bool saw_binder = false;
                    SCM tv = v.sym2var_pure(th, eval_closure, &saw_binder);
                    if (saw_binder || (is_variable(tv) && is_macro(as_obj<VariableObj>(tv)->value))) {
                        target_is_macro = true;
                    }
                }
                if (target_is_macro) {
                    emit_reify_env();
                    emit(enc_u24(tail ? OP_TAIL_SET_DYNAMIC : OP_SET_DYNAMIC, add_const(arg_exprs)));
                    bc->has_memo_macro = true;
                    bc->compiled_memo_epoch = v.macro_memo_epoch;
                    return true;
                }
                if (scm_ilength(target) < 0) {
                    return emit_syntax_error_1("set!", "Bad target in set!: ~S", target, tail);
                }
                // SRFI-17 generalized set!: ((setter proc) arg... val)
                HandleScope hs_set(v.heap());
                Handle h_target = hs_set.create(target);
                Handle h_val = hs_set.create(val_expr);
                Handle h_tcar = hs_set.create(car(h_target.get()));
                Handle h_setter_op = hs_set.create(v.list2(RootedScm::from_rooted(v.subr_setter), h_tcar));
                Handle h_val_tail = hs_set.create(v.list1(h_val));
                Handle h_args = hs_set.create(scm_append2(cdr(h_target.get()), h_val_tail.get()));
                Handle h_setter_call = hs_set.create(v.cons(h_setter_op, h_args));
                return compile_expr(h_setter_call.get(), tail);
            }
            return emit_syntax_error_1("set!", "Bad variable in set!: ~S", target, tail);
        }
        case BSyn::And: {
            if (arg_exprs.is_null()) {
                emit(enc0(OP_TRUE));
                if (tail) emit(enc0(OP_RETURN));
                return true;
            }
            if (!is_pair(arg_exprs) || scm_ilength(arg_exprs) < 0) {
                return emit_syntax_error_1("and", "Bad expression ~S", expr, tail);
            }
            std::vector<uint32_t> exits;
            SCM cur = arg_exprs;
            while (is_pair(cur)) {
                bool is_last = cdr(cur).is_null();
                if (!compile_expr(car(cur), tail && is_last)) return false;
                if (!is_last) exits.push_back(emit_jump(OP_JUMP_IF_FALSE_KEEP));
                cur = cdr(cur);
            }
            if (tail) {
                if (!exits.empty()) {
                    for (uint32_t j : exits) if (!patch_jump(j)) return false;
                    emit(enc0(OP_RETURN));
                }
            } else {
                for (uint32_t j : exits) if (!patch_jump(j)) return false;
            }
            return true;
        }
        case BSyn::Or: {
            if (arg_exprs.is_null()) {
                emit(enc0(OP_FALSE));
                if (tail) emit(enc0(OP_RETURN));
                return true;
            }
            if (!is_pair(arg_exprs) || scm_ilength(arg_exprs) < 0) {
                return emit_syntax_error_1("or", "Bad expression ~S", expr, tail);
            }
            std::vector<uint32_t> exits;
            SCM cur = arg_exprs;
            while (is_pair(cur)) {
                bool is_last = cdr(cur).is_null();
                if (!compile_expr(car(cur), tail && is_last)) return false;
                if (!is_last) exits.push_back(emit_jump(OP_JUMP_IF_TRUE_KEEP));
                cur = cdr(cur);
            }
            if (tail) {
                if (!exits.empty()) {
                    for (uint32_t j : exits) if (!patch_jump(j)) return false;
                    emit(enc0(OP_RETURN));
                }
            } else {
                for (uint32_t j : exits) if (!patch_jump(j)) return false;
            }
            return true;
        }
        case BSyn::Cond: {
            if (arg_exprs.is_null()) {
                return emit_syntax_error_1("cond", "Missing clauses in ~S", expr, tail);
            }
            bool arrow_unbound = !is_lexically_bound(v.sym_arrow) &&
                                 !is_variable(v.sym2var_pure(v.sym_arrow, eval_closure));
            bool else_unbound = !is_lexically_bound(v.sym_else) &&
                                !is_variable(v.sym2var_pure(v.sym_else, eval_closure));
            // Validate all clauses upfront matching Guile 1.8.8 exact errors
            {
                SCM cl_it = arg_exprs;
                SCM cl_slow = cl_it;
                bool cl_step = false;
                while (is_pair(cl_it)) {
                    SCM cl = car(cl_it);
                    if (!is_pair(cl) || scm_ilength(cl) < 0) {
                        return emit_syntax_error_2("cond", "Bad cond clause ~S in ~S", cl, expr, tail);
                    }
                    if (else_unbound && car(cl) == v.sym_else) {
                        if (cdr(cl).is_null()) {
                            return emit_syntax_error_2("cond", "Bad cond clause ~S in ~S", cl, expr, tail);
                        }
                        if (!cdr(cl_it).is_null()) {
                            if (is_pair(cdr(cl_it))) {
                                return emit_syntax_error_1("cond", "Misplaced else clause in ~S", expr, tail);
                            }
                            return emit_syntax_error_1("cond", "Bad expression ~S", expr, tail);
                        }
                    } else if (arrow_unbound && is_pair(cdr(cl))) {
                        if (car(cdr(cl)) == v.sym_arrow) {
                            SCM r = cdr(cdr(cl));
                            if (r.is_null()) return emit_syntax_error_1("cond", "Missing recipient in ~S", cl, tail);
                            if (!is_pair(r)) return emit_syntax_error_1("cond", "Bad cond clause ~S", cl, tail);
                            if (!cdr(r).is_null()) return emit_syntax_error_1("cond", "Extra expression in ~S", cl, tail);
                        } else if (is_pair(cdr(cdr(cl))) && car(cdr(cdr(cl))) == v.sym_arrow) {
                            SCM r = cdr(cdr(cdr(cl)));
                            if (r.is_null()) return emit_syntax_error_1("cond", "Missing recipient in ~S", cl, tail);
                            if (!is_pair(r)) return emit_syntax_error_1("cond", "Bad cond clause ~S", cl, tail);
                            if (!cdr(r).is_null()) return emit_syntax_error_1("cond", "Extra expression in ~S", cl, tail);
                        }
                    }
                    cl_it = cdr(cl_it);
                    if (cl_step) cl_slow = cdr(cl_slow);
                    cl_step = !cl_step;
                    if (cl_it == cl_slow) {
                        return emit_syntax_error_1("cond", "Bad expression ~S", expr, tail);
                    }
                }
                if (!cl_it.is_null()) {
                    return emit_syntax_error_1("cond", "Bad expression ~S", expr, tail);
                }
            }
            std::vector<uint32_t> end_jumps;
            SCM cur = arg_exprs;
            bool saw_else = false;
            while (is_pair(cur)) {
                SCM cl = car(cur);
                SCM test_e = car(cl);
                SCM cbody = cdr(cl);
                if (else_unbound && test_e == v.sym_else) {
                    if (!compile_body(cbody, tail, false)) return false;
                    saw_else = true;
                    break;
                }
                if (arrow_unbound && is_pair(cbody)) {
                    if (car(cbody) == v.sym_arrow) {
                        if (!compile_expr(test_e, false)) return false;
                        uint16_t saved_slot = next_slot;
                        uint16_t tmp = alloc_slot();
                        emit(enc_u24(OP_LOCAL_SET, tmp));
                        emit(enc_u24(OP_LOCAL_REF, tmp));
                        uint32_t jf = emit_jump(OP_JUMP_IF_FALSE);
                        if (!compile_expr(car(cdr(cbody)), false)) return false;
                        emit(enc_u24(OP_LOCAL_REF, tmp));
                        if (!tail) emit_clear_locals(tmp, 1);
                        emit(enc_u24(tail ? OP_TAIL_CALL : OP_CALL, 1));
                        if (!tail) end_jumps.push_back(emit_jump(OP_JUMP));
                        if (!patch_jump(jf)) return false;
                        emit_clear_locals(tmp, 1);
                        next_slot = saved_slot;
                        cur = cdr(cur);
                        continue;
                    }
                    if (is_pair(cdr(cbody)) && car(cdr(cbody)) == v.sym_arrow) {
                        // SRFI-61: (generator guard => receiver)
                        SCM guard_e = car(cbody);
                        SCM recv_e = car(cdr(cdr(cbody)));
                        if (!compile_expr(test_e, false)) return false;
                        uint16_t saved_slot = next_slot;
                        uint16_t tmp = alloc_slot();
                        emit(enc_u24(OP_LOCAL_SET, tmp));
                        if (!compile_expr(guard_e, false)) return false;
                        emit(enc_u24(OP_LOCAL_REF, tmp));
                        emit(enc_ab(OP_CALL_VALUES, 0, 0));
                        uint32_t jf = emit_jump(OP_JUMP_IF_FALSE);
                        if (!compile_expr(recv_e, false)) return false;
                        emit(enc_u24(OP_LOCAL_REF, tmp));
                        if (!tail) emit_clear_locals(tmp, 1);
                        emit(enc_ab(OP_CALL_VALUES, tail ? 1 : 0, 0));
                        if (!tail) end_jumps.push_back(emit_jump(OP_JUMP));
                        if (!patch_jump(jf)) return false;
                        emit_clear_locals(tmp, 1);
                        next_slot = saved_slot;
                        cur = cdr(cur);
                        continue;
                    }
                }
                if (cbody.is_null()) {
                    if (!compile_expr(test_e, false)) return false;
                    end_jumps.push_back(emit_jump(OP_JUMP_IF_TRUE_KEEP));
                } else {
                    if (!compile_expr(test_e, false)) return false;
                    uint32_t jf = emit_jump(OP_JUMP_IF_FALSE);
                    if (!compile_body(cbody, tail, false)) return false;
                    if (!tail) end_jumps.push_back(emit_jump(OP_JUMP));
                    if (!patch_jump(jf)) return false;
                }
                cur = cdr(cur);
            }
            if (!saw_else) {
                emit(enc0(OP_UNSPEC));
                if (tail) emit(enc0(OP_RETURN));
            }
            for (uint32_t j : end_jumps) {
                if (!patch_jump(j)) return false;
            }
            if (tail && !end_jumps.empty()) emit(enc0(OP_RETURN));
            return true;
        }
        case BSyn::Lambda: {
            if (arg_exprs.is_null()) {
                return emit_syntax_error_1("lambda", "Missing expression in ~S", expr, tail);
            }
            if (!is_pair(arg_exprs)) {
                return emit_syntax_error_1("lambda", "Bad expression ~S", expr, tail);
            }
            SCM formals = car(arg_exprs);
            SCM lbody = cdr(arg_exprs);
            if (lbody.is_null()) {
                return emit_syntax_error_1("lambda", "Missing expression in ~S", expr, tail);
            }
            if (!is_pair(lbody) || scm_ilength(lbody) < 0) {
                return emit_syntax_error_1("lambda", "Bad expression ~S", expr, tail);
            }
            {
                std::vector<SCM> f_params;
                bool f_has_rest = false;
                SCM bad_f = SCM_BOOL_F;
                FormalsErr ferr = parse_lambda_formals(formals, f_params, f_has_rest, &bad_f);
                if (ferr == FormalsErr::BadFormals || ferr == FormalsErr::TooMany) {
                    return emit_syntax_error_1("lambda", "Bad formals in ~S", expr, tail);
                }
                if (ferr == FormalsErr::BadFormal) {
                    return emit_syntax_error_2("lambda", "Bad formal ~S in ~S", bad_f, expr, tail);
                }
                if (ferr == FormalsErr::DuplicateFormal) {
                    return emit_syntax_error_2("lambda", "Duplicate formal ~S in ~S", bad_f, expr, tail);
                }
            }
            // Top-level lambda with no lexical locals/outer bindings: create lazy ClosureObj
            // (compiled on first call, matching Guile 1.8.8 forward-macro semantics & fast boot!)
            if (is_top_thunk && parent == nullptr && locals.empty() && (!outer_env || outer_env->empty())) {
                uint32_t cidx = add_const(arg_exprs);
                emit(enc_u24(OP_MAKE_LAZY_CLOSURE, cidx));
                if (tail) emit(enc0(OP_RETURN));
                return true;
            }
            auto* child_bc = compile_lambda_proto(formals, lbody, this);
            if (!child_bc) { failed = true; return false; }
            uint32_t cidx = add_const(SCM::from_obj(child_bc));
            emit(enc_u24(OP_MAKE_CLOSURE, cidx));
            if (tail) emit(enc0(OP_RETURN));
            return true;
        }
        case BSyn::Let: {
            if (!is_pair(arg_exprs) || !is_pair(cdr(arg_exprs))) {
                return emit_syntax_error_1("let", "Missing expression in ~S", expr, tail);
            }

            SCM first = car(arg_exprs);
            SCM body = cdr(arg_exprs);
            if (is_symbol(first)) {
                // Named let!
                SCM loop_sym = first;
                if (!is_pair(body) || !is_pair(cdr(body))) {
                    return emit_syntax_error_1("let", "Missing expression in ~S", expr, tail);
                }
                SCM bindings = car(body);
                body = cdr(body);
                if (!bindings.is_null() && !is_pair(bindings)) {
                    return emit_syntax_error_1("let", "Bad bindings in ~S", expr, tail);
                }
                std::vector<SCM> names;
                std::vector<SCM> inits;
                SCM b = bindings;
                while (is_pair(b)) {
                    SCM e = car(b);
                    if (!is_pair(e) || !is_pair(cdr(e)) || !cdr(cdr(e)).is_null()) {
                        return emit_syntax_error_2("let", "Bad binding ~S in ~S", e, expr, tail);
                    }
                    if (!is_symbol(car(e))) {
                        return emit_syntax_error_2("let", "Bad variable ~S in ~S", car(e), expr, tail);
                    }
                    for (SCM s : names) {
                        if (s == car(e)) return emit_syntax_error_2("let", "Duplicate binding ~S in ~S", car(e), expr, tail);
                    }
                    names.push_back(car(e));
                    inits.push_back(car(cdr(e)));
                    b = cdr(b);
                }
                if (!b.is_null()) {
                    return emit_syntax_error_1("let", "Bad bindings in ~S", expr, tail);
                }

                // If any parameter shadows `loop_sym`, the loop name is unreachable in `body` (R5RS):
                // compile directly as a plain non-recursive `let`!
                if (vec_has(names, loop_sym)) {
                    for (SCM init_e : inits) {
                        if (!compile_expr(init_e, false)) return false;
                    }
                    ScopeGuard sg(*this);
                    size_t saved_locals = sg.saved_locals;
                    uint16_t saved_slot = sg.saved_slot;
                    std::vector<uint16_t> pslots;
                    pslots.reserve(names.size());
                    for (size_t i = 0; i < names.size(); ++i) {
                        SCM nm = names[i];
                        uint16_t sl = alloc_slot();
                        pslots.push_back(sl);
                        bool boxed = box_all_locals || vec_has(mutated_syms, nm);
                        bool maybe_mac = expr_may_produce_macro(inits[i]);
                        locals.push_back(LocalVar::make_slot(nm, sl, boxed, false, SCM_BOOL_F, maybe_mac));
                    }
                    for (size_t i = names.size(); i > 0; --i) {
                        emit(enc_u24(OP_LOCAL_SET, pslots[i - 1]));
                        if (locals[saved_locals + i - 1].boxed) {
                            emit(enc_u24(OP_BOX_INIT, pslots[i - 1]));
                        }
                    }
                    bool ok = compile_body(body, tail);
                    if (ok && !tail && !pslots.empty()) {
                        emit_clear_locals(saved_slot, static_cast<uint16_t>(pslots.size()));
                    }
                    return ok;
                }

                // Check if we can compile as ZERO-OVERHEAD INLINE LOOP!
                if (can_inline_named_let(loop_sym, names, body, true)) {
                    bc->has_loop = true;
                    // Evaluate all inits in outer scope
                    for (SCM init_e : inits) {
                        if (!compile_expr(init_e, false)) return false;
                    }
                    ScopeGuard sg(*this);
                    size_t saved_locals = sg.saved_locals;
                    uint16_t saved_slot = sg.saved_slot;
                    std::vector<uint16_t> pslots;
                    pslots.reserve(names.size());
                    std::vector<bool> step_maybe_mac(names.size(), false);
                    std::function<void(SCM, int)> scan_loop_steps = [&](SCM e, int depth) {
                        if (depth > 256) {
                            std::fill(step_maybe_mac.begin(), step_maybe_mac.end(), true);
                            return;
                        }
                        if (!is_pair(e)) return;
                        if (car(e) == loop_sym) {
                            size_t idx = 0;
                            SCM a = cdr(e);
                            SCM a_slow = a;
                            bool a_step = false;
                            while (is_pair(a) && idx < names.size()) {
                                if (expr_may_produce_macro(car(a))) step_maybe_mac[idx] = true;
                                scan_loop_steps(car(a), depth + 1);
                                a = cdr(a);
                                ++idx;
                                if (a_step) a_slow = cdr(a_slow);
                                a_step = !a_step;
                                if (a == a_slow) {
                                    std::fill(step_maybe_mac.begin(), step_maybe_mac.end(), true);
                                    return;
                                }
                            }
                            return;
                        }
                        SCM p = e;
                        SCM p_slow = p;
                        bool p_step = false;
                        while (is_pair(p)) {
                            scan_loop_steps(car(p), depth + 1);
                            p = cdr(p);
                            if (p_step) p_slow = cdr(p_slow);
                            p_step = !p_step;
                            if (p == p_slow) {
                                std::fill(step_maybe_mac.begin(), step_maybe_mac.end(), true);
                                return;
                            }
                        }
                    };
                    scan_loop_steps(body, 0);
                    for (size_t i = 0; i < names.size(); ++i) {
                        SCM nm = names[i];
                        uint16_t sl = alloc_slot();
                        pslots.push_back(sl);
                        bool boxed = box_all_locals || vec_has(mutated_syms, nm);
                        bool maybe_mac = expr_may_produce_macro(inits[i]) || step_maybe_mac[i];
                        locals.push_back(LocalVar::make_slot(nm, sl, boxed, false, SCM_BOOL_F, maybe_mac));
                    }
                    // Pop init values into slots in reverse order
                    for (size_t i = names.size(); i > 0; --i) {
                        emit(enc_u24(OP_LOCAL_SET, pslots[i - 1]));
                        if (locals[saved_locals + i - 1].boxed) {
                            emit(enc_u24(OP_BOX_INIT, pslots[i - 1]));
                        }
                    }
                    uint32_t loop_start = static_cast<uint32_t>(bc->code.size());
                    int lid = static_cast<int>(loops.size());
                    loops.push_back({loop_sym, loop_start, pslots});
                    locals.push_back(LocalVar::make_loop(loop_sym, lid));

                    bool ok = compile_body(body, tail);
                    if (ok && !tail && !pslots.empty()) {
                        emit_clear_locals(saved_slot, static_cast<uint16_t>(pslots.size()));
                    }
                    return ok;
                }

                // General named let: desugar using unshadowable builtin macros!
                HandleScope hs_nlet(v.heap());
                Handle h_loop_sym = hs_nlet.create(loop_sym);
                Handle h_body = hs_nlet.create(body);
                ScmRootVec r_names(v.heap());
                r_names.take_from(std::move(names));
                ScmRootVec r_inits(v.heap());
                r_inits.take_from(std::move(inits));
                Handle h_formals = hs_nlet.create(v.list_n(r_names));
                Handle h_lam_tail = hs_nlet.create(v.cons(h_formals, h_body));
                Handle h_lam = hs_nlet.create(v.cons(RootedScm::from_rooted(v.builtin_lambda_macro), h_lam_tail));
                Handle h_bind = hs_nlet.create(v.list2(h_loop_sym, h_lam));
                Handle h_binds = hs_nlet.create(v.list1(h_bind));
                Handle h_lr = hs_nlet.create(v.list3(RootedScm::from_rooted(v.builtin_letrec_macro), h_binds, h_loop_sym));
                Handle h_init_list = hs_nlet.create(v.list_n(r_inits));
                Handle h_call_form = hs_nlet.create(v.cons(h_lr, h_init_list));
                return compile_expr(h_call_form.get(), tail);
            }
            // Regular let
            if (!first.is_null() && !is_pair(first)) {
                return emit_syntax_error_1("let", "Bad bindings in ~S", expr, tail);
            }
            std::vector<SCM> names, inits;
            SCM b = first;
            while (is_pair(b)) {
                SCM e = car(b);
                if (!is_pair(e) || !is_pair(cdr(e)) || !cdr(cdr(e)).is_null()) {
                    return emit_syntax_error_2("let", "Bad binding ~S in ~S", e, expr, tail);
                }
                if (!is_symbol(car(e))) {
                    return emit_syntax_error_2("let", "Bad variable ~S in ~S", car(e), expr, tail);
                }
                for (SCM s : names) {
                    if (s == car(e)) return emit_syntax_error_2("let", "Duplicate binding ~S in ~S", car(e), expr, tail);
                }
                names.push_back(car(e));
                inits.push_back(car(cdr(e)));
                b = cdr(b);
            }
            if (!b.is_null()) {
                return emit_syntax_error_1("let", "Bad bindings in ~S", expr, tail);
            }
            for (SCM init_e : inits) {
                if (!compile_expr(init_e, false)) return false;
            }
            ScopeGuard sg(*this);
            size_t saved_locals = sg.saved_locals;
            uint16_t saved_slot = sg.saved_slot;
            std::vector<uint16_t> slots;
            for (size_t i = 0; i < names.size(); ++i) {
                SCM nm = names[i];
                uint16_t sl = alloc_slot();
                slots.push_back(sl);
                bool boxed = box_all_locals || vec_has(mutated_syms, nm);
                bool maybe_mac = expr_may_produce_macro(inits[i]);
                locals.push_back(LocalVar::make_slot(nm, sl, boxed, false, SCM_BOOL_F, maybe_mac));
            }
            for (size_t i = names.size(); i > 0; --i) {
                emit(enc_u24(OP_LOCAL_SET, slots[i - 1]));
                if (locals[saved_locals + i - 1].boxed) {
                    emit(enc_u24(OP_BOX_INIT, slots[i - 1]));
                }
            }
            bool ok = compile_body(body, tail);
            if (ok && !tail && !slots.empty()) {
                emit_clear_locals(saved_slot, static_cast<uint16_t>(slots.size()));
            }
            return ok;
        }
        case BSyn::LetStar: {
            if (!is_pair(arg_exprs) || !is_pair(cdr(arg_exprs))) {
                return emit_syntax_error_1("let*", "Missing expression in ~S", expr, tail);
            }

            SCM bindings = car(arg_exprs);
            SCM body = cdr(arg_exprs);
            if (!bindings.is_null() && !is_pair(bindings)) {
                return emit_syntax_error_1("let*", "Bad bindings in ~S", expr, tail);
            }
            // Validate all bindings upfront (duplicates allowed in let*)
            {
                SCM vb = bindings;
                SCM vb_slow = vb;
                bool vb_step = false;
                while (is_pair(vb)) {
                    SCM e = car(vb);
                    if (!is_pair(e) || !is_pair(cdr(e)) || !cdr(cdr(e)).is_null()) {
                        return emit_syntax_error_2("let*", "Bad binding ~S in ~S", e, expr, tail);
                    }
                    if (!is_symbol(car(e))) {
                        return emit_syntax_error_2("let*", "Bad variable ~S in ~S", car(e), expr, tail);
                    }
                    vb = cdr(vb);
                    if (vb_step) vb_slow = cdr(vb_slow);
                    vb_step = !vb_step;
                    if (vb == vb_slow) {
                        return emit_syntax_error_1("let*", "Bad bindings in ~S", expr, tail);
                    }
                }
                if (!vb.is_null()) {
                    return emit_syntax_error_1("let*", "Bad bindings in ~S", expr, tail);
                }
            }
            ScopeGuard sg(*this);
            uint16_t saved_slot = sg.saved_slot;
            SCM b = bindings;
            while (is_pair(b)) {
                SCM e = car(b);
                SCM init_e = car(cdr(e));
                if (!compile_expr(init_e, false)) return false;
                SCM nm = car(e);
                uint16_t sl = alloc_slot();
                bool boxed = box_all_locals || vec_has(mutated_syms, nm);
                bool maybe_mac = expr_may_produce_macro(init_e);
                locals.push_back(LocalVar::make_slot(nm, sl, boxed, false, SCM_BOOL_F, maybe_mac));
                emit(enc_u24(OP_LOCAL_SET, sl));
                if (boxed) emit(enc_u24(OP_BOX_INIT, sl));
                b = cdr(b);
            }
            bool ok = compile_body(body, tail);
            if (ok && !tail && next_slot > saved_slot) {
                emit_clear_locals(saved_slot, static_cast<uint16_t>(next_slot - saved_slot));
            }
            return ok;
        }
        case BSyn::Letrec: {
            if (!is_pair(arg_exprs) || !is_pair(cdr(arg_exprs))) {
                return emit_syntax_error_1("letrec", "Missing expression in ~S", expr, tail);
            }

            SCM bindings = car(arg_exprs);
            SCM body = cdr(arg_exprs);
            if (!bindings.is_null() && !is_pair(bindings)) {
                return emit_syntax_error_1("letrec", "Bad bindings in ~S", expr, tail);
            }
            std::vector<SCM> names, inits;
            SCM b = bindings;
            while (is_pair(b)) {
                SCM e = car(b);
                if (!is_pair(e) || !is_pair(cdr(e)) || !cdr(cdr(e)).is_null()) {
                    return emit_syntax_error_2("letrec", "Bad binding ~S in ~S", e, expr, tail);
                }
                if (!is_symbol(car(e))) {
                    return emit_syntax_error_2("letrec", "Bad variable ~S in ~S", car(e), expr, tail);
                }
                for (SCM s : names) {
                    if (s == car(e)) return emit_syntax_error_2("letrec", "Duplicate binding ~S in ~S", car(e), expr, tail);
                }
                names.push_back(car(e));
                inits.push_back(car(cdr(e)));
                b = cdr(b);
            }
            if (!b.is_null()) {
                return emit_syntax_error_1("letrec", "Bad bindings in ~S", expr, tail);
            }
            bool all_lambdas = !names.empty();
            for (SCM init_e : inits) {
                if (!is_pair(init_e) ||
                    !(is_symbol(car(init_e)) || is_macro(car(init_e))) ||
                    (is_symbol(car(init_e)) && vec_has(names, car(init_e))) ||
                    resolve_bsyn(car(init_e)) != BSyn::Lambda ||
                    !FnCompiler::valid_lambda_formals_and_body(cdr(init_e))) {
                    all_lambdas = false;
                    break;
                }
            }
            size_t saved_locals = locals.size();
            uint16_t saved_slot = next_slot;
            std::vector<uint16_t> slots;
            std::vector<BytecodeObj*> prealloc_bcs(names.size(), nullptr);
            ScmRootVec prealloc_roots(vm().heap());
            auto letrec_scope_exposes_binding = [&](SCM target_nm, uint32_t target_mask) -> bool {
                // If ANY closure escapes this letrec's scope (either a sibling lambda outside
                // `target_nm`'s call-only argument slots, or `target_nm` itself in non-operator
                // position), external code can mutate `target_nm` via
                // `(local-eval '(set! nm ...) (procedure-environment ...))`, breaking call-only!
                EscapeAnalysisResult br;
                EscapeAnalyzer ea = make_escape_analyzer();
                std::vector<SCM> sc;
                sc.reserve(locals.size() + names.size());
                for (const auto& lv : locals) if (lv.sym != target_nm) sc.push_back(lv.sym);
                for (SCM n : names) if (n != target_nm) sc.push_back(n);
                ea.prescan_body(body, false, sc, br, target_nm, target_mask);
                if (br.has_escaping_lambda) return true;
                // Also prescan every letrec lambda init body: any escaping inner lambda
                // inside a sibling or self init exposes `target_nm`'s binding cell via
                // `procedure-environment` + `local-eval '(set! nm ...)`!
                for (size_t j = 0; j < inits.size(); ++j) {
                    if (is_pair(inits[j]) && is_pair(cdr(inits[j]))) {
                        SCM fml = car(cdr(inits[j]));
                        SCM ibody = cdr(cdr(inits[j]));
                        std::vector<SCM> isc = sc;
                        EscapeAnalyzer::push_formals_to(fml, isc);
                        EscapeAnalysisResult ir;
                        ea.prescan_body(ibody, false, isc, ir, target_nm, target_mask);
                        if (ir.has_escaping_lambda) return true;
                    }
                }
                std::function<bool(SCM, const std::vector<SCM>&, bool, int)> sym_escapes =
                    [&](SCM e, const std::vector<SCM>& lsc, bool is_op, int depth) -> bool {
                        if (depth > 128) return true;
                        if (e == target_nm) return !is_op && !vec_has(lsc, target_nm);
                        if (is_vector(e)) {
                            for (SCM el : as_obj<VectorObj>(e)->elts) {
                                if (sym_escapes(el, lsc, false, depth + 1)) return true;
                            }
                            return false;
                        }
                        if (!is_pair(e)) return false;
                        auto walk_list = [&](SCM lst, const std::vector<SCM>& wsc, auto&& fn) -> bool {
                            SCM cur = lst, slow = lst;
                            bool step = false;
                            while (is_pair(cur)) {
                                if (fn(car(cur), wsc)) return true;
                                cur = cdr(cur);
                                if (step) slow = cdr(slow);
                                step = !step;
                                if (cur == slow) return true;
                            }
                            return false;
                        };
                        SCM hd = car(e);
                        if (hd == target_nm && !vec_has(lsc, target_nm)) {
                            return walk_list(cdr(e), lsc, [&](SCM arg, const std::vector<SCM>& wsc) {
                                return sym_escapes(arg, wsc, false, depth + 1);
                            });
                        }
                        BSyn bs = resolve_bsyn_with_scope(hd, lsc);
                        if (bs == BSyn::Quote) return false;
                        if (bs == BSyn::Quasiquote) return true; // conservative: unquotes/vectors may escape target_nm
                        if (bs == BSyn::Lambda && is_pair(cdr(e))) {
                            auto nsc = lsc;
                            EscapeAnalyzer::push_formals_to(car(cdr(e)), nsc);
                            if (vec_has(nsc, target_nm)) return false;
                            return walk_list(cdr(cdr(e)), nsc, [&](SCM b_e, const std::vector<SCM>& wsc) {
                                return sym_escapes(b_e, wsc, false, depth + 1);
                            });
                        }
                        if ((bs == BSyn::Let || bs == BSyn::LetStar || bs == BSyn::Letrec || bs == BSyn::Do) && is_pair(cdr(e))) {
                            SCM rest_e = cdr(e);
                            auto nsc = lsc;
                            if (bs == BSyn::Let && is_symbol(car(rest_e)) && is_pair(cdr(rest_e))) {
                                nsc.push_back(car(rest_e));
                                rest_e = cdr(rest_e);
                            }
                            SCM specs = car(rest_e);
                            SCM b_rest = cdr(rest_e);
                            if (bs == BSyn::Letrec) {
                                if (walk_list(specs, lsc, [&](SCM sp, const std::vector<SCM>&) {
                                    if (is_pair(sp) && is_symbol(car(sp))) nsc.push_back(car(sp));
                                    return false;
                                })) return true;
                                if (walk_list(specs, nsc, [&](SCM sp, const std::vector<SCM>& wsc) {
                                    return is_pair(sp) && is_pair(cdr(sp)) && sym_escapes(car(cdr(sp)), wsc, false, depth + 1);
                                })) return true;
                            } else if (bs == BSyn::LetStar) {
                                SCM sp = specs, sp_slow = sp;
                                bool sp_step = false;
                                while (is_pair(sp)) {
                                    SCM entry = car(sp);
                                    if (is_pair(entry) && is_pair(cdr(entry)) && sym_escapes(car(cdr(entry)), nsc, false, depth + 1)) {
                                        return true;
                                    }
                                    if (is_pair(entry) && is_symbol(car(entry))) nsc.push_back(car(entry));
                                    sp = cdr(sp);
                                    if (sp_step) sp_slow = cdr(sp_slow);
                                    sp_step = !sp_step;
                                    if (sp == sp_slow) return true;
                                }
                            } else {
                                if (walk_list(specs, lsc, [&](SCM sp, const std::vector<SCM>& wsc) {
                                    if (is_pair(sp) && is_pair(cdr(sp)) && sym_escapes(car(cdr(sp)), wsc, false, depth + 1)) return true;
                                    if (is_pair(sp) && is_symbol(car(sp))) nsc.push_back(car(sp));
                                    return false;
                                })) return true;
                                if (bs == BSyn::Do) {
                                    if (walk_list(specs, nsc, [&](SCM sp, const std::vector<SCM>& wsc) {
                                        return is_pair(sp) && is_pair(cdr(sp)) && is_pair(cdr(cdr(sp))) &&
                                               sym_escapes(car(cdr(cdr(sp))), wsc, false, depth + 1);
                                    })) return true;
                                }
                            }
                            return walk_list(b_rest, nsc, [&](SCM b_e, const std::vector<SCM>& wsc) {
                                return sym_escapes(b_e, wsc, false, depth + 1);
                            });
                        }
                        return walk_list(e, lsc, [&](SCM el, const std::vector<SCM>& wsc) {
                            return sym_escapes(el, wsc, false, depth + 1);
                        });
                    };
                std::vector<SCM> init_sc;
                for (SCM n2 : names) {
                    if (n2 != target_nm) init_sc.push_back(n2);
                }
                for (SCM b2 = body; is_pair(b2); b2 = cdr(b2)) {
                    if (sym_escapes(car(b2), init_sc, false, 0)) return true;
                }
                for (SCM ini : inits) {
                    if (sym_escapes(ini, init_sc, false, 0)) return true;
                }
                return false;
            };
            for (size_t i = 0; i < names.size(); ++i) {
                SCM nm = names[i];
                uint16_t sl = alloc_slot();
                slots.push_back(sl);
                // Always box letrec bindings so mutual recursion & internal defines always share live cells!
                bool boxed = true;
                SCM kbc = SCM_BOOL_F;
                if (all_lambdas && !vec_has(mutated_syms, nm)) {
                    SCM arg_e = cdr(inits[i]);
                    uint32_t co_mask = compute_call_only_mask(nm, car(arg_e), cdr(arg_e));
                    if (co_mask != 0 && !letrec_scope_exposes_binding(nm, co_mask)) {
                        prealloc_bcs[i] = vm().heap().alloc<BytecodeObj>();
                        prealloc_bcs[i]->call_only_arg_mask = co_mask;
                        kbc = SCM::from_obj(prealloc_bcs[i]);
                        prealloc_roots.push_back(kbc);
                    }
                }
                bool maybe_mac = !all_lambdas && expr_may_produce_macro(inits[i]);
                locals.push_back(LocalVar::make_slot(nm, sl, boxed, true, kbc, maybe_mac));
                emit(enc_u24(OP_BOX_NEW_UNDEF, sl));
            }
            // Evaluate ALL inits before assigning (R5RS / Petrofsky safe!)
            for (size_t i = 0; i < inits.size(); ++i) {
                if (prealloc_bcs[i]) {
                    SCM arg_e = cdr(inits[i]);
                    auto* child_bc = compile_lambda_proto(car(arg_e), cdr(arg_e), this,
                                                          SCM_BOOL_F, nullptr, prealloc_bcs[i]);
                    if (!child_bc) { failed = true; return false; }
                    uint32_t cidx = add_const(SCM::from_obj(child_bc));
                    emit(enc_u24(OP_MAKE_CLOSURE, cidx));
                } else {
                    if (!compile_expr(inits[i], false)) return false;
                }
            }
            for (size_t i = names.size(); i > 0; --i) {
                if (locals[saved_locals + i - 1].boxed) emit(enc_u24(OP_BOX_SET, slots[i - 1]));
                else emit(enc_u24(OP_LOCAL_SET, slots[i - 1]));
            }
            // After init, check_undef is no longer needed in body
            for (size_t i = 0; i < names.size(); ++i) {
                locals[saved_locals + i].check_undef = false;
            }
            bool ok = compile_body(body, tail);
            if (ok && !tail && !slots.empty()) {
                emit_clear_locals(saved_slot, static_cast<uint16_t>(slots.size()));
            }
            locals.resize(saved_locals);
            next_slot = saved_slot;
            return ok;
        }
        case BSyn::Case: {
            if (arg_exprs.is_null()) return emit_syntax_error_1("case", "Missing clauses in ~S", expr, tail);
            if (!is_pair(arg_exprs)) return emit_syntax_error_1("case", "Bad expression ~S", expr, tail);
            SCM clauses = cdr(arg_exprs);
            if (clauses.is_null()) return emit_syntax_error_1("case", "Missing clauses in ~S", expr, tail);
            if (!is_pair(clauses)) return emit_syntax_error_1("case", "Bad expression ~S", expr, tail);
            bool else_unbound = !is_lexically_bound(v.sym_else) &&
                                !is_variable(v.sym2var_pure(v.sym_else, eval_closure));
            // Validate all clauses upfront before compiling key
            {
                std::unordered_set<uint64_t> seen_imm;
                std::vector<SCM> seen_heap;
                SCM vc = clauses;
                SCM vc_slow = vc;
                bool vc_step = false;
                while (is_pair(vc)) {
                    SCM cl = car(vc);
                    if (!is_pair(cl) || !is_pair(cdr(cl)) || scm_ilength(cl) < 0) {
                        return emit_syntax_error_2("case", "Bad case clause ~S in ~S", cl, expr, tail);
                    }
                    SCM labels = car(cl);
                    if (else_unbound && labels == v.sym_else) {
                        if (!cdr(vc).is_null()) {
                            if (is_pair(cdr(vc))) return emit_syntax_error_1("case", "Misplaced else clause in ~S", expr, tail);
                            return emit_syntax_error_1("case", "Bad expression ~S", expr, tail);
                        }
                    } else {
                        if (scm_ilength(labels) < 0) {
                            return emit_syntax_error_2("case", "Bad case labels ~S in ~S", labels, expr, tail);
                        }
                        for (SCM lc = labels; is_pair(lc); lc = cdr(lc)) {
                            SCM d = car(lc);
                            if (!d.is_heap() || is_symbol(d)) {
                                if (!seen_imm.insert(d.bits).second) {
                                    return emit_syntax_error_2("case", "Duplicate case label ~S in ~S", d, expr, tail);
                                }
                            } else {
                                for (SCM prev : seen_heap) {
                                    if (scm_eqv(prev, d)) {
                                        return emit_syntax_error_2("case", "Duplicate case label ~S in ~S", d, expr, tail);
                                    }
                                }
                                seen_heap.push_back(d);
                            }
                        }
                    }
                    vc = cdr(vc);
                    if (vc_step) vc_slow = cdr(vc_slow);
                    vc_step = !vc_step;
                    if (vc == vc_slow) return emit_syntax_error_1("case", "Bad expression ~S", expr, tail);
                }
                if (!vc.is_null()) return emit_syntax_error_1("case", "Bad expression ~S", expr, tail);
            }
            if (!compile_expr(car(arg_exprs), false)) return false;
            uint16_t saved_slot = next_slot;
            uint16_t kslot = alloc_slot();
            emit(enc_u24(OP_LOCAL_SET, kslot));
            std::vector<uint32_t> end_jumps;
            SCM cur = clauses;
            bool saw_else = false;
            while (is_pair(cur)) {
                SCM cl = car(cur);
                SCM datums = car(cl);
                SCM cbody = cdr(cl);
                if (else_unbound && datums == v.sym_else) {
                    if (!compile_body(cbody, tail, false)) return false;
                    saw_else = true;
                    break;
                }
                int64_t dlen = scm_ilength(datums);
                if (dlen == 0) {
                    cur = cdr(cur);
                    continue;
                }
                bool all_eq_safe = (dlen >= 1 && dlen <= 8);
                if (all_eq_safe) {
                    SCM dc = datums;
                    while (is_pair(dc)) {
                        SCM d = car(dc);
                        if (!is_symbol(d) && d.is_heap()) { all_eq_safe = false; break; }
                        dc = cdr(dc);
                    }
                }
                uint32_t jf = 0;
                if (all_eq_safe && dlen == 1) {
                    emit(enc_u24(OP_LOCAL_REF, kslot));
                    emit(enc_u24(OP_CONST, add_const(car(datums))));
                    emit(enc0(OP_PRIM_EQ));
                    jf = emit_jump(OP_JUMP_IF_FALSE);
                } else if (all_eq_safe) {
                    std::vector<uint32_t> hit_jumps;
                    hit_jumps.reserve(static_cast<size_t>(dlen - 1));
                    SCM dc = datums;
                    while (is_pair(dc)) {
                        emit(enc_u24(OP_LOCAL_REF, kslot));
                        emit(enc_u24(OP_CONST, add_const(car(dc))));
                        emit(enc0(OP_PRIM_EQ));
                        if (is_pair(cdr(dc))) {
                            hit_jumps.push_back(emit_jump(OP_JUMP_IF_TRUE));
                        } else {
                            jf = emit_jump(OP_JUMP_IF_FALSE);
                        }
                        dc = cdr(dc);
                    }
                    for (uint32_t hj : hit_jumps) {
                        if (!patch_jump(hj)) return false;
                    }
                } else {
                    SCM datums_snap = scm_list_copy(datums);
                    emit(enc_u24(OP_LOCAL_REF, kslot));
                    emit(enc_u24(OP_CONST, add_const(datums_snap)));
                    emit(enc0(OP_PRIM_MEMV));
                    jf = emit_jump(OP_JUMP_IF_FALSE);
                }
                if (!compile_body(cbody, tail, false)) return false;
                if (!tail) end_jumps.push_back(emit_jump(OP_JUMP));
                if (!patch_jump(jf)) return false;
                cur = cdr(cur);
            }
            if (!saw_else) {
                emit(enc0(OP_UNSPEC));
                if (tail) emit(enc0(OP_RETURN));
            }
            for (uint32_t j : end_jumps) {
                if (!patch_jump(j)) return false;
            }
            if (!tail) {
                emit_clear_locals(kslot, 1);
            }
            next_slot = saved_slot;
            return true;
        }
        case BSyn::Do: {
            if (!is_pair(arg_exprs) || !is_pair(cdr(arg_exprs)) || scm_ilength(arg_exprs) < 0) {
                return emit_syntax_error_1("do", "Bad do form: ~S", expr, tail);
            }
            ScopedFlag dtg(allow_top_define, false);
            SCM var_specs = car(arg_exprs);
            SCM test_clause = car(cdr(arg_exprs));
            SCM cmds = cdr(cdr(arg_exprs));
            if (!is_pair(test_clause) || scm_ilength(test_clause) < 0) {
                return emit_syntax_error_1("do", "Bad do test clause: ~S", expr, tail);
            }
            std::vector<SCM> names, inits, steps;
            SCM vs = var_specs;
            while (is_pair(vs)) {
                SCM sp = car(vs);
                if (!is_pair(sp) || !is_symbol(car(sp)) || !is_pair(cdr(sp))) {
                    return emit_syntax_error_1("do", "Bad do variable spec: ~S", sp, tail);
                }
                SCM nm = car(sp);
                for (SCM s : names) {
                    if (s == nm) return emit_syntax_error_1("do", "Duplicate do variable: ~S", nm, tail);
                }
                SCM init_e = car(cdr(sp));
                SCM step_rest = cdr(cdr(sp));
                SCM step_e = nm;
                if (is_pair(step_rest)) {
                    if (!cdr(step_rest).is_null()) {
                        return emit_syntax_error_1("do", "Bad do variable spec: ~S", sp, tail);
                    }
                    step_e = car(step_rest);
                    if (step_e == nm) {
                        // Match Guile 1.8.8 unmemoization: reduce redundant (var init var) -> (var init)
                        HandleScope hs_do(v.heap());
                        Handle h_cd = hs_do.create(cdr(sp));
                        set_cdr(h_cd, SCM_EOL_R);
                    }
                } else if (!step_rest.is_null()) {
                    return emit_syntax_error_1("do", "Bad do variable spec: ~S", sp, tail);
                }
                names.push_back(nm);
                inits.push_back(init_e);
                steps.push_back(step_e);
                vs = cdr(vs);
            }
            if (!vs.is_null()) {
                return emit_syntax_error_1("do", "Bad do form: ~S", expr, tail);
            }
            bc->has_loop = true;
            for (SCM ie : inits) {
                if (!compile_expr(ie, false)) return false;
            }
            size_t saved_locals = locals.size();
            uint16_t saved_slot = next_slot;
            std::vector<uint16_t> pslots;
            pslots.reserve(names.size());
            for (size_t i = 0; i < names.size(); ++i) {
                SCM nm = names[i];
                uint16_t sl = alloc_slot();
                pslots.push_back(sl);
                bool boxed = box_all_locals || vec_has(mutated_syms, nm) || vec_has(captured_syms, nm);
                bool maybe_mac = expr_may_produce_macro(inits[i]) ||
                                 (steps[i] != nm && expr_may_produce_macro(steps[i]));
                locals.push_back(LocalVar::make_slot(nm, sl, boxed, false, SCM_BOOL_F, maybe_mac));
            }
            for (size_t i = names.size(); i > 0; --i) {
                emit(enc_u24(OP_LOCAL_SET, pslots[i - 1]));
                if (locals[saved_locals + i - 1].boxed) emit(enc_u24(OP_BOX_INIT, pslots[i - 1]));
            }
            uint32_t loop_start = static_cast<uint32_t>(bc->code.size());
            if (!compile_expr(car(test_clause), false)) return false;
            uint32_t jf = emit_jump(OP_JUMP_IF_FALSE);
            SCM res_exprs = cdr(test_clause);
            if (res_exprs.is_null()) {
                emit(enc0(OP_UNSPEC));
                if (tail) emit(enc0(OP_RETURN));
            } else {
                if (!compile_body(res_exprs, tail, /*allow_internal_defines=*/false)) return false;
            }
            uint32_t jend = 0;
            if (!tail) jend = emit_jump(OP_JUMP);
            if (!patch_jump(jf)) return false;
            SCM c = cmds;
            while (is_pair(c)) {
                if (!compile_expr(car(c), false)) return false;
                emit(enc0(OP_POP));
                c = cdr(c);
            }
            for (SCM se : steps) {
                if (!compile_expr(se, false)) return false;
            }
            for (size_t i = names.size(); i > 0; --i) {
                emit(enc_u24(OP_LOCAL_SET, pslots[i - 1]));
                if (locals[saved_locals + i - 1].boxed) emit(enc_u24(OP_BOX_INIT, pslots[i - 1]));
            }
            int64_t delta = static_cast<int64_t>(loop_start) - static_cast<int64_t>(bc->code.size()) - 1;
            if (delta < MIN_JUMP_S24 || delta > MAX_JUMP_S24) { failed = true; return false; }
            emit(enc_s24(OP_JUMP, static_cast<int32_t>(delta)));
            if (!tail && !patch_jump(jend)) return false;
            if (!tail && !pslots.empty()) {
                emit_clear_locals(saved_slot, static_cast<uint16_t>(pslots.size()));
            }
            locals.resize(saved_locals);
            next_slot = saved_slot;
            return true;
        }
        case BSyn::Define: {
            if (!in_top_env()) {
                return emit_syntax_error_1("define", "Bad define placement: ~S", expr, tail);
            }
            if (!is_pair(arg_exprs)) {
                return emit_syntax_error_1("define", "Missing expression in ~S", expr, tail);
            }
            HandleScope hs_tdef(v.heap());
            Handle h_expr = hs_tdef.create(expr);
            Handle h_target = hs_tdef.create(car(arg_exprs));
            Handle h_dbody = hs_tdef.create(cdr(arg_exprs));
            Handle h_nm = hs_tdef.create(SCM_BOOL_F);
            Handle h_val_expr = hs_tdef.create(SCM_UNSPECIFIED);
            if (is_symbol(h_target.get())) {
                h_nm.set(h_target.get());
                if (h_dbody.get().is_null()) h_val_expr.set(SCM_UNSPECIFIED);
                else if (is_pair(h_dbody.get()) && cdr(h_dbody.get()).is_null()) h_val_expr.set(car(h_dbody.get()));
                else return emit_syntax_error_1("define", "Missing or extra expression in ~S", h_expr.get(), tail);
            } else if (is_pair(h_target.get())) {
                if (h_dbody.get().is_null()) return emit_syntax_error_1("define", "Missing expression in ~S", h_expr.get(), tail);
                Handle h_tcdr = hs_tdef.create(cdr(h_target.get()));
                Handle h_inner = hs_tdef.create(v.cons(h_tcdr, h_dbody));
                h_val_expr.set(v.cons(RootedScm::from_rooted(v.builtin_lambda_macro), h_inner));
                h_target.set(car(h_target.get()));
                Handle h_slow = hs_tdef.create(h_target.get());
                bool step = false;
                while (is_pair(h_target.get())) {
                    h_tcdr.set(cdr(h_target.get()));
                    h_val_expr.set(v.list3(RootedScm::from_rooted(v.builtin_lambda_macro), h_tcdr, h_val_expr));
                    h_target.set(car(h_target.get()));
                    if (step) h_slow.set(car(h_slow.get()));
                    step = !step;
                    if (h_target.get() == h_slow.get()) {
                        return emit_syntax_error_1("define", "Bad variable in ~S", h_expr.get(), tail);
                    }
                }
                if (!is_symbol(h_target.get())) {
                    return emit_syntax_error_1("define", "Bad variable in ~S", h_expr.get(), tail);
                }
                h_nm.set(h_target.get());
            } else {
                return emit_syntax_error_1("define", "Bad variable in ~S", h_expr.get(), tail);
            }
            {
                ScopedFlag td_guard(allow_top_define, false);
                if (!compile_expr(h_val_expr.get(), false)) return false;
            }
            emit(enc_u24(OP_DEFINE_GLOBAL, add_const(h_nm.get())));
            if (tail) emit(enc0(OP_RETURN));
            return true;
        }
        case BSyn::Delay: {
            if (!is_pair(arg_exprs) || !cdr(arg_exprs).is_null()) {
                return emit_syntax_error("delay", "Bad delay form", SCM_EOL, tail);
            }
            auto* child_bc = compile_lambda_proto(SCM_EOL, arg_exprs, this, SCM_BOOL_F, nullptr, nullptr, true, false, /*allow_internal_defines=*/false);
            if (!child_bc) { failed = true; return false; }
            emit(enc_u24(OP_MAKE_CLOSURE, add_const(SCM::from_obj(child_bc))));
            emit(enc0(OP_MAKE_PROMISE));
            if (tail) emit(enc0(OP_RETURN));
            return true;
        }
        case BSyn::At:
        case BSyn::AtAt: {
            if (!is_pair(arg_exprs) || !is_pair(cdr(arg_exprs)) || !cdr(cdr(arg_exprs)).is_null()) {
                return emit_syntax_error_1("@", "Bad @ form: ~S", expr, tail);
            }
            HandleScope hs_at(v.heap());
            Handle h_a0 = hs_at.create(car(arg_exprs));
            Handle h_a1 = hs_at.create(car(cdr(arg_exprs)));
            SCM pair_arg = v.cons(h_a0, h_a1);
            emit(enc_u24(bs == BSyn::AtAt ? OP_MODULE_REF_PRIV : OP_MODULE_REF, add_const(pair_arg)));
            if (tail) emit(enc0(OP_RETURN));
            return true;
        }
        case BSyn::TheEnvironment: {
            emit_reify_env();
            if (tail) emit(enc0(OP_RETURN));
            return true;
        }
        default:
            return emit_syntax_error_1("eval", "Unsupported syntax ~S", expr, tail);
        }
}

} // namespace guile::bc_detail
