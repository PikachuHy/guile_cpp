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

#include <sys/mman.h>
#include <pthread.h>
#include <libkern/OSCacheControl.h>
#include <cstdint>
#include <cstring>
#include <vector>
#include <unordered_map>
#include <algorithm>
#include <cmath>
#include <exception>

namespace guile {

namespace {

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
static inline uint32_t closure_upvals_offset() noexcept {
    static const ClosureObj dummy{SCM_EOL, SCM_EOL, SCM_EOL};
    return static_cast<uint32_t>(
        reinterpret_cast<const char*>(&dummy.inline_upvals[0]) - reinterpret_cast<const char*>(&dummy));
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
        const auto* raw = reinterpret_cast<const uintptr_t*>(&dummy.elts);
        return raw[0] == reinterpret_cast<uintptr_t>(dummy.elts.data()) &&
               raw[1] == reinterpret_cast<uintptr_t>(dummy.elts.data() + 3);
    }();
    return ok;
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
    uintptr_t                     stack_limit;     // +0
    BumpCursor*                   bump_cursor;     // +8   (&vm().heap().bump_!)
    Heap*                         heap;            // +16  (&vm().heap()!)
    uintptr_t                     ext_fp;          // +24
    uint64_t                      jit_epoch;       // +32
    void*                         gc_refill_tramp; // +40
    void*                         resolve_tramp;   // +48
    void*                         slow_op_tramp;   // +56
    const volatile sig_atomic_t*  sig_pending_ptr; // +64  (&g_any_sig_pending)
    const uint64_t*               vm_epoch_ptr;    // +72  (&vm().jit_epoch)
    uint64_t                      call_args[6];    // +80..+127 (for SLOW_CALL_VALUE)
    uint64_t                      fallback_var;    // +128 (VariableObj* for rebound primitive fallback)
    uint8_t                       arith_rebound;   // +136 (1 if !vm().fast_arith_ok after slow_op)
    uint8_t                       core_rebound;    // +137 (1 if !vm().fast_core_ok after slow_op)
    uint8_t                       pad_[6];
    std::exception_ptr            pending_exc;
};

static_assert(offsetof(JitCtx, stack_limit) == 0);
static_assert(offsetof(JitCtx, bump_cursor) == 8);
static_assert(offsetof(JitCtx, heap) == 16);
static_assert(offsetof(JitCtx, ext_fp) == 24);
static_assert(offsetof(JitCtx, jit_epoch) == 32);
static_assert(offsetof(JitCtx, gc_refill_tramp) == 40);
static_assert(offsetof(JitCtx, resolve_tramp) == 48);
static_assert(offsetof(JitCtx, slow_op_tramp) == 56);
static_assert(offsetof(JitCtx, sig_pending_ptr) == 64);
static_assert(offsetof(JitCtx, vm_epoch_ptr) == 72);
static_assert(offsetof(JitCtx, call_args) == 80);
static_assert(offsetof(JitCtx, fallback_var) == 128);
static_assert(offsetof(JitCtx, arith_rebound) == 136);
static_assert(offsetof(JitCtx, core_rebound) == 137);

// Unified slow-path bump-block refill / generational GC entry called from ARM64 JIT trampoline!
static void jit_bump_refill_c(JitCtx* ctx, uint64_t* saved_regs, uint32_t live_mask,
                              uintptr_t caller_fp, uint8_t* cur_ptr) noexcept {
    ctx->heap->jit_bump_refill(cur_ptr, saved_regs, live_mask, caller_fp, ctx->ext_fp);
}

// Non-restarting slow-path fallback for side-effecting (OP_VEC_SET) JIT functions!
// Executes exact Scheme op in C++ (catching any Scheme error into ctx->pending_exc for clean unwind).
enum SlowOpKind : uint32_t {
    SLOW_ADD2 = 1,
    SLOW_SUB2,
    SLOW_MUL2,
    SLOW_DIV2,
    SLOW_ADD1,
    SLOW_SUB1,
    SLOW_ADD1_UNARY,
    SLOW_ABS,
    SLOW_NUMEQ2,
    SLOW_LT2,
    SLOW_LE2,
    SLOW_GT2,
    SLOW_GE2,
    SLOW_EVENP,
    SLOW_ODDP,
    SLOW_EQ,
    SLOW_CAR,
    SLOW_CDR,
    SLOW_NULLP,
    SLOW_PAIRP,
    SLOW_NOT,
    SLOW_CONS,
    SLOW_UNBOUND_ERR,
    SLOW_STACK_OVERFLOW,
    SLOW_VEC_REF,
    SLOW_VEC_SET,
    SLOW_MAKE_VEC,
    SLOW_DELIVER_SIGNALS,
    SLOW_CALL_VALUE,
};

static uint64_t jit_slow_op_c(JitCtx* ctx, uint32_t kind, uint64_t a_bits, uint64_t b_bits, uint64_t c_bits) noexcept {
    auto& v = vm();
    VariableObj* fb_var = reinterpret_cast<VariableObj*>(ctx->fallback_var);
    ctx->fallback_var = 0;
    struct ReboundSync {
        JitCtx* c;
        VM& vm_ref;
        ~ReboundSync() noexcept {
            if (!vm_ref.fast_arith_ok) c->arith_rebound = 1;
            if (!vm_ref.fast_core_ok) c->core_rebound = 1;
        }
    } rebound_sync{ctx, v};
    try {
        SCM a(a_bits), b(b_bits), c(c_bits);
        // Fast non-tenuring write barrier path for SLOW_VEC_SET when storing a young object!
        if (static_cast<SlowOpKind>(kind) == SLOW_VEC_SET && v.fast_core_ok && is_vector(a) && b.is_fixnum()) {
            int64_t k = b.to_fixnum();
            auto* vo = as_obj<VectorObj>(a);
            if (k >= 0 && static_cast<size_t>(k) < vo->elts.size()) {
                vo->elts[static_cast<size_t>(k)] = c;
                v.heap().write_barrier(vo, c);
                return SCM_UNSPECIFIED.bits;
            }
        }
        // All other slow ops may invoke arbitrary C++ runtime / GC: switch cleanly to OLD alloc scope!
        OldAllocScope old_scope(v.heap());
        auto call_rebound = [&](size_t na) -> uint64_t {
            SCM fn = fb_var->value;
            if (fn.is_undefined()) {
                v.error(v.sym_unbound_variable, nullptr, "Unbound variable: ~S", v.list1(SCM::from_obj(fb_var)), SCM_BOOL_F);
            }
            SCM args[3] = {a, b, c};
            return v.apply(fn, args, na).bits;
        };
        switch (static_cast<SlowOpKind>(kind)) {
        case SLOW_ADD2:
            if (!v.fast_arith_ok && fb_var) return call_rebound(2);
            return (is_number(a) && is_number(b)) ? scm_num_add(a, b).bits : v.call2(v.subr_add, a, b).bits;
        case SLOW_SUB2:
            if (!v.fast_arith_ok && fb_var) return call_rebound(2);
            return (is_number(a) && is_number(b)) ? scm_num_sub(a, b).bits : v.call2(v.subr_sub, a, b).bits;
        case SLOW_MUL2:
            if (!v.fast_arith_ok && fb_var) return call_rebound(2);
            return (is_number(a) && is_number(b)) ? scm_num_mul(a, b).bits : v.call2(v.subr_mul, a, b).bits;
        case SLOW_DIV2:
            if (!v.fast_arith_ok && fb_var) return call_rebound(2);
            return (is_number(a) && is_number(b)) ? scm_num_div(a, b).bits : v.call2(v.subr_div, a, b).bits;
        case SLOW_ADD1:
            if (!v.fast_arith_ok && fb_var) return call_rebound(1);
            return is_number(a) ? scm_num_add(a, SCM::from_fixnum(1)).bits : v.call2(v.subr_add, a, SCM::from_fixnum(1)).bits;
        case SLOW_SUB1:
            if (!v.fast_arith_ok && fb_var) return call_rebound(1);
            return is_number(a) ? scm_num_sub(a, SCM::from_fixnum(1)).bits : v.call2(v.subr_sub, a, SCM::from_fixnum(1)).bits;
        case SLOW_ADD1_UNARY:
            if (!v.fast_arith_ok && fb_var) return call_rebound(1);
            return is_number(a) ? a.bits : v.call1(v.subr_add, a).bits;
        case SLOW_ABS:
            if (!v.fast_arith_ok && fb_var) return call_rebound(1);
            if (!is_real_number(a)) v.wrong_type_arg("abs", 1, a, "real");
            if (is_real_obj(a)) {
                double d = as_obj<RealObj>(a)->val;
                return (d < 0.0 ? v.make_real(-d) : a).bits;
            }
            return (scm_num_cmp(a, SCM::from_fixnum(0)) == -1 ? scm_num_sub(SCM::from_fixnum(0), a) : a).bits;
        case SLOW_NUMEQ2:
            if (!v.fast_arith_ok && fb_var) return call_rebound(2);
            return (is_number(a) && is_number(b)) ? SCM::from_bool(scm_num_eq(a, b)).bits : v.call2(v.subr_num_eq, a, b).bits;
        case SLOW_LT2:
            if (!v.fast_arith_ok && fb_var) return call_rebound(2);
            return (is_real_number(a) && is_real_number(b)) ? SCM::from_bool(scm_num_cmp(a, b) == -1).bits : v.call2(v.subr_num_lt, a, b).bits;
        case SLOW_LE2: {
            if (!v.fast_arith_ok && fb_var) return call_rebound(2);
            if (is_real_number(a) && is_real_number(b)) { int cmp = scm_num_cmp(a, b); return SCM::from_bool(cmp == -1 || cmp == 0).bits; }
            return v.call2(v.subr_num_le, a, b).bits;
        }
        case SLOW_GT2:
            if (!v.fast_arith_ok && fb_var) return call_rebound(2);
            return (is_real_number(a) && is_real_number(b)) ? SCM::from_bool(scm_num_cmp(a, b) == 1).bits : v.call2(v.subr_num_gt, a, b).bits;
        case SLOW_GE2: {
            if (!v.fast_arith_ok && fb_var) return call_rebound(2);
            if (is_real_number(a) && is_real_number(b)) { int cmp = scm_num_cmp(a, b); return SCM::from_bool(cmp == 1 || cmp == 0).bits; }
            return v.call2(v.subr_num_ge, a, b).bits;
        }
        case SLOW_EVENP:
            if (!v.fast_arith_ok && fb_var) return call_rebound(1);
            return SCM::from_bool(scm_num_even_p(a, "even?")).bits;
        case SLOW_ODDP:
            if (!v.fast_arith_ok && fb_var) return call_rebound(1);
            return SCM::from_bool(!scm_num_even_p(a, "odd?")).bits;
        case SLOW_EQ: {
            if (!v.fast_core_ok && fb_var) return call_rebound(2);
            bool eq = (a == b) || (is_keyword(a) && is_keyword(b) && as_obj<KeywordObj>(a)->symbol == as_obj<KeywordObj>(b)->symbol);
            return SCM::from_bool(eq).bits;
        }
        case SLOW_CAR: {
            if (!v.fast_core_ok && fb_var) return call_rebound(1);
            if (!is_pair(a)) v.wrong_type_arg("car", 1, a, "pair");
            return car(a).bits;
        }
        case SLOW_CDR: {
            if (!v.fast_core_ok && fb_var) return call_rebound(1);
            if (!is_pair(a)) v.wrong_type_arg("cdr", 1, a, "pair");
            return cdr(a).bits;
        }
        case SLOW_NULLP:
            if (!v.fast_core_ok && fb_var) return call_rebound(1);
            return SCM::from_bool(a.is_null()).bits;
        case SLOW_PAIRP:
            if (!v.fast_core_ok && fb_var) return call_rebound(1);
            return SCM::from_bool(is_pair(a)).bits;
        case SLOW_NOT:
            if (!v.fast_core_ok && fb_var) return call_rebound(1);
            return SCM::from_bool(a.is_false()).bits;
        case SLOW_CONS:
            if (!v.fast_core_ok && fb_var) return call_rebound(2);
            return v.cons(a, b).bits;
        case SLOW_UNBOUND_ERR: {
            v.error(v.sym_unbound_variable, nullptr, "Variable used before given a value: ~S", v.list1(SCM_BOOL_F), SCM_BOOL_F);
        }
        case SLOW_STACK_OVERFLOW: {
            v.error(v.sym_misc_error, nullptr, "Stack overflow", SCM_EOL, SCM_BOOL_F);
        }
        case SLOW_VEC_REF: {
            if (!v.fast_core_ok && fb_var) return call_rebound(2);
            if (!is_vector(a)) v.wrong_type_arg("vector-ref", 1, a, "vector");
            if (!b.is_fixnum()) v.wrong_type_arg("vector-ref", 2, b, "integer");
            int64_t k = b.to_fixnum();
            auto* vo = as_obj<VectorObj>(a);
            if (k < 0 || static_cast<size_t>(k) >= vo->elts.size()) {
                v.out_of_range("vector-ref", b);
            }
            return vo->elts[static_cast<size_t>(k)].bits;
        }
        case SLOW_VEC_SET: {
            if (!v.fast_core_ok && fb_var) return call_rebound(3);
            if (!is_vector(a)) v.wrong_type_arg("vector-set!", 1, a, "vector");
            if (!b.is_fixnum()) v.wrong_type_arg("vector-set!", 2, b, "integer");
            int64_t k = b.to_fixnum();
            auto* vo = as_obj<VectorObj>(a);
            if (k < 0 || static_cast<size_t>(k) >= vo->elts.size()) {
                v.out_of_range("vector-set!", b);
            }
            vo->elts[static_cast<size_t>(k)] = c;
            return SCM_UNSPECIFIED.bits;
        }
        case SLOW_MAKE_VEC: {
            if (!v.fast_core_ok && fb_var) return call_rebound(b.is_undefined() ? 1 : 2);
            int64_t n = scm_to_int64(a, "make-vector", 1);
            if (n < 0) v.out_of_range("make-vector", a);
            return v.make_vector(static_cast<size_t>(n), b.is_undefined() ? SCM_UNSPECIFIED : b).bits;
        }
        case SLOW_DELIVER_SIGNALS: {
            v.deliver_pending_signals();
            if (b_bits != 0 && v.jit_epoch != ctx->jit_epoch) {
                return JIT_BAILOUT;
            }
            return SCM_UNSPECIFIED.bits;
        }
        case SLOW_CALL_VALUE: {
            SCM fn(a_bits);
            size_t na = static_cast<size_t>(b_bits);
            if (fn.is_undefined()) {
                v.error(v.sym_unbound_variable, nullptr, "Unbound variable: ~S", v.list1(SCM_BOOL_F), SCM_BOOL_F);
            }
            SCM argv[6];
            for (size_t i = 0; i < na && i < 6; ++i) argv[i] = SCM(ctx->call_args[i]);
            return v.apply(fn, argv, na).bits;
        }
        }
        return JIT_BAILOUT;
    } catch (...) {
        ctx->pending_exc = std::current_exception();
        return JIT_BAILOUT;
    }
}

// Entry-time upvalue cell/box bytecode checks (checked ONCE at ext_entry & jit_resolve_indirect_c)
struct JitHintCheck {
    uint16_t upval_idx;
    uint8_t kind; // 1=Box, 2=CellCar, 3=CellCdr
    BytecodeObj* expected_bc;
};

static std::unordered_map<BytecodeObj*, std::vector<JitHintCheck>>& jit_hint_table() {
    static std::unordered_map<BytecodeObj*, std::vector<JitHintCheck>> tbl;
    return tbl;
}

static bool verify_hint_checks(ClosureObj* cl, BytecodeObj* bc) noexcept {
    auto it = jit_hint_table().find(bc);
    if (it == jit_hint_table().end()) return true;
    const SCM* uvp = cl->inline_upvals;
    for (const auto& hc : it->second) {
        if (hc.upval_idx >= bc->num_upvals) return false;
        SCM cell = uvp[hc.upval_idx];
        SCM val = SCM_UNDEFINED;
        if (hc.kind == 1 && is_box(cell)) val = as_obj<BoxObj>(cell)->val;
        else if (hc.kind == 2 && is_pair(cell)) val = car(cell);
        else if (hc.kind == 3 && is_pair(cell)) val = cdr(cell);
        if (!is_closure(val) || as_obj<ClosureObj>(val)->bytecode != SCM::from_obj(hc.expected_bc)) {
            return false;
        }
    }
    return true;
}

// Slow-path indirect call resolver for full ClosureObj* or unpatched CompactClosure*
static void* jit_resolve_indirect_c(JitCtx* ctx, uint64_t callee_bits, uint32_t nargs) {
    SCM callee(callee_bits);
    if (!is_closure(callee)) return nullptr;
    auto* cl = as_obj<ClosureObj>(callee);

    auto& v = vm();
    if (!v.jit_enabled || !v.fast_arith_ok || !v.fast_core_ok || v.debug_opts.debug) return nullptr;

    OldAllocScope old_scope(v.heap());
    if (cl->bytecode.is_false()) {
        if (!bytecode_compile_closure(cl)) return nullptr;
    }
    if (!is_bytecode(cl->bytecode)) return nullptr;
    auto* bc = as_obj<BytecodeObj>(cl->bytecode);
    if (bc->has_rest || bc->arity_req != nargs || bc->num_upvals > ClosureObj::INLINE_UPVAL_CAP) {
        return nullptr;
    }
    if (!(bc->jit_code_int && bc->jit_epoch == ctx->jit_epoch)) {
        if (bc->jit_calls == 0xFFFFFFFFu) return nullptr;
        if (!jit_try_compile(cl, bc)) return nullptr;
        if (bc->jit_epoch != ctx->jit_epoch) return nullptr;
    }
    if (!verify_hint_checks(cl, bc)) return nullptr;
    // Self-heal CompactClosure fast-call cache only when bc has no mutable upval hint checks!
    if (cl->is_compact() && !bc->jit_has_hints && bc->arity_req <= 6 && bc->jit_code_int) {
        cl->gc_next = reinterpret_cast<Obj*>(bc->jit_code_int);
        cl->flags = ClosureObj::make_compact_flags(static_cast<uint8_t>(bc->arity_req), true);
        v.heap().mark_jit_fast_closure(cl);
    }
    return bc->jit_code_int;
}

// ============================================================================
// Executable Code Pool (macOS ARM64 MAP_JIT, W^X safe)
// ============================================================================

struct JitCodePool {
    static constexpr size_t POOL_SIZE = 4 * 1024 * 1024; // 4 MB
    uint8_t* base = nullptr;
    size_t used = 0;

    void* emit_code(const uint32_t* words, size_t count) {
        size_t bytes = count * 4;
        size_t aligned = (bytes + 15) & ~size_t(15);
        if (!base) {
            void* p = mmap(nullptr, POOL_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0);
            if (p == MAP_FAILED) return nullptr;
            base = static_cast<uint8_t*>(p);
            used = 0;
        }
        if (used + aligned > POOL_SIZE) return nullptr;
        void* dst = base + used;
        pthread_jit_write_protect_np(0);
        std::memcpy(dst, words, bytes);
        pthread_jit_write_protect_np(1);
        sys_icache_invalidate(dst, bytes);
        used += aligned;
        return dst;
    }
};

static JitCodePool& jit_pool() {
    static JitCodePool pool;
    return pool;
}

// ============================================================================
// ARM64 Assembler
// ============================================================================

enum Reg : uint8_t {
    X0 = 0, X1 = 1, X2 = 2, X3 = 3, X4 = 4, X5 = 5, X6 = 6, X7 = 7,
    X8 = 8, X9 = 9, X10 = 10, X11 = 11, X12 = 12, X13 = 13, X14 = 14, X15 = 15,
    X16 = 16, X17 = 17, X18 = 18,
    X19 = 19, X20 = 20, X21 = 21, X22 = 22, X23 = 23, X24 = 24, X25 = 25,
    X26 = 26, X27 = 27, X28 = 28,
    X29 = 29, X30 = 30, SP = 31, XZR = 31
};

enum Cond : uint8_t {
    COND_EQ = 0x0, COND_NE = 0x1,
    COND_CS = 0x2, COND_CC = 0x3, // HS / LO (unsigned >= / <)
    COND_MI = 0x4, COND_PL = 0x5,
    COND_VS = 0x6, COND_VC = 0x7,
    COND_HI = 0x8, COND_LS = 0x9,
    COND_GE = 0xA, COND_LT = 0xB,
    COND_GT = 0xC, COND_LE = 0xD,
};

static inline Cond invert_cond(Cond c) noexcept {
    return static_cast<Cond>(static_cast<uint8_t>(c) ^ 1u);
}

struct Label {
    int32_t pos = -1;
    // kind: 0=B/BL(imm26), 1=B.cond/CBZ/CBNZ(imm19), 2=TBZ/TBNZ(imm14), 3=ADR(imm21 byte-off)
    struct Patch { uint32_t idx; uint8_t kind; };
    std::vector<Patch> patches;
};

struct Arm64Asm {
    std::vector<uint32_t> code;
    bool overflow = false;

    void emit(uint32_t w) { code.push_back(w); }
    int32_t cur_pos() const noexcept { return static_cast<int32_t>(code.size()); }

    void patch_one(uint32_t idx, uint8_t kind, int32_t target_pos) {
        int32_t delta = target_pos - static_cast<int32_t>(idx);
        if (kind == 0) {
            if (delta < -(1 << 25) || delta >= (1 << 25)) { overflow = true; return; }
            code[idx] |= (static_cast<uint32_t>(delta) & 0x03FFFFFFu);
        } else if (kind == 1) {
            if (delta < -(1 << 18) || delta >= (1 << 18)) { overflow = true; return; }
            code[idx] |= ((static_cast<uint32_t>(delta) & 0x7FFFFu) << 5);
        } else if (kind == 2) {
            if (delta < -(1 << 13) || delta >= (1 << 13)) { overflow = true; return; }
            code[idx] |= ((static_cast<uint32_t>(delta) & 0x3FFFu) << 5);
        } else if (kind == 3) {
            // ADR Xd, label (byte_delta = delta * 4 -> immlo = 0, immhi = delta)
            if (delta < -(1 << 18) || delta >= (1 << 18)) { overflow = true; return; }
            code[idx] |= ((static_cast<uint32_t>(delta) & 0x7FFFFu) << 5);
        }
    }

