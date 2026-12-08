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

#include "numbers_internal.hpp"
#include <cmath>
#include <climits>
#include <limits>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <bit>

namespace guile {

using namespace num_detail;

// ============================================================================
// Integer / Bignum / Fraction / Real / Complex Constructors & Conversions
// ============================================================================

SCM VM::make_integer(int64_t v) {
    if (SCM::fits_fixnum(v)) return SCM::from_fixnum(v);
    return heap_.alloc_scm<BignumObj>(v);
}

SCM VM::make_uinteger(uint64_t v) {
    if (v <= static_cast<uint64_t>(SCM::FIXNUM_MAX)) {
        return SCM::from_fixnum(static_cast<int64_t>(v));
    }
    return heap_.alloc_scm<BignumObj>(v);
}

SCM scm_from_bigint(BigInt&& z) {
    if (z.fits_i64()) {
        int64_t v = z.to_i64();
        if (SCM::fits_fixnum(v)) return SCM::from_fixnum(v);
    }
    return vm().heap().alloc_scm<BignumObj>(std::move(z));
}

SCM scm_from_bigint(const BigInt& z) {
    if (z.fits_i64()) {
        int64_t v = z.to_i64();
        if (SCM::fits_fixnum(v)) return SCM::from_fixnum(v);
    }
    return vm().heap().alloc_scm<BignumObj>(z);
}

SCM VM::make_bignum(BigInt v) {
    return scm_from_bigint(std::move(v));
}

SCM VM::make_real(double v) {
    return heap_.alloc_scm<RealObj>(v);
}

SCM VM::make_complex(double r, double i) {
    if (i == 0.0 && !std::isnan(i)) {
        return make_real(r);
    }
    return heap_.alloc_scm<ComplexObj>(r, i);
}

SCM VM::make_fraction(RootedScm num_r, RootedScm den_r) {
    SCM num = num_r.get();
    SCM den = den_r.get();
    // Fast fixnum/fixnum path
    if (num.is_fixnum() && den.is_fixnum()) {
        int64_t n = num.to_fixnum();
        int64_t d = den.to_fixnum();
        if (d == 0) num_overflow("/");
        if (n == 0) return SCM::from_fixnum(0);
        if (d < 0) { n = -n; d = -d; } // note: FIXNUM_MIN is -2^61, -FIXNUM_MIN fits in int64_t!
        uint64_t un = (n >= 0) ? static_cast<uint64_t>(n) : static_cast<uint64_t>(-n);
        uint64_t ud = static_cast<uint64_t>(d);
        // Binary GCD on uint64_t
        unsigned sa = static_cast<unsigned>(std::countr_zero(un));
        unsigned sb = static_cast<unsigned>(std::countr_zero(ud));
        unsigned sh = std::min(sa, sb);
        uint64_t a = un >> sa, b = ud >> sb;
        while (a != b) {
            if (a > b) { a -= b; a >>= std::countr_zero(a); }
            else       { b -= a; b >>= std::countr_zero(b); }
        }
        uint64_t g = a << sh;
        if (g > 1) {
            n /= static_cast<int64_t>(g);
            d /= static_cast<int64_t>(g);
        }
        if (d == 1) return make_integer(n);
        HandleScope hs(heap_);
        Handle h_sn = hs.create(make_integer(n));
        Handle h_sd = hs.create(make_integer(d));
        return heap_.alloc_scm<FractionObj>(h_sn.get(), h_sd.get());
    }

    uint64_t sn_buf = 0, sd_buf = 0;
    BigIntView nv = scm_to_bigint_view(num, sn_buf, "/", 1);
    BigIntView dv = scm_to_bigint_view(den, sd_buf, "/", 2);
    if (dv.is_zero()) num_overflow("/");
    if (nv.is_zero()) return SCM::from_fixnum(0);
    BigInt n(nv), d(dv);
    if (d.is_neg()) {
        n.negate();
        d.abs_inplace();
    }
    BigInt g = BigInt::gcd(n, d);
    if (g.size() > 1 || g.low_u64() > 1) {
        n = BigInt::divexact(n, g);
        d = BigInt::divexact(d, g);
    }
    if (d.size() == 1 && d.data()[0] == 1) {
        return scm_from_bigint(std::move(n));
    }
    HandleScope hs(heap_);
    Handle h_sn = hs.create(scm_from_bigint(std::move(n)));
    Handle h_sd = hs.create(scm_from_bigint(std::move(d)));
    return heap_.alloc_scm<FractionObj>(h_sn.get(), h_sd.get());
}

bool is_exact(SCM x) {
    return x.is_fixnum() || is_bignum(x) || is_fraction(x);
}

bool is_inexact(SCM x) {
    return is_real_obj(x) || is_complex_obj(x);
}

bool is_real_number(SCM x) {
    if (x.is_fixnum() || is_bignum(x) || is_fraction(x) || is_real_obj(x)) return true;
    if (is_complex_obj(x)) return as_obj<ComplexObj>(x)->imag == 0.0;
    return false;
}

bool is_rational_number(SCM x) {
    // GNU Guile 1.8.8: rational? matches real? (preserving numerical tower: integer? ==> rational?).
    return is_real_number(x);
}

bool is_integer_number(SCM x) {
    if (x.is_fixnum() || is_bignum(x)) return true;
    if (is_real_obj(x)) {
        double d = as_obj<RealObj>(x)->val;
        if (std::isnan(d)) return false;
        if (std::isinf(d)) return true; // Guile 1.8: (integer? +inf.0) => #t
        return std::trunc(d) == d;
    }
    if (is_complex_obj(x)) {
        auto* c = as_obj<ComplexObj>(x);
        if (c->imag != 0.0 || std::isnan(c->real)) return false;
        if (std::isinf(c->real)) return true;
        return std::trunc(c->real) == c->real;
    }
    return false;
}

BigInt scm_to_bigint(SCM x, const char* subr, int argpos) {
    if (x.is_fixnum()) return BigInt(x.to_fixnum());
    if (is_bignum(x)) return as_obj<BignumObj>(x)->val;
    vm().wrong_type_arg(subr, argpos, x, "exact integer");
}

BigIntView scm_to_bigint_view(SCM x, uint64_t& scratch_limb, const char* subr, int argpos) {
    if (x.is_fixnum()) {
        int64_t v = x.to_fixnum();
        if (v == 0) return {&scratch_limb, 0, false};
        if (v > 0) { scratch_limb = static_cast<uint64_t>(v); return {&scratch_limb, 1, false}; }
        scratch_limb = 0ULL - static_cast<uint64_t>(v);
        return {&scratch_limb, 1, true};
    }
    if (is_bignum(x)) return as_obj<BignumObj>(x)->val.view();
    vm().wrong_type_arg(subr, argpos, x, "exact integer");
}

int64_t scm_to_int64(SCM x, const char* subr, int argpos) {
    if (x.is_fixnum()) return x.to_fixnum();
    if (is_bignum(x)) {
        auto* b = as_obj<BignumObj>(x);
        if (b->val.fits_i64()) return b->val.to_i64();
        vm().out_of_range(subr, x);
    }
    vm().wrong_type_arg(subr, argpos, x, "exact integer");
}

uint64_t scm_to_uint64(SCM x, const char* subr, int argpos) {
    if (x.is_fixnum()) {
        int64_t v = x.to_fixnum();
        if (v < 0) vm().out_of_range(subr, x);
        return static_cast<uint64_t>(v);
    }
    if (is_bignum(x)) {
        auto* b = as_obj<BignumObj>(x);
        if (!b->val.fits_u64()) vm().out_of_range(subr, x);
        return b->val.to_u64();
    }
    vm().wrong_type_arg(subr, argpos, x, "exact non-negative integer");
}

double scm_to_double(SCM x, const char* subr, int pos) {
    if (x.is_fixnum()) return static_cast<double>(x.to_fixnum());
    if (is_real_obj(x)) return as_obj<RealObj>(x)->val;
    if (is_bignum(x)) return as_obj<BignumObj>(x)->val.to_double_exact();
    if (is_fraction(x)) {
        auto* f = as_obj<FractionObj>(x);
        uint64_t sn = 0, sd = 0;
        BigIntView zn = scm_to_bigint_view(f->num, sn, subr, pos);
        BigIntView zd = scm_to_bigint_view(f->den, sd, subr, pos);
        return BigRat::to_double_exact(zn, zd);
    }
    if (is_complex_obj(x) && as_obj<ComplexObj>(x)->imag == 0.0) {
        return as_obj<ComplexObj>(x)->real;
    }
    vm().wrong_type_arg(subr, pos, x, "real");
}

std::complex<double> num_detail::scm_to_complex(SCM x, const char* subr, int pos) {
    if (is_complex_obj(x)) {
        auto* c = as_obj<ComplexObj>(x);
        return {c->real, c->imag};
    }
    return {scm_to_double(x, subr, pos), 0.0};
}

namespace {

struct RatViews {
    uint64_t sn = 0;
    uint64_t sd = 1;
    BigIntView num;
    BigIntView den;

