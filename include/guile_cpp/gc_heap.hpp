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

// Unified Generational Garbage Collector & Heap:
//   - BumpArena: 128 KB aligned bump blocks shared by Bytecode, C++, & ARM64 JIT
//     (PairObj, RealObj, BoxObj, CompactClosure) with fast Minor GC + Immix hole recycling
//   - SlabPools + linked list head_ for other objects, unified under Major GC
//   - Handle / HandleScope / ScmRootVec / YoungAllocScope / OldAllocScope RAII guards

#include "guile_cpp/scm.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <new>
#include <type_traits>
#include <vector>

#if defined(__SANITIZE_ADDRESS__)
#  define GUILE_HAS_ASAN 1
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define GUILE_HAS_ASAN 1
#  endif
#endif
#ifdef GUILE_HAS_ASAN
#  include <sanitizer/asan_interface.h>
#  define GUILE_ASAN_POISON(addr, size)   ASAN_POISON_MEMORY_REGION((addr), (size))
#  define GUILE_ASAN_UNPOISON(addr, size) ASAN_UNPOISON_MEMORY_REGION((addr), (size))
#else
#  define GUILE_ASAN_POISON(addr, size)   ((void)0)
#  define GUILE_ASAN_UNPOISON(addr, size) ((void)0)
#endif

namespace guile {

class VM;
struct JitCluster;

// Geometric pre-reserve helper: avoids O(N^2) exact-size reallocation on libstdc++
// where std::vector::reserve(v.size() + 1) grows by 1 element per call!
template <typename Vec>
inline void reserve_one_more(Vec& vec) {
    if (vec.size() == vec.capacity()) {
        size_t cap = vec.capacity();
        vec.reserve(cap ? cap * 2 : 16);
    }
}

// Per-variable JIT dependency & code-pool GC hooks (src/jit/)
void jit_forget_variable(VariableObj* var) noexcept;
void jit_forget_symbol(SymbolObj* sym) noexcept;
void jit_invalidate_var(VariableObj* var) noexcept;
void jit_invalidate_sym(SymbolObj* sym) noexcept;
void jit_invalidate_all() noexcept;
bool jit_bc_is_valid(const BytecodeObj* bc) noexcept;
void jit_gc_begin_major() noexcept;
void jit_gc_mark_cluster(JitCluster* c) noexcept;
void jit_gc_mark_code_addr(uintptr_t addr) noexcept;
void jit_gc_mark_cluster_roots(const std::function<void(SCM)>& mark_cb) noexcept;
bool jit_gc_is_zombie_code_addr(uintptr_t addr) noexcept;
void jit_gc_sweep_zombies() noexcept;
void jit_code_pool_bounds(uintptr_t& lo, uintptr_t& hi) noexcept;

struct alignas(64) BumpBlock {
    static constexpr size_t BLOCK_SIZE    = 131072;         // 128 KB, 128 KB-aligned
    static constexpr size_t BLOCK_MASK    = ~(BLOCK_SIZE - 1);
    static constexpr size_t DATA_OFFSET   = 64;             // 1 cache-line header
    static constexpr size_t MIN_HOLE_SIZE = 256;            // Minimum recyclable hole

    static constexpr uint8_t GEN_YOUNG = 0;
    static constexpr uint8_t GEN_OLD   = 1;
    static constexpr uint8_t GEN_FREE  = 2;

    BumpBlock* next = nullptr;
    uint8_t*   cursor = nullptr;     // high-water mark of valid object/skip stream
    uint32_t   live_objs = 0;        // marked live objects during current GC
    uint32_t   live_bytes = 0;       // live bytes after last Major GC sweep
    uint8_t    gen = GEN_FREE;
    uint8_t    has_holes = 0;        // 1 if swept OLD block has recyclable Skip holes
    uint8_t    age = 0;              // minor GC survival count before tenuring to GEN_OLD
    uint8_t    has_jit_fast = 0;     // 1 if block may contain OBJ_FLAG_JIT_FAST CompactClosures
    uint8_t    pad_[4] = {};

    static inline BumpBlock* from_ptr(const void* p) noexcept {
        return reinterpret_cast<BumpBlock*>(reinterpret_cast<uintptr_t>(p) & BLOCK_MASK);
    }
    inline uint8_t* data_start() noexcept {
        return reinterpret_cast<uint8_t*>(this) + DATA_OFFSET;
    }
    inline uint8_t* data_end() noexcept {
        return reinterpret_cast<uint8_t*>(this) + BLOCK_SIZE;
    }
    inline void reset_for_alloc(uint8_t g) noexcept {
        cursor = data_start();
        live_objs = 0;
        live_bytes = 0;
        gen = g;
        has_holes = 0;
        age = 0;
        has_jit_fast = 0;
    }
};

static_assert(sizeof(BumpBlock) == BumpBlock::DATA_OFFSET);

struct BumpCursor {
    uint8_t* ptr = nullptr;
    uint8_t* end = nullptr;
};

static_assert(offsetof(BumpCursor, ptr) == 0);
static_assert(offsetof(BumpCursor, end) == 8);

struct JitGcFrame {
    const uint64_t* saved_regs = nullptr; // 23 regs: x0..x15, x19..x25
    uint32_t        live_mask = 0;
    uintptr_t       caller_fp = 0;
    uintptr_t       ext_fp = 0;
};

// Unified destroy hook trait shared across SlabPool::sweep(), SlabPool::~SlabPool(),
// and Heap::destroy_obj() so JIT side-table cleanup can never diverge across allocation paths.
template <typename T>
struct PoolDestroyHook {
    static inline void on_destroy(T*) noexcept {}
};
template <>
struct PoolDestroyHook<VariableObj> {
    static inline void on_destroy(VariableObj* slot) noexcept {
        if ((slot->extra & static_cast<uint32_t>(VarFlag::JitGuard)) != 0) {
            jit_forget_variable(slot);
        }
    }
};
template <>
struct PoolDestroyHook<SymbolObj> {
    static inline void on_destroy(SymbolObj* slot) noexcept {
        jit_forget_symbol(slot);
    }
};

template <typename T, size_t SlabCount>
class SlabPool {
public:
    struct Slab {
        alignas(T) uint8_t storage[sizeof(T) * SlabCount];
        Slab* next = nullptr;
    };
    struct Range {
        uintptr_t lo;
        uintptr_t hi;
    };

    SlabPool() = default;
    void clear(bool run_hooks) {
        for (Slab* s = slabs_; s; ) {
            for (size_t i = 0; i < SlabCount; ++i) {
                T* slot = reinterpret_cast<T*>(s->storage + i * sizeof(T));
                if ((slot->flags & OBJ_FLAG_FREE) == 0) {
                    if (run_hooks) PoolDestroyHook<T>::on_destroy(slot);
                    if constexpr (!std::is_trivially_destructible_v<T>) {
                        slot->~T();
                    }
                }
            }
            GUILE_ASAN_UNPOISON(s->storage, sizeof(s->storage));
            Slab* nxt = s->next;
            delete s;
            s = nxt;
        }
        slabs_ = nullptr;
        free_list_ = nullptr;
        ranges_.clear();
        min_addr_ = UINTPTR_MAX;
        max_addr_ = 0;
        live_ = 0;
    }

    ~SlabPool() { clear(true); }

    SlabPool(const SlabPool&) = delete;
    SlabPool& operator=(const SlabPool&) = delete;

    void grow() {
        if (ranges_.size() == ranges_.capacity()) {
            ranges_.reserve(std::max<size_t>(4, ranges_.capacity() * 2));
        }
        auto* s = new Slab();
        uintptr_t lo = reinterpret_cast<uintptr_t>(s->storage);
        uintptr_t hi = lo + sizeof(T) * SlabCount;
        for (size_t i = SlabCount; i > 0; --i) {
            T* slot = reinterpret_cast<T*>(s->storage + (i - 1) * sizeof(T));
            slot->gc_mark = 0;
            slot->flags = OBJ_FLAG_FREE;
            slot->gc_next = free_list_;
            free_list_ = slot;
            if constexpr (sizeof(T) > sizeof(Obj)) {
                GUILE_ASAN_POISON(reinterpret_cast<uint8_t*>(slot) + sizeof(Obj), sizeof(T) - sizeof(Obj));
            }
        }
        s->next = slabs_;
        slabs_ = s;
        if (lo < min_addr_) min_addr_ = lo;
        if (hi > max_addr_) max_addr_ = hi;
        auto it = std::lower_bound(ranges_.begin(), ranges_.end(), lo,
                                   [](const Range& r, uintptr_t v) { return r.lo < v; });
        ranges_.insert(it, Range{lo, hi});
    }

