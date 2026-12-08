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
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/utsname.h>
#include <sys/select.h>
#include <signal.h>
#include <pwd.h>
#include <grp.h>
#include <utime.h>
#include <dirent.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <climits>
#include <limits>

extern char** environ;

namespace guile {

// Async-signal-safe signal delivery state with explicit per-signal VM ownership
volatile sig_atomic_t g_any_sig_pending = 0;
static_assert(VM::MAX_SIGNALS <= 128, "Signal bitmask assumes MAX_SIGNALS <= 128");
static std::atomic<uint64_t> g_sig_mask_lo{0};
static std::atomic<uint64_t> g_sig_mask_hi{0};
static VM* g_sig_owner[VM::MAX_SIGNALS]{};
static bool g_sig_resethand[VM::MAX_SIGNALS]{};
static struct sigaction g_process_sig_orig[VM::MAX_SIGNALS]{};
static bool g_process_sig_saved[VM::MAX_SIGNALS]{};

static inline void clear_sig_pending_bit(size_t s) noexcept {
    if (s < 64) g_sig_mask_lo.fetch_and(~(1ULL << s), std::memory_order_relaxed);
    else if (s < 128) g_sig_mask_hi.fetch_and(~(1ULL << (s - 64)), std::memory_order_relaxed);
}

static inline void recompute_any_sig_pending(bool has_pending_asyncs) noexcept {
    // Store 0 BEFORE loading atomic bitmasks with a seq_cst signal fence:
    // - Signal arriving before the store is guaranteed visible in g_sig_mask_{lo,hi}.
    // - Signal arriving after the store writes g_any_sig_pending = 1 itself.
    // Zero lost-wakeup window!
    g_any_sig_pending = 0;
    std::atomic_signal_fence(std::memory_order_seq_cst);
    if (has_pending_asyncs ||
        g_sig_mask_lo.load(std::memory_order_relaxed) != 0 ||
        g_sig_mask_hi.load(std::memory_order_relaxed) != 0) {
        g_any_sig_pending = 1;
    }
}

static void guile_cpp_signal_handler(int signo) {
    if (signo > 0 && static_cast<size_t>(signo) < VM::MAX_SIGNALS) {
        size_t s = static_cast<size_t>(signo);
        if (s < 64) g_sig_mask_lo.fetch_or(1ULL << s, std::memory_order_relaxed);
        else g_sig_mask_hi.fetch_or(1ULL << (s - 64), std::memory_order_relaxed);
        std::atomic_signal_fence(std::memory_order_release);
        g_any_sig_pending = 1;
    }
}

void VM::restore_all_signals(bool clear_all_asyncs) noexcept {
    // Only modify OS signal dispositions owned by THIS VM instance!
    // Destroying an uninitialized VM or a non-owner VM never disturbs another live VM's handlers.
    bool touched_any = false;
    for (size_t s = 1; s < MAX_SIGNALS; ++s) {
        if (g_sig_owner[s] == this) {
            touched_any = true;
            g_sig_resethand[s] = false;
            if (VM* fallback = find_live_sig_owner(s, this)) {
                // Another simultaneously live VM still has a Scheme handler for signal `s`:
                // transfer ownership and ensure the OS trampoline is installed for it.
                g_sig_owner[s] = fallback;
                struct sigaction sa{};
                sa.sa_handler = guile_cpp_signal_handler;
                sigemptyset(&sa.sa_mask);
                sa.sa_flags = 0;
                ::sigaction(static_cast<int>(s), &sa, nullptr);
            } else {
                clear_sig_pending_bit(s);
                g_sig_owner[s] = nullptr;
                if (g_process_sig_saved[s]) {
                    ::sigaction(static_cast<int>(s), &g_process_sig_orig[s], nullptr);
                    g_process_sig_saved[s] = false;
                }
            }
        }
    }
    sig_handlers.clear();
    sig_handler_threads.clear();
    active_sig_handler_count = 0;
    if (clear_all_asyncs) {
        pending_asyncs.clear();
        active_async_batches.clear();
    }
    if (touched_any || !pending_asyncs.empty()) {
        recompute_any_sig_pending(!pending_asyncs.empty());
    }
    // When called from Scheme `(restore-signals)` (clear_all_asyncs == false),
    // already-materialized signal handlers and unrelated pending system-async
    // callbacks remain queued (matching GNU Guile 1.8).
}

void VM::materialize_pending_signals() {
    if (!initialized_ || !g_any_sig_pending) return;
    uint64_t lo = g_sig_mask_lo.load(std::memory_order_acquire);
    uint64_t hi = g_sig_mask_hi.load(std::memory_order_acquire);
    for (size_t s = 1; s < MAX_SIGNALS; ++s) {
        bool is_set = (s < 64) ? ((lo & (1ULL << s)) != 0) : ((hi & (1ULL << (s - 64))) != 0);
        if (!is_set) continue;
        if (g_sig_owner[s] != this) {
            if (g_sig_owner[s] == nullptr) clear_sig_pending_bit(s);
            continue;
        }
        clear_sig_pending_bit(s);
        if (s < sig_handlers.size() && is_procedure(sig_handlers[s])) {
            SCM sig_scm = make_integer(static_cast<int64_t>(s));
            uint64_t gen = sig_handler_gen[s];
            bool already_queued = false;
            for (const auto& pa : pending_asyncs) {
                if (pa.has_arg && pa.arg == sig_scm && pa.sig_gen == gen) {
                    already_queued = true;
                    break;
                }
            }
            if (!already_queued) {
                SCM target_thr = (s < sig_handler_threads.size()) ? sig_handler_threads[s] : SCM_BOOL_F;
                pending_asyncs.push_back({sig_handlers[s], sig_scm, true, gen, target_thr});
            }
            if (g_sig_resethand[s]) {
                // SA_RESETHAND reset OS disposition to SIG_DFL on delivery: clean up VM handler state!
                g_sig_resethand[s] = false;
                g_sig_owner[s] = nullptr;
                g_process_sig_saved[s] = false;
                sig_handlers[s] = SCM_BOOL_F;
                if (s < sig_handler_threads.size()) sig_handler_threads[s] = SCM_BOOL_F;
                if (active_sig_handler_count > 0) --active_sig_handler_count;
            }
        }
    }
    recompute_any_sig_pending(!pending_asyncs.empty());
}

void VM::enqueue_system_async_deferred(SCM proc_or_async) noexcept {
    try {
        if (is_a<AsyncObj>(proc_or_async, ObjTag::Async)) {
            for (const auto& pa : pending_asyncs) {
                if (!pa.has_arg && pa.proc == proc_or_async) {
                    g_any_sig_pending = 1;
                    return;
                }
            }
        }
        pending_asyncs.push_back({proc_or_async, SCM_UNSPECIFIED, false, 0});
        g_any_sig_pending = 1;
    } catch (...) {}
}

void VM::enqueue_system_async(SCM proc_or_async, SCM target_thread) {
    if (is_a<AsyncObj>(proc_or_async, ObjTag::Async)) {
        for (const auto& pa : pending_asyncs) {
            if (!pa.has_arg && pa.proc == proc_or_async && pa.target_thread == target_thread) {
                g_any_sig_pending = 1;
                check_pending_signals();
                return;
            }
        }
    }
    pending_asyncs.push_back({proc_or_async, SCM_UNSPECIFIED, false, 0, target_thread});
    g_any_sig_pending = 1;
    check_pending_signals();
}

void VM::deliver_pending_signals() {
    if (!initialized_ || async_block_count > 0) return;
    while (async_block_count == 0) {
        if (g_any_sig_pending) {
            materialize_pending_signals();
        }
        if (pending_asyncs.empty()) break;
        // Partition `pending_asyncs`: steal only entries targeting `current_thread_`
        // (or untargeted SCM_BOOL_F), keeping other threads' asyncs queued for them!
        std::deque<PendingAsync> runnable;
        std::deque<PendingAsync> remaining;
        for (auto& pa : pending_asyncs) {
            if (pa.target_thread.is_false() || pa.target_thread == current_thread_) {
                runnable.push_back(pa);
            } else {
                remaining.push_back(pa);
            }
        }
        if (runnable.empty()) {
            recompute_any_sig_pending(!pending_asyncs.empty());
            break;
        }
        // Reserve capacity BEFORE swapping pending_asyncs so emplace_back() cannot throw after stealing!
        reserve_one_more(active_async_batches);
        pending_asyncs.swap(remaining);
        // Move runnable FIFO batch into GC-rooted `active_async_batches` so:
        // 1. Queued callbacks execute strictly in FIFO order (`first` finishes before `second`),
        // 2. Any newly queued async inside a callback lands in `pending_asyncs` and can
        //    deliver inside that callback's dynamic extent (e.g. `async-nested-catch`),
        // 3. If asyncs become blocked mid-batch (normal exit), re-prepend any unrun tail;
        //    if a callback throws or escapes, drop the remaining batch (matching Guile 1.8.8
        //    scm_i_async_click, verified by async-batch-throw.scm).
        active_async_batches.emplace_back();
        active_async_batches.back().swap(runnable);
        struct BatchGuard {
            VM* vm_ptr;
            int uncaught;
            ~BatchGuard() {
                try {
                    auto& b = vm_ptr->active_async_batches.back();
                    if (std::uncaught_exceptions() == uncaught) {
                        while (!b.empty()) {
                            vm_ptr->pending_asyncs.push_front(b.back());
                            b.pop_back();
                        }
                    }
                    if (!vm_ptr->pending_asyncs.empty()) {
                        g_any_sig_pending = 1;
                    }
                } catch (...) {}
                vm_ptr->active_async_batches.pop_back();
            }
        } guard{this, std::uncaught_exceptions()};

        while (!active_async_batches.back().empty() && async_block_count == 0) {
            PendingAsync pa = active_async_batches.back().front();
            active_async_batches.back().pop_front();
            HandleScope hs(heap_);
            Handle h_proc = hs.create(pa.proc);
            Handle h_arg = hs.create(pa.arg);
            if (pa.has_arg) {
                call1(h_proc.get(), h_arg.get());
            } else if (is_a<AsyncObj>(h_proc.get(), ObjTag::Async)) {
                auto* as = as_obj<AsyncObj>(h_proc.get());
                if (as->marked) {
                    as->marked = false;
                    Handle h_thunk = hs.create(as->thunk);
                    call0(h_thunk.get());
                }
            } else if (is_procedure(h_proc.get())) {
                call0(h_proc.get());
            }
        }
    }
}

static inline bool port_has_buffered_input(const PortObj* pt) noexcept {
    return !pt->unread_buf.empty() || pt->read_pos < pt->read_buf.size();
}

static std::string posix_to_cstr(SCM x, const char* subr, int pos) {
    return scm_to_cstr_no_nul(vm(), x, subr, pos);
}

static int posix_to_int(SCM x, const char* subr, int pos) {
    return scm_to_c_int_checked(vm(), x, subr, pos);
}

static unsigned int posix_to_uint(SCM x, const char* subr, int pos) {
    uint64_t v = scm_to_uint64(x, subr, pos);
    if (v > UINT_MAX) vm().out_of_range(subr, x);
    return static_cast<unsigned int>(v);
}

static mode_t posix_to_mode(SCM x, const char* subr, int pos) {
    uint64_t v = scm_to_uint64(x, subr, pos);
    if (v > static_cast<uint64_t>(std::numeric_limits<mode_t>::max())) vm().out_of_range(subr, x);
    return static_cast<mode_t>(v);
}

static pid_t posix_to_pid(SCM x, const char* subr, int pos) {
    int64_t v = scm_to_int64(x, subr, pos);
    if (v < static_cast<int64_t>(std::numeric_limits<pid_t>::min()) ||
        v > static_cast<int64_t>(std::numeric_limits<pid_t>::max())) {
        vm().out_of_range(subr, x);
    }
    return static_cast<pid_t>(v);
}

static uint32_t posix_to_chown_id(SCM x, const char* subr, int pos) {
    int64_t v = scm_to_int64(x, subr, pos);
    if (v == -1) return static_cast<uint32_t>(-1);
    if (v < 0 || v > static_cast<int64_t>(UINT32_MAX)) vm().out_of_range(subr, x);
    return static_cast<uint32_t>(v);
}

static uint32_t posix_to_id(SCM x, const char* subr, int pos) {
    uint64_t v = scm_to_uint64(x, subr, pos);
    if (v > UINT32_MAX) vm().out_of_range(subr, x);
    return static_cast<uint32_t>(v);
}

static int posix_port_fd(SCM x, const char* subr, int pos) {
    auto* pt = as_obj<PortObj>(x);
    int fd = pt->fd;
    if (pt->closed || fd < 0) vm().wrong_type_arg(subr, pos, x, "open file port");
    return fd;
}

static SCM stat_to_vector(const struct stat& st) {
    // Guile 1.8.8 stat vector has 15 elements:
    // 0:dev 1:ino 2:mode 3:nlink 4:uid 5:gid 6:rdev 7:size 8:atime 9:mtime 10:ctime 11:blksize 12:blocks 13:type 14:perms
    auto& vref = vm();
    HandleScope hs(vref.heap());
    auto* v = vref.heap().alloc<VectorObj>(15, SCM::from_fixnum(0));
    Handle h_v = hs.create(SCM::from_obj(v));
    auto set_v = [&](size_t idx, SCM val) {
        v->elts.set(vref.heap(), v, idx, val);
    };
    set_v(0, vref.make_integer(static_cast<int64_t>(st.st_dev)));
    set_v(1, vref.make_uinteger(static_cast<uint64_t>(st.st_ino)));
    set_v(2, vref.make_integer(static_cast<int64_t>(st.st_mode)));
    set_v(3, vref.make_integer(static_cast<int64_t>(st.st_nlink)));
    set_v(4, vref.make_integer(static_cast<int64_t>(st.st_uid)));
    set_v(5, vref.make_integer(static_cast<int64_t>(st.st_gid)));
    set_v(6, vref.make_integer(static_cast<int64_t>(st.st_rdev)));
    set_v(7, vref.make_integer(static_cast<int64_t>(st.st_size)));
    set_v(8, vref.make_integer(static_cast<int64_t>(st.st_atime)));
    set_v(9, vref.make_integer(static_cast<int64_t>(st.st_mtime)));
    set_v(10, vref.make_integer(static_cast<int64_t>(st.st_ctime)));
    set_v(11, vref.make_integer(static_cast<int64_t>(st.st_blksize)));
    set_v(12, vref.make_integer(static_cast<int64_t>(st.st_blocks)));
    const char* tname = "unknown";
    if (S_ISREG(st.st_mode))       tname = "regular";
    else if (S_ISDIR(st.st_mode))  tname = "directory";
    else if (S_ISLNK(st.st_mode))  tname = "symlink";
    else if (S_ISBLK(st.st_mode))  tname = "block-special";
    else if (S_ISCHR(st.st_mode))  tname = "char-special";
    else if (S_ISFIFO(st.st_mode)) tname = "fifo";
    else if (S_ISSOCK(st.st_mode)) tname = "socket";
    set_v(13, vref.make_symbol(tname));
    set_v(14, vref.make_integer(static_cast<int64_t>(st.st_mode & 07777)));
    return h_v.get();
}

void VM::init_posix() {
    // ========================================================================
    // Filesystem (filesys.c)
    // ========================================================================
    define_proc("stat", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        SCM arg0 = a[0];
        struct stat st{};
        if (is_string(arg0)) {
            std::string p = posix_to_cstr(arg0, "stat", 1);
            if (::stat(p.c_str(), &st) != 0) syserror("stat", errno, p);
        } else if (is_port(arg0)) {
            HandleScope hs(heap_);
            Handle h_port = hs.create(arg0);
            (void)posix_port_fd(h_port.get(), "stat", 1);
            auto* pt = as_obj<PortObj>(h_port.get());
            if (pt->is_output) port_flush(pt);
            int fd = posix_port_fd(h_port.get(), "stat", 1);
            if (::fstat(fd, &st) != 0) syserror("stat", errno);
        } else {
            int fd = posix_to_int(arg0, "stat", 1);
            if (::fstat(fd, &st) != 0) syserror("stat", errno);
        }
        return stat_to_vector(st);
    });
    define_proc("lstat", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string p = posix_to_cstr(a[0], "lstat", 1);
        struct stat st{};
        if (::lstat(p.c_str(), &st) != 0) syserror("lstat", errno, p);
        return stat_to_vector(st);
    });
    auto check_stat_vec = [this](SCM v, const char* name) -> VectorObj* {
        if (!is_vector(v) || as_obj<VectorObj>(v)->elts.size() < 13) {
            wrong_type_arg(name, 1, v, "stat object");
        }
        return as_obj<VectorObj>(v);
    };
    define_proc("stat:dev",     1, 0, false, [check_stat_vec](const SCM* a, size_t) -> SCM { return check_stat_vec(a[0], "stat:dev")->elts[0]; });
    define_proc("stat:ino",     1, 0, false, [check_stat_vec](const SCM* a, size_t) -> SCM { return check_stat_vec(a[0], "stat:ino")->elts[1]; });
    define_proc("stat:mode",    1, 0, false, [check_stat_vec](const SCM* a, size_t) -> SCM { return check_stat_vec(a[0], "stat:mode")->elts[2]; });
    define_proc("stat:nlink",   1, 0, false, [check_stat_vec](const SCM* a, size_t) -> SCM { return check_stat_vec(a[0], "stat:nlink")->elts[3]; });
    define_proc("stat:uid",     1, 0, false, [check_stat_vec](const SCM* a, size_t) -> SCM { return check_stat_vec(a[0], "stat:uid")->elts[4]; });
    define_proc("stat:gid",     1, 0, false, [check_stat_vec](const SCM* a, size_t) -> SCM { return check_stat_vec(a[0], "stat:gid")->elts[5]; });
    define_proc("stat:rdev",    1, 0, false, [check_stat_vec](const SCM* a, size_t) -> SCM { return check_stat_vec(a[0], "stat:rdev")->elts[6]; });
    define_proc("stat:size",    1, 0, false, [check_stat_vec](const SCM* a, size_t) -> SCM { return check_stat_vec(a[0], "stat:size")->elts[7]; });
    define_proc("stat:atime",   1, 0, false, [check_stat_vec](const SCM* a, size_t) -> SCM { return check_stat_vec(a[0], "stat:atime")->elts[8]; });
    define_proc("stat:mtime",   1, 0, false, [check_stat_vec](const SCM* a, size_t) -> SCM { return check_stat_vec(a[0], "stat:mtime")->elts[9]; });
    define_proc("stat:ctime",   1, 0, false, [check_stat_vec](const SCM* a, size_t) -> SCM { return check_stat_vec(a[0], "stat:ctime")->elts[10]; });
    define_proc("stat:blksize", 1, 0, false, [check_stat_vec](const SCM* a, size_t) -> SCM { return check_stat_vec(a[0], "stat:blksize")->elts[11]; });
    define_proc("stat:blocks",  1, 0, false, [check_stat_vec](const SCM* a, size_t) -> SCM { return check_stat_vec(a[0], "stat:blocks")->elts[12]; });
    define_proc("stat:type",    1, 0, false, [this, check_stat_vec](const SCM* a, size_t) -> SCM {
        mode_t m = posix_to_mode(check_stat_vec(a[0], "stat:type")->elts[2], "stat:type", 1);
        if (S_ISREG(m))  return make_symbol("regular");
        if (S_ISDIR(m))  return make_symbol("directory");
        if (S_ISLNK(m))  return make_symbol("symlink");
        if (S_ISBLK(m))  return make_symbol("block-special");
        if (S_ISCHR(m))  return make_symbol("char-special");
        if (S_ISFIFO(m)) return make_symbol("fifo");
        if (S_ISSOCK(m)) return make_symbol("socket");
        return make_symbol("unknown");
    });
    define_proc("stat:perms", 1, 0, false, [this, check_stat_vec](const SCM* a, size_t) -> SCM {
        int64_t m = scm_to_int64(check_stat_vec(a[0], "stat:perms")->elts[2], "stat:perms", 1);
        return make_integer(m & 07777);
    });

    define_proc("chmod", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_string(a[0])) {
            std::string p = posix_to_cstr(a[0], "chmod", 1);
            mode_t m = posix_to_mode(a[1], "chmod", 2);
            if (::chmod(p.c_str(), m) != 0) syserror("chmod", errno, p);
        } else if (is_port(a[0])) {
            int fd = posix_port_fd(a[0], "chmod", 1);
            mode_t m = posix_to_mode(a[1], "chmod", 2);
            if (::fchmod(fd, m) != 0) syserror("chmod", errno);
        } else {
            int fd = posix_to_int(a[0], "chmod", 1);
            mode_t m = posix_to_mode(a[1], "chmod", 2);
            if (::fchmod(fd, m) != 0) syserror("chmod", errno);
        }
        return SCM_UNSPECIFIED;
    });
    define_proc("chown", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_string(a[0])) {
            std::string p = posix_to_cstr(a[0], "chown", 1);
            uid_t u = static_cast<uid_t>(posix_to_chown_id(a[1], "chown", 2));
            gid_t g = static_cast<gid_t>(posix_to_chown_id(a[2], "chown", 3));
            if (::chown(p.c_str(), u, g) != 0) syserror("chown", errno, p);
        } else {
            int fd = is_port(a[0]) ? posix_port_fd(a[0], "chown", 1) : posix_to_int(a[0], "chown", 1);
            uid_t u = static_cast<uid_t>(posix_to_chown_id(a[1], "chown", 2));
            gid_t g = static_cast<gid_t>(posix_to_chown_id(a[2], "chown", 3));
            if (::fchown(fd, u, g) != 0) syserror("chown", errno);
        }
        return SCM_UNSPECIFIED;
    });
    define_proc("umask", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (nargs >= 1 && !a[0].is_undefined()) {
            mode_t m = posix_to_mode(a[0], "umask", 1);
            return make_integer(::umask(m));
        }
        mode_t old = ::umask(0);
        ::umask(old);
        return make_integer(old);
    });
    define_proc("mkdir", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        std::string p = posix_to_cstr(a[0], "mkdir", 1);
        mode_t m = (nargs >= 2 && !a[1].is_undefined()) ? posix_to_mode(a[1], "mkdir", 2) : 0777;
        if (::mkdir(p.c_str(), m) != 0) syserror("mkdir", errno, p);
        return SCM_UNSPECIFIED;
    });
    define_proc("rmdir", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string p = posix_to_cstr(a[0], "rmdir", 1);
        if (::rmdir(p.c_str()) != 0) syserror("rmdir", errno, p);
        return SCM_UNSPECIFIED;
    });
    define_proc("rename-file", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string p1 = posix_to_cstr(a[0], "rename-file", 1);
        std::string p2 = posix_to_cstr(a[1], "rename-file", 2);
        if (::rename(p1.c_str(), p2.c_str()) != 0) syserror("rename-file", errno, p1);
        return SCM_UNSPECIFIED;
    });
    define_proc("delete-file", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string p = posix_to_cstr(a[0], "delete-file", 1);
        if (::unlink(p.c_str()) != 0) syserror("delete-file", errno, p);
        return SCM_UNSPECIFIED;
    });
    define_proc("link", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string p1 = posix_to_cstr(a[0], "link", 1);
        std::string p2 = posix_to_cstr(a[1], "link", 2);
        if (::link(p1.c_str(), p2.c_str()) != 0) syserror("link", errno, p1);
        return SCM_UNSPECIFIED;
    });
    define_proc("symlink", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string p1 = posix_to_cstr(a[0], "symlink", 1);
        std::string p2 = posix_to_cstr(a[1], "symlink", 2);
        if (::symlink(p1.c_str(), p2.c_str()) != 0) syserror("symlink", errno, p1);
        return SCM_UNSPECIFIED;
    });
    define_proc("readlink", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string p = posix_to_cstr(a[0], "readlink", 1);
        std::vector<char> buf(PATH_MAX);
        while (true) {
            ssize_t n = ::readlink(p.c_str(), buf.data(), buf.size());
            if (n < 0) syserror("readlink", errno, p);
            if (static_cast<size_t>(n) < buf.size()) {
                return make_string(std::string_view(buf.data(), static_cast<size_t>(n)));
            }
            if (buf.size() >= (1u << 20)) syserror("readlink", ENAMETOOLONG, p);
            buf.resize(buf.size() * 2);
        }
    });
    define_proc("copy-file", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string src = posix_to_cstr(a[0], "copy-file", 1);
        std::string dst = posix_to_cstr(a[1], "copy-file", 2);
        ScopedFd in(retry_eintr([&]() { return ::open(src.c_str(), O_RDONLY); },
                                [&]() { check_pending_signals(); }));
        if (!in) syserror("copy-file", errno, src);
        struct stat st{};
        if (::fstat(in.get(), &st) != 0) syserror("copy-file", errno, src);
        if (S_ISDIR(st.st_mode)) syserror("copy-file", EISDIR, src);
        ScopedFd out(retry_eintr([&]() { return ::open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 0777); },
                                 [&]() { check_pending_signals(); }));
        if (!out) syserror("copy-file", errno, dst);
        char buf[8192];
        ssize_t n;
        while (true) {
            n = ::read(in.get(), buf, sizeof(buf));
            if (n < 0) {
                if (errno == EINTR) { check_pending_signals(); continue; }
                syserror("copy-file", errno, src);
            }
            if (n == 0) break;
            size_t off = 0;
            while (off < static_cast<size_t>(n)) {
                ssize_t w = ::write(out.get(), buf + off, static_cast<size_t>(n) - off);
                if (w < 0) {
                    if (errno == EINTR) { check_pending_signals(); continue; }
                    syserror("copy-file", errno, dst);
                }
                if (w == 0) syserror("copy-file", EIO, dst);
                off += static_cast<size_t>(w);
            }
        }
        in.close_checked();
        if (out.close_checked() != 0) syserror("copy-file", errno, dst);
        return SCM_UNSPECIFIED;
    });
    define_proc("getcwd", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        std::vector<char> buf(PATH_MAX);
        while (true) {
            if (::getcwd(buf.data(), buf.size())) return make_string(buf.data());
            if (errno != ERANGE || buf.size() >= (1u << 20)) syserror("getcwd", errno);
            buf.resize(buf.size() * 2);
        }
    });
    define_proc("chdir", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string p = posix_to_cstr(a[0], "chdir", 1);
        if (::chdir(p.c_str()) != 0) syserror("chdir", errno, p);
        return SCM_UNSPECIFIED;
    });
    define_proc("access?", 2, 0, false, [](const SCM* a, size_t) -> SCM {
        std::string p = posix_to_cstr(a[0], "access?", 1);
        int mode = posix_to_int(a[1], "access?", 2);
        return SCM::from_bool(::access(p.c_str(), mode) == 0);
    });
    define_proc("utime", 1, 2, false, [this](const SCM* a, size_t nargs) -> SCM {
        std::string p = posix_to_cstr(a[0], "utime", 1);
        if (nargs < 2 || a[1].is_undefined()) {
            if (::utime(p.c_str(), nullptr) != 0) syserror("utime", errno, p);
        } else {
            struct utimbuf ub{};
            ub.actime = static_cast<time_t>(scm_to_int64(a[1], "utime", 2));
            ub.modtime = (nargs >= 3 && !a[2].is_undefined())
                         ? static_cast<time_t>(scm_to_int64(a[2], "utime", 3))
                         : ::time(nullptr);
            if (::utime(p.c_str(), &ub) != 0) syserror("utime", errno, p);
        }
        return SCM_UNSPECIFIED;
    });
    define_proc("mkstemp!", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string tmpl = posix_to_cstr(a[0], "mkstemp!", 1);
        auto* so = as_obj<StringObj>(a[0]);
        if (so->is_read_only()) {
            HandleScope hs(heap_);
            Handle h_s = hs.create(a[0]);
            misc_error("mkstemp!", "string is read-only: ~S", list1(h_s));
        }
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        ScopedFd fd(::mkstemp(buf.data()));
        if (!fd) syserror("mkstemp!", errno, tmpl);
        {
            NoGcScope no_gc(heap_);
            std::memcpy(so->mutable_data(no_gc), buf.data(), so->len);
        }
        SCM p = make_file_port(fd.get(), std::string(buf.data()), "w+", true);
        fd.release();
        return p;
    });
    define_proc("tmpnam", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        char tmpl[] = "/tmp/guileXXXXXX";
        ScopedFd fd(::mkstemp(tmpl));
        if (!fd) syserror("tmpnam", errno);
        fd.reset();
        ::unlink(tmpl);
        return make_string(tmpl);
    });
    define_proc("dirname", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("dirname", 1, a[0], "string");
        PinnedStringView pinned(a[0]);
        auto sv = pinned.view();
        if (sv.empty()) return make_string(".");
        size_t end = sv.size();
        while (end > 1 && sv[end - 1] == '/') --end;
        auto pos = sv.rfind('/', end - 1);
        if (pos == std::string_view::npos) return make_string(".");
        while (pos > 0 && sv[pos - 1] == '/') --pos;
        return make_string(pos == 0 ? "/" : sv.substr(0, pos));
    });
    define_proc("basename", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("basename", 1, a[0], "string");
        bool has_suffix = (nargs >= 2 && !a[1].is_undefined());
        if (has_suffix && !is_string(a[1])) wrong_type_arg("basename", 2, a[1], "string");
        PinnedStringView pinned(a[0]);
        auto sv = pinned.view();
        if (sv.empty()) return make_string(".");
        size_t end = sv.size();
        while (end > 1 && sv[end - 1] == '/') --end;
        auto pos = sv.rfind('/', end - 1);
        auto base = (pos == std::string_view::npos) ? sv.substr(0, end) : (end == 1 && sv[0] == '/' ? sv.substr(0, 1) : sv.substr(pos + 1, end - pos - 1));
        if (has_suffix) {
            PinnedStringView pinned_suf(a[1]);
            auto suf = pinned_suf.view();
            if (base != "/" && base.size() >= suf.size() && base.substr(base.size() - suf.size()) == suf) {
                base = base.substr(0, base.size() - suf.size());
                if (base.empty()) return make_string((!sv.empty() && sv[0] == '/') ? "/" : ".");
            }
        }
        return make_string(base);
    });
    define_proc("canonicalize-path", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string p = posix_to_cstr(a[0], "canonicalize-path", 1);
        char buf[PATH_MAX];
        if (!::realpath(p.c_str(), buf)) syserror("canonicalize-path", errno, p);
        return make_string(buf);
    });

    // Directory streams
    define_proc("directory-stream?", 1, 0, false, [](const SCM* a, size_t) -> SCM { return SCM::from_bool(is_dir(a[0])); });
    define_proc("opendir", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string p = posix_to_cstr(a[0], "opendir", 1);
        ScopedDir d(::opendir(p.c_str()));
        if (!d) syserror("opendir", errno, p);
        SCM obj = heap_.alloc_scm<DirObj>(d.get());
        d.release();
        return obj;
    });
    define_proc("readdir", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_dir(a[0])) wrong_type_arg("readdir", 1, a[0], "directory stream");
        auto* d = as_obj<DirObj>(a[0]);
        if (d->closed || !d->dir) misc_error("readdir", "Directory stream is closed");
        errno = 0;
        struct dirent* ent = ::readdir(d->dir);
        if (!ent) {
            if (errno != 0) syserror("readdir", errno);
            return SCM_EOF;
        }
        return make_string(ent->d_name);
    });
    define_proc("rewinddir", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_dir(a[0])) wrong_type_arg("rewinddir", 1, a[0], "directory stream");
        auto* d = as_obj<DirObj>(a[0]);
        if (d->closed || !d->dir) misc_error("rewinddir", "Directory stream is closed");
        ::rewinddir(d->dir);
        return SCM_UNSPECIFIED;
    });
    define_proc("closedir", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_dir(a[0])) wrong_type_arg("closedir", 1, a[0], "directory stream");
        auto* d = as_obj<DirObj>(a[0]);
        if (!d->closed && d->dir) { ::closedir(d->dir); d->dir = nullptr; d->closed = true; }
        return SCM_UNSPECIFIED;
    });

    // File descriptor operations
    define_proc("open-fdes", 2, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        std::string p = posix_to_cstr(a[0], "open-fdes", 1);
        int flags = posix_to_int(a[1], "open-fdes", 2);
        mode_t mode = (nargs >= 3 && !a[2].is_undefined()) ? posix_to_mode(a[2], "open-fdes", 3) : 0666;
        int fd = retry_eintr([&]() { return ::open(p.c_str(), flags, mode); },
                             [&]() { check_pending_signals(); });
        if (fd < 0) syserror("open-fdes", errno, p);
        return make_integer(fd);
    });
    define_proc("close-fdes", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int fd = posix_to_int(a[0], "close-fdes", 1);
        if (::close(fd) != 0) syserror("close-fdes", errno);
        return SCM_UNSPECIFIED;
    });
    define_proc("dup->fdes", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        HandleScope hs(heap_);
        Handle h0 = hs.create(a[0]);
        Handle h1 = hs.create(nargs >= 2 ? a[1] : SCM_UNDEFINED);
        int target_fd = (!h1.get().is_undefined()) ? posix_to_int(h1.get(), "dup->fdes", 2) : -1;
        if (is_port(h0.get())) {
            (void)posix_port_fd(h0.get(), "dup->fdes", 1);
            auto* pt = as_obj<PortObj>(h0.get());
            if (pt->is_output) port_flush(pt);
        }
        int newfd = retry_eintr([&]() {
            int oldfd = is_port(h0.get()) ? posix_port_fd(h0.get(), "dup->fdes", 1)
                                          : posix_to_int(h0.get(), "dup->fdes", 1);
            return (!h1.get().is_undefined()) ? ::dup2(oldfd, target_fd) : ::dup(oldfd);
        }, [&]() { check_pending_signals(); });
        if (newfd < 0) syserror("dup->fdes", errno);
        return make_integer(newfd);
    });
    define_proc("dup2", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h0 = hs.create(a[0]);
        Handle h1 = hs.create(a[1]);
        if (is_port(h0.get())) {
            (void)posix_port_fd(h0.get(), "dup2", 1);
            auto* pt = as_obj<PortObj>(h0.get());
            if (pt->is_output) port_flush(pt);
        }
        int fd2 = posix_to_int(h1.get(), "dup2", 2);
        int rc = retry_eintr([&]() {
            int fd1 = is_port(h0.get()) ? posix_port_fd(h0.get(), "dup2", 1)
                                        : posix_to_int(h0.get(), "dup2", 1);
            return ::dup2(fd1, fd2);
        }, [&]() { check_pending_signals(); });
        if (rc < 0) syserror("dup2", errno);
        return SCM_UNSPECIFIED;
    });
    define_proc("fcntl", 2, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        HandleScope hs(heap_);
        Handle h0 = hs.create(a[0]);
        int cmd = posix_to_int(a[1], "fcntl", 2);
        bool has_arg = (nargs >= 3 && !a[2].is_undefined());
        int arg3 = has_arg ? posix_to_int(a[2], "fcntl", 3) : 0;
        // Strict allowlist of integer-arg POSIX fcntl commands (prevents passing raw integer
        // as a kernel pointer to pointer-taking commands like F_GETLK / F_GETPATH_NOFIRMLINK / F_OFD_*).
        bool allowed_cmd = (cmd == F_DUPFD || cmd == F_GETFD || cmd == F_SETFD ||
                            cmd == F_GETFL || cmd == F_SETFL || cmd == F_GETOWN || cmd == F_SETOWN
#ifdef F_DUPFD_CLOEXEC
                            || cmd == F_DUPFD_CLOEXEC
#endif
#ifdef F_GETPIPE_SZ
                            || cmd == F_GETPIPE_SZ
#endif
#ifdef F_SETPIPE_SZ
                            || cmd == F_SETPIPE_SZ
#endif
        );
        if (!allowed_cmd) {
            syserror("fcntl", EINVAL);
        }
        int r = retry_eintr([&]() {
            int fd = is_port(h0.get()) ? posix_port_fd(h0.get(), "fcntl", 1)
                                       : posix_to_int(h0.get(), "fcntl", 1);
            return ::fcntl(fd, cmd, arg3);
        }, [&]() { check_pending_signals(); });
        if (r < 0) syserror("fcntl", errno);
        return make_integer(r);
    });
    define_proc("fsync", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_target = hs.create(a[0]);
        if (is_port(h_target.get())) {
            auto* p = as_obj<PortObj>(h_target.get());
            if (p->closed || p->kind != PortKind::File || p->fd < 0) {
                wrong_type_arg("fsync", 1, h_target.get(), "open file port");
            }
            port_flush(p);
        }
        int rc = retry_eintr([&]() {
            int fd = -1;
            if (is_port(h_target.get())) {
                auto* p = as_obj<PortObj>(h_target.get());
                if (p->closed || p->kind != PortKind::File || p->fd < 0) {
                    wrong_type_arg("fsync", 1, h_target.get(), "open file port");
                }
                fd = p->fd;
            } else {
                fd = posix_to_int(h_target.get(), "fsync", 1);
            }
            return ::fsync(fd);
        }, [&]() { check_pending_signals(); });
        if (rc != 0) syserror("fsync", errno);
        return SCM_UNSPECIFIED;
    });
    define_proc("pipe", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        int fds[2];
        if (::pipe(fds) != 0) syserror("pipe", errno);
        ScopedFd fd0(fds[0]);
        ScopedFd fd1(fds[1]);
        HandleScope hs(heap_);
        SCM raw_r = make_file_port(fd0.get(), "pipe", "r", true);
        fd0.release();
        Handle h_r = hs.create(raw_r);
        SCM raw_w = make_file_port(fd1.get(), "pipe", "w", true);
        fd1.release();
        Handle h_w = hs.create(raw_w);
        return cons(h_r, h_w);
    });

    // ========================================================================
    // Process / Environment / Signals (posix.c, simpos.c, scmsigs.c)
    // ========================================================================
    define_proc("getenv", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string k = posix_to_cstr(a[0], "getenv", 1);
        const char* val = std::getenv(k.c_str());
        return val ? make_string(val) : SCM_BOOL_F;
    });
    define_proc("putenv", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string s = posix_to_cstr(a[0], "putenv", 1);
        auto eq = s.find('=');
        if (eq == std::string::npos) {
            if (s.empty()) syserror("putenv", EINVAL);
            if (::unsetenv(s.c_str()) != 0) {
                int err = errno;
                syserror("putenv", err);
            }
        } else {
            std::string k = s.substr(0, eq);
            std::string v = s.substr(eq + 1);
            if (k.empty()) syserror("putenv", EINVAL);
            if (::setenv(k.c_str(), v.c_str(), 1) != 0) {
                int err = errno;
                syserror("putenv", err);
            }
        }
        return SCM_UNSPECIFIED;
    });
    define_proc("setenv", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string k = posix_to_cstr(a[0], "setenv", 1);
        if (a[1].is_false()) {
            if (k.empty() || k.find('=') != std::string::npos || ::unsetenv(k.c_str()) != 0) {
                syserror("setenv", (k.empty() || k.find('=') != std::string::npos) ? EINVAL : errno);
            }
        } else {
            if (!is_string(a[1])) wrong_type_arg("setenv", 2, a[1], "string or #f");
            std::string val = posix_to_cstr(a[1], "setenv", 2);
            if (k.empty() || k.find('=') != std::string::npos || ::setenv(k.c_str(), val.c_str(), 1) != 0) {
                syserror("setenv", (k.empty() || k.find('=') != std::string::npos) ? EINVAL : errno);
            }
        }
        return SCM_UNSPECIFIED;
    });
    define_proc("environ", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (nargs >= 1 && !a[0].is_undefined()) {
            // Validate proper list of NUL-free strings upfront before clearing process environment
            if (scm_ilength(a[0]) < 0) wrong_type_arg("environ", 1, a[0], "list of strings");
            std::vector<std::string> entries;
            SCM cur = a[0];
            while (is_pair(cur)) {
                if (!is_string(car(cur))) wrong_type_arg("environ", 1, a[0], "list of strings");
                entries.push_back(posix_to_cstr(car(cur), "environ", 1));
                cur = cdr(cur);
            }
            if (!cur.is_null()) wrong_type_arg("environ", 1, a[0], "list of strings");
            // Clear existing environment entries
            std::vector<std::string> old_keys;
            if (environ) {
                for (char** p = environ; *p; ++p) {
                    const char* eq = std::strchr(*p, '=');
                    if (eq) old_keys.emplace_back(*p, static_cast<size_t>(eq - *p));
                    else old_keys.emplace_back(*p);
                }
            }
            for (const auto& k : old_keys) ::unsetenv(k.c_str());
            for (const auto& s : entries) {
                auto eq = s.find('=');
                if (eq != std::string::npos) ::setenv(s.substr(0, eq).c_str(), s.substr(eq + 1).c_str(), 1);
            }
            return SCM_UNSPECIFIED;
        }
        HandleScope hs(heap_);
        Handle h_res = hs.create(SCM_EOL);
        Handle h_s = hs.create(SCM_BOOL_F);
        if (environ) {
            for (char** p = environ; *p; ++p) {
                h_s.set(make_string(*p));
                h_res.set(cons(h_s, h_res));
            }
        }
        return scm_reverse_x(h_res.get());
    });
    define_proc("system", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (nargs == 0 || a[0].is_undefined()) return SCM::from_bool(std::system(nullptr) != 0);
        std::string cmd = posix_to_cstr(a[0], "system", 1);
        flush_all_ports();
        int rv = std::system(cmd.c_str());
        int saved_errno = errno;
        check_pending_signals();
        if (rv == -1) syserror("system", saved_errno);
        return make_integer(rv);
    });
    define_proc("primitive-fork", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        flush_all_ports();
        pid_t pid = ::fork();
        if (pid < 0) syserror("primitive-fork", errno);
        if (pid == 0) {
            jit_reset_after_fork();
        }
        return make_integer(pid);
    });
    define_proc("waitpid", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        pid_t pid = posix_to_pid(a[0], "waitpid", 1);
        int opts = (nargs >= 2 && !a[1].is_undefined()) ? posix_to_int(a[1], "waitpid", 2) : 0;
        int status = 0;
        pid_t r;
        while (true) {
            r = ::waitpid(pid, &status, opts);
            if (r < 0 && errno == EINTR) {
                check_pending_signals();
                continue;
            }
            break;
        }
        if (r < 0) syserror("waitpid", errno);
        HandleScope hs(heap_);
        Handle h_r = hs.create(make_integer(r));
        Handle h_st = hs.create(make_integer(status));
        return cons(h_r, h_st);
    });
    define_proc("status:exit-val", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int s = posix_to_int(a[0], "status:exit-val", 1);
        return WIFEXITED(s) ? make_integer(WEXITSTATUS(s)) : SCM_BOOL_F;
    });
    define_proc("status:term-sig", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int s = posix_to_int(a[0], "status:term-sig", 1);
        return WIFSIGNALED(s) ? make_integer(WTERMSIG(s)) : SCM_BOOL_F;
    });
    define_proc("status:stop-sig", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int s = posix_to_int(a[0], "status:stop-sig", 1);
        return WIFSTOPPED(s) ? make_integer(WSTOPSIG(s)) : SCM_BOOL_F;
    });
    define_proc("kill", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        pid_t pid = posix_to_pid(a[0], "kill", 1);
        int sig = posix_to_int(a[1], "kill", 2);
        if (::kill(pid, sig) != 0) syserror("kill", errno);
        materialize_pending_signals();
        check_pending_signals();
        return SCM_UNSPECIFIED;
    });
    define_proc("getpid", 0, 0, false, [this](const SCM*, size_t) -> SCM { return make_integer(::getpid()); });
    define_proc("getppid", 0, 0, false, [this](const SCM*, size_t) -> SCM { return make_integer(::getppid()); });
    define_proc("getuid", 0, 0, false, [this](const SCM*, size_t) -> SCM { return make_integer(::getuid()); });
    define_proc("geteuid", 0, 0, false, [this](const SCM*, size_t) -> SCM { return make_integer(::geteuid()); });
    define_proc("getgid", 0, 0, false, [this](const SCM*, size_t) -> SCM { return make_integer(::getgid()); });
    define_proc("getegid", 0, 0, false, [this](const SCM*, size_t) -> SCM { return make_integer(::getegid()); });
    define_proc("getpgrp", 0, 0, false, [this](const SCM*, size_t) -> SCM { return make_integer(::getpgrp()); });
    define_proc("getgroups", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        int n = ::getgroups(0, nullptr);
        if (n < 0) syserror("getgroups", errno);
        std::vector<gid_t> gids(static_cast<size_t>(n));
        if (n > 0) {
            n = ::getgroups(n, gids.data());
            if (n < 0) syserror("getgroups", errno);
        }
        HandleScope hs(heap_);
        auto* v = heap_.alloc<VectorObj>(static_cast<size_t>(n), SCM::from_fixnum(0));
        Handle h_v = hs.create(SCM::from_obj(v));
        for (int i = 0; i < n; ++i) {
            SCM val = make_integer(gids[static_cast<size_t>(i)]);
            v->elts.set(heap_, v, static_cast<size_t>(i), val);
        }
        return h_v.get();
    });
    define_proc("getlogin", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        const char* l = ::getlogin();
        return l ? make_string(l) : SCM_BOOL_F;
    });
    define_proc("getpw", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        struct passwd* pw = nullptr;
        bool iter_eof = (nargs == 0 || a[0].is_undefined());
        if (iter_eof) { pw = ::getpwent(); }
        else if (is_string(a[0])) {
            std::string name = posix_to_cstr(a[0], "getpw", 1);
            pw = ::getpwnam(name.c_str());
        }
        else { pw = ::getpwuid(static_cast<uid_t>(posix_to_id(a[0], "getpw", 1))); }
        if (!pw) {
            if (iter_eof) return SCM_BOOL_F;
            misc_error("getpw", "entry not found");
        }
        // Snapshot non-reentrant libc static buffer before any Scheme heap allocation
        std::string s_name   = pw->pw_name   ? pw->pw_name   : "";
        std::string s_passwd = pw->pw_passwd ? pw->pw_passwd : "";
        uid_t       s_uid    = pw->pw_uid;
        gid_t       s_gid    = pw->pw_gid;
        std::string s_gecos  = pw->pw_gecos  ? pw->pw_gecos  : "";
        std::string s_dir    = pw->pw_dir    ? pw->pw_dir    : "";
        std::string s_shell  = pw->pw_shell  ? pw->pw_shell  : "";
        HandleScope hs(heap_);
        auto* v = heap_.alloc<VectorObj>(7, SCM_BOOL_F);
        Handle h_v = hs.create(SCM::from_obj(v));
        auto set_v = [&](size_t idx, SCM val) {
            v->elts.set(heap_, v, idx, val);
        };
        set_v(0, make_string(s_name));
        set_v(1, make_string(s_passwd));
        set_v(2, make_integer(s_uid));
        set_v(3, make_integer(s_gid));
        set_v(4, make_string(s_gecos));
        set_v(5, make_string(s_dir));
        set_v(6, make_string(s_shell));
        return h_v.get();
    });
    define_proc("getgr", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        struct group* gr = nullptr;
        bool iter_eof = (nargs == 0 || a[0].is_undefined());
        if (iter_eof) { gr = ::getgrent(); }
        else if (is_string(a[0])) {
            std::string name = posix_to_cstr(a[0], "getgr", 1);
            gr = ::getgrnam(name.c_str());
        }
        else { gr = ::getgrgid(static_cast<gid_t>(posix_to_id(a[0], "getgr", 1))); }
        if (!gr) {
            if (iter_eof) return SCM_BOOL_F;
            misc_error("getgr", "entry not found");
        }
        // Snapshot non-reentrant libc static buffer before any Scheme heap allocation
        std::string s_name   = gr->gr_name   ? gr->gr_name   : "";
        std::string s_passwd = gr->gr_passwd ? gr->gr_passwd : "";
        gid_t       s_gid    = gr->gr_gid;
        std::vector<std::string> s_mems;
        if (gr->gr_mem) {
            for (char** p = gr->gr_mem; *p; ++p) s_mems.emplace_back(*p);
        }
        HandleScope hs(heap_);
        auto* v = heap_.alloc<VectorObj>(4, SCM_BOOL_F);
        Handle h_v = hs.create(SCM::from_obj(v));
        auto set_v = [&](size_t idx, SCM val) {
            v->elts.set(heap_, v, idx, val);
        };
        set_v(0, make_string(s_name));
        set_v(1, make_string(s_passwd));
        set_v(2, make_integer(s_gid));
        Handle h_mems = hs.create(SCM_EOL);
        Handle h_s = hs.create(SCM_BOOL_F);
        for (const auto& m : s_mems) {
            h_s.set(make_string(m));
            h_mems.set(cons(h_s, h_mems));
        }
        set_v(3, scm_reverse_x(h_mems.get()));
        return h_v.get();
    });
    define_proc("uname", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        struct utsname u{};
        if (::uname(&u) != 0) syserror("uname", errno);
        HandleScope hs(heap_);
        auto* v = heap_.alloc<VectorObj>(5, SCM_BOOL_F);
        Handle h_v = hs.create(SCM::from_obj(v));
        auto set_v = [&](size_t idx, SCM val) {
            v->elts.set(heap_, v, idx, val);
        };
        set_v(0, make_string(u.sysname));
        set_v(1, make_string(u.nodename));
        set_v(2, make_string(u.release));
        set_v(3, make_string(u.version));
        set_v(4, make_string(u.machine));
        return h_v.get();
    });
    define_proc("gethostname", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        char buf[256];
        if (::gethostname(buf, sizeof(buf)) != 0) syserror("gethostname", errno);
        buf[sizeof(buf) - 1] = '\0';
        return make_string(buf);
    });
    define_proc("sleep", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        unsigned int s = posix_to_uint(a[0], "sleep", 1);
        unsigned int rem = ::sleep(s);
        check_pending_signals();
        return make_uinteger(rem);
    });
    define_proc("usleep", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        uint64_t us = posix_to_uint(a[0], "usleep", 1);
        struct timespec req{}, rem{};
        req.tv_sec = static_cast<time_t>(us / 1000000ULL);
        req.tv_nsec = static_cast<long>((us % 1000000ULL) * 1000ULL);
        uint64_t left_us = 0;
        if (::nanosleep(&req, &rem) < 0 && errno == EINTR) {
            left_us = static_cast<uint64_t>(rem.tv_sec) * 1000000ULL +
                      static_cast<uint64_t>((rem.tv_nsec + 999) / 1000);
        }
        check_pending_signals();
        return make_uinteger(left_us);
    });
    define_proc("alarm", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return make_uinteger(::alarm(posix_to_uint(a[0], "alarm", 1)));
    });
    define_proc("raise", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int sig = posix_to_int(a[0], "raise", 1);
        if (::raise(sig) != 0) syserror("raise", errno);
        materialize_pending_signals();
        check_pending_signals();
        return SCM_UNSPECIFIED;
    });
    sig_handlers.assign(MAX_SIGNALS, SCM_BOOL_F);
    sig_handler_threads.assign(MAX_SIGNALS, SCM_BOOL_F);
    define_proc("sigaction", 1, 3, false, [this](const SCM* a, size_t nargs) -> SCM {
        int sig = posix_to_int(a[0], "sigaction", 1);
        SCM target_thr = SCM_BOOL_F;
        if (nargs >= 4 && !a[3].is_undefined() && !a[3].is_false()) {
            if (!is_a<ThreadObj>(a[3], ObjTag::Thread)) {
                wrong_type_arg("sigaction", 4, a[3], "thread");
            }
            target_thr = a[3];
        }
        struct sigaction old{};
        auto prev_handler_scm = [&](const struct sigaction& o, bool was_owned, SCM prev_scm,
                                    bool had_orig, const struct sigaction& orig_sa) -> SCM {
            if (sig > 0 && static_cast<size_t>(sig) < MAX_SIGNALS) {
                if (o.sa_handler == guile_cpp_signal_handler) {
                    if (was_owned && is_procedure(prev_scm)) {
                        return prev_scm;
                    }
                    // Trampoline installed by another live VM: report original OS disposition rather than raw C fn ptr
                    if (had_orig && (orig_sa.sa_handler == SIG_DFL || orig_sa.sa_handler == SIG_IGN)) {
                        return make_integer(reinterpret_cast<intptr_t>(orig_sa.sa_handler));
                    }
                    return make_integer(reinterpret_cast<intptr_t>(SIG_DFL));
                }
            }
            // Never leak raw ASLR C function pointer addresses to Scheme
            if (o.sa_handler == SIG_DFL || o.sa_handler == SIG_IGN) {
                return make_integer(reinterpret_cast<intptr_t>(o.sa_handler));
            }
            return make_integer(reinterpret_cast<intptr_t>(SIG_DFL));
        };
        if (nargs == 1 || a[1].is_undefined()) {
            if (::sigaction(sig, nullptr, &old) != 0) syserror("sigaction", errno);
            HandleScope hs(heap_);
            bool was_owned = (sig > 0 && static_cast<size_t>(sig) < MAX_SIGNALS &&
                              g_sig_owner[static_cast<size_t>(sig)] == this);
            SCM prev_scm = (sig > 0 && static_cast<size_t>(sig) < sig_handlers.size())
                               ? sig_handlers[static_cast<size_t>(sig)] : SCM_BOOL_F;
            bool had_orig = (sig > 0 && static_cast<size_t>(sig) < MAX_SIGNALS &&
                             g_process_sig_saved[static_cast<size_t>(sig)]);
            struct sigaction orig_sa{};
            if (had_orig) orig_sa = g_process_sig_orig[static_cast<size_t>(sig)];
            Handle h_prev = hs.create(prev_handler_scm(old, was_owned, prev_scm, had_orig, orig_sa));
            Handle h_flags = hs.create(make_integer(old.sa_flags));
            return cons(h_prev, h_flags);
        }
        // Snapshot any already-received OS signal with its active handler BEFORE changing disposition!
        materialize_pending_signals();
        struct sigaction sa{};
        SCM new_scm_handler = SCM_BOOL_F;
        bool restoring_orig = false;
        VM* restore_fallback = nullptr;
        auto checked_sig_flags = [&]() -> int {
            if (nargs < 3 || a[2].is_undefined()) return 0;
            int raw_flags = posix_to_int(a[2], "sigaction", 3);
            int safe_mask = 0;
#ifdef SA_RESTART
            safe_mask |= SA_RESTART;
#endif
#ifdef SA_NOCLDSTOP
            safe_mask |= SA_NOCLDSTOP;
#endif
#ifdef SA_NOCLDWAIT
            safe_mask |= SA_NOCLDWAIT;
#endif
#ifdef SA_NODEFER
            safe_mask |= SA_NODEFER;
#endif
#ifdef SA_RESETHAND
            safe_mask |= SA_RESETHAND;
#endif
            if ((raw_flags & ~safe_mask) != 0) syserror("sigaction", EINVAL);
            return raw_flags;
        };
        if (is_exact_integer(a[1])) {
            int64_t h = scm_to_int64(a[1], "sigaction", 2);
            if (h != reinterpret_cast<intptr_t>(SIG_DFL) && h != reinterpret_cast<intptr_t>(SIG_IGN)) {
                out_of_range("sigaction", a[1]);
            }
            sa.sa_handler = reinterpret_cast<void(*)(int)>(static_cast<intptr_t>(h));
            sigemptyset(&sa.sa_mask);
            sa.sa_flags = checked_sig_flags();
        } else if (a[1].is_false()) {
            restoring_orig = true;
            if (sig > 0 && static_cast<size_t>(sig) < MAX_SIGNALS) {
                size_t usig = static_cast<size_t>(sig);
                restore_fallback = find_live_sig_owner(usig, this);
                if (restore_fallback != nullptr) {
                    // Another live VM still owns a Scheme handler for this signal: keep trampoline active!
                    sa.sa_handler = guile_cpp_signal_handler;
                    sigemptyset(&sa.sa_mask);
                    sa.sa_flags = 0;
                } else if (g_process_sig_saved[usig]) {
                    sa = g_process_sig_orig[usig];
                } else {
                    sa.sa_handler = SIG_DFL;
                    sigemptyset(&sa.sa_mask);
                    sa.sa_flags = 0;
                }
            } else {
                sa.sa_handler = SIG_DFL;
                sigemptyset(&sa.sa_mask);
                sa.sa_flags = 0;
            }
        } else if (is_procedure(a[1])) {
            if (sig <= 0 || static_cast<size_t>(sig) >= MAX_SIGNALS) {
                out_of_range("sigaction", a[0]);
            }
            sa.sa_handler = guile_cpp_signal_handler;
            sigemptyset(&sa.sa_mask);
            sa.sa_flags = checked_sig_flags();
            new_scm_handler = a[1];
        } else {
            wrong_type_arg("sigaction", 2, a[1], "procedure or integer");
        }
        HandleScope hs(heap_);
        Handle h_new_handler = hs.create(new_scm_handler);
        Handle h_target_thr = hs.create(is_procedure(new_scm_handler) ? target_thr : SCM_BOOL_F);
        if (sig > 0 && static_cast<size_t>(sig) < MAX_SIGNALS) {
            if (sig_handlers.size() < MAX_SIGNALS) sig_handlers.resize(MAX_SIGNALS, SCM_BOOL_F);
            if (sig_handler_threads.size() < MAX_SIGNALS) sig_handler_threads.resize(MAX_SIGNALS, SCM_BOOL_F);
        }
        // Snapshot pre-mutation state BEFORE mutating ownership/tables!
        bool prev_was_owned = (sig > 0 && static_cast<size_t>(sig) < MAX_SIGNALS &&
                               g_sig_owner[static_cast<size_t>(sig)] == this);
        bool prev_had_orig = (sig > 0 && static_cast<size_t>(sig) < MAX_SIGNALS &&
                              g_process_sig_saved[static_cast<size_t>(sig)]);
        struct sigaction prev_orig_sa{};
        if (prev_had_orig) prev_orig_sa = g_process_sig_orig[static_cast<size_t>(sig)];
        Handle h_prev_scm = hs.create(
            (sig > 0 && static_cast<size_t>(sig) < sig_handlers.size())
                ? sig_handlers[static_cast<size_t>(sig)] : SCM_BOOL_F);
        if (::sigaction(sig, &sa, &old) != 0) {
            int err = errno;
            syserror("sigaction", err);
        }
        // Commit signal ownership/table BEFORE allocating prev_handler_scm so OOM cannot desync OS disposition!
        if (sig > 0 && static_cast<size_t>(sig) < MAX_SIGNALS) {
            size_t usig = static_cast<size_t>(sig);
            if (!restoring_orig && !g_process_sig_saved[usig] && old.sa_handler != guile_cpp_signal_handler) {
                g_process_sig_orig[usig] = old;
                g_process_sig_saved[usig] = true;
            }
            bool was_proc = is_procedure(sig_handlers[usig]);
            bool now_proc = is_procedure(h_new_handler.get());
            if (!was_proc && now_proc) ++active_sig_handler_count;
            else if (was_proc && !now_proc && active_sig_handler_count > 0) --active_sig_handler_count;
            sig_handlers[usig] = h_new_handler.get();
            sig_handler_threads[usig] = h_target_thr.get();
            sig_handler_gen[usig] = next_sig_gen++;
            if (is_procedure(h_new_handler.get())) {
                g_sig_owner[usig] = this;
#ifdef SA_RESETHAND
                g_sig_resethand[usig] = ((sa.sa_flags & SA_RESETHAND) != 0);
#else
                g_sig_resethand[usig] = false;
#endif
            } else if (restoring_orig) {
                g_sig_owner[usig] = restore_fallback;
                g_sig_resethand[usig] = false;
                if (!restore_fallback) {
                    g_process_sig_saved[usig] = false;
                    clear_sig_pending_bit(usig);
                }
            } else {
                // Explicit SIG_DFL / SIG_IGN installed by this VM
                g_sig_owner[usig] = this;
                g_sig_resethand[usig] = false;
                clear_sig_pending_bit(usig);
            }
        }
        Handle h_prev = hs.create(prev_handler_scm(old, prev_was_owned, h_prev_scm.get(),
                                                   prev_had_orig, prev_orig_sa));
        Handle h_flags = hs.create(make_integer(old.sa_flags));
        return cons(h_prev, h_flags);
    });
    define_proc("restore-signals", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        // Snapshot any already-arrived signals with their installed handlers BEFORE resetting OS dispositions!
        materialize_pending_signals();
        restore_all_signals(false);
        sig_handlers.assign(MAX_SIGNALS, SCM_BOOL_F);
        sig_handler_threads.assign(MAX_SIGNALS, SCM_BOOL_F);
        active_sig_handler_count = 0;
        return SCM_UNSPECIFIED;
    });

    // POSIX constants
