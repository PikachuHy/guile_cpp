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


#include "jit_arm64_emitter.hpp"

#if defined(__aarch64__) && defined(__APPLE__)

namespace guile::jit {

// Parallel move: srcs[0..na-1] -> ARG_REGS[0..na-1], breaking cycles via X15!
void Arm64FnEmitter::emit_parallel_arg_moves(Reg* srcs, size_t na) {
    bool done[6] = {false, false, false, false, false, false};
    size_t rem = 0;
    for (size_t i = 0; i < na; ++i) {
        if (srcs[i] == ARG_REGS[i]) done[i] = true;
        else ++rem;
    }
    while (rem > 0) {
        bool progress = false;
        for (size_t i = 0; i < na; ++i) {
            if (done[i]) continue;
            Reg dst = ARG_REGS[i];
            bool conflict = false;
            for (size_t j = 0; j < na; ++j) {
                if (!done[j] && j != i && srcs[j] == dst) { conflict = true; break; }
            }
            if (!conflict) {
                a.mov(dst, srcs[i]);
                done[i] = true;
                --rem;
                progress = true;
            }
        }
        if (!progress) {
            // Break cycle using X15
            for (size_t i = 0; i < na; ++i) {
                if (!done[i]) {
                    Reg dst = ARG_REGS[i];
                    a.mov(X15, dst);
                    for (size_t j = 0; j < na; ++j) {
                        if (!done[j] && srcs[j] == dst) srcs[j] = X15;
                    }
                    break;
                }
            }
        }
    }
}

// Load upvalue `ui` from closure `scl` into `dst` (supports inline CompactClosure up to 128 upvals & full vector upvals; clobbers X16 only when num_upvals > INLINE_UPVAL_CAP)
void Arm64FnEmitter::emit_load_upval(Reg dst, Reg scl, uint32_t ui) {
    if (bc->num_upvals <= ClosureObj::INLINE_UPVAL_CAP) {
        a.ldr_off(dst, scl, 24u + 8u * ui);
    } else {
        Label full_cl, uv_done;
        a.ldrb_off(X16, scl, static_cast<uint32_t>(offsetof(Obj, flags)));
        a.tbz(X16, 1, full_cl); // OBJ_FLAG_COMPACT_CLOSURE == 0x02
        a.ldr_off(dst, scl, 24u + 8u * ui);
        a.b(uv_done);
        a.bind(full_cl);
        a.ldr_off(dst, scl, closure_upvals_vec_offset());
        a.ldr_off(dst, dst, vector_elts_offset());
        a.ldr_off(dst, dst, 8u * ui);
        a.bind(uv_done);
    }
}

void Arm64FnEmitter::emit_ext_entry() {
    auto& m = members[static_cast<size_t>(my_idx)];
    m.ext_word_off = a.cur_pos();
    a.bind(m.ext_entry_lbl);
    // Save C++ callee-saved x29, x30, x19..x28 (12 regs = EXT_ENTRY_FRAME_BYTES)
    a.stp_pre(X29, X30, SP, -EXT_ENTRY_FRAME_BYTES);
    a.mov_fp_sp();
    a.stp_off(X19, X20, SP, 16);
    a.stp_off(X21, X22, SP, 32);
    a.stp_off(X23, X24, SP, 48);
    a.stp_off(X25, X26, SP, 64);
    a.stp_off(X27, X28, SP, 80);

    // Setup JIT context registers: x28 = ctx, ctx->ext_fp = x29, x26/x27 = Heap::bump_.ptr/end
    a.mov(X28, X7);
    a.str_off(X29, X28, static_cast<uint32_t>(offsetof(JitCtx, ext_fp)));
    a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, bump_cursor)));
    a.ldp_off(X26, X27, X16, 0);

    // Initialize x19..x25 to SCM_BOOL_F (0x04) so every saved reg in JIT frames is exact SCM!
    a.movz(X19, static_cast<uint16_t>(SCM_BOOL_F.bits), 0);
    a.mov(X20, X19); a.mov(X21, X19); a.mov(X22, X19);
    a.mov(X23, X19); a.mov(X24, X19); a.mov(X25, X19);

    a.bl(m.int_entry_lbl);

    // Persist updated Heap::bump_.ptr back directly into Heap!
    a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, bump_cursor)));
    a.str_off(X26, X16, 0);

    emit_ext_entry_restore(a);
}

