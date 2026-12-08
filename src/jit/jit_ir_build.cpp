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

#include "jit_internal.hpp"
#include "jit_ir.hpp"

#if defined(__aarch64__) && defined(__APPLE__)

#include <algorithm>

namespace guile::jit {

// All CFG/stack-effect queries derive directly from bytecode_ops.def (zero duplicated opcode switches!).
static inline bool is_block_terminator(uint8_t op) noexcept {
    return op_flow_kind(op) != FlowKind::Next;
}

static inline bool has_fallthrough(uint8_t op) noexcept {
    FlowKind f = op_flow_kind(op);
    return f == FlowKind::Next || f == FlowKind::CondBranch;
}

static inline bool get_branch_target(const std::vector<uint32_t>& code, size_t pc, uint8_t op,
                                     size_t next_pc, int64_t& out_tgt) noexcept {
    if (!op_is_branch(op)) return false;
    out_tgt = static_cast<int64_t>(next_pc) + static_cast<int64_t>(dec_s24(code[pc]));
    return true;
}

static inline int16_t compute_sd_after(const IrInst& inst, const PrepassInfo& prepass) noexcept {
    if (inst.skip_op) return inst.sd_before;
    const auto& meta = get_op_meta(inst.op);
    if (!meta.jit_eligible) return static_cast<int16_t>(-1);
    int16_t sd = inst.sd_before;
    if (meta.pop >= 0 && meta.push >= 0) {
        return static_cast<int16_t>(sd - meta.pop + meta.push);
    }
    if (inst.op == OP_JUMP_IF_FALSE_KEEP || inst.op == OP_JUMP_IF_TRUE_KEEP) {
        return static_cast<int16_t>(sd - 1);
    }
    if (inst.op == OP_CALL || inst.op == OP_TAIL_CALL) {
        int na = static_cast<int>(dec_call_argc(inst.word0).v);
        bool skip_callee = (inst.bc_pc < prepass.call_at.size()) && prepass.call_at[inst.bc_pc].skip_callee_slot;
        int popped = na + (skip_callee ? 0 : 1);
        return (inst.op == OP_TAIL_CALL) ? static_cast<int16_t>(0) : static_cast<int16_t>(sd - popped + 1);
    }
    return static_cast<int16_t>(-1);
}

bool build_ir(BytecodeObj* bc, const PrepassInfo& prepass, int num_locals, int stack_base_slot, IrFunc& out) {
    out = IrFunc{};
    if (!bc || !prepass.ok || bc->code.empty()) return false;
    if (num_locals < 0 || stack_base_slot < num_locals || prepass.max_sd < 0) return false;

    const auto& code = bc->code;
    const size_t n = code.size();
    out.bc = bc;
    out.prepass = &prepass;
    out.num_locals = num_locals;
    out.stack_base_slot = stack_base_slot;
    out.total_slots = stack_base_slot + prepass.max_sd;
    out.pc_to_bb.assign(n, -1);
    out.pc_to_inst_idx.assign(n, -1);

    // 1. Identify basic block leaders across reachable instructions (100% single-word 32-bit ISA)
    std::vector<uint8_t> is_leader(n, 0);
    if (prepass.sd_at.size() < n || prepass.sd_at[0] < 0) return false;
    is_leader[0] = 1;

    for (size_t pc = 0; pc < n; ++pc) {
        if (prepass.sd_at[pc] < 0) continue;
        uint8_t op = dec_op(code[pc]);
        size_t next_pc = pc + 1u;
        int64_t tgt = -1;
        if (get_branch_target(code, pc, op, next_pc, tgt)) {
            if (tgt < 0 || static_cast<size_t>(tgt) >= n || prepass.sd_at[static_cast<size_t>(tgt)] < 0) return false;
            is_leader[static_cast<size_t>(tgt)] = 1;
        }
        if (is_block_terminator(op) && next_pc < n && prepass.sd_at[next_pc] >= 0) {
            is_leader[next_pc] = 1;
        }
    }

    // 2. Partition reachable bytecode into ordered basic blocks
    for (size_t pc = 0; pc < n; ) {
        if (prepass.sd_at[pc] < 0) {
            ++pc;
            continue;
        }
        IrBlock blk;
        blk.id = static_cast<int32_t>(out.blocks.size());
        blk.start_pc = static_cast<uint32_t>(pc);
        blk.entry_sd = static_cast<int16_t>(prepass.sd_at[pc]);
        blk.in_state.init(static_cast<size_t>(out.total_slots));
        blk.in_state.reachable = true;
        blk.out_state.init(static_cast<size_t>(out.total_slots));

        while (pc < n && prepass.sd_at[pc] >= 0) {
            if (pc != blk.start_pc && is_leader[pc]) break;
            uint8_t op = dec_op(code[pc]);
            size_t next_pc = pc + 1u;

            IrInst inst;
            inst.bc_pc = static_cast<uint32_t>(pc);
            inst.word0 = code[pc];
            inst.op = op;
            inst.skip_op = (pc < prepass.skip_op_at.size()) && prepass.skip_op_at[pc];
            if (prepass.sd_at[pc] > INT16_MAX) return false;
            inst.sd_before = static_cast<int16_t>(prepass.sd_at[pc]);
            inst.sd_after = compute_sd_after(inst, prepass);
            if (inst.sd_after < 0 || inst.sd_after > prepass.max_sd) return false;
            inst.deopt.bc_pc = static_cast<uint32_t>(pc);
            inst.deopt.sd = static_cast<uint16_t>(inst.sd_before);

            out.pc_to_bb[pc] = blk.id;
            out.pc_to_inst_idx[pc] = static_cast<int32_t>(blk.insts.size());
            blk.insts.push_back(inst);
            blk.exit_sd = inst.sd_after;
            blk.end_pc = static_cast<uint32_t>(next_pc);
            pc = next_pc;
            if (is_block_terminator(op)) break;
        }
        if (blk.insts.empty()) return false;
        out.blocks.push_back(std::move(blk));
    }

    if (out.blocks.empty() || out.pc_to_bb[0] != 0) return false;

    // 3. Connect CFG edges (succs / preds)
    auto add_edge = [&](int32_t from_bb, int32_t to_bb) {
        auto& succs = out.blocks[static_cast<size_t>(from_bb)].succs;
        if (std::find(succs.begin(), succs.end(), to_bb) == succs.end()) {
            succs.push_back(to_bb);
            out.blocks[static_cast<size_t>(to_bb)].preds.push_back(from_bb);
        }
    };

    for (size_t bi = 0; bi < out.blocks.size(); ++bi) {
        const auto& blk = out.blocks[bi];
        const auto& last = blk.insts.back();
        size_t next_pc = blk.end_pc;
        if (has_fallthrough(last.op) && next_pc < n && out.pc_to_bb[next_pc] >= 0) {
            add_edge(static_cast<int32_t>(bi), out.pc_to_bb[next_pc]);
        }
        int64_t tgt = -1;
        if (get_branch_target(code, last.bc_pc, last.op, next_pc, tgt)) {
            if (tgt < 0 || static_cast<size_t>(tgt) >= n) return false;
            int32_t tgt_bb = out.pc_to_bb[static_cast<size_t>(tgt)];
            if (tgt_bb < 0) return false;
            add_edge(static_cast<int32_t>(bi), tgt_bb);
        }
    }

    out.stage = IrPassStage::Raw;
    out.valid = true;
    return true;
}

} // namespace guile::jit

#endif // defined(__aarch64__) && defined(__APPLE__)
