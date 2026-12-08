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

// Strongly-typed checked views over untrusted Scheme-visible Struct/Pair protocols
// (modules, GOOPS classes, method caches, vtable slots, and cyclic lists).
// Prevents misinterpreting unboxed 'u' struct slots as SCM pointers, OOB reads on
// user-truncated method caches, and infinite loops on cyclic Scheme lists.

#include "guile_cpp/vm.hpp"
#include <optional>

namespace guile {

// ============================================================================
// Layout-checked StructObj slot accessors
// ============================================================================

inline std::optional<StructSlotDesc> struct_decode_slot_checked(const StructObj* st, size_t idx) noexcept {
    if (!st || idx >= st->slots.size()) return std::nullopt;
    if (!is_struct(st->vtable)) return std::nullopt;
    const auto* vt = as_obj<StructObj>(st->vtable);
    if (vt->slots.empty()) return std::nullopt;
    SCM layout = SCM(vt->slots[VTABLE_INDEX_LAYOUT]);
    if (!is_symbol(layout)) return std::nullopt;
    return decode_struct_slot(st, as_obj<SymbolObj>(layout)->name, idx);
}

inline bool struct_slot_is_scm_readable(const StructObj* st, size_t idx) noexcept {
    if (!st || idx >= st->slots.size()) return false;
    auto sd = struct_decode_slot_checked(st, idx);
    return sd.has_value() && !sd->is_tail_len && (sd->type == 'p' || sd->type == 's');
}

inline bool struct_slot_is_scm(const StructObj* st, size_t idx) noexcept {
    return struct_slot_is_scm_readable(st, idx);
}

inline bool struct_slot_is_scm_writable(const StructObj* st, size_t idx) noexcept {
    if (!st || idx >= st->slots.size()) return false;
    auto sd = struct_decode_slot_checked(st, idx);
    return sd.has_value() && !sd->is_tail_len && sd->type == 'p';
}

inline bool struct_slot_is_self(const StructObj* st, size_t idx) noexcept {
    if (!st || idx >= st->slots.size()) return false;
    auto sd = struct_decode_slot_checked(st, idx);
    return sd.has_value() && !sd->is_tail_len && sd->type == 's';
}

inline bool struct_slot_is_u64(const StructObj* st, size_t idx) noexcept {
    if (!st || idx >= st->slots.size()) return false;
    auto sd = struct_decode_slot_checked(st, idx);
    return sd.has_value() && (sd->is_tail_len || sd->type == 'u');
}

inline SCM struct_read_scm_slot(const StructObj* st, size_t idx, SCM fallback = SCM_BOOL_F) noexcept {
    if (!struct_slot_is_scm_readable(st, idx)) return fallback;
    return SCM(st->slots[idx]);
}

inline uint64_t struct_read_u64_slot(const StructObj* st, size_t idx, uint64_t fallback = 0) noexcept {
    if (!struct_slot_is_u64(st, idx)) return fallback;
    return st->slots[idx];
}

inline bool struct_write_scm_slot(Heap& heap, StructObj* st, size_t idx, SCM val) noexcept {
    if (!struct_slot_is_scm_writable(st, idx)) return false;
    SCM old_val = SCM(st->slots[idx]);
    st->slots.set_scm(heap, st, idx, val);
    struct_notify_slot_mutated(st, idx, val, old_val);
    return true;
}

inline bool struct_write_self_slot(Heap& heap, StructObj* st, size_t idx, SCM self_val) noexcept {
    if (!struct_slot_is_self(st, idx)) return false;
    st->slots.set_scm(heap, st, idx, self_val);
    return true;
}

inline bool struct_write_u64_slot(StructObj* st, size_t idx, uint64_t val) noexcept {
    if (!struct_slot_is_u64(st, idx)) return false;
    st->slots.set_u64(idx, val);
    return true;
}

// ============================================================================
// Cycle-safe Scheme list iterators (zero-allocation Floyd cycle breaking)
// ============================================================================

class CheckedListIter {
    SCM cur_;
    SCM tort_;
    size_t power_ = 1;
    size_t lam_ = 0;
public:
    explicit CheckedListIter(SCM head) noexcept : cur_(head), tort_(head) {}
    bool has_next() const noexcept { return is_pair(cur_); }
    SCM current() const noexcept { return car(cur_); }
    SCM pair() const noexcept { return cur_; }
    void advance() noexcept {
        cur_ = cdr(cur_);
        if (!is_pair(cur_)) return;
        if (++lam_ == power_) {
            tort_ = cur_;
            if (power_ < (size_t(1) << 60)) power_ <<= 1;
            lam_ = 0;
        } else if (cur_ == tort_) {
            cur_ = SCM_EOL;
        }
    }
};

// Brent's algorithm: never walks cdr(tort), so it is immune to BOTH mid-iteration
// delq1! deletions AND adversarial split-cycle mutations across Scheme callbacks!
class RootedListIter {
    Handle cur_;
    Handle tort_;
    size_t power_ = 1;
    size_t lam_ = 0;
public:
    RootedListIter(HandleScope& hs, SCM head)
        : cur_(hs.create(head)), tort_(hs.create(head)) {}
    bool has_next() const noexcept { return is_pair(cur_.get()); }
    SCM current() const noexcept { return car(cur_.get()); }
    SCM pair() const noexcept { return cur_.get(); }
    void advance() noexcept {
        SCM nxt = cdr(cur_.get());
        cur_.set(nxt);
        if (!is_pair(nxt)) return;
        if (++lam_ == power_) {
            tort_.set(nxt);
            if (power_ < (size_t(1) << 60)) power_ <<= 1;
            lam_ = 0;
        } else if (nxt == tort_.get()) {
            cur_.set(SCM_EOL);
        }
    }
};

// Cycle- and malformed-alist-safe internal assq lookup (never throws or hangs).
inline SCM safe_assq_opt(SCM key, SCM alist) noexcept {
    for (CheckedListIter it(alist); it.has_next(); it.advance()) {
        SCM entry = it.current();
        if (is_pair(entry) && car(entry) == key) return entry;
    }
    return SCM_BOOL_F;
}

// Shared node-count budget + periodic signal check for tree copying (prevents DAG 2^N OOM/hang).
struct CopyTreeBudget {
    static constexpr size_t MAX_NODES = 1u << 20;
    size_t nodes = 0;
    void tick(VM& v, const char* subr) {
        if (++nodes > MAX_NODES) {
            v.misc_error(subr, "tree exceeds maximum copy size");
        }
        if ((nodes & 4095u) == 0) {
            v.check_pending_signals();
        }
    }
};

// Defense-in-depth checked index view for ArrayObj::base_vec indexing.
struct ArrayBaseView {
    static inline size_t checked_pos(VM& v, __int128 pos, size_t len, const char* subr) {
        if (pos < 0 || static_cast<unsigned __int128>(pos) >= static_cast<unsigned __int128>(len)) {
            v.out_of_range(subr, v.make_integer(static_cast<int64_t>(pos)));
        }
        return static_cast<size_t>(pos);
    }
};

// ============================================================================
// ModuleView: validated non-compact module StructObj
// ============================================================================

class ModuleView {
    StructObj* st_ = nullptr;
    explicit ModuleView(StructObj* st) noexcept : st_(st) {}
public:
    static constexpr size_t INDEX_OBARRAY      = 0;
    static constexpr size_t INDEX_USES         = 1;
    static constexpr size_t INDEX_BINDER       = 2;
    static constexpr size_t INDEX_EVAL_CLOSURE = 3;
    static constexpr size_t INDEX_TRANSFORMER  = 4;
    static constexpr size_t INDEX_KIND         = 6;