    void bind(Label& l) {
        l.pos = cur_pos();
        for (const auto& p : l.patches) patch_one(p.idx, p.kind, l.pos);
        l.patches.clear();
    }

    void emit_branch(uint32_t base_op, Label& l, uint8_t kind) {
        uint32_t idx = static_cast<uint32_t>(code.size());
        emit(base_op);
        if (l.pos >= 0) patch_one(idx, kind, l.pos);
        else l.patches.push_back({idx, kind});
    }

    // Moves & Immediates
    void mov(Reg d, Reg s) {
        if (d == s) return;
        emit(0xAA0003E0u | (static_cast<uint32_t>(s) << 16) | d);
    }
    void mov_fp_sp() { emit(0x910003FDu); } // ADD X29, SP, #0
    void movz(Reg d, uint16_t imm16, uint8_t shift = 0) {
        emit(0xD2800000u | (static_cast<uint32_t>(shift / 16) << 21) | (static_cast<uint32_t>(imm16) << 5) | d);
    }
    void movn(Reg d, uint16_t imm16, uint8_t shift = 0) {
        emit(0x92800000u | (static_cast<uint32_t>(shift / 16) << 21) | (static_cast<uint32_t>(imm16) << 5) | d);
    }
    void movk(Reg d, uint16_t imm16, uint8_t shift) {
        emit(0xF2800000u | (static_cast<uint32_t>(shift / 16) << 21) | (static_cast<uint32_t>(imm16) << 5) | d);
    }
    void movz_w(Reg d, uint16_t imm16, uint8_t shift = 0) {
        emit(0x52800000u | (static_cast<uint32_t>(shift / 16) << 21) | (static_cast<uint32_t>(imm16) << 5) | d);
    }
    void movk_w(Reg d, uint16_t imm16, uint8_t shift) {
        emit(0x72800000u | (static_cast<uint32_t>(shift / 16) << 21) | (static_cast<uint32_t>(imm16) << 5) | d);
    }
    void mov_imm32(Reg d, uint32_t v) {
        movz_w(d, static_cast<uint16_t>(v & 0xFFFFu), 0);
        if ((v >> 16) != 0) movk_w(d, static_cast<uint16_t>(v >> 16), 16);
    }
    void mov_imm64(Reg d, uint64_t v) {
        uint64_t inv = ~v;
        if ((v >> 16) == 0) { movz(d, static_cast<uint16_t>(v), 0); return; }
        if ((inv >> 16) == 0) { movn(d, static_cast<uint16_t>(inv), 0); return; }
        bool started = false;
        for (uint8_t s = 0; s < 64; s += 16) {
            uint16_t h = static_cast<uint16_t>((v >> s) & 0xFFFFu);
            if (h != 0) {
                if (!started) { movz(d, h, s); started = true; }
                else movk(d, h, s);
            }
        }
        if (!started) movz(d, 0, 0);
    }
    void adr(Reg d, Label& l) { emit_branch(0x10000000u | d, l, 3); }
    void ldr_lit(Reg d, Label& l) { emit_branch(0x58000000u | d, l, 1); }
    void nop() { emit(0xD503201Fu); }

