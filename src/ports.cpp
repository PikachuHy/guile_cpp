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
#include "guile_cpp/scoped_resources.hpp"
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <cerrno>
#include <climits>
#include "guile_cpp/checked_ops.hpp"
#include <cstring>
#include <cstdio>
#include <algorithm>

namespace guile {

static int scm_to_c_int(VM& v, SCM x, const char* subr, int pos) {
    return scm_to_c_int_checked(v, x, subr, pos);
}

static std::string scm_to_c_path(VM& v, SCM x, const char* subr, int pos) {
    return scm_to_cstr_no_nul(v, x, subr, pos);
}

void PortObj::finalize_gc() noexcept {
    if (!closed) {
        if (kind == PortKind::File && fd >= 0) {
            // Best-effort flush of buffered output on GC finalization (matching GNU Guile 1.8 fport_free):
            // - Regular files flush completely to disk.
            // - Non-regular descriptors (pipes/sockets) check poll(POLLOUT, 0) so GC never blocks,
            //   and temporarily ignore SIGPIPE so a broken pipe never terminates the process.
            // - Always flush buffered output even if revealed > 0 or !owns_fd; only close(fd) when
            //   owns_fd && revealed == 0.
            if (is_output && !write_buf.empty()) {
                struct stat st{};
                bool is_reg = (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode));
                std::optional<ScopedSigIgnore> sig_guard;
                if (!is_reg) sig_guard.emplace(SIGPIPE);
                size_t off = 0;
                int eintr_retries = 0;
                while (off < write_buf.size()) {
                    if (!is_reg) {
                        struct pollfd pfd{};
                        pfd.fd = fd;
                        pfd.events = POLLOUT;
                        if (!(::poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLOUT) &&
                              !(pfd.revents & (POLLERR | POLLHUP | POLLNVAL)))) {
                            break;
                        }
                    }
                    size_t rem = write_buf.size() - off;
                    if (!is_reg && rem > static_cast<size_t>(PIPE_BUF)) {
                        rem = static_cast<size_t>(PIPE_BUF);
                    }
                    ssize_t n = ::write(fd, write_buf.data() + off, rem);
                    if (n < 0) {
                        if (errno == EINTR && ++eintr_retries < 8) continue;
                        break;
                    }
                    if (n == 0) break;
                    off += static_cast<size_t>(n);
                }
            }
            write_buf.clear();
            if (owns_fd && revealed == 0) {
                ::close(fd);
                fd = -1;
            }
        }
        closed = true;
    }
}

PortObj::~PortObj() {
    finalize_gc();
}

static void rewind_input_buf_for_write(PortObj* p) noexcept {
    if (!p || p->kind != PortKind::File || p->fd < 0) return;
    size_t os_back = (p->read_pos < p->read_buf.size()) ? (p->read_buf.size() - p->read_pos) : 0;
    size_t total_back = os_back + p->unread_buf.size();
    if (total_back == 0) return;
    off_t cur = ::lseek(p->fd, 0, SEEK_CUR);
    if (cur >= 0) {
        off_t target = (static_cast<uint64_t>(cur) > total_back)
                           ? (cur - static_cast<off_t>(total_back))
                           : 0;
        if (target == cur || ::lseek(p->fd, target, SEEK_SET) >= 0) {
            p->read_buf.clear();
            p->read_pos = 0;
            p->unread_buf.clear();
        }
    }
}

static void write_all_file_port(Handle& h_p, const char* data, size_t len, const char* subr) {
    size_t off = 0;
    while (off < len) {
        auto* p = as_obj<PortObj>(h_p.get());
        if (p->closed || p->fd < 0) vm().syserror(subr, EBADF);
        ssize_t n = ::write(p->fd, data + off, len - off);
        if (n < 0) {
            int err = errno;
            if (err == EINTR) {
                vm().check_pending_signals();
                continue;
            }
            vm().syserror(subr, err);
        }
        if (n == 0) vm().syserror(subr, EIO);
        off += static_cast<size_t>(n);
    }
}

void port_flush(PortObj* p) {
    if (!p || p->closed || !p->is_output) return;
    if (p->kind == PortKind::File) {
        if (!p->write_buf.empty() && p->fd >= 0) {
            HandleScope hs(vm().heap());
            Handle h_p = hs.create(SCM::from_obj(p));
            size_t off = 0;
            while (off < p->write_buf.size()) {
                if (p->closed || p->fd < 0) vm().syserror("force-output", EBADF);
                ssize_t n = ::write(p->fd, p->write_buf.data() + off, p->write_buf.size() - off);
                if (n < 0) {
                    if (errno == EINTR) {
                        if (off > 0) { p->write_buf.erase(0, off); off = 0; }
                        vm().check_pending_signals();
                        p = as_obj<PortObj>(h_p.get());
                        continue;
                    }
                    int err = errno;
                    if (off > 0) p->write_buf.erase(0, off);
                    vm().syserror("force-output", err);
                }
                if (n == 0) {
                    if (off > 0) p->write_buf.erase(0, off);
                    vm().syserror("force-output", EIO);
                }
                off += static_cast<size_t>(n);
            }
            p->write_buf.clear();
        }
    } else if (p->kind == PortKind::Soft) {
        // GNU Guile 1.8.8 soft ports are unbuffered (write_buf is empty), so force-output
        // only invokes the flush hook when buffered output is pending (matching oracle).
        if (!p->write_buf.empty()) {
            if (auto sv = SoftPortView::try_from(p)) {
                SCM cb = sv->flush_cb(vm());
                if (cb.is_true()) {
                    HandleScope hs(vm().heap());
                    Handle h_p = hs.create(SCM::from_obj(p));
                    Handle h_cb = hs.create(cb);
                    vm().call0(h_cb.get());
                    (void)h_p;
                }
            }
        }
    }
}

bool port_close(PortObj* p) {
    if (!p || p->closed || p->closing) return false;
    bool result = true;
    HandleScope hs(vm().heap());
    Handle h_p = hs.create(SCM::from_obj(p));
    struct ClosingGuard {
        Handle& hp;
        explicit ClosingGuard(Handle& h) noexcept : hp(h) { as_obj<PortObj>(hp.get())->closing = true; }
        ~ClosingGuard() noexcept { as_obj<PortObj>(hp.get())->closing = false; }
    } closing_guard(h_p);
    if (p->kind == PortKind::File) {
        // Flush buffered output BEFORE closing fd / marking closed:
        // on flush failure (e.g. EPIPE), propagate error and leave port open (GNU Guile 1.8 semantics).
        if (p->is_output) {
            port_flush(p);
            p = as_obj<PortObj>(h_p.get());
            if (p->closed) return false;
        }
        int close_err = 0;
        if (p->owns_fd && p->fd >= 0) {
            if (::close(p->fd) != 0) close_err = errno;
        }
        p->fd = -1;
        p->write_buf.clear();
        p->read_buf.clear();
        p->unread_buf.clear();
        p->read_pos = 0;
        p->closed = true;
        if (close_err != 0) vm().syserror("close-port", close_err);
        return true;
    } else if (p->kind == PortKind::Soft) {
        // Soft ports write directly without PortObj::write_buf buffering, so close-port
        // invokes only the close hook (not flush). If the close hook throws, leave port open!
        if (auto sv = SoftPortView::try_from(p)) {
            SCM cb = sv->close_cb(vm());
            if (cb.is_true()) {
                Handle h_cb = hs.create(cb);
                SCM res = vm().call0(h_cb.get());
                p = as_obj<PortObj>(h_p.get());
                if (p->closed) return false;
                result = !res.is_false();
            }
        }
    }
    p->write_buf.clear();
    p->read_buf.clear();
    p->unread_buf.clear();
    p->read_pos = 0;
    p->closed = true;
    return result;
}

static inline void advance_port_pos(PortObj* p, int c) {
    PortPos::advance_char(p->line, p->column, static_cast<unsigned char>(c));
}

static inline void advance_port_pos_bulk(PortObj* p, std::string_view s) {
    PortPos::advance_bulk(p->line, p->column, s);
}

void port_putc(PortObj* p, char c) {
    if (!p) return;
    if (p->closed) vm().wrong_type_arg("write-char", 1, SCM::from_obj(p), "open output port");
    if (!p->is_output) vm().wrong_type_arg("write-char", 1, SCM::from_obj(p), "output port");

    if (p->kind == PortKind::String) {
        if (!p->unread_buf.empty()) {
            size_t u = p->unread_buf.size();
            p->str_pos = (p->str_pos >= u) ? (p->str_pos - u) : 0;
            p->unread_buf.clear();
        }
        if (p->str_pos > p->str_buf.size()) {
            p->str_buf.resize(p->str_pos, '\0');
        }
        if (p->str_pos == p->str_buf.size()) {
            p->str_buf.push_back(c);
        } else {
            p->str_buf[p->str_pos] = c;
        }
        ++p->str_pos;
    } else if (p->kind == PortKind::File) {
        rewind_input_buf_for_write(p);
        if (p->buf_mode == _IONBF) {
            // Unbuffered mode: write directly so a failing write (e.g. EPIPE) leaves no stale byte in write_buf!
            HandleScope hs(vm().heap());
            Handle h_p = hs.create(SCM::from_obj(p));
            if (!p->write_buf.empty()) {
                port_flush(p);
                p = as_obj<PortObj>(h_p.get());
            }
            write_all_file_port(h_p, &c, 1, "write-char");
            advance_port_pos(as_obj<PortObj>(h_p.get()), static_cast<unsigned char>(c));
            return;
        }
        p->write_buf.push_back(c);
        size_t wcap = p->effective_write_buf_cap();
        if ((p->buf_mode == _IOLBF && c == '\n') || p->write_buf.size() >= wcap) {
            port_flush(p);
        }
    } else if (p->kind == PortKind::Soft) {
        if (auto sv = SoftPortView::try_from(p)) {
            HandleScope hs(vm().heap());
            Handle h_p = hs.create(SCM::from_obj(p));
            SCM ws_cb = sv->write_string_cb(vm());
            SCM wc_cb = ws_cb.is_true() ? SCM_BOOL_F : sv->write_char_cb(vm());
            if (ws_cb.is_true()) {
                Handle h_cb = hs.create(ws_cb);
                char buf[1] = { c };
                Handle h_str = hs.create(vm().make_string(std::string_view(buf, 1)));
                vm().call1(h_cb.get(), h_str.get());
            } else if (wc_cb.is_true()) {
                Handle h_cb = hs.create(wc_cb);
                vm().call1(h_cb.get(), SCM::from_char(static_cast<unsigned char>(c)));
            }
            p = as_obj<PortObj>(h_p.get());
        }
    }
    advance_port_pos(p, static_cast<unsigned char>(c));
}

