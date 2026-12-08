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
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <stdexcept>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <cctype>
#include <clocale>
#if defined(__has_include)
#  if __has_include(<xlocale.h>)
#    include <xlocale.h>
#  endif
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__DragonFly__)
#  include <xlocale.h>
#endif

namespace guile {

namespace {
#if defined(__APPLE__) || defined(__linux__) || defined(__FreeBSD__) || defined(__DragonFly__) || defined(__NetBSD__)
inline locale_t c_numeric_locale() noexcept {
    static locale_t loc = newlocale(LC_NUMERIC_MASK, "C", nullptr);
    return loc;
}
#endif
inline double strtod_c_locale(const char* s, char** endp) noexcept {
#if defined(__APPLE__) || defined(__linux__) || defined(__FreeBSD__) || defined(__DragonFly__) || defined(__NetBSD__)
    if (locale_t loc = c_numeric_locale()) return strtod_l(s, endp, loc);
#endif
    return std::strtod(s, endp);
}
inline int snprintf_g_c_locale(char* buf, size_t n, int prec, double d) noexcept {
#if defined(__APPLE__)
    if (locale_t loc = c_numeric_locale()) {
        return snprintf_l(buf, n, loc, "%.*g", prec, d);
    }
#elif defined(__linux__) || defined(__unix__)
    if (locale_t loc = c_numeric_locale()) {
        locale_t prev = uselocale(loc);
        int rc = std::snprintf(buf, n, "%.*g", prec, d);
        uselocale(prev);
        return rc;
    }
#endif
    return std::snprintf(buf, n, "%.*g", prec, d);
}
} // namespace


// ============================================================================
// String <-> Number Parsing & Formatting (Full R5RS + Guile 1.8.8)
// ============================================================================

enum class Exactness : uint8_t {
    Unspecified = 0,
    Exact = 1,
    Inexact = 2,
};

static SCM parse_ureal(std::string_view s, int radix, Exactness exactness, bool negative,
                       bool defer_nonfinite_exact = false) {
    if (s.empty()) return SCM_BOOL_F;

    // Special IEEE values (+inf.0, -inf.0, +nan.0, -nan.0)
    auto lower_eq = [](std::string_view a, const char* b) {
        if (a.size() != std::strlen(b)) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (std::tolower(static_cast<unsigned char>(a[i])) != b[i]) return false;
        return true;
    };
    if (lower_eq(s, "inf.0")) {
        SCM r = vm().make_real(negative ? -std::numeric_limits<double>::infinity()
                                        :  std::numeric_limits<double>::infinity());
        // GNU Guile 1.8.8 spec lock: #e+inf.0 / #e+inf.0+0i throws out-of-range via inexact->exact.
        if (exactness == Exactness::Exact && !defer_nonfinite_exact) vm().out_of_range("inexact->exact", r);
        return r;
    }
    if (lower_eq(s, "nan.0")) {
        SCM r = vm().make_real(std::numeric_limits<double>::quiet_NaN());
        if (exactness == Exactness::Exact && !defer_nonfinite_exact) vm().out_of_range("inexact->exact", r);
        return r;
    }

    // Helper: parse unsigned integer with optional trailing '#' wildcards (using fast BigInt::from_string_unsigned)
    auto parse_uint_fast = [&](std::string_view p, BigInt& out, bool& local_hash) -> bool {
        if (p.empty()) return false;
        size_t hash_pos = p.find('#');
        if (hash_pos == std::string_view::npos) {
            return BigInt::from_string_unsigned(p, radix, out);
        }
        if (hash_pos == 0) return false;
        // All characters from hash_pos onward must be '#'
        for (size_t k = hash_pos; k < p.size(); ++k) {
            if (p[k] != '#') return false;
        }
        local_hash = true;
        std::string replaced(p);
        for (size_t k = hash_pos; k < replaced.size(); ++k) replaced[k] = '0';
        return BigInt::from_string_unsigned(replaced, radix, out);
    };

    // Check for fraction: uint / uint
    auto slash = s.find('/');
    if (slash != std::string_view::npos) {
        auto lhs = s.substr(0, slash);
        auto rhs = s.substr(slash + 1);
        if (lhs.empty() || rhs.empty()) return SCM_BOOL_F;
        bool has_hash = false;
        BigInt zn, zd;
        if (!parse_uint_fast(lhs, zn, has_hash) || !parse_uint_fast(rhs, zd, has_hash)) {
            return SCM_BOOL_F;
        }
        if (zd.is_zero()) {
            vm().num_overflow("string->number");
        }
        bool is_zero_num = zn.is_zero();
        if (negative) zn.negate();
        HandleScope hs(vm().heap());
        Handle h_sn = hs.create(scm_from_bigint(std::move(zn)));
        Handle h_sd = hs.create(scm_from_bigint(std::move(zd)));
        SCM res = vm().make_fraction(h_sn, h_sd);
        if (exactness == Exactness::Inexact || (exactness == Exactness::Unspecified && has_hash)) {
            if (is_zero_num && negative) return vm().make_real(-0.0);
            res = scm_exact_to_inexact(res);
        }
        return res;
    }

    // Check if decimal/exponent float (only in radix 10)
    bool is_dec = false;
    bool has_hash = false;
    if (radix == 10) {
        for (char c : s) {
            if (c == '.' || c == 'e' || c == 'E' || c == 's' || c == 'S' ||
                c == 'f' || c == 'F' || c == 'd' || c == 'D' || c == 'l' || c == 'L') {
                is_dec = true;
                break;
            }
        }
    }

    if (is_dec) {
        // Parse R5RS decimal: [digits][.digits][exp_marker[+-]digits]
        size_t i = 0;
        bool seen_digit = false;
        bool seen_dot = false;
        bool seen_hash = false;
        std::string norm;
        if (negative) norm.push_back('-');

        while (i < s.size()) {
            char c = s[i];
            if (c >= '0' && c <= '9') {
                if (seen_hash) return SCM_BOOL_F;
                seen_digit = true;
                norm.push_back(c);
                ++i;
            } else if (c == '#') {
                if (!seen_digit) return SCM_BOOL_F;
                seen_hash = true;
                has_hash = true;
                norm.push_back('0');
                ++i;
            } else if (c == '.') {
                if (seen_dot) return SCM_BOOL_F;
                seen_dot = true;
                norm.push_back('.');
                ++i;
            } else if (c == 'e' || c == 'E' || c == 's' || c == 'S' ||
                       c == 'f' || c == 'F' || c == 'd' || c == 'D' ||
                       c == 'l' || c == 'L') {
                if (!seen_digit) return SCM_BOOL_F;
                norm.push_back('e');
                ++i;
                if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
                    norm.push_back(s[i++]);
                }
                bool exp_digits = false;
                while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
                    exp_digits = true;
                    norm.push_back(s[i++]);
                }
                if (!exp_digits || i != s.size()) return SCM_BOOL_F;
                break;
            } else {
                return SCM_BOOL_F;
            }
        }
        if (!seen_digit || i != s.size()) return SCM_BOOL_F;

