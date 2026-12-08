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

// Lightweight Typed CFG/SSA-lite Mid-End IR for the ARM64 JIT:
//   - jit_ir_build.cpp  : Lower (BytecodeObj, PrepassInfo) -> Typed CFG IrFunc
//   - jit_ir_types.cpp  : Pass 1 (CFG Type Propagation & Redundant Guard Elim)
//   - jit_ir_licm.cpp   : Pass 2 (LICM: Loop-Invariant Guard & Load Hoisting)
//   - jit_ir_opt.cpp    : Pass 3 (Copy/Constant Propagation & Peephole DCE) + IR Opt Driver
//   - jit_ir_verify.cpp : Pass 4 (IR Verifier: CFG, types, LICM, DeoptState, GC safepoints)

#include "guile_cpp/scm.hpp"
#include "guile_cpp/bytecode_ops.hpp"

#if defined(__aarch64__) && defined(__APPLE__)

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace guile {
struct BytecodeObj;
struct VariableObj;
}

namespace guile::jit {

struct PrepassInfo;
struct CallInfo;

enum class IrType : uint8_t {
    Unknown = 0,
    Fixnum,
    Real,
    Pair,
    String,
    Vector,
    Bool,
    Null,
};

// Single source of truth for IrType values supported by GuardSlotType LICM hoisting
// (shared by jit_ir_licm.cpp, jit_ir_verify.cpp, and jit_arm64_frame.cpp).
inline bool is_hoistable_slot_type(IrType t) noexcept {
    switch (t) {
    case IrType::Fixnum:
    case IrType::Pair:
    case IrType::Vector:
    case IrType::String:
        return true;
    default:
        return false;
    }
}

struct IrOptConfig {
    bool opt_type = true;    // Pass 1: GUILE_JIT_OPT_TYPE (default 1)
    bool opt_licm = true;    // Pass 2: GUILE_JIT_OPT_LICM (default 1)
    bool opt_dce = true;     // Pass 3: GUILE_JIT_OPT_DCE (default 1)
    bool verify_ir = false;  // Pass 4: GUILE_JIT_VERIFY_IR (default 1 in !NDEBUG, 0 in Release unless env=1)
    bool print_stats = false;// GUILE_JIT_IR_STATS (default 0)

    static const IrOptConfig& get() noexcept {
        static const IrOptConfig cfg = []() {
            IrOptConfig c;
            auto env_bool = [](const char* name, bool def) -> bool {
                const char* v = std::getenv(name);
                if (!v || !*v) return def;
                return !(v[0] == '0' && v[1] == '\0');
            };
            bool no_opt = env_bool("GUILE_JIT_NO_OPT", false);
            c.opt_type = no_opt ? false : env_bool("GUILE_JIT_OPT_TYPE", true);
            c.opt_licm = no_opt ? false : env_bool("GUILE_JIT_OPT_LICM", true);
            c.opt_dce = no_opt ? false : env_bool("GUILE_JIT_OPT_DCE", true);
#ifndef NDEBUG
            c.verify_ir = env_bool("GUILE_JIT_VERIFY_IR", true);
#else
            c.verify_ir = env_bool("GUILE_JIT_VERIFY_IR", false);
#endif
            c.print_stats = env_bool("GUILE_JIT_IR_STATS", false);
            return c;
        }();
        return cfg;
    }
};

struct IrOptStats {
    uint32_t cluster_guards_elided = 0;
    uint32_t type_checks_elided = 0;
    uint32_t licm_guards_hoisted = 0;
    uint32_t licm_loads_hoisted = 0;
    uint32_t dead_insts_elided = 0;
    uint32_t loops_detected = 0;
};

struct IrFlowState {
    bool reachable = false;
    bool cluster_checked = false;
    std::vector<IrType> slot_type;
    std::vector<int16_t> slot_origin_local;
    std::vector<uint8_t> slot_const_known;
    std::vector<uint64_t> slot_const_bits;

    void init(size_t nslots) {
        reachable = false;
        cluster_checked = false;
        slot_type.assign(nslots, IrType::Unknown);
        slot_origin_local.assign(nslots, static_cast<int16_t>(-1));
        slot_const_known.assign(nslots, 0);
        slot_const_bits.assign(nslots, 0);
    }

    void clear_guards() noexcept {
        cluster_checked = false;
    }

    void clear_all_facts() noexcept {
        clear_guards();
        std::fill(slot_type.begin(), slot_type.end(), IrType::Unknown);
        std::fill(slot_origin_local.begin(), slot_origin_local.end(), static_cast<int16_t>(-1));
        std::fill(slot_const_known.begin(), slot_const_known.end(), static_cast<uint8_t>(0));
        std::fill(slot_const_bits.begin(), slot_const_bits.end(), static_cast<uint64_t>(0));
    }