    void init(SCM x, const char* subr) {
        if (x.is_fixnum()) {
            num = scm_to_bigint_view(x, sn, subr, 1);
            sd = 1;
            den = {&sd, 1, false};
        } else if (is_bignum(x)) {
            num = as_obj<BignumObj>(x)->val.view();
            sd = 1;
            den = {&sd, 1, false};
        } else if (is_fraction(x)) {
            auto* f = as_obj<FractionObj>(x);
            num = scm_to_bigint_view(f->num, sn, subr, 1);
            den = scm_to_bigint_view(f->den, sd, subr, 1);
        } else {
            vm().wrong_type_arg(subr, 1, x, "exact rational");
        }
    }
};

} // namespace

BigRat num_detail::scm_to_bigrat(SCM x, const char* subr) {
    if (x.is_fixnum()) {
        return BigRat(BigInt(x.to_fixnum()), BigInt(int64_t(1)));
    }
    if (is_bignum(x)) {
        return BigRat(as_obj<BignumObj>(x)->val, BigInt(int64_t(1)));
    }
    if (is_fraction(x)) {
        auto* f = as_obj<FractionObj>(x);
        return BigRat(scm_to_bigint(f->num, subr, 1), scm_to_bigint(f->den, subr, 1));
    }
    vm().wrong_type_arg(subr, 1, x, "exact rational");
}

// Convert already-canonical BigRat (den > 0, gcd(|num|, den) == 1) to SCM without redundant GCD
static SCM scm_from_bigrat_reduced(BigRat&& q) {
    if (q.num.is_zero()) return SCM::from_fixnum(0);
    if (q.den.size() == 1 && q.den.data()[0] == 1) {
        return scm_from_bigint(std::move(q.num));
    }
    HandleScope hs(vm().heap());
    Handle h_n = hs.create(scm_from_bigint(std::move(q.num)));
    Handle h_d = hs.create(scm_from_bigint(std::move(q.den)));
    return vm().heap().alloc_scm<FractionObj>(h_n.get(), h_d.get());
}

SCM scm_exact_to_inexact(SCM n) {
    if (!is_number(n)) vm().wrong_type_arg("exact->inexact", 1, n, "number");
    if (is_inexact(n)) return n;
    return vm().make_real(scm_to_double(n, "exact->inexact"));
}

SCM scm_inexact_to_exact(SCM n) {
    if (!is_number(n)) vm().wrong_type_arg("inexact->exact", 1, n, "number");
    if (is_exact(n)) return n;
    if (is_complex_obj(n)) {
        auto* c = as_obj<ComplexObj>(n);
        if (c->imag != 0.0) vm().wrong_type_arg("inexact->exact", 1, n, "real");
        n = vm().make_real(c->real);
    }
    double d = as_obj<RealObj>(n)->val;
    if (!std::isfinite(d)) vm().out_of_range("inexact->exact", n);
    if (d == 0.0) return SCM::from_fixnum(0);
    return scm_from_bigrat_reduced(BigRat::from_double(d));
}

// ============================================================================
// Arithmetic Operations
// ============================================================================

SCM scm_num_add(SCM a, SCM b) {
    if (a.is_fixnum() && b.is_fixnum()) {
        int64_t r;
        if (!__builtin_add_overflow(a.to_fixnum(), b.to_fixnum(), &r) && SCM::fits_fixnum(r)) {
            return SCM::from_fixnum(r);
        }
    }
    if (!is_number(a)) vm().wrong_type_arg("+", 1, a, "number");
    if (!is_number(b)) vm().wrong_type_arg("+", 2, b, "number");

    if (is_complex_obj(a) || is_complex_obj(b)) {
        auto ca = scm_to_complex(a, "+");
        auto cb = scm_to_complex(b, "+");
        auto r = ca + cb;
        return vm().make_complex(r.real(), r.imag());
    }
    if (is_real_obj(a) || is_real_obj(b)) {
        return vm().make_real(scm_to_double(a, "+") + scm_to_double(b, "+"));
    }
    if (is_fraction(a) || is_fraction(b)) {
        RatViews ra, rb;
        ra.init(a, "+"); rb.init(b, "+");
        return scm_from_bigrat_reduced(BigRat::add_views(ra.num, ra.den, rb.num, rb.den));
    }
    uint64_t sa = 0, sb = 0;
    BigIntView za = scm_to_bigint_view(a, sa, "+", 1);
    BigIntView zb = scm_to_bigint_view(b, sb, "+", 2);
    return scm_from_bigint(BigInt::add(za, zb));
}

SCM scm_num_sub(SCM a, SCM b) {
    if (a.is_fixnum() && b.is_fixnum()) {
        int64_t r;
        if (!__builtin_sub_overflow(a.to_fixnum(), b.to_fixnum(), &r) && SCM::fits_fixnum(r)) {
            return SCM::from_fixnum(r);
        }
    }
    if (!is_number(a)) vm().wrong_type_arg("-", 1, a, "number");
    if (!is_number(b)) vm().wrong_type_arg("-", 2, b, "number");

    if (is_complex_obj(a) || is_complex_obj(b)) {
        auto ca = scm_to_complex(a, "-");
        auto cb = scm_to_complex(b, "-");
        auto r = ca - cb;
        return vm().make_complex(r.real(), r.imag());
    }
    if (is_real_obj(a) || is_real_obj(b)) {
        return vm().make_real(scm_to_double(a, "-") - scm_to_double(b, "-"));
    }
    if (is_fraction(a) || is_fraction(b)) {
        RatViews ra, rb;
        ra.init(a, "-"); rb.init(b, "-");
        return scm_from_bigrat_reduced(BigRat::sub_views(ra.num, ra.den, rb.num, rb.den));
    }
    uint64_t sa = 0, sb = 0;
    BigIntView za = scm_to_bigint_view(a, sa, "-", 1);
    BigIntView zb = scm_to_bigint_view(b, sb, "-", 2);
    return scm_from_bigint(BigInt::sub(za, zb));
}

SCM num_detail::scm_num_neg(SCM a) {
    if (a.is_fixnum()) {
        int64_t v = a.to_fixnum();
        if (v != SCM::FIXNUM_MIN) return SCM::from_fixnum(-v);
    }
    if (is_bignum(a)) return scm_from_bigint(BigInt::neg(as_obj<BignumObj>(a)->val));
    if (is_real_obj(a)) return vm().make_real(-as_obj<RealObj>(a)->val);
    if (is_complex_obj(a)) {
        auto* c = as_obj<ComplexObj>(a);
        return vm().make_complex(-c->real, -c->imag);
    }
    return scm_num_sub(SCM::from_fixnum(0), a);
}

SCM scm_num_mul(SCM a, SCM b) {
    if (a.is_fixnum() && b.is_fixnum()) {
        int64_t r;
        if (!__builtin_mul_overflow(a.to_fixnum(), b.to_fixnum(), &r) && SCM::fits_fixnum(r)) {
            return SCM::from_fixnum(r);
        }
    }
    if (!is_number(a)) vm().wrong_type_arg("*", 1, a, "number");
    if (!is_number(b)) vm().wrong_type_arg("*", 2, b, "number");

    if (is_complex_obj(a) || is_complex_obj(b)) {
        // Guile 1.8: exact 0 * any number => exact 0
        if ((a.is_fixnum() && a.to_fixnum() == 0) || (b.is_fixnum() && b.to_fixnum() == 0)) {
            return SCM::from_fixnum(0);
        }
        // Avoid std::complex spurious 0.0 * inf = NaN when one operand is real.
        if (!is_complex_obj(a)) {
            double da = scm_to_double(a, "*");
            auto* cb = as_obj<ComplexObj>(b);
            return vm().make_complex(da * cb->real, da * cb->imag);
        }
        if (!is_complex_obj(b)) {
            auto* ca = as_obj<ComplexObj>(a);
            double db = scm_to_double(b, "*");
            return vm().make_complex(ca->real * db, ca->imag * db);
        }
        auto ca = scm_to_complex(a, "*");
        auto cb = scm_to_complex(b, "*");
        auto r = ca * cb;
        return vm().make_complex(r.real(), r.imag());
    }
    if (is_real_obj(a) || is_real_obj(b)) {
        // Guile 1.8: exact 0 * any flonum (including inf/nan) => exact 0
        if ((a.is_fixnum() && a.to_fixnum() == 0) || (b.is_fixnum() && b.to_fixnum() == 0)) {
            return SCM::from_fixnum(0);
        }
        return vm().make_real(scm_to_double(a, "*") * scm_to_double(b, "*"));
    }
    if (is_fraction(a) || is_fraction(b)) {
        RatViews ra, rb;
        ra.init(a, "*"); rb.init(b, "*");
        return scm_from_bigrat_reduced(BigRat::mul_views(ra.num, ra.den, rb.num, rb.den));
    }
    if (is_bignum(a) && b.is_fixnum()) {
        int64_t bv = b.to_fixnum();
        if (bv == 0) return SCM::from_fixnum(0);
        if (bv == 1) return a;
        return scm_from_bigint(BigInt::mul_si(as_obj<BignumObj>(a)->val, bv));
    }
    if (a.is_fixnum() && is_bignum(b)) {
        int64_t av = a.to_fixnum();
        if (av == 0) return SCM::from_fixnum(0);
        if (av == 1) return b;
        return scm_from_bigint(BigInt::mul_si(as_obj<BignumObj>(b)->val, av));
    }
    if (is_bignum(a) && is_bignum(b)) {
        return scm_from_bigint(BigInt::mul(as_obj<BignumObj>(a)->val, as_obj<BignumObj>(b)->val));
    }
    uint64_t sa = 0, sb = 0;
    BigIntView za = scm_to_bigint_view(a, sa, "*", 1);
    BigIntView zb = scm_to_bigint_view(b, sb, "*", 2);
    return scm_from_bigint(BigInt::mul(za, zb));
}

SCM scm_num_div(SCM a, SCM b) {
    if (!is_number(a)) vm().wrong_type_arg("/", 1, a, "number");
    if (!is_number(b)) vm().wrong_type_arg("/", 2, b, "number");

    if (is_complex_obj(a) || is_complex_obj(b)) {
        if (b.is_fixnum() && b.to_fixnum() == 0) vm().num_overflow("/");
        // Real / Complex and Complex / Real: avoid spurious 0.0*inf = NaN and preserve signed zero.
        if (is_complex_obj(a) && !is_complex_obj(b)) {
            auto* ca = as_obj<ComplexObj>(a);
            double db = scm_to_double(b, "/");
            return vm().make_complex(ca->real / db, ca->imag / db);
        }
        if (!is_complex_obj(a) && is_complex_obj(b)) {
            double da = scm_to_double(a, "/");
            auto* cb = as_obj<ComplexObj>(b);
            double br = cb->real, bi = cb->imag;
            // C99 G.5.1: finite / complex-infinity -> zero (avoids inf/inf = NaN)
            if ((std::isinf(br) || std::isinf(bi)) && std::isfinite(da)) {
                double c = std::isinf(br) ? std::copysign(1.0, br) : 0.0;
                double s = std::isinf(bi) ? std::copysign(1.0, bi) : 0.0;
                return vm().make_complex(0.0 * (da * c), 0.0 * (-da * s));
            }
            // Infinite real / finite non-zero complex: avoid (+inf * 0.0 = NaN)
            if (std::isinf(da) && std::isfinite(br) && std::isfinite(bi) && (br != 0.0 || bi != 0.0)) {
                if (br == 0.0) return vm().make_complex(0.0, -da / bi);
                if (bi == 0.0) return vm().make_complex(da / br, 0.0);
                double sgn_a = std::copysign(1.0, da);
                return vm().make_complex(std::copysign(std::numeric_limits<double>::infinity(), sgn_a * br),
                                         std::copysign(std::numeric_limits<double>::infinity(), -sgn_a * bi));
            }
            if (da == 0.0 && std::isfinite(br) && std::isfinite(bi) && (br != 0.0 || bi != 0.0)) {
                // Preserve IEEE-754 signed zero matching GNU Guile 1.8.8 real/complex division
                // (avoids std::complex adding +0.0i*bi which flips -0.0 to +0.0).
                double abr = std::fabs(br), abi = std::fabs(bi);
                int eb = std::ilogb(std::max(abr, abi));
                double sbr = std::ldexp(br, -eb), sbi = std::ldexp(bi, -eb);
                double re = (abr >= abi) ? (da / (sbr + sbi * (sbi / sbr)))
                                         : ((da * (sbr / sbi)) / (sbi + sbr * (sbr / sbi)));
                return vm().make_real(re);
            }
            if (std::isfinite(da) && std::isfinite(br) && std::isfinite(bi) && da != 0.0 && (br != 0.0 || bi != 0.0)) {
                int ea = std::ilogb(std::fabs(da));
                double sa = std::ldexp(da, -ea);
                double abr = std::fabs(br), abi = std::fabs(bi);
                int eb = std::ilogb(std::max(abr, abi));
                double sbr = std::ldexp(br, -eb);
                double sbi = std::ldexp(bi, -eb);
                int exp_diff = std::clamp(ea - eb, -2200, 2200);
                if (abr >= abi) {
                    double r = sbi / sbr;
                    double d = sbr + sbi * r;
                    double re = std::ldexp(sa / d, exp_diff);
                    double im;
                    if (r == 0.0 && bi != 0.0) {
                        int ebi = std::ilogb(abi);
                        double bi_n = std::ldexp(bi, -ebi);
                        int im_exp = std::clamp(ea + ebi - 2 * eb, -2200, 2200);
                        im = std::ldexp(-(sa * bi_n) / (sbr * d), im_exp);
                    } else {
                        im = std::ldexp(-(sa * r) / d, exp_diff);
                    }
                    return vm().make_complex(re, im);
                } else {
                    double r = sbr / sbi;
                    double d = sbi + sbr * r;
                    double im = std::ldexp(-sa / d, exp_diff);
                    double re;
                    if (r == 0.0 && br != 0.0) {
                        int ebr = std::ilogb(abr);
                        double br_n = std::ldexp(br, -ebr);
                        int re_exp = std::clamp(ea + ebr - 2 * eb, -2200, 2200);
                        re = std::ldexp((sa * br_n) / (sbi * d), re_exp);
                    } else {
                        re = std::ldexp((sa * r) / d, exp_diff);
                    }
                    return vm().make_complex(re, im);
                }
            }
            auto ca = std::complex<double>(da, 0.0);
            auto r = ca / std::complex<double>(br, bi);
            return vm().make_complex(r.real(), r.imag());
        }
        auto ca = scm_to_complex(a, "/");
        auto cb = scm_to_complex(b, "/");
        double ar = ca.real(), ai = ca.imag(), br = cb.real(), bi = cb.imag();
        if (std::isfinite(ar) && std::isfinite(ai) && std::isfinite(br) && std::isfinite(bi) &&
            (br != 0.0 || bi != 0.0)) {
            if (ar == 0.0 && ai == 0.0) {
                auto r = ca / cb;
                return vm().make_complex(r.real(), r.imag());
            }
            int ea = std::ilogb(std::max(std::fabs(ar), std::fabs(ai)));
            int eb = std::ilogb(std::max(std::fabs(br), std::fabs(bi)));
            double sar = std::ldexp(ar, -ea), sai = std::ldexp(ai, -ea);
            double sbr = std::ldexp(br, -eb), sbi = std::ldexp(bi, -eb);
            int exp_diff = std::clamp(ea - eb, -2200, 2200);
            double re_s, im_s;
            if (std::fabs(sbr) >= std::fabs(sbi)) {
                double r = sbi / sbr;
                double d = sbr + sbi * r;
                re_s = (sar + sai * r) / d;
                im_s = (sai - sar * r) / d;
            } else {
                double r = sbr / sbi;
                double d = sbi + sbr * r;
                re_s = (sar * r + sai) / d;
                im_s = (sai * r - sar) / d;
            }
            return vm().make_complex(std::ldexp(re_s, exp_diff), std::ldexp(im_s, exp_diff));
        }
        auto r = ca / cb;
        return vm().make_complex(r.real(), r.imag());
    }
    if (is_real_obj(a) || is_real_obj(b)) {
        if (b.is_fixnum() && b.to_fixnum() == 0) vm().num_overflow("/");
        double da = scm_to_double(a, "/");
        double db = scm_to_double(b, "/");
        return vm().make_real(da / db);
    }
    if (is_exact_integer(a) && is_exact_integer(b)) {
        HandleScope hs(vm().heap());
        Handle h_a = hs.create(a);
        Handle h_b = hs.create(b);
        return vm().make_fraction(h_a, h_b);
    }
    RatViews ra, rb;
    ra.init(a, "/"); rb.init(b, "/");
    if (rb.num.is_zero()) vm().num_overflow("/");
    return scm_from_bigrat_reduced(BigRat::div_views(ra.num, ra.den, rb.num, rb.den));
}

// ============================================================================
// Comparison
// ============================================================================

static int cmp_exact_vs_double(SCM ex, double d) {
    if (std::isnan(d)) return 2; // unordered
    if (std::isinf(d)) return d > 0 ? -1 : 1;
    RatViews ra;
    ra.init(ex, "<");
    BigRat qb = BigRat::from_double(d);
    return BigRat::cmp_views(ra.num, ra.den, qb.num, qb.den);
}

// Returns -1, 0, 1, or 2 if unordered (NaN)
int scm_num_cmp(SCM a, SCM b) {
    if (a.is_fixnum() && b.is_fixnum()) {
        int64_t va = a.to_fixnum(), vb = b.to_fixnum();
        return (va < vb) ? -1 : (va > vb ? 1 : 0);
    }
    if (!is_real_number(a)) vm().wrong_type_arg("<", 1, a, "real");
    if (!is_real_number(b)) vm().wrong_type_arg("<", 2, b, "real");

    if (is_exact(a) && is_exact(b)) {
        if (is_exact_integer(a) && is_exact_integer(b)) {
            uint64_t sa = 0, sb = 0;
            BigIntView za = scm_to_bigint_view(a, sa, "<", 1);
            BigIntView zb = scm_to_bigint_view(b, sb, "<", 2);
            return BigInt::cmp(za, zb);
        }
        RatViews ra, rb;
        ra.init(a, "<"); rb.init(b, "<");
        return BigRat::cmp_views(ra.num, ra.den, rb.num, rb.den);
    }
    if (is_exact(a) && is_inexact(b)) {
        return cmp_exact_vs_double(a, scm_to_double(b, "<"));
    }
    if (is_inexact(a) && is_exact(b)) {
        int c = cmp_exact_vs_double(b, scm_to_double(a, "<"));
        return (c == 2) ? 2 : -c;
    }
    double da = scm_to_double(a, "<");
    double db = scm_to_double(b, "<");
    if (std::isnan(da) || std::isnan(db)) return 2;
    return (da < db) ? -1 : (da > db ? 1 : 0);
}

bool scm_num_eq(SCM a, SCM b) {
    if (a == b) {
        if (!is_number(a)) vm().wrong_type_arg("=", 1, a, "number");
        if (is_real_obj(a) && std::isnan(as_obj<RealObj>(a)->val)) return false;
        if (is_complex_obj(a)) {
            auto* c = as_obj<ComplexObj>(a);
            if (std::isnan(c->real) || std::isnan(c->imag)) return false;
        }
        return true;
    }
    if (!is_number(a)) vm().wrong_type_arg("=", 1, a, "number");
    if (!is_number(b)) vm().wrong_type_arg("=", 2, b, "number");
    if (is_complex_obj(a) || is_complex_obj(b)) {
        auto ca = scm_to_complex(a, "=");
        auto cb = scm_to_complex(b, "=");
        if (ca.imag() != cb.imag()) return false;
        if (ca.imag() == 0.0 && cb.imag() == 0.0) {
            return scm_num_cmp(is_complex_obj(a) ? vm().make_real(ca.real()) : a,
                               is_complex_obj(b) ? vm().make_real(cb.real()) : b) == 0;
        }
        return ca.real() == cb.real();
    }
    return scm_num_cmp(a, b) == 0;
}

// ============================================================================
// Integer Division, GCD, LCM, Bitwise
// ============================================================================

static SCM extract_integer_as_exact(SCM x, const char* subr, int pos, bool& was_inexact) {
    if (is_exact_integer(x)) {
        was_inexact = false;
        return x;
    }
    if (is_real_obj(x)) {
        double d = as_obj<RealObj>(x)->val;
        if (std::isfinite(d) && std::trunc(d) == d) {
            was_inexact = true;
            return scm_inexact_to_exact(x);
        }
    }
    vm().wrong_type_arg(subr, pos, x, "integer");
}

SCM scm_quotient(SCM a, SCM b) {
    if (a.is_fixnum() && b.is_fixnum()) {
        int64_t vb = b.to_fixnum();
        if (vb == 0) vm().num_overflow("quotient");
        return vm().make_integer(a.to_fixnum() / vb);
    }
    if (!is_exact_integer(a)) vm().wrong_type_arg("quotient", 1, a, "integer");
    if (!is_exact_integer(b)) vm().wrong_type_arg("quotient", 2, b, "integer");
    uint64_t sa = 0, sb = 0;
    BigIntView za = scm_to_bigint_view(a, sa, "quotient", 1);
    BigIntView zb = scm_to_bigint_view(b, sb, "quotient", 2);
    if (zb.is_zero()) vm().num_overflow("quotient");
    return scm_from_bigint(BigInt::tdiv_q(za, zb));
}

SCM scm_remainder(SCM a, SCM b) {
    if (a.is_fixnum() && b.is_fixnum()) {
        int64_t vb = b.to_fixnum();
        if (vb == 0) vm().num_overflow("remainder");
        return SCM::from_fixnum(a.to_fixnum() % vb);
    }
    if (is_bignum(a) && b.is_fixnum()) {
        int64_t vb = b.to_fixnum();
        if (vb == 0) vm().num_overflow("remainder");
        return vm().make_integer(BigInt::tdiv_r_si(as_obj<BignumObj>(a)->val, vb));
    }
    if (!is_exact_integer(a)) vm().wrong_type_arg("remainder", 1, a, "integer");
    if (!is_exact_integer(b)) vm().wrong_type_arg("remainder", 2, b, "integer");
    uint64_t sa = 0, sb = 0;
    BigIntView za = scm_to_bigint_view(a, sa, "remainder", 1);
    BigIntView zb = scm_to_bigint_view(b, sb, "remainder", 2);
    if (zb.is_zero()) vm().num_overflow("remainder");
    return scm_from_bigint(BigInt::tdiv_r(za, zb));
}

SCM scm_modulo(SCM a, SCM b) {
    if (a.is_fixnum() && b.is_fixnum()) {
        int64_t va = a.to_fixnum(), vb = b.to_fixnum();
        if (vb == 0) vm().num_overflow("modulo");
        int64_t r = va % vb;
        if (r != 0 && ((va < 0) != (vb < 0))) r += vb;
        return SCM::from_fixnum(r);
    }
    if (is_bignum(a) && b.is_fixnum()) {
        int64_t vb = b.to_fixnum();
        if (vb == 0) vm().num_overflow("modulo");
        int64_t r = BigInt::tdiv_r_si(as_obj<BignumObj>(a)->val, vb);
        if (r != 0 && ((r < 0) != (vb < 0))) r += vb;
        return vm().make_integer(r);
    }
    if (!is_exact_integer(a)) vm().wrong_type_arg("modulo", 1, a, "integer");
    if (!is_exact_integer(b)) vm().wrong_type_arg("modulo", 2, b, "integer");
    uint64_t sa = 0, sb = 0;
    BigIntView za = scm_to_bigint_view(a, sa, "modulo", 1);
    BigIntView zb = scm_to_bigint_view(b, sb, "modulo", 2);
    if (zb.is_zero()) vm().num_overflow("modulo");
    return scm_from_bigint(BigInt::fdiv_r(za, zb));
}

// Note: GNU Guile 1.8.8 scm_gcd / scm_lcm require exact integers for 2+ args
// (matching exact-integer-operation-domain.scm & oracle_diff.py); only the
// 1-arg degenerate path accepts finite integer-valued flonums.
SCM scm_gcd(SCM a, SCM b) {
    if (a.is_fixnum() && b.is_fixnum()) {
        uint64_t ua = a.to_fixnum() >= 0 ? static_cast<uint64_t>(a.to_fixnum()) : static_cast<uint64_t>(-a.to_fixnum());
        uint64_t ub = b.to_fixnum() >= 0 ? static_cast<uint64_t>(b.to_fixnum()) : static_cast<uint64_t>(-b.to_fixnum());
        if (ua == 0) return vm().make_uinteger(ub);
        if (ub == 0) return vm().make_uinteger(ua);
        unsigned sa = static_cast<unsigned>(std::countr_zero(ua));
        unsigned sb = static_cast<unsigned>(std::countr_zero(ub));
        unsigned sh = std::min(sa, sb);
        ua >>= sa; ub >>= sb;
        while (ua != ub) {
            if (ua > ub) { ua -= ub; ua >>= std::countr_zero(ua); }
            else         { ub -= ua; ub >>= std::countr_zero(ub); }
        }
        return vm().make_uinteger(ua << sh);
    }
    if (!is_exact_integer(a)) vm().wrong_type_arg("gcd", 1, a, "integer");
    if (!is_exact_integer(b)) vm().wrong_type_arg("gcd", 2, b, "integer");
    uint64_t sa = 0, sb = 0;
    BigIntView za = scm_to_bigint_view(a, sa, "gcd", 1);
    BigIntView zb = scm_to_bigint_view(b, sb, "gcd", 2);
    return scm_from_bigint(BigInt::gcd(za, zb));
}

SCM scm_lcm(SCM a, SCM b) {
    if (!is_exact_integer(a)) vm().wrong_type_arg("lcm", 1, a, "integer");
    if (!is_exact_integer(b)) vm().wrong_type_arg("lcm", 2, b, "integer");
    uint64_t sa = 0, sb = 0;
    BigIntView za = scm_to_bigint_view(a, sa, "lcm", 1);
    BigIntView zb = scm_to_bigint_view(b, sb, "lcm", 2);
    return scm_from_bigint(BigInt::lcm(za, zb));
}

SCM scm_logand(SCM a, SCM b) {
    if (a.is_fixnum() && b.is_fixnum()) {
        return SCM::from_fixnum(a.to_fixnum() & b.to_fixnum());
    }
    uint64_t sa = 0, sb = 0;
    BigIntView za = scm_to_bigint_view(a, sa, "logand", 1);
    BigIntView zb = scm_to_bigint_view(b, sb, "logand", 2);
    return scm_from_bigint(BigInt::bit_and(za, zb));
}

SCM scm_logior(SCM a, SCM b) {
    if (a.is_fixnum() && b.is_fixnum()) {
        return SCM::from_fixnum(a.to_fixnum() | b.to_fixnum());
    }
    uint64_t sa = 0, sb = 0;
    BigIntView za = scm_to_bigint_view(a, sa, "logior", 1);
    BigIntView zb = scm_to_bigint_view(b, sb, "logior", 2);
    return scm_from_bigint(BigInt::bit_ior(za, zb));
}

SCM scm_logxor(SCM a, SCM b) {
    if (a.is_fixnum() && b.is_fixnum()) {
        return SCM::from_fixnum(a.to_fixnum() ^ b.to_fixnum());
    }
    uint64_t sa = 0, sb = 0;
    BigIntView za = scm_to_bigint_view(a, sa, "logxor", 1);
    BigIntView zb = scm_to_bigint_view(b, sb, "logxor", 2);
    return scm_from_bigint(BigInt::bit_xor(za, zb));
}

SCM scm_lognot(SCM a) {
    if (a.is_fixnum()) return SCM::from_fixnum(~a.to_fixnum());
    uint64_t sa = 0;
    BigIntView za = scm_to_bigint_view(a, sa, "lognot", 1);
    return scm_from_bigint(BigInt::bit_not(za));
}

SCM scm_ash(SCM n, SCM count) {
    if (!is_exact_integer(n)) vm().wrong_type_arg("ash", 1, n, "exact integer");
    if (!is_exact_integer(count)) vm().wrong_type_arg("ash", 2, count, "exact integer");
    if (n.is_fixnum() && n.to_fixnum() == 0) return n;
    if (is_bignum(count)) {
        const auto& cb = as_obj<BignumObj>(count)->val;
        if (!cb.fits_i64()) {
            if (cb.is_neg()) {
                bool n_neg = n.is_fixnum() ? (n.to_fixnum() < 0) : as_obj<BignumObj>(n)->val.is_neg();
                return SCM::from_fixnum(n_neg ? -1 : 0);
            }
            vm().num_overflow("ash");
        }
    }
    int64_t cnt = scm_to_int64(count, "ash", 2);
    if (n.is_fixnum()) {
        int64_t vn = n.to_fixnum();
        if (cnt == 0 || vn == 0) return n;
        if (cnt < 0) {
            uint64_t rsh = static_cast<uint64_t>(-(cnt + 1)) + 1ULL;
            if (rsh >= 63) return SCM::from_fixnum(vn < 0 ? -1 : 0);
            return SCM::from_fixnum(vn >> rsh);
        }
        if (cnt < 61) {
            uint64_t u = static_cast<uint64_t>(vn) << cnt;
            int64_t r = static_cast<int64_t>(u);
            // Check no overflow by shifting back
            if ((r >> cnt) == vn && SCM::fits_fixnum(r)) return SCM::from_fixnum(r);
        }
    }
    uint64_t sn = 0;
    BigIntView zn = scm_to_bigint_view(n, sn, "ash", 1);
    if (cnt >= 0) {
        if (cnt > 100000000LL) vm().num_overflow("ash");
        try {
            return scm_from_bigint(BigInt::mul_2exp(zn, static_cast<size_t>(cnt)));
        } catch (const std::overflow_error&) {
            vm().num_overflow("ash");
        } catch (const std::bad_alloc&) {
            vm().num_overflow("ash");
        }
    } else {
        uint64_t rsh = static_cast<uint64_t>(-(cnt + 1)) + 1ULL;
        return scm_from_bigint(BigInt::fdiv_q_2exp(zn, static_cast<size_t>(rsh)));
    }
}

// String <-> Number Parsing & Formatting moved to src/numbers_parse.cpp.

// ============================================================================
// Primitive Registration
// ============================================================================

bool scm_num_even_p(SCM x, const char* subr) {
    bool inx = false;
    SCM ex = extract_integer_as_exact(x, subr, 1, inx);
    if (ex.is_fixnum()) return (ex.to_fixnum() & 1) == 0;
    return as_obj<BignumObj>(ex)->val.is_even();
}

void VM::init_numbers() {
    define("most-positive-fixnum", SCM::from_fixnum(SCM::FIXNUM_MAX));
    define("most-negative-fixnum", SCM::from_fixnum(SCM::FIXNUM_MIN));

    define_proc("number?", 1, 0, false, [](const SCM* a, size_t) -> SCM { return SCM::from_bool(is_number(a[0])); });
    define_proc("complex?", 1, 0, false, [](const SCM* a, size_t) -> SCM { return SCM::from_bool(is_number(a[0])); });
    define_proc("real?", 1, 0, false, [](const SCM* a, size_t) -> SCM { return SCM::from_bool(is_real_number(a[0])); });
    define_proc("rational?", 1, 0, false, [](const SCM* a, size_t) -> SCM { return SCM::from_bool(is_rational_number(a[0])); });
    define_proc("integer?", 1, 0, false, [](const SCM* a, size_t) -> SCM { return SCM::from_bool(is_integer_number(a[0])); });
    define_proc("exact?", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_number(a[0])) wrong_type_arg("exact?", 1, a[0], "number");
        return SCM::from_bool(is_exact(a[0]));
    });
    define_proc("inexact?", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_number(a[0])) wrong_type_arg("inexact?", 1, a[0], "number");
        return SCM::from_bool(is_inexact(a[0]));
    });
    define_proc("inf?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        if (is_real_obj(a[0])) return SCM::from_bool(std::isinf(as_obj<RealObj>(a[0])->val));
        if (is_complex_obj(a[0])) {
            auto* c = as_obj<ComplexObj>(a[0]);
            return SCM::from_bool(std::isinf(c->real) || std::isinf(c->imag));
        }
        return SCM_BOOL_F;
    });
    define_proc("nan?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        if (is_real_obj(a[0])) return SCM::from_bool(std::isnan(as_obj<RealObj>(a[0])->val));
        if (is_complex_obj(a[0])) {
            auto* c = as_obj<ComplexObj>(a[0]);
            return SCM::from_bool(std::isnan(c->real) || std::isnan(c->imag));
        }
        return SCM_BOOL_F;
    });
    define_proc("finite?", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_number(a[0])) wrong_type_arg("finite?", 1, a[0], "number");
        if (is_real_obj(a[0])) return SCM::from_bool(std::isfinite(as_obj<RealObj>(a[0])->val));
        if (is_complex_obj(a[0])) {
            auto* c = as_obj<ComplexObj>(a[0]);
            return SCM::from_bool(std::isfinite(c->real) && std::isfinite(c->imag));
        }
        return SCM_BOOL_T;
    });

    num_detail::define_generic_unary(*this, "zero?", [this](SCM x, SubrObj* so) -> SCM {
        if (!is_number(x)) {
            if (so && so->generic.is_true()) return goops_apply_generic(so->generic, &x, 1);
            wrong_type_arg("zero?", 1, x, "number");
        }
        return SCM::from_bool(scm_num_eq(x, SCM::from_fixnum(0)));
    });
    num_detail::define_generic_unary(*this, "positive?", [this](SCM x, SubrObj* so) -> SCM {
        if (!is_real_number(x)) {
            if (so && so->generic.is_true()) return goops_apply_generic(so->generic, &x, 1);
            wrong_type_arg("positive?", 1, x, "real");
        }
        return SCM::from_bool(scm_num_cmp(x, SCM::from_fixnum(0)) == 1);
    });
    num_detail::define_generic_unary(*this, "negative?", [this](SCM x, SubrObj* so) -> SCM {
        if (!is_real_number(x)) {
            if (so && so->generic.is_true()) return goops_apply_generic(so->generic, &x, 1);
            wrong_type_arg("negative?", 1, x, "real");
        }
        return SCM::from_bool(scm_num_cmp(x, SCM::from_fixnum(0)) == -1);
    });
    define_proc("odd?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(!scm_num_even_p(a[0], "odd?"));
    });
    define_proc("even?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(scm_num_even_p(a[0], "even?"));
    });

    // Variadic arithmetic (primitive-generic capable, raw_varargs = zero rest-list boxing!)
    subr_add = define_proc("+", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (nargs == 2 && a[0].is_fixnum() && a[1].is_fixnum()) {
            int64_t r;
            if (!__builtin_add_overflow(a[0].to_fixnum(), a[1].to_fixnum(), &r) && SCM::fits_fixnum(r)) {
                return SCM::from_fixnum(r);
            }
            return scm_num_add(a[0], a[1]);
        }
        if (nargs == 0) return SCM::from_fixnum(0);
        SCM acc = a[0];
        if (nargs == 1) {
            if (!is_number(acc)) {
                if (as_obj<SubrObj>(subr_add)->generic.is_true()) {
                    return goops_apply_generic(as_obj<SubrObj>(subr_add)->generic, &acc, 1);
                }
                wrong_type_arg("+", 1, acc, "number");
            }
            return acc;
        }
        HandleScope hs(heap_);
        Handle h_acc = hs.create(a[0]);
        SafeArgSpan args_span(heap_, a, nargs);
        for (size_t i = 1; i < nargs; ++i) {
            SCM cur = args_span[i];
            if ((!is_number(h_acc.get()) || !is_number(cur)) && as_obj<SubrObj>(subr_add)->generic.is_true()) {
                args_span.materialize();
                SCM gargs[2] = {h_acc.get(), args_span[i]};
                h_acc.set(goops_apply_generic(as_obj<SubrObj>(subr_add)->generic, gargs, 2));
            } else {
                if (i == 1 && !is_number(h_acc.get())) wrong_type_arg("+", 1, h_acc.get(), "number");
                if (!is_number(cur)) wrong_type_arg("+", static_cast<int>(i + 1), cur, "number");
                h_acc.set(scm_num_add(h_acc.get(), cur));
            }
        }
        return h_acc.get();
    });
    as_obj<SubrObj>(subr_add)->generic_capable = true;
    as_obj<SubrObj>(subr_add)->raw_varargs = true;

    subr_sub = define_proc("-", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (nargs == 2 && a[0].is_fixnum() && a[1].is_fixnum()) {
            int64_t r;
            if (!__builtin_sub_overflow(a[0].to_fixnum(), a[1].to_fixnum(), &r) && SCM::fits_fixnum(r)) {
                return SCM::from_fixnum(r);
            }
            return scm_num_sub(a[0], a[1]);
        }
        if (nargs == 1) {
            if (!is_number(a[0])) {
                if (as_obj<SubrObj>(subr_sub)->generic.is_true()) {
                    return goops_apply_generic(as_obj<SubrObj>(subr_sub)->generic, a, 1);
                }
                wrong_type_arg("-", 1, a[0], "number");
            }
            return scm_num_neg(a[0]);
        }
        HandleScope hs(heap_);
        Handle h_acc = hs.create(a[0]);
        SafeArgSpan args_span(heap_, a, nargs);
        for (size_t i = 1; i < nargs; ++i) {
            SCM cur = args_span[i];
            if ((!is_number(h_acc.get()) || !is_number(cur)) && as_obj<SubrObj>(subr_sub)->generic.is_true()) {
                args_span.materialize();
                SCM gargs[2] = {h_acc.get(), args_span[i]};
                h_acc.set(goops_apply_generic(as_obj<SubrObj>(subr_sub)->generic, gargs, 2));
            } else {
                if (i == 1 && !is_number(h_acc.get())) wrong_type_arg("-", 1, h_acc.get(), "number");
                if (!is_number(cur)) wrong_type_arg("-", static_cast<int>(i + 1), cur, "number");
                h_acc.set(scm_num_sub(h_acc.get(), cur));
            }
        }
        return h_acc.get();
    });
    as_obj<SubrObj>(subr_sub)->generic_capable = true;
    as_obj<SubrObj>(subr_sub)->raw_varargs = true;

    subr_mul = define_proc("*", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (nargs == 2 && a[0].is_fixnum() && a[1].is_fixnum()) {
            int64_t r;
            if (!__builtin_mul_overflow(a[0].to_fixnum(), a[1].to_fixnum(), &r) && SCM::fits_fixnum(r)) {
                return SCM::from_fixnum(r);
            }
            return scm_num_mul(a[0], a[1]);
        }
        if (nargs == 0) return SCM::from_fixnum(1);
        SCM acc = a[0];
        if (nargs == 1) {
            if (!is_number(acc)) {
                if (as_obj<SubrObj>(subr_mul)->generic.is_true()) {
                    return goops_apply_generic(as_obj<SubrObj>(subr_mul)->generic, &acc, 1);
                }
                wrong_type_arg("*", 1, acc, "number");
            }
            return acc;
        }
        HandleScope hs(heap_);
        Handle h_acc = hs.create(acc);
        SafeArgSpan args_span(heap_, a, nargs);
        for (size_t i = 1; i < nargs; ++i) {
            SCM cur = args_span[i];
            if ((!is_number(h_acc.get()) || !is_number(cur)) && as_obj<SubrObj>(subr_mul)->generic.is_true()) {
                args_span.materialize();
                SCM gargs[2] = {h_acc.get(), args_span[i]};
                h_acc.set(goops_apply_generic(as_obj<SubrObj>(subr_mul)->generic, gargs, 2));
            } else {
                if (i == 1 && !is_number(h_acc.get())) wrong_type_arg("*", 1, h_acc.get(), "number");
                if (!is_number(cur)) wrong_type_arg("*", static_cast<int>(i + 1), cur, "number");
                h_acc.set(scm_num_mul(h_acc.get(), cur));
            }
        }
        return h_acc.get();
    });
    as_obj<SubrObj>(subr_mul)->generic_capable = true;
    as_obj<SubrObj>(subr_mul)->raw_varargs = true;

    subr_div = define_proc("/", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (nargs == 1) {
            if (!is_number(a[0])) {
                if (as_obj<SubrObj>(subr_div)->generic.is_true()) {
                    return goops_apply_generic(as_obj<SubrObj>(subr_div)->generic, a, 1);
                }
                wrong_type_arg("/", 1, a[0], "number");
            }
            return scm_num_div(SCM::from_fixnum(1), a[0]);
        }
        HandleScope hs(heap_);
        Handle h_acc = hs.create(a[0]);
        SafeArgSpan args_span(heap_, a, nargs);
        for (size_t i = 1; i < nargs; ++i) {
            SCM cur = args_span[i];
            if ((!is_number(h_acc.get()) || !is_number(cur)) && as_obj<SubrObj>(subr_div)->generic.is_true()) {
                args_span.materialize();
                SCM gargs[2] = {h_acc.get(), args_span[i]};
                h_acc.set(goops_apply_generic(as_obj<SubrObj>(subr_div)->generic, gargs, 2));
            } else {
                if (i == 1 && !is_number(h_acc.get())) wrong_type_arg("/", 1, h_acc.get(), "number");
                if (!is_number(cur)) wrong_type_arg("/", static_cast<int>(i + 1), cur, "number");
                h_acc.set(scm_num_div(h_acc.get(), cur));
            }
        }
        return h_acc.get();
    });
    as_obj<SubrObj>(subr_div)->generic_capable = true;
    as_obj<SubrObj>(subr_div)->raw_varargs = true;

    define_proc("1+", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_number(a[0])) {
            if (as_obj<SubrObj>(subr_add)->generic.is_true()) {
                SCM args[2] = {a[0], SCM::from_fixnum(1)};
                return goops_apply_generic(as_obj<SubrObj>(subr_add)->generic, args, 2);
            }
            wrong_type_arg("1+", 1, a[0], "number");
        }
        return scm_num_add(a[0], SCM::from_fixnum(1));
    });
    define_proc("1-", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_number(a[0])) {
            if (as_obj<SubrObj>(subr_sub)->generic.is_true()) {
                SCM args[2] = {a[0], SCM::from_fixnum(1)};
                return goops_apply_generic(as_obj<SubrObj>(subr_sub)->generic, args, 2);
            }
            wrong_type_arg("1-", 1, a[0], "number");
        }
        return scm_num_sub(a[0], SCM::from_fixnum(1));
    });

    // Comparisons (primitive-generic capable, raw_varargs)
    subr_num_eq = define_proc("=", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (nargs == 2 && a[0].is_fixnum() && a[1].is_fixnum()) {
            return SCM::from_bool(a[0] == a[1]);
        }
        if (nargs <= 1) return SCM_BOOL_T;
        if (nargs == 2 && (!is_number(a[0]) || !is_number(a[1])) && as_obj<SubrObj>(subr_num_eq)->generic.is_true()) {
            return goops_apply_generic(as_obj<SubrObj>(subr_num_eq)->generic, a, 2);
        }
        SafeArgSpan args_span(heap_, a, nargs);
        SCM prev = args_span[0];
        bool ok = true;
        bool has_gen = as_obj<SubrObj>(subr_num_eq)->generic.is_true();
        for (size_t i = 1; i < nargs; ++i) {
            SCM cur = args_span[i];
            if ((!is_number(prev) || !is_number(cur)) && has_gen) {
                args_span.materialize();
                SCM gargs[2] = {args_span[i - 1], args_span[i]};
                if (goops_apply_generic(as_obj<SubrObj>(subr_num_eq)->generic, gargs, 2).is_false()) ok = false;
                prev = args_span[i];
                continue;
            } else {
                if (i == 1 && !is_number(prev)) wrong_type_arg("=", 1, prev, "number");
                if (!is_number(cur)) wrong_type_arg("=", static_cast<int>(i + 1), cur, "number");
                if (ok && !scm_num_eq(prev, cur)) ok = false;
            }
            prev = cur;
        }
        return SCM::from_bool(ok);
    });
    as_obj<SubrObj>(subr_num_eq)->generic_capable = true;
    as_obj<SubrObj>(subr_num_eq)->raw_varargs = true;

    auto reg_ord = [this](const char* name, SCM& slot, auto pred) {
        slot = define_proc(name, 0, 0, true, [this, name, &slot, pred](const SCM* a, size_t nargs) -> SCM {
            if (nargs == 2 && a[0].is_fixnum() && a[1].is_fixnum()) {
                int64_t x = a[0].to_fixnum(), y = a[1].to_fixnum();
                return SCM::from_bool(pred(x < y ? -1 : (x > y ? 1 : 0)));
            }
            if (nargs <= 1) return SCM_BOOL_T;
            bool has_gen = as_obj<SubrObj>(slot)->generic.is_true();
            if (nargs == 2 && (!is_real_number(a[0]) || !is_real_number(a[1])) && has_gen) {
                return goops_apply_generic(as_obj<SubrObj>(slot)->generic, a, 2);
            }
            SafeArgSpan args_span(heap_, a, nargs);
            SCM prev = args_span[0];
            bool ok = true;
            for (size_t i = 1; i < nargs; ++i) {
                SCM cur = args_span[i];
                if ((!is_real_number(prev) || !is_real_number(cur)) && has_gen) {
                    args_span.materialize();
                    SCM gargs[2] = {args_span[i - 1], args_span[i]};
                    if (goops_apply_generic(as_obj<SubrObj>(slot)->generic, gargs, 2).is_false()) ok = false;
                    prev = args_span[i];
                    continue;
                } else {
                    if (i == 1 && !is_real_number(prev)) wrong_type_arg(name, 1, prev, "real");
                    if (!is_real_number(cur)) wrong_type_arg(name, static_cast<int>(i + 1), cur, "real");
                    if (ok) {
                        int c = scm_num_cmp(prev, cur);
                        if (c == 2 || !pred(c)) ok = false;
                    }
                }
                prev = cur;
            }
            return SCM::from_bool(ok);
        });
        as_obj<SubrObj>(slot)->generic_capable = true;
        as_obj<SubrObj>(slot)->raw_varargs = true;
    };
    reg_ord("<",  subr_num_lt, [](int c) { return c < 0; });
    reg_ord("<=", subr_num_le, [](int c) { return c <= 0; });
    reg_ord(">",  subr_num_gt, [](int c) { return c > 0; });
    reg_ord(">=", subr_num_ge, [](int c) { return c >= 0; });

    num_detail::define_generic_unary(*this, "abs", [this](SCM x, SubrObj* so) -> SCM {
        if (!is_real_number(x)) {
            if (so && so->generic.is_true()) return goops_apply_generic(so->generic, &x, 1);
            wrong_type_arg("abs", 1, x, "real");
        }
        if (is_real_obj(x)) {
            double d = as_obj<RealObj>(x)->val;
            // Intentionally matches GNU Guile 1.8.8 scm_abs (`if (xx < 0.0)`):
            // preserves -0.0 and NaN unchanged across runtime, VM, and ARM64 JIT.
            return (d < 0.0) ? make_real(-d) : x;
        }
        return (scm_num_cmp(x, SCM::from_fixnum(0)) < 0) ? scm_num_neg(x) : x;
    });

    auto reg_minmax = [this](const char* name, bool is_max) {
        define_proc(name, 1, 0, true, [this, name, is_max](const SCM* a, size_t nargs) -> SCM {
            SCM best = a[0];
            if (!is_real_number(best)) wrong_type_arg(name, 1, best, "real");
            bool inexact_seen = is_inexact(best);
            bool nan_seen = is_real_obj(best) && std::isnan(as_obj<RealObj>(best)->val);
            SCM rest = nargs > 1 ? a[1] : SCM_EOL;
            int arg_pos = 2;
            while (is_pair(rest)) {
                SCM cur = car(rest);
                if (!is_real_number(cur)) wrong_type_arg(name, arg_pos, cur, "real");
                ++arg_pos;
                bool cur_inexact = is_inexact(cur);
                if (cur_inexact) inexact_seen = true;
                if (!nan_seen) {
                    int c = scm_num_cmp(cur, best);
                    if (c == 2) nan_seen = true;
                    // GNU Guile 1.8.8 spec lock (minmax-signed-zero-tie.scm): on equal inexact
                    // tie (0.0 vs -0.0), both min and max keep the later inexact operand.
                    else if ((is_max && c > 0) || (!is_max && c < 0) || (c == 0 && cur_inexact)) best = cur;
                }
                rest = cdr(rest);
            }
            if (nan_seen) return make_real(std::numeric_limits<double>::quiet_NaN());
            return (inexact_seen && is_exact(best)) ? scm_exact_to_inexact(best) : best;
        });
    };
    reg_minmax("max", true);
    reg_minmax("min", false);

    define_proc("quotient", 2, 0, false, [](const SCM* a, size_t) -> SCM { return scm_quotient(a[0], a[1]); });
    define_proc("remainder", 2, 0, false, [](const SCM* a, size_t) -> SCM { return scm_remainder(a[0], a[1]); });
    define_proc("modulo", 2, 0, false, [](const SCM* a, size_t) -> SCM { return scm_modulo(a[0], a[1]); });

    {
        SCM s_gcd = define_proc("gcd", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
            if (nargs == 1) {
                // GNU Guile 1.8.8: unary (gcd x) accepts ANY real number (exact int, fraction,
                // float, +/-inf.0, +nan.0) and returns |x| preserving -0.0 sign; rejects non-real complex!
                SCM x = a[0];
                if (is_exact_integer(x) || is_fraction(x)) {
                    return (scm_num_cmp(x, SCM::from_fixnum(0)) < 0) ? scm_num_neg(x) : x;
                }
                if (is_real_obj(x)) {
                    double d = as_obj<RealObj>(x)->val;
                    return (d < 0.0) ? make_real(-d) : x;
                }
                wrong_type_arg("gcd", 1, x, "real");
            }
            if (nargs == 2) return scm_gcd(a[0], a[1]);
            HandleScope hs(heap_);
            SafeArgSpan safe(heap_, a, nargs);
            safe.materialize();
            Handle h_acc = hs.create(SCM::from_fixnum(0));
            for (size_t i = 0; i < safe.size(); ++i) {
                SCM xi = safe[i];
                if (!is_exact_integer(xi)) {
                    wrong_type_arg("gcd", static_cast<int>(i + 1), xi, "integer");
                }
                h_acc.set(scm_gcd(h_acc.get(), xi));
            }
            return h_acc.get();
        });
        as_obj<SubrObj>(s_gcd)->raw_varargs = true;
    }
    {
        SCM s_lcm = define_proc("lcm", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
            if (nargs == 1) {
                SCM x = a[0];
                if (is_exact_integer(x)) {
                    return (scm_num_cmp(x, SCM::from_fixnum(0)) < 0) ? scm_num_neg(x) : x;
                }
                // GNU Guile 1.8.8 spec lock: (lcm -6.0) throws wrong-type-arg (unlike (gcd -6.0) => 6.0).
                wrong_type_arg("lcm", 1, x, "integer");
            }
            if (nargs == 2) return scm_lcm(a[0], a[1]);
            HandleScope hs(heap_);
            SafeArgSpan safe(heap_, a, nargs);
            safe.materialize();
            Handle h_acc = hs.create(SCM::from_fixnum(1));
            for (size_t i = 0; i < safe.size(); ++i) {
                SCM xi = safe[i];
                if (!is_exact_integer(xi)) {
                    wrong_type_arg("lcm", static_cast<int>(i + 1), xi, "integer");
                }
                h_acc.set(scm_lcm(h_acc.get(), xi));
            }
            return h_acc.get();
        });
        as_obj<SubrObj>(s_lcm)->raw_varargs = true;
    }

    define_proc("numerator", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        SCM x = a[0];
        if (is_exact_integer(x)) return x;
        if (is_fraction(x)) return as_obj<FractionObj>(x)->num;
        if (is_real_obj(x)) {
            double d = as_obj<RealObj>(x)->val;
            if (!std::isfinite(d)) out_of_range("numerator", x);
            SCM ex = scm_inexact_to_exact(x);
            return scm_exact_to_inexact(is_fraction(ex) ? as_obj<FractionObj>(ex)->num : ex);
        }
        wrong_type_arg("numerator", 1, x, "rational");
    });
    define_proc("denominator", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        SCM x = a[0];
        if (is_exact_integer(x)) return SCM::from_fixnum(1);
        if (is_fraction(x)) return as_obj<FractionObj>(x)->den;
        if (is_real_obj(x)) {
            double d = as_obj<RealObj>(x)->val;
            if (!std::isfinite(d)) out_of_range("denominator", x);
            SCM ex = scm_inexact_to_exact(x);
            return scm_exact_to_inexact(is_fraction(ex) ? as_obj<FractionObj>(ex)->den : SCM::from_fixnum(1));
        }
        wrong_type_arg("denominator", 1, x, "rational");
    });

    enum class RoundMode : uint8_t { Floor = 0, Ceiling = 1, Truncate = 2, Round = 3 };
    auto reg_round_op = [this](const char* name, RoundMode mode) {
        define_proc(name, 1, 0, false, [this, name, mode](const SCM* a, size_t) -> SCM {
            SCM x = a[0];
            if (is_exact_integer(x)) return x;
            if (is_fraction(x)) {
                auto* f = as_obj<FractionObj>(x);
                uint64_t sn = 0, sd = 0;
                BigIntView n = scm_to_bigint_view(f->num, sn, name, 1);
                BigIntView d = scm_to_bigint_view(f->den, sd, name, 1);
                BigInt q;
                if (mode == RoundMode::Floor) q = BigInt::fdiv_q(n, d);
                else if (mode == RoundMode::Ceiling) q = BigInt::cdiv_q(n, d);
                else if (mode == RoundMode::Truncate) q = BigInt::tdiv_q(n, d);
                else {
                    BigInt r;
                    BigInt::fdiv_qr(n, d, q, r);
                    r = BigInt::mul_2exp(r, 1);
                    int cmp = BigInt::cmp(r, d);
                    if (cmp > 0 || (cmp == 0 && q.is_odd())) {
                        q = BigInt::add_ui(q, 1);
                    }
                }
                return scm_from_bigint(std::move(q));
            }
            if (is_real_obj(x)) {
                double d = as_obj<RealObj>(x)->val;
                if (!std::isfinite(d)) return x;
                if (mode == RoundMode::Floor) return make_real(std::floor(d));
                if (mode == RoundMode::Ceiling) return make_real(std::ceil(d));
                if (mode == RoundMode::Truncate) return make_real(std::trunc(d));
                if (d == 0.0) return x; // preserve -0.0 when already integral zero
                double r = std::nearbyint(d); // round ties to even
                if (r == 0.0) r = 0.0; // Guile 1.8 returns +0.0 for (round -0.5)
                return make_real(r);
            }
            wrong_type_arg(name, 1, x, "real");
        });
    };
    reg_round_op("floor", RoundMode::Floor);
    reg_round_op("ceiling", RoundMode::Ceiling);
    reg_round_op("truncate", RoundMode::Truncate);
    reg_round_op("round", RoundMode::Round);

    init_numbers_trans();
}

} // namespace guile