        if (exactness == Exactness::Exact) {
            // Exact decimal: parse exact rational m * 10^e!
            std::string_view nv = norm;
            bool neg2 = false;
            if (!nv.empty() && nv[0] == '-') { neg2 = true; nv.remove_prefix(1); }
            __int128 exp10 = 0;
            bool exp_saturated = false;
            auto epos = nv.find('e');
            std::string_view mant_sv = (epos == std::string_view::npos) ? nv : nv.substr(0, epos);
            if (epos != std::string_view::npos) {
                std::string_view esv = nv.substr(epos + 1);
                bool eneg = false;
                if (!esv.empty() && (esv[0] == '+' || esv[0] == '-')) {
                    eneg = (esv[0] == '-');
                    esv.remove_prefix(1);
                }
                if (esv.empty()) return SCM_BOOL_F;
                constexpr __int128 EXP_CAP = 100000000;
                __int128 ev = 0;
                for (char ec : esv) {
                    if (ec < '0' || ec > '9') return SCM_BOOL_F;
                    if (!exp_saturated) {
                        ev = ev * 10 + (ec - '0');
                        if (ev > EXP_CAP) {
                            ev = EXP_CAP;
                            exp_saturated = true;
                        }
                    }
                }
                exp10 = eneg ? -ev : ev;
            }
            std::string digits_only;
            digits_only.reserve(mant_sv.size());
            bool after_dot = false;
            for (char c : mant_sv) {
                if (c == '.') { after_dot = true; continue; }
                digits_only.push_back(c);
                if (after_dot && !exp_saturated) --exp10;
            }
            while (!digits_only.empty() && digits_only.back() == '0') {
                digits_only.pop_back();
                if (!exp_saturated) ++exp10;
            }
            if (digits_only.empty()) return SCM::from_fixnum(0);
            BigInt num, den(int64_t(1));
            try {
                if (!BigInt::from_string_unsigned(digits_only, 10, num)) return SCM_BOOL_F;
                if (num.is_zero()) return SCM::from_fixnum(0);
                if (exp_saturated || exp10 > 10000000 || exp10 < -10000000) {
                    vm().out_of_range("string->number", vm().make_string(s));
                }
                int64_t exp10_i64 = static_cast<int64_t>(exp10);
                if (neg2) num.negate();
                if (exp10_i64 > 0) {
                    num = BigInt::mul(num, BigInt::ui_pow_ui(10, static_cast<uint64_t>(exp10_i64)));
                } else if (exp10_i64 < 0) {
                    den = BigInt::ui_pow_ui(10, static_cast<uint64_t>(-exp10_i64));
                }
            } catch (const std::overflow_error&) {
                vm().out_of_range("string->number", vm().make_string(s));
            } catch (const std::bad_alloc&) {
                vm().out_of_range("string->number", vm().make_string(s));
            }
            HandleScope hs(vm().heap());
            Handle h_sn = hs.create(scm_from_bigint(std::move(num)));
            Handle h_sd = hs.create(scm_from_bigint(std::move(den)));
            return vm().make_fraction(h_sn, h_sd);
        }
        errno = 0;
        char* endp = nullptr;
        double d = strtod_c_locale(norm.c_str(), &endp);
        if (endp != norm.c_str() + norm.size()) return SCM_BOOL_F;
        if (errno == ERANGE && std::isinf(d)) {
            // GNU Guile 1.8.8 spec lock (test-suite/tests/numbers.test:1378):
            // overflowing decimal exponent in string->number throws out-of-range.
            vm().out_of_range("string->number", vm().make_string(s));
        }
        return vm().make_real(d);
    }

    // Integer in given radix (uses O(n) power-of-2 or subquadratic D&C decimal parsing!)
    BigInt z;
    if (!parse_uint_fast(s, z, has_hash)) return SCM_BOOL_F;
    bool is_zero_z = z.is_zero();
    if (negative) z.negate();
    SCM res = scm_from_bigint(std::move(z));
    if (exactness == Exactness::Inexact || (exactness == Exactness::Unspecified && has_hash)) {
        if (is_zero_z && negative) return vm().make_real(-0.0);
        return scm_exact_to_inexact(res);
    }
    return res;
}

