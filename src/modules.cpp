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

namespace guile {

// Module struct field indices (canonical definitions live in ModuleView)
static constexpr size_t MODULE_INDEX_OBARRAY      = ModuleView::INDEX_OBARRAY;
static constexpr size_t MODULE_INDEX_USES         = ModuleView::INDEX_USES;
static constexpr size_t MODULE_INDEX_BINDER       = ModuleView::INDEX_BINDER;
static constexpr size_t MODULE_INDEX_EVAL_CLOSURE = ModuleView::INDEX_EVAL_CLOSURE;
static constexpr size_t MODULE_INDEX_TRANSFORMER  = ModuleView::INDEX_TRANSFORMER;
static constexpr size_t MODULE_INDEX_KIND         = ModuleView::INDEX_KIND;

SCM VM::make_variable(SCM val) {
    return heap_.alloc_scm<VariableObj>(val);
}

bool VM::is_module(SCM obj) const {
    if (!module_system_booted || !is_struct(obj)) return false;
    return as_obj<StructObj>(obj)->vtable == module_type;
}

static inline bool is_valid_module_struct(const VM& v, SCM obj) noexcept {
    return ModuleView::try_from(v, obj).has_value();
}

static inline void invalidate_module_caches(VM& v) {
    v.invalidate_module_graph();
}

static SCM mod_field(SCM mod, size_t idx) {
    auto mv = ModuleView::try_from(vm(), mod);
    return mv ? mv->slot(idx) : SCM_BOOL_F;
}

static inline uint64_t mod_data_id(VM& v, StructObj* st) {
    if (st->full_data_id() == 0) st->full_data_id() = v.goops_next_data_id++;
    return st->full_data_id();
}

void VM::post_boot_init_modules() {
    if (module_system_booted) return;
    auto fetch = [this](const char* name) -> SCM {
        SCM v = hash_ref(pre_modules_obarray, make_symbol(name), SCM_BOOL_F, HashMode::Eq);
        return v;
    };
    SCM mt_var = fetch("module-type");
    if (is_variable(mt_var)) module_type = as_obj<VariableObj>(mt_var)->value;
    resolve_module_var = fetch("resolve-module");
    process_define_module_var = fetch("process-define-module");
    process_use_modules_var = fetch("process-use-modules");
    module_export_var = fetch("module-export!");
    the_root_module_var = fetch("the-root-module");
    // Tag obarrays & uses lists on pre-boot modules (the-root-module, the-scm-module, etc.).
    if (is_struct(module_type)) {
        heap_.for_each_live_struct([this](StructObj* st) {
            if (!st->is_compact() && st->vtable == module_type) {
                SCM ob = struct_read_scm_slot(st, MODULE_INDEX_OBARRAY);
                if (is_hashtable(ob)) mark_module_obarray(as_obj<HashTableObj>(ob));
                mark_module_uses_list(struct_read_scm_slot(st, MODULE_INDEX_USES));
            }
        });
    }
    module_system_booted = true;
}

SCM VM::current_module() {
    SCM curr = fluid_ref(the_module_fluid);
    if (curr.is_true()) return curr;
    if (module_system_booted && is_variable(the_root_module_var)) {
        return as_obj<VariableObj>(the_root_module_var)->value;
    }
    return SCM_BOOL_F;
}

SCM VM::set_current_module(SCM mod) {
    if (!module_system_booted) post_boot_init_modules();
    if (!is_module(mod)) wrong_type_arg("set-current-module", 1, mod, "module");
    HandleScope hs(heap_);
    Handle h_mod = hs.create(mod);
    Handle h_old = hs.create(current_module());
    fluid_set(the_module_fluid, h_mod.get());
    return h_old.get();
}

SCM VM::module_lookup_closure(SCM mod) {
    if (mod.is_false() || !is_struct(mod)) return SCM_BOOL_F;
    return mod_field(mod, MODULE_INDEX_EVAL_CLOSURE);
}

SCM VM::current_module_lookup_closure() {
    if (!module_system_booted) return SCM_BOOL_F;
    return module_lookup_closure(current_module());
}

SCM VM::current_module_transformer() {
    if (!module_system_booted) return SCM_BOOL_F;
    SCM mod = current_module();
    if (mod.is_false() || !is_struct(mod)) return SCM_BOOL_F;
    return mod_field(mod, MODULE_INDEX_TRANSFORMER);
}

// Compact open-addressed visited set: tiny 256B stack table (safe for C-stack limit),
// spills to heap open-addressed table only when a module graph exceeds 24 modules.
struct ModVisitedSet {
    static constexpr size_t SMALL_CAP = 32; // power of 2 -> 256 bytes on stack
    uint64_t small_slots[SMALL_CAP];
    size_t count = 0;
    std::vector<uint64_t> big_slots;

