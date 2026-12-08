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

#include "bigint_internal.hpp"

namespace guile {

namespace bigint_detail {
LimbPool& bigint_limb_pool() noexcept { static thread_local LimbPool p; return p; }
ScratchArena& bigint_scratch() noexcept { static thread_local ScratchArena s; return s; }
} // namespace bigint_detail

using namespace bigint_detail;

namespace {

// ============================================================================
// Section 9: Two's-Complement Bitwise Helper
// ============================================================================

// Helper for reading limb i of two's complement representation of a signed BigIntView.
// For a >= 0: limb(i) = (i < len ? limbs[i] : 0).
// For a < 0:  twos(-M) = ~(M - 1). Precompute index of first non-zero limb of M:
//   - For i < first_nz:  M_minus_1[i] = ~0ULL -> ~M_minus_1[i] = 0ULL
//   - For i == first_nz: ~((M[i]) - 1) = -M[i] (mod 2^64)
//   - For i > first_nz:  ~(i < len ? M[i] : 0ULL)
struct TwosReader {
    const uint64_t* limbs;
    size_t len;
    bool neg;
    size_t first_nz;

    explicit TwosReader(BigIntView v) noexcept
        : limbs(v.limbs), len(v.len), neg(v.neg && v.len > 0), first_nz(0) {
        if (neg) {
            while (first_nz < len && limbs[first_nz] == 0) ++first_nz;
        }
    }

    uint64_t limb(size_t i) const noexcept {
        if (!neg) return (i < len) ? limbs[i] : 0ULL;
        if (i < first_nz) return 0ULL;
        if (i == first_nz) return 0ULL - limbs[i];
        return (i < len) ? ~limbs[i] : ~0ULL;
    }