void port_puts(PortObj* p, std::string_view s) {
    if (!p) return;
    if (p->closed) vm().wrong_type_arg("display", 1, SCM::from_obj(p), "open output port");
    if (!p->is_output) vm().wrong_type_arg("display", 1, SCM::from_obj(p), "output port");
    if (s.empty()) return;
    if (p->kind == PortKind::String) {
        if (!p->unread_buf.empty()) {
            size_t u = p->unread_buf.size();
            p->str_pos = (p->str_pos >= u) ? (p->str_pos - u) : 0;
            p->unread_buf.clear();
        }
        if (p->str_pos == p->str_buf.size()) [[likely]] {
            p->str_buf.append(s);
            p->str_pos += s.size();
        } else {
            if (p->str_pos + s.size() > p->str_buf.size()) {
                p->str_buf.resize(p->str_pos + s.size(), '\0');
            }
            std::memcpy(p->str_buf.data() + p->str_pos, s.data(), s.size());
            p->str_pos += s.size();
        }
        advance_port_pos_bulk(p, s);
        return;
    }
    if (p->kind == PortKind::File) {
        rewind_input_buf_for_write(p);
        if (p->buf_mode == _IONBF) {
            std::string owned(s);
            HandleScope hs(vm().heap());
            Handle h_p = hs.create(SCM::from_obj(p));
            if (!p->write_buf.empty()) {
                port_flush(p);
                p = as_obj<PortObj>(h_p.get());
            }
            if (p->closed || p->fd < 0) vm().syserror("display", EBADF);
            write_all_file_port(h_p, owned.data(), owned.size(), "display");
            advance_port_pos_bulk(as_obj<PortObj>(h_p.get()), owned);
            return;
        }
        size_t wcap = p->effective_write_buf_cap();
        if (p->buf_mode == _IOLBF) {
            size_t nl = s.rfind('\n');
            if (nl != std::string_view::npos) {
                std::string owned(s);
                HandleScope hs(vm().heap());
                Handle h_p = hs.create(SCM::from_obj(p));
                p->write_buf.append(owned.data(), nl + 1);
                port_flush(p);
                p = as_obj<PortObj>(h_p.get());
                if (nl + 1 < owned.size()) {
                    if (p->closed || p->fd < 0) vm().syserror("display", EBADF);
                    std::string_view tail(owned.data() + nl + 1, owned.size() - (nl + 1));
                    if (p->buf_mode == _IONBF) {
                        if (!p->write_buf.empty()) {
                            port_flush(p);
                            p = as_obj<PortObj>(h_p.get());
                            if (p->closed || p->fd < 0) vm().syserror("display", EBADF);
                        }
                        write_all_file_port(h_p, tail.data(), tail.size(), "display");
                    } else {
                        p->write_buf.append(tail);
                        if (p->write_buf.size() >= p->effective_write_buf_cap()) port_flush(p);
                    }
                    p = as_obj<PortObj>(h_p.get());
                }
                advance_port_pos_bulk(p, owned);
                return;
            }
            if (p->write_buf.size() + s.size() >= wcap) {
                std::string owned(s);
                HandleScope hs(vm().heap());
                Handle h_p = hs.create(SCM::from_obj(p));
                p->write_buf.append(owned);
                port_flush(p);
                advance_port_pos_bulk(as_obj<PortObj>(h_p.get()), owned);
                return;
            }
            p->write_buf.append(s);
            advance_port_pos_bulk(p, s);
            return;
        }
        if (p->write_buf.size() + s.size() >= wcap) {
            std::string owned(s);
            HandleScope hs(vm().heap());
            Handle h_p = hs.create(SCM::from_obj(p));
            p->write_buf.append(owned);
            port_flush(p);
            advance_port_pos_bulk(as_obj<PortObj>(h_p.get()), owned);
            return;
        }
        p->write_buf.append(s);
        advance_port_pos_bulk(p, s);
        return;
    }
    if (p->kind == PortKind::Soft) {
        if (auto sv = SoftPortView::try_from(p)) {
            SCM cb = sv->write_string_cb(vm());
            if (cb.is_true()) {
                // Snapshot s before calling Scheme callback (callback may mutate PortObj::filename or trigger GC)
                std::string owned(s);
                HandleScope hs(vm().heap());
                Handle h_p = hs.create(SCM::from_obj(p));
                Handle h_cb = hs.create(cb);
                Handle h_str = hs.create(vm().make_string(owned));
                vm().call1(h_cb.get(), h_str.get());
                advance_port_pos_bulk(as_obj<PortObj>(h_p.get()), owned);
                return;
            }
        }
        std::string owned(s);
        HandleScope hs(vm().heap());
        Handle h_p = hs.create(SCM::from_obj(p));
        for (char c : owned) port_putc(as_obj<PortObj>(h_p.get()), c);
        return;
    }
    for (char c : s) port_putc(p, c);
}

static int port_getc_impl(PortObj* p, bool peeking, bool* consumed_from_read_buf) {
    if (consumed_from_read_buf) *consumed_from_read_buf = false;
    if (!p) return EOF;
    const char* subr = peeking ? "peek-char" : "read-char";
    if (p->closed) vm().wrong_type_arg(subr, 1, SCM::from_obj(p), "open input port");
    if (!p->is_input) vm().wrong_type_arg(subr, 1, SCM::from_obj(p), "input port");

    int c = EOF;
    if (!p->unread_buf.empty()) {
        c = static_cast<unsigned char>(p->unread_buf.back());
        p->unread_buf.pop_back();
    } else if (p->kind == PortKind::String) {
        if (p->str_pos < p->str_buf.size()) {
            c = static_cast<unsigned char>(p->str_buf[p->str_pos++]);
        }
    } else if (p->kind == PortKind::File) {
        if (p->read_pos >= p->read_buf.size()) {
            HandleScope hs(vm().heap());
            Handle h_p = hs.create(SCM::from_obj(p));
            bool got_from_unread = false;
            while (true) {
                p = as_obj<PortObj>(h_p.get());
                if (p->closed || p->fd < 0) {
                    vm().wrong_type_arg(subr, 1, h_p.get(), "open input port");
                }
                if (!p->unread_buf.empty()) {
                    c = static_cast<unsigned char>(p->unread_buf.back());
                    p->unread_buf.pop_back();
                    got_from_unread = true;
                    break;
                }
                if (p->read_pos < p->read_buf.size()) {
                    break;
                }
                if (p->is_output && !p->write_buf.empty()) {
                    port_flush(p);
                    continue;
                }
                size_t chunk = (p->buf_mode == _IONBF) ? 1 : (p->read_buf_size > 0 ? p->read_buf_size : 16384);
                p->read_buf.resize(chunk);
                ssize_t n = ::read(p->fd, p->read_buf.data(), chunk);
                if (n < 0) {
                    int err = errno;
                    p->read_buf.clear();
                    p->read_pos = 0;
                    if (err == EINTR) {
                        vm().check_pending_signals();
                        continue;
                    }
                    vm().syserror(subr, err);
                }
                if (n == 0) {
                    p->read_buf.clear();
                    p->read_pos = 0;
                    return EOF;
                }
                p->read_buf.resize(static_cast<size_t>(n));
                p->read_pos = 0;
                break;
            }
            if (!got_from_unread) {
                c = static_cast<unsigned char>(p->read_buf[p->read_pos++]);
                if (consumed_from_read_buf) *consumed_from_read_buf = true;
            }
        } else {
            c = static_cast<unsigned char>(p->read_buf[p->read_pos++]);
            if (consumed_from_read_buf) *consumed_from_read_buf = true;
        }
    } else if (p->kind == PortKind::Soft) {
        if (auto sv = SoftPortView::try_from(p)) {
            SCM cb = sv->read_char_cb(vm());
            if (cb.is_true()) {
                HandleScope hs(vm().heap());
                Handle h_p = hs.create(SCM::from_obj(p));
                Handle h_cb = hs.create(cb);
                SCM res = vm().call0(h_cb.get());
                p = as_obj<PortObj>(h_p.get());
                if (res.is_char()) c = static_cast<int>(res.to_char());
                else if (res.is_eof() || res.is_false()) c = EOF;
                else vm().wrong_type_arg(subr, 1, res, "char, #f, or eof-object");
            }
        }
    }

    if (c != EOF && !peeking) {
        advance_port_pos(p, c);
    }
    return c;
}

int port_getc(PortObj* p) {
    return port_getc_impl(p, false, nullptr);
}

void port_ungetc(PortObj* p, int c) {
    if (!p || c == EOF) return;
    p->unread_buf.push_back(static_cast<char>(c));
    if (c == '\n') {
        if (p->line > 0) --p->line;
    } else {
        if (p->column > 0) --p->column;
    }
}

void port_ungets(PortObj* p, std::string_view s) {
    for (size_t i = s.size(); i > 0; --i) {
        port_ungetc(p, static_cast<unsigned char>(s[i - 1]));
    }
}

int port_peekc(PortObj* p) {
    if (!p) return EOF;
    if (p->closed) vm().wrong_type_arg("peek-char", 1, SCM::from_obj(p), "open input port");
    if (!p->is_input) vm().wrong_type_arg("peek-char", 1, SCM::from_obj(p), "input port");
    if (!p->unread_buf.empty()) {
        return static_cast<unsigned char>(p->unread_buf.back());
    }
    if (p->kind == PortKind::String) {
        return (p->str_pos < p->str_buf.size()) ? static_cast<unsigned char>(p->str_buf[p->str_pos]) : EOF;
    }
    if (p->kind == PortKind::File && p->read_pos < p->read_buf.size()) {
        return static_cast<unsigned char>(p->read_buf[p->read_pos]);
    }
    HandleScope hs(vm().heap());
    Handle h_p = hs.create(SCM::from_obj(p));
    bool from_read_buf = false;
    int c = port_getc_impl(p, /*peeking=*/true, &from_read_buf);
    p = as_obj<PortObj>(h_p.get());
    if (c != EOF && !p->closed) {
        if (from_read_buf && p->kind == PortKind::File && p->read_pos > 0) {
            --p->read_pos;
        } else {
            // Do not mutate p->line / p->column: peeking=true skipped advance_port_pos,
            // preserving any set-port-line! / read-char performed by soft-port or EINTR callbacks!
            p->unread_buf.push_back(static_cast<char>(c));
        }
    }
    return c;
}

