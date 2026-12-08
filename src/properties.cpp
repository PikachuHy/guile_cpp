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
#include "guile_cpp/checked_ops.hpp"
#include "guile_cpp/runtime_views.hpp"
#include <unordered_set>

namespace guile {

static bool is_proper_alist(SCM lst) {
    if (scm_ilength(lst) < 0) return false;
    for (SCM cur = lst; is_pair(cur); cur = cdr(cur)) {
        if (!is_pair(car(cur))) return false;
    }
    return true;
}

SCM VM::object_properties(SCM obj) {
    return hash_ref(obj_props_table, obj, SCM_EOL, HashMode::Eq);
}

void VM::set_object_properties(RootedScm obj, RootedScm props) {
    hash_set(obj_props_table, obj.get(), props.get(), HashMode::Eq);
}

SCM VM::source_properties(SCM obj) {
    if (!is_pair(obj)) return SCM_EOL;
    SCM h = hash_get_handle(src_props_table, obj, HashMode::Eq);
    if (is_pair(h)) return cdr(h);
    auto it = src_pos_map.find(obj.to_obj());
    if (it != src_pos_map.end()) {
        SCM filename = it->second.filename;
        int64_t line = it->second.line;
        int64_t col = it->second.col;
        HandleScope hs(heap_);
        Handle h_fn = hs.create(filename);
        Handle h_p1 = hs.create(cons(RootedScm::from_rooted(sym_filename), h_fn));
        Handle h_line = hs.create(make_integer(line));
        Handle h_p2 = hs.create(cons(RootedScm::from_rooted(sym_line), h_line));
        Handle h_col = hs.create(make_integer(col));
        Handle h_p3 = hs.create(cons(RootedScm::from_rooted(sym_column), h_col));
        return list3(h_p1, h_p2, h_p3);
    }
    return SCM_EOL;
}

void VM::set_source_properties(RootedScm obj_r, RootedScm props_r) {
    SCM obj = obj_r.get();
    if (!is_pair(obj)) return;
    src_pos_map.erase(obj.to_obj());
    hash_set(src_props_table, obj, props_r.get(), HashMode::Eq);
}

void VM::set_source_position(SCM pair_obj, SCM filename, int64_t line, int64_t col) {
    if (!is_pair(pair_obj)) return;
    if (is_hashtable(src_props_table) && as_obj<HashTableObj>(src_props_table)->count > 0) {
        hash_remove(src_props_table, pair_obj, HashMode::Eq);
    }
    Obj* po = pair_obj.to_obj();
    src_pos_map[po] = {filename, line, col};
    if (Heap::is_young_obj(po) || Heap::is_young_scm(filename)) {
        src_pos_has_young = true;
    }
}

SCM VM::source_property(SCM obj, SCM key) {
    if (!is_pair(obj)) return SCM_BOOL_F;
    SCM h = hash_get_handle(src_props_table, obj, HashMode::Eq);
    if (is_pair(h)) {
        SCM pair = safe_assq_opt(key, cdr(h));
        return is_pair(pair) ? cdr(pair) : SCM_BOOL_F;
    }
    auto it = src_pos_map.find(obj.to_obj());
    if (it != src_pos_map.end()) {
        if (key == sym_line) return make_integer(it->second.line);
        if (key == sym_column) return make_integer(it->second.col);
        if (key == sym_filename) return it->second.filename;
    }
    return SCM_BOOL_F;
}

void VM::set_source_property(RootedScm obj_r, RootedScm key_r, RootedScm val_r) {
    if (!is_pair(obj_r.get())) return;
    HandleScope hs(heap_);
    Handle h_obj = hs.create(obj_r.get());
    Handle h_key = hs.create(key_r.get());
    Handle h_val = hs.create(val_r.get());
    SCM h = hash_get_handle(src_props_table, h_obj.get(), HashMode::Eq);
    bool had_h = is_pair(h);
    Handle h_props = hs.create(had_h ? cdr(h) : source_properties(h_obj.get()));
    SCM pair = safe_assq_opt(h_key.get(), h_props.get());
    if (is_pair(pair)) {
        Handle h_pair = hs.create(pair);
        set_cdr(h_pair, h_val);
        if (!had_h) set_source_properties(h_obj, h_props);
    } else {
        Handle h_entry = hs.create(cons(h_key, h_val));
        Handle h_updated = hs.create(cons(h_entry, h_props));
        set_source_properties(h_obj, h_updated);
    }
}

SCM VM::procedure_properties(SCM proc) {
    if (is_proc_with_setter(proc)) {
        // In GNU Guile 1.8.8, a procedure-with-setter wrapper maintains its own isolated
        // procedure-properties alist (never inheriting custom properties from getter),
        // while still exposing the underlying getter's 'arity when not overridden.
        HandleScope hs(heap_);
        Handle h_proc = hs.create(proc);
        Handle h_p = hs.create(is_hashtable(proc_props_table)
                               ? hash_ref(proc_props_table, h_proc.get(), SCM_EOL, HashMode::Eq)
                               : SCM_EOL);
        Handle h_sym_arity = hs.create(make_symbol("arity"));
        if (safe_assq_opt(h_sym_arity.get(), h_p.get()).is_false()) {
            std::unordered_set<uint64_t> seen;
            SCM cur = h_proc.get();
            while (is_proc_with_setter(cur) && seen.insert(cur.bits).second) {
                cur = as_obj<ProcWithSetterObj>(cur)->getter;
            }
            if (!is_proc_with_setter(cur)) {
                SCM gp = procedure_properties(cur);
                SCM ap = safe_assq_opt(h_sym_arity.get(), gp);
                if (is_pair(ap)) {
                    Handle h_av = hs.create(cdr(ap));
                    Handle h_entry = hs.create(cons(h_sym_arity, h_av));
                    h_p.set(cons(h_entry, h_p));
                }
            }
        }
        return h_p.get();
    }
    if (is_subr(proc)) {
        HandleScope hs(heap_);
        Handle h_proc = hs.create(proc);
        auto* s = as_obj<SubrObj>(h_proc.get());
        Handle h_p = hs.create(s->props);
        // Ensure arity and name are present if queried
        if (safe_assq_opt(sym_name, h_p.get()).is_false() && !s->name.empty()) {
            Handle h_nm = hs.create(make_symbol(s->name));
            Handle h_entry = hs.create(cons(RootedScm::from_rooted(sym_name), h_nm));
            h_p.set(cons(h_entry, h_p));
        }
        Handle h_sym_arity = hs.create(make_symbol("arity"));
        if (safe_assq_opt(h_sym_arity.get(), h_p.get()).is_false()) {
            Handle h_req = hs.create(make_integer(s->req));
            Handle h_opt = hs.create(make_integer(s->opt));
            Handle h_ar = hs.create(list3(h_req, h_opt, imm_bool(s->rst)));
            Handle h_entry = hs.create(cons(h_sym_arity, h_ar));
            h_p.set(cons(h_entry, h_p));
        }
        return h_p.get();
    }
    if (is_closure(proc)) {
        HandleScope hs(heap_);
        Handle h_proc = hs.create(proc);
        auto* c = as_obj<ClosureObj>(h_proc.get());
        Handle h_p = hs.create(c->is_compact()
              ? (is_hashtable(proc_props_table) ? hash_ref(proc_props_table, h_proc.get(), SCM_EOL, HashMode::Eq) : SCM_EOL)
              : c->full_props().get());
        Handle h_sym_arity = hs.create(make_symbol("arity"));
        if (safe_assq_opt(h_sym_arity.get(), h_p.get()).is_false()) {
            ProcArity pa = get_procedure_arity(h_proc.get());
            Handle h_req = hs.create(make_integer(pa.req));
            Handle h_zero = hs.create(make_integer(0));
            Handle h_ar = hs.create(list3(h_req, h_zero, imm_bool(pa.rst)));
            Handle h_entry = hs.create(cons(h_sym_arity, h_ar));
            h_p.set(cons(h_entry, h_p));
        }
        return h_p.get();
    }
    return is_hashtable(proc_props_table) ? hash_ref(proc_props_table, proc, SCM_EOL, HashMode::Eq) : SCM_EOL;
}

void VM::set_procedure_properties(RootedScm proc_r, RootedScm props_r) {
    SCM proc = proc_r.get();
    SCM props = props_r.get();
    if (is_subr(proc)) {
        auto* s = as_obj<SubrObj>(proc);
        s->props.set(heap_, s, props);
    } else if (is_closure(proc)) {
        auto* c = as_obj<ClosureObj>(proc);
        if (c->is_compact()) {
            if (is_hashtable(proc_props_table)) hash_set(proc_props_table, proc, props, HashMode::Eq);
        } else {
            gc_store(heap_, c, c->full_props(), props);
        }
    } else {
        if (is_hashtable(proc_props_table)) hash_set(proc_props_table, proc, props, HashMode::Eq);
    }
}

SCM VM::procedure_property(SCM proc, SCM key) {
    SCM props = procedure_properties(proc);
    SCM pair = safe_assq_opt(key, props);
    return is_pair(pair) ? cdr(pair) : SCM_BOOL_F;
}

void VM::set_procedure_property(RootedScm proc_r, RootedScm key_r, RootedScm val_r) {
    HandleScope hs(heap_);
    Handle h_proc = hs.create(proc_r.get());
    Handle h_key = hs.create(key_r.get());
    Handle h_val = hs.create(val_r.get());
    Handle h_props = hs.create(is_subr(h_proc.get()) ? as_obj<SubrObj>(h_proc.get())->props.get()
              : (is_closure(h_proc.get()) && !as_obj<ClosureObj>(h_proc.get())->is_compact()) ? as_obj<ClosureObj>(h_proc.get())->full_props().get()
              : (is_hashtable(proc_props_table) ? hash_ref(proc_props_table, h_proc.get(), SCM_EOL, HashMode::Eq) : SCM_EOL));
    SCM pair = safe_assq_opt(h_key.get(), h_props.get());
    if (is_pair(pair)) {
        Handle h_pair = hs.create(pair);
        set_cdr(h_pair, h_val);
    } else {
        Handle h_entry = hs.create(cons(h_key, h_val));
        Handle h_updated = hs.create(cons(h_entry, h_props));
        set_procedure_properties(h_proc, h_updated);
    }
}

void VM::init_properties() {
    obj_props_table = make_hashtable(61, WeakKind::KeyAlist);
    proc_props_table = make_hashtable(61, WeakKind::KeyAlist);
    src_props_table = make_hashtable(257, WeakKind::KeyAlist);

    // Object properties
    define_proc("object-properties", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return object_properties(a[0]);
    });
    define_proc("set-object-properties!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        set_object_properties(RootedScm::from_rooted(a[0]), RootedScm::from_rooted(a[1]));
        return a[1];
    });
    define_proc("object-property", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        SCM pair = safe_assq_opt(a[1], object_properties(a[0]));
        return is_pair(pair) ? cdr(pair) : SCM_BOOL_F;
    });
    define_proc("set-object-property!", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_obj = hs.create(a[0]);
        Handle h_key = hs.create(a[1]);
        Handle h_val = hs.create(a[2]);
        Handle h_props = hs.create(object_properties(h_obj.get()));
        SCM pair = safe_assq_opt(h_key.get(), h_props.get());
        if (is_pair(pair)) {
            Handle h_pair = hs.create(pair);
            set_cdr(h_pair, h_val);
        } else {
            Handle h_entry = hs.create(cons(h_key, h_val));
            Handle h_updated = hs.create(cons(h_entry, h_props));
            set_object_properties(h_obj, h_updated);
        }
        return h_val.get();
    });

    // Source properties
    define_proc("supports-source-properties?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_pair(a[0]));
    });
    define_proc("source-properties", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return source_properties(a[0]);
    });
    define_proc("set-source-properties!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_proper_alist(a[1])) wrong_type_arg("set-source-properties!", 2, a[1], "association list");
        set_source_properties(RootedScm::from_rooted(a[0]), RootedScm::from_rooted(a[1]));
        return a[1];
    });
    define_proc("source-property", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        return source_property(a[0], a[1]);
    });
    define_proc("set-source-property!", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        set_source_property(RootedScm::from_rooted(a[0]), RootedScm::from_rooted(a[1]), RootedScm::from_rooted(a[2]));
        return a[2];
    });

    // Procedure properties
    define_proc("procedure-properties", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_procedure(a[0])) wrong_type_arg("procedure-properties", 1, a[0], "procedure");
        return procedure_properties(a[0]);
    });
    define_proc("set-procedure-properties!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_procedure(a[0])) wrong_type_arg("set-procedure-properties!", 1, a[0], "procedure");
        if (!is_proper_alist(a[1])) wrong_type_arg("set-procedure-properties!", 2, a[1], "association list");
        set_procedure_properties(RootedScm::from_rooted(a[0]), RootedScm::from_rooted(a[1]));
        return SCM_UNSPECIFIED;
    });
    define_proc("procedure-property", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_procedure(a[0])) wrong_type_arg("procedure-property", 1, a[0], "procedure");
        return procedure_property(a[0], a[1]);
    });
    define_proc("set-procedure-property!", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_procedure(a[0])) wrong_type_arg("set-procedure-property!", 1, a[0], "procedure");
        set_procedure_property(RootedScm::from_rooted(a[0]), RootedScm::from_rooted(a[1]), RootedScm::from_rooted(a[2]));
        return SCM_UNSPECIFIED;
    });
    define_proc("procedure-name", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_procedure(a[0])) wrong_type_arg("procedure-name", 1, a[0], "procedure");
        return procedure_property(a[0], sym_name);
    });
    define_proc("procedure-documentation", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_procedure(a[0])) wrong_type_arg("procedure-documentation", 1, a[0], "procedure");
        SCM d = procedure_property(a[0], sym_documentation);
        if (d.is_true()) return d;
        SCM cur = a[0];
        std::unordered_set<uint64_t> seen;
        while (is_proc_with_setter(cur) && seen.insert(cur.bits).second) {
            cur = as_obj<ProcWithSetterObj>(cur)->getter;
        }
        if (is_closure(cur)) {
            SCM body = as_obj<ClosureObj>(cur)->get_body();
            if (is_pair(body) && is_string(car(body)) && is_pair(cdr(body))) {
                return car(body);
            }
        }
        return SCM_BOOL_F;
    });
    define_proc("procedure-source", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_procedure(a[0])) wrong_type_arg("procedure-source", 1, a[0], "procedure");
        if (is_closure(a[0])) {
            HandleScope hs(heap_);
            Handle h_proc = hs.create(a[0]);
            // Cycle- & DAG-safe O(N) unmemoize: iteratively walks cdr spines, skips quote datums,
            // and memoizes already-unmemoized pairs in a GC-rooted vector to prevent O(2^N) blowup.
            ScmRootVec memo_vals(heap_);
            std::unordered_map<uint64_t, size_t> memo_idx;
            std::unordered_set<uint64_t> active_pairs;
            auto unmemoize = [&](auto& self, SCM x, int depth) -> SCM {
                if (depth > 512) return x;
                if (is_macro(x) && as_obj<MacroObj>(x)->kind == MacroKind::BuiltinMacro && is_symbol(as_obj<MacroObj>(x)->name)) {
                    return as_obj<MacroObj>(x)->name;
                }
                if (!is_pair(x)) return x;
                if (auto it = memo_idx.find(x.bits); it != memo_idx.end()) {
                    return memo_vals[it->second];
                }
                if (active_pairs.count(x.bits)) return x;
                // Do not descend into quoted datums (they are never memoized and may be cyclic/DAGs)
                SCM head = car(x);
                if (head == sym_quote ||
                    (is_macro(head) && as_obj<MacroObj>(head)->kind == MacroKind::BuiltinMacro &&
                     as_obj<MacroObj>(head)->name == sym_quote)) {
                    if (head == sym_quote) return x;
                    HandleScope qhs(heap_);
                    Handle h_cdr = qhs.create(cdr(x));
                    SCM res = cons(RootedScm::from_rooted(sym_quote), h_cdr);
                    size_t idx = memo_vals.size();
                    memo_vals.push_back(res);
                    memo_idx.emplace(x.bits, idx);
                    return res;
                }
                // Walk cdr spine iteratively so long bodies (>256 forms) never truncate or blow C stack
                ScmRootVec spine_orig(heap_);
                ScmRootVec spine_cars(heap_);
                std::vector<uint64_t> entered;
                SCM cur = x;
                bool any_changed = false;
                while (is_pair(cur)) {
                    if (auto it = memo_idx.find(cur.bits); it != memo_idx.end()) {
                        if (memo_vals[it->second] != cur) any_changed = true;
                        cur = memo_vals[it->second];
                        break;
                    }
                    if (!active_pairs.insert(cur.bits).second) break;
                    entered.push_back(cur.bits);
                    spine_orig.push_back(cur);
                    SCM c0 = car(cur);
                    SCM c1 = self(self, c0, depth + 1);
                    if (c1 != c0) any_changed = true;
                    spine_cars.push_back(c1);
                    cur = cdr(cur);
                }
                SCM tail = cur;
                if (!is_pair(cur)) {
                    SCM t1 = self(self, cur, depth + 1);
                    if (t1 != cur) any_changed = true;
                    tail = t1;
                }
                HandleScope ihs(heap_);
                Handle h_res = ihs.create(tail);
                if (!any_changed) {
                    h_res.set(x);
                } else {
                    Handle h_c = ihs.create(SCM_BOOL_F);
                    for (size_t i = spine_cars.size(); i > 0; --i) {
                        h_c.set(spine_cars[i - 1]);
                        h_res.set(cons(h_c, h_res));
                    }
                }
                for (uint64_t b : entered) active_pairs.erase(b);
                if (!spine_orig.empty()) {
                    size_t idx = memo_vals.size();
                    memo_vals.push_back(h_res.get());
                    memo_idx.emplace(spine_orig[0].bits, idx);
                }
                return h_res.get();
            };
            Handle h_body = hs.create(unmemoize(unmemoize, as_obj<ClosureObj>(h_proc.get())->get_body(), 0));
            Handle h_formals = hs.create(as_obj<ClosureObj>(h_proc.get())->get_formals());
            Handle h_tail = hs.create(cons(h_formals, h_body));
            return cons(RootedScm::from_rooted(sym_lambda), h_tail);
        }
        return SCM_BOOL_F;
    });

    // Primitive properties (deprecated Guile 1.8 API used by boot-9!)
    define_proc("primitive-make-property", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_notfound = hs.create(a[0]);
        Handle h_tab = hs.create(make_hashtable(31, WeakKind::KeyAlist));
        return cons(h_notfound, h_tab);
    });
    define_proc("primitive-property-ref", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_pair(a[0]) || !is_hashtable(cdr(a[0]))) wrong_type_arg("primitive-property-ref", 1, a[0], "property");
        HandleScope hs(heap_);
        Handle h_prop = hs.create(a[0]);
        Handle h_tab = hs.create(cdr(a[0]));
        Handle h_obj = hs.create(a[1]);
        SCM h = hash_get_handle(h_tab.get(), h_obj.get(), HashMode::Eq);
        if (is_pair(h)) return cdr(h);
        SCM not_found = car(h_prop.get());
        if (is_procedure(not_found)) {
            Handle h_val = hs.create(call2(not_found, h_prop.get(), h_obj.get()));
            SCM cur_tab = cdr(h_prop.get());
            hash_set(is_hashtable(cur_tab) ? cur_tab : h_tab.get(), h_obj.get(), h_val.get(), HashMode::Eq);
            return h_val.get();
        }
        return not_found;
    });
    define_proc("primitive-property-set!", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_pair(a[0]) || !is_hashtable(cdr(a[0]))) wrong_type_arg("primitive-property-set!", 1, a[0], "property");
        hash_set(cdr(a[0]), a[1], a[2], HashMode::Eq);
        return a[2];
    });
    define_proc("primitive-property-del!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_pair(a[0]) || !is_hashtable(cdr(a[0]))) wrong_type_arg("primitive-property-del!", 1, a[0], "property");
        hash_remove(cdr(a[0]), a[1], HashMode::Eq);
        return SCM_UNSPECIFIED;
    });

    // Hooks
    define_proc("make-hook", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        int arity = 0;
        if (nargs >= 1 && !a[0].is_undefined()) {
            int64_t n = scm_to_int64(a[0], "make-hook", 1);
            if (n < 0 || n > 16) out_of_range("make-hook", a[0]);
            arity = static_cast<int>(n);
        }
        return heap_.alloc_scm<HookObj>(arity);
    });
    define_proc("hook?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_hook(a[0]));
    });
    define_proc("hook-empty?", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_hook(a[0])) wrong_type_arg("hook-empty?", 1, a[0], "hook");
        return SCM::from_bool(as_obj<HookObj>(a[0])->procs.is_null());
    });
    define_proc("add-hook!", 2, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_hook(a[0])) wrong_type_arg("add-hook!", 1, a[0], "hook");
        if (!is_procedure(a[1])) wrong_type_arg("add-hook!", 2, a[1], "procedure");
        auto* hk = as_obj<HookObj>(a[0]);
        // Check procedure arity compatibility with hook arity via unified ProcArity helper
        if (!get_procedure_arity(a[1]).accepts(hk->arity)) {
            wrong_type_arg("add-hook!", 2, a[1], "procedure with matching arity");
        }
        bool append_p = (nargs >= 3 && !a[2].is_undefined() && a[2].is_true());
        HandleScope hs(heap_);
        Handle h_hk = hs.create(a[0]);
        Handle h_proc = hs.create(a[1]);
        Handle h_cur = hs.create(hk->procs);
        Handle h_head = hs.create(SCM_EOL);
        Handle h_tail = hs.create(SCM_EOL);
        Handle h_elem = hs.create(SCM_BOOL_F);
        Handle h_n = hs.create(SCM_BOOL_F);
        // Remove existing occurrence first
        while (is_pair(h_cur.get())) {
            h_elem.set(car(h_cur.get()));
            h_cur.set(cdr(h_cur.get()));
            if (h_elem.get() != h_proc.get()) {
                h_n.set(cons(h_elem, SCM_EOL_R));
                if (h_head.get().is_null()) { h_head.set(h_n.get()); h_tail.set(h_n.get()); }
                else { set_cdr(h_tail, h_n); h_tail.set(h_n.get()); }
            }
        }
        auto* hk_live = as_obj<HookObj>(h_hk.get());
        if (append_p) {
            h_n.set(cons(h_proc, SCM_EOL_R));
            if (h_head.get().is_null()) hk_live->procs.set(heap_, hk_live, h_n.get());
            else { set_cdr(h_tail, h_n); hk_live->procs.set(heap_, hk_live, h_head.get()); }
        } else {
            SCM updated = cons(h_proc, h_head);
            hk_live->procs.set(heap_, hk_live, updated);
        }
        return SCM_UNSPECIFIED;
    });
    define_proc("remove-hook!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_hook(a[0])) wrong_type_arg("remove-hook!", 1, a[0], "hook");
        HandleScope hs(heap_);
        Handle h_hk = hs.create(a[0]);
        Handle h_proc = hs.create(a[1]);
        Handle h_cur = hs.create(as_obj<HookObj>(h_hk.get())->procs);
        Handle h_head = hs.create(SCM_EOL);
        Handle h_tail = hs.create(SCM_EOL);
        Handle h_elem = hs.create(SCM_BOOL_F);
        Handle h_n = hs.create(SCM_BOOL_F);
        while (is_pair(h_cur.get())) {
            h_elem.set(car(h_cur.get()));
            h_cur.set(cdr(h_cur.get()));
            if (h_elem.get() != h_proc.get()) {
                h_n.set(cons(h_elem, SCM_EOL_R));
                if (h_head.get().is_null()) { h_head.set(h_n.get()); h_tail.set(h_n.get()); }
                else { set_cdr(h_tail, h_n); h_tail.set(h_n.get()); }
            }
        }
        auto* hk_live = as_obj<HookObj>(h_hk.get());
        hk_live->procs.set(heap_, hk_live, h_head.get());
        return SCM_UNSPECIFIED;
    });
    define_proc("reset-hook!", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_hook(a[0])) wrong_type_arg("reset-hook!", 1, a[0], "hook");
        auto* hk = as_obj<HookObj>(a[0]);
        hk->procs.set(heap_, hk, SCM_EOL);
        return SCM_UNSPECIFIED;
    });
    define_proc("hook->list", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_hook(a[0])) wrong_type_arg("hook->list", 1, a[0], "hook");
        return scm_list_copy(as_obj<HookObj>(a[0])->procs);
    });
    define_proc("%hook-prepare-run", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_hook(a[0])) wrong_type_arg("run-hook", 1, a[0], "hook");
        auto* hk = as_obj<HookObj>(a[0]);
        SCM arg_list = a[1];
        if (scm_ilength(arg_list) != hk->arity) {
            misc_error("run-hook", "Hook ~S requires ~A arguments", list2(RootedScm::from_rooted(a[0]), imm_fixnum(hk->arity)));
        }
        return scm_list_copy(hk->procs);
    });
    define_proc("run-hook", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_hook(a[0])) wrong_type_arg("run-hook", 1, a[0], "hook");
        auto* hk = as_obj<HookObj>(a[0]);
        SCM arg_list = nargs > 1 ? a[1] : SCM_EOL;
        if (scm_ilength(arg_list) != hk->arity) {
            misc_error("run-hook", "Hook ~S requires ~A arguments", list2(RootedScm::from_rooted(a[0]), imm_fixnum(hk->arity)));
        }
        HandleScope hs(heap_);
        Handle h_args = hs.create(arg_list);
        Handle h_procs = hs.create(scm_list_copy(hk->procs));
        while (is_pair(h_procs.get())) {
            apply_list(car(h_procs.get()), h_args.get());
            h_procs.set(cdr(h_procs.get()));
        }
        return SCM_UNSPECIFIED;
    });

    // Standard GC & exit hooks
    after_gc_hook = heap_.alloc_scm<HookObj>(0);
    before_gc_hook = heap_.alloc_scm<HookObj>(0);
    exit_hook = heap_.alloc_scm<HookObj>(0);
    define("after-gc-hook", after_gc_hook);
    define("before-gc-hook", before_gc_hook);
    define("exit-hook", exit_hook);

    // Guardians
    define_proc("make-guardian", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        bool greedy = (nargs >= 1 && !a[0].is_undefined() && a[0].is_true());
        return heap_.alloc_scm<GuardianObj>(greedy);
    });
    define_proc("guardian?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_guardian(a[0]));
    });
    define_proc("guardian-greedy?", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_guardian(a[0])) wrong_type_arg("guardian-greedy?", 1, a[0], "guardian");
        return SCM::from_bool(as_obj<GuardianObj>(a[0])->greedy);
    });
    define_proc("guardian-destroyed?", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_guardian(a[0])) wrong_type_arg("guardian-destroyed?", 1, a[0], "guardian");
        return SCM::from_bool(as_obj<GuardianObj>(a[0])->destroyed);
    });
    define_proc("destroy-guardian!", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_guardian(a[0])) wrong_type_arg("destroy-guardian!", 1, a[0], "guardian");
        auto* g = as_obj<GuardianObj>(a[0]);
        g->destroyed = true;
        g->live.clear();
        g->clear_zombies();
        return SCM_UNSPECIFIED;
    });

    // Arbiters
    define_proc("make-arbiter", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return heap_.alloc_scm<ArbiterObj>(a[0]);
    });
    define_proc("try-arbiter", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_arbiter(a[0])) wrong_type_arg("try-arbiter", 1, a[0], "arbiter");
        auto* ar = as_obj<ArbiterObj>(a[0]);
        if (ar->locked) return SCM_BOOL_F;
        ar->locked = true;
        return SCM_BOOL_T;
    });
    define_proc("release-arbiter", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_arbiter(a[0])) wrong_type_arg("release-arbiter", 1, a[0], "arbiter");
        auto* ar = as_obj<ArbiterObj>(a[0]);
        if (!ar->locked) return SCM_BOOL_F;
        ar->locked = false;
        return SCM_BOOL_T;
    });
}

} // namespace guile
