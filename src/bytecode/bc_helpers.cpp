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

BytecodeEngine& bc_engine() {
    static BytecodeEngine eng;
    return eng;
}

namespace {
// Unified RAII activation guard for Bytecode VM -> C++ runtime callouts.
struct BcActGuard {
    VM& v;
    VM::ExecAct act;
    BcActGuard(VM& vm_ref, int my_vm_depth, size_t entry_sp, size_t entry_fp,
               size_t fp_idx, size_t snap_sp, ClosureObj* cl, BytecodeObj* bc,
               const uint32_t* pc, uint32_t base_off, bool is_tail,
               ResumeAction resume_action = ResumeAction::push_value(),
               bool use_live_dynwind = false) noexcept
        : v(vm_ref) {
        act.kind = VM::ExecActKind::BC;
        act.prev = v.act_top;
        act.inv_id = my_vm_depth;
        act.dynwind = v.current_dynwind;
        act.entry_sp = entry_sp;
        act.entry_fp = entry_fp;
        act.fp_idx = fp_idx;
        act.snap_sp = snap_sp;
        act.cur_cl = cl;
        act.cur_bc = bc;
        act.cur_pc = pc;
        act.cur_base_off = base_off;
        act.bc_is_tail = is_tail;
        act.bc_use_live_dynwind = use_live_dynwind;
        act.bc_resume_action = resume_action;
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
        v.act_top = &act; // Unconditionally restored to act.prev in ~BcActGuard().
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
    }
    ~BcActGuard() noexcept { v.act_top = act.prev; }
    BcActGuard(const BcActGuard&) = delete;
    BcActGuard& operator=(const BcActGuard&) = delete;
};

// Composes OldAllocScope (O(1) young-block tenuring before C++ maps/subrs) + BcActGuard.
struct BcOldActGuard {
    OldAllocScope old_scope;
    BcActGuard act_guard;
    BcOldActGuard(VM& vm_ref, int my_vm_depth, size_t entry_sp, size_t entry_fp,
                  size_t fp_idx, size_t snap_sp, ClosureObj* cl, BytecodeObj* bc,
                  const uint32_t* pc, uint32_t base_off, bool is_tail,
                  ResumeAction resume_action = ResumeAction::push_value(),
                  bool use_live_dynwind = false) noexcept
        : old_scope(vm_ref.heap()),
          act_guard(vm_ref, my_vm_depth, entry_sp, entry_fp, fp_idx, snap_sp,
                    cl, bc, pc, base_off, is_tail, resume_action, use_live_dynwind) {}
};
} // namespace

[[gnu::noinline]] SCM bc_slow_apply_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off, bool is_tail,
    SCM callee, const SCM* args, size_t nargs) {
    BcOldActGuard guard(v, my_vm_depth, entry_sp, entry_fp, fp_idx, snap_sp,
                        cl, bc, pc, base_off, is_tail);
    SafeSubrArgs safe_args(v.heap(), args, nargs);
    return v.apply(callee, safe_args.data(), safe_args.size());
}

[[gnu::noinline]] SCM bc_module_ref_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off,
    SCM pair_arg, bool is_priv) {
    BcOldActGuard guard(v, my_vm_depth, entry_sp, entry_fp, fp_idx, snap_sp,
                        cl, bc, pc - 1, base_off, false, ResumeAction::safepoint_no_value());
    HandleScope hs(v.heap());
    Handle h_mod_name = hs.create(car(pair_arg));
    Handle h_sym = hs.create(cdr(pair_arg));
    SCM mod = SCM_BOOL_F;
    if (!is_priv) {
        SCM resolve_iface = v.lookup("resolve-interface");
        if (is_variable(resolve_iface) && !as_obj<VariableObj>(resolve_iface)->value.is_undefined()) {
            mod = v.call1(as_obj<VariableObj>(resolve_iface)->value, h_mod_name.get());
        }
    } else {
        if (is_variable(v.resolve_module_var) && !as_obj<VariableObj>(v.resolve_module_var)->value.is_undefined()) {
            mod = v.call1(as_obj<VariableObj>(v.resolve_module_var)->value, h_mod_name.get());
        }
    }
    SCM var = v.module_variable(mod, h_sym.get());
    if (var.is_false() || !is_variable(var) || as_obj<VariableObj>(var)->value.is_undefined()) {
        v.error(v.sym_unbound_variable, is_priv ? "@@" : "@", "Unbound variable: ~S", v.list1(h_sym));
    }
    return as_obj<VariableObj>(var)->value;
}

