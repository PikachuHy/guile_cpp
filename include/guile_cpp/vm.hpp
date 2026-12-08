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

#include "guile_cpp/scm.hpp"
#include "guile_cpp/gc_heap.hpp"
#include "guile_cpp/runtime_options.hpp"
#include "guile_cpp/bytecode_api.hpp"
#include <algorithm>
#include <array>
#include <memory>
#include <cassert>
#include <csignal>
#include <signal.h>
#include <new>
#include <type_traits>
#include <unordered_map>
#include <vector>
#include <deque>
#include <string>
#include <string_view>
#include <functional>

namespace guile {

extern volatile sig_atomic_t g_any_sig_pending;

// ============================================================================
// Per-Thread Execution State (single source of truth for thread switching & GC)
// ============================================================================

enum class ExecActKind : uint8_t { BC, Reentry };

struct ExecAct {
    ExecActKind kind = ExecActKind::BC;
    ExecAct* prev = nullptr;
    int inv_id = -1;
    SCM dynwind = SCM_EOL;
    SCM post_before_dw = SCM_BOOL_F;
    // For BC call-out snapshot:
    size_t entry_sp = 0;
    size_t entry_fp = 0;
    size_t fp_idx = 0;
    size_t snap_sp = 0;
    ClosureObj* cur_cl = nullptr;
    BytecodeObj* cur_bc = nullptr;
    const uint32_t* cur_pc = nullptr;
    uint32_t cur_base_off = 0;
    bool bc_is_tail = false;
    bool bc_use_live_dynwind = false;
    ResumeAction bc_resume_action = ResumeAction::push_value();
    // For Reentry:
    SCM outer_k = SCM_BOOL_F;
    SCM reentry_val = SCM_UNDEFINED;
};

struct PendingDeoptFrame {
    SCM cl = SCM_BOOL_F;
    SCM bc = SCM_BOOL_F;
    uint32_t pc_off = 0;
    size_t slot_off = 0;
    uint16_t num_locals = 0;
    uint16_t stack_depth = 0;
};

struct ThreadExecState {
    SCM current_thread_ = SCM_BOOL_F;
    SCM current_dyn_state = SCM_BOOL_F;
    SCM current_dynwind = SCM_EOL;
    SCM current_stack_id = SCM_BOOL_T;
    uint64_t current_stack_epoch = 1;
    SCM pending_throw_stack_id = SCM_BOOL_T;
    uint64_t pending_throw_stack_epoch = 0;
    bool pending_throw_hit_barrier = false;
    size_t thread_base_fp = 0;
    std::vector<SCM> pending_throw_frames;
    std::vector<PendingDeoptFrame> pending_deopt_frames;
    std::vector<SCM> pending_deopt_slots;
    int async_block_count = 0;
    ExecAct* act_top = nullptr;
    std::vector<int> active_bc_invs;
    SCM rewinding_k = SCM_BOOL_F;

    static ThreadExecState make_child(SCM thread, SCM dyn_state,
                                      uint64_t stack_epoch, size_t base_fp) noexcept {
        ThreadExecState st;
        st.current_thread_ = thread;
        st.current_dyn_state = dyn_state;
        st.current_dynwind = SCM_EOL;
        st.current_stack_id = SCM_BOOL_T;
        st.current_stack_epoch = stack_epoch;
        st.pending_throw_stack_id = SCM_BOOL_F;
        st.pending_throw_stack_epoch = 0;
        st.pending_throw_hit_barrier = false;
        st.thread_base_fp = base_fp;
        st.async_block_count = 0;
        st.act_top = nullptr;
        st.rewinding_k = SCM_BOOL_F;
        return st;
    }

    template <typename Mark>
    void visit_roots(Mark&& mark) const {
        mark(current_thread_);
        mark(current_dyn_state);
        mark(current_dynwind);
        mark(current_stack_id);
        mark(pending_throw_stack_id);
        mark(rewinding_k);
        for (SCM f : pending_throw_frames) mark(f);
        for (const auto& df : pending_deopt_frames) {
            mark(df.cl);
            mark(df.bc);
        }
        for (SCM s : pending_deopt_slots) mark(s);
        for (ExecAct* act = act_top; act; act = act->prev) {
            mark(act->dynwind);
            mark(act->post_before_dw);
            mark(act->outer_k);
            mark(act->reentry_val);
            if (act->cur_cl) mark(SCM::from_obj(act->cur_cl));
            if (act->cur_bc) mark(SCM::from_obj(act->cur_bc));
        }
    }
};

// ============================================================================
// Guile 1.8.8 C++ Runtime / VM
// ============================================================================

class VM : public ThreadExecState {
public:
    using ExecActKind = guile::ExecActKind;
    using ExecAct = guile::ExecAct;
    using PendingDeoptFrame = guile::PendingDeoptFrame;
    VM();
    ~VM();

    void init(void* stack_base, bool load_boot = true);
    bool is_initialized() const noexcept { return initialized_; }

    Heap& heap() noexcept { return heap_; }

    // Constructors (strongly-typed RootedScm prevents unrooted C++ argument-order GC hazards)
    SCM cons(RootedScm a, RootedScm d);
    SCM cons_raw(SCM a, SCM d) { return heap_.alloc_scm<PairObj>(a, d); }
    SCM cons_source(RootedScm a, RootedScm d, RootedScm src);
    SCM list1(RootedScm a);
    SCM list2(RootedScm a, RootedScm b);
    SCM list3(RootedScm a, RootedScm b, RootedScm c);
    SCM list4(RootedScm a, RootedScm b, RootedScm c, RootedScm d);
    SCM list_n(const ScmRootVec& elts);
    SCM list_n(const ScmRootSpan& elts);
    SCM list_n_rooted(const SCM* elts, size_t n);
    SCM scm_append_bang(const ScmRootVec& items, const char* subr);
    SCM make_symbol(std::string_view name);
    SCM make_uninterned_symbol(std::string_view name);
    SCM make_keyword(SCM sym);
    SCM make_keyword(std::string_view name);
    SCM make_string(std::string_view sv, bool read_only = false);
    SCM make_string(std::string&& s, bool read_only = false);
    SCM make_string(const std::string& s, bool read_only = false) { return make_string(std::string_view(s), read_only); }
    SCM make_string(const char* s, bool read_only = false) { return make_string(std::string_view(s), read_only); }
    void refresh_srfi14_locale_charsets();
    SCM make_vector(size_t n, SCM fill = SCM_UNSPECIFIED);
    SCM make_real(double v);
    SCM make_complex(double r, double i);
    SCM make_integer(int64_t v);
    SCM make_uinteger(uint64_t v);
    SCM make_bignum(BigInt v);
    SCM make_fraction(RootedScm num, RootedScm den);
    SCM make_variable(SCM val = SCM_UNDEFINED);
    SCM make_subr(const std::string& name, int req, int opt, bool rst, SubrFn fn,
                  SpecialSubr sp = SpecialSubr::None,
                  std::source_location loc = std::source_location::current());
    SCM make_closure(RootedScm formals, RootedScm body, RootedScm env);
    SCM make_macro(MacroKind kind, RootedScm transformer, RootedScm name = SCM_BOOL_F_R);
    SCM make_hashtable(size_t nbuckets = 31, WeakKind weak = WeakKind::None);
    SCM make_fluid(SCM def = SCM_BOOL_F);
    SCM make_values(SCM list_of_vals);

    // Defining / Looking up bindings
    struct BuiltinSourceLoc {
        const char* file = nullptr;
        uint32_t line = 0;
        uint32_t col = 0;
    };
    void record_builtin_source_loc(const std::string& name, std::source_location loc);
    SCM define(const std::string& name, SCM val,
               std::source_location loc = std::source_location::current());
    SCM define_sym(RootedScm sym, RootedScm val);
    SCM define_proc(const std::string& name, int req, int opt, bool rst, SubrFn fn,
                    SpecialSubr sp = SpecialSubr::None,
                    std::source_location loc = std::source_location::current());
    SCM lookup(const std::string& name);
    SCM lookup_sym(SCM sym);
    SCM sym2var(SCM sym, SCM eval_closure, bool definep, bool* cacheable_out = nullptr);
    SCM sym2var_pure(SCM sym, SCM eval_closure, bool* saw_binder_out = nullptr); // side-effect-free lookup (never triggers autoload binders)

