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

// GOOPS metaclass, CPL, slot layout, and bootstrap class creation.

#include "goops_internal.hpp"
#include <random>

namespace guile::goops_detail {

namespace {
thread_local std::mt19937 g_goops_rng(0x474F4F50u); // "GOOP"
} // namespace

void validate_class(const char* subr, int pos, SCM x) {
    if (!is_goops_class(x)) vm().wrong_type_arg(subr, pos, x, "class");
}

void validate_instance(const char* subr, int pos, SCM x) {
    if (!is_goops_instance(x)) vm().wrong_type_arg(subr, pos, x, "instance");
}

void validate_generic(const char* subr, int pos, SCM x) {
    if (!is_generic_obj(x)) vm().wrong_type_arg(subr, pos, x, "generic function");
}

void validate_method(const char* subr, int pos, SCM x) {
    if (!is_method_obj(x)) vm().wrong_type_arg(subr, pos, x, "method");
}

// Look up a variable in (oop goops) module
SCM goops_getvar(const char* name) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_sym = hs.create(v.make_symbol(name));
    SCM var = v.eval_closure_lookup(v.goops_lookup_closure, h_sym.get(), false);
    if (is_variable(var) && !as_obj<VariableObj>(var)->value.is_undefined()) {
        return as_obj<VariableObj>(var)->value;
    }
    v.error(v.sym_unbound_variable, nullptr, "Unbound variable: ~S", v.list1(h_sym));
}

SCM goops_call_gf1(const char* name, SCM a) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_a = hs.create(a);
    SCM gf = goops_getvar(name);
    return v.call1(gf, h_a.get());
}
SCM goops_call_gf2(const char* name, SCM a, SCM b) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_a = hs.create(a);
    Handle h_b = hs.create(b);
    SCM gf = goops_getvar(name);
    return v.call2(gf, h_a.get(), h_b.get());
}
SCM goops_call_gf3(const char* name, SCM a, SCM b, SCM c) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_a = hs.create(a);
    Handle h_b = hs.create(b);
    Handle h_c = hs.create(c);
    SCM gf = goops_getvar(name);
    return v.call3(gf, h_a.get(), h_b.get(), h_c.get());
}
SCM goops_call_gf4(const char* name, SCM a, SCM b, SCM c, SCM d) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_a = hs.create(a);
    Handle h_b = hs.create(b);
    Handle h_c = hs.create(c);
    Handle h_d = hs.create(d);
    SCM gf = goops_getvar(name);
    return v.call4(gf, h_a.get(), h_b.get(), h_c.get(), h_d.get());
}

void goops_defvar(SCM sym, SCM val) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_sym = hs.create(sym);
    Handle h_val = hs.create(val);
    Handle h_defpub = hs.create(v.make_symbol("define-public"));
    Handle h_quoted = hs.create(v.list2(RootedScm::from_rooted(v.sym_quote), h_val));
    Handle h_form = hs.create(v.list3(h_defpub, h_sym, h_quoted));
    Handle h_lc = hs.create(v.module_lookup_closure(v.goops_module));
    SCM env = v.cons(h_lc, SCM_EOL_R);
    v.eval(h_form.get(), env);
}

// Forward declarations
SCM goops_slot_ref(SCM obj, SCM slot_name);
SCM goops_slot_set(SCM obj, SCM slot_name, SCM val);
SCM goops_allocate_instance(SCM cls, SCM initargs);
SCM goops_make(SCM args);
SCM goops_basic_make_class(SCM meta, SCM name, SCM dsupers, SCM dslots);
SCM goops_make_extended_class(const char* type_name, bool applicablep);
void goops_change_object_class(SCM obj, SCM old_cls, SCM new_cls);

SCM test_change_class(SCM obj) {
    SCM cls = struct_vtable(obj);
    if (auto cv = GoopsClassView::try_from(cls)) {
        SCM redef = cv->redefined();
        if (redef.is_true() && !redef.is_unbound()) {
            goops_change_object_class(obj, cls, redef);
            cls = struct_vtable(obj);
        }
    }
    return cls;
}

void goops_change_object_class(SCM obj, SCM /*old_cls*/, SCM new_cls) {
    auto& hell = vm().goops_hell;
    uint64_t did = get_data_id(as_obj<StructObj>(obj));
    for (uint64_t id : hell) {
        if (id == did) return; // already undergoing class change
    }
    hell.push_back(did);
    struct Guard {
        std::vector<uint64_t>& h;
        uint64_t id;
        ~Guard() {
            auto it = std::find(h.begin(), h.end(), id);
            if (it != h.end()) h.erase(it);
        }
    } guard{hell, did};
    goops_call_gf2("change-class", obj, new_cls);
}

void prep_hashsets(SCM cls) {
    if (!is_struct(cls)) return;
    auto* st = as_obj<StructObj>(cls);
    if (st->is_compact() || st->slots.size() < SI_HASHSETS + 8) return;
    SCM layout = struct_layout(cls);
    if (!is_symbol(layout)) return;
    const std::string& desc = as_obj<SymbolObj>(layout)->name;
    for (size_t i = 0; i < 8; ++i) {
        auto sd = decode_struct_slot(st, desc, SI_HASHSETS + i);
        if (!sd || sd->type != 'u') return;
    }
    for (size_t i = 0; i < 8; ++i) {
        set_raw_uword(cls, SI_HASHSETS + i, static_cast<uint64_t>(g_goops_rng()));
    }
}

static int64_t effective_gf_n_specialized_rec(SCM gf, std::unordered_set<uint64_t>& visited) {
    auto& v = vm();
    v.check_c_stack();
    auto gv = GoopsGenericView::try_from(v, gf);
    if (!gv) return 0;
    uint64_t did = get_data_id(gv->raw());
    if (!visited.insert(did).second) return 0;
    int64_t best = 0;
    SCM ns = gv->n_specialized();
    if (ns.is_fixnum() && ns.to_fixnum() > best) best = ns.to_fixnum();
    if (v.goops_class_extended_generic.is_true() && is_a_class(gf, v.goops_class_extended_generic)) {
        HandleScope hs(v.heap());
        Handle h_gf = hs.create(gf);
        Handle h_exts = hs.create(goops_slot_ref_opt(h_gf.get(), v.make_symbol("extends")));
        for (RootedListIter it(hs, h_exts.get()); it.has_next(); it.advance()) {
            int64_t sub = effective_gf_n_specialized_rec(it.current(), visited);
            if (sub > best) best = sub;
        }
    }
    return best;
}

int64_t effective_gf_n_specialized(SCM gf) {
    std::unordered_set<uint64_t> visited;
    return effective_gf_n_specialized_rec(gf, visited);
}

void sync_gf_n_specialized(SCM gf) {
    auto& v = vm();
    auto gv = GoopsGenericView::try_from(v, gf);
    if (!gv) return;
    HandleScope hs(v.heap());
    Handle h_gf = hs.create(gf);
    int64_t eff = effective_gf_n_specialized(h_gf.get());
    SCM cur_ns = gv->n_specialized();
    if (!cur_ns.is_fixnum() || cur_ns.to_fixnum() < eff) {
        if (as_obj<StructObj>(h_gf.get())->slots.size() > SI_GF_N_SPECIALIZED) {
            set_raw_slot(h_gf.get(), SI_GF_N_SPECIALIZED, SCM::from_fixnum(eff));
        }
    }
    SCM cache = as_obj<StructObj>(h_gf.get())->get_entity_proc();
    if (auto mcv = MethodCacheView::try_from(cache)) {
        if (mcv->n_specialized() < eff) {
            clear_method_cache(h_gf.get());
        }
    }
}

SCM goops_make_method_cache(SCM gf) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_gf = hs.create(gf);
    Handle h_dispatch = hs.create(v.make_symbol("#@dispatch"));
    Handle h_args = hs.create(v.make_symbol("args"));
    int64_t eff = effective_gf_n_specialized(h_gf.get());
    if (eff < 0) eff = 0;
    Handle h_nspec = hs.create(SCM::from_fixnum(eff));
    Handle h_vec = hs.create(v.make_vector(INITIAL_MCACHE_SIZE, v.goops_list_of_no_method));
    Handle h_body = hs.create(v.list4(h_args, h_nspec, h_vec, h_gf));
    return v.cons(h_dispatch, h_body);
}

void clear_method_cache(SCM gf) {
    if (!is_struct(gf) || as_obj<StructObj>(gf)->is_compact()) return;
    HandleScope hs(vm().heap());
    Handle h_gf = hs.create(gf);
    SCM cache = goops_make_method_cache(h_gf.get());
    auto* so = as_obj<StructObj>(h_gf.get());
    if (so->is_compact()) return;
    auto& h = vm().heap();
    so->full_entity_proc().set(h, so, cache);
    so->full_gf_cache_tag().set(h, so, SCM_BOOL_F);
    so->full_gf_cache_cls0().set(h, so, SCM_BOOL_F);
    so->full_gf_cache_cls1().set(h, so, SCM_UNDEFINED);
    so->full_gf_cache_clo().set(h, so, SCM_BOOL_F);
    set_raw_slot(h_gf.get(), SI_GF_USED_BY, SCM_BOOL_F);
}

