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
#include <climits>
#include <regex.h>

#ifndef REG_BASIC
#define REG_BASIC 0
#endif
#include <vector>

namespace guile {

static int regex_flag_to_int(VM& vm, SCM obj, const char* subr, int pos) {
    return scm_to_c_int_checked(vm, obj, subr, pos);
}

void VM::init_regex() {
    constexpr int GUILE_REG_BASIC_FLAG = 1 << 20;
    define("regexp/basic",    make_integer(GUILE_REG_BASIC_FLAG));
    define("regexp/extended", make_integer(REG_EXTENDED));
    define("regexp/icase",    make_integer(REG_ICASE));
    define("regexp/newline",  make_integer(REG_NEWLINE));
    define("regexp/notbol",   make_integer(REG_NOTBOL));
    define("regexp/noteol",   make_integer(REG_NOTEOL));

    define_proc("regexp?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_regexp(a[0]));
    });

    define_proc("make-regexp", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        std::string pattern = scm_to_cstr_no_nul(*this, a[0], "make-regexp", 1);
        constexpr int ALLOWED_CFLAGS = REG_EXTENDED | REG_ICASE | REG_NEWLINE;
        int flags = REG_EXTENDED;
        SCM rest = nargs > 1 ? a[1] : SCM_EOL;
        int arg_pos = 2;
        while (is_pair(rest)) {
            int f = regex_flag_to_int(*this, car(rest), "make-regexp", arg_pos++);
            if (f == GUILE_REG_BASIC_FLAG || (f & GUILE_REG_BASIC_FLAG)) {
                flags &= ~REG_EXTENDED;
                f &= ~GUILE_REG_BASIC_FLAG;
            }
            // Strip unsupported flags such as REG_NOSUB so regexec always populates submatch offsets.
            flags |= (f & ALLOWED_CFLAGS);
            rest = cdr(rest);
        }
        auto* rx = heap_.alloc<RegexpObj>();
        rx->pattern = std::move(pattern);
        rx->rx_flags = flags;
        if (rx->pattern.empty()) {
            // macOS/BSD TRE regcomp rejects "" with REG_EMPTY; GNU Guile 1.8.8 / glibc
            // treat "" as a valid empty regexp matching the empty string at `start`.
            rx->empty_pattern = true;
            return SCM::from_obj(rx);
        }
        int rc = ::regcomp(&rx->rx, rx->pattern.c_str(), flags);
        if (rc != 0) {
            char errbuf[256];
            ::regerror(rc, &rx->rx, errbuf, sizeof(errbuf));
            HandleScope hs(heap_);
            Handle h_msg = hs.create(make_string(errbuf));
            Handle h_key = hs.create(make_symbol("regular-expression-syntax"));
            Handle h_args = hs.create(list1(h_msg));
            error(h_key.get(), "make-regexp", "~A", h_args.get());
        }
        rx->compiled = true;
        return SCM::from_obj(rx);
    });

    define_proc("regexp-exec", 2, 2, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_regexp(a[0])) wrong_type_arg("regexp-exec", 1, a[0], "regexp");
        if (!is_string(a[1])) wrong_type_arg("regexp-exec", 2, a[1], "string");
        auto* rx = as_obj<RegexpObj>(a[0]);
        int64_t start = (nargs >= 3 && !a[2].is_undefined()) ? scm_to_int64(a[2], "regexp-exec", 3) : 0;
        constexpr int ALLOWED_EFLAGS = REG_NOTBOL | REG_NOTEOL;
        int eflags = (nargs >= 4 && !a[3].is_undefined()) ? (regex_flag_to_int(*this, a[3], "regexp-exec", 4) & ALLOWED_EFLAGS) : 0;
        std::string full = scm_to_cstr_no_nul(*this, a[1], "regexp-exec", 2);
        if (start < 0 || static_cast<size_t>(start) > full.size()) out_of_range("regexp-exec", a[2]);
        if (rx->empty_pattern) {
            HandleScope hs(heap_);
            Handle h_orig = hs.create(a[1]);
            auto* vec = heap_.alloc<VectorObj>(2, SCM_BOOL_F);
            Handle h_vec = hs.create(SCM::from_obj(vec));
            Handle h_pos = hs.create(make_integer(start));
            SCM cell = cons(h_pos, h_pos);
            vec = as_obj<VectorObj>(h_vec.get());
            vec->elts.set(heap_, vec, 0, h_orig.get());
            vec->elts.set(heap_, vec, 1, cell);
            return h_vec.get();
        }
        const char* sub_ptr = full.c_str() + static_cast<size_t>(start);

        size_t nmatch = rx->rx.re_nsub + 1;
        std::vector<regmatch_t> matches(nmatch);
        int rc = ::regexec(&rx->rx, sub_ptr, nmatch, matches.data(), eflags);
        if (rc == REG_NOMATCH) return SCM_BOOL_F;
        if (rc != 0) {
            char errbuf[256];
            ::regerror(rc, &rx->rx, errbuf, sizeof(errbuf));
            HandleScope hs(heap_);
            Handle h_msg = hs.create(make_string(errbuf));
            Handle h_key = hs.create(make_symbol("regular-expression-syntax"));
            Handle h_args = hs.create(list1(h_msg));
            error(h_key.get(), "regexp-exec", "~A", h_args.get());
        }
        // Guile 1.8.8 match vector: #(original-string (start0 . end0) (start1 . end1) ...)
        HandleScope hs(heap_);
        Handle h_orig = hs.create(a[1]);
        auto* vec = heap_.alloc<VectorObj>(nmatch + 1, SCM_BOOL_F);
        Handle h_vec = hs.create(SCM::from_obj(vec));
        Handle h_so = hs.create(SCM_BOOL_F);
        Handle h_eo = hs.create(SCM_BOOL_F);
        vec->elts.set(heap_, vec, 0, h_orig.get());
        for (size_t i = 0; i < nmatch; ++i) {
            SCM cell;
            if (matches[i].rm_so >= 0) {
                h_so.set(make_integer(start + matches[i].rm_so));
                h_eo.set(make_integer(start + matches[i].rm_eo));
                cell = cons(h_so, h_eo);
            } else {
                cell = cons(imm_fixnum(-1), imm_fixnum(-1));
            }
            vec->elts.set(heap_, vec, i + 1, cell);
        }
        return h_vec.get();
    });
}

} // namespace guile