void Arm64FnEmitter::emit_leaf_check(Label& on_recurse, Label* on_ret, Label& on_bail) {
    if (leaf.cmp_kind == LeafCmpKind::RegReg) {
        Reg ra = ARG_REGS[leaf.a_slot];
        Reg rb = ARG_REGS[leaf.b_slot];
        a.and_reg(X16, ra, rb);
        a.tbz(X16, 1, on_bail);
        a.cmp_reg(ra, rb);
        a.b_cond(leaf.recurse_cond, on_recurse);
    } else {
        Reg ra = ARG_REGS[leaf.a_slot];
        a.tbz(ra, 1, on_bail);
        uint64_t imm_tag = SCM::from_fixnum(leaf.imm).bits;
        if (imm_tag < 4096ULL) {
            a.cmp_imm(ra, static_cast<uint16_t>(imm_tag));
        } else {
            a.mov_imm64(X16, imm_tag);
            a.cmp_reg(ra, X16);
        }
        a.b_cond(leaf.recurse_cond, on_recurse);
    }
    if (leaf.ret_is_local) a.mov(X0, ARG_REGS[leaf.ret_slot]);
    else a.mov_imm64(X0, leaf.ret_imm_bits);
    if (on_ret) a.b(*on_ret);
    else a.ret();
}

void Arm64FnEmitter::emit_prologue() {
    // Check C stack limit from ctx->stack_limit ([x28, #0])
    a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, stack_limit)));
    a.cmp_sp_reg(X16);
    if (info.has_side_effect) {
        size_t si = slow_op_stubs.size();
        slow_op_stubs.push_back({Label{}, Label{}, SLOW_STACK_OVERFLOW,
                                 SlowArg::unused(), SlowArg::unused(), SlowArg::unused(),
                                 SlowDst::discard()});
        a.b_cond(COND_CC, slow_op_stubs[si].stub_lbl);
        a.bind(slow_op_stubs[si].cont_lbl);
    } else {
        used_bailout = true;
        a.b_cond(COND_CC, bailout_leaf_lbl);
    }

    if (frame_bytes <= 504) {
        a.stp_pre(X29, X30, SP, -frame_bytes);
    } else {
        a.sub_imm(SP, SP, static_cast<uint32_t>(frame_bytes));
        a.stp_off(X29, X30, SP, 0);
    }
    a.mov_fp_sp(); // Exact ARM64 FP chain for nursery GC!
    int off = 16;
    for (int i = 0; i < num_reg_slots; i += 2) {
        if (i + 1 < num_reg_slots) {
            a.stp_off(FRAME_REGS[i], FRAME_REGS[i + 1], SP, off);
            off += 16;
        } else {
            a.str_off(FRAME_REGS[i], SP, static_cast<uint32_t>(off));
            off += 8;
        }
    }
    // Initialize any uninitialized spill/padding slots to SCM_BOOL_F for exact GC!
    if ((info.has_nursery_alloc || info.has_side_effect) && frame_bytes > off) {
        a.movz(X16, static_cast<uint16_t>(SCM_BOOL_F.bits), 0);
        for (int p = off; p < frame_bytes; p += 8) {
            a.str_off(X16, SP, static_cast<uint32_t>(p));
        }
    }
}

