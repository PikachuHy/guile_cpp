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
#include "bytecode/bc_internal.hpp"
#include <algorithm>
#include <vector>

namespace guile {

static void init_srfi_60_extension() {
    auto& v = vm();
    v.define_proc("log2-binary-factors", 1, 0, false, [&v](const SCM* a, size_t) -> SCM {
        uint64_t scratch = 0;
        BigIntView z = scm_to_bigint_view(a[0], scratch, "log2-binary-factors", 1);
        if (z.is_zero()) return v.make_integer(-1);
        return v.make_uinteger(BigInt::scan1(z, 0));
    });
    v.define_proc("copy-bit", 3, 0, false, [&v](const SCM* a, size_t) -> SCM {
        uint64_t idx = scm_to_uint64(a[0], "copy-bit", 1);
        uint64_t scratch = 0;
        BigIntView z = scm_to_bigint_view(a[1], scratch, "copy-bit", 2);
        if (!a[2].is_bool()) v.wrong_type_arg("copy-bit", 3, a[2], "boolean");
        bool bit = a[2].is_true();
        if (idx > 100000000ULL) v.num_overflow("copy-bit");
        try {
            return scm_from_bigint(bit ? BigInt::setbit(z, static_cast<size_t>(idx))
                                       : BigInt::clrbit(z, static_cast<size_t>(idx)));
        } catch (const std::overflow_error&) {
            v.num_overflow("copy-bit");
        } catch (const std::bad_alloc&) {
            v.num_overflow("copy-bit");
        }
    });
    v.define_proc("rotate-bit-field", 4, 0, false, [&v](const SCM* a, size_t) -> SCM {
        uint64_t scratch = 0;
        (void)scm_to_bigint_view(a[0], scratch, "rotate-bit-field", 1);
        uint64_t cnt_scratch = 0;
        BigIntView cnt_view = scm_to_bigint_view(a[1], cnt_scratch, "rotate-bit-field", 2);
        int64_t start = scm_to_int64(a[2], "rotate-bit-field", 3);
        int64_t end = scm_to_int64(a[3], "rotate-bit-field", 4);
        if (start < 0) v.out_of_range("rotate-bit-field", a[2]);
        if (end < start) v.out_of_range("rotate-bit-field", a[3]);
        int64_t width = end - start;
        if (width > 100000000LL) v.num_overflow("rotate-bit-field");
        if (width <= 1) return a[0];
        int64_t rem = BigInt::tdiv_r_si(cnt_view, width);
        int64_t r = ((rem % width) + width) % width;
        if (r == 0) return a[0];
        try {
            BigInt z = scm_to_bigint(a[0], "rotate-bit-field", 1);
            bool neg = z.is_neg();
            if (neg) z = BigInt::bit_not(z);
            if (static_cast<size_t>(start) >= z.bit_length_abs()) return a[0];
            std::vector<bool> bits(static_cast<size_t>(width));
            for (int64_t i = 0; i < width; ++i) {
                bits[static_cast<size_t>(i)] = BigInt::tstbit(z, static_cast<size_t>(start + i));
            }
            for (int64_t i = 0; i < width; ++i) {
                int64_t src = (i - r + width) % width;
                if (bits[static_cast<size_t>(src)]) z.setbit_inplace(static_cast<size_t>(start + i));
                else z.clrbit_inplace(static_cast<size_t>(start + i));
            }
            if (neg) z = BigInt::bit_not(z);
            return scm_from_bigint(std::move(z));
        } catch (const std::overflow_error&) {
            v.num_overflow("rotate-bit-field");
        } catch (const std::bad_alloc&) {
            v.num_overflow("rotate-bit-field");
        }
    });
    v.define_proc("reverse-bit-field", 3, 0, false, [&v](const SCM* a, size_t) -> SCM {
        uint64_t scratch = 0;
        (void)scm_to_bigint_view(a[0], scratch, "reverse-bit-field", 1);
        int64_t start = scm_to_int64(a[1], "reverse-bit-field", 2);
        int64_t end = scm_to_int64(a[2], "reverse-bit-field", 3);
        if (start < 0) v.out_of_range("reverse-bit-field", a[1]);
        if (end < start) v.out_of_range("reverse-bit-field", a[2]);
        int64_t width = end - start;
        if (width > 100000000LL) v.num_overflow("reverse-bit-field");
        if (width <= 1) return a[0];
        try {
            BigInt z = scm_to_bigint(a[0], "reverse-bit-field", 1);
            bool neg = z.is_neg();
            if (neg) z = BigInt::bit_not(z);
            if (static_cast<size_t>(start) >= z.bit_length_abs()) return a[0];
            for (int64_t l = start, r = end - 1; l < r; ++l, --r) {
                bool bl = BigInt::tstbit(z, static_cast<size_t>(l));
                bool br = BigInt::tstbit(z, static_cast<size_t>(r));
                if (br) z.setbit_inplace(static_cast<size_t>(l)); else z.clrbit_inplace(static_cast<size_t>(l));
                if (bl) z.setbit_inplace(static_cast<size_t>(r)); else z.clrbit_inplace(static_cast<size_t>(r));
            }
            if (neg) z = BigInt::bit_not(z);
            return scm_from_bigint(std::move(z));
        } catch (const std::overflow_error&) {
            v.num_overflow("reverse-bit-field");
        } catch (const std::bad_alloc&) {
            v.num_overflow("reverse-bit-field");
        }
    });
    v.define_proc("integer->list", 1, 1, false, [&v](const SCM* a, size_t nargs) -> SCM {
        HandleScope hs(v.heap());
        Handle h_num = hs.create(a[0]);
        uint64_t scratch = 0;
        BigIntView z = scm_to_bigint_view(h_num.get(), scratch, "integer->list", 1);
        int64_t len = 0;
        if (nargs >= 2 && !a[1].is_undefined()) {
            len = scm_to_int64(a[1], "integer->list", 2);
            if (len < 0 || len > (1LL << 24)) v.out_of_range("integer->list", a[1]);
        } else {
            size_t ilen = BigInt::integer_length(z);
            if (ilen > (1ULL << 24)) v.out_of_range("integer->list", a[0]);
            len = static_cast<int64_t>(ilen);
        }
        bool neg = z.neg;
        BigInt mag_copy;
        if (neg) {
            try {
                mag_copy = BigInt::bit_not(z);
            } catch (const std::bad_alloc&) {
                v.num_overflow("integer->list");
            }
        }
        Handle h_res = hs.create(SCM_EOL);
        for (int64_t i = 0; i < len; ++i) {
            bool bit = false;
            if (neg) {
                bit = !BigInt::tstbit(mag_copy, static_cast<size_t>(i));
            } else {
                BigIntView cur_z = scm_to_bigint_view(h_num.get(), scratch, "integer->list", 1);
                bit = BigInt::tstbit(cur_z, static_cast<size_t>(i));
            }
            h_res.set(v.cons(imm_bool(bit), h_res));
        }
        return h_res.get();
    });
    auto list_to_int = [&v](const SCM* a, size_t) -> SCM {
        int64_t n = scm_ilength(a[0]);
        if (n < 0) v.wrong_type_arg("list->integer", 1, a[0], "proper list");
        if (n > 100000000LL) v.num_overflow("list->integer");
        SCM lst = a[0];
        int64_t rem = n;
        while (is_pair(lst) && car(lst).is_false()) {
            lst = cdr(lst);
            --rem;
        }
        if (rem == 0) return SCM::from_fixnum(0);
        try {
            size_t nbytes = (static_cast<size_t>(rem) + 7) / 8;
            std::vector<uint8_t> bytes(nbytes, 0);
            size_t bit_pos = nbytes * 8 - static_cast<size_t>(rem);
            for (SCM cur = lst; is_pair(cur); cur = cdr(cur), ++bit_pos) {
                if (car(cur).is_true()) {
                    bytes[bit_pos >> 3] |= static_cast<uint8_t>(1u << (7 - (bit_pos & 7)));
                }
            }
            return scm_from_bigint(BigInt::from_be_bytes(bytes.data(), bytes.size()));
        } catch (const std::overflow_error&) {
            v.num_overflow("list->integer");
        } catch (const std::bad_alloc&) {
            v.num_overflow("list->integer");
        }
    };
    v.define_proc("list->integer", 1, 0, false, list_to_int);
    v.define_proc("booleans->integer", 0, 0, true, [list_to_int](const SCM* a, size_t nargs) -> SCM {
        SCM lst = nargs > 0 ? a[0] : SCM_EOL;
        return list_to_int(&lst, 1);
    });
}

static void init_srfi_1_extension() {
    auto& v = vm();

    // Constructors & Predicates & Selectors
    v.define_proc("xcons", 2, 0, false, [&v](const SCM* a, size_t) -> SCM {
        return v.cons(RootedScm::from_rooted(a[1]), RootedScm::from_rooted(a[0]));
    });
    v.define_proc("not-pair?", 1, 0, false, [](const SCM* a, size_t) -> SCM { return SCM::from_bool(!is_pair(a[0])); });
    v.define_proc("car+cdr", 1, 0, false, [&v](const SCM* a, size_t) -> SCM {
        if (!is_pair(a[0])) v.wrong_type_arg("car+cdr", 1, a[0], "pair");
        HandleScope hs(v.heap());
        Handle h_car = hs.create(car(a[0]));
        Handle h_cdr = hs.create(cdr(a[0]));
        return v.make_values(v.list2(h_car, h_cdr));
    });
    auto check_proc_arity = [&v](SCM proc, int arity, const char* name, int pos, bool use_wna = false) {
        require_procedure_arity(v, proc, arity, name, pos, use_wna);
    };

    auto nth_fn = [&v](const char* name, int idx) {
        v.define_proc(name, 1, 0, false, [&v, name, idx](const SCM* a, size_t) -> SCM {
            SCM cur = a[0];
            for (int i = 0; i < idx; ++i) {
                if (!is_pair(cur)) {
                    if (cur.is_null()) v.out_of_range(name, a[0]);
                    v.wrong_type_arg(name, 1, a[0], "pair");
                }
                cur = cdr(cur);
            }
            if (!is_pair(cur)) {
                if (cur.is_null()) v.out_of_range(name, a[0]);
                v.wrong_type_arg(name, 1, a[0], "pair");
            }
            return car(cur);
        });
    };
    nth_fn("fifth", 4); nth_fn("sixth", 5); nth_fn("seventh", 6);
    nth_fn("eighth", 7); nth_fn("ninth", 8); nth_fn("tenth", 9);

    v.define_proc("last", 1, 0, false, [&v](const SCM* a, size_t) -> SCM {
        if (!is_pair(a[0])) v.wrong_type_arg("last", 1, a[0], "pair");
        SCM cur = a[0], slow = a[0];
        size_t step = 0;
        while (is_pair(cdr(cur))) {
            cur = cdr(cur);
            if ((++step & 1) == 0) slow = cdr(slow);
            if (cur == slow) v.wrong_type_arg("last", 1, a[0], "finite list");
        }
        return car(cur);
    });

    auto advance_k_cycle_mod = [&v](SCM lst, int64_t steps, const char* subr) -> SCM {
        SCM cur = lst;
        SCM tort = lst;
        int64_t power = 1;
        int64_t lam = 0;
        int64_t rem = steps;
        while (rem > 0) {
            if (!is_pair(cur)) v.wrong_type_arg(subr, 1, lst, "list");
            cur = cdr(cur);
            --rem;
            ++lam;
            if (cur == tort) {
                rem %= lam;
                for (int64_t i = 0; i < rem; ++i) cur = cdr(cur);
                return cur;
            }
            if (lam == power) {
                tort = cur;
                power <<= 1;
                lam = 0;
            }
        }
        return cur;
    };

    v.define_proc("take!", 2, 0, false, [&v, advance_k_cycle_mod](const SCM* a, size_t) -> SCM {
        int64_t k = scm_to_int64(a[1], "take!", 2);
        if (k < 0) v.out_of_range("take!", a[1]);
        if (k == 0) return SCM_EOL;
        SCM cur = advance_k_cycle_mod(a[0], k - 1, "take!");
        if (!is_pair(cur)) v.wrong_type_arg("take!", 1, a[0], "list");
        HandleScope hs(v.heap());
        Handle h_cur = hs.create(cur);
        set_cdr(h_cur, SCM_EOL_R);
        return a[0];
    });

    v.define_proc("take-right", 2, 0, false, [&v](const SCM* a, size_t) -> SCM {
        int64_t k = scm_to_int64(a[1], "take-right", 2);
        if (k < 0) v.out_of_range("take-right", a[1]);
        SCM lag = a[0], lead = a[0], tort = a[0];
        size_t power = 1, lam = 0;
        for (int64_t i = 0; i < k; ++i) {
            if (!is_pair(lead)) v.wrong_type_arg("take-right", 1, a[0], "list");
            lead = cdr(lead);
            if (++lam == power) { tort = lead; power <<= 1; lam = 0; }
            else if (lead == tort) v.wrong_type_arg("take-right", 1, a[0], "finite list");
        }
        tort = lead; power = 1; lam = 0;
        while (is_pair(lead)) {
            lead = cdr(lead);
            lag = cdr(lag);
            if (++lam == power) { tort = lead; power <<= 1; lam = 0; }
            else if (lead == tort) v.wrong_type_arg("take-right", 1, a[0], "finite list");
        }
        return lag;
    });

    v.define_proc("drop-right", 2, 0, false, [&v](const SCM* a, size_t) -> SCM {
        int64_t k = scm_to_int64(a[1], "drop-right", 2);
        if (k < 0) v.out_of_range("drop-right", a[1]);
        SCM lag = a[0], lead = a[0], tort = a[0];
        size_t power = 1, lam = 0;
        for (int64_t i = 0; i < k; ++i) {
            if (!is_pair(lead)) v.wrong_type_arg("drop-right", 1, a[0], "list");
            lead = cdr(lead);
            if (++lam == power) { tort = lead; power <<= 1; lam = 0; }
            else if (lead == tort) v.wrong_type_arg("drop-right", 1, a[0], "finite list");
        }
        HandleScope hs(v.heap());
        Handle h_orig = hs.create(a[0]);
        Handle head = hs.create(SCM_EOL);
        Handle tail = hs.create(SCM_EOL);
        Handle hlag = hs.create(lag);
        Handle hlead = hs.create(lead);
        Handle htort = hs.create(lead);
        Handle h_car = hs.create(SCM_EOL);
        Handle h_n = hs.create(SCM_EOL);
        power = 1; lam = 0;
        while (is_pair(hlead)) {
            h_car.set(car(hlag));
            h_n.set(v.cons(h_car, SCM_EOL_R));
            if (head.get().is_null()) { head.set(h_n.get()); tail.set(h_n.get()); }
            else { set_cdr(tail, h_n); tail.set(h_n.get()); }
            hlead.set(cdr(hlead));
            hlag.set(cdr(hlag));
            if (++lam == power) { htort.set(hlead.get()); power <<= 1; lam = 0; }
            else if (hlead.get() == htort.get()) v.wrong_type_arg("drop-right", 1, h_orig.get(), "finite list");
        }
        if (!hlead.get().is_null()) v.wrong_type_arg("drop-right", 1, h_orig.get(), "proper list");
        return head.get();
    });

    v.define_proc("drop-right!", 2, 0, false, [&v](const SCM* a, size_t) -> SCM {
        int64_t k = scm_to_int64(a[1], "drop-right!", 2);
        if (k < 0) v.out_of_range("drop-right!", a[1]);
        if (k == 0) {
            if (is_pair(a[0])) {
                SCM cur = a[0], tort = a[0];
                size_t power = 1, lam = 0;
                while (is_pair(cur)) {
                    cur = cdr(cur);
                    if (++lam == power) { tort = cur; power <<= 1; lam = 0; }
                    else if (cur == tort) v.wrong_type_arg("drop-right!", 1, a[0], "finite list");
                }
            }
            return a[0];
        }
        SCM lag = a[0], lead = a[0], tort = a[0];
        size_t power = 1, lam = 0;
        for (int64_t i = 0; i < k; ++i) {
            if (!is_pair(lead)) v.wrong_type_arg("drop-right!", 1, a[0], "list");
            lead = cdr(lead);
            if (++lam == power) { tort = lead; power <<= 1; lam = 0; }
            else if (lead == tort) v.wrong_type_arg("drop-right!", 1, a[0], "finite list");
        }
        if (!is_pair(lead)) {
            if (!lead.is_null()) v.wrong_type_arg("drop-right!", 1, a[0], "proper list");
            return SCM_EOL;
        }
        tort = lead; power = 1; lam = 0;
        while (is_pair(cdr(lead))) {
            lead = cdr(lead);
            lag = cdr(lag);
            if (++lam == power) { tort = lead; power <<= 1; lam = 0; }
            else if (lead == tort) v.wrong_type_arg("drop-right!", 1, a[0], "finite list");
        }
        if (!cdr(lead).is_null()) v.wrong_type_arg("drop-right!", 1, a[0], "proper list");
        HandleScope hs(v.heap());
        Handle h_lag = hs.create(lag);
        set_cdr(h_lag, SCM_EOL_R);
        return a[0];
    });

    v.define_proc("split-at", 2, 0, false, [&v](const SCM* a, size_t) -> SCM {
        int64_t k = scm_to_int64(a[1], "split-at", 2);
        if (k < 0 || k > (1LL << 24)) v.out_of_range("split-at", a[1]);
        HandleScope hs(v.heap());
        Handle h_orig = hs.create(a[0]);
        Handle h_head = hs.create(SCM_EOL);
        Handle h_tail = hs.create(SCM_EOL);
        Handle h_cur = hs.create(a[0]);
        Handle h_car = hs.create(SCM_EOL);
        Handle h_n = hs.create(SCM_EOL);
        for (int64_t i = 0; i < k; ++i) {
            if (!is_pair(h_cur.get())) v.wrong_type_arg("split-at", 1, h_orig.get(), "list");
            SCM cur_pair = h_cur.get();
            h_car.set(car(cur_pair));
            h_cur.set(cdr(cur_pair));
            h_n.set(v.cons(h_car, SCM_EOL_R));
            if (h_head.get().is_null()) { h_head.set(h_n.get()); h_tail.set(h_n.get()); }
            else { set_cdr(h_tail, h_n); h_tail.set(h_n.get()); }
        }
        return v.make_values(v.list2(h_head, h_cur));
    });

    v.define_proc("split-at!", 2, 0, false, [&v, advance_k_cycle_mod](const SCM* a, size_t) -> SCM {
        int64_t k = scm_to_int64(a[1], "split-at!", 2);
        if (k < 0) v.out_of_range("split-at!", a[1]);
        if (k == 0) return v.make_values(v.list2(SCM_EOL_R, RootedScm::from_rooted(a[0])));
        SCM cur = advance_k_cycle_mod(a[0], k - 1, "split-at!");
        if (!is_pair(cur)) v.wrong_type_arg("split-at!", 1, a[0], "list");
        HandleScope hs(v.heap());
        Handle h_cur = hs.create(cur);
        Handle h_rest = hs.create(cdr(cur));
        set_cdr(h_cur, SCM_EOL_R);
        return v.make_values(v.list2(RootedScm::from_rooted(a[0]), h_rest));
    });

    // Pure leaf validation helpers for Scheme higher-order SRFI-1 implementations
    v.define_proc("%srfi1-check-arity", 4, 1, false, [check_proc_arity](const SCM* a, size_t nargs) -> SCM {
        int arity = static_cast<int>(scm_to_int64(a[1], "%srfi1-check-arity", 2));
        std::string nm_owned = is_string(a[2]) ? as_obj<StringObj>(a[2])->to_std_string() : std::string("srfi-1");
        int pos = static_cast<int>(scm_to_int64(a[3], "%srfi1-check-arity", 4));
        bool use_wna = (nargs >= 5 && a[4].is_true());
        check_proc_arity(a[0], arity, nm_owned.c_str(), pos, use_wna);
        return SCM_UNSPECIFIED;
    });
    v.define_proc("%srfi1-wrong-type-arg", 4, 0, false, [&v](const SCM* a, size_t) -> SCM {
        std::string subr = is_string(a[0]) ? as_obj<StringObj>(a[0])->to_std_string() : std::string("srfi-1");
        int pos = static_cast<int>(scm_to_int64(a[1], "%srfi1-wrong-type-arg", 2));
        std::string exp = is_string(a[3]) ? as_obj<StringObj>(a[3])->to_std_string() : std::string("proper list");
        v.wrong_type_arg(subr.c_str(), pos, a[2], exp.c_str());
    });
    v.define_proc("%srfi1-out-of-range", 2, 0, false, [&v](const SCM* a, size_t) -> SCM {
        std::string subr = is_string(a[0]) ? as_obj<StringObj>(a[0])->to_std_string() : std::string("srfi-1");
        v.out_of_range(subr.c_str(), a[1]);
    });

    // Alist / Copy / Append-reverse / Concatenate / Length+ (pure non-callback list primitives)
    v.define_proc("alist-copy", 1, 0, false, [&v](const SCM* a, size_t) -> SCM {
        if (scm_ilength(a[0]) < 0) v.wrong_type_arg("alist-copy", 1, a[0], "proper list");
        HandleScope hs(v.heap());
        Handle h_orig = hs.create(a[0]);
        Handle head = hs.create(SCM_EOL);
        Handle tail = hs.create(SCM_EOL);
        Handle cur = hs.create(a[0]);
        Handle h_car = hs.create(SCM_EOL);
        Handle h_cdr = hs.create(SCM_EOL);
        Handle h_pair = hs.create(SCM_EOL);
        Handle h_n = hs.create(SCM_EOL);
        while (is_pair(cur)) {
            SCM e = car(cur);
            if (!is_pair(e)) v.wrong_type_arg("alist-copy", 1, h_orig.get(), "association list");
            h_car.set(car(e));
            h_cdr.set(cdr(e));
            h_pair.set(v.cons(h_car, h_cdr));
            h_n.set(v.cons(h_pair, SCM_EOL_R));
            if (head.get().is_null()) { head.set(h_n.get()); tail.set(h_n.get()); }
            else { set_cdr(tail, h_n); tail.set(h_n.get()); }
            cur.set(cdr(cur));
        }
        return head.get();
    });
    v.define_proc("append-reverse", 2, 0, false, [&v](const SCM* a, size_t) -> SCM {
        if (scm_ilength(a[0]) < 0) v.wrong_type_arg("append-reverse", 1, a[0], "proper list");
        HandleScope hs(v.heap());
        Handle cur = hs.create(a[0]);
        Handle res = hs.create(a[1]);
        Handle h_car = hs.create(SCM_EOL);
        while (is_pair(cur)) { h_car.set(car(cur)); res.set(v.cons(h_car, res)); cur.set(cdr(cur)); }
        return res.get();
    });
    v.define_proc("append-reverse!", 2, 0, false, [](const SCM* a, size_t) -> SCM {
        return scm_reverse_x(a[0], a[1], "append-reverse!");
    });
    v.define_proc("concatenate", 1, 0, false, [&v](const SCM* a, size_t) -> SCM {
        if (scm_ilength(a[0]) < 0) v.wrong_type_arg("concatenate", 1, a[0], "proper list");
        ScmRootVec lists(v.heap());
        SCM cur = a[0];
        while (is_pair(cur)) { lists.push_back(car(cur)); cur = cdr(cur); }
        if (lists.empty()) return SCM_EOL;
        HandleScope hs(v.heap());
        Handle h_res = hs.create(lists[lists.size() - 1]);
        for (size_t i = lists.size() - 1; i > 0; --i) {
            h_res.set(scm_append2(lists[i - 1], h_res.get()));
        }
        return h_res.get();
    });
    v.define_proc("concatenate!", 1, 0, false, [&v](const SCM* a, size_t) -> SCM {
        if (scm_ilength(a[0]) < 0) v.wrong_type_arg("concatenate!", 1, a[0], "proper list");
        ScmRootVec lists(v.heap());
        SCM cur = a[0];
        while (is_pair(cur)) { lists.push_back(car(cur)); cur = cdr(cur); }
        return v.scm_append_bang(lists, "concatenate!");
    });
    v.define_proc("length+", 1, 0, false, [&v](const SCM* a, size_t) -> SCM {
        int64_t n = scm_ilength(a[0]);
        return (n < 0) ? SCM_BOOL_F : v.make_integer(n);
    });
    v.define_proc("list-copy", 1, 0, false, [&v](const SCM* a, size_t) -> SCM {
        if (!is_pair(a[0])) return a[0];
        HandleScope hs(v.heap());
        Handle h_orig = hs.create(a[0]);
        Handle h_cur = hs.create(cdr(a[0]));
        Handle h_slow = hs.create(a[0]);
        Handle h_car = hs.create(car(a[0]));
        Handle h_head = hs.create(v.cons(h_car, SCM_EOL_R));
        Handle h_tail = hs.create(h_head.get());
        Handle h_n = hs.create(SCM_EOL);
        size_t step = 0;
        while (is_pair(h_cur.get())) {
            if (++step > 0 && h_cur.get() == h_slow.get()) {
                v.wrong_type_arg("list-copy", 1, h_orig.get(), "finite list");
            }
            if ((step & 1) == 0) h_slow.set(cdr(h_slow.get()));
            SCM cur_pair = h_cur.get();
            h_car.set(car(cur_pair));
            h_cur.set(cdr(cur_pair));
            h_n.set(v.cons(h_car, SCM_EOL_R));
            set_cdr(h_tail, h_n);
            h_tail.set(h_n.get());
        }
        set_cdr(h_tail, h_cur);
        return h_head.get();
    });

    // Blazing-fast C++ leaf subrs for 2-arg SRFI-1 assoc & member (eliminates indirect equal? calls!)
    {
        auto assoc2_raw = [](const SCM* a, size_t) -> SCM {
            SCM key = a[0];
            SCM alist = a[1];
            SCM cur = alist;
            SCM tort = alist;
            size_t power = 1, lam = 0;
            const bool plain_eq = is_subr(vm().subr_equal_p) && as_obj<SubrObj>(vm().subr_equal_p)->generic.is_false();
            if (plain_eq && is_string(key)) {
                auto* kstr = as_obj<StringObj>(key);
                while (is_pair(cur)) {
                    SCM e = car(cur);
                    if (!is_pair(e)) [[unlikely]] vm().wrong_type_arg("assoc", 2, alist, "alist");
                    SCM ek = car(e);
                    if (ek == key || (is_string(ek) && as_obj<StringObj>(ek)->equals(*kstr))) return e;
                    if (is_array(ek)) [[unlikely]] {
                        HandleScope hs(vm().heap());
                        Handle hk = hs.create(key), ha = hs.create(alist), hc = hs.create(cur), ht = hs.create(tort), he = hs.create(e);
                        if (scm_equal(hk.get(), car(he.get()))) return he.get();
                        key = hk.get(); alist = ha.get(); cur = hc.get(); tort = ht.get();
                        kstr = as_obj<StringObj>(key);
                    }
                    cur = cdr(cur);
                    if (++lam == power) { tort = cur; power <<= 1; lam = 0; }
                    else if (cur == tort) [[unlikely]] vm().wrong_type_arg("assoc", 2, alist, "proper list");
                }
            } else if (plain_eq && (is_symbol(key) || key.is_fixnum() || key.is_char() || key.is_bool() || key.is_null())) {
                while (is_pair(cur)) {
                    SCM e = car(cur);
                    if (!is_pair(e)) [[unlikely]] vm().wrong_type_arg("assoc", 2, alist, "alist");
                    if (car(e) == key) return e;
                    cur = cdr(cur);
                    if (++lam == power) { tort = cur; power <<= 1; lam = 0; }
                    else if (cur == tort) [[unlikely]] vm().wrong_type_arg("assoc", 2, alist, "proper list");
                }
            } else {
                HandleScope hs(vm().heap());
                Handle h_key = hs.create(key);
                Handle h_alist = hs.create(alist);
                Handle h_cur = hs.create(alist);
                Handle h_tort = hs.create(alist);
                Handle h_e = hs.create(SCM_BOOL_F);
                while (is_pair(h_cur.get())) {
                    h_e.set(car(h_cur.get()));
                    if (!is_pair(h_e.get())) [[unlikely]] vm().wrong_type_arg("assoc", 2, h_alist.get(), "alist");
                    if (scm_equal(h_key.get(), car(h_e.get()))) return h_e.get();
                    SCM nxt = cdr(h_cur.get());
                    h_cur.set(nxt);
                    if (++lam == power) { h_tort.set(nxt); power <<= 1; lam = 0; }
                    else if (nxt == h_tort.get()) [[unlikely]] vm().wrong_type_arg("assoc", 2, h_alist.get(), "proper list");
                }
                if (!h_cur.get().is_null()) [[unlikely]] vm().wrong_type_arg("assoc", 2, h_alist.get(), "proper list");
                return SCM_BOOL_F;
            }
            if (!cur.is_null()) [[unlikely]] vm().wrong_type_arg("assoc", 2, alist, "proper list");
            return SCM_BOOL_F;
        };
        SCM assoc2_fn = v.define_proc("%srfi1-assoc2", 2, 0, false, assoc2_raw);
        if (is_subr(assoc2_fn)) {
            auto* sb = as_obj<SubrObj>(assoc2_fn);
            sb->raw_fn = assoc2_raw;
            sb->jit_leaf = true;
            sb->jit_leaf_mutates = false;
            sb->jit_leaf_guard = JitLeafGuard::EqualGeneric; // guard equal? generic & SMOB equal_p
        }

        auto member2_raw = [](const SCM* a, size_t) -> SCM {
            SCM key = a[0];
            SCM lst = a[1];
            SCM cur = lst;
            SCM tort = lst;
            size_t power = 1, lam = 0;
            const bool plain_eq = is_subr(vm().subr_equal_p) && as_obj<SubrObj>(vm().subr_equal_p)->generic.is_false();
            if (plain_eq && is_string(key)) {
                auto* kstr = as_obj<StringObj>(key);
                while (is_pair(cur)) {
                    SCM elt = car(cur);
                    if (elt == key || (is_string(elt) && as_obj<StringObj>(elt)->equals(*kstr))) return cur;
                    if (is_array(elt)) [[unlikely]] {
                        HandleScope hs(vm().heap());
                        Handle hk = hs.create(key), hl = hs.create(lst), hc = hs.create(cur), ht = hs.create(tort);
                        if (scm_equal(hk.get(), car(hc.get()))) return hc.get();
                        key = hk.get(); lst = hl.get(); cur = hc.get(); tort = ht.get();
                        kstr = as_obj<StringObj>(key);
                    }
                    cur = cdr(cur);
                    if (++lam == power) { tort = cur; power <<= 1; lam = 0; }
                    else if (cur == tort) [[unlikely]] vm().wrong_type_arg("member", 2, lst, "proper list");
                }
            } else if (plain_eq && (is_symbol(key) || key.is_fixnum() || key.is_char() || key.is_bool() || key.is_null())) {
                while (is_pair(cur)) {
                    if (car(cur) == key) return cur;
                    cur = cdr(cur);
                    if (++lam == power) { tort = cur; power <<= 1; lam = 0; }
                    else if (cur == tort) [[unlikely]] vm().wrong_type_arg("member", 2, lst, "proper list");
                }
            } else {
                HandleScope hs(vm().heap());
                Handle h_key = hs.create(key);
                Handle h_lst = hs.create(lst);
                Handle h_cur = hs.create(lst);
                Handle h_tort = hs.create(lst);
                while (is_pair(h_cur.get())) {
                    if (scm_equal(h_key.get(), car(h_cur.get()))) return h_cur.get();
                    SCM nxt = cdr(h_cur.get());
                    h_cur.set(nxt);
                    if (++lam == power) { h_tort.set(nxt); power <<= 1; lam = 0; }
                    else if (nxt == h_tort.get()) [[unlikely]] vm().wrong_type_arg("member", 2, h_lst.get(), "proper list");
                }
                if (!h_cur.get().is_null()) [[unlikely]] vm().wrong_type_arg("member", 2, h_lst.get(), "proper list");
                return SCM_BOOL_F;
            }
            if (!cur.is_null()) [[unlikely]] vm().wrong_type_arg("member", 2, lst, "proper list");
            return SCM_BOOL_F;
        };
        SCM member2_fn = v.define_proc("%srfi1-member2", 2, 0, false, member2_raw);
        if (is_subr(member2_fn)) {
            auto* sb = as_obj<SubrObj>(member2_fn);
            sb->raw_fn = member2_raw;
            sb->jit_leaf = true;
            sb->jit_leaf_mutates = false;
            sb->jit_leaf_guard = JitLeafGuard::EqualGeneric; // guard equal? generic & SMOB equal_p
        }
    }

    // Mark SRFI-1 C++ leaf subrs so JIT-compiled SRFI-1 HOFs (fold/map/for-each/...) call them natively
    auto mark_srfi1_leaf = [&](const char* name, bool mutates) {
        SCM var = v.lookup(name);
        if (is_variable(var)) {
            SCM val = as_obj<VariableObj>(var)->value;
            if (is_subr(val)) {
                auto* sb = as_obj<SubrObj>(val);
                if (sb->special == SpecialSubr::None) {
                    sb->jit_leaf = true;
                    sb->jit_leaf_mutates = mutates;
                }
            }
        }
    };
    const char* srfi1_pure[] = {
        "xcons", "not-pair?",
        "first", "second", "third", "fourth", "fifth",
        "sixth", "seventh", "eighth", "ninth", "tenth",
        "last", "take-right", "drop-right",
        "%srfi1-check-arity", "%srfi1-wrong-type-arg", "%srfi1-out-of-range",
        "alist-copy", "append-reverse", "concatenate", "length+", "list-copy"
    };
    for (const char* nm : srfi1_pure) mark_srfi1_leaf(nm, false);
    const char* srfi1_mut[] = {
        "take!", "drop-right!", "append-reverse!", "concatenate!"
    };
    for (const char* nm : srfi1_mut) mark_srfi1_leaf(nm, true);

    // Higher-order SRFI-1 primitives implemented in pure call/cc-reentrant Scheme
    // with lexically captured core primitives (immune to user shadowing in root module)
    // and full upfront Guile 1.8.8 contract validation (procedure?, arity, proper lists).
    static const char* SRFI1_HO_SCHEME = R"SCM(
(let ((%car car) (%cdr cdr) (%cons cons) (%null? null?) (%pair? pair?)
      (%procedure? procedure?) (%reverse reverse) (%apply apply) (%length length)
      (%set-cdr! set-cdr!) (%values values) (%equal? equal?) (%eq? eq?)
      (%integer? integer?) (%exact? exact?) (%+ +) (%- -) (%< <) (%<= <=)
      (%scm-error scm-error) (%map-val %map-validate-lists))

  (define (%chk-proc p subr pos)
    (if (not (%procedure? p))
        (%srfi1-wrong-type-arg subr pos p "procedure")))

  (define (%chk-opt1 rest subr fn)
    (if (and (%pair? rest) (not (%null? (%cdr rest))))
        (%scm-error 'wrong-number-of-args subr "Wrong number of arguments to ~A" (list fn) #f)))

  (define (%chk-proper lst subr pos)
    (let lp ((cur lst) (tort lst) (power 1) (lam 0))
      (cond ((%null? cur) #t)
            ((not (%pair? cur)) (%srfi1-wrong-type-arg subr pos lst "proper list"))
            (else
             (let ((nxt (%cdr cur)) (nlam (%+ lam 1)))
               (if (%eq? nlam power)
                   (lp nxt nxt (%+ power power) 0)
                   (if (%eq? nxt tort)
                       (%srfi1-wrong-type-arg subr pos lst "proper list")
                       (lp nxt tort power nlam))))))))

  (define (%make-cyc-flags ls)
    (let lp ((xs ls) (acc '()))
      (if (%null? xs) acc (lp (%cdr xs) (%cons #f acc)))))

  (define (%brent-update-cycs ls tls cycs)
    (let lp ((xs ls) (ts tls) (cs cycs) (rev '()) (all-cyc #t))
      (if (%null? xs)
          (%cons (%reverse rev) all-cyc)
          (let ((nc (or (%car cs) (and (%pair? (%car xs)) (%eq? (%car xs) (%car ts))))))
            (lp (%cdr xs) (%cdr ts) (%cdr cs) (%cons nc rev) (and all-cyc nc))))))

  (define (fold kons knil clist1 . rest)
    (if (%null? rest)
        (begin
          (%srfi1-check-arity kons 2 "fold" 1)
          (let lp ((acc knil) (ls clist1) (tort clist1) (power 1) (lam 0))
            (cond ((%null? ls) acc)
                  ((%pair? ls)
                   (let ((elt (%car ls)) (nxt (%cdr ls)) (nlam (%+ lam 1)))
                     (let ((nacc (kons elt acc)))
                       (if (%eq? nlam power)
                           (lp nacc nxt nxt (%+ power power) 0)
                           (if (%eq? nxt tort)
                               (%srfi1-wrong-type-arg "fold" 3 clist1 "proper list")
                               (lp nacc nxt tort power nlam))))))
                  (else (%srfi1-wrong-type-arg "fold" 3 ls "proper list")))))
        (if (%null? (%cdr rest))
            (begin
              (%srfi1-check-arity kons 3 "fold" 1 #t)
              (let ((b0 (%car rest)))
                (let lp ((acc knil) (a clist1) (b b0) (ta clist1) (tb b0) (ca #f) (cb #f) (power 1) (lam 0))
                  (cond ((%null? a)
                         (cond ((or (%null? b) (%pair? b)) acc)
                               (else (%srfi1-wrong-type-arg "fold" 4 b "proper list"))))
                        ((%pair? a)
                         (cond ((%null? b) acc)
                               ((%pair? b)
                                (let ((ea (%car a)) (na (%cdr a)) (eb (%car b)) (nb (%cdr b)) (nlam (%+ lam 1)))
                                  (let ((nacc (kons ea eb acc)))
                                    (if (%eq? nlam power)
                                        (lp nacc na nb na nb #f #f (%+ power power) 0)
                                        (let ((nca (or ca (%eq? na ta))) (ncb (or cb (%eq? nb tb))))
                                          (if (and nca ncb)
                                              (%srfi1-wrong-type-arg "fold" 3 clist1 "proper list")
                                              (lp nacc na nb ta tb nca ncb power nlam)))))))
                               (else (%srfi1-wrong-type-arg "fold" 4 b "proper list"))))
                        (else (%srfi1-wrong-type-arg "fold" 3 a "proper list"))))))
            (begin
              (%srfi1-check-arity kons (%+ 2 (%length rest)) "fold" 1 #t)
              (let* ((init-ls (%cons clist1 rest))
                     (init-cycs (let mk ((x init-ls) (a '())) (if (%null? x) a (mk (%cdr x) (%cons #f a))))))
                (let lp ((acc knil) (ls init-ls) (tls init-ls) (cycs init-cycs) (power 1) (lam 0))
                  (let chk ((cur ls) (pos 3) (done #f) (cars '()) (cdrs '()))
                    (if (%null? cur)
                        (if done
                            acc
                            (let ((next-ls (%reverse cdrs))
                                  (nacc (%apply kons (%reverse (%cons acc cars))))
                                  (nlam (%+ lam 1)))
                              (if (%eq? nlam power)
                                  (lp nacc next-ls next-ls init-cycs (%+ power power) 0)
                                  (let upd ((xs next-ls) (ys tls) (cs cycs) (all #t) (out '()))
                                    (if (%null? xs)
                                        (if all
                                            (%srfi1-wrong-type-arg "fold" 3 clist1 "proper list")
                                            (lp nacc next-ls tls (%reverse out) power nlam))
                                        (let ((hit (or (%car cs) (%eq? (%car xs) (%car ys)))))
                                          (upd (%cdr xs) (%cdr ys) (%cdr cs) (and all hit) (%cons hit out))))))))
                        (let ((l (%car cur)))
                          (cond ((%null? l) (chk (%cdr cur) (%+ pos 1) #t cars cdrs))
                                ((%pair? l) (chk (%cdr cur) (%+ pos 1) done (%cons (%car l) cars) (%cons (%cdr l) cdrs)))
                                (else (%srfi1-wrong-type-arg "fold" pos l "proper list"))))))))))))

  (define (reduce f ridentity lst)
    (%srfi1-check-arity f 2 "reduce" 1)
    (cond ((%null? lst) ridentity)
          ((%pair? lst)
           (let lp ((acc (%car lst)) (cur (%cdr lst)) (tort lst) (power 1) (lam 0))
             (cond ((%null? cur) acc)
                   ((%pair? cur)
                    (let ((elt (%car cur)) (nxt (%cdr cur)) (nlam (%+ lam 1)))
                      (let ((nacc (f elt acc)))
                        (if (%eq? nlam power)
                            (lp nacc nxt nxt (%+ power power) 0)
                            (if (%eq? nxt tort)
                                (%srfi1-wrong-type-arg "reduce" 3 lst "proper list")
                                (lp nacc nxt tort power nlam))))))
                   (else (%srfi1-wrong-type-arg "reduce" 3 lst "proper list")))))
          (else (%srfi1-wrong-type-arg "reduce" 3 lst "proper list"))))

  (define (reduce-right f ridentity lst)
    (%srfi1-check-arity f 2 "reduce-right" 1)
    (%chk-proper lst "reduce-right" 3)
    (cond ((%null? lst) ridentity)
          ((%pair? lst)
           (let rec ((cur lst))
             (let ((elt (%car cur)) (tail (%cdr cur)))
               (cond ((%null? tail) elt)
                     ((%pair? tail) (f elt (rec tail)))
                     (else (%srfi1-wrong-type-arg "reduce-right" 3 lst "proper list"))))))
          (else (%srfi1-wrong-type-arg "reduce-right" 3 lst "proper list"))))

  (define (filter-map proc clist1 . rest)
    (%srfi1-check-arity proc (%+ 1 (%length rest)) "filter-map" 1)
    (if (%null? rest)
        (let lp ((ls clist1) (tort clist1) (power 1) (lam 0) (acc '()))
          (cond ((%null? ls) (%reverse acc))
                ((%pair? ls)
                 (let ((elt (%car ls)) (nxt (%cdr ls)) (nlam (%+ lam 1)))
                   (let ((r (proc elt)))
                     (let ((nacc (if r (%cons r acc) acc)))
                       (if (%eq? nlam power)
                           (lp nxt nxt (%+ power power) 0 nacc)
                           (if (%eq? nxt tort)
                               (%srfi1-wrong-type-arg "filter-map" 2 clist1 "proper list")
                               (lp nxt tort power nlam nacc)))))))
                (else (%srfi1-wrong-type-arg "filter-map" 2 ls "proper list"))))
        (let* ((init-ls (%cons clist1 rest))
               (init-cycs (let mk ((x init-ls) (a '())) (if (%null? x) a (mk (%cdr x) (%cons #f a))))))
          (let lp ((ls init-ls) (tls init-ls) (cycs init-cycs) (power 1) (lam 0) (acc '()))
            (let chk ((cur ls) (pos 2) (done #f) (cars '()) (cdrs '()))
              (if (%null? cur)
                  (if done
                      (%reverse acc)
                      (let ((next-ls (%reverse cdrs))
                            (r (%apply proc (%reverse cars)))
                            (nlam (%+ lam 1)))
                        (let ((nacc (if r (%cons r acc) acc)))
                          (if (%eq? nlam power)
                              (lp next-ls next-ls init-cycs (%+ power power) 0 nacc)
                              (let upd ((xs next-ls) (ys tls) (cs cycs) (all #t) (out '()))
                                (if (%null? xs)
                                    (if all
                                        (%srfi1-wrong-type-arg "filter-map" 2 clist1 "proper list")
                                        (lp next-ls tls (%reverse out) power nlam nacc))
                                    (let ((hit (or (%car cs) (%eq? (%car xs) (%car ys)))))
                                      (upd (%cdr xs) (%cdr ys) (%cdr cs) (and all hit) (%cons hit out)))))))))
                  (let ((l (%car cur)))
                    (cond ((%null? l) (chk (%cdr cur) (%+ pos 1) #t cars cdrs))
                          ((%pair? l) (chk (%cdr cur) (%+ pos 1) done (%cons (%car l) cars) (%cons (%cdr l) cdrs)))
                          (else (%srfi1-wrong-type-arg "filter-map" pos l "proper list"))))))))))

  (define (find pred lst)
    (%srfi1-check-arity pred 1 "find" 1)
    (let lp ((cur lst) (tort lst) (power 1) (lam 0))
      (cond ((%null? cur) #f)
            ((%pair? cur)
             (let ((elt (%car cur)))
               (if (pred elt)
                   elt
                   (let ((nxt (%cdr cur)) (nlam (%+ lam 1)))
                     (if (%eq? nlam power)
                         (lp nxt nxt (%+ power power) 0)
                         (if (%eq? nxt tort)
                             (%srfi1-wrong-type-arg "find" 2 lst "proper list")
                             (lp nxt tort power nlam)))))))
            (else (%srfi1-wrong-type-arg "find" 2 lst "proper list")))))

  (define (find-tail pred lst)
    (%srfi1-check-arity pred 1 "find-tail" 1)
    (let lp ((cur lst) (tort lst) (power 1) (lam 0))
      (cond ((%null? cur) #f)
            ((%pair? cur)
             (let ((elt (%car cur)))
               (if (pred elt)
                   cur
                   (let ((nxt (%cdr cur)) (nlam (%+ lam 1)))
                     (if (%eq? nlam power)
                         (lp nxt nxt (%+ power power) 0)
                         (if (%eq? nxt tort)
                             (%srfi1-wrong-type-arg "find-tail" 2 lst "proper list")
                             (lp nxt tort power nlam)))))))
            (else (%srfi1-wrong-type-arg "find-tail" 2 lst "proper list")))))

  (define (take-while pred lst)
    (%srfi1-check-arity pred 1 "take-while" 1)
    (let lp ((cur lst) (tort lst) (power 1) (lam 0) (acc '()))
      (cond ((%null? cur) (%reverse acc))
            ((%pair? cur)
             (let ((elt (%car cur)))
               (if (pred elt)
                   (let ((nxt (%cdr cur)) (nlam (%+ lam 1)))
                     (if (%eq? nlam power)
                         (lp nxt nxt (%+ power power) 0 (%cons elt acc))
                         (if (%eq? nxt tort)
                             (%srfi1-wrong-type-arg "take-while" 2 lst "proper list")
                             (lp nxt tort power nlam (%cons elt acc)))))
                   (%reverse acc))))
            (else (%srfi1-wrong-type-arg "take-while" 2 lst "proper list")))))

  (define (take-while! pred lst)
    (%srfi1-check-arity pred 1 "take-while!" 1)
    (let lp ((cur lst) (tort lst) (power 1) (lam 0) (prev '()))
      (cond ((%null? cur) (if (%null? prev) '() lst))
            ((%pair? cur)
             (let ((elt (%car cur)))
               (if (pred elt)
                   (let ((nxt (%cdr cur)) (nlam (%+ lam 1)))
                     (if (%eq? nlam power)
                         (lp nxt nxt (%+ power power) 0 cur)
                         (if (%eq? nxt tort)
                             (%srfi1-wrong-type-arg "take-while!" 2 lst "proper list")
                             (lp nxt tort power nlam cur))))
                   (if (%null? prev) '() (begin (%set-cdr! prev '()) lst)))))
            (else (%srfi1-wrong-type-arg "take-while!" 2 lst "proper list")))))

  (define (drop-while pred lst)
    (%srfi1-check-arity pred 1 "drop-while" 1)
    (let lp ((cur lst) (tort lst) (power 1) (lam 0))
      (cond ((%null? cur) '())
            ((%pair? cur)
             (let ((elt (%car cur)))
               (if (pred elt)
                   (let ((nxt (%cdr cur)) (nlam (%+ lam 1)))
                     (if (%eq? nlam power)
                         (lp nxt nxt (%+ power power) 0)
                         (if (%eq? nxt tort)
                             (%srfi1-wrong-type-arg "drop-while" 2 lst "proper list")
                             (lp nxt tort power nlam))))
                   cur)))
            (else (%srfi1-wrong-type-arg "drop-while" 2 lst "proper list")))))

  (define (span pred lst)
    (%srfi1-check-arity pred 1 "span" 1)
    (let lp ((cur lst) (tort lst) (power 1) (lam 0) (acc '()))
      (cond ((%null? cur) (%values (%reverse acc) '()))
            ((%pair? cur)
             (let ((elt (%car cur)))
               (if (pred elt)
                   (let ((nxt (%cdr cur)) (nlam (%+ lam 1)))
                     (if (%eq? nlam power)
                         (lp nxt nxt (%+ power power) 0 (%cons elt acc))
                         (if (%eq? nxt tort)
                             (%srfi1-wrong-type-arg "span" 2 lst "proper list")
                             (lp nxt tort power nlam (%cons elt acc)))))
                   (%values (%reverse acc) cur))))
            (else (%srfi1-wrong-type-arg "span" 2 lst "proper list")))))

  (define (span! pred lst)
    (%srfi1-check-arity pred 1 "span!" 1)
    (let lp ((cur lst) (tort lst) (power 1) (lam 0) (prev '()))
      (cond ((%null? cur) (if (%null? prev) (%values '() lst) (%values lst '())))
            ((%pair? cur)
             (let ((elt (%car cur)))
               (if (pred elt)
                   (let ((nxt (%cdr cur)) (nlam (%+ lam 1)))
                     (if (%eq? nlam power)
                         (lp nxt nxt (%+ power power) 0 cur)
                         (if (%eq? nxt tort)
                             (%srfi1-wrong-type-arg "span!" 2 lst "proper list")
                             (lp nxt tort power nlam cur))))
                   (if (%null? prev)
                       (%values '() lst)
                       (begin (%set-cdr! prev '()) (%values lst cur))))))
            (else (%srfi1-wrong-type-arg "span!" 2 lst "proper list")))))

  (define (break pred lst)
    (%srfi1-check-arity pred 1 "break" 1)
    (let lp ((cur lst) (tort lst) (power 1) (lam 0) (acc '()))
      (cond ((%null? cur) (%values (%reverse acc) '()))
            ((%pair? cur)
             (let ((elt (%car cur)))
               (if (pred elt)
                   (%values (%reverse acc) cur)
                   (let ((nxt (%cdr cur)) (nlam (%+ lam 1)))
                     (if (%eq? nlam power)
                         (lp nxt nxt (%+ power power) 0 (%cons elt acc))
                         (if (%eq? nxt tort)
                             (%srfi1-wrong-type-arg "break" 2 lst "proper list")
                             (lp nxt tort power nlam (%cons elt acc))))))))
            (else (%srfi1-wrong-type-arg "break" 2 lst "proper list")))))

  (define (break! pred lst)
    (%srfi1-check-arity pred 1 "break!" 1)
    (let lp ((cur lst) (tort lst) (power 1) (lam 0) (prev '()))
      (cond ((%null? cur) (if (%null? prev) (%values '() lst) (%values lst '())))
            ((%pair? cur)
             (let ((elt (%car cur)))
               (if (pred elt)
                   (if (%null? prev)
                       (%values '() lst)
                       (begin (%set-cdr! prev '()) (%values lst cur)))
                   (let ((nxt (%cdr cur)) (nlam (%+ lam 1)))
                     (if (%eq? nlam power)
                         (lp nxt nxt (%+ power power) 0 cur)
                         (if (%eq? nxt tort)
                             (%srfi1-wrong-type-arg "break!" 2 lst "proper list")
                             (lp nxt tort power nlam cur)))))))
            (else (%srfi1-wrong-type-arg "break!" 2 lst "proper list")))))

  (define (list-index pred clist1 . rest)
    (let ((n (%+ 1 (%length rest))))
      (if (%<= n 2)
          (%srfi1-check-arity pred n "list-index" 1)
          (%chk-proc pred "list-index" 1))
      (if (%null? rest)
          (let lp ((ls clist1) (tort clist1) (power 1) (lam 0) (idx 0))
            (cond ((%null? ls) #f)
                  ((%pair? ls)
                   (let ((elt (%car ls)) (nxt (%cdr ls)) (nlam (%+ lam 1)))
                     (if (pred elt)
                         idx
                         (if (%eq? nlam power)
                             (lp nxt nxt (%+ power power) 0 (%+ idx 1))
                             (if (%eq? nxt tort)
                                 (%srfi1-wrong-type-arg "list-index" 2 clist1 "proper list")
                                 (lp nxt tort power nlam (%+ idx 1)))))))
                  (else (%srfi1-wrong-type-arg "list-index" 2 ls "proper list"))))
          (let* ((init-ls (%cons clist1 rest))
                 (init-cycs (let mk ((x init-ls) (a '())) (if (%null? x) a (mk (%cdr x) (%cons #f a))))))
            (let lp ((ls init-ls) (tls init-ls) (cycs init-cycs) (power 1) (lam 0) (idx 0))
              (let chk ((cur ls) (pos 2) (done #f) (cars '()) (cdrs '()))
                (if (%null? cur)
                    (if done
                        #f
                        (if (%apply pred (%reverse cars))
                            idx
                            (let ((next-ls (%reverse cdrs)) (nlam (%+ lam 1)))
                              (if (%eq? nlam power)
                                  (lp next-ls next-ls init-cycs (%+ power power) 0 (%+ idx 1))
                                  (let upd ((xs next-ls) (ys tls) (cs cycs) (all #t) (out '()))
                                    (if (%null? xs)
                                        (if all
                                            (%srfi1-wrong-type-arg "list-index" 2 clist1 "proper list")
                                            (lp next-ls tls (%reverse out) power nlam (%+ idx 1)))
                                        (let ((hit (or (%car cs) (%eq? (%car xs) (%car ys)))))
                                          (upd (%cdr xs) (%cdr ys) (%cdr cs) (and all hit) (%cons hit out)))))))))
                    (let ((l (%car cur)))
                      (cond ((%null? l) (chk (%cdr cur) (%+ pos 1) #t cars cdrs))
                            ((%pair? l) (chk (%cdr cur) (%+ pos 1) done (%cons (%car l) cars) (%cons (%cdr l) cdrs)))
                            (else (%srfi1-wrong-type-arg "list-index" pos l "proper list")))))))))))

  (define (count pred clist1 . rest)
    (let ((n (%+ 1 (%length rest))))
      (if (%<= n 2)
          (%srfi1-check-arity pred n "count" 1)
          (%chk-proc pred "count" 1))
      (if (%null? rest)
          (let lp ((ls clist1) (tort clist1) (power 1) (lam 0) (cnt 0))
            (cond ((%null? ls) cnt)
                  ((%pair? ls)
                   (let ((elt (%car ls)) (nxt (%cdr ls)) (nlam (%+ lam 1)))
                     (let ((ncnt (if (pred elt) (%+ cnt 1) cnt)))
                       (if (%eq? nlam power)
                           (lp nxt nxt (%+ power power) 0 ncnt)
                           (if (%eq? nxt tort)
                               (%srfi1-wrong-type-arg "count" 2 clist1 "proper list")
                               (lp nxt tort power nlam ncnt))))))
                  (else (%srfi1-wrong-type-arg "count" 2 ls "proper list"))))
          (let* ((init-ls (%cons clist1 rest))
                 (init-cycs (let mk ((x init-ls) (a '())) (if (%null? x) a (mk (%cdr x) (%cons #f a))))))
            (let lp ((ls init-ls) (tls init-ls) (cycs init-cycs) (power 1) (lam 0) (cnt 0))
              (let chk ((cur ls) (pos 2) (done #f) (cars '()) (cdrs '()))
                (if (%null? cur)
                    (if done
                        cnt
                        (let ((next-ls (%reverse cdrs))
                              (ncnt (if (%apply pred (%reverse cars)) (%+ cnt 1) cnt))
                              (nlam (%+ lam 1)))
                          (if (%eq? nlam power)
                              (lp next-ls next-ls init-cycs (%+ power power) 0 ncnt)
                              (let upd ((xs next-ls) (ys tls) (cs cycs) (all #t) (out '()))
                                (if (%null? xs)
                                    (if all
                                        (%srfi1-wrong-type-arg "count" 2 clist1 "proper list")
                                        (lp next-ls tls (%reverse out) power nlam ncnt))
                                    (let ((hit (or (%car cs) (%eq? (%car xs) (%car ys)))))
                                      (upd (%cdr xs) (%cdr ys) (%cdr cs) (and all hit) (%cons hit out))))))))
                    (let ((l (%car cur)))
                      (cond ((%null? l) (chk (%cdr cur) (%+ pos 1) #t cars cdrs))
                            ((%pair? l) (chk (%cdr cur) (%+ pos 1) done (%cons (%car l) cars) (%cons (%cdr l) cdrs)))
                            (else (%srfi1-wrong-type-arg "count" pos l "proper list")))))))))))

  (define (delete x lst . rest)
    (%chk-opt1 rest "delete" delete)
    (let ((eq (if (%null? rest) %equal? (%car rest))))
      (%srfi1-check-arity eq 2 "delete" 3)
      (let lp ((cur lst) (tort lst) (power 1) (lam 0) (acc '()))
        (cond ((%null? cur) (%reverse acc))
              ((%pair? cur)
               (let ((elt (%car cur)) (nxt (%cdr cur)) (nlam (%+ lam 1)))
                 (let ((nacc (if (eq x elt) acc (%cons elt acc))))
                   (if (%eq? nlam power)
                       (lp nxt nxt (%+ power power) 0 nacc)
                       (if (%eq? nxt tort)
                           (%srfi1-wrong-type-arg "delete" 2 lst "proper list")
                           (lp nxt tort power nlam nacc))))))
              (else (%srfi1-wrong-type-arg "delete" 2 lst "proper list"))))))

  (define (delete! x lst . rest)
    (%chk-opt1 rest "delete!" delete!)
    (let ((eq (if (%null? rest) %equal? (%car rest))))
      (%srfi1-check-arity eq 2 "delete!" 3)
      (%chk-proper lst "delete!" 2)
      (let lp ((cur lst) (tort lst) (power 1) (lam 0) (head '()) (prev '()))
        (cond ((%null? cur) head)
              ((%pair? cur)
               (let ((elt (%car cur)) (nxt (%cdr cur)) (nlam (%+ lam 1)))
                 (let ((drop? (eq x elt)))
                   (if drop?
                       (begin
                         (if (not (%null? prev)) (%set-cdr! prev nxt))
                         (if (%eq? nlam power)
                             (lp nxt nxt (%+ power power) 0 head prev)
                             (if (%eq? nxt tort)
                                 (%srfi1-wrong-type-arg "delete!" 2 lst "proper list")
                                 (lp nxt tort power nlam head prev))))
                       (let ((nh (if (%null? head) cur head)))
                         (if (%eq? nlam power)
                             (lp nxt nxt (%+ power power) 0 nh cur)
                             (if (%eq? nxt tort)
                                 (%srfi1-wrong-type-arg "delete!" 2 lst "proper list")
                                 (lp nxt tort power nlam nh cur))))))))
              (else (%srfi1-wrong-type-arg "delete!" 2 lst "proper list"))))))

  (define (%delete-dup-impl lst rest subr proc)
    (%chk-opt1 rest subr proc)
    (let ((eq (if (%null? rest) %equal? (%car rest))))
      (%srfi1-check-arity eq 2 subr 2)
      (%chk-proper lst subr 1)
      (let lp ((rem lst) (acc '()))
        (if (%null? rem)
            (%reverse acc)
            (let ((x (%car rem)) (tail (%cdr rem)))
              (let filt ((cur tail) (tort tail) (power 1) (lam 0) (next-rem '()))
                (cond ((%null? cur) (lp (%reverse next-rem) (%cons x acc)))
                      ((%pair? cur)
                       (let ((y (%car cur)) (nxt (%cdr cur)) (nlam (%+ lam 1)))
                         (let ((nr (if (eq x y) next-rem (%cons y next-rem))))
                           (if (%eq? nlam power)
                               (filt nxt nxt (%+ power power) 0 nr)
                               (if (%eq? nxt tort)
                                   (%srfi1-wrong-type-arg subr 1 lst "proper list")
                                   (filt nxt tort power nlam nr))))))
                      (else (%srfi1-wrong-type-arg subr 1 lst "proper list")))))))))

  (define (delete-duplicates lst . rest)
    (%delete-dup-impl lst rest "delete-duplicates" delete-duplicates))

  (define (delete-duplicates! lst . rest)
    (%delete-dup-impl lst rest "delete-duplicates!" delete-duplicates!))

  (define (remove pred lst)
    (%srfi1-check-arity pred 1 "remove" 1)
    (let lp ((cur lst) (tort lst) (power 1) (lam 0) (acc '()))
      (cond ((%null? cur) (%reverse acc))
            ((%pair? cur)
             (let ((elt (%car cur)) (nxt (%cdr cur)) (nlam (%+ lam 1)))
               (let ((nacc (if (pred elt) acc (%cons elt acc))))
                 (if (%eq? nlam power)
                     (lp nxt nxt (%+ power power) 0 nacc)
                     (if (%eq? nxt tort)
                         (%srfi1-wrong-type-arg "remove" 2 lst "proper list")
                         (lp nxt tort power nlam nacc))))))
            (else (%srfi1-wrong-type-arg "remove" 2 lst "proper list")))))

  (define (remove! pred lst)
    (%srfi1-check-arity pred 1 "remove!" 1)
    (%chk-proper lst "remove!" 2)
    (let lp ((cur lst) (tort lst) (power 1) (lam 0) (head '()) (prev '()))
      (cond ((%null? cur) head)
            ((%pair? cur)
             (let ((elt (%car cur)) (nxt (%cdr cur)) (nlam (%+ lam 1)))
               (if (pred elt)
                   (begin
                     (if (not (%null? prev)) (%set-cdr! prev nxt))
                     (if (%eq? nlam power)
                         (lp nxt nxt (%+ power power) 0 head prev)
                         (if (%eq? nxt tort)
                             (%srfi1-wrong-type-arg "remove!" 2 lst "proper list")
                             (lp nxt tort power nlam head prev))))
                   (let ((nh (if (%null? head) cur head)))
                     (if (%eq? nlam power)
                         (lp nxt nxt (%+ power power) 0 nh cur)
                         (if (%eq? nxt tort)
                             (%srfi1-wrong-type-arg "remove!" 2 lst "proper list")
                             (lp nxt tort power nlam nh cur)))))))
            (else (%srfi1-wrong-type-arg "remove!" 2 lst "proper list")))))

  (define (partition pred lst)
    (%srfi1-check-arity pred 1 "partition" 1)
    (let lp ((cur lst) (tort lst) (power 1) (lam 0) (in '()) (out '()))
      (cond ((%null? cur) (%values (%reverse in) (%reverse out)))
            ((%pair? cur)
             (let ((elt (%car cur)) (nxt (%cdr cur)) (nlam (%+ lam 1)))
               (let ((keep? (pred elt)))
                 (let ((ni (if keep? (%cons elt in) in))
                       (no (if keep? out (%cons elt out))))
                   (if (%eq? nlam power)
                       (lp nxt nxt (%+ power power) 0 ni no)
                       (if (%eq? nxt tort)
                           (%srfi1-wrong-type-arg "partition" 2 lst "proper list")
                           (lp nxt tort power nlam ni no)))))))
            (else (%srfi1-wrong-type-arg "partition" 2 lst "proper list")))))

  (define (partition! pred lst)
    (%srfi1-check-arity pred 1 "partition!" 1)
    (let lp ((cur lst) (tort lst) (power 1) (lam 0) (in '()) (out '()))
      (cond ((%null? cur) (%values (%reverse in) (%reverse out)))
            ((%pair? cur)
             (let ((elt (%car cur)) (nxt (%cdr cur)) (nlam (%+ lam 1)))
               (let ((keep? (pred elt)))
                 (let ((ni (if keep? (%cons elt in) in))
                       (no (if keep? out (%cons elt out))))
                   (if (%eq? nlam power)
                       (lp nxt nxt (%+ power power) 0 ni no)
                       (if (%eq? nxt tort)
                           (%srfi1-wrong-type-arg "partition!" 2 lst "proper list")
                           (lp nxt tort power nlam ni no)))))))
            (else (%srfi1-wrong-type-arg "partition!" 2 lst "proper list")))))

  (define (list-tabulate n init-proc)
    (if (or (not (%integer? n)) (not (%exact? n)))
        (%srfi1-wrong-type-arg "list-tabulate" 1 n "exact integer"))
    (if (or (%< n 0) (%< 16777216 n)) (%srfi1-out-of-range "list-tabulate" n))
    (%srfi1-check-arity init-proc 1 "list-tabulate" 2)
    (let lp ((i (%- n 1)) (res '()))
      (if (%< i 0) res (lp (%- i 1) (%cons (init-proc i) res)))))

  (define (lset-adjoin = lst . elts)
    (%srfi1-check-arity = 2 "lset-adjoin" 1)
    (%chk-proper lst "lset-adjoin" 2)
    (let lp ((es elts) (acc lst))
      (if (%null? es)
          acc
          (let ((x (%car es)))
            (let mem? ((c acc) (tort acc) (power 1) (lam 0))
              (cond ((%null? c) (lp (%cdr es) (%cons x acc)))
                    ((%pair? c)
                     (if (= (%car c) x)
                         (lp (%cdr es) acc)
                         (let ((nxt (%cdr c)) (nlam (%+ lam 1)))
                           (if (%eq? nlam power)
                               (mem? nxt nxt (%+ power power) 0)
                               (if (%eq? nxt tort)
                                   (%srfi1-wrong-type-arg "lset-adjoin" 2 lst "proper list")
                                   (mem? nxt tort power nlam))))))
                    (else (%srfi1-wrong-type-arg "lset-adjoin" 2 lst "proper list"))))))))

  (define (lset-difference! = lst1 . rest)
    (%srfi1-check-arity = 2 "lset-difference!" 1)
    (%chk-proper lst1 "lset-difference!" 2)
    (let chk-rs ((rs rest) (pos 3))
      (if (%pair? rs)
          (begin (%chk-proper (%car rs) "lset-difference!" pos)
                 (chk-rs (%cdr rs) (%+ pos 1)))))
    (if (%null? rest)
        lst1
        (let lp ((cur lst1) (tort lst1) (power 1) (lam 0) (acc '()))
          (cond ((%null? cur) (%reverse acc))
                ((%pair? cur)
                 (let ((x (%car cur)) (nxt (%cdr cur)) (nlam (%+ lam 1)))
                   (let ((nacc
                          (let in-any? ((rs rest) (rpos 3))
                            (cond ((%null? rs) (%cons x acc))
                                  ((let ((r0 (%car rs)))
                                     (let in-one? ((l r0) (lt r0) (lpw 1) (ll 0))
                                       (cond ((%null? l) #f)
                                             ((%pair? l)
                                              (let ((e (%car l)) (ln (%cdr l)) (nll (%+ ll 1)))
                                                (if (= x e)
                                                    #t
                                                    (if (%eq? nll lpw)
                                                        (in-one? ln ln (%+ lpw lpw) 0)
                                                        (if (%eq? ln lt)
                                                            (%srfi1-wrong-type-arg "lset-difference!" rpos r0 "proper list")
                                                            (in-one? ln lt lpw nll))))))
                                             (else (%srfi1-wrong-type-arg "lset-difference!" rpos r0 "proper list")))))
                                   acc)
                                  (else (in-any? (%cdr rs) (%+ rpos 1)))))))
                     (if (%eq? nlam power)
                         (lp nxt nxt (%+ power power) 0 nacc)
                         (if (%eq? nxt tort)
                             (%srfi1-wrong-type-arg "lset-difference!" 2 lst1 "proper list")
                             (lp nxt tort power nlam nacc))))))
                (else (%srfi1-wrong-type-arg "lset-difference!" 2 lst1 "proper list"))))))

  (define (member x lst . rest)
    (if (%null? rest)
        (%srfi1-member2 x lst)
        (begin
          (%chk-opt1 rest "member" member)
          (let ((eq (%car rest)))
            (%srfi1-check-arity eq 2 "member" 3)
            (let lp ((cur lst) (tort lst) (power 1) (lam 0))
              (cond ((%null? cur) #f)
                    ((%pair? cur)
                     (let ((elt (%car cur)) (nxt (%cdr cur)) (nlam (%+ lam 1)))
                       (if (eq x elt)
                           cur
                           (if (%eq? nlam power)
                               (lp nxt nxt (%+ power power) 0)
                               (if (%eq? nxt tort)
                                   (%srfi1-wrong-type-arg "member" 2 lst "proper list")
                                   (lp nxt tort power nlam))))))
                    (else (%srfi1-wrong-type-arg "member" 2 lst "proper list"))))))))

  (define (assoc key alist . rest)
    (if (%null? rest)
        (%srfi1-assoc2 key alist)
        (begin
          (%chk-opt1 rest "assoc" assoc)
          (let ((eq (%car rest)))
            (%srfi1-check-arity eq 2 "assoc" 3)
            (let lp ((cur alist) (tort alist) (power 1) (lam 0))
              (cond ((%null? cur) #f)
                    ((%pair? cur)
                     (let ((e (%car cur)) (nxt (%cdr cur)) (nlam (%+ lam 1)))
                       (if (not (%pair? e)) (%srfi1-wrong-type-arg "assoc" 2 alist "alist"))
                       (if (eq key (%car e))
                           e
                           (if (%eq? nlam power)
                               (lp nxt nxt (%+ power power) 0)
                               (if (%eq? nxt tort)
                                   (%srfi1-wrong-type-arg "assoc" 2 alist "proper list")
                                   (lp nxt tort power nlam))))))
                    (else (%srfi1-wrong-type-arg "assoc" 2 alist "proper list"))))))))

  (define (%srfi1-map-impl proc lst rest subr)
    (%map-val proc (%cons lst rest) #t subr)
    (if (%null? rest)
        (let lp ((cur lst) (tort lst) (power 1) (lam 0) (acc '()))
          (cond ((%null? cur) (%reverse acc))
                ((%pair? cur)
                 (let ((elt (%car cur)) (nxt (%cdr cur)) (nlam (%+ lam 1)))
                   (let ((nacc (%cons (proc elt) acc)))
                     (if (%eq? nlam power)
                         (lp nxt nxt (%+ power power) 0 nacc)
                         (if (%eq? nxt tort)
                             (%srfi1-wrong-type-arg subr 2 lst "proper list")
                             (lp nxt tort power nlam nacc))))))
                (else (%srfi1-wrong-type-arg subr 2 cur "list"))))
        (if (%null? (%cdr rest))
            (let ((b0 (%car rest)))
              (let lp ((a lst) (b b0) (ta lst) (tb b0) (ca #f) (cb #f) (power 1) (lam 0) (acc '()))
                (cond ((%null? a)
                       (cond ((or (%null? b) (%pair? b)) (%reverse acc))
                             (else (%srfi1-wrong-type-arg subr 2 b "list"))))
                      ((%pair? a)
                       (cond ((%null? b) (%reverse acc))
                             ((%pair? b)
                              (let ((ea (%car a)) (na (%cdr a)) (eb (%car b)) (nb (%cdr b)) (nlam (%+ lam 1)))
                                (let ((nacc (%cons (proc ea eb) acc)))
                                  (if (%eq? nlam power)
                                      (lp na nb na nb #f #f (%+ power power) 0 nacc)
                                      (let ((nca (or ca (and (%pair? na) (%eq? na ta))))
                                            (ncb (or cb (and (%pair? nb) (%eq? nb tb)))))
                                        (if (and nca ncb)
                                            (%srfi1-wrong-type-arg subr 2 lst "list")
                                            (lp na nb ta tb nca ncb power nlam nacc)))))))
                             (else (%srfi1-wrong-type-arg subr 2 b "list"))))
                      (else (%srfi1-wrong-type-arg subr 2 a "list")))))
            (let* ((init-ls (%cons lst rest))
                   (init-cycs (%make-cyc-flags init-ls)))
              (let lp ((ls init-ls) (tls init-ls) (cycs init-cycs) (power 1) (lam 0) (acc '()))
                (let chk ((cur ls) (done #f) (cars '()) (cdrs '()))
                  (if (%null? cur)
                      (if done
                          (%reverse acc)
                          (let ((next-ls (%reverse cdrs))
                                (nacc (%cons (%apply proc (%reverse cars)) acc))
                                (nlam (%+ lam 1)))
                            (if (%eq? nlam power)
                                (lp next-ls next-ls init-cycs (%+ power power) 0 nacc)
                                (let ((u (%brent-update-cycs next-ls tls cycs)))
                                  (if (%cdr u)
                                      (%srfi1-wrong-type-arg subr 2 lst "list")
                                      (lp next-ls tls (%car u) power nlam nacc))))))
                      (let ((l (%car cur)))
                        (cond ((%null? l) (chk (%cdr cur) #t cars cdrs))
                              ((%pair? l)
                               (if done
                                   (chk (%cdr cur) #t cars cdrs)
                                   (chk (%cdr cur) #f (%cons (%car l) cars) (%cons (%cdr l) cdrs))))
                              (else (%srfi1-wrong-type-arg subr 2 l "list")))))))))))

  (define (map proc lst . rest)
    (%srfi1-map-impl proc lst rest "map"))

  (define (map-in-order proc lst . rest)
    (%srfi1-map-impl proc lst rest "map-in-order"))

  (define (for-each proc lst . rest)
    (%map-val proc (%cons lst rest) #t "for-each")
    (if (%null? rest)
        (let lp ((cur lst) (tort lst) (power 1) (lam 0))
          (cond ((%null? cur) (if #f #f))
                ((%pair? cur)
                 (let ((elt (%car cur)) (nxt (%cdr cur)) (nlam (%+ lam 1)))
                   (proc elt)
                   (if (%eq? nlam power)
                       (lp nxt nxt (%+ power power) 0)
                       (if (%eq? nxt tort)
                           (%srfi1-wrong-type-arg "for-each" 2 lst "proper list")
                           (lp nxt tort power nlam)))))
                (else (%srfi1-wrong-type-arg "for-each" 2 cur "list"))))
        (if (%null? (%cdr rest))
            (let ((b0 (%car rest)))
              (let lp ((a lst) (b b0) (ta lst) (tb b0) (ca #f) (cb #f) (power 1) (lam 0))
                (cond ((%null? a)
                       (cond ((or (%null? b) (%pair? b)) (if #f #f))
                             (else (%srfi1-wrong-type-arg "for-each" 2 b "list"))))
                      ((%pair? a)
                       (cond ((%null? b) (if #f #f))
                             ((%pair? b)
                              (let ((ea (%car a)) (na (%cdr a)) (eb (%car b)) (nb (%cdr b)) (nlam (%+ lam 1)))
                                (proc ea eb)
                                (if (%eq? nlam power)
                                    (lp na nb na nb #f #f (%+ power power) 0)
                                    (let ((nca (or ca (and (%pair? na) (%eq? na ta))))
                                          (ncb (or cb (and (%pair? nb) (%eq? nb tb)))))
                                      (if (and nca ncb)
                                          (%srfi1-wrong-type-arg "for-each" 2 lst "list")
                                          (lp na nb ta tb nca ncb power nlam))))))
                             (else (%srfi1-wrong-type-arg "for-each" 2 b "list"))))
                      (else (%srfi1-wrong-type-arg "for-each" 2 a "list")))))
            (let* ((init-ls (%cons lst rest))
                   (init-cycs (%make-cyc-flags init-ls)))
              (let lp ((ls init-ls) (tls init-ls) (cycs init-cycs) (power 1) (lam 0))
                (let chk ((cur ls) (done #f) (cars '()) (cdrs '()))
                  (if (%null? cur)
                      (if done
                          (if #f #f)
                          (let ((next-ls (%reverse cdrs)) (nlam (%+ lam 1)))
                            (%apply proc (%reverse cars))
                            (if (%eq? nlam power)
                                (lp next-ls next-ls init-cycs (%+ power power) 0)
                                (let ((u (%brent-update-cycs next-ls tls cycs)))
                                  (if (%cdr u)
                                      (%srfi1-wrong-type-arg "for-each" 2 lst "list")
                                      (lp next-ls tls (%car u) power nlam))))))
                      (let ((l (%car cur)))
                        (cond ((%null? l) (chk (%cdr cur) #t cars cdrs))
                              ((%pair? l)
                               (if done
                                   (chk (%cdr cur) #t cars cdrs)
                                   (chk (%cdr cur) #f (%cons (%car l) cars) (%cons (%cdr l) cdrs))))
                              (else (%srfi1-wrong-type-arg "for-each" 2 l "list")))))))))))

  (let install ((ps (list
    (%cons 'map map)
    (%cons 'map-in-order map-in-order)
    (%cons 'for-each for-each)
    (%cons 'fold fold)
    (%cons 'reduce reduce)
    (%cons 'reduce-right reduce-right)
    (%cons 'filter-map filter-map)
    (%cons 'find find)
    (%cons 'find-tail find-tail)
    (%cons 'take-while take-while)
    (%cons 'take-while! take-while!)
    (%cons 'drop-while drop-while)
    (%cons 'span span)
    (%cons 'span! span!)
    (%cons 'break break)
    (%cons 'break! break!)
    (%cons 'list-index list-index)
    (%cons 'count count)
    (%cons 'delete delete)
    (%cons 'delete! delete!)
    (%cons 'delete-duplicates delete-duplicates)
    (%cons 'delete-duplicates! delete-duplicates!)
    (%cons 'remove remove)
    (%cons 'remove! remove!)
    (%cons 'partition partition)
    (%cons 'partition! partition!)
    (%cons 'list-tabulate list-tabulate)
    (%cons 'lset-adjoin lset-adjoin)
    (%cons 'lset-difference! lset-difference!)
    (%cons 'member member)
    (%cons 'assoc assoc))))
    (if (%pair? ps)
        (let ((p (%car ps)))
          (module-define! (current-module) (%car p) (%cdr p))
          (install (%cdr ps))))))
)SCM";
    v.eval_string(SRFI1_HO_SCHEME);
    // Compiler HOF inlining was removed; keep no-op hook for srfi-1.scm compatibility.
    v.define_proc("%register-srfi1-fast-hofs!", 0, 0, false, [](const SCM*, size_t) -> SCM {
        vm().srfi1_fast_hofs_registered = true;
        return SCM_UNSPECIFIED;
    });
}

void VM::init_srfi1_60() {
    register_extension("libguile-srfi-srfi-1-v-3", "scm_init_srfi_1", init_srfi_1_extension);
    register_extension("libguile-srfi-srfi-60-v-2", "scm_init_srfi_60", init_srfi_60_extension);
}

} // namespace guile
