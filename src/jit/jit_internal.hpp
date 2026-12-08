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


#include "guile_cpp/vm.hpp"
#include "guile_cpp/bytecode_ops.hpp"

#if defined(__aarch64__) && defined(__APPLE__)

#include "arm64_asm.hpp"
#include <sys/mman.h>
#include <pthread.h>
#include <libkern/OSCacheControl.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <unordered_map>
#include <vector>

namespace guile {

// Explicit side-exit deoptimization descriptor (used by mid-loop invalidation -> Bytecode VM resume)
struct DeoptPoint {
    BytecodeObj* bc = nullptr;
    uint32_t bc_pc = 0;         // Exact BytecodeObj::code word index to resume at
    uint16_t num_locals = 0;    // Number of local slots in this frame
    uint16_t stack_depth = 0;   // Number of operand stack slots live above locals
    int16_t  self_slot = -1;    // Virtual slot holding ClosureObj* (or -1)
    uint16_t num_reg_slots = 0; // Virtual slots [0..num_reg_slots) live in reg file
    uint32_t spill_base_off = 0;// SP byte offset where spill slots begin
    int16_t  reg_vslots[7] = {0, 1, 2, 3, 4, 5, 6}; // Virtual slot mapped to FRAME_REGS[0..6] (-1 = unused)
    bool     zero_frame = false;
    bool     args_in_arg_regs = false; // True at CallKind::Self tail-loop (locals 0..arity-1 live in X0..X5)
    bool     is_uncommon_trap = false; // True for cold Indirect/DeoptCall traps (auto-blacklist if hot)
};

struct JitCluster {
    uint64_t id = 0; // Monotonic unique ID (prevents zombie pointer-reuse ABA across GC)
    uint32_t valid = 1;
    bool zombie = false;
    bool marked = false;
    uint8_t* code = nullptr;
    size_t bytes = 0;
    struct Member {
        BytecodeObj* bc = nullptr;
        uint32_t* fast_entry = nullptr;
        uintptr_t code_lo = 0;
        uintptr_t code_hi = 0;
        VariableObj* owner_var = nullptr;
        SCM root_cl = SCM_BOOL_F;
    };
    std::vector<Member> members;
    std::vector<VariableObj*> guarded_vars;
    std::vector<SymbolObj*> guarded_syms;
    std::vector<JitCluster*> ext_callees;
    std::vector<JitCluster*> pinned_callees; // Retained across invalidation so on-stack zombies pin callee code
    std::vector<JitCluster*> ext_callers;
    struct CallRetSite {
        uint32_t ret_word_off = 0;
        uint32_t deopt_id = 0;
        uintptr_t ret_addr = 0;
    };
    std::vector<DeoptPoint> deopt_points;
    std::vector<CallRetSite> call_ret_sites;
    std::vector<SCM> inline_roots; // Embedded SCM constants/boxes inlined into JIT code (GC-rooted!)
};

namespace jit {

// ============================================================================
// Warning-free field offset helpers for Obj-derived structs
// ============================================================================

static inline uint32_t pair_car_offset() noexcept {
    static const PairObj dummy{SCM_BOOL_F, SCM_BOOL_F};
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.car) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t pair_cdr_offset() noexcept {
    static const PairObj dummy{SCM_BOOL_F, SCM_BOOL_F};
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.cdr) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t box_val_offset() noexcept {
    static const BoxObj dummy{SCM_BOOL_F};
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.val) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t variable_value_offset() noexcept {
    static const VariableObj dummy{SCM_BOOL_F};
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.value) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t closure_bytecode_offset() noexcept {
    static const ClosureObj dummy{SCM_EOL, SCM_EOL, SCM_EOL};
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.bytecode) - reinterpret_cast<const char*>(&dummy));
}
static constexpr uint16_t JIT_MAX_UPVALS = 256;