    template <typename... Args>
    inline T* alloc(Args&&... args) {
        if (!free_list_) [[unlikely]] grow();
        T* slot = free_list_;
        free_list_ = static_cast<T*>(slot->gc_next);
        if constexpr (sizeof(T) > sizeof(Obj)) {
            GUILE_ASAN_UNPOISON(reinterpret_cast<uint8_t*>(slot) + sizeof(Obj), sizeof(T) - sizeof(Obj));
        }
        try {
            new (slot) T(std::forward<Args>(args)...);
        } catch (...) {
            slot->gc_mark = 0;
            slot->flags = OBJ_FLAG_FREE;
            slot->gc_next = free_list_;
            free_list_ = slot;
            if constexpr (sizeof(T) > sizeof(Obj)) {
                GUILE_ASAN_POISON(reinterpret_cast<uint8_t*>(slot) + sizeof(Obj), sizeof(T) - sizeof(Obj));
            }
            throw;
        }
        ++live_;
        return slot;
    }

    inline bool contains_live(uintptr_t ptr) const noexcept {
        if (ptr < min_addr_ || ptr >= max_addr_) return false;
        size_t n = ranges_.size();
        if (n <= 8) {
            for (size_t i = 0; i < n; ++i) {
                const auto& r = ranges_[i];
                if (ptr < r.lo) return false;
                if (ptr < r.hi) {
                    if ((ptr - r.lo) % sizeof(T) != 0) return false;
                    auto* o = reinterpret_cast<const Obj*>(ptr);
                    return (o->flags & OBJ_FLAG_FREE) == 0;
                }
            }
            return false;
        }
        size_t lo = 0, hi = n;
        while (lo < hi) {
            size_t mid = lo + ((hi - lo) >> 1);
            if (ptr < ranges_[mid].lo) {
                hi = mid;
            } else if (ptr >= ranges_[mid].hi) {
                lo = mid + 1;
            } else {
                if ((ptr - ranges_[mid].lo) % sizeof(T) != 0) return false;
                auto* o = reinterpret_cast<const Obj*>(ptr);
                return (o->flags & OBJ_FLAG_FREE) == 0;
            }
        }
        return false;
    }

    size_t sweep() noexcept {
        size_t freed = 0;
        size_t empty_slabs = 0;
        for (Slab* s = slabs_; s; s = s->next) {
            uint8_t* base = s->storage;
            size_t slab_live = 0;
            for (size_t i = 0; i < SlabCount; ++i) {
                T* slot = reinterpret_cast<T*>(base + i * sizeof(T));
                if (slot->flags & OBJ_FLAG_FREE) continue;
                if (slot->gc_mark) {
                    slot->gc_mark = 0;
                    ++slab_live;
                } else {
                    PoolDestroyHook<T>::on_destroy(slot);
                    if constexpr (!std::is_trivially_destructible_v<T>) {
                        slot->~T();
                    }
                    slot->flags = OBJ_FLAG_FREE;
                    slot->gc_mark = 0;
                    slot->gc_next = free_list_;
                    free_list_ = slot;
                    if constexpr (sizeof(T) > sizeof(Obj)) {
                        GUILE_ASAN_POISON(reinterpret_cast<uint8_t*>(slot) + sizeof(Obj), sizeof(T) - sizeof(Obj));
                    }
                    --live_;
                    ++freed;
                }
            }
            if (slab_live == 0) ++empty_slabs;
        }
        // Return excess completely empty slabs back to OS (keep up to 2 warm slabs)
        constexpr size_t MAX_WARM_EMPTY_SLABS = 2;
        if (empty_slabs > MAX_WARM_EMPTY_SLABS) {
            size_t kept_empty = 0;
            bool removed_any = false;
            Slab** pp = &slabs_;
            while (*pp) {
                Slab* s = *pp;
                uint8_t* base = s->storage;
                bool any_live = false;
                for (size_t i = 0; i < SlabCount; ++i) {
                    T* slot = reinterpret_cast<T*>(base + i * sizeof(T));
                    if ((slot->flags & OBJ_FLAG_FREE) == 0) { any_live = true; break; }
                }
                if (!any_live && ++kept_empty > MAX_WARM_EMPTY_SLABS) {
                    *pp = s->next;
                    uintptr_t lo = reinterpret_cast<uintptr_t>(s->storage);
                    ranges_.erase(std::remove_if(ranges_.begin(), ranges_.end(),
                        [lo](const Range& r) { return r.lo == lo; }), ranges_.end());
                    GUILE_ASAN_UNPOISON(s->storage, sizeof(s->storage));
                    delete s;
                    removed_any = true;
                } else {
                    pp = &s->next;
                }
            }
            if (removed_any) {
                min_addr_ = ranges_.empty() ? UINTPTR_MAX : ranges_.front().lo;
                max_addr_ = ranges_.empty() ? 0 : ranges_.back().hi;
                free_list_ = nullptr;
                for (Slab* s = slabs_; s; s = s->next) {
                    uint8_t* base = s->storage;
                    for (size_t i = SlabCount; i > 0; --i) {
                        T* slot = reinterpret_cast<T*>(base + (i - 1) * sizeof(T));
                        if (slot->flags & OBJ_FLAG_FREE) {
                            slot->gc_next = free_list_;
                            free_list_ = slot;
                        }
                    }
                }
            }
        }
        return freed;
    }

    template <typename F>
    void for_each_live(F&& fn) const {
        for (Slab* s = slabs_; s; s = s->next) {
            uint8_t* base = s->storage;
            for (size_t i = 0; i < SlabCount; ++i) {
                T* slot = reinterpret_cast<T*>(base + i * sizeof(T));
                if ((slot->flags & OBJ_FLAG_FREE) == 0) {
                    fn(static_cast<Obj*>(slot));
                }
            }
        }
    }

    size_t live() const noexcept { return live_; }
    size_t slab_bytes() const noexcept { return ranges_.size() * sizeof(Slab); }

private:
    Slab* slabs_ = nullptr;
    T* free_list_ = nullptr;
    size_t live_ = 0;
    uintptr_t min_addr_ = UINTPTR_MAX;
    uintptr_t max_addr_ = 0;
    std::vector<Range> ranges_;
};

struct GcSkipStackRange {
    uintptr_t lo = 0;
    uintptr_t hi = 0;
    GcSkipStackRange* next = nullptr;
};

class Heap {
public:
    static constexpr size_t YOUNG_BLOCK_MIN = 24;  // 3 MB minimum young nursery before Minor GC
    static constexpr size_t YOUNG_BLOCK_MAX = 128; // 16 MB adaptive young nursery ceiling for large heaps

    Heap();
    ~Heap();

    void set_stack_base(void* base) noexcept { stack_base_ = base; }
    void* stack_base() const noexcept { return stack_base_; }

    BumpCursor* bump_cursor() noexcept { return &bump_; }
    uint8_t alloc_gen() const noexcept { return alloc_gen_; }

    static inline bool is_young_obj(const Obj* o) noexcept {
        return o && (o->flags & OBJ_FLAG_BUMP) != 0 &&
               BumpBlock::from_ptr(o)->gen == BumpBlock::GEN_YOUNG;
    }
    static inline bool is_young_scm(SCM x) noexcept {
        return x.is_heap() && is_young_obj(x.to_obj());
    }

