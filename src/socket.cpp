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
#include <sys/socket.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>
#include <climits>
#include <cstring>

namespace guile {

namespace {

int socket_to_int(SCM x, const char* subr, int pos) {
    return scm_to_c_int_checked(vm(), x, subr, pos);
}

uint32_t socket_to_uint32(SCM x, const char* subr, int pos) {
    uint64_t v = scm_to_uint64(x, subr, pos);
    if (v > 0xFFFFFFFFULL) vm().out_of_range(subr, x);
    return static_cast<uint32_t>(v);
}

std::string socket_to_cstr(SCM x, const char* subr, int pos) {
    return scm_to_cstr_no_nul(vm(), x, subr, pos);
}

int port_or_fd(SCM x, const char* subr, int pos) {
    if (is_port(x)) {
        auto* p = as_obj<PortObj>(x);
        if (p->closed || p->fd < 0) vm().wrong_type_arg(subr, pos, x, "open file port");
        return p->fd;
    }
    return socket_to_int(x, subr, pos);
}

void bigint_to_ipv6_bytes(SCM num, uint8_t out[16], const char* subr, int pos) {
    uint64_t scratch = 0;
    BigIntView z = scm_to_bigint_view(num, scratch, subr, pos);
    if (!BigInt::to_be_bytes(z, out, 16)) {
        vm().out_of_range(subr, num);
    }
}

SCM ipv6_bytes_to_scm(const uint8_t in[16]) {
    return scm_from_bigint(BigInt::from_be_bytes(in, 16));
}

// Convert either a socket-address vector OR (fam arg1 [arg2 ...]) into sockaddr_storage
socklen_t fill_sockaddr(const SCM* args, size_t nargs, struct sockaddr_storage* ss, const char* subr) {
    std::memset(ss, 0, sizeof(*ss));
    ScmRootVec fields(vm().heap());
    if (nargs == 1 && is_vector(args[0])) {
        auto* vec = as_obj<VectorObj>(args[0]);
        fields.assign(vec->elts.begin(), vec->elts.end());
    } else {
        fields.assign(args, args + nargs);
    }
    if (fields.empty()) vm().wrong_num_args(subr);
    int fam = socket_to_int(fields[0], subr, 1);
    if (fam == AF_INET) {
        if (fields.size() != 3) vm().wrong_num_args(subr);
        auto* sin = reinterpret_cast<struct sockaddr_in*>(ss);
        sin->sin_family = AF_INET;
        uint32_t addr = socket_to_uint32(fields[1], subr, 2);
        uint64_t port = scm_to_uint64(fields[2], subr, 3);
        if (port > 0xFFFFULL) vm().out_of_range(subr, fields[2]);
        sin->sin_addr.s_addr = htonl(addr);
        sin->sin_port = htons(static_cast<uint16_t>(port));
        return sizeof(struct sockaddr_in);
    }
    if (fam == AF_INET6) {
        if (fields.size() < 3 || fields.size() > 5) vm().wrong_num_args(subr);
        auto* sin6 = reinterpret_cast<struct sockaddr_in6*>(ss);
        sin6->sin6_family = AF_INET6;
        bigint_to_ipv6_bytes(fields[1], sin6->sin6_addr.s6_addr, subr, 2);
        uint64_t port = scm_to_uint64(fields[2], subr, 3);
        if (port > 0xFFFFULL) vm().out_of_range(subr, fields[2]);
        sin6->sin6_port = htons(static_cast<uint16_t>(port));
        if (fields.size() >= 4) sin6->sin6_flowinfo = socket_to_uint32(fields[3], subr, 4);
        if (fields.size() >= 5) sin6->sin6_scope_id = socket_to_uint32(fields[4], subr, 5);
        return sizeof(struct sockaddr_in6);
    }
    if (fam == AF_UNIX) {
        if (fields.size() != 2) vm().wrong_num_args(subr);
        std::string path = socket_to_cstr(fields[1], subr, 2);
        auto* sun = reinterpret_cast<struct sockaddr_un*>(ss);
        sun->sun_family = AF_UNIX;
        if (path.size() >= sizeof(sun->sun_path)) {
            HandleScope hs(vm().heap());
            Handle h_path = hs.create(fields[1]);
            vm().misc_error(subr, "unix address path too long: ~A", vm().list1(h_path));
        }
        std::memcpy(sun->sun_path, path.c_str(), path.size() + 1);
        return static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + path.size() + 1);
    }
    vm().misc_error(subr, "unsupported address family");
}

SCM sockaddr_to_scm(const struct sockaddr* sa, socklen_t len) {
    auto& v = vm();
    HandleScope hs(v.heap());
    auto set_v = [&](VectorObj* vec, size_t idx, SCM val) {
        vec->elts.set(v.heap(), vec, idx, val);
    };
    SockAddrView sav{sa, len};
    if (!sav.has_family()) return v.make_vector(1, v.make_integer(AF_UNSPEC));
    if (const auto* sin = sav.as_inet()) {
        auto* vec = v.heap().alloc<VectorObj>(3, SCM_BOOL_F);
        Handle h_vec = hs.create(SCM::from_obj(vec));
        set_v(vec, 0, v.make_integer(AF_INET));
        set_v(vec, 1, v.make_uinteger(ntohl(sin->sin_addr.s_addr)));
        set_v(vec, 2, v.make_uinteger(ntohs(sin->sin_port)));
        return h_vec.get();
    }
    if (const auto* sin6 = sav.as_inet6()) {
        auto* vec = v.heap().alloc<VectorObj>(5, SCM_BOOL_F);
        Handle h_vec = hs.create(SCM::from_obj(vec));
        set_v(vec, 0, v.make_integer(AF_INET6));
        set_v(vec, 1, ipv6_bytes_to_scm(sin6->sin6_addr.s6_addr));
        set_v(vec, 2, v.make_uinteger(ntohs(sin6->sin6_port)));
        set_v(vec, 3, v.make_uinteger(sin6->sin6_flowinfo));
        set_v(vec, 4, v.make_uinteger(sin6->sin6_scope_id));
        return h_vec.get();
    }
    if (auto up = sav.unix_path()) {
        auto* vec = v.heap().alloc<VectorObj>(2, SCM_BOOL_F);
        Handle h_vec = hs.create(SCM::from_obj(vec));
        set_v(vec, 0, v.make_integer(AF_UNIX));
        set_v(vec, 1, v.make_string(*up));
        return h_vec.get();
    }
    return v.make_vector(1, v.make_integer(sav.family()));
}

} // namespace

