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
#include <cerrno>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <climits>

extern char** environ;

namespace guile {

// Async-signal-safe signal delivery state with explicit per-signal VM ownership
volatile sig_atomic_t g_any_sig_pending = 0;
static volatile sig_atomic_t g_sig_pending[VM::MAX_SIGNALS]{};
static VM* g_sig_owner[VM::MAX_SIGNALS]{};
static struct sigaction g_process_sig_orig[VM::MAX_SIGNALS]{};
static bool g_process_sig_saved[VM::MAX_SIGNALS]{};

static void guile_cpp_signal_handler(int signo) {
    if (signo > 0 && static_cast<size_t>(signo) < VM::MAX_SIGNALS) {
        g_sig_pending[signo] = 1;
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
                g_sig_pending[s] = 0;
                g_sig_owner[s] = nullptr;
                if (g_process_sig_saved[s]) {
                    ::sigaction(static_cast<int>(s), &g_process_sig_orig[s], nullptr);
                    g_process_sig_saved[s] = false;
                }
            }
        }
    }
    if (touched_any) {
        bool still_pending = false;
        for (size_t s = 1; s < MAX_SIGNALS; ++s) {
            if (g_sig_pending[s]) { still_pending = true; break; }
        }
        if (!still_pending) g_any_sig_pending = 0;
    }
    sig_handlers.clear();
    if (clear_all_asyncs) {
        pending_asyncs.clear();
        active_async_batches.clear();
    }
    // When called from Scheme `(restore-signals)` (clear_all_asyncs == false),
    // already-materialized signal handlers and unrelated pending system-async
    // callbacks remain queued (matching GNU Guile 1.8).
}

void VM::materialize_pending_signals() {
    if (!initialized_ || !g_any_sig_pending) return;
    g_any_sig_pending = 0;
    bool has_other_vm_pending = false;
    for (size_t s = 1; s < MAX_SIGNALS; ++s) {
        if (g_sig_pending[s]) {
            if (g_sig_owner[s] != this) {
                if (g_sig_owner[s] == nullptr) g_sig_pending[s] = 0;
                else has_other_vm_pending = true;
                continue;
            }
            g_sig_pending[s] = 0;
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
                    pending_asyncs.push_back({sig_handlers[s], sig_scm, true, gen});
                }
            }
        }
    }
    if (has_other_vm_pending) {
        g_any_sig_pending = 1;
    }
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

void VM::enqueue_system_async(SCM proc_or_async) {
    if (is_a<AsyncObj>(proc_or_async, ObjTag::Async)) {
        for (const auto& pa : pending_asyncs) {
            if (!pa.has_arg && pa.proc == proc_or_async) {
                check_pending_signals();
                return;
            }
        }
    }
    pending_asyncs.push_back({proc_or_async, SCM_UNSPECIFIED, false, 0});
    check_pending_signals();
}

void VM::deliver_pending_signals() {
    if (!initialized_ || async_block_count > 0) return;
    while (async_block_count == 0) {
        if (g_any_sig_pending) {
            materialize_pending_signals();
        }
        if (pending_asyncs.empty()) break;
        // Steal the current FIFO batch into GC-rooted `active_async_batches` so:
        // 1. Queued callbacks execute strictly in FIFO order (`first` finishes before `second`),
        // 2. Any newly queued async inside a callback lands in `pending_asyncs` and can
        //    deliver inside that callback's dynamic extent (e.g. `async-nested-catch`),
        // 3. Any unrun tail is re-prepended on exception or continuation escape.
        active_async_batches.emplace_back();
        active_async_batches.back().swap(pending_asyncs);
        struct BatchGuard {
            VM* vm_ptr;
            int uncaught;
            ~BatchGuard() {
                auto& b = vm_ptr->active_async_batches.back();
                if (std::uncaught_exceptions() == uncaught) {
                    while (!b.empty()) {
                        vm_ptr->pending_asyncs.push_front(b.back());
                        b.pop_back();
                    }
                }
                vm_ptr->active_async_batches.pop_back();
            }
        } guard{this, std::uncaught_exceptions()};

        while (!active_async_batches.back().empty() && async_block_count == 0) {
            PendingAsync pa = active_async_batches.back().front();
            active_async_batches.back().pop_front();
            if (pa.has_arg) {
                call1(pa.proc, pa.arg);
            } else if (is_a<AsyncObj>(pa.proc, ObjTag::Async)) {
                auto* as = as_obj<AsyncObj>(pa.proc);
                if (as->marked) {
                    as->marked = false;
                    call0(as->thunk);
                }
            } else if (is_procedure(pa.proc)) {
                call0(pa.proc);
            }
        }
    }
}

static inline bool port_has_buffered_input(const PortObj* pt) noexcept {
    return !pt->unread_buf.empty() || pt->read_pos < pt->read_buf.size();
}