    // Unified fast-path bump allocator for CompactClosure (used by Bytecode VM & C++)
    inline ClosureObj* alloc_compact_closure(SCM bc_scm, uint8_t arity_req, uint8_t nuv,
                                             void* jit_code, bool jit_fast) {
#ifndef NDEBUG
        assert_alloc_allowed("alloc_compact_closure");
#endif
        size_t sz = ClosureObj::compact_size_for(nuv);
        uint8_t* p = bump_.ptr;
        if (static_cast<size_t>(bump_.end - p) >= sz) [[likely]] {
            bump_.ptr = p + sz;
            auto* cl = reinterpret_cast<ClosureObj*>(p);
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
        return alloc_compact_closure_slow(bc_scm, arity_req, nuv, jit_code, jit_fast);
    }

    // Internal rehash-only pair cdr relink: avoids spurious self-obarray spine invalidation while
    // still preserving write barriers and checking PAIR_FLAG_MOD_USES_CELL.
    inline void rehash_pair_cdr(PairObj* p, SCM v) noexcept;

    // Batch bump-allocator fast paths for scm_reverse / scm_append2 / list_n_rooted (keeps bump_ & OBJ_FLAG_BUMP inside Heap)
    inline SCM try_list_n_fast(const SCM* elts, size_t n) noexcept {
        if (n == 0) return SCM_EOL;
        if (!bump_.ptr || static_cast<size_t>(bump_.end - bump_.ptr) < n * sizeof(PairObj)) {
            return SCM_UNDEFINED;
        }
#ifndef NDEBUG
        assert_alloc_allowed("Heap::try_list_n_fast");
#endif
        uint8_t* p = bump_.ptr;
        bump_.ptr = p + n * sizeof(PairObj);
        SCM res = SCM_EOL;
        for (size_t i = n; i > 0; --i) {
            auto* pair = reinterpret_cast<PairObj*>(p);
            new (pair) PairObj(elts[i - 1], res);
            pair->flags = OBJ_FLAG_BUMP;
            res = SCM::from_obj(pair);
            p += sizeof(PairObj);
        }
        return res;
    }

    inline SCM try_reverse_list_fast(SCM lst, size_t n) noexcept {
        if (!bump_.ptr || static_cast<size_t>(bump_.end - bump_.ptr) < n * sizeof(PairObj)) {
            return SCM_UNDEFINED;
        }
#ifndef NDEBUG
        assert_alloc_allowed("Heap::try_reverse_list_fast");
#endif
        uint8_t* p = bump_.ptr;
        bump_.ptr = p + n * sizeof(PairObj);
        SCM res = SCM_EOL;
        SCM cur = lst;
        for (size_t i = 0; i < n; ++i) {
            auto* pair = reinterpret_cast<PairObj*>(p);
            new (pair) PairObj(as_obj<PairObj>(cur)->car, res);
            pair->flags = OBJ_FLAG_BUMP;
            res = SCM::from_obj(pair);
            cur = as_obj<PairObj>(cur)->cdr;
            p += sizeof(PairObj);
        }
        return res;
    }

    inline bool try_reverse_chunk_fast(SCM& cur_io, SCM& res_io) noexcept {
        uint8_t* p = bump_.ptr;
        size_t avail = p ? (static_cast<size_t>(bump_.end - p) / sizeof(PairObj)) : 0;
        if (avail < 8) return false;
#ifndef NDEBUG
        assert_alloc_allowed("Heap::try_reverse_chunk_fast");
#endif
        SCM res = res_io;
        SCM cur = cur_io;
        size_t k = 0;
        while (k < avail && is_pair(cur)) {
            auto* pair = reinterpret_cast<PairObj*>(p);
            new (pair) PairObj(as_obj<PairObj>(cur)->car, res);
            pair->flags = OBJ_FLAG_BUMP;
            res = SCM::from_obj(pair);
            cur = as_obj<PairObj>(cur)->cdr;
            p += sizeof(PairObj);
            ++k;
        }
        bump_.ptr = p;
        res_io = res;
        cur_io = cur;
        return true;
    }

    inline SCM try_append2_fast(SCM a, size_t n, SCM b) noexcept {
        if (!bump_.ptr || static_cast<size_t>(bump_.end - bump_.ptr) < n * sizeof(PairObj)) {
            return SCM_UNDEFINED;
        }
#ifndef NDEBUG
        assert_alloc_allowed("Heap::try_append2_fast");
#endif
        uint8_t* p = bump_.ptr;
        bump_.ptr = p + n * sizeof(PairObj);
        SCM cur = a;
        auto* head = reinterpret_cast<PairObj*>(p);
        for (size_t i = 0; i < n; ++i) {
            auto* pair = reinterpret_cast<PairObj*>(p);
            SCM next_cdr = (i + 1 < n) ? SCM::from_obj(reinterpret_cast<PairObj*>(p + sizeof(PairObj))) : b;
            new (pair) PairObj(as_obj<PairObj>(cur)->car, next_cdr);
            pair->flags = OBJ_FLAG_BUMP;
            cur = as_obj<PairObj>(cur)->cdr;
            p += sizeof(PairObj);
        }
        return SCM::from_obj(head);
    }

    inline bool try_append_chunk_fast(SCM& cur_io, PairObj*& first_out, PairObj*& last_out) noexcept {
        uint8_t* p = bump_.ptr;
        size_t avail = p ? (static_cast<size_t>(bump_.end - p) / sizeof(PairObj)) : 0;
        if (avail < 8) return false;
#ifndef NDEBUG
        assert_alloc_allowed("Heap::try_append_chunk_fast");
#endif
        SCM cur = cur_io;
        auto* first = reinterpret_cast<PairObj*>(p);
        PairObj* prev = nullptr;
        size_t k = 0;
        while (k < avail && is_pair(cur)) {
            auto* pair = reinterpret_cast<PairObj*>(p);
            new (pair) PairObj(as_obj<PairObj>(cur)->car, SCM_EOL);
            pair->flags = OBJ_FLAG_BUMP;
            if (prev) prev->cdr.set_raw_init(SCM::from_obj(pair));
            prev = pair;
            cur = as_obj<PairObj>(cur)->cdr;
            p += sizeof(PairObj);
            ++k;
        }
        bump_.ptr = p;
        cur_io = cur;
        first_out = first;
        last_out = prev;
        return true;
    }

    template <typename T, typename... Args>
    inline T* alloc(Args&&... args) {
#ifndef NDEBUG
        assert_alloc_allowed("Heap::alloc");
#endif
        if constexpr (std::is_same_v<T, PairObj>) {
            uint8_t* p = bump_.ptr;
            if (static_cast<size_t>(bump_.end - p) >= sizeof(PairObj)) [[likely]] {
                bump_.ptr = p + sizeof(PairObj);
                auto* pair = reinterpret_cast<PairObj*>(p);
                new (pair) PairObj(std::forward<Args>(args)...);
                pair->flags = OBJ_FLAG_BUMP;
                return pair;
            }
            return alloc_pair_slow(std::forward<Args>(args)...);
        } else if constexpr (std::is_same_v<T, RealObj>) {
            uint8_t* p = bump_.ptr;
            if (static_cast<size_t>(bump_.end - p) >= sizeof(RealObj)) [[likely]] {
                bump_.ptr = p + sizeof(RealObj);
                auto* real = reinterpret_cast<RealObj*>(p);
                new (real) RealObj(std::forward<Args>(args)...);
                real->flags = OBJ_FLAG_BUMP;
                return real;
            }
            return alloc_real_slow(std::forward<Args>(args)...);
        } else if constexpr (std::is_same_v<T, BoxObj>) {
            uint8_t* p = bump_.ptr;
            if (static_cast<size_t>(bump_.end - p) >= sizeof(BoxObj)) [[likely]] {
                bump_.ptr = p + sizeof(BoxObj);
                auto* bx = reinterpret_cast<BoxObj*>(p);
                new (bx) BoxObj(std::forward<Args>(args)...);
                bx->flags = OBJ_FLAG_BUMP;
                return bx;
            }
            return alloc_box_slow(std::forward<Args>(args)...);
        } else {
            if (no_gc_depth_ != 0 && gc_verify_) [[unlikely]] {
                fail_no_gc_violation("Heap::alloc(non-bump)");
            }
            if (gc_enabled_ && !in_gc_) {
                if (should_collect()) [[unlikely]] {
                    gc_requested_ = true;
                    // Emergency cap: only collect mid-primitive if uncollected allocation exceeds 64MB
                    if (bytes_since_gc_ + bump_bytes_since_gc_ >= HARD_ALLOC_BYTES_CAP ||
                        alloc_since_gc_ >= gc_threshold_ * 2) {
                        collect();
                    }
                }
            }
            T* obj = nullptr;
            if constexpr (std::is_same_v<T, ClosureObj>) {
                obj = closure_pool_.alloc(std::forward<Args>(args)...);
            } else if constexpr (std::is_same_v<T, VariableObj>) {
                obj = var_pool_.alloc(std::forward<Args>(args)...);
            } else if constexpr (std::is_same_v<T, FractionObj>) {
                obj = frac_pool_.alloc(std::forward<Args>(args)...);
            } else if constexpr (std::is_same_v<T, BignumObj>) {
                obj = bignum_pool_.alloc(std::forward<Args>(args)...);
                if (obj->val.size() > BigInt::INLINE_CAP) {
                    bytes_since_gc_ += obj->val.size() * sizeof(uint64_t);
                }
            } else if constexpr (std::is_same_v<T, EvalClosureObj>) {
                obj = eval_closure_pool_.alloc(std::forward<Args>(args)...);
            } else if constexpr (std::is_same_v<T, DynWindObj>) {
                obj = dynwind_pool_.alloc(std::forward<Args>(args)...);
            } else if constexpr (std::is_same_v<T, ContinuationObj>) {
                obj = continuation_pool_.alloc(std::forward<Args>(args)...);
            } else if constexpr (std::is_same_v<T, StringObj>) {
                obj = string_pool_.alloc(std::forward<Args>(args)...);
                if (obj->buf && obj->start == 0 && obj->len == obj->buf->data.size()) {
                    bytes_since_gc_ += obj->buf->data.capacity();
                }
            } else if constexpr (std::is_same_v<T, SymbolObj>) {
                obj = symbol_pool_.alloc(std::forward<Args>(args)...);
            } else if constexpr (std::is_same_v<T, StructObj>) {
                obj = struct_pool_.alloc(std::forward<Args>(args)...);
            } else if constexpr (std::is_same_v<T, VectorObj>) {
                obj = vector_pool_.alloc(std::forward<Args>(args)...);
                bytes_since_gc_ += obj->elts.capacity() * sizeof(SCM);
            } else if constexpr (std::is_same_v<T, HashTableObj>) {
                reserve_one_more(weak_containers_);
                obj = hashtable_pool_.alloc(std::forward<Args>(args)...);
                bytes_since_gc_ += obj->buckets.capacity() * sizeof(SCM);
                if (obj->weak != WeakKind::None) weak_containers_.push_back(obj);
            } else {
                // Pre-reserve side tracking vectors BEFORE constructing/linking `obj` onto head_
                // so std::bad_alloc can never leave a live object unregistered in GC tracking!
                if constexpr (std::is_same_v<T, WeakVectorObj> || std::is_same_v<T, EnvironmentObj>) {
                    reserve_one_more(weak_containers_);
                } else if constexpr (std::is_same_v<T, GuardianObj>) {
                    reserve_one_more(guardians_);
                } else if constexpr (std::is_same_v<T, PortObj>) {
                    reserve_one_more(ports_);
                } else if constexpr (std::is_same_v<T, FluidObj>) {
                    reserve_one_more(fluids_);
                } else if constexpr (std::is_same_v<T, DynamicStateObj>) {
                    reserve_one_more(dyn_states_);
                }
                obj = new T(std::forward<Args>(args)...);
                obj->gc_next = head_;
                head_ = obj;
                if constexpr (std::is_same_v<T, UniformVectorObj>) {
                    bytes_since_gc_ += obj->bytes.capacity();
                } else if constexpr (std::is_same_v<T, BitVectorObj>) {
                    bytes_since_gc_ += obj->words.capacity() * sizeof(uint64_t);
                } else if constexpr (std::is_same_v<T, WeakVectorObj>) {
                    bytes_since_gc_ += obj->elts.capacity() * sizeof(SCM);
                    weak_containers_.push_back(obj);
                } else if constexpr (std::is_same_v<T, EnvironmentObj>) {
                    weak_containers_.push_back(obj);
                } else if constexpr (std::is_same_v<T, GuardianObj>) {
                    guardians_.push_back(obj);
                } else if constexpr (std::is_same_v<T, PortObj>) {
                    ports_.push_back(obj);
                } else if constexpr (std::is_same_v<T, FluidObj>) {
                    fluids_.push_back(obj);
                } else if constexpr (std::is_same_v<T, DynamicStateObj>) {
                    dyn_states_.push_back(obj);
                }
            }
            ++live_count_;
            ++alloc_since_gc_;
            ++total_allocated_;
            bytes_since_gc_ += sizeof(T);
            // Auto-remember newly allocated old-gen containers while young generation is active!
            if constexpr (!std::is_same_v<T, BignumObj> && !std::is_same_v<T, StringObj> &&
                          !std::is_same_v<T, SymbolObj> && !std::is_same_v<T, ComplexObj> &&
                          !std::is_same_v<T, RandomStateObj> && !std::is_same_v<T, RegexpObj> &&
                          !std::is_same_v<T, DirObj> && !std::is_same_v<T, UniformVectorObj> &&
                          !std::is_same_v<T, BitVectorObj> && !std::is_same_v<T, CharSetObj> &&
                          !std::is_same_v<T, CondVarObj> && !std::is_same_v<T, DynamicLibObj>) {
                if (alloc_gen_ == BumpBlock::GEN_YOUNG) {
                    remember_obj(obj);
                }
            }
            return obj;
        }
    }

    template <typename T, typename... Args>
    inline SCM alloc_scm(Args&&... args) {
        return SCM::from_obj(alloc<T>(std::forward<Args>(args)...));
    }

    // Safely move a rooted ScmRootVec into a freshly allocated VectorObj (keeps elements rooted across GC!).
    inline SCM alloc_vector(struct ScmRootVec& rv);

    // Generational write barrier (records OLD owner pointing to YOUNG bump object)
    inline void remember_obj(Obj* owner) noexcept {
        if (!owner || (owner->flags & OBJ_FLAG_REMEMBERED)) return;
        if ((owner->flags & OBJ_FLAG_BUMP) && BumpBlock::from_ptr(owner)->gen == BumpBlock::GEN_YOUNG) return;
        owner->flags |= OBJ_FLAG_REMEMBERED;
        try {
            remembered_set_.push_back(owner);
        } catch (...) {
            owner->flags &= ~OBJ_FLAG_REMEMBERED;
            remembered_set_overflow_ = true;
        }
    }
    inline void write_barrier(Obj* owner, SCM val) noexcept {
        if (!val.is_heap()) return;
        Obj* child = val.to_obj();
        if ((child->flags & OBJ_FLAG_BUMP) &&
            BumpBlock::from_ptr(child)->gen == BumpBlock::GEN_YOUNG) {
            remember_obj(owner);
        }
    }

    // Unified slow-path refill called directly from ARM64 JIT trampoline!
    void jit_bump_refill(uint8_t* cur_ptr, const uint64_t* saved_regs, uint32_t live_mask,
                         uintptr_t caller_fp, uintptr_t ext_fp) noexcept;

    // Invalidate OBJ_FLAG_JIT_FAST on all live CompactClosures after jit_epoch change
    void invalidate_jit_closures() noexcept;
    inline void mark_jit_fast_closure(Obj* cl) noexcept {
        if (cl && (cl->flags & OBJ_FLAG_BUMP)) {
            BumpBlock::from_ptr(cl)->has_jit_fast = 1;
            any_jit_fast_closures_ = true;
        }
    }
    inline void mark_cur_block_jit_fast() noexcept {
        if (cur_block_) cur_block_->has_jit_fast = 1;
        any_jit_fast_closures_ = true;
    }

    void add_permanent(SCM val);

    const GcSkipStackRange* top_skip_stack_range() const noexcept {
        return skip_stack_ranges_;
    }

    size_t handle_stack_size() const noexcept { return handle_stack_.size(); }

    void set_verify(bool v) noexcept { gc_verify_ = v; }
    bool is_verify() const noexcept { return gc_verify_; }
    void set_stress(bool s) noexcept { gc_stress_ = s; }
    bool is_stress() const noexcept { return gc_stress_; }
    void set_zeal(bool z) noexcept {
        gc_zeal_ = z;
        if (z) gc_verify_ = true;
    }
    bool is_zeal() const noexcept { return gc_zeal_; }
    uint32_t no_gc_depth() const noexcept { return no_gc_depth_; }
    [[noreturn]] void fail_no_gc_violation(const char* site) const noexcept;
    inline void assert_alloc_allowed(const char* site) const noexcept {
        if (no_gc_depth_ != 0) [[unlikely]] {
            fail_no_gc_violation(site);
        }
    }

private:
    friend struct Handle;
    friend struct HandleScope;
    friend struct YoungAllocScope;
    friend struct OldAllocScope;
    friend struct ScmRootSpan;
    friend struct ScmRootVec;
    friend struct ScopedSkipStackRange;
    friend class DisallowGC;
    friend void gc_register_exc_root(GcRootSpan* sp, Heap* preferred_heap) noexcept;
    friend void gc_unlink_exc_root(GcRootSpan* sp) noexcept;
    friend inline void set_car_raw(SCM x, SCM v) noexcept;
    friend inline void set_cdr_raw(SCM x, SCM v) noexcept;

    // Low-level pair mutators sealed private so callers MUST go through set_car_raw/set_cdr_raw
    // and can never bypass PairObj::extra module/obarray invalidation!
    inline void set_pair_car(PairObj* p, SCM v) noexcept {
        p->car.set_raw_init(v);
        if (is_young_scm(v)) [[unlikely]] remember_obj(p);
    }
    inline void set_pair_cdr(PairObj* p, SCM v) noexcept {
        p->cdr.set_raw_init(v);
        if (is_young_scm(v)) [[unlikely]] remember_obj(p);
    }

    // Low-level RAII-only lifecycle primitives (sealed private so callers cannot leak/skip unwind):
    uint8_t enter_young_alloc() noexcept;
    void leave_young_alloc(uint8_t prev_gen) noexcept;
    void tenure_young_blocks() noexcept;

    void push_root_span(GcRootSpan* span) noexcept {
        span->prev = nullptr;
        span->next = root_spans_;
        span->owner_heap = this;
        if (root_spans_) root_spans_->prev = span;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
        root_spans_ = span;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
    }
    void unlink_root_span(GcRootSpan* span) noexcept {
        if (!span) return;
        if (span->prev) span->prev->next = span->next;
        else if (root_spans_ == span) root_spans_ = span->next;
        if (span->next) span->next->prev = span->prev;
        span->prev = nullptr;
        span->next = nullptr;
        span->owner_heap = nullptr;
    }

    size_t push_handle(SCM v) {
        size_t idx = handle_stack_.size();
        handle_stack_.push_back(v);
        return idx;
    }
    void restore_handle_stack(size_t mark) noexcept {
        assert(mark <= handle_stack_.size());
        handle_stack_.resize(mark);
    }

    void enter_no_gc() noexcept { ++no_gc_depth_; }
    void leave_no_gc() noexcept { assert(no_gc_depth_ > 0); --no_gc_depth_; }

    void push_skip_stack_range(GcSkipStackRange* r) noexcept {
        r->next = skip_stack_ranges_;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
        skip_stack_ranges_ = r;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
    }
    void pop_skip_stack_range(GcSkipStackRange* r) noexcept {
        for (GcSkipStackRange** pp = &skip_stack_ranges_; *pp; pp = &(*pp)->next) {
            if (*pp == r) {
                *pp = r->next;
                r->next = nullptr;
                break;
            }
        }
    }
    SCM& handle_at(size_t idx) noexcept {
        assert(idx < handle_stack_.size());
        return handle_stack_[idx];
    }

public:
    size_t young_block_limit() const noexcept {
        if (gc_zeal_) return 1u;
        size_t scaled = (old_block_count_ + recyclable_block_count_) / 2;
        if (scaled < YOUNG_BLOCK_MIN) return YOUNG_BLOCK_MIN;
        if (scaled > YOUNG_BLOCK_MAX) return YOUNG_BLOCK_MAX;
        return scaled;
    }
    void set_growth(double g) noexcept { if (g > 0.0) gc_growth_ = g; }
    double growth() const noexcept { return gc_growth_; }
    void verify_old_to_young_barriers() noexcept;
    void compact_strings(bool aggressive = false) noexcept;

    static constexpr size_t HARD_ALLOC_BYTES_CAP = 64ULL << 20; // 64 MB emergency cap inside a single primitive

    inline bool should_collect() const noexcept {
        size_t cur_bytes = bytes_since_gc_ + bump_bytes_since_gc_;
        size_t byte_limit = std::max(min_heap_bytes_, static_cast<size_t>(static_cast<double>(live_bytes_) * gc_growth_));
        return cur_bytes >= byte_limit || alloc_since_gc_ >= gc_threshold_;
    }
    inline bool has_pending_gc() const noexcept {
        return gc_requested_ ||
               ((gc_stress_ || gc_zeal_) && (alloc_since_gc_ >= 32 || bytes_since_gc_ >= 2048 || bump_bytes_since_gc_ >= 2048));
    }
    inline void safepoint() noexcept {
        if (gc_enabled_ && !in_gc_ && has_pending_gc()) [[unlikely]] {
            assert_alloc_allowed("Heap::safepoint");
            collect();
        }
    }
    inline void charge_bytes(size_t delta) noexcept {
        bytes_since_gc_ += delta;
        if (gc_enabled_ && !in_gc_ && should_collect()) [[unlikely]] {
            gc_requested_ = true;
        }
    }
    inline void uncharge_bytes(size_t delta) noexcept {
        bytes_since_gc_ = (bytes_since_gc_ > delta) ? (bytes_since_gc_ - delta) : 0;
    }

    void collect() noexcept;
    void collect_major_from_scan_lo(const uintptr_t* scan_lo) noexcept;
    void run_pending_finalizers(bool run_smobs = true) noexcept;
    bool has_pending_finalizers() const noexcept { return !pending_finalizers_.empty(); }
    void shutdown(VM* owner = nullptr);
    void set_enabled(bool e) noexcept { gc_enabled_ = e; }
    bool is_enabled() const noexcept { return gc_enabled_; }
    void set_owner_vm(VM* owner) noexcept { owner_vm_ = owner; }
    VM* owner_vm_ptr() const noexcept { return owner_vm_; }
    VM& owner_vm() const noexcept;
    size_t live_bytes() const noexcept { return live_bytes_; }
    // Fast bump-allocated CompactStruct for plain SRFI-9 records (count <= 8, all 'p' fields, no tail/GOOPS/module)
    inline StructObj* alloc_compact_struct(SCM vtable, size_t nfields,
                                           const SCM* init_args, size_t n_inits) {
#ifndef NDEBUG
        assert_alloc_allowed("alloc_compact_struct");
#endif
        assert(nfields <= InlineStructSlots::INLINE_CAP);
        size_t sz = StructObj::compact_size_for(nfields);
        uint8_t* p = bump_.ptr;
        if (static_cast<size_t>(bump_.end - p) >= sz) [[likely]] {
            bump_.ptr = p + sz;
            auto* st = reinterpret_cast<StructObj*>(p);
            st->gc_next = nullptr;
            st->tag = ObjTag::Struct;
            st->gc_mark = 0;
            st->flags = OBJ_FLAG_BUMP;
            st->extra = 0;
            st->vtable.set_raw_init(vtable);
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
                SCM v = (i < n_inits) ? init_args[i] : SCM_BOOL_F;
                st->slots.inline_[i] = v.bits;
                if (need_wb) write_barrier(st, v);
            }
            if (need_wb) write_barrier(st, vtable);
            return st;
        }
        return alloc_compact_struct_slow(vtable, nfields, init_args, n_inits);
    }

