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

// Pass 2: Dominator Tree, Natural Loop Detection & LICM (Loop-Invariant Guard & Load Hoisting)

#include "jit_internal.hpp"
#include "jit_ir.hpp"

#if defined(__aarch64__) && defined(__APPLE__)

#include <algorithm>

namespace guile::jit {

namespace {

static bool compute_dominators(IrFunc& fn) {
    const size_t n = fn.blocks.size();
    for (auto& b : fn.blocks) b.idom = -1;
    if (n == 0) return true;

    // Reverse post-order numbering via DFS from entry block 0
    std::vector<uint8_t> vis(n, 0);
    std::vector<int32_t> postorder;
    postorder.reserve(n);
    std::function<void(int32_t)> dfs = [&](int32_t u) {
        vis[static_cast<size_t>(u)] = 1;
        for (int32_t s : fn.blocks[static_cast<size_t>(u)].succs) {
            if (!vis[static_cast<size_t>(s)]) dfs(s);
        }
        postorder.push_back(u);
    };
    dfs(0);

    std::vector<int32_t> rpo(postorder.rbegin(), postorder.rend());
    std::vector<int32_t> rpo_num(n, -1);
    for (size_t i = 0; i < rpo.size(); ++i) rpo_num[static_cast<size_t>(rpo[i])] = static_cast<int32_t>(i);

    fn.blocks[0].idom = 0;
    auto intersect = [&](int32_t b1, int32_t b2) -> int32_t {
        while (b1 != b2) {
            while (rpo_num[static_cast<size_t>(b1)] > rpo_num[static_cast<size_t>(b2)]) {
                b1 = fn.blocks[static_cast<size_t>(b1)].idom;
            }
            while (rpo_num[static_cast<size_t>(b2)] > rpo_num[static_cast<size_t>(b1)]) {
                b2 = fn.blocks[static_cast<size_t>(b2)].idom;
            }
        }
        return b1;
    };

    bool changed = true;
    int iter = 0;
    const int max_iters = std::max<int>(64, static_cast<int>(n) * 4);
    while (changed && iter++ < max_iters) {
        changed = false;
        for (size_t ri = 1; ri < rpo.size(); ++ri) {
            int32_t b = rpo[ri];
            int32_t new_idom = -1;
            for (int32_t p : fn.blocks[static_cast<size_t>(b)].preds) {
                if (fn.blocks[static_cast<size_t>(p)].idom != -1) {
                    new_idom = (new_idom == -1) ? p : intersect(p, new_idom);
                }
            }
            if (new_idom != -1 && fn.blocks[static_cast<size_t>(b)].idom != new_idom) {
                fn.blocks[static_cast<size_t>(b)].idom = new_idom;
                changed = true;
            }
        }
    }
    return !changed;
}

static bool dominates(const IrFunc& fn, int32_t a, int32_t b) noexcept {
    int32_t cur = b;
    int guard = 0;
    while (cur != -1 && guard++ < static_cast<int>(fn.blocks.size()) + 2) {
        if (cur == a) return true;
        int32_t id = fn.blocks[static_cast<size_t>(cur)].idom;
        if (id == cur) break;
        cur = id;
    }
    return false;
}

} // namespace

// ============================================================================
// Pass 2: LICM (Dominators, Natural Loop Detection, Guard & Load Hoisting)
// ============================================================================
void run_pass_licm(IrFunc& fn, int max_licm_slots) {
    if (!fn.valid || fn.blocks.empty() || fn.stage < IrPassStage::Typed) return;

    const size_t nbb = fn.blocks.size();
    fn.loops.clear();
    fn.num_licm_slots = 0;
    fn.stats.loops_detected = 0;
    fn.stats.licm_guards_hoisted = 0;
    fn.stats.licm_loads_hoisted = 0;
    for (auto& blk : fn.blocks) {
        blk.loop_depth = 0;
        blk.is_loop_header = false;
        blk.preheader_hoists.clear();
        for (auto& inst : blk.insts) inst.licm_hoist_slot = -1;
    }
    if (!compute_dominators(fn)) {
        for (auto& b : fn.blocks) b.idom = -1;
        return;
    }

    // 1. Discover natural loops from back-edges (latch -> header where header dominates latch)
    std::unordered_map<int32_t, size_t> header_to_loop;
    for (size_t bi = 0; bi < nbb; ++bi) {
        int32_t latch = static_cast<int32_t>(bi);
        if (fn.blocks[bi].idom == -1) continue;
        for (int32_t hdr : fn.blocks[bi].succs) {
            if (!dominates(fn, hdr, latch)) continue;
            size_t li;
            auto it = header_to_loop.find(hdr);
            if (it == header_to_loop.end()) {
                li = fn.loops.size();
                header_to_loop[hdr] = li;
                IrLoop lp;
                lp.header_bb = hdr;
                lp.block_set.assign(nbb, 0);
                lp.written_locals.assign(static_cast<size_t>(fn.num_locals), 0);
                lp.block_set[static_cast<size_t>(hdr)] = 1;
                lp.blocks.push_back(hdr);
                fn.loops.push_back(std::move(lp));
                fn.blocks[static_cast<size_t>(hdr)].is_loop_header = true;
            } else {
                li = it->second;
            }
            IrLoop& lp = fn.loops[li];
            lp.latch_bbs.push_back(latch);

            // Reverse BFS from latch stopping at header to collect all natural loop blocks
            std::vector<int32_t> work;
            if (!lp.block_set[static_cast<size_t>(latch)]) {
                lp.block_set[static_cast<size_t>(latch)] = 1;
                lp.blocks.push_back(latch);
                work.push_back(latch);
            }
            while (!work.empty()) {
                int32_t cur = work.back();
                work.pop_back();
                for (int32_t p : fn.blocks[static_cast<size_t>(cur)].preds) {
                    if (!lp.block_set[static_cast<size_t>(p)]) {
                        lp.block_set[static_cast<size_t>(p)] = 1;
                        lp.blocks.push_back(p);
                        work.push_back(p);
                    }
                }
            }
        }
    }
    fn.stats.loops_detected = static_cast<uint32_t>(fn.loops.size());
    if (fn.loops.empty()) return;

    // Sort outer loops before inner loops so outer-loop hoists cover nested loops automatically
    std::stable_sort(fn.loops.begin(), fn.loops.end(), [](const IrLoop& a, const IrLoop& b) {
        return a.blocks.size() > b.blocks.size();
    });

    // 2. Analyze each natural loop's written locals, side effects, and unique preheader
    for (IrLoop& lp : fn.loops) {
        for (int32_t b : lp.blocks) {
            ++fn.blocks[static_cast<size_t>(b)].loop_depth;
        }

        // Find unique non-loop predecessor of header whose sole successor is header
        int32_t candidate_ph = -1;
        int outside_preds = 0;
        for (int32_t p : fn.blocks[static_cast<size_t>(lp.header_bb)].preds) {
            if (!lp.block_set[static_cast<size_t>(p)]) {
                ++outside_preds;
                candidate_ph = p;
            }
        }
        if (outside_preds == 1 && candidate_ph >= 0 &&
            fn.blocks[static_cast<size_t>(candidate_ph)].succs.size() == 1 &&
            fn.blocks[static_cast<size_t>(candidate_ph)].succs[0] == lp.header_bb &&
            !fn.blocks[static_cast<size_t>(candidate_ph)].insts.empty() &&
            is_valid_preheader_terminator(fn.blocks[static_cast<size_t>(candidate_ph)].insts.back().op)) {
            lp.preheader_bb = candidate_ph;
        }

        bool uses_cluster = false;
        for (int32_t b : lp.blocks) {
            for (const IrInst& inst : fn.blocks[static_cast<size_t>(b)].insts) {
                if (inst.skip_op || inst.dead) continue;
                uint8_t op = inst.op;
                if (op == OP_GLOBAL_REF && jit_global_cache_valid(vm(), fn.bc, inst.global_idx().v)) {
                    uses_cluster = true;
                }

                if (op == OP_LOCAL_SET || op == OP_BOX_INIT || op == OP_BOX_NEW_UNDEF) {
                    uint32_t sl = inst.local_slot().v;
                    if (sl < lp.written_locals.size()) lp.written_locals[sl] = 1;
                } else if (op == OP_CLEAR_LOCALS) {
                    uint8_t cnt = dec_a(inst.word0);
                    uint16_t start = dec_b(inst.word0);
                    for (uint16_t k = 0; k < cnt; ++k) {
                        if (static_cast<size_t>(start + k) < lp.written_locals.size()) {
                            lp.written_locals[static_cast<size_t>(start + k)] = 1;
                        }
                    }
                } else if (op == OP_BOX_SET || op == OP_UPVAL_BOX_SET ||
                           op == OP_CELL_CAR_SET || op == OP_CELL_CDR_SET) {
                    lp.can_mutate_upvals = true;
                } else if (op_effects(op).may_mutate_globals) {
                    const OpEffects eff = op_effects(op);
                    lp.can_invalidate_cluster = true;
                    lp.can_mutate_globals = true;
                    if (eff.may_call_scheme) {
                        lp.has_call = true;
                        lp.can_mutate_upvals = true;
                    }
                } else if (op == OP_CALL || op == OP_TAIL_CALL) {
                    const CallInfo& ci = fn.prepass->call_at[inst.bc_pc];
                    if (ci.kind == CallKind::SubrDirect && ci.target_subr &&
                        !ci.target_subr->jit_leaf_mutates && ci.target_subr->jit_leaf_no_gc) {
                        if (ci.guard_var != nullptr) uses_cluster = true;
                    } else {
                        lp.has_call = true;
                        lp.can_invalidate_cluster = true;
                        lp.can_mutate_globals = true;
                        lp.can_mutate_upvals = true;
                    }
                }
            }
        }

        if (lp.preheader_bb < 0) continue;
        IrBlock& ph = fn.blocks[static_cast<size_t>(lp.preheader_bb)];
        const IrBlock& hdr = fn.blocks[static_cast<size_t>(lp.header_bb)];
        uint32_t hdr_pc = hdr.start_pc;
        uint16_t hdr_sd = static_cast<uint16_t>(hdr.entry_sd);

        // 3. Hoist loop-invariant cluster guard into preheader (arith/core guards are NEVER hoisted or elided!).
        if (uses_cluster && !lp.can_invalidate_cluster && !ph.out_state.cluster_checked) {
            IrHoistItem hi;
            hi.kind = IrHoistKind::GuardClusterValid;
            hi.loop_header_bb = lp.header_bb;
            hi.deopt_pc = hdr_pc;
            hi.deopt_sd = hdr_sd;
            ph.preheader_hoists.push_back(hi);
            ++fn.stats.licm_guards_hoisted;
        }

        // 4. Hoist loop-invariant local type/RTD checks executed unconditionally in the loop header!
        //    (Every iteration enters hdr, so if a loop-invariant local is checked in hdr before
        //     any branch, hoisting that check to preheader is 100% semantics-preserving!)
        auto already_hoisted_local = [&](int16_t sl) -> bool {
            for (const auto& h : ph.preheader_hoists) {
                if (h.loop_header_bb == lp.header_bb && h.kind == IrHoistKind::GuardSlotType && h.vslot == sl) {
                    return true;
                }
            }
            return false;
        };
        IrFlowState hdr_sim = hdr.in_state;
        LastPredInfo dummy_pred{};
        for (const IrInst& inst : hdr.insts) {
            if (inst.skip_op || inst.dead) continue;
            // Check if inst requires a specific type on an invariant local
            int16_t check_local = -1;
            IrType req_ty = IrType::Unknown;
            if (inst.op == OP_VEC_REF || inst.op == OP_VEC_SET) {
                int vv = fn.stack_base_slot + inst.sd_before - (inst.op == OP_VEC_REF ? 2 : 3);
                if (vv >= 0 && static_cast<size_t>(vv) < hdr_sim.slot_origin_local.size()) {
                    check_local = hdr_sim.slot_origin_local[static_cast<size_t>(vv)];
                    req_ty = IrType::Vector;
                }
            } else if (inst.op == OP_CAR || inst.op == OP_CDR) {
                int vp = fn.stack_base_slot + inst.sd_before - 1;
                if (vp >= 0 && static_cast<size_t>(vp) < hdr_sim.slot_origin_local.size()) {
                    check_local = hdr_sim.slot_origin_local[static_cast<size_t>(vp)];
                    req_ty = IrType::Pair;
                }
            }
            if (check_local >= 0 && check_local < fn.num_locals &&
                !lp.written_locals[static_cast<size_t>(check_local)] &&
                is_hoistable_slot_type(req_ty) &&
                !already_hoisted_local(check_local) &&
                ph.out_state.slot_type[static_cast<size_t>(check_local)] != req_ty) {
                IrHoistItem hi;
                hi.kind = IrHoistKind::GuardSlotType;
                hi.loop_header_bb = lp.header_bb;
                hi.vslot = check_local;
                hi.req_type = req_ty;
                hi.deopt_pc = hdr_pc;
                hi.deopt_sd = hdr_sd;
                ph.preheader_hoists.push_back(hi);
                ++fn.stats.licm_guards_hoisted;
            }
            IrInst copy_inst = inst;
            transfer_inst(fn, copy_inst, hdr_sim, dummy_pred, /*annotate=*/false);
            // Strict whitelist of pure non-trapping ops: stop scanning header as soon as we pass
            // ANY instruction that can branch, trap, deopt, allocate, or mutate state!
            if (!is_pure_producer_for_dce(inst.op) && inst.op != OP_POP) {
                break;
            }
        }

        // 5. Hoist loop-invariant global/upvalue loads into dedicated GC-rooted LICM hoist slots!
        if (!lp.can_mutate_globals && !lp.can_invalidate_cluster && !lp.has_call && max_licm_slots > 0) {
            for (int32_t lb : lp.blocks) {
                for (IrInst& inst : fn.blocks[static_cast<size_t>(lb)].insts) {
                    if (inst.skip_op || inst.dead || inst.licm_hoist_slot >= 0) continue;
                    if (inst.op != OP_GLOBAL_REF) continue;
                    uint32_t gi = inst.global_idx().v;
                    if (!jit_global_cache_valid(vm(), fn.bc, gi)) continue;
                    VariableObj* vp = as_obj<VariableObj>(fn.bc->globals[gi]);
                    // Never speculatively hoist currently-undefined globals (avoids perpetual
                    // preheader SCM_UNDEFINED traps on untaken branches or 0-trip loops!).
                    if (vp->value.is_undefined()) continue;
                    int16_t hslot = -1;
                    for (const auto& h : ph.preheader_hoists) {
                        if (h.loop_header_bb == lp.header_bb &&
                            h.kind == IrHoistKind::InvariantGlobalLoad && h.index == gi) {
                            hslot = h.hoist_slot;
                            break;
                        }
                    }
                    if (hslot < 0) {
                        if (fn.num_licm_slots >= max_licm_slots) continue;
                        hslot = static_cast<int16_t>(fn.num_licm_slots++);
                        IrHoistItem hi;
                        hi.kind = IrHoistKind::InvariantGlobalLoad;
                        hi.loop_header_bb = lp.header_bb;
                        hi.hoist_slot = hslot;
                        hi.index = gi;
                        hi.var_ptr = vp;
                        hi.deopt_pc = hdr_pc;
                        hi.deopt_sd = hdr_sd;
                        ph.preheader_hoists.push_back(hi);
                        ++fn.stats.licm_loads_hoisted;
                    }
                    inst.licm_hoist_slot = hslot;
                }
            }
        }
        if (!lp.can_mutate_upvals && !lp.has_call && max_licm_slots > 0) {
            for (int32_t lb : lp.blocks) {
                for (IrInst& inst : fn.blocks[static_cast<size_t>(lb)].insts) {
                    if (inst.skip_op || inst.dead || inst.licm_hoist_slot >= 0) continue;
                    if (inst.op != OP_UPVAL_REF && inst.op != OP_UPVAL_BOX_REF) continue;
                    uint32_t ui = inst.upval_idx().v;
                    bool is_box = (inst.op == OP_UPVAL_BOX_REF);
                    // Self-letrec closure hint is already a 0-cost alias to self_cl
                    if (is_box && ui < fn.bc->upval_known_bc.size() &&
                        fn.bc->upval_known_bc[ui] == SCM::from_obj(fn.bc)) {
                        continue;
                    }
                    int16_t hslot = -1;
                    for (const auto& h : ph.preheader_hoists) {
                        if (h.loop_header_bb == lp.header_bb &&
                            h.kind == IrHoistKind::InvariantUpvalLoad &&
                            h.index == ui && h.is_box == is_box) {
                            hslot = h.hoist_slot;
                            break;
                        }
                    }
                    if (hslot < 0) {
                        if (fn.num_licm_slots >= max_licm_slots) continue;
                        hslot = static_cast<int16_t>(fn.num_licm_slots++);
                        IrHoistItem hi;
                        hi.kind = IrHoistKind::InvariantUpvalLoad;
                        hi.loop_header_bb = lp.header_bb;
                        hi.hoist_slot = hslot;
                        hi.is_box = is_box;
                        hi.index = ui;
                        hi.deopt_pc = hdr_pc;
                        hi.deopt_sd = hdr_sd;
                        ph.preheader_hoists.push_back(hi);
                        ++fn.stats.licm_loads_hoisted;
                    }
                    inst.licm_hoist_slot = hslot;
                }
            }
        }
    }

    // Re-run Pass 1 dataflow so all blocks inside loops inherit the preheader-hoisted guards & types!
    if (fn.stats.licm_guards_hoisted > 0 || fn.stats.licm_loads_hoisted > 0) {
        assert(fn.stage >= IrPassStage::Typed);
        run_pass_cfg_type_prop(fn);
        if (fn.stage < IrPassStage::Typed) {
            // Post-LICM type propagation failed to converge: roll back all LICM state cleanly!
            for (IrBlock& b : fn.blocks) {
                b.loop_depth = 0;
                b.is_loop_header = false;
                b.preheader_hoists.clear();
                for (IrInst& inst : b.insts) inst.licm_hoist_slot = -1;
            }
            fn.num_licm_slots = 0;
            fn.loops.clear();
            fn.stats.loops_detected = 0;
            fn.stats.licm_guards_hoisted = 0;
            fn.stats.licm_loads_hoisted = 0;
            return;
        }
    }
    fn.stage = IrPassStage::LicmDone;
}

} // namespace guile::jit

#endif // defined(__aarch64__) && defined(__APPLE__)
