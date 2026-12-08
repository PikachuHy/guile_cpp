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
// Unified Generational Minor GC (shared by Bytecode VM & ARM64 JIT!)
// ============================================================================

void Heap::verify_old_to_young_barriers() noexcept {
    DisallowGC no_gc(*this);
    auto check_owner = [&](Obj* owner) noexcept {
        if (!owner) return;
        if ((owner->flags & OBJ_FLAG_BUMP) && BumpBlock::from_ptr(owner)->gen == BumpBlock::GEN_YOUNG) return;
        if (owner->flags & OBJ_FLAG_REMEMBERED) return;
        for_each_ref<RefVisitMode::VerifyAll>(*this, owner, [&](SCM child_scm) noexcept {
            if (!child_scm.is_heap()) return;
            Obj* child = child_scm.to_obj();
            if (!child) return;
            if ((child->flags & OBJ_FLAG_BUMP) && BumpBlock::from_ptr(child)->gen == BumpBlock::GEN_YOUNG) {
                BumpBlock* oblk = (owner->flags & OBJ_FLAG_BUMP) ? BumpBlock::from_ptr(owner) : nullptr;
                BumpBlock* cblk = BumpBlock::from_ptr(child);
                std::fprintf(stderr,
                    "FATAL [GUILE_GC_VERIFY]: OLD->YOUNG edge without write barrier! "
                    "owner=%p (tag=%u flags=0x%02x ob_gen=%d ob_holes=%d is_cur=%d) -> "
                    "young child=%p (tag=%u cb_age=%u)\n",
                    static_cast<void*>(owner), static_cast<unsigned>(owner->tag),
                    static_cast<unsigned>(owner->flags),
                    oblk ? static_cast<int>(oblk->gen) : -1,
                    oblk ? static_cast<int>(oblk->has_holes) : -1,
                    (oblk && oblk == cur_block_) ? 1 : 0,
                    static_cast<void*>(child), static_cast<unsigned>(child->tag),
                    static_cast<unsigned>(cblk->age));
                if (child->tag == ObjTag::Pair) {
                    auto* pr = static_cast<PairObj*>(child);
                    std::fprintf(stderr, "  child pair: car=0x%llx cdr=0x%llx\n",
                                 static_cast<unsigned long long>(pr->car.raw_bits()),
                                 static_cast<unsigned long long>(pr->cdr.raw_bits()));
                }
                std::abort();
            }
        });
    };

    auto scan_old_bump_list = [&](BumpBlock* list) noexcept {
        for (BumpBlock* blk = list; blk; blk = blk->next) {
            if (blk->gen == BumpBlock::GEN_YOUNG || blk->gen == BumpBlock::GEN_FREE) continue;
            uint8_t* p = blk->data_start();
            uint8_t* end = blk->cursor;
            while (p < end) {
                if (is_bump_skip(p)) {
                    size_t ssz = bump_skip_size(p);
                    if (ssz == 0) break;
                    p += ssz;
                } else {
                    auto* o = reinterpret_cast<Obj*>(p);
                    check_owner(o);
                    p += bump_obj_size(o);
                }
            }
        }
    };
    scan_old_bump_list(old_blocks_);
    scan_old_bump_list(recyclable_blocks_);
    if (cur_block_ && cur_block_->gen == BumpBlock::GEN_OLD) {
        uint8_t* p = cur_block_->data_start();
        uint8_t* end = cur_block_->has_holes ? cur_block_->cursor : bump_.ptr;
        while (p < end) {
            if (cur_block_->has_holes && p >= bump_.ptr && p < bump_.end) {
                p = bump_.end;
            } else if (is_bump_skip(p)) {
                size_t ssz = bump_skip_size(p);
                if (ssz == 0) break;
                p += ssz;
            } else {
                auto* o = reinterpret_cast<Obj*>(p);
                check_owner(o);
                p += bump_obj_size(o);
            }
        }
    }
    closure_pool_.for_each_live(check_owner);
    var_pool_.for_each_live(check_owner);
    frac_pool_.for_each_live(check_owner);
    bignum_pool_.for_each_live(check_owner);
    eval_closure_pool_.for_each_live(check_owner);
    dynwind_pool_.for_each_live(check_owner);
    continuation_pool_.for_each_live(check_owner);
    string_pool_.for_each_live(check_owner);
    symbol_pool_.for_each_live(check_owner);
    struct_pool_.for_each_live(check_owner);
    vector_pool_.for_each_live(check_owner);
    hashtable_pool_.for_each_live(check_owner);
    for (Obj* cur = head_; cur; cur = cur->gc_next) {
        check_owner(cur);
    }
    // Verify remembered_set_ invariants: every entry must be live, non-young, and have OBJ_FLAG_REMEMBERED set.
    for (Obj* ro : remembered_set_) {
        if (!ro || (ro->flags & OBJ_FLAG_FREE) || !(ro->flags & OBJ_FLAG_REMEMBERED) ||
            ((ro->flags & OBJ_FLAG_BUMP) && BumpBlock::from_ptr(ro)->gen != BumpBlock::GEN_OLD)) {
            std::fprintf(stderr, "FATAL [GUILE_GC_VERIFY]: invalid remembered_set_ entry %p (flags=0x%02x)\n",
                         static_cast<void*>(ro), ro ? static_cast<unsigned>(ro->flags) : 0u);
            std::abort();
        }
    }
    // Verify src_pos_has_young dirty flag invariant
    auto& ov = owner_vm();
    if (!ov.src_pos_has_young && !ov.src_pos_map.empty()) {
        for (const auto& kv : ov.src_pos_map) {
            if (is_young_obj(kv.first) || is_young_scm(kv.second.filename)) {
                std::fprintf(stderr, "FATAL [GUILE_GC_VERIFY]: GEN_YOUNG entry in src_pos_map with src_pos_has_young=false!\n");
                std::abort();
            }
        }
    }
}