    template <typename Fn>
    void for_each_live_struct(Fn&& fn) {
        struct_pool_.for_each_live([&](Obj* o) {
            fn(static_cast<StructObj*>(o));
        });
    }

    size_t heap_bytes() const noexcept {
        size_t slab_b = closure_pool_.slab_bytes() + var_pool_.slab_bytes() +
                        frac_pool_.slab_bytes() + bignum_pool_.slab_bytes() +
                        eval_closure_pool_.slab_bytes() + dynwind_pool_.slab_bytes() +
                        continuation_pool_.slab_bytes() + string_pool_.slab_bytes() +
                        symbol_pool_.slab_bytes() + struct_pool_.slab_bytes() +
                        vector_pool_.slab_bytes() + hashtable_pool_.slab_bytes();
        size_t bump_b = bump_block_bases_.size() * BumpBlock::BLOCK_SIZE;
        return slab_b + bump_b + live_bytes_;
    }

    size_t live_count() const noexcept {
        size_t cur_used = (bump_.ptr && cur_hole_start_ && bump_.ptr > cur_hole_start_)
                        ? static_cast<size_t>(bump_.ptr - cur_hole_start_) : 0;
        return live_count_ + live_bump_objs_ + ((bump_bytes_since_gc_ + cur_used) >> 5);
    }
    size_t total_allocated() const noexcept {
        size_t cur_used = (bump_.ptr && cur_hole_start_ && bump_.ptr > cur_hole_start_)
                        ? static_cast<size_t>(bump_.ptr - cur_hole_start_) : 0;
        return total_allocated_ + ((total_bump_bytes_ + cur_used) >> 5);
    }
    size_t gc_times() const noexcept { return gc_times_; }
    size_t minor_gc_times() const noexcept { return minor_gc_times_; }
    double gc_time_sec() const noexcept { return gc_time_sec_; }
    size_t gc_threshold() const noexcept { return gc_threshold_; }
    void set_min_gc_threshold(size_t n) noexcept {
        min_gc_threshold_ = n;
        if (gc_threshold_ < n) gc_threshold_ = n;
    }
    void set_initial_gc_threshold(size_t n) noexcept {
        if (gc_times_ == 0 && gc_threshold_ < n) gc_threshold_ = n;
    }