#ifdef SA_RESTART
    define("SA_RESTART", make_integer(SA_RESTART));
#endif
#ifdef SA_NOCLDSTOP
    define("SA_NOCLDSTOP", make_integer(SA_NOCLDSTOP));
#endif
#ifdef SA_NOCLDWAIT
    define("SA_NOCLDWAIT", make_integer(SA_NOCLDWAIT));
#endif
#ifdef SA_NODEFER
    define("SA_NODEFER", make_integer(SA_NODEFER));
#endif
#ifdef SA_RESETHAND
    define("SA_RESETHAND", make_integer(SA_RESETHAND));
#endif
    define("O_RDONLY", make_integer(O_RDONLY));
    define("O_WRONLY", make_integer(O_WRONLY));
    // exec family: execl, execlp, execle
    define_proc("execl", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        std::string path = posix_to_cstr(a[0], "execl", 1);
        std::vector<std::string> storage;
        SCM rest = nargs > 1 ? a[1] : SCM_EOL;
        int arg_pos = 2;
        while (is_pair(rest)) {
            storage.push_back(posix_to_cstr(car(rest), "execl", arg_pos++));
            rest = cdr(rest);
        }
        std::vector<char*> argv;
        for (auto& s : storage) argv.push_back(s.data());
        argv.push_back(nullptr);
        ::execv(path.c_str(), argv.data());
        syserror("execl", errno);
    });
    define_proc("execlp", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        std::string file = posix_to_cstr(a[0], "execlp", 1);
        std::vector<std::string> storage;
        SCM rest = nargs > 1 ? a[1] : SCM_EOL;
        int arg_pos = 2;
        while (is_pair(rest)) {
            storage.push_back(posix_to_cstr(car(rest), "execlp", arg_pos++));
            rest = cdr(rest);
        }
        std::vector<char*> argv;
        for (auto& s : storage) argv.push_back(s.data());
        argv.push_back(nullptr);
        ::execvp(file.c_str(), argv.data());
        syserror("execlp", errno);
    });
    define_proc("execle", 2, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        std::string path = posix_to_cstr(a[0], "execle", 1);
        if (scm_ilength(a[1]) < 0) wrong_type_arg("execle", 2, a[1], "list of strings");
        std::vector<std::string> env_storage;
        for (SCM e = a[1]; is_pair(e); e = cdr(e)) {
            if (!is_string(car(e))) wrong_type_arg("execle", 2, car(e), "list of strings");
            env_storage.push_back(posix_to_cstr(car(e), "execle", 2));
        }
        std::vector<std::string> arg_storage;
        SCM rest = nargs > 2 ? a[2] : SCM_EOL;
        int arg_pos = 3;
        while (is_pair(rest)) {
            arg_storage.push_back(posix_to_cstr(car(rest), "execle", arg_pos++));
            rest = cdr(rest);
        }
        std::vector<char*> argv, envp;
        for (auto& s : arg_storage) argv.push_back(s.data());
        argv.push_back(nullptr);
        for (auto& s : env_storage) envp.push_back(s.data());
        envp.push_back(nullptr);
        ::execve(path.c_str(), argv.data(), envp.data());
        syserror("execle", errno);
    });

    define("O_RDWR",   make_integer(O_RDWR));
    define("O_CREAT",  make_integer(O_CREAT));
    define("O_EXCL",   make_integer(O_EXCL));
    define("O_NOCTTY", make_integer(O_NOCTTY));
    define("O_TRUNC",  make_integer(O_TRUNC));
    define("O_APPEND", make_integer(O_APPEND));
    define("O_NONBLOCK", make_integer(O_NONBLOCK));
    define("F_DUPFD",  make_integer(F_DUPFD));
    define("F_GETFD",  make_integer(F_GETFD));
    define("F_SETFD",  make_integer(F_SETFD));
    define("F_GETFL",  make_integer(F_GETFL));
    define("F_SETFL",  make_integer(F_SETFL));
    define("FD_CLOEXEC", make_integer(FD_CLOEXEC));
    define("R_OK", make_integer(R_OK));
    define("W_OK", make_integer(W_OK));
    define("X_OK", make_integer(X_OK));
    define("F_OK", make_integer(F_OK));
    define("WNOHANG", make_integer(WNOHANG));
    define("WUNTRACED", make_integer(WUNTRACED));

    define("SIG_DFL", make_integer(reinterpret_cast<intptr_t>(SIG_DFL)));
    define("SIG_IGN", make_integer(reinterpret_cast<intptr_t>(SIG_IGN)));
    define("SIGHUP",  make_integer(SIGHUP));
    define("SIGINT",  make_integer(SIGINT));
    define("SIGQUIT", make_integer(SIGQUIT));
    define("SIGILL",  make_integer(SIGILL));
    define("SIGABRT", make_integer(SIGABRT));
    define("SIGFPE",  make_integer(SIGFPE));
    define("SIGKILL", make_integer(SIGKILL));
    define("SIGSEGV", make_integer(SIGSEGV));
    define("SIGPIPE", make_integer(SIGPIPE));
    define("SIGALRM", make_integer(SIGALRM));
    define("SIGTERM", make_integer(SIGTERM));
    define("SIGUSR1", make_integer(SIGUSR1));
    define("SIGUSR2", make_integer(SIGUSR2));
    define("SIGCHLD", make_integer(SIGCHLD));
    define("SIGCONT", make_integer(SIGCONT));
    define("SIGSTOP", make_integer(SIGSTOP));
    define("SIGTSTP", make_integer(SIGTSTP));

    // Standard errno symbols
    define("EPERM", make_integer(EPERM));
    define("ENOENT", make_integer(ENOENT));
    define("ESRCH", make_integer(ESRCH));
    define("EINTR", make_integer(EINTR));
    define("EIO", make_integer(EIO));
    define("ENXIO", make_integer(ENXIO));
    define("E2BIG", make_integer(E2BIG));
    define("ENOEXEC", make_integer(ENOEXEC));
    define("EBADF", make_integer(EBADF));
    define("ECHILD", make_integer(ECHILD));
    define("EAGAIN", make_integer(EAGAIN));
    define("ENOMEM", make_integer(ENOMEM));
    define("EACCES", make_integer(EACCES));
    define("EFAULT", make_integer(EFAULT));
    define("EBUSY", make_integer(EBUSY));
    define("EEXIST", make_integer(EEXIST));
    define("EXDEV", make_integer(EXDEV));
    define("ENODEV", make_integer(ENODEV));
    define("ENOTDIR", make_integer(ENOTDIR));
    define("EISDIR", make_integer(EISDIR));
    define("EINVAL", make_integer(EINVAL));
    define("ENFILE", make_integer(ENFILE));
    define("EMFILE", make_integer(EMFILE));
    define("ENOTTY", make_integer(ENOTTY));
    define("EFBIG", make_integer(EFBIG));
    define("ENOSPC", make_integer(ENOSPC));
    define("ESPIPE", make_integer(ESPIPE));
    define("EROFS", make_integer(EROFS));
    define("EMLINK", make_integer(EMLINK));
    define("EPIPE", make_integer(EPIPE));
    define("EDOM", make_integer(EDOM));
    define("ERANGE", make_integer(ERANGE));
    define("ENAMETOOLONG", make_integer(ENAMETOOLONG));
    define("ENOSYS", make_integer(ENOSYS));
    define("ENOTEMPTY", make_integer(ENOTEMPTY));
    define("ELOOP", make_integer(ELOOP));
    define("EWOULDBLOCK", make_integer(EWOULDBLOCK));
