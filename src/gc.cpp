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
#include <csetjmp>
#include <chrono>
#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace guile {

namespace {

#if defined(__clang__) || defined(__GNUC__)
__attribute__((no_sanitize("address")))
#endif
static inline uintptr_t read_stack_word_nosan(const uintptr_t* p) noexcept {
    return *p;
}

static inline bool is_bump_skip(const uint8_t* p) noexcept {
    return (*reinterpret_cast<const uint64_t*>(p) & 1ULL) != 0;
}
static inline size_t bump_skip_size(const uint8_t* p) noexcept {
    return static_cast<size_t>(*reinterpret_cast<const uint64_t*>(p) >> 1);
}
static inline void write_bump_skip(uint8_t* p, size_t nbytes) noexcept {
    *reinterpret_cast<uint64_t*>(p) = (static_cast<uint64_t>(nbytes) << 1) | 1ULL;
}
static inline size_t bump_obj_size(const Obj* o) noexcept {
    if (o->tag == ObjTag::Pair) return sizeof(PairObj);
    if (o->tag == ObjTag::Real) return sizeof(RealObj);
    if (o->tag == ObjTag::Closure && (o->flags & OBJ_FLAG_COMPACT_CLOSURE)) {
        return static_cast<const ClosureObj*>(o)->compact_alloc_size();
    }
    return 8;
}
static inline void mark_obj_only(Obj* obj) noexcept {
    if (!obj || obj->gc_mark) return;
    obj->gc_mark = 1;
    if (obj->flags & OBJ_FLAG_BUMP) {
        ++BumpBlock::from_ptr(obj)->live_objs;
    }
}

} // namespace

// ============================================================================
// Unified BumpArena Management (shared by Bytecode VM, C++ Runtime, & ARM64 JIT)
// ============================================================================

BumpBlock* Heap::allocate_new_bump_block() noexcept {
    void* raw = nullptr;
    if (posix_memalign(&raw, BumpBlock::BLOCK_SIZE, BumpBlock::BLOCK_SIZE) != 0 || !raw) {
        return nullptr;
    }
    auto* blk = reinterpret_cast<BumpBlock*>(raw);
    new (blk) BumpBlock();
    blk->cursor = blk->data_start();
    uintptr_t base = reinterpret_cast<uintptr_t>(blk);
    uintptr_t end = base + BumpBlock::BLOCK_SIZE;
    if (base < min_bump_addr_) min_bump_addr_ = base;
    if (end > max_bump_addr_) max_bump_addr_ = end;
    auto it = std::lower_bound(bump_block_bases_.begin(), bump_block_bases_.end(), base);
    bump_block_bases_.insert(it, base);
    return blk;
}

void Heap::free_all_bump_blocks() noexcept {
    for (uintptr_t base : bump_block_bases_) {
        std::free(reinterpret_cast<void*>(base));
    }
    bump_block_bases_.clear();
    min_bump_addr_ = UINTPTR_MAX;
    max_bump_addr_ = 0;
    bump_.ptr = nullptr;
    bump_.end = nullptr;
    cur_hole_start_ = nullptr;
    cur_block_ = nullptr;
    young_blocks_ = nullptr;
    old_blocks_ = nullptr;
    recyclable_blocks_ = nullptr;
    free_blocks_ = nullptr;
    young_block_count_ = 0;
    old_block_count_ = 0;
    recyclable_block_count_ = 0;
    free_block_count_ = 0;
    live_bump_objs_ = 0;
    remembered_set_.clear();
    minor_worklist_.clear();
    minor_marked_.clear();
}

BumpBlock* Heap::find_bump_block(uintptr_t w) const noexcept {
    if (w < min_bump_addr_ || w >= max_bump_addr_ || bump_block_bases_.empty()) return nullptr;
    uintptr_t base = w & BumpBlock::BLOCK_MASK;
    auto it = std::lower_bound(bump_block_bases_.begin(), bump_block_bases_.end(), base);
    if (it != bump_block_bases_.end() && *it == base) {
        return reinterpret_cast<BumpBlock*>(base);
    }
    return nullptr;
}

bool Heap::blk_contains_exact_obj(BumpBlock* blk, uintptr_t w) const noexcept {
    constexpr uintptr_t MIN_BUMP_OBJ = 24; // RealObj=24, PairObj=32, CompactClosure>=24
    uintptr_t start = reinterpret_cast<uintptr_t>(blk->data_start());
    uintptr_t lim = reinterpret_cast<uintptr_t>(blk->cursor);
    if (w < start || lim < start + MIN_BUMP_OBJ || w > lim - MIN_BUMP_OBJ || (w & 7ULL) != 0) return false;
    const uint8_t* target = reinterpret_cast<const uint8_t*>(w);
    if (is_bump_skip(target)) return false;
    const auto* cand = reinterpret_cast<const Obj*>(w);
    if ((cand->flags & OBJ_FLAG_BUMP) == 0) return false;
    if (cand->tag != ObjTag::Pair && cand->tag != ObjTag::Real &&
        !(cand->tag == ObjTag::Closure && (cand->flags & OBJ_FLAG_COMPACT_CLOSURE))) {
        return false;
    }
    if (cand->gc_mark) return true; // already verified and marked in this GC cycle
    // Linear walk from block start to verify exact object boundary (not an interior pointer!)
    const uint8_t* p = blk->data_start();
    const uint8_t* end = blk->cursor;
    while (p < target && p < end) {
        if (is_bump_skip(p)) {
            size_t ssz = bump_skip_size(p);
            if (ssz == 0) return false;
            p += ssz;
        } else {
            size_t osz = bump_obj_size(reinterpret_cast<const Obj*>(p));
            p += osz;
        }
    }
    return p == target;
}

bool Heap::find_next_hole(BumpBlock* blk, uint8_t* start, size_t min_bytes,
                          uint8_t*& out_lo, uint8_t*& out_hi) noexcept {
    uint8_t* p = start;
    uint8_t* end = blk->cursor;
    while (p < end) {
        if (is_bump_skip(p)) {
            size_t ssz = bump_skip_size(p);
            if (ssz >= min_bytes) {
                out_lo = p;
                out_hi = p + ssz;
                return true;
            }
            p += ssz;
        } else {
            p += bump_obj_size(reinterpret_cast<const Obj*>(p));
        }
    }
    return false;
}

void Heap::flush_cur_block(bool keep_if_not_full) noexcept {
    if (!cur_block_) return;
    if (bump_.ptr && cur_hole_start_ && bump_.ptr > cur_hole_start_) {
        size_t used = static_cast<size_t>(bump_.ptr - cur_hole_start_);
        bump_bytes_since_gc_ += used;
        total_bump_bytes_ += used;
        cur_hole_start_ = bump_.ptr;
    }
    if (cur_block_->has_holes) {
        if (bump_.ptr < bump_.end) {
            write_bump_skip(bump_.ptr, static_cast<size_t>(bump_.end - bump_.ptr));
        }
        if (!keep_if_not_full) {
            cur_block_->next = recyclable_blocks_;
            recyclable_blocks_ = cur_block_;
            ++recyclable_block_count_;
            cur_block_ = nullptr;
            bump_.ptr = bump_.end = cur_hole_start_ = nullptr;
        }
    } else {
        cur_block_->cursor = bump_.ptr;
        if (!keep_if_not_full) {
            if (cur_block_->gen == BumpBlock::GEN_YOUNG) {
                cur_block_->next = young_blocks_;
                young_blocks_ = cur_block_;
                ++young_block_count_;
            } else {
                cur_block_->next = old_blocks_;
                old_blocks_ = cur_block_;
                ++old_block_count_;
            }
            cur_block_ = nullptr;
            bump_.ptr = bump_.end = cur_hole_start_ = nullptr;
        }
    }
}

uint8_t Heap::enter_young_alloc() noexcept {
    uint8_t prev = alloc_gen_;
    if (prev == BumpBlock::GEN_YOUNG) return prev;
    alloc_gen_ = BumpBlock::GEN_YOUNG;
    // Do NOT flush a partially-filled OLD cur_block_ (avoids block churn across frequent C++ subr calls!).
    // If no active block is attached yet, pre-attach a free YOUNG block so JIT avoids an initial refill.
    if (!cur_block_ && free_blocks_) {
        BumpBlock* blk = free_blocks_;
        free_blocks_ = blk->next;
        --free_block_count_;
        blk->next = nullptr;
        blk->gen = BumpBlock::GEN_YOUNG;
        blk->has_holes = 0;
        blk->age = 0;
        blk->live_objs = 0;
        blk->live_bytes = 0;
        blk->cursor = blk->data_start();
        cur_block_ = blk;
        cur_hole_start_ = bump_.ptr = blk->data_start();
        bump_.end = blk->data_end();
    }
    return prev;
}

void Heap::leave_young_alloc(uint8_t prev_gen) noexcept {
    if (prev_gen == BumpBlock::GEN_OLD) {
        tenure_young_blocks();
    }
}

void Heap::tenure_young_blocks() noexcept {
    if (alloc_gen_ == BumpBlock::GEN_OLD && young_blocks_ == nullptr &&
        (!cur_block_ || cur_block_->gen != BumpBlock::GEN_YOUNG)) {
        return;
    }
    if (cur_block_ && cur_block_->gen == BumpBlock::GEN_YOUNG) {
        // Flip in-place: zero copying and zero wasted space in current block!
        cur_block_->gen = BumpBlock::GEN_OLD;
    }
    BumpBlock* blk = young_blocks_;
    while (blk) {
        BumpBlock* nxt = blk->next;
        blk->gen = BumpBlock::GEN_OLD;
        blk->next = old_blocks_;
        old_blocks_ = blk;
        ++old_block_count_;
        blk = nxt;
    }
    young_blocks_ = nullptr;
    young_block_count_ = 0;
    for (Obj* o : remembered_set_) {
        o->flags &= ~OBJ_FLAG_REMEMBERED;
    }
    remembered_set_.clear();
    alloc_gen_ = BumpBlock::GEN_OLD;
}