    void count_bump_live(size_t& pairs, size_t& closures, size_t& reals,
                         size_t& structs, size_t& boxes) noexcept;
    size_t closure_live() const noexcept { return closure_pool_.live(); }
    size_t var_live() const noexcept { return var_pool_.live(); }
    size_t eval_closure_live() const noexcept { return eval_closure_pool_.live(); }
    size_t string_live() const noexcept { return string_pool_.live(); }
    size_t symbol_live() const noexcept { return symbol_pool_.live(); }
    size_t struct_live() const noexcept { return struct_pool_.live(); }
    size_t vector_live() const noexcept { return vector_pool_.live(); }
    size_t hashtable_live() const noexcept { return hashtable_pool_.live(); }
    size_t bignum_live() const noexcept { return bignum_pool_.live(); }
    size_t frac_live() const noexcept { return frac_pool_.live(); }
    size_t dynwind_live() const noexcept { return dynwind_pool_.live(); }
    size_t continuation_live() const noexcept { return continuation_pool_.live(); }

    // For iterating non-slab live objects (ports, structs, hash tables, etc.)
    Obj* all_objects() const noexcept { return head_; }
    const std::vector<PortObj*>& open_ports() const noexcept { return ports_; }

    // Custom mark callback for VM internal tables
    std::function<void(std::function<void(SCM)>&)> vm_marker;
    std::function<void()> after_gc_callback;

private:
    PairObj* alloc_pair_slow(SCM a, SCM d);
    RealObj* alloc_real_slow(double v);
    BoxObj* alloc_box_slow(SCM v = SCM_UNDEFINED);
    ClosureObj* alloc_compact_closure_slow(SCM bc_scm, uint8_t arity_req, uint8_t nuv,
                                           void* jit_code, bool jit_fast);
    StructObj* alloc_compact_struct_slow(SCM vtable, size_t nfields,
                                         const SCM* init_args, size_t n_inits);
    BumpBlock* allocate_new_bump_block() noexcept;
    void free_all_bump_blocks() noexcept;
    void flush_cur_block(bool keep_if_not_full = false) noexcept;
    bool find_next_hole(BumpBlock* blk, uint8_t* start, size_t min_bytes,
                        uint8_t*& out_lo, uint8_t*& out_hi) noexcept;
    void bump_refill_slow(size_t need_bytes, const JitGcFrame* jit_frame);