    void invalidate_slot(int vslot, int num_locals, int stack_base_slot) noexcept {
        if (vslot >= 0 && static_cast<size_t>(vslot) < slot_type.size()) {
            slot_type[static_cast<size_t>(vslot)] = IrType::Unknown;
            slot_origin_local[static_cast<size_t>(vslot)] = -1;
            slot_const_known[static_cast<size_t>(vslot)] = 0;
            slot_const_bits[static_cast<size_t>(vslot)] = 0;
        }
        if (vslot >= 0 && vslot < num_locals) {
            for (size_t i = static_cast<size_t>(stack_base_slot); i < slot_origin_local.size(); ++i) {
                if (slot_origin_local[i] == vslot) slot_origin_local[i] = -1;
            }
        }
    }

    static IrType const_scm_type(SCM c) noexcept {
        if (c.is_fixnum()) return IrType::Fixnum;
        if (c.is_bool()) return IrType::Bool;
        if (c.is_null()) return IrType::Null;
        if (c.is_heap()) {
            ObjTag t = c.to_obj()->tag;
            if (t == ObjTag::Real) return IrType::Real;
            if (t == ObjTag::Pair) return IrType::Pair;
            if (t == ObjTag::Vector) return IrType::Vector;
            if (t == ObjTag::String) return IrType::String;
        }
        return IrType::Unknown;
    }

    void narrow_slot_type(int vslot, IrType ty) noexcept {
        if (vslot < 0 || static_cast<size_t>(vslot) >= slot_type.size()) return;
        size_t idx = static_cast<size_t>(vslot);
        slot_type[idx] = ty;
        if (slot_const_known[idx] && const_scm_type(SCM(slot_const_bits[idx])) != ty) {
            slot_const_known[idx] = 0;
            slot_const_bits[idx] = 0;
        }
    }

    void mark_slot_and_origin(int vslot, IrType ty) noexcept {
        if (vslot < 0 || static_cast<size_t>(vslot) >= slot_type.size()) return;
        narrow_slot_type(vslot, ty);
        int16_t orig = slot_origin_local[static_cast<size_t>(vslot)];
        if (orig >= 0 && static_cast<size_t>(orig) < slot_type.size()) {
            narrow_slot_type(orig, ty);
        }
    }

    bool operator==(const IrFlowState& o) const noexcept {
        if (reachable != o.reachable ||
            cluster_checked != o.cluster_checked ||
            slot_type != o.slot_type ||
            slot_origin_local != o.slot_origin_local ||
            slot_const_known != o.slot_const_known) {
            return false;
        }
        for (size_t i = 0; i < slot_type.size(); ++i) {
            if (slot_const_known[i] != 0 && slot_const_bits[i] != o.slot_const_bits[i]) return false;
        }
        return true;
    }