static inline uint32_t closure_upvals_offset() noexcept {
    static const ClosureObj dummy{SCM_EOL, SCM_EOL, SCM_EOL};
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(dummy.inline_upvals_ptr()) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t closure_upvals_vec_offset() noexcept {
    static const ClosureObj dummy{SCM_EOL, SCM_EOL, SCM_EOL};
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.full_upvals()) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t bc_jit_code_int_offset() noexcept {
    static const BytecodeObj dummy;
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.jit_code_int) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t bc_arity_req_offset() noexcept {
    static const BytecodeObj dummy;
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.arity_req) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t bc_has_rest_offset() noexcept {
    static const BytecodeObj dummy;
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.has_rest) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t bc_jit_can_bailout_offset() noexcept {
    static const BytecodeObj dummy;
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.jit_can_bailout) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t bc_has_param_call_offset() noexcept {
    static const BytecodeObj dummy;
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.has_param_call) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t bc_all_locals_boxed_offset() noexcept {
    static const BytecodeObj dummy;
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.all_locals_boxed) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t real_val_offset() noexcept {
    static const RealObj dummy{0.0};
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.val) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t vector_elts_offset() noexcept {
    static const VectorObj dummy(3, SCM_BOOL_F);
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.elts) - reinterpret_cast<const char*>(&dummy));
}
static inline bool vector_layout_verified() noexcept {
    static const bool ok = []() {
        VectorObj dummy(3, SCM_BOOL_F);
        WeakVectorObj wdummy(3, SCM{});
        const auto* raw = reinterpret_cast<const uintptr_t*>(&dummy.elts);
        const auto* wraw = reinterpret_cast<const uintptr_t*>(&wdummy.elts);
        ptrdiff_t v_off = reinterpret_cast<const char*>(&dummy.elts) - reinterpret_cast<const char*>(&dummy);
        ptrdiff_t w_off = reinterpret_cast<const char*>(&wdummy.elts) - reinterpret_cast<const char*>(&wdummy);
        return v_off == w_off &&
               raw[0] == reinterpret_cast<uintptr_t>(dummy.elts.data()) &&
               raw[1] == reinterpret_cast<uintptr_t>(dummy.elts.data() + 3) &&
               wraw[0] == reinterpret_cast<uintptr_t>(wdummy.elts.data()) &&
               wraw[1] == reinterpret_cast<uintptr_t>(wdummy.elts.data() + 3);
    }();
    return ok;
}
static inline uint32_t obj_extra_offset() noexcept {
    static const PairObj dummy{SCM_EOL, SCM_EOL};
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.extra) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t struct_slots_count_offset() noexcept {
    static const StructObj dummy;
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.slots) - reinterpret_cast<const char*>(&dummy)) +
        InlineStructSlots::offset_of_count();
}
static inline uint32_t struct_slots_overflow_offset() noexcept {
    static const StructObj dummy;
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.slots) - reinterpret_cast<const char*>(&dummy)) +
        InlineStructSlots::offset_of_overflow();
}
static inline uint32_t struct_slots_inline_offset() noexcept {
    static const StructObj dummy;
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.slots) - reinterpret_cast<const char*>(&dummy)) +
        InlineStructSlots::offset_of_inline();
}
static inline uint64_t make_bump_struct_hdr1() noexcept {
    return static_cast<uint64_t>(static_cast<uint16_t>(ObjTag::Struct))
         | (static_cast<uint64_t>(OBJ_FLAG_BUMP) << 24);
}
static inline bool struct_layout_verified() noexcept {
    static const bool ok = []() {
        StructObj dummy;
        auto base = reinterpret_cast<const char*>(&dummy);
        auto slots_off = static_cast<size_t>(reinterpret_cast<const char*>(&dummy.slots) - base);
        return (reinterpret_cast<const char*>(&dummy.vtable) - base) == 16 &&
               (slots_off + InlineStructSlots::offset_of_count()) == 32 &&
               (slots_off + InlineStructSlots::offset_of_overflow_cap()) == 36 &&
               (slots_off + InlineStructSlots::offset_of_overflow()) == 40 &&
               (slots_off + InlineStructSlots::offset_of_inline()) == 48 &&
               StructObj::COMPACT_HDR_SIZE == 48;
    }();
    return ok;
}
static inline uint32_t string_len_offset() noexcept {
    return StringObj::offset_of_len();
}
static inline uint32_t string_data_ptr_offset() noexcept {
    return StringObj::offset_of_data_ptr();
}
static inline uint32_t struct_vtable_offset() noexcept {
    static const StructObj dummy;
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.vtable) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t hashtab_buckets_offset() noexcept {
    static const HashTableObj dummy(31, WeakKind::None);
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.buckets) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t hashtab_weak_offset() noexcept {
    static const HashTableObj dummy(31, WeakKind::None);
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.weak) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t hashtab_is_mod_offset() noexcept {
    static const HashTableObj dummy(31, WeakKind::None);
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.is_module_obarray) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t hashtab_count_offset() noexcept {
    static const HashTableObj dummy(31, WeakKind::None);
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.count) - reinterpret_cast<const char*>(&dummy));
}
static inline uint32_t hashtab_structural_epoch_offset() noexcept {
    static const HashTableObj dummy(31, WeakKind::None);
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.structural_epoch) - reinterpret_cast<const char*>(&dummy));
}
static inline bool hashtab_layout_verified() noexcept {
    static const bool ok = []() {
        HashTableObj dummy(32, WeakKind::None);
        const auto* raw = reinterpret_cast<const uintptr_t*>(&dummy.buckets);
        return raw[0] == reinterpret_cast<uintptr_t>(dummy.buckets.data()) &&
               raw[1] == reinterpret_cast<uintptr_t>(dummy.buckets.data() + 32);
    }();
    return ok;
}
static inline uint32_t symbol_hash_offset() noexcept {
    static const SymbolObj dummy("x", 0);
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.hash) - reinterpret_cast<const char*>(&dummy));
}
static inline uint64_t make_bump_box_hdr1() noexcept {
    return static_cast<uint64_t>(static_cast<uint16_t>(ObjTag::Box))
         | (static_cast<uint64_t>(OBJ_FLAG_BUMP) << 24);
}