// ============================================================================
// Keyword lookup (scm_i_get_keyword / scm_get_keyword)
// ============================================================================

SCM i_get_keyword(SCM key, SCM l, int64_t len, SCM default_val, const char* subr) {
    if (len < 0 || (len & 1) != 0) {
        HandleScope hs(vm().heap());
        Handle h_l = hs.create(l);
        vm().misc_error(subr, "Bad keyword-value list: ~S", vm().list1(h_l));
    }
    for (int64_t i = 0; i < len; i += 2) {
        if (!is_pair(l) || !is_pair(cdr(l))) {
            HandleScope hs(vm().heap());
            Handle h_l = hs.create(l);
            vm().misc_error(subr, "Bad keyword-value list: ~S", vm().list1(h_l));
        }
        SCM obj = car(l);
        if (!is_keyword(obj)) {
            HandleScope hs(vm().heap());
            Handle h_obj = hs.create(obj);
            vm().misc_error(subr, "bad keyword: ~S", vm().list1(h_obj));
        } else if (obj == key) {
            return car(cdr(l));
        } else {
            l = cdr(cdr(l));
        }
    }
    return default_val;
}

SCM goops_get_keyword(SCM key, SCM l, SCM default_val) {
    if (!is_keyword(key)) vm().wrong_type_arg("get-keyword", 1, key, "keyword");
    int64_t len = scm_ilength(l);
    if (len < 0 || (len & 1) != 0) {
        HandleScope hs(vm().heap());
        Handle h_l = hs.create(l);
        vm().misc_error("get-keyword", "Bad keyword-value list: ~S", vm().list1(h_l));
    }
    return i_get_keyword(key, l, len, default_val, "get-keyword");
}

// ============================================================================
// Boot-time CPL, slots, getters-n-setters
// ============================================================================

SCM filter_cpl(SCM ls) {
    HandleScope hs(vm().heap());
    Handle h_res = hs.create(SCM_EOL);
    Handle h_el = hs.create(SCM_BOOL_F);
    for (RootedListIter it(hs, ls); it.has_next(); it.advance()) {
        h_el.set(it.current());
        if (scm_memq(h_el.get(), h_res.get()).is_false()) {
            h_res.set(vm().cons(h_el, h_res));
        }
    }
    return h_res.get();
}

static SCM compute_cpl_rec(SCM cls, std::unordered_set<uint64_t>& visited) {
    auto& v = vm();
    v.check_c_stack();
    if (!is_struct(cls) || as_obj<StructObj>(cls)->is_compact()) return SCM_EOL;
    uint64_t did = get_data_id(as_obj<StructObj>(cls));
    if (!visited.insert(did).second) return SCM_EOL;
    HandleScope hs(v.heap());
    Handle h_cls = hs.create(cls);
    Handle h_supers = hs.create(raw_slot(h_cls.get(), SI_DIRECT_SUPERS));
    // map compute_cpl_rec over supers (cycle-safe)
    Handle h_mapped = hs.create(SCM_EOL);
    Handle h_tail = hs.create(SCM_EOL);
    Handle h_sub = hs.create(SCM_EOL);
    Handle h_cell = hs.create(SCM_EOL);
    for (RootedListIter it(hs, h_supers.get()); it.has_next(); it.advance()) {
        h_sub.set(compute_cpl_rec(it.current(), visited));
        h_cell.set(v.cons(h_sub, SCM_EOL_R));
        if (h_mapped.get().is_null()) {
            h_mapped.set(h_cell.get());
            h_tail.set(h_cell.get());
        } else {
            set_cdr(h_tail, h_cell);
            h_tail.set(h_cell.get());
        }
    }
    // append (cons (cons cls supers) mapped)
    Handle h_cls_supers = hs.create(v.cons(h_cls, h_supers));
    Handle h_all_lists = hs.create(v.cons(h_cls_supers, h_mapped));
    Handle h_flat = hs.create(SCM_EOL);
    Handle h_ftail = hs.create(SCM_EOL);
    Handle h_elt = hs.create(SCM_EOL);
    for (RootedListIter lit(hs, h_all_lists.get()); lit.has_next(); lit.advance()) {
        for (RootedListIter eit(hs, lit.current()); eit.has_next(); eit.advance()) {
            h_elt.set(eit.current());
            h_cell.set(v.cons(h_elt, SCM_EOL_R));
            if (h_flat.get().is_null()) {
                h_flat.set(h_cell.get());
                h_ftail.set(h_cell.get());
            } else {
                set_cdr(h_ftail, h_cell);
                h_ftail.set(h_cell.get());
            }
        }
    }
    return scm_reverse_x(filter_cpl(h_flat.get()), SCM_EOL);
}

SCM compute_cpl(SCM cls) {
    auto& v = vm();
    if (v.goops_loaded) {
        return goops_call_gf1("compute-cpl", cls);
    }
    std::unordered_set<uint64_t> visited;
    return compute_cpl_rec(cls, visited);
}

SCM remove_duplicate_slots(SCM l, SCM res, SCM seen) {
    HandleScope hs(vm().heap());
    Handle h_l = hs.create(l);
    Handle h_res = hs.create(res);
    Handle h_seen = hs.create(seen);
    Handle h_entry = hs.create(SCM_EOL);
    Handle h_tmp = hs.create(SCM_EOL);
    while (is_pair(h_l.get())) {
        h_entry.set(car(h_l.get()));
        if (!is_pair(h_entry.get())) vm().misc_error("%compute-slots", "bad slot definition ~S", vm().list1(h_entry));
        h_tmp.set(car(h_entry.get()));
        if (!is_symbol(h_tmp.get())) vm().misc_error("%compute-slots", "bad slot name ~S", vm().list1(h_tmp));
        if (scm_memq(h_tmp.get(), h_seen.get()).is_false()) {
            h_res.set(vm().cons(h_entry, h_res));
            h_seen.set(vm().cons(h_tmp, h_seen));
        }
        h_l.set(cdr(h_l.get()));
    }
    return h_res.get();
}

SCM append2(SCM a, SCM b) {
    if (a.is_null()) return b;
    if (scm_ilength(a) < 0) {
        HandleScope hs(vm().heap());
        Handle h_a = hs.create(a);
        vm().misc_error("%compute-slots", "bad slot list ~S", vm().list1(h_a));
    }
    HandleScope hs(vm().heap());
    Handle h_p = hs.create(a);
    Handle h_b = hs.create(b);
    Handle h_head = hs.create(SCM_EOL);
    Handle h_tail = hs.create(SCM_EOL);
    Handle h_elt = hs.create(SCM_EOL);
    Handle h_cell = hs.create(SCM_EOL);
    while (is_pair(h_p.get())) {
        h_elt.set(car(h_p.get()));
        h_cell.set(vm().cons(h_elt, SCM_EOL_R));
        if (h_head.get().is_null()) { h_head.set(h_cell.get()); h_tail.set(h_cell.get()); }
        else { set_cdr(h_tail, h_cell); h_tail.set(h_cell.get()); }
        h_p.set(cdr(h_p.get()));
    }
    set_cdr(h_tail, h_b);
    return h_head.get();
}

SCM build_slots_list(SCM dslots, SCM cpl) {
    if (!is_pair(cpl) || scm_ilength(cpl) < 0) {
        HandleScope hs(vm().heap());
        Handle h_cpl = hs.create(cpl);
        vm().misc_error("%compute-slots", "invalid class precedence list ~S", vm().list1(h_cpl));
    }
    if (scm_ilength(dslots) < 0) {
        HandleScope hs(vm().heap());
        Handle h_dslots = hs.create(dslots);
        vm().misc_error("%compute-slots", "bad slot list ~S", vm().list1(h_dslots));
    }
    HandleScope hs(vm().heap());
    Handle h_res = hs.create(dslots);
    Handle h_p = hs.create(cdr(cpl));
    while (is_pair(h_p.get())) {
        SCM sup = car(h_p.get());
        if (!is_struct(sup) || as_obj<StructObj>(sup)->slots.size() <= SI_DIRECT_SLOTS) {
            Handle h_sup = hs.create(sup);
            vm().misc_error("%compute-slots", "invalid class in cpl ~S", vm().list1(h_sup));
        }
        h_res.set(append2(raw_slot(sup, SI_DIRECT_SLOTS), h_res.get()));
        h_p.set(cdr(h_p.get()));
    }
    SCM rev = scm_reverse(h_res.get());
    return remove_duplicate_slots(rev, SCM_EOL, SCM_EOL);
}

SCM maplist_slots(SCM ls) {
    HandleScope hs(vm().heap());
    Handle h_orig = hs.create(ls);
    Handle h_elt = hs.create(SCM_EOL);
    Handle h_cell = hs.create(SCM_EOL);
    Handle h_pair = hs.create(SCM_EOL);
    for (RootedListIter it(hs, ls); it.has_next(); it.advance()) {
        if (!is_pair(it.current())) {
            h_pair.set(it.pair());
            h_elt.set(it.current());
            h_cell.set(vm().cons(h_elt, SCM_EOL_R));
            set_car(h_pair, h_cell);
        }
    }
    return h_orig.get();
}

