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
#include <cerrno>
#include <climits>
#include <cstring>

namespace guile {

namespace {

std::string safe_strerror(int errnum) {
    char buf[256];
    buf[0] = '\0';
#if defined(__GLIBC__) && defined(_GNU_SOURCE)
    const char* s = ::strerror_r(errnum, buf, sizeof(buf));
    return (s && s[0] != '\0') ? std::string(s) : ("Unknown error: " + std::to_string(errnum));
#else
    if (::strerror_r(errnum, buf, sizeof(buf)) == 0 && buf[0] != '\0') {
        return std::string(buf);
    }
    return "Unknown error: " + std::to_string(errnum);
#endif
}

} // namespace

[[noreturn]] void VM::throw_scm(SCM key, SCM args) {
    throw SchemeThrow(key, args);
}

[[noreturn]] void VM::error(SCM key, const char* subr, const std::string& msg, SCM args, SCM rest) {
    HandleScope hs(heap_);
    Handle h_key = hs.create(key);
    Handle h_args = hs.create(args);
    Handle h_rest = hs.create(rest);
    Handle h_subr = hs.create(subr ? make_string(subr) : SCM_BOOL_F);
    Handle h_msg = hs.create(make_string(msg));
    SCM payload = list4(h_subr, h_msg, h_args, h_rest);
    throw_scm(h_key.get(), payload);
}

[[noreturn]] void VM::misc_error(const char* subr, const std::string& msg, SCM args) {
    error(sym_misc_error, subr, msg, args, SCM_BOOL_F);
}

[[noreturn]] void VM::wrong_type_arg(const char* subr, int pos, SCM bad_val, const char* expected) {
    HandleScope hs(heap_);
    Handle h_bad = hs.create(bad_val);
    std::string msg;
    Handle h_margs = hs.create(SCM_EOL);
    if (expected && pos > 0) {
        msg = "Wrong type argument in position ~A (expecting ~A): ~S";
        Handle h_pos = hs.create(make_integer(pos));
        Handle h_exp = hs.create(make_string(expected));
        h_margs.set(list3(h_pos, h_exp, h_bad));
    } else if (expected) {
        msg = "Wrong type argument (expecting ~A): ~S";
        Handle h_exp = hs.create(make_string(expected));
        h_margs.set(list2(h_exp, h_bad));
    } else if (pos > 0) {
        msg = "Wrong type argument in position ~A: ~S";
        Handle h_pos = hs.create(make_integer(pos));
        h_margs.set(list2(h_pos, h_bad));
    } else {
        msg = "Wrong type argument: ~S";
        h_margs.set(list1(h_bad));
    }
    SCM rest = list1(h_bad);
    error(sym_wrong_type_arg, subr, msg, h_margs.get(), rest);
}

[[noreturn]] void VM::wrong_num_args(const char* subr, SCM proc) {
    HandleScope hs(heap_);
    Handle h_proc = hs.create(proc);
    std::string msg = "Wrong number of arguments to ~A";
    Handle h_arg = hs.create(h_proc.get().is_true() ? h_proc.get() : (subr ? make_string(subr) : SCM_BOOL_F));
    SCM margs = list1(h_arg);
    error(sym_wrong_num_args, nullptr, msg, margs, SCM_BOOL_F);
}

[[noreturn]] void VM::out_of_range(const char* subr, SCM bad_val) {
    HandleScope hs(heap_);
    Handle h_bad = hs.create(bad_val);
    Handle h_margs = hs.create(list1(h_bad));
    SCM rest = list1(h_bad);
    error(sym_out_of_range, subr, "Value out of range: ~S", h_margs.get(), rest);
}

[[noreturn]] void VM::syserror(const char* subr, int errnum, const std::string& extra) {
    HandleScope hs(heap_);
    std::string emsg = safe_strerror(errnum);
    Handle h_emsg = hs.create(make_string(emsg));
    Handle h_margs = hs.create(SCM_EOL);
    if (!extra.empty()) {
        Handle h_extra = hs.create(make_string(extra));
        h_margs.set(list2(h_emsg, h_extra));
    } else {
        h_margs.set(list1(h_emsg));
    }
    Handle h_errnum = hs.create(make_integer(errnum));
    SCM rest = list1(h_errnum);
    error(sym_system_error, subr, extra.empty() ? "~A" : "~A: ~S", h_margs.get(), rest);
}

[[noreturn]] void VM::num_overflow(const char* subr) {
    error(sym_numerical_overflow, subr, "Numerical overflow", SCM_BOOL_F, SCM_BOOL_F);
}

void VM::init_error() {
    define_proc("scm-error", 5, 0, false, [this](const SCM* args, size_t) -> SCM {
        // (scm-error key subr message args data)
        if (!is_symbol(args[0])) wrong_type_arg("scm-error", 1, args[0], "symbol");
        HandleScope hs(heap_);
        Handle h_key = hs.create(args[0]);
        Handle h_subr = hs.create(args[1]);
        Handle h_msg = hs.create(args[2]);
        Handle h_args = hs.create(args[3]);
        Handle h_data = hs.create(args[4]);
        SCM payload = list4(h_subr, h_msg, h_args, h_data);
        throw_scm(h_key.get(), payload);
    });

    define_proc("strerror", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        int64_t e = scm_to_int64(args[0], "strerror", 1);
        if (e < INT_MIN || e > INT_MAX) out_of_range("strerror", args[0]);
        return make_string(safe_strerror(static_cast<int>(e)));
    });

    define_proc("system-error-errno", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        // args[0] is exception args: (key subr msg args (errno))
        SCM a = args[0];
        if (is_pair(a) && car(a) == sym_system_error) {
            SCM rest = cdr(a);
            // skip subr, msg, msg-args -> data
            for (int i = 0; i < 3 && is_pair(rest); ++i) rest = cdr(rest);
            if (is_pair(rest) && is_pair(car(rest))) {
                return car(car(rest));
            }
        }
        return SCM_BOOL_F;
    });
}

[[noreturn]] void VM::rethrow_cpp_exception_as_scheme(const char* subr) {
    try {
        throw;
    } catch (const SchemeThrow&) {
        throw;
    } catch (const ContinuationEscape&) {
        throw;
    } catch (const std::overflow_error&) {
        num_overflow(subr);
    } catch (const std::bad_alloc&) {
        out_of_range(subr, SCM_BOOL_F);
    } catch (const std::length_error&) {
        out_of_range(subr, SCM_BOOL_F);
    } catch (const std::out_of_range&) {
        out_of_range(subr, SCM_BOOL_F);
    } catch (const std::exception& e) {
        misc_error(subr, e.what() ? e.what() : "C++ runtime exception");
    } catch (...) {
        misc_error(subr, "unknown C++ exception");
    }
}

} // namespace guile