void Heap::bump_refill_slow(size_t need_bytes, const JitGcFrame* jit_frame) noexcept {
    // 1. Finish current hole or block
    if (cur_block_) {
        if (bump_.ptr && cur_hole_start_ && bump_.ptr > cur_hole_start_) {
            size_t used = static_cast<size_t>(bump_.ptr - cur_hole_start_);
            bump_bytes_since_gc_ += used;
            total_bump_bytes_ += used;
            cur_hole_start_ = bump_.ptr;
        }
        if (cur_block_->has_holes) {
            if (bump_.ptr < bump_.end) {
                write_bump_skip(bump_.ptr, static_cast<size_t>(bump_.end - bump_.ptr));
            }
            uint8_t* h_lo = nullptr;
            uint8_t* h_hi = nullptr;
            size_t want = std::max(need_bytes, BumpBlock::MIN_HOLE_SIZE);
            if (find_next_hole(cur_block_, bump_.end, want, h_lo, h_hi)) {
                cur_hole_start_ = bump_.ptr = h_lo;
                bump_.end = h_hi;
                return;
            }
            // No more usable holes in this block -> move to old_blocks_
            cur_block_->has_holes = 0;
            cur_block_->next = old_blocks_;
            old_blocks_ = cur_block_;
            ++old_block_count_;
            cur_block_ = nullptr;
            bump_.ptr = bump_.end = cur_hole_start_ = nullptr;
        } else {
            flush_cur_block(false);
        }
    }

    // 2. YOUNG generation path (Bytecode fast loop & ARM64 JIT)
    if (alloc_gen_ == BumpBlock::GEN_YOUNG) {
        if (young_block_count_ >= YOUNG_BLOCK_LIMIT && gc_enabled_ && !in_gc_) {
            collect_minor(jit_frame);
            if (old_block_count_ >= major_block_threshold_) {
                collect_major(jit_frame);
            }
        }
        BumpBlock* blk = nullptr;
        if (free_blocks_) {
            blk = free_blocks_;
            free_blocks_ = blk->next;
            --free_block_count_;
        } else {
            blk = allocate_new_bump_block();
        }
        if (!blk) {
            bump_.ptr = bump_.end = cur_hole_start_ = nullptr;
            return;
        }
        blk->next = nullptr;
        blk->gen = BumpBlock::GEN_YOUNG;
        blk->has_holes = 0;
        blk->age = 0;
        blk->live_objs = 0;
        blk->live_bytes = 0;
        blk->cursor = blk->data_start();
        cur_block_ = blk;
        cur_hole_start_ = bump_.ptr = blk->data_start();
        bump_.end = blk->data_end();
        return;
    }

    // 3. OLD generation path (C++ runtime / CEK / SMOBs)
    if (gc_enabled_ && !in_gc_ &&
        (old_block_count_ >= major_block_threshold_ || alloc_since_gc_ >= gc_threshold_)) {
        collect_major(jit_frame);
    }

    // Try recycling free holes from partially-full OLD blocks first (prevents fragmentation)
    size_t want = std::max(need_bytes, BumpBlock::MIN_HOLE_SIZE);
    while (recyclable_blocks_) {
        BumpBlock* blk = recyclable_blocks_;
        recyclable_blocks_ = blk->next;
        --recyclable_block_count_;
        blk->next = nullptr;
        uint8_t* h_lo = nullptr;
        uint8_t* h_hi = nullptr;
        if (find_next_hole(blk, blk->data_start(), want, h_lo, h_hi)) {
            blk->has_holes = 1;
            cur_block_ = blk;
            cur_hole_start_ = bump_.ptr = h_lo;
            bump_.end = h_hi;
            return;
        }
        blk->has_holes = 0;
        blk->next = old_blocks_;
        old_blocks_ = blk;
        ++old_block_count_;
    }

    BumpBlock* blk = nullptr;
    if (free_blocks_) {
        blk = free_blocks_;
        free_blocks_ = blk->next;
        --free_block_count_;
    } else {
        blk = allocate_new_bump_block();
    }
    if (!blk) {
        bump_.ptr = bump_.end = cur_hole_start_ = nullptr;
        return;
    }
    blk->next = nullptr;
    blk->gen = BumpBlock::GEN_OLD;
    blk->has_holes = 0;
    blk->live_objs = 0;
    blk->live_bytes = 0;
    blk->cursor = blk->data_start();
    cur_block_ = blk;
    cur_hole_start_ = bump_.ptr = blk->data_start();
    bump_.end = blk->data_end();
}

__attribute__((noinline))
PairObj* Heap::alloc_pair_slow(SCM a, SCM d) {
    SCM roots[2] = {a, d};
    GcRootSpan sp{roots, 2, nullptr};
    push_root_span(&sp);
    bump_refill_slow(sizeof(PairObj), nullptr);
    pop_root_span();
    uint8_t* p = bump_.ptr;
    bump_.ptr = p + sizeof(PairObj);
    auto* pair = reinterpret_cast<PairObj*>(p);
    new (pair) PairObj(a, d);
    pair->flags = OBJ_FLAG_BUMP;
    return pair;
}

__attribute__((noinline))
RealObj* Heap::alloc_real_slow(double v) {
    bump_refill_slow(sizeof(RealObj), nullptr);
    uint8_t* p = bump_.ptr;
    bump_.ptr = p + sizeof(RealObj);
    auto* real = reinterpret_cast<RealObj*>(p);
    new (real) RealObj(v);
    real->flags = OBJ_FLAG_BUMP;
    return real;
}

__attribute__((noinline))
ClosureObj* Heap::alloc_compact_closure_slow(SCM bc_scm, uint8_t arity_req, uint8_t nuv,
                                             void* jit_code, bool jit_fast) {
    size_t sz = ClosureObj::compact_size_for(nuv);
    GcRootSpan sp{&bc_scm, 1, nullptr};
    push_root_span(&sp);
    bump_refill_slow(sz, nullptr);
    pop_root_span();
    uint8_t* p = bump_.ptr;
    bump_.ptr = p + sz;
    auto* cl = reinterpret_cast<ClosureObj*>(p);
    cl->gc_next = reinterpret_cast<Obj*>(jit_code);
    cl->tag = ObjTag::Closure;
    cl->gc_mark = 0;
    cl->flags = ClosureObj::make_compact_flags(arity_req, jit_fast);
    cl->extra = ClosureObj::make_compact_extra(arity_req, nuv);
    cl->bytecode = bc_scm;
    if (jit_fast) {
        if (cur_block_) cur_block_->has_jit_fast = 1;
        any_jit_fast_closures_ = true;
    }
    return cl;
}

void Heap::jit_bump_refill(uint8_t* cur_ptr, const uint64_t* saved_regs, uint32_t live_mask,
                           uintptr_t caller_fp, uintptr_t ext_fp) noexcept {
    bump_.ptr = cur_ptr;
    if (cur_block_) {
        cur_block_->has_jit_fast = 1;
        any_jit_fast_closures_ = true;
    }
    // Ultra-fast path: current block is a normal YOUNG block and we still have free young budget!
    if (cur_block_ && !cur_block_->has_holes && cur_block_->gen == BumpBlock::GEN_YOUNG &&
        alloc_gen_ == BumpBlock::GEN_YOUNG && young_block_count_ + 1 < YOUNG_BLOCK_LIMIT && free_blocks_) [[likely]] {
        size_t used = static_cast<size_t>(cur_ptr - cur_hole_start_);
        bump_bytes_since_gc_ += used;
        total_bump_bytes_ += used;
        cur_block_->cursor = cur_ptr;
        cur_block_->next = young_blocks_;
        young_blocks_ = cur_block_;
        ++young_block_count_;
        BumpBlock* blk = free_blocks_;
        free_blocks_ = blk->next;
        --free_block_count_;
        blk->next = nullptr;
        blk->gen = BumpBlock::GEN_YOUNG;
        blk->has_holes = 0;
        blk->age = 0;
        blk->has_jit_fast = 0;
        blk->live_objs = 0;
        blk->live_bytes = 0;
        blk->cursor = blk->data_start();
        cur_block_ = blk;
        cur_hole_start_ = bump_.ptr = blk->data_start();
        bump_.end = blk->data_end();
        return;
    }
    JitGcFrame jf{saved_regs, live_mask, caller_fp, ext_fp};
    bump_refill_slow(96, &jf);
}

void Heap::invalidate_jit_closures() noexcept {
    if (!any_jit_fast_closures_) return;
    flush_cur_block(true);
    auto scan_blk = [](BumpBlock* blk) noexcept {
        if (!blk->has_jit_fast) return;
        uint8_t* p = blk->data_start();
        uint8_t* end = blk->cursor;
        while (p < end) {
            if (is_bump_skip(p)) {
                size_t ssz = bump_skip_size(p);
                if (ssz == 0) break;
                p += ssz;
            } else {
                auto* o = reinterpret_cast<Obj*>(p);
                if (o->tag == ObjTag::Closure && (o->flags & OBJ_FLAG_COMPACT_CLOSURE)) {
                    o->flags &= ~OBJ_FLAG_JIT_FAST;
                    o->gc_next = nullptr;
                }
                p += bump_obj_size(o);
            }
        }
        blk->has_jit_fast = 0;
    };
    if (cur_block_) scan_blk(cur_block_);
    for (BumpBlock* b = young_blocks_; b; b = b->next) scan_blk(b);
    for (BumpBlock* b = old_blocks_; b; b = b->next) scan_blk(b);
    for (BumpBlock* b = recyclable_blocks_; b; b = b->next) scan_blk(b);
    any_jit_fast_closures_ = false;
}

void Heap::count_bump_live(size_t& pairs, size_t& closures, size_t& reals) noexcept {
    flush_cur_block(true);
    auto scan_blk = [&](BumpBlock* blk) noexcept {
        uint8_t* p = blk->data_start();
        uint8_t* end = blk->cursor;
        while (p < end) {
            if (is_bump_skip(p)) {
                size_t ssz = bump_skip_size(p);
                if (ssz == 0) break;
                p += ssz;
            } else {
                auto* o = reinterpret_cast<Obj*>(p);
                if (o->tag == ObjTag::Pair) ++pairs;
                else if (o->tag == ObjTag::Closure) ++closures;
                else if (o->tag == ObjTag::Real) ++reals;
                p += bump_obj_size(o);
            }
        }
    };
    if (cur_block_) scan_blk(cur_block_);
    for (BumpBlock* b = young_blocks_; b; b = b->next) scan_blk(b);
    for (BumpBlock* b = old_blocks_; b; b = b->next) scan_blk(b);
    for (BumpBlock* b = recyclable_blocks_; b; b = b->next) scan_blk(b);
}