SCM compute_getters_n_setters(SCM slots) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_kw_init_value = hs.create(v.make_keyword("init-value"));
    Handle h_kw_init_thunk = hs.create(v.make_keyword("init-thunk"));
    Handle h_res = hs.create(SCM_EOL);
    Handle h_tail = hs.create(SCM_EOL);
    Handle h_init = hs.create(SCM_BOOL_F);
    Handle h_iv = hs.create(SCM_UNDEFINED);
    Handle h_quoted = hs.create(SCM_EOL);
    Handle h_body = hs.create(SCM_EOL);
    Handle h_name = hs.create(SCM_EOL);
    Handle h_cdr_entry = hs.create(SCM_EOL);
    Handle h_entry = hs.create(SCM_EOL);
    Handle h_cell = hs.create(SCM_EOL);
    int64_t i = 0;
    for (RootedListIter it(hs, slots); it.has_next(); it.advance()) {
        h_init.set(SCM_BOOL_F);
        SCM slot_def = it.current();
        if (!is_pair(slot_def)) continue;
        SCM options = cdr(slot_def);
        if (is_pair(options)) {
            int64_t olen = scm_ilength(options);
            h_iv.set(i_get_keyword(h_kw_init_value.get(), options, olen, SCM_UNDEFINED, "compute-getters-n-setters"));
            if (!h_iv.get().is_undefined()) {
                // Build a zero-arg closure returning iv
                h_quoted.set(v.list2(RootedScm::from_rooted(v.sym_quote), h_iv));
                h_body.set(v.list1(h_quoted));
                h_init.set(v.make_closure(SCM_EOL_R, h_body, SCM_EOL_R));
            } else {
                h_init.set(i_get_keyword(h_kw_init_thunk.get(), options, olen, SCM_BOOL_F, "compute-getters-n-setters"));
            }
        }
        h_name.set(car(it.current()));
        h_cdr_entry.set(v.cons(h_init, imm_fixnum(i++)));
        h_entry.set(v.cons(h_name, h_cdr_entry));
        h_cell.set(v.cons(h_entry, SCM_EOL_R));
        if (h_res.get().is_null()) {
            h_res.set(h_cell.get());
            h_tail.set(h_cell.get());
        } else {
            set_cdr(h_tail, h_cell);
            h_tail.set(h_cell.get());
        }
    }
    return h_res.get();
}

// ============================================================================
// Slot access helpers
// ============================================================================

SCM slot_definition_using_name(SCM cls, SCM slot_name) {
    if (!is_struct(cls) || as_obj<StructObj>(cls)->slots.size() <= SI_GETTERS_N_SETTERS) {
        return SCM_BOOL_F;
    }
    SCM slots = raw_slot(cls, SI_GETTERS_N_SETTERS);
    SCM slow = slots;
    size_t step = 0;
    while (is_pair(slots)) {
        SCM entry = car(slots);
        if (is_pair(entry) && car(entry) == slot_name) return entry;
        slots = cdr(slots);
        if (++step > 0 && slots == slow) break;
        if ((step & 1) == 0 && is_pair(slow)) slow = cdr(slow);
    }
    return SCM_BOOL_F;
}

SCM get_slot_value(SCM /*cls*/, SCM obj, SCM slotdef) {
    if (!is_pair(slotdef) || !is_pair(cdr(slotdef))) {
        vm().misc_error("slot-ref", "inconsistent getters-n-setters");
    }
    SCM access = cdr(cdr(slotdef));
    if (access.is_fixnum()) {
        int64_t idx = access.to_fixnum();
        if (idx < 0) vm().out_of_range("slot-ref", access);
        return struct_ref(obj, static_cast<size_t>(idx));
    }
    if (!is_pair(access)) {
        vm().misc_error("slot-ref", "inconsistent getters-n-setters");
    }
    SCM getter = car(access);
    return vm().call1(getter, obj);
}

SCM get_slot_value_using_name(SCM cls, SCM obj, SCM slot_name) {
    SCM slotdef = slot_definition_using_name(cls, slot_name);
    if (slotdef.is_true()) return get_slot_value(cls, obj, slotdef);
    return goops_call_gf3("slot-missing", cls, obj, slot_name);
}

SCM set_slot_value(SCM /*cls*/, SCM obj, SCM slotdef, SCM value) {
    if (!is_pair(slotdef) || !is_pair(cdr(slotdef))) {
        vm().misc_error("slot-set!", "inconsistent getters-n-setters");
    }
    SCM access = cdr(cdr(slotdef));
    if (access.is_fixnum()) {
        int64_t idx = access.to_fixnum();
        if (idx < 0) vm().out_of_range("slot-set!", access);
        struct_set(obj, static_cast<size_t>(idx), value);
    } else {
        if (!is_pair(access) || !is_pair(cdr(access))) {
            vm().misc_error("slot-set!", "inconsistent getters-n-setters");
        }
        SCM setter = car(cdr(access));
        vm().call2(setter, obj, value);
    }
    return SCM_UNSPECIFIED;
}

SCM set_slot_value_using_name(SCM cls, SCM obj, SCM slot_name, SCM value) {
    SCM slotdef = slot_definition_using_name(cls, slot_name);
    if (slotdef.is_true()) return set_slot_value(cls, obj, slotdef, value);
    return goops_call_gf4("slot-missing", cls, obj, slot_name, value);
}

SCM test_slot_existence(SCM cls, SCM /*obj*/, SCM slot_name) {
    if (!is_struct(cls) || as_obj<StructObj>(cls)->slots.size() <= SI_GETTERS_N_SETTERS) {
        return SCM_BOOL_F;
    }
    SCM l = raw_slot(cls, SI_GETTERS_N_SETTERS);
    SCM slow = l;
    size_t step = 0;
    while (is_pair(l)) {
        SCM entry = car(l);
        if (is_pair(entry) && car(entry) == slot_name) return SCM_BOOL_T;
        l = cdr(l);
        if (++step > 0 && l == slow) break;
        if ((step & 1) == 0 && is_pair(slow)) slow = cdr(slow);
    }
    return SCM_BOOL_F;
}

SCM goops_slot_ref_opt(SCM obj, SCM slot_name) {
    if (!is_struct(obj) || as_obj<StructObj>(obj)->is_compact()) return SCM_UNBOUND;
    SCM cls = as_obj<StructObj>(obj)->vtable;
    SCM slotdef = slot_definition_using_name(cls, slot_name);
    if (!slotdef.is_true()) return SCM_UNBOUND;
    return get_slot_value(cls, obj, slotdef);
}

SCM goops_slot_ref(SCM obj, SCM slot_name) {
    auto& v = vm();
    validate_instance("slot-ref", 1, obj);
    if (!is_symbol(slot_name)) v.wrong_type_arg("slot-ref", 2, slot_name, "symbol");
    HandleScope hs(v.heap());
    Handle h_obj = hs.create(obj);
    Handle h_name = hs.create(slot_name);
    Handle h_cls = hs.create(test_change_class(h_obj.get()));
    SCM res = get_slot_value_using_name(h_cls.get(), h_obj.get(), h_name.get());
    if (res.is_unbound()) return goops_call_gf3("slot-unbound", h_cls.get(), h_obj.get(), h_name.get());
    return res;
}

SCM goops_slot_set(SCM obj, SCM slot_name, SCM value) {
    auto& v = vm();
    validate_instance("slot-set!", 1, obj);
    if (!is_symbol(slot_name)) v.wrong_type_arg("slot-set!", 2, slot_name, "symbol");
    HandleScope hs(v.heap());
    Handle h_obj = hs.create(obj);
    Handle h_name = hs.create(slot_name);
    Handle h_val = hs.create(value);
    SCM cls = test_change_class(h_obj.get());
    return set_slot_value_using_name(cls, h_obj.get(), h_name.get(), h_val.get());
}

// ============================================================================
// %prep-layout! & %inherit-magic!
// ============================================================================

bool gns_instance_allocated_p(SCM gns) {
    if (!is_pair(gns) || !is_pair(cdr(gns))) {
        vm().misc_error("%prep-layout!", "inconsistent getters-n-setters");
    }
    SCM cddr_g = cdr(cdr(gns));
    if (cddr_g.is_fixnum()) return true;
    return is_pair(cddr_g) && is_pair(cdr(cddr_g)) && is_pair(cdr(cdr(cddr_g)));
}

int64_t gns_index(SCM gns) {
    if (!is_pair(gns) || !is_pair(cdr(gns))) {
        vm().misc_error("%prep-layout!", "inconsistent getters-n-setters");
    }
    SCM cddr_g = cdr(cdr(gns));
    if (cddr_g.is_fixnum()) return cddr_g.to_fixnum();
    if (!is_pair(cddr_g) || !is_pair(cdr(cddr_g)) || !is_pair(cdr(cdr(cddr_g)))) {
        vm().misc_error("%prep-layout!", "inconsistent getters-n-setters");
    }
    return scm_to_int64(car(cdr(cdr(cddr_g))), "%prep-layout!", 1);
}