    static std::optional<ModuleView> try_from(const VM& v, SCM obj) noexcept {
        if (!is_struct(obj)) return std::nullopt;
        auto* st = as_obj<StructObj>(obj);
        if (st->is_compact()) return std::nullopt;
        if (v.module_system_booted ? (st->vtable != v.module_type)
                                   : (st->slots.size() < 7 || !struct_slot_is_scm_readable(st, INDEX_OBARRAY))) {
            return std::nullopt;
        }
        return ModuleView(st);
    }

    StructObj* raw() const noexcept { return st_; }
    size_t num_slots() const noexcept { return st_->slots.size(); }

    SCM slot(size_t idx) const noexcept {
        return struct_read_scm_slot(st_, idx, SCM_BOOL_F);
    }
    SCM obarray() const noexcept      { return slot(INDEX_OBARRAY); }
    SCM uses() const noexcept         { return slot(INDEX_USES); }
    SCM binder() const noexcept       { return slot(INDEX_BINDER); }
    SCM eval_closure() const noexcept { return slot(INDEX_EVAL_CLOSURE); }
    SCM transformer() const noexcept  { return slot(INDEX_TRANSFORMER); }
    SCM kind() const noexcept         { return slot(INDEX_KIND); }

    bool is_autoload() const noexcept {
        SCM k = kind();
        return is_symbol(k) && as_obj<SymbolObj>(k)->name == "autoload";
    }
};

// ============================================================================
// GoopsClassView: validated non-compact GOOPS class StructObj
// ============================================================================

class GoopsClassView {
    StructObj* st_ = nullptr;
    explicit GoopsClassView(StructObj* st) noexcept : st_(st) {}
public:
    static constexpr size_t SI_LAYOUT            = 0;
    static constexpr size_t SI_VTABLE            = 1;
    static constexpr size_t SI_PRINT             = 2;
    static constexpr size_t SI_SETTER            = 4;
    static constexpr size_t SI_REDEFINED         = 5;
    static constexpr size_t SI_HASHSETS          = 6;  // 8 'u' slots: 6..13
    static constexpr size_t SI_NAME              = 14;
    static constexpr size_t SI_DIRECT_SUPERS     = 15;
    static constexpr size_t SI_DIRECT_SLOTS      = 16;
    static constexpr size_t SI_DIRECT_SUBCLASSES = 17;
    static constexpr size_t SI_DIRECT_METHODS    = 18;
    static constexpr size_t SI_CPL               = 19;
    static constexpr size_t SI_SLOTS             = 21;
    static constexpr size_t SI_GETTERS_N_SETTERS = 22;
    static constexpr size_t SI_NFIELDS           = 24;
    static constexpr size_t SI_ENVIRONMENT       = 25;

