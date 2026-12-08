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

Arm64FnEmitter::EmitOpResult Arm64FnEmitter::emit_op_core(
    size_t pc, size_t next_pc, uint32_t insn, int sd,
    const IrInst* cur_ir_inst, const IrBlock* cur_ir_blk) {
    (void)cur_ir_inst;
    auto& me = members[static_cast<size_t>(my_idx)];
    (void)me;
    const uint8_t op = dec_op(insn);
    switch (op) {
    case OP_CONST: {
        SCM c = bc->consts[dec_const_idx(insn).v];
        a.mov_imm64(X15, c.bits);
        int dvs = stack_slot(sd);
        write_slot(dvs, X15);
        if (c.is_fixnum()) state.set_type(dvs, SlotType::Fixnum);
        else if (c.is_heap() && c.to_obj()->tag == ObjTag::Real) state.set_type(dvs, SlotType::Real);
        else if (is_pair(c)) state.set_type(dvs, SlotType::Pair);
        else if (is_string(c)) state.set_type(dvs, SlotType::String);
        else if (is_vector(c)) state.set_type(dvs, SlotType::Vector);
        break;
    }
    case OP_FIXNUM:
        a.mov_imm64(X15, SCM::from_fixnum(dec_s16(insn)).bits);
        write_slot(stack_slot(sd), X15);
        state.set_type(stack_slot(sd), SlotType::Fixnum);
        break;
    case OP_TRUE:
        a.mov_imm64(X15, SCM_BOOL_T.bits);
        write_slot(stack_slot(sd), X15);
        state.set_type(stack_slot(sd), SlotType::Bool);
        break;
    case OP_FALSE:
        a.mov_imm64(X15, SCM_BOOL_F.bits);
        write_slot(stack_slot(sd), X15);
        state.set_type(stack_slot(sd), SlotType::Bool);
        break;
    case OP_NIL:
        a.mov_imm64(X15, SCM_EOL.bits);
        write_slot(stack_slot(sd), X15);
        state.set_type(stack_slot(sd), SlotType::Null);
        break;
    case OP_UNSPEC:
        a.mov_imm64(X15, SCM_UNSPECIFIED.bits);
        write_slot(stack_slot(sd), X15);
        break;
    case OP_POP:
        invalidate_slot_type(stack_slot(sd - 1));
        break;
    case OP_CLEAR_LOCALS: {
        uint8_t cnt = dec_a(insn);
        uint16_t start = dec_b(insn);
        if (cnt > 0) {
            a.mov_imm64(X15, SCM_UNSPECIFIED.bits);
            for (uint16_t i = 0; i < cnt; ++i) {
                int lslot = static_cast<int>(start + i);
                if (lslot < static_cast<int>(bc->max_locals)) {
                    write_slot(local_slot(lslot), X15);
                }
            }
        }
        break;
    }
    case OP_DUP: {
        int src_vs = stack_slot(sd - 1);
        int dst_vs = stack_slot(sd);
        SlotType sty = state.type_of(src_vs);
        int16_t sorig = state.origin_of(src_vs);
        if (state.alias_of(src_vs) >= 0) {
            state.set_alias(dst_vs, state.alias_of(src_vs));
        } else if (slot_in_reg(src_vs)) {
            state.set_alias(dst_vs, static_cast<int>(slot_reg(src_vs)));
        } else {
            Reg r = read_slot(src_vs, X15);
            write_slot(dst_vs, r);
        }
        state.set_type(dst_vs, sty);
        state.set_origin(dst_vs, sorig);
        break;
    }
    case OP_LOCAL_REF: {
        int lvs = local_slot(static_cast<int>(dec_local_slot(insn).v));
        int dvs = stack_slot(sd);
        if (slot_in_reg(lvs)) {
            // Zero-cost basic-block copy propagation!
            state.set_alias(dvs, static_cast<int>(slot_reg(lvs)));
        } else if (cur_ir_inst && cur_ir_inst->const_fold_valid) {
            // Pass 3 constant propagation: avoid spilled local memory load!
            a.mov_imm64(X15, cur_ir_inst->const_fold_bits);
            write_slot(dvs, X15);
        } else {
            Reg d = dst_reg(dvs);
            a.ldr_off(d, SP, slot_off(lvs));
            finish_write(dvs, d);
        }
        state.set_type(dvs, state.type_of(lvs));
        state.set_origin(dvs, static_cast<int16_t>(lvs));
        break;
    }
    case OP_LOCAL_SET: {
        int svs = stack_slot(sd - 1);
        int lvs = local_slot(static_cast<int>(dec_local_slot(insn).v));
        SlotType sty = state.type_of(svs);
        Reg r = read_slot(svs, X15);
        write_slot(lvs, r);
        state.set_type(lvs, sty);
        invalidate_slot_type(svs);
        break;
    }
    case OP_BOX_INIT:
    case OP_BOX_NEW_UNDEF: {
        int lvs = local_slot(static_cast<int>(dec_local_slot(insn).v));
        emit_bump_alloc_reserve(static_cast<uint32_t>(sizeof(BoxObj)), compute_live_mask(sd));
        a.movz(X15, 0, 0);
        a.ldr_lit(X17, add_lit64(make_bump_box_hdr1()));
        a.stp_off(X15, X17, X26, 0);
        if (op == OP_BOX_INIT) {
            Reg rv = read_slot(lvs, X15);
            a.str_off(rv, X26, box_val_offset());
        } else {
            a.mov_imm64(X15, SCM_UNDEFINED.bits);
            a.str_off(X15, X26, box_val_offset());
        }
        write_slot(lvs, X26);
        a.mov(X26, X16);
        break;
    }
    case OP_BOX_SET: {
        int lvs = local_slot(static_cast<int>(dec_local_slot(insn).v));
        int wvs = stack_slot(sd - 1);
        materialize_stack_aliases(sd);
        int32_t did = info.has_side_effect ? add_deopt_point(static_cast<uint32_t>(pc), static_cast<uint16_t>(sd), false) : -1;
        size_t si = slow_op_stubs.size();
        slow_op_stubs.push_back({Label{}, Label{}, SLOW_BOX_SET,
                                 SlowArg::slot(lvs), SlowArg::slot(wvs), SlowArg::unused(),
                                 SlowDst::discard(), nullptr, did});
        emit_young_wb_branch_slot(wvs, X16, slow_op_stubs[si].stub_lbl);
        Reg rb = read_slot(lvs, X15);
        Reg rw = read_slot(wvs, X16);
        a.str_off(rw, rb, box_val_offset());
        a.bind(slow_op_stubs[si].cont_lbl);
        break;
    }
    case OP_UPVAL_BOX_SET: {
        uint32_t ui = dec_upval_idx(insn).v;
        int wvs = stack_slot(sd - 1);
        Reg scl = read_self_cl(X15);
        emit_load_upval(X15, scl, ui); // BoxObj*
        Reg rw = read_slot(wvs, X16);
        Label young_wb, done_ubs;
        emit_young_wb_branch(rw, X17, young_wb);
        a.str_off(rw, X15, box_val_offset());
        a.b(done_ubs);
        a.bind(young_wb);
        // Inline slow_op call for young write barrier via unified helper
        emit_inline_slow_op_call(SLOW_BOX_SET, X15, rw, pc, sd);
        a.bind(done_ubs);
        break;
    }
    case OP_CELL_CAR_SET:
    case OP_CELL_CDR_SET: {
        uint32_t ui = dec_upval_idx(insn).v;
        int wvs = stack_slot(sd - 1);
        Reg scl = read_self_cl(X15);
        emit_load_upval(X15, scl, ui);
        Reg rw = read_slot(wvs, X16);
        emit_inline_slow_op_call(op == OP_CELL_CAR_SET ? SLOW_CELL_CAR_SET : SLOW_CELL_CDR_SET, X15, rw, pc, sd);
        break;
    }
    case OP_UPVAL_REF: {
        uint32_t ui = dec_upval_idx(insn).v;
        int dvs = stack_slot(sd);
        if (cur_ir_inst && cur_ir_inst->licm_hoist_slot >= 0 && cur_ir_inst->licm_hoist_slot < num_licm_slots) {
            int hvs = base_total_slots + cur_ir_inst->licm_hoist_slot;
            if (slot_in_reg(hvs)) {
                invalidate_slot_type(dvs);
                state.set_alias(dvs, static_cast<int>(slot_reg(hvs)));
            } else {
                Reg d = dst_reg(dvs);
                a.ldr_off(d, SP, slot_off(hvs));
                finish_write(dvs, d);
            }
            break;
        }
        Reg scl = read_self_cl(X15);
        Reg d = dst_reg(dvs);
        emit_load_upval(d, scl, ui);
        finish_write(dvs, d);
        break;
    }
    case OP_UPVAL_BOX_REF:
    case OP_UPVAL_BOX_REF_CHK: {
        uint32_t ui = dec_upval_idx(insn).v;
        int dvs = stack_slot(sd);
        // Only alias to self_cl for compile-time immutable self-letrec bindings (never runtime hints,
        // which can point to a different ClosureObj instance sharing the same BytecodeObj!).
        bool is_self_hint = (ui < bc->upval_known_bc.size() && bc->upval_known_bc[ui] == SCM::from_obj(bc));
        if (is_self_hint) {
            if (zero_frame) {
                invalidate_slot_type(dvs);
                state.set_alias(dvs, static_cast<int>(X6));
            } else {
                Reg scl = read_self_cl(X15);
                write_slot(dvs, scl);
            }
            break;
        }
        if (op == OP_UPVAL_BOX_REF && cur_ir_inst &&
            cur_ir_inst->licm_hoist_slot >= 0 && cur_ir_inst->licm_hoist_slot < num_licm_slots) {
            int hvs = base_total_slots + cur_ir_inst->licm_hoist_slot;
            if (slot_in_reg(hvs)) {
                invalidate_slot_type(dvs);
                state.set_alias(dvs, static_cast<int>(slot_reg(hvs)));
            } else {
                Reg d = dst_reg(dvs);
                a.ldr_off(d, SP, slot_off(hvs));
                finish_write(dvs, d);
            }
            break;
        }
        Reg scl = read_self_cl(X15);
        Reg d = dst_reg(dvs);
        emit_load_upval(X15, scl, ui);           // BoxObj*
        a.ldr_off(d, X15, box_val_offset());     // box->val
        if (op == OP_UPVAL_BOX_REF_CHK) {
            Label& fail = info.has_side_effect ? add_deopt_stub(pc, sd) : bail_lbl();
            a.cmp_imm(d, static_cast<uint16_t>(SCM_UNDEFINED.bits));
            a.b_cond(COND_EQ, fail);
        }
        finish_write(dvs, d);
        break;
    }
    case OP_CELL_CAR_REF:
    case OP_CELL_CDR_REF: {
        uint32_t ui = dec_upval_idx(insn).v;
        int dvs = stack_slot(sd);
        Reg scl = read_self_cl(X15);
        Reg d = dst_reg(dvs);
        emit_load_upval(X15, scl, ui);           // PairObj*
        a.ldr_off(d, X15, op == OP_CELL_CAR_REF ? pair_car_offset() : pair_cdr_offset());
        finish_write(dvs, d);
        break;
    }
    case OP_BOX_REF:
    case OP_BOX_REF_CHK: {
        Reg b = read_slot(local_slot(static_cast<int>(dec_local_slot(insn).v)), X15);
        int dvs = stack_slot(sd);
        Reg d = dst_reg(dvs);
        a.ldr_off(d, b, box_val_offset());
        if (op == OP_BOX_REF_CHK) {
            Label& fail = info.has_side_effect ? add_deopt_stub(pc, sd) : bail_lbl();
            a.cmp_imm(d, static_cast<uint16_t>(SCM_UNDEFINED.bits));
            a.b_cond(COND_EQ, fail);
        }
        finish_write(dvs, d);
        break;
    }
    case OP_MAKE_CLOSURE: {
        uint32_t ci = dec_const_idx(insn).v;
        auto* child_bc = as_obj<BytecodeObj>(bc->consts[ci]);
        uint16_t nuv = child_bc->num_upvals;

        auto load_upval_into = [&](uint16_t u, Reg scratch) -> Reg {
            UpvalDesc desc = child_bc->upval_descs[u];
            if (desc.src == UpvalSrcKind::ParentLocal) {
                return read_slot(local_slot(static_cast<int>(desc.idx)), scratch);
            }
            Reg scl = read_self_cl(scratch);
            emit_load_upval(scratch, scl, desc.idx);
            return scratch;
        };

        auto cit = cluster_map.find(child_bc);
        if (!child_bc->has_rest && child_bc->arity_req <= 6 &&
            nuv <= ClosureObj::COMPACT_UPVAL_CAP) {
            const bool in_cluster = (cit != cluster_map.end());
            uint32_t alloc_sz = compact_closure_size(nuv);

            // Bump-pointer unified BumpArena allocation (3 instructions on hot path!)
            emit_bump_alloc_reserve(alloc_sz, compute_live_mask(sd));

            // Write unified CompactClosure header using PC-relative literal loads + pairwise STP!
            uint64_t hdr1 = make_compact_closure_hdr1(static_cast<uint8_t>(child_bc->arity_req),
                                                      static_cast<uint8_t>(nuv), in_cluster);
            if (in_cluster) {
                a.adr(X15, members[static_cast<size_t>(cit->second)].fast_entry_lbl);
            } else {
                a.movz(X15, 0);
            }
            a.ldr_lit(X17, add_lit64(hdr1));
            a.stp_off(X15, X17, X26, 0);

            // Pair child_bc (+16) with upval[0] (+24) when nuv >= 1!
            // Note: X16 is free throughout the upvalue loop (X26 is advanced via add_imm at end).
            a.ldr_lit(X15, add_lit64(reinterpret_cast<uint64_t>(child_bc)));
            if (nuv == 0) {
                a.str_off(X15, X26, 16);
            } else {
                Reg r0 = load_upval_into(0, X17);
                a.stp_off(X15, r0, X26, 16);
                // Pair remaining upvals (1,2), (3,4), ... with STP while offset <= 504 (i <= 60)
                uint16_t i = 1;
                while (i + 1 < nuv && i <= 60) {
                    Reg ra = load_upval_into(i, X15);
                    Reg rb = load_upval_into(static_cast<uint16_t>(i + 1), X17);
                    a.stp_off(ra, rb, X26, static_cast<int32_t>(24u + 8u * i));
                    i += 2;
                }
                while (i < nuv) {
                    Reg rl = load_upval_into(i, X15);
                    a.str_off(rl, X26, 24u + 8u * i);
                    ++i;
                }
            }

            // Result = old X26; advance X26 += alloc_sz
            write_slot(stack_slot(sd), X26);
            a.add_imm(X26, X26, static_cast<uint16_t>(alloc_sz));
        } else {
            // General OP_MAKE_CLOSURE via SLOW_MAKE_CLOSURE (supports up to 128 upvals, has_rest, arity>6, un-JITtable children)
            materialize_stack_aliases(sd);
            for (uint16_t u = 0; u < nuv; ++u) {
                Reg ru = load_upval_into(u, X15);
                a.str_off(ru, X28, static_cast<uint32_t>(offsetof(JitCtx, tmp_upvals) + 8u * u));
            }
            int dst_vs = stack_slot(sd);
            size_t si = slow_op_stubs.size();
            slow_op_stubs.push_back({Label{}, Label{}, SLOW_MAKE_CLOSURE,
                                     SlowArg::lit64(reinterpret_cast<uint64_t>(child_bc)),
                                     SlowArg::imm_u64(static_cast<uint64_t>(nuv)),
                                     SlowArg::unused(), SlowDst::slot(dst_vs), nullptr, -1});
            prepare_write_slot(dst_vs);
            invalidate_slot_type(dst_vs);
            a.b(slow_op_stubs[si].stub_lbl);
            a.bind(slow_op_stubs[si].cont_lbl);
            state.set_alias(dst_vs, -1);
        }
        break;
    }
    case OP_REIFY_ENV:
    case OP_MACRO_EXPAND:
    case OP_TAIL_MACRO_EXPAND:
    case OP_EXEC_DYNAMIC_BODY:
    case OP_TAIL_EXEC_DYNAMIC_BODY:
    case OP_SET_DYNAMIC:
    case OP_TAIL_SET_DYNAMIC: {
        // Cold/lazy macro or dynamic-body branch: OSR deopt cleanly to Bytecode VM!
        materialize_stack_aliases(sd);
        a.b(add_deopt_stub(pc, sd, /*uncommon_trap=*/true));
        break;
    }
    case OP_GLOBAL_REF: {
        uint32_t gi = dec_global_idx(insn).v;
        int dvs = stack_slot(sd);
        if (cur_ir_inst && cur_ir_inst->licm_hoist_slot >= 0 && cur_ir_inst->licm_hoist_slot < num_licm_slots) {
            int hvs = base_total_slots + cur_ir_inst->licm_hoist_slot;
            if (slot_in_reg(hvs)) {
                invalidate_slot_type(dvs);
                state.set_alias(dvs, static_cast<int>(slot_reg(hvs)));
            } else {
                Reg d = dst_reg(dvs);
                a.ldr_off(d, SP, slot_off(hvs));
                finish_write(dvs, d);
            }
            break;
        }
        Label& fail = info.has_side_effect ? add_deopt_stub(pc, sd) : bail_lbl();
        if (!jit_global_cache_valid(vm(), bc, gi)) {
            // Cold/unbound global: OSR deopt if ever executed!
            a.b(fail);
            break;
        }
        emit_cluster_valid_guard(fail);
        auto* vo = as_obj<VariableObj>(bc->globals[gi]);
        a.ldr_lit(X16, add_lit64(reinterpret_cast<uint64_t>(vo)));
        a.ldr_off(X15, X16, variable_value_offset());
        a.cmp_imm(X15, static_cast<uint16_t>(SCM_UNDEFINED.bits));
        a.b_cond(COND_EQ, fail);
        write_slot(dvs, X15);
        break;
    }
    case OP_GLOBAL_SET: {
        uint32_t gi = dec_global_idx(insn).v;
        int vvs = stack_slot(sd - 1);
        materialize_stack_aliases(sd);
        int32_t did = add_deopt_point(static_cast<uint32_t>(pc), static_cast<uint16_t>(sd), false);
        size_t si = slow_op_stubs.size();
        slow_op_stubs.push_back({Label{}, Label{}, SLOW_GLOBAL_SET,
                                 SlowArg::lit64(reinterpret_cast<uint64_t>(bc)),
                                 SlowArg::slot(vvs),
                                 SlowArg::imm_u64(static_cast<uint64_t>(gi)),
                                 SlowDst::discard(), nullptr, did});
        a.b(slow_op_stubs[si].stub_lbl);
        a.bind(slow_op_stubs[si].cont_lbl);
        clear_bb_guards();
        break;
    }

    case OP_JUMP: {
        materialize_stack_aliases(sd);
        if (cur_ir_blk && !cur_ir_blk->preheader_hoists.empty()) {
            emit_preheader_hoists(*cur_ir_blk);
        }
        size_t tgt = static_cast<size_t>(static_cast<int32_t>(next_pc) + dec_s24(insn));
        if (tgt <= pc) {
            int32_t did = info.has_side_effect
                        ? add_deopt_point(static_cast<uint32_t>(tgt), static_cast<uint16_t>(sd), false)
                        : -1;
            emit_signal_poll(did, info.has_side_effect);
        }
        a.b(pc_labels[tgt]);
        break;
    }
    case OP_JUMP_IF_FALSE:
    case OP_JUMP_IF_FALSE_KEEP: {
        Reg ra = read_slot(stack_slot(sd - 1), X15);
        materialize_stack_aliases(op == OP_JUMP_IF_FALSE_KEEP ? sd : (sd - 1));
        a.cmp_imm(ra, static_cast<uint16_t>(SCM_BOOL_F.bits));
        size_t tgt = static_cast<size_t>(static_cast<int32_t>(next_pc) + dec_s24(insn));
        a.b_cond(COND_EQ, pc_labels[tgt]);
        if (op == OP_JUMP_IF_FALSE) invalidate_slot_type(stack_slot(sd - 1));
        break;
    }
    case OP_JUMP_IF_TRUE:
    case OP_JUMP_IF_TRUE_KEEP: {
        Reg ra = read_slot(stack_slot(sd - 1), X15);
        materialize_stack_aliases(op == OP_JUMP_IF_TRUE_KEEP ? sd : (sd - 1));
        a.cmp_imm(ra, static_cast<uint16_t>(SCM_BOOL_F.bits));
        size_t tgt = static_cast<size_t>(static_cast<int32_t>(next_pc) + dec_s24(insn));
        a.b_cond(COND_NE, pc_labels[tgt]);
        if (op == OP_JUMP_IF_TRUE) invalidate_slot_type(stack_slot(sd - 1));
        break;
    }
    case OP_CALL: {
        size_t na = dec_call_argc(insn).v;
        const auto& ci = info.call_at[pc];
        int base_arg = sd - static_cast<int>(na);
        int dst_sd = ci.skip_callee_slot ? base_arg : (base_arg - 1);

        if (ci.kind == CallKind::SubrDirect) {
            // Direct leaf C++ SubrObj call via single-source SLOW_CALL_SUBR (never clobbers X0..X5 before deopt).
            if (ci.guard_var) {
                emit_cluster_valid_guard_deopt(pc, sd);
            }
            materialize_stack_aliases(sd);
            int32_t did = info.has_side_effect
                        ? add_deopt_point(static_cast<uint32_t>(pc), static_cast<uint16_t>(sd), false)
                        : -1;
            size_t si = slow_op_stubs.size();
            slow_op_stubs.push_back({Label{}, Label{}, SLOW_CALL_SUBR,
                                     SlowArg::lit64(reinterpret_cast<uint64_t>(ci.target_subr)),
                                     SlowArg::imm_u64(static_cast<uint64_t>(na)),
                                     SlowArg::unused(), SlowDst::slot(stack_slot(dst_sd)),
                                     ci.guard_var, did});
            for (size_t i = 0; i < na; ++i) {
                Reg r = read_slot(stack_slot(base_arg + static_cast<int>(i)), X15);
                a.str_off(r, X28, static_cast<uint32_t>(offsetof(JitCtx, call_args) + 8u * i));
            }
            prepare_write_slot(stack_slot(dst_sd));
            invalidate_slot_type(stack_slot(dst_sd));
            a.b(slow_op_stubs[si].stub_lbl);
            a.bind(slow_op_stubs[si].cont_lbl);
            if (ci.target_subr->jit_leaf_mutates || !ci.target_subr->jit_leaf_no_gc) {
                clear_bb_guards();
            }
            break;
        }

        materialize_stack_aliases(sd);
        int32_t call_ret_did = add_deopt_point(static_cast<uint32_t>(next_pc),
                                               static_cast<uint16_t>(dst_sd), false, false);
        auto record_call_ret = [&]() {
            cluster->call_ret_sites.push_back(
                {static_cast<uint32_t>(a.cur_pos()), static_cast<uint32_t>(call_ret_did), 0});
        };

        const bool target_has_rest = (ci.target_bc != nullptr && ci.target_bc->has_rest &&
            (ci.kind == CallKind::Self || ci.kind == CallKind::ClusterDirect ||
             ci.kind == CallKind::GuardedCluster || ci.kind == CallKind::ExternalJit));
        const size_t fixed_na = target_has_rest ? static_cast<size_t>(ci.target_bc->arity_req) : na;
        // If a direct JIT callee calls a parameter with OP_CHECK_MACRO and its locals are not
        // yet all boxed, bail/deopt to Bytecode VM if any argument is a MacroObj so the VM
        // recompiles the callee with force_box_locals=true (matching bc_ops_calls.inc).
        if (ci.target_bc != nullptr &&
            ci.target_bc->has_param_call && !ci.target_bc->all_locals_boxed && !ci.target_bc->is_child_closure &&
            (ci.kind == CallKind::Self || ci.kind == CallKind::ClusterDirect ||
             ci.kind == CallKind::GuardedCluster || ci.kind == CallKind::ExternalJit)) {
            Label& mfail = info.has_side_effect ? add_deopt_stub(pc, sd, /*uncommon_trap=*/true) : bail_lbl();
            for (size_t i = 0; i < na; ++i) {
                int avs = stack_slot(base_arg + static_cast<int>(i));
                SlotType ty = state.type_of(avs);
                if (ty == SlotType::Fixnum || ty == SlotType::Bool || ty == SlotType::Null ||
                    ty == SlotType::Pair || ty == SlotType::Vector || ty == SlotType::String) continue;
                Reg r = read_slot(avs, X15);
                Label not_mac;
                a.cbz(r, not_mac);
                a.tst_7(r);
                a.b_cond(COND_NE, not_mac);
                a.ldrh_off(X16, r, static_cast<uint32_t>(offsetof(Obj, tag)));
                a.cmp_imm(X16, static_cast<uint16_t>(ObjTag::Macro));
                a.b_cond(COND_EQ, mfail);
                a.bind(not_mac);
            }
        }
        // Side-effecting guarded/ExternalJit calls MUST check cluster_valid_ptr BEFORE packing rest
        // args or touching X0..X6 so OSR deopt resumes OP_CALL cleanly with the snapshotted callee!
        if (info.has_side_effect && (ci.guard_var != nullptr || ci.kind == CallKind::ExternalJit)) {
            a.ldr_lit(X16, add_lit64(reinterpret_cast<uint64_t>(cluster_valid_ptr)));
            a.ldr_w_off(X16, X16, 0);
            a.cbz(X16, add_deopt_stub(pc, sd));
        } else if (target_has_rest && (ci.guard_var != nullptr || ci.kind == CallKind::ExternalJit)) {
            a.ldr_lit(X16, add_lit64(reinterpret_cast<uint64_t>(cluster_valid_ptr)));
            a.ldr_w_off(X16, X16, 0);
            a.cbz(X16, bail_lbl());
        }
        if (target_has_rest) {
            emit_pack_rest_to_ctx(fixed_na, na, base_arg, sd);
        }

        // Move callee into X6 BEFORE moving args into X0..X{fixed_na-1}!
        if (ci.kind == CallKind::Self && ci.skip_callee_slot) {
            if (bc->num_upvals > 0) {
                if (ci.guard_var) {
                    a.ldr_lit(X6, add_lit64(reinterpret_cast<uint64_t>(&ci.guard_var->value)));
                    a.ldr_off(X6, X6, 0);
                } else {
                    Reg scl = read_self_cl(X6);
                    a.mov(X6, scl);
                }
            }
        } else if ((ci.kind == CallKind::ClusterDirect || ci.kind == CallKind::ExternalJit) &&
                   ci.skip_callee_slot) {
            if (ci.target_bc && ci.target_bc->num_upvals > 0 && ci.guard_var) {
                a.ldr_lit(X6, add_lit64(reinterpret_cast<uint64_t>(&ci.guard_var->value)));
                a.ldr_off(X6, X6, 0);
            }
        } else if (!ci.skip_callee_slot) {
            Reg cal = read_slot(stack_slot(base_arg - 1), X6);
            a.mov(X6, cal);
        }

        for (size_t i = 6; i < fixed_na; ++i) {
            Reg r = read_slot(stack_slot(base_arg + static_cast<int>(i)), X15);
            a.str_off(r, X28, static_cast<uint32_t>(offsetof(JitCtx, call_args) + 8u * i));
        }
        for (size_t i = 0; i < std::min<size_t>(fixed_na, 6); ++i) {
            Reg r = read_slot(stack_slot(base_arg + static_cast<int>(i)), ARG_REGS[i]);
            a.mov(ARG_REGS[i], r);
        }
        if (target_has_rest && fixed_na < 6) {
            a.ldr_off(ARG_REGS[fixed_na], X28, static_cast<uint32_t>(offsetof(JitCtx, call_args) + 8u * fixed_na));
        }

        if (!info.has_side_effect && !target_has_rest &&
            ((member_has_loop() && ci.guard_var != nullptr) || ci.kind == CallKind::ExternalJit)) {
            // Pure function with loop or ExternalJit call: bail out cleanly
            // on cluster invalidation before passing X6 or invoking a stale entry!
            a.ldr_lit(X16, add_lit64(reinterpret_cast<uint64_t>(cluster_valid_ptr)));
            a.ldr_w_off(X16, X16, 0);
            a.cbz(X16, bail_lbl());
        }

        if (ci.kind == CallKind::Self) {
            a.bl(me.int_entry_lbl);
            record_call_ret();
        } else if (ci.kind == CallKind::ClusterDirect) {
            a.bl(members[static_cast<size_t>(ci.cluster_idx)].int_entry_lbl);
            record_call_ret();
        } else if (ci.kind == CallKind::GuardedCluster) {
            Label& gfail = info.has_side_effect ? add_deopt_stub(pc, sd, /*uncommon_trap=*/true) : bail_lbl();
            emit_check_heap_tag(X6, ObjTag::Closure, X16, gfail);
            a.ldr_off(X16, X6, closure_bytecode_offset());
            a.ldr_lit(X17, add_lit64(SCM::from_obj(ci.target_bc).bits));
            a.cmp_reg(X16, X17);
            a.b_cond(COND_NE, gfail);
            a.bl(members[static_cast<size_t>(ci.cluster_idx)].int_entry_lbl);
            record_call_ret();
        } else if (ci.kind == CallKind::ExternalJit) {
            // For 0-upval ExternalJit targets with skipped callee slot, pass X6 = 0 so an
            // invalidated fast_entry patched to `b redispatch` immediately bails out cleanly.
            if (ci.skip_callee_slot && ci.target_bc->num_upvals == 0) {
                a.movz(X6, 0, 0);
            }
            a.mov_imm64(X16, reinterpret_cast<uint64_t>(ci.target_bc->jit_code_int));
            a.blr(X16);
            record_call_ret();
            if (info.has_side_effect) {
                // If external callee bailed out without an exception, deopt at this OP_CALL (no replay!).
                static_assert(sizeof(std::exception_ptr) == sizeof(void*),
                              "JitCtx::pending_exc JIT null-check expects pointer-sized std::exception_ptr");
                Label ext_ok;
                a.tbz(X0, 0, ext_ok);
                a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, pending_exc)));
                a.cbnz(X16, exc_unwind_lbl());
                a.b(add_deopt_stub(pc, sd));
                a.bind(ext_ok);
            }
        } else {
            // Fast indirect call: try CompactClosure first (na<=6), then full ClosureObj->bc->jit_code_int,
            // then icall_stubs (resolve_tramp). In side-effecting functions, non-JIT callees and callee
            // bailouts OSR-deopt cleanly at this OP_CALL with zero replay!
            int32_t se_deopt_idx = -1;
            if (info.has_side_effect) {
                (void)add_deopt_stub(pc, sd, /*uncommon_trap=*/true);
                se_deopt_idx = static_cast<int32_t>(deopt_stubs.size() - 1);
            }
            size_t si = icall_stubs.size();
            icall_stubs.push_back({Label{}, Label{}, static_cast<uint32_t>(na), false,
                                   stack_slot(dst_sd), se_deopt_idx, call_ret_did});
            Label check_full_cl;
            a.cbz(X6, icall_stubs[si].stub_lbl);
            a.tst_7(X6);
            a.b_cond(COND_NE, icall_stubs[si].stub_lbl);
            if (na <= 6) {
                a.ldp_off(X17, X16, X6, 0);
                a.mov_imm32(X15, make_compact_closure_tag_flags32(static_cast<uint8_t>(na)));
                a.cmp_w_reg(X16, X15);
                a.b_cond(COND_NE, check_full_cl);
                a.blr(X17);
                record_call_ret();
                a.b(icall_stubs[si].cont_lbl);
            }
            a.bind(check_full_cl);
            // Full ClosureObj* fast path (e.g. internal defines with >8 upvals or arity 7..16!)
            a.ldrh_off(X16, X6, static_cast<uint32_t>(offsetof(Obj, tag)));
            a.cmp_imm(X16, static_cast<uint16_t>(ObjTag::Closure));
            a.b_cond(COND_NE, icall_stubs[si].stub_lbl);
            a.ldr_off(X16, X6, closure_bytecode_offset());
            a.cbz(X16, icall_stubs[si].stub_lbl);
            a.tst_7(X16);
            a.b_cond(COND_NE, icall_stubs[si].stub_lbl);
            a.ldr_off(X17, X16, bc_jit_code_int_offset());
            a.cbz(X17, icall_stubs[si].stub_lbl);
            a.ldrh_off(X15, X16, bc_arity_req_offset());
            a.cmp_imm(X15, static_cast<uint16_t>(na));
            a.b_cond(COND_NE, icall_stubs[si].stub_lbl);
            {
                Label no_param_mac_chk;
                a.ldrb_off(X15, X16, bc_has_param_call_offset());
                a.cbz(X15, no_param_mac_chk);
                a.ldrb_off(X15, X16, bc_all_locals_boxed_offset());
                a.cbz(X15, icall_stubs[si].stub_lbl);
                a.bind(no_param_mac_chk);
            }
            if (na < 6) {
                Label rest_done;
                a.ldrb_off(X15, X16, bc_has_rest_offset());
                a.cbz(X15, rest_done);
                a.mov_imm64(ARG_REGS[na], SCM_EOL.bits);
                a.bind(rest_done);
            } else {
                a.ldrb_off(X15, X16, bc_has_rest_offset());
                a.cbnz(X15, icall_stubs[si].stub_lbl);
            }
            a.blr(X17);
            record_call_ret();
            a.bind(icall_stubs[si].cont_lbl);
            if (info.has_side_effect) {
                Label ic_ok;
                a.tbz(X0, 0, ic_ok);
                a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, pending_exc)));
                a.cbnz(X16, exc_unwind_lbl());
                a.b(add_deopt_stub(pc, sd));
                a.bind(ic_ok);
            }
        }
        a.tbnz(X0, 0, exc_unwind_lbl());
        write_slot(stack_slot(dst_sd), X0);
        clear_bb_guards();
        break;
    }
    case OP_TAIL_CALL: {
        size_t na = dec_call_argc(insn).v;
        const auto& ci = info.call_at[pc];
        int base_arg = sd - static_cast<int>(na);

        if (ci.kind == CallKind::SubrDirect) {
            if (ci.guard_var) {
                if (!state.cluster_checked() && !(active_ir_inst && active_ir_inst->elide_cluster_guard)) {
                    emit_cluster_valid_guard(info.has_side_effect ? add_deopt_stub(pc, sd) : bail_lbl());
                } else {
                    state.set_cluster_checked(true);
                }
            }
            materialize_stack_aliases(sd);
            int32_t did = info.has_side_effect
                        ? add_deopt_point(static_cast<uint32_t>(pc), static_cast<uint16_t>(sd), false)
                        : -1;
            size_t si = slow_op_stubs.size();
            slow_op_stubs.push_back({Label{}, Label{}, SLOW_CALL_SUBR,
                                     SlowArg::lit64(reinterpret_cast<uint64_t>(ci.target_subr)),
                                     SlowArg::imm_u64(static_cast<uint64_t>(na)),
                                     SlowArg::unused(), SlowDst::discard(),
                                     ci.guard_var, did});
            for (size_t i = 0; i < na; ++i) {
                Reg r = read_slot(stack_slot(base_arg + static_cast<int>(i)), X15);
                a.str_off(r, X28, static_cast<uint32_t>(offsetof(JitCtx, call_args) + 8u * i));
            }
            a.b(slow_op_stubs[si].stub_lbl);
            a.bind(slow_op_stubs[si].cont_lbl);
            a.mov(X0, X15);
            if (zero_frame) a.ret();
            else a.b(epilogue_ret_lbl);
            break;
        }

        if (ci.kind == CallKind::Indirect && info.has_side_effect) {
            if (zero_frame) {
                // Zero-frame: OSR deopt at this OP_TAIL_CALL before touching any arg regs!
                a.b(add_deopt_stub(pc, sd, /*uncommon_trap=*/true));
                break;
            }
            // Frame Mode: poll signals, load X6 + args, try native !jit_can_bailout ClosureObj*
            // or resolve_tramp (no_bailout flag = 0x10000); fallback deopts cleanly with intact frame!
            materialize_stack_aliases(sd);
            emit_signal_poll(add_deopt_point(static_cast<uint32_t>(pc), static_cast<uint16_t>(sd), false), true);
            (void)add_deopt_stub(pc, sd, /*uncommon_trap=*/true);
            int32_t se_deopt_idx = static_cast<int32_t>(deopt_stubs.size() - 1);
            size_t si = icall_stubs.size();
            icall_stubs.push_back({Label{}, Label{}, static_cast<uint32_t>(na | 0x10000u), true, -1, se_deopt_idx});
            Reg cal = read_slot(stack_slot(base_arg - 1), X6);
            a.mov(X6, cal);
            for (size_t i = 6; i < na; ++i) {
                Reg r = read_slot(stack_slot(base_arg + static_cast<int>(i)), X15);
                a.str_off(r, X28, static_cast<uint32_t>(offsetof(JitCtx, call_args) + 8u * i));
            }
            for (size_t i = 0; i < std::min<size_t>(na, 6); ++i) {
                Reg r = read_slot(stack_slot(base_arg + static_cast<int>(i)), ARG_REGS[i]);
                a.mov(ARG_REGS[i], r);
            }
            emit_check_heap_tag(X6, ObjTag::Closure, X16, icall_stubs[si].stub_lbl);
            a.ldr_off(X16, X6, closure_bytecode_offset());
            a.cbz(X16, icall_stubs[si].stub_lbl);
            a.tst_7(X16);
            a.b_cond(COND_NE, icall_stubs[si].stub_lbl);
            a.ldr_off(X17, X16, bc_jit_code_int_offset());
            a.cbz(X17, icall_stubs[si].stub_lbl);
            a.ldrh_off(X15, X16, bc_arity_req_offset());
            a.cmp_imm(X15, static_cast<uint16_t>(na));
            a.b_cond(COND_NE, icall_stubs[si].stub_lbl);
            a.ldrb_off(X15, X16, bc_jit_can_bailout_offset());
            a.cbnz(X15, icall_stubs[si].stub_lbl);
            {
                Label no_param_mac_chk;
                a.ldrb_off(X15, X16, bc_has_param_call_offset());
                a.cbz(X15, no_param_mac_chk);
                a.ldrb_off(X15, X16, bc_all_locals_boxed_offset());
                a.cbz(X15, icall_stubs[si].stub_lbl);
                a.bind(no_param_mac_chk);
            }
            if (na < 6) {
                Label tail_rest_done;
                a.ldrb_off(X15, X16, bc_has_rest_offset());
                a.cbz(X15, tail_rest_done);
                a.mov_imm64(ARG_REGS[na], SCM_EOL.bits);
                a.bind(tail_rest_done);
            } else {
                a.ldrb_off(X15, X16, bc_has_rest_offset());
                a.cbnz(X15, icall_stubs[si].stub_lbl);
            }
            emit_restore_frame_only();
            a.br(X17);
            break;
        }

        const bool target_has_rest = (ci.target_bc != nullptr && ci.target_bc->has_rest &&
            (ci.kind == CallKind::Self || ci.kind == CallKind::ClusterDirect ||
             ci.kind == CallKind::GuardedCluster || ci.kind == CallKind::ExternalJit));
        const size_t fixed_na = target_has_rest ? static_cast<size_t>(ci.target_bc->arity_req) : na;
        // Guard direct tail calls to unboxed has_param_call callees against MacroObj arguments
        // before overwriting virtual slots or packing rest args.
        if (ci.target_bc != nullptr &&
            ci.target_bc->has_param_call && !ci.target_bc->all_locals_boxed && !ci.target_bc->is_child_closure &&
            (ci.kind == CallKind::Self || ci.kind == CallKind::ClusterDirect ||
             ci.kind == CallKind::GuardedCluster || ci.kind == CallKind::ExternalJit)) {
            if (info.has_side_effect) materialize_stack_aliases(sd);
            Label& mfail = info.has_side_effect ? add_deopt_stub(pc, sd, /*uncommon_trap=*/true) : bail_lbl();
            for (size_t i = 0; i < na; ++i) {
                int avs = stack_slot(base_arg + static_cast<int>(i));
                SlotType ty = state.type_of(avs);
                if (ty == SlotType::Fixnum || ty == SlotType::Bool || ty == SlotType::Null ||
                    ty == SlotType::Pair || ty == SlotType::Vector || ty == SlotType::String) continue;
                Reg r = read_slot(avs, X15);
                Label not_mac;
                a.cbz(r, not_mac);
                a.tst_7(r);
                a.b_cond(COND_NE, not_mac);
                a.ldrh_off(X16, r, static_cast<uint32_t>(offsetof(Obj, tag)));
                a.cmp_imm(X16, static_cast<uint16_t>(ObjTag::Macro));
                a.b_cond(COND_EQ, mfail);
                a.bind(not_mac);
            }
        }

        // Side-effecting guarded/ExternalJit/ClusterDirect/GuardedCluster checks MUST run BEFORE
        // emit_parallel_arg_moves / rest-packing so zero_frame virtual slots (X0..X5) & X6 stay intact for OSR deopt!
        if (info.has_side_effect &&
            (ci.guard_var != nullptr ||
             ci.kind == CallKind::ExternalJit || ci.kind == CallKind::ClusterDirect ||
             ci.kind == CallKind::GuardedCluster)) {
            materialize_stack_aliases(sd);
            if (ci.guard_var != nullptr || ci.kind == CallKind::ExternalJit) {
                // Check OUR own cluster_valid_ptr (guaranteed alive while on stack, and
                // invalidate_cluster(ext_callee) always cascade-invalidates ext_callers!).
                if (!state.cluster_checked() && !(active_ir_inst && active_ir_inst->elide_cluster_guard)) {
                    emit_cluster_valid_guard(add_deopt_stub(pc, sd));
                } else {
                    state.set_cluster_checked(true);
                }
            }
            if (ci.kind == CallKind::GuardedCluster) {
                Label& gfail = add_deopt_stub(pc, sd, /*uncommon_trap=*/true);
                Reg cal = read_slot(stack_slot(base_arg - 1), X15);
                emit_check_heap_tag(cal, ObjTag::Closure, X16, gfail);
                a.ldr_off(X16, cal, closure_bytecode_offset());
                a.ldr_lit(X17, add_lit64(SCM::from_obj(ci.target_bc).bits));
                a.cmp_reg(X16, X17);
                a.b_cond(COND_NE, gfail);
            }
            if (ci.kind == CallKind::ExternalJit || ci.kind == CallKind::ClusterDirect ||
                ci.kind == CallKind::GuardedCluster) {
                emit_signal_poll(add_deopt_point(static_cast<uint32_t>(pc), static_cast<uint16_t>(sd), false), true);
            }
        }

        enum class TailCallPhase : uint8_t {
            VirtualSlotsIntact,
            SpeculativeGuardsChecked,
            AbiRegsMaterialized,
        };
        [[maybe_unused]] TailCallPhase tc_phase = TailCallPhase::VirtualSlotsIntact;
        // jit_analysis downgrades rest-arg GuardedCluster to Indirect so GuardedCluster
        // tail calls never mix speculative closure checks with rest-arg packing.
        assert(!(ci.kind == CallKind::GuardedCluster && target_has_rest));

        if (target_has_rest) {
            if (!info.has_side_effect && (ci.guard_var != nullptr || ci.kind == CallKind::ExternalJit)) {
                a.ldr_lit(X16, add_lit64(reinterpret_cast<uint64_t>(cluster_valid_ptr)));
                a.ldr_w_off(X16, X16, 0);
                a.cbz(X16, bail_lbl());
            }
            emit_pack_rest_to_ctx(fixed_na, na, base_arg, sd);
        }

        // In Zero-Frame Mode: handle any aliasing/cycles (including rare X6-as-arg) cleanly!
        if (zero_frame) {
            for (size_t i = 6; i < fixed_na; ++i) {
                Reg r = read_slot(stack_slot(base_arg + static_cast<int>(i)), X15);
                a.str_off(r, X28, static_cast<uint32_t>(offsetof(JitCtx, call_args) + 8u * i));
            }
            size_t reg_na = std::min<size_t>(fixed_na, 6);
            Reg srcs[6];
            bool x6_in_srcs = false;
            for (size_t i = 0; i < reg_na; ++i) {
                srcs[i] = read_slot(stack_slot(base_arg + static_cast<int>(i)), ARG_REGS[i]);
                if (srcs[i] == X6) x6_in_srcs = true;
            }
            bool need_cal = !ci.skip_callee_slot;
            if (need_cal) {
                Reg cal = read_slot(stack_slot(base_arg - 1), X16);
                if (x6_in_srcs) a.mov(X16, cal);
                else a.mov(X6, cal);
            }
            emit_parallel_arg_moves(srcs, reg_na);
            if (target_has_rest && fixed_na < 6) {
                a.ldr_off(ARG_REGS[fixed_na], X28, static_cast<uint32_t>(offsetof(JitCtx, call_args) + 8u * fixed_na));
            }
            if (need_cal && x6_in_srcs) {
                a.mov(X6, X16);
            } else if (!need_cal &&
                       (ci.kind == CallKind::Self || ci.kind == CallKind::ClusterDirect || ci.kind == CallKind::ExternalJit) &&
                       ci.target_bc && ci.target_bc->num_upvals > 0 && ci.guard_var) {
                a.ldr_lit(X6, add_lit64(reinterpret_cast<uint64_t>(&ci.guard_var->value)));
                a.ldr_off(X6, X6, 0);
            }
        } else {
            if (ci.kind == CallKind::Self && ci.skip_callee_slot) {
                if (bc->num_upvals > 0) {
                    if (ci.guard_var) {
                        a.ldr_lit(X6, add_lit64(reinterpret_cast<uint64_t>(&ci.guard_var->value)));
                        a.ldr_off(X6, X6, 0);
                    } else {
                        Reg scl = read_self_cl(X6);
                        a.mov(X6, scl);
                    }
                }
            } else if ((ci.kind == CallKind::ClusterDirect || ci.kind == CallKind::ExternalJit) &&
                       ci.skip_callee_slot) {
                if (ci.target_bc && ci.target_bc->num_upvals > 0 && ci.guard_var) {
                    a.ldr_lit(X6, add_lit64(reinterpret_cast<uint64_t>(&ci.guard_var->value)));
                    a.ldr_off(X6, X6, 0);
                }
            } else if (!ci.skip_callee_slot) {
                Reg cal = read_slot(stack_slot(base_arg - 1), X6);
                a.mov(X6, cal);
            }
            for (size_t i = 6; i < fixed_na; ++i) {
                Reg r = read_slot(stack_slot(base_arg + static_cast<int>(i)), X15);
                a.str_off(r, X28, static_cast<uint32_t>(offsetof(JitCtx, call_args) + 8u * i));
            }
            for (size_t i = 0; i < std::min<size_t>(fixed_na, 6); ++i) {
                Reg r = read_slot(stack_slot(base_arg + static_cast<int>(i)), ARG_REGS[i]);
                a.mov(ARG_REGS[i], r);
            }
            if (target_has_rest && fixed_na < 6) {
                a.ldr_off(ARG_REGS[fixed_na], X28, static_cast<uint32_t>(offsetof(JitCtx, call_args) + 8u * fixed_na));
            }
        }

        if (!info.has_side_effect && !target_has_rest &&
            ((member_has_loop() && ci.guard_var != nullptr) || ci.kind == CallKind::ExternalJit)) {
            a.ldr_lit(X16, add_lit64(reinterpret_cast<uint64_t>(cluster_valid_ptr)));
            a.ldr_w_off(X16, X16, 0);
            a.cbz(X16, bail_lbl());
        }

        if (ci.kind == CallKind::Self) {
            // Poll pending signals/asyncs on tail-recursive self-loops (prevents signal starvation!)
            int32_t did = info.has_side_effect ? add_deopt_point(0u, 0u, true) : -1;
            emit_signal_poll(did, info.has_side_effect);
            a.b(tail_entry_lbl);
        } else if (ci.kind == CallKind::ClusterDirect) {
            if (!info.has_side_effect) emit_signal_poll(-1, false);
            if (!zero_frame) emit_restore_frame_only();
            a.b(members[static_cast<size_t>(ci.cluster_idx)].int_entry_lbl);
        } else if (ci.kind == CallKind::GuardedCluster) {
            assert(tc_phase == TailCallPhase::VirtualSlotsIntact ||
                   tc_phase == TailCallPhase::SpeculativeGuardsChecked);
            tc_phase = TailCallPhase::AbiRegsMaterialized;
            if (info.has_side_effect) {
                // Already verified X6 matches ci.target_bc and polled signals above!
                if (!zero_frame) emit_restore_frame_only();
                a.b(members[static_cast<size_t>(ci.cluster_idx)].int_entry_lbl);
            } else {
                // Non-rest pure GuardedCluster: X0..X5 & ctx->call_args hold unpacked args.
                size_t si = icall_stubs.size();
                icall_stubs.push_back({Label{}, Label{}, static_cast<uint32_t>(na), true, -1});
                Label guard_ok;
                Label guard_fail;
                emit_check_heap_tag(X6, ObjTag::Closure, X16, guard_fail);
                a.ldr_off(X16, X6, closure_bytecode_offset());
                a.ldr_lit(X17, add_lit64(SCM::from_obj(ci.target_bc).bits));
                a.cmp_reg(X16, X17);
                a.b_cond(COND_EQ, guard_ok);
                a.bind(guard_fail);
                if (!zero_frame) emit_restore_frame_only();
                a.b(icall_stubs[si].stub_lbl);
                a.bind(guard_ok);
                emit_signal_poll(-1, false);
                if (!zero_frame) emit_restore_frame_only();
                a.b(members[static_cast<size_t>(ci.cluster_idx)].int_entry_lbl);
            }
        } else if (ci.kind == CallKind::ExternalJit) {
            if (!info.has_side_effect) emit_signal_poll(-1, false);
            if (!zero_frame) emit_restore_frame_only();
            if (ci.skip_callee_slot && ci.target_bc->num_upvals == 0) {
                a.movz(X6, 0, 0);
            }
            a.mov_imm64(X16, reinterpret_cast<uint64_t>(ci.target_bc->jit_code_int));
            a.br(X16);
        } else {
            // Poll signals on indirect tail calls in functions that don't already poll via a self-loop
            // (prevents CPS/Y-combinator signal starvation with zero overhead on cpstak's (k z)!)
            if (!info.has_self_loop) emit_signal_poll(-1, false);
            // Fast 9-instruction indirect tail call via LDP [x6, #0] (jit_code + hdr1)!
            if (!zero_frame) emit_restore_frame_only();
            size_t si = icall_stubs.size();
            icall_stubs.push_back({Label{}, Label{}, static_cast<uint32_t>(na), true, -1});
            if (na <= 6) {
                a.cbz(X6, icall_stubs[si].stub_lbl);
                a.tst_7(X6);
                a.b_cond(COND_NE, icall_stubs[si].stub_lbl);
                a.ldp_off(X17, X16, X6, 0);
                a.mov_imm32(X15, make_compact_closure_tag_flags32(static_cast<uint8_t>(na)));
                a.cmp_w_reg(X16, X15);
                a.b_cond(COND_NE, icall_stubs[si].stub_lbl);
                a.br(X17);
            } else {
                a.b(icall_stubs[si].stub_lbl);
            }
        }
        break;
    }
    case OP_RETURN: {
        Reg r = read_slot(stack_slot(sd - 1), X0);
        a.mov(X0, r);
        if (zero_frame) a.ret();
        else a.b(epilogue_ret_lbl);
        break;
    }
    default:
        return EmitOpResult::Unhandled;
    }
    return EmitOpResult::Handled;
}

} // namespace guile::jit

#endif // defined(__aarch64__) && defined(__APPLE__)
