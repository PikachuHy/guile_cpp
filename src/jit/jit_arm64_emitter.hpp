#pragma once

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
#include "jit_slot_state.hpp"
#include <deque>

#if defined(__aarch64__) && defined(__APPLE__)

namespace guile::jit {

struct Arm64FnEmitter {
    Arm64Asm& a;
    std::vector<ClusterMember>& members;
    int my_idx;
    const std::unordered_map<BytecodeObj*, int>& cluster_map;
    JitCluster* cluster;
    uint32_t* cluster_valid_ptr;

    BytecodeObj* bc;
    const PrepassInfo& info;
    LeafEarlyExit leaf;

    bool zero_frame = false;
    int num_locals = 0;
    int self_slot = -1;      // In Frame Mode with upvals: holds saved x6 (self_cl)
    int stack_base_slot = 0; // First operand stack virtual slot
    int base_total_slots = 0;// Bytecode locals + self + operand stack slots (excludes LICM hoist slots)
    int num_licm_slots = 0;  // Dedicated GC-rooted LICM hoisted global/upval slots
    int total_slots = 0;
    int num_reg_slots = 0;
    int num_spill_slots = 0;
    int frame_bytes = 0;
    int spill_base_off = 0;

    Label tail_entry_lbl;
    Label epilogue_ret_lbl;
    Label ret_false_lbl;
    bool has_ret_false_lbl = false;
    Label bailout_leaf_lbl;
    Label bailout_frame_lbl;
    std::vector<Label> pc_labels;

    // Cold out-of-line stubs emitted at end of function
    struct ScavengeStub {
        Label stub_lbl;
        Label retry_lbl;
        uint32_t live_mask;
    };
    struct IndirectSlowStub {
        Label stub_lbl;
        Label cont_lbl; // not used for tail call
        uint32_t nargs;
        bool is_tail;
        int dst_vslot;
        int32_t deopt_stub_idx = -1; // >=0 for side-effecting OP_CALL (index into deopt_stubs!)
        int32_t call_ret_did = -1;   // >=0 for non-tail OP_CALL (caller return DeoptPoint id)
    };
    struct FpBinopStub {
        Label stub_lbl;
        Label cont_lbl;
        Label overflow_lbl;
        uint8_t op; // OP_ADD2, OP_SUB2, OP_MUL2
        int a_vslot;
        int b_vslot;
        int dst_vslot;
        uint32_t live_mask;
        // snapshot of aliases for a_vslot / b_vslot at emit time
        int a_alias;
        int b_alias;
        int32_t deopt_stub_idx = -1;
    };
    enum class SlowArgKind : uint8_t { Unused, Slot, ImmU64, Lit64 };
    enum class SlowDstKind : uint8_t { Discard, Slot, BranchIfFalse, BranchIfTrue };

    struct SlowArg {
        SlowArgKind kind = SlowArgKind::Unused;
        int vslot = -1;
        int alias = -1;
        uint64_t imm = 0;

        static SlowArg unused() noexcept { return {}; }
        static SlowArg slot(int vs, int al = -1) noexcept {
            SlowArg r;
            r.kind = SlowArgKind::Slot;
            r.vslot = vs;
            r.alias = al;
            return r;
        }
        static SlowArg imm_u64(uint64_t v) noexcept {
            SlowArg r;
            r.kind = SlowArgKind::ImmU64;
            r.imm = v;
            return r;
        }
        static SlowArg lit64(uint64_t v) noexcept {
            SlowArg r;
            r.kind = SlowArgKind::Lit64;
            r.imm = v;
            return r;
        }
    };

    struct SlowDst {
        SlowDstKind kind = SlowDstKind::Discard;
        int vslot = -1;
        Label* branch_lbl = nullptr;

        static SlowDst discard() noexcept { return {}; }
        static SlowDst slot(int vs) noexcept {
            SlowDst d;
            d.kind = SlowDstKind::Slot;
            d.vslot = vs;
            return d;
        }
        static SlowDst branch_if_false(Label* lbl) noexcept {
            SlowDst d;
            d.kind = SlowDstKind::BranchIfFalse;
            d.branch_lbl = lbl;
            return d;
        }
        static SlowDst branch_if_true(Label* lbl) noexcept {
            SlowDst d;
            d.kind = SlowDstKind::BranchIfTrue;
            d.branch_lbl = lbl;
            return d;
        }
    };