// ============================================================================
// Unified Compact Closure & BumpArena Header Helpers (shared with Heap::BumpArena!)
//   Compact Closure layout (identical prefix to ClosureObj!):
//     +0:  void*        jit_code    (ARM64 int_entry; bit 0 == 0 always!)
//     +8:  ObjTag       tag         (uint16_t: ObjTag::Closure)
//     +10: uint8_t      gc_mark     (0)
//     +11: uint8_t      flags       (OBJ_FLAG_BUMP | OBJ_FLAG_COMPACT_CLOSURE | OBJ_FLAG_JIT_FAST | (arity_req << 2))
//     +12: uint8_t      arity_req   (0..6)
//     +13: uint8_t      upval_cnt   (0..INLINE_UPVAL_CAP)
//     +14: uint16_t     alloc_size  (24 + 8 * upval_cnt, always multiple of 8)
//     +16: SCM          bytecode    (same offset as ClosureObj::bytecode!)
//     +24: SCM          upvals[...] (same offset as ClosureObj::inline_upvals[0]!)
// ============================================================================

static inline uint32_t compact_closure_size(uint16_t nuv) noexcept {
    return static_cast<uint32_t>(ClosureObj::compact_size_for(static_cast<uint8_t>(nuv)));
}

static inline uint64_t make_compact_closure_hdr1(uint8_t arity_req, uint8_t nuv, bool jit_fast = true) noexcept {
    uint8_t fl = ClosureObj::make_compact_flags(arity_req, jit_fast);
    uint32_t ex = ClosureObj::make_compact_extra(arity_req, nuv);
    return static_cast<uint64_t>(static_cast<uint16_t>(ObjTag::Closure))
         | (static_cast<uint64_t>(fl) << 24)
         | (static_cast<uint64_t>(ex) << 32);
}

static inline uint32_t make_compact_closure_tag_flags32(uint8_t arity_req) noexcept {
    uint8_t fl = ClosureObj::make_compact_flags(arity_req, true);
    return static_cast<uint32_t>(static_cast<uint16_t>(ObjTag::Closure))
         | (static_cast<uint32_t>(fl) << 24);
}

static inline uint64_t make_bump_pair_hdr1() noexcept {
    return static_cast<uint64_t>(static_cast<uint16_t>(ObjTag::Pair))
         | (static_cast<uint64_t>(OBJ_FLAG_BUMP) << 24);
}

static inline uint64_t make_bump_real_hdr1() noexcept {
    return static_cast<uint64_t>(static_cast<uint16_t>(ObjTag::Real))
         | (static_cast<uint64_t>(OBJ_FLAG_BUMP) << 24);
}

struct JitCtx {
    uintptr_t                     stack_limit;       // +0
    BumpCursor*                   bump_cursor;       // +8   (&vm().heap().bump_!)
    Heap*                         heap;              // +16  (&vm().heap()!)
    uintptr_t                     ext_fp;            // +24
    const uint32_t*               cluster_valid_ptr; // +32  (&root_cluster->valid)
    void*                         gc_refill_tramp;   // +40
    void*                         resolve_tramp;     // +48
    void*                         slow_op_tramp;     // +56
    const volatile sig_atomic_t*  sig_pending_ptr;   // +64  (&g_any_sig_pending)
    void*                         deopt_tramp;       // +72  (explicit mid-function OSR deopt trampoline)
    uint64_t                      call_args[16];     // +80..+207 (for args 6..15, SLOW_CALL_SUBR)
    uint64_t                      fallback_var;      // +208 (VariableObj* for rebound primitive fallback)
    uint8_t                       arith_rebound;     // +216 (1 if !vm().fast_arith_ok after slow_op)
    uint8_t                       core_rebound;      // +217 (1 if !vm().fast_core_ok after slow_op)
    uint8_t                       sig_bailout;       // +218 (1 if pure JIT unwound to deliver signals)
    uint8_t                       deopt_unwound_to_ext; // +219 (1 if multi-frame OSR ran all caller frames up to ext_fp)
    uint8_t                       pad_[4];
    uint64_t                      tmp_upvals[JIT_MAX_UPVALS]; // +224..+2271 (for SLOW_MAKE_CLOSURE)
    std::exception_ptr            pending_exc;
    SCM                           root_cl = SCM_BOOL_F;
    BytecodeObj*                  root_bc = nullptr;
    JitCluster*                   root_cluster = nullptr;
    uint64_t                      entry_fast_sym_epoch = 0;
};