static SCM stat_to_vector(const struct stat& st) {
    // Guile 1.8.8 stat vector has 15 elements:
    // 0:dev 1:ino 2:mode 3:nlink 4:uid 5:gid 6:rdev 7:size 8:atime 9:mtime 10:ctime 11:blksize 12:blocks 13:atime_nsec 14:mtime_nsec
    auto* v = vm().heap().alloc<VectorObj>(15, SCM::from_fixnum(0));
    v->elts[0] = vm().make_integer(static_cast<int64_t>(st.st_dev));
    v->elts[1] = vm().make_uinteger(static_cast<uint64_t>(st.st_ino));
    v->elts[2] = vm().make_integer(static_cast<int64_t>(st.st_mode));
    v->elts[3] = vm().make_integer(static_cast<int64_t>(st.st_nlink));
    v->elts[4] = vm().make_integer(static_cast<int64_t>(st.st_uid));
    v->elts[5] = vm().make_integer(static_cast<int64_t>(st.st_gid));
    v->elts[6] = vm().make_integer(static_cast<int64_t>(st.st_rdev));
    v->elts[7] = vm().make_integer(static_cast<int64_t>(st.st_size));
    v->elts[8] = vm().make_integer(static_cast<int64_t>(st.st_atime));
    v->elts[9] = vm().make_integer(static_cast<int64_t>(st.st_mtime));
    v->elts[10] = vm().make_integer(static_cast<int64_t>(st.st_ctime));
    v->elts[11] = vm().make_integer(static_cast<int64_t>(st.st_blksize));
    v->elts[12] = vm().make_integer(static_cast<int64_t>(st.st_blocks));
    const char* tname = "unknown";
    if (S_ISREG(st.st_mode))       tname = "regular";
    else if (S_ISDIR(st.st_mode))  tname = "directory";
    else if (S_ISLNK(st.st_mode))  tname = "symlink";
    else if (S_ISBLK(st.st_mode))  tname = "block-special";
    else if (S_ISCHR(st.st_mode))  tname = "char-special";
    else if (S_ISFIFO(st.st_mode)) tname = "fifo";
    else if (S_ISSOCK(st.st_mode)) tname = "socket";
    v->elts[13] = vm().make_symbol(tname);
    v->elts[14] = vm().make_integer(static_cast<int64_t>(st.st_mode & 07777));
    return SCM::from_obj(v);
}