    static std::optional<GoopsClassView> try_from(SCM obj) noexcept {
        if (!is_goops_class(obj)) return std::nullopt;
        auto* st = as_obj<StructObj>(obj);
        if (st->is_compact()) return std::nullopt;
        return GoopsClassView(st);
    }

    StructObj* raw() const noexcept { return st_; }
    uint32_t flags() const noexcept { return st_->get_vtable_flags(); }
    SCM scm_slot(size_t idx) const noexcept { return struct_read_scm_slot(st_, idx, SCM_BOOL_F); }
    SCM layout() const noexcept { return scm_slot(SI_LAYOUT); }
    SCM redefined() const noexcept { return scm_slot(SI_REDEFINED); }
    SCM name() const noexcept { return scm_slot(SI_NAME); }
    SCM cpl() const noexcept { return scm_slot(SI_CPL); }
    SCM slots_list() const noexcept { return scm_slot(SI_SLOTS); }
    SCM getters_n_setters() const noexcept { return scm_slot(SI_GETTERS_N_SETTERS); }
    SCM nfields() const noexcept { return scm_slot(SI_NFIELDS); }

    uint64_t hashset(size_t which) const noexcept {
        if (which >= 8) return 0;
        return struct_read_u64_slot(st_, SI_HASHSETS + which, 0);
    }

    bool cpl_contains(SCM target) const noexcept {
        for (CheckedListIter it(cpl()); it.has_next(); it.advance()) {
            if (it.current() == target) return true;
        }
        return false;
    }

