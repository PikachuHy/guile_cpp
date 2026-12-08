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
#include <algorithm>
#include <bit>

namespace guile {

using namespace num_detail;

namespace {


struct ScaledExact {
    double mant = 0.0; // in [0.5, 2.0] when non-zero
    int64_t exp2 = 0;  // |x| ~= mant * 2^exp2
    bool neg = false;
    bool zero = false;
};

double bigint_top_mantissa(BigIntView v, int64_t& exp2) {
    size_t nb = v.bit_length_abs();
    exp2 = static_cast<int64_t>(nb);
    if (nb == 0) return 0.0;
    uint64_t hi = v.limbs[v.len - 1];
    unsigned lz = detail::clz64(hi);
    uint64_t top = (v.len == 1)
        ? (hi << lz)
        : ((lz == 0) ? hi : ((hi << lz) | (v.limbs[v.len - 2] >> (64 - lz))));
    return static_cast<double>(top) * 0x1p-64;
}

ScaledExact scale_exact_real(SCM x, const char* subr, int pos) {
    ScaledExact out;
    if (x.is_fixnum()) {
        int64_t v = x.to_fixnum();
        if (v == 0) { out.zero = true; return out; }
        int e = 0;
        out.neg = v < 0;
        out.mant = std::frexp(std::fabs(static_cast<double>(v)), &e);
        out.exp2 = e;
        return out;
    }
    if (is_bignum(x)) {
        BigIntView v = as_obj<BignumObj>(x)->val.view();
        if (v.is_zero()) { out.zero = true; return out; }
        out.neg = v.neg;
        out.mant = bigint_top_mantissa(v, out.exp2);
        return out;
    }
    if (is_fraction(x)) {
        auto* f = as_obj<FractionObj>(x);
        uint64_t sn = 0, sd = 0;
        BigIntView zn = scm_to_bigint_view(f->num, sn, subr, pos);
        BigIntView zd = scm_to_bigint_view(f->den, sd, subr, pos);
        if (zn.is_zero()) { out.zero = true; return out; }
        int64_t en = 0, ed = 0;
        double mn = bigint_top_mantissa(zn, en);
        double md = bigint_top_mantissa(zd, ed);
        out.neg = zn.neg != zd.neg;
        out.mant = mn / md;
        out.exp2 = en - ed;
        return out;
    }
    double d = scm_to_double(x, subr, pos);
    if (d == 0.0) { out.zero = true; out.neg = std::signbit(d); return out; }
    int e = 0;
    out.neg = d < 0.0;
    out.mant = std::frexp(std::fabs(d), &e);
    out.exp2 = e;
    return out;
}

double pow_real_scm(SCM a, SCM b, const char* subr) {
    double da = scm_to_double(a, subr, 1);
    double db = scm_to_double(b, subr, 2);
    if ((is_bignum(a) || is_fraction(a)) &&
        (!std::isfinite(da) || std::fabs(da) < std::numeric_limits<double>::min())) {
        ScaledExact s = scale_exact_real(a, subr, 1);
        if (!s.zero) {
            if (db == 0.0) return 1.0;
            if (std::isnan(db)) return db;
            double log2_abs_a = std::log2(s.mant) + static_cast<double>(s.exp2);
            if (std::isinf(db)) {
                bool gt1 = log2_abs_a > 0.0;
                return ((db > 0.0) == gt1) ? std::numeric_limits<double>::infinity() : 0.0;
            }
            if (s.neg) {
                if (std::trunc(db) != db) return std::numeric_limits<double>::quiet_NaN();
                double mag = std::exp2(db * log2_abs_a);
                bool odd = (std::fmod(std::fabs(db), 2.0) == 1.0);
                return odd ? -mag : mag;
            }
            return std::exp2(db * log2_abs_a);
        }
    }
    return std::pow(da, db);
}

static inline bool needs_exact_scaling(SCM x, double d) noexcept {
    return (is_bignum(x) || is_fraction(x)) &&
           (!std::isfinite(d) || std::fabs(d) < std::numeric_limits<double>::min());
}

static inline bool is_finite_real_scm(SCM x) {
    if (is_exact(x)) return true;
    return is_real_obj(x) && std::isfinite(as_obj<RealObj>(x)->val);
}

double atan2_real_scm(SCM y, SCM x, const char* subr) {
    double dy = scm_to_double(y, subr, 1);
    double dx = scm_to_double(x, subr, 2);
    bool y_exact = is_bignum(y) || is_fraction(y);
    bool x_exact = is_bignum(x) || is_fraction(x);
    if ((y_exact || x_exact) &&
        (!std::isfinite(dy) || !std::isfinite(dx) ||
         needs_exact_scaling(y, dy) || needs_exact_scaling(x, dx))) {
        if (std::isnan(dy) || std::isnan(dx)) return std::atan2(dy, dx);
        bool y_inexact_inf = !y_exact && std::isinf(dy);
        bool x_inexact_inf = !x_exact && std::isinf(dx);
        if (y_inexact_inf && x_exact) {
            ScaledExact sx = scale_exact_real(x, subr, 2);
            return std::atan2(dy, sx.zero ? 0.0 : (sx.neg ? -1.0 : 1.0));
        }
        if (x_inexact_inf && y_exact) {
            ScaledExact sy = scale_exact_real(y, subr, 1);
            return std::atan2(sy.zero ? 0.0 : (sy.neg ? -1.0 : 1.0), dx);
        }
        if (!y_inexact_inf && !x_inexact_inf) {
            ScaledExact sy = scale_exact_real(y, subr, 1);
            ScaledExact sx = scale_exact_real(x, subr, 2);
            if (sy.zero && sx.zero) return std::atan2(dy, dx);
            if (sy.zero) return std::atan2(sy.neg ? -0.0 : 0.0, sx.neg ? -1.0 : 1.0);
            if (sx.zero) return std::atan2(sy.neg ? -1.0 : 1.0, sx.neg ? -0.0 : 0.0);
            int64_t emax = std::max(sy.exp2, sx.exp2);
            int64_t ey = sy.exp2 - emax;
            int64_t ex = sx.exp2 - emax;
            double ry = (ey < -1100) ? 0.0 : std::ldexp(sy.mant, static_cast<int>(ey));
            double rx = (ex < -1100) ? 0.0 : std::ldexp(sx.mant, static_cast<int>(ex));
            if (sy.neg) ry = -ry;
            if (sx.neg) rx = -rx;
            return std::atan2(ry, rx);
        }
    }
    return std::atan2(dy, dx);
}

double asinh_real_scm(SCM x, const char* subr) {
    double d = scm_to_double(x, subr, 1);
    if ((is_bignum(x) || is_fraction(x)) && std::isinf(d)) {
        ScaledExact s = scale_exact_real(x, subr, 1);
        if (!s.zero) {
            double r = std::log(s.mant) + static_cast<double>(s.exp2 + 1) * std::log(2.0);
            return s.neg ? -r : r;
        }
    }
    return std::asinh(d);
}

double acosh_real_scm(SCM x, const char* subr) {
    double d = scm_to_double(x, subr, 1);
    if ((is_bignum(x) || is_fraction(x)) && std::isinf(d) && d > 0.0) {
        ScaledExact s = scale_exact_real(x, subr, 1);
        if (!s.zero && !s.neg) {
            return std::log(s.mant) + static_cast<double>(s.exp2 + 1) * std::log(2.0);
        }
    }
    return std::acosh(d);
}

double log_real_scm(SCM x, const char* subr) {
    double d = scm_to_double(x, subr, 1);
    if (needs_exact_scaling(x, d)) {
        ScaledExact s = scale_exact_real(x, subr, 1);
        if (!s.zero) {
            if (s.neg) return std::numeric_limits<double>::quiet_NaN();
            return std::log(s.mant) + static_cast<double>(s.exp2) * std::log(2.0);
        }
    }
    return std::log(d);
}

double log10_real_scm(SCM x, const char* subr) {
    double d = scm_to_double(x, subr, 1);
    if (needs_exact_scaling(x, d)) {
        ScaledExact s = scale_exact_real(x, subr, 1);
        if (!s.zero) {
            if (s.neg) return std::numeric_limits<double>::quiet_NaN();
            return std::log10(s.mant) + static_cast<double>(s.exp2) * std::log10(2.0);
        }
    }
    return std::log10(d);
}

double sqrt_real_scm(SCM x, const char* subr) {
    double d = scm_to_double(x, subr, 1);
    if (needs_exact_scaling(x, d)) {
        ScaledExact s = scale_exact_real(x, subr, 1);
        if (!s.zero) {
            if (s.neg) return std::numeric_limits<double>::quiet_NaN();
            double m = s.mant;
            int64_t e = s.exp2;
            if (e & 1) { m *= 2.0; e -= 1; }
            int64_t he = e >> 1;
            return (he > 2000) ? std::numeric_limits<double>::infinity()
                 : (he < -2000) ? 0.0
                 : std::ldexp(std::sqrt(m), static_cast<int>(he));
        }
    }
    return std::sqrt(d);
}

std::complex<double> complex_log_safe(std::complex<double> z) noexcept {
    double re = z.real(), im = z.imag();
    if (std::isfinite(re) && std::isfinite(im) && std::max(std::fabs(re), std::fabs(im)) > 1e300) {
        return {std::log(std::hypot(re * 0.5, im * 0.5)) + std::log(2.0), std::atan2(im, re)};
    }
    return std::log(z);
}

} // namespace

void VM::init_numbers_trans() {
    auto define_generic_unary = [this](const char* name, auto body) {
        return num_detail::define_generic_unary(*this, name, std::move(body));
    };

    // Transcendentals
    define_proc("exp", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_complex_obj(a[0])) {
            auto* c = as_obj<ComplexObj>(a[0]);
            if (!std::isfinite(c->imag)) {
                // GNU Guile 1.8.8 spec lock: exp(re + ±inf*i) => +nan.0+nan.0i
                // (preserves boot-9.scm (expt 0 1+1i) => +nan.0+nan.0i).
                return make_complex(NAN, NAN);
            }
            auto r = std::exp(scm_to_complex(a[0], "exp"));
            return make_complex(r.real(), r.imag());
        }
        return make_real(std::exp(scm_to_double(a[0], "exp")));
    });
    define_proc("log", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_complex_obj(a[0])) { auto r = complex_log_safe(scm_to_complex(a[0], "log")); return make_complex(r.real(), r.imag()); }
        double d = scm_to_double(a[0], "log");
        if (needs_exact_scaling(a[0], d)) {
            ScaledExact s = scale_exact_real(a[0], "log", 1);
            if (!s.zero) {
                double re = std::log(s.mant) + static_cast<double>(s.exp2) * std::log(2.0);
                if (s.neg) return make_complex(re, M_PI);
                return make_real(re);
            }
        }
        if (d < 0.0) { auto r = std::log(std::complex<double>(d, 0.0)); return make_complex(r.real(), r.imag()); }
        return make_real(std::log(d));
    });
    define_proc("log10", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_complex_obj(a[0])) {
            auto r = complex_log_safe(scm_to_complex(a[0], "log10"));
            double inv_ln10 = 1.0 / std::log(10.0);
            return make_complex(r.real() * inv_ln10, r.imag() * inv_ln10);
        }
        double d = scm_to_double(a[0], "log10");
        if (needs_exact_scaling(a[0], d)) {
            ScaledExact s = scale_exact_real(a[0], "log10", 1);
            if (!s.zero) {
                double re = std::log10(s.mant) + static_cast<double>(s.exp2) * std::log10(2.0);
                if (s.neg) return make_complex(re, M_PI / std::log(10.0));
                return make_real(re);
            }
        }
        if (d < 0.0) { auto r = std::log10(std::complex<double>(d, 0.0)); return make_complex(r.real(), r.imag()); }
        return make_real(std::log10(d));
    });
    define_proc("sin", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_complex_obj(a[0])) { auto r = std::sin(scm_to_complex(a[0], "sin")); return make_complex(r.real(), r.imag()); }
        return make_real(std::sin(scm_to_double(a[0], "sin")));
    });
    define_proc("cos", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_complex_obj(a[0])) { auto r = std::cos(scm_to_complex(a[0], "cos")); return make_complex(r.real(), r.imag()); }
        return make_real(std::cos(scm_to_double(a[0], "cos")));
    });
    define_proc("tan", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_complex_obj(a[0])) { auto r = std::tan(scm_to_complex(a[0], "tan")); return make_complex(r.real(), r.imag()); }
        return make_real(std::tan(scm_to_double(a[0], "tan")));
    });
    define_proc("asin", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_complex_obj(a[0])) { auto r = std::asin(scm_to_complex(a[0], "asin")); return make_complex(r.real(), r.imag()); }
        double d = scm_to_double(a[0], "asin");
        if (d < -1.0 || d > 1.0) { auto r = std::asin(std::complex<double>(d, 0.0)); return make_complex(r.real(), r.imag()); }
        return make_real(std::asin(d));
    });
    define_proc("acos", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_complex_obj(a[0])) { auto r = std::acos(scm_to_complex(a[0], "acos")); return make_complex(r.real(), r.imag()); }
        double d = scm_to_double(a[0], "acos");
        if (d < -1.0 || d > 1.0) { auto r = std::acos(std::complex<double>(d, 0.0)); return make_complex(r.real(), r.imag()); }
        return make_real(std::acos(d));
    });
    define_proc("atan", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (nargs >= 2 && !a[1].is_undefined()) {
            return make_real(atan2_real_scm(a[0], a[1], "atan"));
        }
        if (is_complex_obj(a[0])) { auto r = std::atan(scm_to_complex(a[0], "atan", 1)); return make_complex(r.real(), r.imag()); }
        return make_real(std::atan(scm_to_double(a[0], "atan", 1)));
    });
    define_proc("sinh", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_complex_obj(a[0])) { auto r = std::sinh(scm_to_complex(a[0], "sinh")); return make_complex(r.real(), r.imag()); }
        return make_real(std::sinh(scm_to_double(a[0], "sinh")));
    });
    define_proc("cosh", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_complex_obj(a[0])) { auto r = std::cosh(scm_to_complex(a[0], "cosh")); return make_complex(r.real(), r.imag()); }
        return make_real(std::cosh(scm_to_double(a[0], "cosh")));
    });
    define_proc("tanh", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_complex_obj(a[0])) { auto r = std::tanh(scm_to_complex(a[0], "tanh")); return make_complex(r.real(), r.imag()); }
        return make_real(std::tanh(scm_to_double(a[0], "tanh")));
    });
    define_proc("asinh", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_complex_obj(a[0])) { auto r = std::asinh(scm_to_complex(a[0], "asinh")); return make_complex(r.real(), r.imag()); }
        return make_real(asinh_real_scm(a[0], "asinh"));
    });
    define_proc("acosh", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_complex_obj(a[0])) { auto r = std::acosh(scm_to_complex(a[0], "acosh")); return make_complex(r.real(), r.imag()); }
        double d = scm_to_double(a[0], "acosh");
        if (d < 1.0) { auto r = std::acosh(std::complex<double>(d, 0.0)); return make_complex(r.real(), r.imag()); }
        return make_real(acosh_real_scm(a[0], "acosh"));
    });
    define_proc("atanh", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_complex_obj(a[0])) { auto r = std::atanh(scm_to_complex(a[0], "atanh")); return make_complex(r.real(), r.imag()); }
        double d = scm_to_double(a[0], "atanh");
        if (d <= -1.0 || d >= 1.0) { auto r = std::atanh(std::complex<double>(d, 0.0)); return make_complex(r.real(), r.imag()); }
        return make_real(std::atanh(d));
    });

    define_proc("sqrt", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_complex_obj(a[0])) {
            auto r = std::sqrt(scm_to_complex(a[0], "sqrt"));
            return make_complex(r.real(), r.imag());
        }
        double d = scm_to_double(a[0], "sqrt");
        if ((is_bignum(a[0]) || is_fraction(a[0])) &&
            (!std::isfinite(d) || std::fabs(d) < std::numeric_limits<double>::min())) {
            ScaledExact s = scale_exact_real(a[0], "sqrt", 1);
            if (!s.zero) {
                double m = s.mant;
                int64_t e = s.exp2;
                if (e & 1) { m *= 2.0; e -= 1; }
                int64_t he = e >> 1;
                double r = (he > 2000) ? std::numeric_limits<double>::infinity()
                         : (he < -2000) ? 0.0
                         : std::ldexp(std::sqrt(m), static_cast<int>(he));
                if (s.neg) return make_complex(0.0, r);
                return make_real(r);
            }
        }
        if (d < 0.0) return make_complex(0.0, std::sqrt(-d));
        return make_real(std::sqrt(d));
    });

    define_proc("inf", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return make_real(std::numeric_limits<double>::infinity());
    });
    define_proc("nan", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return make_real(std::numeric_limits<double>::quiet_NaN());
    });
    define_proc("modulo-expt", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        uint64_t sn = 0, sk = 0, sm = 0;
        BigIntView nv = scm_to_bigint_view(a[0], sn, "modulo-expt", 1);
        BigIntView kv = scm_to_bigint_view(a[1], sk, "modulo-expt", 2);
        BigIntView mv = scm_to_bigint_view(a[2], sm, "modulo-expt", 3);
        if (mv.is_zero()) num_overflow("modulo-expt");
        bool neg_m = mv.sgn() < 0;
        BigIntView abs_m = mv.abs_view();
        BigInt base_owned, exp_owned;
        BigIntView base_v = nv, exp_v = kv;
        if (kv.sgn() < 0) {
            if (!BigInt::modinv(nv, abs_m, base_owned)) {
                num_overflow("modulo-expt");
            }
            base_v = base_owned.view();
            exp_owned = BigInt::neg(kv);
            exp_v = exp_owned.view();
        }
        BigInt r = BigInt::powm(base_v, exp_v, abs_m);
        if (neg_m && !r.is_zero()) r = BigInt::sub(r, abs_m);
        return scm_from_bigint(std::move(r));
    });

    auto int_expt_impl = [this](SCM base, SCM exp_scm, const char* subr) -> SCM {
        if (!is_number(base)) wrong_type_arg(subr, 1, base, "number");
        if (!is_exact_integer(exp_scm)) wrong_type_arg(subr, 2, exp_scm, "integer");

        int exp_sgn = 0;
        bool exp_odd = false;
        if (exp_scm.is_fixnum()) {
            int64_t k = exp_scm.to_fixnum();
            exp_sgn = (k > 0) - (k < 0);
            exp_odd = (k & 1) != 0;
        } else {
            const auto& bv = as_obj<BignumObj>(exp_scm)->val;
            exp_sgn = bv.sgn();
            exp_odd = (bv.low_u64() & 1ULL) != 0;
        }

        if (exp_sgn == 0) return SCM::from_fixnum(1);
        if (exp_scm.is_fixnum() && exp_scm.to_fixnum() == 1) return base;
        if (base.is_fixnum()) {
            int64_t b = base.to_fixnum();
            if (b == 0) {
                return SCM::from_fixnum(0);
            }
            if (b == 1) return SCM::from_fixnum(1);
            if (b == -1) return SCM::from_fixnum(exp_odd ? -1 : 1);
        }
        if (is_real_obj(base)) {
            double db = as_obj<RealObj>(base)->val;
            if (db == 1.0) return make_real(1.0);
            if (db == -1.0) return make_real(exp_odd ? -1.0 : 1.0);
            if (db == 0.0) {
                bool neg_res = std::signbit(db) && exp_odd;
                double mag = (exp_sgn > 0) ? 0.0 : std::numeric_limits<double>::infinity();
                return make_real(neg_res ? -mag : mag);
            }
            if (is_bignum(exp_scm)) {
                double r = std::pow(std::fabs(db), scm_to_double(exp_scm, "expt"));
                return make_real((db < 0.0 && exp_odd) ? -r : r);
            }
        }
        if (is_complex_obj(base)) {
            auto* c = as_obj<ComplexObj>(base);
            uint64_t exp_mod8 = 0;
            uint64_t abs_mod4 = 0;
            if (exp_scm.is_fixnum()) {
                int64_t kv = exp_scm.to_fixnum();
                uint64_t ae = (kv < 0) ? (static_cast<uint64_t>(-(kv + 1)) + 1ULL) : static_cast<uint64_t>(kv);
                exp_mod8 = ae & 7ULL;
                abs_mod4 = ae & 3ULL;
            } else {
                uint64_t lo = as_obj<BignumObj>(exp_scm)->val.low_u64();
                exp_mod8 = lo & 7ULL;
                abs_mod4 = lo & 3ULL;
            }
            if (exp_sgn < 0) exp_mod8 = (8ULL - exp_mod8) & 7ULL;
            if (c->real == 0.0 && std::isfinite(c->imag)) {
                uint64_t m = exp_mod8 & 3ULL;
                if (c->imag < 0.0 && (m & 1ULL)) m ^= 2ULL;
                double aimag = std::fabs(c->imag);
                double mag = (aimag == 1.0) ? 1.0 : std::pow(aimag, scm_to_double(exp_scm, "expt"));
                // GNU Guile 1.8.8 complex binary exponentiation yields -0.0 real part when |k| % 4 == 3.
                double re_zero = (abs_mod4 == 3ULL) ? -0.0 : 0.0;
                if (m == 0) return make_real(mag);
                if (m == 1) return make_complex(re_zero, mag);
                if (m == 2) return make_real(-mag);
                return make_complex(re_zero, -mag);
            }
            if (c->imag == 0.0) {
                double r = std::pow(std::fabs(c->real), scm_to_double(exp_scm, "expt"));
                return make_real((c->real < 0.0 && exp_odd) ? -r : r);
            }
            if (is_bignum(exp_scm)) {
                // Exact quadrant for diagonal complex bases (|re| == |im|, arg = k*pi/4)
                if (std::isfinite(c->real) && std::isfinite(c->imag) && std::fabs(c->real) == std::fabs(c->imag)) {
                    uint64_t step8 = (c->real > 0.0) ? (c->imag > 0.0 ? 1ULL : 7ULL)
                                                     : (c->imag > 0.0 ? 3ULL : 5ULL);
                    uint64_t oct = (step8 * exp_mod8) & 7ULL;
                    double r_base = std::hypot(c->real, c->imag);
                    double mag = (r_base == 1.0) ? 1.0 : std::pow(r_base, scm_to_double(exp_scm, "expt"));
                    constexpr double INV_SQRT2 = 0.70710678118654752440;
                    switch (oct) {
                    case 0: return make_real(mag);
                    case 1: return make_complex(mag * INV_SQRT2, mag * INV_SQRT2);
                    case 2: return make_complex(0.0, mag);
                    case 3: return make_complex(-mag * INV_SQRT2, mag * INV_SQRT2);
                    case 4: return make_real(-mag);
                    case 5: return make_complex(-mag * INV_SQRT2, -mag * INV_SQRT2);
                    case 6: return make_complex(0.0, -mag);
                    case 7: return make_complex(mag * INV_SQRT2, -mag * INV_SQRT2);
                    }
                }
                auto r = std::pow(scm_to_complex(base, "expt"), scm_to_double(exp_scm, "expt"));
                return make_complex(r.real(), r.imag());
            }
        }

        int64_t k = scm_to_int64(exp_scm, subr, 2);
        bool neg = k < 0;
        uint64_t e = neg ? (static_cast<uint64_t>(-(k + 1)) + 1ULL) : static_cast<uint64_t>(k);

        if (is_exact_integer(base)) {
            if (base == SCM::from_fixnum(0)) {
                return SCM::from_fixnum(0);
            }
            uint64_t sb = 0;
            BigIntView zb = scm_to_bigint_view(base, sb, subr, 1);
            try {
                SCM res = scm_from_bigint(BigInt::pow_ui(zb, e));
                return neg ? scm_num_div(SCM::from_fixnum(1), res) : res;
            } catch (const std::overflow_error&) {
                num_overflow(subr);
            } catch (const std::bad_alloc&) {
                num_overflow(subr);
            }
        }
        if (is_fraction(base)) {
            auto* f = as_obj<FractionObj>(base);
            uint64_t sn = 0, sd = 0;
            BigIntView zn = scm_to_bigint_view(f->num, sn, subr, 1);
            BigIntView zd = scm_to_bigint_view(f->den, sd, subr, 1);
            try {
                HandleScope hs(heap_);
                Handle h_snum = hs.create(scm_from_bigint(BigInt::pow_ui(zn, e)));
                Handle h_sden = hs.create(scm_from_bigint(BigInt::pow_ui(zd, e)));
                return neg ? make_fraction(h_sden, h_snum) : make_fraction(h_snum, h_sden);
            } catch (const std::overflow_error&) {
                num_overflow(subr);
            } catch (const std::bad_alloc&) {
                num_overflow(subr);
            }
        }
        // Use std::pow for real double bases so negative exponents don't spuriously underflow subnormals!
        if (is_real_obj(base) && e <= (1ULL << 52)) {
            double db = as_obj<RealObj>(base)->val;
            double de = neg ? -static_cast<double>(e) : static_cast<double>(e);
            return make_real(std::pow(db, de));
        }
        // Binary exponentiation for complex or huge exponent
        HandleScope hs(heap_);
        Handle h_acc = hs.create(make_real(1.0));
        Handle h_b = hs.create(base);
        bool inv_first = neg && is_complex_obj(base);
        if (inv_first) {
            h_b.set(scm_num_div(make_real(1.0), h_b.get()));
        }
        while (e > 0) {
            if (e & 1) h_acc.set(scm_num_mul(h_acc.get(), h_b.get()));
            e >>= 1;
            if (e > 0) h_b.set(scm_num_mul(h_b.get(), h_b.get()));
        }
        return (neg && !inv_first) ? scm_num_div(make_real(1.0), h_acc.get()) : h_acc.get();
    };

    define_proc("integer-expt", 2, 0, false, [int_expt_impl](const SCM* a, size_t) -> SCM {
        return int_expt_impl(a[0], a[1], "integer-expt");
    });

    define_proc("expt", 2, 0, false, [this, int_expt_impl](const SCM* a, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_a0 = hs.create(a[0]);
        Handle h_a1 = hs.create(a[1]);
        if (is_exact_integer(h_a1.get())) return int_expt_impl(h_a0.get(), h_a1.get(), "expt");
        if (is_complex_obj(h_a0.get()) || is_complex_obj(h_a1.get())) {
            if (scm_num_eq(h_a0.get(), SCM::from_fixnum(0)) &&
                is_complex_obj(h_a1.get()) && as_obj<ComplexObj>(h_a1.get())->imag != 0.0) {
                return make_complex(NAN, NAN);
            }
            if (!is_complex_obj(h_a0.get())) {
                double da = scm_to_double(h_a0.get(), "expt", 1);
                if (needs_exact_scaling(h_a0.get(), da)) {
                    ScaledExact s = scale_exact_real(h_a0.get(), "expt", 1);
                    if (!s.zero) {
                        std::complex<double> log_a(std::log(s.mant) + static_cast<double>(s.exp2) * std::log(2.0),
                                                   s.neg ? M_PI : 0.0);
                        auto r = std::exp(scm_to_complex(h_a1.get(), "expt", 2) * log_a);
                        return make_complex(r.real(), r.imag());
                    }
                }
            }
            auto r = std::pow(scm_to_complex(h_a0.get(), "expt", 1), scm_to_complex(h_a1.get(), "expt", 2));
            return make_complex(r.real(), r.imag());
        }
        double da = scm_to_double(h_a0.get(), "expt", 1);
        double db = scm_to_double(h_a1.get(), "expt", 2);
        bool neg_base = (is_bignum(h_a0.get()) || is_fraction(h_a0.get()))
                      ? (scm_num_cmp(h_a0.get(), SCM::from_fixnum(0)) < 0)
                      : (da < 0.0);
        if (neg_base && (!std::isfinite(db) || std::trunc(db) != db)) {
            if (needs_exact_scaling(h_a0.get(), da)) {
                ScaledExact s = scale_exact_real(h_a0.get(), "expt", 1);
                if (!s.zero && s.neg) {
                    double re = std::log(s.mant) + static_cast<double>(s.exp2) * std::log(2.0);
                    double m = std::exp(db * re);
                    double th = db * M_PI;
                    return make_complex(m * std::cos(th), m * std::sin(th));
                }
            }
            auto r = std::pow(std::complex<double>(da, 0.0), std::complex<double>(db, 0.0));
            return make_complex(r.real(), r.imag());
        }
        return make_real(pow_real_scm(h_a0.get(), h_a1.get(), "expt"));
    });

    // Complex accessors
    define_proc("make-rectangular", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_real_number(a[0])) wrong_type_arg("make-rectangular", 1, a[0], "real");
        if (!is_real_number(a[1])) wrong_type_arg("make-rectangular", 2, a[1], "real");
        if (a[1].is_fixnum() && a[1].to_fixnum() == 0) return a[0];
        return make_complex(scm_to_double(a[0], "make-rectangular", 1), scm_to_double(a[1], "make-rectangular", 2));
    });
    define_proc("make-polar", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_real_number(a[0])) wrong_type_arg("make-polar", 1, a[0], "real");
        if (!is_real_number(a[1])) wrong_type_arg("make-polar", 2, a[1], "real");
        if (a[1].is_fixnum() && a[1].to_fixnum() == 0) return a[0];
        if (a[0].is_fixnum() && a[0].to_fixnum() == 0 && is_finite_real_scm(a[1])) {
            return is_exact(a[1]) ? SCM::from_fixnum(0) : make_real(0.0);
        }
        double th = scm_to_double(a[1], "make-polar", 2);
        double r = scm_to_double(a[0], "make-polar", 1);
        return make_complex(r * std::cos(th), r * std::sin(th));
    });
    define_generic_unary("real-part", [this](SCM x, SubrObj* so) -> SCM {
        if (is_complex_obj(x)) return make_real(as_obj<ComplexObj>(x)->real);
        if (!is_number(x)) {
            if (so && so->generic.is_true()) return goops_apply_generic(so->generic, &x, 1);
            wrong_type_arg("real-part", 1, x, "number");
        }
        return x;
    });
    define_generic_unary("imag-part", [this](SCM x, SubrObj* so) -> SCM {
        if (is_complex_obj(x)) return make_real(as_obj<ComplexObj>(x)->imag);
        if (is_real_obj(x)) return make_real(0.0);
        if (!is_number(x)) {
            if (so && so->generic.is_true()) return goops_apply_generic(so->generic, &x, 1);
            wrong_type_arg("imag-part", 1, x, "number");
        }
        return SCM::from_fixnum(0);
    });
    define_generic_unary("magnitude", [this](SCM x, SubrObj* so) -> SCM {
        if (is_complex_obj(x)) {
            auto* c = as_obj<ComplexObj>(x);
            return make_real(std::hypot(c->real, c->imag));
        }
        if (is_real_obj(x)) {
            return make_real(std::fabs(as_obj<RealObj>(x)->val));
        }
        if (!is_real_number(x)) {
            if (so && so->generic.is_true()) return goops_apply_generic(so->generic, &x, 1);
            wrong_type_arg("magnitude", 1, x, "number");
        }
        return (scm_num_cmp(x, SCM::from_fixnum(0)) < 0) ? scm_num_neg(x) : x;
    });
    define_generic_unary("angle", [this](SCM x, SubrObj* so) -> SCM {
        if (!is_number(x)) {
            if (so && so->generic.is_true()) return goops_apply_generic(so->generic, &x, 1);
            wrong_type_arg("angle", 1, x, "number");
        }
        if (is_complex_obj(x)) {
            auto* c = as_obj<ComplexObj>(x);
            return make_real(std::atan2(c->imag, c->real));
        }
        if (is_exact_integer(x) || is_fraction(x)) {
            return make_real(scm_num_cmp(x, SCM::from_fixnum(0)) < 0 ? M_PI : 0.0);
        }
        double d = scm_to_double(x, "angle");
        if (std::isnan(d)) return make_real(d);
        return make_real(d < 0.0 ? M_PI : 0.0);
    });

    define_proc("exact->inexact", 1, 0, false, [](const SCM* a, size_t) -> SCM { return scm_exact_to_inexact(a[0]); });
    define_proc("inexact->exact", 1, 0, false, [](const SCM* a, size_t) -> SCM { return scm_inexact_to_exact(a[0]); });

    // Guile 1.8 flonum math subrs ($sqrt, $sin, ...)
    auto reg_dsubr = [this](const char* name, double(*fn)(double)) {
        define_proc(name, 1, 0, false, [this, name, fn](const SCM* a, size_t) -> SCM {
            return make_real(fn(scm_to_double(a[0], name)));
        });
    };
    define_proc("$sqrt", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return make_real(sqrt_real_scm(a[0], "$sqrt"));
    });
    reg_dsubr("$abs",   std::fabs);
    reg_dsubr("$exp",   std::exp);
    define_proc("$log", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return make_real(log_real_scm(a[0], "$log"));
    });
    define_proc("$log10", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return make_real(log10_real_scm(a[0], "$log10"));
    });
    reg_dsubr("$sin",   std::sin);
    reg_dsubr("$cos",   std::cos);
    reg_dsubr("$tan",   std::tan);
    reg_dsubr("$asin",  std::asin);
    reg_dsubr("$acos",  std::acos);
    reg_dsubr("$atan",  std::atan);
    reg_dsubr("$sinh",  std::sinh);
    reg_dsubr("$cosh",  std::cosh);
    reg_dsubr("$tanh",  std::tanh);
    define_proc("$asinh", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return make_real(asinh_real_scm(a[0], "$asinh"));
    });
    define_proc("$acosh", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return make_real(acosh_real_scm(a[0], "$acosh"));
    });
    reg_dsubr("$atanh", std::atanh);
    define_proc("$expt", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        return make_real(pow_real_scm(a[0], a[1], "$expt"));
    });
    define_proc("$atan2", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        return make_real(atan2_real_scm(a[0], a[1], "$atan2"));
    });

    // Bitwise ops (raw_varargs = zero rest-list boxing!)
    {
        SCM s_and = define_proc("logand", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
            if (nargs == 2) return scm_logand(a[0], a[1]);
            if (nargs == 0) return SCM::from_fixnum(-1);
            if (nargs == 1) {
                if (!is_exact_integer(a[0])) wrong_type_arg("logand", 1, a[0], "exact integer");
                return a[0];
            }
            HandleScope hs(heap_);
            SafeArgSpan safe(heap_, a, nargs);
            safe.materialize();
            Handle h_acc = hs.create(SCM::from_fixnum(-1));
            for (size_t i = 0; i < safe.size(); ++i) {
                if (!is_exact_integer(safe[i])) wrong_type_arg("logand", static_cast<int>(i + 1), safe[i], "exact integer");
                h_acc.set(scm_logand(h_acc.get(), safe[i]));
            }
            return h_acc.get();
        });
        as_obj<SubrObj>(s_and)->raw_varargs = true;
    }
    {
        SCM s_ior = define_proc("logior", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
            if (nargs == 2) return scm_logior(a[0], a[1]);
            if (nargs == 0) return SCM::from_fixnum(0);
            if (nargs == 1) {
                if (!is_exact_integer(a[0])) wrong_type_arg("logior", 1, a[0], "exact integer");
                return a[0];
            }
            HandleScope hs(heap_);
            SafeArgSpan safe(heap_, a, nargs);
            safe.materialize();
            Handle h_acc = hs.create(SCM::from_fixnum(0));
            for (size_t i = 0; i < safe.size(); ++i) {
                if (!is_exact_integer(safe[i])) wrong_type_arg("logior", static_cast<int>(i + 1), safe[i], "exact integer");
                h_acc.set(scm_logior(h_acc.get(), safe[i]));
            }
            return h_acc.get();
        });
        as_obj<SubrObj>(s_ior)->raw_varargs = true;
    }
    {
        SCM s_xor = define_proc("logxor", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
            if (nargs == 2) return scm_logxor(a[0], a[1]);
            if (nargs == 0) return SCM::from_fixnum(0);
            if (nargs == 1) {
                if (!is_exact_integer(a[0])) wrong_type_arg("logxor", 1, a[0], "exact integer");
                return a[0];
            }
            HandleScope hs(heap_);
            SafeArgSpan safe(heap_, a, nargs);
            safe.materialize();
            Handle h_acc = hs.create(SCM::from_fixnum(0));
            for (size_t i = 0; i < safe.size(); ++i) {
                if (!is_exact_integer(safe[i])) wrong_type_arg("logxor", static_cast<int>(i + 1), safe[i], "exact integer");
                h_acc.set(scm_logxor(h_acc.get(), safe[i]));
            }
            return h_acc.get();
        });
        as_obj<SubrObj>(s_xor)->raw_varargs = true;
    }
    define_proc("lognot", 1, 0, false, [](const SCM* a, size_t) -> SCM { return scm_lognot(a[0]); });
    define_proc("logtest", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_exact_integer(a[0])) wrong_type_arg("logtest", 1, a[0], "exact integer");
        if (!is_exact_integer(a[1])) wrong_type_arg("logtest", 2, a[1], "exact integer");
        SCM r = scm_logand(a[0], a[1]);
        return SCM::from_bool(!(r.is_fixnum() && r.to_fixnum() == 0));
    });
    define_proc("logbit?", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_exact_integer(a[0])) wrong_type_arg("logbit?", 1, a[0], "exact integer");
        uint64_t scratch = 0;
        BigIntView z = scm_to_bigint_view(a[1], scratch, "logbit?", 2);
        if (is_bignum(a[0])) {
            const auto& ib = as_obj<BignumObj>(a[0])->val;
            if (ib.is_neg()) out_of_range("logbit?", a[0]);
            if (!ib.fits_u64()) return SCM::from_bool(z.neg);
            return SCM::from_bool(BigInt::tstbit(z, static_cast<size_t>(ib.to_u64())));
        }
        int64_t idx = a[0].to_fixnum();
        if (idx < 0) out_of_range("logbit?", a[0]);
        return SCM::from_bool(BigInt::tstbit(z, static_cast<size_t>(idx)));
    });
    define_proc("ash", 2, 0, false, [](const SCM* a, size_t) -> SCM { return scm_ash(a[0], a[1]); });
    define_proc("logcount", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (a[0].is_fixnum()) {
            int64_t v = a[0].to_fixnum();
            uint64_t u = (v >= 0) ? static_cast<uint64_t>(v) : static_cast<uint64_t>(~v);
            return SCM::from_fixnum(static_cast<int64_t>(std::popcount(u)));
        }
        uint64_t scratch = 0;
        BigIntView z = scm_to_bigint_view(a[0], scratch, "logcount", 1);
        return make_uinteger(BigInt::logcount(z));
    });
    define_proc("integer-length", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (a[0].is_fixnum()) {
            int64_t v = a[0].to_fixnum();
            uint64_t u = (v >= 0) ? static_cast<uint64_t>(v) : static_cast<uint64_t>(~v);
            return SCM::from_fixnum(u == 0 ? 0 : static_cast<int64_t>(64 - std::countl_zero(u)));
        }
        uint64_t scratch = 0;
        BigIntView z = scm_to_bigint_view(a[0], scratch, "integer-length", 1);
        return make_uinteger(BigInt::integer_length(z));
    });
    define_proc("bit-extract", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        uint64_t scratch = 0;
        BigIntView z = scm_to_bigint_view(a[0], scratch, "bit-extract", 1);
        uint64_t start = scm_to_uint64(a[1], "bit-extract", 2);
        uint64_t end = scm_to_uint64(a[2], "bit-extract", 3);
        if (end < start) out_of_range("bit-extract", a[2]);
        try {
            BigInt shifted = BigInt::fdiv_q_2exp(z, static_cast<size_t>(start));
            uint64_t width = end - start;
            if (width == 0) return SCM::from_fixnum(0);
            if (!shifted.is_neg() && width >= shifted.bit_length_abs()) {
                return scm_from_bigint(std::move(shifted));
            }
            if (width > 100000000ULL) num_overflow("bit-extract");
            BigInt mask = BigInt::sub_ui(BigInt::mul_2exp(BigInt(int64_t(1)), static_cast<size_t>(width)), 1);
            return scm_from_bigint(BigInt::bit_and(shifted, mask));
        } catch (const std::overflow_error&) {
            num_overflow("bit-extract");
        } catch (const std::bad_alloc&) {
            num_overflow("bit-extract");
        }
    });
    define_proc("divide", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_number(a[0])) wrong_type_arg("divide", 1, a[0], "number");
        if (!is_number(a[1])) wrong_type_arg("divide", 2, a[1], "number");
        if (a[1].is_fixnum() && a[1].to_fixnum() == 0) num_overflow("divide");
        return scm_num_div(a[0], a[1]);
    });
    define_proc("rationalize", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_real_number(a[0])) wrong_type_arg("rationalize", 1, a[0], "real");
        if (!is_real_number(a[1])) wrong_type_arg("rationalize", 2, a[1], "real");
        if (is_real_obj(a[0])) {
            double dx = as_obj<RealObj>(a[0])->val;
            if (!std::isfinite(dx)) out_of_range("rationalize", a[0]);
        }
        if (is_real_obj(a[1]) && std::isnan(as_obj<RealObj>(a[1])->val)) {
            return make_real(as_obj<RealObj>(a[1])->val);
        }
        if (is_exact_integer(a[0])) return a[0];
        if (is_real_obj(a[0])) {
            double dx = as_obj<RealObj>(a[0])->val;
            if (std::trunc(dx) == dx) return scm_inexact_to_exact(a[0]);
        }
        bool inx = is_inexact(a[0]) || is_inexact(a[1]);
        if (is_real_obj(a[1])) {
            double de = as_obj<RealObj>(a[1])->val;
            if (std::isinf(de)) {
                SCM ex0 = is_exact(a[0]) ? a[0] : scm_inexact_to_exact(a[0]);
                BigRat mq = scm_to_bigrat(ex0, "rationalize");
                BigInt ip = BigInt::fdiv_q(mq.num, mq.den);
                return scm_exact_to_inexact(scm_from_bigint(BigInt::add_ui(ip, 1)));
            }
        }
        HandleScope hs(heap_);
        Handle h_ex = hs.create(is_exact(a[0]) ? a[0] : scm_inexact_to_exact(a[0]));
        Handle h_eps = hs.create(is_exact(a[1]) ? a[1] : scm_inexact_to_exact(a[1]));
        if (scm_num_cmp(h_eps.get(), SCM::from_fixnum(0)) < 0) h_eps.set(scm_num_neg(h_eps.get()));

        auto exact_floor = [](SCM q) -> SCM {
            BigRat mq = scm_to_bigrat(q, "rationalize");
            return scm_from_bigint(BigInt::fdiv_q(mq.num, mq.den));
        };

        Handle h_int = hs.create(exact_floor(h_ex.get()));
        if (scm_num_cmp(h_ex.get(), h_int.get()) == 0) {
            return h_ex.get();
        }
        // Guile 1.8.8 exact continued-fraction convergent algorithm (libguile/numbers.c)
        h_ex.set(scm_num_sub(h_ex.get(), h_int.get()));
        Handle h_rx = hs.create(scm_num_div(SCM::from_fixnum(1), h_ex.get()));
        Handle h_tt = hs.create(SCM::from_fixnum(1));
        Handle h_a1 = hs.create(SCM::from_fixnum(0));
        Handle h_a2 = hs.create(SCM::from_fixnum(1));
        Handle h_b1 = hs.create(SCM::from_fixnum(1));
        Handle h_b2 = hs.create(SCM::from_fixnum(0));
        Handle h_num = hs.create(SCM::from_fixnum(0));
        Handle h_den = hs.create(SCM::from_fixnum(1));
        Handle h_diff = hs.create(SCM::from_fixnum(0));
        for (int i = 0; i < 1000000; ++i) {
            h_num.set(scm_num_add(scm_num_mul(h_a1.get(), h_tt.get()), h_a2.get()));
            h_den.set(scm_num_add(scm_num_mul(h_b1.get(), h_tt.get()), h_b2.get()));
            if (scm_num_cmp(h_den.get(), SCM::from_fixnum(0)) != 0) {
                h_diff.set(scm_num_sub(h_ex.get(), scm_num_div(h_num.get(), h_den.get())));
                if (scm_num_cmp(h_diff.get(), SCM::from_fixnum(0)) < 0) h_diff.set(scm_num_neg(h_diff.get()));
                if (scm_num_cmp(h_diff.get(), h_eps.get()) <= 0) {
                    SCM res = scm_num_add(h_int.get(), scm_num_div(h_num.get(), h_den.get()));
                    return inx ? scm_exact_to_inexact(res) : res;
                }
            }
            h_rx.set(scm_num_div(SCM::from_fixnum(1), scm_num_sub(h_rx.get(), h_tt.get())));
            h_tt.set(exact_floor(h_rx.get()));
            h_a2.set(h_a1.get()); h_b2.set(h_b1.get());
            h_a1.set(h_num.get()); h_b1.set(h_den.get());
        }
        num_overflow("rationalize");
    });
}

} // namespace guile