    // Lattice meet (intersection of facts across CFG join edges)
    static IrFlowState meet(const IrFlowState& a, const IrFlowState& b) {
        if (!a.reachable) return b;
        if (!b.reachable) return a;
        IrFlowState r;
        size_t n = std::min(a.slot_type.size(), b.slot_type.size());
        r.init(n);
        r.reachable = true;
        r.cluster_checked = a.cluster_checked && b.cluster_checked;
        for (size_t i = 0; i < n; ++i) {
            if (a.slot_type[i] == b.slot_type[i]) {
                r.slot_type[i] = a.slot_type[i];
            }
            if (a.slot_origin_local[i] == b.slot_origin_local[i]) {
                r.slot_origin_local[i] = a.slot_origin_local[i];
            }
            if (a.slot_const_known[i] && b.slot_const_known[i] && a.slot_const_bits[i] == b.slot_const_bits[i]) {
                r.slot_const_known[i] = 1;
                r.slot_const_bits[i] = a.slot_const_bits[i];
            }
        }
        return r;
    }
};

enum class IrHoistKind : uint8_t {
    GuardClusterValid = 0,
    GuardSlotType,
    InvariantGlobalLoad,
    InvariantUpvalLoad,
};

struct IrHoistItem {
    IrHoistKind kind = IrHoistKind::GuardClusterValid;
    int32_t loop_header_bb = -1;
    int16_t vslot = -1;
    int16_t hoist_slot = -1;       // 0..num_licm_slots-1 for InvariantGlobalLoad / InvariantUpvalLoad
    bool    is_box = false;        // true for OP_UPVAL_BOX_REF, false for OP_UPVAL_REF
    IrType req_type = IrType::Unknown;
    uint32_t index = 0;            // global idx or upval idx
    VariableObj* var_ptr = nullptr;// for InvariantGlobalLoad
    uint32_t deopt_pc = 0;         // pc to deopt to if hoisted guard fails
    uint16_t deopt_sd = 0;
};

struct IrDeoptState {
    uint32_t bc_pc = 0;
    uint16_t sd = 0;
};

// Strong zero-cost operand index wrappers preventing local/upval/global/const confusion.
struct LocalSlot { uint32_t v; };
struct UpvalIdx  { uint32_t v; };
struct GlobalIdx { uint32_t v; };
struct ConstIdx  { uint32_t v; };
struct CallArgc  { uint32_t v; };

// Checked typed instruction decoders (assert OperandKind under !NDEBUG / ASan).
static inline LocalSlot dec_local_slot(uint32_t insn) noexcept {
    assert(op_operand_kind(dec_op(insn)) == OperandKind::LocalIdx);
    return LocalSlot{dec_u24(insn)};
}
static inline UpvalIdx dec_upval_idx(uint32_t insn) noexcept {
    assert(op_operand_kind(dec_op(insn)) == OperandKind::UpvalIdx);
    return UpvalIdx{dec_u24(insn)};
}
static inline GlobalIdx dec_global_idx(uint32_t insn) noexcept {
    assert(op_operand_kind(dec_op(insn)) == OperandKind::GlobalIdx);
    return GlobalIdx{dec_u24(insn)};
}
static inline ConstIdx dec_const_idx(uint32_t insn) noexcept {
    assert(op_operand_kind(dec_op(insn)) == OperandKind::ConstIdx);
    return ConstIdx{dec_u24(insn)};
}
static inline CallArgc dec_call_argc(uint32_t insn) noexcept {
    uint8_t op = dec_op(insn);
    assert(op == OP_CALL || op == OP_TAIL_CALL);
    (void)op;
    return CallArgc{dec_u24(insn)};
}

// Single-source-of-truth opcode effect table shared across Pass 1, Pass 2 (LICM), and Codegen.
struct OpEffects {
    bool may_call_scheme = false;     // Can invoke arbitrary Scheme code (GOOPS generic, macro, port callback)
    bool may_mutate_globals = false;  // Can mutate module obarray / global bindings / invalidate guards
};

static constexpr OpEffects op_effects(uint8_t op) noexcept {
    switch (op) {
    case OP_MACRO_EXPAND:
    case OP_TAIL_MACRO_EXPAND:
    case OP_EXEC_DYNAMIC_BODY:
    case OP_TAIL_EXEC_DYNAMIC_BODY:
    case OP_SET_DYNAMIC:
    case OP_TAIL_SET_DYNAMIC:
        return OpEffects{true, true};
    case OP_GLOBAL_SET:
    case OP_SET_CAR:
    case OP_SET_CDR:
        return OpEffects{false, true};
    default:
        return OpEffects{false, false};
    }
}

// Strong pass stage machine preventing downstream IR passes from assuming uncomputed invariants.
enum class IrPassStage : uint8_t {
    Raw = 0,
    Typed,
    LicmDone,
    Lowered,
};

struct DataflowResult {
    bool converged = false;
};

static inline bool is_valid_preheader_terminator(uint8_t op) noexcept {
    FlowKind f = op_flow_kind(op);
    if (f == FlowKind::CondBranch || f == FlowKind::Return) return false;
    if (op == OP_REIFY_ENV || op == OP_MACRO_EXPAND ||
        op == OP_EXEC_DYNAMIC_BODY || op == OP_SET_DYNAMIC) {
        return false;
    }
    return true;
}

struct IrInst {
    uint32_t bc_pc = 0;
    uint32_t word0 = 0;
    uint8_t  op = 0;
    bool     skip_op = false;       // producer elided by PrepassInfo
    bool     dead = false;          // eliminated by Pass 3 DCE
    int16_t  sd_before = 0;
    int16_t  sd_after = 0;

    // Checked typed operand accessors (assert OperandKind under -UNDEBUG / ASan)
    LocalSlot local_slot() const noexcept {
        assert(op_operand_kind(op) == OperandKind::LocalIdx);
        return LocalSlot{dec_u24(word0)};
    }
    UpvalIdx upval_idx() const noexcept {
        assert(op_operand_kind(op) == OperandKind::UpvalIdx);
        return UpvalIdx{dec_u24(word0)};
    }
    GlobalIdx global_idx() const noexcept {
        assert(op_operand_kind(op) == OperandKind::GlobalIdx);
        return GlobalIdx{dec_u24(word0)};
    }
    ConstIdx const_idx() const noexcept {
        assert(op_operand_kind(op) == OperandKind::ConstIdx);
        return ConstIdx{dec_u24(word0)};
    }

    // Pass 1 & 2 type/cluster-guard annotations (arith/core guards are NEVER elided — always emitted from bytecode_ops.def!)
    bool     elide_cluster_guard = false;
    bool     elide_a_type_check = false;
    bool     elide_b_type_check = false;
    IrType   a_known_type = IrType::Unknown;
    IrType   b_known_type = IrType::Unknown;

