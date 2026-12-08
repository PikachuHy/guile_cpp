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
#include <algorithm>
#include <cctype>
#include <cstring>

namespace guile {

namespace {

void parse_str_bounds(SCM str, const SCM* args, size_t nargs, size_t start_idx,
                      const char* subr, size_t& start, size_t& end, int str_pos = 1, int bound_pos_offset = 0) {
    if (!is_string(str)) vm().wrong_type_arg(subr, str_pos, str, "string");
    size_t len = as_obj<StringObj>(str)->len;
    int64_t s = (nargs > start_idx && !args[start_idx].is_undefined())
                ? scm_to_int64(args[start_idx], subr, static_cast<int>(start_idx + 1) + bound_pos_offset) : 0;
    int64_t e = (nargs > start_idx + 1 && !args[start_idx + 1].is_undefined())
                ? scm_to_int64(args[start_idx + 1], subr, static_cast<int>(start_idx + 2) + bound_pos_offset) : static_cast<int64_t>(len);
    if (s < 0 || static_cast<size_t>(s) > len) vm().out_of_range(subr, args[start_idx]);
    if (e < s || static_cast<size_t>(e) > len) {
        vm().out_of_range(subr, (nargs > start_idx + 1 && !args[start_idx + 1].is_undefined()) ? args[start_idx + 1] : vm().make_integer(e));
    }
    start = static_cast<size_t>(s);
    end = static_cast<size_t>(e);
}

} // namespace

void VM::init_srfi13_14() {
    init_srfi14();

    // ========================================================================
    // SRFI-13: String Library (Guile 1.8.8 core)
    // Pure leaf validation helpers + non-callback primitives.
    // Callback-taking SRFI-13 primitives are installed in pure call/cc-reentrant
    // Scheme by VM::init_ho_scheme_prims() right after boot-9.scm loads.
    // ========================================================================
    define_proc("%srfi13-parse-bounds", 3, 2, false, [this](const SCM* a, size_t nargs) -> SCM {
        std::string subr = is_string(a[2]) ? as_obj<StringObj>(a[2])->to_std_string() : std::string("srfi-13");
        int str_pos = (nargs >= 4 && !a[3].is_undefined() && a[3].is_fixnum())
                      ? static_cast<int>(a[3].to_fixnum()) : 1;
        int start_pos = (nargs >= 5 && !a[4].is_undefined() && a[4].is_fixnum())
                        ? static_cast<int>(a[4].to_fixnum()) : (str_pos + 1);
        if (!is_string(a[0])) wrong_type_arg(subr.c_str(), str_pos, a[0], "string");
        size_t len = as_obj<StringObj>(a[0])->len;
        SCM rest = a[1];
        int64_t s = 0;
        int64_t e = static_cast<int64_t>(len);
        if (is_pair(rest)) {
            s = scm_to_int64(car(rest), subr.c_str(), start_pos);
            rest = cdr(rest);
            if (is_pair(rest)) {
                e = scm_to_int64(car(rest), subr.c_str(), start_pos + 1);
                rest = cdr(rest);
                if (!rest.is_null()) wrong_num_args(subr.c_str(), SCM_BOOL_F);
            } else if (!rest.is_null()) {
                wrong_type_arg(subr.c_str(), start_pos, a[1], "proper list");
            }
        } else if (!rest.is_null()) {
            wrong_type_arg(subr.c_str(), start_pos, a[1], "proper list");
        }
        if (s < 0 || static_cast<size_t>(s) > len) {
            out_of_range(subr.c_str(), make_integer(s));
        }
        if (e < s || static_cast<size_t>(e) > len) {
            out_of_range(subr.c_str(), make_integer(e));
        }
        HandleScope hs(heap_);
        Handle h_s = hs.create(make_uinteger(static_cast<size_t>(s)));
        Handle h_e = hs.create(make_uinteger(static_cast<size_t>(e)));
        return cons(h_s, h_e);
    });
    define_proc("%srfi13-check-mutable", 2, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        std::string subr = is_string(a[1]) ? as_obj<StringObj>(a[1])->to_std_string() : std::string("srfi-13");
        int pos = (nargs >= 3 && !a[2].is_undefined() && a[2].is_fixnum())
                  ? static_cast<int>(a[2].to_fixnum()) : 1;
        if (!is_string(a[0])) wrong_type_arg(subr.c_str(), pos, a[0], "string");
        auto* so = as_obj<StringObj>(a[0]);
        if (so->is_read_only()) {
            misc_error(subr.c_str(), "string is read-only: ~S", list1(RootedScm::from_rooted(a[0])));
        }
        return SCM_UNSPECIFIED;
    });
    define_proc("%srfi13-wrong-type-arg", 4, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string subr = is_string(a[0]) ? as_obj<StringObj>(a[0])->to_std_string() : std::string("srfi-13");
        int pos = static_cast<int>(scm_to_int64(a[1], "%srfi13-wrong-type-arg", 2));
        std::string exp = is_string(a[3]) ? as_obj<StringObj>(a[3])->to_std_string() : std::string("value");
        wrong_type_arg(subr.c_str(), pos, a[2], exp.c_str());
    });
    define_proc("%srfi13-out-of-range", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string subr = is_string(a[0]) ? as_obj<StringObj>(a[0])->to_std_string() : std::string("srfi-13");
        out_of_range(subr.c_str(), a[1]);
    });
    // Minimal bootstrap char-only string-index for boot-9.scm (overridden by init_ho_scheme_prims)
    define_proc("string-index", 2, 2, false, [this](const SCM* a, size_t nargs) -> SCM {
        size_t s = 0, e = 0;
        parse_str_bounds(a[0], a, nargs, 2, "string-index", s, e);
        if (!a[1].is_char()) wrong_type_arg("string-index", 2, a[1], "char");
        unsigned char target = static_cast<unsigned char>(a[1].to_char());
        size_t found = std::string_view::npos;
        {
            NoGcScope no_gc(heap_);
            auto sv = as_obj<StringObj>(a[0])->view(no_gc);
            for (size_t i = s; i < e; ++i) {
                if (static_cast<unsigned char>(sv[i]) == target) { found = i; break; }
            }
        }
        return found != std::string_view::npos ? make_uinteger(found) : SCM_BOOL_F;
    });

    define_proc("reverse-list->string", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (scm_ilength(a[0]) < 0) wrong_type_arg("reverse-list->string", 1, a[0], "proper list");
        std::string s;
        SCM cur = a[0];
        while (is_pair(cur)) {
            if (!car(cur).is_char()) wrong_type_arg("reverse-list->string", 1, car(cur), "char");
            s.push_back(static_cast<char>(car(cur).to_char()));
            cur = cdr(cur);
        }
        std::reverse(s.begin(), s.end());
        return make_string(std::move(s));
    });

    define_proc("string-join", 1, 2, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (scm_ilength(a[0]) < 0) wrong_type_arg("string-join", 1, a[0], "proper list");
        std::string delim = " ";
        if (nargs >= 2 && !a[1].is_undefined()) {
            if (!is_string(a[1])) wrong_type_arg("string-join", 2, a[1], "string");
            delim = as_obj<StringObj>(a[1])->to_std_string();
        }
        SCM sym_infix = make_symbol("infix");
        SCM sym_strict_infix = make_symbol("strict-infix");
        SCM sym_prefix = make_symbol("prefix");
        SCM sym_suffix = make_symbol("suffix");
        SCM grammar = (nargs >= 3 && !a[2].is_undefined()) ? a[2] : sym_infix;
        if (grammar != sym_infix && grammar != sym_strict_infix &&
            grammar != sym_prefix && grammar != sym_suffix) {
            wrong_type_arg("string-join", 3, grammar, "symbol (infix, strict-infix, prefix, or suffix)");
        }
        constexpr size_t MAX_STR_LEN = 1ULL << 30;
        SCM cur = a[0];
        if (cur.is_null() && grammar == sym_strict_infix) {
            misc_error("string-join", "strict-infix grammar requires non-empty list");
        }
        size_t total = 0;
        bool first = true;
        for (SCM p = cur; is_pair(p); p = cdr(p)) {
            if (!is_string(car(p))) wrong_type_arg("string-join", 1, car(p), "string");
            size_t add_d = (grammar == sym_prefix || grammar == sym_suffix ||
                           (!first && (grammar == sym_infix || grammar == sym_strict_infix))) ? delim.size() : 0;
            size_t slen = as_obj<StringObj>(car(p))->len;
            if (add_d > MAX_STR_LEN - total || slen > MAX_STR_LEN - (total + add_d)) {
                out_of_range("string-join", a[0]);
            }
            total += add_d + slen;
            first = false;
        }
        std::string res;
        res.reserve(total);
        first = true;
        while (is_pair(cur)) {
            if (grammar == sym_prefix) res += delim;
            else if (!first && (grammar == sym_infix || grammar == sym_strict_infix)) res += delim;
            {
                NoGcScope no_gc(heap_);
                res.append(as_obj<StringObj>(car(cur))->view(no_gc));
            }
            if (grammar == sym_suffix) res += delim;
            first = false;
            cur = cdr(cur);
        }
        if (!cur.is_null()) wrong_type_arg("string-join", 1, a[0], "proper list");
        return make_string(std::move(res));
    });

    define_proc("string-copy!", 3, 2, false, [this](const SCM* a, size_t nargs) -> SCM {
        // (string-copy! target tstart s [start [end]])
        if (!is_string(a[0])) wrong_type_arg("string-copy!", 1, a[0], "string");
        auto* dst = as_obj<StringObj>(a[0]);
        if (dst->is_read_only()) {
            misc_error("string-copy!", "string is read-only: ~S", list1(RootedScm::from_rooted(a[0])));
        }
        int64_t tstart = scm_to_int64(a[1], "string-copy!", 2);
        size_t s = 0, e = 0;
        parse_str_bounds(a[2], a, nargs, 3, "string-copy!", s, e, 3);
        size_t count = e - s;
        if (tstart < 0 || static_cast<size_t>(tstart) > dst->len || count > dst->len - static_cast<size_t>(tstart)) {
            out_of_range("string-copy!", a[1]);
        }
        if (count > 0) {
            NoGcScope no_gc(heap_);
            auto src = as_obj<StringObj>(a[2])->view(no_gc);
            std::memmove(dst->mutable_data(no_gc) + tstart, src.data() + s, count);
        }
        return SCM_UNSPECIFIED;
    });

    define_proc("string-take", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("string-take", 1, a[0], "string");
        int64_t n = scm_to_int64(a[1], "string-take", 2);
        PinnedStringView pinned(a[0]);
        auto sv = pinned.view();
        if (n < 0 || static_cast<size_t>(n) > sv.size()) out_of_range("string-take", a[1]);
        return make_string(sv.substr(0, static_cast<size_t>(n)));
    });
    define_proc("string-take-right", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("string-take-right", 1, a[0], "string");
        int64_t n = scm_to_int64(a[1], "string-take-right", 2);
        PinnedStringView pinned(a[0]);
        auto sv = pinned.view();
        if (n < 0 || static_cast<size_t>(n) > sv.size()) out_of_range("string-take-right", a[1]);
        return make_string(sv.substr(sv.size() - static_cast<size_t>(n)));
    });
    define_proc("string-drop", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("string-drop", 1, a[0], "string");
        int64_t n = scm_to_int64(a[1], "string-drop", 2);
        PinnedStringView pinned(a[0]);
        auto sv = pinned.view();
        if (n < 0 || static_cast<size_t>(n) > sv.size()) out_of_range("string-drop", a[1]);
        return make_string(sv.substr(static_cast<size_t>(n)));
    });
    define_proc("string-drop-right", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("string-drop-right", 1, a[0], "string");
        int64_t n = scm_to_int64(a[1], "string-drop-right", 2);
        PinnedStringView pinned(a[0]);
        auto sv = pinned.view();
        if (n < 0 || static_cast<size_t>(n) > sv.size()) out_of_range("string-drop-right", a[1]);
        return make_string(sv.substr(0, sv.size() - static_cast<size_t>(n)));
    });

    define_proc("string-pad", 2, 3, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("string-pad", 1, a[0], "string");
        int64_t len = scm_to_int64(a[1], "string-pad", 2);
        if (len < 0 || static_cast<uint64_t>(len) > (1ULL << 28)) out_of_range("string-pad", a[1]);
        char pad = ' ';
        if (nargs >= 3 && !a[2].is_undefined()) {
            if (!a[2].is_char()) wrong_type_arg("string-pad", 3, a[2], "char");
            pad = static_cast<char>(a[2].to_char());
        }
        size_t s = 0, e = 0;
        parse_str_bounds(a[0], a, nargs, 3, "string-pad", s, e);
        PinnedStringView pinned(a[0]);
        auto sv = pinned.view().substr(s, e - s);
        if (static_cast<size_t>(len) <= sv.size()) return make_string(sv.substr(sv.size() - static_cast<size_t>(len)));
        try {
            return make_string(std::string(static_cast<size_t>(len) - sv.size(), pad) + std::string(sv));
        } catch (const std::bad_alloc&) {
            out_of_range("string-pad", a[1]);
        }
    });
    define_proc("string-pad-right", 2, 3, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("string-pad-right", 1, a[0], "string");
        int64_t len = scm_to_int64(a[1], "string-pad-right", 2);
        if (len < 0 || static_cast<uint64_t>(len) > (1ULL << 28)) out_of_range("string-pad-right", a[1]);
        char pad = ' ';
        if (nargs >= 3 && !a[2].is_undefined()) {
            if (!a[2].is_char()) wrong_type_arg("string-pad-right", 3, a[2], "char");
            pad = static_cast<char>(a[2].to_char());
        }
        size_t s = 0, e = 0;
        parse_str_bounds(a[0], a, nargs, 3, "string-pad-right", s, e);
        PinnedStringView pinned(a[0]);
        auto sv = pinned.view().substr(s, e - s);
        if (static_cast<size_t>(len) <= sv.size()) return make_string(sv.substr(0, static_cast<size_t>(len)));
        try {
            return make_string(std::string(sv) + std::string(static_cast<size_t>(len) - sv.size(), pad));
        } catch (const std::bad_alloc&) {
            out_of_range("string-pad-right", a[1]);
        }
    });

    define_proc("%string-count-fast", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        // (%string-count-fast s pred rest) -> exact integer count (for char/char-set) OR (start . end) for validated 1-arg proc
        if (!is_string(a[0])) wrong_type_arg("string-count", 1, a[0], "string");
        auto* so = as_obj<StringObj>(a[0]);
        int64_t s = 0, e = static_cast<int64_t>(so->len);
        SCM rest = a[2];
        if (is_pair(rest)) {
            s = scm_to_int64(car(rest), "string-count", 3);
            if (s < 0 || s > static_cast<int64_t>(so->len)) out_of_range("string-count", car(rest));
            rest = cdr(rest);
            if (is_pair(rest)) {
                e = scm_to_int64(car(rest), "string-count", 4);
                if (e < s || e > static_cast<int64_t>(so->len)) out_of_range("string-count", car(rest));
                rest = cdr(rest);
                if (!rest.is_null()) wrong_num_args("string-count", SCM_BOOL_F);
            } else if (!rest.is_null()) {
                wrong_type_arg("string-count", 3, a[2], "proper list");
            }
        } else if (!rest.is_null()) {
            wrong_type_arg("string-count", 3, a[2], "proper list");
        }
        SCM pred = a[1];
        if (pred.is_char()) {
            int64_t cnt = 0;
            {
                NoGcScope no_gc(heap_);
                auto sv = so->view(no_gc);
                unsigned char target = static_cast<unsigned char>(pred.to_char());
                for (int64_t i = s; i < e; ++i) {
                    if (static_cast<unsigned char>(sv[static_cast<size_t>(i)]) == target) ++cnt;
                }
            }
            return make_integer(cnt);
        }
        if (is_charset(pred)) {
            int64_t cnt = 0;
            {
                NoGcScope no_gc(heap_);
                auto sv = so->view(no_gc);
                auto* cs = as_obj<CharSetObj>(pred);
                for (int64_t i = s; i < e; ++i) {
                    if (cs->contains(static_cast<unsigned char>(sv[static_cast<size_t>(i)]))) ++cnt;
                }
            }
            return make_integer(cnt);
        }
        if (!is_procedure(pred)) {
            wrong_type_arg("string-count", 2, pred, "char, char-set, or procedure");
        }
        require_1arg_procedure(*this, pred, "string-count", 2);
        HandleScope hs(heap_);
        Handle h_s = hs.create(make_integer(s));
        Handle h_e = hs.create(make_integer(e));
        return cons(h_s, h_e);
    });

    define_proc("%map-validate-lists", 4, 0, false, [this](const SCM* a, size_t) -> SCM {
        // (%map-validate-lists fn lists is-srfi1? subr-str)
        SCM fn = a[0];
        SCM lists = a[1];
        bool is_srfi1 = a[2].is_true();
        std::string sname = is_string(a[3]) ? as_obj<StringObj>(a[3])->to_std_string() : std::string("map");
        if (!is_procedure(fn)) wrong_type_arg(sname.c_str(), 1, fn, "procedure");
        if (!is_srfi1) {
            int64_t expected_len = -1;
            int pos = 2;
            for (SCM cur = lists; is_pair(cur); cur = cdr(cur), ++pos) {
                SCM lst = car(cur);
                int64_t len = scm_ilength(lst);
                if (len < 0) wrong_type_arg(sname.c_str(), pos, lst, "proper list");
                if (expected_len < 0) expected_len = len;
                else if (len != expected_len) out_of_range(sname.c_str(), lst);
            }
        } else {
            bool any_finite = false;
            int pos = 2;
            for (SCM cur = lists; is_pair(cur); cur = cdr(cur), ++pos) {
                SCM lst = car(cur);
                SCM slow = lst, fast = lst;
                bool circular = false;
                while (is_pair(fast)) {
                    fast = cdr(fast);
                    if (!is_pair(fast)) break;
                    fast = cdr(fast);
                    slow = cdr(slow);
                    if (fast == slow) { circular = true; break; }
                }
                if (!circular) {
                    if (!fast.is_null()) wrong_type_arg(sname.c_str(), pos, lst, "list");
                    any_finite = true;
                }
            }
            if (!any_finite) {
                wrong_type_arg(sname.c_str(), 2, is_pair(lists) ? car(lists) : lists, "finite list");
            }
        }
        return SCM_BOOL_T;
    });

    auto reg_contains = [this](const char* name, bool ci) {
        define_proc(name, 2, 4, false, [this, name, ci](const SCM* a, size_t nargs) -> SCM {
            size_t s1 = 0, e1 = 0, s2 = 0, e2 = 0;
            parse_str_bounds(a[0], a, nargs, 2, name, s1, e1, 1);
            parse_str_bounds(a[1], a, nargs, 4, name, s2, e2, 2);
            size_t n2 = e2 - s2;
            if (n2 == 0) return make_uinteger(s1);
            if (n2 > e1 - s1) return SCM_BOOL_F;
            size_t found = std::string_view::npos;
            {
                NoGcScope no_gc(heap_);
                auto v1 = as_obj<StringObj>(a[0])->view(no_gc);
                auto v2 = as_obj<StringObj>(a[1])->view(no_gc);
                for (size_t i = s1; i + n2 <= e1; ++i) {
                    bool ok = true;
                    for (size_t j = 0; j < n2; ++j) {
                        unsigned char c1 = static_cast<unsigned char>(v1[i + j]);
                        unsigned char c2 = static_cast<unsigned char>(v2[s2 + j]);
                        if (ci) { c1 = std::tolower(c1); c2 = std::tolower(c2); }
                        if (c1 != c2) { ok = false; break; }
                    }
                    if (ok) { found = i; break; }
                }
            }
            return found != std::string_view::npos ? make_uinteger(found) : SCM_BOOL_F;
        });
    };
    reg_contains("string-contains", false);
    reg_contains("string-contains-ci", true);

    // Case mapping
    enum class CaseMode : uint8_t { Upper = 0, Lower = 1, Title = 2 };
    auto reg_case = [this](const char* name, CaseMode mode, bool destructive, int opt_args = 2) {
        define_proc(name, 1, opt_args, false, [this, name, mode, destructive](const SCM* a, size_t nargs) -> SCM {
            size_t s = 0, e = 0;
            parse_str_bounds(a[0], a, nargs, 1, name, s, e);
            if (destructive) {
                auto* so = as_obj<StringObj>(a[0]);
                if (so->is_read_only()) {
                    misc_error(name, "string is read-only: ~S", list1(RootedScm::from_rooted(a[0])));
                }
            }
            SCM target = destructive ? a[0] : make_string(as_obj<StringObj>(a[0])->to_std_string());
            NoGcScope no_gc(heap_);
            char* d = as_obj<StringObj>(target)->mutable_data(no_gc);
            bool in_word = false;
            for (size_t i = s; i < e; ++i) {
                unsigned char c = static_cast<unsigned char>(d[i]);
                if (mode == CaseMode::Upper) d[i] = static_cast<char>(std::toupper(c));
                else if (mode == CaseMode::Lower) d[i] = static_cast<char>(std::tolower(c));
                else {
                    if (std::isalpha(c)) {
                        d[i] = static_cast<char>(in_word ? std::tolower(c) : std::toupper(c));
                        in_word = true;
                    } else {
                        in_word = false;
                    }
                }
            }
            return target;
        });
    };
    reg_case("string-upcase", CaseMode::Upper, false);
    reg_case("string-upcase!", CaseMode::Upper, true);
    reg_case("string-downcase", CaseMode::Lower, false);
    reg_case("string-downcase!", CaseMode::Lower, true);
    reg_case("string-titlecase", CaseMode::Title, false);
    reg_case("string-titlecase!", CaseMode::Title, true);
    reg_case("string-capitalize", CaseMode::Title, false, 0);
    reg_case("string-capitalize!", CaseMode::Title, true, 0);

    define_proc("string-reverse", 1, 2, false, [this](const SCM* a, size_t nargs) -> SCM {
        size_t s = 0, e = 0;
        parse_str_bounds(a[0], a, nargs, 1, "string-reverse", s, e);
        std::string res;
        {
            NoGcScope no_gc(heap_);
            res.assign(as_obj<StringObj>(a[0])->view(no_gc).substr(s, e - s));
        }
        std::reverse(res.begin(), res.end());
        return make_string(std::move(res));
    });
    define_proc("string-reverse!", 1, 2, false, [this](const SCM* a, size_t nargs) -> SCM {
        size_t s = 0, e = 0;
        parse_str_bounds(a[0], a, nargs, 1, "string-reverse!", s, e);
        auto* so = as_obj<StringObj>(a[0]);
        if (so->is_read_only()) {
            misc_error("string-reverse!", "string is read-only: ~S", list1(RootedScm::from_rooted(a[0])));
        }
        {
            NoGcScope no_gc(heap_);
            char* d = so->mutable_data(no_gc);
            std::reverse(d + s, d + e);
        }
        return SCM_UNSPECIFIED;
    });

    auto reg_str_concat = [this](const char* subr, bool shared) {
        define_proc(subr, 1, 0, false, [this, subr, shared](const SCM* a, size_t) -> SCM {
            if (scm_ilength(a[0]) < 0) wrong_type_arg(subr, 1, a[0], "proper list");
            constexpr size_t MAX_STR_LEN = 1ULL << 30;
            size_t total = 0;
            size_t non_empty_count = 0;
            SCM sole_non_empty = SCM_BOOL_F;
            for (SCM cur = a[0]; is_pair(cur); cur = cdr(cur)) {
                if (!is_string(car(cur))) wrong_type_arg(subr, 1, car(cur), "string");
                size_t len = as_obj<StringObj>(car(cur))->len;
                if (len > 0) {
                    if (len > MAX_STR_LEN - total) out_of_range(subr, a[0]);
                    total += len;
                    ++non_empty_count;
                    sole_non_empty = car(cur);
                }
            }
            if (shared && non_empty_count == 1) return sole_non_empty;
            if (total == 0) return make_string(std::string_view{});
            std::string res;
            res.reserve(total);
            {
                NoGcScope no_gc(heap_);
                for (SCM cur = a[0]; is_pair(cur); cur = cdr(cur)) {
                    res.append(as_obj<StringObj>(car(cur))->view(no_gc));
                }
            }
            return make_string(std::move(res));
        });
    };
    auto reg_str_concat_rev = [this](const char* subr) {
        define_proc(subr, 1, 2, false, [this, subr](const SCM* a, size_t nargs) -> SCM {
            if (scm_ilength(a[0]) < 0) wrong_type_arg(subr, 1, a[0], "proper list");
            constexpr size_t MAX_STR_LEN = 1ULL << 30;
            size_t total = 0;
            for (SCM cur = a[0]; is_pair(cur); cur = cdr(cur)) {
                if (!is_string(car(cur))) wrong_type_arg(subr, 1, car(cur), "string");
                size_t len = as_obj<StringObj>(car(cur))->len;
                if (len > MAX_STR_LEN - total) out_of_range(subr, a[0]);
                total += len;
            }
            size_t tail_len = 0;
            bool has_tail = (nargs >= 2 && !a[1].is_undefined());
            if (has_tail) {
                if (!is_string(a[1])) wrong_type_arg(subr, 2, a[1], "string");
                size_t tsz = as_obj<StringObj>(a[1])->len;
                int64_t end64 = (nargs >= 3 && !a[2].is_undefined())
                                ? scm_to_int64(a[2], subr, 3)
                                : static_cast<int64_t>(tsz);
                if (end64 < 0 || static_cast<size_t>(end64) > tsz) out_of_range(subr, a[2]);
                tail_len = static_cast<size_t>(end64);
                if (tail_len > MAX_STR_LEN - total) out_of_range(subr, a[1]);
                total += tail_len;
            }
            std::string res;
            res.reserve(total);
            {
                std::vector<std::string_view> parts;
                NoGcScope no_gc(heap_);
                for (SCM cur = a[0]; is_pair(cur); cur = cdr(cur)) {
                    parts.push_back(as_obj<StringObj>(car(cur))->view(no_gc));
                }
                for (size_t i = parts.size(); i > 0; --i) res.append(parts[i - 1]);
                if (has_tail && tail_len > 0) {
                    res.append(as_obj<StringObj>(a[1])->view(no_gc).substr(0, tail_len));
                }
            }
            return make_string(std::move(res));
        });
    };
    reg_str_concat("string-concatenate", false);
    reg_str_concat_rev("string-concatenate-reverse");
    reg_str_concat("string-concatenate/shared", true);
    reg_str_concat_rev("string-concatenate-reverse/shared");

    define_proc("%srfi13-require-1arg-proc", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string subr = is_string(a[1]) ? as_obj<StringObj>(a[1])->to_std_string() : std::string("srfi-13");
        int pos = static_cast<int>(scm_to_int64(a[2], "%srfi13-require-1arg-proc", 3));
        require_procedure_arity(*this, a[0], 1, subr.c_str(), pos);
        return SCM_UNSPECIFIED;
    });

    define_proc("string-replace", 2, 4, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("string-replace", 1, a[0], "string");
        if (!is_string(a[1])) wrong_type_arg("string-replace", 2, a[1], "string");
        PinnedStringView p1(a[0]);
        PinnedStringView p2(a[1]);
        auto v1 = p1.view();
        auto v2 = p2.view();
        int64_t st1 = (nargs >= 3 && !a[2].is_undefined()) ? scm_to_int64(a[2], "string-replace", 3) : 0;
        int64_t en1 = (nargs >= 4 && !a[3].is_undefined()) ? scm_to_int64(a[3], "string-replace", 4) : static_cast<int64_t>(v1.size());
        int64_t st2 = (nargs >= 5 && !a[4].is_undefined()) ? scm_to_int64(a[4], "string-replace", 5) : 0;
        int64_t en2 = (nargs >= 6 && !a[5].is_undefined()) ? scm_to_int64(a[5], "string-replace", 6) : static_cast<int64_t>(v2.size());
        if (st1 < 0 || static_cast<size_t>(st1) > v1.size()) out_of_range("string-replace", a[2]);
        if (en1 < st1 || static_cast<size_t>(en1) > v1.size()) out_of_range("string-replace", a[3]);
        if (st2 < 0 || static_cast<size_t>(st2) > v2.size()) out_of_range("string-replace", a[4]);
        if (en2 < st2 || static_cast<size_t>(en2) > v2.size()) out_of_range("string-replace", a[5]);
        std::string res;
        res.append(v1.substr(0, static_cast<size_t>(st1)));
        res.append(v2.substr(static_cast<size_t>(st2), static_cast<size_t>(en2 - st2)));
        res.append(v1.substr(static_cast<size_t>(en1)));
        return make_string(std::move(res));
    });
    auto xsubstring_helper = [this](const char* subr, int pos_off, const SCM* a, size_t nargs,
                                    size_t max_span, SCM oor_arg_override) -> SCM {
        if (!is_string(a[0])) wrong_type_arg(subr, 1 + pos_off, a[0], "string");
        int64_t from = scm_to_int64(a[1], subr, 2 + pos_off);
        PinnedStringView pinned(a[0]);
        auto sv = pinned.view();
        int64_t s64 = (nargs >= 4 && !a[3].is_undefined()) ? scm_to_int64(a[3], subr, 4 + pos_off) : 0;
        int64_t e64 = (nargs >= 5 && !a[4].is_undefined()) ? scm_to_int64(a[4], subr, 5 + pos_off) : static_cast<int64_t>(sv.size());
        if (s64 < 0 || static_cast<size_t>(s64) > sv.size()) out_of_range(subr, a[3]);
        if (e64 < s64 || static_cast<size_t>(e64) > sv.size()) out_of_range(subr, a[4]);
        auto sub = sv.substr(static_cast<size_t>(s64), static_cast<size_t>(e64 - s64));
        bool has_to = (nargs >= 3 && !a[2].is_undefined());
        __int128 to128 = has_to
            ? static_cast<__int128>(scm_to_int64(a[2], subr, 3 + pos_off))
            : (static_cast<__int128>(from) + static_cast<__int128>(sub.size()));
        if (to128 < static_cast<__int128>(from)) out_of_range(subr, has_to ? a[2] : a[1]);
        __int128 span = to128 - static_cast<__int128>(from);
        if (span == 0) return make_string("");
        if (sub.empty()) misc_error(subr, "cannot replicate empty string");
        if (span > static_cast<__int128>(max_span)) {
            out_of_range(subr, oor_arg_override.is_undefined() ? (has_to ? a[2] : a[1]) : oor_arg_override);
        }
        std::string res;
        try {
            res.reserve(static_cast<size_t>(span));
        } catch (const std::bad_alloc&) {
            out_of_range(subr, has_to ? a[2] : a[1]);
        }
        __int128 n = static_cast<__int128>(sub.size());
        for (__int128 i = from; i < to128; ++i) {
            __int128 idx = ((i % n) + n) % n;
            res.push_back(sub[static_cast<size_t>(idx)]);
        }
        return make_string(std::move(res));
    };
    define_proc("xsubstring", 2, 3, false, [xsubstring_helper](const SCM* a, size_t nargs) -> SCM {
        return xsubstring_helper("xsubstring", 0, a, nargs, static_cast<size_t>(1ULL << 28), SCM_UNDEFINED);
    });
    define_proc("string-xcopy!", 4, 3, false, [this, xsubstring_helper](const SCM* a, size_t nargs) -> SCM {
        // (string-xcopy! target tstart s sfrom [sto [start [end]]])
        if (!is_string(a[0])) wrong_type_arg("string-xcopy!", 1, a[0], "string");
        auto* dst = as_obj<StringObj>(a[0]);
        if (dst->is_read_only()) {
            misc_error("string-xcopy!", "string is read-only: ~S", list1(RootedScm::from_rooted(a[0])));
        }
        int64_t tstart = scm_to_int64(a[1], "string-xcopy!", 2);
        if (tstart < 0 || static_cast<size_t>(tstart) > dst->len) out_of_range("string-xcopy!", a[1]);
        if (!is_string(a[2])) wrong_type_arg("string-xcopy!", 3, a[2], "string");
        size_t avail = dst->len - static_cast<size_t>(tstart);
        SCM xs_args[5];
        size_t xn = 0;
        xs_args[xn++] = a[2];
        xs_args[xn++] = a[3];
        for (size_t i = 4; i < nargs && xn < 5; ++i) xs_args[xn++] = a[i];
        ScmRootSpan xs_span(heap_, xs_args, xn);
        HandleScope hs(heap_);
        Handle h_dst = hs.create(a[0]);
        Handle h_rep = hs.create(xsubstring_helper("string-xcopy!", 2, xs_args, xn, avail, a[1]));
        dst = as_obj<StringObj>(h_dst.get());
        PinnedStringView pinned_rep(h_rep.get());
        auto rv = pinned_rep.view();
        if (rv.size() > dst->len - static_cast<size_t>(tstart)) out_of_range("string-xcopy!", a[1]);
        if (!rv.empty()) {
            NoGcScope no_gc(heap_);
            std::memcpy(dst->mutable_data(no_gc) + tstart, rv.data(), rv.size());
        }
        return SCM_UNSPECIFIED;
    });

    // Prefix/Suffix/Compare/Hash
    auto reg_affix = [this](const char* name, bool is_prefix, bool ci, bool bool_ret) {
        define_proc(name, 2, 4, false, [this, name, is_prefix, ci, bool_ret](const SCM* a, size_t nargs) -> SCM {
            size_t s1 = 0, e1 = 0, s2 = 0, e2 = 0;
            parse_str_bounds(a[0], a, nargs, 2, name, s1, e1, 1);
            parse_str_bounds(a[1], a, nargs, 4, name, s2, e2, 2);
            size_t match = 0;
            size_t len1 = e1 - s1;
            {
                NoGcScope no_gc(heap_);
                auto v1 = as_obj<StringObj>(a[0])->view(no_gc).substr(s1, len1);
                auto v2 = as_obj<StringObj>(a[1])->view(no_gc).substr(s2, e2 - s2);
                size_t n = std::min(v1.size(), v2.size());
                for (size_t i = 0; i < n; ++i) {
                    unsigned char c1 = static_cast<unsigned char>(is_prefix ? v1[i] : v1[v1.size() - 1 - i]);
                    unsigned char c2 = static_cast<unsigned char>(is_prefix ? v2[i] : v2[v2.size() - 1 - i]);
                    if (ci) { c1 = std::tolower(c1); c2 = std::tolower(c2); }
                    if (c1 != c2) break;
                    ++match;
                }
            }
            if (bool_ret) return SCM::from_bool(match == len1);
            return make_uinteger(match);
        });
    };
    reg_affix("string-prefix-length", true, false, false);
    reg_affix("string-prefix-length-ci", true, true, false);
    reg_affix("string-suffix-length", false, false, false);
    reg_affix("string-suffix-length-ci", false, true, false);
    reg_affix("string-prefix?", true, false, true);
    reg_affix("string-prefix-ci?", true, true, true);
    reg_affix("string-suffix?", false, false, true);
    reg_affix("string-suffix-ci?", false, true, true);

    // Helper for call/cc-reentrant Scheme string-compare / string-compare-ci
    define_proc("%srfi13-compare-result", 4, 0, false, [this](const SCM* a, size_t) -> SCM {
        bool ci = a[3].is_true();
        const char* name = ci ? "string-compare-ci" : "string-compare";
        SCM rest = a[2];
        SCM bargs[4] = {SCM_UNDEFINED, SCM_UNDEFINED, SCM_UNDEFINED, SCM_UNDEFINED};
        size_t nb = 0;
        while (is_pair(rest)) {
            if (nb >= 4) wrong_num_args(name, SCM_BOOL_F);
            bargs[nb++] = car(rest);
            rest = cdr(rest);
        }
        if (!rest.is_null()) wrong_type_arg(name, 6, a[2], "proper list");
        size_t s1 = 0, e1 = 0, s2 = 0, e2 = 0;
        parse_str_bounds(a[0], bargs, nb, 0, name, s1, e1, 1, 5);
        parse_str_bounds(a[1], bargs, nb, 2, name, s2, e2, 2, 5);
        size_t i = s1, j = s2;
        int cmp = 0;
        {
            NoGcScope no_gc(heap_);
            auto v1 = as_obj<StringObj>(a[0])->view(no_gc);
            auto v2 = as_obj<StringObj>(a[1])->view(no_gc);
            while (i < e1 && j < e2) {
                unsigned char c1 = static_cast<unsigned char>(v1[i]);
                unsigned char c2 = static_cast<unsigned char>(v2[j]);
                if (ci) { c1 = std::tolower(c1); c2 = std::tolower(c2); }
                if (c1 < c2) { cmp = -1; break; }
                if (c1 > c2) { cmp = 1; break; }
                ++i; ++j;
            }
        }
        if (cmp == 0) {
            if (i < e1) cmp = 1;
            else if (j < e2) cmp = -1;
        }
        HandleScope hs(heap_);
        Handle h_i = hs.create(make_uinteger(i));
        return cons(imm_fixnum(cmp), h_i);
    });

    auto reg_sord = [this](const char* name, bool ci, int op) {
        // op: 0==, 1=<>, 2=<, 3=>, 4=<=, 5=>=
        define_proc(name, 2, 4, false, [this, name, ci, op](const SCM* a, size_t nargs) -> SCM {
            size_t s1 = 0, e1 = 0, s2 = 0, e2 = 0;
            parse_str_bounds(a[0], a, nargs, 2, name, s1, e1, 1);
            parse_str_bounds(a[1], a, nargs, 4, name, s2, e2, 2);
            size_t i = s1, j = s2;
            int cmp = 0;
            {
                NoGcScope no_gc(heap_);
                auto v1 = as_obj<StringObj>(a[0])->view(no_gc);
                auto v2 = as_obj<StringObj>(a[1])->view(no_gc);
                while (i < e1 && j < e2) {
                    unsigned char c1 = static_cast<unsigned char>(v1[i]);
                    unsigned char c2 = static_cast<unsigned char>(v2[j]);
                    if (ci) { c1 = std::tolower(c1); c2 = std::tolower(c2); }
                    if (c1 != c2) { cmp = (c1 < c2) ? -1 : 1; break; }
                    ++i; ++j;
                }
            }
            if (cmp == 0) {
                if (i < e1) cmp = 1;
                else if (j < e2) cmp = -1;
            }
            bool res = (op == 0) ? (cmp == 0) : (op == 1) ? (cmp != 0)
                     : (op == 2) ? (cmp < 0)  : (op == 3) ? (cmp > 0)
                     : (op == 4) ? (cmp <= 0) : (cmp >= 0);
            return res ? make_uinteger(i) : SCM_BOOL_F;
        });
    };
    reg_sord("string=", false, 0);    reg_sord("string<>", false, 1);
    reg_sord("string<", false, 2);    reg_sord("string>", false, 3);
    reg_sord("string<=", false, 4);   reg_sord("string>=", false, 5);
    reg_sord("string-ci=", true, 0);  reg_sord("string-ci<>", true, 1);
    reg_sord("string-ci<", true, 2);  reg_sord("string-ci>", true, 3);
    reg_sord("string-ci<=", true, 4); reg_sord("string-ci>=", true, 5);

    define_proc("string-hash", 1, 3, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("string-hash", 1, a[0], "string");
        uint64_t bound = 871ULL;
        bool huge_bound = false;
        if (nargs >= 2 && !a[1].is_undefined()) {
            uint64_t scratch = 0;
            BigIntView bv = scm_to_bigint_view(a[1], scratch, "string-hash", 2);
            if (bv.neg || bv.is_zero()) out_of_range("string-hash", a[1]);
            if (bv.len == 1) bound = bv.limbs[0];
            else huge_bound = true;
        }
        size_t s = 0, e = 0;
        parse_str_bounds(a[0], a, nargs, 2, "string-hash", s, e);
        uint64_t h = 0;
        {
            NoGcScope no_gc(heap_);
            h = scm_hash_string(as_obj<StringObj>(a[0])->view(no_gc).substr(s, e - s));
        }
        return make_uinteger(huge_bound ? h : (h % bound));
    });
    define_proc("string-hash-ci", 1, 3, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("string-hash-ci", 1, a[0], "string");
        uint64_t bound = 871ULL;
        bool huge_bound = false;
        if (nargs >= 2 && !a[1].is_undefined()) {
            uint64_t scratch = 0;
            BigIntView bv = scm_to_bigint_view(a[1], scratch, "string-hash-ci", 2);
            if (bv.neg || bv.is_zero()) out_of_range("string-hash-ci", a[1]);
            if (bv.len == 1) bound = bv.limbs[0];
            else huge_bound = true;
        }
        size_t s = 0, e = 0;
        parse_str_bounds(a[0], a, nargs, 2, "string-hash-ci", s, e);
        std::string tmp;
        {
            NoGcScope no_gc(heap_);
            tmp.assign(as_obj<StringObj>(a[0])->view(no_gc).substr(s, e - s));
        }
        for (char& c : tmp) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        uint64_t h = scm_hash_string(tmp);
        return make_uinteger(huge_bound ? h : (h % bound));
    });
}

} // namespace guile
