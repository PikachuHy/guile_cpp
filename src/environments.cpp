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
#include <algorithm>
#include <vector>

namespace guile {

namespace {

void env_notify(SCM env_scm);

SCM env_add_observer(SCM env_scm, SCM proc_or_parent, bool weak) {
    HandleScope hs(vm().heap());
    Handle h_env = hs.create(env_scm);
    Handle h_proc = hs.create(proc_or_parent);
    Handle h_tok = hs.create(vm().heap().alloc_scm<ObserverObj>(h_env.get(), h_proc.get(), weak));
    auto* en = as_obj<EnvironmentObj>(h_env.get());
    if (weak) en->weak_observers.push_back(vm().heap(), en, h_tok.get());
    else en->strong_observers.push_back(vm().heap(), en, h_tok.get());
    return h_tok.get();
}

void env_remove_observer(SCM tok_scm) {
    if (!is_observer(tok_scm)) return;
    auto* obs = as_obj<ObserverObj>(tok_scm);
    if (!obs->active) return;
    obs->active = false;
    if (is_environment(obs->env)) {
        auto* en = as_obj<EnvironmentObj>(obs->env);
        auto& vec = obs->weak ? en->weak_observers : en->strong_observers;
        vec.erase_if([&](SCM x) { return x == tok_scm; });
    }
    obs->env.set(vm().heap(), obs, SCM_BOOL_F);
    obs->proc.set(vm().heap(), obs, SCM_BOOL_F);
}

void env_notify_rec(SCM env_scm, std::vector<const EnvironmentObj*>& visited) {
    vm().check_c_stack();
    if (!is_environment(env_scm)) return;
    auto* en = as_obj<EnvironmentObj>(env_scm);
    for (const auto* seen : visited) {
        if (seen == en) return;
    }
    visited.push_back(en);
    struct PopGuard {
        std::vector<const EnvironmentObj*>& v;
        ~PopGuard() { v.pop_back(); }
    } pop_guard{visited};
    // Snapshot active observers so mutations during callbacks don't invalidate iteration
    ScmRootVec snapshot(vm().heap());
    for (SCM o : en->strong_observers) snapshot.push_back(o);
    for (SCM o : en->weak_observers) snapshot.push_back(o);

    HandleScope hs(vm().heap());
    Handle h_env = hs.create(env_scm);
    Handle h_saved_rk = hs.create(vm().rewinding_k);
    bool has_err = false;
    Handle h_err_key = hs.create(SCM_BOOL_F);
    Handle h_err_args = hs.create(SCM_EOL);

    for (size_t i = 0; i < snapshot.size(); ++i) {
        SCM o = snapshot[i];
        if (!is_observer(o)) continue;
        auto* obs = as_obj<ObserverObj>(o);
        if (!obs->active) continue;
        try {
            if (is_environment(obs->proc)) {
                env_notify_rec(obs->proc, visited);
            } else if (vm().is_procedure(obs->proc)) {
                vm().call1(obs->proc, h_env.get());
            }
        } catch (const SchemeThrow& ex) {
            // Restore rewinding_k if an aborted continuation rewind threw inside an observer!
            vm().rewinding_k = h_saved_rk.get();
            if (!has_err) {
                has_err = true;
                h_err_key.set(ex.key);
                h_err_args.set(ex.args);
            }
        }
    }

    if (has_err) {
        throw SchemeThrow(h_err_key.get(), h_err_args.get());
    }
}

void env_notify(SCM env_scm) {
    std::vector<const EnvironmentObj*> visited;
    env_notify_rec(env_scm, visited);
}

[[noreturn]] void error_env_unbound(const char* subr, SCM env, SCM sym) {
    HandleScope hs(vm().heap());
    Handle h_sym = hs.create(sym);
    Handle h_env = hs.create(env);
    vm().misc_error(subr, "Symbol ~S not bound in environment ~S", vm().list2(h_sym, h_env));
}

[[noreturn]] void error_env_immutable_binding(const char* subr, SCM env, SCM sym) {
    HandleScope hs(vm().heap());
    Handle h_sym = hs.create(sym);
    Handle h_env = hs.create(env);
    vm().misc_error(subr, "Binding for symbol ~S is immutable in environment ~S", vm().list2(h_sym, h_env));
}

// Forward declarations for recursive dispatch across environment types
SCM env_cell_opt(SCM env_scm, SCM sym, bool for_write, bool* was_ambiguous); // returns SCM_UNDEFINED if unbound
void env_define_op(SCM env_scm, SCM sym, SCM val);
void env_undefine_op(SCM env_scm, SCM sym);
void env_set_op(SCM env_scm, SCM sym, SCM val);
SCM env_fold_op(SCM env_scm, SCM proc, SCM init);

// Helper for export-environment signature matching:
// signature is either a list of symbols, or a procedure (sym -> #t/#f)
bool export_allows(SCM sig, SCM sym) {
    if (vm().is_procedure(sig)) {
        return vm().call1(sig, sym).is_true();
    }
    SCM cur = sig;
    SCM slow = sig;
    bool step = false;
    while (is_pair(cur)) {
        if (car(cur) == sym) return true;
        cur = cdr(cur);
        if (step) {
            slow = cdr(slow);
            if (cur == slow) break;
        }
        step = !step;
    }
    return false;
}

enum class EnvAccess : uint8_t { ReadOnly, ReadWrite };
enum class EnvLookupStatus : uint8_t { Found, Unbound, Ambiguous, Immutable };

struct EnvLookupResult {
    EnvLookupStatus status;
    SCM cell;
};

EnvLookupResult env_cell_opt_rec(SCM env_scm, SCM sym, EnvAccess access, std::vector<const EnvironmentObj*>& visited) {
    vm().check_c_stack();
    HandleScope hs_top(vm().heap());
    Handle h_env_top = hs_top.create(env_scm);
    Handle h_sym_top = hs_top.create(sym);
    auto* en = as_obj<EnvironmentObj>(h_env_top.get());
    for (const auto* seen : visited) {
        if (seen == en) return {EnvLookupStatus::Unbound, SCM_UNDEFINED};
    }
    visited.push_back(en);
    struct PopGuard {
        std::vector<const EnvironmentObj*>& v;
        ~PopGuard() { v.pop_back(); }
    } pop_guard{visited};

    switch (en->env_kind) {
    case EnvKind::Leaf: {
        // Leaf environment keys are strictly symbols: use HashMode::Eq so GOOPS equal? cannot hijack!
        SCM handle = hash_get_handle(en->table, h_sym_top.get(), HashMode::Eq);
        if (handle.is_false()) return {EnvLookupStatus::Unbound, SCM_UNDEFINED};
        return {EnvLookupStatus::Found, cdr(handle)}; // pair (sym . val)
    }
    case EnvKind::Eval: {
        EnvLookupResult c = env_cell_opt_rec(en->local, h_sym_top.get(), access, visited);
        if (c.status != EnvLookupStatus::Unbound) return c;
        en = as_obj<EnvironmentObj>(h_env_top.get());
        return env_cell_opt_rec(en->imported, h_sym_top.get(), access, visited);
    }
    case EnvKind::Import: {
        ScmRootVec matching_envs(vm().heap());
        Handle h_found = hs_top.create(SCM_UNDEFINED);
        Handle h_cur = hs_top.create(en->local); // list of imported envs
        Handle h_imp = hs_top.create(SCM_BOOL_F);
        EnvLookupStatus single_status = EnvLookupStatus::Unbound;
        while (is_pair(h_cur.get())) {
            h_imp.set(car(h_cur.get()));
            EnvLookupResult c = env_cell_opt_rec(h_imp.get(), h_sym_top.get(), access, visited);
            if (c.status != EnvLookupStatus::Unbound) {
                if (matching_envs.empty()) {
                    single_status = c.status;
                    if (c.status == EnvLookupStatus::Found) h_found.set(c.cell);
                }
                matching_envs.push_back(h_imp.get());
            }
            h_cur.set(cdr(h_cur.get()));
        }
        if (matching_envs.size() > 1) {
            en = as_obj<EnvironmentObj>(h_env_top.get());
            if (!vm().is_procedure(en->imported)) {
                return {EnvLookupStatus::Ambiguous, SCM_UNDEFINED};
            }
            SCM candidates = vm().list_n(matching_envs);
            en = as_obj<EnvironmentObj>(h_env_top.get());
            Handle h_chosen = hs_top.create(vm().call3(en->imported, h_env_top.get(), h_sym_top.get(), candidates));
            if (h_chosen.get().is_false()) {
                return {EnvLookupStatus::Ambiguous, SCM_UNDEFINED};
            }
            if (is_environment(h_chosen.get())) {
                return env_cell_opt_rec(h_chosen.get(), h_sym_top.get(), access, visited);
            }
            if (is_pair(h_chosen.get())) return {EnvLookupStatus::Found, h_chosen.get()};
            // Conflict resolver returned a non-environment/non-cell value: read-only ephemeral binding!
            if (access == EnvAccess::ReadWrite) {
                return {EnvLookupStatus::Immutable, SCM_UNDEFINED};
            }
            return {EnvLookupStatus::Found, vm().cons(h_sym_top, h_chosen)};
        }
        if (matching_envs.size() == 1) {
            return {single_status, h_found.get()};
        }
        return {EnvLookupStatus::Unbound, SCM_UNDEFINED};
    }
    case EnvKind::Export: {
        if (!export_allows(en->imported, h_sym_top.get())) return {EnvLookupStatus::Unbound, SCM_UNDEFINED};
        en = as_obj<EnvironmentObj>(h_env_top.get());
        return env_cell_opt_rec(en->local, h_sym_top.get(), access, visited);
    }
    }
    return {EnvLookupStatus::Unbound, SCM_UNDEFINED};
}

EnvLookupResult env_cell_lookup(SCM env_scm, SCM sym, EnvAccess access) {
    std::vector<const EnvironmentObj*> visited;
    return env_cell_opt_rec(env_scm, sym, access, visited);
}

SCM env_cell_opt(SCM env_scm, SCM sym, bool for_write, bool* was_ambiguous = nullptr) {
    EnvLookupResult r = env_cell_lookup(env_scm, sym, for_write ? EnvAccess::ReadWrite : EnvAccess::ReadOnly);
    if (was_ambiguous) *was_ambiguous = (r.status == EnvLookupStatus::Ambiguous);
    return (r.status == EnvLookupStatus::Found) ? r.cell : SCM_UNDEFINED;
}

void env_define_op_rec(SCM env_scm, SCM sym, SCM val, std::vector<const EnvironmentObj*>& visited) {
    vm().check_c_stack();
    auto* en = as_obj<EnvironmentObj>(env_scm);
    for (const auto* seen : visited) {
        if (seen == en) {
            HandleScope hs(vm().heap());
            Handle h_env = hs.create(env_scm);
            vm().misc_error("environment-define", "Cyclic environment: ~S", vm().list1(h_env));
        }
    }
    visited.push_back(en);
    switch (en->env_kind) {
    case EnvKind::Leaf: {
        // Always allocate a FRESH cell pair on define!
        HandleScope hs(vm().heap());
        Handle h_env = hs.create(env_scm);
        Handle h_sym = hs.create(sym);
        Handle h_val = hs.create(val);
        SCM cell = vm().cons(h_sym, h_val);
        en = as_obj<EnvironmentObj>(h_env.get());
        hash_set(en->table, h_sym.get(), cell, HashMode::Eq);
        env_notify(h_env.get());
        return;
    }
    case EnvKind::Eval:
        env_define_op_rec(en->local, sym, val, visited);
        return;
    case EnvKind::Import:
    case EnvKind::Export:
        error_env_immutable_binding("environment-define", env_scm, sym);
    }
}

void env_define_op(SCM env_scm, SCM sym, SCM val) {
    std::vector<const EnvironmentObj*> visited;
    env_define_op_rec(env_scm, sym, val, visited);
}

void env_undefine_op_rec(SCM env_scm, SCM sym, std::vector<const EnvironmentObj*>& visited) {
    vm().check_c_stack();
    auto* en = as_obj<EnvironmentObj>(env_scm);
    for (const auto* seen : visited) {
        if (seen == en) {
            HandleScope hs(vm().heap());
            Handle h_env = hs.create(env_scm);
            vm().misc_error("environment-undefine", "Cyclic environment: ~S", vm().list1(h_env));
        }
    }
    visited.push_back(en);
    switch (en->env_kind) {
    case EnvKind::Leaf: {
        HandleScope hs(vm().heap());
        Handle h_env = hs.create(env_scm);
        Handle h_sym = hs.create(sym);
        en = as_obj<EnvironmentObj>(h_env.get());
        SCM handle = hash_get_handle(en->table, h_sym.get(), HashMode::Eq);
        if (handle.is_false()) return; // already undefined: do NOT notify!
        hash_remove(en->table, h_sym.get(), HashMode::Eq);
        env_notify(h_env.get());
        return;
    }
    case EnvKind::Eval:
        env_undefine_op_rec(en->local, sym, visited);
        return;
    case EnvKind::Import:
    case EnvKind::Export:
        error_env_immutable_binding("environment-undefine", env_scm, sym);
    }
}

void env_undefine_op(SCM env_scm, SCM sym) {
    std::vector<const EnvironmentObj*> visited;
    env_undefine_op_rec(env_scm, sym, visited);
}

void env_set_op(SCM env_scm, SCM sym, SCM val) {
    HandleScope hs(vm().heap());
    Handle h_env = hs.create(env_scm);
    Handle h_sym = hs.create(sym);
    Handle h_val = hs.create(val);
    EnvLookupResult r = env_cell_lookup(h_env.get(), h_sym.get(), EnvAccess::ReadWrite);
    if (r.status == EnvLookupStatus::Ambiguous || r.status == EnvLookupStatus::Immutable) {
        error_env_immutable_binding("environment-set!", h_env.get(), h_sym.get());
    }
    if (r.status == EnvLookupStatus::Unbound) {
        error_env_unbound("environment-set!", h_env.get(), h_sym.get());
    }
    Handle h_cell = hs.create(r.cell);
    set_cdr(h_cell, h_val);
}

// Collect all (sym, val) bindings of an environment without duplicates (preserving shadowing).
// Stored interleaved in GC-rooted ScmRootVec so GC during export signature predicates or
// fold callbacks cannot collect intermediate bindings.
void env_collect_bindings_rec(SCM env_scm, ScmRootVec& out, ScmRootVec& seen,
                              std::vector<const EnvironmentObj*>& visited) {
    vm().check_c_stack();
    auto* en = as_obj<EnvironmentObj>(env_scm);
    for (const auto* v : visited) {
        if (v == en) return;
    }
    visited.push_back(en);
    struct PopGuard {
        std::vector<const EnvironmentObj*>& v;
        ~PopGuard() { v.pop_back(); }
    } pop_guard{visited};

    auto has_seen = [&](SCM sym) {
        for (size_t i = 0; i < seen.size(); ++i) if (seen[i] == sym) return true;
        return false;
    };
    HandleScope hs_col(vm().heap());
    Handle h_env_col = hs_col.create(env_scm);
    switch (en->env_kind) {
    case EnvKind::Leaf: {
        auto* ht = as_obj<HashTableObj>(en->table);
        for (SCM b : ht->buckets) {
            SCM p = b;
            while (is_pair(p)) {
                SCM entry = car(p); // (sym . cell)
                SCM sym = car(entry);
                SCM cell = cdr(entry);
                if (!has_seen(sym)) {
                    seen.push_back(sym);
                    out.push_back(sym);
                    out.push_back(cdr(cell));
                }
                p = cdr(p);
            }
        }
        break;
    }
    case EnvKind::Eval:
        env_collect_bindings_rec(en->local, out, seen, visited);
        en = as_obj<EnvironmentObj>(h_env_col.get());
        env_collect_bindings_rec(en->imported, out, seen, visited);
        break;
    case EnvKind::Import: {
        ScmRootVec sub_out(vm().heap());
        ScmRootVec sub_seen(vm().heap());
        Handle h_cur = hs_col.create(en->local);
        while (is_pair(h_cur.get())) {
            env_collect_bindings_rec(car(h_cur.get()), sub_out, sub_seen, visited);
            h_cur.set(cdr(h_cur.get()));
        }
        // Resolve each unique candidate symbol through env_cell_opt_rec preserving ancestor
        // cycle-visited set so conflict-resolution & ambiguity rules match environment-ref!
        for (size_t i = 0; i + 1 < sub_out.size(); i += 2) {
            SCM sym = sub_out[i];
            if (has_seen(sym)) continue;
            std::vector<const EnvironmentObj*> sub_visited(visited.begin(), visited.end() - 1);
            EnvLookupResult r = env_cell_opt_rec(h_env_col.get(), sym, EnvAccess::ReadOnly, sub_visited);
            if (r.status == EnvLookupStatus::Found || r.status == EnvLookupStatus::Ambiguous) {
                seen.push_back(sym);
                out.push_back(sym);
                out.push_back(r.status == EnvLookupStatus::Ambiguous ? SCM_UNSPECIFIED : cdr(r.cell));
            }
        }
        break;
    }
    case EnvKind::Export: {
        ScmRootVec sub_out(vm().heap());
        ScmRootVec sub_seen(vm().heap());
        env_collect_bindings_rec(en->local, sub_out, sub_seen, visited);
        for (size_t i = 0; i + 1 < sub_out.size(); i += 2) {
            SCM sym = sub_out[i];
            SCM val = sub_out[i + 1];
            en = as_obj<EnvironmentObj>(h_env_col.get());
            if (!has_seen(sym) && export_allows(en->imported, sym)) {
                seen.push_back(sym);
                out.push_back(sym);
                out.push_back(val);
            }
        }
        break;
    }
    }
}

SCM env_fold_op(SCM env_scm, SCM proc, SCM init) {
    HandleScope hs(vm().heap());
    Handle h_proc = hs.create(proc);
    Handle h_acc = hs.create(init);
    ScmRootVec bindings(vm().heap());
    ScmRootVec seen(vm().heap());
    std::vector<const EnvironmentObj*> visited;
    env_collect_bindings_rec(env_scm, bindings, seen, visited);
    for (size_t i = 0; i + 1 < bindings.size(); i += 2) {
        h_acc.set(vm().call3(h_proc.get(), bindings[i], bindings[i + 1], h_acc.get()));
    }
    return h_acc.get();
}

} // namespace

void VM::init_environments() {
    auto def_doc = [this](const char* name, int req, int opt, bool rst, SubrFn fn, const char* doc) {
        HandleScope hs(heap_);
        Handle h_p = hs.create(define_proc(name, req, opt, rst, std::move(fn)));
        Handle h_doc = hs.create(make_string(doc));
        set_procedure_property(h_p, RootedScm::from_rooted(sym_documentation), h_doc);
        return h_p.get();
    };

    def_doc("environment?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_environment(a[0]));
    }, "Return @code{#t} if @var{obj} is an environment, or @code{#f} otherwise.");

