#include "guile_cpp/vm.hpp"

namespace guile {

// Module struct field indices (must match module-type in ice-9/boot-9.scm!)
static constexpr size_t MODULE_INDEX_OBARRAY      = 0;
static constexpr size_t MODULE_INDEX_USES         = 1;
static constexpr size_t MODULE_INDEX_BINDER       = 2;
static constexpr size_t MODULE_INDEX_EVAL_CLOSURE = 3;
static constexpr size_t MODULE_INDEX_TRANSFORMER  = 4;

SCM VM::make_variable(SCM val) {
    return heap_.alloc_scm<VariableObj>(val);
}

bool VM::is_module(SCM obj) const {
    if (!module_system_booted || !is_struct(obj)) return false;
    return as_obj<StructObj>(obj)->vtable == module_type;
}

static SCM mod_field(SCM mod, size_t idx) {
    auto* st = as_obj<StructObj>(mod);
    if (idx >= st->slots.size()) return SCM_BOOL_F;
    return SCM(st->slots[idx]);
}

void VM::post_boot_init_modules() {
    if (module_system_booted) return;
    auto fetch = [this](const char* name) -> SCM {
        SCM v = hash_ref(pre_modules_obarray, make_symbol(name), SCM_BOOL_F, 1);
        return v;
    };
    SCM mt_var = fetch("module-type");
    if (is_variable(mt_var)) module_type = as_obj<VariableObj>(mt_var)->value;
    resolve_module_var = fetch("resolve-module");
    process_define_module_var = fetch("process-define-module");
    process_use_modules_var = fetch("process-use-modules");
    module_export_var = fetch("module-export!");
    the_root_module_var = fetch("the-root-module");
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
    SCM old = current_module();
    fluid_set(the_module_fluid, mod);
    return old;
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

static SCM module_variable_uncached(VM& v, SCM mod, SCM sym,
                                    SCM* visited_buf, size_t& visited_len, size_t visited_cap,
                                    std::vector<SCM>& visited_ovf, bool& saw_binder) {
    if (!is_struct(mod)) return SCM_BOOL_F;
    for (size_t i = 0; i < visited_len; ++i) {
        if (visited_buf[i] == mod) return SCM_BOOL_F;
    }
    for (SCM m : visited_ovf) {
        if (m == mod) return SCM_BOOL_F;
    }
    if (visited_len < visited_cap) visited_buf[visited_len++] = mod;
    else visited_ovf.push_back(mod);

    SCM obarray = mod_field(mod, MODULE_INDEX_OBARRAY);
    if (is_hashtable(obarray)) {
        SCM b = hash_ref(obarray, sym, SCM_BOOL_F, 1);
        if (b.is_true()) return b;
    }
    SCM binder = mod_field(mod, MODULE_INDEX_BINDER);
    if (binder.is_true()) {
        saw_binder = true;
        SCM b = v.call3(binder, mod, sym, SCM_BOOL_F);
        if (b.is_true()) return b;
    }
    SCM uses = mod_field(mod, MODULE_INDEX_USES);
    while (is_pair(uses)) {
        SCM b = module_variable_uncached(v, car(uses), sym, visited_buf, visited_len, visited_cap, visited_ovf, saw_binder);
        if (b.is_true()) return b;
        uses = cdr(uses);
    }
    return SCM_BOOL_F;
}

SCM VM::module_variable(SCM mod, SCM sym) {
    if (!is_struct(mod)) return SCM_BOOL_F;
    size_t cidx = (((mod.bits >> 4) * 2654435761ULL) ^ ((sym.bits >> 4) * 2246822519ULL)) & (MOD_VAR_CACHE_SIZE - 1);
    auto& ce = mod_var_cache[cidx];
    if (ce.epoch == module_epoch && ce.mod_bits == mod.bits && ce.sym_bits == sym.bits) [[likely]] {
        return SCM(ce.var_bits);
    }
    SCM visited_buf[128];
    size_t visited_len = 0;
    std::vector<SCM> visited_ovf;
    bool saw_binder = false;
    uint64_t ep = module_epoch;
    SCM res = module_variable_uncached(*this, mod, sym, visited_buf, visited_len, 128, visited_ovf, saw_binder);
    if (!saw_binder && ep == module_epoch) {
        ce.mod_bits = mod.bits;
        ce.sym_bits = sym.bits;
        ce.var_bits = res.bits;
        ce.epoch = ep;
    }
    return res;
}

SCM VM::eval_closure_lookup(SCM eclo, SCM sym, bool definep) {
    auto* ec = as_obj<EvalClosureObj>(eclo);
    if (definep) {
        if (ec->is_interface) return SCM_BOOL_F;
        ++module_epoch;
        if (is_variable(module_make_local_var) && !as_obj<VariableObj>(module_make_local_var)->value.is_undefined()) {
            return call2(as_obj<VariableObj>(module_make_local_var)->value, ec->module, sym);
        }
        // Fallback if called before module-make-local-var! is defined
        SCM obarray = mod_field(ec->module, MODULE_INDEX_OBARRAY);
        if (is_hashtable(obarray)) {
            SCM h = hash_create_handle(obarray, sym, SCM_BOOL_F, 1);
            if (cdr(h).is_false()) set_cdr(h, make_variable(SCM_UNDEFINED));
            return cdr(h);
        }
        return SCM_BOOL_F;
    }
    return module_variable(ec->module, sym);
}

SCM VM::sym2var(SCM sym, SCM proc, bool definep) {
    SCM var = SCM_BOOL_F;
    if (proc.is_true()) {
        if (is_eval_closure(proc)) {
            var = eval_closure_lookup(proc, sym, definep);
        } else {
            var = call2(proc, sym, SCM::from_bool(definep));
        }
    } else {
        if (!definep) {
            var = hash_ref(pre_modules_obarray, sym, SCM_BOOL_F, 1);
        } else {
            SCM h = hash_create_handle(pre_modules_obarray, sym, SCM_BOOL_F, 1);
            var = cdr(h);
            if (var.is_false()) {
                var = make_variable(SCM_UNDEFINED);
                set_cdr(h, var);
            }
        }
    }
    if (var.is_true() && !is_variable(var)) {
        misc_error("scm_sym2var", "~S is not bound to a variable", list1(sym));
    }
    return var;
}

SCM VM::define_sym(SCM sym, SCM val) {
    SCM var = sym2var(sym, current_module_lookup_closure(), true);
    as_obj<VariableObj>(var)->value = val;
    return var;
}

SCM VM::define(const std::string& name, SCM val) {
    return define_sym(make_symbol(name), val);
}

SCM VM::define_proc(const std::string& name, int req, int opt, bool rst, SubrFn fn, SpecialSubr sp) {
    SCM proc = make_subr(name, req, opt, rst, std::move(fn), sp);
    define(name, proc);
    return proc;
}

SCM VM::lookup_sym(SCM sym) {
    return sym2var(sym, current_module_lookup_closure(), false);
}

SCM VM::lookup(const std::string& name) {
    return lookup_sym(make_symbol(name));
}

static SCM env_top_level(SCM env) {
    while (is_pair(env)) {
        SCM a = car(env);
        if (!is_pair(a) && vm().is_procedure(a)) return a;
        env = cdr(env);
    }
    return SCM_BOOL_F;
}

void VM::init_modules() {
    if (!is_hashtable(pre_modules_obarray)) {
        pre_modules_obarray = make_hashtable(1533, WeakKind::None);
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
        if (v.is_undefined()) misc_error("variable-ref", "variable is unbound: ~S", list1(a[0]));
        return v;
    });
    define_proc("variable-set!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_variable(a[0])) wrong_type_arg("variable-set!", 1, a[0], "variable");
        auto* var = as_obj<VariableObj>(a[0]);
        var->value = a[1];
        notify_var_mutated(var);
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
        std::function<SCM(SCM, SCM)> find_iface = [&](SCM mod, SCM sym) -> SCM {
            SCM uses = mod_field(mod, MODULE_INDEX_USES);
            while (is_pair(uses)) {
                SCM iface = car(uses);
                SCM obarray = mod_field(iface, MODULE_INDEX_OBARRAY);
                if (is_hashtable(obarray) && hash_ref(obarray, sym, SCM_BOOL_F, 1).is_true()) {
                    return iface;
                }
                SCM binder = mod_field(iface, MODULE_INDEX_BINDER);
                if (binder.is_true() && call3(binder, iface, sym, SCM_BOOL_F).is_true()) {
                    return iface;
                }
                SCM sub = find_iface(iface, sym);
                if (sub.is_true()) return sub;
                uses = cdr(uses);
            }
            return SCM_BOOL_F;
        };
        return find_iface(a[0], a[1]);
    });
}

} // namespace guile