int64_t gns_size(SCM gns) {
    if (!is_pair(gns) || !is_pair(cdr(gns))) {
        vm().misc_error("%prep-layout!", "inconsistent getters-n-setters");
    }
    SCM cddr_g = cdr(cdr(gns));
    if (cddr_g.is_fixnum()) return 1;
    if (!is_pair(cddr_g) || !is_pair(cdr(cddr_g)) ||
        !is_pair(cdr(cdr(cddr_g))) || !is_pair(cdr(cdr(cdr(cddr_g))))) {
        vm().misc_error("%prep-layout!", "inconsistent getters-n-setters");
    }
    return scm_to_int64(car(cdr(cdr(cdr(cddr_g)))), "%prep-layout!", 1);
}

SCM goops_prep_layout(SCM cls) {
    auto& v = vm();
    validate_class("%prep-layout!", 1, cls);
    HandleScope hs(v.heap());
    Handle h_cls = hs.create(cls);
    Handle h_slots = hs.create(raw_slot(h_cls.get(), SI_SLOTS));
    Handle h_gns = hs.create(raw_slot(h_cls.get(), SI_GETTERS_N_SETTERS));
    Handle h_nfields = hs.create(raw_slot(h_cls.get(), SI_NFIELDS));
    if (!h_nfields.get().is_fixnum() || h_nfields.get().to_fixnum() < 0 || h_nfields.get().to_fixnum() > (1LL << 20)) {
        v.misc_error("%prep-layout!", "bad value in nfields slot: ~S", v.list1(h_nfields));
    }
    size_t n = static_cast<size_t>(2 * h_nfields.get().to_fixnum());
    if (n < std::strlen(CLASS_CLASS_LAYOUT) && is_subclass(h_cls.get(), v.goops_class_class)) {
        v.misc_error("%prep-layout!", "class object doesn't have enough fields: ~S", v.list1(h_nfields));
    }

    Handle h_kw_class = hs.create(v.make_keyword("class"));
    std::string layout(n, '\0');
    size_t i = 0;
    Handle h_gns_slow = hs.create(h_gns.get());
    bool gns_step = false;
    while (is_pair(h_gns.get())) {
        if (gns_instance_allocated_p(car(h_gns.get()))) {
            if (i >= n || !is_pair(h_slots.get()) || !is_pair(car(h_slots.get()))) {
                v.misc_error("%prep-layout!", "inconsistent getters-n-setters");
            }
            SCM slot_opts = cdr(car(h_slots.get()));
            int64_t len = scm_ilength(slot_opts);
            SCM type = i_get_keyword(h_kw_class.get(), slot_opts, len, SCM_BOOL_F, "%prep-layout!");
            char p = 'p', a = 'w';
            if (type.is_true()) {
                if (!is_goops_class(type)) {
                    v.misc_error("%prep-layout!", "bad slot class");
                } else if (is_subclass(type, v.goops_class_foreign_slot)) {
                    if (is_subclass(type, v.goops_class_self)) p = 's';
                    else if (is_subclass(type, v.goops_class_protected)) p = 'p';
                    else p = 'u';

                    if (is_subclass(type, v.goops_class_opaque)) a = 'o';
                    else if (is_subclass(type, v.goops_class_read_only)) a = 'r';
                    else a = 'w';
                }
            }
            int64_t idx = gns_index(car(h_gns.get()));
            if (idx != static_cast<int64_t>(i >> 1)) {
                v.misc_error("%prep-layout!", "inconsistent getters-n-setters");
            }
            int64_t sz = gns_size(car(h_gns.get()));
            if (sz <= 0) {
                v.misc_error("%prep-layout!", "inconsistent getters-n-setters");
            }
            while (sz > 0) {
                if (i + 1 >= n) v.misc_error("%prep-layout!", "inconsistent getters-n-setters");
                layout[i++] = p;
                layout[i++] = a;
                --sz;
            }
        }
        if (!is_pair(h_slots.get())) {
            v.misc_error("%prep-layout!", "inconsistent getters-n-setters");
        }
        h_slots.set(cdr(h_slots.get()));
        h_gns.set(cdr(h_gns.get()));
        if (gns_step && is_pair(h_gns_slow.get())) {
            h_gns_slow.set(cdr(h_gns_slow.get()));
            if (h_gns.get() == h_gns_slow.get()) {
                v.misc_error("%prep-layout!", "inconsistent getters-n-setters");
            }
        }
        gns_step = !gns_step;
    }
    if (!h_slots.get().is_null() || !h_gns.get().is_null() || i != n) {
        v.misc_error("%prep-layout!", "inconsistent getters-n-setters");
    }
    if (is_subclass(h_cls.get(), v.goops_class_class)) {
        size_t req_len = std::strlen(CLASS_CLASS_LAYOUT);
        bool valid_cls_layout = (layout.size() >= req_len &&
                                 layout.compare(0, 6, "prsrpw") == 0);
        if (valid_cls_layout) {
            for (size_t k = 0; k < N_CLASS_SLOTS; ++k) {
                if (layout[k * 2] != CLASS_CLASS_LAYOUT[k * 2]) {
                    valid_cls_layout = false;
                    break;
                }
            }
        }
        if (!valid_cls_layout) {
            Handle h_bad = hs.create(v.make_symbol(layout));
            v.misc_error("%prep-layout!", "invalid <class> layout: ~S", v.list1(h_bad));
        }
    }
    SCM sym = v.make_symbol(layout);
    SCM cur_layout = raw_slot(h_cls.get(), SI_LAYOUT);
    if (is_symbol(cur_layout)) {
        if (cur_layout == sym) return SCM_UNSPECIFIED;
        const std::string& old_desc = as_obj<SymbolObj>(cur_layout)->name;
        bool safe_shrink = (layout.size() <= old_desc.size());
        if (safe_shrink) {
            for (size_t k = 0; k + 1 < layout.size(); k += 2) {
                if (layout[k] != old_desc[k]) {
                    safe_shrink = false;
                    break;
                }
            }
        }
        if (!safe_shrink) {
            v.misc_error("%prep-layout!", "cannot mutate finalized class layout: ~S", v.list1(h_cls));
        }
    }
    set_raw_slot(h_cls.get(), SI_LAYOUT, sym);
    return SCM_UNSPECIFIED;
}

SCM goops_inherit_magic(SCM cls, SCM dsupers) {
    validate_class("%inherit-magic!", 1, cls);
    if (scm_ilength(dsupers) < 0) {
        vm().wrong_type_arg("%inherit-magic!", 2, dsupers, "list of classes");
    }
    uint32_t flags = 0;
    for (SCM ls = dsupers; !ls.is_null(); ls = cdr(ls)) {
        if (!is_pair(ls) || !is_goops_class(car(ls))) {
            vm().wrong_type_arg("%inherit-magic!", 2, dsupers, "list of classes");
        }
        flags |= struct_class_flags(car(ls));
    }
    flags &= CLASSF_INHERIT;
    set_class_flags(cls, flags);
    prep_hashsets(cls);
    vm().invalidate_goops_classes();
    return SCM_UNSPECIFIED;
}

// ============================================================================
// %allocate-instance
// ============================================================================

SCM wrap_init_instance(SCM cls, size_t n, bool is_ent) {
    HandleScope hs(vm().heap());
    Handle h_cls = hs.create(cls);
    Handle h_slayout = hs.create(raw_slot(h_cls.get(), SI_LAYOUT));
    if (!is_symbol(h_slayout.get())) vm().misc_error("%allocate-instance", "invalid class layout");
    const std::string& desc = as_obj<SymbolObj>(h_slayout.get())->name;
    validate_layout_string(desc, h_slayout.get());
    if (!desc.empty() && (desc.back() == 'R' || desc.back() == 'W' || desc.back() == 'O')) {
        vm().misc_error("%allocate-instance", "tail array layout not allowed in GOOPS class");
    }
    if (n != desc.size() / 2) {
        vm().misc_error("%allocate-instance", "nfields does not match class layout");
    }
    auto* st = vm().heap().alloc<StructObj>();
    SCM handle = SCM::from_obj(st);
    st->vtable.set(vm().heap(), st, h_cls.get());
    st->is_entity = is_ent;
    st->slots.assign_zero(n);
    if (size_t ob = st->slots.overflow_bytes()) vm().heap().charge_bytes(ob);
    auto& h_alloc = vm().heap();
    const std::string& desc2 = as_obj<SymbolObj>(h_slayout.get())->name;
    for (size_t i = 0; i < n; ++i) {
        if (desc2[i * 2] == 'p') {
            st->slots.set_scm(h_alloc, st, i, SCM_UNBOUND);
        } else if (desc2[i * 2] == 's') {
            st->slots.set_scm(h_alloc, st, i, handle);
        } else {
            st->slots.set_u64(i, 0);
        }
    }
    return handle;
}