    // ALU
    void add_imm(Reg d, Reg n, uint16_t imm12) {
        emit(0x91000000u | (static_cast<uint32_t>(imm12 & 0xFFFu) << 10) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void adds_imm(Reg d, Reg n, uint16_t imm12) {
        emit(0xB1000000u | (static_cast<uint32_t>(imm12 & 0xFFFu) << 10) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void sub_imm(Reg d, Reg n, uint16_t imm12) {
        emit(0xD1000000u | (static_cast<uint32_t>(imm12 & 0xFFFu) << 10) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void subs_imm(Reg d, Reg n, uint16_t imm12) {
        emit(0xF1000000u | (static_cast<uint32_t>(imm12 & 0xFFFu) << 10) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void cmp_imm(Reg n, uint16_t imm12) {
        emit(0xF100001Fu | (static_cast<uint32_t>(imm12 & 0xFFFu) << 10) | (static_cast<uint32_t>(n) << 5));
    }
    void adds_reg(Reg d, Reg n, Reg m) {
        emit(0xAB000000u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void subs_reg(Reg d, Reg n, Reg m) {
        emit(0xEB000000u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void cmp_reg(Reg n, Reg m) {
        emit(0xEB00001Fu | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5));
    }
    void cmp_w_reg(Reg n, Reg m) {
        emit(0x6B00001Fu | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5));
    }
    void cmp_reg_lsr3(Reg n, Reg m) {
        emit(0xEB400C1Fu | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5));
    }
    void cmp_sp_reg(Reg m) {
        emit(0xEB2063FFu | (static_cast<uint32_t>(m) << 16));
    }
    void and_reg(Reg d, Reg n, Reg m) {
        emit(0x8A000000u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void orr_reg(Reg d, Reg n, Reg m) {
        emit(0xAA000000u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void tst_7(Reg n) {
        emit(0xF240081Fu | (static_cast<uint32_t>(n) << 5));
    }
    void and_mask_block(Reg d, Reg n) {
        // AND Xd, Xn, #0xFFFFFFFFFFFE0000 (N=1, immr=47, imms=46 -> BumpBlock::BLOCK_MASK = 128 KB)
        static_assert(BumpBlock::BLOCK_SIZE == 131072);
        emit(0x926FB800u | (static_cast<uint32_t>(n) << 5) | d);
    }
    void asr_imm(Reg d, Reg n, uint8_t shift) {
        emit(0x9340FC00u | (static_cast<uint32_t>(shift & 63u) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void mul_reg(Reg d, Reg n, Reg m) {
        emit(0x9B007C00u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void smulh_reg(Reg d, Reg n, Reg m) {
        emit(0x9B407C00u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void csel(Reg d, Reg n, Reg m, Cond c) {
        emit(0x9A800000u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(c) << 12) | (static_cast<uint32_t>(n) << 5) | d);
    }

    // Branches
    void b(Label& l) { emit_branch(0x14000000u, l, 0); }
    void bl(Label& l) { emit_branch(0x94000000u, l, 0); }
    void br(Reg n) { emit(0xD61F0000u | (static_cast<uint32_t>(n) << 5)); }
    void blr(Reg n) { emit(0xD63F0000u | (static_cast<uint32_t>(n) << 5)); }
    void b_cond(Cond c, Label& l) { emit_branch(0x54000000u | static_cast<uint32_t>(c), l, 1); }
    void cbz(Reg t, Label& l) { emit_branch(0xB4000000u | t, l, 1); }
    void cbnz(Reg t, Label& l) { emit_branch(0xB5000000u | t, l, 1); }
    void tbz(Reg t, uint8_t bit, Label& l) {
        uint32_t b5 = (bit >> 5) & 1u, b40 = bit & 31u;
        emit_branch(0x36000000u | (b5 << 31) | (b40 << 19) | t, l, 2);
    }
    void tbnz(Reg t, uint8_t bit, Label& l) {
        uint32_t b5 = (bit >> 5) & 1u, b40 = bit & 31u;
        emit_branch(0x37000000u | (b5 << 31) | (b40 << 19) | t, l, 2);
    }
    void ret() { emit(0xD65F03C0u); }

    // Memory
    void stp_pre(Reg t1, Reg t2, Reg n, int32_t bytes_off) {
        int32_t imm7 = bytes_off / 8;
        emit(0xA9800000u | ((static_cast<uint32_t>(imm7) & 0x7Fu) << 15) |
             (static_cast<uint32_t>(t2) << 10) | (static_cast<uint32_t>(n) << 5) | t1);
    }
    void stp_off(Reg t1, Reg t2, Reg n, int32_t bytes_off) {
        int32_t imm7 = bytes_off / 8;
        emit(0xA9000000u | ((static_cast<uint32_t>(imm7) & 0x7Fu) << 15) |
             (static_cast<uint32_t>(t2) << 10) | (static_cast<uint32_t>(n) << 5) | t1);
    }
    void ldp_post(Reg t1, Reg t2, Reg n, int32_t bytes_off) {
        int32_t imm7 = bytes_off / 8;
        emit(0xA8C00000u | ((static_cast<uint32_t>(imm7) & 0x7Fu) << 15) |
             (static_cast<uint32_t>(t2) << 10) | (static_cast<uint32_t>(n) << 5) | t1);
    }
    void ldp_off(Reg t1, Reg t2, Reg n, int32_t bytes_off) {
        int32_t imm7 = bytes_off / 8;
        emit(0xA9400000u | ((static_cast<uint32_t>(imm7) & 0x7Fu) << 15) |
             (static_cast<uint32_t>(t2) << 10) | (static_cast<uint32_t>(n) << 5) | t1);
    }
    void str_off(Reg t, Reg n, uint32_t bytes_off) {
        uint32_t uimm = bytes_off / 8;
        emit(0xF9000000u | ((uimm & 0xFFFu) << 10) | (static_cast<uint32_t>(n) << 5) | t);
    }
    void ldr_off(Reg t, Reg n, uint32_t bytes_off) {
        uint32_t uimm = bytes_off / 8;
        emit(0xF9400000u | ((uimm & 0xFFFu) << 10) | (static_cast<uint32_t>(n) << 5) | t);
    }
    void ldr_w_off(Reg t, Reg n, uint32_t bytes_off) {
        uint32_t uimm = bytes_off / 4;
        emit(0xB9400000u | ((uimm & 0xFFFu) << 10) | (static_cast<uint32_t>(n) << 5) | t);
    }
    void ldrb_off(Reg t, Reg n, uint32_t bytes_off) {
        emit(0x39400000u | ((bytes_off & 0xFFFu) << 10) | (static_cast<uint32_t>(n) << 5) | t);
    }
    void ldr_reg_lsl3(Reg t, Reg n, Reg m) {
        emit(0xF8607800u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | t);
    }
    void str_reg_lsl3(Reg t, Reg n, Reg m) {
        emit(0xF8207800u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | t);
    }

    // Floating-point (IEEE 754 double, D0..D7)
    void ldr_d_off(uint8_t dt, Reg n, uint32_t bytes_off) {
        uint32_t uimm = bytes_off / 8;
        emit(0xFD400000u | ((uimm & 0xFFFu) << 10) | (static_cast<uint32_t>(n) << 5) | (dt & 31u));
    }
    void str_d_off(uint8_t dt, Reg n, uint32_t bytes_off) {
        uint32_t uimm = bytes_off / 8;
        emit(0xFD000000u | ((uimm & 0xFFFu) << 10) | (static_cast<uint32_t>(n) << 5) | (dt & 31u));
    }
    void scvtf_d_x(uint8_t dd, Reg n) {
        emit(0x9E620000u | (static_cast<uint32_t>(n) << 5) | (dd & 31u));
    }
    void fadd_d(uint8_t dd, uint8_t dn, uint8_t dm) {
        emit(0x1E602800u | (static_cast<uint32_t>(dm & 31u) << 16) | (static_cast<uint32_t>(dn & 31u) << 5) | (dd & 31u));
    }
    void fsub_d(uint8_t dd, uint8_t dn, uint8_t dm) {
        emit(0x1E603800u | (static_cast<uint32_t>(dm & 31u) << 16) | (static_cast<uint32_t>(dn & 31u) << 5) | (dd & 31u));
    }
    void fmul_d(uint8_t dd, uint8_t dn, uint8_t dm) {
        emit(0x1E600800u | (static_cast<uint32_t>(dm & 31u) << 16) | (static_cast<uint32_t>(dn & 31u) << 5) | (dd & 31u));
    }
    void fdiv_d(uint8_t dd, uint8_t dn, uint8_t dm) {
        emit(0x1E601800u | (static_cast<uint32_t>(dm & 31u) << 16) | (static_cast<uint32_t>(dn & 31u) << 5) | (dd & 31u));
    }
    void fabs_d(uint8_t dd, uint8_t dn) {
        emit(0x1E60C000u | (static_cast<uint32_t>(dn & 31u) << 5) | (dd & 31u));
    }
    void fcmp_d_zero(uint8_t dn) {
        emit(0x1E602008u | (static_cast<uint32_t>(dn & 31u) << 5));
    }
};

// ============================================================================
// Shared ARM64 Runtime Trampolines (Emitted Once into JitCodePool)
// ============================================================================

struct JitTrampolines {
    void* gc_refill = nullptr;
    void* resolve = nullptr;
    void* slow_op = nullptr;

    void ensure_init() {
        if (gc_refill) return;

        // 1. gc_refill_tramp:
        //    In: w17 = live_scm_mask (bits 0..15=x0..x15, 16..22=x19..x25),
        //        x26 = bump_ptr, x28 = JitCtx*, x29 = caller_fp, x30 = ret pc
        //    Preserves D0 (for FP RealObj allocation!) and all general registers.
        {
            Arm64Asm a;
            // Frame = 240 bytes: [x29,x30] at +0, saved[0..22] at +16..+200, D0 at +208
            a.stp_pre(X29, X30, SP, -240);
            a.stp_off(X0, X1, SP, 16);
            a.stp_off(X2, X3, SP, 32);
            a.stp_off(X4, X5, SP, 48);
            a.stp_off(X6, X7, SP, 64);
            a.stp_off(X8, X9, SP, 80);
            a.stp_off(X10, X11, SP, 96);
            a.stp_off(X12, X13, SP, 112);
            a.stp_off(X14, X15, SP, 128);
            a.stp_off(X19, X20, SP, 144);
            a.stp_off(X21, X22, SP, 160);
            a.stp_off(X23, X24, SP, 176);
            a.str_off(X25, SP, 192);
            a.str_d_off(0, SP, 208);
            // Call jit_bump_refill_c(x0=ctx, x1=saved_regs, x2=live_mask, x3=caller_fp, x4=cur_ptr)
            a.mov(X0, X28);
            a.add_imm(X1, SP, 16);
            a.mov(X2, X17);
            a.mov(X3, X29);
            a.mov(X4, X26);
            a.mov_imm64(X16, reinterpret_cast<uint64_t>(&jit_bump_refill_c));
            a.blr(X16);
            // Reload updated Heap::bump_.ptr/end directly from ctx->bump_cursor!
            a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, bump_cursor)));
            a.ldp_off(X26, X27, X16, 0);
            a.ldr_d_off(0, SP, 208);
            a.ldp_off(X0, X1, SP, 16);
            a.ldp_off(X2, X3, SP, 32);
            a.ldp_off(X4, X5, SP, 48);
            a.ldp_off(X6, X7, SP, 64);
            a.ldp_off(X8, X9, SP, 80);
            a.ldp_off(X10, X11, SP, 96);
            a.ldp_off(X12, X13, SP, 112);
            a.ldp_off(X14, X15, SP, 128);
            a.ldp_off(X19, X20, SP, 144);
            a.ldp_off(X21, X22, SP, 160);
            a.ldp_off(X23, X24, SP, 176);
            a.ldr_off(X25, SP, 192);
            a.ldp_post(X29, X30, SP, 240);
            a.ret();
            gc_refill = jit_pool().emit_code(a.code.data(), a.code.size());
        }

        // 2. indirect_resolve_tramp:
        //    In:  x0..x5 = args, x6 = callee, w17 = nargs, x28 = JitCtx*, x30 = ret pc
        //    Out: x17 = resolved int_entry ptr (or 0 => bailout); x0..x6, x19..x28 preserved (x26/x27 synced)!
        {
            Arm64Asm a;
            // Frame = 144 bytes: [x29,x30] at +0, x0..x6 at +16..+72, x19..x25 at +72..+128
            a.stp_pre(X29, X30, SP, -144);
            a.stp_off(X0, X1, SP, 16);
            a.stp_off(X2, X3, SP, 32);
            a.stp_off(X4, X5, SP, 48);
            a.str_off(X6, SP, 64);
            a.stp_off(X19, X20, SP, 72);
            a.stp_off(X21, X22, SP, 88);
            a.stp_off(X23, X24, SP, 104);
            a.str_off(X25, SP, 120);
            // Sync X26 -> Heap::bump_.ptr before C++ call (may allocate / run GC!)
            a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, bump_cursor)));
            a.str_off(X26, X16, 0);
            // Call jit_resolve_indirect_c(x0=ctx, x1=callee, x2=nargs)
            a.mov(X0, X28);
            a.mov(X1, X6);
            a.mov(X2, X17);
            a.mov_imm64(X16, reinterpret_cast<uint64_t>(&jit_resolve_indirect_c));
            a.blr(X16);
            a.mov(X17, X0); // result in x17
            // Reload updated Heap::bump_.ptr/end after C++ call!
            a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, bump_cursor)));
            a.ldp_off(X26, X27, X16, 0);
            a.ldp_off(X0, X1, SP, 16);
            a.ldp_off(X2, X3, SP, 32);
            a.ldp_off(X4, X5, SP, 48);
            a.ldr_off(X6, SP, 64);
            a.ldp_off(X19, X20, SP, 72);
            a.ldp_off(X21, X22, SP, 88);
            a.ldp_off(X23, X24, SP, 104);
            a.ldr_off(X25, SP, 120);
            a.ldp_post(X29, X30, SP, 144);
            a.ret();
            resolve = jit_pool().emit_code(a.code.data(), a.code.size());
        }

        // 3. slow_op_tramp:
        //    In:  [sp+16]=a, [sp+24]=b, [sp+32]=c, [sp+40]=kind (pushed by caller stub!)
        //         x28 = JitCtx*, x30 = ret pc
        //    Out: x15 = result SCM (or JIT_BAILOUT if pending_exc); x0..x14, x19..x28 preserved (x26/x27 synced)!
        {
            Arm64Asm a;
            // Save x0..x14 + x19..x25 + x29,x30 (24 regs = 208 bytes; caller frame is at SP + 208!)
            a.stp_pre(X29, X30, SP, -208);
            a.stp_off(X0, X1, SP, 16);
            a.stp_off(X2, X3, SP, 32);
            a.stp_off(X4, X5, SP, 48);
            a.stp_off(X6, X7, SP, 64);
            a.stp_off(X8, X9, SP, 80);
            a.stp_off(X10, X11, SP, 96);
            a.stp_off(X12, X13, SP, 112);
            a.str_off(X14, SP, 128);
            a.stp_off(X19, X20, SP, 136);
            a.stp_off(X21, X22, SP, 152);
            a.stp_off(X23, X24, SP, 168);
            a.str_off(X25, SP, 184);
            // Sync X26 -> Heap::bump_.ptr before C++ call (may allocate / run GC!)
            a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, bump_cursor)));
            a.str_off(X26, X16, 0);
            // Call jit_slow_op_c(x0=ctx, x1=kind, x2=a, x3=b, x4=c)
            a.mov(X0, X28);
            a.ldr_off(X1, SP, 208 + 40); // kind
            a.ldr_off(X2, SP, 208 + 16); // a
            a.ldr_off(X3, SP, 208 + 24); // b
            a.ldr_off(X4, SP, 208 + 32); // c
            a.mov_imm64(X16, reinterpret_cast<uint64_t>(&jit_slow_op_c));
            a.blr(X16);
            a.mov(X15, X0); // result in X15!
            // Reload updated Heap::bump_.ptr/end after C++ call!
            a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, bump_cursor)));
            a.ldp_off(X26, X27, X16, 0);
            a.ldp_off(X0, X1, SP, 16);
            a.ldp_off(X2, X3, SP, 32);
            a.ldp_off(X4, X5, SP, 48);
            a.ldp_off(X6, X7, SP, 64);
            a.ldp_off(X8, X9, SP, 80);
            a.ldp_off(X10, X11, SP, 96);
            a.ldp_off(X12, X13, SP, 112);
            a.ldr_off(X14, SP, 128);
            a.ldp_off(X19, X20, SP, 136);
            a.ldp_off(X21, X22, SP, 152);
            a.ldp_off(X23, X24, SP, 168);
            a.ldr_off(X25, SP, 184);
            a.ldp_post(X29, X30, SP, 208);
            a.ret();
            slow_op = jit_pool().emit_code(a.code.data(), a.code.size());
        }
    }
};

static JitTrampolines& jit_tramps() {
    static JitTrampolines t;
    return t;
}

// ============================================================================
// Bytecode Cluster Pre-Pass & Abstract Stack Verification
// ============================================================================

enum class CallKind : uint8_t {
    None = 0,
    Self,           // direct self-call (x6 unchanged, or 0-upval)
    ClusterDirect,  // direct call to another member of the same JIT cluster (statically guaranteed!)
    GuardedCluster, // speculative direct call to a cluster member with runtime bytecode==target_bc guard
    ExternalJit,    // direct call to an already-JITted global function (0-upval, guarded by VAR_FLAG_JIT_GUARD)
    Indirect,       // runtime closure call via x6 (JitClosure fast-path + resolve_tramp slow-path)
};

struct CallInfo {
    CallKind kind = CallKind::None;
    int cluster_idx = -1;
    BytecodeObj* target_bc = nullptr;
    VariableObj* guard_var = nullptr;
    bool skip_callee_slot = false; // true when callee producer was elided (no stack slot allocated for it!)
};

struct PrepassInfo {
    bool ok = false;
    bool has_non_tail_call = false;
    bool has_nursery_alloc = false;
    bool has_side_effect = false;
    bool has_tail_indirect = false;
    bool calls_bailout_external = false;
    int max_sd = 0;
    bool has_self_loop = false;
    std::vector<int> sd_at;           // compacted stack depth before instruction pc (-1 = unreachable)
    std::vector<CallInfo> call_at;    // for OP_CALL / OP_TAIL_CALL
    std::vector<bool> skip_op_at;     // producer elided (global ref or self known-bc box ref)
    std::vector<VariableObj*> guarded_vars;
};

static bool is_two_word_op(uint8_t op) noexcept {
    return op == OP_LOCAL_ADD_IMM || op == OP_LOCAL_LT_IMM_JF || op == OP_LOCAL_EQ_IMM_JF;
}

static bool run_prepass(ClosureObj* root_cl, BytecodeObj* bc, int my_cluster_idx,
                        const std::unordered_map<BytecodeObj*, int>& cluster_map,
                        const std::vector<BytecodeObj*>& upval_hint_bc,
                        PrepassInfo& info,
                        bool forbid_global_elision = false) {
    if (bc->has_rest || bc->arity_req > 6 || bc->max_locals > 32) return false;
    if (bc->num_upvals > ClosureObj::INLINE_UPVAL_CAP) return false;
    for (uint8_t k : bc->upval_kinds) {
        if (k > 3) return false; // 0=Val, 1=Box, 2=CellCar, 3=CellCdr
    }

    const auto& code = bc->code;
    size_t n = code.size();
    if (n == 0 || n > 4096) return false;

    info.sd_at.assign(n, -1);
    info.call_at.resize(n);
    info.skip_op_at.assign(n, false);
    info.max_sd = 0;
    info.has_self_loop = false;
    info.has_non_tail_call = false;
    info.has_nursery_alloc = false;
    info.has_side_effect = false;
    info.has_tail_indirect = false;
    info.calls_bailout_external = false;
    info.guarded_vars.clear();

    // Abstract stack entry
    struct AbsSlot {
        CallKind ck = CallKind::None;
        int cluster_idx = -1;
        BytecodeObj* target_bc = nullptr;
        VariableObj* guard_var = nullptr;
        int producer_pc = -1;
        bool elided = false; // true if producer won't occupy a runtime slot
    };

    auto active_depth = [](const std::vector<AbsSlot>& stk) -> int {
        int d = 0;
        for (const auto& s : stk) if (!s.elided) ++d;
        return d;
    };

    std::vector<std::pair<size_t, std::vector<AbsSlot>>> worklist;
    std::vector<std::vector<AbsSlot>> state_at(n);
    std::vector<bool> consumed_global_ref(n, false);
    worklist.push_back({0, {}});
    info.sd_at[0] = 0;

    auto push_succ = [&](size_t tgt, const std::vector<AbsSlot>& stk) -> bool {
        if (tgt >= n) return false;
        int d = active_depth(stk);
        if (info.sd_at[tgt] >= 0) {
            if (info.sd_at[tgt] != d) return false;
            auto& prev = state_at[tgt];
            if (prev.size() != stk.size()) return false;
            bool changed = false;
            for (size_t i = 0; i < prev.size(); ++i) {
                if (prev[i].elided != stk[i].elided) return false;
                if (prev[i].ck != stk[i].ck ||
                    prev[i].cluster_idx != stk[i].cluster_idx ||
                    prev[i].target_bc != stk[i].target_bc ||
                    prev[i].guard_var != stk[i].guard_var) {
                    if (prev[i].elided) return false;
                    if (prev[i].ck != CallKind::None || prev[i].cluster_idx != -1 ||
                        prev[i].target_bc != nullptr || prev[i].guard_var != nullptr) {
                        prev[i].ck = CallKind::None;
                        prev[i].cluster_idx = -1;
                        prev[i].target_bc = nullptr;
                        prev[i].guard_var = nullptr;
                        prev[i].producer_pc = -1;
                        changed = true;
                    }
                }
            }
            if (changed) {
                worklist.push_back({tgt, prev});
            }
            return true;
        }
        info.sd_at[tgt] = d;
        state_at[tgt] = stk;
        worklist.push_back({tgt, stk});
        return true;
    };

    auto& v = vm();

    while (!worklist.empty()) {
        auto [pc, stk] = std::move(worklist.back());
        worklist.pop_back();

        while (pc < n) {
            uint32_t insn = code[pc];
            uint8_t op = dec_op(insn);
            size_t next_pc = pc + (is_two_word_op(op) ? 2 : 1);

            auto push_val = [&]() {
                stk.push_back({});
                int d = active_depth(stk);
                if (d > info.max_sd) info.max_sd = d;
            };
            auto pop_val = [&](size_t cnt) -> bool {
                if (stk.size() < cnt) return false;
                for (size_t i = 0; i < cnt; ++i) {
                    if (stk.back().elided) return false;
                    stk.pop_back();
                }
                return true;
            };

            switch (op) {
            case OP_CONST:
            case OP_FIXNUM:
            case OP_TRUE:
            case OP_FALSE:
            case OP_NIL:
            case OP_UNSPEC:
            case OP_LOCAL_REF:
            case OP_LOCAL_ADD_IMM:
            case OP_UPVAL_REF:
            case OP_BOX_REF:
            case OP_BOX_REF_CHK:
                push_val();
                break;
            case OP_UPVAL_BOX_REF:
            case OP_UPVAL_BOX_REF_CHK:
            case OP_CELL_CAR_REF:
            case OP_CELL_CDR_REF: {
                uint32_t ui = dec_u24(insn);
                if (ui >= bc->num_upvals) return false;
                BytecodeObj* kbc = nullptr;
                bool is_known_immut = false;
                if ((op == OP_UPVAL_BOX_REF || op == OP_UPVAL_BOX_REF_CHK) &&
                    ui < bc->upval_known_bc.size() && is_bytecode(bc->upval_known_bc[ui])) {
                    kbc = as_obj<BytecodeObj>(bc->upval_known_bc[ui]);
                    is_known_immut = true;
                } else if (ui < upval_hint_bc.size() && upval_hint_bc[ui] != nullptr) {
                    kbc = upval_hint_bc[ui];
                }
                auto cit = kbc ? cluster_map.find(kbc) : cluster_map.end();
                if (cit != cluster_map.end()) {
                    AbsSlot as;
                    as.target_bc = kbc;
                    as.cluster_idx = cit->second;
                    as.producer_pc = static_cast<int>(pc);
                    // Only statically immutable letrec bindings (upval_known_bc) can use unguarded
                    // Self/ClusterDirect; mutable upvalue hints use inline GuardedCluster checks so
                    // closures keep OBJ_FLAG_JIT_FAST with zero C++ verify_hint_checks overhead!
                    if (is_known_immut) {
                        as.ck = (cit->second == my_cluster_idx) ? CallKind::Self : CallKind::ClusterDirect;
                    } else {
                        as.ck = CallKind::GuardedCluster;
                    }
                    as.elided = false;
                    stk.push_back(as);
                    int d = active_depth(stk);
                    if (d > info.max_sd) info.max_sd = d;
                } else if (is_known_immut && kbc && kbc->jit_code_int && kbc->jit_epoch == v.jit_epoch) {
                    // Already JIT-compiled immutable target (do not overwrite its cluster!): direct ExternalJit call!
                    AbsSlot as;
                    as.target_bc = kbc;
                    as.producer_pc = static_cast<int>(pc);
                    as.ck = CallKind::ExternalJit;
                    as.elided = false;
                    stk.push_back(as);
                    int d = active_depth(stk);
                    if (d > info.max_sd) info.max_sd = d;
                } else {
                    push_val();
                }
                break;
            }
            case OP_MAKE_CLOSURE: {
                uint32_t ci = dec_u24(insn);
                if (ci >= bc->consts.size() || !is_bytecode(bc->consts[ci])) return false;
                auto* child_bc = as_obj<BytecodeObj>(bc->consts[ci]);
                if (cluster_map.find(child_bc) == cluster_map.end()) return false;
                info.has_nursery_alloc = true;
                push_val();
                break;
            }
            case OP_GLOBAL_REF: {
                uint32_t gi = dec_u24(insn);
                if (gi >= bc->globals.size()) return false;
                SCM gv = bc->globals[gi];
                if (!is_variable(gv)) return false;
                auto* vo = as_obj<VariableObj>(gv);
                SCM val = vo->value;
                if (!is_closure(val)) return false;
                auto* tcl = as_obj<ClosureObj>(val);
                if (!is_bytecode(tcl->bytecode)) return false;
                auto* tbc = as_obj<BytecodeObj>(tcl->bytecode);

                AbsSlot as;
                as.producer_pc = static_cast<int>(pc);
                as.guard_var = vo;
                as.target_bc = tbc;
                auto cit = cluster_map.find(tbc);
                if (cit != cluster_map.end() && tbc->num_upvals == 0) {
                    as.ck = (cit->second == my_cluster_idx) ? CallKind::Self : CallKind::ClusterDirect;
                    as.cluster_idx = cit->second;
                    as.elided = !forbid_global_elision;
                } else if (root_cl && tcl == root_cl && tbc == bc && tbc->num_upvals == 0) {
                    as.ck = CallKind::Self;
                    as.cluster_idx = my_cluster_idx;
                    as.elided = !forbid_global_elision;
                } else if (tbc->jit_code_int && tbc->jit_epoch == v.jit_epoch && tbc->num_upvals == 0) {
                    as.ck = CallKind::ExternalJit;
                    as.elided = !forbid_global_elision;
                } else {
                    return false;
                }
                stk.push_back(as);
                if (!as.elided) {
                    int d = active_depth(stk);
                    if (d > info.max_sd) info.max_sd = d;
                }
                break;
            }
            case OP_POP:
                if (!pop_val(1)) return false;
                break;
            case OP_DUP:
                if (stk.empty() || stk.back().elided) return false;
                push_val();
                break;
            case OP_LOCAL_SET:
                if (!pop_val(1)) return false;
                break;
            case OP_CLEAR_LOCALS:
                break;
            case OP_ADD2:
            case OP_SUB2:
            case OP_MUL2:
            case OP_DIV2:
                if (!pop_val(2)) return false;
                info.has_nursery_alloc = true; // FP path may bump-alloc a 24-byte RealObj
                push_val();
                break;
            case OP_ADDN: {
                uint8_t na = dec_a(insn);
                if (na == 0 || na > 16 || !pop_val(na)) return false;
                if (na >= 3) info.has_nursery_alloc = true;
                push_val();
                break;
            }
            case OP_CONS:
            case OP_PRIM_CONS:
                if (!pop_val(2)) return false;
                info.has_nursery_alloc = true;
                push_val();
                break;
            case OP_VEC_REF:
                if (!vector_layout_verified() || !pop_val(2)) return false;
                push_val();
                break;
            case OP_VEC_SET:
                if (!vector_layout_verified() || !pop_val(3)) return false;
                info.has_side_effect = true;
                push_val();
                break;
            case OP_MAKE_VEC: {
                uint8_t na = dec_a(insn);
                if (na < 1 || na > 2 || !pop_val(na)) return false;
                info.has_side_effect = true;
                push_val();
                break;
            }
            case OP_NUMEQ2:
            case OP_LT2:
            case OP_LE2:
            case OP_GT2:
            case OP_GE2:
            case OP_EQ:
            case OP_PRIM_EQ:
                if (!pop_val(2)) return false;
                push_val();
                break;
            case OP_ABS:
                if (!pop_val(1)) return false;
                info.has_nursery_alloc = true;
                push_val();
                break;
            case OP_ADD1:
            case OP_SUB1:
            case OP_EVENP:
            case OP_ODDP:
            case OP_NULLP:
            case OP_PAIRP:
            case OP_NOT:
            case OP_CAR:
            case OP_CDR:
                if (!pop_val(1)) return false;
                push_val();
                break;
            case OP_JUMP: {
                int32_t tgt = static_cast<int32_t>(next_pc) + dec_s16(insn);
                if (tgt < 0 || !push_succ(static_cast<size_t>(tgt), stk)) return false;
                pc = n;
                continue;
            }
            case OP_JUMP_IF_FALSE:
            case OP_JUMP_IF_TRUE: {
                if (!pop_val(1)) return false;
                int32_t tgt = static_cast<int32_t>(next_pc) + dec_s16(insn);
                if (tgt < 0 || !push_succ(static_cast<size_t>(tgt), stk)) return false;
                break;
            }
            case OP_JUMP_IF_FALSE_KEEP:
            case OP_JUMP_IF_TRUE_KEEP: {
                if (stk.empty() || stk.back().elided) return false;
                int32_t tgt = static_cast<int32_t>(next_pc) + dec_s16(insn);
                if (tgt < 0 || !push_succ(static_cast<size_t>(tgt), stk)) return false;
                stk.pop_back();
                break;
            }
            case OP_LOCAL_LT_IMM_JF:
            case OP_LOCAL_EQ_IMM_JF: {
                int16_t delta = static_cast<int16_t>(code[pc + 1] & 0xFFFFu);
                int32_t tgt = static_cast<int32_t>(next_pc) + delta;
                if (tgt < 0 || !push_succ(static_cast<size_t>(tgt), stk)) return false;
                break;
            }
            case OP_CALL:
            case OP_TAIL_CALL: {
                size_t na = dec_u24(insn);
                if (na > 6) return false;
                if (stk.size() < na + 1) return false;
                if (!pop_val(na)) return false;
                AbsSlot callee = stk.back();
                stk.pop_back();

                CallInfo ci;
                if (callee.ck == CallKind::Self || callee.ck == CallKind::ClusterDirect ||
                    callee.ck == CallKind::GuardedCluster || callee.ck == CallKind::ExternalJit) {
                    if (callee.target_bc->arity_req != na || callee.target_bc->has_rest) {
                        if (callee.ck == CallKind::GuardedCluster) {
                            ci.kind = CallKind::Indirect;
                            ci.skip_callee_slot = false;
                        } else {
                            return false;
                        }
                    } else {
                        ci.kind = callee.ck;
                        ci.cluster_idx = callee.cluster_idx;
                        ci.target_bc = callee.target_bc;
                        ci.guard_var = callee.guard_var;
                        ci.skip_callee_slot = callee.elided;
                        if (callee.elided) {
                            info.skip_op_at[static_cast<size_t>(callee.producer_pc)] = true;
                        }
                        if (callee.guard_var) {
                            consumed_global_ref[static_cast<size_t>(callee.producer_pc)] = true;
                            info.guarded_vars.push_back(callee.guard_var);
                        }
                    }
                } else {
                    if (callee.elided) return false;
                    ci.kind = CallKind::Indirect;
                    ci.skip_callee_slot = false;
                }
                if (ci.kind == CallKind::ExternalJit && ci.target_bc) {
                    if (ci.target_bc->jit_can_bailout) info.calls_bailout_external = true;
                    if (ci.target_bc->jit_has_side_effect) {
                        // A non-tail call to a side-effecting external callee means THIS function
                        // performs a side effect before subsequent ops (must never bail out!).
                        // A tail call performs no ops afterward, so this function stays pure
                        // before the tail call while propagating jit_has_side_effect to its own callers.
                        if (op == OP_CALL) info.has_side_effect = true;
                        else info.has_tail_indirect = true;
                    }
                }
                if (ci.kind == CallKind::Indirect) {
                    // Non-tail indirect callbacks may mutate state before later bailout-capable ops;
                    // decline JIT for non-tail indirect calls so callbacks never re-execute on bailout!
                    if (op == OP_CALL) return false;
                    info.has_tail_indirect = true;
                } else if (ci.kind == CallKind::GuardedCluster && op == OP_TAIL_CALL) {
                    info.has_tail_indirect = true;
                }
                info.call_at[pc] = ci;

                if (op == OP_CALL) {
                    info.has_non_tail_call = true;
                    push_val();
                } else {
                    pc = n;
                    continue;
                }
                break;
            }
            case OP_RETURN: {
                if (!pop_val(1)) return false;
                pc = n;
                continue;
            }
            default:
                return false;
            }

            if (next_pc < n) {
                if (!push_succ(next_pc, stk)) return false;
                break;
            }
            pc = next_pc;
        }
    }

    // Verify every OP_GLOBAL_REF was consumed as a direct call, and detect self-tail-call loops
    for (size_t i = 0; i < n; ) {
        uint8_t op = dec_op(code[i]);
        if (info.sd_at[i] >= 0) {
            if (op == OP_GLOBAL_REF && !consumed_global_ref[i]) {
                return false;
            }
            if (op == OP_TAIL_CALL &&
                (info.call_at[i].kind == CallKind::Self ||
                 (info.call_at[i].kind == CallKind::GuardedCluster && info.call_at[i].cluster_idx == my_cluster_idx))) {
                info.has_self_loop = true;
            }
        }
        i += is_two_word_op(op) ? 2 : 1;
    }

    info.ok = true;
    return true;
}

// ============================================================================
// Early-Exit Leaf Fast-Path Detector (Shrink-Wrapping for Non-Tail Recursive Fns)
// ============================================================================

struct LeafEarlyExit {
    bool valid = false;
    int cmp_kind = 0;
    uint16_t a_slot = 0;
    uint16_t b_slot = 0;
    int16_t imm = 0;
    Cond recurse_cond = COND_LT;
    bool ret_is_local = true;
    uint16_t ret_slot = 0;
    uint64_t ret_imm_bits = 0;
    size_t recurse_pc = 0;
};

static bool match_simple_return(const BytecodeObj* bc, size_t pc,
                                bool& is_local, uint16_t& slot, uint64_t& imm_bits) {
    const auto& code = bc->code;
    if (pc + 1 >= code.size()) return false;
    if (dec_op(code[pc + 1]) != OP_RETURN) return false;
    uint32_t insn = code[pc];
    uint8_t op = dec_op(insn);
    if (op == OP_LOCAL_REF) {
        uint32_t s = dec_u24(insn);
        if (s < bc->arity_req) {
            is_local = true;
            slot = static_cast<uint16_t>(s);
            return true;
        }
        return false;
    }
    if (op == OP_FIXNUM) {
        is_local = false;
        imm_bits = SCM::from_fixnum(dec_s16(insn)).bits;
        return true;
    }
    if (op == OP_CONST) {
        SCM c = bc->consts[dec_u24(insn)];
        if (c.is_heap()) return false;
        is_local = false;
        imm_bits = c.bits;
        return true;
    }
    if (op == OP_TRUE) { is_local = false; imm_bits = SCM_BOOL_T.bits; return true; }
    if (op == OP_FALSE) { is_local = false; imm_bits = SCM_BOOL_F.bits; return true; }
    if (op == OP_NIL) { is_local = false; imm_bits = SCM_EOL.bits; return true; }
    return false;
}

static bool detect_leaf_early_exit(const BytecodeObj* bc, const PrepassInfo& info, LeafEarlyExit& out) {
    if (!info.has_non_tail_call || bc->num_upvals > 0) return false;
    const auto& code = bc->code;
    size_t n = code.size();
    if (n < 4) return false;

    uint8_t op0 = dec_op(code[0]);
    if (op0 == OP_LOCAL_LT_IMM_JF || op0 == OP_LOCAL_EQ_IMM_JF) {
        uint8_t sl = dec_a(code[0]);
        int16_t imm = dec_s16(code[0]);
        int16_t delta = static_cast<int16_t>(code[1] & 0xFFFFu);
        size_t fall_pc = 2;
        size_t jump_pc = static_cast<size_t>(2 + delta);
        if (sl >= bc->arity_req || jump_pc >= n) return false;
        Cond cond_true = (op0 == OP_LOCAL_LT_IMM_JF) ? COND_LT : COND_EQ;
        if (match_simple_return(bc, fall_pc, out.ret_is_local, out.ret_slot, out.ret_imm_bits)) {
            out.valid = true; out.cmp_kind = 1; out.a_slot = sl; out.imm = imm;
            out.recurse_cond = invert_cond(cond_true); out.recurse_pc = jump_pc;
            return true;
        }
        if (match_simple_return(bc, jump_pc, out.ret_is_local, out.ret_slot, out.ret_imm_bits)) {
            out.valid = true; out.cmp_kind = 1; out.a_slot = sl; out.imm = imm;
            out.recurse_cond = cond_true; out.recurse_pc = fall_pc;
            return true;
        }
        return false;
    }

    if (n >= 5 && dec_op(code[0]) == OP_LOCAL_REF && dec_op(code[1]) == OP_LOCAL_REF) {
        uint32_t sa = dec_u24(code[0]);
        uint32_t sb = dec_u24(code[1]);
        if (sa >= bc->arity_req || sb >= bc->arity_req) return false;
        uint8_t cop = dec_op(code[2]);
        Cond c;
        switch (cop) {
        case OP_LT2: c = COND_LT; break;
        case OP_LE2: c = COND_LE; break;
        case OP_GT2: c = COND_GT; break;
        case OP_GE2: c = COND_GE; break;
        case OP_NUMEQ2: c = COND_EQ; break;
        default: return false;
        }
        size_t jpc = 3;
        bool negated = false;
        if (jpc < n && dec_op(code[jpc]) == OP_NOT) { negated = true; ++jpc; }
        if (jpc >= n) return false;
        uint8_t jop = dec_op(code[jpc]);
        if (jop != OP_JUMP_IF_FALSE && jop != OP_JUMP_IF_TRUE) return false;
        size_t fall_pc = jpc + 1;
        int32_t jump_tgt = static_cast<int32_t>(fall_pc) + dec_s16(code[jpc]);
        if (jump_tgt < 0 || static_cast<size_t>(jump_tgt) >= n) return false;
        size_t jump_pc = static_cast<size_t>(jump_tgt);
        Cond cond_after_not = negated ? invert_cond(c) : c;
        Cond jump_cond = (jop == OP_JUMP_IF_FALSE) ? invert_cond(cond_after_not) : cond_after_not;

        if (match_simple_return(bc, fall_pc, out.ret_is_local, out.ret_slot, out.ret_imm_bits)) {
            out.valid = true; out.cmp_kind = 0;
            out.a_slot = static_cast<uint16_t>(sa); out.b_slot = static_cast<uint16_t>(sb);
            out.recurse_cond = jump_cond; out.recurse_pc = jump_pc;
            return true;
        }
        if (match_simple_return(bc, jump_pc, out.ret_is_local, out.ret_slot, out.ret_imm_bits)) {
            out.valid = true; out.cmp_kind = 0;
            out.a_slot = static_cast<uint16_t>(sa); out.b_slot = static_cast<uint16_t>(sb);
            out.recurse_cond = invert_cond(jump_cond); out.recurse_pc = fall_pc;
            return true;
        }
    }
    return false;
}

// ============================================================================
// General ARM64 Cluster Compiler (Zero-Frame Mode + Frame Mode)
// ============================================================================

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
    Label int_entry_lbl;
    int32_t ext_word_off = -1;
    int32_t int_word_off = -1;
};

struct Arm64FnEmitter {
    Arm64Asm& a;
    std::vector<ClusterMember>& members;
    int my_idx;
    const std::unordered_map<BytecodeObj*, int>& cluster_map;

    BytecodeObj* bc;
    const PrepassInfo& info;
    LeafEarlyExit leaf;

    bool zero_frame = false;
    int num_locals = 0;
    int self_slot = -1;      // In Frame Mode with upvals: holds saved x6 (self_cl)
    int stack_base_slot = 0; // First operand stack virtual slot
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
    };
    struct FpBinopStub {
        Label stub_lbl;
        Label cont_lbl;
        uint8_t op; // OP_ADD2, OP_SUB2, OP_MUL2
        int a_vslot;
        int b_vslot;
        int dst_vslot;
        uint32_t live_mask;
        // snapshot of aliases for a_vslot / b_vslot at emit time
        int a_alias;
        int b_alias;
    };
    struct FpAddnStub {
        Label stub_lbl;
        Label cont_lbl;
        uint8_t na;
        int base_sd;
        uint32_t live_mask;
        int arg_aliases[16];
    };
    struct SlowOpStub {
        Label stub_lbl;
        Label cont_lbl;
        SlowOpKind kind;
        int a_vslot;
        int b_vslot; // -1 if unused, -2 if b_imm
        int c_vslot; // -1 if unused
        uint64_t b_imm;
        int dst_vslot; // -1 if fused branch
        int a_alias;
        int b_alias;
        int c_alias;
        // For fused cmp+jump slow path:
        bool is_branch;
        bool jump_if_true; // true => jump if result != #f, false => jump if result == #f
        size_t branch_tgt_pc;
        VariableObj* fallback_var = nullptr;
    };
    struct GlobalCallStub {
        Label stub_lbl;
        Label cont_lbl;
        uint32_t na;
        bool is_tail;
    };
    VariableObj* global_var_at(uint16_t gi) const {
        if (gi < bc->globals.size() && is_variable(bc->globals[gi])) {
            return as_obj<VariableObj>(bc->globals[gi]);
        }
        return nullptr;
    }
    void emit_rebound_guard(bool is_arith, Label& stub_lbl) {
        a.ldrb_off(X16, X28, static_cast<uint32_t>(is_arith ? offsetof(JitCtx, arith_rebound)
                                                            : offsetof(JitCtx, core_rebound)));
        a.cbnz(X16, stub_lbl);
    }
    struct Lit64 {
        Label lbl;
        uint64_t val;
    };
    std::vector<ScavengeStub> scavenge_stubs;
    std::vector<IndirectSlowStub> icall_stubs;
    std::vector<FpBinopStub> fp_binop_stubs;
    std::vector<FpAddnStub> fp_addn_stubs;
    std::vector<SlowOpStub> slow_op_stubs;
    std::vector<GlobalCallStub> gcall_stubs;
    std::vector<Lit64> literals;
    std::vector<int> alias; // per-vslot: -1 = canonical slot_reg/spill, >=0 = aliased to Reg(alias[v])

    Arm64FnEmitter(Arm64Asm& asm_ref, std::vector<ClusterMember>& mems, int idx,
                   const std::unordered_map<BytecodeObj*, int>& cmap)
        : a(asm_ref), members(mems), my_idx(idx), cluster_map(cmap),
          bc(mems[static_cast<size_t>(idx)].bc),
          info(mems[static_cast<size_t>(idx)].info),
          pc_labels(bc->code.size() + 1) {}

    bool slot_in_reg(int slot) const noexcept {
        return zero_frame ? (slot < 14) : (slot < 7);
    }
    Reg slot_reg(int slot) const noexcept {
        return zero_frame ? ZERO_FRAME_REGS[slot] : FRAME_REGS[slot];
    }
    uint32_t slot_off(int slot) const noexcept {
        return static_cast<uint32_t>(spill_base_off + (slot - 7) * 8);
    }

    int local_slot(int idx) const noexcept { return idx; }
    int stack_slot(int sd) const noexcept { return stack_base_slot + sd; }

    void clear_aliases() {
        std::fill(alias.begin(), alias.end(), -1);
    }

    // Before overwriting `vslot`'s canonical register, materialize any other slot aliased to it!
    void prepare_write_slot(int vslot) {
        if (slot_in_reg(vslot)) {
            int r = static_cast<int>(slot_reg(vslot));
            for (int k = 0; k < static_cast<int>(alias.size()); ++k) {
                if (k != vslot && alias[static_cast<size_t>(k)] == r) {
                    if (slot_in_reg(k)) a.mov(slot_reg(k), static_cast<Reg>(r));
                    else a.str_off(static_cast<Reg>(r), SP, slot_off(k));
                    alias[static_cast<size_t>(k)] = -1;
                }
            }
        }
        if (vslot < static_cast<int>(alias.size())) alias[static_cast<size_t>(vslot)] = -1;
    }

    // Materialize any aliased stack slots [0 .. sd-1] into their canonical slots before a branch!
    void materialize_stack_aliases(int sd) {
        for (int i = 0; i < sd; ++i) {
            int vs = stack_slot(i);
            int al = alias[static_cast<size_t>(vs)];
            if (al >= 0) {
                if (slot_in_reg(vs)) a.mov(slot_reg(vs), static_cast<Reg>(al));
                else a.str_off(static_cast<Reg>(al), SP, slot_off(vs));
                alias[static_cast<size_t>(vs)] = -1;
            }
        }
    }

    Reg read_slot(int vslot, Reg scratch) {
        if (vslot < static_cast<int>(alias.size()) && alias[static_cast<size_t>(vslot)] >= 0) {
            return static_cast<Reg>(alias[static_cast<size_t>(vslot)]);
        }
        if (slot_in_reg(vslot)) return slot_reg(vslot);
        a.ldr_off(scratch, SP, slot_off(vslot));
        return scratch;
    }

    Reg dst_reg(int vslot) {
        prepare_write_slot(vslot);
        return slot_in_reg(vslot) ? slot_reg(vslot) : X15;
    }

    void finish_write(int vslot, Reg src) {
        if (!slot_in_reg(vslot)) a.str_off(src, SP, slot_off(vslot));
    }

    void write_slot(int vslot, Reg src) {
        prepare_write_slot(vslot);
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

    // Parallel move: srcs[0..na-1] -> ARG_REGS[0..na-1], breaking cycles via X15!
    void emit_parallel_arg_moves(Reg* srcs, size_t na) {
        bool done[6] = {false, false, false, false, false, false};
        size_t rem = 0;
        for (size_t i = 0; i < na; ++i) {
            if (srcs[i] == ARG_REGS[i]) done[i] = true;
            else ++rem;
        }
        while (rem > 0) {
            bool progress = false;
            for (size_t i = 0; i < na; ++i) {
                if (done[i]) continue;
                Reg dst = ARG_REGS[i];
                bool conflict = false;
                for (size_t j = 0; j < na; ++j) {
                    if (!done[j] && j != i && srcs[j] == dst) { conflict = true; break; }
                }
                if (!conflict) {
                    a.mov(dst, srcs[i]);
                    done[i] = true;
                    --rem;
                    progress = true;
                }
            }
            if (!progress) {
                // Break cycle using X15
                for (size_t i = 0; i < na; ++i) {
                    if (!done[i]) {
                        Reg dst = ARG_REGS[i];
                        a.mov(X15, dst);
                        for (size_t j = 0; j < na; ++j) {
                            if (!done[j] && srcs[j] == dst) srcs[j] = X15;
                        }
                        break;
                    }
                }
            }
        }
    }

    Reg read_self_cl(Reg scratch) {
        if (zero_frame) return X6;
        return read_slot(self_slot, scratch);
    }

    Label& exc_unwind_lbl() noexcept {
        return zero_frame ? bailout_leaf_lbl : bailout_frame_lbl;
    }

    bool used_bailout = false;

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
                int al = (vs < static_cast<int>(alias.size())) ? alias[static_cast<size_t>(vs)] : -1;
                mask |= reg_to_mask_bit(al >= 0 ? static_cast<Reg>(al) : slot_reg(vs));
            }
            if (bc->num_upvals > 0) mask |= reg_to_mask_bit(X6);
        }
        return mask;
    }