    // Pass 2 LICM load hoisting annotation (0..num_licm_slots-1 if value was hoisted to preheader slot)
    int16_t  licm_hoist_slot = -1;

    // Pass 3 copy/constant folding annotations
    bool     const_fold_valid = false;
    uint64_t const_fold_bits = 0;

    // Explicit deopt snapshot for IR Verifier & ARM64 backend
    IrDeoptState deopt;
};

struct IrBlock {
    int32_t id = 0;
    uint32_t start_pc = 0;
    uint32_t end_pc = 0;
    int16_t entry_sd = -1;
    int16_t exit_sd = -1;
    int32_t idom = -1;
    uint16_t loop_depth = 0;
    bool is_loop_header = false;
    std::vector<IrInst> insts;
    std::vector<int32_t> preds;
    std::vector<int32_t> succs;
    IrFlowState in_state;
    IrFlowState out_state;
    // Edge-specific refined states parallel to succs[] (e.g., branch true/false predicate refinement!)
    std::vector<IrFlowState> succ_edge_states;
    // LICM guards/loads hoisted to run at the END of this preheader block before jumping to loop header
    std::vector<IrHoistItem> preheader_hoists;
};

struct IrLoop {
    int32_t header_bb = -1;
    int32_t preheader_bb = -1; // >=0 if unique non-back-edge predecessor block exists
    std::vector<int32_t> latch_bbs;
    std::vector<int32_t> blocks;
    std::vector<uint8_t> block_set;
    std::vector<uint8_t> written_locals;
    bool can_invalidate_cluster = false;
    bool can_mutate_globals = false;
    bool can_mutate_upvals = false;
    bool has_call = false;
};

struct IrFunc {
    BytecodeObj* bc = nullptr;
    const PrepassInfo* prepass = nullptr;
    int num_locals = 0;
    int stack_base_slot = 0;
    int total_slots = 0;
    int num_licm_slots = 0;
    bool valid = false;
    IrPassStage stage = IrPassStage::Raw;
    bool verified_pre_opt = false;
    bool verified_post_opt = false;

    std::vector<IrBlock> blocks;
    std::vector<int32_t> pc_to_bb;         // bytecode word index -> IrBlock id (-1 if unreachable)
    std::vector<int32_t> pc_to_inst_idx;   // bytecode word index -> index inside blocks[bb].insts (-1 if none)
    std::vector<IrLoop> loops;
    IrOptStats stats;

    const IrInst* inst_at_pc(size_t pc) const noexcept {
        if (pc >= pc_to_bb.size()) return nullptr;
        int32_t bb = pc_to_bb[pc];
        int32_t ii = pc_to_inst_idx[pc];
        if (bb < 0 || ii < 0) return nullptr;
        return &blocks[static_cast<size_t>(bb)].insts[static_cast<size_t>(ii)];
    }

    const IrBlock* block_at_pc(size_t pc) const noexcept {
        if (pc >= pc_to_bb.size()) return nullptr;
        int32_t bb = pc_to_bb[pc];
        if (bb < 0) return nullptr;
        return &blocks[static_cast<size_t>(bb)];
    }
};

// Typed Mid-End IR Pipeline API
bool build_ir(BytecodeObj* bc, const PrepassInfo& prepass, int num_locals, int stack_base_slot, IrFunc& out);
bool optimize_ir(IrFunc& fn, const IrOptConfig& cfg = IrOptConfig::get(), int max_licm_slots = 4);
bool verify_ir(const IrFunc& fn, std::string* err_out = nullptr);

// Individual passes (also callable directly for unit tests & A/B verification)
void run_pass_cfg_type_prop(IrFunc& fn);
void run_pass_licm(IrFunc& fn, int max_licm_slots = 4);
void run_pass_copy_dce(IrFunc& fn);

// Shared mid-end pass helpers (defined in jit_ir_types.cpp)
struct LastPredInfo {
    bool valid = false;
    int16_t target_local = -1;
    IrType true_type = IrType::Unknown;
    bool inverted = false;
};

void transfer_inst(IrFunc& fn, IrInst& inst, IrFlowState& st, LastPredInfo& pred_info, bool annotate);

// Single-source-of-truth predicates shared between IR optimizers (Pass 1/3) and Pass 4 verifier:
inline bool is_pure_producer_for_dce(uint8_t op) noexcept {
    switch (op) {
    case OP_CONST:
    case OP_FIXNUM:
    case OP_TRUE:
    case OP_FALSE:
    case OP_NIL:
    case OP_UNSPEC:
    case OP_LOCAL_REF:
    case OP_DUP:
    case OP_UPVAL_REF:
        return true;
    default:
        return false;
    }
}

bool can_elide_cluster_guard(const IrFunc& fn, const IrInst& inst) noexcept;

} // namespace guile::jit

#endif // defined(__aarch64__) && defined(__APPLE__)