SCM goops_allocate_instance(SCM cls, SCM /*initargs*/) {
    auto& v = vm();
    validate_class("%allocate-instance", 1, cls);
    HandleScope hs(v.heap());
    Handle h_cls = hs.create(cls);
    uint32_t cf = struct_class_flags(h_cls.get());

    if (cf & CLASSF_FOREIGN) {
        v.misc_error("%allocate-instance", "Can't make instances of class ~S", v.list1(h_cls));
    }

    Handle h_nf = hs.create(raw_slot(h_cls.get(), SI_NFIELDS));
    if (!h_nf.get().is_fixnum() || h_nf.get().to_fixnum() < 0 || h_nf.get().to_fixnum() > (1LL << 20)) {
        v.misc_error("%allocate-instance", "bad value in nfields slot: ~S", v.list1(h_nf));
    }
    size_t n = static_cast<size_t>(h_nf.get().to_fixnum());

    // Entities (including generic functions / accessors)
    if (cf & CLASSF_ENTITY) {
        Handle h_obj = hs.create(wrap_init_instance(h_cls.get(), n, true));
        auto* so = as_obj<StructObj>(h_obj.get());
        so->full_entity_proc().set(v.heap(), so, SCM_BOOL_F);
        so->full_entity_setter().set(v.heap(), so, SCM_BOOL_F);
        if ((cf & CLASSF_PURE_GENERIC) ||
            (v.goops_class_generic.is_true() && is_subclass(h_cls.get(), v.goops_class_generic))) {
            clear_method_cache(h_obj.get());
        }
        return h_obj.get();
    }

    // Class objects (instances of a metaclass)
    if (cf & CLASSF_METACLASS) {
        Handle h_z = hs.create(make_struct_impl(h_cls.get(), 0, SCM_EOL));
        set_raw_slot(h_z.get(), SI_PRINT, SCM_UNBOUND);
        SCM mlayout = raw_slot(h_cls.get(), SI_LAYOUT);
        if (is_symbol(mlayout)) {
            const std::string& mdesc = as_obj<SymbolObj>(mlayout)->name;
            for (size_t i = SI_GOOPS_FIELDS; i < n; ++i) {
                if (i * 2 < mdesc.size() && mdesc[i * 2] == 'p') {
                    set_raw_slot(h_z.get(), i, SCM_UNBOUND);
                }
            }
        } else {
            for (size_t i = SI_GOOPS_FIELDS; i < n; ++i) {
                set_raw_slot(h_z.get(), i, SCM_UNBOUND);
            }
        }
        // Mark newly allocated class as valid GOOPS class (redefined will be initialized later)
        set_class_flags(h_z.get(), CLASSF_GOOPS_OR_VALID);
        if (is_subclass(h_cls.get(), v.goops_class_entity_class)) {
            set_class_flags(h_z.get(), CLASSF_OPERATOR | CLASSF_ENTITY);
        } else if (is_subclass(h_cls.get(), v.goops_class_operator_class)) {
            set_class_flags(h_z.get(), CLASSF_OPERATOR);
        }
        return h_z.get();
    }

    // Regular instances (including operator instances)
    SCM obj = wrap_init_instance(h_cls.get(), n, false);
    if (cf & CLASSF_OPERATOR) {
        as_obj<StructObj>(obj)->is_operator = true;
    }
    return obj;
}

// ============================================================================
// Class construction helpers
// ============================================================================

SCM goops_basic_basic_make_class(SCM meta, SCM name, SCM dsupers, SCM dslots) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_meta = hs.create(meta);
    Handle h_name = hs.create(name);
    Handle h_dsupers = hs.create(dsupers);
    Handle h_dslots = hs.create(dslots);
    Handle h_z = hs.create(make_struct_impl(h_meta.get(), 0, SCM_EOL));

    set_raw_slot(h_z.get(), SI_DIRECT_SUPERS, h_dsupers.get());
    Handle h_cpl = hs.create(compute_cpl(h_z.get()));
    h_dslots.set(maplist_slots(h_dslots.get()));
    Handle h_slots = hs.create(build_slots_list(h_dslots.get(), h_cpl.get()));
    SCM nfields = SCM::from_fixnum(scm_ilength(h_slots.get()));
    Handle h_gns = hs.create(compute_getters_n_setters(h_slots.get()));

    set_raw_slot(h_z.get(), SI_NAME, h_name.get());
    set_raw_slot(h_z.get(), SI_DIRECT_SLOTS, h_dslots.get());
    set_raw_slot(h_z.get(), SI_DIRECT_SUBCLASSES, SCM_EOL);
    set_raw_slot(h_z.get(), SI_DIRECT_METHODS, SCM_EOL);
    set_raw_slot(h_z.get(), SI_CPL, h_cpl.get());
    set_raw_slot(h_z.get(), SI_SLOTS, h_slots.get());
    set_raw_slot(h_z.get(), SI_NFIELDS, nfields);
    set_raw_slot(h_z.get(), SI_GETTERS_N_SETTERS, h_gns.get());
    set_raw_slot(h_z.get(), SI_REDEFINED, SCM_BOOL_F);
    Handle h_lc = hs.create(v.current_module_lookup_closure());
    set_raw_slot(h_z.get(), SI_ENVIRONMENT, v.cons(h_lc, SCM_EOL_R));

    Handle h_sup = hs.create(SCM_BOOL_F);
    Handle h_subs = hs.create(SCM_EOL);
    for (RootedListIter it(hs, h_dsupers.get()); it.has_next(); it.advance()) {
        h_sup.set(it.current());
        h_subs.set(raw_slot(h_sup.get(), SI_DIRECT_SUBCLASSES));
        SCM new_subs = v.cons(h_z, h_subs);
        set_raw_slot(h_sup.get(), SI_DIRECT_SUBCLASSES, new_subs);
    }

    uint32_t f = CLASSF_GOOPS_OR_VALID;
    if (h_meta.get() == v.goops_class_entity_class) f |= CLASSF_OPERATOR | CLASSF_ENTITY;
    else if (h_meta.get() == v.goops_class_operator_class) f |= CLASSF_OPERATOR;
    set_class_flags(h_z.get(), f);
    return h_z.get();
}

SCM goops_basic_make_class(SCM meta, SCM name, SCM dsupers, SCM dslots) {
    HandleScope hs(vm().heap());
    Handle h_dsupers = hs.create(dsupers);
    Handle h_z = hs.create(goops_basic_basic_make_class(meta, name, h_dsupers.get(), dslots));
    goops_inherit_magic(h_z.get(), h_dsupers.get());
    goops_prep_layout(h_z.get());
    return h_z.get();
}

SCM make_class_from_template(const char* tmpl, const char* type_name, SCM supers, bool applicablep) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_supers = hs.create(supers);
    Handle h_name = hs.create(SCM_UNBOUND);
    if (type_name) {
        char buf[256];
        std::snprintf(buf, sizeof(buf), tmpl, type_name);
        h_name.set(v.make_symbol(buf));
    }
    Handle h_cls = hs.create(v.permanent_object(goops_basic_make_class(
        applicablep ? v.goops_class_procedure_class : v.goops_class_class,
        h_name.get(), h_supers.get(), SCM_EOL)));
    if (!h_name.get().is_unbound() && v.eval_closure_lookup(v.goops_lookup_closure, h_name.get(), false).is_false()) {
        goops_defvar(h_name.get(), h_cls.get());
    }
    return h_cls.get();
}

SCM goops_make_extended_class(const char* type_name, bool applicablep) {
    auto& v = vm();
    return make_class_from_template(
        "<%s>", type_name,
        v.list1(RootedScm::from_rooted(applicablep ? v.goops_class_applicable : v.goops_class_top)),
        applicablep);
}


// ============================================================================
// Bootstrap make (replaced later by GOOPS Scheme generic make)
// ============================================================================

SCM goops_make(SCM args) {
    auto& v = vm();
    int64_t len = scm_ilength(args);
    if (len <= 0 || (len & 1) == 0) v.wrong_num_args("make");

    HandleScope hs(v.heap());
    Handle h_cls = hs.create(car(args));
    Handle h_rest = hs.create(cdr(args));
    Handle h_kw_name = hs.create(v.make_keyword("name"));
    Handle h_kw_setter = hs.create(v.make_keyword("setter"));
    Handle h_kw_gf = hs.create(v.make_keyword("generic-function"));
    Handle h_kw_spec = hs.create(v.make_keyword("specializers"));
    Handle h_kw_proc = hs.create(v.make_keyword("procedure"));
    Handle h_kw_dsupers = hs.create(v.make_keyword("dsupers"));
    Handle h_kw_slots = hs.create(v.make_keyword("slots"));

    if (h_cls.get() == v.goops_class_generic || h_cls.get() == v.goops_class_accessor) {
        SCM mutex_proc = v.lookup("make-mutex");
        Handle h_mutex = hs.create(is_variable(mutex_proc) ? v.call0(as_obj<VariableObj>(mutex_proc)->value) : SCM_BOOL_F);
        Handle h_tail = hs.create(v.list4(imm_fixnum(0), SCM_BOOL_F_R, h_mutex, SCM_EOL_R));
        SCM inits = v.cons(SCM_EOL_R, h_tail);
        Handle h_z = hs.create(make_struct_impl(h_cls.get(), 0, inits));
        as_obj<StructObj>(h_z.get())->is_entity = true;
        Handle h_nm = hs.create(i_get_keyword(h_kw_name.get(), h_rest.get(), len - 1, SCM_BOOL_F, "make"));
        v.set_procedure_property(h_z, RootedScm::from_rooted(v.sym_name), h_nm);
        clear_method_cache(h_z.get());
        if (h_cls.get() == v.goops_class_accessor) {
            SCM setter = i_get_keyword(h_kw_setter.get(), h_rest.get(), len - 1, SCM_BOOL_F, "make");
            if (setter.is_true()) {
                auto* zso = as_obj<StructObj>(h_z.get());
                zso->full_entity_setter().set(v.heap(), zso, setter);
            }
        }
        return h_z.get();
    }

    Handle h_z = hs.create(goops_allocate_instance(h_cls.get(), h_rest.get()));
    if (h_cls.get() == v.goops_class_method ||
        h_cls.get() == v.goops_class_simple_method ||
        h_cls.get() == v.goops_class_accessor_method) {
        set_raw_slot(h_z.get(), SI_M_GENERIC_FUNCTION, i_get_keyword(h_kw_gf.get(), h_rest.get(), len - 1, SCM_BOOL_F, "make"));
        set_raw_slot(h_z.get(), SI_M_SPECIALIZERS, i_get_keyword(h_kw_spec.get(), h_rest.get(), len - 1, SCM_EOL, "make"));
        set_raw_slot(h_z.get(), SI_M_PROCEDURE, i_get_keyword(h_kw_proc.get(), h_rest.get(), len - 1, SCM_EOL, "make"));
        set_raw_slot(h_z.get(), SI_M_CODE_TABLE, SCM_EOL);
    } else if (is_subclass(h_cls.get(), v.goops_class_class)) {
        SCM def_name = v.make_symbol("???");
        set_raw_slot(h_z.get(), SI_NAME, i_get_keyword(h_kw_name.get(), h_rest.get(), len - 1, def_name, "make"));
        set_raw_slot(h_z.get(), SI_DIRECT_SUPERS, i_get_keyword(h_kw_dsupers.get(), h_rest.get(), len - 1, SCM_EOL, "make"));
        set_raw_slot(h_z.get(), SI_DIRECT_SLOTS, i_get_keyword(h_kw_slots.get(), h_rest.get(), len - 1, SCM_EOL, "make"));
    }
    return h_z.get();
}