static SCM parse_real(std::string_view s, int radix, Exactness exactness,
                      bool defer_nonfinite_exact = false) {
    if (s.empty()) return SCM_BOOL_F;
    bool neg = false;
    if (s[0] == '+') { s.remove_prefix(1); }
    else if (s[0] == '-') { neg = true; s.remove_prefix(1); }
    return parse_ureal(s, radix, exactness, neg, defer_nonfinite_exact);
}

SCM scm_string_to_number(std::string_view s, int radix) {
    if (s.empty()) return SCM_BOOL_F;
    Exactness exactness = Exactness::Unspecified;
    bool seen_radix = false;
    bool seen_exact = false;

    while (s.size() >= 2 && s[0] == '#') {
        char c = static_cast<char>(std::tolower(static_cast<unsigned char>(s[1])));
        s.remove_prefix(2);
        if (c == 'b') { if (seen_radix) return SCM_BOOL_F; seen_radix = true; radix = 2; }
        else if (c == 'o') { if (seen_radix) return SCM_BOOL_F; seen_radix = true; radix = 8; }
        else if (c == 'd') { if (seen_radix) return SCM_BOOL_F; seen_radix = true; radix = 10; }
        else if (c == 'x') { if (seen_radix) return SCM_BOOL_F; seen_radix = true; radix = 16; }
        else if (c == 'e') { if (seen_exact) return SCM_BOOL_F; seen_exact = true; exactness = Exactness::Exact; }
        else if (c == 'i') { if (seen_exact) return SCM_BOOL_F; seen_exact = true; exactness = Exactness::Inexact; }
        else return SCM_BOOL_F;
    }
    if (s.empty()) return SCM_BOOL_F;

    // Polar complex: real@real
    auto at = s.find('@');
    if (at != std::string_view::npos) {
        // GNU Guile 1.8.8 spec lock: unspecified exactness parses "-0@0" as exact 0 -> +0.0,
        // while explicit #i preserves -0.0.
        Exactness sub_ex = exactness;
        HandleScope hs(vm().heap());
        Handle h_r = hs.create(parse_real(s.substr(0, at), radix, sub_ex, true));
        Handle h_th = hs.create(parse_real(s.substr(at + 1), radix, sub_ex, true));
        if (h_r.get().is_false() || h_th.get().is_false()) return SCM_BOOL_F;
        if (exactness == Exactness::Exact) {
            bool r_nonfin = is_real_obj(h_r.get()) && !std::isfinite(as_obj<RealObj>(h_r.get())->val);
            bool th_nonfin = is_real_obj(h_th.get()) && !std::isfinite(as_obj<RealObj>(h_th.get())->val);
            if (r_nonfin) vm().out_of_range("inexact->exact", h_r.get());
            if (th_nonfin) vm().out_of_range("inexact->exact", h_th.get());
            bool r_zero = h_r.get().is_fixnum() && h_r.get().to_fixnum() == 0;
            bool th_zero = h_th.get().is_fixnum() && h_th.get().to_fixnum() == 0;
            if (r_zero) return SCM::from_fixnum(0);
            if (th_zero) return h_r.get();
            double mag = scm_to_double(h_r.get(), "string->number");
            double ang = scm_to_double(h_th.get(), "string->number");
            SCM z = vm().make_complex(mag * std::cos(ang), mag * std::sin(ang));
            vm().wrong_type_arg("inexact->exact", 1, is_complex_obj(z) ? z : vm().make_string(s), "real");
        }
        bool r_is_zero = (h_r.get().is_fixnum() && h_r.get().to_fixnum() == 0) ||
                         (is_real_obj(h_r.get()) && as_obj<RealObj>(h_r.get())->val == 0.0);
        bool th_is_finite = is_exact(h_th.get()) ||
                            (is_real_obj(h_th.get()) && std::isfinite(as_obj<RealObj>(h_th.get())->val));
        if (r_is_zero && th_is_finite) {
            return scm_exact_to_inexact(h_r.get());
        }
        double mag = scm_to_double(h_r.get(), "string->number");
        double ang = scm_to_double(h_th.get(), "string->number");
        SCM z = vm().make_complex(mag * std::cos(ang), mag * std::sin(ang));
        return z;
    }

    // Rectangular complex ending in 'i' or 'I' (only when 'i' is not a valid digit in radix!)
    if (radix <= 18 && (s.back() == 'i' || s.back() == 'I')) {
        std::string_view body = s.substr(0, s.size() - 1);
        if (body == "+") {
            SCM z = vm().make_complex(0.0, 1.0);
            return (exactness == Exactness::Exact) ? scm_inexact_to_exact(z) : z;
        }
        if (body == "-") {
            SCM z = vm().make_complex(0.0, -1.0);
            return (exactness == Exactness::Exact) ? scm_inexact_to_exact(z) : z;
        }
        // Find last '+' or '-' not preceded by exponent marker (only in radix 10)
        size_t split = std::string_view::npos;
        for (size_t i = body.size(); i > 0; --i) {
            char c = body[i - 1];
            if (c == '+' || c == '-') {
                if (i - 1 == 0) {
                    split = 0;
                    break;
                }
                char prev = body[i - 2];
                if (radix == 10 && (prev == 'e' || prev == 'E' || prev == 's' || prev == 'S' ||
                                    prev == 'f' || prev == 'F' || prev == 'd' || prev == 'D' ||
                                    prev == 'l' || prev == 'L')) {
                    continue;
                }
                split = i - 1;
                break;
            }
        }
        if (split == std::string_view::npos) return SCM_BOOL_F;
        // GNU Guile 1.8.8 spec lock: "-0+0i" (exactness=0) yields +0.0, while "#i-0+0i" (exactness=2) preserves -0.0.
        Exactness sub_ex = exactness;
        HandleScope hs(vm().heap());
        Handle h_rp = hs.create(SCM::from_fixnum(0));
        if (split > 0) {
            h_rp.set(parse_real(body.substr(0, split), radix, sub_ex, true));
            if (h_rp.get().is_false()) return SCM_BOOL_F;
        }
        std::string_view imag_sv = body.substr(split);
        Handle h_ip = hs.create(SCM::from_fixnum(0));
        double iv = 0.0;
        bool ip_exact_zero = false;
        if (imag_sv == "+") iv = 1.0;
        else if (imag_sv == "-") iv = -1.0;
        else {
            h_ip.set(parse_real(imag_sv, radix, sub_ex, true));
            if (h_ip.get().is_false()) return SCM_BOOL_F;
            if (h_ip.get().is_fixnum() && h_ip.get().to_fixnum() == 0) {
                iv = 0.0;
                ip_exact_zero = true;
            } else {
                iv = scm_to_double(h_ip.get(), "string->number");
            }
        }
        if (exactness == Exactness::Exact) {
            if (ip_exact_zero) {
                if (is_real_obj(h_rp.get()) && !std::isfinite(as_obj<RealObj>(h_rp.get())->val)) {
                    vm().out_of_range("inexact->exact", h_rp.get());
                }
                return h_rp.get(); // already parsed as exact!
            }
            SCM z = vm().make_complex(scm_to_double(h_rp.get(), "string->number"), iv);
            vm().wrong_type_arg("inexact->exact", 1, is_complex_obj(z) ? z : vm().make_string(s), "real");
        }
        if (iv == 0.0 && !std::isnan(iv)) {
            // GNU Guile 1.8.8 normalizes zero-imaginary rectangular complex literals (e.g. 2+0i, 3/2+0i)
            // to inexact reals unless #e was explicitly specified (handled above).
            return scm_exact_to_inexact(h_rp.get());
        }
        return vm().make_complex(scm_to_double(h_rp.get(), "string->number"), iv);
    }

    return parse_real(s, radix, exactness);
}