void Arm64FnEmitter::emit_restore_frame_only() {
    int off = 16;
    for (int i = 0; i < num_reg_slots; i += 2) {
        if (i + 1 < num_reg_slots) {
            a.ldp_off(FRAME_REGS[i], FRAME_REGS[i + 1], SP, off);
            off += 16;
        } else {
            a.ldr_off(FRAME_REGS[i], SP, static_cast<uint32_t>(off));
            off += 8;
        }
    }
    if (frame_bytes <= 504) {
        a.ldp_post(X29, X30, SP, frame_bytes);
    } else {
        a.ldp_off(X29, X30, SP, 0);
        a.add_imm(SP, SP, static_cast<uint32_t>(frame_bytes));
    }
}

void Arm64FnEmitter::emit_epilogue() {
    emit_restore_frame_only();
    a.ret();
}

void Arm64FnEmitter::emit_load_args_to_locals() {
    uint16_t num_params = static_cast<uint16_t>(bc->arity_req + (bc->has_rest ? 1u : 0u));
    if (zero_frame) {
        // Args 0..num_params-1 are ALREADY in X0..X{num_params-1}!
        if (num_locals > static_cast<int>(num_params)) {
            a.mov_imm64(X16, SCM_UNSPECIFIED.bits);
            for (int i = num_params; i < num_locals; ++i) {
                write_slot(local_slot(i), X16);
            }
        }
        if (num_licm_slots > 0 && (info.has_nursery_alloc || info.has_side_effect)) {
            a.movz(X16, static_cast<uint16_t>(SCM_BOOL_F.bits), 0);
            for (int k = 0; k < num_licm_slots; ++k) {
                a.mov(slot_reg(base_total_slots + k), X16);
            }
        }
        return;
    }
    for (uint16_t i = 0; i < num_params; ++i) {
        if (i < 6) {
            write_slot(local_slot(i), ARG_REGS[i]);
        } else {
            a.ldr_off(X15, X28, static_cast<uint32_t>(offsetof(JitCtx, call_args) + 8u * i));
            write_slot(local_slot(i), X15);
        }
    }
    if (num_locals > static_cast<int>(num_params)) {
        a.mov_imm64(X16, SCM_UNSPECIFIED.bits);
        for (int i = num_params; i < num_locals; ++i) {
            write_slot(local_slot(i), X16);
        }
    }
    if (self_slot >= 0) {
        write_slot(self_slot, X6);
    }
}

// Pack args[req..na-1] into a nursery PairObj list (or SCM_EOL) stored at ctx->call_args[req].
// Must be called BEFORE moving args into X0..X5 / X6 so all virtual slots stay intact for GC!
void Arm64FnEmitter::emit_pack_rest_to_ctx(size_t req, size_t na, int base_arg, int sd) {
    if (na <= req) {
        a.mov_imm64(X15, SCM_EOL.bits);
        a.str_off(X15, X28, static_cast<uint32_t>(offsetof(JitCtx, call_args) + 8u * req));
        return;
    }
    size_t n_rest = na - req;
    materialize_stack_aliases(sd);
    emit_bump_alloc_reserve(static_cast<uint32_t>(n_rest * sizeof(PairObj)), compute_live_mask(sd));
    a.ldr_lit(X17, add_lit64(make_bump_pair_hdr1()));
    for (size_t i = 0; i < n_rest; ++i) {
        uint32_t off = static_cast<uint32_t>(i * sizeof(PairObj));
        a.stp_off(XZR, X17, X26, static_cast<int32_t>(off));
        Reg ra = read_slot(stack_slot(base_arg + static_cast<int>(req + i)), X15);
        a.str_off(ra, X26, off + pair_car_offset());
        if (i + 1 < n_rest) {
            a.add_imm(X15, X26, static_cast<uint32_t>((i + 1) * sizeof(PairObj)));
        } else {
            a.mov_imm64(X15, SCM_EOL.bits);
        }
        a.str_off(X15, X26, off + pair_cdr_offset());
    }
    a.str_off(X26, X28, static_cast<uint32_t>(offsetof(JitCtx, call_args) + 8u * req));
    a.mov(X26, X16);
}