    struct SlowOpStub {
        Label stub_lbl;
        Label cont_lbl;
        SlowOpKind kind;
        SlowArg a_arg;
        SlowArg b_arg;
        SlowArg c_arg;
        SlowDst dst;
        VariableObj* fallback_var = nullptr;
        int32_t deopt_id = -1;
    };
    struct DeoptStub {
        Label stub_lbl;
        int32_t deopt_id = -1;
        std::vector<std::pair<int, int>> saved_aliases; // (vslot, Reg) top-down
    };
    VariableObj* global_var_at(uint16_t gi) const {
        if (jit_global_cache_valid(vm(), bc, gi)) {
            return as_obj<VariableObj>(bc->globals[gi]);
        }
        return nullptr;
    }
    using SlotType = IrType;
    SlotState state;
    IrFunc ir_fn;
    bool has_ir = false;
    const IrInst* active_ir_inst = nullptr;
    std::vector<int8_t> vslot_to_reg;
    std::vector<int16_t> vslot_to_spill;
    int16_t reg_vslots[7] = {-1, -1, -1, -1, -1, -1, -1};

    void clear_bb_guards() noexcept { state.clear_guards(); }
    void clear_bb_state() noexcept { state.clear_all(); }
    void invalidate_slot_type(int vslot) noexcept { state.on_write_invalidate(vslot); }
    void mark_slot_and_origin(int vslot, SlotType ty) noexcept {
        state.mark_slot_and_origin(vslot, ty);
    }
    bool is_known_type(int vslot, SlotType ty) const noexcept { return state.is_known_type(vslot, ty); }
    bool is_known_a_type(int vslot, SlotType ty) const noexcept {
        return state.is_known_type(vslot, ty) ||
               (active_ir_inst && active_ir_inst->elide_a_type_check && active_ir_inst->a_known_type == ty);
    }
    bool is_known_b_type(int vslot, SlotType ty) const noexcept {
        return state.is_known_type(vslot, ty) ||
               (active_ir_inst && active_ir_inst->elide_b_type_check && active_ir_inst->b_known_type == ty);
    }

    // Single source of truth for whether this cluster member executes inside a loop
    // (including propagated ClusterMember::mark_has_loop BEFORE ClusterInstaller::install commits bc->has_loop).
    bool member_has_loop() const noexcept {
        return bc->has_loop ||
               (my_idx >= 0 && static_cast<size_t>(my_idx) < members.size() &&
                members[static_cast<size_t>(my_idx)].mark_has_loop);
    }

    // Unconditional arith/core rebound guard (never elided; driven by bytecode_ops.def in jit_arm64_emit.cpp).
    void emit_rebound_guard(bool is_arith, Label& stub_lbl) {
        a.ldrb_off(X16, X28, static_cast<uint32_t>(is_arith ? offsetof(JitCtx, arith_rebound)
                                                            : offsetof(JitCtx, core_rebound)));
        a.cbnz(X16, stub_lbl);
    }
    void emit_rebound_guard_deopt(bool is_arith, size_t pc, int sd) {
        emit_rebound_guard(is_arith, add_deopt_stub(pc, sd));
    }
    void emit_cluster_valid_guard(Label& fail) {
        if (state.cluster_checked() || (active_ir_inst && active_ir_inst->elide_cluster_guard)) {
            state.set_cluster_checked(true);
            return;
        }
        state.set_cluster_checked(true);
        a.ldr_lit(X16, add_lit64(reinterpret_cast<uint64_t>(cluster_valid_ptr)));
        a.ldr_w_off(X16, X16, 0);
        a.cbz(X16, fail);
    }
    void emit_cluster_valid_guard_deopt(size_t pc, int sd) {
        if (state.cluster_checked() || (active_ir_inst && active_ir_inst->elide_cluster_guard)) {
            state.set_cluster_checked(true);
            return;
        }
        emit_cluster_valid_guard(info.has_side_effect ? add_deopt_stub(pc, sd) : bail_lbl());
    }

    // Shared heap-tag check (reads full 16-bit Obj::tag via ldrh_off; replaces 50+ inline sequences).
    void emit_check_heap_tag(Reg r, ObjTag tag, Reg scratch, Label& on_fail) {
        static_assert(sizeof(ObjTag) == 2 && sizeof(Obj::tag) == 2 && (offsetof(Obj, tag) & 1) == 0,
                      "Obj::tag must be 2-byte aligned uint16_t for ldrh_off");
        a.cbz(r, on_fail);
        a.tst_7(r);
        a.b_cond(COND_NE, on_fail);
        a.ldrh_off(scratch, r, static_cast<uint32_t>(offsetof(Obj, tag)));
        a.cmp_imm(scratch, static_cast<uint16_t>(tag));
        a.b_cond(COND_NE, on_fail);
    }