[[gnu::noinline]] SCM bc_sym2var_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off,
    SCM sym, SCM eval_closure, bool define_p, bool* cacheable_out) {
    BcOldActGuard guard(v, my_vm_depth, entry_sp, entry_fp, fp_idx, snap_sp,
                        cl, bc, pc - 1, base_off, false, ResumeAction::safepoint_no_value());
    return v.sym2var(sym, eval_closure, define_p, cacheable_out);
}

[[gnu::noinline]] SCM bc_lookup_env_opt_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off,
    SCM sym, SCM env) {
    BcOldActGuard guard(v, my_vm_depth, entry_sp, entry_fp, fp_idx, snap_sp,
                        cl, bc, pc - 1, base_off, false, ResumeAction::safepoint_no_value());
    return lookup_env_opt_pub(sym, env);
}

[[gnu::noinline]] bool bc_eqv_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off,
    SCM a, SCM b) {
    BcOldActGuard guard(v, my_vm_depth, entry_sp, entry_fp, fp_idx, snap_sp,
                        cl, bc, pc, base_off, false, ResumeAction::push_bool());
    return scm_eqv(a, b);
}

[[gnu::noinline]] SCM bc_prepare_dynamic_body_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off, bool is_tail,
    SCM body_pair, SCM env) {
    BcOldActGuard guard(v, my_vm_depth, entry_sp, entry_fp, fp_idx, snap_sp,
                        cl, bc, pc - 1, base_off, false, ResumeAction::safepoint_no_value());

    HandleScope hs(v.heap());
    Handle h_body = hs.create(body_pair);
    Handle h_env = hs.create(env);
    Handle h_cl = hs.create(SCM::from_obj(cl));
    SCM out_roots[4] = {h_body.get(), SCM_BOOL_F, SCM_BOOL_F, SCM_BOOL_F};
    ScmRootSpan out_span(v.heap(), out_roots, 4);
    SCM& exec_body = out_roots[0];
    SCM& transformed = out_roots[1];
    SCM& printable = out_roots[2];
    SCM& memo_expr = out_roots[3];
    bool is_cl_top_body = !cl->is_compact() &&
        (cl->full_body() == exec_body ||
         (is_pair(cl->full_body()) && is_string(car(cl->full_body())) && cdr(cl->full_body()) == exec_body));
    if (transform_internal_defines_pub(exec_body, h_env.get(), transformed,
                                       is_cl_top_body ? &printable : nullptr,
                                       is_cl_top_body ? &memo_expr : nullptr)) {
        if (is_cl_top_body && !memo_expr.is_undefined()) {
            auto* clp = as_obj<ClosureObj>(h_cl.get());
            SCM doc = (is_pair(clp->full_body()) && is_string(car(clp->full_body())) && cdr(clp->full_body()) == h_body.get())
                    ? car(clp->full_body()) : SCM_UNDEFINED;
            Handle h_doc = hs.create(doc);
            SCM b_val = h_doc.get().is_undefined() ? v.list1(out_span.rooted(3)) : v.list2(h_doc, out_span.rooted(3));
            clp = as_obj<ClosureObj>(h_cl.get());
            clp->full_body().set(v.heap(), clp, b_val);
            SCM s_val = h_doc.get().is_undefined() ? v.list1(out_span.rooted(2)) : v.list2(h_doc, out_span.rooted(2));
            clp = as_obj<ClosureObj>(h_cl.get());
            clp->full_source_body().set(v.heap(), clp, s_val);
            v.invalidate_macro_memo();
        }
        return SCM::from_obj(bytecode_compile_top_expr(transformed, h_env.get()));
    }
    SCM run_expr = (!is_pair(exec_body))
                 ? v.list1(RootedScm::from_rooted(v.builtin_begin_macro))
                 : (cdr(exec_body).is_null() ? car(exec_body) : v.cons(RootedScm::from_rooted(v.builtin_begin_macro), out_span.rooted(0)));
    return SCM::from_obj(bytecode_compile_top_expr(run_expr, h_env.get()));
}