SCM make_file_port(int fd, std::string_view filename, std::string_view mode, bool owns_fd) {
    // Pre-allocate std::string buffers BEFORE allocating PortObj and transferring fd ownership,
    // so std::bad_alloc can never leave a heap PortObj closing the same fd as caller's ScopedFd.
    std::string fn_copy(filename);
    std::string mode_copy(mode);
    auto* p = vm().heap().alloc<PortObj>();
    p->kind = PortKind::File;
    p->filename = std::move(fn_copy);
    p->mode_str = std::move(mode_copy);
    for (char c : p->mode_str) {
        if (c == 'r') p->is_input = true;
        else if (c == 'w' || c == 'a') p->is_output = true;
        else if (c == '+') { p->is_input = true; p->is_output = true; }
        else if (c == '0') p->buf_mode = _IONBF;
        else if (c == 'l') p->buf_mode = _IOLBF;
    }
    if (!p->is_input && !p->is_output) p->is_input = true;
    p->fd = fd;
    p->owns_fd = owns_fd;
    return SCM::from_obj(p);
}

SCM make_input_string_port(std::string s) {
    auto* p = vm().heap().alloc<PortObj>();
    p->kind = PortKind::String;
    p->is_input = true;
    p->is_output = false;
    p->mode_str = "r";
    p->str_buf.assign(s);
    p->str_pos = 0;
    return SCM::from_obj(p);
}

SCM make_output_string_port() {
    auto* p = vm().heap().alloc<PortObj>();
    p->kind = PortKind::String;
    p->is_input = false;
    p->is_output = true;
    p->mode_str = "w";
    return SCM::from_obj(p);
}

void flush_all_ports() {
    auto& h = vm().heap();
    ScmRootVec snapshot(h);
    for (PortObj* p : h.open_ports()) {
        if (!p->closed && p->is_output) {
            snapshot.push_back(SCM::from_obj(p));
        }
    }
    for (size_t i = 0; i < snapshot.size(); ++i) {
        auto* p = as_obj<PortObj>(snapshot[i]);
        if (!p->closed && p->is_output) {
            try { port_flush(p); } catch (...) {}
        }
    }
}

void simple_format_to_port(SCM port, std::string_view fmt_in, SCM args, bool strict) {
    // Copy format string so GC StringBuf compaction or Scheme mutation inside callbacks cannot UAF
    std::string fmt(fmt_in);
    HandleScope hs(vm().heap());
    Handle h_port = hs.create(port);
    Handle h_cur = hs.create(args);
    size_t lit_start = 0;
    size_t i = 0;
    while (i < fmt.size()) {
        if (fmt[i] != '~') {
            ++i;
            continue;
        }
        // Trailing '~' at end of format string outputs a literal '~' (matches GNU Guile 1.8.8)
        if (i + 1 >= fmt.size()) {
            if (i > lit_start) port_puts(as_obj<PortObj>(h_port.get()), std::string_view(fmt.data() + lit_start, i - lit_start));
            port_putc(as_obj<PortObj>(h_port.get()), '~');
            lit_start = fmt.size();
            break;
        }
        char spec = fmt[i + 1];
        if (spec == '~') {
            if (i > lit_start) port_puts(as_obj<PortObj>(h_port.get()), std::string_view(fmt.data() + lit_start, i - lit_start));
            port_putc(as_obj<PortObj>(h_port.get()), '~');
        } else if (spec == '%') {
            if (i > lit_start) port_puts(as_obj<PortObj>(h_port.get()), std::string_view(fmt.data() + lit_start, i - lit_start));
            port_putc(as_obj<PortObj>(h_port.get()), '\n');
        } else if (spec == 'A' || spec == 'a' || spec == 'S' || spec == 's') {
            if (!is_pair(h_cur.get())) vm().misc_error("simple-format", "FORMAT: Missing argument");
            if (i > lit_start) port_puts(as_obj<PortObj>(h_port.get()), std::string_view(fmt.data() + lit_start, i - lit_start));
            SCM val = car(h_cur.get());
            h_cur.set(cdr(h_cur.get()));
            vm().write_to_port(val, h_port.get(), (spec == 'A' || spec == 'a'));
        } else if (strict) {
            vm().misc_error("simple-format", "FORMAT: Unsupported format option ~~~A - use (ice-9 format) instead",
                            vm().list1(imm_char(static_cast<unsigned char>(spec))));
        } else {
            if (i > lit_start) port_puts(as_obj<PortObj>(h_port.get()), std::string_view(fmt.data() + lit_start, i - lit_start));
            port_putc(as_obj<PortObj>(h_port.get()), '~');
            port_putc(as_obj<PortObj>(h_port.get()), spec);
        }
        i += 2;
        lit_start = i;
    }
    if (lit_start < fmt.size()) {
        port_puts(as_obj<PortObj>(h_port.get()), std::string_view(fmt.data() + lit_start, fmt.size() - lit_start));
    }
    if (strict && is_pair(h_cur.get())) {
        Handle h_n = hs.create(vm().make_integer(scm_ilength(h_cur.get())));
        vm().misc_error("simple-format", "FORMAT: ~A superfluous argument(s)",
                        vm().list1(h_n));
    }
}

SCM VM::current_input_port() { return fluid_ref(cur_inport_fluid); }
SCM VM::current_output_port() { return fluid_ref(cur_outport_fluid); }
SCM VM::current_error_port() { return fluid_ref(cur_errport_fluid); }
SCM VM::current_load_port() { return fluid_ref(cur_loadport_fluid); }
SCM VM::set_current_input_port(SCM p) {
    if (!is_port(p) || as_obj<PortObj>(p)->closed || !as_obj<PortObj>(p)->is_input) wrong_type_arg("set-current-input-port", 1, p, "open input port");
    SCM old = current_input_port();
    fluid_set(cur_inport_fluid, p);
    return old;
}
SCM VM::set_current_output_port(SCM p) {
    if (!is_port(p) || as_obj<PortObj>(p)->closed || !as_obj<PortObj>(p)->is_output) wrong_type_arg("set-current-output-port", 1, p, "open output port");
    SCM old = current_output_port();
    fluid_set(cur_outport_fluid, p);
    return old;
}
SCM VM::set_current_error_port(SCM p) {
    if (!is_port(p) || as_obj<PortObj>(p)->closed || !as_obj<PortObj>(p)->is_output) wrong_type_arg("set-current-error-port", 1, p, "open output port");
    SCM old = current_error_port();
    fluid_set(cur_errport_fluid, p);
    return old;
}

static int parse_open_flags(VM& v, std::string_view mode, SCM mode_arg, const char* subr) {
    bool r = false, w = false, a = false, plus = false;
    for (char c : mode) {
        if (c == 'r') r = true;
        else if (c == 'w') w = true;
        else if (c == 'a') a = true;
        else if (c == '+') plus = true;
    }
    if (!r && !w && !a && !plus) {
        HandleScope hs(v.heap());
        Handle h_mode = hs.create(mode_arg);
        v.misc_error(subr, "invalid open mode: ~S", v.list1(h_mode));
    }
    if (w) return ((plus || r) ? O_RDWR : O_WRONLY) | O_CREAT | O_TRUNC;
    if (a) return ((plus || r) ? O_RDWR : O_WRONLY) | O_CREAT | O_APPEND;
    if (r) return plus ? O_RDWR : O_RDONLY;
    return O_RDWR;
}