    uint64_t sign_ext() const noexcept { return neg ? ~0ULL : 0ULL; }
};

} // namespace

// ============================================================================
// Section 10: Public BigInt Implementation
// ============================================================================

BigInt::LimbAlloc BigInt::pool_alloc(size_t n) {
    return bigint_limb_pool().alloc(n);
}

void BigInt::pool_free(uint64_t* p, uint32_t cap) noexcept {
    bigint_limb_pool().free(p, cap);
}

double BigInt::to_double_exact(BigIntView a) noexcept {
    if (a.len == 0) return 0.0;
    size_t bits = a.bit_length_abs();
    double res;
    if (bits <= 53) {
        res = static_cast<double>(a.limbs[0]);
    } else if (bits > 1024) {
        res = std::numeric_limits<double>::infinity();
    } else {
        // Extract top 53 bits, half bit (bit shift-1), and sticky bit (any bit < shift-1)
        size_t shift = bits - 53;
        size_t top_idx = a.len - 1;
        unsigned top_bits = static_cast<unsigned>(64 - std::countl_zero(a.limbs[top_idx]));
        uint64_t mant53;
        if (top_bits >= 53) {
            mant53 = a.limbs[top_idx] >> (top_bits - 53);
        } else {
            unsigned need = 53 - top_bits;
            mant53 = (a.limbs[top_idx] << need) | (a.limbs[top_idx - 1] >> (64 - need));
        }
        // Half bit is at bit position (shift - 1)
        size_t h_idx = (shift - 1) >> 6;
        unsigned h_bit = static_cast<unsigned>((shift - 1) & 63);
        bool half = ((a.limbs[h_idx] >> h_bit) & 1ULL) != 0;
        bool sticky = false;
        if (h_bit > 0 && (a.limbs[h_idx] & ((1ULL << h_bit) - 1ULL)) != 0) {
            sticky = true;
        } else {
            for (size_t i = 0; i < h_idx; ++i) {
                if (a.limbs[i] != 0) { sticky = true; break; }
            }
        }
        if (half && (sticky || (mant53 & 1ULL) != 0)) {
            ++mant53;
        }
        res = std::ldexp(static_cast<double>(mant53), static_cast<int>(shift));
    }
    return a.neg ? -res : res;
}

int BigInt::cmp_abs(BigIntView a, BigIntView b) noexcept {
    return mpn_cmp_var(a.limbs, a.len, b.limbs, b.len);
}

int BigInt::cmp(BigIntView a, BigIntView b) noexcept {
    int sa = a.sgn(), sb = b.sgn();
    if (sa != sb) return (sa < sb) ? -1 : 1;
    if (sa == 0) return 0;
    int c = mpn_cmp_var(a.limbs, a.len, b.limbs, b.len);
    return (sa > 0) ? c : -c;
}

int BigInt::cmp_ui(BigIntView a, uint64_t b) noexcept {
    SmallIntView sb(b);
    return cmp(a, sb);
}

int BigInt::cmp_si(BigIntView a, int64_t b) noexcept {
    SmallIntView sb(b);
    return cmp(a, sb);
}

BigInt BigInt::neg(BigIntView a) {
    BigInt r(a);
    r.negate();
    return r;
}

BigInt BigInt::abs(BigIntView a) {
    BigInt r(a);
    r.abs_inplace();
    return r;
}

BigInt BigInt::add(BigIntView a, BigIntView b) {
    if (a.is_zero()) return BigInt(b);
    if (b.is_zero()) return BigInt(a);
    BigInt res;
    if (a.neg == b.neg) {
        size_t m = std::max(a.len, b.len);
        uint64_t* rp = res.alloc_uninit(m + 1);
        uint64_t c = (a.len >= b.len) ? mpn_add(rp, a.limbs, a.len, b.limbs, b.len)
                                      : mpn_add(rp, b.limbs, b.len, a.limbs, a.len);
        rp[m] = c;
        res.set_size_and_normalize(m + (c ? 1 : 0), a.neg);
    } else {
        int c = mpn_cmp_var(a.limbs, a.len, b.limbs, b.len);
        if (c == 0) return res;
        if (c > 0) {
            uint64_t* rp = res.alloc_uninit(a.len);
            mpn_sub(rp, a.limbs, a.len, b.limbs, b.len);
            res.set_size_and_normalize(a.len, a.neg);
        } else {
            uint64_t* rp = res.alloc_uninit(b.len);
            mpn_sub(rp, b.limbs, b.len, a.limbs, a.len);
            res.set_size_and_normalize(b.len, b.neg);
        }
    }
    return res;
}

BigInt BigInt::sub(BigIntView a, BigIntView b) {
    return add(a, b.neg_view());
}

BigInt BigInt::add_ui(BigIntView a, uint64_t b) {
    SmallIntView sb(b);
    return add(a, sb);
}

BigInt BigInt::sub_ui(BigIntView a, uint64_t b) {
    SmallIntView sb(b);
    return sub(a, sb);
}

BigInt BigInt::mul_ui(BigIntView a, uint64_t b) {
    if (a.is_zero() || b == 0) return BigInt();
    if (b == 1) return BigInt(a);
    BigInt res;
    uint64_t* rp = res.alloc_uninit(a.len + 1);
    rp[a.len] = mpn_mul_1(rp, a.limbs, a.len, b);
    res.set_size_and_normalize(a.len + 1, a.neg);
    return res;
}

BigInt BigInt::mul_si(BigIntView a, int64_t b) {
    if (a.is_zero() || b == 0) return BigInt();
    uint64_t ub = (b > 0) ? static_cast<uint64_t>(b) : (0ULL - static_cast<uint64_t>(b));
    bool neg = a.neg != (b < 0);
    if (ub == 1) {
        BigInt res(a);
        if (neg != res.is_neg()) res.negate();
        return res;
    }
    BigInt res;
    uint64_t* rp = res.alloc_uninit(a.len + 1);
    rp[a.len] = mpn_mul_1(rp, a.limbs, a.len, ub);
    res.set_size_and_normalize(a.len + 1, neg);
    return res;
}


// ============================================================================
// Section 11: Bitwise & Shift Operations
// ============================================================================

BigInt BigInt::mul_2exp(BigIntView a, size_t bits) {
    if (a.is_zero() || bits == 0) return BigInt(a);
    size_t word_shift = bits >> 6;
    unsigned bit_shift = static_cast<unsigned>(bits & 63);
    if (word_shift >= BigInt::MAX_LIMBS || a.len + word_shift + (bit_shift ? 1 : 0) > BigInt::MAX_LIMBS) {
        throw std::overflow_error("bignum shift overflow");
    }
    size_t rn = a.len + word_shift + (bit_shift ? 1 : 0);
    BigInt res;
    uint64_t* rp = res.alloc_uninit(rn);
    if (word_shift > 0) std::memset(rp, 0, word_shift * sizeof(uint64_t));
    if (bit_shift == 0) {
        std::memcpy(rp + word_shift, a.limbs, a.len * sizeof(uint64_t));
    } else {
        rp[word_shift + a.len] = mpn_lshift(rp + word_shift, a.limbs, a.len, bit_shift);
    }
    res.set_size_and_normalize(rn, a.neg);
    return res;
}

BigInt BigInt::tdiv_q_2exp(BigIntView a, size_t bits) {
    if (a.is_zero() || bits == 0) return BigInt(a);
    size_t word_shift = bits >> 6;
    if (word_shift >= a.len) return BigInt();
    unsigned bit_shift = static_cast<unsigned>(bits & 63);
    size_t rn = a.len - word_shift;
    BigInt res;
    uint64_t* rp = res.alloc_uninit(rn);
    if (bit_shift == 0) {
        std::memcpy(rp, a.limbs + word_shift, rn * sizeof(uint64_t));
    } else {
        mpn_rshift(rp, a.limbs + word_shift, rn, bit_shift);
    }
    res.set_size_and_normalize(rn, a.neg);
    return res;
}

BigInt BigInt::fdiv_q_2exp(BigIntView a, size_t bits) {
    if (a.is_zero() || bits == 0) return BigInt(a);
    if (!a.neg) return tdiv_q_2exp(a, bits);
    // Negative: floor(a / 2^bits) = trunc(a / 2^bits) - (any shifted-out bit != 0 ? 1 : 0)
    size_t word_shift = bits >> 6;
    unsigned bit_shift = static_cast<unsigned>(bits & 63);
    bool lost_bits = false;
    size_t check_words = std::min(word_shift, a.len);
    for (size_t i = 0; i < check_words; ++i) {
        if (a.limbs[i] != 0) { lost_bits = true; break; }
    }
    if (!lost_bits && word_shift < a.len && bit_shift > 0) {
        if ((a.limbs[word_shift] & ((1ULL << bit_shift) - 1ULL)) != 0) lost_bits = true;
    }
    if (word_shift >= a.len) {
        return BigInt(int64_t(-1));
    }
    BigInt q = tdiv_q_2exp(a, bits);
    if (lost_bits) q = sub_ui(q, 1);
    return q;
}

BigInt BigInt::bit_not(BigIntView a) {
    // ~a = -(a + 1)
    BigInt r = add_ui(a, 1);
    r.negate();
    return r;
}

template <typename Op>
static BigInt bitwise_binary(BigIntView a, BigIntView b, Op op) {
    TwosReader ra(a), rb(b);
    uint64_t res_sign = op(ra.sign_ext(), rb.sign_ext());
    bool res_neg = (res_sign != 0);
    size_t n = std::max(a.len, b.len);
    BigInt res;
    if (!res_neg) {
        uint64_t* rp = res.alloc_uninit(n);
        for (size_t i = 0; i < n; ++i) {
            rp[i] = op(ra.limb(i), rb.limb(i));
        }
        res.set_size_and_normalize(n, false);
    } else {
        // Result in two's complement is negative -> magnitude = (~R) + 1
        uint64_t* rp = res.alloc_uninit(n + 1);
        uint64_t c = 1;
        for (size_t i = 0; i < n; ++i) {
            uint64_t w = ~op(ra.limb(i), rb.limb(i));
            uint64_t s = w + c;
            c = (s < w) ? 1ULL : 0ULL;
            rp[i] = s;
        }
        rp[n] = c;
        res.set_size_and_normalize(n + 1, true);
    }
    return res;
}

BigInt BigInt::bit_and(BigIntView a, BigIntView b) {
    return bitwise_binary(a, b, [](uint64_t x, uint64_t y) { return x & y; });
}

BigInt BigInt::bit_ior(BigIntView a, BigIntView b) {
    return bitwise_binary(a, b, [](uint64_t x, uint64_t y) { return x | y; });
}

BigInt BigInt::bit_xor(BigIntView a, BigIntView b) {
    return bitwise_binary(a, b, [](uint64_t x, uint64_t y) { return x ^ y; });
}

bool BigInt::tstbit(BigIntView a, size_t bit) noexcept {
    size_t w = bit >> 6;
    unsigned b = static_cast<unsigned>(bit & 63);
    if (!a.neg) {
        if (w >= a.len) return false;
        return ((a.limbs[w] >> b) & 1ULL) != 0;
    }
    TwosReader r(a);
    return ((r.limb(w) >> b) & 1ULL) != 0;
}

BigInt BigInt::setbit(BigIntView a, size_t bit) {
    if (tstbit(a, bit)) return BigInt(a);
    BigInt mask = mul_2exp(BigInt(int64_t(1)), bit);
    return bit_ior(a, mask);
}

BigInt BigInt::clrbit(BigIntView a, size_t bit) {
    if (!tstbit(a, bit)) return BigInt(a);
    BigInt mask = bit_not(mul_2exp(BigInt(int64_t(1)), bit));
    return bit_and(a, mask);
}

void BigInt::setbit_inplace(size_t bit) {
    if (!neg_) {
        size_t w = bit >> 6;
        if (w >= BigInt::MAX_LIMBS) throw std::overflow_error("bignum bit index overflow");
        unsigned b = static_cast<unsigned>(bit & 63);
        if (w >= size_) {
            reserve(w + 1);
            std::memset(ptr_ + size_, 0, (w + 1 - size_) * sizeof(uint64_t));
            size_ = static_cast<uint32_t>(w + 1);
        }
        ptr_[w] |= (1ULL << b);
        return;
    }
    *this = setbit(view(), bit);
}

void BigInt::clrbit_inplace(size_t bit) {
    if (!neg_) {
        size_t w = bit >> 6;
        if (w >= size_) return;
        ptr_[w] &= ~(1ULL << (bit & 63));
        normalize();
        return;
    }
    *this = clrbit(view(), bit);
}

size_t BigInt::scan1(BigIntView a, size_t start) noexcept {
    if (a.is_zero()) return ~size_t(0);
    size_t w = start >> 6;
    unsigned b = static_cast<unsigned>(start & 63);
    if (!a.neg) {
        if (w >= a.len) return ~size_t(0);
        uint64_t first = a.limbs[w] & (~0ULL << b);
        if (first != 0) return (w << 6) + static_cast<size_t>(std::countr_zero(first));
        for (size_t i = w + 1; i < a.len; ++i) {
            if (a.limbs[i] != 0) return (i << 6) + static_cast<size_t>(std::countr_zero(a.limbs[i]));
        }
        return ~size_t(0);
    }
    TwosReader r(a);
    for (size_t i = w; ; ++i) {
        uint64_t v = r.limb(i);
        if (i == w) v &= (~0ULL << b);
        if (v != 0) return (i << 6) + static_cast<size_t>(std::countr_zero(v));
        if (i >= a.len) return (i << 6); // infinite leading 1-bits
    }
}

size_t BigInt::logcount(BigIntView a) noexcept {
    if (a.is_zero()) return 0;
    if (!a.neg) {
        size_t total = 0;
        for (size_t i = 0; i < a.len; ++i) total += static_cast<size_t>(std::popcount(a.limbs[i]));
        return total;
    }
    // For a < 0, logcount(a) = popcount(~a) = popcount(|a| - 1)!
    size_t total = 0;
    uint64_t borrow = 1;
    for (size_t i = 0; i < a.len; ++i) {
        uint64_t ai = a.limbs[i];
        uint64_t v = ai - borrow;
        borrow = (ai < borrow) ? 1ULL : 0ULL;
        total += static_cast<size_t>(std::popcount(v));
    }
    return total;
}

size_t BigInt::integer_length(BigIntView a) noexcept {
    if (a.is_zero()) return 0;
    if (!a.neg) return a.bit_length_abs();
    // For a < 0: integer-length(a) = bit_length_abs(~a) = bit_length_abs(|a| - 1)
    // Only differs from bit_length_abs(|a|) when |a| is an exact power of 2!
    size_t bl = a.bit_length_abs();
    bool is_pow2 = ((a.limbs[a.len - 1] & (a.limbs[a.len - 1] - 1ULL)) == 0);
    if (is_pow2) {
        for (size_t i = 0; i + 1 < a.len; ++i) {
            if (a.limbs[i] != 0) { is_pow2 = false; break; }
        }
    }
    return is_pow2 ? (bl - 1) : bl;
}


// ============================================================================
// Section 13: BigRat Exact Rational Implementation
// ============================================================================

void BigRat::canonicalize() {
    if (num.is_zero()) {
        den.set_ui(1);
        return;
    }
    if (den.is_neg()) {
        num.negate();
        den.abs_inplace();
    }
    if (den.size() == 1 && den.data()[0] == 1) return;
    BigInt g = BigInt::gcd(num, den);
    if (g.size() > 1 || (g.size() == 1 && g.data()[0] > 1)) {
        num = BigInt::divexact(num, g);
        den = BigInt::divexact(den, g);
    }
}

BigRat BigRat::from_double(double d) {
    if (!std::isfinite(d) || d == 0.0) return BigRat();
    int exp = 0;
    double frac = std::frexp(d, &exp);
    int64_t mant = static_cast<int64_t>(std::ldexp(frac, 53));
    int shift = exp - 53;
    // Strip trailing zeros from mantissa to keep denominator minimal immediately!
    uint64_t um = (mant >= 0) ? static_cast<uint64_t>(mant) : (0ULL - static_cast<uint64_t>(mant));
    int tz = std::countr_zero(um);
    mant >>= tz;
    shift += tz;
    if (shift >= 0) {
        return BigRat(BigInt::mul_2exp(BigInt(mant), static_cast<size_t>(shift)), BigInt(int64_t(1)));
    } else {
        return BigRat(BigInt(mant), BigInt::mul_2exp(BigInt(int64_t(1)), static_cast<size_t>(-shift)));
    }
}

BigRat BigRat::add_views(BigIntView an, BigIntView ad, BigIntView bn, BigIntView bd) {
    if (an.is_zero()) return BigRat(BigInt(bn), BigInt(bd));
    if (bn.is_zero()) return BigRat(BigInt(an), BigInt(ad));
    if (BigInt::cmp(ad, bd) == 0) {
        BigRat r(BigInt::add(an, bn), BigInt(ad));
        r.canonicalize();
        return r;
    }
    BigInt g = BigInt::gcd(ad, bd);
    if (g.size() == 1 && g.data()[0] == 1) {
        BigInt n = BigInt::add(BigInt::mul(an, bd), BigInt::mul(bn, ad));
        BigInt d = BigInt::mul(ad, bd);
        return BigRat(std::move(n), std::move(d)); // already coprime!
    }
    BigInt ad_q = BigInt::divexact(ad, g);
    BigInt bd_q = BigInt::divexact(bd, g);
    BigInt t = BigInt::add(BigInt::mul(an, bd_q), BigInt::mul(bn, ad_q));
    BigInt g2 = BigInt::gcd(t, g);
    if (g2.size() > 1 || (g2.size() == 1 && g2.data()[0] > 1)) {
        t = BigInt::divexact(t, g2);
        BigInt ad_r = BigInt::divexact(ad, g2);
        return BigRat(std::move(t), BigInt::mul(ad_r, bd_q));
    }
    return BigRat(std::move(t), BigInt::mul(ad, bd_q));
}

BigRat BigRat::add(const BigRat& a, const BigRat& b) {
    return add_views(a.num, a.den, b.num, b.den);
}

BigRat BigRat::sub_views(BigIntView an, BigIntView ad, BigIntView bn, BigIntView bd) {
    return add_views(an, ad, bn.neg_view(), bd);
}

BigRat BigRat::sub(const BigRat& a, const BigRat& b) {
    return add_views(a.num, a.den, b.num.view().neg_view(), b.den);
}

BigRat BigRat::mul_views(BigIntView an, BigIntView ad, BigIntView bn, BigIntView bd) {
    if (an.is_zero() || bn.is_zero()) return BigRat();
    BigInt g1 = BigInt::gcd(an, bd);
    BigInt g2 = BigInt::gcd(bn, ad);
    bool r1 = (g1.size() > 1 || g1.low_u64() > 1);
    bool r2 = (g2.size() > 1 || g2.low_u64() > 1);
    BigInt an_o, bd_o, bn_o, ad_o;
    BigIntView an_v = r1 ? (an_o = BigInt::divexact(an, g1)).view() : an;
    BigIntView bd_v = r1 ? (bd_o = BigInt::divexact(bd, g1)).view() : bd;
    BigIntView bn_v = r2 ? (bn_o = BigInt::divexact(bn, g2)).view() : bn;
    BigIntView ad_v = r2 ? (ad_o = BigInt::divexact(ad, g2)).view() : ad;
    return BigRat(BigInt::mul(an_v, bn_v), BigInt::mul(ad_v, bd_v));
}

BigRat BigRat::mul(const BigRat& a, const BigRat& b) {
    return mul_views(a.num, a.den, b.num, b.den);
}

BigRat BigRat::div_views(BigIntView an, BigIntView ad, BigIntView bn, BigIntView bd) {
    if (bn.neg) {
        return mul_views(an, ad, bd.neg_view(), bn.abs_view());
    }
    return mul_views(an, ad, bd, bn);
}

BigRat BigRat::div(const BigRat& a, const BigRat& b) {
    return div_views(a.num, a.den, b.num, b.den);
}

int BigRat::cmp_views(BigIntView an, BigIntView ad, BigIntView bn, BigIntView bd) {
    int sa = an.sgn(), sb = bn.sgn();
    if (sa != sb) return (sa < sb) ? -1 : 1;
    if (sa == 0) return 0;
    if (BigInt::cmp(ad, bd) == 0) return BigInt::cmp(an, bn);
    return BigInt::cmp(BigInt::mul(an, bd), BigInt::mul(bn, ad));
}

int BigRat::cmp(const BigRat& a, const BigRat& b) {
    return cmp_views(a.num, a.den, b.num, b.den);
}

double BigRat::to_double_exact(BigIntView num, BigIntView den) {
    int ns = num.sgn();
    if (ns == 0) return 0.0;
    bool neg = (ns < 0) != (den.sgn() < 0);
    BigIntView n = num.abs_view();
    BigIntView d = den.abs_view();
    size_t nb = n.bit_length_abs();
    size_t db = d.bit_length_abs();
    double res = 0.0;
    if (nb <= 53 && db <= 53) {
        res = static_cast<double>(n.limbs[0]) / static_cast<double>(d.limbs[0]);
    } else {
        int64_t exp = static_cast<int64_t>(nb) - static_cast<int64_t>(db);
        if (exp > 1025) {
            res = std::numeric_limits<double>::infinity();
        } else if (exp < -1076) {
            res = 0.0;
        } else {
            int64_t shift = 53 - exp;
            if (shift > 1074) shift = 1074;
            BigInt sn, sd, q, r;
            if (shift >= 0) {
                sn = BigInt::mul_2exp(n, static_cast<size_t>(shift));
                sd = BigInt(d);
            } else {
                sn = BigInt(n);
                sd = BigInt::mul_2exp(d, static_cast<size_t>(-shift));
            }
            BigInt::tdiv_qr(sn, sd, q, r);
            if (q.bit_length_abs() > 53) {
                bool lsb = q.is_odd();
                q = BigInt::tdiv_q_2exp(q, 1);
                if (lsb) r = BigInt::add(r, sd);
                sd = BigInt::mul_2exp(sd, 1);
                --shift;
            }
            r = BigInt::mul_2exp(r, 1);
            int cmp = BigInt::cmp(r, sd);
            if (cmp > 0 || (cmp == 0 && q.is_odd())) {
                q = BigInt::add_ui(q, 1);
            }
            res = std::ldexp(q.to_double_exact(), static_cast<int>(-shift));
        }
    }
    return neg ? -res : res;
}

} // namespace guile
