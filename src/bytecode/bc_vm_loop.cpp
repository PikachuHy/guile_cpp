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
#include "guile_cpp/runtime_views.hpp"
#include "bc_control_state.hpp"

namespace guile::bc_detail {

// Execute a compiled closure, resume a continuation, or resume from a JIT side-exit deopt point!
SCM run_bytecode_loop(ClosureObj* entry_cl, const SCM* entry_args, size_t entry_nargs,
                      ContinuationObj* resume_k, SCM resume_val,
                      const BytecodeDeoptResume* deopt, bool switch_dw_on_resume) {
    auto& v = vm();
    v.check_c_stack();
    auto& eng = bc_engine();

    const size_t entry_sp = eng.active_sp;
    const size_t entry_fp = eng.active_fp;
    const uint32_t entry_base = eng.active_base;
    int my_vm_depth = ++v.next_bc_inv_id;

    ScopedSkipStackRange skip_range_guard;
    struct DepthGuard {
        VM& vm_ref;
        BytecodeEngine& eng_ref;
        size_t esp, efp;
        uint32_t ebase;
        ScopedSkipStackRange* skip_guard;
        bool pushed_cl = false;
        bool pushed_bc = false;
        bool pushed_inv = false;
        ~DepthGuard() {
            skip_guard->deactivate();
            eng_ref.active_sp = esp;
            eng_ref.active_fp = efp;
            eng_ref.active_base = ebase;
            if (pushed_cl) {
                eng_ref.active_cl = eng_ref.saved_active_cls.back();
                eng_ref.saved_active_cls.pop_back();
            }
            if (pushed_bc) {
                eng_ref.active_bc = eng_ref.saved_active_bcs.back();
                eng_ref.saved_active_bcs.pop_back();
            }
            if (pushed_inv) {
                vm_ref.active_bc_invs.pop_back();
            }
        }
    } dguard{v, eng, entry_sp, entry_fp, entry_base, &skip_range_guard};
    eng.saved_active_cls.push_back(eng.active_cl);
    dguard.pushed_cl = true;
    eng.saved_active_bcs.push_back(eng.active_bc);
    dguard.pushed_bc = true;
    v.active_bc_invs.push_back(my_vm_depth);
    dguard.pushed_inv = true;

    // Unified generational young allocation scope shared seamlessly with ARM64 JIT!
    YoungAllocScope young_scope(v.heap());

    // Active registers
    ClosureObj* cl = nullptr;
    BytecodeObj* bc = nullptr;
    const SCM* upvals_ptr = nullptr;
    const uint32_t* pc = nullptr;
    uint32_t base_off = static_cast<uint32_t>(entry_sp);
    size_t sp_idx = entry_sp;
    size_t fp_idx = entry_fp;
    bool bc_fast_ok = true;
    // Strongly-typed, self-rooting VM control-flow & continuation-reentry state machine.
    VmControlState ctrl(v, eng);
    // Epoch-synchronized fast-op gates: structurally impossible for `bc_fast_ok` to go stale
    // after any `v.fast_sym_epoch` bump (module mutation, GOOPS callback, continuation resume, signal)!
    #define BC_FAST_EPOCH_OK (bc->fast_sym_epoch == 0 || bc->fast_sym_epoch == v.fast_sym_epoch)
    #define BC_FAST_ARITH (v.fast_arith_ok && bc_fast_ok && BC_FAST_EPOCH_OK)
    #define BC_FAST_CORE  (v.fast_core_ok && bc_fast_ok && BC_FAST_EPOCH_OK)

    auto sync_gc = [&]() noexcept {
        eng.active_sp = sp_idx;
        eng.active_fp = fp_idx;
        eng.active_base = base_off;
        eng.active_cl = cl ? SCM::from_obj(cl) : SCM_BOOL_F;
        eng.active_bc = bc ? SCM::from_obj(bc) : SCM_BOOL_F;
    };

    auto load_frame_regs = [&](ClosureObj* new_cl, BytecodeObj* new_bc) noexcept {
        cl = new_cl;
        bc = new_bc;
        bc_fast_ok = !new_bc->has_shadowed_fast_op;
        uint8_t icnt = cl->get_inline_upval_cnt();
        if (icnt > 0) {
            upvals_ptr = cl->inline_upvals_ptr();
        } else {
            SCM uv = cl->get_upvals_vec();
            upvals_ptr = is_vector(uv) ? as_obj<VectorObj>(uv)->elts.data() : nullptr;
        }
    };

    auto setup_closure_args = [&](ClosureObj* target_cl, BytecodeObj* target_bc,
                                  uint32_t target_base, const SCM* a, size_t na) {
        size_t req = target_bc->arity_req;
        size_t need = static_cast<size_t>(target_base) + target_bc->max_locals + target_bc->max_stack;
        // Defensive aliasing guard (#4): if `a` points inside `eng.stack`, snapshot BEFORE
        // `eng.ensure_stack(need)` or `list_n_rooted` can reallocate `eng.stack`!
        uintptr_t a_addr = reinterpret_cast<uintptr_t>(a);
        uintptr_t stk_lo = reinterpret_cast<uintptr_t>(eng.stack.data());
        uintptr_t stk_hi = stk_lo + eng.stack.size() * sizeof(SCM);
        bool aliases_stack = (na > 0 && a_addr >= stk_lo && a_addr < stk_hi);
        SCM small_snap[16];
        std::optional<ScmRootVec> big_snap;
        const SCM* src = a;
        if (aliases_stack && (need >= eng.stack.size() || target_bc->has_rest)) {
            if (na <= 16 && !target_bc->has_rest) {
                for (size_t i = 0; i < na; ++i) small_snap[i] = a[i];
                src = small_snap;
            } else {
                big_snap.emplace(v.heap(), na);
                big_snap->assign(a, a + na);
                src = big_snap->data();
            }
        }
        if (!target_bc->has_rest) {
            if (na != req) { sync_gc(); v.wrong_num_args(nullptr, SCM::from_obj(target_cl)); }
            eng.ensure_stack(need);
            SCM* dst = eng.stack.data() + target_base;
            for (size_t i = 0; i < na; ++i) dst[i] = src[i];
            for (size_t i = na; i < target_bc->max_locals; ++i) dst[i] = SCM_UNSPECIFIED;
        } else {
            if (na < req) { sync_gc(); v.wrong_num_args(nullptr, SCM::from_obj(target_cl)); }
            sync_gc();
            SCM rest_lst = v.list_n_rooted(src + req, na - req);
            eng.ensure_stack(need);
            SCM* dst = eng.stack.data() + target_base;
            for (size_t i = 0; i < req; ++i) dst[i] = src[i];
            dst[req] = rest_lst;
            for (size_t i = req + 1; i < target_bc->max_locals; ++i) dst[i] = SCM_UNSPECIFIED;
        }
    };

    auto setup_closure_args_from_stack = [&](ClosureObj* target_cl, BytecodeObj* target_bc,
                                             uint32_t target_base, size_t arg_off, size_t na) {
        size_t req = target_bc->arity_req;
        size_t need = static_cast<size_t>(target_base) + target_bc->max_locals + target_bc->max_stack;
        if (!target_bc->has_rest) {
            if (na != req) { sync_gc(); v.wrong_num_args(nullptr, SCM::from_obj(target_cl)); }
            eng.ensure_stack(need);
            SCM* base_p = eng.stack.data();
            if (target_base != arg_off) {
                std::memmove(base_p + target_base, base_p + arg_off, na * sizeof(SCM));
            }
            for (size_t i = na; i < target_bc->max_locals; ++i) base_p[target_base + i] = SCM_UNSPECIFIED;
        } else {
            if (na < req) { sync_gc(); v.wrong_num_args(nullptr, SCM::from_obj(target_cl)); }
            sync_gc();
            SCM rest_lst = v.list_n_rooted(eng.stack.data() + arg_off + req, na - req);
            eng.ensure_stack(need);
            SCM* base_p = eng.stack.data();
            if (target_base != arg_off && req > 0) {
                std::memmove(base_p + target_base, base_p + arg_off, req * sizeof(SCM));
            }
            base_p[target_base + req] = rest_lst;
            for (size_t i = req + 1; i < target_bc->max_locals; ++i) base_p[target_base + i] = SCM_UNSPECIFIED;
        }
    };

    auto install_pending_deopt_frames = [&](size_t target_sp) {
        auto pframes = std::move(v.pending_deopt_frames);
        auto pslots = std::move(v.pending_deopt_slots);
        v.pending_deopt_frames.clear();
        v.pending_deopt_slots.clear();
        size_t nf = pframes.size();
        if (nf == 0) return;
        size_t peak_need = 0;
        size_t cur_off = 0;
        for (size_t fi = 0; fi < nf; ++fi) {
            auto* fbc = as_obj<BytecodeObj>(pframes[fi].bc);
            size_t frame_peak = cur_off + fbc->max_locals + std::max<size_t>(fbc->max_stack, pframes[fi].stack_depth) + 16u;
            if (frame_peak > peak_need) peak_need = frame_peak;
            cur_off += fbc->max_locals + pframes[fi].stack_depth + 1u;
        }
        eng.ensure_stack(target_sp + peak_need);
        eng.ensure_frames(fp_idx + nf + 16);
        size_t cur_sp = target_sp;
        for (size_t fi = 0; fi < nf; ++fi) {
            const auto& pf = pframes[fi];
            auto* fcl = as_obj<ClosureObj>(pf.cl);
            auto* fbc = as_obj<BytecodeObj>(pf.bc);
            uint32_t f_base = static_cast<uint32_t>(cur_sp);
            SCM* dst = eng.stack.data() + cur_sp;
            for (size_t i = 0; i < fbc->max_locals; ++i) {
                dst[i] = (i < pf.num_locals && pf.slot_off + i < pslots.size()) ? pslots[pf.slot_off + i] : SCM_UNSPECIFIED;
            }
            for (size_t i = 0; i < pf.stack_depth; ++i) {
                size_t si = pf.slot_off + pf.num_locals + i;
                dst[fbc->max_locals + i] = (si < pslots.size()) ? pslots[si] : SCM_UNSPECIFIED;
            }
            uint32_t safe_pc = (pf.pc_off < fbc->code.size()) ? pf.pc_off : 0u;
            if (fi + 1 < nf) {
                uint32_t ret_slot = f_base + static_cast<uint32_t>(fbc->max_locals + pf.stack_depth);
                dst[fbc->max_locals + pf.stack_depth] = SCM_UNSPECIFIED;
                eng.frames[fp_idx++] = {
                    pf.cl, pf.bc, fbc->code.data() + safe_pc, f_base, ret_slot
                };
                cur_sp = static_cast<size_t>(ret_slot) + 1u;
            } else {
                load_frame_regs(fcl, fbc);
                pc = bc->code.data() + safe_pc;
                base_off = f_base;
                sp_idx = base_off + fbc->max_locals + pf.stack_depth;
            }
        }
    };

    // Shared continuation snapshot restoration used at initial resume, ContinuationEscape,
    // and direct/tail continuation invocation. Returns false when snapshot has 0 frames (caller finishes bottom return).
    auto restore_continuation_frames = [&](ContinuationObj* k, SCM rval) -> bool {
        size_t sn = k->snap_stack_size();
        size_t fn = k->snap_frames_size();
        if (fn == 0) return false;
        const VmFrameSnap* fd = k->snap_frames_data();
        size_t need = sn + as_obj<BytecodeObj>(fd[fn - 1].bytecode)->max_stack + 16u;
        for (size_t i = 0; i < fn; ++i) {
            auto* fbc = as_obj<BytecodeObj>(fd[i].bytecode);
            size_t fneed = static_cast<size_t>(fd[i].base_off) + fbc->max_locals + fbc->max_stack + 16u;
            if (fneed > need) need = fneed;
        }
        eng.ensure_stack(entry_sp + need);
        eng.ensure_frames(entry_fp + fn + 16);
        std::memcpy(eng.stack.data() + entry_sp, k->snap_stack_data(), sn * sizeof(SCM));
        for (size_t i = 0; i < fn; ++i) {
            const auto& sf = fd[i];
            auto* fbc = as_obj<BytecodeObj>(sf.bytecode);
            eng.frames[entry_fp + i] = {
                sf.closure, sf.bytecode, fbc->code.data() + sf.pc_off,
                static_cast<uint32_t>(entry_sp + sf.base_off),
                static_cast<uint32_t>(entry_sp + sf.ret_slot)
            };
        }
        fp_idx = entry_fp + fn - 1;
        const auto& topf = eng.frames[fp_idx];
        load_frame_regs(as_obj<ClosureObj>(topf.closure), as_obj<BytecodeObj>(topf.bytecode));
        pc = topf.pc;
        base_off = topf.base_off;
        sp_idx = entry_sp + sn;
        switch (fd[fn - 1].resume_action.kind) {
        case ResumeAction::Kind::SafepointNoValue:
            break;
        case ResumeAction::Kind::JumpIfFalse:
            if (rval.is_false()) pc += fd[fn - 1].resume_action.jf_delta;
            break;
        case ResumeAction::Kind::PushValue:
            eng.stack[sp_idx++] = rval;
            break;
        case ResumeAction::Kind::PushBool:
            eng.stack[sp_idx++] = SCM::from_bool(rval.is_true());
            break;
        }
        return true;
    };

    if (resume_k) {
        if (!restore_continuation_frames(resume_k, resume_val)) {
            return resume_val;
        }
    } else if (deopt && deopt->num_frames > 0) {
        size_t peak_need = 0;
        size_t cur_off = 0;
        for (size_t fi = 0; fi < deopt->num_frames; ++fi) {
            const auto& f = deopt->frames[fi];
            size_t frame_peak = cur_off + f.bc->max_locals + std::max<size_t>(f.bc->max_stack, f.stack_depth) + 16u;
            if (frame_peak > peak_need) peak_need = frame_peak;
            cur_off += f.bc->max_locals + f.stack_depth + 1u;
        }
        eng.ensure_stack(entry_sp + peak_need);
        eng.ensure_frames(entry_fp + deopt->num_frames + 16);
        size_t cur_sp = entry_sp;
        for (size_t fi = 0; fi < deopt->num_frames; ++fi) {
            const auto& f = deopt->frames[fi];
            uint32_t f_base = static_cast<uint32_t>(cur_sp);
            SCM* dst = eng.stack.data() + cur_sp;
            for (size_t i = 0; i < f.bc->max_locals; ++i) {
                dst[i] = (i < f.num_locals) ? f.locals_and_stack[i] : SCM_UNSPECIFIED;
            }
            for (size_t i = 0; i < f.stack_depth; ++i) {
                dst[f.bc->max_locals + i] = f.locals_and_stack[f.num_locals + i];
            }
            if (fi + 1 < deopt->num_frames) {
                uint32_t ret_slot = f_base + static_cast<uint32_t>(f.bc->max_locals + f.stack_depth);
                dst[f.bc->max_locals + f.stack_depth] = SCM_UNSPECIFIED;
                eng.frames[fp_idx++] = {
                    SCM::from_obj(f.cl), SCM::from_obj(f.bc),
                    f.bc->code.data() + f.pc_off,
                    f_base, ret_slot
                };
                cur_sp = static_cast<size_t>(ret_slot) + 1u;
            } else {
                load_frame_regs(f.cl, f.bc);
                pc = bc->code.data() + f.pc_off;
                base_off = f_base;
                sp_idx = base_off + f.bc->max_locals + f.stack_depth;
            }
        }
    } else {
        auto* entry_bc = as_obj<BytecodeObj>(entry_cl->bytecode);
        setup_closure_args(entry_cl, entry_bc, base_off, entry_args, entry_nargs);
        load_frame_regs(entry_cl, entry_bc);
        pc = bc->code.data();
        sp_idx = base_off + bc->max_locals;
    }

    // Single-source computed-goto jump table (auto-generated from bytecode_ops.def)
    static const void* dispatch_table[OP_NUM_OPS] = {
#define DEF_OP(NAME, OPERAND, POP, PUSH, GUARD, EFF, FLOW, JIT) &&L_##NAME,
#include "guile_cpp/bytecode_ops.def"
#undef DEF_OP
    };
    static_assert(sizeof(dispatch_table) / sizeof(dispatch_table[0]) == OP_NUM_OPS);

    SCM* stk = eng.stack.data();
    uint32_t insn = 0;
    #define RELOAD_STK() do { stk = eng.stack.data(); } while (0)

    auto refresh_bc_fast_ok = [&]() {
        if (bc && bc->fast_sym_epoch != 0 && bc->fast_sym_epoch != v.fast_sym_epoch) [[unlikely]] {
            sync_gc();
            bc_check_fast_sym_epoch(v, cl, bc, false);
            bc_fast_ok = !bc->has_shadowed_fast_op;
            RELOAD_STK();
        }
    };
    if (resume_k || (deopt && deopt->num_frames > 0)) {
        refresh_bc_fast_ok();
    }

    auto slow_gcall_at = [&](size_t snap_sp_val, uint16_t gi, size_t na, SCM a0, SCM a1 = SCM_UNSPECIFIED, SCM a2 = SCM_UNSPECIFIED, ResumeAction resume_action = ResumeAction::push_value()) -> SCM {
        sync_gc();
        SCM res = bc_slow_global_call_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, snap_sp_val,
                                               cl, bc, pc, base_off, false, gi, a0, a1, a2, na, resume_action);
        refresh_bc_fast_ok();
        return res;
    };
    auto slow_gcall = [&](uint16_t gi, size_t na, SCM a0, SCM a1 = SCM_UNSPECIFIED, SCM a2 = SCM_UNSPECIFIED) -> SCM {
        return slow_gcall_at(sp_idx - na, gi, na, a0, a1, a2);
    };