void Heap::destroy_obj(Obj* cur) {
    switch (cur->tag) {
    case ObjTag::Pair: delete static_cast<PairObj*>(cur); break;
    case ObjTag::Symbol: delete static_cast<SymbolObj*>(cur); break;
    case ObjTag::Keyword: delete static_cast<KeywordObj*>(cur); break;
    case ObjTag::String: delete static_cast<StringObj*>(cur); break;
    case ObjTag::Vector: delete static_cast<VectorObj*>(cur); break;
    case ObjTag::WeakVector: delete static_cast<WeakVectorObj*>(cur); break;
    case ObjTag::Bignum: delete static_cast<BignumObj*>(cur); break;
    case ObjTag::Fraction: delete static_cast<FractionObj*>(cur); break;
    case ObjTag::Real: delete static_cast<RealObj*>(cur); break;
    case ObjTag::Complex: delete static_cast<ComplexObj*>(cur); break;
    case ObjTag::Subr: delete static_cast<SubrObj*>(cur); break;
    case ObjTag::Closure: delete static_cast<ClosureObj*>(cur); break;
    case ObjTag::Macro: delete static_cast<MacroObj*>(cur); break;
    case ObjTag::Variable: delete static_cast<VariableObj*>(cur); break;
    case ObjTag::Port: delete static_cast<PortObj*>(cur); break;
    case ObjTag::Fluid: delete static_cast<FluidObj*>(cur); break;
    case ObjTag::DynamicState: delete static_cast<DynamicStateObj*>(cur); break;
    case ObjTag::HashTable: delete static_cast<HashTableObj*>(cur); break;
    case ObjTag::Struct: delete static_cast<StructObj*>(cur); break;
    case ObjTag::Continuation: delete static_cast<ContinuationObj*>(cur); break;
    case ObjTag::ContFrame: delete static_cast<ContFrameObj*>(cur); break;
    case ObjTag::DynWind: delete static_cast<DynWindObj*>(cur); break;
    case ObjTag::Promise: delete static_cast<PromiseObj*>(cur); break;
    case ObjTag::Values: delete static_cast<ValuesObj*>(cur); break;
    case ObjTag::Hook: delete static_cast<HookObj*>(cur); break;
    case ObjTag::Guardian: delete static_cast<GuardianObj*>(cur); break;
    case ObjTag::Arbiter: delete static_cast<ArbiterObj*>(cur); break;
    case ObjTag::RandomState: delete static_cast<RandomStateObj*>(cur); break;
    case ObjTag::Regexp: delete static_cast<RegexpObj*>(cur); break;
    case ObjTag::Dir: delete static_cast<DirObj*>(cur); break;
    case ObjTag::UniformVector: delete static_cast<UniformVectorObj*>(cur); break;
    case ObjTag::BitVector: delete static_cast<BitVectorObj*>(cur); break;
    case ObjTag::Array: delete static_cast<ArrayObj*>(cur); break;
    case ObjTag::CharSet: delete static_cast<CharSetObj*>(cur); break;
    case ObjTag::ProcWithSetter: delete static_cast<ProcWithSetterObj*>(cur); break;
    case ObjTag::EvalClosure: delete static_cast<EvalClosureObj*>(cur); break;
    case ObjTag::Smob: delete static_cast<SmobObj*>(cur); break;
    case ObjTag::Stack: delete static_cast<StackObj*>(cur); break;
    case ObjTag::Frame: delete static_cast<FrameObj*>(cur); break;
    case ObjTag::Environment: delete static_cast<EnvironmentObj*>(cur); break;
    case ObjTag::Observer: delete static_cast<ObserverObj*>(cur); break;
    case ObjTag::Mutex: delete static_cast<MutexObj*>(cur); break;
    case ObjTag::CondVar: delete static_cast<CondVarObj*>(cur); break;
    case ObjTag::Thread: delete static_cast<ThreadObj*>(cur); break;
    case ObjTag::DynamicLib: delete static_cast<DynamicLibObj*>(cur); break;
    case ObjTag::Async: delete static_cast<AsyncObj*>(cur); break;
    case ObjTag::Box: delete static_cast<BoxObj*>(cur); break;
    case ObjTag::Bytecode:
        jit_forget_bytecode(static_cast<BytecodeObj*>(cur));
        delete static_cast<BytecodeObj*>(cur);
        break;
    }
}

void Heap::shutdown(VM* owner) {
    gc_enabled_ = false;
    Obj* cur = head_;
    head_ = nullptr;
    while (cur) {
        Obj* nxt = cur->gc_next;
        if (cur->tag == ObjTag::Smob && owner != nullptr) {
            auto* sm = static_cast<SmobObj*>(cur);
            if (sm->smob_type < owner->smob_types_.size()) {
                auto& info = owner->smob_types_[sm->smob_type];
                if (info.free_fn) info.free_fn(SCM::from_obj(sm));
            }
        }
        destroy_obj(cur);
        cur = nxt;
    }
    free_all_bump_blocks();
    weak_containers_.clear();
    guardians_.clear();
    ports_.clear();
    non_slab_ptrs_.clear();
    explicit_roots_.clear();
    permanent_roots_.clear();
    vm_marker = nullptr;
    after_gc_callback = nullptr;
}

Heap::~Heap() {
    Obj* cur = head_;
    while (cur) {
        Obj* nxt = cur->gc_next;
        destroy_obj(cur);
        cur = nxt;
    }
    head_ = nullptr;
    free_all_bump_blocks();
}

void Heap::add_root(SCM* slot) {
    explicit_roots_.push_back(slot);
}

void Heap::remove_root(SCM* slot) {
    auto it = std::find(explicit_roots_.begin(), explicit_roots_.end(), slot);
    if (it != explicit_roots_.end()) {
        *it = explicit_roots_.back();
        explicit_roots_.pop_back();
    }
}

void Heap::add_permanent(SCM val) {
    permanent_roots_.push_back(val);
}

void Heap::mark_scm(SCM x, std::vector<Obj*>& worklist) {
    if (!x.is_heap()) return;
    Obj* obj = x.to_obj();
    if (!obj || obj->gc_mark) return;
    mark_obj_only(obj);
    worklist.push_back(obj);
}