static_assert(offsetof(JitCtx, stack_limit) == 0);
static_assert(offsetof(JitCtx, bump_cursor) == 8);
static_assert(offsetof(JitCtx, heap) == 16);
static_assert(offsetof(JitCtx, ext_fp) == 24);
static_assert(offsetof(JitCtx, cluster_valid_ptr) == 32);
static_assert(offsetof(JitCtx, gc_refill_tramp) == 40);
static_assert(offsetof(JitCtx, resolve_tramp) == 48);
static_assert(offsetof(JitCtx, slow_op_tramp) == 56);
static_assert(offsetof(JitCtx, sig_pending_ptr) == 64);
static_assert(offsetof(JitCtx, deopt_tramp) == 72);
static_assert(offsetof(JitCtx, call_args) == 80);
static_assert(offsetof(JitCtx, fallback_var) == 208);
static_assert(offsetof(JitCtx, arith_rebound) == 216);
static_assert(offsetof(JitCtx, core_rebound) == 217);
static_assert(offsetof(JitCtx, sig_bailout) == 218);
static_assert(offsetof(JitCtx, deopt_unwound_to_ext) == 219);
static_assert(offsetof(JitCtx, tmp_upvals) == 224);

// RAII guard syncing VM rebound flags back into JitCtx on slow-op / deopt / indirect-call exit.
struct ReboundSyncGuard {
    JitCtx* c;
    VM& vm_ref;
    ~ReboundSyncGuard() noexcept {
        if (!vm_ref.fast_arith_ok || vm_ref.fast_sym_epoch != c->entry_fast_sym_epoch) c->arith_rebound = 1;
        if (!vm_ref.fast_core_ok || vm_ref.fast_sym_epoch != c->entry_fast_sym_epoch) c->core_rebound = 1;
    }
};


// Minimal non-deopting slow-path helpers for JIT runtime infrastructure
// (all cold Scheme opcode fallbacks use explicit DeoptStub -> jit_deopt_c -> Bytecode VM!).
enum SlowOpKind : uint32_t {
    SLOW_STACK_OVERFLOW = 1,
    SLOW_VEC_SET,          // Fast non-tenuring young-gen write barrier for in-bounds VectorObj!
    SLOW_DELIVER_SIGNALS,  // Async signal delivery + cluster invalidation check (returns JIT_DEOPT)
    SLOW_SET_CAR,          // Fast non-tenuring write barrier for PairObj::car
    SLOW_SET_CDR,          // Fast non-tenuring write barrier for PairObj::cdr
    SLOW_BOX_SET,          // Fast non-tenuring write barrier for BoxObj::val
    SLOW_CELL_CAR_SET,     // Upval CellCar write barrier + env_cell_upval_links sync
    SLOW_CELL_CDR_SET,     // Upval CellCdr write barrier + env_cell_upval_links sync
    SLOW_CALL_SUBR,        // Fast direct leaf C++ SubrObj call (non-tenuring; JIT_DEOPT on Soft port)
    SLOW_GLOBAL_SET,       // Global variable set! (write barrier + dependency invalidation)
    SLOW_MAKE_CLOSURE,     // General ClosureObj allocation (>8 upvals, has_rest, arity>6, or non-cluster child)
    SLOW_NUM_CMP,          // Bignum/Real/Mixed numeric comparison (=, <, <=, >, >=) without deopt
    SLOW_ARITH_BINOP,      // Exact Bignum/Fixnum +, -, * without deopt
};


struct JitWriteGuard {
    JitWriteGuard() noexcept { pthread_jit_write_protect_np(0); }
    ~JitWriteGuard() noexcept { pthread_jit_write_protect_np(1); }
    JitWriteGuard(const JitWriteGuard&) = delete;
    JitWriteGuard& operator=(const JitWriteGuard&) = delete;
};

