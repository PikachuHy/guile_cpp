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

// Compile-time & runtime GC safety primitives:
//   - GcSlot::set / gc_store / gc_store_vec: barrier-enforcing heap writes
//   - has_var_flag / set_var_flag / clear_var_flag: strongly-typed VariableObj flags
//   - PinnedStringView: RAII StringBuf pinner immune to StringBuf compaction
//   - DisallowGC: RAII guard asserting no GC / compaction occurs within scope

#include "guile_cpp/scm.hpp"
#include "guile_cpp/gc_heap.hpp"
#include <algorithm>
#include <cassert>
#include <memory>
#include <string_view>
#include <vector>

namespace guile {

// ============================================================================
// Strongly-typed VariableObj flag helpers
// ============================================================================

inline bool has_var_flag(const VariableObj* v, VarFlag f) noexcept {
    return (v->extra & static_cast<uint32_t>(f)) != 0;
}

inline void set_var_flag(VariableObj* v, VarFlag f) noexcept {
    v->extra |= static_cast<uint32_t>(f);
}

inline void clear_var_flag(VariableObj* v, VarFlag f) noexcept {
    v->extra &= ~static_cast<uint32_t>(f);
}

// ============================================================================
// Barrier-enforcing heap stores
// ============================================================================

inline void GcSlot::set(Heap& heap, Obj* owner, SCM v) noexcept {
    val_ = v;
    heap.write_barrier(owner, v);
}

inline void GcVec::set(Heap& heap, Obj* owner, size_t idx, SCM val) noexcept {
    v_[idx] = val;
    heap.write_barrier(owner, val);
}

inline void GcVec::push_back(Heap& heap, Obj* owner, SCM val) {
    v_.push_back(val);
    heap.write_barrier(owner, val);
}

inline void GcVec::fill(Heap& heap, Obj* owner, SCM val) noexcept {
    std::fill(v_.begin(), v_.end(), val);
    if (!v_.empty()) heap.write_barrier(owner, val);
}

inline void GcVec::resize(Heap& heap, Obj* owner, size_t n, SCM fill) {
    size_t old_n = v_.size();
    v_.resize(n, fill);
    if (n > old_n) heap.write_barrier(owner, fill);
}

inline void GcVec::assign(Heap& heap, Obj* owner, size_t n, SCM val) {
    v_.assign(n, val);
    if (n > 0) heap.write_barrier(owner, val);
}

inline void GcVec::assign_from(Heap& heap, Obj* owner, const SCM* src, size_t n) {
    v_.assign(src, src + n);
    if (heap.alloc_gen() == BumpBlock::GEN_YOUNG && !(owner->flags & OBJ_FLAG_REMEMBERED)) {
        for (size_t i = 0; i < n; ++i) {
            heap.write_barrier(owner, v_[i]);
            if (owner->flags & OBJ_FLAG_REMEMBERED) break;
        }
    }
}

inline void GcVec::move_from(Heap& heap, Obj* owner, std::vector<SCM>&& src) {
    v_ = std::move(src);
    if (heap.alloc_gen() == BumpBlock::GEN_YOUNG && !(owner->flags & OBJ_FLAG_REMEMBERED)) {
        for (SCM x : v_) {
            heap.write_barrier(owner, x);
            if (owner->flags & OBJ_FLAG_REMEMBERED) break;
        }
    }
}

inline void GcVec::swap_with_barrier(Heap& heap, Obj* owner_a, GcVec& other, Obj* owner_b) noexcept {
    v_.swap(other.v_);
    if (heap.alloc_gen() == BumpBlock::GEN_YOUNG) {
        heap.remember_obj(owner_a);
        heap.remember_obj(owner_b);
    }
}

inline void InlineStructSlots::set_scm(Heap& heap, StructObj* owner, size_t i, SCM val) noexcept {
    raw_data()[i] = val.bits;
    heap.write_barrier(owner, val);
}

inline void InlineStructSlots::swap_with_barrier(Heap& heap, StructObj* owner_a,
                                                 InlineStructSlots& other, StructObj* owner_b) noexcept {
    assert(!owner_a->is_compact() && !owner_b->is_compact());
    swap_raw(other);
    if (heap.alloc_gen() == BumpBlock::GEN_YOUNG) {
        heap.remember_obj(owner_a);
        heap.remember_obj(owner_b);
    }
}

inline void ClosureObj::set_compact_jit_entry(Heap& heap, void* entry, uint8_t arity_req) noexcept {
    set_compact_jit_entry_bits(entry, arity_req);
    if (entry != nullptr) {
        heap.mark_jit_fast_closure(this);
    }
}

inline void ClosureObj::set_inline_upval(Heap& heap, size_t idx, SCM val) noexcept {
    reinterpret_cast<SCM*>(reinterpret_cast<uint8_t*>(this) + 24u)[idx] = val;
    heap.write_barrier(this, val);
}

inline void ContinuationObj::set_stack_snap(Heap& heap, const SCM* src, size_t n) {
    size_t old_cap = vm_stack_snap_.capacity();
    if (n <= INLINE_STACK_CAP) {
        vm_stack_snap_.clear();
        if (old_cap > 0) {
            vm_stack_snap_.shrink_to_fit();
            size_t new_cap = vm_stack_snap_.capacity();
            if (old_cap > new_cap) heap.uncharge_bytes((old_cap - new_cap) * sizeof(SCM));
        }
        for (size_t i = 0; i < n; ++i) inline_stack_[i] = src[i];
        inline_stack_len_ = static_cast<uint16_t>(n);
    } else {
        inline_stack_len_ = 0;
        vm_stack_snap_.assign(src, src + n);
        if (old_cap > 64 && n * 4 < old_cap) {
            vm_stack_snap_.shrink_to_fit();
        }
        size_t new_cap = vm_stack_snap_.capacity();
        if (new_cap > old_cap) heap.charge_bytes((new_cap - old_cap) * sizeof(SCM));
        else if (old_cap > new_cap) heap.uncharge_bytes((old_cap - new_cap) * sizeof(SCM));
    }
    if (heap.alloc_gen() == BumpBlock::GEN_YOUNG && !(flags & OBJ_FLAG_REMEMBERED)) {
        heap.write_barrier(this, dynwind_chain);
        for (size_t i = 0; i < n && !(flags & OBJ_FLAG_REMEMBERED); ++i) {
            heap.write_barrier(this, src[i]);
        }
    }
}

inline void ContinuationObj::push_frame_snap(Heap& heap, const VmFrameSnap& f) {
    size_t old_cap = vm_frames_snap_.capacity();
    if (vm_frames_snap_.empty()) {
        if (inline_frame_len_ < INLINE_FRAME_CAP) {
            inline_frames_[inline_frame_len_++] = f;
        } else {
            vm_frames_snap_.reserve(INLINE_FRAME_CAP * 2);
            vm_frames_snap_.insert(vm_frames_snap_.end(), inline_frames_, inline_frames_ + inline_frame_len_);
            inline_frame_len_ = 0;
            vm_frames_snap_.push_back(f);
        }
    } else {
        vm_frames_snap_.push_back(f);
    }
    size_t new_cap = vm_frames_snap_.capacity();
    if (new_cap > old_cap) heap.charge_bytes((new_cap - old_cap) * sizeof(VmFrameSnap));
    heap.write_barrier(this, f.closure);
    heap.write_barrier(this, f.bytecode);
}

inline void gc_store(Heap& heap, Obj* owner, GcSlot& slot, SCM val) noexcept {
    slot.set(heap, owner, val);
}

inline void gc_store(Heap& heap, Obj* owner, SCM& slot, SCM val) noexcept {
    slot = val;
    heap.write_barrier(owner, val);
}

inline void gc_store_vec(Heap& heap, Obj* owner, GcVec& vec, size_t idx, SCM val) noexcept {
    vec.set(heap, owner, idx, val);
}

inline void gc_push_vec(Heap& heap, Obj* owner, GcVec& vec, SCM val) {
    vec.push_back(heap, owner, val);
}

inline void gc_store_inline_upval(Heap& heap, ClosureObj* cl, size_t idx, SCM val) noexcept {
    cl->set_inline_upval(heap, idx, val);
}

// ============================================================================
// RAII PinnedStringView: pins std::shared_ptr<StringBuf> across callbacks/GC
// ============================================================================

class PinnedStringView {
public:
    explicit PinnedStringView(const StringObj* so) noexcept
        : buf_(so->buf), start_(so->start), len_(so->len) {}

