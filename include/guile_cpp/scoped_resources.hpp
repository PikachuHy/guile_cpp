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

// Shared move-only RAII resource guards & validated OS boundary value types.
// Eliminates raw fd / DIR* / dlopen leaks on Scheme throw / OOM, signed overflow UB
// in port line/column tracking, out-of-range struct tm UB in strftime, and truncated
// sockaddr reads.

#pragma once

#include <cerrno>
#include <climits>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <dlfcn.h>
#include <limits>
#include <optional>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <unistd.h>

namespace guile {

// Move-only RAII POSIX file descriptor guard.
class ScopedFd {
    int fd_ = -1;
public:
    ScopedFd() noexcept = default;
    explicit ScopedFd(int fd) noexcept : fd_(fd) {}
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
    ScopedFd(ScopedFd&& o) noexcept : fd_(o.fd_) { o.fd_ = -1; }
    ScopedFd& operator=(ScopedFd&& o) noexcept {
        if (this != &o) {
            reset(o.fd_);
            o.fd_ = -1;
        }
        return *this;
    }
    ~ScopedFd() noexcept { reset(); }

    int get() const noexcept { return fd_; }
    bool valid() const noexcept { return fd_ >= 0; }
    explicit operator bool() const noexcept { return fd_ >= 0; }

    int release() noexcept {
        int r = fd_;
        fd_ = -1;
        return r;
    }
    void reset(int new_fd = -1) noexcept {
        if (fd_ == new_fd) return;
        if (fd_ >= 0) {
            int saved = errno;
            ::close(fd_);
            errno = saved;
        }
        fd_ = new_fd;
    }
    int close_checked() noexcept {
        if (fd_ < 0) return 0;
        int r = ::close(fd_);
        fd_ = -1;
        return r;
    }
};

// Move-only RAII DIR* guard.
class ScopedDir {
    DIR* dir_ = nullptr;
public:
    ScopedDir() noexcept = default;
    explicit ScopedDir(DIR* d) noexcept : dir_(d) {}
    ScopedDir(const ScopedDir&) = delete;
    ScopedDir& operator=(const ScopedDir&) = delete;
    ScopedDir(ScopedDir&& o) noexcept : dir_(o.dir_) { o.dir_ = nullptr; }
    ScopedDir& operator=(ScopedDir&& o) noexcept {
        if (this != &o) {
            reset(o.dir_);
            o.dir_ = nullptr;
        }
        return *this;
    }
    ~ScopedDir() noexcept { reset(); }

    DIR* get() const noexcept { return dir_; }
    explicit operator bool() const noexcept { return dir_ != nullptr; }

    DIR* release() noexcept {
        DIR* r = dir_;
        dir_ = nullptr;
        return r;
    }
    void reset(DIR* d = nullptr) noexcept {
        if (dir_ == d) return;
        if (dir_) {
            int saved = errno;
            ::closedir(dir_);
            errno = saved;
        }
        dir_ = d;
    }
};

// Move-only RAII dlopen handle guard.
class ScopedDlHandle {
    void* handle_ = nullptr;
public:
    ScopedDlHandle() noexcept = default;
    explicit ScopedDlHandle(void* h) noexcept : handle_(h) {}
    ScopedDlHandle(const ScopedDlHandle&) = delete;
    ScopedDlHandle& operator=(const ScopedDlHandle&) = delete;
    ScopedDlHandle(ScopedDlHandle&& o) noexcept : handle_(o.handle_) { o.handle_ = nullptr; }
    ScopedDlHandle& operator=(ScopedDlHandle&& o) noexcept {
        if (this != &o) {
            reset(o.handle_);
            o.handle_ = nullptr;
        }
        return *this;
    }
    ~ScopedDlHandle() noexcept { reset(); }

    void* get() const noexcept { return handle_; }
    explicit operator bool() const noexcept { return handle_ != nullptr; }