    // Shared native Bytecode VM dispatcher for control/dynamic-extent SpecialSubrs.
    enum class SpecialSubrOutcome : uint8_t { NotHandled, Redispatch, ValueProduced };
    auto try_special_subr = [&](SubrObj* sb, SCM callee, size_t fn_slot, size_t nargs, bool is_tail) -> SpecialSubrOutcome {
        auto set_call = [&](SCM h, size_t na) {
            stk[fn_slot] = h;
            sp_idx = fn_slot + 1 + na;
            insn = enc_u24(is_tail ? OP_TAIL_CALL : OP_CALL, static_cast<uint32_t>(na));
        };
        switch (sb->special) {
        case SpecialSubr::CallWithValues: {
            if (nargs != 2) { sync_gc(); v.wrong_num_args("call-with-values", callee); }
            sync_gc();
            SCM h;
            { OldAllocScope old_scope(v.heap()); h = eng.get_call_with_values_helper(); }
            RELOAD_STK();
            set_call(h, 2);
            return SpecialSubrOutcome::Redispatch;
        }
        case SpecialSubr::WithFluidStar: {
            if (nargs != 3) { sync_gc(); v.wrong_num_args("with-fluid*", callee); }
            SCM fl = stk[fn_slot + 1], val = stk[fn_slot + 2], thunk = stk[fn_slot + 3];
            if (!is_fluid(fl)) { sync_gc(); v.wrong_type_arg("with-fluid*", 1, fl, "fluid"); }
            if (!v.is_procedure(thunk)) { sync_gc(); v.wrong_type_arg("with-fluid*", 3, thunk, "procedure"); }
            sync_gc();
            bc_detail::DynWindTxn dw_txn(v);
            SCM h;
            {
                OldAllocScope old_scope(v.heap());
                HandleScope hs(v.heap());
                Handle h_fl = hs.create(fl);
                Handle h_val = hs.create(val);
                h = eng.get_dyn_guard_helper();
                SCM old_val = v.fluid_raw_ref(h_fl.get());
                Handle h_dw = hs.create(v.heap().alloc_scm<DynWindObj>(DynWindKind::Fluid, h_fl.get(), h_val.get(), old_val, SCM_BOOL_F, dw_txn.saved_dw, v.next_dw_id++));
                v.fluid_set(h_fl.get(), h_val.get());
                v.current_dynwind = h_dw.get();
                dw_txn.set_installed(h_dw.get());
            }
            eng.ensure_stack(fn_slot + 8);
            RELOAD_STK();
            dw_txn.commit();
            SCM live_thunk = stk[fn_slot + 3];
            stk[fn_slot + 1] = dw_txn.saved_dw;
            stk[fn_slot + 2] = live_thunk;
            stk[fn_slot + 3] = SCM_BOOL_F;
            set_call(h, 3);
            return SpecialSubrOutcome::Redispatch;
        }
        case SpecialSubr::WithFluidsStar: {
            if (nargs != 3) { sync_gc(); v.wrong_num_args("with-fluids*", callee); }
            SCM fls = stk[fn_slot + 1], vals = stk[fn_slot + 2], thunk = stk[fn_slot + 3];
            int64_t flen = scm_ilength(fls);
            int64_t vlen = scm_ilength(vals);
            if (flen < 0) { sync_gc(); v.wrong_type_arg("with-fluids*", 1, fls, "list"); }
            if (vlen < 0) { sync_gc(); v.wrong_type_arg("with-fluids*", 2, vals, "list"); }
            if (flen != vlen) { sync_gc(); v.out_of_range("with-fluids*", vals); }
            for (SCM fc = fls; is_pair(fc); fc = cdr(fc)) {
                if (!is_fluid(car(fc))) { sync_gc(); v.wrong_type_arg("with-fluids*", 1, car(fc), "fluid"); }
            }
            if (!v.is_procedure(thunk)) { sync_gc(); v.wrong_type_arg("with-fluids*", 3, thunk, "procedure"); }
            if (flen == 0) {
                set_call(thunk, 0);
                return SpecialSubrOutcome::Redispatch;
            }
            sync_gc();
            bc_detail::DynWindTxn dw_txn(v);
            SCM h;
            {
                OldAllocScope old_scope(v.heap());
                HandleScope hs(v.heap());
                Handle h_fcur = hs.create(fls);
                Handle h_vcur = hs.create(vals);
                h = eng.get_dyn_guard_helper();
                while (is_pair(h_fcur.get()) && is_pair(h_vcur.get())) {
                    SCM fl = car(h_fcur.get()), val = car(h_vcur.get());
                    SCM old_val = v.fluid_raw_ref(fl);
                    Handle h_dw = hs.create(v.heap().alloc_scm<DynWindObj>(DynWindKind::Fluid, fl, val, old_val, SCM_BOOL_F, v.current_dynwind, v.next_dw_id++));
                    v.fluid_set(car(h_fcur.get()), car(h_vcur.get()));
                    v.current_dynwind = h_dw.get();
                    dw_txn.set_installed(h_dw.get());
                    h_fcur.set(cdr(h_fcur.get()));
                    h_vcur.set(cdr(h_vcur.get()));
                }
            }
            eng.ensure_stack(fn_slot + 8);
            RELOAD_STK();
            dw_txn.commit();
            SCM live_thunk = stk[fn_slot + 3];
            stk[fn_slot + 1] = dw_txn.saved_dw;
            stk[fn_slot + 2] = live_thunk;
            stk[fn_slot + 3] = SCM_BOOL_F;
            set_call(h, 3);
            return SpecialSubrOutcome::Redispatch;
        }
        case SpecialSubr::WithDynamicState: {
            if (nargs != 2) { sync_gc(); v.wrong_num_args("with-dynamic-state", callee); }
            SCM ds = stk[fn_slot + 1], thunk = stk[fn_slot + 2];
            if (!is_dynamic_state(ds)) { sync_gc(); v.wrong_type_arg("with-dynamic-state", 1, ds, "dynamic-state"); }
            if (!v.is_procedure(thunk)) { sync_gc(); v.wrong_type_arg("with-dynamic-state", 2, thunk, "procedure"); }
            sync_gc();
            bc_detail::DynWindTxn dw_txn(v);
            SCM h;
            {
                OldAllocScope old_scope(v.heap());
                HandleScope hs(v.heap());
                Handle h_ds = hs.create(ds);
                Handle h_old_ds = hs.create(v.current_dyn_state);
                h = eng.get_dyn_guard_helper();
                Handle h_dw = hs.create(v.heap().alloc_scm<DynWindObj>(DynWindKind::DynState, h_ds.get(), h_old_ds.get(), SCM_BOOL_F, SCM_BOOL_F, dw_txn.saved_dw, v.next_dw_id++));
                (void)v.set_current_dynamic_state(h_ds.get());
                v.current_dynwind = h_dw.get();
                dw_txn.set_installed(h_dw.get());
            }
            eng.ensure_stack(fn_slot + 8);
            RELOAD_STK();
            dw_txn.commit();
            SCM live_thunk = stk[fn_slot + 2];
            stk[fn_slot + 1] = dw_txn.saved_dw;
            stk[fn_slot + 2] = live_thunk;
            stk[fn_slot + 3] = SCM_BOOL_F;
            set_call(h, 3);
            return SpecialSubrOutcome::Redispatch;
        }
        case SpecialSubr::CallWithBlockedAsyncs: {
            if (nargs != 1) { sync_gc(); v.wrong_num_args("call-with-blocked-asyncs", callee); }
            SCM thunk = stk[fn_slot + 1];
            if (!v.is_procedure(thunk)) { sync_gc(); v.wrong_type_arg("call-with-blocked-asyncs", 1, thunk, "procedure"); }
            sync_gc();
            bc_detail::DynWindTxn dw_txn(v);
            SCM h;
            {
                OldAllocScope old_scope(v.heap());
                HandleScope hs(v.heap());
                h = eng.get_dyn_guard_helper();
                SCM dw = v.heap().alloc_scm<DynWindObj>(DynWindKind::AsyncBlock, SCM::from_fixnum(1), SCM_BOOL_F, SCM_BOOL_F, SCM_BOOL_F, dw_txn.saved_dw, v.next_dw_id++);
                ++v.async_block_count;
                v.current_dynwind = dw;
            }
            eng.ensure_stack(fn_slot + 8);
            RELOAD_STK();
            dw_txn.commit();
            SCM live_thunk = stk[fn_slot + 1];
            stk[fn_slot + 1] = dw_txn.saved_dw;
            stk[fn_slot + 2] = live_thunk;
            stk[fn_slot + 3] = SCM_BOOL_T;
            set_call(h, 3);
            return SpecialSubrOutcome::Redispatch;
        }
        case SpecialSubr::CallWithUnblockedAsyncs: {
            if (nargs != 1) { sync_gc(); v.wrong_num_args("call-with-unblocked-asyncs", callee); }
            SCM thunk = stk[fn_slot + 1];
            if (!v.is_procedure(thunk)) { sync_gc(); v.wrong_type_arg("call-with-unblocked-asyncs", 1, thunk, "procedure"); }
            if (v.async_block_count <= 0) {
                sync_gc();
                v.misc_error("call-with-unblocked-asyncs", "asyncs already unblocked");
            }
            sync_gc();
            bc_detail::DynWindTxn dw_txn(v);
            SCM h;
            {
                OldAllocScope old_scope(v.heap());
                HandleScope hs(v.heap());
                h = eng.get_unblock_async_helper();
                SCM dw = v.heap().alloc_scm<DynWindObj>(DynWindKind::AsyncBlock, SCM::from_fixnum(-1), SCM_BOOL_F, SCM_BOOL_F, SCM_BOOL_F, dw_txn.saved_dw, v.next_dw_id++);
                --v.async_block_count;
                v.current_dynwind = dw;
            }
            eng.ensure_stack(fn_slot + 8);
            RELOAD_STK();
            dw_txn.commit();
            SCM live_thunk = stk[fn_slot + 1];
            stk[fn_slot + 1] = dw_txn.saved_dw;
            stk[fn_slot + 2] = live_thunk;
            stk[fn_slot + 3] = SCM_BOOL_F;
            set_call(h, 3);
            return SpecialSubrOutcome::Redispatch;
        }
        case SpecialSubr::WithStackId: {
            if (nargs != 2) { sync_gc(); v.wrong_num_args("start-stack", callee); }
            SCM id = stk[fn_slot + 1], thunk = stk[fn_slot + 2];
            if (!v.is_procedure(thunk)) { sync_gc(); v.wrong_type_arg("start-stack", 2, thunk, "procedure"); }
            sync_gc();
            bc_detail::DynWindTxn dw_txn(v);
            SCM h;
            {
                OldAllocScope old_scope(v.heap());
                HandleScope hs(v.heap());
                Handle h_id = hs.create(id);
                SCM old_id = v.current_stack_id;
                uint64_t old_ep = v.current_stack_epoch;
                uint64_t new_ep = v.next_stack_epoch++;
                h = eng.get_stack_id_helper();
                SCM dw = v.heap().alloc_scm<DynWindObj>(
                    DynWindKind::StackId, h_id.get(), old_id,
                    SCM::from_fixnum(static_cast<int64_t>(new_ep)),
                    SCM::from_fixnum(static_cast<int64_t>(old_ep)),
                    dw_txn.saved_dw, v.next_dw_id++);
                v.current_stack_id = h_id.get();
                v.current_stack_epoch = new_ep;
                v.current_dynwind = dw;
            }
            eng.ensure_stack(fn_slot + 8);
            RELOAD_STK();
            dw_txn.commit();
            SCM live_thunk = stk[fn_slot + 2];
            stk[fn_slot + 1] = dw_txn.saved_dw;
            stk[fn_slot + 2] = live_thunk;
            stk[fn_slot + 3] = SCM_BOOL_F;
            set_call(h, 3);
            return SpecialSubrOutcome::Redispatch;
        }
        case SpecialSubr::Catch:
        case SpecialSubr::LazyCatch:
        case SpecialSubr::WithThrowHandler: {
            bool is_catch = (sb->special == SpecialSubr::Catch);
            const char* sname = is_catch ? "catch"
                              : (sb->special == SpecialSubr::LazyCatch ? "lazy-catch" : "with-throw-handler");
            if (is_catch ? (nargs < 3 || nargs > 4) : (nargs != 3)) {
                sync_gc(); v.wrong_num_args(sname, callee);
            }
            SCM key = stk[fn_slot + 1], thunk = stk[fn_slot + 2], handler = stk[fn_slot + 3];
            if (key != SCM_BOOL_T && !is_symbol(key)) { sync_gc(); v.wrong_type_arg(sname, 1, key, "symbol or #t"); }
            if (!v.is_procedure(thunk)) { sync_gc(); v.wrong_type_arg(sname, 2, thunk, "procedure"); }
            if (!v.is_procedure(handler)) { sync_gc(); v.wrong_type_arg(sname, 3, handler, "procedure"); }
            SCM pre_unwind = (is_catch && nargs == 4) ? stk[fn_slot + 4] : SCM_BOOL_F;
            if (is_catch && nargs == 4 && !pre_unwind.is_false() && !v.is_procedure(pre_unwind)) {
                sync_gc(); v.wrong_type_arg("catch", 4, pre_unwind, "procedure");
            }
            sync_gc();
            bc_detail::DynWindTxn dw_txn(v);
            SCM dw, h;
            {
                OldAllocScope old_scope(v.heap());
                HandleScope hs(v.heap());
                DynWindKind dk = is_catch ? DynWindKind::Catch
                               : (sb->special == SpecialSubr::LazyCatch ? DynWindKind::LazyCatch : DynWindKind::ThrowHandler);
                h = eng.get_catch_helper();
                Handle h_dw = hs.create(v.heap().alloc_scm<DynWindObj>(dk, key, handler, pre_unwind, SCM_BOOL_F, dw_txn.saved_dw, v.next_dw_id++));
                v.current_dynwind = h_dw.get();
                dw = h_dw.get();
            }
            eng.ensure_stack(fn_slot + 8);
            RELOAD_STK();
            dw_txn.commit();
            SCM live_thunk = stk[fn_slot + 2];
            stk[fn_slot + 1] = dw;
            stk[fn_slot + 2] = live_thunk;
            set_call(h, 2);
            return SpecialSubrOutcome::Redispatch;
        }
        case SpecialSubr::Force: {
            if (nargs != 1) { sync_gc(); v.wrong_num_args("force", callee); }
            SCM p = stk[fn_slot + 1];
            if (!is_promise(p)) { sync_gc(); v.wrong_type_arg("force", 1, p, "promise"); }
            auto* pr = as_obj<PromiseObj>(p);
            if (pr->forced) {
                if (is_tail) {
                    stk[sp_idx++] = pr->expr_or_val;
                } else {
                    stk[fn_slot] = pr->expr_or_val;
                    sp_idx = fn_slot + 1;
                }
                return SpecialSubrOutcome::ValueProduced;
            }
            sync_gc();
            SCM h, thunk;
            {
                OldAllocScope old_scope(v.heap());
                HandleScope hs(v.heap());
                Handle h_p = hs.create(p);
                Handle h_thunk = hs.create(
                    (pr->env == SCM_BOOL_T && is_closure(pr->expr_or_val))
                        ? pr->expr_or_val
                        : SCM::from_obj(bytecode_compile_top_expr(pr->expr_or_val, pr->env)));
                h = eng.get_force_helper();
                thunk = h_thunk.get();
                p = h_p.get();
            }
            eng.ensure_stack(fn_slot + 8);
            RELOAD_STK();
            stk[fn_slot + 1] = p;
            stk[fn_slot + 2] = thunk;
            set_call(h, 2);
            return SpecialSubrOutcome::Redispatch;
        }
        case SpecialSubr::PrimitiveEval: {
            if (nargs != 1) { sync_gc(); v.wrong_num_args("primitive-eval", callee); }
            SCM raw_form = stk[fn_slot + 1];
            sync_gc();
            SCM form, xform, env, h;
            {
                OldAllocScope old_scope(v.heap());
                HandleScope hs(v.heap());
                Handle h_form = hs.create(is_pair(raw_form) ? copy_tree_preserving_source_props_pub(v, raw_form) : raw_form);
                Handle h_xform = hs.create(v.current_module_transformer());
                Handle h_tl = hs.create(v.current_module_lookup_closure());
                Handle h_env = hs.create(h_tl.get().is_true() ? v.list1(h_tl) : SCM_EOL);
                if (h_xform.get().is_true() && v.is_procedure(h_xform.get())) {
                    h = eng.get_eval_xform_helper();
                } else {
                    h = SCM::from_obj(bytecode_compile_top_expr(h_form.get(), h_env.get()));
                }
                form = h_form.get();
                xform = h_xform.get();
                env = h_env.get();
            }
            eng.ensure_stack(fn_slot + 8);
            RELOAD_STK();
            if (xform.is_true() && v.is_procedure(xform)) {
                stk[fn_slot + 1] = xform;
                stk[fn_slot + 2] = form;
                stk[fn_slot + 3] = env;
                set_call(h, 3);
            } else {
                set_call(h, 0);
            }
            return SpecialSubrOutcome::Redispatch;
        }
        case SpecialSubr::Eval: {
            if (nargs != 2) { sync_gc(); v.wrong_num_args("eval", callee); }
            SCM raw_form = stk[fn_slot + 1];
            SCM mod = stk[fn_slot + 2];
            if (v.is_module(mod)) {
                sync_gc();
                bc_detail::DynWindTxn dw_txn(v);
                SCM form, xform, env, h;
                bool has_xform = false;
                {
                    OldAllocScope old_scope(v.heap());
                    HandleScope hs(v.heap());
                    Handle h_mod = hs.create(mod);
                    Handle h_form = hs.create(is_pair(raw_form) ? copy_tree_preserving_source_props_pub(v, raw_form) : raw_form);
                    Handle h_old_mod = hs.create(v.fluid_raw_ref(v.the_module_fluid));
                    Handle h_dw = hs.create(v.heap().alloc_scm<DynWindObj>(DynWindKind::Fluid, v.the_module_fluid, h_mod.get(), h_old_mod.get(), SCM_BOOL_F, dw_txn.saved_dw, v.next_dw_id++));
                    (void)v.set_current_module(h_mod.get());
                    v.current_dynwind = h_dw.get();
                    dw_txn.set_installed(h_dw.get());
                    Handle h_xform = hs.create(v.current_module_transformer());
                    Handle h_tl = hs.create(v.module_lookup_closure(h_mod.get()));
                    Handle h_env = hs.create(h_tl.get().is_true() ? v.list1(h_tl) : SCM_EOL);
                    has_xform = (h_xform.get().is_true() && v.is_procedure(h_xform.get()));
                    h = has_xform ? eng.get_eval_mod_guard_helper() : eng.get_eval_compile_guard_helper();
                    form = h_form.get();
                    xform = h_xform.get();
                    env = h_env.get();
                }
                eng.ensure_stack(fn_slot + 10);
                RELOAD_STK();
                dw_txn.commit();
                if (has_xform) {
                    stk[fn_slot + 1] = dw_txn.saved_dw;
                    stk[fn_slot + 2] = xform;
                    stk[fn_slot + 3] = SCM_BOOL_F;
                    stk[fn_slot + 4] = form;
                    stk[fn_slot + 5] = env;
                    set_call(h, 5);
                } else {
                    stk[fn_slot + 1] = dw_txn.saved_dw;
                    stk[fn_slot + 2] = form;
                    stk[fn_slot + 3] = SCM_BOOL_F;
                    stk[fn_slot + 4] = env;
                    set_call(h, 4);
                }
                return SpecialSubrOutcome::Redispatch;
            }
            if (!mod.is_null() && !is_pair(mod)) {
                sync_gc();
                v.wrong_type_arg("eval", 2, mod, "module or environment");
            }
            sync_gc();
            SCM thunk;
            {
                OldAllocScope old_scope(v.heap());
                HandleScope hs(v.heap());
                Handle h_mod = hs.create(mod);
                Handle h_form = hs.create(is_pair(raw_form) ? copy_tree_preserving_source_props_pub(v, raw_form) : raw_form);
                thunk = SCM::from_obj(bytecode_compile_top_expr(h_form.get(), h_mod.get()));
            }
            RELOAD_STK();
            set_call(thunk, 0);
            return SpecialSubrOutcome::Redispatch;
        }
        case SpecialSubr::LocalEval: {
            if (nargs < 1 || nargs > 2) { sync_gc(); v.wrong_num_args("local-eval", callee); }
            SCM raw_form = stk[fn_slot + 1];
            SCM env = (nargs == 2) ? stk[fn_slot + 2] : SCM_UNDEFINED;
            if (nargs == 2 && !env.is_null() && !is_pair(env)) {
                sync_gc();
                v.wrong_type_arg("local-eval", 2, env, "environment");
            }
            sync_gc();
            SCM thunk;
            {
                OldAllocScope old_scope(v.heap());
                HandleScope hs(v.heap());
                Handle h_env = hs.create(env);
                Handle h_form = hs.create(is_pair(raw_form) ? copy_tree_preserving_source_props_pub(v, raw_form) : raw_form);
                if (h_env.get().is_undefined()) {
                    Handle h_tl = hs.create(v.current_module_lookup_closure());
                    h_env.set(h_tl.get().is_true() ? v.list1(h_tl) : SCM_EOL);
                }
                thunk = SCM::from_obj(bytecode_compile_top_expr(h_form.get(), h_env.get()));
            }
            RELOAD_STK();
            set_call(thunk, 0);
            return SpecialSubrOutcome::Redispatch;
        }
        default:
            return SpecialSubrOutcome::NotHandled;
        }
    };

