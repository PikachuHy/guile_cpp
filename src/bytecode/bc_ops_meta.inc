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

// Bytecode VM computed-goto opcode slice: Locals Cleanup, Control/Catch/DynWind, Shadow-Proof Syntax Ops, Modules, Macros & Dynamic Eval.
// Included directly inside run_bytecode_loop() to preserve single-function
// hardware register allocation and zero-overhead computed-goto dispatch.

        L_CLEAR_LOCALS: {
            uint8_t cnt = dec_a(insn);
            uint16_t start = dec_b(insn);
            for (uint16_t i = 0; i < cnt; ++i) stk[base_off + start + i] = SCM_UNSPECIFIED;
            DISPATCH();
        }

        L_DYNWIND_PUSH: {
            sync_gc();
            SCM dw = v.heap().alloc_scm<DynWindObj>(DynWindKind::Wind, stk[base_off + 0], stk[base_off + 2],
                                                    SCM_BOOL_F, SCM_BOOL_F, v.current_dynwind, v.next_dw_id++);
            RELOAD_STK();
            v.current_dynwind = dw;
            stk[base_off + 3] = dw;
            DISPATCH();
        }

        L_DYNWIND_POP: {
            v.current_dynwind = as_obj<DynWindObj>(stk[base_off + 3])->parent;
            DISPATCH();
        }

        L_TAIL_CALL_VALUES: {
            SCM val = stk[sp_idx - 1];
            size_t fn_slot = sp_idx - 2; // stk[fn_slot] holds consumer!
            if (is_values(val)) {
                SCM vl = as_obj<ValuesObj>(val)->values;
                int64_t nvals = scm_ilength(vl);
                if (nvals < 0) { sync_gc(); v.wrong_type_arg("call-with-values", 1, vl, "proper list"); }
                if (static_cast<uint64_t>(nvals) > MAX_U24) { sync_gc(); v.out_of_range("call-with-values", vl); }
                eng.ensure_stack(fn_slot + 1 + static_cast<size_t>(nvals) + bc->max_stack);
                RELOAD_STK();
                size_t pos = fn_slot + 1;
                while (is_pair(vl)) { stk[pos++] = car(vl); vl = cdr(vl); }
                sp_idx = pos;
                insn = enc_u24(OP_TAIL_CALL, static_cast<uint32_t>(nvals));
            } else {
                // Single value is already sitting at fn_slot + 1!
                insn = enc_u24(OP_TAIL_CALL, 1);
            }
            goto L_TAIL_CALL_NO_SIG;
        }

        L_DYN_GUARD_POP: {
            auto mode = static_cast<DynGuardPopMode>(dec_a(insn));
            SCM saved_dw = stk[base_off + 0];
            if (mode == DynGuardPopMode::LazyCatchInstallFlagReset) {
                // LazyCatch post-unwind flag & FlagReset setup inside lazy_catch_after_helper
                sync_gc();
                {
                    OldAllocScope old_scope(v.heap());
                    HandleScope hs(v.heap());
                    Handle h_dw = hs.create(saved_dw);
                    SCM fr = v.heap().alloc_scm<DynWindObj>(DynWindKind::FlagReset, h_dw.get(), SCM_BOOL_F, SCM_BOOL_F, SCM_BOOL_F, v.current_dynwind, v.next_dw_id++);
                    auto* target_dw = as_obj<DynWindObj>(h_dw.get());
                    target_dw->set_unwinding(false);
                    target_dw->set_preunwind(true);
                    v.current_dynwind = fr;
                }
                RELOAD_STK();
                DISPATCH();
            }
            bool do_switch = (mode == DynGuardPopMode::UnwindAndOptSignals ||
                              mode == DynGuardPopMode::UnwindNoSignals ||
                              mode == DynGuardPopMode::UnwindClearThrowOnEsc);
            bool check_sig = (mode == DynGuardPopMode::DeliverSignalsOnly) ||
                             (mode == DynGuardPopMode::UnwindAndOptSignals && stk[base_off + 2].is_true());
            sync_gc();
            if (mode == DynGuardPopMode::UnwindClearThrowOnEsc) {
                try {
                    bc_switch_dynwind_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                               cl, bc, pc, base_off, saved_dw, true, false);
                } catch (const ContinuationEscape&) {
                    v.pending_throw_frames.clear();
                    v.pending_throw_hit_barrier = false;
                    throw;
                } catch (const SchemeThrow&) {
                    v.pending_throw_frames.clear();
                    v.pending_throw_hit_barrier = false;
                    throw;
                }
            } else {
                bc_switch_dynwind_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                           cl, bc, pc, base_off, saved_dw, do_switch, check_sig);
            }
            RELOAD_STK();
            DISPATCH();
        }

        L_FORCE_FINISH: {
            auto* pr = as_obj<PromiseObj>(stk[base_off + 0]);
            if (!pr->forced) {
                pr->forced = true;
                pr->expr_or_val.set(v.heap(), pr, stk[sp_idx - 1]);
                pr->env.set(v.heap(), pr, SCM_EOL);
            } else {
                stk[sp_idx - 1] = pr->expr_or_val;
            }
            DISPATCH();
        }

        L_CATCH_POP: {
            auto* dw = as_obj<DynWindObj>(stk[base_off + 0]);
            v.current_dynwind = dw->parent;
            DISPATCH();
        }

        L_APPLY_THROW_ARGS: {
            auto mode = static_cast<ApplyThrowMode>(dec_a(insn));
            bool is_tail_h = (mode == ApplyThrowMode::TailCallFromSlot1);
            size_t off = (mode == ApplyThrowMode::TailCallFromSlot1 || mode == ApplyThrowMode::CallFromSlot1) ? 1 : 0;
            SCM key = stk[base_off + off];
            SCM targs = stk[base_off + off + 1];
            SCM hproc = stk[base_off + off + 2];
            int64_t nta = scm_ilength(targs);
            if (nta < 0) { sync_gc(); v.wrong_type_arg("throw", 2, targs, "proper list"); }
            if (static_cast<uint64_t>(1 + nta) > MAX_U24) { sync_gc(); v.out_of_range("throw", targs); }
            size_t fn_slot = sp_idx;
            eng.ensure_stack(fn_slot + 2 + static_cast<size_t>(nta) + bc->max_stack);
            RELOAD_STK();
            stk[fn_slot] = hproc;
            stk[fn_slot + 1] = key;
            size_t pos = fn_slot + 2;
            while (is_pair(targs)) { stk[pos++] = car(targs); targs = cdr(targs); }
            sp_idx = pos;
            if (is_tail_h) {
                insn = enc_u24(OP_TAIL_CALL, static_cast<uint32_t>(1 + nta));
                goto L_TAIL_CALL_NO_SIG;
            }
            insn = enc_u24(OP_CALL, static_cast<uint32_t>(1 + nta));
            goto L_CALL;
        }

        L_RETHROW: {
            size_t off = (dec_a(insn) == 1) ? 1 : 0;
            sync_gc();
            v.throw_scm(stk[base_off + off], stk[base_off + off + 1]);
        }

        L_PRE_UNWIND_FINISH: {
            SCM key = stk[base_off + 0];
            SCM targs = stk[base_off + 1];
            SCM dw_scm = stk[base_off + 3];
            auto* dw = as_obj<DynWindObj>(dw_scm);
            sync_gc();
            v.pending_throw_frames.clear();
            v.pending_throw_hit_barrier = false;
            // Locate catch_helper either on live eng.frames OR in rewound/resumed continuation chains
            ptrdiff_t found_fp = -1;
            RewoundCatchMatch found_rw;
            for (ptrdiff_t i = static_cast<ptrdiff_t>(fp_idx) - 1; i >= static_cast<ptrdiff_t>(entry_fp); --i) {
                if (as_obj<BytecodeObj>(eng.frames[i].bytecode)->is_catch_helper &&
                    stk[eng.frames[i].base_off + 0] == dw_scm) {
                    found_fp = i;
                    break;
                }
            }
            if (found_fp < 0) {
                found_rw = ctrl.find_rewound_catch(dw_scm, entry_fp, my_vm_depth);
            }
            if (found_fp >= 0 || found_rw.matched()) {
                prepare_catch_unwind_frame(dw_scm, found_fp, found_rw, key, targs);
                goto L_TAIL_CALL_NO_SIG;
            }
            // Matching catch_helper lives in an outer VM activation: leave `dw` on v.current_dynwind
            // (with dw->is_preunwind() already true) so the outer activation matches `dw`, skips
            // pre-unwind, unwinds down to `dw->parent`, and runs the post-unwind catch handler!
            (void)dw;
            ctrl.restore_outer_rewinding_k();
            v.throw_scm(key, targs);
        }

        L_PRIM_CONS: {
            sync_gc();
            SCM d = stk[--sp_idx];
            SCM a = stk[sp_idx - 1];
            SCM p = v.cons_raw(a, d);
            RELOAD_STK();
            stk[sp_idx - 1] = p;
            DISPATCH();
        }

        L_PRIM_APPEND2: {
            sync_gc();
            SCM tail = stk[sp_idx - 1];
            SCM spliced = stk[sp_idx - 2];
            SCM res = scm_qq_append(spliced, tail);
            RELOAD_STK();
            --sp_idx;
            stk[sp_idx - 1] = res;
            DISPATCH();
        }

        L_PRIM_QQ_CHECK: {
            SCM spliced = stk[sp_idx - 1];
            if (!spliced.is_null() && scm_ilength(spliced) < 0) {
                sync_gc();
                HandleScope hs_e(v.heap());
                Handle h_sp = hs_e.create(spliced);
                v.error(v.sym_syntax_error, "quasiquote", "Invalid unquote-splicing value: ~S", v.list1(h_sp));
            }
            DISPATCH();
        }

        L_PRIM_EQ: {
            SCM b = stk[sp_idx - 1];
            SCM a = stk[sp_idx - 2];
            if (a == b) {
                --sp_idx;
                stk[sp_idx - 1] = SCM_BOOL_T;
            } else if (is_subr(v.subr_eqv_p) && as_obj<SubrObj>(v.subr_eqv_p)->generic.is_true()) [[unlikely]] {
                // Keep both operands rooted on eng.stack across sync_gc(), and push ExecAct
                // so call/cc inside a GOOPS eqv? method preserves enclosing bytecode frames!
                sync_gc();
                SCM r = SCM::from_bool(bc_eqv_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx - 2,
                                                       cl, bc, pc, base_off, a, b));
                RELOAD_STK();
                refresh_bc_fast_ok();
                --sp_idx;
                stk[sp_idx - 1] = r;
            } else {
                --sp_idx;
                stk[sp_idx - 1] = SCM_BOOL_F;
            }
            DISPATCH();
        }

        L_PRIM_MEMV: {
            SCM datums = stk[sp_idx - 1];
            SCM key = stk[sp_idx - 2];
            bool eqv_gen = is_subr(v.subr_eqv_p) && as_obj<SubrObj>(v.subr_eqv_p)->generic.is_true();
            if (eqv_gen) [[unlikely]] {
                // Delegate GOOPS eqv? loop directly to bytecode helper without pointer-equality
                // short-circuiting so custom GOOPS eqv? methods always run in datum order!
                sync_gc();
                SCM h;
                {
                    OldAllocScope old_scope(v.heap());
                    h = eng.get_memv_bool_helper();
                }
                size_t fn_slot = sp_idx - 2;
                eng.ensure_stack(fn_slot + 6);
                RELOAD_STK();
                SCM live_key = stk[fn_slot];
                SCM live_datums = stk[fn_slot + 1];
                stk[fn_slot] = h;
                stk[fn_slot + 1] = live_key;
                stk[fn_slot + 2] = live_datums;
                stk[fn_slot + 3] = v.subr_eqv_p;
                sp_idx = fn_slot + 4;
                insn = enc_u24(OP_CALL, 3);
                goto L_CALL;
            }
            bool found = false;
            bool need_eqv = false;
            for (CheckedListIter it(datums); it.has_next(); it.advance()) {
                SCM d = it.current();
                if (key == d) {
                    found = true;
                    break;
                }
                if (!key.is_imp() && !d.is_imp()) need_eqv = true;
            }
            if (!found && need_eqv) {
                sync_gc();
                HandleScope hs(v.heap());
                Handle h_key = hs.create(key);
                for (RootedListIter it(hs, datums); it.has_next(); it.advance()) {
                    SCM d = it.current();
                    if (h_key.get() == d || scm_eqv(h_key.get(), d)) {
                        found = true;
                        break;
                    }
                }
                RELOAD_STK();
                refresh_bc_fast_ok();
            }
            --sp_idx;
            stk[sp_idx - 1] = SCM::from_bool(found);
            DISPATCH();
        }

        L_PRIM_LIST_TO_VEC: {
            sync_gc();
            SCM lst = stk[sp_idx - 1];
            SCM vec_scm;
            {
                ScmRootVec elts(v.heap());
                SCM cur = lst;
                while (is_pair(cur)) { elts.push_back(car(cur)); cur = cdr(cur); }
                if (!cur.is_null()) {
                    HandleScope hs_e(v.heap());
                    Handle h_lst = hs_e.create(lst);
                    v.error(v.sym_syntax_error, "quasiquote", "Invalid unquote-splicing value: ~S", v.list1(h_lst));
                }
                vec_scm = v.heap().alloc_vector(elts);
            }
            RELOAD_STK();
            stk[sp_idx - 1] = vec_scm;
            DISPATCH();
        }

        L_SYNTAX_ERROR: {
            sync_gc();
            auto* vec = as_obj<VectorObj>(bc->consts[dec_u24(insn)]);
            SCM s_scm = vec->elts[0];
            SCM m_scm = vec->elts[1];
            SCM irr = vec->elts[2];
            std::string subr_s, msg_s;
            if (is_string(s_scm)) { PinnedStringView p(s_scm); subr_s.assign(p.view()); }
            if (is_string(m_scm)) { PinnedStringView p(m_scm); msg_s.assign(p.view()); }
            v.error(v.sym_syntax_error, is_string(s_scm) ? subr_s.c_str() : nullptr, msg_s.c_str(), irr);
        }

        L_WRONG_NUM_ARGS: {
            sync_gc();
            SCM proc = stk[--sp_idx];
            v.wrong_num_args(nullptr, proc);
        }

        L_VAR_REF: {
            auto* vo = as_obj<VariableObj>(bc->consts[dec_u24(insn)]);
            SCM val = vo->value;
            if (val.is_undefined()) {
                sync_gc();
                v.error(v.sym_unbound_variable, nullptr, "Unbound variable", SCM_EOL, SCM_BOOL_F);
            }
            stk[sp_idx++] = val;
            DISPATCH();
        }

        L_VAR_SET: {
            SCM val = stk[--sp_idx];
            auto* vo = as_obj<VariableObj>(bc->consts[dec_u24(insn)]);
            v.set_variable_value(vo, val);
            DISPATCH();
        }

        L_DEFINE_GLOBAL: {
            SCM nm = bc->consts[dec_u24(insn)];
            sync_gc();
            SCM var = bc_sym2var_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                          cl, bc, pc, base_off, nm, bc->eval_closure, true);
            RELOAD_STK();
            refresh_bc_fast_ok();
            if (!is_variable(var)) {
                HandleScope hs_e(v.heap());
                Handle h_nm = hs_e.create(nm);
                v.misc_error("define", "Cannot define in read-only environment: ~S", v.list1(h_nm));
            }
            SCM val = stk[sp_idx - 1];
            auto* vo = as_obj<VariableObj>(var);
            v.set_variable_value(vo, val);
            if (v.debug_opts.procnames) {
                if (is_closure(val) && v.procedure_property(val, v.sym_name).is_false()) {
                    OldAllocScope old_scope(v.heap());
                    HandleScope hs_np(v.heap());
                    Handle h_val = hs_np.create(val);
                    Handle h_nm_p = hs_np.create(nm);
                    v.set_procedure_property(h_val, RootedScm::from_rooted(v.sym_name), h_nm_p);
                } else if (is_proc_with_setter(val) &&
                           safe_assq_opt(v.sym_name, is_hashtable(v.proc_props_table)
                                                         ? hash_ref(v.proc_props_table, val, SCM_EOL, HashMode::Eq)
                                                         : SCM_EOL).is_false()) {
                    OldAllocScope old_scope(v.heap());
                    HandleScope hs_np(v.heap());
                    Handle h_val = hs_np.create(val);
                    Handle h_nm_p = hs_np.create(nm);
                    v.set_procedure_property(h_val, RootedScm::from_rooted(v.sym_name), h_nm_p);
                }
                RELOAD_STK();
            }
            stk[sp_idx - 1] = SCM_UNSPECIFIED;
            DISPATCH();
        }

        L_MODULE_REF:
        L_MODULE_REF_PRIV: {
            bool is_priv = (dec_op(insn) == OP_MODULE_REF_PRIV);
            SCM pair_arg = bc->consts[dec_u24(insn)];
            sync_gc();
            SCM res = bc_module_ref_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                             cl, bc, pc, base_off, pair_arg, is_priv);
            RELOAD_STK();
            refresh_bc_fast_ok();
            stk[sp_idx++] = res;
            DISPATCH();
        }

        L_MAKE_PROMISE: {
            sync_gc();
            SCM th = stk[sp_idx - 1];
            SCM pr = v.heap().alloc_scm<PromiseObj>(th, SCM_BOOL_T);
            RELOAD_STK();
            stk[sp_idx - 1] = pr;
            DISPATCH();
        }

        L_CALL_VALUES: {
            bool is_tail = (dec_a(insn) != 0);
            SCM vals = stk[sp_idx - 1];
            size_t fn_slot = sp_idx - 2;
            if (is_values(vals)) {
                SCM vl = as_obj<ValuesObj>(vals)->values;
                int64_t nv = scm_ilength(vl);
                if (nv < 0) { sync_gc(); v.wrong_type_arg("call-with-values", 1, vl, "proper list"); }
                if (static_cast<uint64_t>(nv) > MAX_U24) { sync_gc(); v.out_of_range("call-with-values", vl); }
                eng.ensure_stack(fn_slot + 1 + static_cast<size_t>(nv) + bc->max_stack);
                RELOAD_STK();
                size_t pos = fn_slot + 1;
                while (is_pair(vl)) { stk[pos++] = car(vl); vl = cdr(vl); }
                sp_idx = pos;
                insn = enc_u24(is_tail ? OP_TAIL_CALL : OP_CALL, static_cast<uint32_t>(nv));
            } else {
                stk[fn_slot + 1] = vals;
                sp_idx = fn_slot + 2;
                insn = enc_u24(is_tail ? OP_TAIL_CALL : OP_CALL, 1);
            }
            if (is_tail) goto L_TAIL_CALL_NO_SIG;
            goto L_CALL;
        }

        L_REIFY_ENV: {
            SCM desc_scm = bc->consts[dec_u24(insn)];
            if (desc_scm.is_null()) {
                stk[sp_idx++] = cl->get_env();
                DISPATCH();
            }
            sync_gc();
            SCM reified = reify_env_from_desc(v, eng, base_off, desc_scm, cl);
            RELOAD_STK();
            stk[sp_idx++] = reified;
            DISPATCH();
        }

        L_CHECK_MACRO: {
            SCM op_val = stk[sp_idx - 1];
            if (!is_macro(op_val) && !bc->has_memo_macro) [[likely]] {
                DISPATCH();
            }
            SCM info_scm = bc->consts[dec_u24(insn)];
            auto* iv = as_obj<VectorObj>(info_scm);
            SCM orig_expr = iv->elts[0];
            SCM desc_scm = iv->elts[1];
            bool is_tail = iv->elts[2].is_true();
            size_t skip_pc = static_cast<size_t>(iv->elts[3].to_fixnum());
            bool already_memoized = bc_check_macro_is_memoized(bc, dec_u24(insn));
            if (!is_macro(op_val) && !already_memoized) [[likely]] {
                DISPATCH();
            }

            sync_gc();
            SCM env;
            SCM form;
            SCM wb_vec = SCM_BOOL_F;
            {
                OldAllocScope old_scope(v.heap());
                HandleScope hs(v.heap());
                Handle h_op = hs.create(op_val);
                Handle h_orig = hs.create(orig_expr);
                Handle h_desc = hs.create(desc_scm);
                ScmRootVec wb_elts(v.heap());
                env = reify_env_from_desc(v, eng, base_off, h_desc.get(), cl, !is_tail, &wb_elts);
                Handle h_env = hs.create(env);
                if (!wb_elts.empty()) {
                    wb_vec = v.heap().alloc_vector(wb_elts);
                }
                Handle h_wb = hs.create(wb_vec);
                if (already_memoized) {
                    form = h_orig.get();
                } else if (is_macro(h_op.get()) && as_obj<MacroObj>(h_op.get())->kind == MacroKind::BuiltinMacro) {
                    Handle h_tail = hs.create(is_pair(h_orig.get()) ? cdr(h_orig.get()) : SCM_EOL);
                    form = v.cons(h_op, h_tail);
                } else {
                    // Guile 1.8.8: pass the real source pair so MemoizingMacro mutates the call site in place!
                    form = h_orig.get();
                }
                op_val = h_op.get();
                env = h_env.get();
                wb_vec = h_wb.get();
            }
            if (!is_tail) {
                pc = bc->code.data() + skip_pc;
            }
            if (!already_memoized && is_macro(op_val) && as_obj<MacroObj>(op_val)->kind != MacroKind::BuiltinMacro) {
                auto* mac = as_obj<MacroObj>(op_val);
                if (mac->kind == MacroKind::MemoizingMacro) {
                    bc->has_memo_macro = true;
                    ++bc->memo_dirty;
                    bc->memo_calls = 0;
                    bc->dyn_body_dirty = true;
                    if (bc->jit_cluster) jit_invalidate_bytecode(bc);
                    if (is_bytecode(bc->root_bc)) {
                        auto* rbc = as_obj<BytecodeObj>(bc->root_bc);
                        rbc->has_memo_macro = true;
                        ++rbc->memo_dirty;
                        rbc->memo_calls = 0;
                        rbc->dyn_body_dirty = true;
                        if (rbc->jit_cluster) jit_invalidate_bytecode(rbc);
                    }
                }
                if (mac->kind == MacroKind::Syntax) {
                    if (is_vector(wb_vec)) {
                        SCM wbh;
                        {
                            OldAllocScope old_scope(v.heap());
                            HandleScope hs(v.heap());
                            Handle h_op = hs.create(op_val);
                            Handle h_form = hs.create(form);
                            Handle h_env = hs.create(env);
                            Handle h_wb = hs.create(wb_vec);
                            wbh = eng.get_macro_wb_helper2();
                            op_val = h_op.get();
                            form = h_form.get();
                            env = h_env.get();
                            wb_vec = h_wb.get();
                        }
                        eng.ensure_stack(sp_idx + 8);
                        RELOAD_STK();
                        size_t fn_slot = sp_idx - 1;
                        stk[fn_slot] = wbh;
                        stk[fn_slot + 1] = wb_vec;
                        stk[fn_slot + 2] = as_obj<MacroObj>(op_val)->transformer;
                        stk[fn_slot + 3] = form;
                        stk[fn_slot + 4] = env;
                        sp_idx = fn_slot + 5;
                        insn = enc_u24(OP_CALL, 4);
                        goto L_CALL;
                    }
                    eng.ensure_stack(sp_idx + 4);
                    RELOAD_STK();
                    size_t fn_slot = sp_idx - 1;
                    stk[fn_slot] = mac->transformer;
                    stk[fn_slot + 1] = form;
                    stk[fn_slot + 2] = env;
                    sp_idx = fn_slot + 3;
                    insn = enc_u24(is_tail ? OP_TAIL_CALL : OP_CALL, 2);
                    if (is_tail) goto L_TAIL_CALL_NO_SIG;
                    goto L_CALL;
                }
                SCM h;
                SCM wbh = SCM_BOOL_F;
                {
                    OldAllocScope old_scope(v.heap());
                    HandleScope hs(v.heap());
                    Handle h_op = hs.create(op_val);
                    Handle h_form = hs.create(form);
                    Handle h_env = hs.create(env);
                    Handle h_wb = hs.create(wb_vec);
                    Handle h_mh = hs.create(eng.get_macro_expand_helper());
                    if (is_vector(h_wb.get())) {
                        wbh = eng.get_macro_wb_helper4();
                    }
                    h = h_mh.get();
                    op_val = h_op.get();
                    form = h_form.get();
                    env = h_env.get();
                    wb_vec = h_wb.get();
                }
                eng.ensure_stack(sp_idx + 10);
                RELOAD_STK();
                size_t fn_slot = sp_idx - 1;
                if (is_vector(wb_vec)) {
                    stk[fn_slot] = wbh;
                    stk[fn_slot + 1] = wb_vec;
                    stk[fn_slot + 2] = h;
                    stk[fn_slot + 3] = as_obj<MacroObj>(op_val)->transformer;
                    stk[fn_slot + 4] = form;
                    stk[fn_slot + 5] = env;
                    stk[fn_slot + 6] = op_val;
                    sp_idx = fn_slot + 7;
                    insn = enc_u24(OP_CALL, 6);
                    goto L_CALL;
                }
                stk[fn_slot] = h;
                stk[fn_slot + 1] = as_obj<MacroObj>(op_val)->transformer;
                stk[fn_slot + 2] = form;
                stk[fn_slot + 3] = env;
                stk[fn_slot + 4] = op_val;
                sp_idx = fn_slot + 5;
                insn = enc_u24(is_tail ? OP_TAIL_CALL : OP_CALL, 4);
                if (is_tail) goto L_TAIL_CALL_NO_SIG;
                goto L_CALL;
            }
            SCM thunk;
            SCM wbh = SCM_BOOL_F;
            {
                OldAllocScope old_scope(v.heap());
                HandleScope hs(v.heap());
                Handle h_form = hs.create(form);
                Handle h_env = hs.create(env);
                Handle h_wb = hs.create(wb_vec);
                Handle h_th = hs.create(SCM::from_obj(bytecode_compile_top_expr(h_form.get(), h_env.get())));
                if (is_vector(h_wb.get())) {
                    wbh = eng.get_macro_wb_helper0();
                }
                thunk = h_th.get();
                wb_vec = h_wb.get();
            }
            eng.ensure_stack(sp_idx + 6);
            RELOAD_STK();
            if (is_vector(wb_vec)) {
                size_t fn_slot = sp_idx - 1;
                stk[fn_slot] = wbh;
                stk[fn_slot + 1] = wb_vec;
                stk[fn_slot + 2] = thunk;
                sp_idx = fn_slot + 3;
                insn = enc_u24(OP_CALL, 2);
                goto L_CALL;
            }
            stk[sp_idx - 1] = thunk;
            insn = enc_u24(is_tail ? OP_TAIL_CALL : OP_CALL, 0);
            if (is_tail) goto L_TAIL_CALL_NO_SIG;
            goto L_CALL;
        }

        L_MACRO_WB_FINISH: {
            // Top of stack holds the macro evaluation result (leave untouched for OP_RETURN).
            // Local 0 holds wb_vec: [slot_idx0, val_cell0, slot_idx1, val_cell1, ...]
            SCM wb = stk[base_off + 0];
            if (is_vector(wb) && fp_idx > entry_fp) {
                auto* wbv = as_obj<VectorObj>(wb);
                const VmFrame& parent = eng.frames[fp_idx - 1];
                size_t pbase = parent.base_off;
                size_t pmax = is_bytecode(parent.bytecode) ? as_obj<BytecodeObj>(parent.bytecode)->max_locals : 0;
                for (size_t i = 0; i + 1 < wbv->elts.size(); i += 2) {
                    int64_t slot = wbv->elts[i].to_fixnum();
                    SCM vcell = wbv->elts[i + 1];
                    if (slot >= 0 && static_cast<size_t>(slot) < pmax && is_pair(vcell)) {
                        stk[pbase + static_cast<size_t>(slot)] = car(vcell);
                    }
                }
            }
            DISPATCH();
        }

        L_MAKE_LAZY_CLOSURE: {
            SCM fb = bc->consts[dec_u24(insn)];
            sync_gc();
            SCM ncl;
            {
                HandleScope hs(v.heap());
                Handle h_fm = hs.create(car(fb));
                Handle h_bd = hs.create(cdr(fb));
                Handle h_ev = hs.create(cl->get_env());
                ncl = v.make_closure(h_fm, h_bd, h_ev);
            }
            RELOAD_STK();
            stk[sp_idx++] = ncl;
            DISPATCH();
        }

        L_MACRO_EXPAND:
        L_TAIL_MACRO_EXPAND: {
            ++bc->memo_dirty;
            bc->memo_calls = 0;
            if (bc->jit_cluster && (bc->memo_dirty == 16 || (bc->code.size() <= 512 && bc->memo_dirty == 1))) {
                jit_invalidate_bytecode(bc);
            }
            if (is_bytecode(bc->root_bc)) {
                auto* rbc = as_obj<BytecodeObj>(bc->root_bc);
                rbc->has_memo_macro = true;
                ++rbc->memo_dirty;
                rbc->memo_calls = 0;
                if (rbc->jit_cluster && (rbc->memo_dirty == 16 || (rbc->code.size() <= 512 && rbc->memo_dirty == 1))) {
                    jit_invalidate_bytecode(rbc);
                }
            }
            bool is_tail = (dec_op(insn) == OP_TAIL_MACRO_EXPAND);
            SCM orig_expr = bc->consts[dec_u24(insn)];
            SCM env = stk[sp_idx - 1];
            SCM op_val = SCM_UNDEFINED;
            if (is_pair(orig_expr)) {
                SCM hd = car(orig_expr);
                if (is_macro(hd)) op_val = hd;
                else if (is_symbol(hd)) {
                    sync_gc();
                    op_val = bc_lookup_env_opt_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                                        cl, bc, pc, base_off, hd, env);
                    RELOAD_STK();
                    refresh_bc_fast_ok();
                    env = stk[sp_idx - 1];
                }
            }
            if (is_macro(op_val) && as_obj<MacroObj>(op_val)->kind != MacroKind::BuiltinMacro) {
                auto* mac = as_obj<MacroObj>(op_val);
                if (mac->kind == MacroKind::Syntax) {
                    eng.ensure_stack(sp_idx + 4);
                    RELOAD_STK();
                    size_t fn_slot = sp_idx - 1;
                    stk[fn_slot] = mac->transformer;
                    stk[fn_slot + 1] = orig_expr;
                    stk[fn_slot + 2] = env;
                    sp_idx = fn_slot + 3;
                    insn = enc_u24(is_tail ? OP_TAIL_CALL : OP_CALL, 2);
                    if (is_tail) goto L_TAIL_CALL_NO_SIG;
                    goto L_CALL;
                }
                sync_gc();
                SCM h;
                {
                    OldAllocScope old_scope(v.heap());
                    HandleScope hs(v.heap());
                    Handle h_op = hs.create(op_val);
                    Handle h_orig = hs.create(orig_expr);
                    h = eng.get_macro_expand_helper();
                    op_val = h_op.get();
                    orig_expr = h_orig.get();
                }
                eng.ensure_stack(sp_idx + 8);
                RELOAD_STK();
                env = stk[sp_idx - 1];
                size_t fn_slot = sp_idx - 1;
                stk[fn_slot] = h;
                stk[fn_slot + 1] = as_obj<MacroObj>(op_val)->transformer;
                stk[fn_slot + 2] = orig_expr;
                stk[fn_slot + 3] = env;
                stk[fn_slot + 4] = op_val;
                sp_idx = fn_slot + 5;
                insn = enc_u24(is_tail ? OP_TAIL_CALL : OP_CALL, 4);
                if (is_tail) goto L_TAIL_CALL_NO_SIG;
                goto L_CALL;
            }
            // Already memoized in place, BuiltinMacro alias, or rebound to non-macro: compile & execute!
            sync_gc();
            SCM thunk;
            {
                OldAllocScope old_scope(v.heap());
                HandleScope hs(v.heap());
                Handle h_orig = hs.create(orig_expr);
                Handle h_env = hs.create(env);
                if (is_macro(op_val) && as_obj<MacroObj>(op_val)->kind == MacroKind::BuiltinMacro &&
                    is_pair(h_orig.get())) {
                    // Replace aliased head symbol with the BuiltinMacro directly (matching L_CHECK_MACRO)
                    // so (let ((m and)) (m #t 42)) compiles BSyn::And instead of looping on OP_MACRO_EXPAND!
                    Handle h_op = hs.create(op_val);
                    Handle h_tail = hs.create(cdr(h_orig.get()));
                    h_orig.set(v.cons(h_op, h_tail));
                }
                thunk = SCM::from_obj(bytecode_compile_top_expr(h_orig.get(), h_env.get()));
            }
            RELOAD_STK();
            stk[sp_idx - 1] = thunk;
            insn = enc_u24(is_tail ? OP_TAIL_CALL : OP_CALL, 0);
            if (is_tail) goto L_TAIL_CALL_NO_SIG;
            goto L_CALL;
        }

        L_EVAL_FINISH_MACRO: {
            // Top of stack: expanded form. Locals: 1=orig_expr, 2=env, 3=mac_obj
            sync_gc();
            SCM expanded = stk[sp_idx - 1];
            SCM orig_expr = stk[base_off + 1];
            SCM env = stk[base_off + 2];
            SCM mac_obj = stk[base_off + 3];
            SCM thunk;
            {
                OldAllocScope old_scope(v.heap());
                bool is_memo = is_macro(mac_obj) && as_obj<MacroObj>(mac_obj)->kind == MacroKind::MemoizingMacro;
                bool did_memo = false;
                if (is_memo) {
                    did_memo = memoize_macro_in_place_pub(orig_expr, expanded);
                }
                SCM target_expr = (did_memo && is_pair(expanded)) ? orig_expr : expanded;
                thunk = SCM::from_obj(bytecode_compile_top_expr(target_expr, env));
            }
            RELOAD_STK();
            stk[sp_idx - 1] = thunk;
            insn = enc_u24(OP_TAIL_CALL, 0);
            goto L_TAIL_CALL_NO_SIG;
        }

        L_EXEC_DYNAMIC_BODY:
        L_TAIL_EXEC_DYNAMIC_BODY: {
            uint64_t pre_memo_ep = v.macro_memo_epoch;
            bool is_tail = (dec_op(insn) == OP_TAIL_EXEC_DYNAMIC_BODY);
            SCM body_pair = bc->consts[dec_u24(insn)];
            SCM env = stk[sp_idx - 1];
            sync_gc();
            SCM thunk = bc_prepare_dynamic_body_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                                         cl, bc, pc, base_off, false, body_pair, env);
            RELOAD_STK();
            refresh_bc_fast_ok();
            if (v.macro_memo_epoch != pre_memo_ep) {
                ++bc->memo_dirty;
                bc->memo_calls = 0;
                bc->dyn_body_dirty = true;
                if (bc->jit_cluster) jit_invalidate_bytecode(bc);
                if (is_bytecode(bc->root_bc)) {
                    auto* rbc = as_obj<BytecodeObj>(bc->root_bc);
                    rbc->has_memo_macro = true;
                    ++rbc->memo_dirty;
                    rbc->memo_calls = 0;
                    rbc->dyn_body_dirty = true;
                    if (rbc->jit_cluster) jit_invalidate_bytecode(rbc);
                }
            }
            stk[sp_idx - 1] = thunk;
            insn = enc_u24(is_tail ? OP_TAIL_CALL : OP_CALL, 0);
            if (is_tail) goto L_TAIL_CALL_NO_SIG;
            goto L_CALL;
        }

        L_SET_DYNAMIC:
        L_TAIL_SET_DYNAMIC: {
            uint64_t pre_memo_ep = v.macro_memo_epoch;
            bool is_tail = (dec_op(insn) == OP_TAIL_SET_DYNAMIC);
            SCM arg_exprs = bc->consts[dec_u24(insn)];
            SCM env = stk[sp_idx - 1];
            sync_gc();
            SCM thunk = bc_prepare_dynamic_set_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                                        cl, bc, pc, base_off, false, arg_exprs, env);
            RELOAD_STK();
            refresh_bc_fast_ok();
            if (v.macro_memo_epoch != pre_memo_ep) {
                ++bc->memo_dirty;
                bc->memo_calls = 0;
                bc->dyn_body_dirty = true;
                if (bc->jit_cluster) jit_invalidate_bytecode(bc);
                if (is_bytecode(bc->root_bc)) {
                    auto* rbc = as_obj<BytecodeObj>(bc->root_bc);
                    rbc->has_memo_macro = true;
                    ++rbc->memo_dirty;
                    rbc->memo_calls = 0;
                    rbc->dyn_body_dirty = true;
                    if (rbc->jit_cluster) jit_invalidate_bytecode(rbc);
                }
            }
            stk[sp_idx - 1] = thunk;
            insn = enc_u24(is_tail ? OP_TAIL_CALL : OP_CALL, 0);
            if (is_tail) goto L_TAIL_CALL_NO_SIG;
            goto L_CALL;
        }

        L_TOP_BEGIN:
        L_TAIL_TOP_BEGIN: {
            bool is_tail = (dec_op(insn) == OP_TAIL_TOP_BEGIN);
            SCM forms_vec = bc->consts[dec_u24(insn)];
            SCM env = cl->get_env();
            sync_gc();
            SCM track_ec = SCM_BOOL_F;
            SCM h;
            {
                OldAllocScope old_scope(v.heap());
                if (v.module_system_booted && is_pair(env) && is_eval_closure(car(env)) &&
                    cdr(env).is_null() && car(env) == v.current_module_lookup_closure()) {
                    track_ec = car(env);
                }
                h = eng.get_top_begin_helper();
            }
            eng.ensure_stack(sp_idx + 8);
            RELOAD_STK();
            size_t fn_slot = sp_idx;
            stk[fn_slot] = h;
            stk[fn_slot + 1] = forms_vec;
            stk[fn_slot + 2] = SCM::from_fixnum(0);
            stk[fn_slot + 3] = env;
            stk[fn_slot + 4] = track_ec;
            sp_idx = fn_slot + 5;
            insn = enc_u24(is_tail ? OP_TAIL_CALL : OP_CALL, 4);
            if (is_tail) goto L_TAIL_CALL_NO_SIG;
            goto L_CALL;
        }

        L_TOP_BEGIN_STEP: {
            // Locals: 0=forms_vec, 1=idx_fixnum, 2=env, 3=track_ec
            sync_gc();
            SCM forms_vec = stk[base_off + 0];
            SCM idx_scm = stk[base_off + 1];
            SCM env = stk[base_off + 2];
            SCM track_ec = stk[base_off + 3];
            if (!is_vector(forms_vec) || !idx_scm.is_fixnum()) {
                v.misc_error("begin", "corrupt top-level begin state");
            }
            auto* fvec = as_obj<VectorObj>(forms_vec);
            int64_t idx = idx_scm.to_fixnum();
            if (idx < 0 || static_cast<size_t>(idx) >= fvec->elts.size()) {
                stk[sp_idx++] = SCM_UNSPECIFIED;
                goto L_RETURN;
            }
            SCM thunk;
            bool is_last = (static_cast<size_t>(idx) + 1 >= fvec->elts.size());
            {
                OldAllocScope old_scope(v.heap());
                if (v.module_system_booted && track_ec.is_true()) {
                    SCM tl = v.current_module_lookup_closure();
                    if (tl.is_true() && tl != track_ec) {
                        HandleScope hs_e(v.heap());
                        Handle h_tl = hs_e.create(tl);
                        env = v.list1(h_tl);
                        track_ec = h_tl.get();
                        RELOAD_STK();
                        stk[base_off + 2] = env;
                        stk[base_off + 3] = track_ec;
                    }
                }
                SCM form = as_obj<VectorObj>(forms_vec)->elts[static_cast<size_t>(idx)];
                RELOAD_STK();
                stk[base_off + 1] = SCM::from_fixnum(idx + 1);
                thunk = SCM::from_obj(bytecode_compile_top_expr(form, env));
            }
            RELOAD_STK();
            stk[sp_idx++] = thunk;
            insn = enc_u24(is_last ? OP_TAIL_CALL : OP_CALL, 0);
            if (is_last) goto L_TAIL_CALL_NO_SIG;
            goto L_CALL;
        }

        L_EVAL_XFORM_FINISH: {
            bool is_tail = (dec_a(insn) != 0);
            uint16_t env_slot = dec_b(insn);
            sync_gc();
            SCM form = stk[sp_idx - 1];
            SCM env = stk[base_off + env_slot];
            SCM thunk;
            {
                OldAllocScope old_scope(v.heap());
                thunk = SCM::from_obj(bytecode_compile_top_expr(form, env));
            }
            RELOAD_STK();
            stk[sp_idx - 1] = thunk;
            insn = enc_u24(is_tail ? OP_TAIL_CALL : OP_CALL, 0);
            if (is_tail) goto L_TAIL_CALL_NO_SIG;
            goto L_CALL;
        }

        L_APPLY_SPECIAL_TRAMP: {
            // Locals: 0=proc, 1=args_list
            SCM proc = stk[base_off + 0];
            SCM args_l = stk[base_off + 1];
            int64_t na = scm_ilength(args_l);
            if (na < 0) { sync_gc(); v.wrong_type_arg("apply", 2, args_l, "proper list"); }
            if (static_cast<uint64_t>(na) > MAX_U24) { sync_gc(); v.out_of_range("apply", args_l); }
            size_t fn_slot = sp_idx;
            eng.ensure_stack(fn_slot + 1 + static_cast<size_t>(na) + bc->max_stack);
            RELOAD_STK();
            stk[fn_slot] = proc;
            size_t pos = fn_slot + 1;
            while (is_pair(args_l)) { stk[pos++] = car(args_l); args_l = cdr(args_l); }
            sp_idx = pos;
            insn = enc_u24(OP_TAIL_CALL, static_cast<uint32_t>(na));
            goto L_TAIL_CALL_NO_SIG;
        }