    void emit_ext_entry() {
        auto& m = members[static_cast<size_t>(my_idx)];
        m.ext_word_off = a.cur_pos();
        a.bind(m.ext_entry_lbl);
        // Save C++ callee-saved x29, x30, x19..x28 (12 regs = 96 bytes)
        a.stp_pre(X29, X30, SP, -96);
        a.mov_fp_sp();
        a.stp_off(X19, X20, SP, 16);
        a.stp_off(X21, X22, SP, 32);
        a.stp_off(X23, X24, SP, 48);
        a.stp_off(X25, X26, SP, 64);
        a.stp_off(X27, X28, SP, 80);

        // Setup JIT context registers: x28 = ctx, ctx->ext_fp = x29, x26/x27 = Heap::bump_.ptr/end
        a.mov(X28, X7);
        a.str_off(X29, X28, static_cast<uint32_t>(offsetof(JitCtx, ext_fp)));
        a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, bump_cursor)));
        a.ldp_off(X26, X27, X16, 0);

        // Initialize x19..x25 to SCM_BOOL_F (0x04) so every saved reg in JIT frames is exact SCM!
        a.movz(X19, static_cast<uint16_t>(SCM_BOOL_F.bits), 0);
        a.mov(X20, X19); a.mov(X21, X19); a.mov(X22, X19);
        a.mov(X23, X19); a.mov(X24, X19); a.mov(X25, X19);

        a.bl(m.int_entry_lbl);

        // Persist updated Heap::bump_.ptr back directly into Heap!
        a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, bump_cursor)));
        a.str_off(X26, X16, 0);

        a.ldp_off(X19, X20, SP, 16);
        a.ldp_off(X21, X22, SP, 32);
        a.ldp_off(X23, X24, SP, 48);
        a.ldp_off(X25, X26, SP, 64);
        a.ldp_off(X27, X28, SP, 80);
        a.ldp_post(X29, X30, SP, 96);
        a.ret();
    }

    void emit_leaf_check(Label& on_recurse, Label* on_ret, Label& on_bail) {
        if (leaf.cmp_kind == 0) {
            Reg ra = ARG_REGS[leaf.a_slot];
            Reg rb = ARG_REGS[leaf.b_slot];
            a.and_reg(X16, ra, rb);
            a.tbz(X16, 1, on_bail);
            a.cmp_reg(ra, rb);
            a.b_cond(leaf.recurse_cond, on_recurse);
        } else {
            Reg ra = ARG_REGS[leaf.a_slot];
            a.tbz(ra, 1, on_bail);
            uint64_t imm_tag = SCM::from_fixnum(leaf.imm).bits;
            if (imm_tag < 4096ULL) {
                a.cmp_imm(ra, static_cast<uint16_t>(imm_tag));
            } else {
                a.mov_imm64(X16, imm_tag);
                a.cmp_reg(ra, X16);
            }
            a.b_cond(leaf.recurse_cond, on_recurse);
        }
        if (leaf.ret_is_local) a.mov(X0, ARG_REGS[leaf.ret_slot]);
        else a.mov_imm64(X0, leaf.ret_imm_bits);
        if (on_ret) a.b(*on_ret);
        else a.ret();
    }

    void emit_prologue() {
        // Check C stack limit from ctx->stack_limit ([x28, #0])
        a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, stack_limit)));
        a.cmp_sp_reg(X16);
        if (info.has_side_effect) {
            size_t si = slow_op_stubs.size();
            slow_op_stubs.push_back({Label{}, Label{}, SLOW_STACK_OVERFLOW, -1, -1, -1, 0, -1, -1, -1, -1, false, false, 0});
            a.b_cond(COND_CC, slow_op_stubs[si].stub_lbl);
            a.bind(slow_op_stubs[si].cont_lbl);
        } else {
            used_bailout = true;
            a.b_cond(COND_CC, bailout_leaf_lbl);
        }

        a.stp_pre(X29, X30, SP, -frame_bytes);
        a.mov_fp_sp(); // Exact ARM64 FP chain for nursery GC!
        int off = 16;
        for (int i = 0; i < num_reg_slots; i += 2) {
            if (i + 1 < num_reg_slots) {
                a.stp_off(FRAME_REGS[i], FRAME_REGS[i + 1], SP, off);
                off += 16;
            } else {
                a.str_off(FRAME_REGS[i], SP, static_cast<uint32_t>(off));
                off += 8;
            }
        }
        // Initialize any uninitialized spill/padding slots to SCM_BOOL_F for exact GC!
        if (info.has_nursery_alloc && frame_bytes > off) {
            a.movz(X16, static_cast<uint16_t>(SCM_BOOL_F.bits), 0);
            for (int p = off; p < frame_bytes; p += 8) {
                a.str_off(X16, SP, static_cast<uint32_t>(p));
            }
        }
    }

    void emit_restore_frame_only() {
        int off = 16;
        for (int i = 0; i < num_reg_slots; i += 2) {
            if (i + 1 < num_reg_slots) {
                a.ldp_off(FRAME_REGS[i], FRAME_REGS[i + 1], SP, off);
                off += 16;
            } else {
                a.ldr_off(FRAME_REGS[i], SP, static_cast<uint32_t>(off));
                off += 8;
            }
        }
        a.ldp_post(X29, X30, SP, frame_bytes);
    }

    void emit_epilogue() {
        emit_restore_frame_only();
        a.ret();
    }

    void emit_load_args_to_locals() {
        if (zero_frame) {
            // Args 0..arity_req-1 are ALREADY in X0..X{arity_req-1}!
            if (num_locals > static_cast<int>(bc->arity_req)) {
                a.mov_imm64(X16, SCM_UNSPECIFIED.bits);
                for (int i = bc->arity_req; i < num_locals; ++i) {
                    write_slot(local_slot(i), X16);
                }
            }
            return;
        }
        for (uint16_t i = 0; i < bc->arity_req; ++i) {
            write_slot(local_slot(i), ARG_REGS[i]);
        }
        if (num_locals > static_cast<int>(bc->arity_req)) {
            a.mov_imm64(X16, SCM_UNSPECIFIED.bits);
            for (int i = bc->arity_req; i < num_locals; ++i) {
                write_slot(local_slot(i), X16);
            }
        }
        if (self_slot >= 0) {
            write_slot(self_slot, X6);
        }
    }

    // Helper: load a fixnum or RealObj SCM from `src` into FP register `dreg` (clobbers X16), else branch to `on_fail`!
    void emit_load_double(Reg src, uint8_t dreg, Label& on_fail) {
        Label not_fix, loaded;
        a.tbz(src, 1, not_fix);
        a.asr_imm(X16, src, 2);
        a.scvtf_d_x(dreg, X16);
        a.b(loaded);
        a.bind(not_fix);
        a.cbz(src, on_fail);
        a.tst_7(src);
        a.b_cond(COND_NE, on_fail);
        a.ldrb_off(X16, src, static_cast<uint32_t>(offsetof(Obj, tag)));
        a.cmp_imm(X16, static_cast<uint16_t>(ObjTag::Real));
        a.b_cond(COND_NE, on_fail);
        a.ldr_d_off(dreg, src, real_val_offset());
        a.bind(loaded);
    }

    // Helper: bump-allocate a 24-byte unified BumpArena RealObj holding D0, write into `dst_vslot`!
    void emit_alloc_real_d0(int dst_vslot, uint32_t live_mask) {
        size_t sidx = scavenge_stubs.size();
        scavenge_stubs.push_back({Label{}, Label{}, live_mask});
        a.bind(scavenge_stubs[sidx].retry_lbl);
        a.add_imm(X16, X26, static_cast<uint16_t>(sizeof(RealObj)));
        a.cmp_reg(X16, X27);
        a.b_cond(COND_HI, scavenge_stubs[sidx].stub_lbl);
        a.movz(X15, 0, 0);
        a.ldr_lit(X17, add_lit64(make_bump_real_hdr1()));
        a.stp_off(X15, X17, X26, 0);
        a.str_d_off(0, X26, real_val_offset());
        write_slot(dst_vslot, X26);
        a.mov(X26, X16);
    }

    // Helper: read a vslot using a previously captured alias snapshot (for out-of-line stubs)
    Reg read_slot_snap(int vslot, int snap_alias, Reg scratch) {
        if (snap_alias >= 0) return static_cast<Reg>(snap_alias);
        if (slot_in_reg(vslot)) return slot_reg(vslot);
        a.ldr_off(scratch, SP, slot_off(vslot));
        return scratch;
    }

    void emit_cmp_bool_result(Cond c, int dst_slot) {
        a.mov_imm64(X16, SCM_BOOL_T.bits);
        a.mov_imm64(X17, SCM_BOOL_F.bits);
        a.csel(X15, X16, X17, c);
        write_slot(dst_slot, X15);
    }

    void emit_eq_keyword_guard(Reg ra, Reg rb, Label& on_kw) {
        Label eq_ok;
        a.cmp_reg(ra, rb);
        a.b_cond(COND_EQ, eq_ok);
        a.cbz(ra, eq_ok);
        a.cbz(rb, eq_ok);
        a.orr_reg(X17, ra, rb);
        a.tst_7(X17);
        a.b_cond(COND_NE, eq_ok);
        a.ldrb_off(X17, ra, static_cast<uint32_t>(offsetof(Obj, tag)));
        a.cmp_imm(X17, static_cast<uint16_t>(ObjTag::Keyword));
        a.b_cond(COND_EQ, on_kw);
        a.bind(eq_ok);
    }

    bool emit_function() {
        num_locals = bc->max_locals;
        int zf_total = num_locals + info.max_sd;
        zero_frame = (!info.has_non_tail_call && zf_total <= 14);

        if (zero_frame) {
            self_slot = -1;
            stack_base_slot = num_locals;
            total_slots = zf_total;
            num_reg_slots = total_slots;
            num_spill_slots = 0;
            frame_bytes = 0;
        } else {
            self_slot = (bc->num_upvals > 0) ? num_locals : -1;
            stack_base_slot = num_locals + (self_slot >= 0 ? 1 : 0);
            total_slots = stack_base_slot + info.max_sd;
            num_reg_slots = std::min(total_slots, 7);
            num_spill_slots = std::max(0, total_slots - 7);
            int save_bytes = ((num_reg_slots * 8) + 15) & ~15;
            spill_base_off = 16 + save_bytes;
            frame_bytes = ((spill_base_off + num_spill_slots * 8) + 15) & ~15;
            if (frame_bytes > 504) return false;
            if (!info.has_side_effect) {
                detect_leaf_early_exit(bc, info, leaf);
            }
        }

        // 1. External entry (for top-level jit_invoke)
        emit_ext_entry();

        // 2. Internal entry
        auto& me = members[static_cast<size_t>(my_idx)];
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

        // 3. Emit bytecode instructions
        alias.assign(static_cast<size_t>(total_slots + 2), -1);
        const auto& code = bc->code;
        size_t n = code.size();

        // Precompute jump targets so we clear basic-block copy aliases at control-flow joins!
        std::vector<bool> is_jtarget(n + 1, false);
        if (leaf.valid && leaf.recurse_pc < n) is_jtarget[leaf.recurse_pc] = true;
        for (size_t k = 0; k < n; ) {
            uint8_t kop = dec_op(code[k]);
            size_t kn = k + (is_two_word_op(kop) ? 2 : 1);
            int32_t t = -1;
            if (kop == OP_JUMP || kop == OP_JUMP_IF_FALSE || kop == OP_JUMP_IF_TRUE ||
                kop == OP_JUMP_IF_FALSE_KEEP || kop == OP_JUMP_IF_TRUE_KEEP) {
                t = static_cast<int32_t>(kn) + dec_s16(code[k]);
            } else if (kop == OP_LOCAL_LT_IMM_JF || kop == OP_LOCAL_EQ_IMM_JF) {
                t = static_cast<int32_t>(kn) + static_cast<int16_t>(code[k + 1] & 0xFFFFu);
            }
            if (t >= 0 && static_cast<size_t>(t) <= n) is_jtarget[static_cast<size_t>(t)] = true;
            k = kn;
        }

        for (size_t pc = 0; pc < n; ) {
            a.bind(pc_labels[pc]);
            if (is_jtarget[pc]) clear_aliases();
            uint32_t insn = code[pc];
            uint8_t op = dec_op(insn);
            size_t next_pc = pc + (is_two_word_op(op) ? 2 : 1);

            if (info.sd_at[pc] < 0) {
                pc = next_pc;
                continue;
            }
            int sd = info.sd_at[pc];

            // Skip elided direct-call callee producers
            if (info.skip_op_at[pc]) {
                pc = next_pc;
                continue;
            }

            // Peephole 1: fuse OP_NULLP [+ OP_NOT] + OP_JUMP_IF_FALSE/TRUE (pure functions only;
            // side-effecting functions emit guarded OP_NULLP / OP_NOT so mid-execution rebinds work!)
            if (op == OP_NULLP && !info.has_side_effect) {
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
                    size_t tgt = static_cast<size_t>(static_cast<int32_t>(jpc + 1) + dec_s16(code[jpc]));
                    bool jif = (dec_op(code[jpc]) == OP_JUMP_IF_FALSE);
                    a.cmp_imm(ra, static_cast<uint16_t>(SCM_EOL.bits));
                    Cond c = COND_EQ;
                    if (neg) c = invert_cond(c);
                    if (jif) c = invert_cond(c);
                    a.b_cond(c, pc_labels[tgt]);
                    pc = jpc + 1;
                    continue;
                }
            }

            // Peephole 2: fuse <cmp> [+ OP_NOT] + OP_JUMP_IF_FALSE/TRUE (and tail OP_JUMP_IF_FALSE_KEEP -> OP_RETURN)
            if (op == OP_LT2 || op == OP_LE2 || op == OP_GT2 || op == OP_GE2 || op == OP_NUMEQ2 || op == OP_EQ || op == OP_PRIM_EQ) {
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
                    size_t tgt = static_cast<size_t>(static_cast<int32_t>(jpc + 1) + dec_s16(code[jpc]));
                    bool is_tail_jfk = (jop == OP_JUMP_IF_FALSE_KEEP);
                    if (!is_tail_jfk || (tgt < n && dec_op(code[tgt]) == OP_RETURN)) {
                        int avs = stack_slot(sd - 2), bvs = stack_slot(sd - 1);
                        int a_al = alias[static_cast<size_t>(avs)], b_al = alias[static_cast<size_t>(bvs)];
                        materialize_stack_aliases(sd - 2);
                        bool jif = (jop != OP_JUMP_IF_TRUE);
                        if (op != OP_EQ && op != OP_PRIM_EQ) {
                            if (info.has_side_effect) {
                                SlowOpKind sk = (op == OP_LT2) ? SLOW_LT2 : (op == OP_LE2) ? SLOW_LE2
                                              : (op == OP_GT2) ? SLOW_GT2 : (op == OP_GE2) ? SLOW_GE2 : SLOW_NUMEQ2;
                                bool jump_if_true = (jif == neg);
                                size_t si = slow_op_stubs.size();
                                slow_op_stubs.push_back({Label{}, Label{}, sk, avs, bvs, -1, 0, -1, a_al, b_al, -1,
                                                         true, jump_if_true, tgt, global_var_at(dec_b(insn))});
                                emit_rebound_guard(true, slow_op_stubs[si].stub_lbl);
                                Reg ra = read_slot(avs, X15);
                                Reg rb = read_slot(bvs, X16);
                                a.and_reg(X17, ra, rb);
                                a.tbz(X17, 1, slow_op_stubs[si].stub_lbl);
                                a.cmp_reg(ra, rb);
                                Cond c = (op == OP_LT2) ? COND_LT : (op == OP_LE2) ? COND_LE
                                       : (op == OP_GT2) ? COND_GT : (op == OP_GE2) ? COND_GE : COND_EQ;
                                if (neg) c = invert_cond(c);
                                if (jif) c = invert_cond(c);
                                a.b_cond(c, pc_labels[tgt]);
                                a.bind(slow_op_stubs[si].cont_lbl);
                                pc = jpc + 1;
                                continue;
                            }
                            Reg ra = read_slot(avs, X15);
                            Reg rb = read_slot(bvs, X16);
                            a.and_reg(X17, ra, rb);
                            a.tbz(X17, 1, bail_lbl());
                            a.cmp_reg(ra, rb);
                        } else if (op == OP_EQ) {
                            if (info.has_side_effect) {
                                bool jump_if_true = (jif == neg);
                                size_t si = slow_op_stubs.size();
                                slow_op_stubs.push_back({Label{}, Label{}, SLOW_EQ, avs, bvs, -1, 0, -1, a_al, b_al, -1,
                                                         true, jump_if_true, tgt, global_var_at(dec_b(insn))});
                                emit_rebound_guard(false, slow_op_stubs[si].stub_lbl);
                                Reg ra = read_slot(avs, X15);
                                Reg rb = read_slot(bvs, X16);
                                emit_eq_keyword_guard(ra, rb, slow_op_stubs[si].stub_lbl);
                                a.cmp_reg(ra, rb);
                                Cond c = COND_EQ;
                                if (neg) c = invert_cond(c);
                                if (jif) c = invert_cond(c);
                                a.b_cond(c, pc_labels[tgt]);
                                a.bind(slow_op_stubs[si].cont_lbl);
                                pc = jpc + 1;
                                continue;
                            }
                            Reg ra = read_slot(avs, X15);
                            Reg rb = read_slot(bvs, X16);
                            emit_eq_keyword_guard(ra, rb, bail_lbl());
                            a.cmp_reg(ra, rb);
                        } else {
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
                        pc = jpc + 1;
                        continue;
                    }
                }
            }

            switch (op) {
            case OP_CONST:
                a.mov_imm64(X15, bc->consts[dec_u24(insn)].bits);
                write_slot(stack_slot(sd), X15);
                break;
            case OP_FIXNUM:
                a.mov_imm64(X15, SCM::from_fixnum(dec_s16(insn)).bits);
                write_slot(stack_slot(sd), X15);
                break;
            case OP_TRUE:
                a.mov_imm64(X15, SCM_BOOL_T.bits);
                write_slot(stack_slot(sd), X15);
                break;
            case OP_FALSE:
                a.mov_imm64(X15, SCM_BOOL_F.bits);
                write_slot(stack_slot(sd), X15);
                break;
            case OP_NIL:
                a.mov_imm64(X15, SCM_EOL.bits);
                write_slot(stack_slot(sd), X15);
                break;
            case OP_UNSPEC:
                a.mov_imm64(X15, SCM_UNSPECIFIED.bits);
                write_slot(stack_slot(sd), X15);
                break;
            case OP_POP:
            case OP_CLEAR_LOCALS:
                break;
            case OP_DUP: {
                int src_vs = stack_slot(sd - 1);
                int dst_vs = stack_slot(sd);
                if (alias[static_cast<size_t>(src_vs)] >= 0) {
                    alias[static_cast<size_t>(dst_vs)] = alias[static_cast<size_t>(src_vs)];
                } else if (slot_in_reg(src_vs)) {
                    alias[static_cast<size_t>(dst_vs)] = static_cast<int>(slot_reg(src_vs));
                } else {
                    Reg r = read_slot(src_vs, X15);
                    write_slot(dst_vs, r);
                }
                break;
            }
            case OP_LOCAL_REF: {
                int lvs = local_slot(static_cast<int>(dec_u24(insn)));
                int dvs = stack_slot(sd);
                if (slot_in_reg(lvs)) {
                    // Zero-cost basic-block copy propagation!
                    alias[static_cast<size_t>(dvs)] = static_cast<int>(slot_reg(lvs));
                } else {
                    Reg d = dst_reg(dvs);
                    a.ldr_off(d, SP, slot_off(lvs));
                    finish_write(dvs, d);
                }
                break;
            }
            case OP_LOCAL_SET: {
                Reg r = read_slot(stack_slot(sd - 1), X15);
                write_slot(local_slot(static_cast<int>(dec_u24(insn))), r);
                break;
            }
            case OP_UPVAL_REF: {
                uint32_t ui = dec_u24(insn);
                Reg scl = read_self_cl(X15);
                int dvs = stack_slot(sd);
                Reg d = dst_reg(dvs);
                a.ldr_off(d, scl, 24u + 8u * ui);
                finish_write(dvs, d);
                break;
            }
            case OP_UPVAL_BOX_REF:
            case OP_UPVAL_BOX_REF_CHK: {
                uint32_t ui = dec_u24(insn);
                int dvs = stack_slot(sd);
                // Only alias to self_cl for compile-time immutable self-letrec bindings (never runtime hints,
                // which can point to a different ClosureObj instance sharing the same BytecodeObj!).
                bool is_self_hint = (ui < bc->upval_known_bc.size() && bc->upval_known_bc[ui] == SCM::from_obj(bc));
                if (is_self_hint) {
                    if (zero_frame) { alias[static_cast<size_t>(dvs)] = static_cast<int>(X6); }
                    else { Reg scl = read_self_cl(X15); write_slot(dvs, scl); }
                    break;
                }
                Reg scl = read_self_cl(X15);
                Reg d = dst_reg(dvs);
                a.ldr_off(X15, scl, 24u + 8u * ui);      // BoxObj*
                a.ldr_off(d, X15, box_val_offset());     // box->val
                if (op == OP_UPVAL_BOX_REF_CHK) {
                    if (info.has_side_effect) {
                        size_t si = slow_op_stubs.size();
                        slow_op_stubs.push_back({Label{}, Label{}, SLOW_UNBOUND_ERR, -1, -1, -1, 0, -1, -1, -1, -1, false, false, 0});
                        a.cmp_imm(d, static_cast<uint16_t>(SCM_UNDEFINED.bits));
                        a.b_cond(COND_EQ, slow_op_stubs[si].stub_lbl);
                        a.bind(slow_op_stubs[si].cont_lbl);
                    } else {
                        a.cmp_imm(d, static_cast<uint16_t>(SCM_UNDEFINED.bits));
                        a.b_cond(COND_EQ, bail_lbl());
                    }
                }
                finish_write(dvs, d);
                break;
            }
            case OP_CELL_CAR_REF:
            case OP_CELL_CDR_REF: {
                uint32_t ui = dec_u24(insn);
                int dvs = stack_slot(sd);
                Reg scl = read_self_cl(X15);
                Reg d = dst_reg(dvs);
                a.ldr_off(X15, scl, 24u + 8u * ui);      // PairObj*
                a.ldr_off(d, X15, op == OP_CELL_CAR_REF ? pair_car_offset() : pair_cdr_offset());
                finish_write(dvs, d);
                break;
            }
            case OP_BOX_REF:
            case OP_BOX_REF_CHK: {
                Reg b = read_slot(local_slot(static_cast<int>(dec_u24(insn))), X15);
                int dvs = stack_slot(sd);
                Reg d = dst_reg(dvs);
                a.ldr_off(d, b, box_val_offset());
                if (op == OP_BOX_REF_CHK) {
                    if (info.has_side_effect) {
                        size_t si = slow_op_stubs.size();
                        slow_op_stubs.push_back({Label{}, Label{}, SLOW_UNBOUND_ERR, -1, -1, -1, 0, -1, -1, -1, -1, false, false, 0});
                        a.cmp_imm(d, static_cast<uint16_t>(SCM_UNDEFINED.bits));
                        a.b_cond(COND_EQ, slow_op_stubs[si].stub_lbl);
                        a.bind(slow_op_stubs[si].cont_lbl);
                    } else {
                        a.cmp_imm(d, static_cast<uint16_t>(SCM_UNDEFINED.bits));
                        a.b_cond(COND_EQ, bail_lbl());
                    }
                }
                finish_write(dvs, d);
                break;
            }
            case OP_MAKE_CLOSURE: {
                uint32_t ci = dec_u24(insn);
                auto* child_bc = as_obj<BytecodeObj>(bc->consts[ci]);
                int child_idx = cluster_map.at(child_bc);
                uint16_t nuv = child_bc->num_upvals;
                uint32_t alloc_sz = compact_closure_size(nuv);

                size_t stub_idx = scavenge_stubs.size();
                scavenge_stubs.push_back({Label{}, Label{}, compute_live_mask(sd)});

                // Bump-pointer unified BumpArena allocation (3 instructions on hot path!)
                a.bind(scavenge_stubs[stub_idx].retry_lbl);
                a.add_imm(X16, X26, static_cast<uint16_t>(alloc_sz));
                a.cmp_reg(X16, X27);
                a.b_cond(COND_HI, scavenge_stubs[stub_idx].stub_lbl);

                // Write unified CompactClosure header using PC-relative literal loads + pairwise STP!
                bool child_jit_fast = !members[static_cast<size_t>(child_idx)].bc->jit_has_hints;
                uint64_t hdr1 = make_compact_closure_hdr1(static_cast<uint8_t>(child_bc->arity_req),
                                                          static_cast<uint8_t>(nuv), child_jit_fast);
                if (child_jit_fast) {
                    a.adr(X15, members[static_cast<size_t>(child_idx)].int_entry_lbl);
                } else {
                    a.movz(X15, 0, 0);
                }
                a.ldr_lit(X17, add_lit64(hdr1));
                a.stp_off(X15, X17, X26, 0);

                auto load_upval_into = [&](uint16_t u, Reg scratch) -> Reg {
                    uint32_t desc = child_bc->upval_descs[u];
                    uint32_t kind = desc >> 16;
                    uint32_t idx = desc & 0xFFFFu;
                    if (kind == 1) {
                        return read_slot(local_slot(static_cast<int>(idx)), scratch);
                    }
                    Reg scl = read_self_cl(scratch);
                    a.ldr_off(scratch, scl, 24u + 8u * idx);
                    return scratch;
                };

                // Pair child_bc (+16) with upval[0] (+24) when nuv >= 1!
                a.ldr_lit(X15, add_lit64(reinterpret_cast<uint64_t>(child_bc)));
                if (nuv == 0) {
                    a.str_off(X15, X26, 16);
                } else {
                    Reg r0 = load_upval_into(0, X17);
                    a.stp_off(X15, r0, X26, 16);
                    // Pair remaining upvals (1,2), (3,4), (5,6), ... with STP!
                    uint16_t i = 1;
                    while (i + 1 < nuv) {
                        Reg ra = load_upval_into(i, X15);
                        Reg rb = load_upval_into(static_cast<uint16_t>(i + 1), X17);
                        a.stp_off(ra, rb, X26, static_cast<int32_t>(24u + 8u * i));
                        i += 2;
                    }
                    if (i < nuv) {
                        Reg rl = load_upval_into(i, X15);
                        a.str_off(rl, X26, 24u + 8u * i);
                    }
                }

                // Result = old X26; advance X26 = X16
                write_slot(stack_slot(sd), X26);
                a.mov(X26, X16);
                break;
            }
            case OP_GLOBAL_REF: {
                uint32_t gi = dec_u24(insn);
                auto* vo = as_obj<VariableObj>(bc->globals[gi]);
                a.ldr_lit(X16, add_lit64(reinterpret_cast<uint64_t>(vo)));
                a.ldr_off(X15, X16, variable_value_offset());
                write_slot(stack_slot(sd), X15);
                break;
            }
            case OP_LOCAL_ADD_IMM: {
                int sl = dec_a(insn);
                int16_t imm = dec_s16(insn);
                uint32_t aux = code[pc + 1];
                uint16_t gi = static_cast<uint16_t>(aux >> 16);
                bool is_sub = (aux & 1u) != 0;
                int lvs = local_slot(sl);
                int dvs = stack_slot(sd);
                int64_t delta = static_cast<int64_t>(imm) * 4;
                if (info.has_side_effect) {
                    size_t si = slow_op_stubs.size();
                    SlowOpKind sk = is_sub ? SLOW_SUB2 : SLOW_ADD2;
                    int64_t rhs_val = is_sub ? -static_cast<int64_t>(imm) : static_cast<int64_t>(imm);
                    slow_op_stubs.push_back({Label{}, Label{}, sk, lvs, -2, -1,
                                             SCM::from_fixnum(rhs_val).bits, dvs, -1, -1, -1,
                                             false, false, 0, global_var_at(gi)});
                    emit_rebound_guard(true, slow_op_stubs[si].stub_lbl);
                    Reg ra = read_slot(lvs, X15);
                    a.tbz(ra, 1, slow_op_stubs[si].stub_lbl);
                    if (delta >= 0 && delta < 4096) a.adds_imm(X15, ra, static_cast<uint16_t>(delta));
                    else if (delta < 0 && -delta < 4096) a.subs_imm(X15, ra, static_cast<uint16_t>(-delta));
                    else { a.mov_imm64(X16, static_cast<uint64_t>(delta)); a.adds_reg(X15, ra, X16); }
                    a.b_cond(COND_VS, slow_op_stubs[si].stub_lbl);
                    write_slot(dvs, X15);
                    a.bind(slow_op_stubs[si].cont_lbl);
                    break;
                }
                Reg ra = read_slot(lvs, X15);
                a.tbz(ra, 1, bail_lbl());
                Reg d = dst_reg(dvs);
                if (delta >= 0 && delta < 4096) {
                    a.adds_imm(d, ra, static_cast<uint16_t>(delta));
                } else if (delta < 0 && -delta < 4096) {
                    a.subs_imm(d, ra, static_cast<uint16_t>(-delta));
                } else {
                    a.mov_imm64(X16, static_cast<uint64_t>(delta));
                    a.adds_reg(d, ra, X16);
                }
                a.b_cond(COND_VS, bail_lbl());
                finish_write(dvs, d);
                break;
            }
            case OP_ADD2:
            case OP_SUB2: {
                int avs = stack_slot(sd - 2), bvs = stack_slot(sd - 1);
                int a_al = alias[static_cast<size_t>(avs)], b_al = alias[static_cast<size_t>(bvs)];
                if (info.has_side_effect) {
                    SlowOpKind sk = (op == OP_ADD2) ? SLOW_ADD2 : SLOW_SUB2;
                    size_t si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, sk, avs, bvs, -1, 0, avs, a_al, b_al, -1,
                                             false, false, 0, global_var_at(dec_b(insn))});
                    emit_rebound_guard(true, slow_op_stubs[si].stub_lbl);
                    Reg ra = read_slot(avs, X15);
                    Reg rb = read_slot(bvs, X16);
                    a.and_reg(X17, ra, rb);
                    a.tbz(X17, 1, slow_op_stubs[si].stub_lbl);
                    a.sub_imm(X17, rb, 2);
                    if (op == OP_ADD2) a.adds_reg(X15, ra, X17);
                    else a.subs_reg(X15, ra, X17);
                    a.b_cond(COND_VS, slow_op_stubs[si].stub_lbl);
                    write_slot(avs, X15);
                    a.bind(slow_op_stubs[si].cont_lbl);
                    break;
                }
                Reg ra = read_slot(avs, X15);
                Reg rb = read_slot(bvs, X16);
                a.and_reg(X17, ra, rb);
                size_t fpi = fp_binop_stubs.size();
                fp_binop_stubs.push_back({Label{}, Label{}, op, avs, bvs, avs, compute_live_mask(sd - 2), a_al, b_al});
                a.tbz(X17, 1, fp_binop_stubs[fpi].stub_lbl);
                a.sub_imm(X17, rb, 2);
                Reg d = dst_reg(avs);
                if (op == OP_ADD2) a.adds_reg(d, ra, X17);
                else a.subs_reg(d, ra, X17);
                a.b_cond(COND_VS, bail_lbl());
                finish_write(avs, d);
                a.bind(fp_binop_stubs[fpi].cont_lbl);
                break;
            }
            case OP_MUL2: {
                int avs = stack_slot(sd - 2), bvs = stack_slot(sd - 1);
                int a_al = alias[static_cast<size_t>(avs)], b_al = alias[static_cast<size_t>(bvs)];
                if (info.has_side_effect) {
                    size_t si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, SLOW_MUL2, avs, bvs, -1, 0, avs, a_al, b_al, -1,
                                             false, false, 0, global_var_at(dec_b(insn))});
                    emit_rebound_guard(true, slow_op_stubs[si].stub_lbl);
                    Reg ra = read_slot(avs, X15);
                    Reg rb = read_slot(bvs, X16);
                    a.and_reg(X17, ra, rb);
                    a.tbz(X17, 1, slow_op_stubs[si].stub_lbl);
                    a.sub_imm(X17, rb, 2); // read rb BEFORE overwriting X16 (rb may be X16 when spilled!)
                    a.asr_imm(X16, ra, 2);
                    a.mul_reg(X15, X16, X17);
                    a.smulh_reg(X16, X16, X17);
                    a.asr_imm(X17, X15, 63);
                    a.cmp_reg(X16, X17);
                    a.b_cond(COND_NE, slow_op_stubs[si].stub_lbl);
                    a.add_imm(X15, X15, 2);
                    write_slot(avs, X15);
                    a.bind(slow_op_stubs[si].cont_lbl);
                    break;
                }
                Reg ra = read_slot(avs, X15);
                Reg rb = read_slot(bvs, X16);
                a.and_reg(X17, ra, rb);
                size_t fpi = fp_binop_stubs.size();
                fp_binop_stubs.push_back({Label{}, Label{}, OP_MUL2, avs, bvs, avs, compute_live_mask(sd - 2), a_al, b_al});
                a.tbz(X17, 1, fp_binop_stubs[fpi].stub_lbl);
                a.sub_imm(X17, rb, 2); // read rb BEFORE overwriting X16 (rb may be X16 when spilled!)
                a.asr_imm(X16, ra, 2);
                a.mul_reg(X15, X16, X17);
                a.smulh_reg(X16, X16, X17);
                a.asr_imm(X17, X15, 63);
                a.cmp_reg(X16, X17);
                a.b_cond(COND_NE, bail_lbl());
                Reg d = dst_reg(avs);
                a.add_imm(d, X15, 2);
                finish_write(avs, d);
                a.bind(fp_binop_stubs[fpi].cont_lbl);
                break;
            }
            case OP_DIV2: {
                int avs = stack_slot(sd - 2), bvs = stack_slot(sd - 1);
                int a_al = alias[static_cast<size_t>(avs)], b_al = alias[static_cast<size_t>(bvs)];
                if (info.has_side_effect) {
                    size_t si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, SLOW_DIV2, avs, bvs, -1, 0, avs, a_al, b_al, -1,
                                             false, false, 0, global_var_at(dec_b(insn))});
                    a.b(slow_op_stubs[si].stub_lbl);
                    a.bind(slow_op_stubs[si].cont_lbl);
                    alias[static_cast<size_t>(avs)] = -1;
                    break;
                }
                Reg ra = read_slot(avs, X15);
                Reg rb = read_slot(bvs, X16);
                // Fast FP division: requires at least one RealObj, and b != exact 0!
                a.and_reg(X17, ra, rb);
                a.tbnz(X17, 1, bail_lbl()); // both fixnums -> exact rational division in bytecode!
                a.cmp_imm(rb, static_cast<uint16_t>(SCM::from_fixnum(0).bits));
                a.b_cond(COND_EQ, bail_lbl()); // exact 0 divisor -> Numerical overflow in bytecode!
                emit_load_double(ra, 0, bail_lbl());
                if (rb == X16) rb = read_slot(bvs, X15); // emit_load_double uses X16 as scratch; reload rb into X15!
                emit_load_double(rb, 1, bail_lbl());
                a.fdiv_d(0, 0, 1);
                emit_alloc_real_d0(avs, compute_live_mask(sd - 2));
                break;
            }
            case OP_ABS: {
                int avs = stack_slot(sd - 1);
                int a_al = alias[static_cast<size_t>(avs)];
                if (info.has_side_effect) {
                    size_t si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, SLOW_ABS, avs, -1, -1, 0, avs, a_al, -1, -1,
                                             false, false, 0, global_var_at(dec_b(insn))});
                    emit_rebound_guard(true, slow_op_stubs[si].stub_lbl);
                    Reg ra = read_slot(avs, X15);
                    a.tbz(ra, 1, slow_op_stubs[si].stub_lbl);
                    a.movz(X16, 4, 0);
                    a.subs_reg(X17, X16, ra); // X17 = -ra (tagged); V=1 iff ra == most-negative-fixnum
                    a.b_cond(COND_VS, slow_op_stubs[si].stub_lbl);
                    a.cmp_imm(ra, 0);
                    Reg d = dst_reg(avs);
                    a.csel(d, ra, X17, COND_GE);
                    finish_write(avs, d);
                    a.bind(slow_op_stubs[si].cont_lbl);
                    break;
                }
                Reg ra = read_slot(avs, X15);
                Label not_fix, abs_done;
                a.tbz(ra, 1, not_fix);
                a.movz(X16, 4, 0);
                a.subs_reg(X17, X16, ra); // X17 = -ra (tagged); V=1 iff ra == most-negative-fixnum
                a.b_cond(COND_VS, bail_lbl());
                a.cmp_imm(ra, 0);
                {
                    Reg d = dst_reg(avs);
                    a.csel(d, ra, X17, COND_GE);
                    finish_write(avs, d);
                }
                a.b(abs_done);
                a.bind(not_fix);
                a.cbz(ra, bail_lbl());
                a.tst_7(ra);
                a.b_cond(COND_NE, bail_lbl());
                a.ldrb_off(X16, ra, static_cast<uint32_t>(offsetof(Obj, tag)));
                a.cmp_imm(X16, static_cast<uint16_t>(ObjTag::Real));
                a.b_cond(COND_NE, bail_lbl());
                a.ldr_d_off(0, ra, real_val_offset());
                a.fcmp_d_zero(0);
                write_slot(avs, ra);
                a.b_cond(COND_PL, abs_done); // d >= 0.0 (including -0.0 & NaN): preserve unchanged per Guile 1.8.8
                a.fabs_d(0, 0);
                emit_alloc_real_d0(avs, compute_live_mask(sd - 1));
                a.bind(abs_done);
                break;
            }
            case OP_ADDN: {
                uint8_t na = dec_a(insn);
                int base_sd = sd - static_cast<int>(na);
                if (na == 1) {
                    int avs = stack_slot(base_sd);
                    int a_al = alias[static_cast<size_t>(avs)];
                    if (info.has_side_effect) {
                        size_t si = slow_op_stubs.size();
                        slow_op_stubs.push_back({Label{}, Label{}, SLOW_ADD1_UNARY, avs, -1, -1, 0, avs, a_al, -1, -1,
                                                 false, false, 0, global_var_at(dec_b(insn))});
                        emit_rebound_guard(true, slow_op_stubs[si].stub_lbl);
                        Reg ra = read_slot(avs, X15);
                        Label& fail_lbl = slow_op_stubs[si].stub_lbl;
                        Label ok1;
                        a.tbnz(ra, 1, ok1);
                        a.cbz(ra, fail_lbl);
                        a.tst_7(ra);
                        a.b_cond(COND_NE, fail_lbl);
                        a.ldrb_off(X16, ra, static_cast<uint32_t>(offsetof(Obj, tag)));
                        a.cmp_imm(X16, static_cast<uint16_t>(ObjTag::Real));
                        a.b_cond(COND_NE, fail_lbl);
                        a.bind(ok1);
                        write_slot(avs, ra);
                        a.bind(slow_op_stubs[si].cont_lbl);
                        break;
                    }
                    Reg ra = read_slot(avs, X15);
                    Label ok1;
                    a.tbnz(ra, 1, ok1);
                    a.cbz(ra, bail_lbl());
                    a.tst_7(ra);
                    a.b_cond(COND_NE, bail_lbl());
                    a.ldrb_off(X16, ra, static_cast<uint32_t>(offsetof(Obj, tag)));
                    a.cmp_imm(X16, static_cast<uint16_t>(ObjTag::Real));
                    a.b_cond(COND_NE, bail_lbl());
                    a.bind(ok1);
                    break;
                }
                if (info.has_side_effect) return false; // rare; let bytecode handle
                // Capture aliases and emit fast fixnum sum with out-of-line FP accumulator stub!
                FpAddnStub fst;
                fst.na = na;
                fst.base_sd = base_sd;
                fst.live_mask = compute_live_mask(base_sd);
                for (uint8_t i = 0; i < na; ++i) {
                    fst.arg_aliases[i] = alias[static_cast<size_t>(stack_slot(base_sd + i))];
                }
                size_t fpi = fp_addn_stubs.size();
                fp_addn_stubs.push_back(std::move(fst));

                // Check all operands are fixnums; if any is not, jump to FP accumulator stub!
                Reg acc = read_slot(stack_slot(base_sd), X15);
                a.tbz(acc, 1, fp_addn_stubs[fpi].stub_lbl);
                a.mov(X15, acc);
                for (uint8_t i = 1; i < na; ++i) {
                    Reg ri = read_slot(stack_slot(base_sd + i), X16);
                    a.tbz(ri, 1, fp_addn_stubs[fpi].stub_lbl);
                    a.sub_imm(X17, ri, 2);
                    a.adds_reg(X15, X15, X17);
                    a.b_cond(COND_VS, bail_lbl());
                }
                write_slot(stack_slot(base_sd), X15);
                a.bind(fp_addn_stubs[fpi].cont_lbl);
                break;
            }
            case OP_CONS:
            case OP_PRIM_CONS: {
                int avs = stack_slot(sd - 2), bvs = stack_slot(sd - 1);
                int a_al = alias[static_cast<size_t>(avs)], b_al = alias[static_cast<size_t>(bvs)];
                size_t csi = 0;
                bool check_cons = (op == OP_CONS && info.has_side_effect);
                if (check_cons) {
                    csi = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, SLOW_CONS, avs, bvs, -1, 0, avs, a_al, b_al, -1,
                                             false, false, 0, global_var_at(dec_b(insn))});
                    emit_rebound_guard(false, slow_op_stubs[csi].stub_lbl);
                }
                size_t stub_idx = scavenge_stubs.size();
                scavenge_stubs.push_back({Label{}, Label{}, compute_live_mask(sd)});

                a.bind(scavenge_stubs[stub_idx].retry_lbl);
                a.add_imm(X16, X26, static_cast<uint16_t>(sizeof(PairObj)));
                a.cmp_reg(X16, X27);
                a.b_cond(COND_HI, scavenge_stubs[stub_idx].stub_lbl);

                a.movz(X15, 0, 0);
                a.ldr_lit(X17, add_lit64(make_bump_pair_hdr1()));
                a.stp_off(X15, X17, X26, 0);
                Reg ra = read_slot(avs, X15);
                Reg rb = read_slot(bvs, X17);
                a.stp_off(ra, rb, X26, static_cast<int32_t>(pair_car_offset()));
                write_slot(avs, X26);
                a.mov(X26, X16);
                if (check_cons) a.bind(slow_op_stubs[csi].cont_lbl);
                break;
            }
            case OP_VEC_REF: {
                int vvs = stack_slot(sd - 2), ivs = stack_slot(sd - 1);
                int v_al = alias[static_cast<size_t>(vvs)], i_al = alias[static_cast<size_t>(ivs)];
                Label* fail_lbl = nullptr;
                size_t si = 0;
                if (info.has_side_effect) {
                    si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, SLOW_VEC_REF, vvs, ivs, -1, 0, vvs, v_al, i_al, -1,
                                             false, false, 0, global_var_at(dec_b(insn))});
                    fail_lbl = &slow_op_stubs[si].stub_lbl;
                    emit_rebound_guard(false, *fail_lbl);
                } else {
                    fail_lbl = &bail_lbl();
                }
                Reg rv = read_slot(vvs, X15);
                Reg ri = read_slot(ivs, X16);
                a.cbz(rv, *fail_lbl);
                a.tst_7(rv);
                a.b_cond(COND_NE, *fail_lbl);
                a.ldrb_off(X17, rv, static_cast<uint32_t>(offsetof(Obj, tag)));
                a.cmp_imm(X17, static_cast<uint16_t>(ObjTag::Vector));
                a.b_cond(COND_NE, *fail_lbl);
                a.tbz(ri, 1, *fail_lbl);
                a.asr_imm(X17, ri, 2); // signed k
                a.ldp_off(X15, X16, rv, static_cast<int32_t>(vector_elts_offset())); // X15=begin, X16=end
                a.subs_reg(X16, X16, X15); // byte_len
                a.cmp_reg_lsr3(X17, X16);  // unsigned k >= len ?
                a.b_cond(COND_CS, *fail_lbl);
                if (info.has_side_effect) {
                    a.ldr_reg_lsl3(X15, X15, X17);
                    write_slot(vvs, X15);
                    a.bind(slow_op_stubs[si].cont_lbl);
                } else {
                    Reg d = dst_reg(vvs);
                    a.ldr_reg_lsl3(d, X15, X17);
                    finish_write(vvs, d);
                }
                break;
            }
            case OP_VEC_SET: {
                int vvs = stack_slot(sd - 3), ivs = stack_slot(sd - 2), wvs = stack_slot(sd - 1);
                int v_al = alias[static_cast<size_t>(vvs)], i_al = alias[static_cast<size_t>(ivs)], w_al = alias[static_cast<size_t>(wvs)];
                size_t si = slow_op_stubs.size();
                slow_op_stubs.push_back({Label{}, Label{}, SLOW_VEC_SET, vvs, ivs, wvs, 0, vvs, v_al, i_al, w_al,
                                         false, false, 0, global_var_at(dec_b(insn))});
                Label& fail_lbl = slow_op_stubs[si].stub_lbl;
                emit_rebound_guard(false, fail_lbl);

                Reg rv = read_slot(vvs, X15);
                a.cbz(rv, fail_lbl);
                a.tst_7(rv);
                a.b_cond(COND_NE, fail_lbl);
                a.ldrb_off(X17, rv, static_cast<uint32_t>(offsetof(Obj, tag)));
                a.cmp_imm(X17, static_cast<uint16_t>(ObjTag::Vector));
                a.b_cond(COND_NE, fail_lbl);
                Reg ri = read_slot(ivs, X16);
                a.tbz(ri, 1, fail_lbl);
                a.asr_imm(X17, ri, 2); // k
                a.ldp_off(X15, X16, rv, static_cast<int32_t>(vector_elts_offset())); // X15=begin, X16=end
                a.subs_reg(X16, X16, X15);
                a.cmp_reg_lsr3(X17, X16);
                a.b_cond(COND_CS, fail_lbl);

                // Generational write barrier on val: if val is in a GEN_YOUNG BumpBlock -> slow_op records remembered_set!
                Reg rw = read_slot(wvs, X16);
                Label val_ok;
                a.cbz(rw, val_ok);
                a.tst_7(rw);
                a.b_cond(COND_NE, val_ok);
                a.ldrb_off(X16, rw, static_cast<uint32_t>(offsetof(Obj, flags)));
                a.tbz(X16, 0, val_ok); // bit 0 = OBJ_FLAG_BUMP
                rw = read_slot(wvs, X16);
                a.and_mask_block(X16, rw);
                a.ldrb_off(X16, X16, static_cast<uint32_t>(offsetof(BumpBlock, gen)));
                a.cbz(X16, fail_lbl); // gen == GEN_YOUNG (0) -> record write barrier in slow_op (zero copy!)
                a.bind(val_ok);
                rw = read_slot(wvs, X16);
                a.str_reg_lsl3(rw, X15, X17);
                a.mov_imm64(X15, SCM_UNSPECIFIED.bits);
                write_slot(vvs, X15);
                a.bind(slow_op_stubs[si].cont_lbl);
                break;
            }
            case OP_MAKE_VEC: {
                uint8_t na = dec_a(insn);
                int kvs = stack_slot(sd - static_cast<int>(na));
                int k_al = alias[static_cast<size_t>(kvs)];
                int fvs = (na == 2) ? stack_slot(sd - 1) : -2;
                int f_al = (na == 2) ? alias[static_cast<size_t>(fvs)] : -1;
                size_t si = slow_op_stubs.size();
                slow_op_stubs.push_back({Label{}, Label{}, SLOW_MAKE_VEC, kvs, fvs, -1,
                                         SCM_UNDEFINED.bits, kvs, k_al, f_al, -1,
                                         false, false, 0, global_var_at(dec_b(insn))});
                a.b(slow_op_stubs[si].stub_lbl);
                a.bind(slow_op_stubs[si].cont_lbl);
                alias[static_cast<size_t>(kvs)] = -1;
                break;
            }
            case OP_ADD1: {
                int avs = stack_slot(sd - 1);
                int a_al = alias[static_cast<size_t>(avs)];
                if (info.has_side_effect) {
                    size_t si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, SLOW_ADD1, avs, -1, -1, 0, avs, a_al, -1, -1,
                                             false, false, 0, global_var_at(dec_b(insn))});
                    emit_rebound_guard(true, slow_op_stubs[si].stub_lbl);
                    Reg ra = read_slot(avs, X15);
                    a.tbz(ra, 1, slow_op_stubs[si].stub_lbl);
                    a.adds_imm(X15, ra, 4);
                    a.b_cond(COND_VS, slow_op_stubs[si].stub_lbl);
                    write_slot(avs, X15);
                    a.bind(slow_op_stubs[si].cont_lbl);
                    break;
                }
                Reg ra = read_slot(avs, X15);
                a.tbz(ra, 1, bail_lbl());
                Reg d = dst_reg(avs);
                a.adds_imm(d, ra, 4);
                a.b_cond(COND_VS, bail_lbl());
                finish_write(avs, d);
                break;
            }
            case OP_SUB1: {
                int avs = stack_slot(sd - 1);
                int a_al = alias[static_cast<size_t>(avs)];
                if (info.has_side_effect) {
                    size_t si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, SLOW_SUB1, avs, -1, -1, 0, avs, a_al, -1, -1,
                                             false, false, 0, global_var_at(dec_b(insn))});
                    emit_rebound_guard(true, slow_op_stubs[si].stub_lbl);
                    Reg ra = read_slot(avs, X15);
                    a.tbz(ra, 1, slow_op_stubs[si].stub_lbl);
                    a.subs_imm(X15, ra, 4);
                    a.b_cond(COND_VS, slow_op_stubs[si].stub_lbl);
                    write_slot(avs, X15);
                    a.bind(slow_op_stubs[si].cont_lbl);
                    break;
                }
                Reg ra = read_slot(avs, X15);
                a.tbz(ra, 1, bail_lbl());
                Reg d = dst_reg(avs);
                a.subs_imm(d, ra, 4);
                a.b_cond(COND_VS, bail_lbl());
                finish_write(avs, d);
                break;
            }
            case OP_NUMEQ2:
            case OP_LT2:
            case OP_LE2:
            case OP_GT2:
            case OP_GE2: {
                int avs = stack_slot(sd - 2), bvs = stack_slot(sd - 1);
                int a_al = alias[static_cast<size_t>(avs)], b_al = alias[static_cast<size_t>(bvs)];
                if (info.has_side_effect) {
                    SlowOpKind sk = (op == OP_LT2) ? SLOW_LT2 : (op == OP_LE2) ? SLOW_LE2
                                  : (op == OP_GT2) ? SLOW_GT2 : (op == OP_GE2) ? SLOW_GE2 : SLOW_NUMEQ2;
                    size_t si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, sk, avs, bvs, -1, 0, avs, a_al, b_al, -1,
                                             false, false, 0, global_var_at(dec_b(insn))});
                    emit_rebound_guard(true, slow_op_stubs[si].stub_lbl);
                    Reg ra = read_slot(avs, X15);
                    Reg rb = read_slot(bvs, X16);
                    a.and_reg(X17, ra, rb);
                    a.tbz(X17, 1, slow_op_stubs[si].stub_lbl);
                    a.cmp_reg(ra, rb);
                    Cond c = (op == OP_LT2) ? COND_LT : (op == OP_LE2) ? COND_LE
                           : (op == OP_GT2) ? COND_GT : (op == OP_GE2) ? COND_GE : COND_EQ;
                    emit_cmp_bool_result(c, avs);
                    a.bind(slow_op_stubs[si].cont_lbl);
                    break;
                }
                Reg ra = read_slot(avs, X15);
                Reg rb = read_slot(bvs, X16);
                a.and_reg(X17, ra, rb);
                a.tbz(X17, 1, bail_lbl());
                a.cmp_reg(ra, rb);
                Cond c = (op == OP_LT2) ? COND_LT
                       : (op == OP_LE2) ? COND_LE
                       : (op == OP_GT2) ? COND_GT
                       : (op == OP_GE2) ? COND_GE
                       : COND_EQ;
                emit_cmp_bool_result(c, avs);
                break;
            }
            case OP_EVENP:
            case OP_ODDP: {
                int avs = stack_slot(sd - 1);
                int a_al = alias[static_cast<size_t>(avs)];
                if (info.has_side_effect) {
                    size_t si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, op == OP_EVENP ? SLOW_EVENP : SLOW_ODDP,
                                             avs, -1, -1, 0, avs, a_al, -1, -1,
                                             false, false, 0, global_var_at(dec_b(insn))});
                    emit_rebound_guard(true, slow_op_stubs[si].stub_lbl);
                    Reg ra = read_slot(avs, X15);
                    a.tbz(ra, 1, slow_op_stubs[si].stub_lbl);
                    Label is_odd, done_par;
                    a.tbnz(ra, 2, is_odd);
                    a.mov_imm64(X15, (op == OP_EVENP ? SCM_BOOL_T : SCM_BOOL_F).bits);
                    a.b(done_par);
                    a.bind(is_odd);
                    a.mov_imm64(X15, (op == OP_EVENP ? SCM_BOOL_F : SCM_BOOL_T).bits);
                    a.bind(done_par);
                    write_slot(avs, X15);
                    a.bind(slow_op_stubs[si].cont_lbl);
                    break;
                }
                Reg ra = read_slot(avs, X15);
                a.tbz(ra, 1, bail_lbl());
                Label is_odd, done_par;
                a.tbnz(ra, 2, is_odd);
                a.mov_imm64(X15, (op == OP_EVENP ? SCM_BOOL_T : SCM_BOOL_F).bits);
                a.b(done_par);
                a.bind(is_odd);
                a.mov_imm64(X15, (op == OP_EVENP ? SCM_BOOL_F : SCM_BOOL_T).bits);
                a.bind(done_par);
                write_slot(avs, X15);
                break;
            }
            case OP_EQ: {
                int avs = stack_slot(sd - 2), bvs = stack_slot(sd - 1);
                int a_al = alias[static_cast<size_t>(avs)], b_al = alias[static_cast<size_t>(bvs)];
                if (info.has_side_effect) {
                    size_t si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, SLOW_EQ, avs, bvs, -1, 0, avs, a_al, b_al, -1,
                                             false, false, 0, global_var_at(dec_b(insn))});
                    emit_rebound_guard(false, slow_op_stubs[si].stub_lbl);
                    Reg ra = read_slot(avs, X15);
                    Reg rb = read_slot(bvs, X16);
                    emit_eq_keyword_guard(ra, rb, slow_op_stubs[si].stub_lbl);
                    a.cmp_reg(ra, rb);
                    emit_cmp_bool_result(COND_EQ, avs);
                    a.bind(slow_op_stubs[si].cont_lbl);
                    break;
                }
                Reg ra = read_slot(avs, X15);
                Reg rb = read_slot(bvs, X16);
                emit_eq_keyword_guard(ra, rb, bail_lbl());
                a.cmp_reg(ra, rb);
                emit_cmp_bool_result(COND_EQ, avs);
                break;
            }
            case OP_PRIM_EQ: {
                Reg ra = read_slot(stack_slot(sd - 2), X15);
                Reg rb = read_slot(stack_slot(sd - 1), X16);
                a.cmp_reg(ra, rb);
                emit_cmp_bool_result(COND_EQ, stack_slot(sd - 2));
                break;
            }
            case OP_NULLP: {
                int avs = stack_slot(sd - 1);
                int a_al = alias[static_cast<size_t>(avs)];
                if (info.has_side_effect) {
                    size_t si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, SLOW_NULLP, avs, -1, -1, 0, avs, a_al, -1, -1,
                                             false, false, 0, global_var_at(dec_b(insn))});
                    emit_rebound_guard(false, slow_op_stubs[si].stub_lbl);
                    Reg ra = read_slot(avs, X15);
                    a.cmp_imm(ra, static_cast<uint16_t>(SCM_EOL.bits));
                    emit_cmp_bool_result(COND_EQ, avs);
                    a.bind(slow_op_stubs[si].cont_lbl);
                    break;
                }
                Reg ra = read_slot(avs, X15);
                a.cmp_imm(ra, static_cast<uint16_t>(SCM_EOL.bits));
                emit_cmp_bool_result(COND_EQ, avs);
                break;
            }
            case OP_PAIRP: {
                int avs = stack_slot(sd - 1);
                int a_al = alias[static_cast<size_t>(avs)];
                if (info.has_side_effect) {
                    size_t si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, SLOW_PAIRP, avs, -1, -1, 0, avs, a_al, -1, -1,
                                             false, false, 0, global_var_at(dec_b(insn))});
                    emit_rebound_guard(false, slow_op_stubs[si].stub_lbl);
                    Reg ra = read_slot(avs, X15);
                    Label not_pair, done_p;
                    a.cbz(ra, not_pair);
                    a.tst_7(ra);
                    a.b_cond(COND_NE, not_pair);
                    a.ldrb_off(X16, ra, static_cast<uint32_t>(offsetof(Obj, tag)));
                    a.cmp_imm(X16, static_cast<uint16_t>(ObjTag::Pair));
                    a.b_cond(COND_NE, not_pair);
                    a.mov_imm64(X15, SCM_BOOL_T.bits);
                    a.b(done_p);
                    a.bind(not_pair);
                    a.mov_imm64(X15, SCM_BOOL_F.bits);
                    a.bind(done_p);
                    write_slot(avs, X15);
                    a.bind(slow_op_stubs[si].cont_lbl);
                    break;
                }
                Reg ra = read_slot(avs, X15);
                Label not_pair, done_p;
                a.cbz(ra, not_pair);
                a.tst_7(ra);
                a.b_cond(COND_NE, not_pair);
                a.ldrb_off(X16, ra, static_cast<uint32_t>(offsetof(Obj, tag)));
                a.cmp_imm(X16, static_cast<uint16_t>(ObjTag::Pair));
                a.b_cond(COND_NE, not_pair);
                a.mov_imm64(X15, SCM_BOOL_T.bits);
                a.b(done_p);
                a.bind(not_pair);
                a.mov_imm64(X15, SCM_BOOL_F.bits);
                a.bind(done_p);
                write_slot(avs, X15);
                break;
            }
            case OP_NOT: {
                int avs = stack_slot(sd - 1);
                int a_al = alias[static_cast<size_t>(avs)];
                if (info.has_side_effect) {
                    size_t si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, SLOW_NOT, avs, -1, -1, 0, avs, a_al, -1, -1,
                                             false, false, 0, global_var_at(dec_b(insn))});
                    emit_rebound_guard(false, slow_op_stubs[si].stub_lbl);
                    Reg ra = read_slot(avs, X15);
                    a.cmp_imm(ra, static_cast<uint16_t>(SCM_BOOL_F.bits));
                    emit_cmp_bool_result(COND_EQ, avs);
                    a.bind(slow_op_stubs[si].cont_lbl);
                    break;
                }
                Reg ra = read_slot(avs, X15);
                a.cmp_imm(ra, static_cast<uint16_t>(SCM_BOOL_F.bits));
                emit_cmp_bool_result(COND_EQ, avs);
                break;
            }
            case OP_CAR:
            case OP_CDR: {
                int avs = stack_slot(sd - 1);
                int a_al = alias[static_cast<size_t>(avs)];
                if (info.has_side_effect) {
                    size_t si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, op == OP_CAR ? SLOW_CAR : SLOW_CDR,
                                             avs, -1, -1, 0, avs, a_al, -1, -1,
                                             false, false, 0, global_var_at(dec_b(insn))});
                    Label& fail_lbl = slow_op_stubs[si].stub_lbl;
                    emit_rebound_guard(false, fail_lbl);
                    Reg ra = read_slot(avs, X15);
                    a.cbz(ra, fail_lbl);
                    a.tst_7(ra);
                    a.b_cond(COND_NE, fail_lbl);
                    a.ldrb_off(X16, ra, static_cast<uint32_t>(offsetof(Obj, tag)));
                    a.cmp_imm(X16, static_cast<uint16_t>(ObjTag::Pair));
                    a.b_cond(COND_NE, fail_lbl);
                    a.ldr_off(X15, ra, op == OP_CAR ? pair_car_offset() : pair_cdr_offset());
                    write_slot(avs, X15);
                    a.bind(slow_op_stubs[si].cont_lbl);
                    break;
                }
                Reg ra = read_slot(avs, X15);
                a.cbz(ra, bail_lbl());
                a.tst_7(ra);
                a.b_cond(COND_NE, bail_lbl());
                a.ldrb_off(X16, ra, static_cast<uint32_t>(offsetof(Obj, tag)));
                a.cmp_imm(X16, static_cast<uint16_t>(ObjTag::Pair));
                a.b_cond(COND_NE, bail_lbl());
                a.ldr_off(X15, ra, op == OP_CAR ? pair_car_offset() : pair_cdr_offset());
                write_slot(avs, X15);
                break;
            }
            case OP_JUMP: {
                materialize_stack_aliases(sd);
                size_t tgt = static_cast<size_t>(static_cast<int32_t>(next_pc) + dec_s16(insn));
                if (tgt <= pc) {
                    size_t si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, SLOW_DELIVER_SIGNALS, -1, -1, -1, 0, -1, -1, -1, -1, false, false, 0});
                    a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, sig_pending_ptr)));
                    a.ldr_w_off(X16, X16, 0);
                    a.cbnz(X16, slow_op_stubs[si].stub_lbl);
                    a.bind(slow_op_stubs[si].cont_lbl);
                }
                a.b(pc_labels[tgt]);
                break;
            }
            case OP_JUMP_IF_FALSE:
            case OP_JUMP_IF_FALSE_KEEP: {
                Reg ra = read_slot(stack_slot(sd - 1), X15);
                materialize_stack_aliases(op == OP_JUMP_IF_FALSE_KEEP ? sd : (sd - 1));
                a.cmp_imm(ra, static_cast<uint16_t>(SCM_BOOL_F.bits));
                size_t tgt = static_cast<size_t>(static_cast<int32_t>(next_pc) + dec_s16(insn));
                a.b_cond(COND_EQ, pc_labels[tgt]);
                break;
            }
            case OP_JUMP_IF_TRUE:
            case OP_JUMP_IF_TRUE_KEEP: {
                Reg ra = read_slot(stack_slot(sd - 1), X15);
                materialize_stack_aliases(op == OP_JUMP_IF_TRUE_KEEP ? sd : (sd - 1));
                a.cmp_imm(ra, static_cast<uint16_t>(SCM_BOOL_F.bits));
                size_t tgt = static_cast<size_t>(static_cast<int32_t>(next_pc) + dec_s16(insn));
                a.b_cond(COND_NE, pc_labels[tgt]);
                break;
            }
            case OP_LOCAL_LT_IMM_JF:
            case OP_LOCAL_EQ_IMM_JF: {
                materialize_stack_aliases(sd);
                int sl = dec_a(insn);
                int16_t imm = dec_s16(insn);
                uint32_t aux = code[pc + 1];
                uint16_t gi = static_cast<uint16_t>(aux >> 16);
                int16_t delta = static_cast<int16_t>(aux & 0xFFFFu);
                size_t tgt = static_cast<size_t>(static_cast<int32_t>(next_pc) + delta);
                int lvs = local_slot(sl);
                if (info.has_side_effect) {
                    SlowOpKind sk = (op == OP_LOCAL_LT_IMM_JF) ? SLOW_LT2 : SLOW_NUMEQ2;
                    size_t si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, sk, lvs, -2, -1,
                                             SCM::from_fixnum(imm).bits, -1, -1, -1, -1,
                                             true, false, tgt, global_var_at(gi)});
                    emit_rebound_guard(true, slow_op_stubs[si].stub_lbl);
                    Reg ra = read_slot(lvs, X15);
                    a.tbz(ra, 1, slow_op_stubs[si].stub_lbl);
                    uint64_t imm_tag = SCM::from_fixnum(imm).bits;
                    if (imm_tag < 4096ULL) {
                        a.cmp_imm(ra, static_cast<uint16_t>(imm_tag));
                    } else {
                        a.mov_imm64(X16, imm_tag);
                        a.cmp_reg(ra, X16);
                    }
                    a.b_cond(op == OP_LOCAL_LT_IMM_JF ? COND_GE : COND_NE, pc_labels[tgt]);
                    a.bind(slow_op_stubs[si].cont_lbl);
                    break;
                }
                Reg ra = read_slot(lvs, X15);
                a.tbz(ra, 1, bail_lbl());
                uint64_t imm_tag = SCM::from_fixnum(imm).bits;
                if (imm_tag < 4096ULL) {
                    a.cmp_imm(ra, static_cast<uint16_t>(imm_tag));
                } else {
                    a.mov_imm64(X16, imm_tag);
                    a.cmp_reg(ra, X16);
                }
                a.b_cond(op == OP_LOCAL_LT_IMM_JF ? COND_GE : COND_NE, pc_labels[tgt]);
                break;
            }
            case OP_CALL: {
                size_t na = dec_u24(insn);
                const auto& ci = info.call_at[pc];
                int base_arg = sd - static_cast<int>(na);
                int dst_sd = ci.skip_callee_slot ? base_arg : (base_arg - 1);

                // Move callee into X6 BEFORE moving args into X0..X{na-1}!
                if (ci.kind == CallKind::Self && ci.skip_callee_slot) {
                    if (bc->num_upvals > 0) {
                        Reg scl = read_self_cl(X6);
                        a.mov(X6, scl);
                    }
                } else if (!ci.skip_callee_slot) {
                    Reg cal = read_slot(stack_slot(base_arg - 1), X6);
                    a.mov(X6, cal);
                }

                for (size_t i = 0; i < na; ++i) {
                    Reg r = read_slot(stack_slot(base_arg + static_cast<int>(i)), ARG_REGS[i]);
                    a.mov(ARG_REGS[i], r);
                }

                bool check_epoch = (info.has_side_effect || bc->has_loop) && ci.guard_var != nullptr;
                size_t gci = 0;
                if (check_epoch) {
                    gci = gcall_stubs.size();
                    gcall_stubs.push_back({Label{}, Label{}, static_cast<uint32_t>(na), false});
                    a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, vm_epoch_ptr)));
                    a.ldr_off(X16, X16, 0);
                    a.ldr_off(X17, X28, static_cast<uint32_t>(offsetof(JitCtx, jit_epoch)));
                    a.cmp_reg(X16, X17);
                    a.b_cond(COND_NE, gcall_stubs[gci].stub_lbl);
                }

                if (ci.kind == CallKind::Self) {
                    a.bl(me.int_entry_lbl);
                } else if (ci.kind == CallKind::ClusterDirect) {
                    a.bl(members[static_cast<size_t>(ci.cluster_idx)].int_entry_lbl);
                } else if (ci.kind == CallKind::GuardedCluster) {
                    if (info.has_side_effect) return false;
                    a.cbz(X6, bail_lbl());
                    a.tst_7(X6);
                    a.b_cond(COND_NE, bail_lbl());
                    a.ldrb_off(X16, X6, static_cast<uint32_t>(offsetof(Obj, tag)));
                    a.cmp_imm(X16, static_cast<uint16_t>(ObjTag::Closure));
                    a.b_cond(COND_NE, bail_lbl());
                    a.ldr_off(X16, X6, closure_bytecode_offset());
                    a.ldr_lit(X17, add_lit64(SCM::from_obj(ci.target_bc).bits));
                    a.cmp_reg(X16, X17);
                    a.b_cond(COND_NE, bail_lbl());
                    a.bl(members[static_cast<size_t>(ci.cluster_idx)].int_entry_lbl);
                } else if (ci.kind == CallKind::ExternalJit) {
                    a.mov_imm64(X16, reinterpret_cast<uint64_t>(ci.target_bc->jit_code_int));
                    a.blr(X16);
                } else {
                    if (info.has_side_effect) return false; // indirect call could fail to resolve after a side effect
                    // Fast 9-instruction indirect call via LDP [x6, #0] (jit_code + hdr1)!
                    size_t si = icall_stubs.size();
                    icall_stubs.push_back({Label{}, Label{}, static_cast<uint32_t>(na), false, stack_slot(dst_sd)});
                    a.cbz(X6, icall_stubs[si].stub_lbl);
                    a.tst_7(X6);
                    a.b_cond(COND_NE, icall_stubs[si].stub_lbl);
                    a.ldp_off(X17, X16, X6, 0);
                    a.mov_imm32(X15, make_compact_closure_tag_flags32(static_cast<uint8_t>(na)));
                    a.cmp_w_reg(X16, X15);
                    a.b_cond(COND_NE, icall_stubs[si].stub_lbl);
                    a.blr(X17);
                    a.bind(icall_stubs[si].cont_lbl);
                }
                if (check_epoch) a.bind(gcall_stubs[gci].cont_lbl);
                a.tbnz(X0, 0, exc_unwind_lbl());
                write_slot(stack_slot(dst_sd), X0);
                break;
            }
            case OP_TAIL_CALL: {
                size_t na = dec_u24(insn);
                const auto& ci = info.call_at[pc];
                int base_arg = sd - static_cast<int>(na);

                // In Zero-Frame Mode: handle any aliasing/cycles (including rare X6-as-arg) cleanly!
                if (zero_frame) {
                    Reg srcs[6];
                    bool x6_in_srcs = false;
                    for (size_t i = 0; i < na; ++i) {
                        srcs[i] = read_slot(stack_slot(base_arg + static_cast<int>(i)), ARG_REGS[i]);
                        if (srcs[i] == X6) x6_in_srcs = true;
                    }
                    bool need_cal = !ci.skip_callee_slot;
                    if (need_cal) {
                        Reg cal = read_slot(stack_slot(base_arg - 1), X16);
                        if (x6_in_srcs) a.mov(X16, cal);
                        else a.mov(X6, cal);
                    }
                    emit_parallel_arg_moves(srcs, na);
                    if (need_cal && x6_in_srcs) a.mov(X6, X16);
                } else {
                    if (ci.kind == CallKind::Self && ci.skip_callee_slot) {
                        if (bc->num_upvals > 0) {
                            Reg scl = read_self_cl(X6);
                            a.mov(X6, scl);
                        }
                    } else if (!ci.skip_callee_slot) {
                        Reg cal = read_slot(stack_slot(base_arg - 1), X6);
                        a.mov(X6, cal);
                    }
                    for (size_t i = 0; i < na; ++i) {
                        Reg r = read_slot(stack_slot(base_arg + static_cast<int>(i)), ARG_REGS[i]);
                        a.mov(ARG_REGS[i], r);
                    }
                }

                if ((info.has_side_effect || bc->has_loop) && ci.guard_var != nullptr) {
                    size_t gci = gcall_stubs.size();
                    gcall_stubs.push_back({Label{}, Label{}, static_cast<uint32_t>(na), true});
                    a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, vm_epoch_ptr)));
                    a.ldr_off(X16, X16, 0);
                    a.ldr_off(X17, X28, static_cast<uint32_t>(offsetof(JitCtx, jit_epoch)));
                    a.cmp_reg(X16, X17);
                    a.b_cond(COND_NE, gcall_stubs[gci].stub_lbl);
                }

                if (ci.kind == CallKind::Self) {
                    // Poll pending signals/asyncs on tail-recursive self-loops (prevents signal starvation!)
                    size_t si = slow_op_stubs.size();
                    slow_op_stubs.push_back({Label{}, Label{}, SLOW_DELIVER_SIGNALS, -1, -2, -1, info.has_side_effect ? 0ULL : 1ULL, -1, -1, -1, -1, false, false, 0});
                    a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, sig_pending_ptr)));
                    a.ldr_w_off(X16, X16, 0);
                    a.cbnz(X16, slow_op_stubs[si].stub_lbl);
                    a.bind(slow_op_stubs[si].cont_lbl);
                    a.b(tail_entry_lbl);
                } else if (ci.kind == CallKind::ClusterDirect) {
                    if (!zero_frame) emit_restore_frame_only();
                    a.b(members[static_cast<size_t>(ci.cluster_idx)].int_entry_lbl);
                } else if (ci.kind == CallKind::GuardedCluster) {
                    if (info.has_side_effect) return false;
                    if (ci.cluster_idx == my_idx) {
                        size_t ssi = slow_op_stubs.size();
                        slow_op_stubs.push_back({Label{}, Label{}, SLOW_DELIVER_SIGNALS, -1, -2, -1, 1ULL, -1, -1, -1, -1, false, false, 0});
                        a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, sig_pending_ptr)));
                        a.ldr_w_off(X16, X16, 0);
                        a.cbnz(X16, slow_op_stubs[ssi].stub_lbl);
                        a.bind(slow_op_stubs[ssi].cont_lbl);
                    }
                    if (!zero_frame) emit_restore_frame_only();
                    size_t si = icall_stubs.size();
                    icall_stubs.push_back({Label{}, Label{}, static_cast<uint32_t>(na), true, -1});
                    a.cbz(X6, icall_stubs[si].stub_lbl);
                    a.tst_7(X6);
                    a.b_cond(COND_NE, icall_stubs[si].stub_lbl);
                    a.ldrb_off(X16, X6, static_cast<uint32_t>(offsetof(Obj, tag)));
                    a.cmp_imm(X16, static_cast<uint16_t>(ObjTag::Closure));
                    a.b_cond(COND_NE, icall_stubs[si].stub_lbl);
                    a.ldr_off(X16, X6, closure_bytecode_offset());
                    a.ldr_lit(X17, add_lit64(SCM::from_obj(ci.target_bc).bits));
                    a.cmp_reg(X16, X17);
                    a.b_cond(COND_NE, icall_stubs[si].stub_lbl);
                    a.b(members[static_cast<size_t>(ci.cluster_idx)].int_entry_lbl);
                } else if (ci.kind == CallKind::ExternalJit) {
                    if (!zero_frame) emit_restore_frame_only();
                    a.mov_imm64(X16, reinterpret_cast<uint64_t>(ci.target_bc->jit_code_int));
                    a.br(X16);
                } else {
                    if (info.has_side_effect) return false; // indirect tail call could fail to resolve after a side effect
                    // Fast 9-instruction indirect tail call via LDP [x6, #0] (jit_code + hdr1)!
                    if (!zero_frame) emit_restore_frame_only();
                    size_t si = icall_stubs.size();
                    icall_stubs.push_back({Label{}, Label{}, static_cast<uint32_t>(na), true, -1});
                    a.cbz(X6, icall_stubs[si].stub_lbl);
                    a.tst_7(X6);
                    a.b_cond(COND_NE, icall_stubs[si].stub_lbl);
                    a.ldp_off(X17, X16, X6, 0);
                    a.mov_imm32(X15, make_compact_closure_tag_flags32(static_cast<uint8_t>(na)));
                    a.cmp_w_reg(X16, X15);
                    a.b_cond(COND_NE, icall_stubs[si].stub_lbl);
                    a.br(X17);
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

        // 4b. Cold Out-of-Line FP Binary Op Stubs (emitted BEFORE scavenge_stubs so RealObj allocs register scavenges!)
        for (auto& fp : fp_binop_stubs) {
            a.bind(fp.stub_lbl);
            Reg ra = read_slot_snap(fp.a_vslot, fp.a_alias, X15);
            if (fp.op == OP_MUL2) {
                // Guile 1.8 / R5RS exact-zero rule: (* 0 1.0) => exact 0, (* 0 +inf.0) => +nan.0
                a.cmp_imm(ra, static_cast<uint16_t>(SCM::from_fixnum(0).bits));
                a.b_cond(COND_EQ, bail_lbl());
            }
            emit_load_double(ra, 0, bail_lbl());
            Reg rb = read_slot_snap(fp.b_vslot, fp.b_alias, X15);
            if (fp.op == OP_MUL2) {
                a.cmp_imm(rb, static_cast<uint16_t>(SCM::from_fixnum(0).bits));
                a.b_cond(COND_EQ, bail_lbl());
            }
            emit_load_double(rb, 1, bail_lbl());
            if (fp.op == OP_ADD2) a.fadd_d(0, 0, 1);
            else if (fp.op == OP_SUB2) a.fsub_d(0, 0, 1);
            else a.fmul_d(0, 0, 1);
            emit_alloc_real_d0(fp.dst_vslot, fp.live_mask);
            a.b(fp.cont_lbl);
        }

        // 4c. Cold Out-of-Line FP Multi-Arg Add Stubs (OP_ADDN)
        //     Preserves exact left-to-right R5RS/Guile 1.8.8 semantics: exact integer prefix summed
        //     in exact fixnum arithmetic before converting to double at the first inexact operand!
        for (auto& fp : fp_addn_stubs) {
            a.bind(fp.stub_lbl);
            std::vector<Label> fp_from(fp.na);
            a.movz(X15, static_cast<uint16_t>(SCM::from_fixnum(0).bits), 0);
            for (uint8_t i = 0; i < fp.na; ++i) {
                Reg ri = read_slot_snap(stack_slot(fp.base_sd + i), fp.arg_aliases[i], X16);
                a.tbz(ri, 1, fp_from[i]);
                a.sub_imm(X17, ri, 2);
                a.adds_reg(X15, X15, X17);
                a.b_cond(COND_VS, bail_lbl());
            }
            write_slot(stack_slot(fp.base_sd), X15);
            a.b(fp.cont_lbl);

            Label done_fp_add;
            for (uint8_t i = 0; i < fp.na; ++i) {
                a.bind(fp_from[i]);
                if (i == 0) {
                    Reg r0 = read_slot_snap(stack_slot(fp.base_sd), fp.arg_aliases[0], X15);
                    emit_load_double(r0, 0, bail_lbl());
                } else {
                    a.asr_imm(X16, X15, 2);
                    a.scvtf_d_x(0, X16);
                    Reg ri = read_slot_snap(stack_slot(fp.base_sd + i), fp.arg_aliases[i], X15);
                    emit_load_double(ri, 1, bail_lbl());
                    a.fadd_d(0, 0, 1);
                }
                for (uint8_t j = static_cast<uint8_t>(i + 1); j < fp.na; ++j) {
                    Reg rj = read_slot_snap(stack_slot(fp.base_sd + j), fp.arg_aliases[j], X15);
                    emit_load_double(rj, 1, bail_lbl());
                    a.fadd_d(0, 0, 1);
                }
                if (i + 1 < fp.na) a.b(done_fp_add);
            }
            a.bind(done_fp_add);
            emit_alloc_real_d0(stack_slot(fp.base_sd), fp.live_mask);
            a.b(fp.cont_lbl);
        }

        // 4d. Cold Out-of-Line Side-Effect-Safe SlowOp Stubs (never restart after vector-set!)
        for (auto& st : slow_op_stubs) {
            a.bind(st.stub_lbl);
            auto read_shifted = [&](int vs, int al, Reg scratch) -> Reg {
                if (vs < 0) { a.movz(scratch, 0, 0); return scratch; }
                if (al >= 0) return static_cast<Reg>(al);
                if (slot_in_reg(vs)) return slot_reg(vs);
                a.ldr_off(scratch, SP, slot_off(vs) + 48u);
                return scratch;
            };
            a.stp_pre(X29, X30, SP, -48);
            if (st.fallback_var) {
                a.mov_imm64(X15, reinterpret_cast<uint64_t>(st.fallback_var));
                a.str_off(X15, X28, static_cast<uint32_t>(offsetof(JitCtx, fallback_var)));
            }
            Reg ra = read_shifted(st.a_vslot, st.a_alias, X15);
            Reg rb;
            if (st.b_vslot == -2) { a.mov_imm64(X16, st.b_imm); rb = X16; }
            else rb = read_shifted(st.b_vslot, st.b_alias, X16);
            a.stp_off(ra, rb, SP, 16);
            Reg rc = read_shifted(st.c_vslot, st.c_alias, X15);
            a.movz_w(X17, static_cast<uint16_t>(st.kind), 0);
            a.stp_off(rc, X17, SP, 32);
            a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, slow_op_tramp)));
            a.blr(X16); // result in X15!
            a.ldp_post(X29, X30, SP, 48);
            if (st.kind == SLOW_STACK_OVERFLOW) {
                // Prologue stack overflow occurred before frame was pushed: unwind via leaf path!
                a.b(bailout_leaf_lbl);
            } else {
                a.tbnz(X15, 0, exc_unwind_lbl()); // exception pending -> unwind cleanly to jit_invoke!
                if (st.is_branch) {
                    a.cmp_imm(X15, static_cast<uint16_t>(SCM_BOOL_F.bits));
                    a.b_cond(st.jump_if_true ? COND_NE : COND_EQ, pc_labels[st.branch_tgt_pc]);
                    a.b(st.cont_lbl);
                } else if (st.dst_vslot >= 0) {
                    write_slot(st.dst_vslot, X15);
                    a.b(st.cont_lbl);
                } else {
                    a.b(st.cont_lbl);
                }
            }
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
        if (!icall_stubs.empty()) used_bailout = true;
        for (auto& st : icall_stubs) {
            a.bind(st.stub_lbl);
            a.movz_w(X17, static_cast<uint16_t>(st.nargs), 0);
            a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, resolve_tramp)));
            if (st.is_tail) {
                // Frame already popped (or zero-frame): save X30 around resolve_tramp BLR, then BR X17!
                a.stp_pre(X29, X30, SP, -16);
                a.blr(X16);
                a.ldp_post(X29, X30, SP, 16);
                a.cbz(X17, bailout_leaf_lbl);
                a.br(X17);
            } else {
                // Non-tail call (always in Frame Mode -> X30 already saved in our frame!)
                a.blr(X16);
                a.cbz(X17, bailout_frame_lbl);
                a.blr(X17);
                a.b(st.cont_lbl);
            }
        }

        // 6b. Cold Out-of-Line Mid-Execution Global Rebind Fallback Stubs (SLOW_CALL_VALUE on snapshotted X6)
        for (auto& gs : gcall_stubs) {
            a.bind(gs.stub_lbl);
            for (uint32_t i = 0; i < gs.na; ++i) {
                a.str_off(ARG_REGS[i], X28, static_cast<uint32_t>(offsetof(JitCtx, call_args) + 8u * i));
            }
            a.stp_pre(X29, X30, SP, -48);
            a.mov(X15, X6); // snapshotted operator value loaded at OP_GLOBAL_REF!
            a.movz(X16, static_cast<uint16_t>(gs.na), 0);
            a.stp_off(X15, X16, SP, 16);
            a.movz(X15, 0, 0);
            a.movz_w(X17, static_cast<uint16_t>(SLOW_CALL_VALUE), 0);
            a.stp_off(X15, X17, SP, 32);
            a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, slow_op_tramp)));
            a.blr(X16); // result in X15!
            a.ldp_post(X29, X30, SP, 48);
            a.tbnz(X15, 0, exc_unwind_lbl());
            a.mov(X0, X15);
            if (gs.is_tail) {
                if (zero_frame) a.ret();
                else a.b(epilogue_ret_lbl);
            } else {
                a.b(gs.cont_lbl);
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
};

} // namespace

