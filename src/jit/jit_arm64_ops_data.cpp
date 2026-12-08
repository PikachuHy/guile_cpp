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

// ARM64 JIT emitters for the 23 core hot ops + 3 JIT-eligible shadow-proof ops + OP_CHECK_MACRO.
// NOTE: Arith/Core rebound guards in SE mode are emitted uniformly by the single guard prologue in
// jit_arm64_emit.cpp driven directly by bytecode_ops.def (kOpMeta[op].guard) — NEVER duplicate here!

#include "jit_arm64_emitter.hpp"

#if defined(__aarch64__) && defined(__APPLE__)

namespace guile::jit {

Arm64FnEmitter::EmitOpResult Arm64FnEmitter::emit_op_data(
    size_t pc, size_t next_pc, uint32_t insn, int sd,
    const IrInst* cur_ir_inst) {
    (void)next_pc;
    const uint8_t op = dec_op(insn);
    switch (op) {
    case OP_ADD2:
    case OP_SUB2: {
        int avs = stack_slot(sd - 2), bvs = stack_slot(sd - 1);
        bool a_fix = is_known_a_type(avs, SlotType::Fixnum);
        bool b_fix = is_known_b_type(bvs, SlotType::Fixnum);
        int32_t dsi = -1;
        if (info.has_side_effect) {
            (void)add_deopt_stub(pc, sd);
            dsi = static_cast<int32_t>(deopt_stubs.size() - 1);
        }
        int a_al = state.alias_of(avs), b_al = state.alias_of(bvs);
        Reg ra = read_slot(avs, X15);
        Reg rb = read_slot(bvs, X16);
        size_t fpi = fp_binop_stubs.size();
        fp_binop_stubs.push_back({Label{}, Label{}, Label{}, op, avs, bvs, avs, compute_live_mask(sd - 2), a_al, b_al, dsi});
        if (!a_fix || !b_fix) {
            if (!a_fix && !b_fix) {
                a.and_reg(X17, ra, rb);
                a.tbz(X17, 1, fp_binop_stubs[fpi].stub_lbl);
            } else if (!a_fix) {
                a.tbz(ra, 1, fp_binop_stubs[fpi].stub_lbl);
            } else {
                a.tbz(rb, 1, fp_binop_stubs[fpi].stub_lbl);
            }
        }
        a.sub_imm(X17, rb, 2);
        if (op == OP_ADD2) a.adds_reg(X15, ra, X17);
        else a.subs_reg(X15, ra, X17);
        a.b_cond(COND_VS, fp_binop_stubs[fpi].overflow_lbl);
        write_slot(avs, X15);
        a.bind(fp_binop_stubs[fpi].cont_lbl);
        if (info.has_side_effect) state.set_alias(avs, -1);
        break;
    }
    case OP_MUL2: {
        int avs = stack_slot(sd - 2), bvs = stack_slot(sd - 1);
        bool a_fix = is_known_a_type(avs, SlotType::Fixnum);
        bool b_fix = is_known_b_type(bvs, SlotType::Fixnum);
        int32_t dsi = -1;
        if (info.has_side_effect) {
            (void)add_deopt_stub(pc, sd);
            dsi = static_cast<int32_t>(deopt_stubs.size() - 1);
        }
        int a_al = state.alias_of(avs), b_al = state.alias_of(bvs);
        Reg ra = read_slot(avs, X15);
        Reg rb = read_slot(bvs, X16);
        size_t fpi = fp_binop_stubs.size();
        fp_binop_stubs.push_back({Label{}, Label{}, Label{}, OP_MUL2, avs, bvs, avs, compute_live_mask(sd - 2), a_al, b_al, dsi});
        if (!(a_fix && b_fix)) {
            a.and_reg(X17, ra, rb);
            a.tbz(X17, 1, fp_binop_stubs[fpi].stub_lbl);
        }
        a.sub_imm(X17, rb, 2); // read rb BEFORE overwriting X16 (rb may be X16 when spilled!)
        a.asr_imm(X16, ra, 2);
        a.mul_reg(X15, X16, X17);
        a.smulh_reg(X16, X16, X17);
        a.asr_imm(X17, X15, 63);
        a.cmp_reg(X16, X17);
        a.b_cond(COND_NE, fp_binop_stubs[fpi].overflow_lbl);
        if (info.has_side_effect) {
            a.add_imm(X15, X15, 2);
            write_slot(avs, X15);
            a.bind(fp_binop_stubs[fpi].cont_lbl);
            state.set_alias(avs, -1);
        } else {
            Reg d = dst_reg(avs);
            a.add_imm(d, X15, 2);
            finish_write(avs, d);
            a.bind(fp_binop_stubs[fpi].cont_lbl);
        }
        break;
    }
    case OP_DIV2: {
        int avs = stack_slot(sd - 2), bvs = stack_slot(sd - 1);
        Label& fail = info.has_side_effect ? add_deopt_stub(pc, sd) : bail_lbl();
        Reg ra = read_slot(avs, X15);
        Reg rb = read_slot(bvs, X16);
        // Fast FP division: requires at least one RealObj, and b != exact 0!
        a.and_reg(X17, ra, rb);
        a.tbnz(X17, 1, fail); // both fixnums -> exact rational division in bytecode!
        a.cmp_imm(rb, static_cast<uint16_t>(SCM::from_fixnum(0).bits));
        a.b_cond(COND_EQ, fail); // exact 0 divisor -> Numerical overflow in bytecode!
        emit_load_double(ra, D0, fail);
        if (rb == X16) rb = read_slot(bvs, X15); // emit_load_double uses X16 as scratch; reload rb into X15!
        emit_load_double(rb, D16, fail);
        a.fdiv_d(D0, D0, D16);
        emit_alloc_real_d0(avs, compute_live_mask(sd - 2));
        state.set_alias(avs, -1);
        break;
    }
    case OP_CONS:
    case OP_PRIM_CONS: {
        int avs = stack_slot(sd - 2), bvs = stack_slot(sd - 1);
        emit_bump_alloc_reserve(static_cast<uint32_t>(sizeof(PairObj)), compute_live_mask(sd));
        a.movz(X15, 0, 0);
        a.ldr_lit(X17, add_lit64(make_bump_pair_hdr1()));
        a.stp_off(X15, X17, X26, 0);
        Reg ra = read_slot(avs, X15);
        Reg rb = read_slot(bvs, X17);
        a.stp_off(ra, rb, X26, static_cast<int32_t>(pair_car_offset()));
        write_slot(avs, X26);
        a.mov(X26, X16);
        break;
    }
    case OP_VEC_REF: {
        int vvs = stack_slot(sd - 2), ivs = stack_slot(sd - 1);
        Label& fail_lbl = info.has_side_effect ? add_deopt_stub(pc, sd) : bail_lbl();
        Reg rv = read_slot(vvs, X15);
        Reg ri = read_slot(ivs, X16);
        if (!is_known_a_type(vvs, SlotType::Vector)) {
            emit_check_heap_tag(rv, ObjTag::Vector, X17, fail_lbl);
            mark_slot_and_origin(vvs, SlotType::Vector);
        }
        if (!is_known_b_type(ivs, SlotType::Fixnum)) {
            a.tbz(ri, 1, fail_lbl);
            mark_slot_and_origin(ivs, SlotType::Fixnum);
        }
        a.asr_imm(X17, ri, 2); // signed k
        a.ldp_off(X15, X16, rv, static_cast<int32_t>(vector_elts_offset())); // X15=begin, X16=end
        a.subs_reg(X16, X16, X15); // byte_len
        a.cmp_reg_lsr3(X17, X16);  // unsigned k >= len ?
        a.b_cond(COND_CS, fail_lbl);
        if (info.has_side_effect) {
            a.ldr_reg_lsl3(X15, X15, X17);
            write_slot(vvs, X15);
        } else {
            Reg d = dst_reg(vvs);
            a.ldr_reg_lsl3(d, X15, X17);
            finish_write(vvs, d);
        }
        break;
    }
    case OP_VEC_SET: {
        int vvs = stack_slot(sd - 3), ivs = stack_slot(sd - 2), wvs = stack_slot(sd - 1);
        materialize_stack_aliases(sd);
        Label& deopt_lbl = add_deopt_stub(pc, sd);

        Reg rv = read_slot(vvs, X15);
        if (!is_known_a_type(vvs, SlotType::Vector)) {
            emit_check_heap_tag(rv, ObjTag::Vector, X17, deopt_lbl);
            mark_slot_and_origin(vvs, SlotType::Vector);
        }
        Reg ri = read_slot(ivs, X16);
        if (!is_known_b_type(ivs, SlotType::Fixnum)) {
            a.tbz(ri, 1, deopt_lbl);
            mark_slot_and_origin(ivs, SlotType::Fixnum);
        }
        a.asr_imm(X17, ri, 2); // k
        a.ldp_off(X15, X16, rv, static_cast<int32_t>(vector_elts_offset())); // X15=begin, X16=end
        a.subs_reg(X16, X16, X15);
        a.cmp_reg_lsr3(X17, X16);
        a.b_cond(COND_CS, deopt_lbl);

        // Generational write barrier on val: if val is in a GEN_YOUNG BumpBlock -> fast SLOW_VEC_SET stays in JIT!
        int32_t vset_did = add_deopt_point(static_cast<uint32_t>(pc), static_cast<uint16_t>(sd), false);
        size_t si = slow_op_stubs.size();
        slow_op_stubs.push_back({Label{}, Label{}, SLOW_VEC_SET,
                                 SlowArg::slot(vvs), SlowArg::slot(ivs), SlowArg::slot(wvs),
                                 SlowDst::slot(vvs), global_var_at(dec_b(insn)), vset_did});
        emit_young_wb_branch_slot(wvs, X16, slow_op_stubs[si].stub_lbl);
        Reg rw = read_slot(wvs, X16);
        a.str_reg_lsl3(rw, X15, X17);
        a.mov_imm64(X15, SCM_UNSPECIFIED.bits);
        write_slot(vvs, X15);
        a.bind(slow_op_stubs[si].cont_lbl);
        break;
    }
    case OP_ADD1:
    case OP_SUB1: {
        int avs = stack_slot(sd - 1);
        bool a_fix = is_known_a_type(avs, SlotType::Fixnum);
        Label& fail = info.has_side_effect ? add_deopt_stub(pc, sd) : bail_lbl();
        Reg ra = read_slot(avs, X15);
        if (!a_fix) a.tbz(ra, 1, fail);
        if (info.has_side_effect) {
            if (op == OP_ADD1) a.adds_imm(X15, ra, 4);
            else a.subs_imm(X15, ra, 4);
            a.b_cond(COND_VS, fail);
            write_slot(avs, X15);
        } else {
            Reg d = dst_reg(avs);
            if (op == OP_ADD1) a.adds_imm(d, ra, 4);
            else a.subs_imm(d, ra, 4);
            a.b_cond(COND_VS, fail);
            finish_write(avs, d);
        }
        state.set_type(avs, SlotType::Fixnum);
        break;
    }
    case OP_NUMEQ2:
    case OP_LT2:
    case OP_LE2:
    case OP_GT2:
    case OP_GE2: {
        int avs = stack_slot(sd - 2), bvs = stack_slot(sd - 1);
        bool a_fix = is_known_a_type(avs, SlotType::Fixnum);
        bool b_fix = is_known_b_type(bvs, SlotType::Fixnum);
        if (info.has_side_effect && (!a_fix || !b_fix)) {
            materialize_stack_aliases(sd);
        }
        int a_al = state.alias_of(avs), b_al = state.alias_of(bvs);
        Reg ra = read_slot(avs, X15);
        Reg rb = read_slot(bvs, X16);
        size_t slow_si = SIZE_MAX;
        if (!a_fix || !b_fix) {
            if (!info.has_side_effect) used_bailout = true;
            int32_t did = info.has_side_effect ? add_deopt_point(static_cast<uint32_t>(pc), static_cast<uint16_t>(sd), false) : -1;
            slow_si = slow_op_stubs.size();
            slow_op_stubs.push_back({Label{}, Label{}, SLOW_NUM_CMP,
                                     SlowArg::slot(avs, a_al), SlowArg::slot(bvs, b_al),
                                     SlowArg::imm_u64(static_cast<uint64_t>(op)),
                                     SlowDst::slot(avs), nullptr, did});
            if (!a_fix && !b_fix) {
                a.and_reg(X17, ra, rb);
                a.tbz(X17, 1, slow_op_stubs[slow_si].stub_lbl);
            } else if (!a_fix) {
                a.tbz(ra, 1, slow_op_stubs[slow_si].stub_lbl);
            } else {
                a.tbz(rb, 1, slow_op_stubs[slow_si].stub_lbl);
            }
        }
        a.cmp_reg(ra, rb);
        Cond c = (op == OP_LT2) ? COND_LT
               : (op == OP_LE2) ? COND_LE
               : (op == OP_GT2) ? COND_GT
               : (op == OP_GE2) ? COND_GE
               : COND_EQ;
        emit_cmp_bool_result(c, avs);
        if (slow_si != SIZE_MAX) {
            a.bind(slow_op_stubs[slow_si].cont_lbl);
            state.set_alias(avs, -1);
        }
        break;
    }
    case OP_EQ: {
        int avs = stack_slot(sd - 2), bvs = stack_slot(sd - 1);
        Label& fail = info.has_side_effect ? add_deopt_stub(pc, sd) : bail_lbl();
        Reg ra = read_slot(avs, X15);
        Reg rb = read_slot(bvs, X16);
        emit_eq_keyword_guard(ra, rb, fail);
        a.cmp_reg(ra, rb);
        emit_cmp_bool_result(COND_EQ, avs);
        break;
    }
    case OP_PRIM_EQ: {
        if (eqv_has_generic) {
            materialize_stack_aliases(sd);
            a.b(add_deopt_stub(pc, sd));
            break;
        }
        Reg ra = read_slot(stack_slot(sd - 2), X15);
        Reg rb = read_slot(stack_slot(sd - 1), X16);
        a.cmp_reg(ra, rb);
        emit_cmp_bool_result(COND_EQ, stack_slot(sd - 2));
        break;
    }
    case OP_NULLP: {
        int avs = stack_slot(sd - 1);
        Reg ra = read_slot(avs, X15);
        a.cmp_imm(ra, static_cast<uint16_t>(SCM_EOL.bits));
        emit_cmp_bool_result(COND_EQ, avs);
        break;
    }
    case OP_CHECK_MACRO: {
        if (bc_check_macro_is_memoized(bc, dec_const_idx(insn).v)) {
            materialize_stack_aliases(sd);
            a.b(add_deopt_stub(pc, sd));
            break;
        }
        int avs = stack_slot(sd - 1);
        Reg ra = read_slot(avs, X15);
        Label not_mac;
        a.cbz(ra, not_mac);
        a.tst_7(ra);
        a.b_cond(COND_NE, not_mac);
        a.ldrh_off(X16, ra, static_cast<uint32_t>(offsetof(Obj, tag)));
        a.cmp_imm(X16, static_cast<uint16_t>(ObjTag::Macro));
        if (info.has_side_effect) {
            a.b_cond(COND_EQ, add_deopt_stub(pc, sd));
        } else {
            a.b_cond(COND_EQ, bail_lbl());
        }
        a.bind(not_mac);
        break;
    }
    case OP_PAIRP: {
        int avs = stack_slot(sd - 1);
        Reg ra = read_slot(avs, X15);
        Label not_pair, done_p;
        emit_check_heap_tag(ra, ObjTag::Pair, X16, not_pair);
        a.mov_imm64(X15, SCM_BOOL_T.bits);
        a.b(done_p);
        a.bind(not_pair);
        a.mov_imm64(X15, SCM_BOOL_F.bits);
        a.bind(done_p);
        write_slot(avs, X15);
        break;
    }
    case OP_NOT: {
        int avs = stack_slot(sd - 1);
        Reg ra = read_slot(avs, X15);
        a.cmp_imm(ra, static_cast<uint16_t>(SCM_BOOL_F.bits));
        emit_cmp_bool_result(COND_EQ, avs);
        break;
    }
    case OP_CAR:
    case OP_CDR: {
        int avs = stack_slot(sd - 1);
        bool pair_known = is_known_a_type(avs, SlotType::Pair);
        Reg ra = read_slot(avs, X15);
        if (!pair_known) {
            Label& fail = info.has_side_effect ? add_deopt_stub(pc, sd) : bail_lbl();
            emit_check_heap_tag(ra, ObjTag::Pair, X16, fail);
            mark_slot_and_origin(avs, SlotType::Pair);
        }
        a.ldr_off(X15, ra, (op == OP_CAR) ? pair_car_offset() : pair_cdr_offset());
        write_slot(avs, X15);
        break;
    }
    case OP_SET_CAR:
    case OP_SET_CDR: {
        int pvs = stack_slot(sd - 2), wvs = stack_slot(sd - 1);
        materialize_stack_aliases(sd);
        bool p_pair = is_known_a_type(pvs, SlotType::Pair);
        Reg rp = read_slot(pvs, X15);
        if (!p_pair) {
            emit_check_heap_tag(rp, ObjTag::Pair, X17, add_deopt_stub(pc, sd));
        }
        int32_t pset_did = add_deopt_point(static_cast<uint32_t>(pc), static_cast<uint16_t>(sd), false);
        size_t si = slow_op_stubs.size();
        slow_op_stubs.push_back({Label{}, Label{}, op == OP_SET_CAR ? SLOW_SET_CAR : SLOW_SET_CDR,
                                 SlowArg::slot(pvs), SlowArg::slot(wvs), SlowArg::unused(),
                                 SlowDst::slot(pvs), global_var_at(dec_b(insn)), pset_did});
        emit_young_wb_branch_slot(wvs, X16, slow_op_stubs[si].stub_lbl);
        rp = read_slot(pvs, X15);
        a.ldr_w_off(X17, rp, obj_extra_offset());
        a.cbnz(X17, slow_op_stubs[si].stub_lbl);
        Reg rw = read_slot(wvs, X16);
        a.str_off(rw, rp, op == OP_SET_CAR ? pair_car_offset() : pair_cdr_offset());
        a.mov_imm64(X15, SCM_UNSPECIFIED.bits);
        write_slot(pvs, X15);
        a.bind(slow_op_stubs[si].cont_lbl);
        clear_bb_guards();
        break;
    }
    case OP_VEC_LEN: {
        int avs = stack_slot(sd - 1);
        Reg ra = read_slot(avs, X15);
        if (!is_known_a_type(avs, SlotType::Vector)) {
            Label& fail = info.has_side_effect ? add_deopt_stub(pc, sd) : bail_lbl();
            emit_check_heap_tag(ra, ObjTag::Vector, X16, fail);
            mark_slot_and_origin(avs, SlotType::Vector);
        }
        a.ldp_off(X15, X16, ra, static_cast<int32_t>(vector_elts_offset()));
        a.sub_reg(X15, X16, X15); // byte_len = len * 8
        a.lsr_imm(X15, X15, 1);   // len * 4
        a.orr_imm_2(X15, X15);    // tagged fixnum
        write_slot(avs, X15);
        break;
    }
    case OP_PRIM_MEMV: {
        if (eqv_has_generic) {
            materialize_stack_aliases(sd);
            a.b(add_deopt_stub(pc, sd));
            break;
        }
        int kvs = stack_slot(sd - 2), dvs = stack_slot(sd - 1);
        Label& fail = info.has_side_effect ? add_deopt_stub(pc, sd) : bail_lbl();
        Reg rk = read_slot(kvs, X15);
        Reg rd = read_slot(dvs, X16);
        // If key is heap numeric (Real/Bignum/Fraction/Complex) or Keyword, use VM memv
        Label key_simple;
        a.cbz(rk, key_simple);
        a.tst_7(rk);
        a.b_cond(COND_NE, key_simple);
        a.ldrh_off(X17, rk, static_cast<uint32_t>(offsetof(Obj, tag)));
        a.cmp_imm(X17, static_cast<uint16_t>(ObjTag::Symbol));
        a.b_cond(COND_EQ, key_simple);
        a.cmp_imm(X17, static_cast<uint16_t>(ObjTag::Pair));
        a.b_cond(COND_EQ, key_simple);
        a.cmp_imm(X17, static_cast<uint16_t>(ObjTag::String));
        a.b_cond(COND_EQ, key_simple);
        a.b(fail);
        a.bind(key_simple);
        a.mov(X15, rk);
        a.mov(X16, rd);
        Label lp, hit, miss, done_mv;
        a.bind(lp);
        a.cmp_imm(X16, static_cast<uint16_t>(SCM_EOL.bits));
        a.b_cond(COND_EQ, miss);
        a.ldr_off(X17, X16, pair_car_offset());
        a.cmp_reg(X17, X15);
        a.b_cond(COND_EQ, hit);
        a.ldr_off(X16, X16, pair_cdr_offset());
        a.b(lp);
        a.bind(hit);
        a.mov_imm64(X15, SCM_BOOL_T.bits);
        a.b(done_mv);
        a.bind(miss);
        a.mov_imm64(X15, SCM_BOOL_F.bits);
        a.bind(done_mv);
        write_slot(kvs, X15);
        break;
    }
    default:
        return EmitOpResult::Unhandled;
    }
    return EmitOpResult::Handled;
}

} // namespace guile::jit

#endif // defined(__aarch64__) && defined(__APPLE__)
