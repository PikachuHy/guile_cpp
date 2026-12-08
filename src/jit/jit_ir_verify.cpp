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

// Pass 4: Formal IR Verifier
//   Verifies all 5 invariants before ARM64 code emission:
//     1. CFG well-formedness (entry block 0, ordered non-overlapping PC ranges, dual preds/succs)
//     2. Stack-depth & slot-index bounds across every instruction & CFG edge
//     3. Guard & type-elision soundness (no elision without proven dominating/entry fact)
//     4. LICM invariance safety (hoisted guards/loads strictly invariant & safe wrt loop body)
//     5. DeoptState completeness (valid bc_pc & sd on every instruction)

#include "jit_internal.hpp"
#include "jit_ir.hpp"

#if defined(__aarch64__) && defined(__APPLE__)

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace guile::jit {

static inline bool verify_fail(std::string* err_out, const std::string& msg) {
    if (err_out) *err_out = msg;
    return false;
}

bool verify_ir(const IrFunc& fn, std::string* err_out) {
    if (!fn.valid || !fn.bc || !fn.prepass) {
        return verify_fail(err_out, "IrFunc is invalid or missing BytecodeObj/PrepassInfo");
    }
    const size_t code_sz = fn.bc->code.size();
    const size_t nbb = fn.blocks.size();
    if (code_sz == 0) {
        return verify_fail(err_out, "IrFunc has empty bytecode");
    }
    if (nbb == 0) {
        return verify_fail(err_out, "IrFunc has zero basic blocks");
    }
    if (fn.num_locals < 0 || fn.stack_base_slot < fn.num_locals || fn.total_slots < fn.stack_base_slot ||
        fn.num_licm_slots < 0) {
        return verify_fail(err_out, "Invalid slot layout bounds in IrFunc");
    }
    if (fn.pc_to_bb.size() != code_sz || fn.pc_to_inst_idx.size() != code_sz) {
        return verify_fail(err_out, "pc_to_bb / pc_to_inst_idx size mismatch");
    }
    if (fn.pc_to_bb[0] != 0 || fn.pc_to_inst_idx[0] != 0 ||
        fn.blocks[0].start_pc != 0 || fn.blocks[0].entry_sd != 0) {
        return verify_fail(err_out, "Entry block 0 invariant violated (start_pc/entry_sd/pc_to_bb)");
    }
    // Validate reverse pc_to_bb / pc_to_inst_idx mappings for every PC
    for (size_t pc = 0; pc < code_sz; ++pc) {
        int32_t bb = fn.pc_to_bb[pc];
        int32_t ii = fn.pc_to_inst_idx[pc];
        if (bb < 0) {
            if (ii != -1) return verify_fail(err_out, "pc_to_inst_idx set for unmapped pc=" + std::to_string(pc));
            continue;
        }
        if (static_cast<size_t>(bb) >= nbb || ii < 0 ||
            static_cast<size_t>(ii) >= fn.blocks[static_cast<size_t>(bb)].insts.size() ||
            fn.blocks[static_cast<size_t>(bb)].insts[static_cast<size_t>(ii)].bc_pc != pc) {
            return verify_fail(err_out, "Corrupt reverse pc_to_bb / pc_to_inst_idx at pc=" + std::to_string(pc));
        }
    }
    // Entry block 0 must never start with pre-assumed guards or typed/const slots
    if (fn.stage >= IrPassStage::Typed) {
        const IrFlowState& e0 = fn.blocks[0].in_state;
        if (e0.cluster_checked) {
            return verify_fail(err_out, "Entry block 0 in_state illegally assumes guards");
        }
        if (e0.slot_type.size() != static_cast<size_t>(fn.total_slots)) {
            return verify_fail(err_out, "Entry block 0 in_state slot_type size mismatch");
        }
        for (size_t i = 0; i < e0.slot_type.size(); ++i) {
            if (e0.slot_type[i] != IrType::Unknown || e0.slot_const_known[i] != 0) {
                return verify_fail(err_out, "Entry block 0 in_state illegally assumes slot type/const");
            }
        }
    }

    auto is_terminator_op = [](uint8_t op) noexcept -> bool {
        return op_flow_kind(op) != FlowKind::Next;
    };
    auto is_valid_const_fold_imm = [](uint64_t bits) noexcept -> bool {
        SCM s(bits);
        return s.is_fixnum() || s.is_char() || s.is_bool() || s.is_null() || s.is_eof() || s.is_unspecified();
    };

    // 1. CFG well-formedness & PC monotonicity
    uint32_t prev_end = 0;
    for (size_t bi = 0; bi < nbb; ++bi) {
        const IrBlock& blk = fn.blocks[bi];
        if (blk.id != static_cast<int32_t>(bi)) {
            return verify_fail(err_out, "Block id mismatch at block " + std::to_string(bi));
        }
        if (blk.insts.empty()) {
            return verify_fail(err_out, "Empty basic block " + std::to_string(bi));
        }
        if (blk.start_pc < prev_end || blk.end_pc <= blk.start_pc || blk.end_pc > code_sz) {
            return verify_fail(err_out, "Invalid or overlapping PC range in block " + std::to_string(bi));
        }
        prev_end = blk.end_pc;

        // Verify succs <-> preds duality & uniqueness
        for (size_t si = 0; si < blk.succs.size(); ++si) {
            int32_t s = blk.succs[si];
            if (s < 0 || static_cast<size_t>(s) >= nbb) {
                return verify_fail(err_out, "Out-of-bounds successor in block " + std::to_string(bi));
            }
            for (size_t sj = si + 1; sj < blk.succs.size(); ++sj) {
                if (blk.succs[sj] == s) {
                    return verify_fail(err_out, "Duplicate successor edge in block " + std::to_string(bi));
                }
            }
            const auto& spreds = fn.blocks[static_cast<size_t>(s)].preds;
            if (std::find(spreds.begin(), spreds.end(), blk.id) == spreds.end()) {
                return verify_fail(err_out, "Missing reverse pred edge " + std::to_string(bi) + " -> " + std::to_string(s));
            }
        }
        for (size_t pi = 0; pi < blk.preds.size(); ++pi) {
            int32_t p = blk.preds[pi];
            if (p < 0 || static_cast<size_t>(p) >= nbb) {
                return verify_fail(err_out, "Out-of-bounds predecessor in block " + std::to_string(bi));
            }
            for (size_t pj = pi + 1; pj < blk.preds.size(); ++pj) {
                if (blk.preds[pj] == p) {
                    return verify_fail(err_out, "Duplicate predecessor edge in block " + std::to_string(bi));
                }
            }
            const auto& psuccs = fn.blocks[static_cast<size_t>(p)].succs;
            if (std::find(psuccs.begin(), psuccs.end(), blk.id) == psuccs.end()) {
                return verify_fail(err_out, "Missing forward succ edge " + std::to_string(p) + " -> " + std::to_string(bi));
            }
        }
        if (fn.stage >= IrPassStage::LicmDone && blk.idom != -1) {
            if (blk.idom < 0 || static_cast<size_t>(blk.idom) >= nbb) {
                return verify_fail(err_out, "Out-of-bounds idom in block " + std::to_string(bi));
            }
        }

        // 2 & 5. Per-instruction stack depth, slot bounds, and DeoptState consistency
        int16_t expected_sd = blk.entry_sd;
        uint32_t expected_pc = blk.start_pc;
        int32_t dead_sd_delta = 0;
        for (size_t ii = 0; ii < blk.insts.size(); ++ii) {
            const IrInst& inst = blk.insts[ii];
            if (inst.bc_pc != expected_pc || inst.bc_pc < blk.start_pc || inst.bc_pc >= blk.end_pc) {
                return verify_fail(err_out, "Instruction bc_pc stride/range mismatch at bb=" + std::to_string(bi));
            }
            if (!op_jit_eligible(inst.op) ||
                inst.word0 != fn.bc->code[inst.bc_pc] ||
                inst.op != dec_op(inst.word0)) {
                return verify_fail(err_out, "Instruction bytecode mismatch or ineligible op at pc=" + std::to_string(inst.bc_pc));
            }
            if (ii + 1 < blk.insts.size() && is_terminator_op(inst.op)) {
                return verify_fail(err_out, "Mid-block terminator at pc=" + std::to_string(inst.bc_pc));
            }
            expected_pc = inst.bc_pc + 1u;
            if (fn.pc_to_bb[inst.bc_pc] != blk.id || fn.pc_to_inst_idx[inst.bc_pc] != static_cast<int32_t>(ii)) {
                return verify_fail(err_out, "pc_to_bb / pc_to_inst_idx map inconsistent at pc=" + std::to_string(inst.bc_pc));
            }
            if (inst.sd_before != expected_sd) {
                std::ostringstream oss;
                oss << "Stack depth mismatch at bb=" << bi << " pc=" << inst.bc_pc
                    << " expected=" << expected_sd << " got=" << inst.sd_before;
                return verify_fail(err_out, oss.str());
            }
            if (inst.sd_before < 0 || fn.stack_base_slot + inst.sd_before > fn.total_slots) {
                return verify_fail(err_out, "Stack slot overflow before pc=" + std::to_string(inst.bc_pc));
            }
            if (inst.sd_after < 0 || fn.stack_base_slot + inst.sd_after > fn.total_slots) {
                return verify_fail(err_out, "Stack slot overflow after pc=" + std::to_string(inst.bc_pc));
            }
            // Exhaustive OperandKind-driven operand bounds checking
            switch (op_operand_kind(inst.op)) {
            case OperandKind::LocalIdx:
                if (static_cast<int>(inst.local_slot().v) >= fn.num_locals) {
                    return verify_fail(err_out, "Local slot out of range at pc=" + std::to_string(inst.bc_pc));
                }
                break;
            case OperandKind::UpvalIdx:
                if (inst.upval_idx().v >= fn.bc->num_upvals) {
                    return verify_fail(err_out, "Upval index out of range at pc=" + std::to_string(inst.bc_pc));
                }
                break;
            case OperandKind::GlobalIdx:
                if (inst.global_idx().v >= fn.bc->globals.size()) {
                    return verify_fail(err_out, "Global index out of range at pc=" + std::to_string(inst.bc_pc));
                }
                break;
            case OperandKind::ConstIdx:
                if (inst.const_idx().v >= fn.bc->consts.size()) {
                    return verify_fail(err_out, "Const index out of range at pc=" + std::to_string(inst.bc_pc));
                }
                if (inst.op == OP_MAKE_CLOSURE) {
                    SCM cbc = fn.bc->consts[inst.const_idx().v];
                    if (!is_bytecode(cbc) || as_obj<BytecodeObj>(cbc)->num_upvals > JIT_MAX_UPVALS) {
                        return verify_fail(err_out, "OP_MAKE_CLOSURE invalid child bytecode at pc=" + std::to_string(inst.bc_pc));
                    }
                }
                break;
            default:
                break;
            }
            if (inst.op == OP_CLEAR_LOCALS) {
                uint8_t cnt = dec_a(inst.word0);
                uint16_t start = dec_b(inst.word0);
                if (static_cast<int>(start) + static_cast<int>(cnt) > fn.num_locals) {
                    return verify_fail(err_out, "OP_CLEAR_LOCALS range out of bounds at pc=" + std::to_string(inst.bc_pc));
                }
            } else if (inst.op == OP_CALL || inst.op == OP_TAIL_CALL) {
                if (inst.bc_pc >= fn.prepass->call_at.size()) {
                    return verify_fail(err_out, "Call pc out of prepass->call_at bounds at pc=" + std::to_string(inst.bc_pc));
                }
            }

            // DeoptState completeness
            if (inst.deopt.bc_pc != inst.bc_pc || static_cast<int16_t>(inst.deopt.sd) != inst.sd_before) {
                return verify_fail(err_out, "DeoptState mismatch at pc=" + std::to_string(inst.bc_pc));
            }

            // Skip-op invariant: must come from prepass fused-jump skip_op_at and carry no opt annotations
            if (inst.skip_op) {
                if (inst.bc_pc >= fn.prepass->skip_op_at.size() || !fn.prepass->skip_op_at[inst.bc_pc]) {
                    return verify_fail(err_out, "skip_op set without prepass skip_op_at at pc=" + std::to_string(inst.bc_pc));
                }
                if (inst.sd_after != inst.sd_before) {
                    return verify_fail(err_out, "skip_op has non-zero stack delta at pc=" + std::to_string(inst.bc_pc));
                }
                if (inst.dead || inst.const_fold_valid ||
                    inst.elide_cluster_guard || inst.elide_a_type_check || inst.elide_b_type_check ||
                    inst.licm_hoist_slot >= 0) {
                    return verify_fail(err_out, "skip_op carries illegal opt annotations at pc=" + std::to_string(inst.bc_pc));
                }
            }

            // Dead instruction safety: strict whitelist (pure stack producers + OP_POP only, never side-effecting/control-flow)
            if (inst.dead) {
                if (op_has_side_effect(static_cast<Op>(inst.op)) ||
                    (!is_pure_producer_for_dce(inst.op) && inst.op != OP_POP)) {
                    return verify_fail(err_out, "Illegal DCE on non-whitelisted/side-effecting op at pc=" + std::to_string(inst.bc_pc));
                }
                if (inst.const_fold_valid || inst.licm_hoist_slot >= 0 ||
                    inst.elide_cluster_guard ||
                    inst.elide_a_type_check || inst.elide_b_type_check) {
                    return verify_fail(err_out, "Dead instruction carries illegal opt annotations at pc=" + std::to_string(inst.bc_pc));
                }
                dead_sd_delta += static_cast<int32_t>(inst.sd_after) - static_cast<int32_t>(inst.sd_before);
                if (dead_sd_delta < 0) {
                    return verify_fail(err_out, "Negative dead instruction stack delta at pc=" + std::to_string(inst.bc_pc));
                }
            } else if (!inst.skip_op && dead_sd_delta != 0) {
                return verify_fail(err_out, "Unbalanced dead instruction delta before live op at pc=" + std::to_string(inst.bc_pc));
            }

            // Cluster-guard elision whitelist (arith/core guards are NEVER elided)
            if (inst.elide_cluster_guard && !can_elide_cluster_guard(fn, inst)) {
                return verify_fail(err_out, "elide_cluster_guard set on unguarded/invalid op at pc=" + std::to_string(inst.bc_pc));
            }
            // Type-elision soundness: if elide_a/b_type_check is set, known type must NOT be Unknown!
            if (inst.elide_a_type_check && inst.a_known_type == IrType::Unknown) {
                return verify_fail(err_out, "elide_a_type_check set with Unknown type at pc=" + std::to_string(inst.bc_pc));
            }
            if (inst.elide_b_type_check && inst.b_known_type == IrType::Unknown) {
                return verify_fail(err_out, "elide_b_type_check set with Unknown type at pc=" + std::to_string(inst.bc_pc));
            }
            if (inst.const_fold_valid) {
                if (inst.op != OP_LOCAL_REF) {
                    return verify_fail(err_out, "const_fold_valid set on non-LOCAL_REF op at pc=" + std::to_string(inst.bc_pc));
                }
                if (!is_valid_const_fold_imm(inst.const_fold_bits)) {
                    return verify_fail(err_out, "const_fold_valid carries unrooted heap SCM or invalid sentinel at pc=" + std::to_string(inst.bc_pc));
                }
            }
            if (inst.licm_hoist_slot >= 0) {
                if (inst.licm_hoist_slot >= fn.num_licm_slots) {
                    return verify_fail(err_out, "licm_hoist_slot out of range at pc=" + std::to_string(inst.bc_pc));
                }
                if (inst.op != OP_GLOBAL_REF && inst.op != OP_UPVAL_REF && inst.op != OP_UPVAL_BOX_REF) {
                    return verify_fail(err_out, "licm_hoist_slot set on non-hoistable op at pc=" + std::to_string(inst.bc_pc));
                }
            }

            expected_sd = inst.sd_after;
        }

        if (expected_pc != blk.end_pc) {
            return verify_fail(err_out, "Block end_pc does not match final instruction stride at bb=" + std::to_string(bi));
        }

        if (dead_sd_delta != 0) {
            return verify_fail(err_out, "Unbalanced dead instruction stack delta at bb=" + std::to_string(bi));
        }
        if (blk.exit_sd != expected_sd) {
            return verify_fail(err_out, "Block exit_sd mismatch at bb=" + std::to_string(bi));
        }

        // Verify stack-depth compatibility on every outgoing CFG edge
        const IrInst& last = blk.insts.back();
        for (size_t si = 0; si < blk.succs.size(); ++si) {
            int32_t s = blk.succs[si];
            int16_t edge_sd = blk.exit_sd;
            // OP_JUMP_IF_*_KEEP keeps TOS on the taken branch edge (sd_before) and pops on fallthrough (sd_before - 1)
            if ((last.op == OP_JUMP_IF_FALSE_KEEP || last.op == OP_JUMP_IF_TRUE_KEEP) &&
                fn.blocks[static_cast<size_t>(s)].start_pc != blk.end_pc) {
                edge_sd = last.sd_before;
            }
            if (fn.blocks[static_cast<size_t>(s)].entry_sd != edge_sd) {
                std::ostringstream oss;
                oss << "CFG edge stack depth mismatch bb=" << bi << " -> bb=" << s
                    << " edge_sd=" << edge_sd << " target_entry_sd=" << fn.blocks[static_cast<size_t>(s)].entry_sd;
                return verify_fail(err_out, oss.str());
            }
        }
    }

    // 4. LICM Invariance Safety: verify every hoisted item in every preheader and cross-check consumers
    std::vector<const IrHoistItem*> hoist_by_slot(static_cast<size_t>(std::max(0, fn.num_licm_slots)), nullptr);
    std::vector<const IrLoop*> hoist_loop_by_slot(static_cast<size_t>(std::max(0, fn.num_licm_slots)), nullptr);
    for (size_t bi = 0; bi < nbb; ++bi) {
        const IrBlock& blk = fn.blocks[bi];
        if (blk.preheader_hoists.empty()) continue;
        if (blk.insts.empty() || !is_valid_preheader_terminator(blk.insts.back().op)) {
            return verify_fail(err_out, "LICM attached preheader_hoists to conditional/non-fallthrough preheader bb=" +
                               std::to_string(bi));
        }
        for (const IrHoistItem& h : blk.preheader_hoists) {
            const IrLoop* matched_loop = nullptr;
            for (const IrLoop& lp : fn.loops) {
                if (lp.preheader_bb == static_cast<int32_t>(bi) && lp.header_bb == h.loop_header_bb) {
                    matched_loop = &lp;
                    break;
                }
            }
            if (!matched_loop) {
                return verify_fail(err_out, "Orphan preheader_hoists entry with no matching IrLoop at bb=" +
                                   std::to_string(bi));
            }
        }
    }
    for (const IrLoop& loop : fn.loops) {
        if (loop.header_bb < 0 || static_cast<size_t>(loop.header_bb) >= nbb) {
            return verify_fail(err_out, "Invalid loop header_bb in IrLoop");
        }
        if (loop.block_set.size() != nbb || !loop.block_set[static_cast<size_t>(loop.header_bb)]) {
            return verify_fail(err_out, "Invalid loop block_set in IrLoop");
        }
        if (loop.written_locals.size() != static_cast<size_t>(fn.num_locals)) {
            return verify_fail(err_out, "Invalid loop written_locals size in IrLoop");
        }
        if (loop.preheader_bb < 0) continue;
        if (static_cast<size_t>(loop.preheader_bb) >= nbb) {
            return verify_fail(err_out, "Invalid loop preheader_bb in IrLoop");
        }
        const IrBlock& ph = fn.blocks[static_cast<size_t>(loop.preheader_bb)];
        const IrBlock& hdr = fn.blocks[static_cast<size_t>(loop.header_bb)];
        if (!ph.preheader_hoists.empty()) {
            if (ph.succs.size() != 1 || ph.succs[0] != loop.header_bb ||
                loop.block_set[static_cast<size_t>(loop.preheader_bb)]) {
                return verify_fail(err_out, "LICM preheader does not exclusively target loop header or lies inside loop");
            }
            // Verify preheader uniqueness / dominance: every other pred of header must lie inside loop.block_set!
            for (int32_t hp : hdr.preds) {
                if (hp != loop.preheader_bb && !loop.block_set[static_cast<size_t>(hp)]) {
                    return verify_fail(err_out, "LICM preheader does not uniquely dominate loop header");
                }
            }
        }
        for (const IrHoistItem& h : ph.preheader_hoists) {
            if (h.loop_header_bb != loop.header_bb) continue;
            if (h.deopt_pc != hdr.start_pc || static_cast<int16_t>(h.deopt_sd) != hdr.entry_sd) {
                return verify_fail(err_out, "LICM hoist deopt_pc/deopt_sd does not match loop header");
            }
            switch (h.kind) {
            case IrHoistKind::GuardClusterValid:
                if (loop.can_invalidate_cluster) {
                    return verify_fail(err_out, "LICM hoisted cluster guard over loop that can invalidate cluster");
                }
                break;
            case IrHoistKind::GuardSlotType:
                if (h.vslot < 0 || h.vslot >= fn.num_locals) {
                    return verify_fail(err_out, "LICM hoisted GuardSlotType on non-local slot");
                }
                if (!is_hoistable_slot_type(h.req_type)) {
                    return verify_fail(err_out, "LICM hoisted GuardSlotType with non-hoistable req_type");
                }
                if (loop.written_locals[static_cast<size_t>(h.vslot)]) {
                    return verify_fail(err_out, "LICM hoisted GuardSlotType on loop-variant local");
                }
                break;
            case IrHoistKind::InvariantGlobalLoad:
                if (loop.can_mutate_globals || loop.can_invalidate_cluster || loop.has_call) {
                    return verify_fail(err_out, "LICM hoisted global load over loop with global mutation/invalidation/call");
                }
                if (h.hoist_slot < 0 || h.hoist_slot >= fn.num_licm_slots || !h.var_ptr) {
                    return verify_fail(err_out, "LICM InvariantGlobalLoad has invalid hoist_slot or null var_ptr");
                }
                if (h.index >= fn.bc->globals.size() || !is_variable(fn.bc->globals[h.index]) ||
                    as_obj<VariableObj>(fn.bc->globals[h.index]) != h.var_ptr) {
                    return verify_fail(err_out, "LICM InvariantGlobalLoad var_ptr/index mismatch with bc->globals");
                }
                if (hoist_by_slot[static_cast<size_t>(h.hoist_slot)] != nullptr) {
                    return verify_fail(err_out, "Duplicate LICM hoist_slot assignment");
                }
                hoist_by_slot[static_cast<size_t>(h.hoist_slot)] = &h;
                hoist_loop_by_slot[static_cast<size_t>(h.hoist_slot)] = &loop;
                break;
            case IrHoistKind::InvariantUpvalLoad:
                if (loop.can_mutate_upvals || loop.has_call) {
                    return verify_fail(err_out, "LICM hoisted upval load over loop with upval mutation/call");
                }
                if (h.hoist_slot < 0 || h.hoist_slot >= fn.num_licm_slots || h.index >= fn.bc->num_upvals) {
                    return verify_fail(err_out, "LICM InvariantUpvalLoad has invalid hoist_slot or upval index");
                }
                if (hoist_by_slot[static_cast<size_t>(h.hoist_slot)] != nullptr) {
                    return verify_fail(err_out, "Duplicate LICM hoist_slot assignment");
                }
                hoist_by_slot[static_cast<size_t>(h.hoist_slot)] = &h;
                hoist_loop_by_slot[static_cast<size_t>(h.hoist_slot)] = &loop;
                break;
            default:
                return verify_fail(err_out, "Unknown IrHoistKind in preheader_hoists");
            }
        }
    }

    // Cross-check every licm_hoist_slot consumer instruction against its preheader hoist descriptor!
    if (fn.num_licm_slots > 0) {
        for (const IrBlock& blk : fn.blocks) {
            for (const IrInst& inst : blk.insts) {
                if (inst.licm_hoist_slot < 0) continue;
                const IrHoistItem* hi = hoist_by_slot[static_cast<size_t>(inst.licm_hoist_slot)];
                const IrLoop* hlp = hoist_loop_by_slot[static_cast<size_t>(inst.licm_hoist_slot)];
                if (!hi || !hlp) {
                    return verify_fail(err_out, "licm_hoist_slot has no matching preheader hoist at pc=" + std::to_string(inst.bc_pc));
                }
                if (std::find(hlp->blocks.begin(), hlp->blocks.end(), blk.id) == hlp->blocks.end()) {
                    return verify_fail(err_out, "licm_hoist_slot consumed outside hoisted loop at pc=" + std::to_string(inst.bc_pc));
                }
                if (inst.op == OP_GLOBAL_REF) {
                    uint32_t idx = inst.global_idx().v;
                    if (hi->kind != IrHoistKind::InvariantGlobalLoad || hi->index != idx ||
                        idx >= fn.bc->globals.size() || !is_variable(fn.bc->globals[idx]) ||
                        as_obj<VariableObj>(fn.bc->globals[idx]) != hi->var_ptr) {
                        return verify_fail(err_out, "LICM global hoist consumer mismatch at pc=" + std::to_string(inst.bc_pc));
                    }
                } else if (inst.op == OP_UPVAL_REF) {
                    uint32_t idx = inst.upval_idx().v;
                    if (hi->kind != IrHoistKind::InvariantUpvalLoad || hi->is_box || hi->index != idx) {
                        return verify_fail(err_out, "LICM upval hoist consumer mismatch at pc=" + std::to_string(inst.bc_pc));
                    }
                } else if (inst.op == OP_UPVAL_BOX_REF) {
                    uint32_t idx = inst.upval_idx().v;
                    if (hi->kind != IrHoistKind::InvariantUpvalLoad || !hi->is_box || hi->index != idx) {
                        return verify_fail(err_out, "LICM upval-box hoist consumer mismatch at pc=" + std::to_string(inst.bc_pc));
                    }
                }
            }
        }
    }

    return true;
}

} // namespace guile::jit

#endif // defined(__aarch64__) && defined(__APPLE__)