bool jit_try_compile(ClosureObj* cl, BytecodeObj* root_bc) {
    auto& v = vm();
    if (!v.jit_enabled || !v.fast_arith_ok || !v.fast_core_ok || v.debug_opts.debug) return false;
    if (root_bc->jit_code && root_bc->jit_epoch == v.jit_epoch) return true;

    // Verify ClosureObj prefix matches unified CompactClosure layout (checked once)
    if (closure_bytecode_offset() != 16u ||
        closure_upvals_offset() != 24u) {
        root_bc->jit_calls = 0xFFFFFFFFu;
        return false;
    }

    jit_tramps().ensure_init();
    if (!jit_tramps().gc_refill || !jit_tramps().resolve || !jit_tramps().slow_op) {
        root_bc->jit_calls = 0xFFFFFFFFu;
        return false;
    }

    // Phase 1: Collect closure cluster via BFS over OP_MAKE_CLOSURE consts and upval_known_bc
    std::vector<ClusterMember> members;
    std::unordered_map<BytecodeObj*, int> cluster_map;
    auto add_member = [&](BytecodeObj* mbc) -> int {
        if (!mbc) return -1;
        auto it = cluster_map.find(mbc);
        if (it != cluster_map.end()) return it->second;
        if (members.size() >= 32) return -1;
        int idx = static_cast<int>(members.size());
        cluster_map[mbc] = idx;
        members.push_back(ClusterMember{mbc, {}, std::vector<BytecodeObj*>(mbc->num_upvals, nullptr), {}, {}, -1, -1});
        return idx;
    };

    if (add_member(root_bc) < 0) return false;
    // Seed root_bc's upval_hint_bc from live root_cl upvalues (e.g. CEK letrec CellCar holding root_cl!)
    if (cl && root_bc->num_upvals <= ClosureObj::INLINE_UPVAL_CAP) {
        const SCM* uvp = cl->inline_upvals;
        for (uint16_t i = 0; i < root_bc->num_upvals; ++i) {
            uint8_t uk = (i < root_bc->upval_kinds.size()) ? root_bc->upval_kinds[i] : 0;
            SCM cell = uvp[i];
            SCM val = SCM_UNDEFINED;
            if (uk == 1 && is_box(cell)) val = as_obj<BoxObj>(cell)->val;
            else if (uk == 2 && is_pair(cell)) val = car(cell);
            else if (uk == 3 && is_pair(cell)) val = cdr(cell);
            if (is_closure(val) && is_bytecode(as_obj<ClosureObj>(val)->bytecode)) {
                auto* t_cl = as_obj<ClosureObj>(val);
                auto* tbc = as_obj<BytecodeObj>(t_cl->bytecode);
                members[0].upval_hint_bc[i] = tbc;
                // Only add uncompiled targets to this cluster; already-compiled targets stay untouched via ExternalJit!
                if (tbc != root_bc && !(tbc->jit_code_int && tbc->jit_epoch == v.jit_epoch)) {
                    int tidx = add_member(tbc);
                    // Also seed the newly added target's own hints from its live ClosureObj!
                    if (tidx >= 0 && tbc->num_upvals <= ClosureObj::INLINE_UPVAL_CAP) {
                        for (uint16_t j = 0; j < tbc->num_upvals; ++j) {
                            uint8_t tuk = (j < tbc->upval_kinds.size()) ? tbc->upval_kinds[j] : 0;
                            SCM tc = t_cl->inline_upvals[j];
                            SCM tv = SCM_UNDEFINED;
                            if (tuk == 1 && is_box(tc)) tv = as_obj<BoxObj>(tc)->val;
                            else if (tuk == 2 && is_pair(tc)) tv = car(tc);
                            else if (tuk == 3 && is_pair(tc)) tv = cdr(tc);
                            if (is_closure(tv) && is_bytecode(as_obj<ClosureObj>(tv)->bytecode)) {
                                members[static_cast<size_t>(tidx)].upval_hint_bc[j] =
                                    as_obj<BytecodeObj>(as_obj<ClosureObj>(tv)->bytecode);
                            }
                        }
                    }
                }
            }
        }
    }

    for (size_t qi = 0; qi < members.size(); ++qi) {
        BytecodeObj* cur = members[qi].bc;
        // Scan OP_MAKE_CLOSURE consts and propagate upval_hint_bc from parent -> child!
        const auto& code = cur->code;
        for (size_t pc = 0; pc < code.size(); ) {
            uint8_t op = dec_op(code[pc]);
            if (op == OP_MAKE_CLOSURE) {
                uint32_t ci = dec_u24(code[pc]);
                if (ci >= cur->consts.size() || !is_bytecode(cur->consts[ci])) {
                    root_bc->jit_calls = 0xFFFFFFFFu;
                    return false;
                }
                auto* child_bc = as_obj<BytecodeObj>(cur->consts[ci]);
                int cidx = add_member(child_bc);
                if (cidx < 0) {
                    root_bc->jit_calls = 0xFFFFFFFFu;
                    return false;
                }
                // Propagate upvalue hints: if child captures parent upval `idx`, inherit its hint!
                for (uint16_t u = 0; u < child_bc->num_upvals; ++u) {
                    uint32_t desc = child_bc->upval_descs[u];
                    uint32_t kind = desc >> 16;
                    uint32_t idx = desc & 0xFFFFu;
                    if (kind == 0 && idx < members[qi].upval_hint_bc.size() && members[qi].upval_hint_bc[idx]) {
                        members[static_cast<size_t>(cidx)].upval_hint_bc[u] = members[qi].upval_hint_bc[idx];
                    }
                }
            } else if (op == OP_GLOBAL_REF) {
                // Lazily bytecode-compile global 0-upval callee closures and pull uncompiled ones into this cluster!
                uint32_t gi = dec_u24(code[pc]);
                if (gi < cur->globals.size() && is_variable(cur->globals[gi])) {
                    SCM val = as_obj<VariableObj>(cur->globals[gi])->value;
                    if (is_closure(val)) {
                        auto* tcl = as_obj<ClosureObj>(val);
                        if (tcl->bytecode.is_false()) {
                            OldAllocScope old_scope(v.heap());
                            bytecode_compile_closure(tcl);
                        }
                        if (is_bytecode(tcl->bytecode)) {
                            auto* tbc = as_obj<BytecodeObj>(tcl->bytecode);
                            if (tbc->num_upvals == 0 && !tbc->has_rest && tbc->arity_req <= 6 &&
                                tbc->max_locals <= 32 && tbc->code.size() <= 4096 &&
                                tbc->jit_calls != 0xFFFFFFFFu &&
                                !(tbc->jit_code_int && tbc->jit_epoch == v.jit_epoch)) {
                                add_member(tbc);
                            }
                        }
                    }
                }
            }
            pc += is_two_word_op(op) ? 2 : 1;
        }
        // Scan upval_known_bc
        for (SCM kbc : cur->upval_known_bc) {
            if (is_bytecode(kbc)) {
                if (add_member(as_obj<BytecodeObj>(kbc)) < 0) {
                    root_bc->jit_calls = 0xFFFFFFFFu;
                    return false;
                }
            }
        }
    }

    // Phase 2: Pre-pass every member in the cluster
    bool cluster_has_side_effect = false;
    bool cluster_has_tail_indirect = false;
    bool cluster_has_non_tail_call = false;
    bool cluster_has_alloc = false;
    bool cluster_calls_bailout_external = false;
    for (size_t i = 0; i < members.size(); ++i) {
        ClosureObj* mcl = (i == 0) ? cl : nullptr;
        if (!run_prepass(mcl, members[i].bc, static_cast<int>(i), cluster_map,
                         members[i].upval_hint_bc, members[i].info, false) ||
            !members[i].info.ok) {
            root_bc->jit_calls = 0xFFFFFFFFu;
            return false;
        }
        if (members[i].info.has_side_effect) cluster_has_side_effect = true;
        if (members[i].info.has_tail_indirect) cluster_has_tail_indirect = true;
        if (members[i].info.has_non_tail_call) cluster_has_non_tail_call = true;
        if (members[i].info.has_nursery_alloc) cluster_has_alloc = true;
        if (members[i].info.calls_bailout_external) cluster_calls_bailout_external = true;
    }
    if (cluster_has_tail_indirect && cluster_has_non_tail_call) {
        // A non-tail call inside this cluster may reach an indirect tail callback (e.g. dispatch),
        // which could perform arbitrary side effects before a later bailout op in the caller!
        root_bc->jit_calls = 0xFFFFFFFFu;
        return false;
    }
    // If any cluster member has side effects or a loop (which can run signal handlers / GOOPS methods),
    // re-run prepass with forbid_global_elision=true so every OP_GLOBAL_REF snapshots the operator
    // closure at its exact lexical evaluation point (preserving operator-snapshot & rebind semantics!).
    bool cluster_has_loop = false;
    for (const auto& m : members) {
        if (m.bc->has_loop) cluster_has_loop = true;
    }
    for (size_t i = 0; i < members.size(); ++i) {
        if (cluster_has_side_effect || cluster_has_loop) {
            if (cluster_has_loop) members[i].bc->has_loop = true;
            ClosureObj* mcl = (i == 0) ? cl : nullptr;
            if (!run_prepass(mcl, members[i].bc, static_cast<int>(i), cluster_map,
                             members[i].upval_hint_bc, members[i].info, true) ||
                !members[i].info.ok) {
                root_bc->jit_calls = 0xFFFFFFFFu;
                return false;
            }
            if (members[i].info.has_side_effect) cluster_has_side_effect = true;
            if (members[i].info.has_nursery_alloc) cluster_has_alloc = true;
            if (members[i].info.calls_bailout_external) cluster_calls_bailout_external = true;
        }
    }
    // All mutable upvalue hints are checked inline via CallKind::GuardedCluster, so no entry
    // hint checks are needed and every cluster member keeps OBJ_FLAG_JIT_FAST enabled!
    for (auto& m : members) {
        m.bc->jit_has_hints = false;
    }
    if (cluster_has_side_effect) {
        // Hard cross-function invariant: a side-effecting cluster may NEVER call a bailout-capable
        // ExternalJit callee or perform an Indirect call that might return silent JIT_BAILOUT!
        if (cluster_calls_bailout_external) {
            root_bc->jit_calls = 0xFFFFFFFFu;
            return false;
        }
        for (auto& m : members) {
            m.info.has_side_effect = true;
            for (const auto& ci : m.info.call_at) {
                if (ci.kind == CallKind::Indirect ||
                    (ci.kind == CallKind::ExternalJit && ci.target_bc && ci.target_bc->jit_can_bailout)) {
                    root_bc->jit_calls = 0xFFFFFFFFu;
                    return false;
                }
            }
        }
    }
    if (cluster_has_alloc) {
        for (auto& m : members) m.info.has_nursery_alloc = true;
    }

    // Phase 3: Emit all cluster members into ONE contiguous ARM64 code buffer!
    Arm64Asm a;
    bool cluster_used_bailout = false;
    for (size_t i = 0; i < members.size(); ++i) {
        Arm64FnEmitter em(a, members, static_cast<int>(i), cluster_map);
        if (!em.emit_function()) {
            root_bc->jit_calls = 0xFFFFFFFFu;
            return false;
        }
        if (em.used_bailout) cluster_used_bailout = true;
    }
    bool cluster_can_bailout = cluster_used_bailout || cluster_calls_bailout_external;
    if (a.overflow || (cluster_has_side_effect && cluster_can_bailout)) {
        root_bc->jit_calls = 0xFFFFFFFFu;
        return false;
    }

    void* mem = jit_pool().emit_code(a.code.data(), a.code.size());
    if (!mem) {
        root_bc->jit_calls = 0xFFFFFFFFu;
        return false;
    }

    // Phase 4: Install code pointers, entry hint checks, and guard flags for ALL cluster members!
    auto* base_words = static_cast<uint32_t*>(mem);
    auto& htbl = jit_hint_table();
    for (auto& m : members) {
        for (VariableObj* vo : m.info.guarded_vars) {
            if (vo) vo->extra |= VM::VAR_FLAG_JIT_GUARD;
        }
        htbl.erase(m.bc);

        m.bc->jit_code = base_words + m.ext_word_off;
        m.bc->jit_code_int = base_words + m.int_word_off;
        m.bc->jit_epoch = v.jit_epoch;
        m.bc->jit_has_side_effect = cluster_has_side_effect || cluster_has_tail_indirect;
        m.bc->jit_can_bailout = cluster_can_bailout;
    }
    return true;
}