[[gnu::noinline]] SCM bc_prepare_dynamic_set_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off, bool is_tail,
    SCM arg_exprs, SCM env) {
    BcOldActGuard guard(v, my_vm_depth, entry_sp, entry_fp, fp_idx, snap_sp,
                        cl, bc, pc - 1, base_off, false, ResumeAction::safepoint_no_value());

    HandleScope hs(v.heap());
    Handle h_args = hs.create(arg_exprs);
    Handle h_env = hs.create(env);
    Handle h_target = hs.create(car(h_args.get()));
    Handle h_val_expr = hs.create(car(cdr(h_args.get())));
    Handle h_mv = hs.create(SCM_BOOL_F);
    Handle h_prev_t = hs.create(SCM_BOOL_F);
    Handle h_expanded = hs.create(SCM_BOOL_F);
    int mlimit = 16;
    while (mlimit-- > 0 && is_pair(h_target.get()) && (is_symbol(car(h_target.get())) || is_macro(car(h_target.get())))) {
        SCM mv = is_symbol(car(h_target.get())) ? lookup_env_opt_pub(car(h_target.get()), h_env.get()) : car(h_target.get());
        if (!is_macro(mv)) break;
        h_mv.set(mv);
        MacroKind mk = as_obj<MacroObj>(h_mv.get())->kind;
        if (mk == MacroKind::BuiltinMacro) {
            if (h_mv.get() == v.builtin_begin_macro && is_pair(cdr(h_target.get())) && cdr(cdr(h_target.get())).is_null()) {
                h_target.set(car(cdr(h_target.get())));
                continue;
            }
            v.error(v.sym_syntax_error, "set!", "Bad variable in set!: ~S", v.list1(h_target));
        }
        if (mk == MacroKind::Syntax) {
            v.error(v.sym_syntax_error, "set!", "Bad variable in set!: ~S", v.list1(h_target));
        }
        h_prev_t.set(h_target.get());
        h_expanded.set(v.call2(as_obj<MacroObj>(h_mv.get())->transformer, h_target.get(), h_env.get()));
        if (as_obj<MacroObj>(h_mv.get())->kind == MacroKind::MemoizingMacro) {
            if (is_pair(h_expanded.get())) {
                memoize_macro_in_place_pub(h_prev_t.get(), h_expanded.get());
            } else if (is_symbol(h_expanded.get()) || is_variable(h_expanded.get())) {
                if (h_prev_t.get() == car(h_args.get())) {
                    set_car(h_args, h_expanded);
                    v.invalidate_macro_memo();
                } else {
                    memoize_macro_in_place_pub(h_prev_t.get(), h_expanded.get());
                }
            }
        }
        if (is_variable(h_expanded.get()) || is_symbol(h_expanded.get()) || is_pair(h_expanded.get())) {
            h_target.set(h_expanded.get());
        } else {
            v.error(v.sym_syntax_error, "set!", "Bad variable in set!: ~S", v.list1(h_target));
        }
    }
    SCM expr_to_run;
    if (is_pair(h_target.get())) {
        if (scm_ilength(h_target.get()) < 0) {
            v.error(v.sym_syntax_error, "set!", "Bad target in set!: ~S", v.list1(h_target));
        }
        Handle h_tcar = hs.create(car(h_target.get()));
        Handle h_setter_call = hs.create(v.list2(RootedScm::from_rooted(v.subr_setter), h_tcar));
        Handle h_val_tail = hs.create(v.list1(h_val_expr));
        Handle h_call_args = hs.create(scm_append2(cdr(h_target.get()), h_val_tail.get()));
        expr_to_run = v.cons(h_setter_call, h_call_args);
    } else if (is_symbol(h_target.get()) || is_variable(h_target.get())) {
        expr_to_run = v.list3(RootedScm::from_rooted(v.builtin_set_x_macro), h_target, h_val_expr);
    } else {
        v.error(v.sym_syntax_error, "set!", "Bad variable in set!: ~S", v.list1(h_target));
    }
    return SCM::from_obj(bytecode_compile_top_expr(expr_to_run, h_env.get()));
}