struct JitCodePool {
    static constexpr size_t DEFAULT_SLAB_SIZE = 8 * 1024 * 1024;  // 8 MB per slab
    static constexpr size_t MAX_TOTAL_BYTES   = 512 * 1024 * 1024; // 512 MB cap
    struct FreeBlock {
        size_t off;
        size_t len;
    };
    struct Slab {
        uint8_t* base = nullptr;
        size_t size = 0;
        size_t tramp_end = 0; // Permanent trampoline/veneer prefix
        void* redispatch_veneer = nullptr; // Per-slab ±128MB-reachable veneer to global redispatch
        std::vector<FreeBlock> free_list;
    };
    std::vector<Slab> slabs;
    size_t total_mapped = 0;
    bool warned_full = false;
    void* global_redispatch_ = nullptr;

    void set_global_redispatch(void* target) noexcept {
        global_redispatch_ = target;
    }

    void* redispatch_target_for(void* fast_entry) noexcept {
        if (!global_redispatch_) return nullptr;
        uintptr_t addr = reinterpret_cast<uintptr_t>(fast_entry);
        for (const auto& s : slabs) {
            uintptr_t lo = reinterpret_cast<uintptr_t>(s.base);
            if (addr >= lo && addr < lo + s.size) {
                return s.redispatch_veneer ? s.redispatch_veneer : global_redispatch_;
            }
        }
        return global_redispatch_;
    }

    bool map_new_slab(size_t min_bytes = DEFAULT_SLAB_SIZE) noexcept {
        bool need_veneer = (!slabs.empty() && global_redispatch_ != nullptr);
        size_t need = min_bytes + (need_veneer ? 16u : 0u);
        if (need < min_bytes) return false;
        size_t sz = DEFAULT_SLAB_SIZE;
        if (need > sz) {
            constexpr size_t PAGE = 16384;
            sz = (need + PAGE - 1) & ~(PAGE - 1);
            if (sz < need) return false;
        }
        if (total_mapped + sz > MAX_TOTAL_BYTES) return false;
        void* p = mmap(nullptr, sz, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0);
        if (p == MAP_FAILED) return false;
        try {
            Slab s;
            s.base = static_cast<uint8_t*>(p);
            s.size = sz;
            s.tramp_end = 0;
            if (need_veneer) {
                // Emit 16-byte local veneer at offset 0 of every secondary slab:
                //   ldr x16, [pc, #8]  (0x58000050)
                //   br  x16            (0xD61F0200)
                //   .quad global_redispatch_
                uint32_t veneer[4];
                veneer[0] = 0x58000050u;
                veneer[1] = 0xD61F0200u;
                uint64_t tgt = reinterpret_cast<uint64_t>(global_redispatch_);
                std::memcpy(&veneer[2], &tgt, sizeof(tgt));
                {
                    JitWriteGuard wg;
                    std::memcpy(s.base, veneer, sizeof(veneer));
                }
                sys_icache_invalidate(s.base, sizeof(veneer));
                s.redispatch_veneer = s.base;
                s.tramp_end = 16;
                s.free_list.push_back({16, sz - 16});
            } else {
                s.free_list.push_back({0, sz});
            }
            slabs.push_back(std::move(s));
            total_mapped += sz;
            warned_full = false;
            return true;
        } catch (...) {
            munmap(p, sz);
            return false;
        }
    }

    bool ensure_mapped() noexcept {
        if (!slabs.empty()) return true;
        return map_new_slab(DEFAULT_SLAB_SIZE);
    }

    void* emit_tramp(const uint32_t* words, size_t count) noexcept {
        if (!ensure_mapped()) return nullptr;
        Slab& s = slabs[0];
        size_t bytes = count * 4;
        size_t aligned = (bytes + 15) & ~size_t(15);
        // Carve permanent trampoline from the very first free block at tramp_end
        if (s.free_list.empty() || s.free_list[0].off != s.tramp_end || s.free_list[0].len < aligned) return nullptr;
        void* dst = s.base + s.tramp_end;
        {
            JitWriteGuard wg;
            std::memcpy(dst, words, bytes);
        }
        sys_icache_invalidate(dst, bytes);
        s.tramp_end += aligned;
        s.free_list[0].off += aligned;
        s.free_list[0].len -= aligned;
        if (s.free_list[0].len == 0) s.free_list.erase(s.free_list.begin());
        return dst;
    }

    void* emit_into_slab(Slab& s, const uint32_t* words, size_t bytes, size_t aligned, size_t& out_aligned) noexcept {
        for (size_t i = 0; i < s.free_list.size(); ++i) {
            if (s.free_list[i].len >= aligned) {
                size_t off = s.free_list[i].off;
                if (s.free_list[i].len == aligned) {
                    s.free_list.erase(s.free_list.begin() + static_cast<ptrdiff_t>(i));
                } else {
                    s.free_list[i].off += aligned;
                    s.free_list[i].len -= aligned;
                }
                void* dst = s.base + off;
                {
                    JitWriteGuard wg;
                    std::memcpy(dst, words, bytes);
                }
                sys_icache_invalidate(dst, bytes);
                out_aligned = aligned;
                return dst;
            }
        }
        return nullptr;
    }