    // Module helpers
    SCM current_module();
    SCM set_current_module(SCM mod);
    SCM current_module_lookup_closure();
    SCM current_module_transformer();
    SCM module_lookup_closure(SCM mod);
    SCM module_variable(SCM mod, SCM sym, bool* cacheable_out = nullptr);
    SCM eval_closure_lookup(SCM eclo, SCM sym, bool definep, bool* cacheable_out = nullptr);
    bool is_module(SCM obj) const;
    void post_boot_init_modules();

    // Fluid / Dynamic State helpers
    SCM fluid_ref(SCM fluid);
    void fluid_set(SCM fluid, SCM val);
    SCM fluid_raw_ref(SCM fluid);
    void fluid_raw_set(SCM fluid, SCM raw_val);
    SCM current_dynamic_state();
    SCM set_current_dynamic_state(SCM ds);
    SCM make_dynamic_state(SCM parent = SCM_BOOL_F);

    // Standard ports
    SCM current_input_port();
    SCM current_output_port();
    SCM current_error_port();
    SCM current_load_port();
    SCM set_current_input_port(SCM p);
    SCM set_current_output_port(SCM p);
    SCM set_current_error_port(SCM p);

    // Properties
    SCM object_properties(SCM obj);
    void set_object_properties(RootedScm obj, RootedScm props);
    SCM source_properties(SCM obj);
    void set_source_properties(RootedScm obj, RootedScm props);
    void set_source_position(SCM pair_obj, SCM filename, int64_t line, int64_t col);
    SCM source_property(SCM obj, SCM key);
    void set_source_property(RootedScm obj, RootedScm key, RootedScm val);
    SCM procedure_properties(SCM proc);
    void set_procedure_properties(RootedScm proc, RootedScm props);
    SCM procedure_property(SCM proc, SCM key);
    void set_procedure_property(RootedScm proc, RootedScm key, RootedScm val);

    // Evaluation & Application (Bytecode VM + ARM64 JIT)
    SCM eval(SCM expr, SCM env);
    SCM primitive_eval(SCM expr);
    SCM eval_string(std::string_view code);
    SCM apply(SCM proc, const SCM* args, size_t nargs);
    SCM call_subr(SubrObj* sub, const SCM* args, size_t nargs);
    SCM apply_list(SCM proc, SCM arg_list);
    SCM call0(SCM proc);
    SCM call1(SCM proc, SCM a);
    SCM call2(SCM proc, SCM a, SCM b);
    SCM call3(SCM proc, SCM a, SCM b, SCM c);
    SCM call4(SCM proc, SCM a, SCM b, SCM c, SCM d);
    bool is_procedure(SCM x) const;

    // Reader & Printer
    SCM read_from_port(SCM port);
    SCM read_from_string(std::string_view s);
    void write_to_port(SCM obj, SCM port, bool display_mode = false);
    std::string write_to_string(SCM obj, bool display_mode = false);

    // Error throwing
    [[noreturn]] void throw_scm(SCM key, SCM args);
    [[noreturn]] void error(SCM key, const char* subr, const std::string& msg, SCM args = SCM_EOL, SCM rest = SCM_BOOL_F);
    inline size_t c_stack_used() const {
        void* base = heap_.stack_base();
        if (!base) return 0;
        // Use __builtin_frame_address(0) so ASan's detect_stack_use_after_return
        // fake stack cannot skew stack depth measurement.
        const char* cur = static_cast<const char*>(__builtin_frame_address(0));
        ptrdiff_t used = static_cast<const char*>(base) - cur;
        if (used < 0) used = -used;
        return static_cast<size_t>(used);
    }
    inline size_t c_stack_limit_bytes() const {
        size_t limit_bytes = 5UL * 1024UL * 1024UL;
        if (debug_opts.stack > 0 && debug_opts.stack < limit_bytes / sizeof(void*)) {
            limit_bytes = debug_opts.stack * sizeof(void*);
        }
        return limit_bytes;
    }
    inline void check_c_stack() {
        if (c_stack_used() > c_stack_limit_bytes()) [[unlikely]] {
            error(make_symbol("stack-overflow"), nullptr, "Stack overflow", SCM_EOL, SCM_BOOL_F);
        }
    }
    [[noreturn]] void misc_error(const char* subr, const std::string& msg, SCM args = SCM_EOL);
    [[noreturn]] void wrong_type_arg(const char* subr, int pos, SCM bad_val, const char* expected = nullptr);
    [[noreturn]] void wrong_num_args(const char* subr, SCM proc = SCM_BOOL_F);
    [[noreturn]] void out_of_range(const char* subr, SCM bad_val);
    [[noreturn]] void syserror(const char* subr, int errnum, const std::string& extra = "");
    [[noreturn]] void num_overflow(const char* subr);
    [[noreturn]] void rethrow_cpp_exception_as_scheme(const char* subr);
    template <typename Fn>
    decltype(auto) guard_cpp_exceptions(const char* subr, Fn&& fn) {
        try {
            return fn();
        } catch (const SchemeThrow&) {
            throw;
        } catch (const ContinuationEscape&) {
            throw;
        } catch (...) {
            rethrow_cpp_exception_as_scheme(subr);
        }
    }

    // Extensions & SMOBs
    void register_extension(const std::string& lib, const std::string& init_fn, std::function<void()> fn);
    void load_extension(const std::string& lib, const std::string& init_fn);
    size_t make_smob_type(const SmobTypeInfo& info);
    SmobTypeInfo& smob_info(size_t idx) { return smob_types_.at(idx); }
    SmobTypeInfo* smob_info_opt(size_t idx) noexcept {
        return idx < smob_types_.size() ? &smob_types_[idx] : nullptr;
    }
    bool has_smob_types() const noexcept { return !smob_types_.empty(); }

    // Load path & startup
    void init_load_path();
    SCM search_load_path(const std::string& filename);
    SCM primitive_load(const std::string& filename);
    SCM primitive_load_path(const std::string& filename);
    void load_startup_files();
    void set_program_arguments(int argc, char** argv);
    void set_program_arguments_list(SCM args);
    SCM program_arguments() const noexcept { return program_args_; }

    // Public state fields accessed by subsystem files
    ReadOptions read_opts;
    PrintOptions print_opts;
    EvalOptions eval_opts;
    DebugOptions debug_opts;
    TrapOptions trap_opts;
    SCM trap_enter_frame_handler = SCM_BOOL_F;
    SCM trap_apply_frame_handler = SCM_BOOL_F;
    SCM trap_exit_frame_handler = SCM_BOOL_F;

    bool module_system_booted = false;
    SCM module_type = SCM_BOOL_F;
    SCM pre_modules_obarray = SCM_BOOL_F;
    SCM the_module_fluid = SCM_BOOL_F;
    SCM the_root_module_var = SCM_BOOL_F;
    SCM resolve_module_var = SCM_BOOL_F;
    SCM process_define_module_var = SCM_BOOL_F;
    SCM process_use_modules_var = SCM_BOOL_F;
    SCM module_export_var = SCM_BOOL_F;
    SCM module_make_local_var = SCM_BOOL_F;

    // Standard fluids
    SCM cur_inport_fluid = SCM_BOOL_F;
    SCM cur_outport_fluid = SCM_BOOL_F;
    SCM cur_errport_fluid = SCM_BOOL_F;
    SCM cur_loadport_fluid = SCM_BOOL_F;
    SCM cur_reader_fluid = SCM_BOOL_F;
    SCM the_last_stack_fluid = SCM_BOOL_F;
    SCM subr_with_stack_id = SCM_BOOL_F;
    SCM builtin_begin_macro = SCM_BOOL_F;
    SCM builtin_quote_macro = SCM_BOOL_F;
    SCM builtin_lambda_macro = SCM_BOOL_F;
    SCM builtin_let_macro = SCM_BOOL_F;
    SCM builtin_letrec_macro = SCM_BOOL_F;
    SCM builtin_set_x_macro = SCM_BOOL_F;
    SCM subr_call_cc = SCM_BOOL_F;
    SCM subr_dynamic_wind = SCM_BOOL_F;
    SCM subr_gc = SCM_BOOL_F;
    SCM autoload_binder_bc = SCM_BOOL_F;
    SCM subr_setter = SCM_BOOL_F;
    SCM default_dynamic_state = SCM_BOOL_F;
    size_t next_fluid_id = 0;
    std::vector<size_t> free_fluid_ids;