void Heap::trace_obj(Obj* obj, std::vector<Obj*>& worklist) {
    switch (obj->tag) {
    case ObjTag::Pair: {
        auto* p = static_cast<PairObj*>(obj);
        mark_scm(p->car, worklist);
        mark_scm(p->cdr, worklist);
        break;
    }
    case ObjTag::Symbol: {
        auto* s = static_cast<SymbolObj*>(obj);
        mark_scm(s->props, worklist);
        mark_scm(s->fref, worklist);
        mark_scm(s->pref, worklist);
        mark_scm(s->keyword, worklist);
        break;
    }
    case ObjTag::Keyword: {
        auto* k = static_cast<KeywordObj*>(obj);
        mark_scm(k->symbol, worklist);
        break;
    }
    case ObjTag::String:
    case ObjTag::Bignum:
    case ObjTag::Real:
    case ObjTag::Complex:
    case ObjTag::RandomState:
    case ObjTag::Regexp:
    case ObjTag::Dir:
    case ObjTag::UniformVector:
    case ObjTag::BitVector:
    case ObjTag::CharSet:
    case ObjTag::CondVar:
    case ObjTag::DynamicLib:
        break;
    case ObjTag::Vector: {
        auto* v = static_cast<VectorObj*>(obj);
        for (SCM e : v->elts) mark_scm(e, worklist);
        break;
    }
    case ObjTag::WeakVector: {
        // Weak vector elements and weak alist bucket spines/entries are handled in
        // process_guardians() and clear_weak_refs() AFTER strong tracing finishes, so:
        // 1. Externally-held handles (hash-get-handle) are traced strongly without
        //    being shadowed by premature mark_obj_only().
        // 2. Dead bucket spine/entry pairs are reclaimed on the same GC cycle.
        break;
    }
    case ObjTag::Fraction: {
        auto* f = static_cast<FractionObj*>(obj);
        mark_scm(f->num, worklist);
        mark_scm(f->den, worklist);
        break;
    }
    case ObjTag::Subr: {
        auto* s = static_cast<SubrObj*>(obj);
        mark_scm(s->generic, worklist);
        mark_scm(s->props, worklist);
        break;
    }
    case ObjTag::Closure: {
        auto* c = static_cast<ClosureObj*>(obj);
        if (c->is_compact()) {
            mark_scm(c->bytecode, worklist);
            uint8_t nuv = c->compact_upval_cnt();
            for (uint8_t i = 0; i < nuv; ++i) {
                mark_scm(c->inline_upvals[i], worklist);
            }
            break;
        }
        mark_scm(c->formals, worklist);
        mark_scm(c->body, worklist);
        mark_scm(c->source_body, worklist);
        mark_scm(c->env, worklist);
        mark_scm(c->props, worklist);
        mark_scm(c->bytecode, worklist);
        mark_scm(c->upvals, worklist);
        for (uint8_t i = 0; i < c->inline_upval_cnt; ++i) {
            mark_scm(c->inline_upvals[i], worklist);
        }
        break;
    }
    case ObjTag::Box: {
        auto* b = static_cast<BoxObj*>(obj);
        mark_scm(b->val, worklist);
        break;
    }
    case ObjTag::Bytecode: {
        auto* bc = static_cast<BytecodeObj*>(obj);
        mark_scm(bc->eval_closure, worklist);
        mark_scm(bc->cached_env, worklist);
        mark_scm(bc->source_formals, worklist);
        mark_scm(bc->source_body, worklist);
        for (SCM v : bc->consts) mark_scm(v, worklist);
        for (SCM v : bc->globals) mark_scm(v, worklist);
        for (SCM v : bc->global_syms) mark_scm(v, worklist);
        for (SCM v : bc->upval_syms) mark_scm(v, worklist);
        for (SCM v : bc->upval_known_bc) mark_scm(v, worklist);
        break;
    }
    case ObjTag::Macro: {
        auto* m = static_cast<MacroObj*>(obj);
        mark_scm(m->transformer, worklist);
        mark_scm(m->name, worklist);
        break;
    }
    case ObjTag::Variable: {
        auto* v = static_cast<VariableObj*>(obj);
        mark_scm(v->value, worklist);
        break;
    }
    case ObjTag::Port: {
        auto* p = static_cast<PortObj*>(obj);
        mark_scm(p->soft_vec, worklist);
        mark_scm(p->filename_scm, worklist);
        break;
    }
    case ObjTag::Fluid: {
        auto* f = static_cast<FluidObj*>(obj);
        mark_scm(f->default_val, worklist);
        break;
    }
    case ObjTag::DynamicState: {
        auto* ds = static_cast<DynamicStateObj*>(obj);
        for (SCM v : ds->values) mark_scm(v, worklist);
        break;
    }
    case ObjTag::HashTable: {
        auto* ht = static_cast<HashTableObj*>(obj);
        if (ht->weak == WeakKind::None) {
            for (SCM b : ht->buckets) mark_scm(b, worklist);
        }
        // Weak hash table bucket spines/entries are handled in process_guardians()
        // and clear_weak_refs() after strong tracing finishes.
        break;
    }
    case ObjTag::Struct: {
        auto* st = static_cast<StructObj*>(obj);
        mark_scm(st->vtable, worklist);
        mark_scm(st->entity_proc, worklist);
        mark_scm(st->entity_setter, worklist);
        mark_scm(st->gf_cache_tag, worklist);
        mark_scm(st->gf_cache_cls0, worklist);
        mark_scm(st->gf_cache_cls1, worklist);
        mark_scm(st->gf_cache_clo, worklist);
        // Trace pointer ('p') and self ('s') slots according to layout
        if (is_struct(st->vtable)) {
            auto* vt = as_obj<StructObj>(st->vtable);
            if (!vt->slots.empty()) {
                SCM layout = SCM(vt->slots[VTABLE_INDEX_LAYOUT]);
                if (is_symbol(layout)) {
                    const std::string& desc = as_obj<SymbolObj>(layout)->name;
                    size_t nfields = desc.size() / 2;
                    for (size_t i = 0; i < st->slots.size(); ++i) {
                        char ftype = 'p';
                        if (st->has_tail && i == st->tail_start) {
                            continue; // tail length word is raw integer
                        }
                        size_t fi = i;
                        if (st->has_tail && i > st->tail_start) {
                            fi = nfields - 1;
                        }
                        if (fi * 2 < desc.size()) {
                            ftype = desc[fi * 2];
                        }
                        if (ftype == 'p' || ftype == 's') {
                            mark_scm(SCM(st->slots[i]), worklist);
                        }
                    }
                }
            }
        }
        break;
    }
    case ObjTag::Continuation: {
        auto* k = static_cast<ContinuationObj*>(obj);
        mark_scm(k->cont_frame, worklist);
        mark_scm(k->dynwind_chain, worklist);
        mark_scm(k->stack_id, worklist);
        const SCM* sp = k->snap_stack_data();
        size_t sn = k->snap_stack_size();
        for (size_t i = 0; i < sn; ++i) mark_scm(sp[i], worklist);
        const VmFrameSnap* fp = k->snap_frames_data();
        size_t fn = k->snap_frames_size();
        for (size_t i = 0; i < fn; ++i) {
            mark_scm(fp[i].closure, worklist);
            mark_scm(fp[i].bytecode, worklist);
        }
        break;
    }
    case ObjTag::ContFrame: {
        auto* cf = static_cast<ContFrameObj*>(obj);
        mark_scm(cf->next, worklist);
        mark_scm(cf->expr, worklist);
        mark_scm(cf->env, worklist);
        mark_scm(cf->aux, worklist);
        mark_scm(cf->aux2, worklist);
        mark_scm(cf->aux3, worklist);
        for (SCM v : cf->vals) mark_scm(v, worklist);
        break;
    }
    case ObjTag::DynWind: {
        auto* dw = static_cast<DynWindObj*>(obj);
        mark_scm(dw->a, worklist);
        mark_scm(dw->b, worklist);
        mark_scm(dw->c, worklist);
        mark_scm(dw->d, worklist);
        mark_scm(dw->parent, worklist);
        break;
    }
    case ObjTag::Promise: {
        auto* pr = static_cast<PromiseObj*>(obj);
        mark_scm(pr->expr_or_val, worklist);
        mark_scm(pr->env, worklist);
        break;
    }
    case ObjTag::Values: {
        auto* vl = static_cast<ValuesObj*>(obj);
        mark_scm(vl->values, worklist);
        break;
    }
    case ObjTag::Hook: {
        auto* hk = static_cast<HookObj*>(obj);
        mark_scm(hk->procs, worklist);
        break;
    }
    case ObjTag::Guardian: {
        auto* g = static_cast<GuardianObj*>(obj);
        // Only zombies are strongly marked; live entries are checked in process_guardians()
        for (SCM z : g->zombies) mark_scm(z, worklist);
        break;
    }
    case ObjTag::Arbiter: {
        auto* a = static_cast<ArbiterObj*>(obj);
        mark_scm(a->name, worklist);
        break;
    }
    case ObjTag::Array: {
        auto* ar = static_cast<ArrayObj*>(obj);
        mark_scm(ar->base_vec, worklist);
        break;
    }
    case ObjTag::ProcWithSetter: {
        auto* ps = static_cast<ProcWithSetterObj*>(obj);
        mark_scm(ps->getter, worklist);
        mark_scm(ps->setter, worklist);
        break;
    }
    case ObjTag::EvalClosure: {
        auto* ec = static_cast<EvalClosureObj*>(obj);
        mark_scm(ec->module, worklist);
        break;
    }
    case ObjTag::Smob: {
        auto* sm = static_cast<SmobObj*>(obj);
        auto& info = vm().smob_info(sm->smob_type);
        if (info.mark) {
            std::function<void(SCM)> cb = [&](SCM s) { mark_scm(s, worklist); };
            info.mark(SCM::from_obj(sm), cb);
        }
        break;
    }
    case ObjTag::Stack: {
        auto* st = static_cast<StackObj*>(obj);
        mark_scm(st->id, worklist);
        for (SCM f : st->frames) mark_scm(f, worklist);
        break;
    }
    case ObjTag::Frame: {
        auto* fr = static_cast<FrameObj*>(obj);
        mark_scm(fr->proc, worklist);
        mark_scm(fr->args, worklist);
        mark_scm(fr->source, worklist);
        mark_scm(fr->next, worklist);
        mark_scm(fr->prev, worklist);
        break;
    }
    case ObjTag::Environment: {
        auto* en = static_cast<EnvironmentObj*>(obj);
        mark_scm(en->table, worklist);
        mark_scm(en->local, worklist);
        mark_scm(en->imported, worklist);
        mark_scm(en->child_obs_1, worklist);
        mark_scm(en->child_obs_2, worklist);
        for (SCM o : en->strong_observers) mark_scm(o, worklist);
        // weak_observers are NOT marked here; dead tokens are pruned in clear_weak_refs()
        break;
    }
    case ObjTag::Observer: {
        auto* obs = static_cast<ObserverObj*>(obj);
        mark_scm(obs->env, worklist);
        mark_scm(obs->proc, worklist);
        break;
    }
    case ObjTag::Mutex: {
        auto* m = static_cast<MutexObj*>(obj);
        mark_scm(m->owner, worklist);
        break;
    }
    case ObjTag::Thread: {
        auto* t = static_cast<ThreadObj*>(obj);
        mark_scm(t->result, worklist);
        break;
    }
    case ObjTag::Async: {
        auto* a = static_cast<AsyncObj*>(obj);
        mark_scm(a->thunk, worklist);
        break;
    }
    }
}

void Heap::drain_worklist(std::vector<Obj*>& worklist) {
    while (!worklist.empty()) {
        Obj* obj = worklist.back();
        worklist.pop_back();
        // Fast inline cdr-chaining for PairObj (~85% of live heap objects): zero worklist push/pop on spine!
        while (obj->tag == ObjTag::Pair) {
            auto* p = static_cast<PairObj*>(obj);
            SCM a = p->car;
            SCM d = p->cdr;
            if (a.is_heap()) {
                Obj* ao = a.to_obj();
                if (ao && !ao->gc_mark) {
                    mark_obj_only(ao);
                    worklist.push_back(ao);
                }
            }
            if (!d.is_heap()) goto next_item;
            Obj* dobj = d.to_obj();
            if (!dobj || dobj->gc_mark) goto next_item;
            mark_obj_only(dobj);
            obj = dobj;
        }
        trace_obj(obj, worklist);
    next_item:;
    }
}

static bool is_alive(SCM x) noexcept {
    if (!x.is_heap()) return true;
    return x.to_obj()->gc_mark != 0;
}