#define GUILE_DEF_ERRNO(NAME) define(#NAME, make_integer(NAME))
#ifdef EADDRINUSE
    GUILE_DEF_ERRNO(EADDRINUSE);
#endif
#ifdef EADDRNOTAVAIL
    GUILE_DEF_ERRNO(EADDRNOTAVAIL);
#endif
#ifdef EAFNOSUPPORT
    GUILE_DEF_ERRNO(EAFNOSUPPORT);
#endif
#ifdef EALREADY
    GUILE_DEF_ERRNO(EALREADY);
#endif
#ifdef EBADMSG
    GUILE_DEF_ERRNO(EBADMSG);
#endif
#ifdef ECANCELED
    GUILE_DEF_ERRNO(ECANCELED);
#endif
#ifdef ECONNABORTED
    GUILE_DEF_ERRNO(ECONNABORTED);
#endif
#ifdef ECONNREFUSED
    GUILE_DEF_ERRNO(ECONNREFUSED);
#endif
#ifdef ECONNRESET
    GUILE_DEF_ERRNO(ECONNRESET);
#endif
#ifdef EDEADLK
    GUILE_DEF_ERRNO(EDEADLK);
#endif
#ifdef EDESTADDRREQ
    GUILE_DEF_ERRNO(EDESTADDRREQ);