    // Suspended parent thread execution states (whole-struct swap, GC-rooted!)
    std::vector<SCM> active_threads_;
    std::vector<ThreadExecState> saved_thread_states_;
    uint64_t next_stack_epoch = 2;
    uint64_t next_dw_id = 1;

    // RAII whole-struct ThreadExecState switcher (noexcept swap & automatic GC rooting of parent state!)
    class ThreadExecStateGuard {
        VM& v_;
        bool active_ = false;
    public:
        ThreadExecStateGuard(VM& v, ThreadExecState&& child_state) : v_(v) {
            reserve_one_more(v_.saved_thread_states_);
            reserve_one_more(v_.active_threads_);
            v_.saved_thread_states_.push_back(std::move(static_cast<ThreadExecState&>(v_)));
            static_cast<ThreadExecState&>(v_) = std::move(child_state);
            v_.active_threads_.push_back(v_.current_thread_);
            active_ = true;
        }
        ThreadExecStateGuard(const ThreadExecStateGuard&) = delete;
        ThreadExecStateGuard& operator=(const ThreadExecStateGuard&) = delete;
        ~ThreadExecStateGuard() noexcept {
            if (!active_) return;
            if (!v_.active_threads_.empty()) v_.active_threads_.pop_back();
            static_cast<ThreadExecState&>(v_) = std::move(v_.saved_thread_states_.back());
            v_.saved_thread_states_.pop_back();
        }
    };

    // Cached empty mutable string & internal locale-synced SRFI-13 default charsets (per-VM, GC-rooted!)
    SCM nullstr = SCM_BOOL_F;
    SCM default_ws_charset = SCM_BOOL_F;
    SCM default_gr_charset = SCM_BOOL_F;

    // POSIX signal handlers & system async queue (per-VM ownership, GC-rooted!)
    static constexpr size_t MAX_SIGNALS = 64;
    struct PendingAsync {
        SCM proc;
        SCM arg;
        bool has_arg;
        uint64_t sig_gen = 0;
        SCM target_thread = SCM_BOOL_F;
    };
    std::vector<SCM> sig_handlers;
    std::vector<SCM> sig_handler_threads;
    uint32_t active_sig_handler_count = 0;
    uint64_t sig_handler_gen[MAX_SIGNALS]{};
    uint64_t next_sig_gen = 1;
    std::deque<PendingAsync> pending_asyncs;
    std::vector<std::deque<PendingAsync>> active_async_batches;
    SCM after_gc_async = SCM_BOOL_F;
    void restore_all_signals(bool clear_all_asyncs = true) noexcept;
    void materialize_pending_signals();
    void enqueue_system_async(SCM proc_or_async, SCM target_thread = SCM_BOOL_F);
    void enqueue_system_async_deferred(SCM proc_or_async) noexcept;
    void deliver_pending_signals();
    inline bool has_pending_async_for_current_thread() const noexcept {
        for (const auto& pa : pending_asyncs) {
            if (pa.target_thread.is_false() || pa.target_thread == current_thread_) return true;
        }
        return false;
    }
    inline bool has_pending_signals_or_asyncs() const noexcept {
        return async_block_count == 0 && (g_any_sig_pending || (!pending_asyncs.empty() && has_pending_async_for_current_thread()));
    }
    inline void check_pending_signals() {
        if (has_pending_signals_or_asyncs()) [[unlikely]] {
            deliver_pending_signals();
        }
    }
    static VM* find_live_sig_owner(size_t sig, const VM* excluding) noexcept;

    // Tables & hooks
    SCM obj_props_table = SCM_BOOL_F;
    SCM proc_props_table = SCM_BOOL_F;
    SCM src_props_table = SCM_BOOL_F;
    struct SrcPosEntry {
        SCM filename;
        int64_t line;
        int64_t col;
    };
    std::unordered_map<const Obj*, SrcPosEntry> src_pos_map;
    bool src_pos_has_young = false;
    SCM struct_table = SCM_BOOL_F;
    SCM required_vtable_fields = SCM_BOOL_F;
    SCM vtable_vtable_no_extra = SCM_BOOL_F;
    SCM read_hash_procedures = SCM_EOL;
    SCM after_gc_hook = SCM_BOOL_F;
    SCM before_gc_hook = SCM_BOOL_F;
    SCM exit_hook = SCM_BOOL_F;
    bool in_before_gc_hook = false;
    bool in_after_gc_hook = false;
    bool in_exit_hook = false;
    bool srfi1_fast_hofs_registered = false;
    uint64_t goops_class_epoch = 1;
    SCM features_var = SCM_BOOL_F;
    SCM load_path_var = SCM_BOOL_F;
    SCM load_extensions_var = SCM_BOOL_F;
    SCM load_hook_var = SCM_BOOL_F;
    SCM load_verbosely_var = SCM_BOOL_F;
    SCM random_state_var = SCM_BOOL_F;
    SCM program_args_ = SCM_EOL;
    uint64_t gensym_counter = 0;
    bool include_deprecated = true;
    bool warn_deprecated = false;
    std::unordered_map<std::string, BuiltinSourceLoc> builtin_source_locs_;

    // Cached common symbols
    SCM sym_quote = SCM_BOOL_F;
    SCM sym_quasiquote = SCM_BOOL_F;
    SCM sym_unquote = SCM_BOOL_F;
    SCM sym_unquote_splicing = SCM_BOOL_F;
    SCM sym_syntax = SCM_BOOL_F;
    SCM sym_quasisyntax = SCM_BOOL_F;
    SCM sym_unsyntax = SCM_BOOL_F;
    SCM sym_unsyntax_splicing = SCM_BOOL_F;
    SCM sym_lambda = SCM_BOOL_F;
    SCM sym_if = SCM_BOOL_F;
    SCM sym_set_x = SCM_BOOL_F;
    SCM sym_define = SCM_BOOL_F;
    SCM sym_begin = SCM_BOOL_F;
    SCM sym_let = SCM_BOOL_F;
    SCM sym_let_star = SCM_BOOL_F;
    SCM sym_letrec = SCM_BOOL_F;
    SCM sym_cond = SCM_BOOL_F;
    SCM sym_else = SCM_BOOL_F;
    SCM sym_arrow = SCM_BOOL_F;
    SCM sym_case = SCM_BOOL_F;
    SCM sym_do = SCM_BOOL_F;
    SCM sym_and = SCM_BOOL_F;
    SCM sym_or = SCM_BOOL_F;
    SCM sym_delay = SCM_BOOL_F;
    SCM sym_at = SCM_BOOL_F;
    SCM sym_atat = SCM_BOOL_F;
    SCM sym_the_environment = SCM_BOOL_F;
    SCM sym_eval_when = SCM_BOOL_F;
    SCM sym_misc_error = SCM_BOOL_F;
    SCM sym_wrong_type_arg = SCM_BOOL_F;
    SCM sym_wrong_num_args = SCM_BOOL_F;
    SCM sym_out_of_range = SCM_BOOL_F;
    SCM sym_system_error = SCM_BOOL_F;
    SCM sym_numerical_overflow = SCM_BOOL_F;
    SCM sym_read_error = SCM_BOOL_F;
    SCM sym_unbound_variable = SCM_BOOL_F;
    SCM sym_syntax_error = SCM_BOOL_F;
    SCM sym_goops_error = SCM_BOOL_F;
    SCM sym_quit = SCM_BOOL_F;
    SCM sym_name = SCM_BOOL_F;
    SCM sym_documentation = SCM_BOOL_F;
    SCM sym_source = SCM_BOOL_F;
    SCM sym_filename = SCM_BOOL_F;
    SCM sym_line = SCM_BOOL_F;
    SCM sym_column = SCM_BOOL_F;
    SCM sym_module = SCM_BOOL_F;
    SCM sym_system_module = SCM_BOOL_F;
    SCM sym_prefix = SCM_BOOL_F;
    SCM sym_postfix = SCM_BOOL_F;