void VM::init_posix() {
    // ========================================================================
    // Filesystem (filesys.c)
    // ========================================================================
    define_proc("stat", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        struct stat st{};
        if (is_string(a[0])) {
            std::string p = as_obj<StringObj>(a[0])->to_std_string();
            if (::stat(p.c_str(), &st) != 0) syserror("stat", errno, p);
        } else if (is_port(a[0])) {
            auto* pt = as_obj<PortObj>(a[0]);
            if (::fstat(pt->fd, &st) != 0) syserror("stat", errno);
        } else {
            int fd = static_cast<int>(scm_to_int64(a[0], "stat", 1));
            if (::fstat(fd, &st) != 0) syserror("stat", errno);
        }
        return stat_to_vector(st);
    });
    define_proc("lstat", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("lstat", 1, a[0], "string");
        std::string p = as_obj<StringObj>(a[0])->to_std_string();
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
        mode_t m = static_cast<mode_t>(scm_to_int64(check_stat_vec(a[0], "stat:type")->elts[2], "stat:type", 1));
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
        mode_t m = static_cast<mode_t>(scm_to_int64(a[1], "chmod", 2));
        if (is_string(a[0])) {
            std::string p = as_obj<StringObj>(a[0])->to_std_string();
            if (::chmod(p.c_str(), m) != 0) syserror("chmod", errno, p);
        } else if (is_port(a[0])) {
            if (::fchmod(as_obj<PortObj>(a[0])->fd, m) != 0) syserror("chmod", errno);
        } else {
            if (::fchmod(static_cast<int>(scm_to_int64(a[0], "chmod", 1)), m) != 0) syserror("chmod", errno);
        }
        return SCM_UNSPECIFIED;
    });
    define_proc("chown", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        uid_t u = static_cast<uid_t>(scm_to_int64(a[1], "chown", 2));
        gid_t g = static_cast<gid_t>(scm_to_int64(a[2], "chown", 3));
        if (is_string(a[0])) {
            std::string p = as_obj<StringObj>(a[0])->to_std_string();
            if (::chown(p.c_str(), u, g) != 0) syserror("chown", errno, p);
        } else {
            int fd = is_port(a[0]) ? as_obj<PortObj>(a[0])->fd : static_cast<int>(scm_to_int64(a[0], "chown", 1));
            if (::fchown(fd, u, g) != 0) syserror("chown", errno);
        }
        return SCM_UNSPECIFIED;
    });
    define_proc("umask", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (nargs >= 1 && !a[0].is_undefined()) {
            mode_t m = static_cast<mode_t>(scm_to_int64(a[0], "umask", 1));
            return make_integer(::umask(m));
        }
        mode_t old = ::umask(0);
        ::umask(old);
        return make_integer(old);
    });
    define_proc("mkdir", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("mkdir", 1, a[0], "string");
        std::string p = as_obj<StringObj>(a[0])->to_std_string();
        mode_t m = (nargs >= 2 && !a[1].is_undefined()) ? static_cast<mode_t>(scm_to_int64(a[1], "mkdir", 2)) : 0777;
        if (::mkdir(p.c_str(), m) != 0) syserror("mkdir", errno, p);
        return SCM_UNSPECIFIED;
    });
    define_proc("rmdir", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("rmdir", 1, a[0], "string");
        std::string p = as_obj<StringObj>(a[0])->to_std_string();
        if (::rmdir(p.c_str()) != 0) syserror("rmdir", errno, p);
        return SCM_UNSPECIFIED;
    });
    define_proc("rename-file", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0]) || !is_string(a[1])) wrong_type_arg("rename-file", 1, a[0], "string");
        std::string p1 = as_obj<StringObj>(a[0])->to_std_string();
        std::string p2 = as_obj<StringObj>(a[1])->to_std_string();
        if (::rename(p1.c_str(), p2.c_str()) != 0) syserror("rename-file", errno, p1);
        return SCM_UNSPECIFIED;
    });
    define_proc("delete-file", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("delete-file", 1, a[0], "string");
        std::string p = as_obj<StringObj>(a[0])->to_std_string();
        if (::unlink(p.c_str()) != 0) syserror("delete-file", errno, p);
        return SCM_UNSPECIFIED;
    });
    define_proc("link", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("link", 1, a[0], "string");
        if (!is_string(a[1])) wrong_type_arg("link", 2, a[1], "string");
        std::string p1 = as_obj<StringObj>(a[0])->to_std_string();
        std::string p2 = as_obj<StringObj>(a[1])->to_std_string();
        if (::link(p1.c_str(), p2.c_str()) != 0) syserror("link", errno, p1);
        return SCM_UNSPECIFIED;
    });
    define_proc("symlink", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("symlink", 1, a[0], "string");
        if (!is_string(a[1])) wrong_type_arg("symlink", 2, a[1], "string");
        std::string p1 = as_obj<StringObj>(a[0])->to_std_string();
        std::string p2 = as_obj<StringObj>(a[1])->to_std_string();
        if (::symlink(p1.c_str(), p2.c_str()) != 0) syserror("symlink", errno, p1);
        return SCM_UNSPECIFIED;
    });
    define_proc("readlink", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("readlink", 1, a[0], "string");
        std::string p = as_obj<StringObj>(a[0])->to_std_string();
        char buf[PATH_MAX];
        ssize_t n = ::readlink(p.c_str(), buf, sizeof(buf));
        if (n < 0) syserror("readlink", errno, p);
        return make_string(std::string(buf, static_cast<size_t>(n)));
    });
    define_proc("copy-file", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("copy-file", 1, a[0], "string");
        if (!is_string(a[1])) wrong_type_arg("copy-file", 2, a[1], "string");
        std::string src = as_obj<StringObj>(a[0])->to_std_string();
        std::string dst = as_obj<StringObj>(a[1])->to_std_string();
        int in = ::open(src.c_str(), O_RDONLY);
        if (in < 0) syserror("copy-file", errno, src);
        struct stat st{};
        ::fstat(in, &st);
        int out = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 0777);
        if (out < 0) { int e = errno; ::close(in); syserror("copy-file", e, dst); }
        char buf[8192];
        ssize_t n;
        while ((n = ::read(in, buf, sizeof(buf))) > 0) {
            if (::write(out, buf, static_cast<size_t>(n)) < 0) {
                int e = errno; ::close(in); ::close(out); syserror("copy-file", e, dst);
            }
        }
        ::close(in); ::close(out);
        return SCM_UNSPECIFIED;
    });
    define_proc("getcwd", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        char buf[PATH_MAX];
        if (!::getcwd(buf, sizeof(buf))) syserror("getcwd", errno);
        return make_string(buf);
    });
    define_proc("chdir", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("chdir", 1, a[0], "string");
        std::string p = as_obj<StringObj>(a[0])->to_std_string();
        if (::chdir(p.c_str()) != 0) syserror("chdir", errno, p);
        return SCM_UNSPECIFIED;
    });
    define_proc("access?", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("access?", 1, a[0], "string");
        std::string p = as_obj<StringObj>(a[0])->to_std_string();
        int mode = static_cast<int>(scm_to_int64(a[1], "access?", 2));
        return SCM::from_bool(::access(p.c_str(), mode) == 0);
    });
    define_proc("utime", 1, 2, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("utime", 1, a[0], "string");
        std::string p = as_obj<StringObj>(a[0])->to_std_string();
        if (nargs < 2 || a[1].is_undefined()) {
            if (::utime(p.c_str(), nullptr) != 0) syserror("utime", errno, p);
        } else {
            struct utimbuf ub{};
            ub.actime = static_cast<time_t>(scm_to_int64(a[1], "utime", 2));
            ub.modtime = (nargs >= 3 && !a[2].is_undefined()) ? static_cast<time_t>(scm_to_int64(a[2], "utime", 3)) : ub.actime;
            if (::utime(p.c_str(), &ub) != 0) syserror("utime", errno, p);
        }
        return SCM_UNSPECIFIED;
    });
    define_proc("mkstemp!", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("mkstemp!", 1, a[0], "string");
        auto* so = as_obj<StringObj>(a[0]);
        if (so->read_only || so->buf->read_only) {
            misc_error("mkstemp!", "string is read-only: ~S", list1(a[0]));
        }
        std::string tmpl = so->to_std_string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        int fd = ::mkstemp(buf.data());
        if (fd < 0) syserror("mkstemp!", errno, tmpl);
        std::memcpy(so->mutable_data(), buf.data(), so->len);
        return make_file_port(fd, std::string(buf.data()), "w+", true);
    });
    define_proc("tmpnam", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        char tmpl[] = "/tmp/guileXXXXXX";
        int fd = ::mkstemp(tmpl);
        if (fd >= 0) { ::close(fd); ::unlink(tmpl); }
        return make_string(tmpl);
    });
    define_proc("dirname", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("dirname", 1, a[0], "string");
        auto sv = as_obj<StringObj>(a[0])->view();
        size_t end = sv.size();
        while (end > 1 && sv[end - 1] == '/') --end;
        auto pos = sv.rfind('/', end - 1);
        if (pos == std::string_view::npos) return make_string(".");
        while (pos > 0 && sv[pos - 1] == '/') --pos;
        return make_string(pos == 0 ? "/" : sv.substr(0, pos));
    });
    define_proc("basename", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("basename", 1, a[0], "string");
        auto sv = as_obj<StringObj>(a[0])->view();
        size_t end = sv.size();
        while (end > 1 && sv[end - 1] == '/') --end;
        auto pos = sv.rfind('/', end - 1);
        auto base = (pos == std::string_view::npos) ? sv.substr(0, end) : (end == 1 && sv[0] == '/' ? sv.substr(0, 1) : sv.substr(pos + 1, end - pos - 1));
        if (nargs >= 2 && !a[1].is_undefined()) {
            if (!is_string(a[1])) wrong_type_arg("basename", 2, a[1], "string");
            auto suf = as_obj<StringObj>(a[1])->view();
            if (base != "/" && base.size() >= suf.size() && base.substr(base.size() - suf.size()) == suf) {
                base = base.substr(0, base.size() - suf.size());
            }
        }
        return make_string(base);
    });
    define_proc("canonicalize-path", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("canonicalize-path", 1, a[0], "string");
        std::string p = as_obj<StringObj>(a[0])->to_std_string();
        char buf[PATH_MAX];
        if (!::realpath(p.c_str(), buf)) syserror("canonicalize-path", errno, p);
        return make_string(buf);
    });

    // Directory streams
    define_proc("directory-stream?", 1, 0, false, [](const SCM* a, size_t) -> SCM { return SCM::from_bool(is_dir(a[0])); });
    define_proc("opendir", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("opendir", 1, a[0], "string");
        std::string p = as_obj<StringObj>(a[0])->to_std_string();
        DIR* d = ::opendir(p.c_str());
        if (!d) syserror("opendir", errno, p);
        return heap_.alloc_scm<DirObj>(d);
    });
    define_proc("readdir", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_dir(a[0])) wrong_type_arg("readdir", 1, a[0], "directory stream");
        auto* d = as_obj<DirObj>(a[0]);
        if (d->closed || !d->dir) misc_error("readdir", "Directory stream is closed");
        struct dirent* ent = ::readdir(d->dir);
        if (!ent) return SCM_EOF;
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
        if (!is_string(a[0])) wrong_type_arg("open-fdes", 1, a[0], "string");
        std::string p = as_obj<StringObj>(a[0])->to_std_string();
        int flags = static_cast<int>(scm_to_int64(a[1], "open-fdes", 2));
        mode_t mode = (nargs >= 3 && !a[2].is_undefined()) ? static_cast<mode_t>(scm_to_int64(a[2], "open-fdes", 3)) : 0666;
        int fd = ::open(p.c_str(), flags, mode);
        if (fd < 0) syserror("open-fdes", errno, p);
        return make_integer(fd);
    });
    define_proc("close-fdes", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int fd = static_cast<int>(scm_to_int64(a[0], "close-fdes", 1));
        if (::close(fd) != 0) syserror("close-fdes", errno);
        return SCM_UNSPECIFIED;
    });
    define_proc("dup->fdes", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        int oldfd = is_port(a[0]) ? as_obj<PortObj>(a[0])->fd : static_cast<int>(scm_to_int64(a[0], "dup->fdes", 1));
        int newfd = (nargs >= 2 && !a[1].is_undefined())
                    ? ::dup2(oldfd, static_cast<int>(scm_to_int64(a[1], "dup->fdes", 2)))
                    : ::dup(oldfd);
        if (newfd < 0) syserror("dup->fdes", errno);
        return make_integer(newfd);
    });
    define_proc("dup2", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        int fd1 = is_port(a[0]) ? as_obj<PortObj>(a[0])->fd : static_cast<int>(scm_to_int64(a[0], "dup2", 1));
        int fd2 = static_cast<int>(scm_to_int64(a[1], "dup2", 2));
        if (::dup2(fd1, fd2) < 0) syserror("dup2", errno);
        return SCM_UNSPECIFIED;
    });
    define_proc("fcntl", 2, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        int fd = is_port(a[0]) ? as_obj<PortObj>(a[0])->fd : static_cast<int>(scm_to_int64(a[0], "fcntl", 1));
        int cmd = static_cast<int>(scm_to_int64(a[1], "fcntl", 2));
        int r = (nargs >= 3 && !a[2].is_undefined())
                ? ::fcntl(fd, cmd, static_cast<int>(scm_to_int64(a[2], "fcntl", 3)))
                : ::fcntl(fd, cmd);
        if (r < 0) syserror("fcntl", errno);
        return make_integer(r);
    });
    define_proc("fsync", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int fd = is_port(a[0]) ? as_obj<PortObj>(a[0])->fd : static_cast<int>(scm_to_int64(a[0], "fsync", 1));
        if (is_port(a[0])) port_flush(as_obj<PortObj>(a[0]));
        if (::fsync(fd) != 0) syserror("fsync", errno);
        return SCM_UNSPECIFIED;
    });
    define_proc("pipe", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        int fds[2];
        if (::pipe(fds) != 0) syserror("pipe", errno);
        return cons(make_file_port(fds[0], "pipe", "r", true),
                    make_file_port(fds[1], "pipe", "w", true));
    });

    // ========================================================================
    // Process / Environment / Signals (posix.c, simpos.c, scmsigs.c)
    // ========================================================================
    define_proc("getenv", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("getenv", 1, a[0], "string");
        const char* val = std::getenv(as_obj<StringObj>(a[0])->to_std_string().c_str());
        return val ? make_string(val) : SCM_BOOL_F;
    });
    define_proc("putenv", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("putenv", 1, a[0], "string");
        std::string s = as_obj<StringObj>(a[0])->to_std_string();
        auto eq = s.find('=');
        if (eq == std::string::npos) {
            ::unsetenv(s.c_str());
        } else {
            ::setenv(s.substr(0, eq).c_str(), s.substr(eq + 1).c_str(), 1);
        }
        return SCM_UNSPECIFIED;
    });
    define_proc("setenv", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("setenv", 1, a[0], "string");
        std::string k = as_obj<StringObj>(a[0])->to_std_string();
        if (a[1].is_false()) { ::unsetenv(k.c_str()); }
        else {
            if (!is_string(a[1])) wrong_type_arg("setenv", 2, a[1], "string or #f");
            ::setenv(k.c_str(), as_obj<StringObj>(a[1])->to_std_string().c_str(), 1);
        }
        return SCM_UNSPECIFIED;
    });
    define_proc("environ", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (nargs >= 1 && !a[0].is_undefined()) {
            // Validate proper list of strings upfront before clearing process environment
            std::vector<std::string> entries;
            SCM cur = a[0];
            while (is_pair(cur)) {
                if (!is_string(car(cur))) wrong_type_arg("environ", 1, a[0], "list of strings");
                entries.push_back(as_obj<StringObj>(car(cur))->to_std_string());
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
        SCM res = SCM_EOL;
        if (environ) {
            for (char** p = environ; *p; ++p) res = cons(make_string(*p), res);
        }
        return scm_reverse_x(res);
    });
    define_proc("system", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (nargs == 0 || a[0].is_undefined()) return SCM::from_bool(std::system(nullptr) != 0);
        if (!is_string(a[0])) wrong_type_arg("system", 1, a[0], "string");
        flush_all_ports();
        return make_integer(std::system(as_obj<StringObj>(a[0])->to_std_string().c_str()));
    });
    define_proc("primitive-fork", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        flush_all_ports();
        pid_t pid = ::fork();
        if (pid < 0) syserror("primitive-fork", errno);
        return make_integer(pid);
    });
    define_proc("waitpid", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        pid_t pid = static_cast<pid_t>(scm_to_int64(a[0], "waitpid", 1));
        int opts = (nargs >= 2 && !a[1].is_undefined()) ? static_cast<int>(scm_to_int64(a[1], "waitpid", 2)) : 0;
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
        return cons(make_integer(r), make_integer(status));
    });
    define_proc("status:exit-val", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int s = static_cast<int>(scm_to_int64(a[0], "status:exit-val", 1));
        return WIFEXITED(s) ? make_integer(WEXITSTATUS(s)) : SCM_BOOL_F;
    });
    define_proc("status:term-sig", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int s = static_cast<int>(scm_to_int64(a[0], "status:term-sig", 1));
        return WIFSIGNALED(s) ? make_integer(WTERMSIG(s)) : SCM_BOOL_F;
    });
    define_proc("status:stop-sig", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int s = static_cast<int>(scm_to_int64(a[0], "status:stop-sig", 1));
        return WIFSTOPPED(s) ? make_integer(WSTOPSIG(s)) : SCM_BOOL_F;
    });
    define_proc("kill", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        pid_t pid = static_cast<pid_t>(scm_to_int64(a[0], "kill", 1));
        int sig = static_cast<int>(scm_to_int64(a[1], "kill", 2));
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
        gid_t gids[128];
        int n = ::getgroups(128, gids);
        if (n < 0) syserror("getgroups", errno);
        auto* v = heap_.alloc<VectorObj>(static_cast<size_t>(n), SCM::from_fixnum(0));
        for (int i = 0; i < n; ++i) v->elts[static_cast<size_t>(i)] = make_integer(gids[i]);
        return SCM::from_obj(v);
    });
    define_proc("getlogin", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        const char* l = ::getlogin();
        return l ? make_string(l) : SCM_BOOL_F;
    });
    define_proc("getpw", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        struct passwd* pw = nullptr;
        if (nargs == 0 || a[0].is_undefined()) { pw = ::getpwent(); }
        else if (is_string(a[0])) { pw = ::getpwnam(as_obj<StringObj>(a[0])->to_std_string().c_str()); }
        else { pw = ::getpwuid(static_cast<uid_t>(scm_to_int64(a[0], "getpw", 1))); }
        if (!pw) misc_error("getpw", "entry not found");
        auto* v = heap_.alloc<VectorObj>(7, SCM_BOOL_F);
        v->elts[0] = make_string(pw->pw_name ? pw->pw_name : "");
        v->elts[1] = make_string(pw->pw_passwd ? pw->pw_passwd : "");
        v->elts[2] = make_integer(pw->pw_uid);
        v->elts[3] = make_integer(pw->pw_gid);
        v->elts[4] = make_string(pw->pw_gecos ? pw->pw_gecos : "");
        v->elts[5] = make_string(pw->pw_dir ? pw->pw_dir : "");
        v->elts[6] = make_string(pw->pw_shell ? pw->pw_shell : "");
        return SCM::from_obj(v);
    });
    define_proc("getgr", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        struct group* gr = nullptr;
        if (nargs == 0 || a[0].is_undefined()) { gr = ::getgrent(); }
        else if (is_string(a[0])) { gr = ::getgrnam(as_obj<StringObj>(a[0])->to_std_string().c_str()); }
        else { gr = ::getgrgid(static_cast<gid_t>(scm_to_int64(a[0], "getgr", 1))); }
        if (!gr) misc_error("getgr", "entry not found");
        auto* v = heap_.alloc<VectorObj>(4, SCM_BOOL_F);
        v->elts[0] = make_string(gr->gr_name ? gr->gr_name : "");
        v->elts[1] = make_string(gr->gr_passwd ? gr->gr_passwd : "");
        v->elts[2] = make_integer(gr->gr_gid);
        SCM mems = SCM_EOL;
        if (gr->gr_mem) {
            for (char** p = gr->gr_mem; *p; ++p) mems = cons(make_string(*p), mems);
        }
        v->elts[3] = scm_reverse_x(mems);
        return SCM::from_obj(v);
    });
    define_proc("uname", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        struct utsname u{};
        if (::uname(&u) != 0) syserror("uname", errno);
        auto* v = heap_.alloc<VectorObj>(5, SCM_BOOL_F);
        v->elts[0] = make_string(u.sysname);
        v->elts[1] = make_string(u.nodename);
        v->elts[2] = make_string(u.release);
        v->elts[3] = make_string(u.version);
        v->elts[4] = make_string(u.machine);
        return SCM::from_obj(v);
    });
    define_proc("gethostname", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        char buf[256];
        if (::gethostname(buf, sizeof(buf)) != 0) syserror("gethostname", errno);
        buf[sizeof(buf) - 1] = '\0';
        return make_string(buf);
    });
    define_proc("sleep", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        unsigned int s = static_cast<unsigned int>(scm_to_uint64(a[0], "sleep", 1));
        unsigned int rem = ::sleep(s);
        check_pending_signals();
        return make_uinteger(rem);
    });
    define_proc("usleep", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        useconds_t us = static_cast<useconds_t>(scm_to_uint64(a[0], "usleep", 1));
        ::usleep(us);
        check_pending_signals();
        return make_integer(0);
    });
    define_proc("alarm", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return make_uinteger(::alarm(static_cast<unsigned int>(scm_to_uint64(a[0], "alarm", 1))));
    });
    define_proc("raise", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int sig = static_cast<int>(scm_to_int64(a[0], "raise", 1));
        if (::raise(sig) != 0) syserror("raise", errno);
        materialize_pending_signals();
        check_pending_signals();
        return SCM_UNSPECIFIED;
    });
    sig_handlers.assign(MAX_SIGNALS, SCM_BOOL_F);
    define_proc("sigaction", 1, 3, false, [this](const SCM* a, size_t nargs) -> SCM {
        int sig = static_cast<int>(scm_to_int64(a[0], "sigaction", 1));
        if (nargs >= 4 && !a[3].is_undefined() && !a[3].is_false() && !is_a<ThreadObj>(a[3], ObjTag::Thread)) {
            wrong_type_arg("sigaction", 4, a[3], "thread");
        }
        struct sigaction old{};
        auto prev_handler_scm = [&](const struct sigaction& o) -> SCM {
            if (sig > 0 && static_cast<size_t>(sig) < MAX_SIGNALS) {
                size_t usig = static_cast<size_t>(sig);
                if (o.sa_handler == guile_cpp_signal_handler) {
                    if (g_sig_owner[usig] == this && usig < sig_handlers.size() && is_procedure(sig_handlers[usig])) {
                        return sig_handlers[usig];
                    }
                    // Trampoline installed by another live VM: report original OS disposition rather than raw C fn ptr
                    if (g_process_sig_saved[usig]) {
                        return make_integer(reinterpret_cast<intptr_t>(g_process_sig_orig[usig].sa_handler));
                    }
                    return make_integer(reinterpret_cast<intptr_t>(SIG_DFL));
                }
            }
            return make_integer(reinterpret_cast<intptr_t>(o.sa_handler));
        };
        if (nargs == 1 || a[1].is_undefined()) {
            if (::sigaction(sig, nullptr, &old) != 0) syserror("sigaction", errno);
            return cons(prev_handler_scm(old), make_integer(old.sa_flags));
        }
        // Snapshot any already-received OS signal with its active handler BEFORE changing disposition!
        materialize_pending_signals();
        struct sigaction sa{};
        SCM new_scm_handler = SCM_BOOL_F;
        bool restoring_orig = false;
        if (is_exact_integer(a[1])) {
            int64_t h = scm_to_int64(a[1], "sigaction", 2);
            if (h != reinterpret_cast<intptr_t>(SIG_DFL) && h != reinterpret_cast<intptr_t>(SIG_IGN)) {
                out_of_range("sigaction", a[1]);
            }
            sa.sa_handler = reinterpret_cast<void(*)(int)>(static_cast<intptr_t>(h));
            sigemptyset(&sa.sa_mask);
            sa.sa_flags = (nargs >= 3 && !a[2].is_undefined()) ? static_cast<int>(scm_to_int64(a[2], "sigaction", 3)) : 0;
        } else if (a[1].is_false()) {
            restoring_orig = true;
            if (sig > 0 && static_cast<size_t>(sig) < MAX_SIGNALS && g_process_sig_saved[static_cast<size_t>(sig)]) {
                sa = g_process_sig_orig[static_cast<size_t>(sig)];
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
            sa.sa_flags = (nargs >= 3 && !a[2].is_undefined()) ? static_cast<int>(scm_to_int64(a[2], "sigaction", 3)) : 0;
            new_scm_handler = a[1];
        } else {
            wrong_type_arg("sigaction", 2, a[1], "procedure or integer");
        }
        if (::sigaction(sig, &sa, &old) != 0) syserror("sigaction", errno);
        SCM prev = prev_handler_scm(old);
        if (sig > 0 && static_cast<size_t>(sig) < MAX_SIGNALS) {
            size_t usig = static_cast<size_t>(sig);
            if (!restoring_orig && !g_process_sig_saved[usig] && old.sa_handler != guile_cpp_signal_handler) {
                g_process_sig_orig[usig] = old;
                g_process_sig_saved[usig] = true;
            }
            if (sig_handlers.size() < MAX_SIGNALS) sig_handlers.resize(MAX_SIGNALS, SCM_BOOL_F);
            sig_handlers[usig] = new_scm_handler;
            sig_handler_gen[usig] = next_sig_gen++;
            if (is_procedure(new_scm_handler)) {
                g_sig_owner[usig] = this;
            } else if (restoring_orig) {
                g_sig_owner[usig] = nullptr;
                g_process_sig_saved[usig] = false;
                g_sig_pending[usig] = 0;
            } else {
                // Explicit SIG_DFL / SIG_IGN installed by this VM
                g_sig_owner[usig] = this;
                g_sig_pending[usig] = 0;
            }
        }
        return cons(prev, make_integer(old.sa_flags));
    });
    define_proc("restore-signals", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        // Snapshot any already-arrived signals with their installed handlers BEFORE resetting OS dispositions!
        materialize_pending_signals();
        restore_all_signals(false);
        sig_handlers.assign(MAX_SIGNALS, SCM_BOOL_F);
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
        if (!is_string(a[0])) wrong_type_arg("execl", 1, a[0], "string");
        std::string path = as_obj<StringObj>(a[0])->to_std_string();
        std::vector<std::string> storage;
        SCM rest = nargs > 1 ? a[1] : SCM_EOL;
        while (is_pair(rest)) {
            if (!is_string(car(rest))) wrong_type_arg("execl", 2, car(rest), "string");
            storage.push_back(as_obj<StringObj>(car(rest))->to_std_string());
            rest = cdr(rest);
        }
        std::vector<char*> argv;
        for (auto& s : storage) argv.push_back(s.data());
        argv.push_back(nullptr);
        ::execv(path.c_str(), argv.data());
        syserror("execl", errno);
    });
    define_proc("execlp", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("execlp", 1, a[0], "string");
        std::string file = as_obj<StringObj>(a[0])->to_std_string();
        std::vector<std::string> storage;
        SCM rest = nargs > 1 ? a[1] : SCM_EOL;
        while (is_pair(rest)) {
            if (!is_string(car(rest))) wrong_type_arg("execlp", 2, car(rest), "string");
            storage.push_back(as_obj<StringObj>(car(rest))->to_std_string());
            rest = cdr(rest);
        }
        std::vector<char*> argv;
        for (auto& s : storage) argv.push_back(s.data());
        argv.push_back(nullptr);
        ::execvp(file.c_str(), argv.data());
        syserror("execlp", errno);
    });
    define_proc("execle", 2, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("execle", 1, a[0], "string");
        std::string path = as_obj<StringObj>(a[0])->to_std_string();
        std::vector<std::string> env_storage;
        for (SCM e = a[1]; is_pair(e); e = cdr(e)) {
            if (!is_string(car(e))) wrong_type_arg("execle", 2, car(e), "list of strings");
            env_storage.push_back(as_obj<StringObj>(car(e))->to_std_string());
        }
        std::vector<std::string> arg_storage;
        SCM rest = nargs > 2 ? a[2] : SCM_EOL;
        while (is_pair(rest)) {
            if (!is_string(car(rest))) wrong_type_arg("execle", 3, car(rest), "string");
            arg_storage.push_back(as_obj<StringObj>(car(rest))->to_std_string());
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

        auto item_fd = [this](SCM x, int pos) -> int {
            if (is_port(x)) {
                auto* pt = as_obj<PortObj>(x);
                if (pt->closed || pt->fd < 0) wrong_type_arg("select", pos, x, "open file port");
                return pt->fd;
            }
            return static_cast<int>(scm_to_int64(x, "select", pos));
        };

        bool has_buffered_read = false;

        auto fill_set = [&](SCM col, fd_set* fds, int pos, bool check_buffered) {
            auto handle_item = [&](SCM item) {
                int fd = item_fd(item, pos);
                if (check_buffered && is_port(item) && port_has_buffered_input(as_obj<PortObj>(item))) {
                    has_buffered_read = true;
                }
                if (fd >= 0 && fd < FD_SETSIZE) {
                    FD_SET(fd, fds);
                    if (fd > max_fd) max_fd = fd;
                }
            };
            if (is_vector(col)) {
                for (SCM item : as_obj<VectorObj>(col)->elts) {
                    handle_item(item);
                }
            } else {
                SCM cur = col;
                while (is_pair(cur)) {
                    handle_item(car(cur));
                    cur = cdr(cur);
                }
                if (!cur.is_null()) wrong_type_arg("select", pos, col, "list or vector");
            }
        };

        fill_set(a[0], &rfds, 1, true);
        fill_set(a[1], &wfds, 2, false);
        fill_set(a[2], &efds, 3, false);

        struct timeval tv{};
        struct timeval* tvp = nullptr;
        if (nargs >= 4 && !a[3].is_undefined() && !a[3].is_false()) {
            bool has_usec = (nargs >= 5 && !a[4].is_undefined() && !a[4].is_false());
            int64_t sec_i = 0;
            int64_t usec_i = 0;
            if (has_usec) {
                if (!is_exact_integer(a[3])) wrong_type_arg("select", 4, a[3], "integer");
                sec_i = scm_to_int64(a[3], "select", 4);
                usec_i = scm_to_int64(a[4], "select", 5);
                if (sec_i < 0 || usec_i < 0) syserror("select", EINVAL);
                if (usec_i >= 1000000) { sec_i += usec_i / 1000000; usec_i %= 1000000; }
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
                    sec_i = static_cast<int64_t>(whole);
                    usec_i = static_cast<int64_t>(std::llround((dsec - whole) * 1000000.0));
                    if (usec_i >= 1000000) { sec_i += usec_i / 1000000; usec_i %= 1000000; }
                }
            }
            tv.tv_sec = static_cast<time_t>(sec_i);
            tv.tv_usec = static_cast<suseconds_t>(usec_i);
            tvp = &tv;
        }
        if (has_buffered_read) {
            // At least one input port already has buffered unread bytes in userspace:
            // poll OS descriptors non-blockingly so other ready descriptors are included too.
            tv.tv_sec = 0;
            tv.tv_usec = 0;
            tvp = &tv;
        }

        int rc = ::select(max_fd + 1, &rfds, &wfds, &efds, tvp);
        if (rc < 0) {
            int saved_errno = errno;
            check_pending_signals();
            syserror("select", saved_errno);
        }
        check_pending_signals();

        auto collect = [&](SCM col, const fd_set* fds, int pos, bool include_buffered) -> SCM {
            std::vector<SCM> out;
            auto maybe_push = [&](SCM item) {
                int fd = item_fd(item, pos);
                bool ready = (fd >= 0 && fd < FD_SETSIZE && FD_ISSET(fd, fds));
                if (!ready && include_buffered && is_port(item) && port_has_buffered_input(as_obj<PortObj>(item))) {
                    ready = true;
                }
                if (ready) out.push_back(item);
            };
            if (is_vector(col)) {
                for (SCM item : as_obj<VectorObj>(col)->elts) {
                    maybe_push(item);
                }
            } else {
                SCM cur = col;
                while (is_pair(cur)) {
                    maybe_push(car(cur));
                    cur = cdr(cur);
                }
            }
            if (is_vector(col)) {
                return heap_.alloc_scm<VectorObj>(std::move(out));
            }
            return list_n(out.data(), out.size());
        };

        return list3(collect(a[0], &rfds, 1, true), collect(a[1], &wfds, 2, false), collect(a[2], &efds, 3, false));
    });
}

} // namespace guile