void Heap::process_guardians(std::vector<Obj*>& worklist) {
    // Unified fixed-point over weak_containers_ (ephemerons) AND guardians_.
    // Must iterate together until quiescence:
    // - A guardian resurrecting a key (or weak table) must mark its weak-table value & spine (no UAF).
    // - A live guardian resurrecting another unmarked guardian must process the resurrected
    //   guardian's live list so its dead entries become marked zombies (guardian-guarding-guardian).
    if (!weak_containers_.empty() || !guardians_.empty()) {
        bool outer_changed = true;
        auto process_weak_buckets = [&](std::vector<SCM>& buckets, WeakKind wk, bool& changed) {
            if (wk == WeakKind::KeyAlist) {
                for (SCM b : buckets) {
                    SCM p = b;
                    while (is_pair(p)) {
                        SCM entry = car(p);
                        if (is_pair(entry) && is_alive(car(entry)) && !is_alive(cdr(entry))) {
                            mark_scm(cdr(entry), worklist);
                            changed = true;
                        }
                        p = cdr(p);
                    }
                }
            } else if (wk == WeakKind::ValueAlist) {
                for (SCM b : buckets) {
                    SCM p = b;
                    while (is_pair(p)) {
                        SCM entry = car(p);
                        if (is_pair(entry) && is_alive(cdr(entry)) && !is_alive(car(entry))) {
                            mark_scm(car(entry), worklist);
                            changed = true;
                        }
                        p = cdr(p);
                    }
                }
            }
        };
        auto mark_surviving_weak_buckets = [&](std::vector<SCM>& buckets, WeakKind wk, bool& changed) {
            for (SCM b : buckets) {
                SCM p = b;
                while (is_pair(p)) {
                    auto* node = as_obj<PairObj>(p);
                    SCM entry = node->car;
                    if (is_pair(entry)) {
                        bool ka = is_alive(car(entry));
                        bool va = is_alive(cdr(entry));
                        bool keep = true;
                        if (wk == WeakKind::KeyAlist && !ka) keep = false;
                        else if (wk == WeakKind::ValueAlist && !va) keep = false;
                        else if (wk == WeakKind::DoublyWeakAlist && (!ka || !va)) keep = false;
                        if (keep) {
                            if (!node->gc_mark) { mark_obj_only(node); changed = true; }
                            auto* ep = as_obj<PairObj>(entry);
                            if (!ep->gc_mark) { mark_obj_only(ep); changed = true; }
                        }
                    } else {
                        if (!node->gc_mark) { mark_obj_only(node); changed = true; }
                        if (!is_alive(entry)) { mark_scm(entry, worklist); changed = true; }
                    }
                    p = node->cdr;
                }
                // Preserve non-pair slot values and improper-list tails!
                if (!p.is_null() && !is_alive(p)) {
                    mark_scm(p, worklist);
                    changed = true;
                }
            }
        };

        auto mark_src_pos_filenames = [&](bool& changed) {
            auto& spm = vm().src_pos_map;
            if (spm.empty()) return;
            bool local = false;
            for (const auto& kv : spm) {
                if (kv.first->gc_mark && kv.second.filename.is_heap()) {
                    Obj* fo = kv.second.filename.to_obj();
                    if (fo && !fo->gc_mark) {
                        mark_obj_only(fo);
                        worklist.push_back(fo);
                        local = true;
                    }
                }
            }
            if (local) {
                changed = true;
                drain_worklist(worklist);
            }
        };

        while (outer_changed) {
            outer_changed = false;
            mark_src_pos_filenames(outer_changed);
            // 1. Ephemeron fixed-point over marked weak containers
            if (!weak_containers_.empty()) {
                bool eph_changed = true;
                while (eph_changed) {
                    eph_changed = false;
                    for (Obj* cur : weak_containers_) {
                        if (!cur->gc_mark) continue;
                        if (cur->tag == ObjTag::HashTable) {
                            auto* ht = static_cast<HashTableObj*>(cur);
                            process_weak_buckets(ht->buckets, ht->weak, eph_changed);
                        } else if (cur->tag == ObjTag::WeakVector) {
                            auto* wv = static_cast<WeakVectorObj*>(cur);
                            if (wv->kind != WeakKind::Vector) process_weak_buckets(wv->elts, wv->kind, eph_changed);
                        }
                    }
                    if (eph_changed) {
                        outer_changed = true;
                        drain_worklist(worklist);
                    }
                }
                // Mark surviving weak bucket spines & entry pairs before checking guardians
                bool spine_changed = false;
                for (Obj* cur : weak_containers_) {
                    if (!cur->gc_mark) continue;
                    if (cur->tag == ObjTag::HashTable) {
                        auto* ht = static_cast<HashTableObj*>(cur);
                        if (ht->weak != WeakKind::None) mark_surviving_weak_buckets(ht->buckets, ht->weak, spine_changed);
                    } else if (cur->tag == ObjTag::WeakVector) {
                        auto* wv = static_cast<WeakVectorObj*>(cur);
                        if (wv->kind != WeakKind::Vector) mark_surviving_weak_buckets(wv->elts, wv->kind, spine_changed);
                    }
                }
                if (spine_changed) {
                    outer_changed = true;
                    if (!worklist.empty()) drain_worklist(worklist);
                }
            }

            // 2. Process all currently live guardians
            if (!guardians_.empty()) {
                std::vector<SCM> new_zombies;
                for (GuardianObj* g : guardians_) {
                    if (!g->gc_mark || g->destroyed) continue;
                    std::vector<SCM> still_live;
                    still_live.reserve(g->live.size());
                    for (SCM item : g->live) {
                        if (!is_alive(item)) {
                            g->zombies.push_back(item);
                            new_zombies.push_back(item);
                        } else {
                            still_live.push_back(item);
                        }
                    }
                    g->live.swap(still_live);
                }
                if (!new_zombies.empty()) {
                    outer_changed = true;
                    for (SCM z : new_zombies) {
                        mark_scm(z, worklist);
                    }
                    drain_worklist(worklist);
                }
            }
        }
    }

    // Mark filename SCM strings for live entries in compact native src_pos_map
    auto& spm = vm().src_pos_map;
    if (!spm.empty()) {
        for (const auto& kv : spm) {
            if (kv.first->gc_mark && kv.second.filename.is_heap()) {
                Obj* fo = kv.second.filename.to_obj();
                if (fo && !fo->gc_mark) {
                    mark_obj_only(fo);
                    worklist.push_back(fo);
                }
            }
        }
        if (!worklist.empty()) drain_worklist(worklist);
    }
}

void Heap::clear_weak_refs() {
    for (Obj* cur : weak_containers_) {
        if (!cur->gc_mark) continue;
        if (cur->tag == ObjTag::WeakVector) {
            auto* wv = static_cast<WeakVectorObj*>(cur);
            if (wv->kind == WeakKind::Vector) {
                for (SCM& e : wv->elts) {
                    if (!is_alive(e)) e = SCM_BOOL_F;
                }
            } else {
                for (SCM& bucket : wv->elts) {
                    SCM prev = SCM_EOL;
                    SCM p = bucket;
                    while (is_pair(p)) {
                        SCM entry = car(p);
                        bool keep = true;
                        if (is_pair(entry)) {
                            bool ka = is_alive(car(entry));
                            bool va = is_alive(cdr(entry));
                            if (wv->kind == WeakKind::KeyAlist && !ka) keep = false;
                            else if (wv->kind == WeakKind::ValueAlist && !va) keep = false;
                            else if (wv->kind == WeakKind::DoublyWeakAlist && (!ka || !va)) keep = false;
                        }
                        SCM nxt = cdr(p);
                        if (!keep) {
                            if (prev.is_null()) bucket = nxt;
                            else set_cdr(prev, nxt);
                        } else {
                            mark_obj_only(as_obj<PairObj>(p));
                            if (is_pair(entry)) mark_obj_only(as_obj<PairObj>(entry));
                            prev = p;
                        }
                        p = nxt;
                    }
                }
            }
        } else if (cur->tag == ObjTag::Environment) {
            auto* en = static_cast<EnvironmentObj*>(cur);
            if (!en->weak_observers.empty()) {
                std::vector<SCM> kept;
                kept.reserve(en->weak_observers.size());
                for (SCM o : en->weak_observers) {
                    if (is_alive(o)) kept.push_back(o);
                }
                en->weak_observers.swap(kept);
            }
        } else if (cur->tag == ObjTag::HashTable) {
            auto* ht = static_cast<HashTableObj*>(cur);
            if (ht->weak == WeakKind::None) continue;
            for (SCM& bucket : ht->buckets) {
                SCM prev = SCM_EOL;
                SCM p = bucket;
                while (is_pair(p)) {
                    SCM entry = car(p);
                    bool keep = true;
                    if (is_pair(entry)) {
                        bool ka = is_alive(car(entry));
                        bool va = is_alive(cdr(entry));
                        if (ht->weak == WeakKind::KeyAlist && !ka) keep = false;
                        else if (ht->weak == WeakKind::ValueAlist && !va) keep = false;
                        else if (ht->weak == WeakKind::DoublyWeakAlist && (!ka || !va)) keep = false;
                    }
                    SCM nxt = cdr(p);
                    if (!keep) {
                        if (prev.is_null()) bucket = nxt;
                        else set_cdr(prev, nxt);
                        if (ht->count > 0) --ht->count;
                    } else {
                        mark_obj_only(as_obj<PairObj>(p));
                        if (is_pair(entry)) mark_obj_only(as_obj<PairObj>(entry));
                        prev = p;
                    }
                    p = nxt;
                }
            }
        }
    }
}

void Heap::sweep_bump_arena() noexcept {
    // Combine all active bump blocks (young_blocks_, old_blocks_, recyclable_blocks_) into one sweep list!
    BumpBlock* list = nullptr;
    auto splice = [&](BumpBlock*& head) noexcept {
        while (head) {
            BumpBlock* nxt = head->next;
            head->next = list;
            list = head;
            head = nxt;
        }
    };
    splice(young_blocks_);
    splice(old_blocks_);
    splice(recyclable_blocks_);
    young_block_count_ = 0;
    old_block_count_ = 0;
    recyclable_block_count_ = 0;
    live_bump_objs_ = 0;

    BumpBlock* blk = list;
    while (blk) {
        BumpBlock* nxt = blk->next;
        blk->next = nullptr;
        if (blk->live_objs == 0) {
            // 100% dead block -> O(1) instant recycle!
            blk->gen = BumpBlock::GEN_FREE;
            blk->has_holes = 0;
            blk->live_bytes = 0;
            blk->cursor = blk->data_start();
            blk->next = free_blocks_;
            free_blocks_ = blk;
            ++free_block_count_;
        } else {
            uint8_t* p = blk->data_start();
            uint8_t* end = blk->cursor;
            uint8_t* dead_start = nullptr;
            uint8_t* last_live_end = p;
            size_t live_bytes = 0;
            size_t free_hole_bytes = 0;

            while (p < end) {
                if (is_bump_skip(p)) {
                    size_t ssz = bump_skip_size(p);
                    if (ssz == 0) break;
                    if (!dead_start) dead_start = p;
                    p += ssz;
                    continue;
                }
                auto* o = reinterpret_cast<Obj*>(p);
                size_t osz = bump_obj_size(o);
                if (o->gc_mark) {
                    if (dead_start) {
                        size_t dlen = static_cast<size_t>(p - dead_start);
                        write_bump_skip(dead_start, dlen);
                        if (dlen >= BumpBlock::MIN_HOLE_SIZE) free_hole_bytes += dlen;
                        dead_start = nullptr;
                    }
                    o->gc_mark = 0;
                    live_bytes += osz;
                    ++live_bump_objs_;
                    p += osz;
                    last_live_end = p;
                } else {
                    if (!dead_start) dead_start = p;
                    p += osz;
                }
            }
            size_t tail_free = static_cast<size_t>(blk->data_end() - last_live_end);
            if (tail_free >= BumpBlock::MIN_HOLE_SIZE) {
                write_bump_skip(last_live_end, tail_free);
                free_hole_bytes += tail_free;
                blk->cursor = blk->data_end();
            } else {
                blk->cursor = last_live_end;
            }
            blk->gen = BumpBlock::GEN_OLD;
            blk->live_objs = 0;
            blk->live_bytes = static_cast<uint32_t>(live_bytes);
            if (free_hole_bytes >= (BumpBlock::BLOCK_SIZE >> 2)) {
                blk->has_holes = 1;
                blk->next = recyclable_blocks_;
                recyclable_blocks_ = blk;
                ++recyclable_block_count_;
            } else {
                blk->has_holes = 0;
                blk->next = old_blocks_;
                old_blocks_ = blk;
                ++old_block_count_;
            }
        }
        blk = nxt;
    }

    // Release excess free blocks back to OS if > 64 blocks (8 MB) cached (O(N) removal!)
    static constexpr size_t MAX_CACHED_FREE_BLOCKS = 64;
    if (free_block_count_ > MAX_CACHED_FREE_BLOCKS) {
        std::vector<uintptr_t> to_free;
        to_free.reserve(free_block_count_ - MAX_CACHED_FREE_BLOCKS);
        while (free_block_count_ > MAX_CACHED_FREE_BLOCKS && free_blocks_) {
            BumpBlock* b = free_blocks_;
            free_blocks_ = b->next;
            --free_block_count_;
            to_free.push_back(reinterpret_cast<uintptr_t>(b));
        }
        std::sort(to_free.begin(), to_free.end());
        size_t w = 0, fi = 0;
        for (size_t i = 0; i < bump_block_bases_.size(); ++i) {
            uintptr_t base = bump_block_bases_[i];
            while (fi < to_free.size() && to_free[fi] < base) ++fi;
            if (fi < to_free.size() && to_free[fi] == base) {
                ++fi;
            } else {
                bump_block_bases_[w++] = base;
            }
        }
        bump_block_bases_.resize(w);
        for (uintptr_t base : to_free) {
            std::free(reinterpret_cast<void*>(base));
        }
        min_bump_addr_ = bump_block_bases_.empty() ? UINTPTR_MAX : bump_block_bases_.front();
        max_bump_addr_ = bump_block_bases_.empty() ? 0 : (bump_block_bases_.back() + BumpBlock::BLOCK_SIZE);
    }
}