// ============================================================================
// Build basic, standard, port, and struct classes
// ============================================================================

SCM build_class_class_slots() {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_kw_class = hs.create(v.make_keyword("class"));
    auto s1 = [&](const char* nm) {
        HandleScope hs1(v.heap());
        Handle h_nm = hs1.create(v.make_symbol(nm));
        return v.list1(h_nm);
    };
    auto s3 = [&](const char* nm, SCM c) {
        HandleScope hs3(v.heap());
        Handle h_nm = hs3.create(v.make_symbol(nm));
        Handle h_c = hs3.create(c);
        return v.list3(h_nm, h_kw_class, h_c);
    };
    ScmRootVec items(v.heap());
    items.reserve(26);
    items.push_back(s3("layout", v.goops_class_protected_read_only));
    items.push_back(s3("vtable", v.goops_class_self));
    items.push_back(s1("print"));
    items.push_back(s3("procedure", v.goops_class_protected_opaque));
    items.push_back(s3("setter", v.goops_class_protected_opaque));
    items.push_back(s1("redefined"));
    items.push_back(s3("h0", v.goops_class_int));
    items.push_back(s3("h1", v.goops_class_int));
    items.push_back(s3("h2", v.goops_class_int));
    items.push_back(s3("h3", v.goops_class_int));
    items.push_back(s3("h4", v.goops_class_int));
    items.push_back(s3("h5", v.goops_class_int));
    items.push_back(s3("h6", v.goops_class_int));
    items.push_back(s3("h7", v.goops_class_int));
    items.push_back(s1("name"));
    items.push_back(s1("direct-supers"));
    items.push_back(s1("direct-slots"));
    items.push_back(s1("direct-subclasses"));
    items.push_back(s1("direct-methods"));
    items.push_back(s1("cpl"));
    items.push_back(s1("default-slot-definition-class"));
    items.push_back(s1("slots"));
    items.push_back(s1("getters-n-setters"));
    items.push_back(s1("keyword-access"));
    items.push_back(s1("nfields"));
    items.push_back(s1("environment"));
    return v.list_n(items);
}

void fix_cpl(SCM c, SCM before, SCM after) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_c = hs.create(c);
    Handle h_before = hs.create(before);
    Handle h_after = hs.create(after);
    Handle h_cpl = hs.create(raw_slot(h_c.get(), SI_CPL));
    Handle h_ls = hs.create(scm_memq(h_after.get(), h_cpl.get()));
    if (h_ls.get().is_false()) return;
    // delq1! before from (cdr ls) (cycle-safe)
    Handle h_prev = hs.create(SCM_BOOL_F);
    Handle h_tail = hs.create(cdr(h_ls.get()));
    for (RootedListIter it(hs, cdr(h_ls.get())); it.has_next(); it.advance()) {
        if (it.current() == h_before.get()) {
            if (h_prev.get().is_false()) h_tail.set(cdr(it.pair()));
            else {
                Handle h_next = hs.create(cdr(it.pair()));
                set_cdr(h_prev, h_next);
            }
            break;
        }
        h_prev.set(it.pair());
    }
    set_car(h_ls, h_before);
    Handle h_new_cdr = hs.create(v.cons(h_after, h_tail));
    set_cdr(h_ls, h_new_cdr);
    SCM dslots = raw_slot(h_c.get(), SI_DIRECT_SLOTS);
    Handle h_slots = hs.create(build_slots_list(maplist_slots(dslots), h_cpl.get()));
    SCM gns = compute_getters_n_setters(h_slots.get());
    set_raw_slot(h_c.get(), SI_SLOTS, h_slots.get());
    set_raw_slot(h_c.get(), SI_GETTERS_N_SETTERS, gns);
}

void make_stdcls(SCM& var, const char* name, SCM meta, SCM super, SCM slots) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_meta = hs.create(meta);
    Handle h_super = hs.create(super);
    Handle h_slots = hs.create(slots);
    Handle h_sym = hs.create(v.make_symbol(name));
    SCM sups = is_pair(h_super.get()) ? h_super.get() : v.list1(h_super);
    var = v.permanent_object(goops_basic_make_class(h_meta.get(), h_sym.get(), sups, h_slots.get()));
    goops_defvar(h_sym.get(), var);
}

void create_basic_classes() {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_extra = hs.create(v.make_string(CLASS_CLASS_LAYOUT + 2 * VTABLE_OFFSET_USER));
    Handle h_name = hs.create(v.make_symbol("<class>"));
    v.goops_class_class = v.permanent_object(make_vtable_vtable_impl(h_extra.get(), 0, SCM_EOL));
    set_class_flags(v.goops_class_class, CLASSF_GOOPS_OR_VALID | CLASSF_METACLASS);

    set_raw_slot(v.goops_class_class, SI_NAME, h_name.get());
    set_raw_slot(v.goops_class_class, SI_DIRECT_SUPERS, SCM_EOL);
    set_raw_slot(v.goops_class_class, SI_DIRECT_SUBCLASSES, SCM_EOL);
    set_raw_slot(v.goops_class_class, SI_DIRECT_METHODS, SCM_EOL);
    set_raw_slot(v.goops_class_class, SI_CPL, SCM_EOL);
    set_raw_slot(v.goops_class_class, SI_NFIELDS, SCM::from_fixnum(N_CLASS_SLOTS));
    set_raw_slot(v.goops_class_class, SI_REDEFINED, SCM_BOOL_F);
    Handle h_lc = hs.create(v.current_module_lookup_closure());
    set_raw_slot(v.goops_class_class, SI_ENVIRONMENT, v.cons(h_lc, SCM_EOL_R));
    prep_hashsets(v.goops_class_class);
    goops_defvar(h_name.get(), v.goops_class_class);

    // <top>
    Handle h_top_name = hs.create(v.make_symbol("<top>"));
    v.goops_class_top = v.permanent_object(goops_basic_make_class(v.goops_class_class, h_top_name.get(), SCM_EOL, SCM_EOL));
    goops_defvar(h_top_name.get(), v.goops_class_top);

    // <object>
    Handle h_obj_name = hs.create(v.make_symbol("<object>"));
    v.goops_class_object = v.permanent_object(
        goops_basic_make_class(v.goops_class_class, h_obj_name.get(),
                               v.list1(RootedScm::from_rooted(v.goops_class_top)), SCM_EOL));
    goops_defvar(h_obj_name.get(), v.goops_class_object);

    // Patch <object> and <class> inheritance
    set_raw_slot(v.goops_class_object, SI_DIRECT_SUBCLASSES, v.list1(RootedScm::from_rooted(v.goops_class_class)));
    set_raw_slot(v.goops_class_class, SI_DIRECT_SUPERS, v.list1(RootedScm::from_rooted(v.goops_class_object)));
    set_raw_slot(v.goops_class_class, SI_CPL,
                 v.list3(RootedScm::from_rooted(v.goops_class_class),
                         RootedScm::from_rooted(v.goops_class_object),
                         RootedScm::from_rooted(v.goops_class_top)));
}

