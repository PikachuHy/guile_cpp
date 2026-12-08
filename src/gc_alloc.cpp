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

#include "gc_internal.hpp"

namespace guile {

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
    try {
        auto it = std::lower_bound(bump_block_bases_.begin(), bump_block_bases_.end(), base);
        bump_block_bases_.insert(it, base);
    } catch (...) {
        std::free(raw);
        return nullptr;
    }
    if (base < min_bump_addr_) min_bump_addr_ = base;
    if (end > max_bump_addr_) max_bump_addr_ = end;
    return blk;
}

void Heap::free_all_bump_blocks() noexcept {
    for (uintptr_t base : bump_block_bases_) {
        auto* blk = reinterpret_cast<BumpBlock*>(base);
        (void)blk;
        GUILE_ASAN_UNPOISON(blk->data_start(), BumpBlock::BLOCK_SIZE - sizeof(BumpBlock));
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
    blk_obj_bitmap_idx_.clear();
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
    if (blk->gen == BumpBlock::GEN_FREE) return false;
    constexpr uintptr_t MIN_BUMP_OBJ = 24; // RealObj=24, PairObj=32, CompactClosure>=24
    uintptr_t start = reinterpret_cast<uintptr_t>(blk->data_start());
    uintptr_t lim = reinterpret_cast<uintptr_t>(blk->cursor);
    if (w < start || lim < start + MIN_BUMP_OBJ || w > lim - MIN_BUMP_OBJ || (w & 7ULL) != 0) return false;
    const uint8_t* target = reinterpret_cast<const uint8_t*>(w);
    if (is_bump_skip(target)) return false;
    const auto* cand = reinterpret_cast<const Obj*>(w);
    if ((cand->flags & OBJ_FLAG_BUMP) == 0) return false;
    if (cand->tag != ObjTag::Pair && cand->tag != ObjTag::Real && cand->tag != ObjTag::Box &&
        cand->tag != ObjTag::Struct &&
        !(cand->tag == ObjTag::Closure && (cand->flags & OBJ_FLAG_COMPACT_CLOSURE))) {
        return false;
    }
    // Always verify exact object boundary via per-GC O(1) object-start bitmap
    // (never trust cand->gc_mark alone: an interior pointer into payload data could forge a mark byte!).
    const uintptr_t base = reinterpret_cast<uintptr_t>(blk->data_start());
    auto it = blk_obj_bitmap_idx_.find(blk);
    uint32_t bidx;
    if (it == blk_obj_bitmap_idx_.end()) {
        try {
            bidx = static_cast<uint32_t>(blk_obj_bitmap_idx_.size());
            if (bidx >= blk_obj_bitmaps_.size()) {
                blk_obj_bitmaps_.emplace_back();
            }
            auto& bits = blk_obj_bitmaps_[bidx];
            std::memset(bits.data(), 0, sizeof(bits));
            const uint8_t* p = blk->data_start();
            const uint8_t* end = blk->cursor;
            while (p < end) {
                if (is_bump_skip(p)) {
                    size_t ssz = bump_skip_size(p);
                    if (ssz == 0) break;
                    p += ssz;
                } else {
                    size_t slot = static_cast<size_t>(reinterpret_cast<uintptr_t>(p) - base) >> 3;
                    bits[slot >> 6] |= (1ULL << (slot & 63u));
                    const auto* o = reinterpret_cast<const Obj*>(p);
                    size_t osz = (o->tag == ObjTag::Pair) ? sizeof(PairObj) : bump_obj_size(o);
                    p += osz;
                }
            }
            blk_obj_bitmap_idx_.emplace(blk, bidx);
        } catch (const std::bad_alloc&) {
            // OOM fallback: walk the block linearly without allocating so noexcept never terminates.
            const uint8_t* p = blk->data_start();
            const uint8_t* end = blk->cursor;
            while (p < end) {
                if (is_bump_skip(p)) {
                    size_t ssz = bump_skip_size(p);
                    if (ssz == 0) break;
                    p += ssz;
                } else {
                    if (p == target) return true;
                    if (p > target) return false;
                    const auto* o = reinterpret_cast<const Obj*>(p);
                    size_t osz = (o->tag == ObjTag::Pair) ? sizeof(PairObj) : bump_obj_size(o);
                    p += osz;
                }
            }
            return false;
        }
    } else {
        bidx = it->second;
    }
    size_t tslot = static_cast<size_t>(w - base) >> 3;
    return ((blk_obj_bitmaps_[bidx][tslot >> 6] >> (tslot & 63u)) & 1ULL) != 0;
}

bool Heap::find_next_hole(BumpBlock* blk, uint8_t* start, size_t min_bytes,
                          uint8_t*& out_lo, uint8_t*& out_hi) noexcept {
    uint8_t* p = start;
    uint8_t* end = blk->cursor;
    while (p < end) {
        if (is_bump_skip(p)) {
            size_t ssz = bump_skip_size(p);
            if (ssz == 0) break;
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
    // If no active block is attached yet and no recyclable old blocks are waiting to be refilled,
    // pre-attach a free YOUNG block so JIT avoids an initial refill.
    if (!cur_block_ && recyclable_block_count_ <= 128 && free_blocks_) {
        BumpBlock* blk = free_blocks_;
        free_blocks_ = blk->next;
        --free_block_count_;
        GUILE_ASAN_UNPOISON(blk->data_start(), BumpBlock::BLOCK_SIZE - sizeof(BumpBlock));
        blk->next = nullptr;
        blk->reset_for_alloc(BumpBlock::GEN_YOUNG);
        cur_block_ = blk;
        cur_hole_start_ = bump_.ptr = blk->data_start();
        bump_.end = gc_zeal_ ? std::min(blk->data_end(), blk->data_start() + 16384) : blk->data_end();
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
    remembered_set_overflow_ = false;
    owner_vm().src_pos_has_young = false;
    alloc_gen_ = BumpBlock::GEN_OLD;
}

[[noreturn]] void Heap::fail_no_gc_violation(const char* site) const noexcept {
    std::fprintf(stderr, "FATAL [NoGcScope]: %s triggered inside DisallowGC/NoGcScope (depth=%u)\n",
                 site ? site : "allocation", no_gc_depth_);
    std::abort();
}

void Heap::bump_refill_slow(size_t need_bytes, const JitGcFrame* jit_frame) {
    assert_alloc_allowed("bump_refill_slow");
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
        if (young_block_count_ >= young_block_limit() && gc_enabled_ && !in_gc_) {
            collect_minor(jit_frame);
            bool zeal_major = gc_zeal_ && ((++zeal_refill_count_ & 7u) == 0u);
            if (old_block_count_ >= major_block_threshold_ || should_collect() || zeal_major) {
                collect_major(jit_frame);
                if (cur_block_) flush_cur_block(false);
            }
        }
        // When no GEN_YOUNG blocks exist (e.g. right after Major GC or full promotion),
        // refill free holes in recyclable GEN_OLD blocks first! Because zero GEN_YOUNG objects
        // exist anywhere in the heap, allocating into a GEN_OLD hole cannot create OLD->YOUNG
        // edges and prevents sparse blocks from accumulating unboundedly across runs.
        if (!young_blocks_ && recyclable_block_count_ > 128 && recyclable_blocks_) {
            if (gc_enabled_ && !in_gc_ &&
                (old_block_count_ >= major_block_threshold_ || should_collect())) {
                collect_major(jit_frame);
                if (cur_block_) flush_cur_block(false);
            }
            size_t want = std::max<size_t>(need_bytes, 8192);
            while (!young_blocks_ && recyclable_block_count_ > 128 && recyclable_blocks_) {
                BumpBlock* rblk = recyclable_blocks_;
                recyclable_blocks_ = rblk->next;
                --recyclable_block_count_;
                rblk->next = nullptr;
                uint8_t* h_lo = nullptr;
                uint8_t* h_hi = nullptr;
                if (find_next_hole(rblk, rblk->data_start(), want, h_lo, h_hi)) {
                    rblk->has_holes = 1;
                    cur_block_ = rblk;
                    cur_hole_start_ = bump_.ptr = h_lo;
                    bump_.end = h_hi;
                    return;
                }
                rblk->has_holes = 0;
                rblk->next = old_blocks_;
                old_blocks_ = rblk;
                ++old_block_count_;
            }
        }
        BumpBlock* blk = nullptr;
        if (free_blocks_) {
            blk = free_blocks_;
            free_blocks_ = blk->next;
            --free_block_count_;
            GUILE_ASAN_UNPOISON(blk->data_start(), BumpBlock::BLOCK_SIZE - sizeof(BumpBlock));
        } else {
            blk = allocate_new_bump_block();
        }
        if (!blk) {
            bump_.ptr = bump_.end = cur_hole_start_ = nullptr;
            if (jit_frame) {
                std::fprintf(stderr, "FATAL: out of memory allocating bump block\n");
                std::abort();
            }
            throw std::bad_alloc();
        }
        blk->next = nullptr;
        blk->reset_for_alloc(BumpBlock::GEN_YOUNG);
        cur_block_ = blk;
        cur_hole_start_ = bump_.ptr = blk->data_start();
        bump_.end = gc_zeal_ ? std::min(blk->data_end(), blk->data_start() + std::max<size_t>(16384, need_bytes))
                             : blk->data_end();
        return;
    }

    // 3. OLD generation path (C++ runtime / SMOBs)
    assert(need_bytes <= BumpBlock::BLOCK_SIZE - BumpBlock::DATA_OFFSET);
    if (gc_enabled_ && !in_gc_ &&
        (old_block_count_ >= major_block_threshold_ || should_collect())) {
        collect_major(jit_frame);
        if (cur_block_) flush_cur_block(false);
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
        GUILE_ASAN_UNPOISON(blk->data_start(), BumpBlock::BLOCK_SIZE - sizeof(BumpBlock));
    } else {
        blk = allocate_new_bump_block();
    }
    if (!blk) {
        bump_.ptr = bump_.end = cur_hole_start_ = nullptr;
        if (jit_frame) {
            std::fprintf(stderr, "FATAL: out of memory allocating bump block\n");
            std::abort();
        }
        throw std::bad_alloc();
    }
    blk->next = nullptr;
    blk->reset_for_alloc(BumpBlock::GEN_OLD);
    cur_block_ = blk;
    cur_hole_start_ = bump_.ptr = blk->data_start();
    bump_.end = blk->data_end();
}

__attribute__((noinline))
PairObj* Heap::alloc_pair_slow(SCM a, SCM d) {
    SCM roots[2] = {a, d};
    {
        ScmRootSpan rs(*this, roots, 2);
        bump_refill_slow(sizeof(PairObj), nullptr);
    }
    uint8_t* p = bump_.ptr;
    bump_.ptr = p + sizeof(PairObj);
    auto* pair = reinterpret_cast<PairObj*>(p);
    new (pair) PairObj(roots[0], roots[1]);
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
BoxObj* Heap::alloc_box_slow(SCM v) {
    {
        ScmRootSpan rs(*this, &v, 1);
        bump_refill_slow(sizeof(BoxObj), nullptr);
    }
    uint8_t* p = bump_.ptr;
    bump_.ptr = p + sizeof(BoxObj);
    auto* bx = reinterpret_cast<BoxObj*>(p);
    new (bx) BoxObj(v);
    bx->flags = OBJ_FLAG_BUMP;
    return bx;
}

__attribute__((noinline))
ClosureObj* Heap::alloc_compact_closure_slow(SCM bc_scm, uint8_t arity_req, uint8_t nuv,
                                             void* jit_code, bool jit_fast) {
    size_t sz = ClosureObj::compact_size_for(nuv);
    {
        ScmRootSpan rs(*this, &bc_scm, 1);
        bump_refill_slow(sz, nullptr);
    }
    uint8_t* p = bump_.ptr;
    bump_.ptr = p + sz;
    auto* cl = reinterpret_cast<ClosureObj*>(p);
    // Re-validate JIT eligibility after bump_refill_slow() in case a GC finalizer invalidated bc's cluster!
    if (jit_fast && is_bytecode(bc_scm)) {
        auto* proto_bc = as_obj<BytecodeObj>(bc_scm);
        if (!jit_bc_is_valid(proto_bc) || !proto_bc->jit_code_int) {
            jit_fast = false;
            jit_code = nullptr;
        } else {
            jit_code = proto_bc->jit_code_int;
        }
    }
    cl->gc_next = reinterpret_cast<Obj*>(jit_code);
    cl->tag = ObjTag::Closure;
    cl->gc_mark = 0;
    cl->flags = ClosureObj::make_compact_flags(arity_req, jit_fast);
    cl->extra = ClosureObj::make_compact_extra(arity_req, nuv);
    cl->bytecode.set_raw_init(bc_scm);
    if (jit_fast) {
        if (cur_block_) cur_block_->has_jit_fast = 1;
        any_jit_fast_closures_ = true;
    }
    return cl;
}

__attribute__((noinline))
StructObj* Heap::alloc_compact_struct_slow(SCM vtable, size_t nfields,
                                           const SCM* init_args, size_t n_inits) {
    assert(nfields <= InlineStructSlots::INLINE_CAP);
    size_t sz = StructObj::compact_size_for(nfields);
    size_t copy_n = std::min(n_inits, nfields);
    SCM roots[1 + InlineStructSlots::INLINE_CAP];
    roots[0] = vtable;
    for (size_t i = 0; i < copy_n; ++i) roots[1 + i] = init_args[i];
    {
        ScmRootSpan rs(*this, roots, 1 + copy_n);
        bump_refill_slow(sz, nullptr);
    }
    uint8_t* p = bump_.ptr;
    bump_.ptr = p + sz;
    auto* st = reinterpret_cast<StructObj*>(p);
    st->gc_next = nullptr;
    st->tag = ObjTag::Struct;
    st->gc_mark = 0;
    st->flags = OBJ_FLAG_BUMP;
    st->extra = 0;
    st->vtable.set_raw_init(roots[0]);
    st->reserved_pad_ = 0;
    st->has_tail = false;
    st->is_entity = false;
    st->is_operator = false;
    st->vt_layout_cached = false;
    st->vt_all_p_ref = false;
    st->vt_all_pw_set = false;
    st->slots.count_ = static_cast<uint32_t>(nfields);
    st->slots.overflow_cap_ = 0;
    st->slots.overflow_ = nullptr;
    const bool need_wb = (alloc_gen_ == BumpBlock::GEN_YOUNG && cur_block_ && cur_block_->gen == BumpBlock::GEN_OLD);
    for (size_t i = 0; i < nfields; ++i) {
        SCM v = (i < copy_n) ? roots[1 + i] : SCM_BOOL_F;
        st->slots.inline_[i] = v.bits;
        if (need_wb) write_barrier(st, v);
    }
    if (need_wb) write_barrier(st, roots[0]);
    return st;
}

void Heap::jit_bump_refill(uint8_t* cur_ptr, const uint64_t* saved_regs, uint32_t live_mask,
                           uintptr_t caller_fp, uintptr_t ext_fp) noexcept {
    bump_.ptr = cur_ptr;
    if (cur_block_) {
        cur_block_->has_jit_fast = 1;
        any_jit_fast_closures_ = true;
    }
    // Ultra-fast path: current block is a normal YOUNG block and we still have free young budget!
    if (!gc_zeal_ && cur_block_ && !cur_block_->has_holes && cur_block_->gen == BumpBlock::GEN_YOUNG &&
        alloc_gen_ == BumpBlock::GEN_YOUNG && young_block_count_ + 1 < young_block_limit() && free_blocks_) [[likely]] {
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
        GUILE_ASAN_UNPOISON(blk->data_start(), BumpBlock::BLOCK_SIZE - sizeof(BumpBlock));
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
    bump_refill_slow(1056, &jf);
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

void Heap::count_bump_live(size_t& pairs, size_t& closures, size_t& reals,
                           size_t& structs, size_t& boxes) noexcept {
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
                else if (o->tag == ObjTag::Struct) ++structs;
                else if (o->tag == ObjTag::Box) ++boxes;
                p += bump_obj_size(o);
            }
        }
    };
    if (cur_block_) scan_blk(cur_block_);
    for (BumpBlock* b = young_blocks_; b; b = b->next) scan_blk(b);
    for (BumpBlock* b = old_blocks_; b; b = b->next) scan_blk(b);
    for (BumpBlock* b = recyclable_blocks_; b; b = b->next) scan_blk(b);
}

void Heap::destroy_obj(Obj* cur) noexcept {
    switch (cur->tag) {
    case ObjTag::Pair: delete static_cast<PairObj*>(cur); break;
    case ObjTag::Symbol:
        PoolDestroyHook<SymbolObj>::on_destroy(static_cast<SymbolObj*>(cur));
        delete static_cast<SymbolObj*>(cur);
        break;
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
    case ObjTag::Variable:
        PoolDestroyHook<VariableObj>::on_destroy(static_cast<VariableObj*>(cur));
        delete static_cast<VariableObj*>(cur);
        break;
    case ObjTag::Port: delete static_cast<PortObj*>(cur); break;
    case ObjTag::Fluid: delete static_cast<FluidObj*>(cur); break;
    case ObjTag::DynamicState: delete static_cast<DynamicStateObj*>(cur); break;
    case ObjTag::HashTable: delete static_cast<HashTableObj*>(cur); break;
    case ObjTag::Struct: delete static_cast<StructObj*>(cur); break;
    case ObjTag::Continuation: delete static_cast<ContinuationObj*>(cur); break;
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
    // Pass 1: run all unfinalized SMOB finalizers while sibling objects on head_ are still intact.
    // Guard with InGcGuard so an explicit (gc) inside a SMOB free_fn cannot unlink head_ mid-loop,
    // and repeat up to a small fixpoint in case a free_fn allocates another SMOB onto head_.
    if (owner != nullptr) {
        InGcGuard shutdown_gc_guard{in_gc_};
        for (int pass = 0; pass < 8; ++pass) {
            bool ran_any = false;
            for (Obj* cur = head_; cur; cur = cur->gc_next) {
                if (cur->tag == ObjTag::Smob) {
                    auto* sm = static_cast<SmobObj*>(cur);
                    if (!sm->finalized && sm->smob_type < owner->smob_types_.size()) {
                        auto& info = owner->smob_types_[sm->smob_type];
                        if (info.free_fn) {
                            sm->finalized = true;
                            ran_any = true;
                            try {
                                info.free_fn(SCM::from_obj(sm));
                            } catch (...) {
                                // Never let a finalizer throw abort VM shutdown
                            }
                        }
                    }
                }
            }
            if (!ran_any) break;
        }
    }
    // Pass 2: destroy all objects on head_, bump blocks, and SlabPools cleanly before ~Heap().
    // Clearing SlabPools here with run_hooks=false prevents static destruction order UAF against jit_deps().
    Obj* cur = head_;
    head_ = nullptr;
    while (cur) {
        Obj* nxt = cur->gc_next;
        destroy_obj(cur);
        cur = nxt;
    }
    free_all_bump_blocks();
    closure_pool_.clear(false);
    var_pool_.clear(false);
    frac_pool_.clear(false);
    bignum_pool_.clear(false);
    eval_closure_pool_.clear(false);
    dynwind_pool_.clear(false);
    continuation_pool_.clear(false);
    string_pool_.clear(false);
    symbol_pool_.clear(false);
    struct_pool_.clear(false);
    vector_pool_.clear(false);
    hashtable_pool_.clear(false);
    while (root_spans_) unlink_root_span(root_spans_);
    skip_stack_ranges_ = nullptr;
    handle_stack_.clear();
    remembered_set_.clear();
    weak_containers_.clear();
    guardians_.clear();
    ports_.clear();
    fluids_.clear();
    dyn_states_.clear();
    pending_finalizers_.clear();
    non_slab_ptrs_.clear();
    permanent_roots_.clear();
    live_count_ = 0;
    live_bump_objs_ = 0;
    live_bytes_ = 0;
    vm_marker = nullptr;
    after_gc_callback = nullptr;
}

namespace {
Heap* g_active_heap = nullptr;
} // namespace

void gc_register_exc_root(GcRootSpan* sp, Heap* preferred_heap) noexcept {
    Heap* h = preferred_heap ? preferred_heap : (g_vm ? &g_vm->heap() : g_active_heap);
    if (h) h->push_root_span(sp);
}

void gc_unlink_exc_root(GcRootSpan* sp) noexcept {
    if (sp && sp->owner_heap) {
        sp->owner_heap->unlink_root_span(sp);
    }
}

Heap::Heap() {
    prev_active_heap_ = g_active_heap;
    next_active_heap_ = nullptr;
    if (g_active_heap) g_active_heap->next_active_heap_ = this;
    g_active_heap = this;
}

Heap::~Heap() {
    // Detach any remaining root spans (e.g., an std::exception_ptr outliving this Heap)
    // so their destructors never dereference a destroyed Heap.
    while (root_spans_) {
        unlink_root_span(root_spans_);
    }
    // Unlink safely from doubly-linked active-heap list (supports arbitrary FIFO multi-VM teardown).
    if (g_active_heap == this) {
        g_active_heap = prev_active_heap_;
        if (g_active_heap) g_active_heap->next_active_heap_ = nullptr;
    } else {
        if (prev_active_heap_) prev_active_heap_->next_active_heap_ = next_active_heap_;
        if (next_active_heap_) next_active_heap_->prev_active_heap_ = prev_active_heap_;
    }
    prev_active_heap_ = nullptr;
    next_active_heap_ = nullptr;
    Obj* cur = head_;
    while (cur) {
        Obj* nxt = cur->gc_next;
        destroy_obj(cur);
        cur = nxt;
    }
    head_ = nullptr;
    free_all_bump_blocks();
}

void Heap::add_permanent(SCM val) {
    permanent_roots_.push_back(val);
}


void Heap::compact_strings(bool aggressive) noexcept {
    if (no_gc_depth_ != 0) {
        std::fprintf(stderr, "FATAL [DisallowGC]: compact_strings triggered inside DisallowGC scope (depth=%u)\n",
                     no_gc_depth_);
        std::abort();
    }
    try {
    std::unordered_map<StringBuf*, std::vector<StringObj*>> multi_owners;
    string_pool_.for_each_live([&](Obj* o) {
        auto* s = static_cast<StringObj*>(o);
        if (!s->buf) return;
        size_t cap = s->buf->data.capacity();
        if (aggressive) {
            if (cap < 16) return;
        } else {
            if (cap <= 256 || s->len * 4 >= cap) return;
        }
        long uc = s->buf.use_count();
        if (uc == 1) {
            // In aggressive/zeal mode, force a fresh heap allocation (capacity >= 32)
            // so any dangling unpinned std::string_view across callbacks is immediately caught!
            std::string compact;
            if (aggressive && s->len < 32) compact.reserve(32);
            compact.assign(s->buf->data.data() + s->start, s->len);
            compact.swap(s->buf->data);
            s->start = 0;
            s->data_ptr = s->buf->data.data();
            size_t new_cap = s->buf->data.capacity();
            if (cap > new_cap) {
                size_t saved = cap - new_cap;
                live_bytes_ = (live_bytes_ > saved) ? (live_bytes_ - saved) : 0;
            }
        } else if (uc > 1) {
            multi_owners[s->buf.get()].push_back(s);
        }
    });
    for (auto& [buf, slices] : multi_owners) {
        if (slices.empty()) continue;
        if (slices.size() != static_cast<size_t>(slices[0]->buf.use_count())) continue;
        size_t min_start = slices[0]->start;
        size_t max_end = slices[0]->start + slices[0]->len;
        for (size_t i = 1; i < slices.size(); ++i) {
            if (slices[i]->start < min_start) min_start = slices[i]->start;
            size_t e = slices[i]->start + slices[i]->len;
            if (e > max_end) max_end = e;
        }
        size_t span = max_end - min_start;
        size_t cap = buf->data.capacity();
        if (aggressive || span * 4 < cap) {
            std::string compact;
            if (aggressive && span < 32) compact.reserve(32);
            compact.assign(buf->data.data() + min_start, span);
            compact.swap(buf->data);
            for (StringObj* sl : slices) {
                sl->start -= min_start;
                sl->data_ptr = buf->data.data() + sl->start;
            }
            size_t new_cap = buf->data.capacity();
            if (cap > new_cap) {
                size_t saved = cap - new_cap;
                live_bytes_ = (live_bytes_ > saved) ? (live_bytes_ - saved) : 0;
            }
        }
    }
    } catch (const std::bad_alloc&) {
        // Optional string compaction degrades gracefully under OOM.
    }
}

} // namespace guile