    bool set_scm_slot(Heap& heap, size_t idx, SCM val) const noexcept {
        return struct_write_scm_slot(heap, st_, idx, val);
    }
};

// ============================================================================
// MethodCacheView: validated (#@dispatch args n-spec methods-or-vec ...) list
// ============================================================================

class MethodCacheView {
    SCM cache_ = SCM_BOOL_F;
    SCM cddr_ = SCM_BOOL_F;
    SCM methods_or_vec_ = SCM_BOOL_F;
    int64_t n_spec_ = 0;
    MethodCacheView(SCM cache, SCM cddr, SCM mv, int64_t n) noexcept
        : cache_(cache), cddr_(cddr), methods_or_vec_(mv), n_spec_(n) {}
public:
    static std::optional<MethodCacheView> try_from(SCM cache) noexcept {
        if (!is_pair(cache)) return std::nullopt;
        SCM p1 = cdr(cache);
        if (!is_pair(p1)) return std::nullopt;
        SCM p2 = cdr(p1);
        if (!is_pair(p2)) return std::nullopt;
        SCM p3 = cdr(p2);
        if (!is_pair(p3)) return std::nullopt;
        SCM n_scm = car(p2);
        if (!n_scm.is_fixnum()) return std::nullopt;
        int64_t n = n_scm.to_fixnum();
        if (n < 0) return std::nullopt;
        return MethodCacheView(cache, p2, car(p3), n);
    }

    SCM raw() const noexcept { return cache_; }
    SCM cddr_cell() const noexcept { return cddr_; }
    SCM methods_or_vec() const noexcept { return methods_or_vec_; }
    int64_t n_specialized() const noexcept { return n_spec_; }
};

// ============================================================================
// VTableView: validated non-compact vtable StructObj (own-vtable prefix "prsrpw")
// ============================================================================

class VTableView {
    StructObj* st_ = nullptr;
    explicit VTableView(StructObj* st) noexcept : st_(st) {}
public:
    static bool has_vtable_metaclass(const VM& v, const StructObj* st) noexcept {
        if (!st || st->is_compact() || st->slots.size() < 2) return false;
        if (!is_struct(st->vtable)) return false;
        const auto* own_vt = as_obj<StructObj>(st->vtable);
        if (own_vt->is_compact() || own_vt->slots.size() <= VTABLE_INDEX_LAYOUT) return false;
        SCM own_layout = SCM(own_vt->slots[VTABLE_INDEX_LAYOUT]);
        if (!is_symbol(own_layout)) return false;
        const std::string& own_desc = as_obj<SymbolObj>(own_layout)->name;
        if (is_string(v.required_vtable_fields)) {
            PinnedStringView psv(v.required_vtable_fields);
            std::string_view req = psv.view();
            return own_desc.size() >= req.size() && own_desc.compare(0, req.size(), req) == 0;
        }
        constexpr std::string_view req = "prsrpw";
        return own_desc.size() >= req.size() && own_desc.compare(0, req.size(), req) == 0;
    }

    static std::optional<VTableView> try_from(const VM& v, SCM obj) noexcept {
        if (!is_struct(obj)) return std::nullopt;
        auto* st = as_obj<StructObj>(obj);
        if (!has_vtable_metaclass(v, st)) return std::nullopt;
        if (!is_symbol(SCM(st->slots[VTABLE_INDEX_LAYOUT]))) return std::nullopt;
        return VTableView(st);
    }

    StructObj* raw() const noexcept { return st_; }
    SCM scm() const noexcept { return SCM::from_obj(st_); }
    SCM layout() const noexcept { return SCM(st_->slots[VTABLE_INDEX_LAYOUT]); }
    const std::string& layout_name() const noexcept { return as_obj<SymbolObj>(layout())->name; }
    SCM printer() const noexcept { return struct_read_scm_slot(st_, VTABLE_INDEX_PRINTER, SCM_BOOL_F); }
    uint32_t flags() const noexcept { return st_->get_vtable_flags(); }
};

// ============================================================================
// SoftPortView: validated soft-port callback vector (length 5 or 6)
// ============================================================================

class SoftPortView {
    VectorObj* vec_ = nullptr;
    explicit SoftPortView(VectorObj* vec) noexcept : vec_(vec) {}
public:
    static constexpr size_t IDX_WRITE_CHAR   = 0;
    static constexpr size_t IDX_WRITE_STRING = 1;
    static constexpr size_t IDX_FLUSH        = 2;
    static constexpr size_t IDX_READ_CHAR    = 3;
    static constexpr size_t IDX_CLOSE        = 4;
    static constexpr size_t IDX_CHAR_READY   = 5;