void VM::init_ports() {
    cur_inport_fluid = make_fluid(make_file_port(STDIN_FILENO, "standard input", "r0", false));
    cur_outport_fluid = make_fluid(make_file_port(STDOUT_FILENO, "standard output",
                                                  ::isatty(STDOUT_FILENO) ? "wl" : "w", false));
    cur_errport_fluid = make_fluid(make_file_port(STDERR_FILENO, "standard error", "w0", false));
    cur_loadport_fluid = make_fluid(SCM_BOOL_F);

    define_proc("port?", 1, 0, false, [](const SCM* a, size_t) -> SCM { return SCM::from_bool(is_port(a[0])); });
    define_proc("input-port?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_port(a[0]) && as_obj<PortObj>(a[0])->is_input);
    });
    define_proc("output-port?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_port(a[0]) && as_obj<PortObj>(a[0])->is_output);
    });
    define_proc("file-port?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_port(a[0]) && as_obj<PortObj>(a[0])->kind == PortKind::File);
    });
    define_proc("port-closed?", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("port-closed?", 1, a[0], "port");
        return SCM::from_bool(as_obj<PortObj>(a[0])->closed);
    });
    define_proc("eof-object?", 1, 0, false, [](const SCM* a, size_t) -> SCM { return SCM::from_bool(a[0].is_eof()); });

    define_proc("current-input-port", 0, 0, false, [this](const SCM*, size_t) -> SCM { return current_input_port(); });
    define_proc("current-output-port", 0, 0, false, [this](const SCM*, size_t) -> SCM { return current_output_port(); });
    define_proc("current-error-port", 0, 0, false, [this](const SCM*, size_t) -> SCM { return current_error_port(); });
    define_proc("current-load-port", 0, 0, false, [this](const SCM*, size_t) -> SCM { return current_load_port(); });
    define_proc("set-current-input-port", 1, 0, false, [this](const SCM* a, size_t) -> SCM { return set_current_input_port(a[0]); });
    define_proc("set-current-output-port", 1, 0, false, [this](const SCM* a, size_t) -> SCM { return set_current_output_port(a[0]); });
    define_proc("set-current-error-port", 1, 0, false, [this](const SCM* a, size_t) -> SCM { return set_current_error_port(a[0]); });

    // File ports
    define_proc("open-file", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string fname = scm_to_c_path(*this, a[0], "open-file", 1);
        std::string mode = scm_to_c_path(*this, a[1], "open-file", 2);
        int flags = parse_open_flags(*this, mode, a[1], "open-file");
        int raw_fd = retry_eintr([&]() { return ::open(fname.c_str(), flags, 0666); },
                                 [&]() { check_pending_signals(); });
        if (raw_fd < 0) syserror("open-file", errno, fname);
        ScopedFd sfd(raw_fd);
        SCM port = make_file_port(sfd.get(), fname, mode, true);
        sfd.release();
        return port;
    });
    define_proc("open-input-file", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string fname = scm_to_c_path(*this, a[0], "open-input-file", 1);
        int raw_fd = retry_eintr([&]() { return ::open(fname.c_str(), O_RDONLY); },
                                 [&]() { check_pending_signals(); });
        if (raw_fd < 0) syserror("open-input-file", errno, fname);
        ScopedFd sfd(raw_fd);
        SCM port = make_file_port(sfd.get(), fname, "r", true);
        sfd.release();
        return port;
    });
    define_proc("open-output-file", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string fname = scm_to_c_path(*this, a[0], "open-output-file", 1);
        int raw_fd = retry_eintr([&]() { return ::open(fname.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666); },
                                 [&]() { check_pending_signals(); });
        if (raw_fd < 0) syserror("open-output-file", errno, fname);
        ScopedFd sfd(raw_fd);
        SCM port = make_file_port(sfd.get(), fname, "w", true);
        sfd.release();
        return port;
    });
    define_proc("fdopen", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        int fd = scm_to_c_int(*this, a[0], "fdopen", 1);
        std::string mode = scm_to_c_path(*this, a[1], "fdopen", 2);
        int req_flags = parse_open_flags(*this, mode, a[1], "fdopen");
        int fl = (fd < 0) ? -1 : ::fcntl(fd, F_GETFL);
        if (fl == -1) syserror("fdopen", EBADF);
        int fd_acc = fl & O_ACCMODE;
        int req_acc = req_flags & O_ACCMODE;
        bool want_r = (req_acc == O_RDONLY || req_acc == O_RDWR);
        bool want_w = (req_acc == O_WRONLY || req_acc == O_RDWR);
        if ((want_r && fd_acc == O_WRONLY) || (want_w && fd_acc == O_RDONLY)) {
            misc_error("fdopen", "file descriptor access mode incompatible with requested mode");
        }
        return make_file_port(fd, "", mode, true);
    });
    define_proc("fdes->inport", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int fd = scm_to_c_int(*this, a[0], "fdes->inport", 1);
        if (fd < 0) out_of_range("fdes->inport", a[0]);
        SCM p = make_file_port(fd, "", "r", true);
        as_obj<PortObj>(p)->revealed = 1;
        return p;
    });
    define_proc("fdes->outport", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int fd = scm_to_c_int(*this, a[0], "fdes->outport", 1);
        if (fd < 0) out_of_range("fdes->outport", a[0]);
        SCM p = make_file_port(fd, "", "w", true);
        as_obj<PortObj>(p)->revealed = 1;
        return p;
    });
    define_proc("port->fdes", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("port->fdes", 1, a[0], "port");
        auto* p = as_obj<PortObj>(a[0]);
        if (p->closed) misc_error("port->fdes", "Port is closed");
        int fd = p->fd;
        if (fd < 0) wrong_type_arg("port->fdes", 1, a[0], "file port");
        if (p->revealed == INT_MAX) out_of_range("port->fdes", a[0]);
        ++p->revealed;
        return make_integer(fd);
    });
    define_proc("fileno", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("fileno", 1, a[0], "port");
        auto* p = as_obj<PortObj>(a[0]);
        if (p->closed) misc_error("fileno", "Port is closed");
        int fd = p->fd;
        if (fd < 0) wrong_type_arg("fileno", 1, a[0], "file port");
        return make_integer(fd);
    });
    define_proc("port-revealed", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("port-revealed", 1, a[0], "port");
        return make_integer(as_obj<PortObj>(a[0])->revealed);
    });
    define_proc("set-port-revealed!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("set-port-revealed!", 1, a[0], "port");
        int rev = scm_to_c_int(*this, a[1], "set-port-revealed!", 2);
        if (rev < 0) out_of_range("set-port-revealed!", a[1]);
        as_obj<PortObj>(a[0])->revealed = rev;
        return SCM_UNSPECIFIED;
    });
    define_proc("fdes->ports", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int fd = scm_to_c_int(*this, a[0], "fdes->ports", 1);
        // Snapshot matching ports into GC-rooted ScmRootVec before cons() can trigger GC & shrink open_ports()
        ScmRootVec matched(heap_);
        for (PortObj* p : heap_.open_ports()) {
            if (!p->closed && p->kind == PortKind::File && p->fd == fd) {
                matched.push_back(SCM::from_obj(p));
            }
        }
        HandleScope hs(heap_);
        Handle res = hs.create(SCM_EOL);
        for (size_t i = 0; i < matched.size(); ++i) {
            res.set(cons(matched.rooted(i), res));
        }
        return res.get();
    });
    define_proc("primitive-move->fdes", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("primitive-move->fdes", 1, a[0], "port");
        HandleScope hs(heap_);
        Handle h_port = hs.create(a[0]);
        auto* p = as_obj<PortObj>(h_port.get());
        if (p->closed || p->kind != PortKind::File || p->fd < 0) wrong_type_arg("primitive-move->fdes", 1, h_port.get(), "open file port");
        int target_fd = scm_to_c_int(*this, a[1], "primitive-move->fdes", 2);
        if (target_fd < 0) syserror("primitive-move->fdes", EBADF);
        if (p->fd == target_fd) {
            return SCM_BOOL_F;
        }
        if (p->is_output) {
            port_flush(p);
            p = as_obj<PortObj>(h_port.get());
        }
        // Move aside any OTHER open file port currently using target_fd (matching GNU Guile 1.8)
        ScmRootVec occupying(heap_);
        for (PortObj* q : heap_.open_ports()) {
            if (q != p && !q->closed && q->kind == PortKind::File && q->fd == target_fd) {
                occupying.push_back(SCM::from_obj(q));
            }
        }
        ScopedFd saved_sfd;
        if (!occupying.empty()) {
            // Flush all occupying ports BEFORE dup(target_fd) so a flush error never leaks saved_fd
            for (size_t i = 0; i < occupying.size(); ++i) {
                auto* q = as_obj<PortObj>(occupying[i]);
                if (!q->closed && q->is_output) port_flush(q);
            }
            // Re-validate live occupying ports after flushing (a signal handler may have closed or moved them!)
            p = as_obj<PortObj>(h_port.get());
            bool any_live_occupying = false;
            if (!p->closed && p->fd != target_fd) {
                for (size_t i = 0; i < occupying.size(); ++i) {
                    auto* q = as_obj<PortObj>(occupying[i]);
                    if (q != p && !q->closed && q->kind == PortKind::File && q->fd == target_fd) {
                        any_live_occupying = true;
                        break;
                    }
                }
            }
            if (any_live_occupying) {
                int raw_saved = ::dup(target_fd);
                if (raw_saved < 0) syserror("primitive-move->fdes", errno);
                saved_sfd.reset(raw_saved);
            }
        }
        p = as_obj<PortObj>(h_port.get());
        if (p->closed || p->fd < 0) syserror("primitive-move->fdes", EBADF);
        int old_fd = p->fd;
        if (old_fd == target_fd) return h_port.get();
        if (retry_eintr([&]() {
                auto* cur_p = as_obj<PortObj>(h_port.get());
                if (cur_p->closed || cur_p->fd < 0) syserror("primitive-move->fdes", EBADF);
                old_fd = cur_p->fd;
                return ::dup2(old_fd, target_fd);
            }, [&]() { check_pending_signals(); }) < 0) {
            syserror("primitive-move->fdes", errno);
        }
        if (saved_sfd.valid() && old_fd != target_fd) {
            // Commit moved occupying ports ONLY after dup2 succeeded; give each independent ownership
            // if multiple ports shared target_fd so closing one never breaks the other!
            int first_saved = saved_sfd.release();
            bool assigned_first = false;
            for (size_t i = 0; i < occupying.size(); ++i) {
                auto* q = as_obj<PortObj>(occupying[i]);
                if (!q->closed && q->fd == target_fd) {
                    if (!assigned_first) {
                        q->fd = first_saved;
                        q->owns_fd = true;
                        assigned_first = true;
                    } else {
                        int dup_extra = ::dup(first_saved);
                        if (dup_extra >= 0) {
                            q->fd = dup_extra;
                            q->owns_fd = true;
                        } else {
                            q->fd = first_saved;
                            q->owns_fd = false;
                        }
                    }
                }
            }
            if (!assigned_first) ::close(first_saved);
        }
        p = as_obj<PortObj>(h_port.get());
        bool other_uses_old = false;
        for (PortObj* q : heap_.open_ports()) {
            if (q != p && !q->closed && q->kind == PortKind::File && q->fd == old_fd) {
                other_uses_old = true;
                break;
            }
        }
        if (old_fd != target_fd) {
            if (p->owns_fd && p->revealed == 0 && !other_uses_old) {
                ::close(old_fd);
            }
            p->fd = target_fd;
            p->owns_fd = true;
        }
        return h_port.get();
    });
    define_proc("redirect-port", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("redirect-port", 1, a[0], "port");
        if (!is_port(a[1])) wrong_type_arg("redirect-port", 2, a[1], "port");
        HandleScope hs(heap_);
        Handle h_old = hs.create(a[0]);
        Handle h_new = hs.create(a[1]);
        auto* p_old = as_obj<PortObj>(h_old.get());
        auto* p_new = as_obj<PortObj>(h_new.get());
        if (p_old->closed || p_old->fd < 0) wrong_type_arg("redirect-port", 1, h_old.get(), "open file port");
        if (p_new->closed || p_new->fd < 0) wrong_type_arg("redirect-port", 2, h_new.get(), "open file port");
        if (p_old->is_output) port_flush(p_old);
        p_old = as_obj<PortObj>(h_old.get());
        p_new = as_obj<PortObj>(h_new.get());
        if (p_old != p_new && p_new->is_output) port_flush(p_new);
        p_old = as_obj<PortObj>(h_old.get());
        p_new = as_obj<PortObj>(h_new.get());
        if (p_old->closed || p_old->fd < 0) wrong_type_arg("redirect-port", 1, h_old.get(), "open file port");
        if (p_new->closed || p_new->fd < 0) wrong_type_arg("redirect-port", 2, h_new.get(), "open file port");
        auto dup2_checked = [&]() {
            int rc = retry_eintr([&]() { return ::dup2(p_old->fd, p_new->fd); },
                                 [&]() {
                                     check_pending_signals();
                                     p_old = as_obj<PortObj>(h_old.get());
                                     p_new = as_obj<PortObj>(h_new.get());
                                     if (p_old->closed || p_old->fd < 0) wrong_type_arg("redirect-port", 1, h_old.get(), "open file port");
                                     if (p_new->closed || p_new->fd < 0) wrong_type_arg("redirect-port", 2, h_new.get(), "open file port");
                                 });
            if (rc < 0) syserror("redirect-port", errno);
        };
        if (p_old == p_new || p_old->fd == p_new->fd) {
            dup2_checked();
            return SCM_UNSPECIFIED;
        }
        // Sync unread buffered bytes (excluding synthetic unread-char pushback) back to OS fds
        if (p_old->read_pos < p_old->read_buf.size()) {
            off_t back = static_cast<off_t>(p_old->read_buf.size() - p_old->read_pos);
            if (back > 0 && ::lseek(p_old->fd, -back, SEEK_CUR) >= 0) {
                p_old->read_buf.clear();
                p_old->read_pos = 0;
            }
        }
        if (p_new->read_pos < p_new->read_buf.size()) {
            off_t back = static_cast<off_t>(p_new->read_buf.size() - p_new->read_pos);
            if (back > 0) {
                (void)::lseek(p_new->fd, -back, SEEK_CUR);
            }
        }
        dup2_checked();
        // Discard stale unread input buffered from p_new's previous file descriptor.
        p_new->read_buf.clear();
        p_new->read_pos = 0;
        p_new->unread_buf.clear();
        return SCM_UNSPECIFIED;
    });

    define_proc("close-port", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("close-port", 1, a[0], "port");
        return SCM::from_bool(port_close(as_obj<PortObj>(a[0])));
    });
    define_proc("close-input-port", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0]) || !as_obj<PortObj>(a[0])->is_input) {
            wrong_type_arg("close-input-port", 1, a[0], "input port");
        }
        return SCM::from_bool(port_close(as_obj<PortObj>(a[0])));
    });
    define_proc("close-output-port", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0]) || !as_obj<PortObj>(a[0])->is_output) {
            wrong_type_arg("close-output-port", 1, a[0], "output port");
        }
        return SCM::from_bool(port_close(as_obj<PortObj>(a[0])));
    });
    define_proc("close", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_port(a[0])) {
            return SCM::from_bool(port_close(as_obj<PortObj>(a[0])));
        }
        int fd = scm_to_c_int(*this, a[0], "close", 1);
        if (::close(fd) < 0) syserror("close", errno);
        return SCM_BOOL_T;
    });

    // String ports
    define_proc("open-input-string", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("open-input-string", 1, a[0], "string");
        return make_input_string_port(as_obj<StringObj>(a[0])->to_std_string());
    });
    define_proc("open-output-string", 0, 0, false, [](const SCM*, size_t) -> SCM {
        return make_output_string_port();
    });
    define_proc("get-output-string", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0]) || as_obj<PortObj>(a[0])->closed ||
            as_obj<PortObj>(a[0])->kind != PortKind::String || !as_obj<PortObj>(a[0])->is_output) {
            wrong_type_arg("get-output-string", 1, a[0], "open output string port");
        }
        return make_string(as_obj<PortObj>(a[0])->str_buf.view());
    });
    // call-with-input-string & call-with-output-string are installed as pure
    // call/cc-reentrant Scheme procedures in init_core_ho_scheme_prims().

    // Soft ports
    define_proc("make-soft-port", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_vector(a[0]) ||
            (as_obj<VectorObj>(a[0])->elts.size() != 5 && as_obj<VectorObj>(a[0])->elts.size() != 6)) {
            wrong_type_arg("make-soft-port", 1, a[0], "vector of length 5 or 6");
        }
        auto* sv = as_obj<VectorObj>(a[0]);
        for (const SCM& cb : sv->elts) {
            if (!cb.is_false() && !is_procedure(cb)) {
                wrong_type_arg("make-soft-port", 1, a[0], "vector of procedures or #f");
            }
        }
        std::string mode = scm_to_c_path(*this, a[1], "make-soft-port", 2);
        HandleScope hs(heap_);
        Handle h_src = hs.create(a[0]);
        size_t slen = as_obj<VectorObj>(h_src.get())->elts.size();
        // Clone the validated callback vector so later (vector-set! ...) cannot tamper with callbacks.
        Handle h_vec = hs.create(make_vector(slen, SCM_BOOL_F));
        auto* dst = as_obj<VectorObj>(h_vec.get());
        auto* src = as_obj<VectorObj>(h_src.get());
        for (size_t i = 0; i < slen; ++i) {
            gc_store_vec(heap_, dst, dst->elts, i, src->elts[i]);
        }
        auto* p = heap_.alloc<PortObj>();
        p->kind = PortKind::Soft;
        p->soft_vec.set(heap_, p, h_vec.get());
        p->mode_str = mode;
        for (char c : mode) {
            if (c == 'r') p->is_input = true;
            else if (c == 'w' || c == 'a') p->is_output = true;
            else if (c == '+') { p->is_input = true; p->is_output = true; }
        }
        return SCM::from_obj(p);
    });

    define_proc("%make-void-port", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string mode = scm_to_c_path(*this, a[0], "%make-void-port", 1);
        HandleScope hs(heap_);
        Handle h_noop1 = hs.create(make_subr("void-write", 1, 0, false, [](const SCM*, size_t) -> SCM { return SCM_UNSPECIFIED; }));
        Handle h_noop0 = hs.create(make_subr("void-flush", 0, 0, false, [](const SCM*, size_t) -> SCM { return SCM_UNSPECIFIED; }));
        Handle h_eof0  = hs.create(make_subr("void-read", 0, 0, false, [](const SCM*, size_t) -> SCM { return SCM_BOOL_F; }));
        Handle h_vec   = hs.create(make_vector(5, SCM_BOOL_F));
        auto* v = as_obj<VectorObj>(h_vec.get());
        gc_store_vec(heap_, v, v->elts, 0, h_noop1.get());
        gc_store_vec(heap_, v, v->elts, 1, h_noop1.get());
        gc_store_vec(heap_, v, v->elts, 2, h_noop0.get());
        gc_store_vec(heap_, v, v->elts, 3, h_eof0.get());
        gc_store_vec(heap_, v, v->elts, 4, h_noop0.get());
        auto* p = heap_.alloc<PortObj>();
        p->kind = PortKind::Soft;
        p->soft_vec.set(heap_, p, h_vec.get());
        p->mode_str = mode;
        for (char c : mode) {
            if (c == 'r') p->is_input = true;
            else if (c == 'w' || c == 'a') p->is_output = true;
            else if (c == '+') { p->is_input = true; p->is_output = true; }
        }
        return SCM::from_obj(p);
    });

    // Character I/O
    define_proc("read-char", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        SCM port = (nargs >= 1 && !a[0].is_undefined()) ? a[0] : current_input_port();
        if (!is_port(port) || as_obj<PortObj>(port)->closed || !as_obj<PortObj>(port)->is_input) {
            wrong_type_arg("read-char", 1, port, "open input port");
        }
        int c = port_getc(as_obj<PortObj>(port));
        return (c == EOF) ? SCM_EOF : SCM::from_char(static_cast<uint32_t>(c));
    });
    define_proc("peek-char", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        SCM port = (nargs >= 1 && !a[0].is_undefined()) ? a[0] : current_input_port();
        if (!is_port(port) || as_obj<PortObj>(port)->closed || !as_obj<PortObj>(port)->is_input) {
            wrong_type_arg("peek-char", 1, port, "open input port");
        }
        int c = port_peekc(as_obj<PortObj>(port));
        return (c == EOF) ? SCM_EOF : SCM::from_char(static_cast<uint32_t>(c));
    });
    define_proc("unread-char", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        SCM ch = a[0];
        if (!ch.is_char()) wrong_type_arg("unread-char", 1, ch, "char");
        SCM port = (nargs >= 2 && !a[1].is_undefined()) ? a[1] : current_input_port();
        if (!is_port(port) || as_obj<PortObj>(port)->closed || !as_obj<PortObj>(port)->is_input) {
            wrong_type_arg("unread-char", 2, port, "open input port");
        }
        port_ungetc(as_obj<PortObj>(port), static_cast<int>(ch.to_char()));
        return ch;
    });
    define_proc("unread-string", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("unread-string", 1, a[0], "string");
        if (!is_port(a[1]) || as_obj<PortObj>(a[1])->closed || !as_obj<PortObj>(a[1])->is_input) {
            wrong_type_arg("unread-string", 2, a[1], "open input port");
        }
        PinnedStringView psv(a[0]);
        port_ungets(as_obj<PortObj>(a[1]), psv.view());
        return a[0];
    });
    define_proc("write-char", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!a[0].is_char()) wrong_type_arg("write-char", 1, a[0], "char");
        SCM port = (nargs >= 2 && !a[1].is_undefined()) ? a[1] : current_output_port();
        if (!is_port(port) || as_obj<PortObj>(port)->closed || !as_obj<PortObj>(port)->is_output) {
            wrong_type_arg("write-char", 2, port, "open output port");
        }
        port_putc(as_obj<PortObj>(port), static_cast<char>(a[0].to_char()));
        return SCM_UNSPECIFIED;
    });
    define_proc("force-output", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        SCM port = (nargs >= 1 && !a[0].is_undefined()) ? a[0] : current_output_port();
        if (!is_port(port) || as_obj<PortObj>(port)->closed || !as_obj<PortObj>(port)->is_output) {
            wrong_type_arg("force-output", 1, port, "open output port");
        }
        port_flush(as_obj<PortObj>(port));
        return SCM_UNSPECIFIED;
    });
    define_proc("flush-all-ports", 0, 0, false, [](const SCM*, size_t) -> SCM {
        flush_all_ports();
        return SCM_UNSPECIFIED;
    });
    define_proc("drain-input", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("drain-input", 1, a[0], "open input port");
        auto* p = as_obj<PortObj>(a[0]);
        if (p->closed || !p->is_input) wrong_type_arg("drain-input", 1, a[0], "open input port");
        std::string out;
        while (!p->unread_buf.empty()) {
            out.push_back(p->unread_buf.back());
            p->unread_buf.pop_back();
        }
        if (p->kind == PortKind::String) {
            if (p->str_pos < p->str_buf.size()) {
                out.append(p->str_buf.data() + p->str_pos, p->str_buf.size() - p->str_pos);
                p->str_pos = p->str_buf.size();
            }
        } else if (p->read_pos < p->read_buf.size()) {
            out.append(p->read_buf.substr(p->read_pos));
            p->read_pos = p->read_buf.size();
        }
        return make_string(std::move(out));
    });
    define_proc("char-ready?", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        SCM port = (nargs >= 1 && !a[0].is_undefined()) ? a[0] : current_input_port();
        if (!is_port(port)) wrong_type_arg("char-ready?", 1, port, "open input port");
        auto* p = as_obj<PortObj>(port);
        if (p->closed || !p->is_input) wrong_type_arg("char-ready?", 1, port, "open input port");
        if (!p->unread_buf.empty() || p->read_pos < p->read_buf.size()) return SCM_BOOL_T;
        if (p->kind == PortKind::Soft) {
            if (auto sv = SoftPortView::try_from(p)) {
                SCM cb = sv->char_ready_cb(*this);
                if (cb.is_true()) {
                    HandleScope hs(heap_);
                    Handle h_port = hs.create(port);
                    Handle h_cb = hs.create(cb);
                    (void)h_port;
                    SCM r = call0(h_cb.get());
                    return SCM::from_bool(scm_to_int64(r, "char-ready?", 1) > 0);
                }
            }
            return SCM_BOOL_T;
        }
        if (p->kind == PortKind::String) return SCM_BOOL_T;
        if (p->kind == PortKind::File && p->fd >= 0) {
            HandleScope hs(heap_);
            Handle h_p = hs.create(port);
            struct pollfd pfd{};
            int rc = retry_eintr([&]() {
                auto* cur_p = as_obj<PortObj>(h_p.get());
                if (cur_p->closed || cur_p->fd < 0) wrong_type_arg("char-ready?", 1, h_p.get(), "open input port");
                pfd.fd = cur_p->fd;
                pfd.events = POLLIN;
                pfd.revents = 0;
                return ::poll(&pfd, 1, 0);
            }, [&]() { check_pending_signals(); });
            if (rc < 0) syserror("char-ready?", errno);
            if (rc > 0 && (pfd.revents & POLLNVAL)) syserror("char-ready?", EBADF);
            return SCM::from_bool(rc > 0);
        }
        return SCM_BOOL_T;
    });

    // Port metadata
    define_proc("port-filename", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("port-filename", 1, a[0], "port");
        auto* p = as_obj<PortObj>(a[0]);
        if (!p->filename_scm.is_false()) return p->filename_scm.get();
        return p->filename.empty() ? SCM_BOOL_F : make_string(p->filename);
    });
    define_proc("set-port-filename!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("set-port-filename!", 1, a[0], "port");
        auto* p = as_obj<PortObj>(a[0]);
        p->filename = is_string(a[1]) ? as_obj<StringObj>(a[1])->to_std_string() : "";
        p->filename_scm.set(heap_, p, a[1]);
        return SCM_UNSPECIFIED;
    });
    define_proc("port-line", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("port-line", 1, a[0], "port");
        return make_integer(as_obj<PortObj>(a[0])->line);
    });
    define_proc("set-port-line!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("set-port-line!", 1, a[0], "port");
        as_obj<PortObj>(a[0])->line = static_cast<long>(scm_to_int64(a[1], "set-port-line!", 2));
        return SCM_UNSPECIFIED;
    });
    define_proc("port-column", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("port-column", 1, a[0], "port");
        return make_integer(as_obj<PortObj>(a[0])->column);
    });
    define_proc("set-port-column!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("set-port-column!", 1, a[0], "port");
        as_obj<PortObj>(a[0])->column = static_cast<long>(scm_to_int64(a[1], "set-port-column!", 2));
        return SCM_UNSPECIFIED;
    });
    define_proc("port-mode", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("port-mode", 1, a[0], "port");
        return make_string(as_obj<PortObj>(a[0])->mode_str);
    });

    // Seek / ftell / truncate-file / setvbuf
    define_proc("seek", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        SCM target = a[0];
        SCM off_arg = a[1];
        if (!is_port(target) && !is_exact_integer(target)) {
            wrong_type_arg("seek", 1, target, "port or integer");
        }
        int raw_fd = -1;
        if (!is_port(target)) {
            raw_fd = scm_to_c_int(*this, target, "seek", 1);
        }
        int64_t offset = scm_to_int64(off_arg, "seek", 2);
        int whence = scm_to_c_int(*this, a[2], "seek", 3);
        if (is_port(target)) {
            auto* p = as_obj<PortObj>(target);
            if (p->closed) misc_error("seek", "Port is closed");
            if (p->kind == PortKind::Soft) misc_error("seek", "seek not supported on soft ports");
            if (p->kind != PortKind::String && (p->kind != PortKind::File || p->fd < 0)) {
                HandleScope hs(heap_);
                Handle h_target = hs.create(target);
                misc_error("seek", "port is not seekable: ~S", list1(h_target));
            }
            // Special case: (seek port 0 SEEK_CUR) is ftell — MUST NOT discard unread_buf or read_buf!
            if (whence == SEEK_CUR && offset == 0) {
                if (p->kind == PortKind::String) {
                    int64_t pos = static_cast<int64_t>(p->str_pos) - static_cast<int64_t>(p->unread_buf.size());
                    return make_integer(pos);
                }
                HandleScope hs(heap_);
                Handle h_target = hs.create(target);
                if (p->is_output) port_flush(p);
                p = as_obj<PortObj>(h_target.get());
                if (p->closed || p->fd < 0) misc_error("seek", "Port is closed");
                off_t r = ::lseek(p->fd, 0, SEEK_CUR);
                if (r < 0) syserror("seek", errno);
                r -= static_cast<off_t>((p->read_buf.size() - p->read_pos) + p->unread_buf.size());
                return make_integer(static_cast<int64_t>(r));
            }
            if (p->kind == PortKind::String) {
                int64_t cur_pos = static_cast<int64_t>(p->str_pos) - static_cast<int64_t>(p->unread_buf.size());
                int64_t base = 0;
                if (whence == SEEK_SET) base = 0;
                else if (whence == SEEK_CUR) base = cur_pos;
                else if (whence == SEEK_END) base = static_cast<int64_t>(p->str_buf.size());
                else misc_error("seek", "invalid whence");
                int64_t np = 0;
                if (__builtin_add_overflow(base, offset, &np) ||
                    np < 0 || (!p->is_output && static_cast<size_t>(np) > p->str_buf.size())) {
                    misc_error("seek", "invalid seek offset");
                }
                if (p->is_output && static_cast<uint64_t>(np) > (64ULL << 20)) {
                    out_of_range("seek", off_arg);
                }
                if (p->is_output && static_cast<size_t>(np) > p->str_buf.size()) {
                    p->str_buf.resize(static_cast<size_t>(np), '\0');
                }
                p->unread_buf.clear();
                p->str_pos = static_cast<size_t>(np);
                return make_integer(np);
            }
            HandleScope hs(heap_);
            Handle h_target = hs.create(target);
            if (p->is_output) port_flush(p);
            p = as_obj<PortObj>(h_target.get());
            if (p->closed || p->fd < 0) misc_error("seek", "Port is closed");
            if (whence == SEEK_CUR) {
                int64_t buffered = static_cast<int64_t>((p->read_buf.size() - p->read_pos) + p->unread_buf.size());
                if (__builtin_sub_overflow(offset, buffered, &offset)) {
                    syserror("seek", EINVAL);
                }
            }
            off_t r = ::lseek(p->fd, static_cast<off_t>(offset), whence);
            if (r < 0) syserror("seek", errno);
            p->unread_buf.clear();
            p->read_buf.clear();
            p->read_pos = 0;
            return make_integer(static_cast<int64_t>(r));
        }
        off_t r = ::lseek(raw_fd, static_cast<off_t>(offset), whence);
        if (r < 0) syserror("seek", errno);
        return make_integer(static_cast<int64_t>(r));
    });
    define_proc("ftell", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        SCM target = a[0];
        if (is_port(target)) {
            auto* p = as_obj<PortObj>(target);
            if (p->closed) wrong_type_arg("ftell", 1, target, "open port");
            if (p->kind == PortKind::String) {
                int64_t pos = static_cast<int64_t>(p->str_pos) - static_cast<int64_t>(p->unread_buf.size());
                return make_integer(pos);
            }
            if (p->kind != PortKind::File || p->fd < 0) {
                HandleScope hs(heap_);
                Handle h_target = hs.create(target);
                misc_error("ftell", "port is not seekable: ~S", list1(h_target));
            }
            HandleScope hs(heap_);
            Handle h_target = hs.create(target);
            if (p->is_output) port_flush(p);
            p = as_obj<PortObj>(h_target.get());
            if (p->closed || p->fd < 0) wrong_type_arg("ftell", 1, h_target.get(), "open port");
            off_t r = ::lseek(p->fd, 0, SEEK_CUR);
            if (r < 0) syserror("ftell", errno);
            r -= static_cast<off_t>(p->read_buf.size() - p->read_pos + p->unread_buf.size());
            return make_integer(static_cast<int64_t>(r));
        }
        int fd = scm_to_c_int(*this, target, "ftell", 1);
        off_t r = ::lseek(fd, 0, SEEK_CUR);
        if (r < 0) syserror("ftell", errno);
        return make_integer(static_cast<int64_t>(r));
    });
    define_proc("truncate-file", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        SCM target = a[0];
        bool has_len = (nargs >= 2 && !a[1].is_undefined());
        SCM len_arg = has_len ? a[1] : SCM_UNDEFINED;
        if (is_string(target)) {
            if (!has_len) misc_error("truncate-file", "must supply length for filename");
            std::string path = scm_to_c_path(*this, target, "truncate-file", 1);
            off_t len = static_cast<off_t>(scm_to_int64(len_arg, "truncate-file", 2));
            if (retry_eintr([&]() { return ::truncate(path.c_str(), len); },
                            [&]() { check_pending_signals(); }) < 0) syserror("truncate-file", errno);
            return SCM_UNSPECIFIED;
        }
        int fd = -1;
        off_t len = 0;
        HandleScope hs_trunc(heap_);
        Handle h_target = hs_trunc.create(target);
        bool target_is_port = is_port(target);
        if (target_is_port) {
            auto* p = as_obj<PortObj>(target);
            if (p->closed) wrong_type_arg("truncate-file", 1, target, "open file port");
            // Validate length BEFORE flushing or mutating read/unread buffers so rejected calls preserve pushback!
            int64_t req_len = 0;
            if (has_len) {
                req_len = scm_to_int64(len_arg, "truncate-file", 2);
                if (req_len < 0) {
                    if (p->kind == PortKind::String) out_of_range("truncate-file", len_arg);
                    syserror("truncate-file", EINVAL);
                }
            }
            if (p->kind == PortKind::String) {
                if (!p->is_output) wrong_type_arg("truncate-file", 1, target, "open output port");
                if (has_len && static_cast<uint64_t>(req_len) > (64ULL << 20)) out_of_range("truncate-file", len_arg);
                size_t new_len = has_len ? static_cast<size_t>(req_len) : p->str_pos;
                p->str_buf.resize(new_len, '\0');
                if (p->str_pos > new_len) p->str_pos = new_len;
                return SCM_UNSPECIFIED;
            }
            if (p->kind != PortKind::File || p->fd < 0) wrong_type_arg("truncate-file", 1, target, "open file port");
            if (!p->is_output) wrong_type_arg("truncate-file", 1, target, "open output port");
            port_flush(p);
            p = as_obj<PortObj>(h_target.get());
            if (p->closed || p->fd < 0) wrong_type_arg("truncate-file", 1, h_target.get(), "open file port");
            fd = p->fd;
            size_t buffered_in = (p->read_buf.size() - p->read_pos) + p->unread_buf.size();
            off_t logical_pos = -1;
            if (buffered_in > 0 || !has_len) {
                off_t cur = ::lseek(fd, 0, SEEK_CUR);
                if (cur < 0) syserror("truncate-file", errno);
                logical_pos = cur - static_cast<off_t>(buffered_in);
                if (logical_pos < 0) logical_pos = 0;
            }
            p->read_buf.clear(); p->read_pos = 0; p->unread_buf.clear();
            if (logical_pos >= 0 && buffered_in > 0) {
                if (::lseek(fd, logical_pos, SEEK_SET) < 0) syserror("truncate-file", errno);
            }
            len = has_len ? static_cast<off_t>(req_len) : logical_pos;
        } else {
            fd = scm_to_c_int(*this, target, "truncate-file", 1);
            if (has_len) {
                len = static_cast<off_t>(scm_to_int64(len_arg, "truncate-file", 2));
            } else {
                len = ::lseek(fd, 0, SEEK_CUR);
                if (len < 0) syserror("truncate-file", errno);
            }
        }
        if (retry_eintr([&]() {
                int cur_fd = fd;
                if (target_is_port) {
                    auto* p = as_obj<PortObj>(h_target.get());
                    if (p->closed || p->kind != PortKind::File || p->fd < 0) {
                        wrong_type_arg("truncate-file", 1, h_target.get(), "open file port");
                    }
                    cur_fd = p->fd;
                }
                return ::ftruncate(cur_fd, len);
            }, [&]() { check_pending_signals(); }) < 0) syserror("truncate-file", errno);
        return SCM_UNSPECIFIED;
    });
    define_proc("setvbuf", 2, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("setvbuf", 1, a[0], "port");
        auto* p = as_obj<PortObj>(a[0]);
        if (p->closed || p->kind != PortKind::File) {
            wrong_type_arg("setvbuf", 1, a[0], "open file port");
        }
        int mode = scm_to_c_int(*this, a[1], "setvbuf", 2);
        if (mode != _IONBF && mode != _IOLBF && mode != _IOFBF) {
            out_of_range("setvbuf", a[1]);
        }
        bool has_size = (nargs >= 3 && !a[2].is_undefined());
        int64_t sz = 0;
        if (has_size) {
            sz = scm_to_int64(a[2], "setvbuf", 3);
            if (sz < 0 || sz > (64LL << 20)) out_of_range("setvbuf", a[2]);
            if (mode == _IONBF && sz > 0) out_of_range("setvbuf", a[2]);
        }
        // Validate everything BEFORE flushing or mutating port state so a rejected
        // setvbuf leaves any pending output intact in its original buffer!
        HandleScope hs(heap_);
        Handle h_p = hs.create(a[0]);
        if (p->is_output && !p->write_buf.empty()) {
            port_flush(p);
            p = as_obj<PortObj>(h_p.get());
            if (p->closed) wrong_type_arg("setvbuf", 1, h_p.get(), "open file port");
        }
        // GNU Guile discards previous read buffer contents when replacing the buffer.
        p->read_buf.clear();
        p->read_pos = 0;
        p->unread_buf.clear();
        if (mode == _IONBF || (has_size && sz == 0)) {
            p->buf_mode = _IONBF;
            p->read_buf_size = 1;
            p->write_buf_size = 0;
        } else if (has_size && sz > 0) {
            p->buf_mode = mode;
            p->read_buf_size = static_cast<size_t>(sz);
            p->write_buf_size = static_cast<size_t>(sz);
        } else {
            p->buf_mode = mode;
            p->read_buf_size = 16384;
            p->write_buf_size = 4096;
        }
        // Sync port-mode buffering flags ('0' for unbuffered, 'l' for line-buffered)
        std::string new_mode;
        for (char mc : p->mode_str) {
            if (mc != '0' && mc != 'l') new_mode.push_back(mc);
        }
        if (p->buf_mode == _IONBF) new_mode.push_back('0');
        else if (p->buf_mode == _IOLBF) new_mode.push_back('l');
        p->mode_str = std::move(new_mode);
        return SCM_UNSPECIFIED;
    });
    define_proc("isatty?", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("isatty?", 1, a[0], "port");
        auto* p = as_obj<PortObj>(a[0]);
        if (p->closed || p->fd < 0) return SCM_BOOL_F;
        return SCM::from_bool(::isatty(p->fd) != 0);
    });
    define_proc("ttyname", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_port(a[0])) wrong_type_arg("ttyname", 1, a[0], "port");
        auto* p = as_obj<PortObj>(a[0]);
        if (p->closed) wrong_type_arg("ttyname", 1, a[0], "open port");
        int fd = p->fd;
        if (fd < 0) return SCM_BOOL_F;
        errno = 0;
        char* name = ::ttyname(fd);
        if (!name) syserror("ttyname", errno ? errno : ENOTTY);
        return make_string(name);
    });
    define_proc("%active-ports-list", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        ScmRootVec ports(heap_);
        const auto& open = heap_.open_ports();
        for (size_t i = open.size(); i > 0; --i) {
            PortObj* p = open[i - 1];
            if (!p->closed) {
                ports.push_back(SCM::from_obj(p));
            }
        }
        return list_n(ports);
    });
    define_proc("close-all-ports-except", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        SCM keep = nargs > 0 ? a[0] : SCM_EOL;
        int pos = 1;
        for (SCM k = keep; is_pair(k); k = cdr(k), ++pos) {
            if (!is_port(car(k))) wrong_type_arg("close-all-ports-except", pos, car(k), "port");
        }
        ScmRootVec to_close(heap_);
        for (PortObj* p : heap_.open_ports()) {
            if (!p->closed) {
                SCM ps = SCM::from_obj(p);
                if (scm_memq(ps, keep).is_false()) {
                    to_close.push_back(ps);
                }
            }
        }
        for (size_t i = 0; i < to_close.size(); ++i) {
            port_close(as_obj<PortObj>(to_close[i]));
        }
        return SCM_UNSPECIFIED;
    });

    // simple-format
    define_proc("simple-format", 2, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        SCM port = SCM_BOOL_F;
        if (!a[0].is_false()) {
            port = (a[0] == SCM_BOOL_T) ? current_output_port() : a[0];
            if (!is_port(port) || as_obj<PortObj>(port)->closed || !as_obj<PortObj>(port)->is_output) {
                wrong_type_arg("simple-format", 1, (a[0] == SCM_BOOL_T) ? port : a[0], "open output port or boolean");
            }
        }
        if (!is_string(a[1])) wrong_type_arg("simple-format", 2, a[1], "string");
        PinnedStringView fmt_pin(a[1]);
        std::string_view fmt = fmt_pin.view();
        SCM rest = nargs > 2 ? a[2] : SCM_EOL;
        if (a[0].is_false()) {
            HandleScope hs(heap_);
            Handle h_sp = hs.create(make_output_string_port());
            struct TempPortClose {
                Handle& sp;
                ~TempPortClose() noexcept { as_obj<PortObj>(sp.get())->closed = true; }
            } close_guard{h_sp};
            simple_format_to_port(h_sp.get(), fmt, rest, true);
            return make_string(as_obj<PortObj>(h_sp.get())->str_buf.view());
        }
        simple_format_to_port(port, fmt, rest, true);
        return SCM_UNSPECIFIED;
    });

    // rdelim & rw builtins
    auto define_rdelim = [this]() {
        define_proc("%read-delimited!", 3, 3, false, [this](const SCM* a, size_t nargs) -> SCM {
            // (%read-delimited! delims buf gobble [port [start [end]]])
            if (!is_string(a[0])) wrong_type_arg("%read-delimited!", 1, a[0], "string");
            if (!is_string(a[1])) wrong_type_arg("%read-delimited!", 2, a[1], "string");
            auto* buf = as_obj<StringObj>(a[1]);
            if (buf->is_read_only()) {
                HandleScope hs(heap_);
                Handle h_buf = hs.create(a[1]);
                misc_error("%read-delimited!", "string is read-only: ~S", list1(h_buf));
            }
            // Pin both StringBufs so GC compaction inside soft-port callbacks cannot relocate/free them
            PinnedStringView delims_pin(a[0]);
            std::string_view delims = delims_pin.view();
            PinnedStringView buf_pin(a[1]);
            char* buf_data = buf_pin.mutable_data();
            size_t buf_len = buf_pin.size();
            bool gobble = a[2].is_true();
            SCM port = (nargs >= 4 && !a[3].is_undefined()) ? a[3] : current_input_port();
            if (!is_port(port) || as_obj<PortObj>(port)->closed || !as_obj<PortObj>(port)->is_input) {
                wrong_type_arg("%read-delimited!", 4, port, "open input port");
            }
            int64_t start = (nargs >= 5 && !a[4].is_undefined()) ? scm_to_int64(a[4], "%read-delimited!", 5) : 0;
            int64_t end = (nargs >= 6 && !a[5].is_undefined()) ? scm_to_int64(a[5], "%read-delimited!", 6) : static_cast<int64_t>(buf_len);
            if (start < 0 || static_cast<size_t>(start) > buf_len) out_of_range("%read-delimited!", a[4]);
            if (end < start || static_cast<size_t>(end) > buf_len) out_of_range("%read-delimited!", (nargs >= 6 && !a[5].is_undefined()) ? a[5] : a[4]);
            HandleScope hs(heap_);
            Handle h_port = hs.create(port);
            int64_t count = 0;
            SCM term = SCM_BOOL_F;
            while (start + count < end) {
                int c = port_getc(as_obj<PortObj>(h_port.get()));
                if (c == EOF) { term = SCM_EOF; break; }
                if (delims.find(static_cast<char>(c)) != std::string_view::npos) {
                    term = SCM::from_char(static_cast<uint32_t>(c));
                    if (!gobble) port_ungetc(as_obj<PortObj>(h_port.get()), c);
                    break;
                }
                buf_data[start + count] = static_cast<char>(c);
                ++count;
            }
            Handle h_cnt = hs.create(make_integer(count));
            return cons(imm_scm(term), h_cnt);
        });

        define_proc("%read-line", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
            SCM port = (nargs >= 1 && !a[0].is_undefined()) ? a[0] : current_input_port();
            if (!is_port(port) || as_obj<PortObj>(port)->closed || !as_obj<PortObj>(port)->is_input) {
                wrong_type_arg("%read-line", 1, port, "open input port");
            }
            HandleScope hs(heap_);
            Handle h_port = hs.create(port);
            std::string line;
            int c;
            while ((c = port_getc(as_obj<PortObj>(h_port.get()))) != EOF) {
                if (c == '\n') {
                    Handle h_line = hs.create(make_string(std::move(line)));
                    return cons(h_line, imm_char('\n'));
                }
                line.push_back(static_cast<char>(c));
            }
            if (line.empty()) return cons(SCM_EOF_R, SCM_EOF_R);
            Handle h_line = hs.create(make_string(std::move(line)));
            return cons(h_line, SCM_EOF_R);
        });

        define_proc("write-line", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
            SCM port = (nargs >= 2 && !a[1].is_undefined()) ? a[1] : current_output_port();
            if (!is_port(port) || as_obj<PortObj>(port)->closed || !as_obj<PortObj>(port)->is_output) {
                wrong_type_arg("write-line", 2, port, "open output port");
            }
            HandleScope hs(heap_);
            Handle h_port = hs.create(port);
            write_to_port(a[0], h_port.get(), true);
            port_putc(as_obj<PortObj>(h_port.get()), '\n');
            return SCM_UNSPECIFIED;
        });
    };
    define_proc("%init-rdelim-builtins", 0, 0, false, [define_rdelim](const SCM*, size_t) -> SCM {
        define_rdelim();
        return SCM_UNSPECIFIED;
    });

    auto define_rw = [this]() {
        define_proc("read-string!/partial", 1, 3, false, [this](const SCM* a, size_t nargs) -> SCM {
            if (!is_string(a[0])) wrong_type_arg("read-string!/partial", 1, a[0], "string");
            auto* buf = as_obj<StringObj>(a[0]);
            if (buf->is_read_only()) {
                HandleScope hs(heap_);
                Handle h_buf = hs.create(a[0]);
                misc_error("read-string!/partial", "string is read-only: ~S", list1(h_buf));
            }
            SCM port = (nargs >= 2 && !a[1].is_undefined()) ? a[1] : current_input_port();
            int64_t start = (nargs >= 3 && !a[2].is_undefined()) ? scm_to_int64(a[2], "read-string!/partial", 3) : 0;
            int64_t end = (nargs >= 4 && !a[3].is_undefined()) ? scm_to_int64(a[3], "read-string!/partial", 4) : static_cast<int64_t>(buf->len);
            if (start < 0 || static_cast<size_t>(start) > buf->len) out_of_range("read-string!/partial", a[2]);
            if (end < start || static_cast<size_t>(end) > buf->len) out_of_range("read-string!/partial", (nargs >= 4 && !a[3].is_undefined()) ? a[3] : a[2]);
            int fd = -1;
            PortObj* p = nullptr;
            if (is_port(port)) {
                p = as_obj<PortObj>(port);
                if (p->closed || !p->is_input || p->kind != PortKind::File || p->fd < 0) {
                    wrong_type_arg("read-string!/partial", 2, port, "open input file port");
                }
                fd = p->fd;
            } else if (is_exact_integer(port)) {
                fd = scm_to_c_int(*this, port, "read-string!/partial", 2);
            } else {
                wrong_type_arg("read-string!/partial", 2, port, "open input file port or integer");
            }
            if (start == end) return make_integer(0);

            HandleScope hs(heap_);
            Handle h_port = hs.create(port);
            Handle h_buf = hs.create(a[0]);
            PinnedStringView psv(h_buf.get());
            char* dst = psv.mutable_data();
            int64_t count = 0;
            ssize_t n;
            while (true) {
                if (p) {
                    p = as_obj<PortObj>(h_port.get());
                    if (p->closed || !p->is_input || p->kind != PortKind::File || p->fd < 0) {
                        wrong_type_arg("read-string!/partial", 2, h_port.get(), "open input file port");
                    }
                    // Drain any already-buffered bytes on a file port without advancing port line/column (matching Guile 1.8)
                    while (start + count < end && !p->unread_buf.empty()) {
                        dst[start + count++] = p->unread_buf.back();
                        p->unread_buf.pop_back();
                    }
                    while (start + count < end && p->read_pos < p->read_buf.size()) {
                        dst[start + count++] = p->read_buf[p->read_pos++];
                    }
                    if (count > 0) return make_integer(count);
                    if (p->is_output && !p->write_buf.empty()) {
                        port_flush(p);
                        continue;
                    }
                    fd = p->fd;
                }
                n = ::read(fd, dst + start, static_cast<size_t>(end - start));
                if (n < 0 && errno == EINTR) {
                    check_pending_signals();
                    continue;
                }
                break;
            }
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) return make_integer(0);
                syserror("read-string!/partial", errno);
            }
            if (n == 0) return SCM_BOOL_F;
            return make_integer(n);
        });
        define_proc("write-string/partial", 1, 3, false, [this](const SCM* a, size_t nargs) -> SCM {
            if (!is_string(a[0])) wrong_type_arg("write-string/partial", 1, a[0], "string");
            PinnedStringView buf_pin(a[0]);
            std::string_view sv = buf_pin.view();
            SCM port = (nargs >= 2 && !a[1].is_undefined()) ? a[1] : current_output_port();
            int64_t start = (nargs >= 3 && !a[2].is_undefined()) ? scm_to_int64(a[2], "write-string/partial", 3) : 0;
            int64_t end = (nargs >= 4 && !a[3].is_undefined()) ? scm_to_int64(a[3], "write-string/partial", 4) : static_cast<int64_t>(sv.size());
            if (start < 0 || static_cast<size_t>(start) > sv.size()) out_of_range("write-string/partial", a[2]);
            if (end < start || static_cast<size_t>(end) > sv.size()) out_of_range("write-string/partial", (nargs >= 4 && !a[3].is_undefined()) ? a[3] : a[2]);
            // Guile 1.8: a zero-byte partial write returns 0 immediately without checking port status
            if (start == end) return make_integer(0);
            int fd = -1;
            PortObj* p = nullptr;
            if (is_port(port)) {
                p = as_obj<PortObj>(port);
                if (p->closed || !p->is_output || p->kind != PortKind::File || p->fd < 0) {
                    wrong_type_arg("write-string/partial", 2, port, "open output file port");
                }
                fd = p->fd;
            } else if (is_exact_integer(port)) {
                fd = scm_to_c_int(*this, port, "write-string/partial", 2);
            } else {
                wrong_type_arg("write-string/partial", 2, port, "open output file port or integer");
            }
            HandleScope hs(heap_);
            Handle h_port = hs.create(port);
            Handle h_str = hs.create(a[0]);
            (void)h_str;
            size_t len = static_cast<size_t>(end - start);
            if (p != nullptr) rewind_input_buf_for_write(p);
            auto flush_write_buf_nonblocking = [&](PortObj* fp) -> bool {
                while (!fp->write_buf.empty()) {
                    ssize_t wn = ::write(fp->fd, fp->write_buf.data(), fp->write_buf.size());
                    if (wn < 0) {
                        if (errno == EINTR) {
                            check_pending_signals();
                            fp = as_obj<PortObj>(h_port.get());
                            if (fp->closed || !fp->is_output || fp->kind != PortKind::File || fp->fd < 0) {
                                wrong_type_arg("write-string/partial", 2, h_port.get(), "open output file port");
                            }
                            continue;
                        }
                        if (errno == EAGAIN || errno == EWOULDBLOCK) return false;
                        syserror("write-string/partial", errno);
                    }
                    if (wn == 0) return false;
                    fp->write_buf.erase(0, static_cast<size_t>(wn));
                }
                return true;
            };
            if (p != nullptr && p->buf_mode != _IONBF) {
                size_t wcap = p->effective_write_buf_cap();
                size_t avail = (p->write_buf.size() < wcap) ? (wcap - p->write_buf.size()) : 0;
                // Guile 1.8 write-string/partial buffers bytes that fit without forcing line-buffer flush
                if (len < avail) {
                    p->write_buf.append(sv.data() + start, len);
                    return make_integer(static_cast<int64_t>(len));
                }
                if (len == avail) {
                    p->write_buf.append(sv.data() + start, len);
                    (void)flush_write_buf_nonblocking(p);
                    return make_integer(static_cast<int64_t>(len));
                }
                if (!p->write_buf.empty()) {
                    if (!flush_write_buf_nonblocking(p)) return make_integer(0);
                    p = as_obj<PortObj>(h_port.get());
                }
            }
            ssize_t n;
            while (true) {
                if (p) {
                    p = as_obj<PortObj>(h_port.get());
                    if (p->closed || !p->is_output || p->kind != PortKind::File || p->fd < 0) {
                        wrong_type_arg("write-string/partial", 2, h_port.get(), "open output file port");
                    }
                    rewind_input_buf_for_write(p);
                    if (!p->write_buf.empty()) {
                        if (!flush_write_buf_nonblocking(p)) return make_integer(0);
                        continue;
                    }
                    fd = p->fd;
                }
                n = ::write(fd, sv.data() + start, static_cast<size_t>(end - start));
                if (n < 0 && errno == EINTR) {
                    check_pending_signals();
                    continue;
                }
                break;
            }
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) return make_integer(0);
                syserror("write-string/partial", errno);
            }
            return make_integer(n);
        });
    };
    define_proc("%init-rw-builtins", 0, 0, false, [define_rw](const SCM*, size_t) -> SCM {
        define_rw();
        return SCM_UNSPECIFIED;
    });

    // Constants for buffering and seek
    define("_IONBF", make_integer(_IONBF));
    define("_IOLBF", make_integer(_IOLBF));
    define("_IOFBF", make_integer(_IOFBF));
    define("SEEK_SET", make_integer(SEEK_SET));
    define("SEEK_CUR", make_integer(SEEK_CUR));
    define("SEEK_END", make_integer(SEEK_END));
}

} // namespace guile
