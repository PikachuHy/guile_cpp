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
#include "guile_cpp/runtime_views.hpp"
#include <algorithm>
#include <unordered_set>

namespace guile::goops_detail {


// Exact Guile 1.8.8 class layout and slot indices (libguile/goops.h)
constexpr const char* CLASS_CLASS_LAYOUT =
    "prsrpwpopopwururururururururpwpwpwpwpwpwpwpwpwpwpwpw";

constexpr size_t SI_LAYOUT            = 0;
constexpr size_t SI_VTABLE            = 1;
constexpr size_t SI_PRINT             = 2;
constexpr size_t SI_SETTER            = 4;
constexpr size_t SI_GOOPS_FIELDS      = 5;
constexpr size_t SI_REDEFINED         = 5;
constexpr size_t SI_HASHSETS          = 6;  // 8 slots: 6..13
constexpr size_t SI_NAME              = 14;
constexpr size_t SI_DIRECT_SUPERS     = 15;
constexpr size_t SI_DIRECT_SLOTS      = 16;
constexpr size_t SI_DIRECT_SUBCLASSES = 17;
constexpr size_t SI_DIRECT_METHODS    = 18;
constexpr size_t SI_CPL               = 19;
constexpr size_t SI_SLOTS             = 21;
constexpr size_t SI_GETTERS_N_SETTERS = 22;
constexpr size_t SI_NFIELDS           = 24;
constexpr size_t SI_ENVIRONMENT       = 25;
constexpr size_t N_CLASS_SLOTS        = 26;

// Generic function slots
constexpr size_t SI_GF_METHODS       = 0;
constexpr size_t SI_GF_N_SPECIALIZED = 1;
constexpr size_t SI_GF_USED_BY       = 2;
constexpr size_t SI_GF_EXTENDED_BY   = 4;

// Method slots
constexpr size_t SI_M_GENERIC_FUNCTION = 0;
constexpr size_t SI_M_SPECIALIZERS     = 1;
constexpr size_t SI_M_PROCEDURE        = 2;
constexpr size_t SI_M_CODE_TABLE       = 3;

constexpr size_t INITIAL_MCACHE_SIZE = 1;

inline uint64_t get_data_id(StructObj* st) {
    if (st->is_compact()) return reinterpret_cast<uintptr_t>(st);
    if (st->full_data_id() == 0) st->full_data_id() = vm().goops_next_data_id++;
    return st->full_data_id();
}

inline SCM raw_slot(SCM obj, size_t idx) noexcept {
    if (!is_struct(obj)) return SCM_BOOL_F;
    return struct_read_scm_slot(as_obj<StructObj>(obj), idx, SCM_BOOL_F);
}

inline void set_raw_slot(SCM obj, size_t idx, SCM val) {
    if (!is_struct(obj)) return;
    (void)struct_write_scm_slot(vm().heap(), as_obj<StructObj>(obj), idx, val);
}

inline void set_raw_uword(SCM obj, size_t idx, uint64_t val) {
    if (!is_struct(obj)) return;
    (void)struct_write_u64_slot(as_obj<StructObj>(obj), idx, val);
}

inline void set_class_flags(SCM cls, uint32_t f) {
    if (is_struct(cls)) {
        if (auto full = as_obj<StructObj>(cls)->as_full()) full.vtable_flags() |= f;
    }
}

inline void clear_class_flags(SCM cls, uint32_t f) {
    if (is_struct(cls)) {
        if (auto full = as_obj<StructObj>(cls)->as_full()) full.vtable_flags() &= ~f;
    }
}

inline bool cpl_contains(SCM cls, SCM target) noexcept {
    auto cv = GoopsClassView::try_from(cls);
    return cv ? cv->cpl_contains(target) : false;
}

inline bool is_subclass(SCM c1, SCM c2) noexcept {
    return cpl_contains(c1, c2);
}

inline bool is_a_class(SCM x, SCM cls) {
    return is_goops_instance(x) && is_subclass(struct_vtable(x), cls);
}

inline bool is_generic_obj(SCM x) {
    return is_a_class(x, vm().goops_class_generic);
}

inline bool is_pure_generic(SCM x) {
    return is_struct(x) && ((obj_class_flags(x) & CLASSF_PURE_GENERIC) != 0);
}

inline bool is_method_obj(SCM x) {
    return is_a_class(x, vm().goops_class_method);
}

inline bool is_accessor_method(SCM x) {
    return is_struct(x) && ((obj_class_flags(x) & CLASSF_ACCESSOR_METHOD) != 0);
}


// Cross-TU declarations (defined in goops_meta.cpp)
void validate_class(const char* subr, int pos, SCM x);
void validate_instance(const char* subr, int pos, SCM x);
void validate_generic(const char* subr, int pos, SCM x);
void validate_method(const char* subr, int pos, SCM x);
SCM goops_getvar(const char* name);
SCM goops_call_gf1(const char* name, SCM a);
SCM goops_call_gf2(const char* name, SCM a, SCM b);
SCM goops_call_gf3(const char* name, SCM a, SCM b, SCM c);
SCM goops_call_gf4(const char* name, SCM a, SCM b, SCM c, SCM d);
void goops_defvar(SCM sym, SCM val);
SCM test_change_class(SCM obj);
void goops_change_object_class(SCM obj, SCM old_cls, SCM new_cls);
void clear_method_cache(SCM gf);
int64_t effective_gf_n_specialized(SCM gf);
void sync_gf_n_specialized(SCM gf);
SCM i_get_keyword(SCM key, SCM l, int64_t len, SCM default_val, const char* subr);
SCM goops_get_keyword(SCM key, SCM l, SCM default_val);
SCM build_slots_list(SCM dslots, SCM cpl);
SCM get_slot_value(SCM cls, SCM obj, SCM slot_name);
SCM get_slot_value_using_name(SCM cls, SCM obj, SCM slot_name);
SCM set_slot_value(SCM cls, SCM obj, SCM slot_name, SCM val);
SCM set_slot_value_using_name(SCM cls, SCM obj, SCM slot_name, SCM val);
SCM test_slot_existence(SCM cls, SCM obj, SCM slot_name);
SCM goops_slot_ref(SCM obj, SCM slot_name);
SCM goops_slot_ref_opt(SCM obj, SCM slot_name);
SCM goops_slot_set(SCM obj, SCM slot_name, SCM val);
SCM goops_prep_layout(SCM cls);
SCM goops_inherit_magic(SCM cls, SCM dsupers);
SCM goops_allocate_instance(SCM cls, SCM initargs);
SCM make_class_from_template(const char* tpl, const char* type_name, SCM supers, bool applicablep);
SCM goops_make_extended_class(const char* type_name, bool applicablep);
SCM goops_basic_make_class(SCM meta, SCM name, SCM dsupers, SCM dslots);
SCM goops_make(SCM args);
void create_basic_classes();
void create_standard_classes();
void create_port_classes();
void create_struct_classes();
void define_goops_proc(const char* name, int req, int opt, bool rst, SubrFn fn,
                       std::source_location loc = std::source_location::current());

} // namespace guile::goops_detail