    BumpBlock* find_bump_block(uintptr_t w) const noexcept;
    bool blk_contains_exact_obj(BumpBlock* blk, uintptr_t w) const noexcept;

    void collect_minor(const JitGcFrame* jit_frame) noexcept;
    void collect_minor_impl(const JitGcFrame* jit_frame, const uintptr_t* scan_lo,
                            const uintptr_t* regs_lo, const uintptr_t* regs_hi) noexcept;
    void collect_major(const JitGcFrame* jit_frame) noexcept;
    void collect_major_impl(const JitGcFrame* jit_frame, const uintptr_t* scan_lo,
                            const uintptr_t* regs_lo, const uintptr_t* regs_hi) noexcept;
    void sweep_bump_arena() noexcept;

    void mark_scm(SCM x, std::vector<Obj*>& worklist) noexcept;
    void trace_obj(Obj* obj, std::vector<Obj*>& worklist) noexcept;
    void drain_worklist(std::vector<Obj*>& worklist) noexcept;
    void process_guardians(std::vector<Obj*>& worklist) noexcept;
    void recycle_dead_fluids() noexcept;
    void clear_weak_refs() noexcept;
    void sweep() noexcept;
    static void destroy_obj(Obj* cur) noexcept;

    // Unified BumpArena state (bump_ accessed directly by JIT via bump_cursor()!)
    BumpCursor bump_;
    uint8_t* cur_hole_start_ = nullptr;
    BumpBlock* cur_block_ = nullptr;
    BumpBlock* young_blocks_ = nullptr;
    BumpBlock* old_blocks_ = nullptr;
    BumpBlock* recyclable_blocks_ = nullptr;
    BumpBlock* free_blocks_ = nullptr;
    size_t young_block_count_ = 0;
    size_t old_block_count_ = 0;
    size_t recyclable_block_count_ = 0;
    size_t free_block_count_ = 0;
    size_t major_block_threshold_ = 1024; // 1024 * 128 KB = 128 MB old bump blocks before Major GC
    uint8_t alloc_gen_ = BumpBlock::GEN_OLD;

    uintptr_t min_bump_addr_ = UINTPTR_MAX;
    uintptr_t max_bump_addr_ = 0;
    std::vector<uintptr_t> bump_block_bases_; // sorted 128KB-aligned bases of all allocated BumpBlocks
    std::vector<Obj*> remembered_set_;        // OLD objects potentially referencing YOUNG bump objects
    std::vector<Obj*> minor_worklist_;
    std::vector<Obj*> minor_marked_;
    // Per-GC lazy cache of exact object-start bitmaps (2 KB per visited BumpBlock)
    static constexpr size_t BLK_BITMAP_WORDS = (BumpBlock::BLOCK_SIZE / 8) / 64;
    mutable std::vector<std::array<uint64_t, BLK_BITMAP_WORDS>> blk_obj_bitmaps_;
    mutable std::unordered_map<const BumpBlock*, uint32_t> blk_obj_bitmap_idx_;

    size_t live_bump_objs_ = 0;
    size_t bump_bytes_since_gc_ = 0;
    size_t total_bump_bytes_ = 0;

    VM* owner_vm_ = nullptr;
    Obj* head_ = nullptr;
    SlabPool<ClosureObj, 1024> closure_pool_;
    SlabPool<VariableObj, 1024> var_pool_;
    SlabPool<FractionObj, 1024> frac_pool_;
    SlabPool<BignumObj, 1024> bignum_pool_;
    SlabPool<EvalClosureObj, 256> eval_closure_pool_;
    SlabPool<DynWindObj, 2048> dynwind_pool_;
    SlabPool<ContinuationObj, 1024> continuation_pool_;
    SlabPool<StringObj, 2048> string_pool_;
    SlabPool<SymbolObj, 1024> symbol_pool_;
    SlabPool<StructObj, 2048> struct_pool_;
    SlabPool<VectorObj, 2048> vector_pool_;
    SlabPool<HashTableObj, 512> hashtable_pool_;

