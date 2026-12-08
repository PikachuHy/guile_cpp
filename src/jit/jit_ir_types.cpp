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

// Pass 1: CFG Type Propagation, Edge-Sensitive Predicate Refinement & Redundant Guard Elimination

#include "jit_internal.hpp"
#include "jit_ir.hpp"

#if defined(__aarch64__) && defined(__APPLE__)

#include <algorithm>
#include <queue>

namespace guile::jit {

namespace {

static inline IrType scm_const_to_ir_type(SCM c) noexcept {
    if (c.is_fixnum()) return IrType::Fixnum;
    if (c.is_bool()) return IrType::Bool;
    if (c.is_null()) return IrType::Null;
    if (c.is_heap() && c.to_obj()->tag == ObjTag::Real) return IrType::Real;
    if (is_pair(c)) return IrType::Pair;
    if (is_string(c)) return IrType::String;
    if (is_vector(c)) return IrType::Vector;
    return IrType::Unknown;
}

static void compute_succ_edge_states(const IrFunc& fn, IrBlock& blk, const LastPredInfo& pred_info) {
    blk.succ_edge_states.assign(blk.succs.size(), blk.out_state);
    const IrInst& last = blk.insts.back();

    // Apply preheader LICM hoists to the edge entering the loop header!
    if (!blk.preheader_hoists.empty()) {
        for (size_t si = 0; si < blk.succs.size(); ++si) {
            int32_t s = blk.succs[si];
            IrFlowState& es = blk.succ_edge_states[si];
            for (const IrHoistItem& h : blk.preheader_hoists) {
                if (h.loop_header_bb != s) continue;
                if (h.kind == IrHoistKind::GuardClusterValid || h.kind == IrHoistKind::InvariantGlobalLoad) es.cluster_checked = true;
                else if (h.kind == IrHoistKind::GuardSlotType && h.vslot >= 0 &&
                         static_cast<size_t>(h.vslot) < es.slot_type.size()) {
                    es.narrow_slot_type(h.vslot, h.req_type);
                }
            }
        }
    }

    // Edge-sensitive refinement on OP_JUMP_IF_FALSE / OP_JUMP_IF_TRUE
    if (pred_info.valid && pred_info.target_local >= 0 &&
        pred_info.target_local < fn.num_locals &&
        (last.op == OP_JUMP_IF_FALSE || last.op == OP_JUMP_IF_TRUE) &&
        blk.succs.size() == 2) {
        // Fallthrough is succs[0] (start_pc == blk.end_pc); taken target is succs[1]
        bool true_is_fallthrough = (last.op == OP_JUMP_IF_FALSE);
        if (pred_info.inverted) true_is_fallthrough = !true_is_fallthrough;
        size_t true_idx = (fn.blocks[static_cast<size_t>(blk.succs[0])].start_pc == blk.end_pc)
                        ? (true_is_fallthrough ? 0u : 1u)
                        : (true_is_fallthrough ? 1u : 0u);
        IrFlowState& ts = blk.succ_edge_states[true_idx];
        ts.narrow_slot_type(pred_info.target_local, pred_info.true_type);
    }
}

// Compute Cooper-Harvey-Kennedy dominator tree
} // namespace

bool can_elide_cluster_guard(const IrFunc& fn, const IrInst& inst) noexcept {
    if (inst.op == OP_GLOBAL_REF) {
        return op_operand_kind(inst.op) == OperandKind::GlobalIdx &&
               inst.licm_hoist_slot < 0 &&
               fn.bc && inst.global_idx().v < fn.bc->globals.size();
    }
    if (inst.op == OP_CALL) {
        if (!fn.prepass || !fn.prepass->has_side_effect || inst.bc_pc >= fn.prepass->call_at.size()) return false;
        const CallInfo& ci = fn.prepass->call_at[inst.bc_pc];
        bool valid_kind = (ci.kind == CallKind::SubrDirect && ci.target_subr && !ci.target_subr->jit_leaf_mutates);
        return ci.guard_var != nullptr && valid_kind;
    }
    if (inst.op == OP_TAIL_CALL) {
        if (!fn.prepass || !fn.prepass->has_side_effect || inst.bc_pc >= fn.prepass->call_at.size()) return false;
        const CallInfo& ci = fn.prepass->call_at[inst.bc_pc];
        return ci.guard_var != nullptr || ci.kind == CallKind::ExternalJit;
    }
    return false;
}

// Transfer a single IrInst across IrFlowState, optionally recording Pass 1 elision annotations!
void transfer_inst(IrFunc& fn, IrInst& inst, IrFlowState& st, LastPredInfo& pred_info, bool annotate) {
    if (inst.skip_op || inst.dead) {
        pred_info.valid = false;
        return;
    }
    const int nloc = fn.num_locals;
    const int sbase = fn.stack_base_slot;
    const int sd = inst.sd_before;
    auto stk_slot = [&](int idx) noexcept -> int { return sbase + idx; };
    auto loc_slot = [&](int idx) noexcept -> int { return idx; };

    auto set_slot_type = [&](int vs, IrType ty, bool known_c = false, uint64_t cbits = 0) {
        if (vs < 0 || static_cast<size_t>(vs) >= st.slot_type.size()) return;
        st.slot_type[static_cast<size_t>(vs)] = ty;
        st.slot_const_known[static_cast<size_t>(vs)] = known_c ? 1 : 0;
        st.slot_const_bits[static_cast<size_t>(vs)] = cbits;
    };

    if (annotate) {
        inst.elide_cluster_guard = false;
        inst.elide_a_type_check = false;
        inst.elide_b_type_check = false;
        inst.a_known_type = IrType::Unknown;
        inst.b_known_type = IrType::Unknown;
    }

    // Track whether this instruction produces a predicate on TOS for edge-sensitive refinement
    LastPredInfo next_pred{};

    const uint8_t op = inst.op;

    switch (op) {
    case OP_CONST: {
        int dst = stk_slot(sd);
        st.invalidate_slot(dst, nloc, sbase);
        uint32_t ci = inst.const_idx().v;
        if (ci < fn.bc->consts.size()) {
            SCM c = fn.bc->consts[ci];
            IrType ty = scm_const_to_ir_type(c);
            bool imm_c = !c.is_heap();
            set_slot_type(dst, ty, imm_c, c.bits);
        }
        break;
    }
    case OP_FIXNUM: {
        int dst = stk_slot(sd);
        st.invalidate_slot(dst, nloc, sbase);
        SCM c = SCM::from_fixnum(dec_s16(inst.word0));
        set_slot_type(dst, IrType::Fixnum, true, c.bits);
        break;
    }
    case OP_TRUE: {
        int dst = stk_slot(sd);
        st.invalidate_slot(dst, nloc, sbase);
        set_slot_type(dst, IrType::Bool, true, SCM_BOOL_T.bits);
        break;
    }
    case OP_FALSE: {
        int dst = stk_slot(sd);
        st.invalidate_slot(dst, nloc, sbase);
        set_slot_type(dst, IrType::Bool, true, SCM_BOOL_F.bits);
        break;
    }
    case OP_NIL: {
        int dst = stk_slot(sd);
        st.invalidate_slot(dst, nloc, sbase);
        set_slot_type(dst, IrType::Null, true, SCM_EOL.bits);
        break;
    }
    case OP_UNSPEC: {
        int dst = stk_slot(sd);
        st.invalidate_slot(dst, nloc, sbase);
        set_slot_type(dst, IrType::Unknown, true, SCM_UNSPECIFIED.bits);
        break;
    }
    case OP_POP:
        break;
    case OP_DUP: {
        int src = stk_slot(sd - 1);
        int dst = stk_slot(sd);
        st.invalidate_slot(dst, nloc, sbase);
        if (src >= 0 && static_cast<size_t>(src) < st.slot_type.size() &&
            dst >= 0 && static_cast<size_t>(dst) < st.slot_type.size()) {
            st.slot_type[static_cast<size_t>(dst)] = st.slot_type[static_cast<size_t>(src)];
            st.slot_origin_local[static_cast<size_t>(dst)] = st.slot_origin_local[static_cast<size_t>(src)];
            st.slot_const_known[static_cast<size_t>(dst)] = st.slot_const_known[static_cast<size_t>(src)];
            st.slot_const_bits[static_cast<size_t>(dst)] = st.slot_const_bits[static_cast<size_t>(src)];
        }
        next_pred = pred_info;
        break;
    }
    case OP_LOCAL_REF:
    case OP_LOCAL_REF_CHK: {
        int src = loc_slot(static_cast<int>(inst.local_slot().v));
        int dst = stk_slot(sd);
        st.invalidate_slot(dst, nloc, sbase);
        if (src >= 0 && src < nloc && static_cast<size_t>(dst) < st.slot_type.size()) {
            st.slot_type[static_cast<size_t>(dst)] = st.slot_type[static_cast<size_t>(src)];
            st.slot_origin_local[static_cast<size_t>(dst)] = static_cast<int16_t>(src);
            st.slot_const_known[static_cast<size_t>(dst)] = st.slot_const_known[static_cast<size_t>(src)];
            st.slot_const_bits[static_cast<size_t>(dst)] = st.slot_const_bits[static_cast<size_t>(src)];
        }
        break;
    }
    case OP_LOCAL_SET: {
        int src = stk_slot(sd - 1);
        int dst = loc_slot(static_cast<int>(inst.local_slot().v));
        IrType sty = (src >= 0 && static_cast<size_t>(src) < st.slot_type.size()) ? st.slot_type[static_cast<size_t>(src)] : IrType::Unknown;
        uint8_t sck = (src >= 0 && static_cast<size_t>(src) < st.slot_const_known.size()) ? st.slot_const_known[static_cast<size_t>(src)] : 0;
        uint64_t scb = (src >= 0 && static_cast<size_t>(src) < st.slot_const_bits.size()) ? st.slot_const_bits[static_cast<size_t>(src)] : 0;
        st.invalidate_slot(dst, nloc, sbase);
        set_slot_type(dst, sty, sck != 0, scb);
        break;
    }
    case OP_BOX_INIT:
    case OP_BOX_NEW_UNDEF: {
        int sl = loc_slot(static_cast<int>(inst.local_slot().v));
        st.invalidate_slot(sl, nloc, sbase);
        break;
    }
    case OP_BOX_REF:
    case OP_BOX_REF_CHK:
    case OP_UPVAL_REF:
    case OP_UPVAL_BOX_REF:
    case OP_UPVAL_BOX_REF_CHK:
    case OP_CELL_CAR_REF:
    case OP_CELL_CDR_REF:
    case OP_MAKE_CLOSURE: {
        int dst = stk_slot(sd);
        st.invalidate_slot(dst, nloc, sbase);
        break;
    }
    case OP_GLOBAL_REF: {
        uint32_t gi = inst.global_idx().v;
        if (can_elide_cluster_guard(fn, inst) && jit_global_cache_valid(vm(), fn.bc, gi)) {
            if (annotate && st.cluster_checked) {
                inst.elide_cluster_guard = true;
                ++fn.stats.cluster_guards_elided;
            }
            st.cluster_checked = true;
        }
        int dst = stk_slot(sd);
        st.invalidate_slot(dst, nloc, sbase);
        break;
    }
    case OP_BOX_SET:
    case OP_UPVAL_BOX_SET:
    case OP_CELL_CAR_SET:
    case OP_CELL_CDR_SET:
        break;
    case OP_GLOBAL_SET:
        st.clear_guards();
        break;
    case OP_CLEAR_LOCALS: {
        uint8_t cnt = dec_a(inst.word0);
        uint16_t start = dec_b(inst.word0);
        for (uint16_t k = 0; k < cnt; ++k) {
            st.invalidate_slot(loc_slot(start + k), nloc, sbase);
        }
        break;
    }
    case OP_REIFY_ENV: {
        int dst = stk_slot(sd);
        st.invalidate_slot(dst, nloc, sbase);
        break;
    }
    case OP_MACRO_EXPAND:
    case OP_EXEC_DYNAMIC_BODY:
    case OP_SET_DYNAMIC: {
        int dst = stk_slot(sd - 1);
        st.invalidate_slot(dst, nloc, sbase);
        st.clear_guards();
        break;
    }
    case OP_ADD2:
    case OP_SUB2:
    case OP_MUL2:
    case OP_DIV2: {
        int va = stk_slot(sd - 2);
        int vb = stk_slot(sd - 1);
        IrType ta = st.slot_type[static_cast<size_t>(va)];
        IrType tb = st.slot_type[static_cast<size_t>(vb)];
        if (annotate) {
            inst.a_known_type = ta;
            inst.b_known_type = tb;
            if (op != OP_DIV2 && ta == IrType::Fixnum && tb == IrType::Fixnum) {
                inst.elide_a_type_check = true;
                inst.elide_b_type_check = true;
                fn.stats.type_checks_elided += 2;
            }
        }
        st.invalidate_slot(va, nloc, sbase);
        if (op != OP_DIV2 && ta == IrType::Fixnum && tb == IrType::Fixnum) {
            // Note: Fixnum +/-/* Fixnum may overflow into Bignum via SLOW_ARITH_BINOP without deopt!
        } else if (ta == IrType::Real || tb == IrType::Real) {
            // Fast path (FpBinopStub / OP_DIV2) only continues on Fixnum/Real and always produces RealObj!
            set_slot_type(va, IrType::Real);
        }
        break;
    }
    case OP_ADD1:
    case OP_SUB1: {
        int va = stk_slot(sd - 1);
        IrType ta = st.slot_type[static_cast<size_t>(va)];
        if (annotate) {
            inst.a_known_type = ta;
            if (ta == IrType::Fixnum) {
                inst.elide_a_type_check = true;
                ++fn.stats.type_checks_elided;
            }
        }
        st.mark_slot_and_origin(va, IrType::Fixnum);
        st.invalidate_slot(va, nloc, sbase);
        set_slot_type(va, IrType::Fixnum);
        break;
    }
    case OP_NUMEQ2:
    case OP_LT2:
    case OP_LE2:
    case OP_GT2:
    case OP_GE2: {
        int va = stk_slot(sd - 2);
        int vb = stk_slot(sd - 1);
        IrType ta = st.slot_type[static_cast<size_t>(va)];
        IrType tb = st.slot_type[static_cast<size_t>(vb)];
        if (annotate) {
            inst.a_known_type = ta;
            inst.b_known_type = tb;
            if (ta == IrType::Fixnum && tb == IrType::Fixnum) {
                inst.elide_a_type_check = true;
                inst.elide_b_type_check = true;
                fn.stats.type_checks_elided += 2;
            }
        }
        st.invalidate_slot(va, nloc, sbase);
        set_slot_type(va, IrType::Bool);
        break;
    }
    case OP_CAR:
    case OP_CDR: {
        int va = stk_slot(sd - 1);
        IrType ta = st.slot_type[static_cast<size_t>(va)];
        if (annotate) {
            inst.a_known_type = ta;
            if (ta == IrType::Pair) {
                inst.elide_a_type_check = true;
                ++fn.stats.type_checks_elided;
            }
        }
        st.mark_slot_and_origin(va, IrType::Pair);
        st.invalidate_slot(va, nloc, sbase);
        break;
    }
    case OP_CONS:
    case OP_PRIM_CONS: {
        int dst = stk_slot(sd - 2);
        st.invalidate_slot(dst, nloc, sbase);
        set_slot_type(dst, IrType::Pair);
        break;
    }
    case OP_VEC_REF: {
        int vv = stk_slot(sd - 2);
        int vi = stk_slot(sd - 1);
        IrType tv = st.slot_type[static_cast<size_t>(vv)];
        IrType ti = st.slot_type[static_cast<size_t>(vi)];
        if (annotate) {
            inst.a_known_type = tv;
            inst.b_known_type = ti;
            if (tv == IrType::Vector) { inst.elide_a_type_check = true; ++fn.stats.type_checks_elided; }
            if (ti == IrType::Fixnum) { inst.elide_b_type_check = true; ++fn.stats.type_checks_elided; }
        }
        st.mark_slot_and_origin(vv, IrType::Vector);
        st.mark_slot_and_origin(vi, IrType::Fixnum);
        st.invalidate_slot(vv, nloc, sbase);
        break;
    }
    case OP_VEC_SET: {
        int vv = stk_slot(sd - 3);
        int vi = stk_slot(sd - 2);
        IrType tv = st.slot_type[static_cast<size_t>(vv)];
        IrType ti = st.slot_type[static_cast<size_t>(vi)];
        if (annotate) {
            inst.a_known_type = tv;
            inst.b_known_type = ti;
            if (tv == IrType::Vector) { inst.elide_a_type_check = true; ++fn.stats.type_checks_elided; }
            if (ti == IrType::Fixnum) { inst.elide_b_type_check = true; ++fn.stats.type_checks_elided; }
        }
        st.mark_slot_and_origin(vv, IrType::Vector);
        st.mark_slot_and_origin(vi, IrType::Fixnum);
        st.invalidate_slot(vv, nloc, sbase);
        break;
    }
    case OP_VEC_LEN: {
        int vv = stk_slot(sd - 1);
        IrType tv = st.slot_type[static_cast<size_t>(vv)];
        if (annotate) {
            inst.a_known_type = tv;
            if (tv == IrType::Vector) { inst.elide_a_type_check = true; ++fn.stats.type_checks_elided; }
        }
        st.mark_slot_and_origin(vv, IrType::Vector);
        st.invalidate_slot(vv, nloc, sbase);
        set_slot_type(vv, IrType::Fixnum);
        break;
    }
    case OP_SET_CAR:
    case OP_SET_CDR: {
        int vp = stk_slot(sd - 2);
        IrType tp = st.slot_type[static_cast<size_t>(vp)];
        if (annotate) {
            inst.a_known_type = tp;
            if (tp == IrType::Pair) { inst.elide_a_type_check = true; ++fn.stats.type_checks_elided; }
        }
        st.mark_slot_and_origin(vp, IrType::Pair);
        st.invalidate_slot(vp, nloc, sbase);
        // set-car!/set-cdr! can mutate a module obarray alist pair, so conservatively clear guards
        st.clear_guards();
        break;
    }
    case OP_PAIRP:
    case OP_NULLP: {
        int va = stk_slot(sd - 1);
        int16_t orig = st.slot_origin_local[static_cast<size_t>(va)];
        if (orig >= 0 && orig < nloc) {
            next_pred.valid = true;
            next_pred.target_local = orig;
            next_pred.inverted = false;
            next_pred.true_type = (op == OP_PAIRP) ? IrType::Pair : IrType::Null;
        }
        st.invalidate_slot(va, nloc, sbase);
        set_slot_type(va, IrType::Bool);
        break;
    }
    case OP_NOT: {
        int va = stk_slot(sd - 1);
        if (pred_info.valid) {
            next_pred = pred_info;
            next_pred.inverted = !pred_info.inverted;
        }
        st.invalidate_slot(va, nloc, sbase);
        set_slot_type(va, IrType::Bool);
        break;
    }
    case OP_EQ:
    case OP_PRIM_EQ:
    case OP_PRIM_MEMV: {
        int dst = stk_slot(sd - 2);
        st.invalidate_slot(dst, nloc, sbase);
        set_slot_type(dst, IrType::Bool);
        break;
    }
    case OP_CALL: {
        const CallInfo& ci = fn.prepass->call_at[inst.bc_pc];
        int na = static_cast<int>(dec_call_argc(inst.word0).v);
        int popped = na + (ci.skip_callee_slot ? 0 : 1);
        int dst = stk_slot(sd - popped);

        if (ci.kind == CallKind::SubrDirect && ci.target_subr &&
            !ci.target_subr->jit_leaf_mutates && ci.target_subr->jit_leaf_no_gc) {
            if (can_elide_cluster_guard(fn, inst)) {
                if (annotate && st.cluster_checked) {
                    inst.elide_cluster_guard = true;
                    ++fn.stats.cluster_guards_elided;
                }
                st.cluster_checked = true;
            }
            // Pure non-mutating C++ leaf SubrObj cannot rebind globals!
            st.invalidate_slot(dst, nloc, sbase);
        } else {
            // General Scheme call or mutating subr: conservatively clear guards
            st.invalidate_slot(dst, nloc, sbase);
            st.clear_guards();
        }
        break;
    }
    case OP_TAIL_CALL: {
        if (can_elide_cluster_guard(fn, inst)) {
            if (annotate && st.cluster_checked) {
                inst.elide_cluster_guard = true;
                ++fn.stats.cluster_guards_elided;
            }
            st.cluster_checked = true;
        }
        break;
    }
    case OP_JUMP_IF_FALSE:
    case OP_JUMP_IF_TRUE:
        // Preserve pred_info across the branch terminator so compute_succ_edge_states()
        // can apply edge-sensitive predicate refinement on the true/false outgoing edges!
        next_pred = pred_info;
        break;
    default:
        break;
    }

    pred_info = next_pred;
}

// Compute outgoing edge states (including edge-sensitive refinement for OP_JUMP_IF_FALSE/TRUE)

// ============================================================================
// Pass 1: CFG Type Propagation & Redundant Guard Elimination
// ============================================================================
void run_pass_cfg_type_prop(IrFunc& fn) {
    if (!fn.valid || fn.blocks.empty()) return;
    const size_t nbb = fn.blocks.size();

    for (auto& blk : fn.blocks) {
        blk.in_state.init(static_cast<size_t>(fn.total_slots));
        blk.out_state.init(static_cast<size_t>(fn.total_slots));
        blk.succ_edge_states.clear();
    }
    fn.blocks[0].in_state.reachable = true;

    // Fixed-point forward dataflow iteration with explicit convergence proof
    bool changed = true;
    int iter = 0;
    const int max_iters = std::max<int>(64, static_cast<int>(nbb) * 4);
    while (changed && iter++ < max_iters) {
        changed = false;
        for (size_t bi = 0; bi < nbb; ++bi) {
            IrBlock& blk = fn.blocks[bi];
            if (bi > 0) {
                IrFlowState merged;
                merged.init(static_cast<size_t>(fn.total_slots));
                for (int32_t p : blk.preds) {
                    const IrBlock& pb = fn.blocks[static_cast<size_t>(p)];
                    if (!pb.out_state.reachable) continue;
                    // Look up edge-specific state from pred -> bi
                    const IrFlowState* edge_st = &pb.out_state;
                    for (size_t si = 0; si < pb.succs.size() && si < pb.succ_edge_states.size(); ++si) {
                        if (pb.succs[si] == blk.id) {
                            edge_st = &pb.succ_edge_states[si];
                            break;
                        }
                    }
                    merged = IrFlowState::meet(merged, *edge_st);
                }
                if (!(merged == blk.in_state)) {
                    blk.in_state = std::move(merged);
                    changed = true;
                }
            }
            if (!blk.in_state.reachable) continue;

            IrFlowState st = blk.in_state;
            LastPredInfo pred_info{};
            for (auto& inst : blk.insts) {
                transfer_inst(fn, inst, st, pred_info, /*annotate=*/false);
            }
            if (!(st == blk.out_state)) {
                blk.out_state = std::move(st);
                changed = true;
            }
            std::vector<IrFlowState> prev_edges = blk.succ_edge_states;
            compute_succ_edge_states(fn, blk, pred_info);
            if (prev_edges != blk.succ_edge_states) changed = true;
        }
    }

    DataflowResult df_res{!changed};
    if (!df_res.converged) {
        // Soundness fallback: clear BOTH flow states and any stale per-inst annotations from earlier runs.
        fn.stats.cluster_guards_elided = 0;
        fn.stats.type_checks_elided = 0;
        for (auto& blk : fn.blocks) {
            blk.in_state.clear_all_facts();
            blk.out_state.clear_all_facts();
            for (auto& es : blk.succ_edge_states) es.clear_all_facts();
            for (auto& inst : blk.insts) {
                inst.elide_cluster_guard = false;
                inst.elide_a_type_check = false;
                inst.elide_b_type_check = false;
                inst.a_known_type = IrType::Unknown;
                inst.b_known_type = IrType::Unknown;
                inst.const_fold_valid = false;
                inst.const_fold_bits = 0;
            }
        }
        fn.stage = IrPassStage::Raw;
        return;
    }

    // Final annotation pass using provably converged in_state
    fn.stats.cluster_guards_elided = 0;
    fn.stats.type_checks_elided = 0;
    for (size_t bi = 0; bi < nbb; ++bi) {
        IrBlock& blk = fn.blocks[bi];
        if (!blk.in_state.reachable) continue;
        IrFlowState st = blk.in_state;
        LastPredInfo pred_info{};
        for (auto& inst : blk.insts) {
            transfer_inst(fn, inst, st, pred_info, /*annotate=*/true);
        }
    }
    if (fn.stage < IrPassStage::Typed) {
        fn.stage = IrPassStage::Typed;
    }
}

} // namespace guile::jit

#endif // defined(__aarch64__) && defined(__APPLE__)
