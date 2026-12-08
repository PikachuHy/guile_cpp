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

namespace guile {

using namespace bc_detail;

void VM::register_fast_builtin_var(SCM sym, SCM var, uint8_t id, VarFlag flag) {
    fast_builtin_sym_flags[sym] = flag;
    if (!is_variable(var)) return;
    fast_builtin_sym_vars[sym] = var;
    auto* vo = as_obj<VariableObj>(var);
    set_var_flag(vo, flag);
    fast_builtin_vars[var] = id;
    fast_builtin_var_syms[var] = sym;
    auto push_orig = [](std::vector<std::pair<VariableObj*, SCM>>& vec, VariableObj* vptr, SCM val) {
        for (auto& kv : vec) {
            if (kv.first == vptr) { kv.second = val; return; }
        }
        vec.push_back({vptr, val});
    };
    if (flag == VarFlag::FastArith) push_orig(fast_arith_orig_, vo, vo->value);
    else if (flag == VarFlag::FastCore) push_orig(fast_core_orig_, vo, vo->value);
}

void VM::init_bytecode_builtins() {
    fast_arith_orig_.clear();
    fast_core_orig_.clear();
    fast_builtin_sym_flags.clear();
    fast_builtin_sym_vars.clear();
    fast_builtin_vars.clear();
    fast_builtin_var_syms.clear();
    fast_root_invalidated_ = false;
    invalidate_fast_builtins();
    auto reg = [&](const char* name, FastBuiltinId id, VarFlag flag) {
        SCM sym = make_symbol(name);
        SCM var = lookup(name);
        register_fast_builtin_var(sym, var, static_cast<uint8_t>(id), flag);
    };
    reg("+", FB_ADD, VarFlag::FastArith);
    reg("-", FB_SUB, VarFlag::FastArith);
    reg("*", FB_MUL, VarFlag::FastArith);
    reg("/", FB_DIV, VarFlag::FastArith);
    reg("1+", FB_ADD1, VarFlag::FastArith);
    reg("1-", FB_SUB1, VarFlag::FastArith);
    reg("=", FB_NUMEQ, VarFlag::FastArith);
    reg("<", FB_LT, VarFlag::FastArith);
    reg("<=", FB_LE, VarFlag::FastArith);
    reg(">", FB_GT, VarFlag::FastArith);
    reg(">=", FB_GE, VarFlag::FastArith);

    reg("eq?", FB_EQ, VarFlag::FastCore);
    reg("null?", FB_NULLP, VarFlag::FastCore);
    reg("pair?", FB_PAIRP, VarFlag::FastCore);
    reg("not", FB_NOT, VarFlag::FastCore);
    reg("car", FB_CAR, VarFlag::FastCore);
    reg("cdr", FB_CDR, VarFlag::FastCore);
    reg("cons", FB_CONS, VarFlag::FastCore);
    reg("set-car!", FB_SET_CAR, VarFlag::FastCore);
    reg("set-cdr!", FB_SET_CDR, VarFlag::FastCore);
    reg("vector-ref", FB_VEC_REF, VarFlag::FastCore);
    reg("vector-set!", FB_VEC_SET, VarFlag::FastCore);
    reg("vector-length", FB_VEC_LEN, VarFlag::FastCore);

    // Mark pure/leaf C++ subrs safe for direct JIT invocation (never invoke Scheme callbacks or call/cc!)
    auto mark_leaf = [&](const char* name, bool mutates, JitLeafGuard guard = JitLeafGuard::None, bool no_gc = false) {
        SCM var = lookup(name);
        if (is_variable(var)) {
            SCM val = as_obj<VariableObj>(var)->value;
            if (is_subr(val)) {
                auto* sb = as_obj<SubrObj>(val);
                if (sb->special == SpecialSubr::None) {
                    sb->jit_leaf = true;
                    sb->jit_leaf_mutates = mutates;
                    sb->jit_leaf_no_gc = no_gc;
                    sb->jit_leaf_guard = guard;
                }
            }
        }
    };
    const char* pure_leaves[] = {
        "substring", "string-append", "string-copy", "string->symbol", "symbol->string",
        "number->string", "string->number",
        "string-prefix?", "string-suffix?", "string-contains", "string-join",
        "list->string", "string->list", "reverse-list->string", "list", "append", "length", "list-ref", "list-tail", "list-head",
        "acons", "last-pair", "delq", "assq-ref", "vector",
        "make-hash-table", "make-weak-value-hash-table", "make-weak-key-hash-table", "make-doubly-weak-hash-table",
        "make-struct", "struct?", "struct-vtable",
        "char<?", "char<=?", "char>?", "char>=?",
        "char-alphabetic?", "char-numeric?", "char-whitespace?",
        "char-upper-case?", "char-lower-case?", "char-upcase", "char-downcase",
        "string<?", "string>?", "string<=?", "string>=?", "string-ci=?",
        "zero?", "positive?", "negative?", "min", "max", "expt", "gcd", "lcm",
        "floor", "ceiling", "truncate", "round", "exact->inexact", "inexact->exact",
        "number?", "exact?", "inexact?", "real?", "procedure?", "eof-object?",
        "keyword?", "port?", "output-port?", "input-port?", "hash-table?",
        "vector->list", "list->vector", "cons*", "list-copy", "string-null?",
        "make-string", "string-take", "string-drop",
        "string-concatenate", "string-concatenate-reverse",
        "string-pad", "string-pad-right", "string-prefix-ci?", "string-suffix-ci?",
        "string-contains-ci", "open-output-string", "get-output-string", "open-input-string",
        "char-ci=?", "char-ci<?", "char-ci<=?", "char-ci>?", "char-ci>=?", "char-set-contains?",
        "vector-copy", "make-list", "iota", "take", "drop", "take-right", "drop-right",
        "last", "concatenate", "append-reverse", "cdddr", "cadar", "caadr", "cdadr", "cddar",
        "caaar", "cdaar", "string-hash", "hashq", "hashv",
        "hashq-get-handle",
        "record-type-descriptor", "struct-vtable?", "symbol-append",
        "symbol->keyword", "keyword->symbol", "logtest", "logbit?", "bit-count", "integer-length",
        "list?", "char?", "inf?", "nan?", "variable?", "variable-bound?", "variable-ref",
        "fluid-ref", "fluid-bound?", "make-undefined-variable",
        "%hash-snapshot-handles", "gettimeofday", "c-registered-modules",
        "pair?", "null?", "not", "car", "cdr", "cons", "eq?",
        "boolean?", "symbol?", "string?", "integer?", "vector?",
        "string-length", "string-ref", "vector-length", "vector-ref",
        "char->integer", "integer->char", "char=?", "string=?",
        "memq", "assq", "reverse", "struct-ref",
        "hashq-ref",
        "logand", "logior", "logxor", "lognot", "ash", "quotient", "remainder", "modulo",
        "cadr", "caddr", "cadddr", "cddr", "caar", "cdar", "make-vector",
        "+", "-", "*", "/", "=", "<", "<=", ">", ">=", "abs", "even?", "odd?",
        "apply:nconc2last",
        "%map-validate-lists", "%validate-proper-list", "%srfi1-check-arity",
        "%srfi13-parse-bounds", "%srfi13-check-mutable",
        "current-module", "make-variable", "procedure->memoizing-macro",
        "procedure-property", "procedure-properties", "procedure-name",
        "%hook-prepare-run",
        "caaaar", "caaadr", "caadar", "caaddr", "cadaar", "cadadr", "caddar",
        "cdaaar", "cdaadr", "cdadar", "cdaddr", "cddaar", "cddadr", "cdddar", "cddddr"
    };
    for (const char* nm : pure_leaves) mark_leaf(nm, false, JitLeafGuard::None, false);
    // Non-allocating pure leaf subrs (zero GC allocation => cannot invoke after-gc-hook!).
    const char* pure_no_gc_leaves[] = {
        "eq?", "null?", "pair?", "not", "car", "cdr",
        "cadr", "caddr", "cadddr", "cddr", "caar", "cdar",
        "cdddr", "cadar", "caadr", "cdadr", "cddar", "caaar", "cdaar",
        "caaaar", "caaadr", "caadar", "caaddr", "cadaar", "cadadr", "caddar",
        "cdaaar", "cdaadr", "cdadar", "cdaddr", "cddaar", "cddadr", "cdddar", "cddddr",
        "boolean?", "symbol?", "string?", "integer?", "vector?", "char?",
        "number?", "exact?", "inexact?", "real?", "procedure?", "eof-object?",
        "keyword?", "port?", "output-port?", "input-port?", "hash-table?",
        "struct?", "struct-vtable?", "variable?", "variable-bound?", "variable-ref",
        "fluid-bound?", "fluid-ref",
        "string-length", "string-ref", "string-null?", "vector-length", "vector-ref",
        "char->integer", "integer->char", "char=?", "char<?", "char<=?", "char>?", "char>=?",
        "char-ci=?", "char-ci<?", "char-ci<=?", "char-ci>?", "char-ci>=?",
        "char-alphabetic?", "char-numeric?", "char-whitespace?",
        "char-upper-case?", "char-lower-case?", "char-upcase", "char-downcase",
        "char-set-contains?",
        "string=?", "string<?", "string>?", "string<=?", "string>=?", "string-ci=?",
        "string-prefix?", "string-suffix?", "string-prefix-ci?", "string-suffix-ci?",
        "string-contains", "string-contains-ci",
        "memq", "assq", "assq-ref", "last-pair", "last", "length", "list-ref", "list-tail", "list?",
        "struct-vtable", "record-type-descriptor",
        "zero?", "positive?", "negative?", "even?", "odd?", "inf?", "nan?",
        "=", "<", "<=", ">", ">=",
        "logtest", "logbit?", "bit-count", "integer-length",
        "hashq-ref", "hashq-get-handle",
        "current-module", "%map-validate-lists", "%validate-proper-list",
        "%srfi1-check-arity", "%srfi13-check-mutable"
    };
    for (const char* nm : pure_no_gc_leaves) mark_leaf(nm, false, JitLeafGuard::None, true);
    const char* equal_pure_leaves[] = {
        "equal?", "member", "assoc", "assoc-ref", "delete",
        "hash", "hash-ref", "hash-get-handle"
    };
    for (const char* nm : equal_pure_leaves) mark_leaf(nm, false, JitLeafGuard::EqualGeneric);
    const char* eqv_pure_leaves[] = {
        "eqv?", "memv", "assv", "assv-ref", "delv",
        "hashv-ref", "hashv-get-handle"
    };
    for (const char* nm : eqv_pure_leaves) mark_leaf(nm, false, JitLeafGuard::EqvGeneric);
    const char* mut_leaves[] = {
        "reverse!", "append!", "vector-fill!", "string-set!",
        "hashq-remove!", "hash-clear!",
        "hashq-create-handle!",
        "variable-set!", "vector-set!", "struct-set!", "set-car!", "set-cdr!",
        "hashq-set!", "delq!",
        "set-procedure-property!", "gensym", "c-clear-registered-modules"
    };
    for (const char* nm : mut_leaves) mark_leaf(nm, true, JitLeafGuard::None);
    const char* equal_mut_leaves[] = {
        "delete!", "hash-set!", "hash-create-handle!", "hash-remove!"
    };
    for (const char* nm : equal_mut_leaves) mark_leaf(nm, true, JitLeafGuard::EqualGeneric);
    const char* eqv_mut_leaves[] = {
        "delv!", "hashv-set!", "hashv-create-handle!", "hashv-remove!"
    };
    for (const char* nm : eqv_mut_leaves) mark_leaf(nm, true, JitLeafGuard::EqvGeneric);
    mark_leaf("1+", false, JitLeafGuard::AddGeneric);
    mark_leaf("1-", false, JitLeafGuard::SubGeneric);
    mark_leaf("display", true, JitLeafGuard::Display);
    mark_leaf("write-char", true, JitLeafGuard::SoftPortArg1);
    mark_leaf("newline", true, JitLeafGuard::SoftPortArg0);
}


static void extract_outer_env_bindings(SCM env, std::vector<OuterEnvBinding>& out) {
    SCM e = env;
    SCM e_slow = env;
    size_t e_step = 0;
    while (is_pair(e)) {
        SCM frame = car(e);
        if (!is_pair(frame)) {
            if (frame.is_null()) {
                e = cdr(e);
                if (++e_step > 0 && e == e_slow) break;
                if ((e_step & 1) == 0 && is_pair(e_slow)) e_slow = cdr(e_slow);
                continue;
            }
            break;
        }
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
            if (is_symbol(car(vars))) {
                SCM cv = car(vals);
                if (is_box(cv)) {
                    out.push_back({car(vars), cv, false, true});
                } else {
                    out.push_back({car(vars), vals, false, false});
                }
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
        if (!malformed && is_symbol(vars)) {
            SCM cell = is_first ? frame : prev_val_pair;
            if (is_pair(cell)) {
                SCM cv = cdr(cell);
                if (is_box(cv)) {
                    out.push_back({vars, cv, false, true});
                } else {
                    out.push_back({vars, cell, true, false});
                }
            }
        }
        e = cdr(e);
        if (++e_step > 0 && e == e_slow) break;
        if ((e_step & 1) == 0 && is_pair(e_slow)) e_slow = cdr(e_slow);
    }
}

static void attach_closure_upvals(Handle& h_cl, Handle& h_bc, const ScmRootVec& outer_cells) {
    auto* bc = as_obj<BytecodeObj>(h_bc.get());
    auto* cl = as_obj<ClosureObj>(h_cl.get());
    if (bc->num_upvals == 0) {
        cl->set_full_inline_upval_cnt(0);
        cl->full_upvals().set(vm().heap(), cl, SCM_BOOL_F);
        for (size_t i = 0; i < ClosureObj::INLINE_UPVAL_CAP; ++i) {
            cl->set_inline_upval(vm().heap(), i, SCM_BOOL_F);
        }
        return;
    }
    if (bc->num_upvals <= ClosureObj::INLINE_UPVAL_CAP) {
        cl->full_upvals().set(vm().heap(), cl, SCM_BOOL_F);
        cl->set_full_inline_upval_cnt(static_cast<uint8_t>(bc->num_upvals));
        for (size_t i = 0; i < bc->num_upvals; ++i) {
            uint16_t idx = bc->upval_descs[i].idx;
            cl->set_inline_upval(vm().heap(), i, outer_cells[idx]);
        }
        for (size_t i = bc->num_upvals; i < ClosureObj::INLINE_UPVAL_CAP; ++i) {
            cl->set_inline_upval(vm().heap(), i, SCM_BOOL_F);
        }
    } else {
        auto* uv = vm().heap().alloc<VectorObj>(bc->num_upvals, SCM_BOOL_F);
        bc = as_obj<BytecodeObj>(h_bc.get());
        cl = as_obj<ClosureObj>(h_cl.get());
        for (size_t i = 0; i < bc->num_upvals; ++i) {
            uint16_t idx = bc->upval_descs[i].idx;
            uv->elts.set(vm().heap(), uv, i, outer_cells[idx]);
        }
        cl->set_full_inline_upval_cnt(0);
        for (size_t i = 0; i < ClosureObj::INLINE_UPVAL_CAP; ++i) {
            cl->set_inline_upval(vm().heap(), i, SCM_BOOL_F);
        }
        cl->full_upvals().set(vm().heap(), cl, SCM::from_obj(uv));
    }
}

bool bytecode_compile_closure(ClosureObj* cl, bool force_box_locals) {
    if (is_bytecode(cl->bytecode)) return true;

    auto& v = vm();
    OldAllocScope old_scope(v.heap());
    HandleScope hs(v.heap());
    Handle h_cl = hs.create(SCM::from_obj(cl));
    SCM eval_clo = top_level_eval_closure(cl->full_env());
    Handle h_eval_clo = hs.create(eval_clo);

    std::vector<OuterEnvBinding> outer;
    extract_outer_env_bindings(cl->full_env(), outer);

    ScmRootVec outer_cells(v.heap());
    ScmRootVec compile_roots(v.heap());
    for (auto& ob : outer) {
        compile_roots.push_back(ob.sym);
        outer_cells.push_back(ob.cell);
        SCM cur_val = ob.is_box
                    ? as_obj<BoxObj>(ob.cell)->val
                    : (ob.is_cdr ? cdr(ob.cell) : car(ob.cell));
        ob.is_maybe_macro = is_macro(cur_val);
    }

    cl = as_obj<ClosureObj>(h_cl.get());
    auto* bc = compile_lambda_proto_entry(cl->full_formals(), cl->full_body(), h_eval_clo.get(), &outer, nullptr, force_box_locals);
    if (!bc) {
        v.misc_error("eval", "Failed to compile closure");
    }
    Handle h_bc = hs.create(SCM::from_obj(bc));
    cl = as_obj<ClosureObj>(h_cl.get());

    if (!cl->full_source_body().is_undefined()) {
        bc->source_body.set(v.heap(), bc, cl->full_source_body());
    } else if (bc->source_body != cl->full_body()) {
        cl->full_source_body().set(v.heap(), cl, bc->source_body);
    }
    cl->bytecode.set(v.heap(), cl, h_bc.get());
    attach_closure_upvals(h_cl, h_bc, outer_cells);
    return true;
}

ClosureObj* bytecode_compile_top_expr(SCM expr, SCM env) {
    auto& v = vm();
    OldAllocScope old_scope(v.heap());
    HandleScope hs(v.heap());
    Handle h_expr = hs.create(expr);
    Handle h_env = hs.create(env);
    Handle h_eval_clo = hs.create(top_level_eval_closure(h_env.get()));

    std::vector<OuterEnvBinding> outer;
    extract_outer_env_bindings(h_env.get(), outer);
    ScmRootVec outer_cells(v.heap());
    ScmRootVec compile_roots(v.heap());
    for (auto& ob : outer) {
        compile_roots.push_back(ob.sym);
        outer_cells.push_back(ob.cell);
        SCM cur_val = ob.is_box
                    ? as_obj<BoxObj>(ob.cell)->val
                    : (ob.is_cdr ? cdr(ob.cell) : car(ob.cell));
        ob.is_maybe_macro = is_macro(cur_val);
    }
    bool allow_top_define = outer.empty();
    auto* bc = compile_top_expr_entry(h_expr.get(), h_eval_clo.get(), &outer, allow_top_define);
    if (!bc) {
        v.misc_error("eval", "Failed to compile expression");
    }
    Handle h_bc = hs.create(SCM::from_obj(bc));
    auto* cl = v.heap().alloc<ClosureObj>(SCM_EOL, as_obj<BytecodeObj>(h_bc.get())->source_body, h_env.get());
    Handle h_cl = hs.create(SCM::from_obj(cl));
    cl->bytecode.set(v.heap(), cl, h_bc.get());
    attach_closure_upvals(h_cl, h_bc, outer_cells);
    return as_obj<ClosureObj>(h_cl.get());
}

SCM bytecode_apply_special_subr(SCM proc, const SCM* args, size_t nargs) {
    auto& v = vm();
    auto& eng = bc_engine();
    SCM h, args_l;
    {
        OldAllocScope old_scope(v.heap());
        HandleScope hs(v.heap());
        Handle h_proc = hs.create(proc);
        args_l = v.list_n_rooted(args, nargs);
        Handle h_args = hs.create(args_l);
        h = eng.get_apply_special_helper();
        proc = h_proc.get();
        args_l = h_args.get();
    }
    SCM call_args[2] = {proc, args_l};
    return run_bytecode_loop(as_obj<ClosureObj>(h), call_args, 2);
}

SCM bytecode_run_closure(ClosureObj* cl, const SCM* args, size_t nargs) {
    auto& v = vm();
    auto* bc = as_obj<BytecodeObj>(cl->bytecode);
    if (bc->has_memo_macro && !bc->is_child_closure && bc->compiled_memo_epoch != v.macro_memo_epoch &&
        !cl->is_compact() && is_pair(cl->full_body())) [[unlikely]] {
        bool defer = false;
        if (bc->memo_dirty == 0) {
            bc->compiled_memo_epoch = v.macro_memo_epoch;
            defer = true;
        } else if (!bc->dyn_body_dirty && bc->code.size() > 512) {
            if (bc->memo_dirty < 16 && (jit_bc_is_valid(bc) || ++bc->memo_calls < 256)) {
                defer = true;
            }
        }
        if (!defer) {
            HandleScope hs(v.heap());
            Handle h_cl = hs.create(SCM::from_obj(cl));
            ScmRootVec arg_snap(v.heap());
            if (nargs > 0 && args != nullptr) {
                arg_snap.assign(args, args + nargs);
                args = arg_snap.data();
            }
            bool need_box = false;
            for (size_t i = 0; i < nargs; ++i) {
                if (is_macro(args[i])) { need_box = true; break; }
            }
            {
                OldAllocScope old_scope(v.heap());
                cl = as_obj<ClosureObj>(h_cl.get());
                cl->bytecode.set(v.heap(), cl, SCM_BOOL_F);
                bytecode_compile_closure(cl, need_box);
            }
            cl = as_obj<ClosureObj>(h_cl.get());
            return run_bytecode_loop(cl, args, nargs);
        }
    }
    auto args_have_macro = [](const SCM* a, size_t n) noexcept -> bool {
        for (size_t i = 0; i < n; ++i) {
            if (is_macro(a[i])) return true;
        }
        return false;
    };
    if (bc->has_param_call && !bc->all_locals_boxed && !cl->is_compact() && !bc->is_child_closure &&
        is_pair(cl->full_body()) && args_have_macro(args, nargs)) [[unlikely]] {
        HandleScope hs_rb(v.heap());
        Handle h_cl_rb = hs_rb.create(SCM::from_obj(cl));
        SafeArgSpan safe_rb(v.heap(), args, nargs);
        safe_rb.materialize();
        bool need_box = args_have_macro(safe_rb.data(), safe_rb.size());
        {
            OldAllocScope old_scope(v.heap());
            cl = as_obj<ClosureObj>(h_cl_rb.get());
            cl->bytecode.set(v.heap(), cl, SCM_BOOL_F);
            bytecode_compile_closure(cl, need_box);
        }
        cl = as_obj<ClosureObj>(h_cl_rb.get());
        return run_bytecode_loop(cl, safe_rb.data(), safe_rb.size());
    }
    if (bc->fast_sym_epoch != 0 && bc->fast_sym_epoch != v.fast_sym_epoch) [[unlikely]] {
        HandleScope hs_ep(v.heap());
        Handle h_cl_ep = hs_ep.create(SCM::from_obj(cl));
        SafeArgSpan safe_ep(v.heap(), args, nargs);
        safe_ep.materialize();
        bool ok = bc_check_fast_sym_epoch(v, cl, bc);
        cl = as_obj<ClosureObj>(h_cl_ep.get());
        if (!ok) {
            return v.apply(h_cl_ep.get(), safe_ep.data(), safe_ep.size());
        }
        return run_bytecode_loop(cl, safe_ep.data(), safe_ep.size());
    }
    if (v.jit_enabled &&
        (bc->code.size() > 4 || bc->has_loop) &&
        (bc->has_rest ? (nargs >= bc->arity_req && bc->arity_req <= 15) : (nargs == bc->arity_req && bc->arity_req <= 16)) &&
        bc->num_upvals <= 256 &&
        v.fast_arith_ok && v.fast_core_ok && !v.debug_opts.debug && !bc->has_shadowed_fast_op) {
        HandleScope hs_jit(v.heap());
        Handle h_cl_jit = hs_jit.create(SCM::from_obj(cl));
        SafeSubrArgs safe_jit_args(v.heap(), args, nargs);
        uint64_t jr = JIT_BAILOUT;
        bool ran_jit = false;
        if (jit_bc_is_valid(bc)) {
            jr = jit_invoke(cl, bc, safe_jit_args.data(), safe_jit_args.size());
            ran_jit = true;
        } else if (!bc->is_jit_declined() &&
                   (++bc->jit_calls >= (bc->has_memo_macro ? (bc->has_loop ? 16u : (bc->code.size() > 512 ? 320u : 64u)) : v.jit_threshold) ||
                    (bc->has_loop && !bc->has_memo_macro))) {
            bool compiled = false;
            {
                OldAllocScope old_scope(v.heap());
                compiled = jit_try_compile(cl, bc);
            }
            cl = as_obj<ClosureObj>(h_cl_jit.get());
            if (compiled && is_bytecode(cl->bytecode)) {
                bc = as_obj<BytecodeObj>(cl->bytecode);
                jr = jit_invoke(cl, bc, safe_jit_args.data(), safe_jit_args.size());
                ran_jit = true;
            }
        }
        cl = as_obj<ClosureObj>(h_cl_jit.get());
        if (ran_jit) {
            if ((jr & 1ULL) == 0) [[likely]] {
                SCM res(jr);
                if ((g_any_sig_pending || !v.pending_asyncs.empty()) && v.async_block_count == 0) [[unlikely]] {
                    HandleScope hs(v.heap());
                    Handle h_res = hs.create(res);
                    v.deliver_pending_signals();
                    res = h_res.get();
                }
                return res;
            }
            if (jr == JIT_DEOPT) [[unlikely]] {
                ScmRootVec dslots(v.heap());
                dslots.take_from(std::move(v.pending_deopt_slots));
                v.pending_deopt_slots.clear();
                auto pframes = std::move(v.pending_deopt_frames);
                v.pending_deopt_frames.clear();
                ScmRootVec dcls(v.heap());
                dcls.reserve(pframes.size() * 2);
                for (const auto& pf : pframes) {
                    dcls.push_back(pf.cl);
                    dcls.push_back(pf.bc);
                }
                std::vector<BytecodeDeoptFrame> bframes(pframes.size());
                for (size_t i = 0; i < pframes.size(); ++i) {
                    bframes[i].cl = as_obj<ClosureObj>(dcls[2 * i]);
                    bframes[i].bc = as_obj<BytecodeObj>(dcls[2 * i + 1]);
                    bframes[i].pc_off = pframes[i].pc_off;
                    bframes[i].locals_and_stack = dslots.data() + pframes[i].slot_off;
                    bframes[i].num_locals = pframes[i].num_locals;
                    bframes[i].stack_depth = pframes[i].stack_depth;
                }
                BytecodeDeoptResume req{bframes.data(), bframes.size()};
                return bytecode_resume_from_deopt(req);
            }
            if (jr == JIT_SIG_BAILOUT) [[unlikely]] {
                v.deliver_pending_signals();
                cl = as_obj<ClosureObj>(h_cl_jit.get());
                if (cl->bytecode.is_false()) {
                    OldAllocScope old_scope(v.heap());
                    if (!bytecode_compile_closure(cl)) {
                        return v.apply(h_cl_jit.get(), safe_jit_args.data(), safe_jit_args.size());
                    }
                }
                cl = as_obj<ClosureObj>(h_cl_jit.get());
                bc = as_obj<BytecodeObj>(cl->bytecode);
                if (bc->fast_sym_epoch != 0 && bc->fast_sym_epoch != v.fast_sym_epoch) [[unlikely]] {
                    if (!bc_check_fast_sym_epoch(v, cl, bc)) {
                        cl = as_obj<ClosureObj>(h_cl_jit.get());
                        return v.apply(h_cl_jit.get(), safe_jit_args.data(), safe_jit_args.size());
                    }
                    cl = as_obj<ClosureObj>(h_cl_jit.get());
                }
                if (bc->has_memo_macro && !bc->is_child_closure && bc->compiled_memo_epoch != v.macro_memo_epoch &&
                    !cl->is_compact() && is_pair(cl->full_body())) [[unlikely]] {
                    return bytecode_run_closure(cl, safe_jit_args.data(), safe_jit_args.size());
                }
                return run_bytecode_loop(cl, safe_jit_args.data(), safe_jit_args.size());
            }
        }
        return run_bytecode_loop(cl, safe_jit_args.data(), safe_jit_args.size());
    }
    return run_bytecode_loop(cl, args, nargs);
}

SCM bytecode_resume_from_deopt(const BytecodeDeoptResume& req) {
    return run_bytecode_loop(nullptr, nullptr, 0, nullptr, SCM_UNSPECIFIED, &req);
}

SCM bytecode_resume_continuation(ContinuationObj* k, SCM ret_val, bool switch_dw) {
    return run_bytecode_loop(nullptr, nullptr, 0, k, ret_val, nullptr, switch_dw);
}

ContinuationObj* bytecode_snapshot_from_act(VM& v, const VM::ExecAct* act) {
    auto& eng = bc_engine();
    size_t n_frames = act->fp_idx - act->entry_fp;
    if (act->bc_is_tail && n_frames == 0) {
        return nullptr; // bottom-frame tail call has no remaining bytecode frames
    }
    auto* k = v.heap().alloc<ContinuationObj>(act->bc_use_live_dynwind ? v.current_dynwind : act->dynwind);
    k->stack_id.set(v.heap(), k, v.current_stack_id);
    k->owner_thread.set(v.heap(), k, v.current_thread_);
    k->vm_depth = act->inv_id;
    size_t sn = act->snap_sp - act->entry_sp;
    k->set_stack_snap(v.heap(), eng.stack.data() + act->entry_sp, sn);
    k->reserve_frames_snap(n_frames + (act->bc_is_tail ? 0 : 1));
    for (size_t i = 0; i < n_frames; ++i) {
        const auto& fr = eng.frames[act->entry_fp + i];
        auto* fbc = as_obj<BytecodeObj>(fr.bytecode);
        k->push_frame_snap(v.heap(), {
            fr.closure, fr.bytecode,
            static_cast<uint32_t>(fr.pc - fbc->code.data()),
            static_cast<uint32_t>(fr.base_off - act->entry_sp),
            static_cast<uint32_t>(fr.ret_slot - act->entry_sp)
        });
    }
    if (!act->bc_is_tail) {
        SCM cl_scm = SCM::from_obj(act->cur_cl);
        SCM bc_scm = SCM::from_obj(act->cur_bc);
        k->push_frame_snap(v.heap(), {
            cl_scm, bc_scm,
            static_cast<uint32_t>(act->cur_pc - act->cur_bc->code.data()),
            static_cast<uint32_t>(act->cur_base_off - act->entry_sp),
            0,
            act->bc_resume_action
        });
    }
    return k;
}

static SCM bc_frame_args_list(VM& v, const BytecodeEngine& eng, SCM cl_scm, uint32_t base_off) {
    if (!is_closure(cl_scm)) return SCM_EOL;
    auto* c = as_obj<ClosureObj>(cl_scm);
    if (!is_bytecode(c->bytecode)) return SCM_EOL;
    auto* b = as_obj<BytecodeObj>(c->bytecode);
    size_t arity = b->arity_req;
    bool has_rest = b->has_rest;
    size_t n_slots = arity + (has_rest ? 1 : 0);
    size_t bound = eng.active_sp > 0 ? std::min(eng.active_sp, eng.stack.size()) : eng.stack.size();
    if (static_cast<size_t>(base_off) + n_slots > bound) return SCM_EOL;
    HandleScope hs(v.heap());
    Handle h_tail = hs.create(SCM_EOL);
    if (has_rest) {
        SCM r = eng.stack[base_off + arity];
        if (is_box(r)) r = as_obj<BoxObj>(r)->val;
        if (!r.is_undefined()) h_tail.set(r);
    }
    Handle h_val = hs.create(SCM_BOOL_F);
    for (size_t i = arity; i > 0; --i) {
        SCM val = eng.stack[base_off + i - 1];
        if (is_box(val)) val = as_obj<BoxObj>(val)->val;
        h_val.set(val);
        h_tail.set(v.cons(h_val, h_tail));
    }
    return h_tail.get();
}

static SCM bc_frame_live_env(VM& v, const BytecodeEngine& eng, SCM cl_scm, uint32_t base_off) {
    if (!is_closure(cl_scm)) return SCM_BOOL_F;
    auto* c = as_obj<ClosureObj>(cl_scm);
    if (!is_bytecode(c->bytecode)) return SCM_BOOL_F;
    auto* b = as_obj<BytecodeObj>(c->bytecode);
    size_t arity = b->arity_req;
    bool has_rest = b->has_rest;
    size_t n_slots = arity + (has_rest ? 1 : 0);
    size_t bound = eng.active_sp > 0 ? std::min(eng.active_sp, eng.stack.size()) : eng.stack.size();
    if (n_slots == 0 || static_cast<size_t>(base_off) + n_slots > bound) return SCM_BOOL_F;
    HandleScope hs(v.heap());
    Handle h_formals = hs.create(c->get_formals());
    Handle h_vals = hs.create(has_rest ? eng.stack[base_off + arity] : SCM_EOL);
    Handle h_elt = hs.create(SCM_BOOL_F);
    for (size_t i = arity; i > 0; --i) {
        h_elt.set(eng.stack[base_off + i - 1]);
        h_vals.set(v.cons(h_elt, h_vals));
    }
    return v.cons(h_formals, h_vals);
}

bool bytecode_append_stack_frames(VM& v, const VM::ExecAct* act, ScmRootVec& out_frames, int& limit) {
    if (!act || limit <= 0) return false;
    auto& eng = bc_engine();
    HandleScope hs(v.heap());
    Handle h_fr = hs.create(SCM_BOOL_F);
    if (act->cur_bc && act->cur_bc->is_stack_id_barrier) return true;
    if ((!act->bc_is_tail || v.debug_opts.debug) && act->cur_cl && limit > 0) {
        if (!act->cur_bc || !act->cur_bc->is_internal_helper) {
            auto* fr = v.heap().alloc<FrameObj>();
            h_fr.set(SCM::from_obj(fr));
            fr->is_proc = true;
            fr->proc.set(v.heap(), fr, SCM::from_obj(act->cur_cl));
            SCM le = bc_frame_live_env(v, eng, as_obj<FrameObj>(h_fr.get())->proc, act->cur_base_off);
            fr = as_obj<FrameObj>(h_fr.get());
            fr->live_env.set(v.heap(), fr, le);
            SCM al = bc_frame_args_list(v, eng, fr->proc, act->cur_base_off);
            fr = as_obj<FrameObj>(h_fr.get());
            fr->args.set(v.heap(), fr, al);
            fr->source.set(v.heap(), fr, SCM_BOOL_F);
            out_frames.push_back(h_fr.get());
            --limit;
        }
    }
    for (size_t i = act->fp_idx; i > act->entry_fp && limit > 0; --i) {
        auto* fbc = as_obj<BytecodeObj>(eng.frames[i - 1].bytecode);
        if (fbc->is_stack_id_barrier) return true;
        if (fbc->is_internal_helper) continue;
        uint32_t boff = eng.frames[i - 1].base_off;
        auto* fr = v.heap().alloc<FrameObj>();
        h_fr.set(SCM::from_obj(fr));
        fr->is_proc = true;
        fr->proc.set(v.heap(), fr, eng.frames[i - 1].closure);
        SCM le = bc_frame_live_env(v, eng, as_obj<FrameObj>(h_fr.get())->proc, boff);
        fr = as_obj<FrameObj>(h_fr.get());
        fr->live_env.set(v.heap(), fr, le);
        SCM al = bc_frame_args_list(v, eng, fr->proc, boff);
        fr = as_obj<FrameObj>(h_fr.get());
        fr->args.set(v.heap(), fr, al);
        fr->source.set(v.heap(), fr, SCM_BOOL_F);
        out_frames.push_back(h_fr.get());
        --limit;
    }
    return false;
}

size_t bytecode_active_fp() noexcept {
    return bc_engine().active_fp;
}

bool bytecode_append_untracked_frames(VM& v, const VM::ExecAct* top_bc_act, ScmRootVec& out_frames, int& limit) {
    if (limit <= 0) return false;
    auto& eng = bc_engine();
    if (!eng.active_cl.is_true()) return false;
    size_t tracked_fp = top_bc_act ? std::max(top_bc_act->fp_idx, v.thread_base_fp) : v.thread_base_fp;
    bool already_tracked = top_bc_act && eng.active_fp == tracked_fp &&
                           eng.active_cl == SCM::from_obj(top_bc_act->cur_cl) &&
                           eng.active_base == top_bc_act->cur_base_off;
    if (already_tracked) return false;
    HandleScope hs(v.heap());
    Handle h_fr = hs.create(SCM_BOOL_F);
    if (is_closure(eng.active_cl) && is_bytecode(as_obj<ClosureObj>(eng.active_cl)->bytecode)) {
        auto* abc = as_obj<BytecodeObj>(as_obj<ClosureObj>(eng.active_cl)->bytecode);
        if (abc->is_stack_id_barrier) return true;
        if (!abc->is_internal_helper) {
            uint32_t abase = eng.active_base;
            auto* fr = v.heap().alloc<FrameObj>();
            h_fr.set(SCM::from_obj(fr));
            fr->is_proc = true;
            fr->proc.set(v.heap(), fr, eng.active_cl);
            SCM le = bc_frame_live_env(v, eng, as_obj<FrameObj>(h_fr.get())->proc, abase);
            fr = as_obj<FrameObj>(h_fr.get());
            fr->live_env.set(v.heap(), fr, le);
            SCM al = bc_frame_args_list(v, eng, fr->proc, abase);
            fr = as_obj<FrameObj>(h_fr.get());
            fr->args.set(v.heap(), fr, al);
            fr->source.set(v.heap(), fr, SCM_BOOL_F);
            out_frames.push_back(h_fr.get());
            --limit;
        }
    }
    for (size_t i = eng.active_fp; i > tracked_fp && limit > 0; --i) {
        auto* fbc = as_obj<BytecodeObj>(eng.frames[i - 1].bytecode);
        if (fbc->is_stack_id_barrier) return true;
        if (fbc->is_internal_helper) continue;
        uint32_t boff = eng.frames[i - 1].base_off;
        auto* f2 = v.heap().alloc<FrameObj>();
        h_fr.set(SCM::from_obj(f2));
        f2->is_proc = true;
        f2->proc.set(v.heap(), f2, eng.frames[i - 1].closure);
        SCM le = bc_frame_live_env(v, eng, as_obj<FrameObj>(h_fr.get())->proc, boff);
        f2 = as_obj<FrameObj>(h_fr.get());
        f2->live_env.set(v.heap(), f2, le);
        SCM al = bc_frame_args_list(v, eng, f2->proc, boff);
        f2 = as_obj<FrameObj>(h_fr.get());
        f2->args.set(v.heap(), f2, al);
        f2->source.set(v.heap(), f2, SCM_BOOL_F);
        out_frames.push_back(h_fr.get());
        --limit;
    }
    return false;
}

void bytecode_mark_roots(std::function<void(SCM)>& mark) {
    auto& eng = bc_engine();
    mark(eng.active_cl);
    mark(eng.active_bc);
    for (SCM c : eng.saved_active_cls) mark(c);
    for (SCM b : eng.saved_active_bcs) mark(b);
    eng.for_each_helper_root([&](SCM h) { mark(h); });
    for (size_t i = 0; i < eng.active_sp; ++i) {
        mark(eng.stack[i]);
    }
    for (size_t i = 0; i < eng.active_fp; ++i) {
        mark(eng.frames[i].closure);
        mark(eng.frames[i].bytecode);
    }
}

void bytecode_scan_roots(void (*fn)(SCM, void*), void* ud) noexcept {
    auto& eng = bc_engine();
    fn(eng.active_cl, ud);
    fn(eng.active_bc, ud);
    for (SCM c : eng.saved_active_cls) fn(c, ud);
    for (SCM b : eng.saved_active_bcs) fn(b, ud);
    eng.for_each_helper_root([&](SCM h) { fn(h, ud); });
    for (size_t i = 0; i < eng.active_sp; ++i) {
        fn(eng.stack[i], ud);
    }
    for (size_t i = 0; i < eng.active_fp; ++i) {
        fn(eng.frames[i].closure, ud);
        fn(eng.frames[i].bytecode, ud);
    }
}

EscapeAnalysisResult bytecode_analyze_escape(SCM fn_sym, SCM formals, SCM body, SCM eval_closure) {
    EscapeAnalysisResult res;
    EscapeAnalyzer analyzer(eval_closure, nullptr, nullptr);
    if (is_symbol(fn_sym)) {
        res.call_only_arg_mask = analyzer.compute_call_only_mask(fn_sym, formals, body);
    }
    std::vector<SCM> scope;
    EscapeAnalyzer::push_formals_to(formals, scope);
    analyzer.prescan_body(body, false, scope, res, fn_sym, res.call_only_arg_mask);
    if (is_symbol(fn_sym) && EscapeAnalyzer::vec_has(res.mutated_syms, fn_sym)) {
        res.call_only_arg_mask = 0;
        res.has_escaping_lambda = true;
    }
    return res;
}

void bytecode_reset_engine() noexcept {
    auto& eng = bc_engine();
    eng.active_sp = 0;
    eng.active_fp = 0;
    eng.active_base = 0;
    eng.active_cl = SCM_BOOL_F;
    eng.active_bc = SCM_BOOL_F;
    eng.saved_active_cls.clear();
    eng.saved_active_bcs.clear();
    eng.for_each_helper_root([](SCM& r) { r = SCM_BOOL_F; });
}



} // namespace guile