    def_doc("environment-bound?", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0])) wrong_type_arg("environment-bound?", 1, a[0], "environment");
        if (!is_symbol(a[1])) wrong_type_arg("environment-bound?", 2, a[1], "symbol");
        bool ambiguous = false;
        SCM cell = env_cell_opt(a[0], a[1], false, &ambiguous);
        return SCM::from_bool(!cell.is_undefined() || ambiguous);
    }, "Return @code{#t} if @var{sym} is bound in @var{env}, or @code{#f} otherwise.");

    def_doc("environment-ref", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_env = hs.create(a[0]);
        Handle h_sym = hs.create(a[1]);
        if (!is_environment(h_env.get())) wrong_type_arg("environment-ref", 1, h_env.get(), "environment");
        if (!is_symbol(h_sym.get())) wrong_type_arg("environment-ref", 2, h_sym.get(), "symbol");
        bool ambiguous = false;
        SCM cell = env_cell_opt(h_env.get(), h_sym.get(), false, &ambiguous);
        if (ambiguous) return SCM_UNSPECIFIED;
        if (cell.is_undefined()) error_env_unbound("environment-ref", h_env.get(), h_sym.get());
        return cdr(cell);
    }, "Return the value of the location bound to @var{sym} in @var{env}.");

    define_proc("%environment-bindings-alist", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0])) wrong_type_arg("environment-fold", 1, a[0], "environment");
        ScmRootVec bindings(heap_);
        ScmRootVec seen(heap_);
        std::vector<const EnvironmentObj*> visited;
        env_collect_bindings_rec(a[0], bindings, seen, visited);
        HandleScope hs(heap_);
        Handle h_res = hs.create(SCM_EOL);
        Handle h_entry = hs.create(SCM_BOOL_F);
        for (size_t i = bindings.size(); i >= 2; i -= 2) {
            h_entry.set(cons(bindings.rooted(i - 2), bindings.rooted(i - 1)));
            h_res.set(cons(h_entry, h_res));
        }
        return h_res.get();
    });

    def_doc("environment-fold", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0])) wrong_type_arg("environment-fold", 1, a[0], "environment");
        if (!is_procedure(a[1])) wrong_type_arg("environment-fold", 2, a[1], "procedure");
        return env_fold_op(a[0], a[1], a[2]);
    }, "Iterate over all the bindings in @var{env}, accumulating a result.");

    def_doc("environment-define", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0])) wrong_type_arg("environment-define", 1, a[0], "environment");
        if (!is_symbol(a[1])) wrong_type_arg("environment-define", 2, a[1], "symbol");
        env_define_op(a[0], a[1], a[2]);
        return SCM_UNSPECIFIED;
    }, "Bind @var{sym} to a new location containing @var{val} in @var{env}.");

    def_doc("environment-undefine", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0])) wrong_type_arg("environment-undefine", 1, a[0], "environment");
        if (!is_symbol(a[1])) wrong_type_arg("environment-undefine", 2, a[1], "symbol");
        env_undefine_op(a[0], a[1]);
        return SCM_UNSPECIFIED;
    }, "Remove any binding for @var{sym} from @var{env}.");

    def_doc("environment-set!", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0])) wrong_type_arg("environment-set!", 1, a[0], "environment");
        if (!is_symbol(a[1])) wrong_type_arg("environment-set!", 2, a[1], "symbol");
        env_set_op(a[0], a[1], a[2]);
        return SCM_UNSPECIFIED;
    }, "If @var{env} binds @var{sym} to some location, change that location's value to @var{val}.");

    def_doc("environment-cell", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_env = hs.create(a[0]);
        Handle h_sym = hs.create(a[1]);
        bool for_write = a[2].is_true();
        if (!is_environment(h_env.get())) wrong_type_arg("environment-cell", 1, h_env.get(), "environment");
        if (!is_symbol(h_sym.get())) wrong_type_arg("environment-cell", 2, h_sym.get(), "symbol");
        EnvLookupResult r = env_cell_lookup(h_env.get(), h_sym.get(),
                                            for_write ? EnvAccess::ReadWrite : EnvAccess::ReadOnly);
        if (r.status == EnvLookupStatus::Found) return r.cell;
        if (r.status == EnvLookupStatus::Ambiguous || r.status == EnvLookupStatus::Immutable) {
            if (for_write) error_env_immutable_binding("environment-cell", h_env.get(), h_sym.get());
            return SCM_BOOL_F;
        }
        error_env_unbound("environment-cell", h_env.get(), h_sym.get());
    }, "Return the value cell which @var{env} binds to @var{sym}, or @code{#f} if unavailable.");

    def_doc("environment-observe", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0])) wrong_type_arg("environment-observe", 1, a[0], "environment");
        if (!is_procedure(a[1])) wrong_type_arg("environment-observe", 2, a[1], "procedure");
        return env_add_observer(a[0], a[1], false);
    }, "Whenever @var{env}'s bindings change, call @var{proc} with @var{env}.");

    def_doc("environment-observe-weak", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0])) wrong_type_arg("environment-observe-weak", 1, a[0], "environment");
        if (!is_procedure(a[1])) wrong_type_arg("environment-observe-weak", 2, a[1], "procedure");
        return env_add_observer(a[0], a[1], true);
    }, "Like @code{environment-observe}, but holds the observer token weakly.");

    def_doc("environment-unobserve", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_observer(a[0])) wrong_type_arg("environment-unobserve", 1, a[0], "observer");
        env_remove_observer(a[0]);
        return SCM_UNSPECIFIED;
    }, "Cancel the observation request which returned the value @var{token}.");

    // Leaf environments
    def_doc("make-leaf-environment", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_self = hs.create(heap_.alloc_scm<EnvironmentObj>(EnvKind::Leaf));
        SCM ht = make_hashtable(31);
        auto* en = as_obj<EnvironmentObj>(h_self.get());
        en->table.set(heap_, en, ht);
        return h_self.get();
    }, "Create a new leaf environment, containing no bindings.");

    def_doc("leaf-environment?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_environment(a[0]) && as_obj<EnvironmentObj>(a[0])->env_kind == EnvKind::Leaf);
    }, "Return @code{#t} if @var{object} is a leaf environment, or @code{#f} otherwise.");

    // Eval environments
    def_doc("make-eval-environment", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0])) wrong_type_arg("make-eval-environment", 1, a[0], "environment");
        if (!is_environment(a[1])) wrong_type_arg("make-eval-environment", 2, a[1], "environment");
        HandleScope hs(heap_);
        Handle h_loc = hs.create(a[0]);
        Handle h_imp = hs.create(a[1]);
        Handle h_self = hs.create(heap_.alloc_scm<EnvironmentObj>(EnvKind::Eval));
        auto* en = as_obj<EnvironmentObj>(h_self.get());
        en->local.set(heap_, en, h_loc.get());
        en->imported.set(heap_, en, h_imp.get());
        SCM obs1 = env_add_observer(h_loc.get(), h_self.get(), true);
        en->child_obs_1.set(heap_, en, obs1);
        SCM obs2 = env_add_observer(h_imp.get(), h_self.get(), true);
        en->child_obs_2.set(heap_, en, obs2);
        return h_self.get();
    }, "Return a new environment object whose bindings are the union of @var{local} and @var{imported}.");

    def_doc("eval-environment?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_environment(a[0]) && as_obj<EnvironmentObj>(a[0])->env_kind == EnvKind::Eval);
    }, "Return @code{#t} if @var{object} is an eval environment, or @code{#f} otherwise.");

    def_doc("eval-environment-local", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0]) || as_obj<EnvironmentObj>(a[0])->env_kind != EnvKind::Eval) {
            wrong_type_arg("eval-environment-local", 1, a[0], "eval-environment");
        }
        return as_obj<EnvironmentObj>(a[0])->local;
    }, "Return the local environment of eval environment @var{env}.");

    def_doc("eval-environment-set-local!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0]) || as_obj<EnvironmentObj>(a[0])->env_kind != EnvKind::Eval) {
            wrong_type_arg("eval-environment-set-local!", 1, a[0], "eval-environment");
        }
        if (!is_environment(a[1])) wrong_type_arg("eval-environment-set-local!", 2, a[1], "environment");
        HandleScope hs(heap_);
        Handle h_env = hs.create(a[0]);
        Handle h_loc = hs.create(a[1]);
        Handle h_obs = hs.create(env_add_observer(h_loc.get(), h_env.get(), true));
        auto* en = as_obj<EnvironmentObj>(h_env.get());
        SCM old_obs = en->child_obs_1;
        en->local.set(heap_, en, h_loc.get());
        en->child_obs_1.set(heap_, en, h_obs.get());
        env_remove_observer(old_obs);
        env_notify(h_env.get());
        return SCM_UNSPECIFIED;
    }, "Change @var{env}'s local environment to @var{local}.");

    def_doc("eval-environment-imported", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0]) || as_obj<EnvironmentObj>(a[0])->env_kind != EnvKind::Eval) {
            wrong_type_arg("eval-environment-imported", 1, a[0], "eval-environment");
        }
        return as_obj<EnvironmentObj>(a[0])->imported;
    }, "Return the imported environment of eval environment @var{env}.");

    def_doc("eval-environment-set-imported!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0]) || as_obj<EnvironmentObj>(a[0])->env_kind != EnvKind::Eval) {
            wrong_type_arg("eval-environment-set-imported!", 1, a[0], "eval-environment");
        }
        if (!is_environment(a[1])) wrong_type_arg("eval-environment-set-imported!", 2, a[1], "environment");
        HandleScope hs(heap_);
        Handle h_env = hs.create(a[0]);
        Handle h_imp = hs.create(a[1]);
        Handle h_obs = hs.create(env_add_observer(h_imp.get(), h_env.get(), true));
        auto* en = as_obj<EnvironmentObj>(h_env.get());
        SCM old_obs = en->child_obs_2;
        en->imported.set(heap_, en, h_imp.get());
        en->child_obs_2.set(heap_, en, h_obs.get());
        env_remove_observer(old_obs);
        env_notify(h_env.get());
        return SCM_UNSPECIFIED;
    }, "Change @var{env}'s imported environment to @var{imported}.");

    // Import environments
    def_doc("make-import-environment", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (scm_ilength(a[0]) < 0) wrong_type_arg("make-import-environment", 1, a[0], "list of environments");
        if (!a[1].is_false() && !is_procedure(a[1])) {
            wrong_type_arg("make-import-environment", 2, a[1], "procedure or #f");
        }
        SCM cur = a[0];
        while (is_pair(cur)) {
            if (!is_environment(car(cur))) wrong_type_arg("make-import-environment", 1, a[0], "list of environments");
            cur = cdr(cur);
        }
        HandleScope hs(heap_);
        Handle h_imps = hs.create(a[0]);
        Handle h_conflict = hs.create(a[1]);
        Handle h_self = hs.create(heap_.alloc_scm<EnvironmentObj>(EnvKind::Import));
        Handle h_copy = hs.create(scm_list_copy(h_imps.get()));
        auto* en = as_obj<EnvironmentObj>(h_self.get());
        en->local.set(heap_, en, h_copy.get());
        en->imported.set(heap_, en, h_conflict.get());
        Handle h_obs = hs.create(SCM_EOL);
        Handle h_cur = hs.create(h_copy.get());
        Handle h_tok = hs.create(SCM_BOOL_F);
        while (is_pair(h_cur.get())) {
            h_tok.set(env_add_observer(car(h_cur.get()), h_self.get(), true));
            h_obs.set(cons(h_tok, h_obs));
            h_cur.set(cdr(h_cur.get()));
        }
        en->child_obs_2.set(heap_, en, h_obs.get());
        return h_self.get();
    }, "Return a new environment importing bindings from @var{imports}, resolving conflicts with @var{conflict-proc}.");

    def_doc("import-environment?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_environment(a[0]) && as_obj<EnvironmentObj>(a[0])->env_kind == EnvKind::Import);
    }, "Return @code{#t} if @var{object} is an import environment, or @code{#f} otherwise.");

    def_doc("import-environment-imports", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0]) || as_obj<EnvironmentObj>(a[0])->env_kind != EnvKind::Import) {
            wrong_type_arg("import-environment-imports", 1, a[0], "import-environment");
        }
        return scm_list_copy(as_obj<EnvironmentObj>(a[0])->local);
    }, "Return the list of environments imported by the import environment @var{env}.");

    def_doc("import-environment-set-imports!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0]) || as_obj<EnvironmentObj>(a[0])->env_kind != EnvKind::Import) {
            wrong_type_arg("import-environment-set-imports!", 1, a[0], "import-environment");
        }
        if (scm_ilength(a[1]) < 0) {
            wrong_type_arg("import-environment-set-imports!", 2, a[1], "list of environments");
        }
        SCM check = a[1];
        while (is_pair(check)) {
            if (!is_environment(car(check))) {
                wrong_type_arg("import-environment-set-imports!", 2, a[1], "list of environments");
            }
            check = cdr(check);
        }
        HandleScope hs(heap_);
        Handle h_self = hs.create(a[0]);
        Handle h_imps = hs.create(a[1]);
        auto* en = as_obj<EnvironmentObj>(h_self.get());
        SCM old = en->child_obs_2;
        while (is_pair(old)) { env_remove_observer(car(old)); old = cdr(old); }
        Handle h_copy = hs.create(scm_list_copy(h_imps.get()));
        en->local.set(heap_, en, h_copy.get());
        Handle h_obs = hs.create(SCM_EOL);
        Handle h_cur = hs.create(h_copy.get());
        Handle h_tok = hs.create(SCM_BOOL_F);
        while (is_pair(h_cur.get())) {
            h_tok.set(env_add_observer(car(h_cur.get()), h_self.get(), true));
            h_obs.set(cons(h_tok, h_obs));
            h_cur.set(cdr(h_cur.get()));
        }
        en->child_obs_2.set(heap_, en, h_obs.get());
        env_notify(h_self.get());
        return SCM_UNSPECIFIED;
    }, "Change @var{env}'s list of imported environments to @var{imports}.");

    // Export environments
    def_doc("make-export-environment", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0])) wrong_type_arg("make-export-environment", 1, a[0], "environment");
        if (!is_procedure(a[1]) && scm_ilength(a[1]) < 0) {
            wrong_type_arg("make-export-environment", 2, a[1], "list or procedure");
        }
        HandleScope hs(heap_);
        Handle h_priv = hs.create(a[0]);
        Handle h_sig = hs.create(a[1]);
        Handle h_self = hs.create(heap_.alloc_scm<EnvironmentObj>(EnvKind::Export));
        SCM sig_val = is_procedure(h_sig.get()) ? h_sig.get() : scm_list_copy(h_sig.get());
        auto* en = as_obj<EnvironmentObj>(h_self.get());
        en->local.set(heap_, en, h_priv.get());
        en->imported.set(heap_, en, sig_val);
        SCM obs = env_add_observer(h_priv.get(), h_self.get(), true);
        en->child_obs_1.set(heap_, en, obs);
        return h_self.get();
    }, "Return a new environment restricting @var{private} to bindings matching @var{signature}.");

    def_doc("export-environment?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_environment(a[0]) && as_obj<EnvironmentObj>(a[0])->env_kind == EnvKind::Export);
    }, "Return @code{#t} if @var{object} is an export environment, or @code{#f} otherwise.");

    def_doc("export-environment-private", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0]) || as_obj<EnvironmentObj>(a[0])->env_kind != EnvKind::Export) {
            wrong_type_arg("export-environment-private", 1, a[0], "export-environment");
        }
        return as_obj<EnvironmentObj>(a[0])->local;
    }, "Return the private environment of export environment @var{env}.");

    def_doc("export-environment-set-private!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0]) || as_obj<EnvironmentObj>(a[0])->env_kind != EnvKind::Export) {
            wrong_type_arg("export-environment-set-private!", 1, a[0], "export-environment");
        }
        if (!is_environment(a[1])) wrong_type_arg("export-environment-set-private!", 2, a[1], "environment");
        HandleScope hs(heap_);
        Handle h_env = hs.create(a[0]);
        Handle h_priv = hs.create(a[1]);
        Handle h_obs = hs.create(env_add_observer(h_priv.get(), h_env.get(), true));
        auto* en = as_obj<EnvironmentObj>(h_env.get());
        SCM old_obs = en->child_obs_1;
        en->local.set(heap_, en, h_priv.get());
        en->child_obs_1.set(heap_, en, h_obs.get());
        env_remove_observer(old_obs);
        env_notify(h_env.get());
        return SCM_UNSPECIFIED;
    }, "Change the private environment of export environment @var{env}.");

    def_doc("export-environment-signature", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0]) || as_obj<EnvironmentObj>(a[0])->env_kind != EnvKind::Export) {
            wrong_type_arg("export-environment-signature", 1, a[0], "export-environment");
        }
        SCM sig = as_obj<EnvironmentObj>(a[0])->imported;
        return is_pair(sig) ? scm_list_copy(sig) : sig;
    }, "Return the signature of export environment @var{env}.");

    def_doc("export-environment-set-signature!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_environment(a[0]) || as_obj<EnvironmentObj>(a[0])->env_kind != EnvKind::Export) {
            wrong_type_arg("export-environment-set-signature!", 1, a[0], "export-environment");
        }
        if (!is_procedure(a[1]) && scm_ilength(a[1]) < 0) {
            wrong_type_arg("export-environment-set-signature!", 2, a[1], "list or procedure");
        }
        HandleScope hs(heap_);
        Handle h_env = hs.create(a[0]);
        Handle h_sig = hs.create(a[1]);
        SCM new_sig = is_procedure(h_sig.get()) ? h_sig.get() : scm_list_copy(h_sig.get());
        auto* en = as_obj<EnvironmentObj>(h_env.get());
        en->imported.set(heap_, en, new_sig);
        env_notify(h_env.get());
        return SCM_UNSPECIFIED;
    }, "Change the signature of export environment @var{env}.");
}

} // namespace guile