// Check if bc->globals[gi] cache is still valid wrt module_epoch & symbol def_epoch

[[gnu::noinline]] bool bc_check_fast_sym_epoch(VM& v, ClosureObj* cl, BytecodeObj*& bc, bool allow_recompile) {
    bool shadowed = false;
    for (size_t gi = 0; gi < bc->global_syms.size(); ++gi) {
        SCM sym = bc->global_syms[gi];
        if (!is_symbol(sym)) continue;
        if (v.fast_builtin_sym_flags.find(sym) == v.fast_builtin_sym_flags.end()) continue;
        bool saw_binder = false;
        SCM cur_v = v.sym2var_pure(sym, bc->eval_closure, &saw_binder);
        auto fvit = is_variable(cur_v) ? v.fast_builtin_vars.find(cur_v) : v.fast_builtin_vars.end();
        if (saw_binder || !is_variable(cur_v) || fvit == v.fast_builtin_vars.end()) {
            shadowed = true;
            break;
        }
        // Verify cur_v matches the exact FastBuiltinId compiled for globals[gi] (catching
        // e.g. (guile) map -> (srfi srfi-1) map even after module_epoch wipes bc->globals[gi]).
        if (gi < bc->compiled_fast_ids.size() && bc->compiled_fast_ids[gi] != 0 &&
            fvit->second != bc->compiled_fast_ids[gi]) {
            shadowed = true;
            break;
        }
        // Verify cur_v belongs to THIS exact fast-builtin symbol (catching `<` -> `=` aliasing
        // even after module_epoch wipes bc->globals[gi] to SCM_BOOL_F).
        auto sit = v.fast_builtin_var_syms.find(cur_v);
        if (sit == v.fast_builtin_var_syms.end() || sit->second != sym) {
            shadowed = true;
            break;
        }
        // If bc->globals[gi] already cached a different VariableObj, mark shadowed!
        SCM cached_v = bc->globals[gi];
        if (is_variable(cached_v) && cur_v != cached_v) {
            shadowed = true;
            break;
        }
    }
    bc->fast_sym_epoch = v.fast_sym_epoch;
    if (!shadowed) {
        return true;
    }
    bc->has_shadowed_fast_op = true;
    // Invalidate any stale JIT code / cluster on bc so shadowed module bindings are always honored.
    jit_invalidate_bytecode(bc);
    if (cl->is_compact() && (cl->flags & OBJ_FLAG_JIT_FAST)) {
        cl->clear_compact_jit_entry();
    }
    if (!cl->is_compact() && !bc->is_child_closure && is_pair(cl->full_body())) {
        HandleScope hs(v.heap());
        Handle h_old_bc = hs.create(SCM::from_obj(bc));
        Handle h_cl = hs.create(SCM::from_obj(cl));
        cl->bytecode.set(v.heap(), cl, SCM_BOOL_F);
        if (allow_recompile) {
            OldAllocScope old_scope(v.heap());
            if (bytecode_compile_closure(as_obj<ClosureObj>(h_cl.get())) &&
                is_bytecode(as_obj<ClosureObj>(h_cl.get())->bytecode)) {
                bc = as_obj<BytecodeObj>(as_obj<ClosureObj>(h_cl.get())->bytecode);
            }
        }
        (void)h_old_bc;
    }
    // Always safe to execute in Bytecode VM (fast opcodes check !bc->has_shadowed_fast_op).
    return true;
}

