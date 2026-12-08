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

// Bytecode VM computed-goto opcode slice: Calls (L_CALL, L_TAIL_CALL, L_TAIL_CALL_NO_SIG, L_RETURN).
// Included directly inside run_bytecode_loop() to preserve single-function
// hardware register allocation and zero-overhead computed-goto dispatch.

        L_CALL: {
            size_t nargs = dec_u24(insn);
            size_t fn_slot = sp_idx - 1 - nargs;
            SCM callee = stk[fn_slot];
            if (is_closure(callee)) [[likely]] {
                auto* tcl = as_obj<ClosureObj>(callee);
                if (is_bytecode(tcl->bytecode)) [[likely]] {
                    auto* tbc = as_obj<BytecodeObj>(tcl->bytecode);
                    if (tbc->has_memo_macro && !tbc->is_child_closure && tbc->compiled_memo_epoch != v.macro_memo_epoch &&
                        !tcl->is_compact() && is_pair(tcl->full_body())) [[unlikely]] {
                        bool defer = false;
                        if (tbc->memo_dirty == 0) {
                            tbc->compiled_memo_epoch = v.macro_memo_epoch;
                            defer = true;
                        } else if (!tbc->dyn_body_dirty && tbc->code.size() > 512) {
                            if (tbc->memo_dirty < 16 && (jit_bc_is_valid(tbc) || ++tbc->memo_calls < 256)) {
                                defer = true;
                            }
                        }
                        if (!defer) {
                            sync_gc();
                            {
                                OldAllocScope old_scope(v.heap());
                                tcl->bytecode.set(v.heap(), tcl, SCM_BOOL_F);
                                if (bytecode_compile_closure(tcl) && is_bytecode(tcl->bytecode)) {
                                    tbc = as_obj<BytecodeObj>(tcl->bytecode);
                                }
                            }
                            RELOAD_STK();
                        }
                    }
                    bool fast_ok = true;
                    if (tbc->fast_sym_epoch != 0 && tbc->fast_sym_epoch != v.fast_sym_epoch) [[unlikely]] {
                        sync_gc();
                        fast_ok = bc_check_fast_sym_epoch(v, tcl, tbc);
                        RELOAD_STK();
                    }
                    if (tbc->has_param_call && !tbc->all_locals_boxed && !tcl->is_compact() &&
                        !tbc->is_child_closure && is_pair(tcl->full_body())) [[unlikely]] {
                        bool has_mac = false;
                        for (size_t mi = 0; mi < nargs; ++mi) {
                            if (is_macro(stk[fn_slot + 1 + mi])) { has_mac = true; break; }
                        }
                        if (has_mac) [[unlikely]] {
                            sync_gc();
                            {
                                OldAllocScope old_scope(v.heap());
                                tcl->bytecode.set(v.heap(), tcl, SCM_BOOL_F);
                                if (bytecode_compile_closure(tcl, true) && is_bytecode(tcl->bytecode)) {
                                    tbc = as_obj<BytecodeObj>(tcl->bytecode);
                                }
                            }
                            RELOAD_STK();
                        }
                    }
                    const bool jit_arity_ok = tbc->has_rest
                                            ? (nargs >= tbc->arity_req && tbc->arity_req <= 15)
                                            : (nargs == tbc->arity_req && tbc->arity_req <= 16);
                    if (fast_ok && jit_arity_ok) [[likely]] {
                        if (v.jit_enabled && (tbc->code.size() > 4 || tbc->has_loop) && tbc->num_upvals <= 256 && v.fast_arith_ok && v.fast_core_ok && !v.debug_opts.debug && !tbc->has_shadowed_fast_op) {
                            uint64_t jr = JIT_BAILOUT;
                            bool ran_jit = false;
                            if (jit_bc_is_valid(tbc)) {
                                sync_gc();
                                jr = bc_jit_invoke_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, fn_slot,
                                                            cl, bc, pc, base_off, false,
                                                            tcl, tbc, stk + fn_slot + 1, nargs);
                                ran_jit = true;
                                RELOAD_STK();
                            } else if (!tbc->is_jit_declined() &&
                                       (++tbc->jit_calls >= (tbc->has_memo_macro ? (tbc->has_loop ? 16u : (tbc->code.size() > 512 ? 320u : 64u)) : v.jit_threshold) ||
                                        (tbc->has_loop && !tbc->has_memo_macro))) {
                                sync_gc();
                                bool compiled;
                                {
                                    OldAllocScope old_scope(v.heap());
                                    compiled = jit_try_compile(tcl, tbc);
                                }
                                RELOAD_STK();
                                if (compiled) {
                                    jr = bc_jit_invoke_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, fn_slot,
                                                                cl, bc, pc, base_off, false,
                                                                tcl, tbc, stk + fn_slot + 1, nargs);
                                    ran_jit = true;
                                    RELOAD_STK();
                                }
                            }
                            if (ran_jit) {
                                if ((jr & 1ULL) == 0) [[likely]] {
                                    stk[fn_slot] = SCM(jr);
                                    sp_idx = fn_slot + 1;
                                    if (v.has_pending_signals_or_asyncs()) [[unlikely]] {
                                        sync_gc();
                                        bc_deliver_signals_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                                                    cl, bc, pc, base_off);
                                        RELOAD_STK();
                                    }
                                    refresh_bc_fast_ok();
                                    DISPATCH();
                                }
                                if (jr == JIT_DEOPT) [[unlikely]] {
                                    if (!v.pending_deopt_frames.empty()) {
                                        eng.ensure_frames(fp_idx + v.pending_deopt_frames.size() + 16);
                                        eng.frames[fp_idx++] = {SCM::from_obj(cl), SCM::from_obj(bc), pc, base_off, static_cast<uint32_t>(fn_slot)};
                                        install_pending_deopt_frames(fn_slot + 1);
                                        RELOAD_STK();
                                        if (v.has_pending_signals_or_asyncs()) [[unlikely]] {
                                            sync_gc();
                                            bc_deliver_signals_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                                                        cl, bc, pc, base_off);
                                            RELOAD_STK();
                                        }
                                        refresh_bc_fast_ok();
                                        DISPATCH();
                                    }
                                }
                                if (jr == JIT_SIG_BAILOUT) [[unlikely]] {
                                    bool direct_call_op = (pc > bc->code.data() &&
                                                           dec_op(*(pc - 1)) == OP_CALL &&
                                                           dec_u24(*(pc - 1)) == nargs);
                                    if (!direct_call_op) {
                                        sync_gc();
                                        SCM h, arg_list;
                                        {
                                            OldAllocScope old_scope(v.heap());
                                            HandleScope hs(v.heap());
                                            arg_list = v.list_n_rooted(stk + fn_slot + 1, nargs);
                                            Handle h_al = hs.create(arg_list);
                                            h = eng.get_sig_resume_apply_helper();
                                            arg_list = h_al.get();
                                        }
                                        eng.ensure_stack(fn_slot + 6);
                                        RELOAD_STK();
                                        SCM live_callee = stk[fn_slot];
                                        stk[fn_slot] = h;
                                        stk[fn_slot + 1] = live_callee;
                                        stk[fn_slot + 2] = arg_list;
                                        sp_idx = fn_slot + 3;
                                        insn = enc_u24(OP_CALL, 2);
                                        goto L_CALL;
                                    }
                                    sync_gc();
                                    bc_deliver_signals_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                                                cl, bc, pc - 1, base_off);
                                    RELOAD_STK();
                                    refresh_bc_fast_ok();
                                    callee = stk[fn_slot];
                                    tcl = as_obj<ClosureObj>(callee);
                                    if (!is_bytecode(tcl->bytecode)) goto L_CALL;
                                    tbc = as_obj<BytecodeObj>(tcl->bytecode);
                                    if (tbc->fast_sym_epoch != 0 && tbc->fast_sym_epoch != v.fast_sym_epoch) [[unlikely]] {
                                        sync_gc();
                                        fast_ok = bc_check_fast_sym_epoch(v, tcl, tbc);
                                        RELOAD_STK();
                                    }
                                }
                            }
                        }
                        if (!tbc->has_rest && nargs == tbc->arity_req) [[likely]] {
                            size_t max_frames = (v.debug_opts.stack > 0) ? v.debug_opts.stack : 65536;
                            if (fp_idx >= max_frames) [[unlikely]] {
                                size_t eff_limit = max_frames;
                                if (tbc->is_internal_helper) {
                                    eff_limit = max_frames + 128;
                                } else {
                                    for (SCM dwc = v.current_dynwind; is_a<DynWindObj>(dwc, ObjTag::DynWind);
                                         dwc = as_obj<DynWindObj>(dwc)->parent) {
                                        if (as_obj<DynWindObj>(dwc)->kind == DynWindKind::FlagReset) {
                                            eff_limit = max_frames + 64;
                                            break;
                                        }
                                    }
                                }
                                if (fp_idx >= eff_limit) {
                                    sync_gc();
                                    v.error(v.make_symbol("stack-overflow"), nullptr, "Stack overflow", SCM_EOL, SCM_BOOL_F);
                                }
                            }
                            eng.ensure_frames(fp_idx + 2);
                            eng.frames[fp_idx++] = {SCM::from_obj(cl), SCM::from_obj(bc), pc, base_off, static_cast<uint32_t>(fn_slot)};
                            uint32_t new_base = static_cast<uint32_t>(fn_slot + 1);
                            eng.ensure_stack(static_cast<size_t>(new_base) + tbc->max_locals + tbc->max_stack);
                            RELOAD_STK();
                            for (size_t i = nargs; i < tbc->max_locals; ++i) stk[new_base + i] = SCM_UNSPECIFIED;
                            load_frame_regs(tcl, tbc);
                            base_off = new_base;
                            sp_idx = new_base + tbc->max_locals;
                            pc = tbc->code.data();
                            DISPATCH();
                        }
                    }
                    {
                        size_t max_frames = (v.debug_opts.stack > 0) ? v.debug_opts.stack : 65536;
                        if (fp_idx >= max_frames) [[unlikely]] {
                            size_t eff_limit = max_frames;
                            if (tbc->is_internal_helper) {
                                eff_limit = max_frames + 128;
                            } else {
                                for (SCM dwc = v.current_dynwind; is_a<DynWindObj>(dwc, ObjTag::DynWind);
                                     dwc = as_obj<DynWindObj>(dwc)->parent) {
                                    if (as_obj<DynWindObj>(dwc)->kind == DynWindKind::FlagReset) {
                                        eff_limit = max_frames + 64;
                                        break;
                                    }
                                }
                            }
                            if (fp_idx >= eff_limit) {
                                sync_gc();
                                v.error(v.make_symbol("stack-overflow"), nullptr, "Stack overflow", SCM_EOL, SCM_BOOL_F);
                            }
                        }
                    }
                    uint32_t new_base = static_cast<uint32_t>(fn_slot + 1);
                    setup_closure_args_from_stack(tcl, tbc, new_base, fn_slot + 1, nargs);
                    eng.ensure_frames(fp_idx + 2);
                    eng.frames[fp_idx++] = {SCM::from_obj(cl), SCM::from_obj(bc), pc, base_off, static_cast<uint32_t>(fn_slot)};
                    RELOAD_STK();
                    load_frame_regs(tcl, tbc);
                    base_off = new_base;
                    sp_idx = new_base + tbc->max_locals;
                    pc = tbc->code.data();
                    DISPATCH();
                }
                {
                    sync_gc();
                    bool compiled;
                    {
                        OldAllocScope old_scope(v.heap());
                        compiled = bytecode_compile_closure(tcl);
                    }
                    RELOAD_STK();
                    if (compiled) {
                        goto L_CALL;
                    }
                }
            } else if (is_proc_with_setter(callee)) {
                stk[fn_slot] = as_obj<ProcWithSetterObj>(callee)->getter;
                goto L_CALL;
            } else if (is_subr(callee)) {
                auto* sb = as_obj<SubrObj>(callee);
                if (sb->special == SpecialSubr::None) {
                    int req = sb->req, opt = sb->opt;
                    if (static_cast<int>(nargs) >= req && (sb->rst || static_cast<int>(nargs) <= req + opt)) {
                        sync_gc();
                        SCM r = bc_call_subr_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, fn_slot,
                                                      cl, bc, pc, base_off, false, sb, stk + fn_slot + 1, nargs);
                        RELOAD_STK();
                        refresh_bc_fast_ok();
                        stk[fn_slot] = r;
                        sp_idx = fn_slot + 1;
                        DISPATCH();
                    }
                } else if (sb->special == SpecialSubr::CallCC) {
                    if (nargs != 1) { sync_gc(); v.wrong_num_args("call-with-current-continuation", callee); }
                    sync_gc();
                    SCM k_scm;
                    {
                        OldAllocScope old_scope(v.heap());
                        HandleScope hs(v.heap());
                        Handle h_k = hs.create(SCM::from_obj(v.heap().alloc<ContinuationObj>(v.current_dynwind)));
                        auto* k = as_obj<ContinuationObj>(h_k.get());
                        k->stack_id.set(v.heap(), k, v.current_stack_id);
                        k->owner_thread.set(v.heap(), k, v.current_thread_);
                        k->vm_depth = my_vm_depth;
                        k->set_stack_snap(v.heap(), eng.stack.data() + entry_sp, fn_slot - entry_sp);
                        size_t n_frames = fp_idx - entry_fp;
                        k->reserve_frames_snap(n_frames + 1);
                        for (size_t i = 0; i < n_frames; ++i) {
                            const auto& fr = eng.frames[entry_fp + i];
                            auto* fbc = as_obj<BytecodeObj>(fr.bytecode);
                            k->push_frame_snap(v.heap(), {
                                fr.closure, fr.bytecode,
                                static_cast<uint32_t>(fr.pc - fbc->code.data()),
                                static_cast<uint32_t>(fr.base_off - entry_sp),
                                static_cast<uint32_t>(fr.ret_slot - entry_sp)
                            });
                        }
                        k->push_frame_snap(v.heap(), {
                            SCM::from_obj(cl), SCM::from_obj(bc),
                            static_cast<uint32_t>(pc - bc->code.data()),
                            static_cast<uint32_t>(base_off - entry_sp),
                            0
                        });
                        ctrl.capture_or_attach_outer(k);
                        k_scm = h_k.get();
                    }
                    RELOAD_STK();
                    stk[fn_slot] = stk[fn_slot + 1];
                    stk[fn_slot + 1] = k_scm;
                    sp_idx = fn_slot + 2;
                    insn = enc_u24(OP_CALL, 1);
                    goto L_CALL;
                } else if (sb->special == SpecialSubr::DynamicWind) {
                    if (nargs != 3) { sync_gc(); v.wrong_num_args("dynamic-wind", callee); }
                    if (!v.is_procedure(stk[fn_slot + 1])) { sync_gc(); v.wrong_type_arg("dynamic-wind", 1, stk[fn_slot + 1], "procedure"); }
                    if (!v.is_procedure(stk[fn_slot + 2])) { sync_gc(); v.wrong_type_arg("dynamic-wind", 2, stk[fn_slot + 2], "procedure"); }
                    if (!v.is_procedure(stk[fn_slot + 3])) { sync_gc(); v.wrong_type_arg("dynamic-wind", 3, stk[fn_slot + 3], "procedure"); }
                    sync_gc();
                    SCM h;
                    {
                        OldAllocScope old_scope(v.heap());
                        h = eng.get_dynwind_helper();
                    }
                    RELOAD_STK();
                    stk[fn_slot] = h;
                    goto L_CALL;
                } else if (sb->special == SpecialSubr::Apply) {
                    if (nargs < 2) { sync_gc(); v.wrong_num_args("apply", callee); }
                    SCM target = stk[fn_slot + 1];
                    if (!v.is_procedure(target)) { sync_gc(); v.wrong_type_arg("apply", 1, target, "procedure"); }
                    SCM last = stk[fn_slot + nargs];
                    int64_t llen = scm_ilength(last);
                    if (llen < 0) { sync_gc(); v.wrong_type_arg("apply", static_cast<int>(nargs), last, "proper list"); }
                    size_t fixed = nargs - 2;
                    size_t total = fixed + static_cast<size_t>(llen);
                    if (total > MAX_U24) { sync_gc(); v.out_of_range("apply", last); }
                    try {
                        eng.ensure_stack(fn_slot + 1 + total + bc->max_stack);
                    } catch (const std::bad_alloc&) {
                        sync_gc();
                        v.out_of_range("apply", last);
                    }
                    RELOAD_STK();
                    stk[fn_slot] = target;
                    if (fixed > 0) std::memmove(stk + fn_slot + 1, stk + fn_slot + 2, fixed * sizeof(SCM));
                    size_t pos = fn_slot + 1 + fixed;
                    while (is_pair(last)) { stk[pos++] = car(last); last = cdr(last); }
                    sp_idx = pos;
                    insn = enc_u24(OP_CALL, static_cast<uint32_t>(total));
                    goto L_CALL;
                } else if (sb->special != SpecialSubr::None) {
                    SpecialSubrOutcome sr = try_special_subr(sb, callee, fn_slot, nargs, false);
                    if (sr == SpecialSubrOutcome::Redispatch) goto L_CALL;
                    if (sr == SpecialSubrOutcome::ValueProduced) DISPATCH();
                }
            } else if (is_struct(callee)) {
                auto* gso = as_obj<StructObj>(callee);
                if (!gso->is_compact()) {
                    if (gso->full_gf_cache_tag() == gso->full_entity_proc() && is_closure(gso->full_gf_cache_clo())) [[likely]] {
                        if (nargs == 1 && gso->full_gf_cache_cls1().is_undefined() && is_struct(stk[fn_slot + 1])) [[likely]] {
                            SCM c0 = as_obj<StructObj>(stk[fn_slot + 1])->vtable;
                            if (c0 == gso->full_gf_cache_cls0() && (struct_class_flags(c0) & CLASSF_GOOPS_VALID)) [[likely]] {
                                stk[fn_slot] = gso->full_gf_cache_clo();
                                goto L_CALL;
                            }
                        } else if (nargs == 2 && is_struct(stk[fn_slot + 1]) && is_struct(stk[fn_slot + 2])) {
                            SCM c0 = as_obj<StructObj>(stk[fn_slot + 1])->vtable;
                            SCM c1 = as_obj<StructObj>(stk[fn_slot + 2])->vtable;
                            if (c0 == gso->full_gf_cache_cls0() && c1 == gso->full_gf_cache_cls1() &&
                                (struct_class_flags(c0) & CLASSF_GOOPS_VALID) &&
                                (struct_class_flags(c1) & CLASSF_GOOPS_VALID)) [[likely]] {
                                stk[fn_slot] = gso->full_gf_cache_clo();
                                goto L_CALL;
                            }
                        }
                    }
                    // Check ONLY the object's own class flags (`gso->vtable`), NOT `gso->full_vtable_flags()`,
                    // so calling a class object like `(<generic> 1)` raises Wrong type to apply!
                    uint32_t of = struct_class_flags(gso->vtable);
                    if ((of & CLASSF_PURE_GENERIC) ||
                        (((of & CLASSF_ENTITY) || gso->is_entity) && is_pair(gso->get_entity_proc()))) {
                        sync_gc();
                        bool is_clo = false;
                        SCM resolved = bc_goops_resolve_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, fn_slot,
                                                                 cl, bc, pc, base_off, false,
                                                                 callee, stk + fn_slot + 1, nargs, is_clo);
                        RELOAD_STK();
                        refresh_bc_fast_ok();
                        if (is_clo) {
                            stk[fn_slot] = resolved;
                            goto L_CALL;
                        }
                        stk[fn_slot] = resolved;
                        sp_idx = fn_slot + 1;
                        DISPATCH();
                    }
                }
            } else if (is_continuation(callee)) {
                auto* k = as_obj<ContinuationObj>(callee);
                if (k->owner_thread.get().is_true() && k->owner_thread.get() != v.current_thread_) {
                    sync_gc();
                    v.misc_error(nullptr, "continuation called from wrong thread");
                }
                sync_gc();
                SCM rval;
                if (nargs == 0) {
                    rval = v.make_values(SCM_EOL);
                } else if (nargs == 1) {
                    rval = stk[fn_slot + 1];
                } else {
                    HandleScope hs(v.heap());
                    Handle h_vl = hs.create(v.list_n_rooted(stk + fn_slot + 1, nargs));
                    rval = v.make_values(h_vl.get());
                }
                RELOAD_STK();
                if (k->vm_depth == my_vm_depth) [[likely]] {
                    eng.ensure_stack(fn_slot + 2);
                    RELOAD_STK();
                    stk[fn_slot] = callee;
                    stk[fn_slot + 1] = rval;
                    sp_idx = fn_slot + 2;
                    eng.active_sp = sp_idx;
                    {
                        OldAllocScope old_scope(v.heap());
                        ReentryActGuard ract_guard(v, callee, rval, k->dynwind_chain);
                        RewindingKScope rk_scope(v, callee);
                        switch_dynwind_pub(k->dynwind_chain);
                    }
                    RELOAD_STK();
                    rval = stk[fn_slot + 1];
                    k = as_obj<ContinuationObj>(stk[fn_slot]);
                    if (!restore_continuation_frames(k, rval)) {
                        has_bottom_ret = true;
                        bottom_ret = rval;
                        break;
                    }
                    RELOAD_STK();
                    refresh_bc_fast_ok();
                    DISPATCH();
                }
                SCM res;
                {
                    OldAllocScope old_scope(v.heap());
                    res = invoke_continuation_chain(v, callee, rval, false);
                }
                RELOAD_STK();
                stk[fn_slot] = res;
                sp_idx = fn_slot + 1;
                DISPATCH();
            }
            sync_gc();
            SCM res = bc_slow_apply_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, fn_slot,
                                             cl, bc, pc, base_off, false,
                                             callee, stk + fn_slot + 1, nargs);
            RELOAD_STK();
            refresh_bc_fast_ok();
            stk[fn_slot] = res;
            sp_idx = fn_slot + 1;
            DISPATCH();
        }

        L_TAIL_CALL: {
            if (v.has_pending_signals_or_asyncs() || v.heap().has_pending_gc()) [[unlikely]] {
                sync_gc();
                if (v.heap().has_pending_gc()) {
                    OldAllocScope old_scope(v.heap());
                    v.heap().safepoint();
                }
                if (v.has_pending_signals_or_asyncs()) {
                    bc_deliver_signals_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                                cl, bc, pc - 1, base_off);
                }
                RELOAD_STK();
                refresh_bc_fast_ok();
            }
        L_TAIL_CALL_NO_SIG:
            size_t nargs = dec_u24(insn);
            size_t fn_slot = sp_idx - 1 - nargs;
            SCM callee = stk[fn_slot];
            if (is_closure(callee)) [[likely]] {
                auto* tcl = as_obj<ClosureObj>(callee);
                if (is_bytecode(tcl->bytecode)) [[likely]] {
                    auto* tbc = as_obj<BytecodeObj>(tcl->bytecode);
                    if (tbc->has_memo_macro && !tbc->is_child_closure && tbc->compiled_memo_epoch != v.macro_memo_epoch &&
                        !tcl->is_compact() && is_pair(tcl->full_body())) [[unlikely]] {
                        bool defer = false;
                        if (tbc->memo_dirty == 0) {
                            tbc->compiled_memo_epoch = v.macro_memo_epoch;
                            defer = true;
                        } else if (!tbc->dyn_body_dirty && tbc->code.size() > 512) {
                            if (tbc->memo_dirty < 16 && (jit_bc_is_valid(tbc) || ++tbc->memo_calls < 256)) {
                                defer = true;
                            }
                        }
                        if (!defer) {
                            sync_gc();
                            {
                                OldAllocScope old_scope(v.heap());
                                tcl->bytecode.set(v.heap(), tcl, SCM_BOOL_F);
                                if (bytecode_compile_closure(tcl) && is_bytecode(tcl->bytecode)) {
                                    tbc = as_obj<BytecodeObj>(tcl->bytecode);
                                }
                            }
                            RELOAD_STK();
                        }
                    }
                    bool fast_ok = true;
                    if (tbc->fast_sym_epoch != 0 && tbc->fast_sym_epoch != v.fast_sym_epoch) [[unlikely]] {
                        sync_gc();
                        fast_ok = bc_check_fast_sym_epoch(v, tcl, tbc);
                        RELOAD_STK();
                    }
                    if (tbc->has_param_call && !tbc->all_locals_boxed && !tcl->is_compact() &&
                        !tbc->is_child_closure && is_pair(tcl->full_body())) [[unlikely]] {
                        bool has_mac = false;
                        for (size_t mi = 0; mi < nargs; ++mi) {
                            if (is_macro(stk[fn_slot + 1 + mi])) { has_mac = true; break; }
                        }
                        if (has_mac) [[unlikely]] {
                            sync_gc();
                            {
                                OldAllocScope old_scope(v.heap());
                                tcl->bytecode.set(v.heap(), tcl, SCM_BOOL_F);
                                if (bytecode_compile_closure(tcl, true) && is_bytecode(tcl->bytecode)) {
                                    tbc = as_obj<BytecodeObj>(tcl->bytecode);
                                }
                            }
                            RELOAD_STK();
                        }
                    }
                    const bool jit_arity_ok = tbc->has_rest
                                            ? (nargs >= tbc->arity_req && tbc->arity_req <= 15)
                                            : (nargs == tbc->arity_req && tbc->arity_req <= 16);
                    if (fast_ok && jit_arity_ok) [[likely]] {
                        if (v.jit_enabled && (tbc->code.size() > 4 || tbc->has_loop) && tbc->num_upvals <= 256 && v.fast_arith_ok && v.fast_core_ok && !v.debug_opts.debug && !tbc->has_shadowed_fast_op) {
                            size_t tail_snap = (fp_idx > entry_fp) ? eng.frames[fp_idx - 1].ret_slot : entry_sp;
                            uint64_t jr = JIT_BAILOUT;
                            bool ran_jit = false;
                            if (jit_bc_is_valid(tbc)) {
                                sync_gc();
                                jr = bc_jit_invoke_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, tail_snap,
                                                            cl, bc, pc, base_off, true,
                                                            tcl, tbc, stk + fn_slot + 1, nargs);
                                ran_jit = true;
                                RELOAD_STK();
                            } else if (!tbc->is_jit_declined() &&
                                       (++tbc->jit_calls >= (tbc->has_memo_macro ? (tbc->has_loop ? 16u : (tbc->code.size() > 512 ? 320u : 64u)) : v.jit_threshold) ||
                                        (tbc->has_loop && !tbc->has_memo_macro))) {
                                sync_gc();
                                bool compiled;
                                {
                                    OldAllocScope old_scope(v.heap());
                                    compiled = jit_try_compile(tcl, tbc);
                                }
                                RELOAD_STK();
                                if (compiled) {
                                    jr = bc_jit_invoke_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, tail_snap,
                                                                cl, bc, pc, base_off, true,
                                                                tcl, tbc, stk + fn_slot + 1, nargs);
                                    ran_jit = true;
                                    RELOAD_STK();
                                }
                            }
                            if (ran_jit) {
                                if ((jr & 1ULL) == 0) [[likely]] {
                                    stk[sp_idx++] = SCM(jr);
                                    if (v.has_pending_signals_or_asyncs()) [[unlikely]] {
                                        if (fp_idx > entry_fp) {
                                            const auto& caller = eng.frames[--fp_idx];
                                            load_frame_regs(as_obj<ClosureObj>(caller.closure), as_obj<BytecodeObj>(caller.bytecode));
                                            pc = caller.pc;
                                            base_off = caller.base_off;
                                            stk[caller.ret_slot] = SCM(jr);
                                            sp_idx = caller.ret_slot + 1;
                                            sync_gc();
                                            bc_deliver_signals_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                                                        cl, bc, pc, base_off);
                                            RELOAD_STK();
                                            refresh_bc_fast_ok();
                                            DISPATCH();
                                        }
                                        sync_gc();
                                        v.deliver_pending_signals();
                                        RELOAD_STK();
                                    }
                                    goto L_RETURN;
                                }
                                if (jr == JIT_DEOPT) [[unlikely]] {
                                    if (!v.pending_deopt_frames.empty()) {
                                        install_pending_deopt_frames(base_off);
                                        RELOAD_STK();
                                        if (v.has_pending_signals_or_asyncs()) [[unlikely]] {
                                            sync_gc();
                                            bc_deliver_signals_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                                                        cl, bc, pc, base_off);
                                            RELOAD_STK();
                                        }
                                        refresh_bc_fast_ok();
                                        DISPATCH();
                                    }
                                }
                                if (jr == JIT_SIG_BAILOUT) [[unlikely]] {
                                    bool direct_tcall_op = (pc > bc->code.data() &&
                                                            dec_op(*(pc - 1)) == OP_TAIL_CALL &&
                                                            dec_u24(*(pc - 1)) == nargs);
                                    if (!direct_tcall_op) {
                                        sync_gc();
                                        SCM h, arg_list;
                                        {
                                            OldAllocScope old_scope(v.heap());
                                            HandleScope hs(v.heap());
                                            arg_list = v.list_n_rooted(stk + fn_slot + 1, nargs);
                                            Handle h_al = hs.create(arg_list);
                                            h = eng.get_sig_resume_apply_helper();
                                            arg_list = h_al.get();
                                        }
                                        eng.ensure_stack(fn_slot + 6);
                                        RELOAD_STK();
                                        SCM live_callee = stk[fn_slot];
                                        stk[fn_slot] = h;
                                        stk[fn_slot + 1] = live_callee;
                                        stk[fn_slot + 2] = arg_list;
                                        sp_idx = fn_slot + 3;
                                        insn = enc_u24(OP_TAIL_CALL, 2);
                                        goto L_TAIL_CALL_NO_SIG;
                                    }
                                    sync_gc();
                                    bc_deliver_signals_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                                                cl, bc, pc - 1, base_off);
                                    RELOAD_STK();
                                    refresh_bc_fast_ok();
                                    callee = stk[fn_slot];
                                    tcl = as_obj<ClosureObj>(callee);
                                    if (!is_bytecode(tcl->bytecode)) goto L_TAIL_CALL_NO_SIG;
                                    tbc = as_obj<BytecodeObj>(tcl->bytecode);
                                    if (tbc->fast_sym_epoch != 0 && tbc->fast_sym_epoch != v.fast_sym_epoch) [[unlikely]] {
                                        sync_gc();
                                        fast_ok = bc_check_fast_sym_epoch(v, tcl, tbc);
                                        RELOAD_STK();
                                    }
                                }
                            }
                        }
                        if (!tbc->has_rest && nargs == tbc->arity_req) [[likely]] {
                            eng.ensure_stack(static_cast<size_t>(base_off) + tbc->max_locals + tbc->max_stack);
                            RELOAD_STK();
                            std::memmove(stk + base_off, stk + fn_slot + 1, nargs * sizeof(SCM));
                            for (size_t i = nargs; i < tbc->max_locals; ++i) stk[base_off + i] = SCM_UNSPECIFIED;
                            load_frame_regs(tcl, tbc);
                            sp_idx = base_off + tbc->max_locals;
                            pc = tbc->code.data();
                            DISPATCH();
                        }
                    }
                    setup_closure_args_from_stack(tcl, tbc, base_off, fn_slot + 1, nargs);
                    RELOAD_STK();
                    load_frame_regs(tcl, tbc);
                    sp_idx = base_off + tbc->max_locals;
                    pc = tbc->code.data();
                    DISPATCH();
                }
                {
                    sync_gc();
                    bool compiled;
                    {
                        OldAllocScope old_scope(v.heap());
                        compiled = bytecode_compile_closure(tcl);
                    }
                    RELOAD_STK();
                    if (compiled) {
                        goto L_TAIL_CALL_NO_SIG;
                    }
                }
            } else if (is_proc_with_setter(callee)) {
                stk[fn_slot] = as_obj<ProcWithSetterObj>(callee)->getter;
                goto L_TAIL_CALL_NO_SIG;
            } else if (is_subr(callee)) {
                auto* sb = as_obj<SubrObj>(callee);
                if (sb->special == SpecialSubr::None) {
                    int req = sb->req, opt = sb->opt;
                    if (static_cast<int>(nargs) >= req && (sb->rst || static_cast<int>(nargs) <= req + opt)) {
                        sync_gc();
                        size_t tail_snap_sp = (fp_idx > entry_fp) ? eng.frames[fp_idx - 1].ret_slot : entry_sp;
                        SCM res = bc_call_subr_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, tail_snap_sp,
                                                        cl, bc, pc, base_off, true, sb, stk + fn_slot + 1, nargs);
                        RELOAD_STK();
                        stk[sp_idx++] = res;
                        goto L_RETURN;
                    }
                } else if (sb->special == SpecialSubr::CallCC) {
                    if (nargs != 1) { sync_gc(); v.wrong_num_args("call-with-current-continuation", callee); }
                    sync_gc();
                    SCM k_scm;
                    {
                        OldAllocScope old_scope(v.heap());
                        HandleScope hs(v.heap());
                        Handle h_k = hs.create(SCM::from_obj(v.heap().alloc<ContinuationObj>(v.current_dynwind)));
                        auto* k = as_obj<ContinuationObj>(h_k.get());
                        k->stack_id.set(v.heap(), k, v.current_stack_id);
                        k->owner_thread.set(v.heap(), k, v.current_thread_);
                        k->vm_depth = my_vm_depth;
                        size_t n_frames = fp_idx - entry_fp;
                        if (n_frames > 0) {
                            const auto& caller = eng.frames[fp_idx - 1];
                            k->set_stack_snap(v.heap(), eng.stack.data() + entry_sp, caller.ret_slot - entry_sp);
                            k->reserve_frames_snap(n_frames);
                            for (size_t i = 0; i < n_frames; ++i) {
                                const auto& fr = eng.frames[entry_fp + i];
                                auto* fbc = as_obj<BytecodeObj>(fr.bytecode);
                                k->push_frame_snap(v.heap(), {
                                    fr.closure, fr.bytecode,
                                    static_cast<uint32_t>(fr.pc - fbc->code.data()),
                                    static_cast<uint32_t>(fr.base_off - entry_sp),
                                    static_cast<uint32_t>(fr.ret_slot - entry_sp)
                                });
                            }
                        }
                        ctrl.capture_or_attach_outer(k);
                        k_scm = h_k.get();
                    }
                    RELOAD_STK();
                    // Tail-call (proc k) reusing current frame!
                    stk[fn_slot] = stk[fn_slot + 1];
                    stk[fn_slot + 1] = k_scm;
                    sp_idx = fn_slot + 2;
                    insn = enc_u24(OP_TAIL_CALL, 1);
                    goto L_TAIL_CALL_NO_SIG;
                } else if (sb->special == SpecialSubr::DynamicWind) {
                    if (nargs != 3) { sync_gc(); v.wrong_num_args("dynamic-wind", callee); }
                    if (!v.is_procedure(stk[fn_slot + 1])) { sync_gc(); v.wrong_type_arg("dynamic-wind", 1, stk[fn_slot + 1], "procedure"); }
                    if (!v.is_procedure(stk[fn_slot + 2])) { sync_gc(); v.wrong_type_arg("dynamic-wind", 2, stk[fn_slot + 2], "procedure"); }
                    if (!v.is_procedure(stk[fn_slot + 3])) { sync_gc(); v.wrong_type_arg("dynamic-wind", 3, stk[fn_slot + 3], "procedure"); }
                    sync_gc();
                    SCM h;
                    {
                        OldAllocScope old_scope(v.heap());
                        h = eng.get_dynwind_helper();
                    }
                    RELOAD_STK();
                    stk[fn_slot] = h;
                    goto L_TAIL_CALL_NO_SIG;
                } else if (sb->special == SpecialSubr::Apply) {
                    if (nargs < 2) { sync_gc(); v.wrong_num_args("apply", callee); }
                    SCM target = stk[fn_slot + 1];
                    if (!v.is_procedure(target)) { sync_gc(); v.wrong_type_arg("apply", 1, target, "procedure"); }
                    SCM last = stk[fn_slot + nargs];
                    int64_t llen = scm_ilength(last);
                    if (llen < 0) { sync_gc(); v.wrong_type_arg("apply", static_cast<int>(nargs), last, "proper list"); }
                    size_t fixed = nargs - 2;
                    size_t total = fixed + static_cast<size_t>(llen);
                    if (total > MAX_U24) { sync_gc(); v.out_of_range("apply", last); }
                    try {
                        eng.ensure_stack(fn_slot + 1 + total + bc->max_stack);
                    } catch (const std::bad_alloc&) {
                        sync_gc();
                        v.out_of_range("apply", last);
                    }
                    RELOAD_STK();
                    stk[fn_slot] = target;
                    if (fixed > 0) std::memmove(stk + fn_slot + 1, stk + fn_slot + 2, fixed * sizeof(SCM));
                    size_t pos = fn_slot + 1 + fixed;
                    while (is_pair(last)) { stk[pos++] = car(last); last = cdr(last); }
                    sp_idx = pos;
                    insn = enc_u24(OP_TAIL_CALL, static_cast<uint32_t>(total));
                    goto L_TAIL_CALL_NO_SIG;
                } else if (sb->special != SpecialSubr::None) {
                    SpecialSubrOutcome sr = try_special_subr(sb, callee, fn_slot, nargs, true);
                    if (sr == SpecialSubrOutcome::Redispatch) goto L_TAIL_CALL_NO_SIG;
                    if (sr == SpecialSubrOutcome::ValueProduced) goto L_RETURN;
                }
            } else if (is_struct(callee)) {
                auto* gso = as_obj<StructObj>(callee);
                if (!gso->is_compact()) {
                    if (gso->full_gf_cache_tag() == gso->full_entity_proc() && is_closure(gso->full_gf_cache_clo())) [[likely]] {
                        if (nargs == 1 && gso->full_gf_cache_cls1().is_undefined() && is_struct(stk[fn_slot + 1])) [[likely]] {
                            SCM c0 = as_obj<StructObj>(stk[fn_slot + 1])->vtable;
                            if (c0 == gso->full_gf_cache_cls0() && (struct_class_flags(c0) & CLASSF_GOOPS_VALID)) [[likely]] {
                                stk[fn_slot] = gso->full_gf_cache_clo();
                                goto L_TAIL_CALL_NO_SIG;
                            }
                        } else if (nargs == 2 && is_struct(stk[fn_slot + 1]) && is_struct(stk[fn_slot + 2])) {
                            SCM c0 = as_obj<StructObj>(stk[fn_slot + 1])->vtable;
                            SCM c1 = as_obj<StructObj>(stk[fn_slot + 2])->vtable;
                            if (c0 == gso->full_gf_cache_cls0() && c1 == gso->full_gf_cache_cls1() &&
                                (struct_class_flags(c0) & CLASSF_GOOPS_VALID) &&
                                (struct_class_flags(c1) & CLASSF_GOOPS_VALID)) [[likely]] {
                                stk[fn_slot] = gso->full_gf_cache_clo();
                                goto L_TAIL_CALL_NO_SIG;
                            }
                        }
                    }
                    uint32_t of = struct_class_flags(gso->vtable);
                    if ((of & CLASSF_PURE_GENERIC) ||
                        (((of & CLASSF_ENTITY) || gso->is_entity) && is_pair(gso->get_entity_proc()))) {
                        sync_gc();
                        size_t tail_snap = (fp_idx > entry_fp) ? eng.frames[fp_idx - 1].ret_slot : entry_sp;
                        bool is_clo = false;
                        SCM resolved = bc_goops_resolve_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, tail_snap,
                                                                 cl, bc, pc, base_off, true,
                                                                 callee, stk + fn_slot + 1, nargs, is_clo);
                        RELOAD_STK();
                        refresh_bc_fast_ok();
                        if (is_clo) {
                            stk[fn_slot] = resolved;
                            goto L_TAIL_CALL_NO_SIG;
                        }
                        stk[sp_idx++] = resolved;
                        goto L_RETURN;
                    }
                    if ((of & CLASSF_OPERATOR) || (of & CLASSF_ENTITY) || gso->is_entity || gso->is_operator) {
                        SCM target = SCM_BOOL_F;
                        if ((of & CLASSF_ENTITY) || gso->is_entity) {
                            target = gso->get_entity_proc();
                        } else if (auto opv = OperatorVTableView::try_from_instance(callee)) {
                            target = opv->procedure();
                        }
                        if (target.is_true() && (is_closure(target) || is_subr(target)) && nargs < MAX_U24) {
                            eng.ensure_stack(fn_slot + nargs + 3 + bc->max_stack);
                            RELOAD_STK();
                            if (nargs > 0) {
                                std::memmove(stk + fn_slot + 2, stk + fn_slot + 1, nargs * sizeof(SCM));
                            }
                            stk[fn_slot] = target;
                            stk[fn_slot + 1] = callee;
                            sp_idx = fn_slot + 2 + nargs;
                            insn = enc_u24(OP_TAIL_CALL, static_cast<uint32_t>(nargs + 1));
                            goto L_TAIL_CALL;
                        }
                    }
                }
            } else if (is_continuation(callee)) {
                auto* k = as_obj<ContinuationObj>(callee);
                if (k->owner_thread.get().is_true() && k->owner_thread.get() != v.current_thread_) {
                    sync_gc();
                    v.misc_error(nullptr, "continuation called from wrong thread");
                }
                sync_gc();
                SCM rval;
                if (nargs == 0) {
                    rval = v.make_values(SCM_EOL);
                } else if (nargs == 1) {
                    rval = stk[fn_slot + 1];
                } else {
                    HandleScope hs(v.heap());
                    Handle h_vl = hs.create(v.list_n_rooted(stk + fn_slot + 1, nargs));
                    rval = v.make_values(h_vl.get());
                }
                RELOAD_STK();
                if (k->vm_depth == my_vm_depth) [[likely]] {
                    eng.ensure_stack(fn_slot + 2);
                    RELOAD_STK();
                    stk[fn_slot] = callee;
                    stk[fn_slot + 1] = rval;
                    sp_idx = fn_slot + 2;
                    eng.active_sp = sp_idx;
                    {
                        OldAllocScope old_scope(v.heap());
                        ReentryActGuard ract_guard(v, callee, rval, k->dynwind_chain);
                        RewindingKScope rk_scope(v, callee);
                        switch_dynwind_pub(k->dynwind_chain);
                    }
                    RELOAD_STK();
                    rval = stk[fn_slot + 1];
                    k = as_obj<ContinuationObj>(stk[fn_slot]);
                    if (!restore_continuation_frames(k, rval)) {
                        has_bottom_ret = true;
                        bottom_ret = rval;
                        break;
                    }
                    RELOAD_STK();
                    refresh_bc_fast_ok();
                    DISPATCH();
                }
                SCM res;
                {
                    OldAllocScope old_scope(v.heap());
                    res = invoke_continuation_chain(v, callee, rval, false);
                }
                RELOAD_STK();
                stk[sp_idx++] = res;
                goto L_RETURN;
            }
            sync_gc();
            size_t tail_snap = (fp_idx > entry_fp) ? eng.frames[fp_idx - 1].ret_slot : entry_sp;
            SCM res = bc_slow_apply_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, tail_snap,
                                             cl, bc, pc, base_off, true,
                                             callee, stk + fn_slot + 1, nargs);
            RELOAD_STK();
            stk[sp_idx++] = res;
            goto L_RETURN;
        }

        L_RETURN: {
            if (v.heap().has_pending_gc()) [[unlikely]] {
                sync_gc();
                {
                    OldAllocScope old_scope(v.heap());
                    v.heap().safepoint();
                }
                RELOAD_STK();
            }
            if (fp_idx == entry_fp) {
                has_bottom_ret = true;
                bottom_ret = stk[sp_idx - 1];
                break;
            }
            const auto& caller = eng.frames[--fp_idx];
            load_frame_regs(as_obj<ClosureObj>(caller.closure), as_obj<BytecodeObj>(caller.bytecode));
            pc = caller.pc;
            base_off = caller.base_off;
            stk[caller.ret_slot] = stk[sp_idx - 1];
            sp_idx = caller.ret_slot + 1;
            refresh_bc_fast_ok();
            DISPATCH();
        }