#endif
#ifdef EDQUOT
    GUILE_DEF_ERRNO(EDQUOT);
#endif
#ifdef EHOSTDOWN
    GUILE_DEF_ERRNO(EHOSTDOWN);
#endif
#ifdef EHOSTUNREACH
    GUILE_DEF_ERRNO(EHOSTUNREACH);
#endif
#ifdef EIDRM
    GUILE_DEF_ERRNO(EIDRM);
#endif
#ifdef EILSEQ
    GUILE_DEF_ERRNO(EILSEQ);
#endif
#ifdef EINPROGRESS
    GUILE_DEF_ERRNO(EINPROGRESS);
#endif
#ifdef EISCONN
    GUILE_DEF_ERRNO(EISCONN);
#endif
#ifdef EMSGSIZE
    GUILE_DEF_ERRNO(EMSGSIZE);
#endif
#ifdef EMULTIHOP
    GUILE_DEF_ERRNO(EMULTIHOP);
#endif
#ifdef ENETDOWN
    GUILE_DEF_ERRNO(ENETDOWN);
#endif
#ifdef ENETRESET
    GUILE_DEF_ERRNO(ENETRESET);
#endif
#ifdef ENETUNREACH
    GUILE_DEF_ERRNO(ENETUNREACH);
#endif
#ifdef ENOBUFS
    GUILE_DEF_ERRNO(ENOBUFS);