[[gnu::noinline]] SCM bc_slow_global_call_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off, bool is_tail,
    uint16_t gi, SCM a0, SCM a1, SCM a2, size_t na, ResumeAction resume_action) {
    BcOldActGuard guard(v, my_vm_depth, entry_sp, entry_fp, fp_idx, snap_sp,
                        cl, bc, pc, base_off, is_tail, resume_action);
    SCM args[3] = {a0, a1, a2};
    ScmRootSpan arg_span(v.heap(), args, na);
    HandleScope hs(v.heap());
    Handle h_bc = hs.create(SCM::from_obj(bc));
    SCM gvar = bc->globals[gi];
    if (!bc_global_cache_valid(v, bc, gi)) {
        bool cacheable = true;
        gvar = v.sym2var(bc->global_syms[gi], bc->eval_closure, false, &cacheable);
        bc = as_obj<BytecodeObj>(h_bc.get());
        if (is_variable(gvar)) {
            if (cacheable) bc_global_cache_store(v, bc, gi, gvar);
        } else {
            Handle h_s = hs.create(bc->global_syms[gi]);
            v.error(v.sym_unbound_variable, nullptr, "Unbound variable: ~S", v.list1(h_s), SCM_BOOL_F);
        }
    }
    SCM proc = as_obj<VariableObj>(gvar)->value;
    if (proc.is_undefined()) { Handle h_s = hs.create(bc->global_syms[gi]); v.error(v.sym_unbound_variable, nullptr, "Unbound variable: ~S", v.list1(h_s), SCM_BOOL_F); }
    return v.apply(proc, args, na);
}


[[gnu::noinline]] SCM bc_slow_global_call_n_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off,
    uint16_t gi, const SCM* args, size_t na) {
    BcOldActGuard guard(v, my_vm_depth, entry_sp, entry_fp, fp_idx, snap_sp,
                        cl, bc, pc, base_off, false);
    return bc_slow_global_call_n(v, bc, gi, args, na);
}

[[gnu::noinline]] uint64_t bc_jit_invoke_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off, bool is_tail,
    ClosureObj* tcl, BytecodeObj* tbc, const SCM* args, size_t nargs) {
    BcActGuard guard(v, my_vm_depth, entry_sp, entry_fp, fp_idx, snap_sp,
                     cl, bc, pc, base_off, is_tail);
    return jit_invoke(tcl, tbc, args, nargs);
}

[[gnu::noinline]] void bc_deliver_signals_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off) {
    BcOldActGuard guard(v, my_vm_depth, entry_sp, entry_fp, fp_idx, snap_sp,
                        cl, bc, pc, base_off, false, ResumeAction::safepoint_no_value());
    v.deliver_pending_signals();
}

[[gnu::noinline]] void bc_switch_dynwind_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off,
    SCM target_dw, bool do_switch, bool check_sig) {
    // When do_switch is true, record pc - 1 + use_live_dynwind=true so a continuation captured
    // inside an after/before thunk resumes at OP_DYN_GUARD_POP with the live post-thunk dynwind
    // instead of re-entering already-unwound frames or skipping remaining unwinds!
    BcOldActGuard guard(v, my_vm_depth, entry_sp, entry_fp, fp_idx, snap_sp,
                        cl, bc, do_switch ? (pc - 1) : pc, base_off, false,
                        ResumeAction::safepoint_no_value(), do_switch);
    if (do_switch) {
        switch_dynwind_pub(target_dw);
    }
    if (check_sig && v.async_block_count == 0) {
        v.check_pending_signals();
    }
}