    explicit PinnedStringView(SCM str_scm) noexcept
        : PinnedStringView(as_obj<StringObj>(str_scm)) {}

    std::string_view view() const noexcept {
        return std::string_view(buf_->data.data() + start_, len_);
    }

    const char* data() const noexcept {
        return buf_->data.data() + start_;
    }

    char* mutable_data() const noexcept {
        return buf_->data.data() + start_;
    }

    size_t size() const noexcept { return len_; }
    bool empty() const noexcept { return len_ == 0; }
    size_t buf_start() const noexcept { return start_; }
    const std::shared_ptr<StringBuf>& buf_handle() const noexcept { return buf_; }

    char operator[](size_t i) const noexcept {
        return buf_->data[start_ + i];
    }

    unsigned char byte_at(size_t i) const noexcept {
        return static_cast<unsigned char>(buf_->data[start_ + i]);
    }

    std::string_view substr(size_t pos, size_t count = std::string_view::npos) const noexcept {
        return view().substr(pos, count);
    }

private:
    std::shared_ptr<StringBuf> buf_;
    size_t start_ = 0;
    size_t len_ = 0;
};

// ============================================================================
// RAII DisallowGC: aborts if GC or StringBuf compaction runs inside scope
// ============================================================================

class DisallowGC {
public:
    explicit DisallowGC(Heap& heap) noexcept : heap_(heap) {
        heap_.enter_no_gc();
    }
    ~DisallowGC() noexcept {
        heap_.leave_no_gc();
    }
    DisallowGC(const DisallowGC&) = delete;
    DisallowGC& operator=(const DisallowGC&) = delete;

private:
    Heap& heap_;
};

using NoGcScope = DisallowGC;

} // namespace guile