#endif
#ifdef ENODATA
    GUILE_DEF_ERRNO(ENODATA);
#endif
#ifdef ENOLCK
    GUILE_DEF_ERRNO(ENOLCK);
#endif
#ifdef ENOLINK
    GUILE_DEF_ERRNO(ENOLINK);
#endif
#ifdef ENOMSG
    GUILE_DEF_ERRNO(ENOMSG);
#endif
#ifdef ENOPROTOOPT
    GUILE_DEF_ERRNO(ENOPROTOOPT);
#endif
#ifdef ENOSR
    GUILE_DEF_ERRNO(ENOSR);
#endif
#ifdef ENOSTR
    GUILE_DEF_ERRNO(ENOSTR);
#endif
#ifdef ENOTCONN
    GUILE_DEF_ERRNO(ENOTCONN);
#endif
#ifdef ENOTRECOVERABLE
    GUILE_DEF_ERRNO(ENOTRECOVERABLE);
#endif
#ifdef ENOTSOCK
    GUILE_DEF_ERRNO(ENOTSOCK);
#endif
#ifdef ENOTSUP
    GUILE_DEF_ERRNO(ENOTSUP);
#endif
#ifdef EOPNOTSUPP
    GUILE_DEF_ERRNO(EOPNOTSUPP);