    // GOOPS core cached classes/symbols
    bool goops_loaded = false;
    SCM metaclass_standard = SCM_BOOL_F;
    SCM metaclass_operator = SCM_BOOL_F;
    SCM goops_class_top = SCM_BOOL_F;
    SCM goops_class_object = SCM_BOOL_F;
    SCM goops_class_class = SCM_BOOL_F;
    SCM goops_class_applicable = SCM_BOOL_F;
    SCM goops_class_entity_class = SCM_BOOL_F;
    SCM goops_class_entity = SCM_BOOL_F;
    SCM goops_class_entity_with_setter = SCM_BOOL_F;
    SCM goops_class_generic = SCM_BOOL_F;
    SCM goops_class_generic_with_setter = SCM_BOOL_F;
    SCM goops_class_method = SCM_BOOL_F;
    SCM goops_class_simple_method = SCM_BOOL_F;
    SCM goops_class_accessor_method = SCM_BOOL_F;
    SCM goops_class_accessor = SCM_BOOL_F;
    SCM goops_class_procedure_class = SCM_BOOL_F;
    SCM goops_class_operator_class = SCM_BOOL_F;
    SCM goops_class_operator_with_setter_class = SCM_BOOL_F;
    SCM goops_class_extended_generic = SCM_BOOL_F;
    SCM goops_class_extended_generic_with_setter = SCM_BOOL_F;
    SCM goops_class_extended_accessor = SCM_BOOL_F;
    SCM goops_class_foreign_class = SCM_BOOL_F;
    SCM goops_class_foreign_object = SCM_BOOL_F;
    SCM goops_class_foreign_slot = SCM_BOOL_F;
    SCM goops_class_self = SCM_BOOL_F;
    SCM goops_class_protected = SCM_BOOL_F;
    SCM goops_class_opaque = SCM_BOOL_F;
    SCM goops_class_read_only = SCM_BOOL_F;
    SCM goops_class_protected_opaque = SCM_BOOL_F;
    SCM goops_class_protected_read_only = SCM_BOOL_F;
    SCM goops_class_scm = SCM_BOOL_F;
    SCM goops_class_int = SCM_BOOL_F;
    SCM goops_class_float = SCM_BOOL_F;
    SCM goops_class_double = SCM_BOOL_F;
    SCM goops_class_boolean = SCM_BOOL_F;
    SCM goops_class_char = SCM_BOOL_F;
    SCM goops_class_list = SCM_BOOL_F;
    SCM goops_class_pair = SCM_BOOL_F;
    SCM goops_class_null = SCM_BOOL_F;
    SCM goops_class_string = SCM_BOOL_F;
    SCM goops_class_symbol = SCM_BOOL_F;
    SCM goops_class_vector = SCM_BOOL_F;
    SCM goops_class_number = SCM_BOOL_F;
    SCM goops_class_complex = SCM_BOOL_F;
    SCM goops_class_real = SCM_BOOL_F;
    SCM goops_class_integer = SCM_BOOL_F;
    SCM goops_class_fraction = SCM_BOOL_F;
    SCM goops_class_keyword = SCM_BOOL_F;
    SCM goops_class_procedure = SCM_BOOL_F;
    SCM goops_class_procedure_with_setter = SCM_BOOL_F;
    SCM goops_class_primitive_generic = SCM_BOOL_F;
    SCM goops_class_port = SCM_BOOL_F;
    SCM goops_class_input_port = SCM_BOOL_F;
    SCM goops_class_output_port = SCM_BOOL_F;
    SCM goops_class_input_output_port = SCM_BOOL_F;
    SCM goops_class_hashtable = SCM_BOOL_F;
    SCM goops_class_fluid = SCM_BOOL_F;
    SCM goops_class_unknown = SCM_BOOL_F;
    SCM goops_class_uvec = SCM_BOOL_F;
    SCM goops_class_array = SCM_BOOL_F;
    std::array<SCM, 64> goops_tag_classes{};
    std::array<std::array<SCM, 3>, 4> goops_port_classes{};
    std::vector<SCM> goops_smob_classes;
    std::vector<uint64_t> goops_hell;
    uint64_t goops_next_data_id = 1;
    SCM goops_no_applicable_method = SCM_BOOL_F;
    SCM goops_module = SCM_BOOL_F;
    SCM goops_lookup_closure = SCM_BOOL_F;
    SCM goops_components = SCM_BOOL_F;
    SCM goops_list_of_no_method = SCM_BOOL_F;
    SCM goops_hell_mutex = SCM_BOOL_F;

    // Primitive-generic subr handles
    SCM subr_eqv_p = SCM_BOOL_F;
    SCM subr_equal_p = SCM_BOOL_F;
    SCM subr_write = SCM_BOOL_F;
    SCM subr_display = SCM_BOOL_F;
    SCM subr_num_eq = SCM_BOOL_F;
    SCM subr_num_lt = SCM_BOOL_F;
    SCM subr_num_le = SCM_BOOL_F;
    SCM subr_num_gt = SCM_BOOL_F;
    SCM subr_num_ge = SCM_BOOL_F;
    SCM subr_add = SCM_BOOL_F;
    SCM subr_sub = SCM_BOOL_F;
    SCM subr_mul = SCM_BOOL_F;
    SCM subr_div = SCM_BOOL_F;

    // Fast built-in flags for bytecode inline opcodes (strongly-typed VarFlag enum in scm.hpp)
    bool fast_arith_ok = true;
    bool fast_core_ok = true;
    bool jit_enabled = true;
    uint32_t jit_threshold = 16;
    bool jit_verbose = false;
    uint64_t jit_epoch = 1;
    uint64_t module_epoch = 1;
    uint64_t mod_cache_epoch = 1;
    uint32_t mod_visit_stamp = 0;
    int mod_search_depth = 0;
    struct ModVarCacheEntry {
        uint64_t mod_bits = 0;
        uint64_t sym_bits = 0;
        uint64_t var_bits = 0;
        uint64_t handle_bits = 0; // Live (sym . var) obarray pair if found directly, so set-cdr! on handle is immediately visible
        uint64_t mod_epoch = 0;
        uint64_t gc_epoch = 0;
        uint32_t sym_epoch = 0;
    };
    static constexpr size_t MOD_VAR_CACHE_SIZE = 16384;
    std::unique_ptr<ModVarCacheEntry[]> mod_var_cache;
    int next_bc_inv_id = 0;

    bool is_bc_inv_active(int inv_id) const noexcept {
        for (int id : active_bc_invs) {
            if (id == inv_id) return true;
        }
        return false;
    }

    uint64_t macro_memo_epoch = 1;
    std::unordered_map<SCM, std::pair<SCM, uint32_t>> env_cell_upval_links;

    // ========================================================================
    // Centralized Cache & Epoch Invalidation Authority (single source of truth)
    // All epoch bumps & jit_invalidate_all() calls MUST go through these methods
    // (enforced by Gate 0 in tools/verify_all.py).
    // ========================================================================
    inline void invalidate_jit_all() noexcept {
        ++jit_epoch;
        jit_invalidate_all();
    }
    inline void invalidate_jit_var(VariableObj* var) noexcept {
        ++jit_epoch;
        jit_invalidate_var(var);
    }
    inline void invalidate_fast_builtins() noexcept {
        ++fast_sym_epoch;
        ++jit_epoch;
        jit_invalidate_all();
    }
    inline void invalidate_module_graph(bool invalidate_root_fast_ops = false) noexcept {
        ++module_epoch;
        ++fast_sym_epoch;
        ++jit_epoch;
        if (invalidate_root_fast_ops) {
            fast_root_invalidated_ = true;
            fast_arith_ok = false;
            fast_core_ok = false;
        }
        jit_invalidate_all();
    }
    inline void invalidate_goops_classes() noexcept {
        ++goops_class_epoch;
        ++jit_epoch;
        jit_invalidate_all();
    }
    inline void invalidate_macro_memo() noexcept {
        ++macro_memo_epoch;
    }