[[gnu::noinline]] SCM bc_goops_resolve_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off, bool is_tail,
    SCM callee, const SCM* args, size_t nargs, bool& is_clo) {
    BcOldActGuard guard(v, my_vm_depth, entry_sp, entry_fp, fp_idx, snap_sp,
                        cl, bc, pc, base_off, is_tail);
    return goops_resolve_generic(callee, args, nargs, is_clo);
}


[[gnu::noinline]] SCM bc_call_subr_with_act(
    VM& v, int my_vm_depth, size_t entry_sp, size_t entry_fp, size_t fp_idx, size_t snap_sp,
    ClosureObj* cl, BytecodeObj* bc, const uint32_t* pc, uint32_t base_off, bool is_tail,
    SubrObj* sb, const SCM* args, size_t nargs) {
    BcActGuard guard(v, my_vm_depth, entry_sp, entry_fp, fp_idx, snap_sp,
                     cl, bc, pc, base_off, is_tail);
    if (SCM::from_obj(sb) == v.subr_gc && nargs == 0) [[unlikely]] {
        // Run before-gc-hook (with re-entrancy guard) before collecting.
        if (!v.in_before_gc_hook && is_hook(v.before_gc_hook) &&
            !as_obj<HookObj>(v.before_gc_hook)->procs.is_null()) {
            v.in_before_gc_hook = true;
            struct ResetBeforeGc {
                bool& flag;
                ~ResetBeforeGc() { flag = false; }
            } reset_guard{v.in_before_gc_hook};
            HandleScope hs(v.heap());
            Handle h_procs = hs.create(scm_list_copy(as_obj<HookObj>(v.before_gc_hook)->procs));
            while (is_pair(h_procs.get())) {
                v.call0(car(h_procs.get()));
                h_procs.set(cdr(h_procs.get()));
            }
        }
        // Direct (gc) call from run_bytecode_loop: all live bytecode state is precisely
        // rooted (eng.stack/frames/active_cl/loop_roots/act_top), and all caller frames'
        // callee-saved registers live at/above top_skip->hi. Skipping run_bytecode_loop's
        // dead working registers & spill frame prevents stale bytecode temporaries from
        // pinning unreachable guarded/weak objects.
        if (const GcSkipStackRange* top_skip = v.heap().top_skip_stack_range(); top_skip != nullptr) {
            v.heap().collect_major_from_scan_lo(reinterpret_cast<const uintptr_t*>(top_skip->hi));
        } else {
            v.heap().collect();
        }
        v.check_pending_signals();
        return SCM_UNSPECIFIED;
    }
    if (sb->raw_varargs || (!sb->rst && static_cast<int>(nargs) == sb->req + sb->opt)) {
        SafeSubrArgs safe_args(v.heap(), args, nargs);
        return v.call_subr(sb, safe_args.data(), safe_args.size());
    }
    return call_subr_padded(v, sb, args, nargs);
}

