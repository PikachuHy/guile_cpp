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
#include <regex.h>

#ifndef REG_BASIC
#define REG_BASIC 0
#endif
#include <vector>

namespace guile {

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
        if (!is_string(a[0])) wrong_type_arg("make-regexp", 1, a[0], "string");
        int flags = REG_EXTENDED;
        SCM rest = nargs > 1 ? a[1] : SCM_EOL;
        while (is_pair(rest)) {
            int f = static_cast<int>(scm_to_int64(car(rest), "make-regexp", 2));
            if (f == GUILE_REG_BASIC_FLAG || (f & GUILE_REG_BASIC_FLAG)) {
                flags &= ~REG_EXTENDED;
                f &= ~GUILE_REG_BASIC_FLAG;
            }
            flags |= f;
            rest = cdr(rest);
        }
        auto* rx = heap_.alloc<RegexpObj>();
        auto psv = as_obj<StringObj>(a[0])->view();
        if (psv.find('\0') != std::string_view::npos) {
            misc_error("make-regexp", "string contains #\\nul character: ~S", list1(a[0]));
        }
        rx->pattern = std::string(psv);
        rx->flags = flags;
        int rc = ::regcomp(&rx->rx, rx->pattern.c_str(), flags);
        if (rc != 0) {
            char errbuf[256];
            ::regerror(rc, &rx->rx, errbuf, sizeof(errbuf));
            error(make_symbol("regular-expression-syntax"), "make-regexp", errbuf, SCM_EOL);
        }
        rx->compiled = true;
        return SCM::from_obj(rx);
    });

    define_proc("regexp-exec", 2, 2, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_regexp(a[0])) wrong_type_arg("regexp-exec", 1, a[0], "regexp");
        if (!is_string(a[1])) wrong_type_arg("regexp-exec", 2, a[1], "string");
        auto* rx = as_obj<RegexpObj>(a[0]);
        auto sv = as_obj<StringObj>(a[1])->view();
        if (sv.find('\0') != std::string_view::npos) {
            misc_error("regexp-exec", "string contains #\\nul character: ~S", list1(a[1]));
        }
        int64_t start = (nargs >= 3 && !a[2].is_undefined()) ? scm_to_int64(a[2], "regexp-exec", 3) : 0;
        int eflags = (nargs >= 4 && !a[3].is_undefined()) ? static_cast<int>(scm_to_int64(a[3], "regexp-exec", 4)) : 0;
        if (start < 0 || static_cast<size_t>(start) > sv.size()) out_of_range("regexp-exec", a[2]);

        std::string sub(sv.substr(static_cast<size_t>(start)));
        size_t nmatch = rx->rx.re_nsub + 1;
        std::vector<regmatch_t> matches(nmatch);
        int rc = ::regexec(&rx->rx, sub.c_str(), nmatch, matches.data(), eflags);
        if (rc == REG_NOMATCH) return SCM_BOOL_F;
        if (rc != 0) {
            char errbuf[256];
            ::regerror(rc, &rx->rx, errbuf, sizeof(errbuf));
            error(make_symbol("regular-expression-syntax"), "regexp-exec", errbuf, SCM_EOL);
        }
        // Guile 1.8.8 match vector: #(original-string (start0 . end0) (start1 . end1) ...)
        auto* vec = heap_.alloc<VectorObj>(nmatch + 1, SCM_BOOL_F);
        vec->elts[0] = a[1];
        for (size_t i = 0; i < nmatch; ++i) {
            if (matches[i].rm_so >= 0) {
                vec->elts[i + 1] = cons(make_integer(start + matches[i].rm_so),
                                        make_integer(start + matches[i].rm_eo));
            } else {
                vec->elts[i + 1] = cons(make_integer(-1), make_integer(-1));
            }
        }
        return SCM::from_obj(vec);
    });
}

} // namespace guile