void create_standard_classes() {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_kw_init_value = hs.create(v.make_keyword("init-value"));
    Handle h_kw_init_thunk = hs.create(v.make_keyword("init-thunk"));
    Handle h_kw_init_keyword = hs.create(v.make_keyword("init-keyword"));
    Handle h_kw_slot_def = hs.create(v.make_keyword("slot-definition"));
    Handle h_kw_class = hs.create(v.make_keyword("class"));

    auto make_slot3 = [&](const char* nm, const Handle& kw, RootedScm val) {
        HandleScope hs_s(v.heap());
        Handle h_nm = hs_s.create(v.make_symbol(nm));
        return v.list3(h_nm, kw, val);
    };

    Handle h_method_slots = hs.create(SCM_EOL);
    {
        HandleScope hs_m(v.heap());
        Handle s0 = hs_m.create(v.make_symbol("generic-function"));
        Handle s1 = hs_m.create(v.make_symbol("specializers"));
        Handle s2 = hs_m.create(v.make_symbol("procedure"));
        Handle s3 = hs_m.create(v.make_symbol("code-table"));
        h_method_slots.set(v.list4(s0, s1, s2, s3));
    }
    Handle h_amethod_slots = hs.create(SCM_EOL);
    {
        HandleScope hs_a(v.heap());
        Handle h_sd = hs_a.create(make_slot3("slot-definition", h_kw_init_keyword, h_kw_slot_def));
        h_amethod_slots.set(v.list1(h_sd));
    }
    Handle h_mutex_closure = hs.create(SCM_BOOL_F);
    {
        HandleScope hs_mc(v.heap());
        Handle h_mm = hs_mc.create(v.make_symbol("make-mutex"));
        Handle h_call = hs_mc.create(v.list1(h_mm));
        Handle h_body = hs_mc.create(v.list1(h_call));
        Handle h_lc = hs_mc.create(v.current_module_lookup_closure());
        Handle h_env = hs_mc.create(v.cons(h_lc, SCM_EOL_R));
        h_mutex_closure.set(v.make_closure(SCM_EOL_R, h_body, h_env));
    }
    Handle h_gf_slots = hs.create(SCM_EOL);
    {
        HandleScope hs_g(v.heap());
        Handle h_methods_sym = hs_g.create(v.make_symbol("methods"));
        Handle g0 = hs_g.create(make_slot3("n-specialized", h_kw_init_value, imm_fixnum(0)));
        Handle g1 = hs_g.create(make_slot3("used-by", h_kw_init_value, SCM_BOOL_F_R));
        Handle g2 = hs_g.create(make_slot3("cache-mutex", h_kw_init_thunk, h_mutex_closure));
        Handle g3 = hs_g.create(make_slot3("extended-by", h_kw_init_value, SCM_EOL_R));
        Handle h_tail = hs_g.create(v.list4(g0, g1, g2, g3));
        h_gf_slots.set(v.cons(h_methods_sym, h_tail));
    }
    Handle h_egf_slots = hs.create(SCM_EOL);
    {
        HandleScope hs_e(v.heap());
        Handle e0 = hs_e.create(make_slot3("extends", h_kw_init_value, SCM_EOL_R));
        h_egf_slots.set(v.list1(e0));
    }

    // Foreign slot classes
    make_stdcls(v.goops_class_foreign_slot, "<foreign-slot>", v.goops_class_class, v.goops_class_top, SCM_EOL);
    make_stdcls(v.goops_class_protected, "<protected-slot>", v.goops_class_class, v.goops_class_foreign_slot, SCM_EOL);
    make_stdcls(v.goops_class_opaque, "<opaque-slot>", v.goops_class_class, v.goops_class_foreign_slot, SCM_EOL);
    make_stdcls(v.goops_class_read_only, "<read-only-slot>", v.goops_class_class, v.goops_class_foreign_slot, SCM_EOL);
    make_stdcls(v.goops_class_self, "<self-slot>", v.goops_class_class, v.goops_class_read_only, SCM_EOL);
    make_stdcls(v.goops_class_protected_opaque, "<protected-opaque-slot>", v.goops_class_class,
                v.list2(RootedScm::from_rooted(v.goops_class_protected),
                        RootedScm::from_rooted(v.goops_class_opaque)), SCM_EOL);
    make_stdcls(v.goops_class_protected_read_only, "<protected-read-only-slot>", v.goops_class_class,
                v.list2(RootedScm::from_rooted(v.goops_class_protected),
                        RootedScm::from_rooted(v.goops_class_read_only)), SCM_EOL);
    make_stdcls(v.goops_class_scm, "<scm-slot>", v.goops_class_class, v.goops_class_protected, SCM_EOL);
    make_stdcls(v.goops_class_int, "<int-slot>", v.goops_class_class, v.goops_class_foreign_slot, SCM_EOL);
    make_stdcls(v.goops_class_float, "<float-slot>", v.goops_class_class, v.goops_class_foreign_slot, SCM_EOL);
    make_stdcls(v.goops_class_double, "<double-slot>", v.goops_class_class, v.goops_class_foreign_slot, SCM_EOL);

    // Finish <class> slots now that foreign slot classes exist
    Handle h_class_slots = hs.create(build_class_class_slots());
    set_raw_slot(v.goops_class_class, SI_DIRECT_SLOTS, h_class_slots.get());
    set_raw_slot(v.goops_class_class, SI_SLOTS, h_class_slots.get());
    set_raw_slot(v.goops_class_class, SI_GETTERS_N_SETTERS, compute_getters_n_setters(h_class_slots.get()));

    {
        HandleScope hs_fc(v.heap());
        Handle h_ctor = hs_fc.create(make_slot3("constructor", h_kw_class, RootedScm::from_rooted(v.goops_class_opaque)));
        Handle h_dtor = hs_fc.create(make_slot3("destructor", h_kw_class, RootedScm::from_rooted(v.goops_class_opaque)));
        make_stdcls(v.goops_class_foreign_class, "<foreign-class>", v.goops_class_class, v.goops_class_class,
                    v.list2(h_ctor, h_dtor));
    }
    make_stdcls(v.goops_class_foreign_object, "<foreign-object>", v.goops_class_foreign_class, v.goops_class_object, SCM_EOL);
    set_class_flags(v.goops_class_foreign_object, CLASSF_FOREIGN);

    // Generic / method / procedure metaclasses & classes
    make_stdcls(v.goops_class_procedure_class, "<procedure-class>", v.goops_class_class, v.goops_class_class, SCM_EOL);
    make_stdcls(v.goops_class_entity_class, "<entity-class>", v.goops_class_class, v.goops_class_procedure_class, SCM_EOL);
    make_stdcls(v.goops_class_operator_class, "<operator-class>", v.goops_class_class, v.goops_class_procedure_class, SCM_EOL);
    make_stdcls(v.goops_class_operator_with_setter_class, "<operator-with-setter-class>",
                v.goops_class_class, v.goops_class_operator_class, SCM_EOL);
    make_stdcls(v.goops_class_method, "<method>", v.goops_class_class, v.goops_class_object, h_method_slots.get());
    make_stdcls(v.goops_class_simple_method, "<simple-method>", v.goops_class_class, v.goops_class_method, SCM_EOL);
    set_class_flags(v.goops_class_simple_method, CLASSF_SIMPLE_METHOD);
    make_stdcls(v.goops_class_accessor_method, "<accessor-method>", v.goops_class_class, v.goops_class_simple_method, h_amethod_slots.get());
    set_class_flags(v.goops_class_accessor_method, CLASSF_ACCESSOR_METHOD);

    make_stdcls(v.goops_class_applicable, "<applicable>", v.goops_class_class, v.goops_class_top, SCM_EOL);
    make_stdcls(v.goops_class_entity, "<entity>", v.goops_class_entity_class,
                v.list2(RootedScm::from_rooted(v.goops_class_object),
                        RootedScm::from_rooted(v.goops_class_applicable)), SCM_EOL);
    make_stdcls(v.goops_class_entity_with_setter, "<entity-with-setter>", v.goops_class_entity_class,
                v.goops_class_entity, SCM_EOL);
    make_stdcls(v.goops_class_generic, "<generic>", v.goops_class_entity_class, v.goops_class_entity, h_gf_slots.get());
    set_class_flags(v.goops_class_generic, CLASSF_PURE_GENERIC);
    make_stdcls(v.goops_class_extended_generic, "<extended-generic>", v.goops_class_entity_class,
                v.goops_class_generic, h_egf_slots.get());
    set_class_flags(v.goops_class_extended_generic, CLASSF_PURE_GENERIC);
    make_stdcls(v.goops_class_generic_with_setter, "<generic-with-setter>", v.goops_class_entity_class,
                v.list2(RootedScm::from_rooted(v.goops_class_generic),
                        RootedScm::from_rooted(v.goops_class_entity_with_setter)), SCM_EOL);
    set_class_flags(v.goops_class_generic_with_setter, CLASSF_PURE_GENERIC);
    make_stdcls(v.goops_class_accessor, "<accessor>", v.goops_class_entity_class,
                v.goops_class_generic_with_setter, SCM_EOL);
    set_class_flags(v.goops_class_accessor, CLASSF_PURE_GENERIC);
    make_stdcls(v.goops_class_extended_generic_with_setter, "<extended-generic-with-setter>",
                v.goops_class_entity_class,
                v.list2(RootedScm::from_rooted(v.goops_class_generic_with_setter),
                        RootedScm::from_rooted(v.goops_class_extended_generic)), SCM_EOL);
    set_class_flags(v.goops_class_extended_generic_with_setter, CLASSF_PURE_GENERIC);
    make_stdcls(v.goops_class_extended_accessor, "<extended-accessor>",
                v.goops_class_entity_class,
                v.list2(RootedScm::from_rooted(v.goops_class_accessor),
                        RootedScm::from_rooted(v.goops_class_extended_generic_with_setter)), SCM_EOL);
    fix_cpl(v.goops_class_extended_accessor, v.goops_class_extended_generic, v.goops_class_generic);
    set_class_flags(v.goops_class_extended_accessor, CLASSF_PURE_GENERIC);

    // Primitive type classes
    make_stdcls(v.goops_class_boolean, "<boolean>", v.goops_class_class, v.goops_class_top, SCM_EOL);
    make_stdcls(v.goops_class_char, "<char>", v.goops_class_class, v.goops_class_top, SCM_EOL);
    make_stdcls(v.goops_class_list, "<list>", v.goops_class_class, v.goops_class_top, SCM_EOL);
    make_stdcls(v.goops_class_pair, "<pair>", v.goops_class_class, v.goops_class_list, SCM_EOL);
    make_stdcls(v.goops_class_null, "<null>", v.goops_class_class, v.goops_class_list, SCM_EOL);
    make_stdcls(v.goops_class_string, "<string>", v.goops_class_class, v.goops_class_top, SCM_EOL);
    make_stdcls(v.goops_class_symbol, "<symbol>", v.goops_class_class, v.goops_class_top, SCM_EOL);
    make_stdcls(v.goops_class_vector, "<vector>", v.goops_class_class, v.goops_class_top, SCM_EOL);
    make_stdcls(v.goops_class_number, "<number>", v.goops_class_class, v.goops_class_top, SCM_EOL);
    make_stdcls(v.goops_class_complex, "<complex>", v.goops_class_class, v.goops_class_number, SCM_EOL);
    make_stdcls(v.goops_class_real, "<real>", v.goops_class_class, v.goops_class_complex, SCM_EOL);
    make_stdcls(v.goops_class_integer, "<integer>", v.goops_class_class, v.goops_class_real, SCM_EOL);
    make_stdcls(v.goops_class_fraction, "<fraction>", v.goops_class_class, v.goops_class_real, SCM_EOL);
    make_stdcls(v.goops_class_keyword, "<keyword>", v.goops_class_class, v.goops_class_top, SCM_EOL);
    make_stdcls(v.goops_class_unknown, "<unknown>", v.goops_class_class, v.goops_class_top, SCM_EOL);
    make_stdcls(v.goops_class_procedure, "<procedure>", v.goops_class_procedure_class, v.goops_class_applicable, SCM_EOL);
    make_stdcls(v.goops_class_procedure_with_setter, "<procedure-with-setter>", v.goops_class_procedure_class,
                v.goops_class_procedure, SCM_EOL);
    make_stdcls(v.goops_class_primitive_generic, "<primitive-generic>", v.goops_class_procedure_class,
                v.goops_class_procedure, SCM_EOL);
    make_stdcls(v.goops_class_port, "<port>", v.goops_class_class, v.goops_class_top, SCM_EOL);
    make_stdcls(v.goops_class_input_port, "<input-port>", v.goops_class_class, v.goops_class_port, SCM_EOL);
    make_stdcls(v.goops_class_output_port, "<output-port>", v.goops_class_class, v.goops_class_port, SCM_EOL);
    make_stdcls(v.goops_class_input_output_port, "<input-output-port>", v.goops_class_class,
                v.list2(RootedScm::from_rooted(v.goops_class_input_port),
                        RootedScm::from_rooted(v.goops_class_output_port)), SCM_EOL);

    // Additional built-in types (tables, fluids, arrays, uniform vectors)
    make_stdcls(v.goops_class_hashtable, "<hashtable>", v.goops_class_class, v.goops_class_top, SCM_EOL);
    make_stdcls(v.goops_class_fluid, "<fluid>", v.goops_class_class, v.goops_class_top, SCM_EOL);
    make_stdcls(v.goops_class_array, "<array>", v.goops_class_class, v.goops_class_top, SCM_EOL);
    make_stdcls(v.goops_class_uvec, "<uvec>", v.goops_class_class, v.goops_class_top, SCM_EOL);

    // Built-in runtime & SMOB-equivalent classes (matching GNU Guile 1.8.8 class-of)
    v.goops_tag_classes.fill(SCM_BOOL_F);
    v.goops_smob_classes.clear();
    struct TagClassSpec { ObjTag tag; const char* name; bool applicable; };
    static const TagClassSpec kTagClasses[] = {
        {ObjTag::Promise,      "promise",            false},
        {ObjTag::DynamicState, "dynamic-state",      false},
        {ObjTag::Hook,         "hook",               false},
        {ObjTag::Macro,        "macro",              false},
        {ObjTag::Guardian,     "guardian",           true},
        {ObjTag::Arbiter,      "arbiter",            false},
        {ObjTag::RandomState,  "random-state",       false},
        {ObjTag::Regexp,       "regexp",             false},
        {ObjTag::Continuation, "continuation",       true},
        {ObjTag::BitVector,    "bitvector",          false},
        {ObjTag::Dir,          "directory",          false},
        {ObjTag::CharSet,      "character-set",      false},
        {ObjTag::Stack,        "stack",              false},
        {ObjTag::Frame,        "frame",              false},
        {ObjTag::Environment,  "environment",        false},
        {ObjTag::Observer,     "observer",           false},
        {ObjTag::Mutex,        "mutex",              false},
        {ObjTag::CondVar,      "condition-variable", false},
        {ObjTag::Thread,       "thread",             false},
        {ObjTag::DynamicLib,   "dynamic-object",     false},
        {ObjTag::Async,        "async",              false},
        {ObjTag::EvalClosure,  "eval-closure",       true},
    };
    for (const auto& sp : kTagClasses) {
        SCM sup = sp.applicable ? v.goops_class_applicable : v.goops_class_top;
        SCM cls = make_class_from_template("<%s>", sp.name, v.list1(RootedScm::from_rooted(sup)), sp.applicable);
        v.goops_tag_classes[static_cast<size_t>(sp.tag)] = cls;
    }
}