    inline void notify_var_mutated(VariableObj* var) noexcept {
        bool inv_all = false;
        if ((var->extra & static_cast<uint32_t>(VarFlag::FastArith)) != 0) {
            bool ok = !fast_root_invalidated_;
            for (const auto& kv : fast_arith_orig_) {
                if (!ok || kv.first->value != kv.second) { ok = false; break; }
            }
            if (fast_arith_ok != ok) { fast_arith_ok = ok; inv_all = true; }
            else if (!ok) inv_all = true;
        }
        if ((var->extra & static_cast<uint32_t>(VarFlag::FastCore)) != 0) {
            bool ok = !fast_root_invalidated_;
            for (const auto& kv : fast_core_orig_) {
                if (!ok || kv.first->value != kv.second) { ok = false; break; }
            }
            if (fast_core_ok != ok) { fast_core_ok = ok; inv_all = true; }
            else if (!ok) inv_all = true;
        }
        if (inv_all) {
            invalidate_jit_all();
        } else if ((var->extra & static_cast<uint32_t>(VarFlag::JitGuard)) != 0) {
            invalidate_jit_var(var);
        }
    }

    // Called when a module obarray binds/replaces/removes a symbol after boot.
    // Bumps per-symbol def_epoch, bumps fast_sym_epoch if a fast-builtin symbol name
    // was touched (so ONLY BytecodeObjs in the shadowing module recompile, leaving
    // unrelated modules & JIT at 100% speed!), and invalidates JIT clusters guarding shadowed_var.
    inline void notify_module_sym_change(SCM sym, SCM shadowed_var = SCM_BOOL_F) noexcept {
        if (is_symbol(sym)) ++as_obj<SymbolObj>(sym)->def_epoch;
        else ++module_epoch;
        if (!module_system_booted) return;
        if (!is_symbol(sym)) {
            invalidate_jit_all();
        } else if (fast_builtin_sym_flags.find(sym) != fast_builtin_sym_flags.end()) {
            invalidate_fast_builtins();
        } else {
            jit_invalidate_sym(as_obj<SymbolObj>(sym));
            if (is_variable(shadowed_var)) {
                auto* vo = as_obj<VariableObj>(shadowed_var);
                if ((vo->extra & static_cast<uint32_t>(VarFlag::JitGuard)) != 0) {
                    invalidate_jit_var(vo);
                }
            }
        }
    }

    inline void mark_module_uses_list(SCM uses) noexcept {
        SCM cur = uses, slow = uses;
        size_t step = 0;
        while (is_pair(cur)) {
            auto* cp = as_obj<PairObj>(cur);
            if ((cp->extra & PAIR_FLAG_MOD_USES_CELL) != 0) break;
            cp->extra |= PAIR_FLAG_MOD_USES_CELL;
            cur = cp->cdr;
            if (++step > 0 && cur == slow) break;
            if ((step & 1u) == 0 && is_pair(slow)) slow = as_obj<PairObj>(slow)->cdr;
        }
    }

    inline void mark_module_obarray(HashTableObj* ht) noexcept {
        if (!ht || ht->is_module_obarray) return;
        ht->is_module_obarray = true;
        for (size_t bi = 0; bi < ht->buckets.size(); ++bi) {
            SCM cur = ht->buckets[bi], slow = cur;
            size_t step = 0;
            while (is_pair(cur)) {
                auto* sp = as_obj<PairObj>(cur);
                sp->extra |= PAIR_FLAG_OBARRAY_SPINE;
                if (is_pair(sp->car)) {
                    as_obj<PairObj>(sp->car)->extra |= PAIR_FLAG_OBARRAY_ENTRY;
                }
                cur = sp->cdr;
                if (++step > 0 && cur == slow) break;
                if ((step & 1u) == 0 && is_pair(slow)) slow = as_obj<PairObj>(slow)->cdr;
            }
        }
    }

    inline void notify_pair_mutated(PairObj* p, bool is_car, SCM old_val, SCM new_val) noexcept {
        uint32_t pf = p->extra;
        if (pf & PAIR_FLAG_MOD_USES_CELL) {
            if (!is_car) mark_module_uses_list(new_val);
            invalidate_module_graph(false);
        }
        if (pf & PAIR_FLAG_OBARRAY_SPINE) {
            if (is_car && is_pair(new_val)) {
                as_obj<PairObj>(new_val)->extra |= PAIR_FLAG_OBARRAY_ENTRY;
            } else if (!is_car) {
                SCM cur = new_val, slow = new_val;
                size_t step = 0;
                while (is_pair(cur)) {
                    auto* cp = as_obj<PairObj>(cur);
                    if ((cp->extra & PAIR_FLAG_OBARRAY_SPINE) != 0) break;
                    cp->extra |= PAIR_FLAG_OBARRAY_SPINE;
                    if (is_pair(cp->car)) as_obj<PairObj>(cp->car)->extra |= PAIR_FLAG_OBARRAY_ENTRY;
                    cur = cp->cdr;
                    if (++step > 0 && cur == slow) break;
                    if ((step & 1u) == 0 && is_pair(slow)) slow = as_obj<PairObj>(slow)->cdr;
                }
            }
            invalidate_module_graph(false);
        }
        if (pf & PAIR_FLAG_OBARRAY_ENTRY) {
            if (is_car) {
                notify_module_sym_change(old_val, p->cdr);
                if (new_val != old_val) notify_module_sym_change(new_val, p->cdr);
            } else {
                notify_module_sym_change(p->car, old_val);
            }
        }
    }

    // Canonical VariableObj write: always enforces GC write barrier + JIT/fast-op invalidation!
    inline void set_variable_value(VariableObj* var, SCM val) noexcept;

    // Fast builtin VariableObj handles (populated after subsystem init)
    std::unordered_map<SCM, uint8_t> fast_builtin_vars; // VariableObj raw bits -> FastOp tag
    std::unordered_map<SCM, SCM> fast_builtin_var_syms; // VariableObj -> canonical SymbolObj
    std::unordered_map<SCM, VarFlag> fast_builtin_sym_flags; // SymbolObj -> VarFlag::Fast*
    std::unordered_map<SCM, SCM> fast_builtin_sym_vars; // SymbolObj -> canonical VariableObj
    uint64_t fast_sym_epoch = 1;
    std::vector<std::pair<VariableObj*, SCM>> fast_arith_orig_;
    std::vector<std::pair<VariableObj*, SCM>> fast_core_orig_;
    std::unordered_map<SCM, SCM> goops_cmethod_closures; // cmethod -> ClosureObj (cleared on GC)
    void register_fast_builtin_var(SCM sym, SCM var, uint8_t id, VarFlag flag);
    void init_bytecode_builtins();

    std::vector<SCM> permanent_roots;
    SCM permanent_object(SCM x) { permanent_roots.push_back(x); return x; }

    // Single source of truth for GC root traversal (shared by Minor GC & Major GC!).
    // 1. Dynamic/mutable VM roots that may reference GEN_YOUNG objects:
    template <typename Mark>
    void visit_dynamic_roots(Mark&& mark) {
        ThreadExecState::visit_roots(mark);
        for (const auto& saved : saved_thread_states_) saved.visit_roots(mark);
        for (SCM th : active_threads_) mark(th);
        mark(read_hash_procedures);
        mark(trap_enter_frame_handler);
        mark(trap_apply_frame_handler);
        mark(trap_exit_frame_handler);
        mark(program_args_);
        mark(goops_no_applicable_method);
        mark(goops_lookup_closure);
        mark(goops_components);
        mark(goops_list_of_no_method);
        mark(goops_module);
        for (SCM sc : goops_smob_classes) mark(sc);
        mark(after_gc_async);
        for (SCM sh : sig_handlers) mark(sh);
        for (SCM st : sig_handler_threads) mark(st);
        for (const auto& pa : pending_asyncs) {
            mark(pa.proc);
            mark(pa.arg);
            mark(pa.target_thread);
        }
        for (const auto& batch : active_async_batches) {
            for (const auto& pa : batch) {
                mark(pa.proc);
                mark(pa.arg);
                mark(pa.target_thread);
            }
        }
        for (SCM r : permanent_roots) mark(r);
    }