    std::vector<uintptr_t> non_slab_ptrs_;
    std::vector<Obj*> weak_containers_;
    std::vector<GuardianObj*> guardians_;
    std::vector<PortObj*> ports_;
    std::vector<FluidObj*> fluids_;
    std::vector<DynamicStateObj*> dyn_states_;
    std::vector<SCM> permanent_roots_;
    std::vector<SCM> handle_stack_;
    std::vector<Obj*> pending_finalizers_;
    GcRootSpan* root_spans_ = nullptr;
    GcSkipStackRange* skip_stack_ranges_ = nullptr;
    void* stack_base_ = nullptr;
    Heap* prev_active_heap_ = nullptr;
    Heap* next_active_heap_ = nullptr;

    size_t live_count_ = 0;
    size_t alloc_since_gc_ = 0;
    size_t bytes_since_gc_ = 0;
    size_t live_bytes_ = 0;
    size_t min_heap_bytes_ = 128ULL << 20; // 128 MB minimum byte budget before byte-paced GC
    size_t total_allocated_ = 0;
    size_t min_gc_threshold_ = 524288;
    size_t gc_threshold_ = 524288;
    size_t gc_times_ = 0;
    size_t minor_gc_times_ = 0;
    uint32_t mark_epoch_ = 0;
    double gc_time_sec_ = 0.0;
    double gc_growth_ = 4.0;
    bool gc_enabled_ = true;
    bool in_gc_ = false;
    bool gc_requested_ = false;
    bool running_finalizers_ = false;
    bool gc_verify_ = false;
    bool gc_stress_ = false;
    bool gc_zeal_ = false;
    uint32_t zeal_refill_count_ = 0;
    uint32_t no_gc_depth_ = 0;
    bool any_jit_fast_closures_ = false;
    bool remembered_set_overflow_ = false;
    bool mark_overflow_ = false;
};

struct Handle {
    Heap* heap;
    size_t index;
    SCM get() const noexcept { return heap->handle_at(index); }
    void set(SCM v) noexcept { heap->handle_at(index) = v; }
    operator SCM() const noexcept { return get(); }
};

// Strongly-typed immediate SCM wrapper (cannot hold a heap pointer!).
struct ImmScm {
    SCM val;
    constexpr explicit ImmScm(SCM v) noexcept : val(v) {}
    constexpr SCM get() const noexcept { return val; }
};

inline constexpr ImmScm SCM_EOL_R{SCM_EOL};
inline constexpr ImmScm SCM_BOOL_F_R{SCM_BOOL_F};
inline constexpr ImmScm SCM_BOOL_T_R{SCM_BOOL_T};
inline constexpr ImmScm SCM_UNSPECIFIED_R{SCM_UNSPECIFIED};
inline constexpr ImmScm SCM_UNDEFINED_R{SCM_UNDEFINED};
inline constexpr ImmScm SCM_EOF_R{SCM_EOF};

inline ImmScm imm_fixnum(int64_t n) noexcept { return ImmScm{SCM::from_fixnum(n)}; }
inline ImmScm imm_char(uint32_t c) noexcept { return ImmScm{SCM::from_char(c)}; }
inline ImmScm imm_bool(bool b) noexcept { return ImmScm{SCM::from_bool(b)}; }
inline ImmScm imm_scm(SCM v) noexcept {
    assert(!v.is_heap() && "imm_scm() requires an immediate SCM, not a heap pointer");
    return ImmScm{v};
}

// Compile-time GC-root proof token for allocating/mutating APIs (cons, list*, set_car, set_cdr).
// Bare SCM construction is DELETED (= delete) so unrooted heap values & C++ argument-order
// GC hazards fail to compile.
class RootedScm {
public:
    RootedScm(const Handle& h) noexcept : val_(h.get()) {}
    constexpr RootedScm(ImmScm imm) noexcept : val_(imm.val) {}
    RootedScm(SCM) = delete;

    // Explicit audited escape hatch ONLY for values already rooted in a ScmRootSpan,
    // ScmRootVec, Bytecode VM stack, or permanent VM root (never pass a fresh allocation!).
    static inline RootedScm from_rooted(SCM v) noexcept {
        return RootedScm(v, CheckedTag{});
    }

    constexpr SCM get() const noexcept { return val_; }

private:
    struct CheckedTag {};
    constexpr RootedScm(SCM v, CheckedTag) noexcept : val_(v) {}
    SCM val_;
};

struct HandleScope {
    Heap& heap;
    size_t saved_mark;
    explicit HandleScope(Heap& h) noexcept : heap(h), saved_mark(h.handle_stack_size()) {}
    ~HandleScope() noexcept { heap.restore_handle_stack(saved_mark); }
    HandleScope(const HandleScope&) = delete;
    HandleScope& operator=(const HandleScope&) = delete;
    HandleScope(HandleScope&&) = delete;
    HandleScope& operator=(HandleScope&&) = delete;
    Handle create(SCM v) { return Handle{&heap, heap.push_handle(v)}; }
};

struct YoungAllocScope {
    Heap& heap;
    uint8_t prev_gen;
    explicit YoungAllocScope(Heap& h) noexcept : heap(h), prev_gen(h.enter_young_alloc()) {}
    ~YoungAllocScope() noexcept { heap.leave_young_alloc(prev_gen); }
    YoungAllocScope(const YoungAllocScope&) = delete;
    YoungAllocScope& operator=(const YoungAllocScope&) = delete;
    YoungAllocScope(YoungAllocScope&&) = delete;
    YoungAllocScope& operator=(YoungAllocScope&&) = delete;
};

struct OldAllocScope {
    Heap& heap;
    uint8_t prev_gen;
    explicit OldAllocScope(Heap& h) noexcept : heap(h), prev_gen(h.alloc_gen()) {
        if (prev_gen == BumpBlock::GEN_YOUNG) heap.tenure_young_blocks();
    }
    ~OldAllocScope() noexcept {
        if (prev_gen == BumpBlock::GEN_YOUNG) (void)heap.enter_young_alloc();
    }
    OldAllocScope(const OldAllocScope&) = delete;
    OldAllocScope& operator=(const OldAllocScope&) = delete;
    OldAllocScope(OldAllocScope&&) = delete;
    OldAllocScope& operator=(OldAllocScope&&) = delete;
};

// Move-disabled RAII guard for Heap::skip_stack_ranges_ (prevents dangling stack nodes on throw).
struct ScopedSkipStackRange {
    Heap* heap = nullptr;
    GcSkipStackRange range{};
    bool active = false;

    ScopedSkipStackRange() noexcept = default;
    ScopedSkipStackRange(Heap& h, uintptr_t lo, uintptr_t hi) noexcept { activate(h, lo, hi); }
    void activate(Heap& h, uintptr_t lo, uintptr_t hi) noexcept {
        assert(!active);
        heap = &h;
        range.lo = lo;
        range.hi = hi;
        range.next = nullptr;
        heap->push_skip_stack_range(&range);
        active = true;
    }
    void deactivate() noexcept {
        if (active && heap) {
            heap->pop_skip_stack_range(&range);
            active = false;
        }
    }
    ~ScopedSkipStackRange() noexcept { deactivate(); }
    ScopedSkipStackRange(const ScopedSkipStackRange&) = delete;
    ScopedSkipStackRange& operator=(const ScopedSkipStackRange&) = delete;
};

// RAII guard to root a std::vector<SCM> across GC (non-copyable, non-movable, intrusive list).
// `vec_` is strictly private so callers can NEVER mutate or reallocate without syncing `span_`.
struct ScmRootVec {
private:
    friend class Heap;
    std::vector<SCM> vec_;
    GcRootSpan span_{};
    Heap* heap_ = nullptr;

