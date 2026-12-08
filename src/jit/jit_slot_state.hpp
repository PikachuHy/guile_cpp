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

// Encapsulated SlotState for the ARM64 JIT backend:
//   Single source of truth for per-slot type, originating local, register alias,
//   and cluster guard state. Every write automatically invalidates all derived facts.

#include "jit_ir.hpp"

#if defined(__aarch64__) && defined(__APPLE__)

#include <algorithm>
#include <cstdint>
#include <vector>

namespace guile::jit {

class SlotState {
public:
    void init(int total_slots, int num_locals, int stack_base_slot) {
        if (total_slots < 0) total_slots = 0;
        if (num_locals < 0) num_locals = 0;
        if (stack_base_slot < num_locals) stack_base_slot = num_locals;
        num_locals_ = num_locals;
        stack_base_slot_ = stack_base_slot;
        slot_type_.assign(static_cast<size_t>(total_slots), IrType::Unknown);
        slot_origin_local_.assign(static_cast<size_t>(total_slots), static_cast<int16_t>(-1));
        alias_.assign(static_cast<size_t>(total_slots), -1);
        clear_guards();
    }

    // Guard state (arith/core rebound guards are never elided; only cluster validity is tracked)
    bool cluster_checked() const noexcept { return cluster_checked_; }
    void set_cluster_checked(bool v = true) noexcept { cluster_checked_ = v; }

    void clear_guards() noexcept {
        cluster_checked_ = false;
    }

    void clear_all() noexcept {
        clear_guards();
        std::fill(slot_type_.begin(), slot_type_.end(), IrType::Unknown);
        std::fill(slot_origin_local_.begin(), slot_origin_local_.end(), static_cast<int16_t>(-1));
    }

    // Seed basic-block entry state directly from verified Pass 1 / Pass 2 CFG IrFlowState!
    void load_from_ir_flow(const IrFlowState& fs) noexcept {
        clear_all();
        if (!fs.reachable) return;
        cluster_checked_ = fs.cluster_checked;
        size_t n = std::min(slot_type_.size(), fs.slot_type.size());
        for (size_t i = 0; i < n; ++i) {
            slot_type_[i] = fs.slot_type[i];
            slot_origin_local_[i] = fs.slot_origin_local[i];
        }
    }

    void clear_aliases() noexcept {
        std::fill(alias_.begin(), alias_.end(), -1);
    }

    // Atomic invalidation on slot write (never leaves stale type/origin/alias behind!)
    void on_write_invalidate(int vslot) noexcept {
        if (vslot >= 0 && static_cast<size_t>(vslot) < slot_type_.size()) {
            size_t idx = static_cast<size_t>(vslot);
            slot_type_[idx] = IrType::Unknown;
            slot_origin_local_[idx] = -1;
            alias_[idx] = -1;
        }
        if (vslot >= 0 && vslot < num_locals_) {
            for (size_t i = static_cast<size_t>(stack_base_slot_); i < slot_origin_local_.size(); ++i) {
                if (slot_origin_local_[i] == vslot) slot_origin_local_[i] = -1;
            }
        }
    }

    // Type queries & updates
    IrType type_of(int vslot) const noexcept {
        if (vslot < 0 || static_cast<size_t>(vslot) >= slot_type_.size()) return IrType::Unknown;
        return slot_type_[static_cast<size_t>(vslot)];
    }

    int16_t origin_of(int vslot) const noexcept {
        if (vslot < 0 || static_cast<size_t>(vslot) >= slot_origin_local_.size()) return -1;
        return slot_origin_local_[static_cast<size_t>(vslot)];
    }

    void set_type(int vslot, IrType ty) noexcept {
        if (vslot < 0 || static_cast<size_t>(vslot) >= slot_type_.size()) return;
        slot_type_[static_cast<size_t>(vslot)] = ty;
    }

    void set_origin(int vslot, int16_t local_slot) noexcept {
        if (vslot < 0 || static_cast<size_t>(vslot) >= slot_origin_local_.size()) return;
        slot_origin_local_[static_cast<size_t>(vslot)] = local_slot;
    }

    void mark_slot_and_origin(int vslot, IrType ty) noexcept {
        if (vslot < 0 || static_cast<size_t>(vslot) >= slot_type_.size()) return;
        slot_type_[static_cast<size_t>(vslot)] = ty;
        int16_t orig = slot_origin_local_[static_cast<size_t>(vslot)];
        if (orig >= 0 && static_cast<size_t>(orig) < slot_type_.size()) {
            slot_type_[static_cast<size_t>(orig)] = ty;
        }
    }

    bool is_known_type(int vslot, IrType ty) const noexcept {
        return type_of(vslot) == ty;
    }

    // Alias accessors
    int alias_of(int vslot) const noexcept {
        if (vslot < 0 || static_cast<size_t>(vslot) >= alias_.size()) return -1;
        return alias_[static_cast<size_t>(vslot)];
    }
    void set_alias(int vslot, int reg_id) noexcept {
        if (vslot >= 0 && static_cast<size_t>(vslot) < alias_.size()) {
            alias_[static_cast<size_t>(vslot)] = reg_id;
        }
    }
    size_t size() const noexcept { return alias_.size(); }

private:
    int num_locals_ = 0;
    int stack_base_slot_ = 0;
    bool cluster_checked_ = false;
    std::vector<IrType> slot_type_;
    std::vector<int16_t> slot_origin_local_;
    std::vector<int> alias_;
};

} // namespace guile::jit

#endif // defined(__aarch64__) && defined(__APPLE__)