static std::string double_to_string(double d) {
    if (std::isnan(d)) return "+nan.0";
    if (std::isinf(d)) return d > 0 ? "+inf.0" : "-inf.0";
    if (d == 0.0) return std::signbit(d) ? "-0.0" : "0.0";
    char buf[64];
    snprintf_g_c_locale(buf, sizeof(buf), 15, d);
    if (strtod_c_locale(buf, nullptr) != d) {
        snprintf_g_c_locale(buf, sizeof(buf), 16, d);
        if (strtod_c_locale(buf, nullptr) != d) {
            snprintf_g_c_locale(buf, sizeof(buf), 17, d);
        }
    }
    std::string s(buf);
    if (s.find('.') == std::string::npos && s.find('e') == std::string::npos && s.find('E') == std::string::npos) {
        s += ".0";
    }
    return s;
}

static std::string double_to_string_radix(double d, int radix) {
    if (radix == 10) return double_to_string(d);
    if (std::isnan(d)) return "+nan.0";
    if (std::isinf(d)) return d > 0 ? "+inf.0" : "-inf.0";
    bool neg = std::signbit(d);
    if (d == 0.0) return neg ? "-0.0" : "0.0";
    double ad = std::fabs(d);
    static const char* digits = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    // For power-of-two radices (2, 8, 16), every IEEE-754 double has an exact terminating
    // expansion. Use scientific notation (matching Guile 1.8) for very small/large magnitudes.
    int bits_per_dig = (radix == 2) ? 1 : (radix == 8) ? 3 : (radix == 16) ? 4 : 0;
    BigRat q = BigRat::from_double(ad);
    int exp_r = 0;
    if (bits_per_dig > 0) {
        int exp2 = 0;
        std::frexp(ad, &exp2); // ad = m * 2^exp2, 0.5 <= m < 1 => floor(log2(ad)) = exp2 - 1
        int fl2 = exp2 - 1;
        // floor(fl2 / bits_per_dig)
        exp_r = (fl2 >= 0) ? (fl2 / bits_per_dig) : -((-fl2 + bits_per_dig - 1) / bits_per_dig);
    } else {
        exp_r = static_cast<int>(std::floor(std::log(ad) / std::log(static_cast<double>(radix))));
    }
    int sig_digits = static_cast<int>(std::ceil(53.0 / std::log2(static_cast<double>(radix)))) + 1;
    bool use_sci = (exp_r < -3 || exp_r >= sig_digits);

    if (use_sci) {
        // Scale q by radix^(-exp_r) so 1 <= scaled < radix
        SmallIntView rv(static_cast<uint64_t>(radix));
        BigInt rpow = BigInt::pow_ui(rv, static_cast<uint64_t>(std::abs(exp_r)));
        BigInt snum = (exp_r < 0) ? BigInt::mul(q.num, rpow) : q.num;
        BigInt sden = (exp_r > 0) ? BigInt::mul(q.den, rpow) : q.den;
        // Exact normalization so 1 <= snum / sden < radix regardless of std::log rounding
        while (BigInt::cmp(snum, sden) < 0) {
            snum = BigInt::mul_ui(snum, static_cast<uint64_t>(radix));
            --exp_r;
        }
        BigInt sden_r = BigInt::mul_ui(sden, static_cast<uint64_t>(radix));
        while (BigInt::cmp(snum, sden_r) >= 0) {
            sden = std::move(sden_r);
            sden_r = BigInt::mul_ui(sden, static_cast<uint64_t>(radix));
            ++exp_r;
        }
        BigInt ip, rem;
        BigInt::tdiv_qr(snum, sden, ip, rem);
        std::string res = neg ? "-" : "";
        res += BigInt::to_string(ip, -radix);
        res.push_back('.');
        size_t dot_pos = res.size() - 1;
        if (rem.is_zero()) {
            res.push_back('0');
        } else {
            for (int i = 0; i < sig_digits + 2 && !rem.is_zero(); ++i) {
                rem = BigInt::mul_ui(rem, static_cast<uint64_t>(radix));
                BigInt dig;
                BigInt::tdiv_qr(rem, sden, dig, rem);
                res.push_back(digits[dig.low_u64()]);
            }
            while (res.size() > dot_pos + 2 && res.back() == '0') res.pop_back();
        }
        res.push_back('e');
        SmallIntView ev(static_cast<int64_t>(exp_r));
        res += BigInt::to_string(ev, -radix);
        return res;
    }

    BigInt ip, rem;
    BigInt::tdiv_qr(q.num, q.den, ip, rem);
    std::string res = neg ? "-" : "";
    res += BigInt::to_string(ip, -radix); // negative radix => uppercase
    res.push_back('.');
    size_t dot_pos = res.size() - 1;
    if (rem.is_zero()) {
        res.push_back('0');
    } else {
        int max_frac = sig_digits + 8;
        for (int i = 0; i < max_frac && !rem.is_zero(); ++i) {
            rem = BigInt::mul_ui(rem, static_cast<uint64_t>(radix));
            BigInt dig;
            BigInt::tdiv_qr(rem, q.den, dig, rem);
            res.push_back(digits[dig.low_u64()]);
        }
        while (res.size() > dot_pos + 2 && res.back() == '0') res.pop_back();
    }
    return res;
}

std::string scm_number_to_string(SCM n, int radix) {
    if (n.is_fixnum()) {
        int64_t v = n.to_fixnum();
        if (radix == 10) return std::to_string(v);
        SmallIntView sv(v);
        return BigInt::to_string(sv, radix);
    }
    if (is_bignum(n)) {
        return BigInt::to_string(as_obj<BignumObj>(n)->val, radix);
    }
    if (is_fraction(n)) {
        auto* f = as_obj<FractionObj>(n);
        return scm_number_to_string(f->num, radix) + "/" + scm_number_to_string(f->den, radix);
    }
    if (is_real_obj(n)) {
        return double_to_string_radix(as_obj<RealObj>(n)->val, radix);
    }
    if (is_complex_obj(n)) {
        auto* c = as_obj<ComplexObj>(n);
        std::string rs = double_to_string_radix(c->real, radix);
        std::string is = double_to_string_radix(c->imag, radix);
        if (!is.empty() && is[0] != '+' && is[0] != '-') rs += '+';
        return rs + is + 'i';
    }
    vm().wrong_type_arg("number->string", 1, n, "number");
}


} // namespace guile