    // All live SCM state in run_bytecode_loop is precisely rooted in eng.stack / eng.frames / eng.active_cl.
    // Skip this function's own local spill area [sp, fp - 0x50) during conservative C-stack scanning so dead
    // bytecode temporaries never pin unreachable objects (e.g., temporary modules/ports in gc.test/r107) across GC.
#if (defined(__aarch64__) || defined(__x86_64__)) && !defined(GUILE_HAS_ASAN)
    {
        uintptr_t bc_sp = 0;
#if defined(__aarch64__)
        asm volatile("mov %0, sp" : "=r"(bc_sp));
#else
        asm volatile("mov %%rsp, %0" : "=r"(bc_sp));
#endif
        uintptr_t bc_fp = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
        // On ARM64 (x19..x28 = 80B) and SysV x86_64 (rbx,r12..r15 = 40B), callee-saved GPRs sit
        // immediately below bc_fp; [bc_sp, bc_fp - 0x50) is run_bytecode_loop's own local spill frame.
        if (bc_fp > bc_sp + 0x60) {
            skip_range_guard.activate(v.heap(), bc_sp, bc_fp - 0x50);
        }
    }
#endif

    // Unified catch-unwind frame installer shared by L_PRE_UNWIND_FINISH and catch(SchemeThrow).
    auto prepare_catch_unwind_frame = [&](SCM dw_scm, ptrdiff_t live_fp, RewoundCatchMatch rw,
                                          SCM tkey, SCM targs) {
        v.pending_throw_frames.clear();
        v.pending_throw_hit_barrier = false;
        ctrl.restore_outer_rewinding_k();
        SCM uw_h;
        DynWindObj* dw = nullptr;
        {
            OldAllocScope old_scope(v.heap());
            HandleScope hs(v.heap());
            Handle h_rk = hs.create(rw.k_obj);
            Handle h_dw = hs.create(dw_scm);
            Handle h_tk = hs.create(tkey);
            Handle h_ta = hs.create(targs);
            uw_h = eng.get_catch_unwind_helper();
            rw.k_obj = h_rk.get();
            dw_scm = h_dw.get();
            tkey = h_tk.get();
            targs = h_ta.get();
            dw = as_obj<DynWindObj>(dw_scm);
        }
        RELOAD_STK();
        if (rw.matched()) {
            auto* rk = as_obj<ContinuationObj>(rw.k_obj);
            size_t sn = rk->snap_stack_size();
            const VmFrameSnap* fd = rk->snap_frames_data();
            size_t keep_fn = rw.snap_frame_idx + 1;
            uint32_t top_max_stk = as_obj<BytecodeObj>(fd[rw.snap_frame_idx].bytecode)->max_stack;
            uint32_t top_max_loc = as_obj<BytecodeObj>(fd[rw.snap_frame_idx].bytecode)->max_locals;
            size_t target_base = entry_sp + fd[rw.snap_frame_idx].base_off;
            eng.ensure_stack(std::max(entry_sp + sn + top_max_stk, target_base + top_max_loc + 8 + top_max_stk));
            eng.ensure_frames(entry_fp + keep_fn + 16);
            RELOAD_STK();
            if (rk->vm_depth != my_vm_depth) {
                ctrl.install_takeover(rk, my_vm_depth);
            }
            std::memcpy(stk + entry_sp, rk->snap_stack_data(), sn * sizeof(SCM));
            for (size_t i = 0; i < keep_fn; ++i) {
                const auto& sf = fd[i];
                auto* fbc = as_obj<BytecodeObj>(sf.bytecode);
                eng.frames[entry_fp + i] = {
                    sf.closure, sf.bytecode, fbc->code.data() + sf.pc_off,
                    static_cast<uint32_t>(entry_sp + sf.base_off),
                    static_cast<uint32_t>(entry_sp + sf.ret_slot)
                };
            }
            fp_idx = entry_fp + rw.snap_frame_idx;
            const auto& cf = eng.frames[fp_idx];
            load_frame_regs(as_obj<ClosureObj>(cf.closure), as_obj<BytecodeObj>(cf.bytecode));
            pc = cf.pc;
            base_off = cf.base_off;
        } else {
            size_t target_fp = (static_cast<size_t>(live_fp) != fp_idx) ? static_cast<size_t>(live_fp) : fp_idx;
            const auto& cf = eng.frames[target_fp];
            auto* tbc = as_obj<BytecodeObj>(cf.bytecode);
            eng.ensure_stack(cf.base_off + tbc->max_locals + 8 + tbc->max_stack);
            RELOAD_STK();
            if (target_fp != fp_idx) {
                fp_idx = target_fp;
                load_frame_regs(as_obj<ClosureObj>(cf.closure), tbc);
                pc = cf.pc;
                base_off = cf.base_off;
            }
        }
        // Mark ALL Catch/LazyCatch nodes from current_dynwind up to dw_scm (inclusive) as
        // unwinding: their VM frames were just popped down to target_fp, so any throw from
        // an inner dynamic-wind after-thunk (or a call/cc re-entering it) must skip these
        // dead catch frames instead of breaking out past enclosing live catches!
        for (SCM cur_dw = v.current_dynwind; is_a<DynWindObj>(cur_dw, ObjTag::DynWind); ) {
            auto* cdw = as_obj<DynWindObj>(cur_dw);
            if (cdw->kind == DynWindKind::Catch || cdw->kind == DynWindKind::LazyCatch) {
                cdw->set_unwinding(true);
            }
            if (cur_dw == dw_scm) break;
            cur_dw = cdw->parent;
        }
        size_t fn_slot = base_off + bc->max_locals;
        stk[fn_slot] = uw_h;
        stk[fn_slot + 1] = dw->parent;
        stk[fn_slot + 2] = tkey;
        stk[fn_slot + 3] = targs;
        stk[fn_slot + 4] = dw->b;
        sp_idx = fn_slot + 5;
        insn = enc_u24(OP_TAIL_CALL, 4);
    };

