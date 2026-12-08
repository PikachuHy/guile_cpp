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

// GOOPS method dispatch, caching, runtime hooks, and primitive registration.

#include "goops_internal.hpp"

namespace guile {

namespace goops_detail {

// ============================================================================
// Method dispatch, sorting, applicability, method cache
// ============================================================================

SCM fold_downward_gf_methods_rec(SCM method_lists, SCM gf, std::unordered_set<uint64_t>& in_stack) {
    auto& v = vm();
    v.check_c_stack();
    if (!is_struct(gf)) return method_lists;
    uint64_t did = get_data_id(as_obj<StructObj>(gf));
    if (!in_stack.insert(did).second) return method_lists;
    struct StackPop { std::unordered_set<uint64_t>& s; uint64_t k; ~StackPop() { s.erase(k); } } pop{in_stack, did};
    HandleScope hs(v.heap());
    Handle h_lists = hs.create(method_lists);
    Handle h_gf = hs.create(gf);
    Handle h_gfs = hs.create(goops_slot_ref(h_gf.get(), v.make_symbol("extended-by")));
    Handle h_mlist = hs.create(goops_slot_ref(h_gf.get(), v.make_symbol("methods")));
    h_lists.set(v.cons(h_mlist, h_lists));
    Handle h_cur = hs.create(h_gfs.get());
    Handle h_slow = hs.create(h_gfs.get());
    size_t step = 0;
    while (is_pair(h_cur.get())) {
        h_lists.set(fold_downward_gf_methods_rec(h_lists.get(), car(h_cur.get()), in_stack));
        h_cur.set(cdr(h_cur.get()));
        if (++step > 0 && h_cur.get() == h_slow.get()) break;
        if ((step & 1) == 0 && is_pair(h_slow.get())) h_slow.set(cdr(h_slow.get()));
    }
    return h_lists.get();
}

SCM fold_upward_gf_methods_rec(SCM method_lists, SCM gf, std::unordered_set<uint64_t>& in_stack) {
    auto& v = vm();
    v.check_c_stack();
    if (!is_struct(gf)) return method_lists;
    uint64_t did = get_data_id(as_obj<StructObj>(gf));
    if (!in_stack.insert(did).second) return method_lists;
    struct StackPop { std::unordered_set<uint64_t>& s; uint64_t k; ~StackPop() { s.erase(k); } } pop{in_stack, did};
    HandleScope hs(v.heap());
    Handle h_lists = hs.create(method_lists);
    Handle h_gf = hs.create(gf);
    if (is_a_class(h_gf.get(), v.goops_class_extended_generic)) {
        Handle h_gfs = hs.create(goops_slot_ref(h_gf.get(), v.make_symbol("extends")));
        Handle h_cur = hs.create(h_gfs.get());
        Handle h_slow = hs.create(h_gfs.get());
        Handle h_ext = hs.create(SCM_EOL);
        Handle h_methods = hs.create(SCM_EOL);
        size_t step = 0;
        while (is_pair(h_cur.get())) {
            h_ext.set(car(h_cur.get()));
            h_methods.set(goops_slot_ref(h_ext.get(), v.make_symbol("methods")));
            SCM next_lists = v.cons(h_methods, h_lists);
            h_lists.set(fold_upward_gf_methods_rec(next_lists, h_ext.get(), in_stack));
            h_cur.set(cdr(h_cur.get()));
            if (++step > 0 && h_cur.get() == h_slow.get()) break;
            if ((step & 1) == 0 && is_pair(h_slow.get())) h_slow.set(cdr(h_slow.get()));
        }
    }
    return h_lists.get();
}

SCM goops_gf_methods(SCM gf) {
    validate_generic("generic-function-methods", 1, gf);
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_gf = hs.create(gf);
    std::unordered_set<uint64_t> up_vis, down_vis;
    Handle h_lists = hs.create(fold_upward_gf_methods_rec(SCM_EOL, h_gf.get(), up_vis));
    h_lists.set(fold_downward_gf_methods_rec(h_lists.get(), h_gf.get(), down_vis));
    Handle h_res = hs.create(SCM_EOL);
    Handle h_tail = hs.create(SCM_EOL);
    Handle h_lp = hs.create(h_lists.get());
    Handle h_ep = hs.create(SCM_EOL);
    Handle h_elt = hs.create(SCM_EOL);
    Handle h_cell = hs.create(SCM_EOL);
    while (is_pair(h_lp.get())) {
        h_ep.set(car(h_lp.get()));
        Handle h_ep_slow = hs.create(h_ep.get());
        bool ep_step = false;
        while (is_pair(h_ep.get())) {
            h_elt.set(car(h_ep.get()));
            h_cell.set(v.cons(h_elt, SCM_EOL_R));
            if (h_res.get().is_null()) { h_res.set(h_cell.get()); h_tail.set(h_cell.get()); }
            else { set_cdr(h_tail, h_cell); h_tail.set(h_cell.get()); }
            h_ep.set(cdr(h_ep.get()));
            if (ep_step && is_pair(h_ep_slow.get())) {
                h_ep_slow.set(cdr(h_ep_slow.get()));
                if (h_ep.get() == h_ep_slow.get()) break;
            }
            ep_step = !ep_step;
        }
        h_lp.set(cdr(h_lp.get()));
    }
    return h_res.get();
}

bool applicable_p(SCM actual, SCM formal) {
    return cpl_contains(actual, formal);
}

bool more_specific_p(SCM m1, SCM m2, const SCM* targs, size_t ntargs) {
    SCM s1 = raw_slot(m1, SI_M_SPECIALIZERS);
    SCM s2 = raw_slot(m2, SI_M_SPECIALIZERS);
    SCM slow1 = s1, slow2 = s2;
    bool cyc1 = false, cyc2 = false;
    for (size_t i = 0; ; ++i) {
        if (s1.is_null()) return true;
        if (s2.is_null()) return false;
        if (!is_pair(s1)) return false; // dotted rest arg is less specific
        if (!is_pair(s2)) return true;
        if (car(s1) != car(s2)) {
            if (i >= ntargs) return false;
            SCM cs1 = car(s1), cs2 = car(s2);
            for (CheckedListIter lit(raw_slot(targs[i], SI_CPL)); lit.has_next(); lit.advance()) {
                if (cs1 == lit.current()) return true;
                if (cs2 == lit.current()) return false;
            }
            return false;
        }
        s1 = cdr(s1);
        s2 = cdr(s2);
        if (i > 0) {
            if (s1 == slow1) cyc1 = true;
            if (s2 == slow2) cyc2 = true;
            if (cyc1 && cyc2) return true;
        }
        if ((i & 1) == 0) {
            if (is_pair(slow1)) slow1 = cdr(slow1);
            if (is_pair(slow2)) slow2 = cdr(slow2);
        }
    }
}

SCM compute_applicable_methods_impl(SCM gf, SCM args, int64_t len, bool find_method_p) {
    auto& h = vm().heap();
    HandleScope hs(h);
    Handle h_gf = hs.create(gf);
    Handle h_args = hs.create(args);
    Handle h_p = hs.create(args);
    ScmRootVec types(h);
    types.reserve(static_cast<size_t>(len));
    Handle h_slow = hs.create(args);
    size_t step = 0;
    while (is_pair(h_p.get())) {
        types.push_back(goops_class_of(car(h_p.get())));
        h_p.set(cdr(h_p.get()));
        if (++step > 0 && h_p.get() == h_slow.get()) break;
        if ((step & 1) == 0 && is_pair(h_slow.get())) h_slow.set(cdr(h_slow.get()));
    }
    len = static_cast<int64_t>(types.size());

    ScmRootVec applicable(h);
    SCM methods = goops_gf_methods(h_gf.get());
    for (CheckedListIter mit(methods); mit.has_next(); mit.advance()) {
        SCM m = mit.current();
        auto mv = GoopsMethodView::try_from(vm(), m);
        if (!mv) continue;
        SCM fl = mv->specializers();
        // Only accept accessors which match exactly in first arg
        if (is_accessor_method(m) && (!is_pair(fl) || types.empty() || types[0] != car(fl))) {
            continue;
        }
        SCM fslow = fl;
        for (int64_t i = 0; ; ++i) {
            if (is_goops_instance(fl) || (i >= len && fl.is_null())) {
                applicable.push_back(m);
                break;
            }
            if (i >= len || fl.is_null() || !is_pair(fl) || !applicable_p(types[static_cast<size_t>(i)], car(fl))) {
                break;
            }
            fl = cdr(fl);
            if (i > 0 && fl == fslow) break;
            if ((i & 1) == 0 && is_pair(fslow)) fslow = cdr(fslow);
        }
    }

    if (applicable.empty()) {
        if (find_method_p) return SCM_BOOL_F;
        goops_call_gf2("no-applicable-method", h_gf.get(), h_args.get());
        return SCM_BOOL_F;
    }

    if (applicable.size() > 1) {
        // Shell sort matching goops.c
        size_t sz = applicable.size();
        for (size_t incr = sz / 2; incr > 0; incr /= 2) {
            for (size_t i = incr; i < sz; ++i) {
                for (int64_t j = static_cast<int64_t>(i - incr); j >= 0; j -= static_cast<int64_t>(incr)) {
                    if (more_specific_p(applicable[static_cast<size_t>(j)],
                                        applicable[static_cast<size_t>(j) + incr],
                                        types.data(), types.size())) {
                        break;
                    }
                    std::swap(applicable[static_cast<size_t>(j)], applicable[static_cast<size_t>(j) + incr]);
                }
            }
        }
    }

    Handle res = hs.create(SCM_EOL);
    for (size_t i = applicable.size(); i > 0; --i) {
        res.set(vm().cons(applicable.rooted(i - 1), res));
    }
    return res.get();
}

// Method cache lookup matching libguile/objects.c:scm_mcache_lookup_cmethod
SCM mcache_lookup_cmethod(SCM cache, SCM args) {
    auto mcv = MethodCacheView::try_from(cache);
    if (!mcv) return SCM_BOOL_F;
    auto& h = vm().heap();
    HandleScope hs(h);
    Handle h_args = hs.create(args);
    SCM z = mcv->cddr_cell(); // (N-SPEC METHODS_OR_HASHSET ...)
    int64_t n = mcv->n_specialized();
    Handle h_methods = hs.create(mcv->methods_or_vec());

    uint64_t mask = 0;
    uint64_t i = 0;
    uint64_t end = 0;
    if (is_vector(h_methods.get())) {
        // Format #1: linear search
        mask = ~uint64_t{0};
        i = 0;
        end = as_obj<VectorObj>(h_methods.get())->elts.size();
        if (end == 0) return SCM_BOOL_F;
    } else {
        // Format #2: hashed search
        uint64_t hashset = scm_to_uint64(h_methods.get(), "apply-generic", 1);
        if (hashset >= 8) return SCM_BOOL_F;
        z = cdr(cdr(z));
        if (!is_pair(z) || !is_pair(cdr(z))) return SCM_BOOL_F;
        mask = scm_to_uint64(car(z), "apply-generic", 1);
        h_methods.set(car(cdr(z)));
        if (!is_vector(h_methods.get()) || as_obj<VectorObj>(h_methods.get())->elts.empty()) return SCM_BOOL_F;
        size_t vec_len = as_obj<VectorObj>(h_methods.get())->elts.size();
        if (mask >= vec_len) return SCM_BOOL_F;
        int64_t j = n;
        Handle h_ls = hs.create(h_args.get());
        i = 0;
        if (is_pair(h_ls.get())) {
            do {
                SCM cls = goops_class_of(car(h_ls.get()));
                auto cv = GoopsClassView::try_from(cls);
                if (!cv) return SCM_BOOL_F;
                i += cv->hashset(static_cast<size_t>(hashset));
                h_ls.set(cdr(h_ls.get()));
            } while (j-- && is_pair(h_ls.get()));
        }
        i &= mask;
        end = i;
    }

    Handle h_entry = hs.create(SCM_EOL);
    Handle h_ls = hs.create(SCM_EOL);
    do {
        auto* vec = as_obj<VectorObj>(h_methods.get());
        if (static_cast<size_t>(i) >= vec->elts.size()) return SCM_BOOL_F;
        int64_t j = n;
        h_entry.set(vec->elts[static_cast<size_t>(i)]);
        h_ls.set(h_args.get());
        bool matched = true;
        if (is_pair(h_ls.get())) {
            do {
                if (!is_pair(h_entry.get())) {
                    matched = false;
                    break;
                }
                SCM arg_cls = goops_class_of(car(h_ls.get()));
                if (!is_pair(h_entry.get()) || arg_cls != car(h_entry.get())) {
                    matched = false;
                    break;
                }
                h_ls.set(cdr(h_ls.get()));
                h_entry.set(cdr(h_entry.get()));
            } while (j-- && is_pair(h_ls.get()));
        }
        if (matched && is_pair(h_entry.get()) && (car(h_entry.get()).is_null() || is_pair(car(h_entry.get())))) {
            return h_entry.get();
        }
        i = (i + 1) & mask;
    } while (i != end);
    return SCM_BOOL_F;
}

} // namespace goops_detail

using namespace goops_detail;

// ============================================================================
// Public runtime hooks (called by eval.cpp, eq.cpp, print.cpp, numbers.cpp)
// ============================================================================

SCM goops_class_of(SCM obj) {
    auto& v = vm();
    if (obj.is_fixnum()) return v.goops_class_integer;
    if (obj.is_char()) return v.goops_class_char;
    if (obj.is_bool()) return v.goops_class_boolean;
    if (obj.is_null()) return v.goops_class_null;
    if (obj.is_imp()) return v.goops_class_unknown;

    switch (obj.to_obj()->tag) {
    case ObjTag::Pair: return v.goops_class_pair;
    case ObjTag::Closure: return v.goops_class_procedure;
    case ObjTag::Symbol: return v.goops_class_symbol;
    case ObjTag::Vector:
    case ObjTag::WeakVector: return v.goops_class_vector;
    case ObjTag::String: return v.goops_class_string;
    case ObjTag::Bignum: return v.goops_class_integer;
    case ObjTag::Real: return v.goops_class_real;
    case ObjTag::Complex: return v.goops_class_complex;
    case ObjTag::Fraction: return v.goops_class_fraction;
    case ObjTag::Subr:
        if (as_obj<SubrObj>(obj)->generic.is_true()) return v.goops_class_primitive_generic;
        return v.goops_class_procedure;
    case ObjTag::ProcWithSetter: return v.goops_class_procedure_with_setter;
    case ObjTag::Keyword: return v.goops_class_keyword;
    case ObjTag::HashTable: return v.goops_class_hashtable;
    case ObjTag::Fluid: return v.goops_class_fluid;
    case ObjTag::Array: return v.goops_class_array;
    case ObjTag::UniformVector: return v.goops_class_uvec;
    case ObjTag::Smob: {
        auto* sm = as_obj<SmobObj>(obj);
        size_t tid = sm->smob_type;
        if (tid >= v.goops_smob_classes.size()) v.goops_smob_classes.resize(tid + 1, SCM_BOOL_F);
        if (v.goops_smob_classes[tid].is_false()) {
            const auto& info = v.smob_info(tid);
            bool app = static_cast<bool>(info.apply);
            SCM sup = app ? v.goops_class_applicable : v.goops_class_top;
            std::string nm = info.name.empty() ? "smob" : info.name;
            v.goops_smob_classes[tid] = make_class_from_template("<%s>", nm.c_str(), v.list1(RootedScm::from_rooted(sup)), app);
        }
        return v.goops_smob_classes[tid];
    }
    case ObjTag::Port: {
        auto* pt = as_obj<PortObj>(obj);
        int k = static_cast<int>(pt->kind);
        if (k < 0 || k > 3) return v.goops_class_port;
        int d = pt->is_output ? (pt->is_input ? 2 : 1) : 0;
        SCM pc = v.goops_port_classes[k][d];
        return pc.is_true() ? pc : v.goops_class_port;
    }
    case ObjTag::Struct: {
        uint32_t of = obj_class_flags(obj);
        if (of & CLASSF_GOOPS_VALID) {
            return struct_vtable(obj);
        }
        if (of & CLASSF_GOOPS) {
            return test_change_class(obj);
        }
        // Ordinary struct: lazily associate a GOOPS class in struct_table
        HandleScope hs(v.heap());
        Handle h_obj = hs.create(obj);
        SCM vt = struct_vtable(h_obj.get());
        Handle h_h = hs.create(struct_create_handle(vt));
        Handle h_data = hs.create(cdr(h_h.get()));
        if (is_pair(h_data.get()) && cdr(h_data.get()).is_true()) {
            return cdr(h_data.get());
        }
        SCM nm = is_pair(h_data.get()) ? car(h_data.get()) : SCM_BOOL_F;
        std::string name_copy;
        const char* cname = nullptr;
        if (is_symbol(nm)) {
            name_copy = as_obj<SymbolObj>(nm)->name;
            cname = name_copy.c_str();
        }
        bool app = (obj_class_flags(h_obj.get()) & CLASSF_OPERATOR) != 0;
        Handle h_cls = hs.create(goops_make_extended_class(cname, app));
        if (is_pair(h_data.get())) set_cdr(h_data, h_cls);
        return h_cls.get();
    }
    default: {
        size_t ti = static_cast<size_t>(obj.to_obj()->tag);
        if (ti < v.goops_tag_classes.size() && v.goops_tag_classes[ti].is_true()) {
            return v.goops_tag_classes[ti];
        }
        return v.goops_class_unknown;
    }
    }
}

SCM goops_resolve_generic(SCM gf, const SCM* args, size_t nargs, bool& is_closure_out) {
    auto& v = vm();
    is_closure_out = false;
    if (!is_struct(gf) || as_obj<StructObj>(gf)->is_compact()) v.wrong_type_arg("apply", 1, gf, "procedure");
    auto* gso = as_obj<StructObj>(gf);
    if (gso->full_gf_cache_tag() == gso->full_entity_proc() && is_closure(gso->full_gf_cache_clo())) [[likely]] {
        if (nargs == 1 && gso->full_gf_cache_cls1().is_undefined() && is_struct(args[0])) {
            SCM c0 = as_obj<StructObj>(args[0])->vtable;
            if (c0 == gso->full_gf_cache_cls0() && (struct_class_flags(c0) & CLASSF_GOOPS_VALID)) [[likely]] {
                is_closure_out = true;
                return gso->full_gf_cache_clo();
            }
        } else if (nargs == 2 && is_struct(args[0]) && is_struct(args[1])) {
            SCM c0 = as_obj<StructObj>(args[0])->vtable;
            SCM c1 = as_obj<StructObj>(args[1])->vtable;
            if (c0 == gso->full_gf_cache_cls0() && c1 == gso->full_gf_cache_cls1() &&
                (struct_class_flags(c0) & CLASSF_GOOPS_VALID) &&
                (struct_class_flags(c1) & CLASSF_GOOPS_VALID)) [[likely]] {
                is_closure_out = true;
                return gso->full_gf_cache_clo();
            }
        }
    }
    HandleScope hs(v.heap());
    Handle h_gf = hs.create(gf);
    Handle h_arg_list = hs.create(v.list_n_rooted(args, nargs));
    sync_gf_n_specialized(h_gf.get());
    gso = as_obj<StructObj>(h_gf.get());
    Handle h_cache = hs.create(gso->full_entity_proc());
    SCM cm = mcache_lookup_cmethod(h_cache.get(), h_arg_list.get());
    Handle h_cmethod = hs.create(cm);
    if (cm.is_false()) {
        auto old_mcv = MethodCacheView::try_from(h_cache.get());
        Handle h_old_cddr = hs.create(old_mcv ? old_mcv->cddr_cell() : SCM_BOOL_F);
        h_cmethod.set(goops_call_gf3("memoize-method!", h_gf.get(), h_arg_list.get(), h_cache.get()));
        gso = as_obj<StructObj>(h_gf.get());
        auto cur_mcv = MethodCacheView::try_from(h_cache.get());
        SCM cur_cddr = cur_mcv ? cur_mcv->cddr_cell() : SCM_BOOL_F;
        bool memoized_in_cache = (cur_cddr != h_old_cddr.get()) &&
                                 is_pair(h_cmethod.get()) && is_pair(cdr(h_cmethod.get())) &&
                                 (car(h_cmethod.get()).is_null() || is_pair(car(h_cmethod.get())));
        if (!memoized_in_cache) {
            return h_cmethod.get();
        }
    }
    if (!is_pair(h_cmethod.get()) || !is_pair(cdr(h_cmethod.get()))) {
        return h_cmethod.get();
    }
    // cmethod is (ENV FORMALS . BODY)
    SCM clo = SCM_BOOL_F;
    auto it = v.goops_cmethod_closures.find(h_cmethod.get());
    if (it != v.goops_cmethod_closures.end()) {
        clo = it->second;
    } else {
        HandleScope hs_cl(v.heap());
        Handle h_env = hs_cl.create(car(h_cmethod.get()));
        SCM code = cdr(h_cmethod.get());
        Handle h_formals = hs_cl.create(car(code));
        Handle h_body = hs_cl.create(cdr(code));
        clo = v.make_closure(h_formals, h_body, h_env);
        v.goops_cmethod_closures[h_cmethod.get()] = clo;
    }
    gso = as_obj<StructObj>(h_gf.get());
    // Populate monomorphic inline cache ONLY if the generic's method cache wasn't replaced mid-memoization!
    // Read args from h_arg_list (NOT raw args, which may point into reallocated eng.stack!).
    if (is_pair(gso->full_entity_proc()) && gso->full_entity_proc() == h_cache.get()) {
        SCM al = h_arg_list.get();
        if (nargs == 1 && is_pair(al) && is_struct(car(al))) {
            SCM c0 = as_obj<StructObj>(car(al))->vtable;
            if (is_struct(c0) && (struct_class_flags(c0) & CLASSF_GOOPS_VALID)) {
                auto& h = v.heap();
                gso->full_gf_cache_tag().set(h, gso, gso->full_entity_proc());
                gso->full_gf_cache_cls0().set(h, gso, c0);
                gso->full_gf_cache_cls1().set(h, gso, SCM_UNDEFINED);
                gso->full_gf_cache_clo().set(h, gso, clo);
            }
        } else if (nargs == 2 && is_pair(al) && is_pair(cdr(al)) &&
                   is_struct(car(al)) && is_struct(car(cdr(al)))) {
            SCM c0 = as_obj<StructObj>(car(al))->vtable;
            SCM c1 = as_obj<StructObj>(car(cdr(al)))->vtable;
            if (is_struct(c0) && (struct_class_flags(c0) & CLASSF_GOOPS_VALID) &&
                is_struct(c1) && (struct_class_flags(c1) & CLASSF_GOOPS_VALID)) {
                auto& h = v.heap();
                gso->full_gf_cache_tag().set(h, gso, gso->full_entity_proc());
                gso->full_gf_cache_cls0().set(h, gso, c0);
                gso->full_gf_cache_cls1().set(h, gso, c1);
                gso->full_gf_cache_clo().set(h, gso, clo);
            }
        }
    }
    is_closure_out = true;
    return clo;
}

SCM goops_apply_generic(SCM gf, const SCM* args, size_t nargs) {
    auto& v = vm();
    // Snapshot args via SafeSubrArgs before goops_resolve_generic so memoize-method! growing eng.stack
    // cannot invalidate a raw pointer into eng.stack (nor leave args unrooted on ASan fake stack).
    SafeSubrArgs safe(v.heap(), args, nargs);
    bool is_clo = false;
    SCM res = goops_resolve_generic(gf, safe.data(), safe.size(), is_clo);
    if (is_clo) return v.apply(res, safe.data(), safe.size());
    return res;
}

bool goops_generic_has_methods(SCM gf) {
    if (!is_struct(gf) || as_obj<StructObj>(gf)->slots.size() <= SI_GF_METHODS) return false;
    if (is_pair(raw_slot(gf, SI_GF_METHODS))) return true;
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_gf = hs.create(gf);
    if (is_a_class(h_gf.get(), v.goops_class_extended_generic)) {
        return is_pair(goops_gf_methods(h_gf.get()));
    }
    SCM ext_sym = v.make_symbol("extended-by");
    SCM ext_by = goops_slot_ref_opt(h_gf.get(), ext_sym);
    return is_pair(ext_by) && is_pair(goops_gf_methods(h_gf.get()));
}

// ============================================================================
// %init-goops-builtins & VM::init_goops()
// ============================================================================

static SCM init_goops_builtins_impl() {
    auto& v = vm();
    v.goops_module = v.current_module();
    v.goops_lookup_closure = v.module_lookup_closure(v.goops_module);
    v.goops_components = v.make_hashtable(37, WeakKind::KeyAlist);
    {
        HandleScope hs(v.heap());
        Handle h_no_method = hs.create(v.make_symbol("no-method"));
        v.goops_list_of_no_method = v.list1(h_no_method);
    }
    SCM mm = v.lookup("make-mutex");
    v.goops_hell_mutex = is_variable(mm) ? v.call0(as_obj<VariableObj>(mm)->value) : SCM_BOOL_F;

    // Register all GOOPS C primitives inside (oop goops) module
    define_goops_proc("class-of", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return goops_class_of(a[0]);
    });
    define_goops_proc("%compute-slots", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_class("%compute-slots", 1, a[0]);
        return build_slots_list(raw_slot(a[0], SI_DIRECT_SLOTS), raw_slot(a[0], SI_CPL));
    });
    define_goops_proc("get-keyword", 3, 0, false, [](const SCM* a, size_t) -> SCM {
        return goops_get_keyword(a[0], a[1], a[2]);
    });
    define_goops_proc("%initialize-object", 2, 0, false, [](const SCM* a, size_t) -> SCM {
        auto& vm_ = vm();
        HandleScope hs(vm_.heap());
        Handle h_obj = hs.create(a[0]);
        Handle h_initargs = hs.create(a[1]);
        validate_instance("%initialize-object", 1, h_obj.get());
        int64_t n_initargs = scm_ilength(h_initargs.get());
        if (n_initargs < 0 || (n_initargs & 1) != 0) {
            vm_.wrong_type_arg("%initialize-object", 2, h_initargs.get(), "even-length keyword list");
        }
        Handle h_cls = hs.create(struct_vtable(h_obj.get()));
        Handle h_gns = hs.create(raw_slot(h_cls.get(), SI_GETTERS_N_SETTERS));
        Handle h_slots = hs.create(raw_slot(h_cls.get(), SI_SLOTS));
        Handle h_kw_init_kw = hs.create(vm_.make_keyword("init-keyword"));

        Handle h_init_thunk = hs.create(SCM_BOOL_F);
        Handle h_slot_spec = hs.create(SCM_EOL);
        RootedListIter slots_it(hs, h_slots.get());
        RootedListIter gns_it(hs, h_gns.get());
        for (; slots_it.has_next() && gns_it.has_next(); slots_it.advance(), gns_it.advance()) {
            h_slot_spec.set(slots_it.current());
            if (!is_pair(h_slot_spec.get())) {
                vm_.misc_error("%initialize-object", "class contains bogus slot definition: ~S",
                               vm_.list1(h_slot_spec));
            }
            SCM slot_value = SCM_UNDEFINED;
            if (is_pair(cdr(h_slot_spec.get()))) {
                int64_t n = scm_ilength(cdr(h_slot_spec.get()));
                if (n < 0 || (n & 1) != 0) {
                    vm_.misc_error("%initialize-object", "class contains bogus slot definition: ~S",
                                   vm_.list1(h_slot_spec));
                }
                SCM tmp = i_get_keyword(h_kw_init_kw.get(), cdr(h_slot_spec.get()), n, SCM_UNDEFINED, "%initialize-object");
                if (!tmp.is_undefined()) {
                    if (!is_keyword(tmp)) {
                        Handle h_tmp = hs.create(tmp);
                        vm_.misc_error("%initialize-object", "initarg must be a keyword. It was ~S",
                                       vm_.list1(h_tmp));
                    }
                    slot_value = i_get_keyword(tmp, h_initargs.get(), n_initargs, SCM_UNDEFINED, "%initialize-object");
                }
            }
            SCM gns_entry = gns_it.current();
            if (!slot_value.is_undefined()) {
                set_slot_value(h_cls.get(), h_obj.get(), gns_entry, slot_value);
            } else if (is_pair(gns_entry) && is_pair(cdr(gns_entry))) {
                h_init_thunk.set(car(cdr(gns_entry)));
                if (h_init_thunk.get().is_true()) {
                    SCM cur = get_slot_value(h_cls.get(), h_obj.get(), gns_entry);
                    if (cur.is_unbound()) {
                        SCM v = vm_.call0(h_init_thunk.get());
                        set_slot_value(h_cls.get(), h_obj.get(), gns_it.current(), v);
                    }
                }
            }
        }
        return h_obj.get();
    });
    define_goops_proc("%prep-layout!", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return goops_prep_layout(a[0]);
    });
    define_goops_proc("%inherit-magic!", 2, 0, false, [](const SCM* a, size_t) -> SCM {
        return goops_inherit_magic(a[0], a[1]);
    });
    define_goops_proc("instance?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_goops_instance(a[0]));
    });
    define_goops_proc("class-name", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_class("class-name", 1, a[0]);
        return goops_slot_ref(a[0], vm().make_symbol("name"));
    });
    define_goops_proc("class-direct-supers", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_class("class-direct-supers", 1, a[0]);
        return goops_slot_ref(a[0], vm().make_symbol("direct-supers"));
    });
    define_goops_proc("class-direct-slots", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_class("class-direct-slots", 1, a[0]);
        return goops_slot_ref(a[0], vm().make_symbol("direct-slots"));
    });
    define_goops_proc("class-direct-subclasses", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_class("class-direct-subclasses", 1, a[0]);
        return goops_slot_ref(a[0], vm().make_symbol("direct-subclasses"));
    });
    define_goops_proc("class-direct-methods", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_class("class-direct-methods", 1, a[0]);
        return goops_slot_ref(a[0], vm().make_symbol("direct-methods"));
    });
    define_goops_proc("class-precedence-list", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_class("class-precedence-list", 1, a[0]);
        return goops_slot_ref(a[0], vm().make_symbol("cpl"));
    });
    define_goops_proc("class-slots", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_class("class-slots", 1, a[0]);
        return goops_slot_ref(a[0], vm().make_symbol("slots"));
    });
    define_goops_proc("class-environment", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_class("class-environment", 1, a[0]);
        return goops_slot_ref(a[0], vm().make_symbol("environment"));
    });
    define_goops_proc("generic-function-name", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_generic("generic-function-name", 1, a[0]);
        return vm().procedure_property(a[0], vm().sym_name);
    });
    define_goops_proc("generic-function-methods", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return goops_gf_methods(a[0]);
    });
    define_goops_proc("method-generic-function", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_method("method-generic-function", 1, a[0]);
        return goops_slot_ref(a[0], vm().make_symbol("generic-function"));
    });
    define_goops_proc("method-specializers", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_method("method-specializers", 1, a[0]);
        return goops_slot_ref(a[0], vm().make_symbol("specializers"));
    });
    define_goops_proc("method-procedure", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_method("method-procedure", 1, a[0]);
        return goops_slot_ref(a[0], vm().make_symbol("procedure"));
    });
    define_goops_proc("accessor-method-slot-definition", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        if (!is_accessor_method(a[0])) {
            vm().wrong_type_arg("accessor-method-slot-definition", 1, a[0], "accessor");
        }
        return goops_slot_ref(a[0], vm().make_symbol("slot-definition"));
    });
    define_goops_proc("%tag-body", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        // Our AST evaluator executes unmemoized body directly (works in both apply_generic and local-eval)
        return a[0];
    });
    define_goops_proc("make-unbound", 0, 0, false, [](const SCM*, size_t) -> SCM {
        return SCM_UNBOUND;
    });
    define_goops_proc("unbound?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(a[0].is_unbound());
    });
    define_goops_proc("assert-bound", 2, 0, false, [](const SCM* a, size_t) -> SCM {
        if (a[0].is_unbound()) return goops_call_gf1("slot-unbound", a[1]);
        return a[0];
    });
    auto validate_goops_scm_slot = [](const char* subr, SCM obj, size_t idx, bool for_write) {
        auto* st = as_obj<StructObj>(obj);
        SCM vt = struct_vtable(obj);
        SCM layout = is_struct(vt) ? raw_slot(vt, SI_LAYOUT) : SCM_BOOL_F;
        if (!is_symbol(layout)) vm().misc_error(subr, "invalid struct layout");
        const std::string& desc = as_obj<SymbolObj>(layout)->name;
        auto sd = decode_struct_slot(st, desc, idx);
        if (!sd) {
            vm().out_of_range(subr, vm().make_integer(static_cast<int64_t>(idx)));
        }
        if (sd->is_tail_len) {
            vm().misc_error(subr, "cannot access struct tail-length word as Scheme slot");
        }
        bool readable = sd->is_tail_elem ? (sd->prot == 'R' || sd->prot == 'W')
                                         : (sd->prot == 'r' || sd->prot == 'w');
        bool writable = sd->is_tail_elem ? (sd->prot == 'W') : (sd->prot == 'w');
        if (!for_write && !readable) {
            vm().misc_error(subr, "cannot access protected or opaque slot");
        }
        if (for_write && !writable) {
            vm().misc_error(subr, "cannot modify read-only or protected slot");
        }
        if (sd->type != 'p' && sd->type != 's') {
            vm().misc_error(subr, "cannot access unboxed slot as Scheme value");
        }
        if (for_write && sd->type != 'p') {
            vm().misc_error(subr, "cannot modify self-reference slot");
        }
    };
    define_goops_proc("@assert-bound-ref", 2, 0, false, [validate_goops_scm_slot](const SCM* a, size_t) -> SCM {
        if (!is_struct(a[0])) vm().wrong_type_arg("@assert-bound-ref", 1, a[0], "struct");
        int64_t idx = scm_to_int64(a[1], "@assert-bound-ref", 2);
        auto* st = as_obj<StructObj>(a[0]);
        if (idx < 0 || static_cast<size_t>(idx) >= st->slots.size()) vm().out_of_range("@assert-bound-ref", a[1]);
        validate_goops_scm_slot("@assert-bound-ref", a[0], static_cast<size_t>(idx), false);
        SCM val = struct_read_scm_slot(st, static_cast<size_t>(idx));
        if (val.is_unbound()) return goops_call_gf1("slot-unbound", a[0]);
        return val;
    });
    define_goops_proc("@slot-ref", 2, 0, false, [validate_goops_scm_slot](const SCM* a, size_t) -> SCM {
        if (!is_struct(a[0])) vm().wrong_type_arg("@slot-ref", 1, a[0], "struct");
        int64_t idx = scm_to_int64(a[1], "@slot-ref", 2);
        auto* st = as_obj<StructObj>(a[0]);
        if (idx < 0 || static_cast<size_t>(idx) >= st->slots.size()) vm().out_of_range("@slot-ref", a[1]);
        validate_goops_scm_slot("@slot-ref", a[0], static_cast<size_t>(idx), false);
        return struct_read_scm_slot(st, static_cast<size_t>(idx));
    });
    define_goops_proc("@slot-set!", 3, 0, false, [validate_goops_scm_slot](const SCM* a, size_t) -> SCM {
        if (!is_struct(a[0])) vm().wrong_type_arg("@slot-set!", 1, a[0], "struct");
        int64_t idx = scm_to_int64(a[1], "@slot-set!", 2);
        auto* st = as_obj<StructObj>(a[0]);
        if (idx < 0 || static_cast<size_t>(idx) >= st->slots.size()) vm().out_of_range("@slot-set!", a[1]);
        validate_goops_scm_slot("@slot-set!", a[0], static_cast<size_t>(idx), true);
        set_raw_slot(a[0], static_cast<size_t>(idx), a[2]);
        return SCM_UNSPECIFIED;
    });
    define_goops_proc("%fast-slot-ref", 2, 0, false, [validate_goops_scm_slot](const SCM* a, size_t) -> SCM {
        validate_instance("%fast-slot-ref", 1, a[0]);
        SCM vt = struct_vtable(a[0]);
        if (!is_struct(vt) || as_obj<StructObj>(vt)->slots.size() <= SI_NFIELDS) {
            vm().out_of_range("%fast-slot-ref", a[1]);
        }
        SCM nf = raw_slot(vt, SI_NFIELDS);
        int64_t n = nf.is_fixnum() ? nf.to_fixnum() : 0;
        int64_t idx = scm_to_int64(a[1], "%fast-slot-ref", 2);
        auto* st = as_obj<StructObj>(a[0]);
        if (idx < 0 || idx >= n || static_cast<size_t>(idx) >= st->slots.size()) vm().out_of_range("%fast-slot-ref", a[1]);
        validate_goops_scm_slot("%fast-slot-ref", a[0], static_cast<size_t>(idx), false);
        return raw_slot(a[0], static_cast<size_t>(idx));
    });
    define_goops_proc("%fast-slot-set!", 3, 0, false, [validate_goops_scm_slot](const SCM* a, size_t) -> SCM {
        validate_instance("%fast-slot-set!", 1, a[0]);
        SCM vt = struct_vtable(a[0]);
        if (!is_struct(vt) || as_obj<StructObj>(vt)->slots.size() <= SI_NFIELDS) {
            vm().out_of_range("%fast-slot-set!", a[1]);
        }
        SCM nf = raw_slot(vt, SI_NFIELDS);
        int64_t n = nf.is_fixnum() ? nf.to_fixnum() : 0;
        int64_t idx = scm_to_int64(a[1], "%fast-slot-set!", 2);
        auto* st = as_obj<StructObj>(a[0]);
        if (idx < 0 || idx >= n || static_cast<size_t>(idx) >= st->slots.size()) vm().out_of_range("%fast-slot-set!", a[1]);
        validate_goops_scm_slot("%fast-slot-set!", a[0], static_cast<size_t>(idx), true);
        set_raw_slot(a[0], static_cast<size_t>(idx), a[2]);
        return SCM_UNSPECIFIED;
    });
    define_goops_proc("slot-ref-using-class", 3, 0, false, [](const SCM* a, size_t) -> SCM {
        auto& vm_ = vm();
        validate_class("slot-ref-using-class", 1, a[0]);
        validate_instance("slot-ref-using-class", 2, a[1]);
        if (!is_symbol(a[2])) vm_.wrong_type_arg("slot-ref-using-class", 3, a[2], "symbol");
        HandleScope hs(vm_.heap());
        Handle h_cls = hs.create(a[0]);
        Handle h_obj = hs.create(a[1]);
        Handle h_sym = hs.create(a[2]);
        SCM res = get_slot_value_using_name(h_cls.get(), h_obj.get(), h_sym.get());
        if (res.is_unbound()) return goops_call_gf3("slot-unbound", h_cls.get(), h_obj.get(), h_sym.get());
        return res;
    });
    define_goops_proc("slot-set-using-class!", 4, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_class("slot-set-using-class!", 1, a[0]);
        validate_instance("slot-set-using-class!", 2, a[1]);
        if (!is_symbol(a[2])) vm().wrong_type_arg("slot-set-using-class!", 3, a[2], "symbol");
        return set_slot_value_using_name(a[0], a[1], a[2], a[3]);
    });
    define_goops_proc("slot-bound-using-class?", 3, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_class("slot-bound-using-class?", 1, a[0]);
        validate_instance("slot-bound-using-class?", 2, a[1]);
        if (!is_symbol(a[2])) vm().wrong_type_arg("slot-bound-using-class?", 3, a[2], "symbol");
        return SCM::from_bool(!get_slot_value_using_name(a[0], a[1], a[2]).is_unbound());
    });
    define_goops_proc("slot-exists-using-class?", 3, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_class("slot-exists-using-class?", 1, a[0]);
        validate_instance("slot-exists-using-class?", 2, a[1]);
        if (!is_symbol(a[2])) vm().wrong_type_arg("slot-exists-using-class?", 3, a[2], "symbol");
        return test_slot_existence(a[0], a[1], a[2]);
    });
    define_goops_proc("slot-ref", 2, 0, false, [](const SCM* a, size_t) -> SCM {
        return goops_slot_ref(a[0], a[1]);
    });
    define_goops_proc("slot-set!", 3, 0, false, [](const SCM* a, size_t) -> SCM {
        return goops_slot_set(a[0], a[1], a[2]);
    });
    define_goops_proc("slot-bound?", 2, 0, false, [](const SCM* a, size_t) -> SCM {
        auto& vm_ = vm();
        validate_instance("slot-bound?", 1, a[0]);
        if (!is_symbol(a[1])) vm_.wrong_type_arg("slot-bound?", 2, a[1], "symbol");
        HandleScope hs(vm_.heap());
        Handle h_obj = hs.create(a[0]);
        Handle h_sym = hs.create(a[1]);
        SCM cls = test_change_class(h_obj.get());
        return SCM::from_bool(!get_slot_value_using_name(cls, h_obj.get(), h_sym.get()).is_unbound());
    });
    define_goops_proc("slot-exists?", 2, 0, false, [](const SCM* a, size_t) -> SCM {
        auto& vm_ = vm();
        validate_instance("slot-exists?", 1, a[0]);
        if (!is_symbol(a[1])) vm_.wrong_type_arg("slot-exists?", 2, a[1], "symbol");
        HandleScope hs(vm_.heap());
        Handle h_obj = hs.create(a[0]);
        Handle h_sym = hs.create(a[1]);
        SCM cls = test_change_class(h_obj.get());
        return test_slot_existence(cls, h_obj.get(), h_sym.get());
    });
    define_goops_proc("%allocate-instance", 2, 0, false, [](const SCM* a, size_t) -> SCM {
        return goops_allocate_instance(a[0], a[1]);
    });
    define_goops_proc("%set-object-setter!", 2, 0, false, [](const SCM* a, size_t) -> SCM {
        if (!is_struct(a[0])) vm().wrong_type_arg("%set-object-setter!", 1, a[0], "entity or operator class");
        auto* st = as_obj<StructObj>(a[0]);
        auto full = st->as_full();
        if (!full) vm().wrong_type_arg("%set-object-setter!", 1, a[0], "entity or operator class");
        uint32_t of = obj_class_flags(a[0]);
        if ((of & CLASSF_ENTITY) != 0 || st->is_entity) {
            full.entity_setter().set(vm().heap(), st, a[1]);
        } else if (auto opv = OperatorVTableView::try_from_vtable(a[0])) {
            if (!opv->set_setter(vm().heap(), a[1])) {
                vm().wrong_type_arg("%set-object-setter!", 1, a[0], "entity or operator class");
            }
            full.entity_setter().set(vm().heap(), st, a[1]);
        } else {
            vm().wrong_type_arg("%set-object-setter!", 1, a[0], "entity or operator class");
        }
        return SCM_UNSPECIFIED;
    });
    define_goops_proc("%modify-instance", 2, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_instance("%modify-instance", 1, a[0]);
        validate_instance("%modify-instance", 2, a[1]);
        if (is_goops_class(a[0]) || is_struct_vtable(a[0])) {
            vm().wrong_type_arg("%modify-instance", 1, a[0], "non-class instance");
        }
        if (is_goops_class(a[1]) || is_struct_vtable(a[1])) {
            vm().wrong_type_arg("%modify-instance", 2, a[1], "non-class instance");
        }
        auto* o = as_obj<StructObj>(a[0]);
        auto* n = as_obj<StructObj>(a[1]);
        if (o->is_compact() || n->is_compact()) vm().wrong_type_arg("%modify-instance", 1, o->is_compact() ? a[0] : a[1], "instance");
        auto& h = vm().heap();
        SCM tmp_vt = o->vtable;
        o->vtable.set(h, o, n->vtable);
        n->vtable.set(h, n, tmp_vt);
        o->slots.swap_with_barrier(h, o, n->slots, n);
        std::swap(o->full_tail_len(), n->full_tail_len());
        std::swap(o->full_tail_start(), n->full_tail_start());
        std::swap(o->has_tail, n->has_tail);
        std::swap(o->is_entity, n->is_entity);
        std::swap(o->is_operator, n->is_operator);
        SCM tmp_proc = o->full_entity_proc();
        o->full_entity_proc().set(h, o, n->full_entity_proc());
        n->full_entity_proc().set(h, n, tmp_proc);
        SCM tmp_setter = o->full_entity_setter();
        o->full_entity_setter().set(h, o, n->full_entity_setter());
        n->full_entity_setter().set(h, n, tmp_setter);
        std::swap(o->full_vtable_flags(), n->full_vtable_flags());
        // Swap full_data_id() so the old-class snapshot `n` carries `o`'s goops_hell token during
        // update-instance-for-different-class (exact GNU Guile 1.8.8 SCM_STRUCT_DATA swap semantics).
        std::swap(o->full_data_id(), n->full_data_id());
        o->vt_layout_cached = false;
        n->vt_layout_cached = false;
        // Invalidate monomorphic generic dispatch caches on both modified instances
        o->full_gf_cache_tag().set(h, o, SCM_UNDEFINED);
        o->full_gf_cache_cls0().set(h, o, SCM_BOOL_F);
        o->full_gf_cache_cls1().set(h, o, SCM_UNDEFINED);
        o->full_gf_cache_clo().set(h, o, SCM_BOOL_F);
        n->full_gf_cache_tag().set(h, n, SCM_UNDEFINED);
        n->full_gf_cache_cls0().set(h, n, SCM_BOOL_F);
        n->full_gf_cache_cls1().set(h, n, SCM_UNDEFINED);
        n->full_gf_cache_clo().set(h, n, SCM_BOOL_F);
        if (h.alloc_gen() == BumpBlock::GEN_YOUNG) {
            h.remember_obj(o);
            h.remember_obj(n);
        }
        vm().invalidate_goops_classes();
        return SCM_UNSPECIFIED;
    });
    define_goops_proc("%modify-class", 2, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_class("%modify-class", 1, a[0]);
        validate_class("%modify-class", 2, a[1]);
        auto* o = as_obj<StructObj>(a[0]);
        auto* n = as_obj<StructObj>(a[1]);
        if (o->is_compact() || n->is_compact()) vm().wrong_type_arg("%modify-class", 1, o->is_compact() ? a[0] : a[1], "class");
        if (o->vtable == a[0] || n->vtable == a[1]) {
            vm().misc_error("%modify-class", "cannot modify self-vtable metaclass");
        }
        auto& h = vm().heap();
        SCM tmp_vt = o->vtable;
        o->vtable.set(h, o, n->vtable);
        n->vtable.set(h, n, tmp_vt);
        o->slots.swap_with_barrier(h, o, n->slots, n);
        std::swap(o->full_tail_len(), n->full_tail_len());
        std::swap(o->full_tail_start(), n->full_tail_start());
        std::swap(o->has_tail, n->has_tail);
        std::swap(o->is_entity, n->is_entity);
        std::swap(o->is_operator, n->is_operator);
        SCM tmp_proc = o->full_entity_proc();
        o->full_entity_proc().set(h, o, n->full_entity_proc());
        n->full_entity_proc().set(h, n, tmp_proc);
        SCM tmp_setter = o->full_entity_setter();
        o->full_entity_setter().set(h, o, n->full_entity_setter());
        n->full_entity_setter().set(h, n, tmp_setter);
        std::swap(o->full_vtable_flags(), n->full_vtable_flags());
        o->vt_layout_cached = false;
        n->vt_layout_cached = false;
        (void)struct_write_self_slot(h, o, SI_VTABLE, a[0]);
        (void)struct_write_self_slot(h, n, SI_VTABLE, a[1]);
        if (h.alloc_gen() == BumpBlock::GEN_YOUNG) {
            h.remember_obj(o);
            h.remember_obj(n);
        }
        // Redirect existing instances of `old` to point to the old-class snapshot `new`,
        // collect live dispatch-cache generic functions, AND clear stale method code-tables!
        ScmRootVec live_gfs(h);
        h.for_each_live_struct([&](StructObj* st) {
            if (st != o && st != n) {
                if (st->vtable == a[0]) { st->vtable.set(h, st, a[1]); }
                else if (st->vtable == a[1]) { st->vtable.set(h, st, a[0]); }
            }
            SCM s = SCM::from_obj(st);
            if (!st->is_compact()) {
                if ((obj_class_flags(s) & CLASSF_PURE_GENERIC) != 0 ||
                    (is_generic_obj(s) && is_pair(st->get_entity_proc()))) {
                    live_gfs.push_back(s);
                }
                if (is_method_obj(s) && st->slots.size() > SI_M_CODE_TABLE) {
                    set_raw_slot(s, SI_M_CODE_TABLE, SCM_EOL);
                }
            }
        });
        vm().goops_cmethod_closures.clear();
        for (size_t i = 0; i < live_gfs.size(); ++i) {
            clear_method_cache(live_gfs[i]);
        }
        vm().invalidate_goops_classes();
        return SCM_UNSPECIFIED;
    });
    define_goops_proc("%invalidate-class", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_class("%invalidate-class", 1, a[0]);
        clear_class_flags(a[0], CLASSF_GOOPS_VALID);
        vm().invalidate_goops_classes();
        return SCM_UNSPECIFIED;
    });
    define_goops_proc("%invalidate-method-cache!", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        if (!is_pure_generic(a[0]) && !is_generic_obj(a[0])) {
            vm().wrong_type_arg("%invalidate-method-cache!", 1, a[0], "generic function");
        }
        std::unordered_set<uint64_t> visited;
        std::function<void(SCM)> invalidate = [&](SCM gf) {
            if (!is_pure_generic(gf) && !is_generic_obj(gf)) return;
            vm().check_c_stack();
            uint64_t did = get_data_id(as_obj<StructObj>(gf));
            if (!visited.insert(did).second) return;
            HandleScope hs(vm().heap());
            Handle h_gf = hs.create(gf);
            auto* gso = as_obj<StructObj>(h_gf.get());
            gso->full_gf_cache_tag().set(vm().heap(), gso, SCM_UNDEFINED);
            auto clear_methods_code_tables = [](SCM methods_list) {
                for (CheckedListIter mit(methods_list); mit.has_next(); mit.advance()) {
                    if (auto mv = GoopsMethodView::try_from(vm(), mit.current())) {
                        set_raw_slot(mit.current(), SI_M_CODE_TABLE, SCM_EOL);
                    }
                }
            };
            Handle h_methods = hs.create(raw_slot(h_gf.get(), SI_GF_METHODS));
            clear_methods_code_tables(h_methods.get());
            Handle h_used_by = hs.create(raw_slot(h_gf.get(), SI_GF_USED_BY));
            if (h_used_by.get().is_true()) {
                Handle h_u = hs.create(h_used_by.get());
                Handle h_uslow = hs.create(h_used_by.get());
                size_t ustep = 0;
                while (is_pair(h_u.get())) {
                    SCM ug = car(h_u.get());
                    if (is_pure_generic(ug) ||
                        (is_struct(ug) && !as_obj<StructObj>(ug)->is_compact() &&
                         ((obj_class_flags(ug) & CLASSF_ENTITY) || as_obj<StructObj>(ug)->is_entity) &&
                         is_pair(as_obj<StructObj>(ug)->get_entity_proc()))) {
                        invalidate(ug);
                    }
                    h_u.set(cdr(h_u.get()));
                    if (++ustep > 0 && h_u.get() == h_uslow.get()) break;
                    if ((ustep & 1) == 0 && is_pair(h_uslow.get())) h_uslow.set(cdr(h_uslow.get()));
                }
            }
            gso = as_obj<StructObj>(h_gf.get());
            if ((obj_class_flags(h_gf.get()) & CLASSF_PURE_GENERIC) != 0 ||
                is_pair(gso->get_entity_proc())) {
                clear_method_cache(h_gf.get());
            }
            // For <extended-generic>, also clear code-tables on inherited methods from `extends` ancestors
            if (vm().goops_class_extended_generic.is_true() &&
                is_a_class(h_gf.get(), vm().goops_class_extended_generic)) {
                std::unordered_set<uint64_t> ext_vis;
                std::function<void(SCM)> clear_ancestor_tables = [&](SCM egf) {
                    vm().check_c_stack();
                    if (!is_struct(egf) || as_obj<StructObj>(egf)->is_compact()) return;
                    if (!ext_vis.insert(get_data_id(as_obj<StructObj>(egf))).second) return;
                    HandleScope hs_e(vm().heap());
                    Handle h_eg = hs_e.create(egf);
                    clear_methods_code_tables(raw_slot(h_eg.get(), SI_GF_METHODS));
                    if (is_a_class(h_eg.get(), vm().goops_class_extended_generic)) {
                        Handle h_ex = hs_e.create(goops_slot_ref_opt(h_eg.get(), vm().make_symbol("extends")));
                        Handle h_ec = hs_e.create(h_ex.get());
                        Handle h_es = hs_e.create(h_ex.get());
                        size_t s = 0;
                        while (is_pair(h_ec.get())) {
                            clear_ancestor_tables(car(h_ec.get()));
                            h_ec.set(cdr(h_ec.get()));
                            if (++s > 0 && h_ec.get() == h_es.get()) break;
                            if ((s & 1) == 0 && is_pair(h_es.get())) h_es.set(cdr(h_es.get()));
                        }
                    }
                };
                clear_ancestor_tables(h_gf.get());
            }
            gso = as_obj<StructObj>(h_gf.get());
            if (gso->slots.size() > SI_GF_EXTENDED_BY) {
                Handle h_e = hs.create(raw_slot(h_gf.get(), SI_GF_EXTENDED_BY));
                Handle h_eslow = hs.create(h_e.get());
                size_t estep = 0;
                while (is_pair(h_e.get())) {
                    SCM eg = car(h_e.get());
                    if (is_pure_generic(eg) ||
                        (is_struct(eg) && !as_obj<StructObj>(eg)->is_compact() &&
                         ((obj_class_flags(eg) & CLASSF_ENTITY) || as_obj<StructObj>(eg)->is_entity) &&
                         is_pair(as_obj<StructObj>(eg)->get_entity_proc()))) {
                        invalidate(eg);
                    }
                    h_e.set(cdr(h_e.get()));
                    if (++estep > 0 && h_e.get() == h_eslow.get()) break;
                    if ((estep & 1) == 0 && is_pair(h_eslow.get())) h_eslow.set(cdr(h_eslow.get()));
                }
            }
            sync_gf_n_specialized(h_gf.get());
        };
        invalidate(a[0]);
        return SCM_UNSPECIFIED;
    });
    define_goops_proc("generic-capability?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        if (!vm().is_procedure(a[0])) vm().wrong_type_arg("generic-capability?", 1, a[0], "procedure");
        return SCM::from_bool(is_subr(a[0]) && as_obj<SubrObj>(a[0])->generic_capable);
    });
    define_goops_proc("enable-primitive-generic!", 0, 0, true, [](const SCM* a, size_t nargs) -> SCM {
        auto& vm_ = vm();
        HandleScope hs(vm_.heap());
        Handle h_subrs = hs.create(nargs > 0 ? a[0] : SCM_EOL);
        Handle h_kw_name = hs.create(vm_.make_keyword("name"));
        Handle h_subr = hs.create(SCM_BOOL_F);
        while (is_pair(h_subrs.get())) {
            h_subr.set(car(h_subrs.get()));
            if (!is_subr(h_subr.get()) || !as_obj<SubrObj>(h_subr.get())->generic_capable) {
                vm_.wrong_type_arg("enable-primitive-generic!", 1, h_subr.get(), "generic-capable primitive");
            }
            if (as_obj<SubrObj>(h_subr.get())->generic.is_false()) {
                HandleScope hs_inner(vm_.heap());
                Handle h_name_sym = hs_inner.create(vm_.make_symbol(as_obj<SubrObj>(h_subr.get())->name));
                SCM gf = goops_make(vm_.list3(RootedScm::from_rooted(vm_.goops_class_generic), h_kw_name, h_name_sym));
                auto* so = as_obj<SubrObj>(h_subr.get());
                so->generic.set(vm_.heap(), so, gf);
                vm_.invalidate_fast_builtins();
            }
            h_subrs.set(cdr(h_subrs.get()));
        }
        return SCM_UNSPECIFIED;
    });
    define_goops_proc("primitive-generic-generic", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        auto& vm_ = vm();
        if (!is_subr(a[0]) || !as_obj<SubrObj>(a[0])->generic_capable) {
            vm_.wrong_type_arg("primitive-generic-generic", 1, a[0], "primitive generic");
        }
        if (!as_obj<SubrObj>(a[0])->generic.is_false()) {
            return as_obj<SubrObj>(a[0])->generic;
        }
        HandleScope hs(vm_.heap());
        Handle h_subr = hs.create(a[0]);
        Handle h_kw_name = hs.create(vm_.make_keyword("name"));
        Handle h_name_sym = hs.create(vm_.make_symbol(as_obj<SubrObj>(h_subr.get())->name));
        SCM gf = goops_make(vm_.list3(RootedScm::from_rooted(vm_.goops_class_generic), h_kw_name, h_name_sym));
        auto* so = as_obj<SubrObj>(h_subr.get());
        so->generic.set(vm_.heap(), so, gf);
        vm_.invalidate_fast_builtins();
        return so->generic;
    });
    auto cam_fn = [](const SCM* a, size_t) -> SCM {
        validate_generic("%compute-applicable-methods", 1, a[0]);
        int64_t n = scm_ilength(a[1]);
        if (n < 0) vm().wrong_type_arg("%compute-applicable-methods", 2, a[1], "list");
        return compute_applicable_methods_impl(a[0], a[1], n, true);
    };
    define_goops_proc("%compute-applicable-methods", 2, 0, false, cam_fn);
    define_goops_proc("compute-applicable-methods", 2, 0, false, cam_fn);
    define_goops_proc("make", 0, 0, true, [](const SCM* a, size_t nargs) -> SCM {
        return goops_make(nargs > 0 ? a[0] : SCM_EOL);
    });
    define_goops_proc("find-method", 0, 0, true, [](const SCM* a, size_t nargs) -> SCM {
        SCM l = nargs > 0 ? a[0] : SCM_EOL;
        int64_t len = scm_ilength(l);
        if (len <= 0) vm().wrong_num_args("find-method");
        HandleScope hs(vm().heap());
        Handle h_gf = hs.create(car(l));
        Handle h_l = hs.create(cdr(l));
        validate_generic("find-method", 1, h_gf.get());
        if (goops_gf_methods(h_gf.get()).is_null()) {
            vm().misc_error("find-method", "no methods for generic ~S", vm().list1(h_gf));
        }
        return compute_applicable_methods_impl(h_gf.get(), h_l.get(), len - 1, true);
    });
    define_goops_proc("%method-more-specific?", 3, 0, false, [](const SCM* a, size_t) -> SCM {
        validate_method("%method-more-specific?", 1, a[0]);
        validate_method("%method-more-specific?", 2, a[1]);
        int64_t len = scm_ilength(a[2]);
        auto spec_prefix_len = [](SCM s) -> int64_t {
            int64_t n = 0;
            SCM slow = s;
            while (is_pair(s)) {
                ++n;
                s = cdr(s);
                if (s == slow) vm().misc_error("%method-more-specific?", "cyclic method specializers");
                if ((n & 1) == 0 && is_pair(slow)) slow = cdr(slow);
            }
            return n;
        };
        int64_t m1_s = spec_prefix_len(raw_slot(a[0], SI_M_SPECIALIZERS));
        int64_t m2_s = spec_prefix_len(raw_slot(a[1], SI_M_SPECIALIZERS));
        if (len < 0 || (len < m1_s && len < m2_s)) {
            vm().wrong_type_arg("%method-more-specific?", 3, a[2], "list of classes");
        }
        std::vector<SCM> targs;
        targs.reserve(static_cast<size_t>(len));
        for (SCM p = a[2]; is_pair(p); p = cdr(p)) {
            if (!is_goops_class(car(p))) {
                vm().wrong_type_arg("%method-more-specific?", 3, a[2], "list of classes");
            }
            targs.push_back(car(p));
        }
        return SCM::from_bool(more_specific_p(a[0], a[1], targs.data(), targs.size()));
    });
    define_goops_proc("pure-generic?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_pure_generic(a[0]));
    });
    define_goops_proc("%goops-loaded", 0, 0, false, [](const SCM*, size_t) -> SCM {
        vm().goops_loaded = true;
        return SCM_UNSPECIFIED;
    });

    // Build all GOOPS built-in classes
    create_basic_classes();
    create_standard_classes();
    create_struct_classes();
    create_port_classes();

    // Create no-applicable-method generic
    {
        HandleScope hs(v.heap());
        Handle h_nam_sym = hs.create(v.make_symbol("no-applicable-method"));
        Handle h_kw_name = hs.create(v.make_keyword("name"));
        v.goops_no_applicable_method = v.permanent_object(
            goops_make(v.list3(RootedScm::from_rooted(v.goops_class_generic), h_kw_name, h_nam_sym)));
        goops_defvar(h_nam_sym.get(), v.goops_no_applicable_method);
    }

    return SCM_UNSPECIFIED;
}

void VM::init_goops() {
    define_proc("%init-goops-builtins", 0, 0, false, [](const SCM*, size_t) -> SCM {
        return init_goops_builtins_impl();
    });
    define_proc("primitive-generic?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_subr(a[0]) && as_obj<SubrObj>(a[0])->generic.is_true());
    });
}

} // namespace guile