    // Shared generational write-barrier check on a value already in a register (val_reg != scratch).
    void emit_young_wb_branch(Reg val_reg, Reg scratch, Label& on_young) {
        static_assert(OBJ_FLAG_BUMP == 1, "OBJ_FLAG_BUMP must be bit 0 for tbz");
        static_assert(BumpBlock::GEN_YOUNG == 0, "BumpBlock::GEN_YOUNG must be 0 for cbz");
        assert(val_reg != scratch);
        Label not_young;
        a.cbz(val_reg, not_young);
        a.tst_7(val_reg);
        a.b_cond(COND_NE, not_young);
        a.ldrb_off(scratch, val_reg, static_cast<uint32_t>(offsetof(Obj, flags)));
        a.tbz(scratch, 0, not_young);
        a.and_mask_block(scratch, val_reg);
        a.ldrb_off(scratch, scratch, static_cast<uint32_t>(offsetof(BumpBlock, gen)));
        a.cbz(scratch, on_young);
        a.bind(not_young);
    }

    // Shared generational write-barrier check for a virtual slot (safe even when only 1 scratch reg is free).
    void emit_young_wb_branch_slot(int val_vslot, Reg scratch, Label& on_young) {
        static_assert(OBJ_FLAG_BUMP == 1, "OBJ_FLAG_BUMP must be bit 0 for tbz");
        static_assert(BumpBlock::GEN_YOUNG == 0, "BumpBlock::GEN_YOUNG must be 0 for cbz");
        Reg rw = read_slot(val_vslot, scratch);
        Label not_young;
        a.cbz(rw, not_young);
        a.tst_7(rw);
        a.b_cond(COND_NE, not_young);
        a.ldrb_off(scratch, rw, static_cast<uint32_t>(offsetof(Obj, flags)));
        a.tbz(scratch, 0, not_young);
        if (rw == scratch) rw = read_slot(val_vslot, scratch);
        a.and_mask_block(scratch, rw);
        a.ldrb_off(scratch, scratch, static_cast<uint32_t>(offsetof(BumpBlock, gen)));
        a.cbz(scratch, on_young);
        a.bind(not_young);
    }

    // Shared nursery bump-pointer reservation: leaves old bump_ptr in X26 and new end in X16.
    void emit_bump_alloc_reserve(uint32_t bytes, uint32_t live_mask) {
        size_t sc_idx = scavenge_stubs.size();
        scavenge_stubs.push_back({Label{}, Label{}, live_mask});
        a.bind(scavenge_stubs[sc_idx].retry_lbl);
        a.add_imm(X16, X26, bytes);
        a.cmp_reg(X16, X27);
        a.b_cond(COND_HI, scavenge_stubs[sc_idx].stub_lbl);
    }