void VM::init_socket() {
    define("AF_UNSPEC", make_integer(AF_UNSPEC));
    define("AF_UNIX",   make_integer(AF_UNIX));
    define("AF_INET",   make_integer(AF_INET));
    define("AF_INET6",  make_integer(AF_INET6));
    define("PF_UNSPEC", make_integer(PF_UNSPEC));
    define("PF_UNIX",   make_integer(PF_UNIX));
    define("PF_INET",   make_integer(PF_INET));
    define("PF_INET6",  make_integer(PF_INET6));
    define("SOCK_STREAM", make_integer(SOCK_STREAM));
    define("SOCK_DGRAM",  make_integer(SOCK_DGRAM));
    define("SOCK_RAW",    make_integer(SOCK_RAW));
    define("SOL_SOCKET",  make_integer(SOL_SOCKET));
    define("SO_REUSEADDR", make_integer(SO_REUSEADDR));
    define("SO_KEEPALIVE", make_integer(SO_KEEPALIVE));
    define("SO_BROADCAST", make_integer(SO_BROADCAST));
    define("SO_LINGER",    make_integer(SO_LINGER));
    define("SO_SNDBUF",    make_integer(SO_SNDBUF));
    define("SO_RCVBUF",    make_integer(SO_RCVBUF));
    define("SO_ERROR",     make_integer(SO_ERROR));
    define("SO_TYPE",      make_integer(SO_TYPE));
    define("INADDR_ANY",       make_uinteger(INADDR_ANY));
    define("INADDR_LOOPBACK",  make_uinteger(INADDR_LOOPBACK));
    define("INADDR_BROADCAST", make_uinteger(INADDR_BROADCAST));
    define("INADDR_NONE",      make_uinteger(INADDR_NONE));
    define("MSG_OOB",      make_integer(MSG_OOB));
    define("MSG_PEEK",     make_integer(MSG_PEEK));
    define("MSG_DONTROUTE", make_integer(MSG_DONTROUTE));
    define("SHUT_RD",   make_integer(SHUT_RD));
    define("SHUT_WR",   make_integer(SHUT_WR));
    define("SHUT_RDWR", make_integer(SHUT_RDWR));

    define_proc("htons", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        uint64_t v = scm_to_uint64(a[0], "htons", 1);
        if (v > 0xFFFFULL) out_of_range("htons", a[0]);
        return make_uinteger(htons(static_cast<uint16_t>(v)));
    });
    define_proc("ntohs", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        uint64_t v = scm_to_uint64(a[0], "ntohs", 1);
        if (v > 0xFFFFULL) out_of_range("ntohs", a[0]);
        return make_uinteger(ntohs(static_cast<uint16_t>(v)));
    });
    define_proc("htonl", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        uint64_t v = scm_to_uint64(a[0], "htonl", 1);
        if (v > 0xFFFFFFFFULL) out_of_range("htonl", a[0]);
        return make_uinteger(htonl(static_cast<uint32_t>(v)));
    });
    define_proc("ntohl", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        uint64_t v = scm_to_uint64(a[0], "ntohl", 1);
        if (v > 0xFFFFFFFFULL) out_of_range("ntohl", a[0]);
        return make_uinteger(ntohl(static_cast<uint32_t>(v)));
    });
    define_proc("inet-aton", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string s = socket_to_cstr(a[0], "inet-aton", 1);
        struct in_addr addr{};
        if (::inet_aton(s.c_str(), &addr) == 0) return SCM_BOOL_F;
        return make_uinteger(ntohl(addr.s_addr));
    });
    define_proc("inet-ntoa", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        uint32_t v = socket_to_uint32(a[0], "inet-ntoa", 1);
        struct in_addr addr{};
        addr.s_addr = htonl(v);
        char buf[INET_ADDRSTRLEN]{};
        if (!::inet_ntop(AF_INET, &addr, buf, sizeof(buf))) syserror("inet-ntoa", errno);
        return make_string(buf);
    });
    define_proc("inet-pton", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        int af = socket_to_int(a[0], "inet-pton", 1);
        std::string s = socket_to_cstr(a[1], "inet-pton", 2);
        if (af == AF_INET) {
            struct in_addr addr{};
            if (::inet_pton(af, s.c_str(), &addr) != 1) misc_error("inet-pton", "invalid IPv4 address");
            return make_uinteger(ntohl(addr.s_addr));
        }
        if (af == AF_INET6) {
            uint8_t buf[16];
            if (::inet_pton(af, s.c_str(), buf) != 1) misc_error("inet-pton", "invalid IPv6 address");
            return ipv6_bytes_to_scm(buf);
        }
        misc_error("inet-pton", "unsupported address family");
    });
    define_proc("inet-ntop", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        int af = socket_to_int(a[0], "inet-ntop", 1);
        char buf[INET6_ADDRSTRLEN];
        if (af == AF_INET) {
            uint32_t v = socket_to_uint32(a[1], "inet-ntop", 2);
            struct in_addr addr{};
            addr.s_addr = htonl(v);
            if (!::inet_ntop(af, &addr, buf, sizeof(buf))) syserror("inet-ntop", errno);
            return make_string(buf);
        }
        if (af == AF_INET6) {
            uint8_t raw[16]{};
            bigint_to_ipv6_bytes(a[1], raw, "inet-ntop", 2);
            if (!::inet_ntop(af, raw, buf, sizeof(buf))) syserror("inet-ntop", errno);
            return make_string(buf);
        }
        misc_error("inet-ntop", "unsupported address family");
    });

    // Socket address constructors & accessors
    define_proc("make-socket-address", 1, 0, true, [](const SCM* a, size_t nargs) -> SCM {
        std::vector<SCM> all;
        all.push_back(a[0]);
        SCM rest = nargs > 1 ? a[1] : SCM_EOL;
        while (is_pair(rest)) { all.push_back(car(rest)); rest = cdr(rest); }
        struct sockaddr_storage ss{};
        socklen_t len = fill_sockaddr(all.data(), all.size(), &ss, "make-socket-address");
        return sockaddr_to_scm(reinterpret_cast<const struct sockaddr*>(&ss), len);
    });
    define_proc("sockaddr:fam", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_vector(a[0]) || as_obj<VectorObj>(a[0])->elts.empty()) wrong_type_arg("sockaddr:fam", 1, a[0], "socket address");
        return as_obj<VectorObj>(a[0])->elts[0];
    });
    define_proc("sockaddr:addr", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_vector(a[0]) || as_obj<VectorObj>(a[0])->elts.size() < 2) wrong_type_arg("sockaddr:addr", 1, a[0], "socket address");
        auto* vo = as_obj<VectorObj>(a[0]);
        int fam = socket_to_int(vo->elts[0], "sockaddr:addr", 1);
        if (fam != AF_INET && fam != AF_INET6) misc_error("sockaddr:addr", "bad address family");
        return vo->elts[1];
    });
    define_proc("sockaddr:port", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_vector(a[0]) || as_obj<VectorObj>(a[0])->elts.size() < 3) wrong_type_arg("sockaddr:port", 1, a[0], "socket address");
        auto* vo = as_obj<VectorObj>(a[0]);
        int fam = socket_to_int(vo->elts[0], "sockaddr:port", 1);
        if (fam != AF_INET && fam != AF_INET6) misc_error("sockaddr:port", "bad address family");
        return vo->elts[2];
    });
    define_proc("sockaddr:flowinfo", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_vector(a[0]) || as_obj<VectorObj>(a[0])->elts.size() < 4) wrong_type_arg("sockaddr:flowinfo", 1, a[0], "socket address");
        auto* vo = as_obj<VectorObj>(a[0]);
        int fam = socket_to_int(vo->elts[0], "sockaddr:flowinfo", 1);
        if (fam != AF_INET6) misc_error("sockaddr:flowinfo", "bad address family");
        return vo->elts[3];
    });
    define_proc("sockaddr:scopeid", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_vector(a[0]) || as_obj<VectorObj>(a[0])->elts.size() < 5) wrong_type_arg("sockaddr:scopeid", 1, a[0], "socket address");
        auto* vo = as_obj<VectorObj>(a[0]);
        int fam = socket_to_int(vo->elts[0], "sockaddr:scopeid", 1);
        if (fam != AF_INET6) misc_error("sockaddr:scopeid", "bad address family");
        return vo->elts[4];
    });
    define_proc("sockaddr:path", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_vector(a[0]) || as_obj<VectorObj>(a[0])->elts.size() < 2) wrong_type_arg("sockaddr:path", 1, a[0], "socket address");
        auto* vo = as_obj<VectorObj>(a[0]);
        int fam = socket_to_int(vo->elts[0], "sockaddr:path", 1);
        if (fam != AF_UNIX) misc_error("sockaddr:path", "bad address family");
        return vo->elts[1];
    });

    define_proc("socket", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        int dom = socket_to_int(a[0], "socket", 1);
        int type = socket_to_int(a[1], "socket", 2);
        int proto = socket_to_int(a[2], "socket", 3);
        ScopedFd fd(::socket(dom, type, proto));
        if (!fd) syserror("socket", errno);
        SCM p = make_file_port(fd.get(), "socket", "r+0", true);
        fd.release();
        return p;
    });
    define_proc("socketpair", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        int dom = socket_to_int(a[0], "socketpair", 1);
        int type = socket_to_int(a[1], "socketpair", 2);
        int proto = socket_to_int(a[2], "socketpair", 3);
        int fds[2];
        if (::socketpair(dom, type, proto, fds) != 0) syserror("socketpair", errno);
        ScopedFd fd0(fds[0]);
        ScopedFd fd1(fds[1]);
        HandleScope hs(heap_);
        SCM raw_p0 = make_file_port(fd0.get(), "socket", "r+0", true);
        fd0.release();
        Handle h_p0 = hs.create(raw_p0);
        SCM raw_p1 = make_file_port(fd1.get(), "socket", "r+0", true);
        fd1.release();
        Handle h_p1 = hs.create(raw_p1);
        return cons(h_p0, h_p1);
    });
    define_proc("bind", 2, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        int fd = port_or_fd(a[0], "bind", 1);
        ScmRootVec addr_args(heap_);
        addr_args.push_back(a[1]);
        SCM rest = nargs > 2 ? a[2] : SCM_EOL;
        while (is_pair(rest)) { addr_args.push_back(car(rest)); rest = cdr(rest); }
        struct sockaddr_storage ss{};
        socklen_t len = fill_sockaddr(addr_args.data(), addr_args.size(), &ss, "bind");
        if (::bind(fd, reinterpret_cast<const struct sockaddr*>(&ss), len) != 0) syserror("bind", errno);
        return SCM_UNSPECIFIED;
    });
    define_proc("listen", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        int fd = port_or_fd(a[0], "listen", 1);
        int backlog = socket_to_int(a[1], "listen", 2);
        if (::listen(fd, backlog) != 0) syserror("listen", errno);
        return SCM_UNSPECIFIED;
    });
    define_proc("accept", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_sock = hs.create(a[0]);
        struct sockaddr_storage ss{};
        socklen_t len = sizeof(ss);
        int nfd_raw = retry_eintr([&]() {
            int fd = port_or_fd(h_sock.get(), "accept", 1);
            len = sizeof(ss);
            return ::accept(fd, reinterpret_cast<struct sockaddr*>(&ss), &len);
        }, [&]() { check_pending_signals(); });
        ScopedFd nfd(nfd_raw);
        if (!nfd) syserror("accept", errno);
        SCM raw_port = make_file_port(nfd.get(), "socket", "r+0", true);
        nfd.release();
        Handle h_port = hs.create(raw_port);
        Handle h_sa = hs.create(sockaddr_to_scm(reinterpret_cast<const struct sockaddr*>(&ss), len));
        return cons(h_port, h_sa);
    });
    define_proc("connect", 2, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        HandleScope hs(heap_);
        Handle h_sock = hs.create(a[0]);
        (void)port_or_fd(h_sock.get(), "connect", 1);
        ScmRootVec addr_args(heap_);
        addr_args.push_back(a[1]);
        SCM rest = nargs > 2 ? a[2] : SCM_EOL;
        while (is_pair(rest)) { addr_args.push_back(car(rest)); rest = cdr(rest); }
        struct sockaddr_storage ss{};
        socklen_t len = fill_sockaddr(addr_args.data(), addr_args.size(), &ss, "connect");
        int fd = port_or_fd(h_sock.get(), "connect", 1);
        int rc = ::connect(fd, reinterpret_cast<const struct sockaddr*>(&ss), len);
        if (rc < 0) {
            int err = errno;
            if (err == EINTR) {
                check_pending_signals();
                fd = port_or_fd(h_sock.get(), "connect", 1);
                int fd_flags = ::fcntl(fd, F_GETFL, 0);
                if (fd_flags >= 0 && (fd_flags & O_NONBLOCK) != 0) {
                    syserror("connect", EINPROGRESS);
                }
                // Per POSIX.1-2008, an EINTR-interrupted blocking connect() completes asynchronously;
                // wait for writability via poll() and inspect SO_ERROR rather than calling connect() again.
                while (true) {
                    fd = port_or_fd(h_sock.get(), "connect", 1);
                    struct pollfd pfd{};
                    pfd.fd = fd;
                    pfd.events = POLLOUT;
                    int pr = ::poll(&pfd, 1, -1);
                    if (pr < 0) {
                        if (errno == EINTR) {
                            check_pending_signals();
                            continue;
                        }
                        syserror("connect", errno);
                    }
                    int so_err = 0;
                    socklen_t so_len = sizeof(so_err);
                    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) < 0) {
                        syserror("connect", errno);
                    }
                    if (so_err != 0) syserror("connect", so_err);
                    break;
                }
            } else {
                syserror("connect", err);
            }
        }
        return SCM_UNSPECIFIED;
    });
    define_proc("sendto", 3, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        HandleScope hs(heap_);
        Handle h_sock = hs.create(a[0]);
        Handle h_msg = hs.create(a[1]);
        (void)port_or_fd(h_sock.get(), "sendto", 1);
        if (!is_string(h_msg.get())) wrong_type_arg("sendto", 2, h_msg.get(), "string");
        ScmRootVec addr_args(heap_);
        addr_args.push_back(a[2]);
        SCM rest = nargs > 3 ? a[3] : SCM_EOL;
        while (is_pair(rest)) { addr_args.push_back(car(rest)); rest = cdr(rest); }
        int flags = 0;
        if (addr_args.size() >= 2 && is_vector(addr_args[0])) {
            if (addr_args.size() > 2) wrong_num_args("sendto");
            flags = socket_to_int(addr_args[1], "sendto", 4);
            addr_args.resize(1);
        } else if (!addr_args.empty() && is_exact_integer(addr_args[0])) {
            int fam = socket_to_int(addr_args[0], "sendto", 3);
            if (fam == AF_UNIX && addr_args.size() == 3) {
                flags = socket_to_int(addr_args[2], "sendto", 5);
                addr_args.resize(2);
            } else if (fam == AF_INET && addr_args.size() == 4) {
                flags = socket_to_int(addr_args[3], "sendto", 6);
                addr_args.resize(3);
            } else if (fam == AF_INET6 && addr_args.size() == 6) {
                flags = socket_to_int(addr_args[5], "sendto", 8);
                addr_args.resize(5);
            }
        }
        struct sockaddr_storage ss{};
        socklen_t len = fill_sockaddr(addr_args.data(), addr_args.size(), &ss, "sendto");
        ssize_t n = retry_eintr([&]() {
            int fd = port_or_fd(h_sock.get(), "sendto", 1);
            PinnedStringView psv(h_msg.get());
            auto sv = psv.view();
            return ::sendto(fd, sv.data(), sv.size(), flags, reinterpret_cast<const struct sockaddr*>(&ss), len);
        }, [&]() { check_pending_signals(); });
        if (n < 0) syserror("sendto", errno);
        return make_integer(n);
    });
    define_proc("recvfrom!", 2, 3, false, [this](const SCM* a, size_t nargs) -> SCM {
        HandleScope hs(heap_);
        Handle h_sock = hs.create(a[0]);
        Handle h_str = hs.create(a[1]);
        (void)port_or_fd(h_sock.get(), "recvfrom!", 1);
        if (!is_string(h_str.get())) wrong_type_arg("recvfrom!", 2, h_str.get(), "string");
        auto* so = as_obj<StringObj>(h_str.get());
        if (so->is_read_only()) {
            misc_error("recvfrom!", "string is read-only: ~S", list1(h_str));
        }
        int flags = (nargs >= 3 && !a[2].is_undefined()) ? socket_to_int(a[2], "recvfrom!", 3) : 0;
        int64_t start = (nargs >= 4 && !a[3].is_undefined()) ? scm_to_int64(a[3], "recvfrom!", 4) : 0;
        int64_t end = (nargs >= 5 && !a[4].is_undefined()) ? scm_to_int64(a[4], "recvfrom!", 5) : static_cast<int64_t>(so->len);
        if (start < 0 || static_cast<size_t>(start) > so->len) out_of_range("recvfrom!", a[3]);
        if (end < start || static_cast<size_t>(end) > so->len) out_of_range("recvfrom!", a[4]);
        struct sockaddr_storage ss{};
        socklen_t slen = sizeof(ss);
        ssize_t n;
        while (true) {
            int fd = port_or_fd(h_sock.get(), "recvfrom!", 1);
            // Re-pin StringObj & StringBuf on every retry so StringBuf compaction during a signal handler
            // can never cause an OOB write or stale-buffer write!
            PinnedStringView psv(h_str.get());
            char* dst = psv.mutable_data() + static_cast<size_t>(start);
            slen = sizeof(ss);
            n = ::recvfrom(fd, dst, static_cast<size_t>(end - start), flags,
                           reinterpret_cast<struct sockaddr*>(&ss), &slen);
            if (n < 0 && errno == EINTR) { check_pending_signals(); continue; }
            break;
        }
        if (n < 0) syserror("recvfrom!", errno);
        Handle h_n = hs.create(make_integer(n));
        Handle h_sa = hs.create(sockaddr_to_scm(reinterpret_cast<const struct sockaddr*>(&ss), slen));
        return cons(h_n, h_sa);
    });
    define_proc("setsockopt", 4, 0, false, [this](const SCM* a, size_t) -> SCM {
        int fd = port_or_fd(a[0], "setsockopt", 1);
        int level = socket_to_int(a[1], "setsockopt", 2);
        int optname = socket_to_int(a[2], "setsockopt", 3);
        SCM optval = a[3];
        if (level == SOL_SOCKET && optname == SO_LINGER) {
            if (!is_pair(optval)) wrong_type_arg("setsockopt", 4, optval, "pair");
            struct linger l{};
            SCM on = car(optval);
            if (on.is_false()) l.l_onoff = 0;
            else if (is_exact_integer(on)) l.l_onoff = scm_num_eq(on, SCM::from_fixnum(0)) ? 0 : 1;
            else l.l_onoff = 1;
            l.l_linger = socket_to_int(cdr(optval), "setsockopt", 4);
            if (::setsockopt(fd, level, optname, &l, sizeof(l)) != 0) syserror("setsockopt", errno);
            return SCM_UNSPECIFIED;
        }
        int val = socket_to_int(optval, "setsockopt", 4);
        if (::setsockopt(fd, level, optname, &val, sizeof(val)) != 0) syserror("setsockopt", errno);
        return SCM_UNSPECIFIED;
    });
    define_proc("getsockopt", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        int fd = port_or_fd(a[0], "getsockopt", 1);
        int level = socket_to_int(a[1], "getsockopt", 2);
        int optname = socket_to_int(a[2], "getsockopt", 3);
        if (level == SOL_SOCKET && optname == SO_LINGER) {
            struct linger l{};
            socklen_t len = sizeof(l);
            if (::getsockopt(fd, level, optname, &l, &len) != 0) syserror("getsockopt", errno);
            HandleScope hs(heap_);
            Handle h_on = hs.create(make_integer(l.l_onoff));
            Handle h_lg = hs.create(make_integer(l.l_linger));
            return cons(h_on, h_lg);
        }
        int val = 0;
        socklen_t len = sizeof(val);
        if (::getsockopt(fd, level, optname, &val, &len) != 0) syserror("getsockopt", errno);
        return make_integer(val);
    });
    define_proc("getsockname", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int fd = port_or_fd(a[0], "getsockname", 1);
        struct sockaddr_storage ss{};
        socklen_t len = sizeof(ss);
        if (::getsockname(fd, reinterpret_cast<struct sockaddr*>(&ss), &len) != 0) syserror("getsockname", errno);
        return sockaddr_to_scm(reinterpret_cast<const struct sockaddr*>(&ss), len);
    });
    define_proc("getpeername", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int fd = port_or_fd(a[0], "getpeername", 1);
        struct sockaddr_storage ss{};
        socklen_t len = sizeof(ss);
        if (::getpeername(fd, reinterpret_cast<struct sockaddr*>(&ss), &len) != 0) syserror("getpeername", errno);
        return sockaddr_to_scm(reinterpret_cast<const struct sockaddr*>(&ss), len);
    });
    define_proc("shutdown", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_sock = hs.create(a[0]);
        int fd = port_or_fd(h_sock.get(), "shutdown", 1);
        int how = socket_to_int(a[1], "shutdown", 2);
        if (is_port(h_sock.get()) && as_obj<PortObj>(h_sock.get())->is_output &&
            (how == SHUT_WR || how == SHUT_RDWR)) {
            port_flush(as_obj<PortObj>(h_sock.get()));
            fd = port_or_fd(h_sock.get(), "shutdown", 1);
        }
        if (::shutdown(fd, how) != 0) syserror("shutdown", errno);
        return SCM_UNSPECIFIED;
    });
    define_proc("recv!", 2, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        HandleScope hs(heap_);
        Handle h_sock = hs.create(a[0]);
        Handle h_str = hs.create(a[1]);
        (void)port_or_fd(h_sock.get(), "recv!", 1);
        if (!is_string(h_str.get())) wrong_type_arg("recv!", 2, h_str.get(), "string");
        int flags = (nargs >= 3 && !a[2].is_undefined()) ? socket_to_int(a[2], "recv!", 3) : 0;
        auto* so = as_obj<StringObj>(h_str.get());
        if (so->is_read_only()) {
            misc_error("recv!", "string is read-only: ~S", list1(h_str));
        }
        ssize_t n = retry_eintr([&]() {
            int fd = port_or_fd(h_sock.get(), "recv!", 1);
            PinnedStringView psv(h_str.get());
            return ::recv(fd, psv.mutable_data(), psv.size(), flags);
        }, [&]() { check_pending_signals(); });
        if (n < 0) syserror("recv!", errno);
        return make_integer(n);
    });
    define_proc("send", 2, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        HandleScope hs(heap_);
        Handle h_sock = hs.create(a[0]);
        Handle h_str = hs.create(a[1]);
        (void)port_or_fd(h_sock.get(), "send", 1);
        if (!is_string(h_str.get())) wrong_type_arg("send", 2, h_str.get(), "string");
        int flags = (nargs >= 3 && !a[2].is_undefined()) ? socket_to_int(a[2], "send", 3) : 0;
        ssize_t n = retry_eintr([&]() {
            int fd = port_or_fd(h_sock.get(), "send", 1);
            PinnedStringView psv(h_str.get());
            auto sv = psv.view();
            return ::send(fd, sv.data(), sv.size(), flags);
        }, [&]() { check_pending_signals(); });
        if (n < 0) syserror("send", errno);
        return make_integer(n);
    });

    // Net DB
    define_proc("getproto", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        bool iter_mode = (nargs == 0 || a[0].is_undefined());
        struct protoent* pe = nullptr;
        if (iter_mode) pe = ::getprotoent();
        else if (is_string(a[0])) {
            std::string name = socket_to_cstr(a[0], "getproto", 1);
            pe = ::getprotobyname(name.c_str());
        } else pe = ::getprotobynumber(socket_to_int(a[0], "getproto", 1));
        if (!pe) {
            if (iter_mode) return SCM_BOOL_F;
            misc_error("getproto", "protocol not found");
        }
        // Snapshot non-reentrant libc static buffer before Scheme heap allocations
        std::string p_name = pe->p_name ? pe->p_name : "";
        int p_proto = pe->p_proto;
        std::vector<std::string> p_aliases;
        if (pe->p_aliases) {
            const char* raw = reinterpret_cast<const char*>(pe->p_aliases);
            while (true) {
                const char* entry = nullptr;
                std::memcpy(&entry, raw, sizeof(entry));
                if (!entry) break;
                p_aliases.emplace_back(entry);
                raw += sizeof(entry);
            }
        }
        HandleScope hs(heap_);
        auto* v = heap_.alloc<VectorObj>(3, SCM_BOOL_F);
        Handle h_v = hs.create(SCM::from_obj(v));
        auto set_v = [&](size_t idx, SCM val) {
            v->elts.set(heap_, v, idx, val);
        };
        set_v(0, make_string(p_name));
        Handle h_al = hs.create(SCM_EOL);
        Handle h_s = hs.create(SCM_BOOL_F);
        for (const auto& al : p_aliases) {
            h_s.set(make_string(al));
            h_al.set(cons(h_s, h_al));
        }
        set_v(1, scm_reverse_x(h_al.get()));
        set_v(2, make_integer(p_proto));
        return h_v.get();
    });
    define_proc("gethost", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        bool iter_mode = (nargs == 0 || a[0].is_undefined());
        struct hostent* he = nullptr;
        if (iter_mode) he = ::gethostent();
        else if (is_string(a[0])) {
            std::string name = socket_to_cstr(a[0], "gethost", 1);
            he = ::gethostbyname(name.c_str());
        } else {
            uint32_t addr = htonl(socket_to_uint32(a[0], "gethost", 1));
            he = ::gethostbyaddr(&addr, sizeof(addr), AF_INET);
        }
        if (!he) {
            if (iter_mode) return SCM_BOOL_F;
            misc_error("gethost", "host not found");
        }
        // Snapshot non-reentrant libc static buffer before Scheme heap allocations
        std::string h_name = he->h_name ? he->h_name : "";
        int h_addrtype = he->h_addrtype;
        int h_length = he->h_length;
        std::vector<std::string> h_aliases;
        if (he->h_aliases) {
            const char* raw = reinterpret_cast<const char*>(he->h_aliases);
            while (true) {
                const char* entry = nullptr;
                std::memcpy(&entry, raw, sizeof(entry));
                if (!entry) break;
                h_aliases.emplace_back(entry);
                raw += sizeof(entry);
            }
        }
        std::vector<uint32_t> ipv4_addrs;
        std::vector<std::array<uint8_t, 16>> ipv6_addrs;
        if (he->h_addr_list && h_addrtype == AF_INET && h_length == 4) {
            const char* raw = reinterpret_cast<const char*>(he->h_addr_list);
            while (true) {
                const char* entry = nullptr;
                std::memcpy(&entry, raw, sizeof(entry));
                if (!entry) break;
                uint32_t a4 = 0;
                std::memcpy(&a4, entry, 4);
                ipv4_addrs.push_back(ntohl(a4));
                raw += sizeof(entry);
            }
        } else if (he->h_addr_list && h_addrtype == AF_INET6 && h_length == 16) {
            const char* raw = reinterpret_cast<const char*>(he->h_addr_list);
            while (true) {
                const char* entry = nullptr;
                std::memcpy(&entry, raw, sizeof(entry));
                if (!entry) break;
                std::array<uint8_t, 16> a6{};
                std::memcpy(a6.data(), entry, 16);
                ipv6_addrs.push_back(a6);
                raw += sizeof(entry);
            }
        }
        HandleScope hs(heap_);
        auto* v = heap_.alloc<VectorObj>(5, SCM_BOOL_F);
        Handle h_v = hs.create(SCM::from_obj(v));
        auto set_v = [&](size_t idx, SCM val) {
            v->elts.set(heap_, v, idx, val);
        };
        set_v(0, make_string(h_name));
        Handle h_al = hs.create(SCM_EOL);
        Handle h_s = hs.create(SCM_BOOL_F);
        for (const auto& al : h_aliases) {
            h_s.set(make_string(al));
            h_al.set(cons(h_s, h_al));
        }
        set_v(1, scm_reverse_x(h_al.get()));
        set_v(2, make_integer(h_addrtype));
        set_v(3, make_integer(h_length));
        Handle h_addrs = hs.create(SCM_EOL);
        Handle h_num = hs.create(SCM_BOOL_F);
        for (uint32_t a4 : ipv4_addrs) {
            h_num.set(make_uinteger(a4));
            h_addrs.set(cons(h_num, h_addrs));
        }
        for (const auto& a6 : ipv6_addrs) {
            h_num.set(ipv6_bytes_to_scm(a6.data()));
            h_addrs.set(cons(h_num, h_addrs));
        }
        set_v(4, scm_reverse_x(h_addrs.get()));
        return h_v.get();
    });
}

} // namespace guile
