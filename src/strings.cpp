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
#include <cctype>
#include <algorithm>

namespace guile {

SCM VM::make_string(std::string_view sv, bool read_only) {
    return heap_.alloc_scm<StringObj>(std::string(sv), read_only);
}

SCM VM::make_string(std::string&& s, bool read_only) {
    return heap_.alloc_scm<StringObj>(std::move(s), read_only);
}

SCM make_shared_substring(SCM str, size_t start, size_t end, bool read_only) {
    auto* s = as_obj<StringObj>(str);
    // Pin the backing buffer BEFORE reading s->start so any GC triggered inside
    // alloc_scm<StringObj> cannot compact s->buf and shift s->start out from under us.
    PinnedStringView psv(s);
    size_t abs_start = psv.buf_start() + start;
    size_t len = end - start;
    bool ro = read_only || s->read_only;
    return vm().heap().alloc_scm<StringObj>(psv.buf_handle(), abs_start, len, ro);
}

static void check_mutable_string(SCM s, const char* subr, int pos) {
    if (!is_string(s)) vm().wrong_type_arg(subr, pos, s, "string");
    auto* so = as_obj<StringObj>(s);
    if (so->is_read_only()) {
        HandleScope hs(vm().heap());
        Handle h_s = hs.create(s);
        vm().misc_error(subr, "string is read-only: ~S", vm().list1(h_s));
    }
}

static int compare_strings(std::string_view a, std::string_view b, bool ci) {
    size_t n = std::min(a.size(), b.size());
    if (!ci) {
        if (n > 0) {
            int c = std::memcmp(a.data(), b.data(), n);
            if (c != 0) return c < 0 ? -1 : 1;
        }
        if (a.size() != b.size()) return (a.size() < b.size()) ? -1 : 1;
        return 0;
    }
    for (size_t i = 0; i < n; ++i) {
        unsigned char ca = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(a[i])));
        unsigned char cb = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(b[i])));
        if (ca != cb) return (ca < cb) ? -1 : 1;
    }
    if (a.size() != b.size()) return (a.size() < b.size()) ? -1 : 1;
    return 0;
}