#endif
#ifdef EOVERFLOW
    GUILE_DEF_ERRNO(EOVERFLOW);
#endif
#ifdef EOWNERDEAD
    GUILE_DEF_ERRNO(EOWNERDEAD);
#endif
#ifdef EPFNOSUPPORT
    GUILE_DEF_ERRNO(EPFNOSUPPORT);
#endif
#ifdef EPROTO
    GUILE_DEF_ERRNO(EPROTO);
#endif
#ifdef EPROTONOSUPPORT
    GUILE_DEF_ERRNO(EPROTONOSUPPORT);
#endif
#ifdef EPROTOTYPE
    GUILE_DEF_ERRNO(EPROTOTYPE);
#endif
#ifdef EREMOTE
    GUILE_DEF_ERRNO(EREMOTE);
#endif
#ifdef ESHUTDOWN
    GUILE_DEF_ERRNO(ESHUTDOWN);
#endif
#ifdef ESOCKTNOSUPPORT
    GUILE_DEF_ERRNO(ESOCKTNOSUPPORT);
#endif
#ifdef ESTALE
    GUILE_DEF_ERRNO(ESTALE);
#endif
#ifdef ETIME
    GUILE_DEF_ERRNO(ETIME);
#endif
#ifdef ETIMEDOUT
    GUILE_DEF_ERRNO(ETIMEDOUT);