    // 2. Complete VM root set for Major GC (always superset of visit_dynamic_roots!):
    template <typename Mark>
    void visit_gc_roots(Mark&& mark) {
        visit_dynamic_roots(mark);
        mark(module_type);
        mark(pre_modules_obarray);
        mark(the_module_fluid);
        mark(the_root_module_var);
        mark(resolve_module_var);
        mark(process_define_module_var);
        mark(process_use_modules_var);
        mark(module_export_var);
        mark(module_make_local_var);
        mark(cur_inport_fluid);
        mark(cur_outport_fluid);
        mark(cur_errport_fluid);
        mark(cur_loadport_fluid);
        mark(cur_reader_fluid);
        mark(the_last_stack_fluid);
        mark(subr_with_stack_id);
        mark(builtin_begin_macro);
        mark(builtin_quote_macro);
        mark(builtin_lambda_macro);
        mark(builtin_let_macro);
        mark(builtin_letrec_macro);
        mark(builtin_set_x_macro);
        mark(subr_call_cc);
        mark(subr_dynamic_wind);
        mark(subr_gc);
        mark(autoload_binder_bc);
        mark(default_dynamic_state);
        mark(nullstr);
        mark(default_ws_charset);
        mark(default_gr_charset);
        mark(subr_setter);
        mark(obj_props_table);
        mark(proc_props_table);
        mark(src_props_table);
        mark(struct_table);
        mark(required_vtable_fields);
        mark(vtable_vtable_no_extra);
        mark(after_gc_hook);
        mark(before_gc_hook);
        mark(exit_hook);
        mark(features_var);
        mark(load_path_var);
        mark(load_extensions_var);
        mark(load_hook_var);
        mark(load_verbosely_var);
        mark(random_state_var);

        // Cached symbols
        mark(sym_quote); mark(sym_quasiquote); mark(sym_unquote); mark(sym_unquote_splicing);
        mark(sym_syntax); mark(sym_quasisyntax); mark(sym_unsyntax); mark(sym_unsyntax_splicing);
        mark(sym_lambda); mark(sym_if); mark(sym_set_x); mark(sym_define);
        mark(sym_begin); mark(sym_let); mark(sym_let_star); mark(sym_letrec);
        mark(sym_cond); mark(sym_else); mark(sym_arrow); mark(sym_case);
        mark(sym_do); mark(sym_and); mark(sym_or); mark(sym_delay);
        mark(sym_at); mark(sym_atat); mark(sym_the_environment); mark(sym_eval_when);
        mark(sym_misc_error); mark(sym_wrong_type_arg); mark(sym_wrong_num_args);
        mark(sym_out_of_range); mark(sym_system_error); mark(sym_numerical_overflow);
        mark(sym_read_error); mark(sym_unbound_variable); mark(sym_syntax_error);
        mark(sym_goops_error); mark(sym_quit);
        mark(sym_name); mark(sym_documentation); mark(sym_source);
        mark(sym_filename); mark(sym_line); mark(sym_column);
        mark(sym_module); mark(sym_system_module); mark(sym_prefix); mark(sym_postfix);

        // GOOPS classes & runtime roots
        mark(metaclass_standard); mark(metaclass_operator);
        mark(goops_class_top); mark(goops_class_object); mark(goops_class_class);
        mark(goops_class_applicable); mark(goops_class_entity_class);
        mark(goops_class_entity); mark(goops_class_entity_with_setter);
        mark(goops_class_generic); mark(goops_class_generic_with_setter);
        mark(goops_class_method); mark(goops_class_simple_method);
        mark(goops_class_accessor_method); mark(goops_class_accessor);
        mark(goops_class_procedure_class); mark(goops_class_operator_class);
        mark(goops_class_operator_with_setter_class);
        mark(goops_class_extended_generic); mark(goops_class_extended_generic_with_setter);
        mark(goops_class_extended_accessor);
        mark(goops_class_foreign_class); mark(goops_class_foreign_object);
        mark(goops_class_foreign_slot); mark(goops_class_self);
        mark(goops_class_protected); mark(goops_class_opaque);
        mark(goops_class_read_only); mark(goops_class_protected_opaque);
        mark(goops_class_protected_read_only); mark(goops_class_scm);
        mark(goops_class_int); mark(goops_class_float); mark(goops_class_double);
        mark(goops_class_boolean); mark(goops_class_char); mark(goops_class_list);
        mark(goops_class_pair); mark(goops_class_null); mark(goops_class_string);
        mark(goops_class_symbol); mark(goops_class_vector); mark(goops_class_number);
        mark(goops_class_integer); mark(goops_class_fraction);
        mark(goops_class_real); mark(goops_class_complex); mark(goops_class_keyword);
        mark(goops_class_procedure); mark(goops_class_procedure_with_setter);
        mark(goops_class_primitive_generic);
        mark(goops_class_port); mark(goops_class_input_port);
        mark(goops_class_output_port); mark(goops_class_input_output_port);
        mark(goops_class_hashtable); mark(goops_class_fluid);
        mark(goops_class_uvec); mark(goops_class_array);
        mark(goops_class_unknown);
        for (SCM tc : goops_tag_classes) mark(tc);
        for (const auto& row : goops_port_classes) {
            for (SCM pc : row) mark(pc);
        }
        mark(goops_hell_mutex);

        // Primitive-generic subr handles
        mark(subr_eqv_p); mark(subr_equal_p);
        mark(subr_write); mark(subr_display);
        mark(subr_num_eq); mark(subr_num_lt); mark(subr_num_le);
        mark(subr_num_gt); mark(subr_num_ge);
        mark(subr_add); mark(subr_sub); mark(subr_mul); mark(subr_div);

        // Fast builtin VariableObj tables & original values (prevent slab reclamation / address reuse)
        for (const auto& kv : fast_builtin_vars) mark(kv.first);
        for (const auto& kv : fast_builtin_var_syms) { mark(kv.first); mark(kv.second); }
        for (const auto& kv : fast_builtin_sym_flags) mark(kv.first);
        for (const auto& kv : fast_builtin_sym_vars) { mark(kv.first); mark(kv.second); }
        for (const auto& kv : fast_arith_orig_) {
            if (kv.first) mark(SCM::from_obj(kv.first));
            mark(kv.second);
        }
        for (const auto& kv : fast_core_orig_) {
            if (kv.first) mark(SCM::from_obj(kv.first));
            mark(kv.second);
        }
        bytecode_mark_roots(mark);

        // Symbol intern table
        for (auto& [k, v] : symbol_table) {
            mark(v);
        }
    }

    struct TransparentStringHash {
        using is_transparent = void;
        size_t operator()(std::string_view sv) const noexcept { return std::hash<std::string_view>{}(sv); }
        size_t operator()(const std::string& s) const noexcept { return std::hash<std::string_view>{}(s); }
    };
    struct TransparentStringEq {
        using is_transparent = void;
        bool operator()(std::string_view a, std::string_view b) const noexcept { return a == b; }
    };
    std::unordered_map<std::string, SCM, TransparentStringHash, TransparentStringEq> symbol_table;
    uint64_t uninterned_sym_seq_ = 0;
    bool fast_root_invalidated_ = false;
    std::unordered_map<std::string, std::function<void()>> extensions;
    std::vector<SmobTypeInfo> smob_types_;