void VM::init_strings() {
    define_proc("string?", 1, 0, false, [](const SCM* args, size_t) -> SCM {
        return SCM::from_bool(is_string(args[0]));
    });

    define_proc("string-null?", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_string(args[0])) wrong_type_arg("string-null?", 1, args[0], "string");
        return SCM::from_bool(as_obj<StringObj>(args[0])->len == 0);
    });

    define_proc("make-string", 1, 1, false, [this](const SCM* args, size_t nargs) -> SCM {
        int64_t k = scm_to_int64(args[0], "make-string", 1);
        constexpr int64_t MAX_STR_LEN = 1LL << 30; // 1 GiB cap so huge requests throw catchably
        if (k < 0 || k > MAX_STR_LEN) out_of_range("make-string", args[0]);
        char fill = ' ';
        if (nargs >= 2 && !args[1].is_undefined()) {
            if (!args[1].is_char()) wrong_type_arg("make-string", 2, args[1], "char");
            fill = static_cast<char>(args[1].to_char());
        }
        try {
            return make_string(std::string(static_cast<size_t>(k), fill));
        } catch (const std::bad_alloc&) {
            out_of_range("make-string", args[0]);
        } catch (const std::length_error&) {
            out_of_range("make-string", args[0]);
        }
    });

    define_proc("string", 0, 0, true, [this](const SCM* args, size_t nargs) -> SCM {
        std::string res;
        SCM lst = nargs > 0 ? args[0] : SCM_EOL;
        while (is_pair(lst)) {
            SCM c = car(lst);
            if (!c.is_char()) wrong_type_arg("string", 1, c, "char");
            res.push_back(static_cast<char>(c.to_char()));
            lst = cdr(lst);
        }
        return make_string(std::move(res));
    });

    define_proc("list->string", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (scm_ilength(args[0]) < 0) wrong_type_arg("list->string", 1, args[0], "proper list");
        std::string res;
        SCM lst = args[0];
        while (is_pair(lst)) {
            SCM c = car(lst);
            if (!c.is_char()) wrong_type_arg("list->string", 1, c, "char");
            res.push_back(static_cast<char>(c.to_char()));
            lst = cdr(lst);
        }
        return make_string(std::move(res));
    });

    define_proc("string->list", 1, 2, false, [this](const SCM* args, size_t nargs) -> SCM {
        if (!is_string(args[0])) wrong_type_arg("string->list", 1, args[0], "string");
        PinnedStringView psv(args[0]);
        std::string_view sv = psv.view();
        int64_t start = (nargs >= 2 && !args[1].is_undefined()) ? scm_to_int64(args[1], "string->list", 2) : 0;
        int64_t end = (nargs >= 3 && !args[2].is_undefined()) ? scm_to_int64(args[2], "string->list", 3) : static_cast<int64_t>(sv.size());
        if (start < 0 || static_cast<size_t>(start) > sv.size()) out_of_range("string->list", args[1]);
        if (end < start || static_cast<size_t>(end) > sv.size()) out_of_range("string->list", args[2]);
        HandleScope hs(heap_);
        Handle h_res = hs.create(SCM_EOL);
        for (int64_t i = end; i > start; --i) {
            h_res.set(cons(imm_char(static_cast<unsigned char>(sv[static_cast<size_t>(i - 1)])), h_res));
        }
        return h_res.get();
    });

    define_proc("string-length", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_string(args[0])) wrong_type_arg("string-length", 1, args[0], "string");
        return make_integer(static_cast<int64_t>(as_obj<StringObj>(args[0])->len));
    });

    define_proc("string-ref", 2, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_string(args[0])) wrong_type_arg("string-ref", 1, args[0], "string");
        int64_t k = scm_to_int64(args[1], "string-ref", 2);
        auto* so = as_obj<StringObj>(args[0]);
        if (k < 0 || static_cast<size_t>(k) >= so->len) out_of_range("string-ref", args[1]);
        return SCM::from_char(static_cast<unsigned char>(so->char_at(static_cast<size_t>(k))));
    });

    define_proc("string-set!", 3, 0, false, [this](const SCM* args, size_t) -> SCM {
        check_mutable_string(args[0], "string-set!", 1);
        int64_t k = scm_to_int64(args[1], "string-set!", 2);
        if (!args[2].is_char()) wrong_type_arg("string-set!", 3, args[2], "char");
        auto* so = as_obj<StringObj>(args[0]);
        if (k < 0 || static_cast<size_t>(k) >= so->len) out_of_range("string-set!", args[1]);
        {
            NoGcScope no_gc(heap_);
            so->mutable_data(no_gc)[k] = static_cast<char>(args[2].to_char());
        }
        return SCM_UNSPECIFIED;
    });

    auto substring_impl = [this](const char* name, bool shared, bool ro) -> SCM {
        return define_proc(name, 2, 1, false, [this, name, shared, ro](const SCM* args, size_t nargs) -> SCM {
            if (!is_string(args[0])) wrong_type_arg(name, 1, args[0], "string");
            auto* so = as_obj<StringObj>(args[0]);
            int64_t start = args[1].is_fixnum() ? args[1].to_fixnum() : scm_to_int64(args[1], name, 2);
            int64_t end = (nargs >= 3 && !args[2].is_undefined())
                        ? (args[2].is_fixnum() ? args[2].to_fixnum() : scm_to_int64(args[2], name, 3))
                        : static_cast<int64_t>(so->len);
            if (start < 0 || static_cast<size_t>(start) > so->len) out_of_range(name, args[1]);
            if (end < start || static_cast<size_t>(end) > so->len) out_of_range(name, args[2]);
            if (shared) {
                if (!ro && start == 0 && static_cast<size_t>(end) == so->len) return args[0];
                return make_shared_substring(args[0], static_cast<size_t>(start), static_cast<size_t>(end), ro);
            }
            size_t len = static_cast<size_t>(end - start);
            if (len <= 256) {
                char tmp[256];
                {
                    NoGcScope no_gc(heap_);
                    if (len > 0) std::memcpy(tmp, so->view(no_gc).data() + start, len);
                }
                return make_string(std::string_view(tmp, len), ro);
            }
            std::string copy;
            {
                NoGcScope no_gc(heap_);
                copy.assign(so->view(no_gc).data() + start, len);
            }
            return make_string(std::move(copy), ro);
        });
    };
    if (SCM p = substring_impl("substring", false, false); is_subr(p)) {
        as_obj<SubrObj>(p)->raw_fn = [](const SCM* args, size_t nargs) -> SCM {
            if (!is_string(args[0])) vm().wrong_type_arg("substring", 1, args[0], "string");
            auto* so = as_obj<StringObj>(args[0]);
            int64_t start = args[1].is_fixnum() ? args[1].to_fixnum() : scm_to_int64(args[1], "substring", 2);
            int64_t end = (nargs >= 3 && !args[2].is_undefined())
                        ? (args[2].is_fixnum() ? args[2].to_fixnum() : scm_to_int64(args[2], "substring", 3))
                        : static_cast<int64_t>(so->len);
            if (start < 0 || static_cast<size_t>(start) > so->len) vm().out_of_range("substring", args[1]);
            if (end < start || static_cast<size_t>(end) > so->len) vm().out_of_range("substring", args[2]);
            size_t len = static_cast<size_t>(end - start);
            if (len <= 256) {
                char tmp[256];
                {
                    NoGcScope no_gc(vm().heap());
                    if (len > 0) std::memcpy(tmp, so->view(no_gc).data() + start, len);
                }
                return vm().make_string(std::string_view(tmp, len), false);
            }
            std::string copy;
            {
                NoGcScope no_gc(vm().heap());
                copy.assign(so->view(no_gc).data() + start, len);
            }
            return vm().make_string(std::move(copy), false);
        };
    }
    substring_impl("substring/copy", false, false);
    substring_impl("substring/shared", true, false);
    substring_impl("substring/read-only", false, true);
    substring_impl("make-shared-substring", true, false);

    define_proc("string-copy", 1, 2, false, [this](const SCM* args, size_t nargs) -> SCM {
        if (!is_string(args[0])) wrong_type_arg("string-copy", 1, args[0], "string");
        PinnedStringView pinned(args[0]);
        auto sv = pinned.view();
        int64_t start = (nargs >= 2 && !args[1].is_undefined()) ? scm_to_int64(args[1], "string-copy", 2) : 0;
        int64_t end = (nargs >= 3 && !args[2].is_undefined()) ? scm_to_int64(args[2], "string-copy", 3) : static_cast<int64_t>(sv.size());
        if (start < 0 || static_cast<size_t>(start) > sv.size()) out_of_range("string-copy", args[1]);
        if (end < start || static_cast<size_t>(end) > sv.size()) out_of_range("string-copy", args[2]);
        return make_string(std::string(sv.substr(static_cast<size_t>(start), static_cast<size_t>(end - start))));
    });

    auto string_append_raw = [](const SCM* args, size_t nargs) -> SCM {
        constexpr size_t MAX_STR_LEN = 1ULL << 30; // 1 GiB
        size_t total = 0;
        for (size_t i = 0; i < nargs; ++i) {
            if (!is_string(args[i])) vm().wrong_type_arg("string-append", static_cast<int>(i + 1), args[i], "string");
            size_t len = as_obj<StringObj>(args[i])->len;
            if (len > MAX_STR_LEN - total) vm().out_of_range("string-append", args[i]);
            total += len;
        }
        if (total == 0) return vm().make_string(std::string_view{});
        std::string res;
        res.resize(total);
        {
            NoGcScope no_gc(vm().heap());
            char* dst = res.data();
            for (size_t i = 0; i < nargs; ++i) {
                auto sv = as_obj<StringObj>(args[i])->view(no_gc);
                if (!sv.empty()) {
                    std::memcpy(dst, sv.data(), sv.size());
                    dst += sv.size();
                }
            }
        }
        return vm().make_string(std::move(res));
    };
    if (SCM p = define_proc("string-append", 0, 0, true, string_append_raw); is_subr(p)) {
        as_obj<SubrObj>(p)->raw_varargs = true;
        as_obj<SubrObj>(p)->raw_fn = string_append_raw;
    }

    auto string_append_shared_raw = [](const SCM* args, size_t nargs) -> SCM {
        constexpr size_t MAX_STR_LEN = 1ULL << 30; // 1 GiB
        size_t total = 0;
        size_t non_empty_count = 0;
        size_t sole_non_empty_idx = 0;
        for (size_t i = 0; i < nargs; ++i) {
            if (!is_string(args[i])) vm().wrong_type_arg("string-append/shared", static_cast<int>(i + 1), args[i], "string");
            size_t len = as_obj<StringObj>(args[i])->len;
            if (len > 0) {
                if (len > MAX_STR_LEN - total) vm().out_of_range("string-append/shared", args[i]);
                ++non_empty_count;
                sole_non_empty_idx = i;
                total += len;
            }
        }
        if (non_empty_count == 1) return args[sole_non_empty_idx];
        if (total == 0) return vm().make_string(std::string_view{});
        std::string res;
        res.resize(total);
        {
            NoGcScope no_gc(vm().heap());
            char* dst = res.data();
            for (size_t i = 0; i < nargs; ++i) {
                auto sv = as_obj<StringObj>(args[i])->view(no_gc);
                if (!sv.empty()) {
                    std::memcpy(dst, sv.data(), sv.size());
                    dst += sv.size();
                }
            }
        }
        return vm().make_string(std::move(res));
    };
    if (SCM p = define_proc("string-append/shared", 0, 0, true, string_append_shared_raw); is_subr(p)) {
        as_obj<SubrObj>(p)->raw_varargs = true;
        as_obj<SubrObj>(p)->raw_fn = string_append_shared_raw;
    }

    define_proc("string-fill!", 2, 2, false, [this](const SCM* args, size_t nargs) -> SCM {
        check_mutable_string(args[0], "string-fill!", 1);
        if (!args[1].is_char()) wrong_type_arg("string-fill!", 2, args[1], "char");
        auto* so = as_obj<StringObj>(args[0]);
        int64_t start = (nargs >= 3 && !args[2].is_undefined()) ? scm_to_int64(args[2], "string-fill!", 3) : 0;
        int64_t end = (nargs >= 4 && !args[3].is_undefined()) ? scm_to_int64(args[3], "string-fill!", 4) : static_cast<int64_t>(so->len);
        if (start < 0 || static_cast<size_t>(start) > so->len) out_of_range("string-fill!", args[2]);
        if (end < start || static_cast<size_t>(end) > so->len) out_of_range("string-fill!", args[3]);
        if (end > start) {
            NoGcScope no_gc(heap_);
            std::memset(so->mutable_data(no_gc) + start, static_cast<unsigned char>(args[1].to_char()), static_cast<size_t>(end - start));
        }
        return SCM_UNSPECIFIED;
    });

    define_proc("substring-move!", 5, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_string(args[0])) wrong_type_arg("substring-move!", 1, args[0], "string");
        check_mutable_string(args[3], "substring-move!", 4);
        auto* s1 = as_obj<StringObj>(args[0]);
        auto* s2 = as_obj<StringObj>(args[3]);
        int64_t st1 = scm_to_int64(args[1], "substring-move!", 2);
        int64_t en1 = scm_to_int64(args[2], "substring-move!", 3);
        int64_t st2 = scm_to_int64(args[4], "substring-move!", 5);
        if (st1 < 0 || static_cast<size_t>(st1) > s1->len) out_of_range("substring-move!", args[1]);
        if (en1 < st1 || static_cast<size_t>(en1) > s1->len) out_of_range("substring-move!", args[2]);
        if (st2 < 0 || static_cast<size_t>(st2) > s2->len) out_of_range("substring-move!", args[4]);
        if (static_cast<size_t>(en1 - st1) > s2->len - static_cast<size_t>(st2)) out_of_range("substring-move!", args[2]);
        if (en1 > st1) {
            NoGcScope no_gc(heap_);
            char* dst = s2->mutable_data(no_gc) + st2;
            const char* src = s1->view(no_gc).data() + st1;
            std::memmove(dst, src, static_cast<size_t>(en1 - st1));
        }
        return SCM_UNSPECIFIED;
    });

    // Comparisons (variadic in Guile 1.8: 0 or 1 arg returns #t, but ALL args must be strings!)
    auto validate_all_strings = [](const SCM* args, size_t nargs, const char* name) {
        for (size_t i = 0; i < nargs; ++i) {
            if (!is_string(args[i])) vm().wrong_type_arg(name, static_cast<int>(i + 1), args[i], "string");
        }
    };
    auto make_str_cmp = [this, validate_all_strings](const char* name, bool ci, auto cmp_ok) {
        SCM p = define_proc(name, 0, 0, true, [name, ci, cmp_ok, validate_all_strings](const SCM* args, size_t nargs) -> SCM {
            validate_all_strings(args, nargs, name);
            if (nargs < 2) return SCM_BOOL_T;
            NoGcScope no_gc(vm().heap());
            auto prev = as_obj<StringObj>(args[0])->view(no_gc);
            for (size_t i = 1; i < nargs; ++i) {
                auto cur = as_obj<StringObj>(args[i])->view(no_gc);
                if (!cmp_ok(compare_strings(prev, cur, ci))) return SCM_BOOL_F;
                prev = cur;
            }
            return SCM_BOOL_T;
        });
        as_obj<SubrObj>(p)->raw_varargs = true;
    };
    auto string_eq_raw = [](const SCM* args, size_t nargs) -> SCM {
        if (nargs == 2) {
            if (!is_string(args[0])) vm().wrong_type_arg("string=?", 1, args[0], "string");
            if (!is_string(args[1])) vm().wrong_type_arg("string=?", 2, args[1], "string");
            if (args[0] == args[1]) return SCM_BOOL_T;
            return SCM::from_bool(as_obj<StringObj>(args[0])->equals(*as_obj<StringObj>(args[1])));
        }
        for (size_t i = 0; i < nargs; ++i) {
            if (!is_string(args[i])) vm().wrong_type_arg("string=?", static_cast<int>(i + 1), args[i], "string");
        }
        if (nargs < 2) return SCM_BOOL_T;
        NoGcScope no_gc(vm().heap());
        auto prev = as_obj<StringObj>(args[0])->view(no_gc);
        for (size_t i = 1; i < nargs; ++i) {
            auto cur = as_obj<StringObj>(args[i])->view(no_gc);
            if (prev.size() != cur.size() || (!prev.empty() && std::memcmp(prev.data(), cur.data(), prev.size()) != 0)) {
                return SCM_BOOL_F;
            }
            prev = cur;
        }
        return SCM_BOOL_T;
    };
    if (SCM p = define_proc("string=?", 0, 0, true, string_eq_raw); is_subr(p)) {
        as_obj<SubrObj>(p)->raw_varargs = true;
        as_obj<SubrObj>(p)->raw_fn = string_eq_raw;
    }
    make_str_cmp("string<?",     false, [](int c) { return c < 0; });
    make_str_cmp("string<=?",    false, [](int c) { return c <= 0; });
    make_str_cmp("string>?",     false, [](int c) { return c > 0; });
    make_str_cmp("string>=?",    false, [](int c) { return c >= 0; });
    make_str_cmp("string-ci=?",  true,  [](int c) { return c == 0; });
    make_str_cmp("string-ci<?",  true,  [](int c) { return c < 0; });
    make_str_cmp("string-ci<=?", true,  [](int c) { return c <= 0; });
    make_str_cmp("string-ci>?",  true,  [](int c) { return c > 0; });
    make_str_cmp("string-ci>=?", true,  [](int c) { return c >= 0; });

    // Leaf fast path for string-split (char / char-set); procedure predicates are handled in
    // pure call/cc-reentrant left-to-right Scheme in init_ho_scheme_prims()!
    define_proc("%string-split-fast", 2, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_string(args[0])) wrong_type_arg("string-split", 1, args[0], "string");
        SCM pred = args[1];
        bool pred_is_char = pred.is_char();
        bool pred_is_cs = !pred_is_char && is_charset(pred);
        bool pred_is_proc = !pred_is_char && !pred_is_cs && is_procedure(pred);
        if (!pred_is_char && !pred_is_cs && !pred_is_proc) {
            wrong_type_arg("string-split", 2, pred, "char, char-set, or procedure");
        }
        if (pred_is_proc) {
            // Defer to pure Scheme left-to-right call/cc-reentrant loop.
            return SCM_BOOL_F;
        }
        PinnedStringView psv(args[0]);
        std::string_view sv = psv.view();
        size_t s_len = sv.size();
        HandleScope hs(heap_);
        Handle h_pred = hs.create(pred);
        Handle h_res = hs.create(SCM_EOL);
        Handle h_part = hs.create(SCM_BOOL_F);
        size_t end = s_len;
        if (pred_is_char) {
            char sep = static_cast<char>(pred.to_char());
            for (size_t i = s_len; i > 0; --i) {
                if (sv[i - 1] == sep) {
                    h_part.set(make_string(sv.substr(i, end - i)));
                    h_res.set(cons(h_part, h_res));
                    end = i - 1;
                }
            }
            h_part.set(make_string(sv.substr(0, end)));
            h_res.set(cons(h_part, h_res));
            return h_res.get();
        }
        auto* cs = as_obj<CharSetObj>(h_pred.get());
        for (size_t i = s_len; i > 0; --i) {
            if (cs->contains(static_cast<uint8_t>(sv[i - 1]))) {
                h_part.set(make_string(sv.substr(i, end - i)));
                h_res.set(cons(h_part, h_res));
                end = i - 1;
            }
        }
        h_part.set(make_string(sv.substr(0, end)));
        h_res.set(cons(h_part, h_res));
        return h_res.get();
    });

    define_proc("string->number", 1, 1, false, [this](const SCM* args, size_t nargs) -> SCM {
        if (!is_string(args[0])) wrong_type_arg("string->number", 1, args[0], "string");
        int radix = 10;
        if (nargs >= 2 && !args[1].is_undefined()) {
            int64_t r = scm_to_int64(args[1], "string->number", 2);
            if (r < 2 || r > 36) out_of_range("string->number", args[1]);
            radix = static_cast<int>(r);
        }
        PinnedStringView pinned(args[0]);
        return scm_string_to_number(pinned.view(), radix);
    });

    auto number_to_string_raw = [](const SCM* args, size_t nargs) -> SCM {
        if (args[0].is_fixnum() && (nargs < 2 || args[1].is_undefined() ||
                                    (args[1].is_fixnum() && args[1].to_fixnum() == 10))) {
            int64_t val = args[0].to_fixnum();
            char buf[32];
            char* p = buf + sizeof(buf);
            bool neg = val < 0;
            uint64_t u = neg ? static_cast<uint64_t>(-(val + 1)) + 1ULL : static_cast<uint64_t>(val);
            do {
                *--p = static_cast<char>('0' + (u % 10ULL));
                u /= 10ULL;
            } while (u != 0);
            if (neg) *--p = '-';
            return vm().make_string(std::string_view(p, static_cast<size_t>((buf + sizeof(buf)) - p)));
        }
        if (!is_number(args[0])) vm().wrong_type_arg("number->string", 1, args[0], "number");
        int radix = 10;
        if (nargs >= 2 && !args[1].is_undefined()) {
            int64_t r = scm_to_int64(args[1], "number->string", 2);
            if (r < 2 || r > 36) vm().out_of_range("number->string", args[1]);
            radix = static_cast<int>(r);
        }
        return vm().make_string(scm_number_to_string(args[0], radix));
    };
    if (SCM p = define_proc("number->string", 1, 1, false, number_to_string_raw); is_subr(p)) {
        as_obj<SubrObj>(p)->raw_fn = number_to_string_raw;
    }
}

} // namespace guile