    void sync() noexcept {
        span_.data = vec_.data();
        span_.count = vec_.size();
    }

public:
    explicit ScmRootVec(Heap& h, size_t reserve_n = 0) : heap_(&h) {
        if (reserve_n) vec_.reserve(reserve_n);
        sync();
        heap_->push_root_span(&span_);
    }
    ~ScmRootVec() {
        if (span_.owner_heap) span_.owner_heap->unlink_root_span(&span_);
    }
    ScmRootVec(const ScmRootVec&) = delete;
    ScmRootVec& operator=(const ScmRootVec&) = delete;
    ScmRootVec(ScmRootVec&&) = delete;
    ScmRootVec& operator=(ScmRootVec&&) = delete;

    void reserve(size_t n) {
        vec_.reserve(n);
        sync();
    }
    void push_back(SCM x) {
        vec_.push_back(x);
        sync();
    }
    void pop_back() {
        vec_.pop_back();
        sync();
    }
    void resize(size_t n, SCM fill = SCM_BOOL_F) {
        vec_.resize(n, fill);
        sync();
    }
    void assign(const std::vector<SCM>& src) {
        std::vector<SCM> tmp(src);
        vec_.swap(tmp);
        sync();
    }
    template <typename It>
    void assign(It first, It last) {
        std::vector<SCM> tmp(first, last);
        vec_.swap(tmp);
        sync();
    }
    void assign(std::initializer_list<SCM> il) {
        std::vector<SCM> tmp(il);
        vec_.swap(tmp);
        sync();
    }
    void take_from(std::vector<SCM>&& src) noexcept {
        vec_ = std::move(src);
        sync();
    }
    std::vector<SCM> take_out() noexcept {
        std::vector<SCM> out = std::move(vec_);
        vec_.clear();
        sync();
        return out;
    }
    void swap_with(std::vector<SCM>& other) noexcept {
        vec_.swap(other);
        sync();
    }
    template <typename It>
    void insert(std::vector<SCM>::const_iterator pos, It first, It last) {
        struct SyncGuard {
            ScmRootVec* self;
            ~SyncGuard() noexcept { self->sync(); }
        } sg{this};
        vec_.insert(pos, first, last);
    }
    void erase(std::vector<SCM>::const_iterator pos) {
        vec_.erase(pos);
        sync();
    }
    void erase(std::vector<SCM>::const_iterator first, std::vector<SCM>::const_iterator last) {
        vec_.erase(first, last);
        sync();
    }
    void clear() {
        vec_.clear();
        sync();
    }

    SCM& operator[](size_t i) { return vec_[i]; }
    const SCM& operator[](size_t i) const { return vec_[i]; }
    SCM& back() { return vec_.back(); }
    const SCM& back() const { return vec_.back(); }
    RootedScm rooted(size_t i) const noexcept { return RootedScm::from_rooted(vec_[i]); }
    size_t size() const noexcept { return vec_.size(); }
    bool empty() const noexcept { return vec_.empty(); }
    SCM* data() noexcept { return vec_.data(); }
    const SCM* data() const noexcept { return vec_.data(); }
    auto begin() noexcept { return vec_.begin(); }
    auto end() noexcept { return vec_.end(); }
    auto begin() const noexcept { return vec_.begin(); }
    auto end() const noexcept { return vec_.end(); }
    const std::vector<SCM>& as_vector() const noexcept { return vec_; }
};

inline SCM Heap::alloc_vector(ScmRootVec& rv) {
    // Allocate VectorObj (possibly triggering GC while `rv` is STILL rooted!), then transfer buffer & sync.
    // Note: alloc<VectorObj> already auto-remembers `vo` when alloc_gen_ == GEN_YOUNG.
    auto* vo = alloc<VectorObj>(std::vector<SCM>{});
    vo->elts.gc_raw_vec() = std::move(rv.vec_);
    charge_bytes(vo->elts.capacity() * sizeof(SCM));
    rv.vec_.clear();
    rv.sync();
    return SCM::from_obj(vo);
}

// RAII guard to root a fixed stack SCM array across GC (O(1), zero heap alloc, ASan fake-stack safe)
struct ScmRootSpan {
    GcRootSpan span;
    Heap* heap;

    ScmRootSpan(Heap& h, const SCM* data, size_t count) noexcept : heap(&h) {
        span.data = data;
        span.count = count;
        heap->push_root_span(&span);
    }
    ~ScmRootSpan() noexcept {
        if (span.owner_heap) span.owner_heap->unlink_root_span(&span);
    }
    ScmRootSpan(const ScmRootSpan&) = delete;
    ScmRootSpan& operator=(const ScmRootSpan&) = delete;
    ScmRootSpan(ScmRootSpan&&) = delete;
    ScmRootSpan& operator=(ScmRootSpan&&) = delete;
    const SCM* data() const noexcept { return span.data; }
    size_t size() const noexcept { return span.count; }
    RootedScm rooted(size_t i) const noexcept { return RootedScm::from_rooted(span.data[i]); }
};

// Strong RAII argument span for primitives receiving raw `const SCM*` (which may alias
// the mutable bytecode VM stack `eng.stack`). Zero heap allocation on pure fast paths;
// calling `materialize()` before ANY Scheme callback snapshots all arguments into an
// internal GC-rooted `ScmRootVec`, eliminating stack-reallocation UAF and GC rooting bugs.
class SafeArgSpan {
    const SCM* ptr_;
    size_t len_;
    ScmRootVec snap_;
    bool materialized_ = false;
public:
    SafeArgSpan(Heap& h, const SCM* a, size_t n) noexcept
        : ptr_(a), len_(a ? n : 0), snap_(h) {}
    SafeArgSpan(const SafeArgSpan&) = delete;
    SafeArgSpan& operator=(const SafeArgSpan&) = delete;
    SafeArgSpan(SafeArgSpan&&) = delete;
    SafeArgSpan& operator=(SafeArgSpan&&) = delete;

    void materialize() {
        if (!materialized_) {
            if (len_ > 0 && ptr_ != nullptr) {
                snap_.assign(ptr_, ptr_ + len_);
                ptr_ = snap_.data();
            }
            materialized_ = true;
        }
    }
    void prepend(SCM first) {
        std::vector<SCM> next;
        next.reserve(len_ + 1);
        next.push_back(first);
        if (len_ > 0 && ptr_ != nullptr) {
            next.insert(next.end(), ptr_, ptr_ + len_);
        }
        snap_.swap_with(next);
        ptr_ = snap_.data();
        len_ = snap_.size();
        materialized_ = true;
    }
    const ScmRootVec& materialized_vec() {
        materialize();
        return snap_;
    }
    SCM operator[](size_t i) const noexcept {
        assert(i < len_);
        return ptr_[i];
    }
    const SCM* data() const noexcept { return ptr_; }
    size_t size() const noexcept { return len_; }
    bool is_materialized() const noexcept { return materialized_; }
};

// Zero-heap-allocation (for <= 8 args) GC-rooted argument snapshotter for VM->Subr/Apply
// boundaries where raw `const SCM*` aliases the growable bytecode VM stack `eng.stack`.
class SafeSubrArgs {
    SCM inline_buf_[8]{};
    ScmRootSpan inline_span_;
    ScmRootVec heap_buf_;
    const SCM* ptr_ = nullptr;
    size_t len_ = 0;
public:
    SafeSubrArgs(Heap& h, const SCM* args, size_t nargs)
        : inline_span_(h, inline_buf_, (nargs > 0 && nargs <= 8 && args != nullptr) ? nargs : 0),
          heap_buf_(h),
          len_(args != nullptr ? nargs : 0) {
        if (len_ == 0) {
            ptr_ = nullptr;
        } else if (len_ <= 8) {
            for (size_t i = 0; i < len_; ++i) inline_buf_[i] = args[i];
            ptr_ = inline_buf_;
        } else {
            heap_buf_.assign(args, args + len_);
            ptr_ = heap_buf_.data();
        }
    }
    SafeSubrArgs(const SafeSubrArgs&) = delete;
    SafeSubrArgs& operator=(const SafeSubrArgs&) = delete;
    const SCM* data() const noexcept { return ptr_; }
    size_t size() const noexcept { return len_; }
};

} // namespace guile
