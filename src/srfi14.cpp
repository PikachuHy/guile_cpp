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

SCM make_cs_from_pred(std::function<bool(unsigned char)> p) {
    auto* cs = vm().heap().alloc<CharSetObj>();
    for (int i = 0; i < 256; ++i) {
        if (p(static_cast<unsigned char>(i))) cs->add(static_cast<uint8_t>(i));
    }
    return SCM::from_obj(cs);
}

} // namespace

void VM::init_srfi14() {
    // ========================================================================
    // SRFI-14: Character Sets
    // ========================================================================
    define_proc("char-set?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_charset(a[0]));
    });
    define_proc("char-set=", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        SCM lst = nargs > 0 ? a[0] : SCM_EOL;
        if (!is_pair(lst)) return SCM_BOOL_T;
        int pos = 1;
        for (SCM p = lst; is_pair(p); p = cdr(p), ++pos) {
            if (!is_charset(car(p))) wrong_type_arg("char-set=", pos, car(p), "char-set");
        }
        auto* c0 = as_obj<CharSetObj>(car(lst));
        lst = cdr(lst);
        while (is_pair(lst)) {
            auto* ci = as_obj<CharSetObj>(car(lst));
            if (std::memcmp(c0->bits, ci->bits, sizeof(c0->bits)) != 0) return SCM_BOOL_F;
            lst = cdr(lst);
        }
        return SCM_BOOL_T;
    });
    define_proc("char-set<=", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        SCM lst = nargs > 0 ? a[0] : SCM_EOL;
        if (!is_pair(lst)) return SCM_BOOL_T;
        int pos = 1;
        for (SCM p = lst; is_pair(p); p = cdr(p), ++pos) {
            if (!is_charset(car(p))) wrong_type_arg("char-set<=", pos, car(p), "char-set");
        }
        SCM prev = car(lst);
        lst = cdr(lst);
        while (is_pair(lst)) {
            SCM cur = car(lst);
            auto* a0 = as_obj<CharSetObj>(prev);
            auto* b0 = as_obj<CharSetObj>(cur);
            for (int i = 0; i < 4; ++i) {
                if ((a0->bits[i] & ~b0->bits[i]) != 0) return SCM_BOOL_F;
            }
            prev = cur;
            lst = cdr(lst);
        }
        return SCM_BOOL_T;
    });
    define_proc("char-set-hash", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-hash", 1, a[0], "char-set");
        auto* cs = as_obj<CharSetObj>(a[0]);
        uint64_t h = cs->bits[0] ^ (cs->bits[1] * 31) ^ (cs->bits[2] * 131) ^ (cs->bits[3] * 1313);
        uint64_t bound = 871ULL;
        if (nargs >= 2 && !a[1].is_undefined()) {
            uint64_t scratch = 0;
            BigIntView bv = scm_to_bigint_view(a[1], scratch, "char-set-hash", 2);
            if (bv.neg) out_of_range("char-set-hash", a[1]);
            if (bv.is_zero()) {
                bound = 871ULL;
            } else if (bv.len == 1) {
                bound = bv.limbs[0];
            } else {
                // bound > UINT64_MAX >= h, so h % bound == h
                return make_uinteger(h);
            }
        }
        return make_uinteger(h % bound);
    });
    define_proc("char-set-copy", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-copy", 1, a[0], "char-set");
        auto* n = heap_.alloc<CharSetObj>();
        std::memcpy(n->bits, as_obj<CharSetObj>(a[0])->bits, sizeof(n->bits));
        return SCM::from_obj(n);
    });
    define_proc("char-set", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        auto* cs = heap_.alloc<CharSetObj>();
        SCM lst = nargs > 0 ? a[0] : SCM_EOL;
        while (is_pair(lst)) {
            if (!car(lst).is_char()) wrong_type_arg("char-set", 1, car(lst), "char");
            cs->add(static_cast<uint8_t>(car(lst).to_char()));
            lst = cdr(lst);
        }
        return SCM::from_obj(cs);
    });
    define_proc("list->char-set", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (scm_ilength(a[0]) < 0) wrong_type_arg("list->char-set", 1, a[0], "proper list");
        auto* cs = heap_.alloc<CharSetObj>();
        if (nargs >= 2 && !a[1].is_undefined()) {
            if (!is_charset(a[1])) wrong_type_arg("list->char-set", 2, a[1], "char-set");
            std::memcpy(cs->bits, as_obj<CharSetObj>(a[1])->bits, sizeof(cs->bits));
        }
        SCM lst = a[0];
        while (is_pair(lst)) {
            if (!car(lst).is_char()) wrong_type_arg("list->char-set", 1, car(lst), "char");
            cs->add(static_cast<uint8_t>(car(lst).to_char()));
            lst = cdr(lst);
        }
        return SCM::from_obj(cs);
    });
    define_proc("list->char-set!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (scm_ilength(a[0]) < 0) wrong_type_arg("list->char-set!", 1, a[0], "proper list");
        if (!is_charset(a[1])) wrong_type_arg("list->char-set!", 2, a[1], "char-set");
        for (SCM p = a[0]; is_pair(p); p = cdr(p)) {
            if (!car(p).is_char()) wrong_type_arg("list->char-set!", 1, car(p), "char");
        }
        auto* cs = as_obj<CharSetObj>(a[1]);
        for (SCM lst = a[0]; is_pair(lst); lst = cdr(lst)) {
            cs->add(static_cast<uint8_t>(car(lst).to_char()));
        }
        return a[1];
    });
    define_proc("string->char-set", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("string->char-set", 1, a[0], "string");
        if (nargs >= 2 && !a[1].is_undefined() && !is_charset(a[1])) {
            wrong_type_arg("string->char-set", 2, a[1], "char-set");
        }
        HandleScope hs(heap_);
        Handle h_str = hs.create(a[0]);
        Handle h_base = hs.create((nargs >= 2 && !a[1].is_undefined()) ? a[1] : SCM_BOOL_F);
        auto* cs = heap_.alloc<CharSetObj>();
        if (!h_base.get().is_false()) {
            std::memcpy(cs->bits, as_obj<CharSetObj>(h_base.get())->bits, sizeof(cs->bits));
        }
        NoGcScope no_gc(heap_);
        for (unsigned char c : as_obj<StringObj>(h_str.get())->view(no_gc)) cs->add(c);
        return SCM::from_obj(cs);
    });
    define_proc("string->char-set!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("string->char-set!", 1, a[0], "string");
        if (!is_charset(a[1])) wrong_type_arg("string->char-set!", 2, a[1], "char-set");
        auto* cs = as_obj<CharSetObj>(a[1]);
        NoGcScope no_gc(heap_);
        for (unsigned char c : as_obj<StringObj>(a[0])->view(no_gc)) cs->add(c);
        return a[1];
    });
    define_proc("char-set->list", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set->list", 1, a[0], "char-set");
        uint64_t bits[4];
        std::memcpy(bits, as_obj<CharSetObj>(a[0])->bits, sizeof(bits));
        HandleScope hs(heap_);
        Handle h_res = hs.create(SCM_EOL);
        for (int i = 255; i >= 0; --i) {
            if ((bits[i >> 6] & (1ULL << (i & 63))) != 0) {
                h_res.set(cons(imm_char(static_cast<uint32_t>(i)), h_res));
            }
        }
        return h_res.get();
    });
    define_proc("char-set->string", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set->string", 1, a[0], "char-set");
        auto* cs = as_obj<CharSetObj>(a[0]);
        std::string res;
        for (int i = 0; i < 256; ++i) {
            if (cs->contains(static_cast<uint8_t>(i))) res.push_back(static_cast<char>(i));
        }
        return make_string(std::move(res));
    });
    define_proc("char-set-size", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-size", 1, a[0], "char-set");
        auto* cs = as_obj<CharSetObj>(a[0]);
        int cnt = 0;
        for (int i = 0; i < 4; ++i) cnt += __builtin_popcountll(cs->bits[i]);
        return make_integer(cnt);
    });
    define_proc("char-set-contains?", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-contains?", 1, a[0], "char-set");
        if (!a[1].is_char()) wrong_type_arg("char-set-contains?", 2, a[1], "char");
        return SCM::from_bool(as_obj<CharSetObj>(a[0])->contains(static_cast<uint8_t>(a[1].to_char())));
    });
    // O(1) leaf primitives backing call/cc-reentrant Scheme SRFI-14 HOFs
    define_proc("%char-set-next", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("%char-set-next", 1, a[0], "char-set");
        int64_t start = scm_to_int64(a[1], "%char-set-next", 2);
        auto* cs = as_obj<CharSetObj>(a[0]);
        for (int64_t i = start < 0 ? 0 : start; i < 256; ++i) {
            if (cs->contains(static_cast<uint8_t>(i))) return SCM::from_fixnum(i);
        }
        return SCM_BOOL_F;
    });
    define_proc("%char-set-new", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        auto* out = heap_.alloc<CharSetObj>();
        if (nargs >= 1 && !a[0].is_undefined()) {
            if (!is_charset(a[0])) wrong_type_arg("%char-set-new", 1, a[0], "char-set");
            std::memcpy(out->bits, as_obj<CharSetObj>(a[0])->bits, sizeof(out->bits));
        }
        return SCM::from_obj(out);
    });
    define_proc("%char-set-add-char!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("%char-set-add-char!", 1, a[0], "char-set");
        if (!a[1].is_char()) wrong_type_arg("%char-set-add-char!", 2, a[1], "char");
        as_obj<CharSetObj>(a[0])->add(static_cast<uint8_t>(a[1].to_char()));
        return a[0];
    });
    auto parse_ucs_range = [this](SCM lo_scm, SCM hi_scm, bool err_on_oor, const char* subr, int& out_lo, int& out_hi) {
        uint64_t sl = 0, sh = 0;
        BigIntView blo = scm_to_bigint_view(lo_scm, sl, subr, 1);
        BigIntView bhi = scm_to_bigint_view(hi_scm, sh, subr, 2);
        if (blo.sgn() < 0) out_of_range(subr, lo_scm);
        if (BigInt::cmp(bhi, blo) < 0) out_of_range(subr, hi_scm);
        SmallIntView v256(static_cast<uint64_t>(256));
        if (err_on_oor && BigInt::cmp(bhi, v256) > 0) out_of_range(subr, hi_scm);
        out_lo = (BigInt::cmp(blo, v256) >= 0) ? 256 : static_cast<int>(blo.to_u64());
        out_hi = (BigInt::cmp(bhi, v256) >= 0) ? 256 : static_cast<int>(bhi.to_u64());
    };
    define_proc("ucs-range->char-set", 2, 2, false, [this, parse_ucs_range](const SCM* a, size_t nargs) -> SCM {
        bool err_on_oor = (nargs >= 3 && !a[2].is_undefined() && a[2].is_true());
        int lo = 0, hi = 0;
        parse_ucs_range(a[0], a[1], err_on_oor, "ucs-range->char-set", lo, hi);
        if (nargs >= 4 && !a[3].is_undefined() && !is_charset(a[3])) {
            wrong_type_arg("ucs-range->char-set", 4, a[3], "char-set");
        }
        HandleScope hs(heap_);
        Handle h_base = hs.create((nargs >= 4 && !a[3].is_undefined()) ? a[3] : SCM_BOOL_F);
        auto* cs = heap_.alloc<CharSetObj>();
        if (is_charset(h_base.get())) {
            std::memcpy(cs->bits, as_obj<CharSetObj>(h_base.get())->bits, sizeof(cs->bits));
        }
        for (int i = lo; i < hi; ++i) cs->add(static_cast<uint8_t>(i));
        return SCM::from_obj(cs);
    });
    define_proc("ucs-range->char-set!", 4, 0, false, [this, parse_ucs_range](const SCM* a, size_t) -> SCM {
        int lo = 0, hi = 0;
        parse_ucs_range(a[0], a[1], a[2].is_true(), "ucs-range->char-set!", lo, hi);
        if (!is_charset(a[3])) wrong_type_arg("ucs-range->char-set!", 4, a[3], "char-set");
        auto* cs = as_obj<CharSetObj>(a[3]);
        for (int i = lo; i < hi; ++i) cs->add(static_cast<uint8_t>(i));
        return a[3];
    });
    define_proc("char-set-cursor", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-cursor", 1, a[0], "char-set");
        auto* cs = as_obj<CharSetObj>(a[0]);
        for (int i = 0; i < 256; ++i) if (cs->contains(static_cast<uint8_t>(i))) return make_integer(i);
        return make_integer(-1);
    });
    define_proc("char-set-ref", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-ref", 1, a[0], "char-set");
        auto* cs = as_obj<CharSetObj>(a[0]);
        int64_t c = scm_to_int64(a[1], "char-set-ref", 2);
        if (c < 0 || c > 255 || !cs->contains(static_cast<unsigned char>(c))) {
            misc_error("char-set-ref", "invalid character set cursor: ~S", list1(RootedScm::from_rooted(a[1])));
        }
        return SCM::from_char(static_cast<uint32_t>(c));
    });
    define_proc("char-set-cursor-next", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-cursor-next", 1, a[0], "char-set");
        int64_t cur = scm_to_int64(a[1], "char-set-cursor-next", 2);
        if (cur < 0 || cur > 255) out_of_range("char-set-cursor-next", a[1]);
        auto* cs = as_obj<CharSetObj>(a[0]);
        if (!cs->contains(static_cast<uint8_t>(cur))) {
            misc_error("char-set-cursor-next", "invalid character set cursor: ~S", list1(RootedScm::from_rooted(a[1])));
        }
        for (int64_t i = cur + 1; i < 256; ++i) if (cs->contains(static_cast<uint8_t>(i))) return make_integer(i);
        return make_integer(-1);
    });
    define_proc("end-of-char-set?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        int64_t cur = scm_to_int64(a[0], "end-of-char-set?", 1);
        return SCM::from_bool(cur < 0);
    });

    // Char-set algebra
    define_proc("char-set-complement", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-complement", 1, a[0], "char-set");
        auto* out = heap_.alloc<CharSetObj>();
        auto* in = as_obj<CharSetObj>(a[0]);
        for (int i = 0; i < 4; ++i) out->bits[i] = ~in->bits[i];
        return SCM::from_obj(out);
    });
    define_proc("char-set-complement!", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-complement!", 1, a[0], "char-set");
        auto* cs = as_obj<CharSetObj>(a[0]);
        for (int i = 0; i < 4; ++i) cs->bits[i] = ~cs->bits[i];
        return a[0];
    });
    define_proc("char-set-union", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        auto* out = heap_.alloc<CharSetObj>();
        SCM lst = nargs > 0 ? a[0] : SCM_EOL;
        while (is_pair(lst)) {
            if (!is_charset(car(lst))) wrong_type_arg("char-set-union", 1, car(lst), "char-set");
            auto* c = as_obj<CharSetObj>(car(lst));
            for (int i = 0; i < 4; ++i) out->bits[i] |= c->bits[i];
            lst = cdr(lst);
        }
        return SCM::from_obj(out);
    });
    define_proc("char-set-union!", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-union!", 1, a[0], "char-set");
        SCM lst = nargs > 1 ? a[1] : SCM_EOL;
        for (SCM p = lst; is_pair(p); p = cdr(p)) {
            if (!is_charset(car(p))) wrong_type_arg("char-set-union!", 2, car(p), "char-set");
        }
        auto* out = as_obj<CharSetObj>(a[0]);
        while (is_pair(lst)) {
            auto* c = as_obj<CharSetObj>(car(lst));
            for (int i = 0; i < 4; ++i) out->bits[i] |= c->bits[i];
            lst = cdr(lst);
        }
        return a[0];
    });
    define_proc("char-set-intersection", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        auto* out = heap_.alloc<CharSetObj>();
        for (int i = 0; i < 4; ++i) out->bits[i] = ~0ULL;
        SCM lst = nargs > 0 ? a[0] : SCM_EOL;
        while (is_pair(lst)) {
            if (!is_charset(car(lst))) wrong_type_arg("char-set-intersection", 1, car(lst), "char-set");
            auto* c = as_obj<CharSetObj>(car(lst));
            for (int i = 0; i < 4; ++i) out->bits[i] &= c->bits[i];
            lst = cdr(lst);
        }
        return SCM::from_obj(out);
    });
    define_proc("char-set-intersection!", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-intersection!", 1, a[0], "char-set");
        SCM lst = nargs > 1 ? a[1] : SCM_EOL;
        for (SCM p = lst; is_pair(p); p = cdr(p)) {
            if (!is_charset(car(p))) wrong_type_arg("char-set-intersection!", 2, car(p), "char-set");
        }
        auto* out = as_obj<CharSetObj>(a[0]);
        while (is_pair(lst)) {
            auto* c = as_obj<CharSetObj>(car(lst));
            for (int i = 0; i < 4; ++i) out->bits[i] &= c->bits[i];
            lst = cdr(lst);
        }
        return a[0];
    });
    define_proc("char-set-difference", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-difference", 1, a[0], "char-set");
        auto* out = heap_.alloc<CharSetObj>();
        std::memcpy(out->bits, as_obj<CharSetObj>(a[0])->bits, sizeof(out->bits));
        SCM lst = nargs > 1 ? a[1] : SCM_EOL;
        while (is_pair(lst)) {
            if (!is_charset(car(lst))) wrong_type_arg("char-set-difference", 2, car(lst), "char-set");
            auto* c = as_obj<CharSetObj>(car(lst));
            for (int i = 0; i < 4; ++i) out->bits[i] &= ~c->bits[i];
            lst = cdr(lst);
        }
        return SCM::from_obj(out);
    });
    define_proc("char-set-difference!", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-difference!", 1, a[0], "char-set");
        SCM lst = nargs > 1 ? a[1] : SCM_EOL;
        for (SCM p = lst; is_pair(p); p = cdr(p)) {
            if (!is_charset(car(p))) wrong_type_arg("char-set-difference!", 2, car(p), "char-set");
        }
        auto* out = as_obj<CharSetObj>(a[0]);
        while (is_pair(lst)) {
            auto* c = as_obj<CharSetObj>(car(lst));
            for (int i = 0; i < 4; ++i) out->bits[i] &= ~c->bits[i];
            lst = cdr(lst);
        }
        return a[0];
    });
    define_proc("char-set-xor", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        auto* out = heap_.alloc<CharSetObj>();
        SCM lst = nargs > 0 ? a[0] : SCM_EOL;
        while (is_pair(lst)) {
            if (!is_charset(car(lst))) wrong_type_arg("char-set-xor", 1, car(lst), "char-set");
            auto* c = as_obj<CharSetObj>(car(lst));
            for (int i = 0; i < 4; ++i) out->bits[i] ^= c->bits[i];
            lst = cdr(lst);
        }
        return SCM::from_obj(out);
    });
    define_proc("char-set-xor!", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-xor!", 1, a[0], "char-set");
        SCM lst = nargs > 1 ? a[1] : SCM_EOL;
        for (SCM p = lst; is_pair(p); p = cdr(p)) {
            if (!is_charset(car(p))) wrong_type_arg("char-set-xor!", 2, car(p), "char-set");
        }
        auto* out = as_obj<CharSetObj>(a[0]);
        while (is_pair(lst)) {
            auto* c = as_obj<CharSetObj>(car(lst));
            for (int i = 0; i < 4; ++i) out->bits[i] ^= c->bits[i];
            lst = cdr(lst);
        }
        return a[0];
    });
    define_proc("char-set-adjoin", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-adjoin", 1, a[0], "char-set");
        auto* out = heap_.alloc<CharSetObj>();
        std::memcpy(out->bits, as_obj<CharSetObj>(a[0])->bits, sizeof(out->bits));
        SCM lst = nargs > 1 ? a[1] : SCM_EOL;
        while (is_pair(lst)) {
            if (!car(lst).is_char()) wrong_type_arg("char-set-adjoin", 2, car(lst), "char");
            out->add(static_cast<uint8_t>(car(lst).to_char()));
            lst = cdr(lst);
        }
        return SCM::from_obj(out);
    });
    define_proc("char-set-adjoin!", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-adjoin!", 1, a[0], "char-set");
        SCM lst = nargs > 1 ? a[1] : SCM_EOL;
        for (SCM p = lst; is_pair(p); p = cdr(p)) {
            if (!car(p).is_char()) wrong_type_arg("char-set-adjoin!", 2, car(p), "char");
        }
        auto* out = as_obj<CharSetObj>(a[0]);
        while (is_pair(lst)) {
            out->add(static_cast<uint8_t>(car(lst).to_char()));
            lst = cdr(lst);
        }
        return a[0];
    });
    define_proc("char-set-delete", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-delete", 1, a[0], "char-set");
        auto* out = heap_.alloc<CharSetObj>();
        std::memcpy(out->bits, as_obj<CharSetObj>(a[0])->bits, sizeof(out->bits));
        SCM lst = nargs > 1 ? a[1] : SCM_EOL;
        while (is_pair(lst)) {
            if (!car(lst).is_char()) wrong_type_arg("char-set-delete", 2, car(lst), "char");
            out->remove(static_cast<uint8_t>(car(lst).to_char()));
            lst = cdr(lst);
        }
        return SCM::from_obj(out);
    });
    define_proc("char-set-delete!", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-delete!", 1, a[0], "char-set");
        SCM lst = nargs > 1 ? a[1] : SCM_EOL;
        for (SCM p = lst; is_pair(p); p = cdr(p)) {
            if (!car(p).is_char()) wrong_type_arg("char-set-delete!", 2, car(p), "char");
        }
        auto* out = as_obj<CharSetObj>(a[0]);
        while (is_pair(lst)) {
            out->remove(static_cast<uint8_t>(car(lst).to_char()));
            lst = cdr(lst);
        }
        return a[0];
    });
    define_proc("char-set-diff+intersection", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-diff+intersection", 1, a[0], "char-set");
        SCM lst = nargs > 1 ? a[1] : SCM_EOL;
        for (SCM p = lst; is_pair(p); p = cdr(p)) {
            if (!is_charset(car(p))) wrong_type_arg("char-set-diff+intersection", 2, car(p), "char-set");
        }
        HandleScope hs(heap_);
        Handle h_a0 = hs.create(a[0]);
        Handle h_lst = hs.create(lst);
        Handle h_diff = hs.create(heap_.alloc_scm<CharSetObj>());
        Handle h_inter = hs.create(heap_.alloc_scm<CharSetObj>());
        auto* diff = as_obj<CharSetObj>(h_diff.get());
        auto* inter = as_obj<CharSetObj>(h_inter.get());
        std::memcpy(diff->bits, as_obj<CharSetObj>(h_a0.get())->bits, sizeof(diff->bits));
        for (SCM cur = h_lst.get(); is_pair(cur); cur = cdr(cur)) {
            auto* c = as_obj<CharSetObj>(car(cur));
            for (int i = 0; i < 4; ++i) {
                inter->bits[i] |= (diff->bits[i] & c->bits[i]);
                diff->bits[i] &= ~c->bits[i];
            }
        }
        return make_values(list2(h_diff, h_inter));
    });
    define_proc("char-set-diff+intersection!", 2, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_charset(a[0])) wrong_type_arg("char-set-diff+intersection!", 1, a[0], "char-set");
        if (!is_charset(a[1])) wrong_type_arg("char-set-diff+intersection!", 2, a[1], "char-set");
        SCM lst = nargs > 2 ? a[2] : SCM_EOL;
        for (SCM p = lst; is_pair(p); p = cdr(p)) {
            if (!is_charset(car(p))) wrong_type_arg("char-set-diff+intersection!", 3, car(p), "char-set");
        }
        auto* cs1 = as_obj<CharSetObj>(a[0]);
        auto* cs2 = as_obj<CharSetObj>(a[1]);
        uint64_t inter_bits[4];
        for (int i = 0; i < 4; ++i) {
            inter_bits[i] = cs1->bits[i] & cs2->bits[i];
            cs1->bits[i] &= ~cs2->bits[i];
        }
        while (is_pair(lst)) {
            auto* c = as_obj<CharSetObj>(car(lst));
            for (int i = 0; i < 4; ++i) {
                inter_bits[i] |= (cs1->bits[i] & c->bits[i]);
                cs1->bits[i] &= ~c->bits[i];
            }
            lst = cdr(lst);
        }
        if (cs1 == cs2) {
            HandleScope hs(heap_);
            Handle h_a0 = hs.create(a[0]);
            Handle h_inter = hs.create(heap_.alloc_scm<CharSetObj>());
            std::memcpy(as_obj<CharSetObj>(h_inter.get())->bits, inter_bits, sizeof(inter_bits));
            return make_values(list2(h_a0, h_inter));
        }
        std::memcpy(cs2->bits, inter_bits, sizeof(inter_bits));
        return make_values(list2(RootedScm::from_rooted(a[0]), RootedScm::from_rooted(a[1])));
    });
    define_proc("->char-set", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_charset(a[0])) return a[0];
        if (!a[0].is_char() && !is_string(a[0])) wrong_type_arg("->char-set", 1, a[0], "char, string, or char-set");
        HandleScope hs(heap_);
        Handle h_arg = hs.create(a[0]);
        auto* cs = heap_.alloc<CharSetObj>();
        if (h_arg.get().is_char()) { cs->add(static_cast<uint8_t>(h_arg.get().to_char())); return SCM::from_obj(cs); }
        NoGcScope no_gc(heap_);
        for (unsigned char c : as_obj<StringObj>(h_arg.get())->view(no_gc)) cs->add(c);
        return SCM::from_obj(cs);
    });

    // Standard SRFI-14 char-sets
    define("char-set:lower-case",   make_cs_from_pred([](unsigned char c) { return std::islower(c) != 0; }));
    define("char-set:upper-case",   make_cs_from_pred([](unsigned char c) { return std::isupper(c) != 0; }));
    define("char-set:title-case",   make_cs_from_pred([](unsigned char) { return false; }));
    define("char-set:letter",       make_cs_from_pred([](unsigned char c) { return std::isalpha(c) != 0; }));
    define("char-set:digit",        make_cs_from_pred([](unsigned char c) { return std::isdigit(c) != 0; }));
    define("char-set:letter+digit", make_cs_from_pred([](unsigned char c) { return std::isalnum(c) != 0; }));
    define("char-set:graphic",      make_cs_from_pred([](unsigned char c) { return c >= 0x21 && c <= 0x7E; }));
    define("char-set:printing",     make_cs_from_pred([](unsigned char c) { return (c >= 0x20 && c <= 0x7E) || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r'; }));
    define("char-set:whitespace",   make_cs_from_pred([](unsigned char c) { return std::isspace(c) != 0; }));
    define("char-set:blank",        make_cs_from_pred([](unsigned char c) { return c == ' ' || c == '\t'; }));
    define("char-set:iso-control",  make_cs_from_pred([](unsigned char c) { return std::iscntrl(c) != 0; }));
    define("char-set:punctuation",  make_cs_from_pred([](unsigned char c) {
        return c == '!' || c == '"' || c == '#' || c == '%' || c == '&' || c == '\'' ||
               c == '(' || c == ')' || c == '*' || c == ',' || c == '-' || c == '.' ||
               c == '/' || c == ':' || c == ';' || c == '?' || c == '@' || c == '[' ||
               c == '\\' || c == ']' || c == '_' || c == '{' || c == '}';
    }));
    define("char-set:symbol",       make_cs_from_pred([](unsigned char c) {
        return c == '$' || c == '+' || c == '<' || c == '=' || c == '>' || c == '^' || c == '`' || c == '|' || c == '~';
    }));
    define("char-set:hex-digit",    make_cs_from_pred([](unsigned char c) { return std::isxdigit(c) != 0; }));
    define("char-set:ascii",        make_cs_from_pred([](unsigned char c) { return c < 128; }));
    define("char-set:empty",        make_cs_from_pred([](unsigned char) { return false; }));
    define("char-set:full",         make_cs_from_pred([](unsigned char) { return true; }));

    // Internal non-user-mutable default charsets for SRFI-13 (synced on setlocale)
    default_ws_charset = make_cs_from_pred([](unsigned char c) { return std::isspace(c) != 0; });
    default_gr_charset = make_cs_from_pred([](unsigned char c) { return c >= 0x21 && c <= 0x7E; });
    define_proc("%default-whitespace-charset", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return default_ws_charset;
    });
    define_proc("%default-graphic-charset", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return default_gr_charset;
    });
}