    static std::optional<SoftPortView> try_from(const PortObj* p) noexcept {
        if (!p || p->kind != PortKind::Soft || !is_vector(p->soft_vec)) return std::nullopt;
        auto* vec = as_obj<VectorObj>(p->soft_vec);
        if (vec->elts.size() != 5 && vec->elts.size() != 6) return std::nullopt;
        return SoftPortView(vec);
    }

    VectorObj* raw() const noexcept { return vec_; }
    SCM callback(const VM& v, size_t idx) const {
        if (idx >= vec_->elts.size()) return SCM_BOOL_F;
        SCM cb = vec_->elts[idx];
        return (cb.is_true() && v.is_procedure(cb)) ? cb : SCM_BOOL_F;
    }
    SCM write_char_cb(const VM& v) const   { return callback(v, IDX_WRITE_CHAR); }
    SCM write_string_cb(const VM& v) const { return callback(v, IDX_WRITE_STRING); }
    SCM flush_cb(const VM& v) const        { return callback(v, IDX_FLUSH); }
    SCM read_char_cb(const VM& v) const    { return callback(v, IDX_READ_CHAR); }
    SCM close_cb(const VM& v) const        { return callback(v, IDX_CLOSE); }
    SCM char_ready_cb(const VM& v) const   { return callback(v, IDX_CHAR_READY); }
};

// ============================================================================
// GoopsGenericView: validated non-compact GOOPS generic function StructObj
// ============================================================================

class GoopsGenericView {
    StructObj* st_ = nullptr;
    explicit GoopsGenericView(StructObj* st) noexcept : st_(st) {}
public:
    static constexpr size_t SI_METHODS       = 0;
    static constexpr size_t SI_N_SPECIALIZED = 1;
    static constexpr size_t SI_USED_BY       = 2;
    static constexpr size_t SI_EXTENDED_BY   = 4;

    static std::optional<GoopsGenericView> try_from(const VM& v, SCM obj) noexcept {
        if (!is_struct(obj)) return std::nullopt;
        auto* st = as_obj<StructObj>(obj);
        if (st->is_compact()) return std::nullopt;
        bool ok = ((obj_class_flags(obj) & CLASSF_PURE_GENERIC) != 0);
        if (!ok && is_goops_instance(obj) && v.goops_class_generic.is_true()) {
            if (auto cv = GoopsClassView::try_from(st->vtable)) {
                ok = cv->cpl_contains(v.goops_class_generic);
            }
        }
        if (!ok) return std::nullopt;
        return GoopsGenericView(st);
    }

    StructObj* raw() const noexcept { return st_; }
    SCM methods() const noexcept { return struct_read_scm_slot(st_, SI_METHODS, SCM_EOL); }
    SCM n_specialized() const noexcept { return struct_read_scm_slot(st_, SI_N_SPECIALIZED, SCM::from_fixnum(0)); }
    SCM used_by() const noexcept { return struct_read_scm_slot(st_, SI_USED_BY, SCM_BOOL_F); }
    SCM extended_by() const noexcept { return struct_read_scm_slot(st_, SI_EXTENDED_BY, SCM_EOL); }
    SCM entity_proc() const noexcept { return st_->get_entity_proc(); }
    bool set_scm_slot(Heap& heap, size_t idx, SCM val) const noexcept {
        return struct_write_scm_slot(heap, st_, idx, val);
    }
};

// ============================================================================
// GoopsMethodView: validated non-compact GOOPS method StructObj
// ============================================================================

class GoopsMethodView {
    StructObj* st_ = nullptr;
    explicit GoopsMethodView(StructObj* st) noexcept : st_(st) {}
public:
    static constexpr size_t SI_GENERIC_FUNCTION = 0;
    static constexpr size_t SI_SPECIALIZERS     = 1;
    static constexpr size_t SI_PROCEDURE        = 2;
    static constexpr size_t SI_CODE_TABLE       = 3;