#endif
#ifdef ETOOMANYREFS
    GUILE_DEF_ERRNO(ETOOMANYREFS);
#endif
#ifdef ETXTBSY
    GUILE_DEF_ERRNO(ETXTBSY);
#endif
#ifdef EUSERS
    GUILE_DEF_ERRNO(EUSERS);
#endif
#undef GUILE_DEF_ERRNO

    // POSIX select (reads writes excepts [secs [usecs]]) -> (ready-reads ready-writes ready-excepts)
    define_proc("select", 3, 2, false, [this](const SCM* a, size_t nargs) -> SCM {
        fd_set rfds, wfds, efds;
        FD_ZERO(&rfds);
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        int max_fd = -1;

        auto item_fd = [](SCM x, int pos) -> int {
            if (is_port(x)) return posix_port_fd(x, "select", pos);
            return posix_to_int(x, "select", pos);
        };

        bool has_buffered_read = false;

        struct SelectSnap {
            ScmRootVec items;
            std::vector<int> fds;
            bool is_vec = false;
            explicit SelectSnap(Heap& h) : items(h) {}
        };

        auto fill_set = [&](SCM col, fd_set* fds, int pos, bool check_buffered, SelectSnap& snap) {
            auto handle_item = [&](SCM item) {
                int fd = item_fd(item, pos);
                if (fd < 0 || fd >= FD_SETSIZE) syserror("select", fd < 0 ? EBADF : EINVAL);
                if (check_buffered && is_port(item) && port_has_buffered_input(as_obj<PortObj>(item))) {
                    has_buffered_read = true;
                }
                FD_SET(fd, fds);
                if (fd > max_fd) max_fd = fd;
                snap.items.push_back(item);
                snap.fds.push_back(fd);
            };
            if (is_vector(col)) {
                snap.is_vec = true;
                for (SCM item : as_obj<VectorObj>(col)->elts) {
                    handle_item(item);
                }
            } else {
                snap.is_vec = false;
                if (scm_ilength(col) < 0) wrong_type_arg("select", pos, col, "list or vector");
                SCM cur = col;
                while (is_pair(cur)) {
                    handle_item(car(cur));
                    cur = cdr(cur);
                }
            }
        };

        HandleScope hs(heap_);
        SelectSnap snap_r(heap_), snap_w(heap_), snap_e(heap_);

        fill_set(a[0], &rfds, 1, true, snap_r);
        fill_set(a[1], &wfds, 2, false, snap_w);
        fill_set(a[2], &efds, 3, false, snap_e);

        struct timeval tv{};
        struct timeval* tvp = nullptr;
        bool has_sec = (nargs >= 4 && !a[3].is_undefined() && !a[3].is_false());
        bool has_usec = (nargs >= 5 && !a[4].is_undefined() && !a[4].is_false());
        if (has_usec && !has_sec) {
            wrong_type_arg("select", 4, (nargs >= 4 ? a[3] : SCM_BOOL_F), "integer");
        }
        if (has_sec) {
            int64_t sec_i = 0;
            int64_t usec_i = 0;
            if (has_usec) {
                if (!is_exact_integer(a[3])) wrong_type_arg("select", 4, a[3], "integer");
                sec_i = scm_to_int64(a[3], "select", 4);
                usec_i = scm_to_int64(a[4], "select", 5);
                if (sec_i < 0 || usec_i < 0) syserror("select", EINVAL);
                if (usec_i >= 1000000) {
                    if (__builtin_add_overflow(sec_i, usec_i / 1000000, &sec_i)) out_of_range("select", a[3]);
                    usec_i %= 1000000;
                }
            } else {
                if (!is_real_number(a[3])) wrong_type_arg("select", 4, a[3], "real");
                if (is_exact_integer(a[3])) {
                    sec_i = scm_to_int64(a[3], "select", 4);
                    if (sec_i < 0) syserror("select", EINVAL);
                } else {
                    double dsec = scm_to_double(a[3], "select");
                    if (!std::isfinite(dsec)) out_of_range("select", a[3]);
                    if (dsec < 0.0) syserror("select", EINVAL);
                    double whole = std::floor(dsec);
                    if (whole >= 9007199254740992.0) out_of_range("select", a[3]);
                    sec_i = static_cast<int64_t>(whole);
                    usec_i = static_cast<int64_t>(std::llround((dsec - whole) * 1000000.0));
                    if (usec_i >= 1000000) {
                        if (__builtin_add_overflow(sec_i, usec_i / 1000000, &sec_i)) out_of_range("select", a[3]);
                        usec_i %= 1000000;
                    }
                }
            }
            tv.tv_sec = static_cast<time_t>(sec_i);
            tv.tv_usec = static_cast<suseconds_t>(usec_i);
            tvp = &tv;
        }
        (void)has_buffered_read;

        // Compute deadline strictly from caller timeout BEFORE per-iteration buffered-read
        // checks so a signal handler draining buffered input after EINTR preserves caller timeout!
        auto deadline = std::chrono::steady_clock::now();
        bool has_deadline = (tvp != nullptr);
        if (has_deadline) {
            // Clamp seconds to avoid signed int64_t nanosecond overflow UB in steady_clock!
            constexpr int64_t MAX_SELECT_SEC = 100000000LL;
            int64_t clamped_sec = static_cast<int64_t>(tv.tv_sec);
            int64_t clamped_usec = static_cast<int64_t>(tv.tv_usec);
            if (clamped_sec > MAX_SELECT_SEC) {
                clamped_sec = MAX_SELECT_SEC;
                clamped_usec = 0;
            }
            deadline += std::chrono::seconds(clamped_sec) + std::chrono::microseconds(clamped_usec);
        }
        int rc = -1;
        auto rebuild_fds = [&]() -> bool {
            FD_ZERO(&rfds); FD_ZERO(&wfds); FD_ZERO(&efds);
            max_fd = -1;
            bool buffered_now = false;
            auto refill = [&](SelectSnap& snap, fd_set* set, int pos, bool check_buf) {
                for (size_t i = 0; i < snap.items.size(); ++i) {
                    SCM it = snap.items[i];
                    int fd = is_port(it) ? posix_port_fd(it, "select", pos) : snap.fds[i];
                    snap.fds[i] = fd;
                    if (fd < 0 || fd >= FD_SETSIZE) {
                        syserror("select", fd < 0 ? EBADF : EINVAL);
                    }
                    if (check_buf && is_port(it) && port_has_buffered_input(as_obj<PortObj>(it))) {
                        buffered_now = true;
                    }
                    FD_SET(fd, set);
                    if (fd > max_fd) max_fd = fd;
                }
            };
            refill(snap_r, &rfds, 1, true);
            refill(snap_w, &wfds, 2, false);
            refill(snap_e, &efds, 3, false);
            return buffered_now;
        };
        while (true) {
            bool buffered_now = rebuild_fds();
            if (buffered_now) {
                tv.tv_sec = 0;
                tv.tv_usec = 0;
                tvp = &tv;
            } else if (has_deadline) {
                auto now = std::chrono::steady_clock::now();
                if (now >= deadline) {
                    tv.tv_sec = 0;
                    tv.tv_usec = 0;
                } else {
                    auto rem_us = std::chrono::duration_cast<std::chrono::microseconds>(deadline - now).count();
                    tv.tv_sec = static_cast<time_t>(rem_us / 1000000);
                    tv.tv_usec = static_cast<suseconds_t>(rem_us % 1000000);
                }
                tvp = &tv;
            } else {
                tvp = nullptr;
            }
            rc = ::select(max_fd + 1, &rfds, &wfds, &efds, tvp);
            if (rc >= 0) break;
            int saved_errno = errno;
            check_pending_signals();
            if (saved_errno == EINTR) continue;
            syserror("select", saved_errno);
        }
        check_pending_signals();

        auto collect = [&](const SelectSnap& snap, const fd_set* fds, bool include_buffered) -> SCM {
            ScmRootVec out(heap_);
            for (size_t i = 0; i < snap.items.size(); ++i) {
                SCM item = snap.items[i];
                int fd = snap.fds[i];
                bool ready = (fd >= 0 && fd < FD_SETSIZE && FD_ISSET(fd, fds));
                if (!ready && include_buffered && is_port(item) &&
                    !as_obj<PortObj>(item)->closed && port_has_buffered_input(as_obj<PortObj>(item))) {
                    ready = true;
                }
                if (ready) out.push_back(item);
            }
            if (snap.is_vec) {
                return heap_.alloc_vector(out);
            }
            return list_n(out);
        };

        Handle h_res_r = hs.create(collect(snap_r, &rfds, true));
        Handle h_res_w = hs.create(collect(snap_w, &wfds, false));
        Handle h_res_e = hs.create(collect(snap_e, &efds, false));
        return list3(h_res_r, h_res_w, h_res_e);
    });
}

} // namespace guile