// Helper: load a fixnum or RealObj SCM from `src` into FP register `dreg` (clobbers X16), else branch to `on_fail`!
void Arm64FnEmitter::emit_load_double(Reg src, DReg dreg, Label& on_fail) {
    Label not_fix, loaded;
    a.tbz(src, 1, not_fix);
    a.asr_imm(X16, src, 2);
    a.scvtf_d_x(dreg, X16);
    a.b(loaded);
    a.bind(not_fix);
    emit_check_heap_tag(src, ObjTag::Real, X16, on_fail);
    a.ldr_d_off(dreg, src, real_val_offset());
    a.bind(loaded);
}

// Helper: bump-allocate a 24-byte unified BumpArena RealObj holding D0, write into `dst_vslot`!
void Arm64FnEmitter::emit_alloc_real_d0(int dst_vslot, uint32_t live_mask) {
    emit_bump_alloc_reserve(static_cast<uint32_t>(sizeof(RealObj)), live_mask);
    a.ldr_lit(X17, add_lit64(make_bump_real_hdr1()));
    a.stp_off(XZR, X17, X26, 0);
    a.str_d_off(D0, X26, real_val_offset());
    write_slot(dst_vslot, X26);
    a.mov(X26, X16);
}


void Arm64FnEmitter::emit_cmp_bool_result(Cond c, int dst_slot) {
    a.mov_imm64(X16, SCM_BOOL_T.bits);
    a.mov_imm64(X17, SCM_BOOL_F.bits);
    a.csel(X15, X16, X17, c);
    write_slot(dst_slot, X15);
}

void Arm64FnEmitter::emit_eq_keyword_guard(Reg ra, Reg rb, Label& on_kw) {
    Label eq_ok;
    a.cmp_reg(ra, rb);
    a.b_cond(COND_EQ, eq_ok);
    a.cbz(ra, eq_ok);
    a.cbz(rb, eq_ok);
    a.orr_reg(X17, ra, rb);
    a.tst_7(X17);
    a.b_cond(COND_NE, eq_ok);
    a.ldrh_off(X17, ra, static_cast<uint32_t>(offsetof(Obj, tag)));
    a.cmp_imm(X17, static_cast<uint16_t>(ObjTag::Keyword));
    a.b_cond(COND_EQ, on_kw);
    a.bind(eq_ok);
}

// Unified inline slow_op_tramp caller (single source of truth for SLOW_OP_CALLER_FRAME_BYTES stack ABI + X15 sentinel checks)
void Arm64FnEmitter::emit_inline_slow_op_call(SlowOpKind kind, Reg ra, Reg rb, size_t pc, int sd) {
    if (zero_frame) {
        emit_tramp_prologue(a, SLOW_OP_CALLER_FRAME_BYTES);
    } else {
        a.stp_pre(X29, X30, SP, -SLOW_OP_CALLER_FRAME_BYTES);
    }
    a.stp_off(ra, rb, SP, 16);
    a.movz(X16, 0, 0);
    a.movz_w(X17, static_cast<uint16_t>(kind), 0);
    a.stp_off(X16, X17, SP, 32);
    a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, slow_op_tramp)));
    a.blr(X16);
    a.ldp_post(X29, X30, SP, SLOW_OP_CALLER_FRAME_BYTES);
    if (info.has_side_effect) {
        a.cmp_imm(X15, static_cast<uint16_t>(JIT_DEOPT));
        a.b_cond(COND_EQ, add_deopt_stub(pc, sd));
    } else {
        used_bailout = true;
    }
    a.tbnz(X15, 0, exc_unwind_lbl());
}