    // Try existing slabs without growing (so caller can GC dead clusters before mapping a new slab)
    void* emit_code(const uint32_t* words, size_t count, size_t& out_aligned) noexcept {
        if (!ensure_mapped()) return nullptr;
        size_t bytes = count * 4;
        size_t aligned = (bytes + 15) & ~size_t(15);
        for (auto& s : slabs) {
            if (void* dst = emit_into_slab(s, words, bytes, aligned, out_aligned)) {
                return dst;
            }
        }
        return nullptr;
    }

    // Grow pool with a new MAP_JIT slab if existing slabs are full of live clusters
    void* emit_code_grow(const uint32_t* words, size_t count, size_t& out_aligned) noexcept {
        size_t bytes = count * 4;
        size_t aligned = (bytes + 15) & ~size_t(15);
        if (!map_new_slab(aligned)) {
            if (!warned_full && vm().jit_verbose) {
                warned_full = true;
                std::fprintf(stderr, "[guile-jit] warning: JIT code pool reached cap (%zu bytes)\n", total_mapped);
            }
            return nullptr;
        }
        return emit_into_slab(slabs.back(), words, bytes, aligned, out_aligned);
    }

    void free_code(void* ptr, size_t aligned) noexcept {
        if (!ptr || aligned == 0) return;
        uintptr_t p = reinterpret_cast<uintptr_t>(ptr);
        for (size_t si = 0; si < slabs.size(); ++si) {
            Slab& s = slabs[si];
            uintptr_t b = reinterpret_cast<uintptr_t>(s.base);
            if (p < b + s.tramp_end || p + aligned > b + s.size) continue;
            size_t off = static_cast<size_t>(p - b);
            auto it = std::lower_bound(s.free_list.begin(), s.free_list.end(), off,
                                       [](const FreeBlock& fb, size_t v) { return fb.off < v; });
            try {
                it = s.free_list.insert(it, FreeBlock{off, aligned});
            } catch (...) {
                // Under OOM, leave block unreturned rather than calling std::terminate in noexcept free_code.
                return;
            }
            // Coalesce with next
            if (it + 1 != s.free_list.end() && it->off + it->len == (it + 1)->off) {
                it->len += (it + 1)->len;
                s.free_list.erase(it + 1);
            }
            // Coalesce with prev
            if (it != s.free_list.begin() && (it - 1)->off + (it - 1)->len == it->off) {
                (it - 1)->len += it->len;
                s.free_list.erase(it);
            }
            warned_full = false;
            // Release completely empty non-primary slabs back to OS
            if (si > 0 && s.free_list.size() == 1 &&
                s.free_list[0].off == s.tramp_end && s.free_list[0].len == s.size - s.tramp_end) {
                munmap(s.base, s.size);
                total_mapped -= s.size;
                slabs.erase(slabs.begin() + static_cast<ptrdiff_t>(si));
            }
            return;
        }
    }

    void reset() noexcept {
        global_redispatch_ = nullptr;
        if (slabs.empty()) return;
        // Release all extra slabs and reset slab 0
        for (size_t i = 1; i < slabs.size(); ++i) {
            munmap(slabs[i].base, slabs[i].size);
            total_mapped -= slabs[i].size;
        }
        slabs.resize(1);
        slabs[0].tramp_end = 0;
        slabs[0].redispatch_veneer = nullptr;
        slabs[0].free_list.clear();
        slabs[0].free_list.push_back({0, slabs[0].size});
        warned_full = false;
    }
};

struct JitDepState {
    std::unordered_map<VariableObj*, std::vector<JitCluster*>> var_deps;
    std::unordered_map<SymbolObj*, std::vector<JitCluster*>> sym_deps;
    std::vector<JitCluster*> active_clusters;
    std::vector<JitCluster*> zombie_clusters;
    bool has_zombies = false;
    bool forked_child = false;
};

struct JitTrampolines {
    void* gc_refill = nullptr;
    void* resolve = nullptr;
    void* slow_op = nullptr;
    void* redispatch = nullptr;
    void* deopt = nullptr;
    void* ret_only = nullptr;

    void ensure_init();
};

static constexpr int32_t EXT_ENTRY_FRAME_BYTES = 96;
static constexpr int32_t SLOW_OP_CALLER_FRAME_BYTES = 48;

// AAPCS64 trampoline prologue helper: always links X29 -> [SP] so stack walkers
// (jit_capture_frames_for_throw) never skip the innermost throwing JIT frame.
static inline void emit_tramp_prologue(Arm64Asm& a, int32_t frame_bytes) {
    a.stp_pre(X29, X30, SP, -frame_bytes);
    a.mov_fp_sp();
}