    // Subsystem initializers
    void init_symbols();
    void init_eq();
    void init_list();
    void init_vectors();
    void init_chars();
    void init_strings();
    void init_srfi14();
    void init_srfi13_14();
    void init_core_ho_scheme_prims();
    void init_ho_scheme_prims();
    void init_numbers();
    void init_numbers_trans();
    void init_hashtab();
    void init_properties();
    void init_ports();
    void init_read();
    void init_print();
    void init_struct();
    void init_fluids();
    void init_modules();
    void init_eval();
    void init_load();
    static int normalize_exit_status(SCM arg, const char* subr);
    void init_options();
    void init_posix();
    void init_stime();
    void init_regex();
    void init_socket();
    void init_arrays();
    void init_sort();
    void init_random();
    void init_srfi1_60();
    void init_goops();
    void init_environments();
    void init_misc();
    void init_error();

private:
    Heap heap_;
    VM* prev_vm_ = nullptr;
    VM* next_vm_ = nullptr;
    bool initialized_ = false;
};

// RAII guard for VM::rewinding_k across throwing switch_dynwind() transitions.
struct RewindingKScope {
    VM& v;
    SCM saved;
    ScmRootSpan span;
    RewindingKScope(VM& vm_ref, SCM next_k) noexcept
        : v(vm_ref), saved(vm_ref.rewinding_k), span(vm_ref.heap(), &saved, 1) {
        v.rewinding_k = next_k;
    }
    ~RewindingKScope() noexcept { v.rewinding_k = saved; }
    RewindingKScope(const RewindingKScope&) = delete;
    RewindingKScope& operator=(const RewindingKScope&) = delete;
};

// Global thread-local / singleton VM accessor
extern VM* g_vm;
VM& vm_init_slow();
inline VM& vm() {
    if (g_vm) [[likely]] return *g_vm;
    return vm_init_slow();
}

inline void set_car_raw(SCM x, SCM v) noexcept {
    auto* p = as_obj<PairObj>(x);
    SCM old_v = p->car;
    vm().heap().set_pair_car(p, v);
    if (p->extra != 0) [[unlikely]] vm().notify_pair_mutated(p, true, old_v, v);
}

inline void set_cdr_raw(SCM x, SCM v) noexcept {
    auto* p = as_obj<PairObj>(x);
    SCM old_v = p->cdr;
    vm().heap().set_pair_cdr(p, v);
    if (p->extra != 0) [[unlikely]] vm().notify_pair_mutated(p, false, old_v, v);
}

inline void set_car(RootedScm x, RootedScm v) noexcept {
    set_car_raw(x.get(), v.get());
}

inline void set_cdr(RootedScm x, RootedScm v) noexcept {
    set_cdr_raw(x.get(), v.get());
}

inline void Heap::rehash_pair_cdr(PairObj* p, SCM v) noexcept {
    set_pair_cdr(p, v);
    if ((p->extra & PAIR_FLAG_MOD_USES_CELL) != 0) [[unlikely]] {
        owner_vm().mark_module_uses_list(v);
        owner_vm().invalidate_module_graph(false);
    }
}

// ============================================================================
// Shared cross-module helper declarations
// ============================================================================

// Equality (eq.cpp)
bool scm_eqv(SCM a, SCM b);
bool scm_equal(SCM a, SCM b);

// Hashing (hashtab.cpp)
uint64_t scm_hash_string(std::string_view s);
uint64_t scm_ihashq(SCM obj, uint64_t n);
uint64_t scm_ihashv(SCM obj, uint64_t n);
uint64_t scm_ihash(SCM obj, uint64_t n);
SCM hash_ref(SCM table, SCM key, SCM dflt, HashMode mode);
SCM hash_set(SCM table, SCM key, SCM val, HashMode mode);
SCM hash_remove(SCM table, SCM key, HashMode mode);
SCM hash_create_handle(SCM table, SCM key, SCM init, HashMode mode);
SCM hash_get_handle(SCM table, SCM key, HashMode mode);

// Numbers (numbers.cpp)
bool is_real_number(SCM x);
bool is_rational_number(SCM x);
bool is_integer_number(SCM x);
bool is_exact(SCM x);
bool is_inexact(SCM x);
double scm_to_double(SCM x, const char* subr = "number", int pos = 1);
int64_t scm_to_int64(SCM x, const char* subr = "integer", int argpos = 1);
uint64_t scm_to_uint64(SCM x, const char* subr = "integer", int argpos = 1);
BigInt scm_to_bigint(SCM x, const char* subr = "integer", int argpos = 1);
BigIntView scm_to_bigint_view(SCM x, uint64_t& scratch_limb, const char* subr = "integer", int argpos = 1);
SCM scm_from_bigint(BigInt&& z);
SCM scm_from_bigint(const BigInt& z);
SCM scm_num_add(SCM a, SCM b);
SCM scm_num_sub(SCM a, SCM b);
SCM scm_num_mul(SCM a, SCM b);
SCM scm_num_div(SCM a, SCM b);
int scm_num_cmp(SCM a, SCM b); // <0, 0, >0 (for real numbers)
bool scm_num_eq(SCM a, SCM b);
SCM scm_string_to_number(std::string_view s, int radix = 10);
std::string scm_number_to_string(SCM n, int radix = 10);
SCM scm_exact_to_inexact(SCM n);
SCM scm_inexact_to_exact(SCM n);
SCM scm_quotient(SCM a, SCM b);
SCM scm_remainder(SCM a, SCM b);
SCM scm_modulo(SCM a, SCM b);
SCM scm_gcd(SCM a, SCM b);
SCM scm_lcm(SCM a, SCM b);
SCM scm_ash(SCM n, SCM count);
SCM scm_logand(SCM a, SCM b);
SCM scm_logior(SCM a, SCM b);
SCM scm_logxor(SCM a, SCM b);
SCM scm_lognot(SCM a);
bool scm_num_even_p(SCM x, const char* subr);

// Lists (list.cpp)
int64_t scm_ilength(SCM lst); // -1 if improper or circular
bool is_proper_list(SCM lst);
SCM scm_reverse(SCM lst);
SCM scm_copy_tree(SCM obj);
SCM scm_reverse_x(SCM lst, SCM newtail = SCM_EOL, const char* subr = "reverse!");
SCM scm_append2(SCM a, SCM b);
SCM scm_qq_append(SCM spliced, SCM tail);
SCM scm_vector_ref(SCM vec, SCM idx);
void scm_vector_set(SCM vec, SCM idx, SCM val);
SCM scm_list_copy(SCM lst);
SCM scm_assq(SCM key, SCM alist);
SCM scm_assv(SCM key, SCM alist);
SCM scm_assoc(SCM key, SCM alist);
SCM scm_memq(SCM key, SCM lst);

// Overflow-safe port line/column advancement shared by fast and slow port I/O paths.
struct PortPos {
    static inline long sat_inc(long v) noexcept {
        return (v < std::numeric_limits<long>::max()) ? (v + 1) : v;
    }
    static inline void advance_col_plain(long& column, size_t n) noexcept {
        constexpr long kMax = std::numeric_limits<long>::max();
        if (column >= 0 && n <= static_cast<size_t>(kMax - column)) {
            column += static_cast<long>(n);
        } else if (column < 0) {
            int64_t c = static_cast<int64_t>(column);
            column = (n > static_cast<size_t>(kMax) || c > kMax - static_cast<int64_t>(n))
                   ? kMax : static_cast<long>(c + static_cast<int64_t>(n));
        } else {
            column = kMax;
        }
    }
    static inline void advance(long& line, long& column, unsigned char ch) noexcept {
        if (ch == '\n') {
            line = sat_inc(line);
            column = 0;
        } else if (ch == '\r') {
            column = 0;
        } else if (ch == '\t') {
            constexpr long kMax = std::numeric_limits<long>::max();
            if (column < 0) {
                column = 0;
            } else if (column <= kMax - 8) {
                column = ((column / 8) + 1) * 8;
            } else {
                column = kMax;
            }
        } else if (ch == '\b') {
            if (column > 0) --column;
        } else {
            column = sat_inc(column);
        }
    }
    static inline void advance_char(long& line, long& column, unsigned char ch) noexcept {
        if (ch == '\a') return;
        advance(line, column, ch);
    }
    static inline void advance_bulk(long& line, long& column, std::string_view s) noexcept {
        const unsigned char* ud = reinterpret_cast<const unsigned char*>(s.data());
        size_t len = s.size();
        if (len == 0) return;
        size_t scan_len = len;
        bool trailing_nl = (ud[scan_len - 1] == '\n');
        if (trailing_nl) --scan_len;
        bool has_ctrl = false;
        size_t i = 0;
        for (; i + 8 <= scan_len; i += 8) {
            uint64_t w;
            std::memcpy(&w, ud + i, 8);
            if (((w - 0x2020202020202020ULL) & ~w & 0x8080808080808080ULL) != 0) {
                has_ctrl = true;
                break;
            }
        }
        if (!has_ctrl) {
            for (; i < scan_len; ++i) {
                if (ud[i] < 32u) { has_ctrl = true; break; }
            }
        }
        if (!has_ctrl) [[likely]] {
            if (trailing_nl) {
                line = sat_inc(line);
                column = 0;
            } else {
                advance_col_plain(column, len);
            }
            return;
        }
        long col = column;
        long ln = line;
        if (i > 0) advance_col_plain(col, i);
        for (size_t j = i; j < len; ++j) {
            unsigned char c = ud[j];
            if (c != '\a') advance(ln, col, c);
        }
        column = col;
        line = ln;
    }
};

// Ports (ports.cpp)
int port_getc(PortObj* p);
inline int port_getc_fast(PortObj* p) {
    if (p && !p->closed && p->is_input && p->unread_buf.empty()) [[likely]] {
        if (p->kind == PortKind::File) {
            if (p->read_pos < p->read_buf.size()) [[likely]] {
                unsigned char c = static_cast<unsigned char>(p->read_buf[p->read_pos++]);
                if (c != '\a') PortPos::advance(p->line, p->column, c);
                return static_cast<int>(c);
            }
        } else if (p->kind == PortKind::String) {
            if (p->str_pos < p->str_buf.size()) [[likely]] {
                unsigned char c = static_cast<unsigned char>(p->str_buf[p->str_pos++]);
                if (c != '\a') PortPos::advance(p->line, p->column, c);
                return static_cast<int>(c);
            }
        }
    }
    return port_getc(p);
}
int port_peekc(PortObj* p);
void port_ungetc(PortObj* p, int c);
inline int port_peekc_fast(PortObj* p) {
    if (p && !p->closed && p->is_input) [[likely]] {
        if (!p->unread_buf.empty()) return static_cast<unsigned char>(p->unread_buf.back());
        if (p->kind == PortKind::File && p->read_pos < p->read_buf.size()) [[likely]] {
            return static_cast<unsigned char>(p->read_buf[p->read_pos]);
        }
        if (p->kind == PortKind::String && p->str_pos < p->str_buf.size()) [[likely]] {
            return static_cast<unsigned char>(p->str_buf[p->str_pos]);
        }
    }
    return port_peekc(p);
}
inline void port_ungetc_fast(PortObj* p, int c) {
    if (c == EOF || !p) return;
    if (p->unread_buf.empty() && c != '\n' && c != '\r' && c != '\a' && c != '\b' && c != '\t' && p->column > 0) [[likely]] {
        if (p->kind == PortKind::File && p->read_pos > 0 &&
            static_cast<unsigned char>(p->read_buf[p->read_pos - 1]) == static_cast<unsigned char>(c)) [[likely]] {
            --p->read_pos;
            --p->column;
            return;
        }
        if (p->kind == PortKind::String && p->str_pos > 0 &&
            static_cast<unsigned char>(p->str_buf[p->str_pos - 1]) == static_cast<unsigned char>(c)) [[likely]] {
            --p->str_pos;
            --p->column;
            return;
        }
    }
    port_ungetc(p, c);
}
void port_ungets(PortObj* p, std::string_view s);
void port_putc(PortObj* p, char c);
void port_puts(PortObj* p, std::string_view s);
void port_flush(PortObj* p);
bool port_close(PortObj* p);
SCM make_file_port(int fd, std::string_view filename, std::string_view mode, bool owns_fd = true);
SCM make_input_string_port(std::string s);
SCM make_output_string_port();
void flush_all_ports();
void simple_format_to_port(SCM port, std::string_view fmt, SCM args, bool strict = true);

// Structs (struct.cpp)
void validate_layout_string(std::string_view fields, SCM orig);
bool is_struct_vtable(SCM x);
SCM struct_layout(SCM s);
SCM struct_vtable(SCM s);
SCM struct_ref(SCM s, size_t idx);
void struct_set(SCM s, size_t idx, SCM val);
void struct_notify_slot_mutated(StructObj* st, size_t p, SCM val, SCM old_val = SCM_BOOL_F) noexcept;
SCM make_struct_impl(SCM vtable, size_t tail_len, SCM init_list);
SCM make_struct_raw(SCM vtable, size_t tail_len, const SCM* init_args, size_t n_inits);
bool struct_ensure_vtable_layout_cache(StructObj* vto) noexcept;
SCM make_vtable_vtable_impl(SCM extra_fields, size_t tail_len, SCM init_list);
SCM struct_vtable_name(SCM vt);
void set_struct_vtable_name(SCM vt, SCM name);
SCM struct_create_handle(SCM vt);
bool scm_equal_rec(SCM a, SCM b, int depth);
bool struct_equal(SCM a, SCM b, int depth = 0);

// Arrays & Uniform Vectors (arrays.cpp)
bool is_any_array(SCM x);
bool array_equal(SCM a, SCM b, int depth = 0);
SCM uniform_vector_ref(UniformVectorObj* uv, size_t i);
void uniform_vector_set(UniformVectorObj* uv, size_t i, SCM val);
SCM array_to_list_impl(SCM arr);
SCM list_to_typed_array_impl(SCM type_sym, SCM shape, SCM lst);
SCM array_base_vec_ref(SCM bv, size_t idx);
void array_base_vec_set(SCM bv, size_t idx, SCM val);
void array_extract_info(SCM arr, SCM& base, int64_t& offset, std::vector<ArrayDim>& dims, const char* subr = "array", int pos = 1);
const char* uniform_type_tag(UniformType ut);
SCM read_uniform_vector_body(UniformType ut, SCM list_val);

// Chars (chars.cpp)
const char* char_to_name(uint32_t c);
int name_to_char(std::string_view name);

// Strings (strings.cpp)
SCM make_shared_substring(SCM str, size_t start, size_t end, bool read_only = false);

// GOOPS (goops.cpp)
SCM goops_class_of(SCM obj);
SCM goops_resolve_generic(SCM gf, const SCM* args, size_t nargs, bool& is_closure_out);
SCM goops_apply_generic(SCM gf, const SCM* args, size_t nargs);
bool goops_generic_has_methods(SCM gf);

// Eval/Stack helpers (eval.cpp)
SCM build_stack_from_exec_acts(VM& v, SCM id);
void display_backtrace_impl(SCM stack, SCM port, int64_t first = 0, bool has_depth = false, int64_t depth = 0);
void display_error_impl(SCM stack, SCM port, SCM subr, SCM message, SCM args, SCM rest);
void switch_dynwind_pub(SCM target_dw);
size_t bytecode_active_fp() noexcept;
void swap_fluid_node_pub(DynWindObj* dw, bool unwinding);
bool memoize_macro_in_place_pub(SCM orig_pair, SCM expanded);
bool transform_internal_defines_pub(SCM& body, SCM env, SCM& out_expr,
                                    SCM* out_printable = nullptr, SCM* out_memo_expr = nullptr);
SCM copy_tree_preserving_source_props_pub(VM& v, SCM x);
SCM lookup_env_opt_pub(SCM sym, SCM env);
SCM eval_lookup_symbol_pub(SCM sym, SCM env);

// Bytecode/VM activation & continuation helpers (require VM::ExecAct definition)
ContinuationObj* bytecode_snapshot_from_act(VM& v, const VM::ExecAct* act);
bool bytecode_append_stack_frames(VM& v, const VM::ExecAct* act, ScmRootVec& out_frames, int& limit);
bool bytecode_append_untracked_frames(VM& v, const VM::ExecAct* top_bc_act, ScmRootVec& out_frames, int& limit);
void capture_outer_continuations(VM& v, ContinuationObj* inner_k, VM::ExecAct* start_act);
SCM invoke_continuation_chain(VM& v, SCM k_scm, SCM rval, bool switched_dw = false);

// RAII guard for pushing/popping a VM::ExecActKind::Reentry activation record.
// Unifies all continuation-reentry & dynwind-switching activation scopes across eval.cpp and bytecode VM.
struct ReentryActGuard {
    VM& vm_ref;
    VM::ExecAct act;
    ReentryActGuard(VM& v, SCM outer_k, SCM reentry_val, SCM dynwind,
                    SCM post_before_dw = SCM_BOOL_F) noexcept : vm_ref(v) {
        act.kind = VM::ExecActKind::Reentry;
        act.prev = v.act_top;
        act.outer_k = outer_k;
        act.reentry_val = reentry_val;
        act.dynwind = dynwind;
        act.post_before_dw = post_before_dw;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
        v.act_top = &act;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
    }
    ~ReentryActGuard() { vm_ref.act_top = act.prev; }
    ReentryActGuard(const ReentryActGuard&) = delete;
    ReentryActGuard& operator=(const ReentryActGuard&) = delete;
};

} // namespace guile

#include "guile_cpp/gc_safety.hpp"

namespace guile {
inline void VM::set_variable_value(VariableObj* var, SCM val) noexcept {
    if (var->value == val) return;
    var->value.set(heap_, var, val);
    notify_var_mutated(var);
}
} // namespace guile
