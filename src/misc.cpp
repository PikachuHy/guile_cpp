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
#include "guile_cpp/scoped_resources.hpp"
#include <climits>
#include <clocale>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <sys/time.h>

namespace guile {

void VM::register_extension(const std::string& lib, const std::string& init_fn, std::function<void()> fn) {
    extensions[lib + ":" + init_fn] = std::move(fn);
}

void VM::load_extension(const std::string& lib, const std::string& init_fn) {
    auto it = extensions.find(lib + ":" + init_fn);
    if (it != extensions.end()) {
        it->second();
        return;
    }
    // Fallback to dynamic linking via dlopen (RAII ScopedDlHandle prevents leaks on throw!)
    ScopedDlHandle h(dlopen(lib.c_str(), RTLD_LAZY | RTLD_GLOBAL));
    if (!h) {
        const char* err = dlerror();
        HandleScope hs(heap_);
        Handle h_lib = hs.create(make_string(lib));
        Handle h_err = hs.create(make_string(err ? err : "not found"));
        misc_error("load-extension", "file: ~S, message: ~S",
                   list2(h_lib, h_err));
    }
    void* sym = dlsym(h.get(), init_fn.c_str());
    if (!sym) {
        HandleScope hs(heap_);
        Handle h_fn = hs.create(make_string(init_fn));
        misc_error("load-extension", "symbol not found: ~S", list1(h_fn));
    }
    h.release();
    using InitFn = void(*)();
    reinterpret_cast<InitFn>(sym)();
}

size_t VM::make_smob_type(const SmobTypeInfo& info) {
    smob_types_.push_back(info);
    return smob_types_.size() - 1;
}

void VM::init_misc() {
    auto misc_to_cstr = [this](SCM x, const char* subr, int pos) -> std::string {
        return scm_to_cstr_no_nul(*this, x, subr, pos);
    };

    // Extensions
    define_proc("load-extension", 2, 0, false, [this, misc_to_cstr](const SCM* a, size_t) -> SCM {
        std::string lib = misc_to_cstr(a[0], "load-extension", 1);
        std::string init_fn = misc_to_cstr(a[1], "load-extension", 2);
        load_extension(lib, init_fn);
        return SCM_UNSPECIFIED;
    });

    // Dynamic linking (dynl.c)
    define_proc("dynamic-link", 0, 1, false, [this, misc_to_cstr](const SCM* a, size_t nargs) -> SCM {
        std::string fn;
        const char* p = nullptr;
        if (nargs >= 1 && !a[0].is_undefined() && a[0].is_true()) {
            fn = misc_to_cstr(a[0], "dynamic-link", 1);
            p = fn.c_str();
        }
        ScopedDlHandle h(dlopen(p, RTLD_LAZY | RTLD_GLOBAL));
        if (!h) {
            const char* err = dlerror();
            HandleScope hs(heap_);
            Handle h_arg = hs.create(nargs >= 1 ? a[0] : SCM_BOOL_F);
            Handle h_err = hs.create(make_string(err ? err : "dlopen failed"));
            misc_error("dynamic-link", "file: ~S, message: ~S",
                       list2(h_arg, h_err));
        }
        SCM obj = heap_.alloc_scm<DynamicLibObj>(h.get(), fn);
        h.release();
        return obj;
    });
    define_proc("dynamic-object?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_a<DynamicLibObj>(a[0], ObjTag::DynamicLib));
    });
    define_proc("dynamic-unlink", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_a<DynamicLibObj>(a[0], ObjTag::DynamicLib)) wrong_type_arg("dynamic-unlink", 1, a[0], "dynamic-object");
        auto* d = as_obj<DynamicLibObj>(a[0]);
        if (d->handle) { dlclose(d->handle); d->handle = nullptr; }
        return SCM_UNSPECIFIED;
    });

    // i18n (i18n.c)
    define("LC_ALL",      make_integer(LC_ALL));
    define("LC_COLLATE",  make_integer(LC_COLLATE));
    define("LC_CTYPE",    make_integer(LC_CTYPE));
    define("LC_MONETARY", make_integer(LC_MONETARY));
    define("LC_NUMERIC",  make_integer(LC_NUMERIC));
    define("LC_TIME",     make_integer(LC_TIME));
    define_proc("setlocale", 1, 1, false, [this, misc_to_cstr](const SCM* a, size_t nargs) -> SCM {
        int cat = scm_to_c_int_checked(*this, a[0], "setlocale", 1);
        const char* loc = nullptr;
        std::string tmp;
        if (nargs >= 2 && !a[1].is_undefined()) {
            tmp = misc_to_cstr(a[1], "setlocale", 2);
            loc = tmp.c_str();
        }
        const char* r = std::setlocale(cat, loc);
        if (!r) misc_error("setlocale", "invalid locale");
        if (loc != nullptr && (cat == LC_ALL || cat == LC_CTYPE)) {
            refresh_srfi14_locale_charsets();
        }
        return make_string(r);
    });

    // Asyncs (async.c)
    define_proc("async", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_procedure(a[0])) wrong_type_arg("async", 1, a[0], "procedure");
        return heap_.alloc_scm<AsyncObj>(a[0]);
    });
    define_proc("system-async", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_procedure(a[0])) wrong_type_arg("system-async", 1, a[0], "procedure");
        return a[0];
    });
    define_proc("async-mark", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_a<AsyncObj>(a[0], ObjTag::Async)) wrong_type_arg("async-mark", 1, a[0], "async");
        as_obj<AsyncObj>(a[0])->marked = true;
        return SCM_UNSPECIFIED;
    });
    define_proc("system-async-mark", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        bool is_as = is_a<AsyncObj>(a[0], ObjTag::Async);
        if (!is_as && !is_procedure(a[0])) {
            wrong_type_arg("system-async-mark", 1, a[0], "procedure or async");
        }
        SCM target = current_thread_;
        if (nargs >= 2 && !a[1].is_undefined()) {
            if (!is_a<ThreadObj>(a[1], ObjTag::Thread)) {
                wrong_type_arg("system-async-mark", 2, a[1], "thread");
            }
            if (as_obj<ThreadObj>(a[1])->exited) {
                misc_error("system-async-mark", "thread has already exited");
            }
            target = a[1];
        }
        if (is_as) {
            as_obj<AsyncObj>(a[0])->marked = true;
        }
        enqueue_system_async(a[0], target);
        return SCM_UNSPECIFIED;
    });
    define_proc("run-asyncs", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        // Walk the live list pair-by-pair (matching Guile 1.8) so mutations to later cells take effect!
        HandleScope hs(heap_);
        Handle h_orig = hs.create(a[0]);
        Handle h_cur = hs.create(a[0]);
        Handle h_slow = hs.create(a[0]);
        size_t step = 0;
        while (is_pair(h_cur.get())) {
            SCM item = car(h_cur.get());
            if (!is_a<AsyncObj>(item, ObjTag::Async)) {
                wrong_type_arg("run-asyncs", 1, h_orig.get(), "list of asyncs");
            }
            auto* as = as_obj<AsyncObj>(item);
            if (as->marked) {
                as->marked = false;
                call0(as->thunk);
            }
            h_cur.set(cdr(h_cur.get()));
            if (++step > 0 && h_cur.get() == h_slow.get()) {
                wrong_type_arg("run-asyncs", 1, h_orig.get(), "proper list");
            }
            if ((step & 1) == 0 && is_pair(h_slow.get())) {
                h_slow.set(cdr(h_slow.get()));
            }
        }
        if (!h_cur.get().is_null()) {
            wrong_type_arg("run-asyncs", 1, h_orig.get(), "list");
        }
        return SCM_BOOL_T;
    });
    // Note: call-with-blocked-asyncs and call-with-unblocked-asyncs are registered as SpecialSubr in eval.cpp
    // so they participate directly in the Bytecode VM continuation & dynamic-wind chain (call/cc re-entry safe!).
    define_proc("noop", 0, 0, true, [](const SCM* a, size_t nargs) -> SCM {
        SCM lst = nargs > 0 ? a[0] : SCM_EOL;
        return is_pair(lst) ? car(lst) : SCM_BOOL_F;
    });

    // Threads & Mutexes (single-threaded / null-threads compatible core)
    SCM main_thread = heap_.alloc_scm<ThreadObj>();
    heap_.add_permanent(main_thread);
    current_thread_ = main_thread;
    active_threads_.push_back(main_thread);
    define_proc("current-thread", 0, 0, false, [this](const SCM*, size_t) -> SCM { return current_thread_; });
    define_proc("all-threads", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return list_n_rooted(active_threads_.data(), active_threads_.size());
    });
    define_proc("thread?", 1, 0, false, [](const SCM* a, size_t) -> SCM { return SCM::from_bool(is_a<ThreadObj>(a[0], ObjTag::Thread)); });
    define_proc("thread-exited?", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_a<ThreadObj>(a[0], ObjTag::Thread)) wrong_type_arg("thread-exited?", 1, a[0], "thread");
        return SCM::from_bool(as_obj<ThreadObj>(a[0])->exited);
    });
    define_proc("yield", 0, 0, false, [](const SCM*, size_t) -> SCM { return SCM_BOOL_T; });
    define_proc("make-mutex", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        bool rec = false;
        bool ext_unlock = false;
        HandleScope hs(heap_);
        Handle h_lst = hs.create(nargs > 0 ? a[0] : SCM_EOL);
        Handle h_sym_rec = hs.create(make_symbol("recursive"));
        Handle h_sym_ext = hs.create(make_symbol("allow-external-unlock"));
        while (is_pair(h_lst.get())) {
            SCM flag = car(h_lst.get());
            if (flag == h_sym_rec.get()) {
                rec = true;
            } else if (flag == h_sym_ext.get()) {
                ext_unlock = true;
            } else {
                Handle h_flag = hs.create(flag);
                misc_error("make-mutex", "unknown mutex flag: ~S", list1(h_flag));
            }
            h_lst.set(cdr(h_lst.get()));
        }
        return heap_.alloc_scm<MutexObj>(rec, ext_unlock);
    });
    define_proc("make-recursive-mutex", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return heap_.alloc_scm<MutexObj>(true);
    });
    define_proc("mutex?", 1, 0, false, [](const SCM* a, size_t) -> SCM { return SCM::from_bool(is_a<MutexObj>(a[0], ObjTag::Mutex)); });
    define_proc("lock-mutex", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_a<MutexObj>(a[0], ObjTag::Mutex)) wrong_type_arg("lock-mutex", 1, a[0], "mutex");
        bool has_time = (nargs >= 2 && !a[1].is_undefined() && !a[1].is_false());
        int64_t target_sec = 0;
        int64_t target_usec = 0;
        if (has_time) {
            SCM t = a[1];
            if (is_pair(t)) {
                target_sec = scm_to_int64(car(t), "lock-mutex", 2);
                target_usec = scm_to_int64(cdr(t), "lock-mutex", 2);
            } else {
                target_sec = scm_to_int64(t, "lock-mutex", 2);
            }
        }
        HandleScope hs(heap_);
        Handle h_mtx = hs.create(a[0]);
        auto* m = as_obj<MutexObj>(h_mtx.get());
        if (m->locked && !(m->recursive && m->owner == current_thread_)) {
            if (!has_time || m->owner == current_thread_) {
                misc_error("lock-mutex", "mutex already locked by thread");
            }
            if ((g_any_sig_pending || !pending_asyncs.empty()) && async_block_count == 0) {
                deliver_pending_signals();
            }
            m = as_obj<MutexObj>(h_mtx.get());
            if (m->locked && !(m->recursive && m->owner == current_thread_)) {
                struct timeval tv{};
                gettimeofday(&tv, nullptr);
                __int128 diff_us = (static_cast<__int128>(target_sec) - static_cast<__int128>(tv.tv_sec)) * 1000000 +
                                   (static_cast<__int128>(target_usec) - static_cast<__int128>(tv.tv_usec));
                while (true) {
                    gettimeofday(&tv, nullptr);
                    diff_us = (static_cast<__int128>(target_sec) - static_cast<__int128>(tv.tv_sec)) * 1000000 +
                              (static_cast<__int128>(target_usec) - static_cast<__int128>(tv.tv_usec));
                    if (diff_us <= 0) break;
                    constexpr __int128 MAX_SLEEP_SEC = 100000000;
                    __int128 sec128 = diff_us / 1000000;
                    __int128 rem_us = diff_us % 1000000;
                    if (sec128 > MAX_SLEEP_SEC) {
                        sec128 = MAX_SLEEP_SEC;
                        rem_us = 0;
                    }
                    struct timespec ts{};
                    ts.tv_sec = static_cast<time_t>(sec128);
                    ts.tv_nsec = static_cast<long>(rem_us * 1000);
                    struct timespec rem{};
                    if (::nanosleep(&ts, &rem) == 0) {
                        if ((g_any_sig_pending || !pending_asyncs.empty()) && async_block_count == 0) {
                            deliver_pending_signals();
                        }
                        break;
                    }
                    if (errno != EINTR) break;
                    if ((g_any_sig_pending || !pending_asyncs.empty()) && async_block_count == 0) {
                        deliver_pending_signals();
                    }
                    m = as_obj<MutexObj>(h_mtx.get());
                    if (!m->locked || (m->recursive && m->owner == current_thread_)) break;
                }
                m = as_obj<MutexObj>(h_mtx.get());
                if (m->locked && !(m->recursive && m->owner == current_thread_)) {
                    return SCM_BOOL_F;
                }
            }
        }
        m->locked = true; m->level++; m->owner.set(heap_, m, current_thread_);
        return SCM_BOOL_T;
    });
    define_proc("try-mutex", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_a<MutexObj>(a[0], ObjTag::Mutex)) wrong_type_arg("try-mutex", 1, a[0], "mutex");
        auto* m = as_obj<MutexObj>(a[0]);
        if (m->locked && !(m->recursive && m->owner == current_thread_)) return SCM_BOOL_F;
        m->locked = true; m->level++; m->owner.set(heap_, m, current_thread_);
        return SCM_BOOL_T;
    });
    define_proc("unlock-mutex", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_a<MutexObj>(a[0], ObjTag::Mutex)) wrong_type_arg("unlock-mutex", 1, a[0], "mutex");
        auto* m = as_obj<MutexObj>(a[0]);
        if (!m->locked || (!m->allow_external_unlock && m->owner != current_thread_)) {
            misc_error("unlock-mutex", "mutex not locked by current thread");
        }
        if (--m->level <= 0) { m->locked = false; m->level = 0; m->owner.set(heap_, m, SCM_BOOL_F); }
        return SCM_BOOL_T;
    });
    define_proc("mutex-owner", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_a<MutexObj>(a[0], ObjTag::Mutex)) wrong_type_arg("mutex-owner", 1, a[0], "mutex");
        return as_obj<MutexObj>(a[0])->owner;
    });
    define_proc("mutex-level", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_a<MutexObj>(a[0], ObjTag::Mutex)) wrong_type_arg("mutex-level", 1, a[0], "mutex");
        return make_integer(as_obj<MutexObj>(a[0])->level);
    });
    define_proc("mutex-locked?", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_a<MutexObj>(a[0], ObjTag::Mutex)) wrong_type_arg("mutex-locked?", 1, a[0], "mutex");
        return SCM::from_bool(as_obj<MutexObj>(a[0])->locked);
    });
    define_proc("make-condition-variable", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return heap_.alloc_scm<CondVarObj>();
    });
    define_proc("condition-variable?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_a<CondVarObj>(a[0], ObjTag::CondVar));
    });
    define_proc("signal-condition-variable", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_a<CondVarObj>(a[0], ObjTag::CondVar)) wrong_type_arg("signal-condition-variable", 1, a[0], "condition-variable");
        ++as_obj<CondVarObj>(a[0])->signal_epoch;
        return SCM_UNSPECIFIED;
    });
    define_proc("broadcast-condition-variable", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_a<CondVarObj>(a[0], ObjTag::CondVar)) wrong_type_arg("broadcast-condition-variable", 1, a[0], "condition-variable");
        ++as_obj<CondVarObj>(a[0])->signal_epoch;
        return SCM_UNSPECIFIED;
    });
    define_proc("wait-condition-variable", 2, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_a<CondVarObj>(a[0], ObjTag::CondVar)) wrong_type_arg("wait-condition-variable", 1, a[0], "condition-variable");
        if (!is_a<MutexObj>(a[1], ObjTag::Mutex)) wrong_type_arg("wait-condition-variable", 2, a[1], "mutex");
        auto* m = as_obj<MutexObj>(a[1]);
        if (!m->locked || m->owner != current_thread_) {
            misc_error("wait-condition-variable", "mutex not locked by current thread");
        }
        bool has_time = (nargs >= 3 && !a[2].is_undefined() && !a[2].is_false());
        if (!has_time) {
            misc_error("wait-condition-variable", "wait would deadlock without threads");
        }
        int64_t target_sec = 0;
        int64_t target_usec = 0;
        SCM t = a[2];
        if (is_pair(t)) {
            target_sec = scm_to_int64(car(t), "wait-condition-variable", 3);
            target_usec = scm_to_int64(cdr(t), "wait-condition-variable", 3);
        } else {
            target_sec = scm_to_int64(t, "wait-condition-variable", 3);
        }
        // Temporarily release the mutex while waiting so async/signal handlers can acquire it,
        // and always re-lock before returning or unwinding.
        HandleScope hs(heap_);
        Handle h_cv = hs.create(a[0]);
        Handle h_mtx = hs.create(a[1]);
        Handle h_owner = hs.create(m->owner);
        uint64_t start_epoch = as_obj<CondVarObj>(h_cv.get())->signal_epoch;
        int saved_level = m->level;
        m->locked = false;
        m->level = 0;
        m->owner.set(heap_, m, SCM_BOOL_F);
        struct RelockGuard {
            Heap& heap;
            Handle& mtx;
            Handle& owner;
            int level;
            ~RelockGuard() {
                auto* mu = as_obj<MutexObj>(mtx.get());
                if (!mu->locked) {
                    mu->locked = true;
                    mu->level = level;
                    mu->owner.set(heap, mu, owner.get());
                } else if (mu->owner == owner.get() && mu->recursive) {
                    mu->level += level;
                }
                // If another thread/async acquired the mutex during wait, never steal ownership.
            }
        } relock{heap_, h_mtx, h_owner, saved_level};

        if ((g_any_sig_pending || !pending_asyncs.empty()) && async_block_count == 0) {
            deliver_pending_signals();
        }
        if (as_obj<CondVarObj>(h_cv.get())->signal_epoch != start_epoch) {
            return SCM_BOOL_T;
        }
        while (true) {
            struct timeval tv{};
            gettimeofday(&tv, nullptr);
            __int128 diff_us = (static_cast<__int128>(target_sec) - static_cast<__int128>(tv.tv_sec)) * 1000000 +
                               (static_cast<__int128>(target_usec) - static_cast<__int128>(tv.tv_usec));
            if (diff_us <= 0) break;
            constexpr __int128 MAX_SLEEP_SEC = 100000000; // cap to avoid time_t overflow
            __int128 sec128 = diff_us / 1000000;
            __int128 rem_us = diff_us % 1000000;
            if (sec128 > MAX_SLEEP_SEC) {
                sec128 = MAX_SLEEP_SEC;
                rem_us = 0;
            }
            struct timespec ts{};
            ts.tv_sec = static_cast<time_t>(sec128);
            ts.tv_nsec = static_cast<long>(rem_us * 1000);
            struct timespec rem{};
            if (::nanosleep(&ts, &rem) == 0) {
                if ((g_any_sig_pending || !pending_asyncs.empty()) && async_block_count == 0) {
                    deliver_pending_signals();
                }
                if (as_obj<CondVarObj>(h_cv.get())->signal_epoch != start_epoch) {
                    return SCM_BOOL_T;
                }
                break;
            }
            if (errno != EINTR) break;
            if ((g_any_sig_pending || !pending_asyncs.empty()) && async_block_count == 0) {
                deliver_pending_signals();
            }
            if (as_obj<CondVarObj>(h_cv.get())->signal_epoch != start_epoch) {
                return SCM_BOOL_T;
            }
        }
        return SCM_BOOL_F;
    });
    define_proc("call-with-new-thread", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_procedure(a[0])) wrong_type_arg("call-with-new-thread", 1, a[0], "procedure");
        bool has_handler = (nargs >= 2 && !a[1].is_undefined() && !a[1].is_false());
        if (has_handler && !is_procedure(a[1])) wrong_type_arg("call-with-new-thread", 2, a[1], "procedure");
        HandleScope hs(heap_);
        Handle h_thunk = hs.create(a[0]);
        Handle h_handler = hs.create(has_handler ? a[1] : SCM_BOOL_F);
        Handle h_thread = hs.create(heap_.alloc_scm<ThreadObj>());
        Handle h_child_ds = hs.create(make_dynamic_state(current_dyn_state));
        Handle h_res = hs.create(SCM_UNSPECIFIED);
        {
            ThreadExecStateGuard state_guard(
                *this,
                ThreadExecState::make_child(h_thread.get(), h_child_ds.get(),
                                            next_stack_epoch++, bytecode_active_fp()));

            auto report_thread_uncaught = [&](SCM key, SCM args) {
                HandleScope ehs(heap_);
                Handle h_key = ehs.create(key);
                Handle h_args = ehs.create(args);
                SCM errp = current_error_port();
                if (!is_port(errp) || as_obj<PortObj>(errp)->closed) return;
                Handle h_errp = ehs.create(errp);
                try {
                    port_puts(as_obj<PortObj>(h_errp.get()), "In thread:\nERROR: ");
                    SCM ea = h_args.get();
                    if (is_pair(ea) && is_pair(cdr(ea)) && is_pair(cdr(cdr(ea))) &&
                        is_pair(cdr(cdr(cdr(ea)))) && cdr(cdr(cdr(cdr(ea)))).is_null() &&
                        (car(ea).is_false() || is_string(car(ea))) &&
                        is_string(car(cdr(ea)))) {
                        SCM subr = car(ea);
                        SCM msg = car(cdr(ea));
                        SCM margs = car(cdr(cdr(ea)));
                        SCM rest = car(cdr(cdr(cdr(ea))));
                        display_error_impl(SCM_BOOL_F, h_errp.get(), subr, msg, margs, rest);
                    } else {
                        port_puts(as_obj<PortObj>(h_errp.get()), "Throw to key `");
                        write_to_port(h_key.get(), h_errp.get(), true);
                        port_puts(as_obj<PortObj>(h_errp.get()), "' with args `");
                        write_to_port(h_args.get(), h_errp.get(), false);
                        port_puts(as_obj<PortObj>(h_errp.get()), "'.\n");
                    }
                    port_flush(as_obj<PortObj>(h_errp.get()));
                } catch (...) {
                    // Never let an error-reporting failure escape the worker thread barrier.
                }
            };

            struct ThreadExitGuard {
                VM& v;
                Handle& thr;
                Handle& res;
                ~ThreadExitGuard() noexcept {
                    auto* th = as_obj<ThreadObj>(thr.get());
                    th->result.set(v.heap_, th, res.get());
                    th->exited = true;
                    // Purge any undelivered asyncs targeting this exited thread so they never pin it in GC roots
                    SCM exited_thr = thr.get();
                    v.pending_asyncs.erase(
                        std::remove_if(v.pending_asyncs.begin(), v.pending_asyncs.end(),
                                       [exited_thr](const PendingAsync& pa) { return pa.target_thread == exited_thr; }),
                        v.pending_asyncs.end());
                }
            } exit_guard{*this, h_thread, h_res};

            auto unwind_thread_dynwinds = [&](Handle& h_k, Handle& h_a) {
                while (!current_dynwind.is_null()) {
                    SCM before_dw = current_dynwind;
                    try {
                        guard_cpp_exceptions("call-with-new-thread", [&]() {
                            switch_dynwind_pub(SCM_EOL);
                        });
                    } catch (const SchemeThrow& uex) {
                        h_k.set(uex.key);
                        h_a.set(uex.args);
                    } catch (const ContinuationEscape&) {
                        h_k.set(sym_misc_error);
                        h_a.set(SCM_EOL);
                        if (current_dynwind == before_dw) {
                            current_dynwind = is_a<DynWindObj>(before_dw, ObjTag::DynWind)
                                                  ? as_obj<DynWindObj>(before_dw)->parent
                                                  : SCM_EOL;
                        }
                    } catch (...) {
                        h_k.set(sym_misc_error);
                        h_a.set(SCM_EOL);
                        current_dynwind = SCM_EOL;
                        break;
                    }
                    if (current_dynwind == before_dw) {
                        current_dynwind = is_a<DynWindObj>(before_dw, ObjTag::DynWind)
                                              ? as_obj<DynWindObj>(before_dw)->parent
                                              : SCM_EOL;
                    }
                }
            };

            try {
                h_res.set(guard_cpp_exceptions("call-with-new-thread", [&]() -> SCM {
                    SCM r = call0(h_thunk.get());
                    if (async_block_count == 0) check_pending_signals();
                    return r;
                }));
            } catch (const ContinuationEscape& esc) {
                if (esc.target_k_obj.is_false()) {
                    h_res.set(esc.return_val);
                } else {
                    Handle h_ek = hs.create(sym_misc_error);
                    Handle h_ea = hs.create(SCM_EOL);
                    unwind_thread_dynwinds(h_ek, h_ea);
                    report_thread_uncaught(h_ek.get(), h_ea.get());
                    h_res.set(SCM_BOOL_F);
                }
            } catch (const SchemeThrow& ex) {
                Handle h_ex_key = hs.create(ex.key);
                Handle h_ex_args = hs.create(ex.args);
                unwind_thread_dynwinds(h_ex_key, h_ex_args);
                if (has_handler) {
                    try {
                        h_res.set(guard_cpp_exceptions("call-with-new-thread", [&]() -> SCM {
                            ScmRootVec hargs(heap_);
                            hargs.push_back(h_ex_key.get());
                            SCM cur = h_ex_args.get();
                            while (is_pair(cur)) { hargs.push_back(car(cur)); cur = cdr(cur); }
                            return apply(h_handler.get(), hargs.data(), hargs.size());
                        }));
                    } catch (const ContinuationEscape& esc2) {
                        if (esc2.target_k_obj.is_false()) {
                            h_res.set(esc2.return_val);
                        } else {
                            Handle h_ek2 = hs.create(sym_misc_error);
                            Handle h_ea2 = hs.create(SCM_EOL);
                            unwind_thread_dynwinds(h_ek2, h_ea2);
                            report_thread_uncaught(h_ek2.get(), h_ea2.get());
                            h_res.set(SCM_BOOL_F);
                        }
                    } catch (const SchemeThrow& ex2) {
                        Handle h_k2 = hs.create(ex2.key);
                        Handle h_a2 = hs.create(ex2.args);
                        unwind_thread_dynwinds(h_k2, h_a2);
                        report_thread_uncaught(h_k2.get(), h_a2.get());
                        h_res.set(SCM_BOOL_F);
                    }
                } else {
                    report_thread_uncaught(h_ex_key.get(), h_ex_args.get());
                    h_res.set(SCM_BOOL_F);
                }
            }
        }
        // After restoring caller's thread state, deliver any signals/asyncs queued for the caller thread!
        check_pending_signals();
        return h_thread.get();
    });
    define_proc("join-thread", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_a<ThreadObj>(a[0], ObjTag::Thread)) wrong_type_arg("join-thread", 1, a[0], "thread");
        HandleScope hs(heap_);
        Handle h_thr = hs.create(a[0]);
        if (h_thr.get() == current_thread_) misc_error("join-thread", "cannot join current thread");
        if (!as_obj<ThreadObj>(h_thr.get())->exited) {
            misc_error("join-thread", "cannot join active thread (deadlock)");
        }
        if ((g_any_sig_pending || !pending_asyncs.empty()) && async_block_count == 0) {
            deliver_pending_signals();
        }
        return as_obj<ThreadObj>(h_thr.get())->result;
    });

    // Misc Guile 1.8 helpers used by boot-9 / scripts
    define_proc("unmemoize", 1, 0, false, [](const SCM* a, size_t) -> SCM { return a[0]; });
    define_proc("memoized?", 1, 0, false, [](const SCM*, size_t) -> SCM { return SCM_BOOL_F; });
    define_proc("local-ref", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        // Used in boot-9.scm macroexpand-1: (local-ref (list sym))
        SCM sym = is_pair(a[0]) ? car(a[0]) : a[0];
        SCM var = lookup_sym(sym);
        if (is_variable(var) && !as_obj<VariableObj>(var)->value.is_undefined()) {
            return as_obj<VariableObj>(var)->value;
        }
        return SCM_BOOL_F;
    });
    define_proc("c-registered-modules", 0, 0, false, [](const SCM*, size_t) -> SCM { return SCM_EOL; });
    define_proc("c-clear-registered-modules", 0, 0, false, [](const SCM*, size_t) -> SCM { return SCM_UNSPECIFIED; });
    define_proc("builtin-bindings", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return pre_modules_obarray;
    });

    // Attach standard Guile 1.8.8 procedure docstrings
    auto add_doc = [this](const char* name, const char* doc) {
        SCM var = lookup(name);
        if (is_variable(var) && !as_obj<VariableObj>(var)->value.is_undefined()) {
            SCM proc = as_obj<VariableObj>(var)->value;
            if (is_procedure(proc)) {
                HandleScope hs(heap_);
                Handle h_proc = hs.create(proc);
                Handle h_doc = hs.create(make_string(doc));
                set_procedure_property(h_proc, RootedScm::from_rooted(sym_documentation), h_doc);
            }
        }
    };
    add_doc("bit-extract", "Return the integer composed of the START (inclusive) through END (exclusive) bits of N.");
    add_doc("make-guardian", "Create a new guardian procedure.");
    add_doc("symbol?", "Return #t if OBJ is a symbol, otherwise return #f.");
    add_doc("gensym", "Create a new symbol with a name constructed from a prefix and a counter value.");
    add_doc("hash", "Return a hash value for OBJ in the range [0, SIZE).");
    add_doc("hashv", "Return a hash value for OBJ using eqv? in the range [0, SIZE).");
    add_doc("hashq", "Return a hash value for OBJ using eq? in the range [0, SIZE).");
    add_doc("hashx-remove!", "Remove the entry for KEY from TABLE using HASH and ASSOC.");
    add_doc("list", "Return a list containing the arguments.");
    add_doc("make-list", "Create a list containing N elements, optionally initialized to INIT.");
    add_doc("cons*", "Like list, but the last argument provides the tail of the constructed list.");
    add_doc("append!", "Destructively append lists.");
    add_doc("list-ref", "Return the K-th element from LIST.");
    add_doc("list-set!", "Set the K-th element of LIST to VAL.");
    add_doc("list-cdr-set!", "Set the K-th cdr of LIST to VAL.");
    add_doc("1+", "Return N + 1.");
    add_doc("1-", "Return N - 1.");
    add_doc("ash", "Return N arithmetically shifted left by CNT bits.");
    add_doc("exact?", "Return #t if X is an exact number.");
    add_doc("inexact?", "Return #t if X is an inexact number.");
    add_doc("exp", "Return e raised to the power Z.");
    add_doc("log", "Return the natural logarithm of Z.");
    add_doc("log10", "Return the base-10 logarithm of Z.");
    add_doc("sqrt", "Return the square root of Z.");
    add_doc("odd?", "Return #t if N is odd.");
    add_doc("even?", "Return #t if N is even.");
    add_doc("inf?", "Return #t if X is positive or negative infinity.");
    add_doc("nan?", "Return #t if X is NaN.");
    add_doc("abs", "Return the absolute value of X.");
    add_doc("number->string", "Convert number N to a string in optional RADIX.");
    add_doc("string->number", "Parse string S as a number in optional RADIX.");
    add_doc("number?", "Return #t if X is a number.");
    add_doc("complex?", "Return #t if X is a complex number.");
    add_doc("real?", "Return #t if X is a real number.");
    add_doc("rational?", "Return #t if X is a rational number.");
    add_doc("integer?", "Return #t if X is an integer.");
    add_doc("equal?", "Return #t if X and Y are recursively equal.");

    define_proc("object-address", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return make_uinteger(a[0].bits);
    });

    define_proc("%subr-source-location", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_subr(a[0])) return SCM_BOOL_F;
        auto* sb = as_obj<SubrObj>(a[0]);
        if (!sb->source_file || sb->source_file[0] == '\0') return SCM_BOOL_F;
        HandleScope hs(heap_);
        Handle h_file = hs.create(make_string(sb->source_file));
        uint32_t line0 = sb->source_line > 0 ? (sb->source_line - 1u) : 0u;
        uint32_t col0 = sb->source_col > 0 ? (sb->source_col - 1u) : 0u;
        return list3(h_file, imm_fixnum(static_cast<int64_t>(line0)), imm_fixnum(static_cast<int64_t>(col0)));
    });

    define_proc("%builtin-source-locations", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_acc = hs.create(SCM_EOL);
        Handle h_name = hs.create(SCM_BOOL_F);
        Handle h_file = hs.create(SCM_BOOL_F);
        Handle h_entry = hs.create(SCM_BOOL_F);
        for (const auto& kv : builtin_source_locs_) {
            const auto& loc = kv.second;
            if (!loc.file || loc.file[0] == '\0') continue;
            h_name.set(make_string(kv.first));
            h_file.set(make_string(loc.file));
            uint32_t line0 = loc.line > 0 ? (loc.line - 1u) : 0u;
            uint32_t col0 = loc.col > 0 ? (loc.col - 1u) : 0u;
            h_entry.set(list4(h_name, h_file, imm_fixnum(static_cast<int64_t>(line0)), imm_fixnum(static_cast<int64_t>(col0))));
            h_acc.set(cons(h_entry, h_acc));
        }
        return h_acc.get();
    });
}

} // namespace guile