    // Shared async signal-poll check at loop backedges & recursive tail calls.
    void emit_signal_poll(int32_t deopt_id, bool side_effect_mode) {
        if (!side_effect_mode) used_bailout = true;
        size_t si = slow_op_stubs.size();
        slow_op_stubs.push_back({Label{}, Label{}, SLOW_DELIVER_SIGNALS,
                                 SlowArg::unused(),
                                 SlowArg::imm_u64(side_effect_mode ? 2ULL : 1ULL),
                                 SlowArg::unused(), SlowDst::discard(), nullptr, deopt_id});
        a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, sig_pending_ptr)));
        a.ldr_w_off(X16, X16, 0);
        a.cbnz(X16, slow_op_stubs[si].stub_lbl);
        a.bind(slow_op_stubs[si].cont_lbl);
    }
    struct Lit64 {
        Label lbl;
        uint64_t val;
    };
    std::vector<ScavengeStub> scavenge_stubs;
    std::vector<IndirectSlowStub> icall_stubs;
    std::vector<FpBinopStub> fp_binop_stubs;
    std::vector<SlowOpStub> slow_op_stubs;
    std::deque<DeoptStub> deopt_stubs;
    std::deque<Lit64> literals;

    Arm64FnEmitter(Arm64Asm& asm_ref, std::vector<ClusterMember>& mems, int idx,
                   const std::unordered_map<BytecodeObj*, int>& cmap, JitCluster* clus)
        : a(asm_ref), members(mems), my_idx(idx), cluster_map(cmap),
          cluster(clus),
          cluster_valid_ptr(&clus->valid),
          bc(mems[static_cast<size_t>(idx)].bc),
          info(mems[static_cast<size_t>(idx)].info),
          pc_labels(bc->code.size() + 1) {}

    int32_t add_deopt_point(uint32_t bc_pc, uint16_t sd, bool args_in_arg_regs, bool uncommon_trap = false) {
        int32_t id = static_cast<int32_t>(cluster->deopt_points.size());
        uint16_t num_params = static_cast<uint16_t>(bc->arity_req + (bc->has_rest ? 1u : 0u));
        DeoptPoint dp;
        dp.bc = bc;
        dp.bc_pc = bc_pc;
        dp.num_locals = static_cast<uint16_t>(args_in_arg_regs ? num_params : num_locals);
        dp.stack_depth = args_in_arg_regs ? 0u : sd;
        dp.self_slot = static_cast<int16_t>(self_slot);
        dp.num_reg_slots = static_cast<uint16_t>(num_reg_slots);
        dp.spill_base_off = static_cast<uint32_t>(spill_base_off);
        for (int r = 0; r < 7; ++r) dp.reg_vslots[r] = reg_vslots[r];
        dp.zero_frame = zero_frame;
        dp.args_in_arg_regs = args_in_arg_regs;
        dp.is_uncommon_trap = uncommon_trap;
        cluster->deopt_points.push_back(dp);
        return id;
    }

    // Create an explicit side-exit deopt stub resuming Bytecode VM at exact bc_pc with stack depth sd.
    // Captures live stack aliases top-down so materializing never clobbers a lower DUP source slot!
    Label& add_deopt_stub(size_t bc_pc, int sd, bool uncommon_trap = false) {
        int32_t did = add_deopt_point(static_cast<uint32_t>(bc_pc), static_cast<uint16_t>(sd), false, uncommon_trap);
        DeoptStub ds;
        ds.deopt_id = did;
        for (int i = sd - 1; i >= 0; --i) {
            int vs = stack_slot(i);
            int al = state.alias_of(vs);
            if (al >= 0) {
                ds.saved_aliases.push_back({vs, al});
            }
        }
        deopt_stubs.push_back(std::move(ds));
        return deopt_stubs.back().stub_lbl;
    }

    bool slot_in_reg(int slot) const noexcept {
        return zero_frame ? (slot < 14) : (vslot_to_reg[static_cast<size_t>(slot)] >= 0);
    }
    Reg slot_reg(int slot) const noexcept {
        return zero_frame ? ZERO_FRAME_REGS[slot] : FRAME_REGS[vslot_to_reg[static_cast<size_t>(slot)]];
    }
    uint32_t slot_off(int slot) const noexcept {
        return static_cast<uint32_t>(spill_base_off + vslot_to_spill[static_cast<size_t>(slot)] * 8);
    }

    int local_slot(int idx) const noexcept { return idx; }
    int stack_slot(int sd) const noexcept { return stack_base_slot + sd; }

    void clear_aliases() {
        state.clear_aliases();
    }

    // Before overwriting `vslot`'s canonical register, materialize any other slot aliased to it!
    void prepare_write_slot(int vslot) {
        if (slot_in_reg(vslot)) {
            int r = static_cast<int>(slot_reg(vslot));
            for (int k = 0; k < static_cast<int>(state.size()); ++k) {
                if (k != vslot && state.alias_of(k) == r) {
                    if (slot_in_reg(k)) a.mov(slot_reg(k), static_cast<Reg>(r));
                    else a.str_off(static_cast<Reg>(r), SP, slot_off(k));
                    state.set_alias(k, -1);
                }
            }
        }
        state.set_alias(vslot, -1);
    }

    // Materialize any aliased stack slots [0 .. sd-1] into their canonical slots before a branch/join!
    // Iterates top-down so materializing never clobbers a lower DUP source slot!
    void materialize_stack_aliases(int sd) {
        for (int i = sd - 1; i >= 0; --i) {
            int vs = stack_slot(i);
            int al = state.alias_of(vs);
            if (al >= 0) {
                if (slot_in_reg(vs)) a.mov(slot_reg(vs), static_cast<Reg>(al));
                else a.str_off(static_cast<Reg>(al), SP, slot_off(vs));
                state.set_alias(vs, -1);
            }
        }
    }

    Reg read_slot(int vslot, Reg scratch) {
        int al = state.alias_of(vslot);
        if (al >= 0) {
            return static_cast<Reg>(al);
        }
        if (slot_in_reg(vslot)) return slot_reg(vslot);
        a.ldr_off(scratch, SP, slot_off(vslot));
        return scratch;
    }

    Reg dst_reg(int vslot) {
        prepare_write_slot(vslot);
        invalidate_slot_type(vslot);
        return slot_in_reg(vslot) ? slot_reg(vslot) : X15;
    }

    void finish_write(int vslot, Reg src) {
        if (!slot_in_reg(vslot)) a.str_off(src, SP, slot_off(vslot));
    }

    void write_slot(int vslot, Reg src) {
        prepare_write_slot(vslot);
        invalidate_slot_type(vslot);
        if (slot_in_reg(vslot)) a.mov(slot_reg(vslot), src);
        else a.str_off(src, SP, slot_off(vslot));
    }

    Label& add_lit64(uint64_t val) {
        for (auto& lit : literals) {
            if (lit.val == val) return lit.lbl;
        }
        literals.push_back({Label{}, val});
        return literals.back().lbl;
    }


    Label& exc_unwind_lbl() noexcept {
        return zero_frame ? bailout_leaf_lbl : bailout_frame_lbl;
    }

    bool used_bailout = false;
    bool eqv_has_generic = false;
    bool equal_has_generic = false;

    Reg read_self_cl(Reg scratch) {
        if (zero_frame) return X6;
        return read_slot(self_slot, scratch);
    }

    Label& bail_lbl() noexcept {
        // Hard structural invariant: side-effecting JIT clusters may NEVER emit a restart bailout!
        if (info.has_side_effect) a.overflow = true;
        used_bailout = true;
        return zero_frame ? bailout_leaf_lbl : bailout_frame_lbl;
    }

    // Compute exact 23-bit live SCM register mask at a safepoint with operand stack depth `sd`
    uint32_t compute_live_mask(int sd) const noexcept {
        // Always include X19..X25 (bits 16..22): ext_entry initializes them to SCM_BOOL_F,
        // and any Frame Mode caller's live values live there!
        uint32_t mask = 0x7Fu << 16;
        if (zero_frame) {
            for (int i = 0; i < num_locals; ++i) mask |= reg_to_mask_bit(slot_reg(local_slot(i)));
            for (int i = 0; i < sd; ++i) {
                int vs = stack_slot(i);
                int al = state.alias_of(vs);
                mask |= reg_to_mask_bit(al >= 0 ? static_cast<Reg>(al) : slot_reg(vs));
            }
            for (int k = 0; k < num_licm_slots; ++k) {
                mask |= reg_to_mask_bit(slot_reg(base_total_slots + k));
            }
            if (bc->num_upvals > 0) mask |= reg_to_mask_bit(X6);
        }
        return mask;
    }


    // Helper: read a vslot using a previously captured alias snapshot (for out-of-line stubs)
    Reg read_slot_snap(int vslot, int snap_alias, Reg scratch) {
        if (snap_alias >= 0) return static_cast<Reg>(snap_alias);
        if (slot_in_reg(vslot)) return slot_reg(vslot);
        a.ldr_off(scratch, SP, slot_off(vslot));
        return scratch;
    }


    enum class EmitOpResult { Handled, Unhandled, Failed };

    // Frame, prologue/epilogue, argument & FP helpers (jit_arm64_frame.cpp)
    void emit_parallel_arg_moves(Reg* srcs, size_t na);
    void emit_load_upval(Reg dst, Reg scl, uint32_t ui);
    void emit_ext_entry();
    void emit_leaf_check(Label& on_recurse, Label* on_ret, Label& on_bail);
    void emit_prologue();
    void emit_restore_frame_only();
    void emit_epilogue();
    void emit_load_args_to_locals();
    void emit_pack_rest_to_ctx(size_t req, size_t na, int base_arg, int sd);
    void emit_load_double(Reg src, DReg dreg, Label& on_fail);
    void emit_alloc_real_d0(int dst_vslot, uint32_t live_mask);
    void emit_cmp_bool_result(Cond c, int dst_slot);
    void emit_eq_keyword_guard(Reg ra, Reg rb, Label& on_kw);
    void emit_inline_slow_op_call(SlowOpKind kind, Reg ra, Reg rb, size_t pc, int sd);
    void emit_call_deopt_tramp(int32_t deopt_id);
    void emit_preheader_hoists(const IrBlock& blk);

    // Core & data opcode emitters (jit_arm64_ops_core.cpp / jit_arm64_ops_data.cpp)
    EmitOpResult emit_op_core(size_t pc, size_t next_pc, uint32_t insn, int sd,
                              const IrInst* cur_ir_inst, const IrBlock* cur_ir_blk);
    EmitOpResult emit_op_data(size_t pc, size_t next_pc, uint32_t insn, int sd,
                              const IrInst* cur_ir_inst);

    // Function compilation driver & cold stubs (jit_arm64_emit.cpp)
    bool emit_function();
};

} // namespace guile::jit

#endif // defined(__aarch64__) && defined(__APPLE__)