    void* release() noexcept {
        void* r = handle_;
        handle_ = nullptr;
        return r;
    }
    void reset(void* h = nullptr) noexcept {
        if (handle_ == h) return;
        if (handle_) ::dlclose(handle_);
        handle_ = h;
    }
};

// Validated bounds-checked view over a POSIX sockaddr + socklen_t.
struct SockAddrView {
    const struct sockaddr* sa = nullptr;
    socklen_t len = 0;

    bool has_family() const noexcept {
        return sa != nullptr && len >= static_cast<socklen_t>(offsetof(struct sockaddr, sa_family) + sizeof(sa->sa_family));
    }
    sa_family_t family() const noexcept {
        return has_family() ? sa->sa_family : static_cast<sa_family_t>(AF_UNSPEC);
    }
    const struct sockaddr_in* as_inet() const noexcept {
        if (!has_family() || sa->sa_family != AF_INET || len < static_cast<socklen_t>(sizeof(struct sockaddr_in))) {
            return nullptr;
        }
        return reinterpret_cast<const struct sockaddr_in*>(sa);
    }
    const struct sockaddr_in6* as_inet6() const noexcept {
        if (!has_family() || sa->sa_family != AF_INET6 || len < static_cast<socklen_t>(sizeof(struct sockaddr_in6))) {
            return nullptr;
        }
        return reinterpret_cast<const struct sockaddr_in6*>(sa);
    }
    std::optional<std::string_view> unix_path() const noexcept {
        if (!has_family() || sa->sa_family != AF_UNIX) return std::nullopt;
        constexpr size_t kPathOff = offsetof(struct sockaddr_un, sun_path);
        const auto* un = reinterpret_cast<const struct sockaddr_un*>(sa);
        if (static_cast<size_t>(len) <= kPathOff) return std::string_view{};
        size_t avail = static_cast<size_t>(len) - kPathOff;
        if (avail > sizeof(un->sun_path)) avail = sizeof(un->sun_path);
        size_t slen = ::strnlen(un->sun_path, avail);
        return std::string_view(un->sun_path, slen);
    }
};

// Move-disabled RAII signal-ignore guard (e.g. SIGPIPE suppression during GC port finalization).
class ScopedSigIgnore {
    int sig_ = 0;
    struct sigaction old_{};
    bool installed_ = false;
public:
    explicit ScopedSigIgnore(int sig) noexcept : sig_(sig) {
        int saved = errno;
        struct sigaction ign{};
        ign.sa_handler = SIG_IGN;
        sigemptyset(&ign.sa_mask);
        ign.sa_flags = 0;
        installed_ = (::sigaction(sig_, &ign, &old_) == 0);
        errno = saved;
    }
    ~ScopedSigIgnore() noexcept {
        if (installed_) {
            int saved = errno;
            ::sigaction(sig_, &old_, nullptr);
            errno = saved;
        }
    }
    ScopedSigIgnore(const ScopedSigIgnore&) = delete;
    ScopedSigIgnore& operator=(const ScopedSigIgnore&) = delete;
};

// Validate POSIX struct tm fields before passing to std::strftime (prevents libc OOB/UB).
inline bool is_valid_strftime_tm(const struct tm& t) noexcept {
    return t.tm_sec >= 0 && t.tm_sec <= 60 &&
           t.tm_min >= 0 && t.tm_min <= 59 &&
           t.tm_hour >= 0 && t.tm_hour <= 23 &&
           t.tm_mday >= 0 && t.tm_mday <= 31 &&
           t.tm_mon >= 0 && t.tm_mon <= 11 &&
           t.tm_wday >= 0 && t.tm_wday <= 6 &&
           t.tm_yday >= 0 && t.tm_yday <= 365 &&
           t.tm_year >= INT_MIN + 1902 && t.tm_year <= INT_MAX - 1901;
}

// Generic EINTR retry loop for blocking POSIX syscalls returning < 0 on error.
template <typename Fn, typename OnEintr>
inline auto retry_eintr(Fn&& fn, OnEintr&& on_eintr) {
    while (true) {
        auto rc = fn();
        if (rc < 0 && errno == EINTR) {
            on_eintr();
            continue;
        }
        return rc;
    }
}

} // namespace guile
