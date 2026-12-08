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
#include <cstring>

namespace guile {

static bool is_tail_prot(char c) {
    return c == 'R' || c == 'W' || c == 'O';
}

void validate_layout_string(std::string_view fields, SCM orig) {
    if (fields.size() % 2 == 1) {
        HandleScope hs(vm().heap());
        Handle h_orig = hs.create(orig);
        vm().misc_error("make-struct-layout", "odd length field specification: ~S", vm().list1(h_orig));
    }
    for (size_t x = 0; x < fields.size(); x += 2) {
        char ftype = fields[x];
        char fprot = fields[x + 1];
        if (ftype != 'u' && ftype != 'p' && ftype != 's') {
            vm().misc_error("make-struct-layout", "unrecognized field type: ~S",
                            vm().list1(imm_char(static_cast<unsigned char>(ftype))));
        }
        if (fprot == 'w') {
            if (ftype == 's') vm().misc_error("make-struct-layout", "self fields not writable");
        } else if (fprot == 'r' || fprot == 'o') {
            // ok
        } else if (is_tail_prot(fprot)) {
            if (ftype == 's') vm().misc_error("make-struct-layout", "self fields not allowed in tail array");
            if (x != fields.size() - 2) vm().misc_error("make-struct-layout", "tail array field must be last field in layout");
        } else {
            vm().misc_error("make-struct-layout", "unrecognized ref specification: ~S",
                            vm().list1(imm_char(static_cast<unsigned char>(fprot))));
        }
    }
}

SCM struct_vtable(SCM s) {
    if (!is_struct(s)) vm().wrong_type_arg("struct-vtable", 1, s, "struct");
    return as_obj<StructObj>(s)->vtable;
}

SCM struct_layout(SCM s) {
    SCM vt = struct_vtable(s);
    if (!is_struct(vt)) return SCM_BOOL_F;
    auto* vto = as_obj<StructObj>(vt);
    if (vto->slots.empty()) return SCM_BOOL_F;
    return SCM(vto->slots[VTABLE_INDEX_LAYOUT]);
}

bool is_struct_vtable(SCM x) {
    return VTableView::try_from(vm(), x).has_value();
}

static void init_struct_fields(StructObj* obj, SCM handle, SCM layout_sym, size_t tail_elts, SCM inits) {
    const std::string& desc = as_obj<SymbolObj>(layout_sym)->name;
    size_t nfields = desc.size() / 2;
    bool has_tail = (nfields > 0 && is_tail_prot(desc[desc.size() - 1]));
    size_t total_slots = has_tail ? (nfields - 1 + 1 + tail_elts) : nfields;
    obj->slots.assign_zero(total_slots);
    if (size_t ob = obj->slots.overflow_bytes()) vm().heap().charge_bytes(ob);
    obj->has_tail = has_tail;
    obj->full_tail_len() = has_tail ? tail_elts : 0;
    obj->full_tail_start() = has_tail ? (nfields - 1) : 0;

    size_t slot_idx = 0;
    SCM cur_init = inits;
    for (size_t f = 0; f < nfields; ++f) {
        char ftype = desc[f * 2];
        char fprot = desc[f * 2 + 1];
        if (is_tail_prot(fprot)) {
            // Store tail length word first, just like Guile 1.8!
            obj->slots.set_u64(slot_idx++, static_cast<uint64_t>(tail_elts));
            char norm_prot = (fprot == 'R') ? 'r' : (fprot == 'W' ? 'w' : 'o');
            for (size_t t = 0; t < tail_elts; ++t) {
                if (ftype == 'u') {
                    if ((norm_prot == 'r' || norm_prot == 'w') && is_pair(cur_init)) {
                        obj->slots.set_u64(slot_idx++, scm_to_uint64(car(cur_init), "make-struct", 3));
                        cur_init = cdr(cur_init);
                    } else {
                        obj->slots.set_u64(slot_idx++, 0);
                    }
                } else if (ftype == 'p') {
                    if ((norm_prot == 'r' || norm_prot == 'w') && is_pair(cur_init)) {
                        obj->slots.set_scm(vm().heap(), obj, slot_idx++, car(cur_init));
                        cur_init = cdr(cur_init);
                    } else {
                        obj->slots.set_scm(vm().heap(), obj, slot_idx++, SCM_BOOL_F);
                    }
                }
            }
            break;
        }
        if (ftype == 'u') {
            if ((fprot == 'r' || fprot == 'w') && is_pair(cur_init)) {
                obj->slots.set_u64(slot_idx++, scm_to_uint64(car(cur_init), "make-struct", 3));
                cur_init = cdr(cur_init);
            } else {
                obj->slots.set_u64(slot_idx++, 0);
            }
        } else if (ftype == 'p') {
            if ((fprot == 'r' || fprot == 'w') && is_pair(cur_init)) {
                obj->slots.set_scm(vm().heap(), obj, slot_idx++, car(cur_init));
                cur_init = cdr(cur_init);
            } else {
                obj->slots.set_scm(vm().heap(), obj, slot_idx++, SCM_BOOL_F);
            }
        } else if (ftype == 's') {
            obj->slots.set_scm(vm().heap(), obj, slot_idx++, handle);
        }
    }
}

bool struct_ensure_vtable_layout_cache(StructObj* vto) noexcept {
    if (!vto || vto->is_compact()) return false;
    if (vto->vt_layout_cached) return true;
    if (vto->slots.size() <= VTABLE_INDEX_LAYOUT) return false;
    SCM layout = SCM(vto->slots[VTABLE_INDEX_LAYOUT]);
    if (!is_symbol(layout)) return false;
    const std::string& desc = as_obj<SymbolObj>(layout)->name;
    if ((desc.size() & 1u) != 0) return false;
    size_t nfields = desc.size() / 2;
    if (nfields > 65535u) return false;
    bool has_tail = false;
    bool all_p_ref = true;
    bool all_pw_set = true;
    for (size_t i = 0; i < nfields; ++i) {
        char ftype = desc[i * 2];
        char fprot = desc[i * 2 + 1];
        if (ftype != 'p' && ftype != 'u' && ftype != 's') return false;
        if (is_tail_prot(fprot)) {
            if (i + 1 != nfields || ftype == 's') return false;
            has_tail = true;
            all_p_ref = false;
            all_pw_set = false;
        } else {
            if (fprot != 'r' && fprot != 'w' && fprot != 'o') return false;
            if (ftype == 's' && fprot == 'w') return false;
            if (ftype != 'p' || (fprot != 'r' && fprot != 'w')) all_p_ref = false;
            if (ftype != 'p' || fprot != 'w') all_pw_set = false;
        }
    }
    vto->full_vt_nfields() = static_cast<uint16_t>(nfields);
    vto->full_vt_has_tail() = has_tail;
    vto->vt_all_p_ref = all_p_ref;
    vto->vt_all_pw_set = all_pw_set;
    vto->vt_layout_cached = true;
    return true;
}

SCM make_struct_raw(SCM vtable, size_t tail_len, const SCM* init_args, size_t n_inits) {
    if (!is_struct_vtable(vtable)) {
        vm().wrong_type_arg("make-struct", 1, vtable, "vtable");
    }
    auto* vto = as_obj<StructObj>(vtable);
    if (tail_len == 0 && vto->get_vtable_flags() == 0 && !vto->is_operator &&
        !is_goops_instance(vtable) && vtable != vm().module_type &&
        struct_ensure_vtable_layout_cache(vto) &&
        !vto->get_vt_has_tail() && vto->vt_all_p_ref &&
        vto->get_vt_nfields() <= InlineStructSlots::INLINE_CAP) [[likely]] {
        auto* st = vm().heap().alloc_compact_struct(
            vtable, vto->get_vt_nfields(), init_args, n_inits);
        return SCM::from_obj(st);
    }
    // General path: build init_list and delegate to make_struct_impl
    HandleScope hs(vm().heap());
    Handle h_vt = hs.create(vtable);
    SCM inits = (n_inits > 0) ? vm().list_n_rooted(init_args, n_inits) : SCM_EOL;
    return make_struct_impl(h_vt.get(), tail_len, inits);
}

SCM make_struct_impl(SCM vtable, size_t tail_len, SCM init_list) {
    if (!is_struct_vtable(vtable)) {
        vm().wrong_type_arg("make-struct", 1, vtable, "vtable");
    }
    HandleScope hs(vm().heap());
    Handle h_vt = hs.create(vtable);
    Handle h_inits = hs.create(init_list);
    auto* vto = as_obj<StructObj>(h_vt.get());
    Handle h_layout = hs.create(SCM(vto->slots[VTABLE_INDEX_LAYOUT]));
    if (!is_symbol(h_layout.get())) {
        vm().misc_error("make-struct", "invalid vtable layout");
    }
    const std::string& desc = as_obj<SymbolObj>(h_layout.get())->name;
    validate_layout_string(desc, h_layout.get());
    bool has_tail = (!desc.empty() && is_tail_prot(desc.back()));
    if (!has_tail && tail_len != 0) {
        vm().misc_error("make-struct", "tail array not allowed unless layout ends with R, W, or O");
    }
    size_t nfields = desc.size() / 2;
    size_t total_slots = has_tail ? (nfields + tail_len) : nfields;
    if (tail_len > (1ULL << 26) || total_slots > (1ULL << 26)) {
        vm().out_of_range("make-struct", vm().make_integer(static_cast<int64_t>(tail_len)));
    }

    auto* st = vm().heap().alloc<StructObj>();
    Handle h_st = hs.create(SCM::from_obj(st));
    vto = as_obj<StructObj>(h_vt.get());
    st->vtable.set(vm().heap(), st, h_vt.get());
    if (vto->get_vtable_flags() & CLASSF_ENTITY) {
        st->is_entity = true;
    }
    if (h_vt.get() == vm().metaclass_operator || (vto->get_vtable_flags() & CLASSF_OP_METACLASS) != 0) {
        st->full_vtable_flags() |= CLASSF_OPERATOR;
    }
    try {
        init_struct_fields(st, h_st.get(), h_layout.get(), tail_len, h_inits.get());
    } catch (const std::bad_alloc&) {
        vm().out_of_range("make-struct", vm().make_integer(static_cast<int64_t>(tail_len)));
    }
    st = as_obj<StructObj>(h_st.get());
    if (h_vt.get() == vm().module_type) {
        if (auto mv = ModuleView::try_from(vm(), h_st.get())) {
            SCM ob = mv->obarray();
            if (is_hashtable(ob)) {
                vm().mark_module_obarray(as_obj<HashTableObj>(ob));
            }
            vm().mark_module_uses_list(mv->uses());
        }
    }
    return h_st.get();
}

SCM make_vtable_vtable_impl(SCM extra_fields, size_t tail_len, SCM init_list) {
    if (!is_string(extra_fields)) {
        vm().wrong_type_arg("make-vtable-vtable", 1, extra_fields, "string");
    }
    HandleScope hs(vm().heap());
    Handle h_inits = hs.create(init_list);
    std::string full_desc = as_obj<StringObj>(vm().required_vtable_fields)->to_std_string() +
                            as_obj<StringObj>(extra_fields)->to_std_string();
    SCM full_str = vm().make_string(full_desc);
    validate_layout_string(full_desc, full_str);
    bool has_tail = (!full_desc.empty() && is_tail_prot(full_desc.back()));
    if (!has_tail && tail_len != 0) {
        vm().misc_error("make-vtable-vtable", "tail array not allowed unless layout ends with R, W, or O");
    }
    size_t nfields = full_desc.size() / 2;
    size_t total_slots = has_tail ? (nfields + tail_len) : nfields;
    if (tail_len > (1ULL << 26) || total_slots > (1ULL << 26)) {
        vm().out_of_range("make-vtable-vtable", vm().make_integer(static_cast<int64_t>(tail_len)));
    }
    Handle h_layout = hs.create(vm().make_symbol(full_desc));

    auto* vt = vm().heap().alloc<StructObj>();
    Handle h_vt = hs.create(SCM::from_obj(vt));
    vt->vtable.set(vm().heap(), vt, h_vt.get()); // A vtable-vtable is its own vtable!
    SCM all_inits = vm().cons(h_layout, h_inits);
    vt = as_obj<StructObj>(h_vt.get());
    try {
        init_struct_fields(vt, h_vt.get(), h_layout.get(), tail_len, all_inits);
    } catch (const std::bad_alloc&) {
        vm().out_of_range("make-vtable-vtable", vm().make_integer(static_cast<int64_t>(tail_len)));
    }
    return h_vt.get();
}

SCM struct_ref(SCM handle, size_t p) {
    if (!is_struct(handle)) vm().wrong_type_arg("struct-ref", 1, handle, "struct");
    auto* st = as_obj<StructObj>(handle);
    SCM layout = struct_layout(handle);
    if (!is_symbol(layout)) vm().misc_error("struct-ref", "invalid struct layout");
    const std::string& desc = as_obj<SymbolObj>(layout)->name;
    auto sd = decode_struct_slot(st, desc, p);
    if (!sd) {
        vm().out_of_range("struct-ref", vm().make_uinteger(p));
    }
    bool readable = (sd->is_tail_len || sd->is_tail_elem)
                        ? (sd->prot == 'R' || sd->prot == 'W')
                        : (sd->prot == 'r' || sd->prot == 'w');
    if (!readable) {
        HandleScope hs(vm().heap());
        Handle h_p = hs.create(vm().make_uinteger(p));
        vm().misc_error("struct-ref", "ref denied for field ~A", vm().list1(h_p));
    }
    if (sd->is_tail_len) {
        // Reading the tail length word returns the length integer
        return vm().make_uinteger(st->get_tail_len());
    }

    if (sd->type == 'u') return vm().make_uinteger(st->slots[p]);
    return SCM(st->slots[p]);
}

void struct_notify_slot_mutated(StructObj* st, size_t p, SCM val, SCM old_val) noexcept {
    auto& v = vm();
    if (p == VTABLE_INDEX_LAYOUT &&
        (st->vt_layout_cached ||
         (is_symbol(old_val) && VTableView::has_vtable_metaclass(v, st)))) {
        st->vt_layout_cached = false;
        v.invalidate_jit_all();
    }
    if (p == GoopsClassView::SI_REDEFINED && !st->is_compact() &&
        is_goops_class(SCM::from_obj(st)) && val.is_true() && !val.is_unbound()) {
        st->full_vtable_flags() &= ~CLASSF_GOOPS_VALID;
        v.invalidate_goops_classes();
    }
    if (st->vtable == v.module_type) {
        if (p == 0 && is_hashtable(val)) {
            v.mark_module_obarray(as_obj<HashTableObj>(val));
        } else if (p == 1) {
            v.mark_module_uses_list(val);
        }
        if (p <= 2) {
            bool root_obarray_changed =
                (p == 0 && v.module_system_booted && is_variable(v.the_root_module_var) &&
                 as_obj<VariableObj>(v.the_root_module_var)->value == SCM::from_obj(st));
            v.invalidate_module_graph(root_obarray_changed);
        }
    }
}

void struct_set(SCM handle, size_t p, SCM val) {
    if (!is_struct(handle)) vm().wrong_type_arg("struct-set!", 1, handle, "struct");
    auto* st = as_obj<StructObj>(handle);
    SCM layout = struct_layout(handle);
    if (!is_symbol(layout)) vm().misc_error("struct-set!", "invalid struct layout");
    const std::string& desc = as_obj<SymbolObj>(layout)->name;
    if (p >= st->slots.size()) {
        vm().out_of_range("struct-set!", vm().make_uinteger(p));
    }
    auto sd = decode_struct_slot(st, desc, p);
    bool writable = sd && !sd->is_tail_len && (sd->is_tail_elem ? (sd->prot == 'W') : (sd->prot == 'w'));
    if (!writable) {
        HandleScope hs(vm().heap());
        Handle h_p = hs.create(vm().make_uinteger(p));
        vm().misc_error("struct-set!", "set! denied for field ~A", vm().list1(h_p));
    }

    if (sd->type == 'u') {
        st->slots.set_u64(p, scm_to_uint64(val, "struct-set!", 3));
    } else if (sd->type == 'p') {
        SCM old_val = SCM(st->slots[p]);
        st->slots.set_scm(vm().heap(), st, p, val);
        struct_notify_slot_mutated(st, p, val, old_val);
    } else {
        vm().misc_error("struct-set!", "self fields immutable");
    }
}

SCM struct_create_handle(SCM vt) {
    HandleScope hs(vm().heap());
    Handle h = hs.create(hash_create_handle(vm().struct_table, vt, SCM_BOOL_F, HashMode::Eq));
    if (cdr(h.get()).is_false()) {
        Handle h_cell = hs.create(vm().cons(SCM_BOOL_F_R, SCM_BOOL_F_R));
        set_cdr(h, h_cell);
    }
    return h.get();
}

SCM struct_vtable_name(SCM vt) {
    if (!is_struct_vtable(vt)) vm().wrong_type_arg("struct-vtable-name", 1, vt, "vtable");
    SCM h = struct_create_handle(vt);
    return car(cdr(h));
}

void set_struct_vtable_name(SCM vt, SCM name) {
    if (!is_struct_vtable(vt)) vm().wrong_type_arg("set-struct-vtable-name!", 1, vt, "vtable");
    if (!is_symbol(name)) vm().wrong_type_arg("set-struct-vtable-name!", 2, name, "symbol");
    HandleScope hs(vm().heap());
    Handle h_name = hs.create(name);
    Handle h = hs.create(struct_create_handle(vt));
    Handle h_cell = hs.create(cdr(h.get()));
    set_car(h_cell, h_name);
}

bool struct_equal(SCM a, SCM b, int depth) {
    if (a == b) return true;
    if (depth > 1000) return true;
    auto* sa = as_obj<StructObj>(a);
    auto* sb = as_obj<StructObj>(b);
    if (sa->vtable != sb->vtable) return false;
    size_t nslots = sa->slots.size();
    if (nslots != sb->slots.size()) return false;
    SCM layout = struct_layout(a);
    if (!is_symbol(layout)) return false;
    HandleScope hs(vm().heap());
    Handle h_a = hs.create(a);
    Handle h_b = hs.create(b);
    for (size_t i = 0; i < nslots; ++i) {
        sa = as_obj<StructObj>(h_a.get());
        sb = as_obj<StructObj>(h_b.get());
        if (sa->vtable != sb->vtable) return false;
        if (i >= sa->slots.size() || i >= sb->slots.size()) return false;
        SCM cur_layout = struct_layout(h_a.get());
        if (!is_symbol(cur_layout)) return false;
        const std::string& desc = as_obj<SymbolObj>(cur_layout)->name;
        auto sd = decode_struct_slot(sa, desc, i);
        if (!sd) return false;
        if (sd->is_tail_len || sd->type == 'u') {
            if (sa->slots[i] != sb->slots[i]) return false;
        } else if (sd->type == 's') {
            continue; // self reference
        } else {
            if (!scm_equal_rec(SCM(sa->slots[i]), SCM(sb->slots[i]), depth + 1)) return false;
        }
    }
    return true;
}

void VM::init_struct() {
    struct_table = make_hashtable(31, WeakKind::KeyAlist);
    required_vtable_fields = make_string("prsrpw");
    vtable_vtable_no_extra = make_vtable_vtable_impl(make_string(""), 0, SCM_EOL);

    define("vtable-index-layout",  make_integer(VTABLE_INDEX_LAYOUT));
    define("vtable-index-vtable",  make_integer(VTABLE_INDEX_VTABLE));
    define("vtable-index-printer", make_integer(VTABLE_INDEX_PRINTER));
    define("vtable-offset-user",   make_integer(VTABLE_OFFSET_USER));

    define_proc("make-struct-layout", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("make-struct-layout", 1, a[0], "string");
        PinnedStringView pinned(a[0]);
        auto sv = pinned.view();
        validate_layout_string(sv, a[0]);
        return make_symbol(sv);
    });