void Heap::sweep() {
    // Prune dead entries from native src_pos_map BEFORE sweep_bump_arena() clears gc_mark!
    {
        auto& spm = vm().src_pos_map;
        if (!spm.empty()) {
            for (auto it = spm.begin(); it != spm.end(); ) {
                if (!it->first->gc_mark) it = spm.erase(it);
                else ++it;
            }
        }
    }

    sweep_bump_arena();
    vm().goops_cmethod_closures.clear();

    size_t freed = 0;
    freed += cont_pool_.sweep();
    freed += closure_pool_.sweep();
    freed += var_pool_.sweep();
    freed += frac_pool_.sweep();
    freed += bignum_pool_.sweep();
    freed += box_pool_.sweep();
    freed += eval_closure_pool_.sweep();
    freed += dynwind_pool_.sweep();
    freed += continuation_pool_.sweep();
    freed += string_pool_.sweep();
    freed += symbol_pool_.sweep();

    // Prune dead weak containers, guardians & ports while gc_mark bits are still intact
    if (!weak_containers_.empty()) {
        size_t w = 0;
        for (size_t i = 0; i < weak_containers_.size(); ++i) {
            if (weak_containers_[i]->gc_mark) weak_containers_[w++] = weak_containers_[i];
        }
        weak_containers_.resize(w);
    }
    if (!guardians_.empty()) {
        size_t w = 0;
        for (size_t i = 0; i < guardians_.size(); ++i) {
            if (guardians_[i]->gc_mark) guardians_[w++] = guardians_[i];
        }
        guardians_.resize(w);
    }
    if (!ports_.empty()) {
        size_t w = 0;
        for (size_t i = 0; i < ports_.size(); ++i) {
            if (ports_[i]->gc_mark) ports_[w++] = ports_[i];
        }
        ports_.resize(w);
    }

    Obj** pp = &head_;
    while (*pp) {
        Obj* cur = *pp;
        if (cur->gc_mark) {
            cur->gc_mark = 0;
            pp = &cur->gc_next;
        } else {
            *pp = cur->gc_next;
            if (cur->tag == ObjTag::Smob) {
                auto* sm = static_cast<SmobObj*>(cur);
                auto& info = vm().smob_info(sm->smob_type);
                if (info.free_fn) info.free_fn(SCM::from_obj(sm));
            }
            destroy_obj(cur);
            ++freed;
        }
    }
    if (freed <= live_count_) live_count_ -= freed;
    else live_count_ = 0;
}

// ============================================================================
// Unified Generational Minor GC (shared by Bytecode VM & ARM64 JIT!)
// ============================================================================

__attribute__((noinline))
void Heap::collect_minor(const JitGcFrame* jit_frame) noexcept {
    if (in_gc_ || !young_blocks_) return;
    if (jit_frame) {
        collect_minor_impl(jit_frame, nullptr, nullptr, nullptr);
        return;
    }
    // Capture caller registers & stack boundary BEFORE touching any GC internals
    // so collect_minor_impl's own locals/spills live strictly below scan_lo!
    jmp_buf caller_regs;
    setjmp(caller_regs);
    volatile uintptr_t sp_marker = 0;
    const uintptr_t* lo1 = reinterpret_cast<const uintptr_t*>(const_cast<uintptr_t*>(&sp_marker));
    const uintptr_t* r_lo = reinterpret_cast<const uintptr_t*>(&caller_regs);
    const uintptr_t* r_hi = reinterpret_cast<const uintptr_t*>(&caller_regs + 1);
    const uintptr_t* scan_lo = lo1;
    if (stack_base_) {
        const uintptr_t* base = reinterpret_cast<const uintptr_t*>(stack_base_);
        if (lo1 < base) scan_lo = (r_lo < lo1) ? r_lo : lo1;
        else scan_lo = (r_hi > lo1 + 1) ? r_hi : (lo1 + 1);
    }
    collect_minor_impl(nullptr, scan_lo, r_lo, r_hi);
}