void VM::refresh_srfi14_locale_charsets() {
    auto fill_cs = [](SCM val, auto pred) {
        if (!is_charset(val)) return;
        auto* cs = as_obj<CharSetObj>(val);
        std::memset(cs->bits, 0, sizeof(cs->bits));
        for (int c = 0; c < 256; ++c) {
            if (pred(static_cast<unsigned char>(c))) cs->add(static_cast<uint8_t>(c));
        }
    };
    fill_cs(default_ws_charset, [](unsigned char c) { return std::isspace(c) != 0; });
    fill_cs(default_gr_charset, [](unsigned char c) { return std::isgraph(c) != 0; });
    if (!is_variable(the_root_module_var)) return;
    SCM rmod = as_obj<VariableObj>(the_root_module_var)->value;
    if (!is_struct(rmod)) return;
    auto update_cs = [&](const char* name, auto pred) {
        SCM var = module_variable(rmod, make_symbol(name));
        if (!is_variable(var)) return;
        fill_cs(as_obj<VariableObj>(var)->value, pred);
    };
    update_cs("char-set:lower-case",   [](unsigned char c) { return std::islower(c) != 0; });
    update_cs("char-set:upper-case",   [](unsigned char c) { return std::isupper(c) != 0; });
    update_cs("char-set:letter",       [](unsigned char c) { return std::isalpha(c) != 0; });
    update_cs("char-set:digit",        [](unsigned char c) { return std::isdigit(c) != 0; });
    update_cs("char-set:letter+digit", [](unsigned char c) { return std::isalnum(c) != 0; });
    update_cs("char-set:graphic",      [](unsigned char c) { return std::isgraph(c) != 0; });
    update_cs("char-set:printing",     [](unsigned char c) { return std::isprint(c) != 0 || std::isspace(c) != 0; });
    update_cs("char-set:whitespace",   [](unsigned char c) { return std::isspace(c) != 0; });
    update_cs("char-set:blank",        [](unsigned char c) { return c == ' ' || c == '\t'; });
    update_cs("char-set:iso-control",  [](unsigned char c) { return std::iscntrl(c) != 0; });
    update_cs("char-set:punctuation",  [](unsigned char c) { return std::ispunct(c) != 0 && !(c == '$' || c == '+' || c == '<' || c == '=' || c == '>' || c == '^' || c == '`' || c == '|' || c == '~'); });
    update_cs("char-set:symbol",       [](unsigned char c) { return c == '$' || c == '+' || c == '<' || c == '=' || c == '>' || c == '^' || c == '`' || c == '|' || c == '~'; });
    update_cs("char-set:hex-digit",    [](unsigned char c) { return std::isxdigit(c) != 0; });
}

} // namespace guile