uint64_t jit_invoke(ClosureObj* cl, BytecodeObj* bc, const SCM* args, size_t nargs) {
    // Verify entry-time cell/box bytecode hints ONCE before entering the native cluster!
    if (bc->num_upvals > 0 && !verify_hint_checks(cl, bc)) {
        return JIT_BAILOUT;
    }

    volatile uintptr_t anchor = 0;
    uintptr_t cur_sp = reinterpret_cast<uintptr_t>(&anchor);
    uintptr_t stack_limit = (cur_sp > (2ULL << 20)) ? (cur_sp - (2ULL << 20)) : 0;

    auto& v = vm();
    auto& h = v.heap();
    auto& tr = jit_tramps();
    tr.ensure_init();

    // Seamlessly share Heap's unified BumpArena & young generation (zero copy on exit!)
    YoungAllocScope young_scope(h);

    JitCtx ctx;
    ctx.stack_limit = stack_limit;
    ctx.bump_cursor = h.bump_cursor();
    ctx.heap = &h;
    ctx.ext_fp = 0;
    ctx.jit_epoch = v.jit_epoch;
    ctx.gc_refill_tramp = tr.gc_refill;
    ctx.resolve_tramp = tr.resolve;
    ctx.slow_op_tramp = tr.slow_op;
    ctx.sig_pending_ptr = &g_any_sig_pending;
    ctx.vm_epoch_ptr = &v.jit_epoch;
    ctx.fallback_var = 0;
    ctx.arith_rebound = 0;
    ctx.core_rebound = 0;

    uint64_t a0 = nargs > 0 ? args[0].bits : 0;
    uint64_t a1 = nargs > 1 ? args[1].bits : 0;
    uint64_t a2 = nargs > 2 ? args[2].bits : 0;
    uint64_t a3 = nargs > 3 ? args[3].bits : 0;
    uint64_t a4 = nargs > 4 ? args[4].bits : 0;
    uint64_t a5 = nargs > 5 ? args[5].bits : 0;
    uint64_t self_bits = reinterpret_cast<uint64_t>(cl);
    uint64_t ctx_bits = reinterpret_cast<uint64_t>(&ctx);

    using JitFn = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t);
    auto fn = reinterpret_cast<JitFn>(bc->jit_code);
    uint64_t res = fn(a0, a1, a2, a3, a4, a5, self_bits, ctx_bits);
    h.mark_cur_block_jit_fast();

    if (ctx.pending_exc) {
        std::rethrow_exception(ctx.pending_exc);
    }

    if ((res & 1ULL) == 0 && g_any_sig_pending && v.async_block_count == 0) [[unlikely]] {
        OldAllocScope old_scope(h);
        v.deliver_pending_signals();
    }

    if (res == JIT_BAILOUT && ctx.jit_epoch == v.jit_epoch && ++bc->jit_bailouts >= 4) {
        // Repeated bailouts (e.g. deep non-tail stack > 2MB or unsupported runtime op): deopt cleanly!
        bc->jit_code = nullptr;
        bc->jit_code_int = nullptr;
        bc->jit_epoch = 0;
        bc->jit_calls = 0xFFFFFFFFu;
    }

    return res;
}

void jit_reset_state() noexcept {
    jit_hint_table().clear();
    jit_pool().used = 0;
    auto& t = jit_tramps();
    t.gc_refill = nullptr;
    t.resolve = nullptr;
    t.slow_op = nullptr;
}

void jit_forget_bytecode(BytecodeObj* bc) noexcept {
    if (bc) jit_hint_table().erase(bc);
}

} // namespace guile

#else

namespace guile {
bool jit_try_compile(ClosureObj*, BytecodeObj* bc) {
    bc->jit_calls = 0xFFFFFFFFu;
    return false;
}
uint64_t jit_invoke(ClosureObj*, BytecodeObj*, const SCM*, size_t) {
    return JIT_BAILOUT;
}
void jit_reset_state() noexcept {}
void jit_forget_bytecode(BytecodeObj*) noexcept {}
} // namespace guile

#endif