    ModVisitedSet() noexcept { std::memset(small_slots, 0, sizeof(small_slots)); }

    static inline size_t hash_key(uint64_t b, size_t mask) noexcept {
        return static_cast<size_t>(((b ^ (b >> 4)) * 2654435761ULL) & mask);
    }

    bool insert(uint64_t bits) {
        if (big_slots.empty()) {
            if (count < 24) {
                size_t idx = hash_key(bits, SMALL_CAP - 1);
                while (true) {
                    uint64_t cur = small_slots[idx];
                    if (cur == bits) return false;
                    if (cur == 0) {
                        small_slots[idx] = bits;
                        ++count;
                        return true;
                    }
                    idx = (idx + 1) & (SMALL_CAP - 1);
                }
            }
            big_slots.assign(512, 0);
            for (size_t i = 0; i < SMALL_CAP; ++i) {
                uint64_t b = small_slots[i];
                if (b != 0) {
                    size_t idx = hash_key(b, big_slots.size() - 1);
                    while (big_slots[idx] != 0) idx = (idx + 1) & (big_slots.size() - 1);
                    big_slots[idx] = b;
                }
            }
        }
        if ((count + 1) * 4 >= big_slots.size() * 3) {
            std::vector<uint64_t> next(big_slots.size() * 2, 0);
            for (uint64_t b : big_slots) {
                if (b != 0) {
                    size_t idx = hash_key(b, next.size() - 1);
                    while (next[idx] != 0) idx = (idx + 1) & (next.size() - 1);
                    next[idx] = b;
                }
            }
            big_slots.swap(next);
        }
        size_t mask = big_slots.size() - 1;
        size_t idx = hash_key(bits, mask);
        while (true) {
            uint64_t cur = big_slots[idx];
            if (cur == bits) return false;
            if (cur == 0) {
                big_slots[idx] = bits;
                ++count;
                return true;
            }
            idx = (idx + 1) & mask;
        }
    }
};

static SCM module_variable_uncached(VM& v, SCM mod, SCM sym,
                                    ModVisitedSet& visited, bool& saw_binder) {
    v.check_c_stack();
    if (!is_valid_module_struct(v, mod)) return SCM_BOOL_F;
    if (!visited.insert(mod_data_id(v, as_obj<StructObj>(mod)))) return SCM_BOOL_F;

    HandleScope hs(v.heap());
    Handle h_mod = hs.create(mod);
    Handle h_sym = hs.create(sym);

    SCM obarray = mod_field(h_mod.get(), MODULE_INDEX_OBARRAY);
    if (is_hashtable(obarray)) {
        auto* ht = as_obj<HashTableObj>(obarray);
        if (!ht->is_module_obarray) v.mark_module_obarray(ht);
        SCM b = hash_ref(obarray, h_sym.get(), SCM_BOOL_F, HashMode::Eq);
        if (b.is_true()) return b;
    }
    SCM binder = mod_field(h_mod.get(), MODULE_INDEX_BINDER);
    if (binder.is_true()) {
        saw_binder = true;
        bool is_autoload = is_symbol(mod_field(h_mod.get(), MODULE_INDEX_KIND)) &&
                           as_obj<SymbolObj>(mod_field(h_mod.get(), MODULE_INDEX_KIND))->name == "autoload";
        SCM b = v.call3(binder, h_mod.get(), h_sym.get(), SCM_BOOL_F);
        if (b.is_true()) {
            if (is_autoload) invalidate_module_caches(v);
            return b;
        }
    }
    for (RootedListIter uses_it(hs, mod_field(h_mod.get(), MODULE_INDEX_USES)); uses_it.has_next(); uses_it.advance()) {
        SCM before_u = uses_it.current();
        SCM b = module_variable_uncached(v, before_u, h_sym.get(), visited, saw_binder);
        if (uses_it.current() != before_u) invalidate_module_caches(v);
        if (b.is_true()) return b;
    }
    return SCM_BOOL_F;
}

static inline uint64_t mix_sym_hash(SCM sym) noexcept {
    uint64_t h = is_symbol(sym) ? as_obj<SymbolObj>(sym)->hash
               : is_keyword(sym) ? (as_obj<KeywordObj>(sym)->symbol.raw_bits() ^ 0x9e3779b97f4a7c15ULL)
               : sym.bits;
    h ^= (h >> 33);
    h *= 0xff51afd7ed558ccdULL;
    h ^= (h >> 33);
    return h;
}

static inline SCM fast_obarray_handle(HashTableObj* ht, SCM sym, uint64_t mixed_h) noexcept {
    if (ht->count == 0) return SCM_BOOL_F;
    size_t sz = ht->buckets.size();
    if (sz == 0) return SCM_BOOL_F;
    size_t idx = static_cast<size_t>(fast_mod_bucket(mixed_h, sz));
    SCM cur = ht->buckets[idx];
    SCM slow = cur;
    size_t step = 0;
    while (is_pair(cur)) {
        SCM entry = car(cur);
        if (is_pair(entry)) {
            SCM k = car(entry);
            if (k == sym || (is_keyword(sym) && is_keyword(k) &&
                             as_obj<KeywordObj>(k)->symbol == as_obj<KeywordObj>(sym)->symbol)) {
                return entry;
            }
        }
        cur = cdr(cur);
        if (++step > 0 && cur == slow) break;
        if ((step & 1) == 0 && is_pair(slow)) slow = cdr(slow);
    }
    return SCM_BOOL_F;
}

static inline SCM fast_obarray_ref(HashTableObj* ht, SCM sym, uint64_t mixed_h) noexcept {
    SCM entry = fast_obarray_handle(ht, sym, mixed_h);
    return is_pair(entry) ? cdr(entry) : SCM_BOOL_F;
}

static SCM module_variable_stamped(VM& v, SCM mod, SCM sym, uint64_t mixed_h,
                                   uint32_t stamp, bool& saw_binder) {
    v.check_c_stack();
    auto mv = ModuleView::try_from(v, mod);
    if (!mv) return SCM_BOOL_F;
    auto* st = mv->raw();
    if (st->full_visit_stamp() == stamp) return SCM_BOOL_F;
    st->full_visit_stamp() = stamp;

    SCM obarray = mv->obarray();
    if (is_hashtable(obarray)) {
        auto* ht = as_obj<HashTableObj>(obarray);
        if (!ht->is_module_obarray) v.mark_module_obarray(ht);
        SCM b = fast_obarray_ref(ht, sym, mixed_h);
        if (b.is_true()) return b;
    }
    SCM binder = mv->binder();
    if (binder.is_true()) {
        saw_binder = true;
        bool is_autoload = mv->is_autoload();
        HandleScope hs(v.heap());
        Handle h_mod = hs.create(mod);
        Handle h_sym = hs.create(sym);
        SCM res = v.call3(binder, h_mod.get(), h_sym.get(), SCM_BOOL_F);
        if (res.is_true()) {
            if (is_autoload) invalidate_module_caches(v);
            return res;
        }
        mv = ModuleView::try_from(v, h_mod.get());
        if (!mv) return SCM_BOOL_F;
    }
    SCM uses_scm = mv->uses();
    if (is_pair(uses_scm)) {
        HandleScope hs(v.heap());
        RootedListIter it(hs, uses_scm);
        Handle h_sym = hs.create(sym);
        while (it.has_next()) {
            SCM before_u = it.current();
            SCM b = module_variable_stamped(v, before_u, h_sym.get(), mixed_h, stamp, saw_binder);
            if (it.current() != before_u) invalidate_module_caches(v);
            if (b.is_true()) return b;
            it.advance();
        }
    }
    return SCM_BOOL_F;
}

SCM VM::module_variable(SCM mod, SCM sym, bool* cacheable_out) {
    if (cacheable_out) *cacheable_out = true;
    if (!is_valid_module_struct(*this, mod)) return SCM_BOOL_F;
    uint32_t sym_ep = is_symbol(sym) ? as_obj<SymbolObj>(sym)->def_epoch : 0;
    size_t cidx = (((mod.bits >> 4) * 2654435761ULL) ^ ((sym.bits >> 4) * 2246822519ULL)) & (MOD_VAR_CACHE_SIZE - 1);
    auto& ce = mod_var_cache[cidx];
    if (ce.mod_epoch == module_epoch && ce.gc_epoch == mod_cache_epoch &&
        ce.sym_epoch == sym_ep &&
        ce.mod_bits == mod.bits && ce.sym_bits == sym.bits) [[likely]] {
        if (ce.handle_bits != 0) {
            SCM h = SCM(ce.handle_bits);
            if (is_pair(h) && car(h) == sym) {
                SCM live = cdr(h);
                if (live.is_true()) return live;
            }
        } else {
            return SCM(ce.var_bits);
        }
    }
    uint64_t ep = module_epoch;
    uint64_t gep = mod_cache_epoch;
    uint64_t mh = mix_sym_hash(sym);
    // Fast-path: check mod's own obarray first before walking uses DAG
    if (auto mv = ModuleView::try_from(*this, mod)) {
        SCM ob = mv->obarray();
        if (is_hashtable(ob)) {
            auto* ht = as_obj<HashTableObj>(ob);
            if (!ht->is_module_obarray) mark_module_obarray(ht);
            SCM entry = fast_obarray_handle(ht, sym, mh);
            if (is_pair(entry) && cdr(entry).is_true()) {
                SCM local = cdr(entry);
                ce.mod_bits = mod.bits;
                ce.sym_bits = sym.bits;
                ce.var_bits = local.bits;
                ce.handle_bits = entry.bits;
                ce.mod_epoch = ep;
                ce.gc_epoch = gep;
                ce.sym_epoch = sym_ep;
                return local;
            }
        }
    }
    HandleScope hs(heap_);
    Handle h_mod = hs.create(mod);
    Handle h_sym = hs.create(sym);
    bool saw_binder = false;
    SCM res = SCM_BOOL_F;
    if (mod_search_depth == 0) [[likely]] {
        uint32_t stamp = ++mod_visit_stamp;
        if (stamp == 0) {
            heap_.for_each_live_struct([](StructObj* st) {
                if (!st->is_compact()) st->full_visit_stamp() = 0;
            });
            stamp = ++mod_visit_stamp;
        }
        struct DepthGuard { int& d; ~DepthGuard() { --d; } } dg{++mod_search_depth};
        res = module_variable_stamped(*this, h_mod.get(), h_sym.get(), mh, stamp, saw_binder);
    } else {
        ModVisitedSet visited;
        res = module_variable_uncached(*this, h_mod.get(), h_sym.get(), visited, saw_binder);
    }
    uint32_t sym_ep_after = is_symbol(h_sym.get()) ? as_obj<SymbolObj>(h_sym.get())->def_epoch : 0;
    if (saw_binder && cacheable_out) *cacheable_out = false;
    if (!saw_binder && ep == module_epoch && gep == mod_cache_epoch && sym_ep == sym_ep_after) {
        ce.mod_bits = h_mod.get().bits;
        ce.sym_bits = h_sym.get().bits;
        ce.var_bits = res.bits;
        ce.handle_bits = 0;
        ce.mod_epoch = ep;
        ce.gc_epoch = gep;
        ce.sym_epoch = sym_ep;
    }
    return res;
}

SCM VM::eval_closure_lookup(SCM eclo, SCM sym, bool definep, bool* cacheable_out) {
    if (cacheable_out) *cacheable_out = true;
    if (!definep) {
        return module_variable(as_obj<EvalClosureObj>(eclo)->module, sym, cacheable_out);
    }
    auto* ec = as_obj<EvalClosureObj>(eclo);
    if (ec->is_interface) return SCM_BOOL_F;
    HandleScope hs(heap_);
    Handle h_eclo = hs.create(eclo);
    Handle h_sym = hs.create(sym);
    // Binder-free lookup for old_var so local `define` never spuriously triggers :autoload or custom binders!
    SCM old_var = module_system_booted ? sym2var_pure(h_sym.get(), h_eclo.get()) : SCM_BOOL_F;
    notify_module_sym_change(h_sym.get(), old_var);
    if (is_variable(module_make_local_var) && !as_obj<VariableObj>(module_make_local_var)->value.is_undefined()) {
        return call2(as_obj<VariableObj>(module_make_local_var)->value,
                     as_obj<EvalClosureObj>(h_eclo.get())->module, h_sym.get());
    }
    // Fallback if called before module-make-local-var! is defined
    SCM obarray = mod_field(as_obj<EvalClosureObj>(h_eclo.get())->module, MODULE_INDEX_OBARRAY);
    if (is_hashtable(obarray)) {
        mark_module_obarray(as_obj<HashTableObj>(obarray));
        Handle h_entry = hs.create(hash_create_handle(obarray, h_sym.get(), SCM_BOOL_F, HashMode::Eq));
        if (cdr(h_entry.get()).is_false()) {
            Handle h_nv = hs.create(make_variable(SCM_UNDEFINED));
            set_cdr(h_entry, h_nv);
        }
        return cdr(h_entry.get());
    }
    return SCM_BOOL_F;
}

SCM VM::sym2var(SCM sym, SCM proc, bool definep, bool* cacheable_out) {
    if (cacheable_out) *cacheable_out = true;
    HandleScope hs(heap_);
    Handle h_sym = hs.create(sym);
    SCM var = SCM_BOOL_F;
    if (proc.is_true()) {
        if (is_eval_closure(proc)) {
            var = eval_closure_lookup(proc, h_sym.get(), definep, cacheable_out);
        } else {
            if (cacheable_out) *cacheable_out = false;
            var = call2(proc, h_sym.get(), SCM::from_bool(definep));
        }
    } else {
        if (!definep) {
            var = hash_ref(pre_modules_obarray, h_sym.get(), SCM_BOOL_F, HashMode::Eq);
        } else {
            Handle h_entry = hs.create(hash_create_handle(pre_modules_obarray, h_sym.get(), SCM_BOOL_F, HashMode::Eq));
            var = cdr(h_entry.get());
            if (var.is_false()) {
                Handle h_var = hs.create(make_variable(SCM_UNDEFINED));
                set_cdr(h_entry, h_var);
                var = h_var.get();
            }
        }
    }
    if (var.is_true() && !is_variable(var)) {
        misc_error("scm_sym2var", "~S is not bound to a variable", list1(h_sym));
    }
    return var;
}

// Purely inspect ONLY the canonical Guile `:autoload` interface binder created by
// `make-autoload-interface` in boot-9.scm (verified by exact BytecodeObj* identity so
// user-defined binders on `'autoload` modules are NEVER skipped, and with zero unguarded
// `full_env()` walks!).
static bool autoload_binder_skippable(SCM binder, SCM sym) noexcept {
    if (!is_closure(binder)) return false;
    auto* cl = as_obj<ClosureObj>(binder);
    if (!is_bytecode(cl->bytecode)) return false;
    auto& v = vm();
    if (!is_bytecode(v.autoload_binder_bc)) {
        // Lazily discover the canonical child BytecodeObj* inside `(guile)`'s `make-autoload-interface`.
        SCM root_mod = is_variable(v.the_root_module_var)
                       ? as_obj<VariableObj>(v.the_root_module_var)->value
                       : SCM_BOOL_F;
        if (auto rmv = ModuleView::try_from(v, root_mod)) {
            SCM ob = rmv->obarray();
            if (is_hashtable(ob)) {
                auto* ht = as_obj<HashTableObj>(ob);
                for (SCM bkt : ht->buckets) {
                    SCM cur = bkt;
                    SCM slow = bkt;
                    bool step = false;
                    while (is_pair(cur)) {
                        SCM ent = car(cur);
                        if (is_pair(ent) && is_symbol(car(ent)) &&
                            as_obj<SymbolObj>(car(ent))->name == "make-autoload-interface") {
                            SCM var = cdr(ent);
                            if (!is_variable(var)) break;
                            SCM fn = as_obj<VariableObj>(var)->value;
                            if (!is_closure(fn) || !is_bytecode(as_obj<ClosureObj>(fn)->bytecode)) break;
                            auto* outer_bc = as_obj<BytecodeObj>(as_obj<ClosureObj>(fn)->bytecode);
                            for (SCM c : outer_bc->consts) {
                                if (!is_bytecode(c)) continue;
                                auto* cbc = as_obj<BytecodeObj>(c);
                                if (cbc->arity_req != 3 || cbc->has_rest) continue;
                                bool has_b = false, has_m = false, has_n = false;
                                for (SCM us : cbc->upval_syms) {
                                    if (!is_symbol(us)) continue;
                                    const auto& nm = as_obj<SymbolObj>(us)->name;
                                    if (nm == "bindings") has_b = true;
                                    else if (nm == "module") has_m = true;
                                    else if (nm == "name") has_n = true;
                                }
                                if (has_b && has_m && has_n) {
                                    v.autoload_binder_bc = c;
                                    break;
                                }
                            }
                            break;
                        }
                        cur = cdr(cur);
                        if (step) {
                            if (!is_pair(slow)) break;
                            slow = cdr(slow);
                            if (cur == slow) break;
                        }
                        step = !step;
                    }
                    if (is_bytecode(v.autoload_binder_bc)) break;
                }
            }
        }
        if (!is_bytecode(v.autoload_binder_bc)) return false;
    }
    if (cl->bytecode != v.autoload_binder_bc) return false;

    auto* bc = as_obj<BytecodeObj>(cl->bytecode);
    uint8_t icnt = cl->get_inline_upval_cnt();
    const SCM* uvp = nullptr;
    size_t ulen = 0;
    if (icnt > 0) {
        uvp = cl->inline_upvals_ptr();
        ulen = icnt;
    } else {
        SCM uv_vec = cl->get_upvals_vec();
        if (is_vector(uv_vec)) {
            auto* vo = as_obj<VectorObj>(uv_vec);
            uvp = vo->elts.data();
            ulen = vo->elts.size();
        }
    }
    SCM bindings = SCM_UNDEFINED;
    bool found_bindings = false;
    size_t n = std::min(ulen, bc->upval_syms.size());
    for (size_t i = 0; i < n; ++i) {
        SCM us = bc->upval_syms[i];
        if (is_symbol(us) && as_obj<SymbolObj>(us)->name == "bindings") {
            SCM val = uvp[i];
            UpvalKind k = i < bc->upval_kinds.size() ? bc->upval_kinds[i] : UpvalKind::Val;
            if (k == UpvalKind::Box && is_box(val)) val = as_obj<BoxObj>(val)->val;
            else if (k == UpvalKind::CellCar && is_pair(val)) val = car(val);
            else if (k == UpvalKind::CellCdr && is_pair(val)) val = cdr(val);
            bindings = val;
            found_bindings = true;
            break;
        }
    }
    if (!found_bindings) return false;
    // Verify `bindings` is a short proper list and `sym` is NOT a member of it.
    SCM cur = bindings;
    for (int steps = 0; steps < 4096; ++steps) {
        if (cur.is_null()) return true;
        if (!is_pair(cur)) return false;
        if (car(cur) == sym) return false;
        cur = cdr(cur);
    }
    return false;
}

static SCM module_variable_pure_rec(SCM mod, SCM sym, uint64_t mixed_h, ModVisitedSet& visited, bool& saw_binder) {
    vm().check_c_stack();
    auto mv = ModuleView::try_from(vm(), mod);
    if (!mv) return SCM_BOOL_F;
    if (!visited.insert(mod.bits)) return SCM_BOOL_F;
    SCM ob = mv->obarray();
    if (is_hashtable(ob)) {
        auto* ht = as_obj<HashTableObj>(ob);
        if (!ht->is_module_obarray) vm().mark_module_obarray(ht);
        SCM b = fast_obarray_ref(ht, sym, mixed_h);
        if (b.is_true()) return b;
    }
    SCM binder = mv->binder();
    if (binder.is_true()) {
        if (!(mv->is_autoload() && autoload_binder_skippable(binder, sym))) {
            // Cannot invoke arbitrary Scheme binder (or matching autoload binder) in a pure lookup,
            // and binder takes precedence over `uses`.
            saw_binder = true;
            return SCM_BOOL_F;
        }
    }
    for (CheckedListIter it(mv->uses()); it.has_next(); it.advance()) {
        SCM b = module_variable_pure_rec(it.current(), sym, mixed_h, visited, saw_binder);
        if (b.is_true()) return b;
        if (saw_binder) return SCM_BOOL_F;
    }
    return SCM_BOOL_F;
}

SCM VM::sym2var_pure(SCM sym, SCM proc, bool* saw_binder_out) {
    if (saw_binder_out) *saw_binder_out = false;
    if (proc.is_false()) {
        return hash_ref(pre_modules_obarray, sym, SCM_BOOL_F, HashMode::Eq);
    }
    if (is_eval_closure(proc)) {
        auto* ec = as_obj<EvalClosureObj>(proc);
        SCM mod = ec->module;
        if (!is_valid_module_struct(*this, mod)) return SCM_BOOL_F;
        uint32_t sym_ep = is_symbol(sym) ? as_obj<SymbolObj>(sym)->def_epoch : 0;
        size_t cidx = (((mod.bits >> 4) * 2654435761ULL) ^ ((sym.bits >> 4) * 2246822519ULL)) & (MOD_VAR_CACHE_SIZE - 1);
        auto& ce = mod_var_cache[cidx];
        if (ce.mod_epoch == module_epoch && ce.gc_epoch == mod_cache_epoch &&
            ce.sym_epoch == sym_ep &&
            ce.mod_bits == mod.bits && ce.sym_bits == sym.bits) [[likely]] {
            if (ce.handle_bits != 0) {
                SCM h = SCM(ce.handle_bits);
                if (is_pair(h) && car(h) == sym) {
                    SCM live = cdr(h);
                    if (live.is_true()) return live;
                }
            } else {
                return SCM(ce.var_bits);
            }
        }
        ModVisitedSet visited;
        bool saw_binder = false;
        SCM res = module_variable_pure_rec(mod, sym, mix_sym_hash(sym), visited, saw_binder);
        if (saw_binder) {
            if (saw_binder_out) *saw_binder_out = true;
            return SCM_BOOL_F;
        }
        return res;
    }
    // Custom Scheme eval-closure: never execute arbitrary Scheme code during pure lookup
    // or cache its result across calls!
    if (saw_binder_out) *saw_binder_out = true;
    return SCM_BOOL_F;
}

SCM VM::define_sym(RootedScm sym, RootedScm val) {
    HandleScope hs(heap_);
    Handle h_sym = hs.create(sym.get());
    Handle h_val = hs.create(val.get());
    SCM var = sym2var(h_sym.get(), current_module_lookup_closure(), true);
    if (!is_variable(var)) {
        misc_error("define", "cannot define ~S in read-only module", list1(h_sym));
    }
    set_variable_value(as_obj<VariableObj>(var), h_val.get());
    return var;
}

void VM::record_builtin_source_loc(const std::string& name, std::source_location loc) {
    if (!name.empty() && loc.file_name() && loc.file_name()[0] != '\0') {
        builtin_source_locs_[name] = BuiltinSourceLoc{loc.file_name(), loc.line(), loc.column()};
    }
}

SCM VM::define(const std::string& name, SCM val, std::source_location loc) {
    HandleScope hs(heap_);
    Handle h_val = hs.create(val);
    if (!initialized_) {
        if (is_subr(h_val.get())) {
            auto* sb = as_obj<SubrObj>(h_val.get());
            if (sb->source_file && sb->source_file[0] != '\0') {
                builtin_source_locs_.try_emplace(name, BuiltinSourceLoc{sb->source_file, sb->source_line, sb->source_col});
            }
        }
        if (loc.file_name() && loc.file_name()[0] != '\0') {
            builtin_source_locs_.try_emplace(name, BuiltinSourceLoc{loc.file_name(), loc.line(), loc.column()});
        }
    }
    Handle h_sym = hs.create(make_symbol(name));
    return define_sym(h_sym, h_val);
}

SCM VM::define_proc(const std::string& name, int req, int opt, bool rst, SubrFn fn, SpecialSubr sp, std::source_location loc) {
    SCM proc = make_subr(name, req, opt, rst, std::move(fn), sp, loc);
    record_builtin_source_loc(name, loc);
    define(name, proc, loc);
    return proc;
}

SCM VM::lookup_sym(SCM sym) {
    return sym2var(sym, current_module_lookup_closure(), false);
}

SCM VM::lookup(const std::string& name) {
    return lookup_sym(make_symbol(name));
}

static SCM env_top_level(SCM env) {
    SCM slow = env;
    bool step = false;
    while (is_pair(env)) {
        SCM a = car(env);
        if (!is_pair(a) && vm().is_procedure(a)) return a;
        env = cdr(env);
        if (step) {
            slow = cdr(slow);
            if (env == slow) break;
        }
        step = !step;
    }
    return SCM_BOOL_F;
}

void VM::init_modules() {
    if (!is_hashtable(pre_modules_obarray)) {
        pre_modules_obarray = make_hashtable(1533, WeakKind::None);
        mark_module_obarray(as_obj<HashTableObj>(pre_modules_obarray));
    }
    if (!is_fluid(the_module_fluid)) {
        the_module_fluid = make_fluid(SCM_BOOL_F);
    }
    module_make_local_var = define("module-make-local-var!", SCM_UNDEFINED);

    // Variable primitives
    define_proc("make-variable", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return make_variable(a[0]);
    });
    define_proc("make-undefined-variable", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return make_variable(SCM_UNDEFINED);
    });
    define_proc("variable?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_variable(a[0]));
    });
    define_proc("variable-bound?", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_variable(a[0])) wrong_type_arg("variable-bound?", 1, a[0], "variable");
        return SCM::from_bool(!as_obj<VariableObj>(a[0])->value.is_undefined());
    });
    define_proc("variable-ref", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_variable(a[0])) wrong_type_arg("variable-ref", 1, a[0], "variable");
        SCM v = as_obj<VariableObj>(a[0])->value;
        if (v.is_undefined()) misc_error("variable-ref", "variable is unbound: ~S", list1(RootedScm::from_rooted(a[0])));
        return v;
    });
    define_proc("variable-set!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_variable(a[0])) wrong_type_arg("variable-set!", 1, a[0], "variable");
        auto* var = as_obj<VariableObj>(a[0]);
        set_variable_value(var, a[1]);
        return SCM_UNSPECIFIED;
    });

    // Module primitives
    define_proc("%get-pre-modules-obarray", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return pre_modules_obarray;
    });
    define_proc("current-module", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return current_module();
    });
    define_proc("set-current-module", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return set_current_module(a[0]);
    });
    define_proc("interaction-environment", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return current_module();
    });
    define_proc("standard-eval-closure", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return heap_.alloc_scm<EvalClosureObj>(a[0], false);
    });
    define_proc("standard-interface-eval-closure", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return heap_.alloc_scm<EvalClosureObj>(a[0], true);
    });
    define_proc("env-module", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        SCM proc = env_top_level(a[0]);
        if (proc.is_false()) {
            return (module_system_booted && is_variable(the_root_module_var))
                   ? as_obj<VariableObj>(the_root_module_var)->value : SCM_BOOL_F;
        }
        if (is_eval_closure(proc)) return as_obj<EvalClosureObj>(proc)->module;
        SCM mod = procedure_property(proc, sym_module);
        if (mod.is_false() && module_system_booted && is_variable(the_root_module_var)) {
            mod = as_obj<VariableObj>(the_root_module_var)->value;
        }
        return mod;
    });

    define_proc("module-import-interface", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_module(a[0])) wrong_type_arg("module-import-interface", 1, a[0], "module");
        HandleScope hs(heap_);
        Handle h_mod = hs.create(a[0]);
        Handle h_sym = hs.create(a[1]);
        ModVisitedSet visited;
        if (!as_obj<StructObj>(h_mod.get())->is_compact()) {
            visited.insert(mod_data_id(*this, as_obj<StructObj>(h_mod.get())));
        }
        std::function<SCM(SCM)> find_iface = [&](SCM mod) -> SCM {
            check_c_stack();
            if (!is_valid_module_struct(*this, mod)) return SCM_BOOL_F;
            HandleScope hs2(heap_);
            Handle h_iface = hs2.create(SCM_BOOL_F);
            for (RootedListIter uses_it(hs2, mod_field(mod, MODULE_INDEX_USES)); uses_it.has_next(); uses_it.advance()) {
                h_iface.set(uses_it.current());
                if (is_valid_module_struct(*this, h_iface.get())) {
                    if (visited.insert(mod_data_id(*this, as_obj<StructObj>(h_iface.get())))) {
                        SCM obarray = mod_field(h_iface.get(), MODULE_INDEX_OBARRAY);
                        if (is_hashtable(obarray) && hash_ref(obarray, h_sym.get(), SCM_BOOL_F, HashMode::Eq).is_true()) {
                            return h_iface.get();
                        }
                        SCM binder = mod_field(h_iface.get(), MODULE_INDEX_BINDER);
                        if (binder.is_true()) {
                            SCM before_u = h_iface.get();
                            bool is_autoload = is_symbol(mod_field(before_u, MODULE_INDEX_KIND)) &&
                                               as_obj<SymbolObj>(mod_field(before_u, MODULE_INDEX_KIND))->name == "autoload";
                            SCM bres = call3(binder, before_u, h_sym.get(), SCM_BOOL_F);
                            SCM after_u = uses_it.current();
                            if (after_u != before_u || (is_autoload && bres.is_true())) {
                                invalidate_module_caches(*this);
                            }
                            if (bres.is_true()) {
                                return is_valid_module_struct(*this, after_u) ? after_u : h_iface.get();
                            }
                        }
                        SCM sub = find_iface(h_iface.get());
                        if (sub.is_true()) return sub;
                    }
                }
            }
            return SCM_BOOL_F;
        };
        return find_iface(h_mod.get());
    });
}

} // namespace guile