// Single source of truth for restoring the C++ callee-saved ext_entry frame
// (shared by Arm64FnEmitter::emit_ext_entry and deopt_tramp's unwound-to-ext path).
static inline void emit_ext_entry_restore(Arm64Asm& a) {
    a.ldp_off(X19, X20, SP, 16);
    a.ldp_off(X21, X22, SP, 32);
    a.ldp_off(X23, X24, SP, 48);
    a.ldp_off(X25, X26, SP, 64);
    a.ldp_off(X27, X28, SP, 80);
    a.ldp_post(X29, X30, SP, EXT_ENTRY_FRAME_BYTES);
    a.ret();
}

enum class CallKind : uint8_t {
    None = 0,
    Self,           // direct self-call (x6 unchanged, or 0-upval)
    ClusterDirect,  // direct call to another member of the same JIT cluster (statically guaranteed!)
    GuardedCluster, // speculative direct call to a cluster member with runtime bytecode==target_bc guard
    ExternalJit,    // direct call to an already-JITted global function (0-upval, guarded by VAR_FLAG_JIT_GUARD)
    SubrDirect,     // direct leaf C++ SubrObj call (guarded by VAR_FLAG_JIT_GUARD; never calls Scheme/call/cc)
    Indirect,       // runtime closure call via x6 (JitClosure fast-path + resolve_tramp slow-path)
};

struct CallInfo {
    CallKind kind = CallKind::None;
    int cluster_idx = -1;
    BytecodeObj* target_bc = nullptr;
    SubrObj* target_subr = nullptr;
    VariableObj* guard_var = nullptr;
    bool skip_callee_slot = false; // true when callee producer was elided (no stack slot allocated for it!)

    bool metadata_equals(const CallInfo& o) const noexcept {
        return kind == o.kind &&
               cluster_idx == o.cluster_idx &&
               target_bc == o.target_bc &&
               target_subr == o.target_subr &&
               guard_var == o.guard_var;
    }
};

struct PrepassInfo {
    bool ok = false;
    bool has_non_tail_call = false;
    bool has_nursery_alloc = false;
    bool has_side_effect = false;
    bool has_tail_indirect = false;
    bool calls_bailout_external = false;
    bool tail_calls_bailout_external = false;
    int max_sd = 0;
    bool has_self_loop = false;
    std::vector<int> sd_at;           // compacted stack depth before instruction pc (-1 = unreachable)
    std::vector<CallInfo> call_at;    // for OP_CALL / OP_TAIL_CALL
    std::vector<bool> skip_op_at;     // producer elided (global ref or self known-bc box ref)
    std::vector<VariableObj*> guarded_vars;
};

enum class LeafCmpKind : uint8_t {
    RegReg = 0,
    RegImm = 1,
};

struct LeafEarlyExit {
    bool valid = false;
    LeafCmpKind cmp_kind = LeafCmpKind::RegReg;
    uint16_t a_slot = 0;
    uint16_t b_slot = 0;
    int32_t imm = 0;
    Cond recurse_cond = COND_LT;
    size_t recurse_pc = 0;
    bool ret_is_local = true;
    uint16_t ret_slot = 0;
    uint64_t ret_imm_bits = 0;
};

static constexpr Reg ARG_REGS[6]        = {X0, X1, X2, X3, X4, X5};
static constexpr Reg ZERO_FRAME_REGS[14] = {X0, X1, X2, X3, X4, X5, X7, X8, X9, X10, X11, X12, X13, X14};
static constexpr Reg FRAME_REGS[7]      = {X19, X20, X21, X22, X23, X24, X25};

static inline uint32_t reg_to_mask_bit(Reg r) noexcept {
    if (r <= X15) return 1u << static_cast<uint32_t>(r);
    if (r >= X19 && r <= X25) return 1u << (16u + static_cast<uint32_t>(r - X19));
    return 0u;
}

struct ClusterMember {
    BytecodeObj* bc = nullptr;
    PrepassInfo info;
    std::vector<BytecodeObj*> upval_hint_bc;
    Label ext_entry_lbl;
    Label fast_entry_lbl;
    Label int_entry_lbl;
    int32_t ext_word_off = -1;
    int32_t fast_word_off = -1;
    int32_t int_word_off = -1;
    int32_t start_word_off = 0;
    int32_t end_word_off = 0;
    VariableObj* owner_var = nullptr;
    SCM root_cl = SCM_BOOL_F;
    bool mark_has_loop = false;
};