[[gnu::noinline]] SCM bc_slow_global_call_n(VM& v, BytecodeObj* bc, uint16_t gi,
                                                   const SCM* args_p, size_t na) {
    // Snapshot args_p BEFORE sym2var (which may invoke a Scheme module binder and reallocate eng.stack!)
    SCM tmp[16];
    ScmRootVec big_args(v.heap());
    const SCM* safe_args = tmp;
    if (na <= 16) {
        for (size_t i = 0; i < na; ++i) tmp[i] = args_p[i];
    } else {
        big_args.assign(args_p, args_p + na);
        safe_args = big_args.data();
    }
    ScmRootSpan tmp_span(v.heap(), tmp, na <= 16 ? na : 0);
    HandleScope hs(v.heap());
    Handle h_bc = hs.create(SCM::from_obj(bc));
    SCM gvar = bc->globals[gi];
    if (!bc_global_cache_valid(v, bc, gi)) {
        bool cacheable = true;
        gvar = v.sym2var(bc->global_syms[gi], bc->eval_closure, false, &cacheable);
        bc = as_obj<BytecodeObj>(h_bc.get());
        if (is_variable(gvar)) {
            if (cacheable) bc_global_cache_store(v, bc, gi, gvar);
        } else {
            Handle h_s = hs.create(bc->global_syms[gi]);
            v.error(v.sym_unbound_variable, nullptr, "Unbound variable: ~S", v.list1(h_s), SCM_BOOL_F);
        }
    }
    SCM proc = as_obj<VariableObj>(gvar)->value;
    if (proc.is_undefined()) { Handle h_s = hs.create(bc->global_syms[gi]); v.error(v.sym_unbound_variable, nullptr, "Unbound variable: ~S", v.list1(h_s), SCM_BOOL_F); }
    return v.apply(proc, safe_args, na);
}

// Out-of-line helper so temporary SCM arrays (tmp[16]) don't linger on run_bytecode_loop's C++ stack across GC!
[[gnu::noinline]] SCM call_subr_padded(VM& v, SubrObj* sb, const SCM* args, size_t nargs) {
    int req = sb->req, opt = sb->opt;
    size_t fixed = static_cast<size_t>(req + opt);
    if (!sb->rst) {
        if (fixed <= 16) {
            SCM tmp[16];
            for (size_t i = 0; i < nargs; ++i) tmp[i] = args[i];
            for (size_t i = nargs; i < fixed; ++i) tmp[i] = SCM_UNDEFINED;
            ScmRootSpan span(v.heap(), tmp, nargs);
            return v.call_subr(sb, tmp, nargs);
        }
        ScmRootVec padded(v.heap(), fixed);
        for (size_t i = 0; i < nargs; ++i) padded.push_back(args[i]);
        for (size_t i = nargs; i < fixed; ++i) padded.push_back(SCM_UNDEFINED);
        return v.call_subr(sb, padded.data(), nargs);
    }
    HandleScope hs(v.heap());
    Handle h_sb = hs.create(SCM::from_obj(sb));
    if (fixed < 16) {
        SCM tmp[16];
        size_t keep = std::min<size_t>(nargs, fixed);
        for (size_t i = 0; i < keep; ++i) tmp[i] = args[i];
        for (size_t i = keep; i < fixed; ++i) tmp[i] = SCM_UNDEFINED;
        tmp[fixed] = SCM_EOL;
        ScmRootSpan span(v.heap(), tmp, fixed + 1);
        size_t rest_n = nargs > fixed ? nargs - fixed : 0;
        tmp[fixed] = rest_n > 0 ? v.list_n_rooted(args + fixed, rest_n) : SCM_EOL;
        return v.call_subr(as_obj<SubrObj>(h_sb.get()), tmp, fixed + 1);
    }
    ScmRootVec padded(v.heap(), fixed + 1);
    size_t keep = std::min<size_t>(nargs, fixed);
    for (size_t i = 0; i < keep; ++i) padded.push_back(args[i]);
    for (size_t i = keep; i < fixed; ++i) padded.push_back(SCM_UNDEFINED);
    padded.push_back(SCM_EOL);
    size_t rest_n = nargs > fixed ? nargs - fixed : 0;
    padded[fixed] = rest_n > 0 ? v.list_n_rooted(args + fixed, rest_n) : SCM_EOL;
    return v.call_subr(as_obj<SubrObj>(h_sb.get()), padded.data(), fixed + 1);
}