// Unified OSR deopt_tramp caller (links X29 in zero_frame mode so throw backtraces preserve caller frame)
void Arm64FnEmitter::emit_call_deopt_tramp(int32_t deopt_id) {
    a.ldr_lit(X15, add_lit64(reinterpret_cast<uint64_t>(cluster)));
    a.str_off(X15, X28, static_cast<uint32_t>(offsetof(JitCtx, call_args)));
    a.add_imm(X16, SP, 0); // caller_sp before trampoline frame
    a.mov_imm32(X17, static_cast<uint32_t>(deopt_id));
    a.ldr_off(X15, X28, static_cast<uint32_t>(offsetof(JitCtx, deopt_tramp)));
    if (zero_frame) {
        emit_tramp_prologue(a, 16);
        a.blr(X15);
        a.ldp_post(X29, X30, SP, 16);
    } else {
        a.blr(X15);
    }
    a.tbnz(X15, 0, exc_unwind_lbl());
    a.mov(X0, X15);
    if (zero_frame) a.ret();
    else a.b(epilogue_ret_lbl);
}

// Pass 2 LICM: emit hoisted loop-invariant guards & global/upval loads at the end of a loop preheader block
void Arm64FnEmitter::emit_preheader_hoists(const IrBlock& blk) {
    if (blk.preheader_hoists.empty()) return;
    const IrInst* saved_ir = active_ir_inst;
    active_ir_inst = nullptr;
    for (const IrHoistItem& h : blk.preheader_hoists) {
        auto get_fail = [&]() -> Label& {
            return info.has_side_effect ? add_deopt_stub(h.deopt_pc, h.deopt_sd) : bail_lbl();
        };
        switch (h.kind) {
        case IrHoistKind::GuardClusterValid:
            // Unconditionally honor LICM's GuardClusterValid whenever not already proven in this BB
            // (matches Pass 1 dataflow assumption that hoisted guards dominate the loop body).
            if (!state.cluster_checked()) emit_cluster_valid_guard(get_fail());
            break;
        case IrHoistKind::GuardSlotType: {
            if (h.vslot < 0 || h.vslot >= num_locals) break;
            if (state.is_known_type(h.vslot, h.req_type)) break;
            Reg rv = read_slot(h.vslot, X15);
            Label& fail = get_fail();
            switch (h.req_type) {
            case IrType::Fixnum:
                a.tbz(rv, 1, fail);
                state.set_type(h.vslot, IrType::Fixnum);
                break;
            case IrType::Pair:
                emit_check_heap_tag(rv, ObjTag::Pair, X16, fail);
                state.set_type(h.vslot, IrType::Pair);
                break;
            case IrType::Vector:
                emit_check_heap_tag(rv, ObjTag::Vector, X16, fail);
                state.set_type(h.vslot, IrType::Vector);
                break;
            case IrType::String:
                emit_check_heap_tag(rv, ObjTag::String, X16, fail);
                state.set_type(h.vslot, IrType::String);
                break;
            default:
                // Fail closed if an unsupported IrType ever reaches GuardSlotType emission!
                a.overflow = true;
                break;
            }
            break;
        }
        case IrHoistKind::InvariantGlobalLoad: {
            if (h.hoist_slot >= 0 && h.hoist_slot < num_licm_slots && h.var_ptr) {
                Label& fail = get_fail();
                emit_cluster_valid_guard(fail);
                a.ldr_lit(X16, add_lit64(reinterpret_cast<uint64_t>(h.var_ptr)));
                a.ldr_off(X15, X16, variable_value_offset());
                a.cmp_imm(X15, static_cast<uint16_t>(SCM_UNDEFINED.bits));
                a.b_cond(COND_EQ, fail);
                write_slot(base_total_slots + h.hoist_slot, X15);
            }
            break;
        }
        case IrHoistKind::InvariantUpvalLoad: {
            if (h.hoist_slot >= 0 && h.hoist_slot < num_licm_slots) {
                Reg scl = read_self_cl(X15);
                if (h.is_box) {
                    emit_load_upval(X15, scl, h.index);
                    a.ldr_off(X15, X15, box_val_offset());
                } else {
                    emit_load_upval(X15, scl, h.index);
                }
                write_slot(base_total_slots + h.hoist_slot, X15);
            }
            break;
        }
        default:
            break;
        }
    }
    active_ir_inst = saved_ir;
}

} // namespace guile::jit

#endif // defined(__aarch64__) && defined(__APPLE__)
