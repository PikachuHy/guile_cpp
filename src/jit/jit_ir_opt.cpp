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

// Pass 3: Copy/Constant Propagation, Peephole Dead-Code Elimination & IR Opt Driver

#include "jit_internal.hpp"
#include "jit_ir.hpp"

#if defined(__aarch64__) && defined(__APPLE__)

#include <algorithm>
#include <cstdio>

namespace guile::jit {

// ============================================================================
// Pass 3: Copy/Constant Propagation & Peephole DCE
// ============================================================================
void run_pass_copy_dce(IrFunc& fn) {
    if (!fn.valid || !fn.prepass || fn.blocks.empty()) return;

    fn.stats.dead_insts_elided = 0;

    // Reset all Pass 3 per-instruction annotations for strict idempotency.
    for (IrBlock& blk : fn.blocks) {
        for (IrInst& inst : blk.insts) {
            inst.dead = false;
            inst.const_fold_valid = false;
            inst.const_fold_bits = 0;
        }
    }

    for (IrBlock& blk : fn.blocks) {
        if (!blk.in_state.reachable) continue;

        // 3a. Peephole Dead-Code Elimination: pure push immediately followed by OP_POP
        for (size_t i = 0; i + 1 < blk.insts.size(); ++i) {
            IrInst& cur = blk.insts[i];
            IrInst& nxt = blk.insts[i + 1];
            if (cur.skip_op || cur.dead || nxt.skip_op || nxt.dead) continue;
            if (nxt.op == OP_POP && is_pure_producer_for_dce(cur.op)) {
                cur.dead = true;
                cur.licm_hoist_slot = -1;
                cur.const_fold_valid = false;
                cur.const_fold_bits = 0;
                cur.elide_cluster_guard = false;
                cur.elide_a_type_check = false;
                cur.elide_b_type_check = false;
                nxt.dead = true;
                nxt.licm_hoist_slot = -1;
                nxt.const_fold_valid = false;
                nxt.const_fold_bits = 0;
                fn.stats.dead_insts_elided += 2;
                ++i;
            }
        }

        // 3b. Constant Propagation for OP_LOCAL_REF of proven-constant immediate locals
        // Requires Pass 1 (IrPassStage::Typed) converged in_state facts.
        if (fn.stage >= IrPassStage::Typed) {
            IrFlowState st = blk.in_state;
            LastPredInfo dummy_pred{};
            for (IrInst& inst : blk.insts) {
                if (inst.skip_op || inst.dead) continue;
                if (inst.op == OP_LOCAL_REF) {
                    uint32_t sl = inst.local_slot().v;
                    if (sl < st.slot_const_known.size() && st.slot_const_known[sl]) {
                        inst.const_fold_valid = true;
                        inst.const_fold_bits = st.slot_const_bits[sl];
                    }
                }
                transfer_inst(fn, inst, st, dummy_pred, /*annotate=*/false);
            }
        }
    }
}

// ============================================================================
// Full Mid-End Pipeline: Pass 4 (pre) -> Pass 1 -> Pass 2 -> Pass 3 -> Pass 4 (post)
// ============================================================================
bool optimize_ir(IrFunc& fn, const IrOptConfig& cfg, int max_licm_slots) {
    if (!fn.valid) return false;

    if (cfg.verify_ir) {
        std::string err;
        if (!verify_ir(fn, &err)) {
            std::fprintf(stderr, "FATAL [GUILE_JIT_VERIFY_IR pre-opt]: %s\n", err.c_str());
            std::abort();
        }
        fn.verified_pre_opt = true;
    }

    if (cfg.opt_type) {
        run_pass_cfg_type_prop(fn);
    }
    if (cfg.opt_licm && fn.stage >= IrPassStage::Typed) {
        run_pass_licm(fn, max_licm_slots);
    }
    if (cfg.opt_dce) {
        run_pass_copy_dce(fn);
        if (fn.stage >= IrPassStage::Typed) {
            fn.stage = IrPassStage::Lowered;
        }
    }

    if (cfg.verify_ir) {
        std::string err;
        if (!verify_ir(fn, &err)) {
            std::fprintf(stderr, "FATAL [GUILE_JIT_VERIFY_IR post-opt]: %s\n", err.c_str());
            std::abort();
        }
        fn.verified_post_opt = true;
    }

    if (cfg.print_stats) {
        std::fprintf(stderr,
            "[JIT_IR] bbs=%zu loops=%u clus_elided=%u "
            "ty_elided=%u licm_guards=%u licm_loads=%u dce=%u\n",
            fn.blocks.size(), fn.stats.loops_detected,
            fn.stats.cluster_guards_elided, fn.stats.type_checks_elided,
            fn.stats.licm_guards_hoisted, fn.stats.licm_loads_hoisted,
            fn.stats.dead_insts_elided);
    }

    return true;
}

} // namespace guile::jit

#endif // defined(__aarch64__) && defined(__APPLE__)