__attribute__((noinline))
void Heap::collect_minor(const JitGcFrame* jit_frame) noexcept {
    if (in_gc_ || !young_blocks_) return;
    if (jit_frame) {
        collect_minor_impl(jit_frame, nullptr, nullptr, nullptr);
        return;
    }
    // Capture caller registers & real hardware C stack pointer BEFORE touching any GC internals.
    // Reading real SP/RSP covers all callee-saved registers spilled in collect_minor's prologue
    // while never returning an ASan detect_stack_use_after_return fake-stack address.
    jmp_buf caller_regs;
    std::memset(&caller_regs, 0, sizeof(caller_regs));
    setjmp(caller_regs);
    const uintptr_t* r_lo = reinterpret_cast<const uintptr_t*>(&caller_regs);
    const uintptr_t* r_hi = reinterpret_cast<const uintptr_t*>(&caller_regs + 1);
    const uintptr_t* scan_lo = current_hw_sp();
    collect_minor_impl(nullptr, scan_lo, r_lo, r_hi);
}

__attribute__((noinline))
void Heap::collect_minor_impl(const JitGcFrame* jit_frame, const uintptr_t* scan_lo,
                              const uintptr_t* regs_lo, const uintptr_t* regs_hi) noexcept {
    if (in_gc_ || !young_blocks_) return;
    if (no_gc_depth_ != 0) {
        std::fprintf(stderr, "FATAL [DisallowGC]: minor GC triggered inside DisallowGC scope (depth=%u)\n",
                     no_gc_depth_);
        std::abort();
    }
    if (remembered_set_overflow_) {
        // OOM during generational write barrier: zero-allocation safe fallback tenures all young
        // blocks in-place (preserving every young object alive) and schedules a Major GC.
        InGcGuard gc_guard{in_gc_};
        for (Obj* o : remembered_set_) o->flags &= ~OBJ_FLAG_REMEMBERED;
        remembered_set_.clear();
        remembered_set_overflow_ = false;
        while (young_blocks_) {
            BumpBlock* b = young_blocks_;
            young_blocks_ = b->next;
            b->gen = BumpBlock::GEN_OLD;
            b->age = 0;
            b->live_objs = 0;
            b->next = old_blocks_;
            old_blocks_ = b;
            ++old_block_count_;
        }
        young_block_count_ = 0;
        owner_vm().src_pos_has_young = false;
        bump_bytes_since_gc_ = 0;
        gc_requested_ = true;
        return;
    }
    {
        InGcGuard gc_guard{in_gc_};
        ++owner_vm().mod_cache_epoch;
        auto t0 = std::chrono::steady_clock::now();

    minor_worklist_.clear();
    blk_obj_bitmap_idx_.clear();
    bool minor_wl_overflow = false;

    auto mark_young_obj = [&](Obj* obj) noexcept {
        if (!obj || obj->gc_mark) return;
        if ((obj->flags & OBJ_FLAG_BUMP) == 0) return;
        BumpBlock* blk = BumpBlock::from_ptr(obj);
        if (blk->gen != BumpBlock::GEN_YOUNG) return;
        obj->gc_mark = 1;
        ++blk->live_objs;
        try {
            minor_worklist_.push_back(obj);
        } catch (...) {
            minor_wl_overflow = true;
        }
    };
    auto mark_young_scm = [&](SCM x) noexcept {
        if (x.is_heap()) mark_young_obj(x.to_obj());
    };

    // 1. Exact JIT roots + conservative C++ caller stack scan for GEN_YOUNG bump objects
    auto is_skipped_stack_addr = [&](uintptr_t addr) noexcept -> bool {
        for (GcSkipStackRange* r = skip_stack_ranges_; r; r = r->next) {
            if (addr >= r->lo && addr < r->hi) return true;
        }
        return false;
    };
    auto scan_young_range = [&](const uintptr_t* lo, const uintptr_t* hi, bool check_skip = false) noexcept {
        if (lo > hi) std::swap(lo, hi);
        for (const uintptr_t* p = lo; p < hi; ++p) {
            if (check_skip && skip_stack_ranges_ && is_skipped_stack_addr(reinterpret_cast<uintptr_t>(p))) {
                continue;
            }
            uintptr_t w = read_stack_word_nosan(p);
            if (w >= min_bump_addr_ && w < max_bump_addr_ && (w & 7ULL) == 0) {
                BumpBlock* blk = find_bump_block(w);
                if (blk && blk->gen == BumpBlock::GEN_YOUNG && blk_contains_exact_obj(blk, w)) {
                    mark_young_obj(reinterpret_cast<Obj*>(w));
                }
            }
        }
    };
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
            uintptr_t prev_fp = read_stack_word_nosan(reinterpret_cast<const uintptr_t*>(fp));
            if (prev_fp <= fp || prev_fp > ext_fp) break;
            for (uintptr_t p = fp + 16; p < prev_fp; p += 8) {
                try_mark_jit_word(static_cast<uint64_t>(read_stack_word_nosan(reinterpret_cast<const uintptr_t*>(p))));
            }
            fp = prev_fp;
        }
        // Fallback: if deep recursion (>65,536 frames) or frame-chain termination stopped before ext_fp,
        // conservatively scan the remaining JIT stack [fp, ext_fp) so live young locals are never lost!
        if (fp != 0 && ext_fp != 0 && fp < ext_fp) {
            scan_young_range(reinterpret_cast<const uintptr_t*>(fp),
                             reinterpret_cast<const uintptr_t*>(ext_fp), false);
        }
        // Also scan C++ caller stack frames above ext_fp (e.g. C++ subrs/runtime invoking JIT code
        // while holding GEN_YOUNG locals on the C stack).
        if (stack_base_ && ext_fp != 0) {
            const uintptr_t* lo = reinterpret_cast<const uintptr_t*>(ext_fp);
            const uintptr_t* hi = reinterpret_cast<const uintptr_t*>(stack_base_);
            uintptr_t diff = (hi > lo) ? (reinterpret_cast<uintptr_t>(hi) - reinterpret_cast<uintptr_t>(lo))
                                       : (reinterpret_cast<uintptr_t>(lo) - reinterpret_cast<uintptr_t>(hi));
            if (diff < (64ULL << 20)) {
                scan_young_range(lo, hi, true);
            }
        }
    } else {
        // Called from Bytecode VM: conservatively scan caller C stack & registers ONLY for GEN_YOUNG bump objects
        if (regs_lo && regs_hi) scan_young_range(regs_lo, regs_hi, false);
        if (stack_base_ && scan_lo) {
            const uintptr_t* hi = reinterpret_cast<const uintptr_t*>(stack_base_);
            uintptr_t diff = (hi > scan_lo) ? (reinterpret_cast<uintptr_t>(hi) - reinterpret_cast<uintptr_t>(scan_lo))
                                            : (reinterpret_cast<uintptr_t>(scan_lo) - reinterpret_cast<uintptr_t>(hi));
            if (diff < (64ULL << 20)) {
                scan_young_range(scan_lo, hi, true);
            }
        }
    }

    // 2. Bytecode VM stack & frames (zero-allocation direct scan)
    struct MinorCtx { decltype(mark_young_scm)* fn; } mctx{&mark_young_scm};
    bytecode_scan_roots([](SCM x, void* ud) noexcept {
        (*static_cast<MinorCtx*>(ud)->fn)(x);
    }, &mctx);

    // 3. Permanent roots, handle stack, RAII root spans & small mutable VM non-heap fields
    for (SCM pr : permanent_roots_) {
        mark_young_scm(pr);
    }
    for (SCM hv : handle_stack_) {
        mark_young_scm(hv);
    }
    for (GcRootSpan* sp = root_spans_; sp; sp = sp->next) {
        for (size_t i = 0; i < sp->count; ++i) {
            mark_young_scm(sp->data[i]);
        }
    }
    {
        auto& v = owner_vm();
        v.visit_dynamic_roots(mark_young_scm);
        v.goops_cmethod_closures.clear();
    }

    // Optional heap write-barrier verifier (GUILE_GC_VERIFY=1)
    if (gc_verify_) [[unlikely]] {
        verify_old_to_young_barriers();
    }

    // 4. Remembered set (OLD objects mutated or allocated while young gen was active)
    const bool can_age = remembered_set_.empty();
    for (Obj* owner : remembered_set_) {
        owner->flags &= ~OBJ_FLAG_REMEMBERED;
        for_each_ref<RefVisitMode::MinorScan>(*this, owner, mark_young_scm);
    }
    remembered_set_.clear();

    // 5. Drain young-only worklist (fast inline cdr-chaining + zero-alloc OOM rescan fallback)
    auto drain_minor_worklist = [&]() noexcept {
        while (true) {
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
                    obj = dobj;
                }
                for_each_ref<RefVisitMode::MinorScan>(*this, obj, mark_young_scm);
            next_minor_item:;
            }
            if (!minor_wl_overflow) break;
            minor_wl_overflow = false;
            for (BumpBlock* b = young_blocks_; b; b = b->next) {
                uint8_t* p = b->data_start();
                uint8_t* end = b->cursor;
                while (p < end) {
                    if (is_bump_skip(p)) {
                        size_t ssz = bump_skip_size(p);
                        if (ssz == 0) break;
                        p += ssz;
                    } else {
                        auto* o = reinterpret_cast<Obj*>(p);
                        if (o->gc_mark) {
                            for_each_ref<RefVisitMode::MinorScan>(*this, o, mark_young_scm);
                        }
                        p += bump_obj_size(o);
                    }
                }
            }
        }
    };
    drain_minor_worklist();

    // 5b. Prune weak Obj*-keyed VM tables for ALL dead young objects (both in recycled blocks
    //     and in surviving/promoted young blocks) BEFORE Step 6 sweeps dead objects into skip
    //     headers or changes blk->gen, and BEFORE Step 7 clears gc_mark!
    {
        auto& v = owner_vm();
        auto is_dead_young_ptr = [&](uintptr_t w) noexcept -> bool {
            if (w >= min_bump_addr_ && w < max_bump_addr_) {
                BumpBlock* b = find_bump_block(w);
                if (b && b->gen == BumpBlock::GEN_YOUNG) {
                    return reinterpret_cast<Obj*>(w)->gc_mark == 0;
                }
            }
            return false;
        };
        if (v.src_pos_has_young && !v.src_pos_map.empty()) {
            bool marked_fn = false;
            do {
                marked_fn = false;
                for (const auto& kv : v.src_pos_map) {
                    if (!is_dead_young_ptr(reinterpret_cast<uintptr_t>(kv.first)) && kv.second.filename.is_heap()) {
                        Obj* fo = kv.second.filename.to_obj();
                        if (fo && !fo->gc_mark) {
                            mark_young_obj(fo);
                            if (fo->gc_mark) marked_fn = true;
                        }
                    }
                }
                if (marked_fn) drain_minor_worklist();
            } while (marked_fn);
            for (auto it = v.src_pos_map.begin(); it != v.src_pos_map.end(); ) {
                if (is_dead_young_ptr(reinterpret_cast<uintptr_t>(it->first))) {
                    it = v.src_pos_map.erase(it);
                    continue;
                }
                ++it;
            }
        }
        if (!v.env_cell_upval_links.empty()) {
            auto is_dead_young_scm = [&](SCM s) noexcept -> bool {
                return s.is_heap() && is_dead_young_ptr(static_cast<uintptr_t>(s.bits));
            };
            for (auto it = v.env_cell_upval_links.begin(); it != v.env_cell_upval_links.end(); ) {
                if (is_dead_young_scm(it->first) || is_dead_young_scm(it->second.first)) {
                    it = v.env_cell_upval_links.erase(it);
                    continue;
                }
                ++it;
            }
        }
    }

    // 6. Recycle 100%-empty young blocks in O(1).
    //    All-or-nothing survivor aging: either ALL surviving young blocks stay GEN_YOUNG
    //    (0 promoted -> no OLD->YOUNG edges possible), OR ALL surviving young blocks promote
    //    together to GEN_OLD (0 left in GEN_YOUNG -> no OLD->YOUNG edges possible)!
    //    When promoting a block to GEN_OLD, sweep unmarked (dead) young objects into skip
    //    headers so no dead old-block object retains dangling pointers into recycled young blocks.
    const size_t max_kept_survivors = std::max<size_t>(12, young_block_limit() / 2);
    constexpr uint8_t MAX_SURVIVOR_AGE = 32;
    size_t surv_count = 0;
    bool all_can_age = can_age;
    for (BumpBlock* b = young_blocks_; b; b = b->next) {
        if (b->live_objs > 0) {
            ++surv_count;
            if (b->age >= MAX_SURVIVOR_AGE) all_can_age = false;
        }
    }
    const bool keep_all_survivors = all_can_age && surv_count <= max_kept_survivors;

    BumpBlock* blk = young_blocks_;
    young_blocks_ = nullptr;
    young_block_count_ = 0;
    size_t promoted_bytes = 0;
    while (blk) {
        BumpBlock* nxt = blk->next;
        if (blk->live_objs == 0) {
            blk->reset_for_alloc(BumpBlock::GEN_FREE);
            GUILE_ASAN_POISON(blk->data_start(), BumpBlock::BLOCK_SIZE - sizeof(BumpBlock));
            blk->next = free_blocks_;
            free_blocks_ = blk;
            ++free_block_count_;
        } else {
            // Sweep unmarked (dead) objects in every surviving young block into skip headers
            // so neither aged young blocks (which may later be tenured in-place via
            // tenure_young_blocks()) nor immediately promoted old blocks can retain dangling
            // pointers into recycled young blocks!
            uint8_t* p = blk->data_start();
            uint8_t* end = blk->cursor;
            uint8_t* dead_start = nullptr;
            uint8_t* last_live_end = p;
            size_t surv_bytes = 0;
            while (p < end) {
                if (is_bump_skip(p)) {
                    size_t ssz = bump_skip_size(p);
                    if (ssz == 0) break;
                    if (!dead_start) dead_start = p;
                    p += ssz;
                    continue;
                }
                auto* o = reinterpret_cast<Obj*>(p);
                size_t osz = (o->tag == ObjTag::Pair) ? sizeof(PairObj) : bump_obj_size(o);
                if (o->gc_mark) {
                    o->gc_mark = 0;
                    if (dead_start) {
                        write_bump_skip(dead_start, static_cast<size_t>(p - dead_start));
                        dead_start = nullptr;
                    }
                    surv_bytes += osz;
                    p += osz;
                    last_live_end = p;
                } else {
                    if (!dead_start) dead_start = p;
                    p += osz;
                }
            }
            blk->cursor = last_live_end;
            blk->live_objs = 0;
            if (keep_all_survivors) {
                ++blk->age;
                blk->next = young_blocks_;
                young_blocks_ = blk;
                ++young_block_count_;
            } else {
                blk->gen = BumpBlock::GEN_OLD;
                blk->age = 0;
                blk->live_bytes = static_cast<uint32_t>(surv_bytes);
                promoted_bytes += BumpBlock::BLOCK_SIZE;
                blk->next = old_blocks_;
                old_blocks_ = blk;
                ++old_block_count_;
            }
        }
        blk = nxt;
    }

    if (!keep_all_survivors) {
        owner_vm().src_pos_has_young = false;
    }
    blk_obj_bitmap_idx_.clear();
    bump_bytes_since_gc_ = 0;
    if (promoted_bytes > 0) bytes_since_gc_ += promoted_bytes;
    ++gc_times_;
    ++minor_gc_times_;
    auto t1 = std::chrono::steady_clock::now();
    gc_time_sec_ += std::chrono::duration<double>(t1 - t0).count();
    } // InGcGuard releases in_gc_

    if (after_gc_callback) {
        try {
            after_gc_callback();
        } catch (...) {
            // Never let after_gc_callback propagate out of noexcept GC.
        }
    }
}

} // namespace guile