__attribute__((noinline))
void Heap::collect_minor_impl(const JitGcFrame* jit_frame, const uintptr_t* scan_lo,
                              const uintptr_t* regs_lo, const uintptr_t* regs_hi) noexcept {
    if (in_gc_ || !young_blocks_) return;
    in_gc_ = true;
    auto t0 = std::chrono::steady_clock::now();

    minor_worklist_.clear();
    minor_marked_.clear();

    auto mark_young_obj = [&](Obj* obj) noexcept {
        if (!obj || obj->gc_mark) return;
        if ((obj->flags & OBJ_FLAG_BUMP) == 0) return;
        BumpBlock* blk = BumpBlock::from_ptr(obj);
        if (blk->gen != BumpBlock::GEN_YOUNG) return;
        obj->gc_mark = 1;
        ++blk->live_objs;
        minor_worklist_.push_back(obj);
        minor_marked_.push_back(obj);
    };
    auto mark_young_scm = [&](SCM x) noexcept {
        if (x.is_heap()) mark_young_obj(x.to_obj());
    };

    // 1. Exact JIT roots (if called from ARM64 JIT trampoline: validate exact young bump objects!)
    if (jit_frame) {
        auto try_mark_jit_word = [&](uint64_t w) noexcept {
            if (w != 0 && (w & 7ULL) == 0 && w >= min_bump_addr_ && w < max_bump_addr_) {
                BumpBlock* blk = find_bump_block(w);
                if (blk && blk->gen == BumpBlock::GEN_YOUNG && blk_contains_exact_obj(blk, w)) {
                    mark_young_obj(reinterpret_cast<Obj*>(w));
                }
            }
        };
        for (uint32_t i = 0; i < 23; ++i) {
            if ((jit_frame->live_mask >> i) & 1u) {
                try_mark_jit_word(jit_frame->saved_regs[i]);
            }
        }
        uintptr_t fp = jit_frame->caller_fp;
        uintptr_t ext_fp = jit_frame->ext_fp;
        int guard = 0;
        while (fp != 0 && fp != ext_fp && guard++ < 65536) {
            uintptr_t prev_fp = *reinterpret_cast<uintptr_t*>(fp);
            if (prev_fp <= fp || prev_fp > ext_fp) break;
            for (uintptr_t p = fp + 16; p < prev_fp; p += 8) {
                try_mark_jit_word(*reinterpret_cast<uint64_t*>(p));
            }
            fp = prev_fp;
        }
    } else {
        // Called from Bytecode VM: conservatively scan caller C stack & registers ONLY for GEN_YOUNG bump objects
        auto scan_young_range = [&](const uintptr_t* lo, const uintptr_t* hi) noexcept {
            if (lo > hi) std::swap(lo, hi);
            for (const uintptr_t* p = lo; p < hi; ++p) {
                uintptr_t w = read_stack_word_nosan(p);
                if (w >= min_bump_addr_ && w < max_bump_addr_ && (w & 7ULL) == 0) {
                    BumpBlock* blk = find_bump_block(w);
                    if (blk && blk->gen == BumpBlock::GEN_YOUNG && blk_contains_exact_obj(blk, w)) {
                        mark_young_obj(reinterpret_cast<Obj*>(w));
                    }
                }
            }
        };
        if (regs_lo && regs_hi) scan_young_range(regs_lo, regs_hi);
        if (stack_base_ && scan_lo) {
            const uintptr_t* hi = reinterpret_cast<const uintptr_t*>(stack_base_);
            uintptr_t diff = (hi > scan_lo) ? (reinterpret_cast<uintptr_t>(hi) - reinterpret_cast<uintptr_t>(scan_lo))
                                            : (reinterpret_cast<uintptr_t>(scan_lo) - reinterpret_cast<uintptr_t>(hi));
            if (diff < (64ULL << 20)) {
                scan_young_range(scan_lo, hi);
            }
        }
    }

    // 2. Bytecode VM stack & frames (zero-allocation direct scan)
    struct MinorCtx { decltype(mark_young_scm)* fn; } mctx{&mark_young_scm};
    bytecode_scan_roots([](SCM x, void* ud) noexcept {
        (*static_cast<MinorCtx*>(ud)->fn)(x);
    }, &mctx);

    // 3. Explicit roots & RAII root spans
    for (SCM* slot : explicit_roots_) {
        if (slot) mark_young_scm(*slot);
    }
    for (GcRootSpan* sp = root_spans_; sp; sp = sp->prev) {
        for (size_t i = 0; i < sp->count; ++i) {
            mark_young_scm(sp->data[i]);
        }
    }

    // 4. Remembered set (OLD objects mutated or allocated while young gen was active)
    const bool can_age = remembered_set_.empty();
    for (Obj* owner : remembered_set_) {
        owner->flags &= ~OBJ_FLAG_REMEMBERED;
        switch (owner->tag) {
        case ObjTag::Pair: {
            auto* p = static_cast<PairObj*>(owner);
            mark_young_scm(p->car);
            mark_young_scm(p->cdr);
            break;
        }
        case ObjTag::Vector: {
            auto* v = static_cast<VectorObj*>(owner);
            for (SCM e : v->elts) mark_young_scm(e);
            break;
        }
        case ObjTag::Variable: {
            mark_young_scm(static_cast<VariableObj*>(owner)->value);
            break;
        }
        case ObjTag::Box: {
            mark_young_scm(static_cast<BoxObj*>(owner)->val);
            break;
        }
        case ObjTag::Closure: {
            auto* c = static_cast<ClosureObj*>(owner);
            if (c->is_compact()) {
                uint8_t nuv = c->compact_upval_cnt();
                for (uint8_t i = 0; i < nuv; ++i) mark_young_scm(c->inline_upvals[i]);
            } else {
                mark_young_scm(c->formals);
                mark_young_scm(c->body);
                mark_young_scm(c->source_body);
                mark_young_scm(c->env);
                mark_young_scm(c->props);
                mark_young_scm(c->upvals);
                for (uint8_t i = 0; i < c->inline_upval_cnt; ++i) mark_young_scm(c->inline_upvals[i]);
            }
            break;
        }
        case ObjTag::Continuation: {
            auto* k = static_cast<ContinuationObj*>(owner);
            mark_young_scm(k->cont_frame);
            mark_young_scm(k->dynwind_chain);
            mark_young_scm(k->stack_id);
            const SCM* sp = k->snap_stack_data();
            size_t sn = k->snap_stack_size();
            for (size_t i = 0; i < sn; ++i) mark_young_scm(sp[i]);
            const VmFrameSnap* fp = k->snap_frames_data();
            size_t fn = k->snap_frames_size();
            for (size_t i = 0; i < fn; ++i) {
                mark_young_scm(fp[i].closure);
            }
            break;
        }
        case ObjTag::DynWind: {
            auto* dw = static_cast<DynWindObj*>(owner);
            mark_young_scm(dw->a);
            mark_young_scm(dw->b);
            mark_young_scm(dw->c);
            mark_young_scm(dw->d);
            mark_young_scm(dw->parent);
            break;
        }
        case ObjTag::Values: {
            mark_young_scm(static_cast<ValuesObj*>(owner)->values);
            break;
        }
        case ObjTag::ContFrame: {
            auto* cf = static_cast<ContFrameObj*>(owner);
            mark_young_scm(cf->next);
            mark_young_scm(cf->expr);
            mark_young_scm(cf->env);
            mark_young_scm(cf->aux);
            mark_young_scm(cf->aux2);
            mark_young_scm(cf->aux3);
            for (SCM val : cf->vals) mark_young_scm(val);
            break;
        }
        case ObjTag::Struct: {
            auto* st = static_cast<StructObj*>(owner);
            mark_young_scm(st->vtable);
            mark_young_scm(st->entity_proc);
            mark_young_scm(st->entity_setter);
            mark_young_scm(st->gf_cache_tag);
            mark_young_scm(st->gf_cache_cls0);
            mark_young_scm(st->gf_cache_cls1);
            mark_young_scm(st->gf_cache_clo);
            for (uint64_t sl : st->slots) {
                SCM s(sl);
                if (s.is_heap() && sl >= min_bump_addr_ && sl < max_bump_addr_) {
                    BumpBlock* blk = find_bump_block(sl);
                    if (blk && blk->gen == BumpBlock::GEN_YOUNG && blk_contains_exact_obj(blk, sl)) {
                        mark_young_obj(reinterpret_cast<Obj*>(sl));
                    }
                }
            }
            break;
        }
        case ObjTag::HashTable: {
            auto* ht = static_cast<HashTableObj*>(owner);
            for (SCM b : ht->buckets) mark_young_scm(b);
            break;
        }
        case ObjTag::WeakVector: {
            auto* wv = static_cast<WeakVectorObj*>(owner);
            for (SCM e : wv->elts) mark_young_scm(e);
            break;
        }
        case ObjTag::Fluid:
            mark_young_scm(static_cast<FluidObj*>(owner)->default_val);
            break;
        case ObjTag::DynamicState:
            for (SCM v : static_cast<DynamicStateObj*>(owner)->values) mark_young_scm(v);
            break;
        case ObjTag::Bytecode: {
            auto* bc = static_cast<BytecodeObj*>(owner);
            mark_young_scm(bc->eval_closure);
            mark_young_scm(bc->cached_env);
            mark_young_scm(bc->source_formals);
            mark_young_scm(bc->source_body);
            for (SCM v : bc->consts) mark_young_scm(v);
            for (SCM v : bc->globals) mark_young_scm(v);
            for (SCM v : bc->global_syms) mark_young_scm(v);
            for (SCM v : bc->upval_syms) mark_young_scm(v);
            for (SCM v : bc->upval_known_bc) mark_young_scm(v);
            break;
        }
        case ObjTag::Macro: {
            auto* m = static_cast<MacroObj*>(owner);
            mark_young_scm(m->transformer);
            mark_young_scm(m->name);
            break;
        }
        case ObjTag::Port: {
            auto* p = static_cast<PortObj*>(owner);
            mark_young_scm(p->soft_vec);
            mark_young_scm(p->filename_scm);
            break;
        }
        case ObjTag::Promise: {
            auto* pr = static_cast<PromiseObj*>(owner);
            mark_young_scm(pr->expr_or_val);
            mark_young_scm(pr->env);
            break;
        }
        case ObjTag::Hook:
            mark_young_scm(static_cast<HookObj*>(owner)->procs);
            break;
        case ObjTag::Guardian: {
            auto* g = static_cast<GuardianObj*>(owner);
            for (SCM l : g->live) mark_young_scm(l);
            for (SCM z : g->zombies) mark_young_scm(z);
            break;
        }
        case ObjTag::Arbiter:
            mark_young_scm(static_cast<ArbiterObj*>(owner)->name);
            break;
        case ObjTag::Array:
            mark_young_scm(static_cast<ArrayObj*>(owner)->base_vec);
            break;
        case ObjTag::ProcWithSetter: {
            auto* ps = static_cast<ProcWithSetterObj*>(owner);
            mark_young_scm(ps->getter);
            mark_young_scm(ps->setter);
            break;
        }
        case ObjTag::EvalClosure:
            mark_young_scm(static_cast<EvalClosureObj*>(owner)->module);
            break;
        case ObjTag::Stack: {
            auto* st = static_cast<StackObj*>(owner);
            mark_young_scm(st->id);
            for (SCM f : st->frames) mark_young_scm(f);
            break;
        }
        case ObjTag::Frame: {
            auto* fr = static_cast<FrameObj*>(owner);
            mark_young_scm(fr->proc);
            mark_young_scm(fr->args);
            mark_young_scm(fr->source);
            mark_young_scm(fr->next);
            mark_young_scm(fr->prev);
            break;
        }
        case ObjTag::Environment: {
            auto* en = static_cast<EnvironmentObj*>(owner);
            mark_young_scm(en->table);
            mark_young_scm(en->local);
            mark_young_scm(en->imported);
            mark_young_scm(en->child_obs_1);
            mark_young_scm(en->child_obs_2);
            for (SCM o : en->strong_observers) mark_young_scm(o);
            for (SCM o : en->weak_observers) mark_young_scm(o);
            break;
        }
        case ObjTag::Observer: {
            auto* obs = static_cast<ObserverObj*>(owner);
            mark_young_scm(obs->env);
            mark_young_scm(obs->proc);
            break;
        }
        case ObjTag::Mutex:
            mark_young_scm(static_cast<MutexObj*>(owner)->owner);
            break;
        case ObjTag::Thread:
            mark_young_scm(static_cast<ThreadObj*>(owner)->result);
            break;
        case ObjTag::Async:
            mark_young_scm(static_cast<AsyncObj*>(owner)->thunk);
            break;
        case ObjTag::Subr: {
            auto* su = static_cast<SubrObj*>(owner);
            mark_young_scm(su->generic);
            break;
        }
        case ObjTag::Keyword:
            mark_young_scm(static_cast<KeywordObj*>(owner)->symbol);
            break;
        case ObjTag::Smob: {
            auto* sm = static_cast<SmobObj*>(owner);
            auto& info = vm().smob_info(sm->smob_type);
            if (info.mark) {
                std::function<void(SCM)> cb = [&](SCM s) { mark_young_scm(s); };
                info.mark(SCM::from_obj(sm), cb);
            }
            break;
        }
        default:
            break;
        }
    }
    remembered_set_.clear();

    // 5. Drain young-only worklist (inline cdr-chaining for PairObj + upvals for CompactClosure)
    while (!minor_worklist_.empty()) {
        Obj* obj = minor_worklist_.back();
        minor_worklist_.pop_back();
        while (obj->tag == ObjTag::Pair) {
            auto* p = static_cast<PairObj*>(obj);
            mark_young_scm(p->car);
            SCM d = p->cdr;
            if (!d.is_heap()) goto next_minor_item;
            Obj* dobj = d.to_obj();
            if (!dobj || dobj->gc_mark || (dobj->flags & OBJ_FLAG_BUMP) == 0) goto next_minor_item;
            BumpBlock* dblk = BumpBlock::from_ptr(dobj);
            if (dblk->gen != BumpBlock::GEN_YOUNG) goto next_minor_item;
            dobj->gc_mark = 1;
            ++dblk->live_objs;
            minor_marked_.push_back(dobj);
            obj = dobj;
        }
        if (obj->tag == ObjTag::Closure && (obj->flags & OBJ_FLAG_COMPACT_CLOSURE)) {
            auto* c = static_cast<ClosureObj*>(obj);
            uint8_t nuv = c->compact_upval_cnt();
            for (uint8_t i = 0; i < nuv; ++i) {
                mark_young_scm(c->inline_upvals[i]);
            }
        }
    next_minor_item:;
    }

    // 6. Clear gc_mark on ONLY the marked young survivors (O(live young set)!)
    for (Obj* o : minor_marked_) {
        o->gc_mark = 0;
    }

    // 7. Recycle 100%-empty young blocks in O(1).
    //    All-or-nothing survivor aging: either ALL surviving young blocks stay GEN_YOUNG
    //    (0 promoted -> no OLD->YOUNG edges possible), OR ALL surviving young blocks promote
    //    together to GEN_OLD (0 left in GEN_YOUNG -> no OLD->YOUNG edges possible)!
    constexpr size_t MAX_KEPT_SURVIVORS = 12;
    constexpr uint8_t MAX_SURVIVOR_AGE = 32;
    size_t surv_count = 0;
    bool all_can_age = can_age;
    for (BumpBlock* b = young_blocks_; b; b = b->next) {
        if (b->live_objs > 0) {
            ++surv_count;
            if (b->age >= MAX_SURVIVOR_AGE) all_can_age = false;
        }
    }
    const bool keep_all_survivors = all_can_age && surv_count <= MAX_KEPT_SURVIVORS;

    BumpBlock* blk = young_blocks_;
    young_blocks_ = nullptr;
    young_block_count_ = 0;
    while (blk) {
        BumpBlock* nxt = blk->next;
        if (blk->live_objs == 0) {
            blk->gen = BumpBlock::GEN_FREE;
            blk->has_holes = 0;
            blk->age = 0;
            blk->live_bytes = 0;
            blk->cursor = blk->data_start();
            blk->next = free_blocks_;
            free_blocks_ = blk;
            ++free_block_count_;
        } else if (keep_all_survivors) {
            ++blk->age;
            blk->live_objs = 0;
            blk->next = young_blocks_;
            young_blocks_ = blk;
            ++young_block_count_;
        } else {
            blk->gen = BumpBlock::GEN_OLD;
            blk->age = 0;
            blk->live_objs = 0;
            blk->next = old_blocks_;
            old_blocks_ = blk;
            ++old_block_count_;
        }
        blk = nxt;
    }

    bump_bytes_since_gc_ = 0;
    ++gc_times_;
    ++minor_gc_times_;
    auto t1 = std::chrono::steady_clock::now();
    gc_time_sec_ += std::chrono::duration<double>(t1 - t0).count();
    in_gc_ = false;

    if (after_gc_callback) {
        after_gc_callback();
    }
}