    #define DISPATCH() do { insn = *pc++; goto *dispatch_table[dec_op(insn)]; } while (0)
    // Compile-time guard binding: forces VM fast-path guards to agree with bytecode_ops.def!
    #define VM_ARITH_GUARD(OP) (([]() consteval { static_assert(op_guard_kind(OP) == GuardKind::Arith, #OP " must declare GuardKind::Arith in bytecode_ops.def"); return true; }()) && BC_FAST_ARITH)
    #define VM_CORE_GUARD(OP)  (([]() consteval { static_assert(op_guard_kind(OP) == GuardKind::Core,  #OP " must declare GuardKind::Core in bytecode_ops.def");  return true; }()) && BC_FAST_CORE)

    bool pending_resume_switch_dw = (resume_k != nullptr && switch_dw_on_resume);
    bool pending_deopt_sig_check = (deopt != nullptr || resume_k != nullptr);
    bool has_bottom_ret = false;
    SCM bottom_ret = SCM_UNSPECIFIED;
    ctrl.snapshot_outer_rewinding_k();
    while (true) {
        try {
            try {
            if (ctrl.pending_esc.has_value()) [[unlikely]] {
                SCM esc_k_obj = ctrl.pending_esc->target_k_obj;
                SCM esc_ret_val = ctrl.pending_esc->return_val;
                ctrl.pending_esc.reset();
                auto* k = as_obj<ContinuationObj>(esc_k_obj);
                eng.ensure_stack(entry_sp + 2);
                eng.stack[entry_sp] = esc_k_obj;
                eng.stack[entry_sp + 1] = esc_ret_val;
                // Synchronize BOTH local registers and eng.active_* before switch_dynwind_pub so
                // any GC or SchemeThrow inside an after/before thunk cannot see dead unwound frames!
                fp_idx = entry_fp;
                sp_idx = entry_sp + 2;
                base_off = static_cast<uint32_t>(entry_sp);
                cl = nullptr;
                bc = nullptr;
                upvals_ptr = nullptr;
                sync_gc();
                {
                    OldAllocScope old_scope(v.heap());
                    ReentryActGuard ract_guard(v, esc_k_obj, esc_ret_val, k->dynwind_chain);
                    RewindingKScope rk_scope(v, esc_k_obj);
                    switch_dynwind_pub(k->dynwind_chain);
                }
                RELOAD_STK();
                k = as_obj<ContinuationObj>(stk[entry_sp]);
                SCM ret_val_esc = stk[entry_sp + 1];
                if (!restore_continuation_frames(k, ret_val_esc)) {
                    has_bottom_ret = true;
                    bottom_ret = ret_val_esc;
                    break;
                }
                RELOAD_STK();
            }
            if (pending_resume_switch_dw) [[unlikely]] {
                pending_resume_switch_dw = false;
                sync_gc();
                {
                    OldAllocScope old_scope(v.heap());
                    RewindingKScope rk_scope(v, SCM::from_obj(resume_k));
                    switch_dynwind_pub(resume_k->dynwind_chain);
                }
                RELOAD_STK();
            }
            if (pending_deopt_sig_check) [[unlikely]] {
                pending_deopt_sig_check = false;
                if (g_any_sig_pending && v.async_block_count == 0) {
                    sync_gc();
                    bc_deliver_signals_with_act(v, my_vm_depth, entry_sp, entry_fp, fp_idx, sp_idx,
                                                cl, bc, pc, base_off);
                    RELOAD_STK();
                    refresh_bc_fast_ok();
                }
            }
            if (ctrl.pending_throw != PendingThrowAction::None) [[unlikely]] {
                PendingThrowAction act = ctrl.pending_throw;
                ctrl.pending_throw = PendingThrowAction::None;
                if (act == PendingThrowAction::TailCallHelper) goto L_TAIL_CALL_NO_SIG;
                goto L_CALL;
            }
            DISPATCH();

        #include "bc_ops_core.inc"
        #include "bc_ops_calls.inc"
        #include "bc_ops_data.inc"
        #include "bc_ops_meta.inc"

            } catch (const std::exception&) {
                v.rethrow_cpp_exception_as_scheme("vm");
            }

        } catch (const ContinuationEscape& esc) {
            if (esc.target_vm_depth == my_vm_depth && esc.target_k_obj.is_false()) {
                return esc.return_val;
            }
            if (esc.target_vm_depth == my_vm_depth && is_continuation(esc.target_k_obj)) {
                ctrl.pending_esc.emplace(esc);
                continue;
            }
            throw;
        } catch (const SchemeThrow& ex) {
            // A nested VM activation inside `try` may have grown/reallocated `eng.stack`
            // before throwing; reload cached `stk` immediately and read `eng.stack` directly
            // inside `find_catch_frame` so stale `stk` can never cause heap-use-after-free.
            RELOAD_STK();
            SCM tkey = ex.key;
            SCM targs = ex.args;
            auto find_catch_frame = [&](SCM dw_scm) -> ptrdiff_t {
                if (bc && bc->is_catch_helper && eng.stack[base_off + 0] == dw_scm) {
                    return static_cast<ptrdiff_t>(fp_idx);
                }
                for (ptrdiff_t i = static_cast<ptrdiff_t>(fp_idx) - 1; i >= static_cast<ptrdiff_t>(entry_fp); --i) {
                    if (as_obj<BytecodeObj>(eng.frames[i].bytecode)->is_catch_helper &&
                        eng.stack[eng.frames[i].base_off + 0] == dw_scm) {
                        return i;
                    }
                }
                return -1;
            };
            bool handled_here = false;
            while (true) {
                SCM found = SCM_BOOL_F;
                ptrdiff_t found_fp = -1;
                RewoundCatchMatch found_rw;
                SCM dw_cur = v.current_dynwind;
                while (is_a<DynWindObj>(dw_cur, ObjTag::DynWind)) {
                    auto* dw = as_obj<DynWindObj>(dw_cur);
                    if ((dw->kind == DynWindKind::Catch || dw->kind == DynWindKind::LazyCatch || dw->kind == DynWindKind::ThrowHandler) &&
                        (dw->a == SCM_BOOL_T || dw->a == tkey)) {
                        if (((dw->kind == DynWindKind::ThrowHandler || dw->kind == DynWindKind::LazyCatch) && dw->is_preunwind()) ||
                            ((dw->kind == DynWindKind::Catch || dw->kind == DynWindKind::LazyCatch) && dw->is_unwinding())) {
                            dw_cur = dw->parent;
                            continue;
                        }
                        ptrdiff_t cfp = find_catch_frame(dw_cur);
                        if (cfp >= 0) {
                            found = dw_cur;
                            found_fp = cfp;
                            break;
                        }
                        if (auto rw = ctrl.find_rewound_catch(dw_cur, entry_fp, my_vm_depth); rw.matched()) {
                            found = dw_cur;
                            found_rw = rw;
                            break;
                        }
                        if (dw->kind == DynWindKind::ThrowHandler) {
                            // Outer ThrowHandler above this VM activation: run via rethrow_after_helper
                            // so call/cc inside the throw-handler ALWAYS resumes into OP_RETHROW (never pc after throw)!
                            found = dw_cur;
                            break;
                        }
                        // Matching Catch / LazyCatch lives in an outer activation
                        break;
                    }
                    dw_cur = dw->parent;
                }
                if (found.is_false()) break;

                auto* dw = as_obj<DynWindObj>(found);
                sync_gc();
                const size_t cur_max_stk = bc ? bc->max_stack : 16u;
                if (dw->kind == DynWindKind::LazyCatch) {
                    // Dispatch LazyCatch unwind + handler + rethrow entirely via lazy_catch_after_helper
                    // so call/cc inside an after-thunk NEVER resumes after (throw ...)!
                    SCM h;
                    {
                        OldAllocScope old_scope(v.heap());
                        HandleScope hs(v.heap());
                        Handle h_found = hs.create(found);
                        Handle h_tk = hs.create(tkey);
                        Handle h_ta = hs.create(targs);
                        SCM stk_obj = build_stack_from_exec_acts(v, v.current_stack_id);
                        v.fluid_set(v.the_last_stack_fluid, stk_obj);
                        h = eng.get_lazy_catch_after_helper();
                        found = h_found.get();
                        tkey = h_tk.get();
                        targs = h_ta.get();
                        dw = as_obj<DynWindObj>(found);
                    }
                    dw->set_unwinding(true);
                    eng.ensure_frames(fp_idx + 2);
                    eng.ensure_stack(sp_idx + 10 + cur_max_stk);
                    RELOAD_STK();
                    size_t fn_slot = sp_idx;
                    stk[fn_slot] = h;
                    stk[fn_slot + 1] = found;
                    stk[fn_slot + 2] = tkey;
                    stk[fn_slot + 3] = targs;
                    stk[fn_slot + 4] = dw->b;
                    sp_idx = fn_slot + 5;
                    insn = enc_u24(OP_CALL, 4);
                    handled_here = true;
                    break;
                }
                if (dw->kind == DynWindKind::ThrowHandler) {
                    SCM h, fr;
                    {
                        OldAllocScope old_scope(v.heap());
                        HandleScope hs(v.heap());
                        Handle h_found = hs.create(found);
                        Handle h_tk = hs.create(tkey);
                        Handle h_ta = hs.create(targs);
                        SCM stk_obj = build_stack_from_exec_acts(v, v.current_stack_id);
                        v.fluid_set(v.the_last_stack_fluid, stk_obj);
                        h = eng.get_rethrow_after_helper();
                        Handle h_fr = hs.create(v.heap().alloc_scm<DynWindObj>(DynWindKind::FlagReset, h_found.get(), SCM_BOOL_F, SCM_BOOL_F, SCM_BOOL_F, v.current_dynwind, v.next_dw_id++));
                        found = h_found.get();
                        tkey = h_tk.get();
                        targs = h_ta.get();
                        fr = h_fr.get();
                        dw = as_obj<DynWindObj>(found);
                    }
                    eng.ensure_frames(fp_idx + 2);
                    eng.ensure_stack(sp_idx + 8 + cur_max_stk);
                    RELOAD_STK();
                    dw->set_preunwind(true);
                    v.current_dynwind = fr;
                    size_t fn_slot = sp_idx;
                    stk[fn_slot] = h;
                    stk[fn_slot + 1] = tkey;
                    stk[fn_slot + 2] = targs;
                    stk[fn_slot + 3] = dw->b;
                    sp_idx = fn_slot + 4;
                    insn = enc_u24(OP_CALL, 3);
                    handled_here = true;
                    break;
                }
                // Regular Catch
                if (dw->c.is_true() && v.is_procedure(dw->c) && !dw->is_preunwind()) {
                    SCM h, fr;
                    {
                        OldAllocScope old_scope(v.heap());
                        HandleScope hs(v.heap());
                        Handle h_found = hs.create(found);
                        Handle h_tk = hs.create(tkey);
                        Handle h_ta = hs.create(targs);
                        SCM stk_obj = build_stack_from_exec_acts(v, v.current_stack_id);
                        v.fluid_set(v.the_last_stack_fluid, stk_obj);
                        h = eng.get_pre_unwind_after_helper();
                        Handle h_fr = hs.create(v.heap().alloc_scm<DynWindObj>(DynWindKind::FlagReset, h_found.get(), SCM_BOOL_F, SCM_BOOL_F, SCM_BOOL_F, v.current_dynwind, v.next_dw_id++));
                        found = h_found.get();
                        tkey = h_tk.get();
                        targs = h_ta.get();
                        fr = h_fr.get();
                        dw = as_obj<DynWindObj>(found);
                    }
                    eng.ensure_frames(fp_idx + 2);
                    eng.ensure_stack(sp_idx + 8 + cur_max_stk);
                    RELOAD_STK();
                    dw->set_preunwind(true);
                    v.current_dynwind = fr;
                    size_t fn_slot = sp_idx;
                    stk[fn_slot] = h;
                    stk[fn_slot + 1] = tkey;
                    stk[fn_slot + 2] = targs;
                    stk[fn_slot + 3] = dw->c;
                    stk[fn_slot + 4] = found;
                    sp_idx = fn_slot + 5;
                    insn = enc_u24(OP_CALL, 4);
                    handled_here = true;
                    break;
                }
                // Unwind to catch_helper frame (live found_fp or rewound found_rw) and tail-call catch_unwind_helper!
                prepare_catch_unwind_frame(found, found_fp, found_rw, tkey, targs);
                handled_here = true;
                break;
            }
            if (handled_here) {
                ctrl.pending_throw = (dec_op(insn) == OP_TAIL_CALL)
                                   ? PendingThrowAction::TailCallHelper
                                   : PendingThrowAction::CallHelper;
                continue;
            }
            // Preserve live bytecode call frames for outer pre-unwind handlers (stopping at start-stack barrier!)
            if (v.pending_throw_frames.empty()) {
                v.pending_throw_stack_id = v.current_stack_id;
                v.pending_throw_stack_epoch = v.current_stack_epoch;
                v.pending_throw_hit_barrier = false;
            }
            if (!v.pending_throw_hit_barrier) {
                if (bc && bc->is_stack_id_barrier) {
                    v.pending_throw_hit_barrier = true;
                } else {
                    if (cl && (!bc || !bc->is_internal_helper) && v.pending_throw_frames.size() < 200) {
                        v.pending_throw_frames.push_back(SCM::from_obj(cl));
                    }
                    for (size_t i = fp_idx; i > entry_fp && v.pending_throw_frames.size() < 200; --i) {
                        auto* fbc = as_obj<BytecodeObj>(eng.frames[i - 1].bytecode);
                        if (fbc->is_stack_id_barrier) {
                            v.pending_throw_hit_barrier = true;
                            break;
                        }
                        if (!fbc->is_internal_helper) v.pending_throw_frames.push_back(eng.frames[i - 1].closure);
                    }
                }
            }
            throw SchemeThrow(tkey, targs);
        }
    }
    if (has_bottom_ret) {
        eng.active_sp = entry_sp;
        eng.active_fp = entry_fp;
        eng.active_base = entry_base;
        eng.active_cl = SCM_BOOL_F;
        eng.active_bc = SCM_BOOL_F;
        return ctrl.finish_bottom_return(bottom_ret, my_vm_depth);
    }
    return bottom_ret;

    #undef DISPATCH
    #undef RELOAD_STK
}


} // namespace guile::bc_detail