    static std::optional<GoopsMethodView> try_from(const VM& v, SCM obj) noexcept {
        if (!is_struct(obj)) return std::nullopt;
        auto* st = as_obj<StructObj>(obj);
        if (st->is_compact()) return std::nullopt;
        if (!is_goops_instance(obj) || !v.goops_class_method.is_true()) return std::nullopt;
        auto cv = GoopsClassView::try_from(st->vtable);
        if (!cv || !cv->cpl_contains(v.goops_class_method)) return std::nullopt;
        return GoopsMethodView(st);
    }

    StructObj* raw() const noexcept { return st_; }
    SCM generic_function() const noexcept { return struct_read_scm_slot(st_, SI_GENERIC_FUNCTION, SCM_BOOL_F); }
    SCM specializers() const noexcept { return struct_read_scm_slot(st_, SI_SPECIALIZERS, SCM_EOL); }
    SCM procedure() const noexcept { return struct_read_scm_slot(st_, SI_PROCEDURE, SCM_BOOL_F); }
    SCM code_table() const noexcept { return struct_read_scm_slot(st_, SI_CODE_TABLE, SCM_EOL); }
    bool set_scm_slot(Heap& heap, size_t idx, SCM val) const noexcept {
        return struct_write_scm_slot(heap, st_, idx, val);
    }
};

// ============================================================================
// OperatorVTableView: validated non-compact operator vtable StructObj
// (encapsulates operator procedure slot 3 and operator setter slot 4)
// ============================================================================

class OperatorVTableView {
    StructObj* st_ = nullptr;
    explicit OperatorVTableView(StructObj* st) noexcept : st_(st) {}
public:
    static constexpr size_t INDEX_PROCEDURE = 3;
    static constexpr size_t INDEX_SETTER    = 4;

    static std::optional<OperatorVTableView> try_from_vtable(SCM vt_scm) noexcept {
        if (!is_struct(vt_scm)) return std::nullopt;
        auto* vt = as_obj<StructObj>(vt_scm);
        if (vt->is_compact()) return std::nullopt;
        uint32_t cf = vt->get_vtable_flags();
        if ((cf & CLASSF_OPERATOR) == 0 || (cf & CLASSF_ENTITY) != 0) return std::nullopt;
        return OperatorVTableView(vt);
    }

    static std::optional<OperatorVTableView> try_from_instance(SCM inst_scm) noexcept {
        if (!is_struct(inst_scm)) return std::nullopt;
        auto* st = as_obj<StructObj>(inst_scm);
        if (!is_struct(st->vtable)) return std::nullopt;
        uint32_t of = obj_class_flags(inst_scm);
        if (((of & CLASSF_OPERATOR) == 0 && !st->is_operator) || (of & CLASSF_ENTITY) != 0 || st->is_entity) {
            return std::nullopt;
        }
        auto* vt = as_obj<StructObj>(st->vtable);
        if (vt->is_compact()) return std::nullopt;
        return OperatorVTableView(vt);
    }

    StructObj* raw() const noexcept { return st_; }
    bool has_procedure_slot() const noexcept { return struct_slot_is_scm_readable(st_, INDEX_PROCEDURE); }
    bool has_setter_slot() const noexcept { return struct_slot_is_scm_readable(st_, INDEX_SETTER); }
    SCM procedure() const noexcept { return struct_read_scm_slot(st_, INDEX_PROCEDURE, SCM_BOOL_F); }
    SCM setter() const noexcept { return struct_read_scm_slot(st_, INDEX_SETTER, SCM_BOOL_F); }
    bool set_procedure(Heap& heap, SCM proc) const noexcept {
        return struct_write_scm_slot(heap, st_, INDEX_PROCEDURE, proc);
    }
    bool set_setter(Heap& heap, SCM s) const noexcept {
        return struct_write_scm_slot(heap, st_, INDEX_SETTER, s);
    }
};

} // namespace guile