// ============================================================================
// Unified Full Major GC (shared by Bytecode VM, C++ Runtime, & ARM64 JIT!)
// ============================================================================

__attribute__((noinline))
void Heap::collect_major(const JitGcFrame* jit_frame) {
    if (in_gc_) return;
    // Capture caller registers & stack boundary BEFORE touching any GC internals
    // (head_, non_slab_ptrs_, ns_lo/ns_hi, SlabPool bounds, worklist) so NONE of
    // collect_major_impl's locals or callee-saved registers can ever self-pin dead objects!
    jmp_buf caller_regs;
    setjmp(caller_regs);
    volatile uintptr_t sp_marker = 0;
    const uintptr_t* lo1 = reinterpret_cast<const uintptr_t*>(const_cast<uintptr_t*>(&sp_marker));
    const uintptr_t* r_lo = reinterpret_cast<const uintptr_t*>(&caller_regs);
    const uintptr_t* r_hi = reinterpret_cast<const uintptr_t*>(&caller_regs + 1);
    const uintptr_t* scan_lo = lo1;
    if (stack_base_) {
        const uintptr_t* base = reinterpret_cast<const uintptr_t*>(stack_base_);
        if (lo1 < base) scan_lo = (r_lo < lo1) ? r_lo : lo1;
        else scan_lo = (r_hi > lo1 + 1) ? r_hi : (lo1 + 1);
    }
    collect_major_impl(jit_frame, scan_lo, r_lo, r_hi);
}

__attribute__((noinline))
void Heap::collect_major_impl(const JitGcFrame* jit_frame, const uintptr_t* scan_lo,
                              const uintptr_t* regs_lo, const uintptr_t* regs_hi) {
    if (in_gc_) return;
    in_gc_ = true;
    ++vm().mod_cache_epoch;
    auto t0 = std::chrono::steady_clock::now();

    // Flush active bump block so every allocated object has exact block cursor / skip sentinels
    flush_cur_block(false);

    std::vector<Obj*> worklist;
    worklist.reserve(2048);

    // Build sorted address table for non-slab objects once per GC.
    // Defense-in-depth: store odd-offset bounds (ns_lo_m1, ns_hi_p1) so even if a bound
    // were ever inspected conservatively, (w & 7) != 0 prevents false pointer matches.
    non_slab_ptrs_.clear();
    for (Obj* cur = head_; cur; cur = cur->gc_next) {
        non_slab_ptrs_.push_back(reinterpret_cast<uintptr_t>(cur));
    }
    std::sort(non_slab_ptrs_.begin(), non_slab_ptrs_.end());
    const bool has_non_slab = !non_slab_ptrs_.empty();
    uintptr_t ns_lo_m1 = has_non_slab ? (non_slab_ptrs_.front() - 1) : UINTPTR_MAX;
    uintptr_t ns_hi_p1 = has_non_slab ? (non_slab_ptrs_.back() + 1) : 0;

    auto is_valid_heap_ptr = [&](uintptr_t w) noexcept -> bool {
        if (w >= min_bump_addr_ && w < max_bump_addr_) {
            if (BumpBlock* blk = find_bump_block(w)) {
                return blk->gen != BumpBlock::GEN_FREE && blk_contains_exact_obj(blk, w);
            }
        }
        if (cont_pool_.contains_live(w)) return true;
        if (closure_pool_.contains_live(w)) return true;
        if (var_pool_.contains_live(w)) return true;
        if (frac_pool_.contains_live(w)) return true;
        if (bignum_pool_.contains_live(w)) return true;
        if (box_pool_.contains_live(w)) return true;
        if (eval_closure_pool_.contains_live(w)) return true;
        if (dynwind_pool_.contains_live(w)) return true;
        if (continuation_pool_.contains_live(w)) return true;
        if (string_pool_.contains_live(w)) return true;
        if (symbol_pool_.contains_live(w)) return true;
        if (has_non_slab && w > ns_lo_m1 && w < ns_hi_p1) {
            return std::binary_search(non_slab_ptrs_.begin(), non_slab_ptrs_.end(), w);
        }
        return false;
    };

    // 0. If invoked from ARM64 JIT, mark exact JIT live registers & frames first
    if (jit_frame) {
        for (uint32_t i = 0; i < 23; ++i) {
            if ((jit_frame->live_mask >> i) & 1u) {
                uint64_t w = jit_frame->saved_regs[i];
                if (w != 0 && (w & 7ULL) == 0 && is_valid_heap_ptr(w)) {
                    mark_scm(SCM(w), worklist);
                }
            }
        }
    }

    // 1. Conservatively scan caller registers & stack [scan_lo, stack_base_]
    auto scan_range = [&](const uintptr_t* lo, const uintptr_t* hi) {
        if (lo > hi) std::swap(lo, hi);
        for (const uintptr_t* p = lo; p < hi; ++p) {
            uintptr_t w = read_stack_word_nosan(p);
            if (w != 0 && (w & 7ULL) == 0 && is_valid_heap_ptr(w)) {
                mark_scm(SCM(w), worklist);
            }
        }
    };

    // Scan caller register buffer captured before GC internals touched any heap pointers
    if (regs_lo && regs_hi) {
        scan_range(regs_lo, regs_hi);
    }

    // Scan caller stack (covers C++ frames, Bytecode frames, and any suspended JIT frames + spilled regs!)
    if (stack_base_ && scan_lo) {
        const uintptr_t* hi = reinterpret_cast<const uintptr_t*>(stack_base_);
        uintptr_t diff = (hi > scan_lo) ? (reinterpret_cast<uintptr_t>(hi) - reinterpret_cast<uintptr_t>(scan_lo))
                                        : (reinterpret_cast<uintptr_t>(scan_lo) - reinterpret_cast<uintptr_t>(hi));
        if (diff < (64ULL << 20)) {
            scan_range(scan_lo, hi);
        }
    }

    // 2. Explicit roots, permanent roots, and RAII root spans
    for (SCM* slot : explicit_roots_) {
        if (slot) mark_scm(*slot, worklist);
    }
    for (SCM v : permanent_roots_) {
        mark_scm(v, worklist);
    }
    for (GcRootSpan* sp = root_spans_; sp; sp = sp->prev) {
        for (size_t i = 0; i < sp->count; ++i) {
            mark_scm(sp->data[i], worklist);
        }
    }

    // 3. VM internal roots
    if (vm_marker) {
        std::function<void(SCM)> cb = [&](SCM s) { mark_scm(s, worklist); };
        vm_marker(cb);
    }

    // 4. Mark transitive closure
    drain_worklist(worklist);

    // 5. Ephemerons & guardians
    process_guardians(worklist);

    // 6. Clear weak references
    clear_weak_refs();

    // Clear remembered set BEFORE sweep() frees dead remembered objects!
    // (No GEN_YOUNG blocks survive Major GC, so remembered_set_ becomes empty.)
    for (Obj* o : remembered_set_) {
        o->flags &= ~OBJ_FLAG_REMEMBERED;
    }
    remembered_set_.clear();

    // 7. Sweep unmarked objects (unified BumpArena + SlabPools + head_)
    sweep();

    // 8. Adjust thresholds dynamically
    alloc_since_gc_ = 0;
    external_bytes_since_gc_ = 0;
    bump_bytes_since_gc_ = 0;
    size_t total_live = live_count_ + live_bump_objs_;
    gc_threshold_ = std::max<size_t>(min_gc_threshold_, total_live * 2);
    major_block_threshold_ = std::max<size_t>(64, (old_block_count_ + recyclable_block_count_) * 2);
    ++gc_times_;

    auto t1 = std::chrono::steady_clock::now();
    gc_time_sec_ += std::chrono::duration<double>(t1 - t0).count();
    in_gc_ = false;

    if (after_gc_callback) {
        after_gc_callback();
    }
}

void Heap::collect() {
    collect_major(nullptr);
}

} // namespace guile