    define_proc("struct?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_struct(a[0]));
    });

    define_proc("struct-vtable?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_struct_vtable(a[0]));
    });

    SCM p_make_struct = define_proc("make-struct", 2, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (nargs < 2) wrong_num_args("make-struct", SCM_BOOL_F);
        if (!is_struct_vtable(a[0])) wrong_type_arg("make-struct", 1, a[0], "vtable");
        int64_t tlen = scm_to_int64(a[1], "make-struct", 2);
        if (tlen < 0) out_of_range("make-struct", a[1]);
        return make_struct_raw(a[0], static_cast<size_t>(tlen), a + 2, nargs - 2);
    });
    as_obj<SubrObj>(p_make_struct)->raw_varargs = true;

    define_proc("make-vtable-vtable", 2, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("make-vtable-vtable", 1, a[0], "string");
        int64_t tlen = scm_to_int64(a[1], "make-vtable-vtable", 2);
        if (tlen < 0) out_of_range("make-vtable-vtable", a[1]);
        SCM inits = nargs > 2 ? a[2] : SCM_EOL;
        return make_vtable_vtable_impl(a[0], static_cast<size_t>(tlen), inits);
    });

    define_proc("make-vtable", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("make-vtable", 1, a[0], "string");
        HandleScope hs(heap_);
        Handle h_printer = hs.create((nargs >= 2 && !a[1].is_undefined()) ? a[1] : SCM_BOOL_F);
        std::string desc = as_obj<StringObj>(a[0])->to_std_string();
        validate_layout_string(desc, a[0]);
        Handle h_layout = hs.create(make_symbol(desc));
        return make_struct_impl(vtable_vtable_no_extra, 0, list2(h_layout, h_printer));
    });

    define_proc("struct-ref", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_struct(a[0])) wrong_type_arg("struct-ref", 1, a[0], "struct");
        int64_t pos = scm_to_int64(a[1], "struct-ref", 2);
        if (pos < 0) out_of_range("struct-ref", a[1]);
        return struct_ref(a[0], static_cast<size_t>(pos));
    });

    define_proc("struct-set!", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_struct(a[0])) wrong_type_arg("struct-set!", 1, a[0], "struct");
        int64_t pos = scm_to_int64(a[1], "struct-set!", 2);
        if (pos < 0) out_of_range("struct-set!", a[1]);
        struct_set(a[0], static_cast<size_t>(pos), a[2]);
        return a[2];
    });

    define_proc("struct-vtable", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return struct_vtable(a[0]);
    });

    define_proc("struct-vtable-tag", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_struct_vtable(a[0])) wrong_type_arg("struct-vtable-tag", 1, a[0], "vtable");
        return make_uinteger(a[0].bits >> 3);
    });

    define_proc("struct-vtable-name", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return struct_vtable_name(a[0]);
    });

    define_proc("set-struct-vtable-name!", 2, 0, false, [](const SCM* a, size_t) -> SCM {
        set_struct_vtable_name(a[0], a[1]);
        return SCM_UNSPECIFIED;
    });

    // Entities & Operators (objects.c)
    {
        HandleScope hs_ent(heap_);
        Handle h_empty = hs_ent.create(make_string(""));
        Handle h_inits = hs_ent.create(list3(SCM_BOOL_F_R, SCM_EOL_R, SCM_EOL_R));
        metaclass_standard = make_vtable_vtable_impl(h_empty.get(), 0, h_inits.get());
        Handle h_popo = hs_ent.create(make_string("popo"));
        Handle h_inits2 = hs_ent.create(list3(SCM_BOOL_F_R, SCM_EOL_R, SCM_EOL_R));
        metaclass_operator = make_vtable_vtable_impl(h_popo.get(), 0, h_inits2.get());
        as_obj<StructObj>(metaclass_operator)->full_vtable_flags() |= CLASSF_OP_METACLASS;
        Handle h_entity_layout = hs_ent.create(make_symbol(""));
        SCM entity_cls = make_struct_impl(metaclass_standard, 0, list4(h_entity_layout, SCM_BOOL_F_R, SCM_EOL_R, SCM_EOL_R));
        as_obj<StructObj>(entity_cls)->full_vtable_flags() |= (CLASSF_OPERATOR | CLASSF_ENTITY);
        define("<class>", metaclass_standard);
        define("<operator-class>", metaclass_operator);
        define("<entity>", entity_cls);
    }

    define_proc("entity?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_struct(a[0]) &&
            ((obj_class_flags(a[0]) & CLASSF_ENTITY) != 0 || as_obj<StructObj>(a[0])->is_entity));
    });
    define_proc("operator?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        if (!is_struct(a[0])) return SCM_BOOL_F;
        uint32_t f = obj_class_flags(a[0]);
        return SCM::from_bool(((f & CLASSF_OPERATOR) != 0 && (f & CLASSF_ENTITY) == 0) ||
                              (as_obj<StructObj>(a[0])->is_operator && !as_obj<StructObj>(a[0])->is_entity));
    });
    define_proc("valid-object-procedure?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_closure(a[0]) || is_subr(a[0]));
    });
    define_proc("set-object-procedure!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_struct(a[0])) wrong_type_arg("set-object-procedure!", 1, a[0], "entity");
        auto* st = as_obj<StructObj>(a[0]);
        uint32_t cf = struct_class_flags(a[0]);
        uint32_t of = obj_class_flags(a[0]);
        bool is_ent = (of & CLASSF_ENTITY) != 0 || st->is_entity;
        bool is_op_cls = (cf & CLASSF_OPERATOR) != 0 && (cf & CLASSF_ENTITY) == 0;
        if (!is_ent && !is_op_cls) {
            wrong_type_arg("set-object-procedure!", 1, a[0], "entity or operator class");
        }
        if (is_ent && (of & CLASSF_PURE_GENERIC) != 0) {
            wrong_type_arg("set-object-procedure!", 1, a[0], "non-generic entity");
        }
        if (!is_closure(a[1]) && !is_subr(a[1])) {
            wrong_type_arg("set-object-procedure!", 2, a[1], "procedure");
        }
        auto full = st->as_full();
        if (!full) {
            wrong_type_arg("set-object-procedure!", 1, a[0], "entity or operator class");
        }
        if (is_ent) {
            st->is_entity = true;
            full.entity_proc().set(heap_, st, a[1]);
        } else {
            auto opv = OperatorVTableView::try_from_vtable(a[0]);
            if (!opv || !opv->set_procedure(heap_, a[1])) {
                wrong_type_arg("set-object-procedure!", 1, a[0], "entity or operator class");
            }
            full.entity_proc().set(heap_, st, a[1]);
        }
        full.gf_cache_tag().set(heap_, st, SCM_UNDEFINED);
        return SCM_UNSPECIFIED;
    });
    define_proc("object-procedure", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_struct(a[0])) wrong_type_arg("object-procedure", 1, a[0], "entity");
        auto* st = as_obj<StructObj>(a[0]);
        uint32_t of = obj_class_flags(a[0]);
        if ((of & CLASSF_ENTITY) != 0 || st->is_entity) return st->get_entity_proc();
        if (auto opv = OperatorVTableView::try_from_instance(a[0]); opv && opv->has_procedure_slot()) {
            return opv->procedure();
        }
        if (auto opv = OperatorVTableView::try_from_vtable(a[0]); opv && opv->has_procedure_slot()) {
            return opv->procedure();
        }
        wrong_type_arg("object-procedure", 1, a[0], "entity or operator class");
    });
    define_proc("make-class-object", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        auto mv = VTableView::try_from(*this, a[0]);
        if (!mv) wrong_type_arg("make-class-object", 1, a[0], "vtable");
        const std::string& mlay = mv->layout_name();
        std::string req_lay = as_obj<StringObj>(required_vtable_fields)->to_std_string();
        if (mlay.size() < req_lay.size() || mlay.compare(0, req_lay.size(), req_lay) != 0) {
            wrong_type_arg("make-class-object", 1, a[0], "metaclass");
        }
        if (!is_string(a[1])) wrong_type_arg("make-class-object", 2, a[1], "string");
        HandleScope hs(heap_);
        Handle h_meta = hs.create(a[0]);
        std::string desc = as_obj<StringObj>(a[1])->to_std_string();
        validate_layout_string(desc, a[1]);
        Handle h_layout = hs.create(make_symbol(desc));
        SCM c = make_struct_impl(h_meta.get(), 0, list4(h_layout, SCM_BOOL_F_R, SCM_EOL_R, SCM_EOL_R));
        if (h_meta.get() == metaclass_operator ||
            (as_obj<StructObj>(h_meta.get())->get_vtable_flags() & CLASSF_OP_METACLASS) != 0) {
            as_obj<StructObj>(c)->full_vtable_flags() |= CLASSF_OPERATOR;
        }
        return c;
    });
    define_proc("make-subclass-object", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        auto pv = VTableView::try_from(*this, a[0]);
        if (!pv) wrong_type_arg("make-subclass-object", 1, a[0], "vtable");
        if (!is_string(a[1])) wrong_type_arg("make-subclass-object", 2, a[1], "string");
        HandleScope hs(heap_);
        Handle h_parent = hs.create(a[0]);
        SCM pl = pv->layout();
        validate_layout_string(as_obj<SymbolObj>(pl)->name, pl);
        std::string combined = as_obj<SymbolObj>(pl)->name + as_obj<StringObj>(a[1])->to_std_string();
        SCM combined_str = make_string(combined);
        validate_layout_string(combined, combined_str);
        Handle h_layout = hs.create(make_symbol(combined));
        SCM inits = list4(h_layout, SCM_BOOL_F_R, SCM_EOL_R, SCM_EOL_R);
        SCM c = make_struct_impl(as_obj<StructObj>(h_parent.get())->vtable, 0, inits);
        uint32_t pflags = as_obj<StructObj>(h_parent.get())->get_vtable_flags();
        if (pflags & CLASSF_OP_METACLASS) {
            as_obj<StructObj>(c)->full_vtable_flags() |= CLASSF_OP_METACLASS;
            as_obj<StructObj>(c)->full_vtable_flags() &= ~CLASSF_OPERATOR;
        } else {
            as_obj<StructObj>(c)->full_vtable_flags() |= (pflags & (CLASSF_OPERATOR | CLASSF_ENTITY));
        }
        return c;
    });
}

} // namespace guile
