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
#include <cstdlib>

namespace guile {

VM* g_vm = nullptr;

VM& vm_init_slow() {
    if (!g_vm) g_vm = new VM();
    return *g_vm;
}

VM* VM::find_live_sig_owner(size_t sig, const VM* excluding) noexcept {
    // Walk live VM stack from active g_vm downward to find another live VM holding a Scheme handler for `sig`.
    for (VM* cur = g_vm; cur; cur = cur->prev_vm_) {
        if (cur == excluding || !cur->initialized_) continue;
        if (sig < cur->sig_handlers.size() && cur->is_procedure(cur->sig_handlers[sig])) {
            return cur;
        }
    }
    return nullptr;
}

static_assert(sizeof(VM) < 32768, "VM must keep large caches heap-allocated rather than bloating C stack frames");

VM::VM() : mod_var_cache(std::make_unique<ModVarCacheEntry[]>(MOD_VAR_CACHE_SIZE)) {
    heap_.set_owner_vm(this);
}
VM::~VM() {
    initialized_ = false;
    restore_all_signals();
    if (g_vm == this) {
        bytecode_reset_engine();
        jit_reset_state();
        heap_.shutdown(this);
        g_vm = prev_vm_;
        if (g_vm) {
            g_vm->next_vm_ = nullptr;
            g_vm->invalidate_jit_all();
            g_vm->heap_.invalidate_jit_closures();
        }
    } else {
        // Unlink safely if destroyed out-of-order while another VM is active,
        // and bind g_vm = this during heap_.shutdown() so SMOB free_fn callbacks
        // accessing vm() see the VM being torn down rather than an unrelated VM.
        if (prev_vm_) prev_vm_->next_vm_ = next_vm_;
        if (next_vm_) next_vm_->prev_vm_ = prev_vm_;
        struct ScopedActiveVM {
            VM* saved;
            explicit ScopedActiveVM(VM* target) noexcept : saved(g_vm) { g_vm = target; }
            ~ScopedActiveVM() noexcept { g_vm = saved; }
        } active_guard(this);
        heap_.shutdown(this);
    }
    prev_vm_ = nullptr;
    next_vm_ = nullptr;
}

void VM::init(void* stack_base, bool load_boot) {
    if (initialized_) return;
    if (g_vm != this) {
        prev_vm_ = g_vm;
        if (g_vm) g_vm->next_vm_ = this;
        next_vm_ = nullptr;
        bytecode_reset_engine();
        jit_reset_state();
        g_vm = this;
    }
    heap_.set_stack_base(stack_base);

    // Runtime GC diagnostic/tuning env vars
    if (const char* e = std::getenv("GUILE_GC_VERIFY")) {
        if (e[0] == '1' || e[0] == 't' || e[0] == 'T' || e[0] == 'y' || e[0] == 'Y') heap_.set_verify(true);
    }
    bool want_gc_stress = false;
    if (const char* e = std::getenv("GUILE_GC_STRESS")) {
        if (e[0] == '1' || e[0] == 't' || e[0] == 'T' || e[0] == 'y' || e[0] == 'Y') want_gc_stress = true;
    }
    bool want_gc_zeal = false;
    if (const char* e = std::getenv("GUILE_GC_ZEAL")) {
        if (e[0] == '1' || e[0] == 't' || e[0] == 'T' || e[0] == 'y' || e[0] == 'Y') want_gc_zeal = true;
    }
    if (const char* e = std::getenv("GUILE_GC_GROWTH")) {
        char* end = nullptr;
        double g = std::strtod(e, &end);
        if (end && end != e && g > 0.0 && g <= 100.0) heap_.set_growth(g);
    }
    if (const char* e = std::getenv("GUILE_JIT_THRESHOLD")) {
        char* end = nullptr;
        unsigned long long t = std::strtoull(e, &end, 10);
        if (end && end != e) jit_threshold = static_cast<uint32_t>(std::min<unsigned long long>(t, 1000000ULL));
    }
    if (const char* e = std::getenv("GUILE_JIT_VERBOSE")) {
        if (e[0] == '1' || e[0] == 't' || e[0] == 'T' || e[0] == 'y' || e[0] == 'Y') jit_verbose = true;
    }

    // Disable GC during initial bootstrap before root marker is wired up
    heap_.set_enabled(false);

    // Wire up VM root marker for GC (single source of truth in VM::visit_gc_roots)
    heap_.vm_marker = [this](std::function<void(SCM)>& mark) {
        visit_gc_roots(mark);
    };

    // Intern cached symbols
    sym_quote = make_symbol("quote");
    sym_quasiquote = make_symbol("quasiquote");
    sym_unquote = make_symbol("unquote");
    sym_unquote_splicing = make_symbol("unquote-splicing");
    sym_syntax = make_symbol("syntax");
    sym_quasisyntax = make_symbol("quasisyntax");
    sym_unsyntax = make_symbol("unsyntax");
    sym_unsyntax_splicing = make_symbol("unsyntax-splicing");
    sym_lambda = make_symbol("lambda");
    sym_if = make_symbol("if");
    sym_set_x = make_symbol("set!");
    sym_define = make_symbol("define");
    sym_begin = make_symbol("begin");
    sym_let = make_symbol("let");
    sym_let_star = make_symbol("let*");
    sym_letrec = make_symbol("letrec");
    sym_cond = make_symbol("cond");
    sym_else = make_symbol("else");
    sym_arrow = make_symbol("=>");
    sym_case = make_symbol("case");
    sym_do = make_symbol("do");
    sym_and = make_symbol("and");
    sym_or = make_symbol("or");
    sym_delay = make_symbol("delay");
    sym_at = make_symbol("@");
    sym_atat = make_symbol("@@");
    sym_the_environment = make_symbol("the-environment");
    sym_eval_when = make_symbol("eval-when");
    sym_misc_error = make_symbol("misc-error");
    sym_wrong_type_arg = make_symbol("wrong-type-arg");
    sym_wrong_num_args = make_symbol("wrong-number-of-args");
    sym_out_of_range = make_symbol("out-of-range");
    sym_system_error = make_symbol("system-error");
    sym_numerical_overflow = make_symbol("numerical-overflow");
    sym_read_error = make_symbol("read-error");
    sym_unbound_variable = make_symbol("unbound-variable");
    sym_syntax_error = make_symbol("syntax-error");
    sym_goops_error = make_symbol("goops-error");
    sym_quit = make_symbol("quit");
    sym_name = make_symbol("name");
    sym_documentation = make_symbol("documentation");
    sym_source = make_symbol("source");
    sym_filename = make_symbol("filename");
    sym_line = make_symbol("line");
    sym_column = make_symbol("column");
    sym_module = make_symbol("module");
    sym_system_module = make_symbol("system-module");
    sym_prefix = make_symbol("prefix");
    sym_postfix = make_symbol("postfix");

    // Core bootstrap storage needed before any define_proc() calls!
    default_dynamic_state = heap_.alloc_scm<DynamicStateObj>();
    current_dyn_state = default_dynamic_state;
    pre_modules_obarray = make_hashtable(1533, WeakKind::None);
    mark_module_obarray(as_obj<HashTableObj>(pre_modules_obarray));
    the_module_fluid = make_fluid(SCM_BOOL_F);

    // Initialize subsystems in dependency order (mirrors libguile/init.c!)
    init_fluids();
    init_modules();
    init_error();
    init_symbols();
    init_eq();
    init_list();
    init_vectors();
    init_chars();
    init_strings();
    init_numbers();
    init_hashtab();
    init_properties();
    init_struct();
    init_ports();
    init_read();
    init_print();
    init_srfi13_14();
    init_eval();
    init_load();
    init_options();
    init_posix();
    init_stime();
    init_regex();
    init_socket();
    init_arrays();
    init_sort();
    init_random();
    init_srfi1_60();
    init_goops();
    init_environments();
    init_misc();

    init_load_path();

    // Enable GC now that all core roots are initialized.
    // after-gc-hook runs via a deferred system async (matching GNU Guile 1.8) so GC
    // invoked from noexcept bump-refill paths never runs Scheme code or throws across noexcept!
    after_gc_async = make_subr("%run-after-gc-hook", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        // Drain any SMOB free_fn finalizers deferred from ARM64 JIT bump-refill frames first!
        heap_.run_pending_finalizers(true);
        if (in_after_gc_hook) return SCM_UNSPECIFIED;
        struct ScopedAfterGcGuard {
            bool& flag;
            explicit ScopedAfterGcGuard(bool& f) noexcept : flag(f) { flag = true; }
            ~ScopedAfterGcGuard() noexcept { flag = false; }
        } guard(in_after_gc_hook);
        if (initialized_ && is_hook(after_gc_hook) && !as_obj<HookObj>(after_gc_hook)->procs.is_null()) {
            HandleScope hs(heap_);
            Handle h_procs = hs.create(scm_list_copy(as_obj<HookObj>(after_gc_hook)->procs));
            while (is_pair(h_procs.get())) {
                call0(car(h_procs.get()));
                h_procs.set(cdr(h_procs.get()));
            }
        }
        return SCM_UNSPECIFIED;
    });
    heap_.after_gc_callback = [this]() {
        if (initialized_ &&
            (heap_.has_pending_finalizers() ||
             (!in_after_gc_hook && is_hook(after_gc_hook) &&
              !as_obj<HookObj>(after_gc_hook)->procs.is_null()))) {
            enqueue_system_async_deferred(after_gc_async);
        }
    };
    heap_.set_enabled(true);
    initialized_ = true;
    try {
        init_core_ho_scheme_prims();
        init_bytecode_builtins();
        if (load_boot) {
            load_startup_files();
            init_ho_scheme_prims();
        }
        init_bytecode_builtins();
    } catch (...) {
        initialized_ = false;
        throw;
    }
    fast_arith_ok = true;
    fast_core_ok = true;
    if (want_gc_stress) {
        heap_.set_stress(true);
    }
    if (want_gc_zeal) {
        heap_.set_zeal(true);
    }
}

} // namespace guile