void create_port_classes() {
    auto& v = vm();
    const char* names[4] = {"file", "string", "soft", "pipe"};
    for (int k = 0; k < 4; ++k) {
        HandleScope hs(v.heap());
        Handle h_base = hs.create(make_class_from_template(
            "<%s-port>", names[k], v.list1(RootedScm::from_rooted(v.goops_class_port)), false));
        v.goops_port_classes[k][0] = make_class_from_template(
            "<%s-input-port>", names[k], v.list2(h_base, RootedScm::from_rooted(v.goops_class_input_port)), false);
        v.goops_port_classes[k][1] = make_class_from_template(
            "<%s-output-port>", names[k], v.list2(h_base, RootedScm::from_rooted(v.goops_class_output_port)), false);
        Handle h_io = hs.create(make_class_from_template(
            "<%s-input-output-port>", names[k], v.list2(h_base, RootedScm::from_rooted(v.goops_class_input_output_port)), false));
        // Patch CPL as in goops.c:2733
        Handle h_io_cpl = hs.create(raw_slot(v.goops_class_input_output_port, SI_CPL));
        Handle h_tail = hs.create(v.cons(h_base, h_io_cpl));
        set_raw_slot(h_io.get(), SI_CPL, v.cons(h_io, h_tail));
        v.goops_port_classes[k][2] = h_io.get();
    }
}

void create_struct_classes() {
    auto& v = vm();
    if (!is_hashtable(v.struct_table)) return;
    ScmRootVec vts(v.heap());
    ScmRootVec datas(v.heap());
    auto* ht = as_obj<HashTableObj>(v.struct_table);
    for (SCM bucket : ht->buckets) {
        SCM p = bucket, slow = bucket;
        size_t step = 0;
        while (is_pair(p)) {
            SCM entry = car(p);
            if (is_pair(entry)) {
                SCM vt = car(entry);
                SCM data = cdr(entry);
                if (is_struct(vt) && is_pair(data) && is_symbol(car(data))) {
                    vts.push_back(vt);
                    datas.push_back(data);
                }
            }
            p = cdr(p);
            if (++step > 0 && p == slow) break;
            if ((step & 1) == 0 && is_pair(slow)) slow = cdr(slow);
        }
    }
    for (size_t i = 0; i < vts.size(); ++i) {
        HandleScope hs(v.heap());
        std::string nm = as_obj<SymbolObj>(car(datas[i]))->name;
        bool app = (struct_class_flags(vts[i]) & CLASSF_OPERATOR) != 0;
        Handle h_cls = hs.create(goops_make_extended_class(nm.c_str(), app));
        set_cdr(datas.rooted(i), h_cls);
    }
}

void define_goops_proc(const char* name, int req, int opt, bool rst, SubrFn fn,
                       std::source_location loc) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_subr = hs.create(v.make_subr(name, req, opt, rst, std::move(fn), SpecialSubr::None, loc));
    v.record_builtin_source_loc(name, loc);
    Handle h_sym = hs.create(v.make_symbol(name));
    SCM var = v.eval_closure_lookup(v.goops_lookup_closure, h_sym.get(), true);
    if (is_variable(var)) {
        v.set_variable_value(as_obj<VariableObj>(var), h_subr.get());
    }
}

} // namespace guile::goops_detail
