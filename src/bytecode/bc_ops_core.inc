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

// Bytecode VM computed-goto opcode slice: Core (constants, stack, locals, boxes, upvals, globals, jumps, closures).
// Included directly inside run_bytecode_loop() to preserve single-function
// hardware register allocation and zero-overhead computed-goto dispatch.

        L_CONST:
            stk[sp_idx++] = bc->consts[dec_u24(insn)];
            DISPATCH();

        L_FIXNUM:
            stk[sp_idx++] = SCM::from_fixnum(dec_s16(insn));
            DISPATCH();

        L_TRUE:
            stk[sp_idx++] = SCM_BOOL_T;
            DISPATCH();

        L_FALSE:
            stk[sp_idx++] = SCM_BOOL_F;
            DISPATCH();

        L_NIL:
            stk[sp_idx++] = SCM_EOL;
            DISPATCH();

        L_UNSPEC:
            stk[sp_idx++] = SCM_UNSPECIFIED;
            DISPATCH();

        L_UNDEF:
            stk[sp_idx++] = SCM_UNDEFINED;
            DISPATCH();

        L_POP:
            --sp_idx;
            DISPATCH();

        L_DUP:
            stk[sp_idx] = stk[sp_idx - 1];
            ++sp_idx;
            DISPATCH();

        L_LOCAL_REF:
            stk[sp_idx++] = stk[base_off + dec_u24(insn)];
            DISPATCH();

        L_LOCAL_REF_CHK: {
            SCM val = stk[base_off + dec_u24(insn)];
            if (val.is_undefined()) [[unlikely]] {
                sync_gc();
                v.error(v.sym_unbound_variable, nullptr, "Variable used before given a value: ~S", v.list1(SCM_BOOL_F_R), SCM_BOOL_F);
            }
            stk[sp_idx++] = val;
            DISPATCH();
        }

        L_LOCAL_SET:
            stk[base_off + dec_u24(insn)] = stk[--sp_idx];
            DISPATCH();

        L_BOX_INIT: {
            sync_gc();
            uint32_t sl = dec_u24(insn);
            SCM init_val = stk[base_off + sl];
            SCM bx = v.heap().alloc_scm<BoxObj>(init_val);
            RELOAD_STK();
            stk[base_off + sl] = bx;
            DISPATCH();
        }

        L_BOX_NEW_UNDEF: {
            sync_gc();
            uint32_t sl = dec_u24(insn);
            SCM bx = v.heap().alloc_scm<BoxObj>(SCM_UNDEFINED);
            RELOAD_STK();
            stk[base_off + sl] = bx;
            DISPATCH();
        }

        L_BOX_REF:
            stk[sp_idx++] = as_obj<BoxObj>(stk[base_off + dec_u24(insn)])->val;
            DISPATCH();

        L_BOX_REF_CHK: {
            SCM val = as_obj<BoxObj>(stk[base_off + dec_u24(insn)])->val;
            if (val.is_undefined()) [[unlikely]] {
                sync_gc();
                v.error(v.sym_unbound_variable, nullptr, "Variable used before given a value: ~S", v.list1(SCM_BOOL_F_R), SCM_BOOL_F);
            }
            stk[sp_idx++] = val;
            DISPATCH();
        }

        L_BOX_SET: {
            SCM val = stk[--sp_idx];
            auto* bx = as_obj<BoxObj>(stk[base_off + dec_u24(insn)]);
            bx->val.set(v.heap(), bx, val);
            DISPATCH();
        }

        L_UPVAL_REF:
            stk[sp_idx++] = upvals_ptr[dec_u24(insn)];
            DISPATCH();

        L_UPVAL_BOX_REF:
            stk[sp_idx++] = as_obj<BoxObj>(upvals_ptr[dec_u24(insn)])->val;
            DISPATCH();

        L_UPVAL_BOX_REF_CHK: {
            uint32_t uidx = dec_u24(insn);
            SCM val = as_obj<BoxObj>(upvals_ptr[uidx])->val;
            if (val.is_undefined()) [[unlikely]] {
                sync_gc();
                HandleScope hs_e(v.heap());
                Handle h_sym = hs_e.create(uidx < bc->upval_syms.size() ? bc->upval_syms[uidx] : SCM_BOOL_F);
                v.error(v.sym_unbound_variable, nullptr, "Variable used before given a value: ~S", v.list1(h_sym), SCM_BOOL_F);
            }
            stk[sp_idx++] = val;
            DISPATCH();
        }

        L_UPVAL_BOX_SET: {
            SCM val = stk[--sp_idx];
            auto* bx = as_obj<BoxObj>(upvals_ptr[dec_u24(insn)]);
            bx->val.set(v.heap(), bx, val);
            DISPATCH();
        }

        L_CELL_CAR_REF:
            stk[sp_idx++] = car(upvals_ptr[dec_u24(insn)]);
            DISPATCH();

        L_CELL_CAR_SET: {
            SCM val = stk[--sp_idx];
            SCM cell = upvals_ptr[dec_u24(insn)];
            set_car_raw(cell, val);
            if (!v.env_cell_upval_links.empty()) [[unlikely]] {
                auto it = v.env_cell_upval_links.find(cell);
                if (it != v.env_cell_upval_links.end()) {
                    auto* lcl = as_obj<ClosureObj>(it->second.first);
                    uint32_t uidx = it->second.second;
                    uint8_t icnt = lcl->get_inline_upval_cnt();
                    if (icnt > 0 && uidx < icnt) {
                        lcl->set_inline_upval(v.heap(), uidx, val);
                    } else if (is_vector(lcl->get_upvals_vec())) {
                        auto* vo = as_obj<VectorObj>(lcl->get_upvals_vec());
                        if (uidx < vo->elts.size()) {
                            vo->elts.set(v.heap(), vo, uidx, val);
                        }
                    }
                }
            }
            DISPATCH();
        }

        L_CELL_CDR_REF:
            stk[sp_idx++] = cdr(upvals_ptr[dec_u24(insn)]);
            DISPATCH();

        L_CELL_CDR_SET: {
            SCM val = stk[--sp_idx];
            SCM cell = upvals_ptr[dec_u24(insn)];
            set_cdr_raw(cell, val);
            DISPATCH();
        }

        L_GLOBAL_REF: {
            uint32_t gi = dec_u24(insn);
            SCM gv = bc->globals[gi];
            if (bc_global_cache_valid(v, bc, gi)) [[likely]] {
                SCM val = as_obj<VariableObj>(gv)->value;
                if (!val.is_undefined()) [[likely]] {
                    stk[sp_idx++] = val;
                    DISPATCH();
                }
            }
            sync_gc();
            bool cacheable = true;
            gv = bc_sym2var_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                     cl, bc, pc, base_off, bc->global_syms[gi], bc->eval_closure, false, &cacheable);
            RELOAD_STK();
            refresh_bc_fast_ok();
            if (!is_variable(gv) || as_obj<VariableObj>(gv)->value.is_undefined()) {
                HandleScope hs_e(v.heap());
                Handle h_s = hs_e.create(bc->global_syms[gi]);
                v.error(v.sym_unbound_variable, nullptr, "Unbound variable: ~S", v.list1(h_s), SCM_BOOL_F);
            }
            if (cacheable) bc_global_cache_store(v, bc, gi, gv);
            stk[sp_idx++] = as_obj<VariableObj>(gv)->value;
            DISPATCH();
        }

        L_GLOBAL_SET: {
            uint32_t gi = dec_u24(insn);
            SCM gv = bc->globals[gi];
            if (!bc_global_cache_valid(v, bc, gi)) {
                // Keep val rooted on VM stack across sync_gc() & sym2var()!
                sync_gc();
                bool cacheable = true;
                gv = bc_sym2var_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                         cl, bc, pc, base_off, bc->global_syms[gi], bc->eval_closure, false, &cacheable);
                RELOAD_STK();
                refresh_bc_fast_ok();
                if (!is_variable(gv)) {
                    HandleScope hs_e(v.heap());
                    Handle h_s = hs_e.create(bc->global_syms[gi]);
                    v.error(v.sym_unbound_variable, "set!", "Unbound variable: ~S", v.list1(h_s));
                }
                if (cacheable) bc_global_cache_store(v, bc, gi, gv);
            }
            SCM val = stk[--sp_idx];
            auto* vo = as_obj<VariableObj>(gv);
            v.set_variable_value(vo, val);
            DISPATCH();
        }

        L_JUMP: {
            int32_t delta = dec_s24(insn);
            pc += delta;
            if (delta < 0 && (v.has_pending_signals_or_asyncs() || v.heap().has_pending_gc())) [[unlikely]] {
                sync_gc();
                if (v.heap().has_pending_gc()) {
                    OldAllocScope old_scope(v.heap());
                    v.heap().safepoint();
                }
                if (v.has_pending_signals_or_asyncs()) {
                    bc_deliver_signals_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                                cl, bc, pc, base_off);
                }
                RELOAD_STK();
                refresh_bc_fast_ok();
            }
            DISPATCH();
        }

        L_JUMP_IF_FALSE:
            if (stk[--sp_idx].is_false()) pc += dec_s24(insn);
            DISPATCH();

        L_JUMP_IF_TRUE:
            if (stk[--sp_idx].is_true()) pc += dec_s24(insn);
            DISPATCH();

        L_JUMP_IF_FALSE_KEEP:
            if (stk[sp_idx - 1].is_false()) pc += dec_s24(insn);
            else --sp_idx;
            DISPATCH();

        L_JUMP_IF_TRUE_KEEP:
            if (stk[sp_idx - 1].is_true()) pc += dec_s24(insn);
            else --sp_idx;
            DISPATCH();

        L_MAKE_CLOSURE: {
            sync_gc();
            SCM proto_scm = bc->consts[dec_u24(insn)];
            auto* proto = as_obj<BytecodeObj>(proto_scm);
            uint16_t nuv = proto->num_upvals;
            if (nuv <= ClosureObj::COMPACT_UPVAL_CAP && !proto->has_rest && proto->arity_req <= 6) [[likely]] {
                bool jit_fast = (proto->jit_code_int != nullptr && jit_bc_is_valid(proto) &&
                                 !proto->has_shadowed_fast_op &&
                                 v.jit_enabled && v.fast_arith_ok && v.fast_core_ok && !v.debug_opts.debug);
                void* jcode = jit_fast ? proto->jit_code_int : nullptr;
                auto* ncl = v.heap().alloc_compact_closure(proto_scm, static_cast<uint8_t>(proto->arity_req),
                                                           static_cast<uint8_t>(nuv), jcode, jit_fast);
                RELOAD_STK();
                for (uint16_t i = 0; i < nuv; ++i) {
                    UpvalDesc desc = proto->upval_descs[i];
                    SCM val = (desc.src == UpvalSrcKind::ParentLocal) ? stk[base_off + desc.idx] : upvals_ptr[desc.idx];
                    ncl->set_inline_upval(v.heap(), i, val);
                }
                stk[sp_idx++] = SCM::from_obj(ncl);
                DISPATCH();
            }
            auto* ncl = v.heap().alloc<ClosureObj>(proto->source_formals, proto->source_body, proto->cached_env);
            RELOAD_STK();
            ncl->bytecode.set(v.heap(), ncl, proto_scm);
            if (nuv > 0) {
                if (nuv <= ClosureObj::INLINE_UPVAL_CAP) [[likely]] {
                    ncl->set_full_inline_upval_cnt(static_cast<uint8_t>(nuv));
                    for (uint16_t i = 0; i < nuv; ++i) {
                        UpvalDesc desc = proto->upval_descs[i];
                        gc_store_inline_upval(v.heap(), ncl, i,
                                              (desc.src == UpvalSrcKind::ParentLocal) ? stk[base_off + desc.idx] : upvals_ptr[desc.idx]);
                    }
                } else {
                    // Root ncl on the VM stack before allocating VectorObj so GC inside skipped C stack cannot sweep it!
                    stk[sp_idx] = SCM::from_obj(ncl);
                    ++sp_idx;
                    sync_gc();
                    auto* uv = v.heap().alloc<VectorObj>(nuv, SCM_BOOL_F);
                    --sp_idx;
                    RELOAD_STK();
                    ncl = as_obj<ClosureObj>(stk[sp_idx]);
                    for (uint16_t i = 0; i < nuv; ++i) {
                        UpvalDesc desc = proto->upval_descs[i];
                        gc_store_vec(v.heap(), uv, uv->elts, i,
                                     (desc.src == UpvalSrcKind::ParentLocal) ? stk[base_off + desc.idx] : upvals_ptr[desc.idx]);
                    }
                    ncl->full_upvals().set(v.heap(), ncl, SCM::from_obj(uv));
                }
            }
            stk[sp_idx++] = SCM::from_obj(ncl);
            DISPATCH();
        }