// Shared singletons (defined in jit_cluster.cpp / jit_arm64_emit.cpp)
JitCodePool& jit_pool();
JitDepState& jit_deps();
JitTrampolines& jit_tramps();

// Cluster lifecycle & transactional installer (jit_cluster.cpp)
void patch_fast_entry_to_redispatch(uint32_t* fast_entry) noexcept;
void invalidate_cluster(JitCluster* c) noexcept;

class ClusterInstaller {
public:
    static bool install(VM& v,
                        std::unique_ptr<JitCluster> cluster_owner,
                        const Arm64Asm& code_buf,
                        std::vector<ClusterMember>& members,
                        bool cluster_has_side_effect,
                        bool cluster_has_tail_indirect,
                        bool cluster_can_bailout,
                        bool cluster_has_non_tail_call) noexcept;
};

// Prepass & leaf early-exit analysis (jit_analysis.cpp)
bool run_prepass(ClosureObj* root_cl, BytecodeObj* bc, int my_cluster_idx,
                 const std::unordered_map<BytecodeObj*, int>& cluster_map,
                 const std::vector<BytecodeObj*>& upval_hint_bc,
                 PrepassInfo& info,
                 bool forbid_global_elision = false);
bool detect_leaf_early_exit(const BytecodeObj* bc, const PrepassInfo& info, LeafEarlyExit& out);

// Code emission (jit_arm64_emit.cpp)
bool jit_emit_cluster(Arm64Asm& a,
                      std::vector<ClusterMember>& members,
                      const std::unordered_map<BytecodeObj*, int>& cluster_map,
                      JitCluster* cluster,
                      bool& out_used_bailout);

// Runtime C helpers (jit_runtime.cpp)
void jit_bump_refill_c(JitCtx* ctx, uint64_t* saved_regs, uint32_t live_mask,
                       uintptr_t caller_fp, uint8_t* cur_ptr) noexcept;
uint64_t jit_slow_op_c(JitCtx* ctx, uint32_t kind, uint64_t a_bits, uint64_t b_bits, uint64_t c_bits) noexcept;
uint64_t jit_deopt_c(JitCtx* ctx, const uint64_t* saved_regs, uintptr_t caller_sp, uint32_t deopt_id) noexcept;
void* jit_resolve_indirect_c(JitCtx* ctx, uint64_t callee_bits, uint32_t nargs_flags, uint64_t* saved_args) noexcept;
void jit_capture_frames_for_throw(VM& v, JitCtx* ctx, uintptr_t start_fp) noexcept;

inline bool jit_bc_fast_ops_valid(const VM& v, const BytecodeObj* bc) noexcept {
    if (!bc || bc->has_shadowed_fast_op) return false;
    if (bc->fast_sym_epoch != 0 && bc->fast_sym_epoch != v.fast_sym_epoch) return false;
    return true;
}

inline bool jit_global_cache_valid(const VM& v, const BytecodeObj* bc, uint32_t gi) noexcept {
    if (gi >= bc->globals.size() || !is_variable(bc->globals[gi])) return false;
    if (bc->globals_mod_epoch != v.module_epoch) return false;
    if (gi < bc->global_syms.size() && gi < bc->global_epochs.size()) {
        SCM sym = bc->global_syms[gi];
        if (is_symbol(sym) && bc->global_epochs[gi] != as_obj<SymbolObj>(sym)->def_epoch) return false;
    }
    return true;
}

// Purely refresh bc->globals[gi] via side-effect-free sym2var_pure when stale or cold
inline bool jit_ensure_global_cache(VM& v, BytecodeObj* bc, uint32_t gi) noexcept {
    if (jit_global_cache_valid(v, bc, gi)) return true;
    if (!bc || gi >= bc->globals.size() || gi >= bc->global_syms.size()) return false;
    if (bc->globals_mod_epoch != v.module_epoch) {
        bc->globals.fill(v.heap(), bc, SCM_BOOL_F);
        bc->globals_mod_epoch = v.module_epoch;
    } else {
        bc->globals.set(v.heap(), bc, gi, SCM_BOOL_F);
    }
    if (!bc->eval_closure.is_false() && !is_eval_closure(bc->eval_closure)) return false;
    SCM sym = bc->global_syms[gi];
    if (!is_symbol(sym)) return false;
    SCM gv = v.sym2var_pure(sym, bc->eval_closure);
    if (!is_variable(gv)) return false;
    bc->globals.set(v.heap(), bc, gi, gv);
    if (gi < bc->global_epochs.size()) {
        bc->global_epochs[gi] = as_obj<SymbolObj>(sym)->def_epoch;
    }
    return true;
}

} // namespace jit
} // namespace guile

#endif // defined(__aarch64__) && defined(__APPLE__)