// Unified reified-environment materializer shared by L_REIFY_ENV & L_CHECK_MACRO.
// Uses loop-hoisted Handles and reloads cl/stack pointers after every allocation.
SCM reify_env_from_desc(VM& v, BytecodeEngine& eng, size_t base_off, SCM desc_scm,
                        ClosureObj* cl, bool record_wb, ScmRootVec* wb_elts) {
    if (desc_scm.is_null()) {
        return cl->get_env();
    }
    OldAllocScope old_scope(v.heap());
    HandleScope hs(v.heap());
    Handle h_cl = hs.create(SCM::from_obj(cl));
    Handle h_desc = hs.create(desc_scm);
    Handle h_env_out = hs.create(cl->get_env());
    Handle h_nh = hs.create(SCM_EOL);
    Handle h_nt = hs.create(SCM_EOL);
    Handle h_vh = hs.create(SCM_EOL);
    Handle h_vt = hs.create(SCM_EOL);
    Handle h_sym = hs.create(SCM_BOOL_F);
    Handle h_val = hs.create(SCM_BOOL_F);
    Handle h_nc = hs.create(SCM_EOL);
    Handle h_vc = hs.create(SCM_EOL);
    Handle h_tmp = hs.create(SCM_EOL);
    size_t dlen = as_obj<VectorObj>(h_desc.get())->elts.size();
    for (size_t i = 0; i + 1 < dlen; i += 2) {
        auto* dv = as_obj<VectorObj>(h_desc.get());
        SCM sym = dv->elts[i];
        ReifiedBindingTag rtag = ReifiedBindingTag::decode(dv->elts[i + 1]);
        auto* cur_cl = as_obj<ClosureObj>(h_cl.get());
        const SCM* cur_upvals = nullptr;
        if (cur_cl->get_inline_upval_cnt() > 0) {
            cur_upvals = cur_cl->inline_upvals_ptr();
        } else {
            SCM uv = cur_cl->get_upvals_vec();
            cur_upvals = is_vector(uv) ? as_obj<VectorObj>(uv)->elts.data() : nullptr;
        }
        // For CellCar and CellCdr, prepend a live 1-binding frame pointing directly
        // to the mutable PairObj cell so local-eval `(set! ...)` mutates the original cell!
        if (rtag.kind == ReifiedBindingKind::CellCar || rtag.kind == ReifiedBindingKind::CellCdr) {
            h_sym.set(sym);
            h_val.set(cur_upvals[rtag.idx]);
            h_tmp.set((rtag.kind == ReifiedBindingKind::CellCar)
                          ? v.cons(h_sym, SCM_EOL_R)
                          : v.cons(SCM_BOOL_F_R, h_sym));
            h_tmp.set(v.cons(h_tmp, h_val));
            h_env_out.set(v.cons(h_tmp, h_env_out));
            continue;
        }
        SCM val = (rtag.kind == ReifiedBindingKind::Local)
                ? eng.stack[base_off + rtag.idx]
                : cur_upvals[rtag.idx];
        bool do_wb = (record_wb && wb_elts != nullptr &&
                      rtag.kind == ReifiedBindingKind::Local && !is_box(val));
        h_sym.set(sym);
        h_val.set(val);
        h_nc.set(v.cons(h_sym, SCM_EOL_R));
        h_vc.set(v.cons(h_val, SCM_EOL_R));
        if (do_wb) {
            wb_elts->push_back(SCM::from_fixnum(static_cast<int64_t>(rtag.idx)));
            wb_elts->push_back(h_vc.get());
        }
        if (h_nh.get().is_null()) {
            h_nh.set(h_nc.get()); h_nt.set(h_nc.get());
            h_vh.set(h_vc.get()); h_vt.set(h_vc.get());
        } else {
            set_cdr(h_nt, h_nc);
            h_nt.set(h_nc.get());
            set_cdr(h_vt, h_vc);
            h_vt.set(h_vc.get());
        }
    }
    if (h_nh.get().is_null()) {
        return h_env_out.get();
    }
    h_tmp.set(v.cons(h_nh, h_vh));
    return v.cons(h_tmp, h_env_out);
}

} // namespace guile::bc_detail
