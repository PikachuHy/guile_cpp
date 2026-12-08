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

bool Arm64FnEmitter::emit_function() {
    bool prev_long_tbz = a.long_tbz;
    a.long_tbz = prev_long_tbz || (bc->code.size() > 350);
    struct LongTbzGuard { bool& f; bool s; ~LongTbzGuard() { f = s; } } ltg{a.long_tbz, prev_long_tbz};
    eqv_has_generic = is_subr(vm().subr_eqv_p) && as_obj<SubrObj>(vm().subr_eqv_p)->generic.is_true();
    equal_has_generic = is_subr(vm().subr_equal_p) && as_obj<SubrObj>(vm().subr_equal_p)->generic.is_true();
    num_locals = bc->max_locals;
    int zf_total = num_locals + info.max_sd;
    zero_frame = (!info.has_non_tail_call && !bc->has_rest && bc->arity_req <= 6 &&
                  zf_total <= 14 && !(info.has_side_effect && info.has_tail_indirect));

    if (zero_frame) {
        self_slot = -1;
        stack_base_slot = num_locals;
        base_total_slots = zf_total;
    } else {
        self_slot = (bc->num_upvals > 0) ? num_locals : -1;
        stack_base_slot = num_locals + (self_slot >= 0 ? 1 : 0);
        base_total_slots = stack_base_slot + info.max_sd;
        if (!info.has_side_effect) {
            detect_leaf_early_exit(bc, info, leaf);
        }
    }

    // Build, optimize (Pass 1 CFG Types, Pass 2 LICM, Pass 3 Const-Prop/DCE), and verify (Pass 4) Typed Mid-End IR
    // BEFORE register & frame layout so LICM hoisted global/upval loads get dedicated GC-rooted slots/registers!
    int max_licm_slots = leaf.valid ? 0 : (zero_frame ? std::min(4, std::max(0, 14 - zf_total)) : 4);
    has_ir = build_ir(bc, info, num_locals, stack_base_slot, ir_fn);
    if (has_ir) {
        optimize_ir(ir_fn, IrOptConfig::get(), max_licm_slots);
    }
    num_licm_slots = (has_ir && !leaf.valid) ? std::min(ir_fn.num_licm_slots, max_licm_slots) : 0;
    total_slots = base_total_slots + num_licm_slots;

    if (zero_frame) {
        num_reg_slots = total_slots;
        num_spill_slots = 0;
        frame_bytes = 0;
        for (int r = 0; r < 7; ++r) reg_vslots[r] = -1;
    } else {
        num_reg_slots = std::min(total_slots, 7);
        num_spill_slots = std::max(0, total_slots - 7);
        int save_bytes = ((num_reg_slots * 8) + 15) & ~15;
        spill_base_off = 16 + save_bytes;
        frame_bytes = ((spill_base_off + num_spill_slots * 8) + 15) & ~15;
        if (frame_bytes > 4080) return false;

        // Loop-weighted hot-slot register allocation for FRAME_REGS (X19..X25)
        vslot_to_reg.assign(static_cast<size_t>(total_slots + 2), -1);
        vslot_to_spill.assign(static_cast<size_t>(total_slots + 2), 0);
        for (int r = 0; r < 7; ++r) reg_vslots[r] = -1;
        if (total_slots <= 7) {
            for (int i = 0; i < total_slots; ++i) {
                reg_vslots[i] = static_cast<int16_t>(i);
                vslot_to_reg[static_cast<size_t>(i)] = static_cast<int8_t>(i);
            }
        } else {
            const auto& rcode = bc->code;
            size_t rn = rcode.size();
            std::vector<std::pair<size_t, size_t>> loops;
            for (size_t k = 0; k < rn; ++k) {
                uint8_t kop = dec_op(rcode[k]);
                if (op_is_branch(kop)) {
                    int32_t t = static_cast<int32_t>(k + 1) + dec_s24(rcode[k]);
                    if (t >= 0 && static_cast<size_t>(t) <= k) {
                        loops.push_back({static_cast<size_t>(t), k});
                    }
                }
            }
            std::vector<uint64_t> score(static_cast<size_t>(total_slots), 0);
            for (size_t k = 0; k < rn; ++k) {
                uint8_t kop = dec_op(rcode[k]);
                if (info.sd_at[k] >= 0 && !info.skip_op_at[k]) {
                    int depth = 0;
                    for (const auto& lp : loops) {
                        if (k >= lp.first && k <= lp.second) ++depth;
                    }
                    uint64_t w = 1ULL << std::min(depth * 3, 12);
                    int ksd = info.sd_at[k];
                    const IrInst* kir = has_ir ? ir_fn.inst_at_pc(k) : nullptr;
                    if (kir && !kir->dead && kir->licm_hoist_slot >= 0 && kir->licm_hoist_slot < num_licm_slots) {
                        int hs = base_total_slots + kir->licm_hoist_slot;
                        if (hs < total_slots) score[static_cast<size_t>(hs)] += w * 3;
                    } else if (op_operand_kind(kop) == OperandKind::LocalIdx) {
                        int lvs = local_slot(static_cast<int>(dec_local_slot(rcode[k]).v));
                        if (lvs < total_slots) score[static_cast<size_t>(lvs)] += w * 2;
                    } else if (op_operand_kind(kop) == OperandKind::UpvalIdx) {
                        if (self_slot >= 0 && self_slot < total_slots) score[static_cast<size_t>(self_slot)] += w * 2;
                    }
                    if (ksd >= 1) {
                        int sv0 = stack_slot(ksd - 1);
                        if (sv0 < total_slots) score[static_cast<size_t>(sv0)] += w;
                    }
                    if (ksd >= 2) {
                        int sv1 = stack_slot(ksd - 2);
                        if (sv1 < total_slots) score[static_cast<size_t>(sv1)] += (w + 1) / 2;
                    }
                }
            }
            std::vector<int> order(static_cast<size_t>(total_slots));
            for (int i = 0; i < total_slots; ++i) order[static_cast<size_t>(i)] = i;
            std::partial_sort(order.begin(), order.begin() + 7, order.end(),
                [&](int a_vs, int b_vs) {
                    if (score[static_cast<size_t>(a_vs)] != score[static_cast<size_t>(b_vs)]) {
                        return score[static_cast<size_t>(a_vs)] > score[static_cast<size_t>(b_vs)];
                    }
                    return a_vs < b_vs;
                });
            std::sort(order.begin(), order.begin() + 7);
            for (int r = 0; r < 7; ++r) {
                reg_vslots[r] = static_cast<int16_t>(order[static_cast<size_t>(r)]);
                vslot_to_reg[static_cast<size_t>(order[static_cast<size_t>(r)])] = static_cast<int8_t>(r);
            }
            int16_t sp_idx = 0;
            for (int i = 0; i < total_slots; ++i) {
                if (vslot_to_reg[static_cast<size_t>(i)] < 0) {
                    vslot_to_spill[static_cast<size_t>(i)] = sp_idx++;
                }
            }
        }
    }

    // 1. External entry (for top-level jit_invoke)
    emit_ext_entry();

    // 2. Patchable fast_entry (single 0-cycle NOP falling through into int_entry)
    //    Cached in CompactClosure::gc_next; patched to `b redispatch` on cluster invalidation!
    //    Internal cluster/self calls jump directly to int_entry_lbl (never patched).
    auto& me = members[static_cast<size_t>(my_idx)];
    me.fast_word_off = a.cur_pos();
    a.bind(me.fast_entry_lbl);
    a.nop();
    me.int_word_off = a.cur_pos();
    a.bind(me.int_entry_lbl);

    if (zero_frame) {
        a.bind(tail_entry_lbl);
        emit_load_args_to_locals();
    } else if (leaf.valid) {
        Label do_prologue_lbl, enter_body_lbl;
        emit_leaf_check(do_prologue_lbl, nullptr, bailout_leaf_lbl);

        a.bind(do_prologue_lbl);
        emit_prologue();
        a.b(enter_body_lbl);

        a.bind(tail_entry_lbl);
        emit_leaf_check(enter_body_lbl, &epilogue_ret_lbl, bailout_frame_lbl);

        a.bind(enter_body_lbl);
        emit_load_args_to_locals();
        a.b(pc_labels[leaf.recurse_pc]);
    } else {
        emit_prologue();
        a.bind(tail_entry_lbl);
        emit_load_args_to_locals();
    }

    // 3. Emit bytecode instructions driven by verified Typed IR + encapsulated SlotState
    state.init(total_slots + 2, num_locals, stack_base_slot);
    const auto& code = bc->code;
    size_t n = code.size();

    // Precompute jump targets from bytecode_ops.def (op_is_branch) to clear aliases at joins!
    std::vector<bool> is_jtarget(n + 1, false);
    if (leaf.valid && leaf.recurse_pc < n) is_jtarget[leaf.recurse_pc] = true;
    for (size_t k = 0; k < n; ++k) {
        uint8_t kop = dec_op(code[k]);
        if (op_is_branch(kop)) {
            int32_t t = static_cast<int32_t>(k + 1) + dec_s24(code[k]);
            if (t >= 0 && static_cast<size_t>(t) <= n) is_jtarget[static_cast<size_t>(t)] = true;
        }
    }

    bool prev_falls_through = false;
    const IrBlock* prev_ir_blk = nullptr;
    const bool use_ir_cfg = has_ir && ir_fn.stage >= IrPassStage::Typed;
    for (size_t pc = 0; pc < n; ) {
        const IrBlock* cur_ir_blk = has_ir ? ir_fn.block_at_pc(pc) : nullptr;
        if (is_jtarget[pc]) {
            if (prev_falls_through && info.sd_at[pc] >= 0) {
                materialize_stack_aliases(info.sd_at[pc]);
                // Pass 2 LICM: emit hoisted preheader guards right before falling through into loop header!
                if (prev_ir_blk && prev_ir_blk != cur_ir_blk && !prev_ir_blk->preheader_hoists.empty()) {
                    emit_preheader_hoists(*prev_ir_blk);
                }
            }
            clear_aliases();
            if (use_ir_cfg && cur_ir_blk && cur_ir_blk->start_pc == pc &&
                !(leaf.valid && pc == leaf.recurse_pc)) {
                state.load_from_ir_flow(cur_ir_blk->in_state);
            } else {
                clear_bb_state();
            }
        }
        a.bind(pc_labels[pc]);
        uint32_t insn = code[pc];
        uint8_t op = dec_op(insn);
        size_t next_pc = pc + 1;

        if (info.sd_at[pc] < 0) {
            prev_falls_through = false;
            prev_ir_blk = nullptr;
            pc = next_pc;
            continue;
        }
        int sd = info.sd_at[pc];
        const IrInst* cur_ir_inst = has_ir ? ir_fn.inst_at_pc(pc) : nullptr;
        active_ir_inst = cur_ir_inst;
        prev_ir_blk = cur_ir_blk;

        // Skip elided direct-call callee producers & Pass 3 dead instructions.
        // A skipped/dead instruction always falls through to next_pc!
        if (info.skip_op_at[pc] || (cur_ir_inst && cur_ir_inst->dead)) {
            prev_falls_through = true;
            pc = next_pc;
            continue;
        }
        prev_falls_through = (op != OP_JUMP && op != OP_TAIL_CALL && op != OP_RETURN);

        // Unified ARM64 Guard Prologue driven strictly by bytecode_ops.def (kOpMeta[op].guard).
        // Emitted BEFORE any peephole fusion or op-specific handler; never elided in SE mode.
        if (info.has_side_effect) {
            GuardKind gk = op_guard_kind(op);
            if (gk == GuardKind::Arith || gk == GuardKind::Core) {
                emit_rebound_guard_deopt(gk == GuardKind::Arith, pc, sd);
            }
        }

        // Peephole 1: fuse OP_NULLP [+ OP_NOT] + OP_JUMP_IF_FALSE/TRUE
        if (op == OP_NULLP) {
            size_t jpc = next_pc;
            bool neg = false;
            if (jpc < n && dec_op(code[jpc]) == OP_NOT && !is_jtarget[jpc]) {
                neg = true;
                ++jpc;
            }
            if (jpc < n && (dec_op(code[jpc]) == OP_JUMP_IF_FALSE || dec_op(code[jpc]) == OP_JUMP_IF_TRUE) &&
                !is_jtarget[jpc]) {
                Reg ra = read_slot(stack_slot(sd - 1), X15);
                materialize_stack_aliases(sd - 1);
                size_t tgt = static_cast<size_t>(static_cast<int32_t>(jpc + 1) + dec_s24(code[jpc]));
                bool jif = (dec_op(code[jpc]) == OP_JUMP_IF_FALSE);
                a.cmp_imm(ra, static_cast<uint16_t>(SCM_EOL.bits));
                Cond c = COND_EQ;
                if (neg) c = invert_cond(c);
                if (jif) c = invert_cond(c);
                a.b_cond(c, pc_labels[tgt]);
                invalidate_slot_type(stack_slot(sd - 1));
                pc = jpc + 1;
                continue;
            }
        }

        // Peephole 2: fuse <cmp> [+ OP_NOT] + OP_JUMP_IF_FALSE/TRUE (and tail OP_JUMP_IF_FALSE_KEEP -> OP_RETURN)
        if (op == OP_LT2 || op == OP_LE2 || op == OP_GT2 || op == OP_GE2 || op == OP_NUMEQ2 || op == OP_EQ ||
            (op == OP_PRIM_EQ && !eqv_has_generic)) {
            size_t jpc = next_pc;
            bool neg = false;
            if (!info.has_side_effect && jpc < n && dec_op(code[jpc]) == OP_NOT && !is_jtarget[jpc]) {
                neg = true;
                ++jpc;
            }
            if (jpc < n && !is_jtarget[jpc] &&
                (dec_op(code[jpc]) == OP_JUMP_IF_FALSE || dec_op(code[jpc]) == OP_JUMP_IF_TRUE ||
                 (!info.has_side_effect && dec_op(code[jpc]) == OP_JUMP_IF_FALSE_KEEP))) {
                uint8_t jop = dec_op(code[jpc]);
                size_t tgt = static_cast<size_t>(static_cast<int32_t>(jpc + 1) + dec_s24(code[jpc]));
                bool is_tail_jfk = (jop == OP_JUMP_IF_FALSE_KEEP);
                if (!is_tail_jfk || (tgt < n && dec_op(code[tgt]) == OP_RETURN)) {
                    int avs = stack_slot(sd - 2), bvs = stack_slot(sd - 1);
                    bool jif = (jop != OP_JUMP_IF_TRUE);
                    bool branch_on_false = (jif != neg);
                    size_t slow_cmp_si = SIZE_MAX;
                    if (op != OP_EQ && op != OP_PRIM_EQ) {
                        bool a_fix = is_known_a_type(avs, SlotType::Fixnum);
                        bool b_fix = is_known_b_type(bvs, SlotType::Fixnum);
                        if (info.has_side_effect && (!a_fix || !b_fix)) {
                            materialize_stack_aliases(sd);
                        } else {
                            materialize_stack_aliases(sd - 2);
                        }
                        int a_al = state.alias_of(avs), b_al = state.alias_of(bvs);
                        Reg ra = read_slot(avs, X15);
                        Reg rb = read_slot(bvs, X16);
                        if (!a_fix || !b_fix) {
                            if (!info.has_side_effect) used_bailout = true;
                            int32_t did = info.has_side_effect ? add_deopt_point(static_cast<uint32_t>(pc), static_cast<uint16_t>(sd), false) : -1;
                            if (is_tail_jfk) has_ret_false_lbl = true;
                            slow_cmp_si = slow_op_stubs.size();
                            Label* target_lbl = is_tail_jfk ? &ret_false_lbl : &pc_labels[tgt];
                            slow_op_stubs.push_back({Label{}, Label{}, SLOW_NUM_CMP,
                                                     SlowArg::slot(avs, a_al), SlowArg::slot(bvs, b_al),
                                                     SlowArg::imm_u64(static_cast<uint64_t>(op)),
                                                     branch_on_false ? SlowDst::branch_if_false(target_lbl)
                                                                     : SlowDst::branch_if_true(target_lbl),
                                                     nullptr, did});
                            if (!a_fix && !b_fix) {
                                a.and_reg(X17, ra, rb);
                                a.tbz(X17, 1, slow_op_stubs[slow_cmp_si].stub_lbl);
                            } else if (!a_fix) {
                                a.tbz(ra, 1, slow_op_stubs[slow_cmp_si].stub_lbl);
                            } else {
                                a.tbz(rb, 1, slow_op_stubs[slow_cmp_si].stub_lbl);
                            }
                        }
                        a.cmp_reg(ra, rb);
                    } else if (op == OP_EQ) {
                        materialize_stack_aliases(sd - 2);
                        Label& fail = info.has_side_effect ? add_deopt_stub(pc, sd) : bail_lbl();
                        Reg ra = read_slot(avs, X15);
                        Reg rb = read_slot(bvs, X16);
                        emit_eq_keyword_guard(ra, rb, fail);
                        a.cmp_reg(ra, rb);
                    } else {
                        materialize_stack_aliases(sd - 2);
                        Reg ra = read_slot(avs, X15);
                        Reg rb = read_slot(bvs, X16);
                        a.cmp_reg(ra, rb);
                    }
                    Cond c = (op == OP_LT2) ? COND_LT
                           : (op == OP_LE2) ? COND_LE
                           : (op == OP_GT2) ? COND_GT
                           : (op == OP_GE2) ? COND_GE
                           : COND_EQ;
                    if (neg) c = invert_cond(c);
                    if (jif) c = invert_cond(c);
                    if (is_tail_jfk) {
                        has_ret_false_lbl = true;
                        a.b_cond(c, ret_false_lbl);
                    } else {
                        a.b_cond(c, pc_labels[tgt]);
                    }
                    if (slow_cmp_si != SIZE_MAX) {
                        a.bind(slow_op_stubs[slow_cmp_si].cont_lbl);
                    }
                    invalidate_slot_type(avs);
                    invalidate_slot_type(bvs);
                    pc = jpc + 1;
                    continue;
                }
            }
        }

        // Peephole 2b: fuse OP_PAIRP + OP_JUMP_IF_FALSE (+ narrow origin local to Pair!)
        if (op == OP_PAIRP && next_pc < n && !is_jtarget[next_pc] &&
            dec_op(code[next_pc]) == OP_JUMP_IF_FALSE) {
            int avs = stack_slot(sd - 1);
            size_t tgt = static_cast<size_t>(static_cast<int32_t>(next_pc + 1) + dec_s24(code[next_pc]));
            Reg ra = read_slot(avs, X15);
            materialize_stack_aliases(sd - 1);
            if (!is_known_a_type(avs, SlotType::Pair)) {
                emit_check_heap_tag(ra, ObjTag::Pair, X16, pc_labels[tgt]);
            }
            mark_slot_and_origin(avs, SlotType::Pair);
            invalidate_slot_type(avs);
            pc = next_pc + 1;
            continue;
        }

        EmitOpResult r = emit_op_core(pc, next_pc, insn, sd, cur_ir_inst, cur_ir_blk);
        if (r == EmitOpResult::Unhandled) {
            r = emit_op_data(pc, next_pc, insn, sd, cur_ir_inst);
        }
        if (r != EmitOpResult::Handled) {
            return false;
        }
        pc = next_pc;
    }

    // 4. Shared Epilogue & Bailout Stubs
    clear_aliases();
    if (has_ret_false_lbl) {
        a.bind(ret_false_lbl);
        a.mov_imm64(X0, SCM_BOOL_F.bits);
        if (zero_frame) a.ret();
        else emit_epilogue();
    }
    if (!zero_frame) {
        a.bind(epilogue_ret_lbl);
        emit_epilogue();

        a.bind(bailout_frame_lbl);
        a.movz(X0, static_cast<uint16_t>(JIT_BAILOUT), 0);
        emit_epilogue();
    }

    a.bind(bailout_leaf_lbl);
    a.movz(X0, static_cast<uint16_t>(JIT_BAILOUT), 0);
    a.ret();

    // 4b. Cold Out-of-Line FP & Exact-Bignum Binary Op Stubs (emitted BEFORE scavenge_stubs so RealObj allocs register scavenges!)
    for (auto& fp : fp_binop_stubs) {
        if (fp.deopt_stub_idx < 0) used_bailout = true;
        a.bind(fp.stub_lbl);
        Label& fail_lbl = (fp.deopt_stub_idx >= 0) ? deopt_stubs[static_cast<size_t>(fp.deopt_stub_idx)].stub_lbl : bail_lbl();
        Reg ra = read_slot_snap(fp.a_vslot, fp.a_alias, X15);
        if (fp.op == OP_MUL2) {
            // Guile 1.8 / R5RS exact-zero rule: (* 0 1.0) => exact 0, (* 0 +inf.0) => +nan.0
            a.cmp_imm(ra, static_cast<uint16_t>(SCM::from_fixnum(0).bits));
            a.b_cond(COND_EQ, fp.overflow_lbl);
        }
        emit_load_double(ra, D0, fp.overflow_lbl);
        Reg rb = read_slot_snap(fp.b_vslot, fp.b_alias, X15);
        if (fp.op == OP_MUL2) {
            a.cmp_imm(rb, static_cast<uint16_t>(SCM::from_fixnum(0).bits));
            a.b_cond(COND_EQ, fp.overflow_lbl);
        }
        emit_load_double(rb, D16, fp.overflow_lbl);
        if (fp.op == OP_ADD2) a.fadd_d(D0, D0, D16);
        else if (fp.op == OP_SUB2) a.fsub_d(D0, D0, D16);
        else a.fmul_d(D0, D0, D16);
        emit_alloc_real_d0(fp.dst_vslot, fp.live_mask);
        a.b(fp.cont_lbl);

        // Exact Bignum / Fixnum-overflow slow path (keeps wrap-i64 & exact bignums in JIT!)
        a.bind(fp.overflow_lbl);
        auto read_shifted = [&](int vs, int al, Reg scratch) -> Reg {
            if (al >= 0) return static_cast<Reg>(al);
            if (slot_in_reg(vs)) return slot_reg(vs);
            a.ldr_off(scratch, SP, slot_off(vs) + static_cast<uint32_t>(SLOW_OP_CALLER_FRAME_BYTES));
            return scratch;
        };
        if (zero_frame) {
            emit_tramp_prologue(a, SLOW_OP_CALLER_FRAME_BYTES);
        } else {
            a.stp_pre(X29, X30, SP, -SLOW_OP_CALLER_FRAME_BYTES);
        }
        Reg sa = read_shifted(fp.a_vslot, fp.a_alias, X15);
        Reg sb = read_shifted(fp.b_vslot, fp.b_alias, X16);
        a.stp_off(sa, sb, SP, 16);
        a.movz(X15, static_cast<uint16_t>(fp.op), 0);
        a.movz_w(X17, static_cast<uint16_t>(SLOW_ARITH_BINOP), 0);
        a.stp_off(X15, X17, SP, 32);
        a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, slow_op_tramp)));
        a.blr(X16); // result in X15!
        a.ldp_post(X29, X30, SP, SLOW_OP_CALLER_FRAME_BYTES);
        a.cmp_imm(X15, static_cast<uint16_t>(JIT_DEOPT));
        a.b_cond(COND_EQ, fail_lbl);
        a.tbnz(X15, 0, exc_unwind_lbl());
        write_slot(fp.dst_vslot, X15);
        a.b(fp.cont_lbl);
    }

    // 4c. Cold Out-of-Line Side-Effect-Safe SlowOp Stubs (never restart after vector-set!)
    for (auto& st : slow_op_stubs) {
        const bool can_deopt = (st.kind != SLOW_STACK_OVERFLOW && st.kind != SLOW_MAKE_CLOSURE);
        // Structural invariant (#5): any side-effecting stub that can return JIT_DEOPT MUST carry deopt_id >= 0
        // so it always OSR-deopts accurately and NEVER replays side effects via bailout!
        assert(!info.has_side_effect || !can_deopt || st.deopt_id >= 0);
        if (!info.has_side_effect && st.deopt_id < 0 && can_deopt) {
            // Pure slow-ops without a deopt_id can return JIT_DEOPT/JIT_BAILOUT and unwind
            // via exc_unwind_lbl() to restart the caller; mark jit_can_bailout so side-effecting
            // callers never direct-tail-call this function without force_osr=true!
            used_bailout = true;
        }
        a.bind(st.stub_lbl);
        auto emit_slow_arg = [&](const SlowArg& arg, Reg scratch) -> Reg {
            switch (arg.kind) {
            case SlowArgKind::Unused:
                a.movz(scratch, 0, 0);
                return scratch;
            case SlowArgKind::ImmU64:
                a.mov_imm64(scratch, arg.imm);
                return scratch;
            case SlowArgKind::Lit64:
                a.ldr_lit(scratch, add_lit64(arg.imm));
                return scratch;
            case SlowArgKind::Slot:
                if (arg.alias >= 0) return static_cast<Reg>(arg.alias);
                if (slot_in_reg(arg.vslot)) return slot_reg(arg.vslot);
                a.ldr_off(scratch, SP, slot_off(arg.vslot) + static_cast<uint32_t>(SLOW_OP_CALLER_FRAME_BYTES));
                return scratch;
            }
            a.movz(scratch, 0, 0);
            return scratch;
        };
        if (zero_frame || st.kind == SLOW_STACK_OVERFLOW) {
            emit_tramp_prologue(a, SLOW_OP_CALLER_FRAME_BYTES);
        } else {
            a.stp_pre(X29, X30, SP, -SLOW_OP_CALLER_FRAME_BYTES);
        }
        if (st.fallback_var) {
            a.mov_imm64(X15, reinterpret_cast<uint64_t>(st.fallback_var));
            a.str_off(X15, X28, static_cast<uint32_t>(offsetof(JitCtx, fallback_var)));
        }
        Reg ra;
        if (st.kind == SLOW_DELIVER_SIGNALS && cluster_valid_ptr) {
            a.ldr_lit(X15, add_lit64(reinterpret_cast<uint64_t>(cluster_valid_ptr)));
            ra = X15;
        } else {
            ra = emit_slow_arg(st.a_arg, X15);
        }
        Reg rb = emit_slow_arg(st.b_arg, X16);
        a.stp_off(ra, rb, SP, 16);
        Reg rc = emit_slow_arg(st.c_arg, X15);
        a.movz_w(X17, static_cast<uint16_t>(st.kind), 0);
        a.stp_off(rc, X17, SP, 32);
        a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, slow_op_tramp)));
        a.blr(X16); // result in X15!
        a.ldp_post(X29, X30, SP, SLOW_OP_CALLER_FRAME_BYTES);
        if (st.kind == SLOW_STACK_OVERFLOW) {
            // Prologue stack overflow occurred before frame was pushed: unwind via leaf path!
            a.b(bailout_leaf_lbl);
        } else {
            if (st.deopt_id >= 0) {
                Label not_deopt_lbl;
                a.cmp_imm(X15, static_cast<uint16_t>(JIT_DEOPT));
                a.b_cond(COND_NE, not_deopt_lbl);
                // Side-exit OSR deopt: materialize exact live locals+stack & resume Bytecode VM!
                emit_call_deopt_tramp(st.deopt_id);
                a.bind(not_deopt_lbl);
            }
            a.tbnz(X15, 0, exc_unwind_lbl()); // exception pending -> unwind cleanly to jit_invoke!
            switch (st.dst.kind) {
            case SlowDstKind::Discard:
                break;
            case SlowDstKind::Slot:
                write_slot(st.dst.vslot, X15);
                break;
            case SlowDstKind::BranchIfFalse:
                a.cmp_imm(X15, static_cast<uint16_t>(SCM_BOOL_F.bits));
                a.b_cond(COND_EQ, *st.dst.branch_lbl);
                break;
            case SlowDstKind::BranchIfTrue:
                a.cmp_imm(X15, static_cast<uint16_t>(SCM_BOOL_F.bits));
                a.b_cond(COND_NE, *st.dst.branch_lbl);
                break;
            }
            a.b(st.cont_lbl);
        }
    }

    // 4e. Cold Out-of-Line Explicit Side-Exit Deopt Stubs (single-source-of-truth Bytecode VM resume!)
    for (auto& ds : deopt_stubs) {
        a.bind(ds.stub_lbl);
        for (auto [vs, al] : ds.saved_aliases) {
            if (slot_in_reg(vs)) a.mov(slot_reg(vs), static_cast<Reg>(al));
            else a.str_off(static_cast<Reg>(al), SP, slot_off(vs));
        }
        emit_call_deopt_tramp(ds.deopt_id);
    }

    // 5. Cold Out-of-Line Unified BumpArena Refill / GC Stubs
    for (auto& st : scavenge_stubs) {
        a.bind(st.stub_lbl);
        a.mov_imm32(X17, st.live_mask);
        a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, gc_refill_tramp)));
        if (zero_frame) {
            // Zero-Frame Mode did not save X30, so save/restore X30 around BLR!
            a.stp_pre(X29, X30, SP, -16);
            a.blr(X16);
            a.ldp_post(X29, X30, SP, 16);
        } else {
            a.blr(X16);
        }
        a.cbz(X26, exc_unwind_lbl());
        a.b(st.retry_lbl);
    }

    // 6. Cold Out-of-Line Indirect Call Resolve Stubs
    for (auto& st : icall_stubs) {
        if (st.deopt_stub_idx < 0) used_bailout = true;
        a.bind(st.stub_lbl);
        a.mov_imm32(X17, st.nargs);
        a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, resolve_tramp)));
        if (st.is_tail) {
            if (st.deopt_stub_idx >= 0) {
                // Side-effecting Frame-Mode indirect tail call: frame is still live (X30 saved)!
                a.blr(X16);
                a.cbz(X17, deopt_stubs[static_cast<size_t>(st.deopt_stub_idx)].stub_lbl);
                emit_restore_frame_only();
                a.br(X17);
            } else {
                // Pure tail call: frame already popped (or zero-frame): link FP + save X30 around resolve_tramp BLR, then BR X17!
                emit_tramp_prologue(a, 16);
                a.blr(X16);
                a.ldp_post(X29, X30, SP, 16);
                a.cbz(X17, bailout_leaf_lbl);
                a.br(X17);
            }
        } else {
            // Non-tail call (always in Frame Mode -> X30 already saved in our frame!)
            a.blr(X16);
            a.cbz(X17, st.deopt_stub_idx >= 0 ? deopt_stubs[static_cast<size_t>(st.deopt_stub_idx)].stub_lbl
                                              : bailout_frame_lbl);
            a.blr(X17);
            if (st.call_ret_did >= 0) {
                cluster->call_ret_sites.push_back(
                    {static_cast<uint32_t>(a.cur_pos()), static_cast<uint32_t>(st.call_ret_did), 0});
            }
            a.b(st.cont_lbl);
        }
    }

    // 7. 8-byte Aligned 64-bit Literal Pool (PC-relative LDR Xt, label)
    if (!literals.empty()) {
        if (a.cur_pos() & 1) a.nop();
        for (auto& lit : literals) {
            a.bind(lit.lbl);
            a.emit(static_cast<uint32_t>(lit.val & 0xFFFFFFFFULL));
            a.emit(static_cast<uint32_t>(lit.val >> 32));
        }
    }

    return !a.overflow;
}

bool jit_emit_cluster(Arm64Asm& a,
                      std::vector<ClusterMember>& members,
                      const std::unordered_map<BytecodeObj*, int>& cluster_map,
                      JitCluster* cluster,
                      bool& out_used_bailout) {
    out_used_bailout = false;
    for (size_t i = 0; i < members.size(); ++i) {
        members[i].start_word_off = a.cur_pos();
        Arm64FnEmitter em(a, members, static_cast<int>(i), cluster_map, cluster);
        if (!em.emit_function()) {
            return false;
        }
        members[i].end_word_off = a.cur_pos();
        if (em.used_bailout) out_used_bailout = true;
    }
    return !a.overflow;
}

} // namespace guile::jit

#endif
