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

// ============================================================================
// Section 4: Multi-Tier Multiplication & Squaring
//   Basecase -> Karatsuba -> Toom-Cook 3 -> Radix-4 Double FFT -> 3-Prime NTT
// ============================================================================

void mpn_mul_basecase(uint64_t* r, const uint64_t* a, size_t na, const uint64_t* b, size_t nb) noexcept {
    // Assumes na >= nb >= 1
    r[na] = mpn_mul_1(r, a, na, b[0]);
    for (size_t j = 1; j < nb; ++j) {
        r[na + j] = mpn_addmul_1(r + j, a, na, b[j]);
    }
}

void mpn_sqr_basecase(uint64_t* __restrict__ r, const uint64_t* __restrict__ a, size_t n) noexcept {
    if (n == 1) {
        uint64_t hi;
        r[0] = mul64(a[0], a[0], hi);
        r[1] = hi;
        return;
    }
    // 1. Off-diagonal upper triangle: sum_{0 <= i < j < n} a[i]*a[j] * B^(i+j)
    r[0] = 0;
    r[n] = mpn_mul_1(r + 1, a + 1, n - 1, a[0]);
    for (size_t i = 1; i + 1 < n; ++i) {
        r[i + n] = mpn_addmul_1(r + 2 * i + 1, a + i + 1, n - 1 - i, a[i]);
    }
    // 2. Double the off-diagonal sum
    r[2 * n - 1] = mpn_lshift(r + 1, r + 1, 2 * n - 2, 1);
    // 3. Add diagonal squares a[i]^2 at positions 2*i, 2*i+1
    uint64_t c = 0;
    for (size_t i = 0; i < n; ++i) {
        uint64_t hi, lo = mul64(a[i], a[i], hi);
        uint64_t c1 = 0, c2 = 0;
        r[2 * i]     = add_carry(r[2 * i], lo, c, c1);
        r[2 * i + 1] = add_carry(r[2 * i + 1], hi, c1, c2);
        c = c2;
    }
}

// Karatsuba balanced/near-balanced multiply: na >= nb >= KARATSUBA_MUL_THRESH, na < 2*nb
static void mpn_mul_karatsuba(uint64_t* r, const uint64_t* a, size_t na, const uint64_t* b, size_t nb) {
    ScratchMark mark;
    size_t half = (na + 1) >> 1;
    // Note: half < nb because na < 2*nb (except if na == 2*nb - 1, half == nb -> fall back to slicing)
    if (half >= nb) {
        // Slice a into [0..nb-1] and [nb..na-1]
        mpn_mul_dispatch(r, a, nb, b, nb);
        size_t rem = na - nb;
        uint64_t* tmp = bigint_scratch().alloc(rem + nb);
        if (rem >= nb) mpn_mul_dispatch(tmp, a + nb, rem, b, nb);
        else mpn_mul_dispatch(tmp, b, nb, a + nb, rem);
        uint64_t c = mpn_add_n(r + nb, r + nb, tmp, nb);
        if (rem > 0) {
            std::memcpy(r + 2 * nb, tmp + nb, rem * sizeof(uint64_t));
            mpn_add_1(r + 2 * nb, r + 2 * nb, rem, c);
        }
        return;
    }

    size_t na1 = na - half;
    size_t nb1 = nb - half;
    const uint64_t* a0 = a;
    const uint64_t* a1 = a + half;
    const uint64_t* b0 = b;
    const uint64_t* b1 = b + half;

    // z0 = a0 * b0 (2*half limbs) -> stored in r[0..2*half-1]
    mpn_mul_dispatch(r, a0, half, b0, half);
    // z2 = a1 * b1 (na1 + nb1 limbs) -> stored in r[2*half..na+nb-1]
    mpn_mul_dispatch(r + 2 * half, a1, na1, b1, nb1);

    // sa = a0 + a1 (half + 1 limbs), sb = b0 + b1 (half + 1 limbs)
    size_t s_len = half + 1;
    uint64_t* sa = bigint_scratch().alloc(s_len);
    uint64_t* sb = bigint_scratch().alloc(s_len);
    uint64_t* zm = bigint_scratch().alloc(2 * s_len);

    sa[half] = mpn_add(sa, a0, half, a1, na1);
    sb[half] = mpn_add(sb, b0, half, b1, nb1);
    size_t sal = (sa[half] != 0) ? s_len : half;
    size_t sbl = (sb[half] != 0) ? s_len : half;
    size_t zml = sal + sbl;
    if (sal >= sbl) mpn_mul_dispatch(zm, sa, sal, sb, sbl);
    else mpn_mul_dispatch(zm, sb, sbl, sa, sal);

    // zm -= z0
    uint64_t br = mpn_sub(zm, zm, zml, r, 2 * half);
    (void)br;
    // zm -= z2
    mpn_sub(zm, zm, zml, r + 2 * half, na1 + nb1);

    // Add zm into r + half
    size_t zml_eff = mpn_norm(zm, zml);
    if (zml_eff > 0) {
        mpn_add(r + half, r + half, na + nb - half, zm, zml_eff);
    }
}

static void mpn_sqr_karatsuba(uint64_t* r, const uint64_t* a, size_t n) {
    ScratchMark mark;
    size_t half = (n + 1) >> 1;
    size_t n1 = n - half;
    const uint64_t* a0 = a;
    const uint64_t* a1 = a + half;

    // z0 = a0^2 in r[0..2*half-1]
    mpn_sqr_dispatch(r, a0, half);
    // z2 = a1^2 in r[2*half..2*n-1]
    mpn_sqr_dispatch(r + 2 * half, a1, n1);

    // sa = a0 + a1
    size_t s_len = half + 1;
    uint64_t* sa = bigint_scratch().alloc(s_len);
    uint64_t* zm = bigint_scratch().alloc(2 * s_len);
    sa[half] = mpn_add(sa, a0, half, a1, n1);
    size_t sal = (sa[half] != 0) ? s_len : half;
    size_t zml = 2 * sal;
    mpn_sqr_dispatch(zm, sa, sal);

    mpn_sub(zm, zm, zml, r, 2 * half);
    mpn_sub(zm, zm, zml, r + 2 * half, 2 * n1);

    size_t zml_eff = mpn_norm(zm, zml);
    if (zml_eff > 0) {
        mpn_add(r + half, r + half, 2 * n - half, zm, zml_eff);
    }
}

// Signed limb helper for Toom-3 interpolation
struct SignedSlice {
    uint64_t* p;
    size_t len;
    bool neg;
};

static inline void signed_add(uint64_t* dst, size_t& dlen, bool& dneg,
                              const uint64_t* a, size_t al, bool aneg,
                              const uint64_t* b, size_t bl, bool bneg) noexcept {
    al = mpn_norm(a, al);
    bl = mpn_norm(b, bl);
    if (al == 0) {
        if (bl > 0 && dst != b) std::memcpy(dst, b, bl * sizeof(uint64_t));
        dlen = bl;
        dneg = (bl > 0) && bneg;
        return;
    }
    if (bl == 0) {
        if (dst != a) std::memcpy(dst, a, al * sizeof(uint64_t));
        dlen = al;
        dneg = aneg;
        return;
    }
    if (aneg == bneg) {
        uint64_t c;
        size_t m = std::max(al, bl);
        if (al >= bl) c = mpn_add(dst, a, al, b, bl);
        else c = mpn_add(dst, b, bl, a, al);
        if (c) dst[m++] = c;
        dlen = m;
        dneg = aneg;
    } else {
        int cmp = mpn_cmp_var(a, al, b, bl);
        if (cmp == 0) {
            dlen = 0;
            dneg = false;
        } else if (cmp > 0) {
            mpn_sub(dst, a, al, b, bl);
            dlen = mpn_norm(dst, al);
            dneg = aneg;
        } else {
            mpn_sub(dst, b, bl, a, al);
            dlen = mpn_norm(dst, bl);
            dneg = bneg;
        }
    }
}

// Toom-Cook 3-way multiply (Bodrato interpolation): na >= nb, na < 2*nb, nb >= TOOM3_MUL_THRESH
static void mpn_mul_toom3(uint64_t* r, const uint64_t* a, size_t na, const uint64_t* b, size_t nb) {
    ScratchMark mark;
    size_t k = (na + 2) / 3;
    if (2 * k >= nb) {
        mpn_mul_karatsuba(r, a, na, b, nb);
        return;
    }
    // Split a = a0 + a1*B^k + a2*B^(2k), b = b0 + b1*B^k + b2*B^(2k)
    const uint64_t* a0 = a;          size_t na0 = k;
    const uint64_t* a1 = a + k;      size_t na1 = k;
    const uint64_t* a2 = a + 2 * k;  size_t na2 = na - 2 * k;
    const uint64_t* b0 = b;          size_t nb0 = k;
    const uint64_t* b1 = b + k;      size_t nb1 = k;
    const uint64_t* b2 = b + 2 * k;  size_t nb2 = nb - 2 * k;

    size_t el = k + 2; // evaluation limb capacity
    size_t pl = 2 * el; // product limb capacity

    uint64_t* ap0 = bigint_scratch().alloc(el); // a0 + a2
    uint64_t* bp0 = bigint_scratch().alloc(el); // b0 + b2
    uint64_t* am1 = bigint_scratch().alloc(el); // a0 - a1 + a2
    uint64_t* bm1 = bigint_scratch().alloc(el); // b0 - b1 + b2
    uint64_t* ap1 = bigint_scratch().alloc(el); // a0 + a1 + a2
    uint64_t* bp1 = bigint_scratch().alloc(el); // b0 + b1 + b2
    uint64_t* am2 = bigint_scratch().alloc(el); // a0 - 2*a1 + 4*a2  (actually: (am1 + a2)*2 - a0 = a0 - 2a1 + 4a2? Wait: 2*(a0 - a1 + a2 + a2) - a0 = a0 - 2a1 + 4a2! YES!)
    uint64_t* bm2 = bigint_scratch().alloc(el);

    // Evaluate A at 1, -1, -2
    size_t ap0_l = 0; bool ap0_n = false;
    signed_add(ap0, ap0_l, ap0_n, a0, na0, false, a2, na2, false);
    size_t ap1_l = 0; bool ap1_n = false;
    signed_add(ap1, ap1_l, ap1_n, ap0, ap0_l, false, a1, na1, false);
    size_t am1_l = 0; bool am1_n = false;
    signed_add(am1, am1_l, am1_n, ap0, ap0_l, false, a1, na1, true);
    // a(-2) = 2*(a(-1) + a2) - a0 = a0 - 2*a1 + 4*a2
    size_t am2_l = 0; bool am2_n = false;
    signed_add(am2, am2_l, am2_n, am1, am1_l, am1_n, a2, na2, false);
    if (am2_l > 0) {
        uint64_t c = mpn_lshift(am2, am2, am2_l, 1);
        if (c) am2[am2_l++] = c;
    }
    signed_add(am2, am2_l, am2_n, am2, am2_l, am2_n, a0, na0, true);

    // Evaluate B at 1, -1, -2
    size_t bp0_l = 0; bool bp0_n = false;
    signed_add(bp0, bp0_l, bp0_n, b0, nb0, false, b2, nb2, false);
    size_t bp1_l = 0; bool bp1_n = false;
    signed_add(bp1, bp1_l, bp1_n, bp0, bp0_l, false, b1, nb1, false);
    size_t bm1_l = 0; bool bm1_n = false;
    signed_add(bm1, bm1_l, bm1_n, bp0, bp0_l, false, b1, nb1, true);
    size_t bm2_l = 0; bool bm2_n = false;
    signed_add(bm2, bm2_l, bm2_n, bm1, bm1_l, bm1_n, b2, nb2, false);
    if (bm2_l > 0) {
        uint64_t c = mpn_lshift(bm2, bm2, bm2_l, 1);
        if (c) bm2[bm2_l++] = c;
    }
    signed_add(bm2, bm2_l, bm2_n, bm2, bm2_l, bm2_n, b0, nb0, true);

    auto mul_signed = [](uint64_t* dst, const uint64_t* x, size_t xl, bool xn,
                         const uint64_t* y, size_t yl, bool yn, size_t& ol, bool& on) {
        if (xl == 0 || yl == 0) { ol = 0; on = false; return; }
        if (xl >= yl) mpn_mul_dispatch(dst, x, xl, y, yl);
        else mpn_mul_dispatch(dst, y, yl, x, xl);
        ol = mpn_norm(dst, xl + yl);
        on = (ol > 0) && (xn != yn);
    };

    // 5 pointwise products: r0 = P(0), r1 = P(1), rm1 = P(-1), rm2 = P(-2), rinf = P(inf)
    uint64_t* r0   = bigint_scratch().alloc(pl); size_t r0_l = 0;   bool r0_n = false;
    uint64_t* r1   = bigint_scratch().alloc(pl); size_t r1_l = 0;   bool r1_n = false;
    uint64_t* rm1  = bigint_scratch().alloc(pl); size_t rm1_l = 0;  bool rm1_n = false;
    uint64_t* rm2  = bigint_scratch().alloc(pl); size_t rm2_l = 0;  bool rm2_n = false;
    uint64_t* rinf = bigint_scratch().alloc(pl); size_t rinf_l = 0; bool rinf_n = false;

    mul_signed(r0,   a0,  mpn_norm(a0, na0), false, b0,  mpn_norm(b0, nb0), false, r0_l,   r0_n);
    mul_signed(r1,   ap1, ap1_l, false,             bp1, bp1_l, false,             r1_l,   r1_n);
    mul_signed(rm1,  am1, am1_l, am1_n,             bm1, bm1_l, bm1_n,             rm1_l,  rm1_n);
    mul_signed(rm2,  am2, am2_l, am2_n,             bm2, bm2_l, bm2_n,             rm2_l,  rm2_n);
    mul_signed(rinf, a2,  mpn_norm(a2, na2), false, b2,  mpn_norm(b2, nb2), false, rinf_l, rinf_n);

    // Bodrato's exact interpolation sequence:
    // Let c0 = r0, c4 = rinf
    // v3 = (rm2 - r1) / 3
    uint64_t* c3 = bigint_scratch().alloc(pl); size_t c3_l = 0; bool c3_n = false;
    signed_add(c3, c3_l, c3_n, rm2, rm2_l, rm2_n, r1, r1_l, !r1_n);
    if (c3_l > 0) { mpn_divexact_by3(c3, c3, c3_l); c3_l = mpn_norm(c3, c3_l); }

    // c1 = (r1 - rm1) / 2
    uint64_t* c1 = bigint_scratch().alloc(pl); size_t c1_l = 0; bool c1_n = false;
    signed_add(c1, c1_l, c1_n, r1, r1_l, r1_n, rm1, rm1_l, !rm1_n);
    if (c1_l > 0) { mpn_rshift(c1, c1, c1_l, 1); c1_l = mpn_norm(c1, c1_l); }

    // c2 = rm1 - r0
    uint64_t* c2 = bigint_scratch().alloc(pl); size_t c2_l = 0; bool c2_n = false;
    signed_add(c2, c2_l, c2_n, rm1, rm1_l, rm1_n, r0, r0_l, !r0_n);

    // c3 = (c2 - c3) / 2 + 2 * rinf
    signed_add(c3, c3_l, c3_n, c2, c2_l, c2_n, c3, c3_l, !c3_n);
    if (c3_l > 0) { mpn_rshift(c3, c3, c3_l, 1); c3_l = mpn_norm(c3, c3_l); }
    if (rinf_l > 0) {
        uint64_t* tmp = bigint_scratch().alloc(rinf_l + 1);
        uint64_t cy = mpn_lshift(tmp, rinf, rinf_l, 1);
        size_t tl = rinf_l;
        if (cy) tmp[tl++] = cy;
        signed_add(c3, c3_l, c3_n, c3, c3_l, c3_n, tmp, tl, false);
    }

    // c2 = c2 + c1 - rinf
    signed_add(c2, c2_l, c2_n, c2, c2_l, c2_n, c1, c1_l, c1_n);
    signed_add(c2, c2_l, c2_n, c2, c2_l, c2_n, rinf, rinf_l, true);

    // c1 = c1 - c3
    signed_add(c1, c1_l, c1_n, c1, c1_l, c1_n, c3, c3_l, !c3_n);

    // Recompose: r = r0 + c1*B^k + c2*B^(2k) + c3*B^(3k) + rinf*B^(4k)
    // All final coefficients c0, c1, c2, c3, c4 are guaranteed non-negative!
    size_t total = na + nb;
    std::memset(r, 0, total * sizeof(uint64_t));
    if (r0_l > 0) std::memcpy(r, r0, r0_l * sizeof(uint64_t));
    if (c1_l > 0) mpn_add(r + k, r + k, total - k, c1, c1_l);
    if (c2_l > 0) mpn_add(r + 2 * k, r + 2 * k, total - 2 * k, c2, c2_l);
    if (c3_l > 0 && 3 * k < total) mpn_add(r + 3 * k, r + 3 * k, total - 3 * k, c3, c3_l);
    if (rinf_l > 0 && 4 * k < total) mpn_add(r + 4 * k, r + 4 * k, total - 4 * k, rinf, rinf_l);
}

static void mpn_sqr_toom3(uint64_t* r, const uint64_t* a, size_t n) {
    ScratchMark mark;
    size_t k = (n + 2) / 3;
    if (2 * k >= n) {
        mpn_sqr_karatsuba(r, a, n);
        return;
    }
    const uint64_t* a0 = a;          size_t na0 = k;
    const uint64_t* a1 = a + k;      size_t na1 = k;
    const uint64_t* a2 = a + 2 * k;  size_t na2 = n - 2 * k;

    size_t el = k + 2;
    size_t pl = 2 * el;

    uint64_t* ap0 = bigint_scratch().alloc(el);
    uint64_t* ap1 = bigint_scratch().alloc(el);
    uint64_t* am1 = bigint_scratch().alloc(el);
    uint64_t* am2 = bigint_scratch().alloc(el);

    size_t ap0_l = 0; bool ap0_n = false;
    signed_add(ap0, ap0_l, ap0_n, a0, na0, false, a2, na2, false);
    size_t ap1_l = 0; bool ap1_n = false;
    signed_add(ap1, ap1_l, ap1_n, ap0, ap0_l, false, a1, na1, false);
    size_t am1_l = 0; bool am1_n = false;
    signed_add(am1, am1_l, am1_n, ap0, ap0_l, false, a1, na1, true);
    size_t am2_l = 0; bool am2_n = false;
    signed_add(am2, am2_l, am2_n, am1, am1_l, am1_n, a2, na2, false);
    if (am2_l > 0) {
        uint64_t c = mpn_lshift(am2, am2, am2_l, 1);
        if (c) am2[am2_l++] = c;
    }
    signed_add(am2, am2_l, am2_n, am2, am2_l, am2_n, a0, na0, true);

    auto sqr_u = [](uint64_t* dst, const uint64_t* x, size_t xl, size_t& ol) {
        if (xl == 0) { ol = 0; return; }
        mpn_sqr_dispatch(dst, x, xl);
        ol = mpn_norm(dst, 2 * xl);
    };

    uint64_t* r0   = bigint_scratch().alloc(pl); size_t r0_l = 0;
    uint64_t* r1   = bigint_scratch().alloc(pl); size_t r1_l = 0;
    uint64_t* rm1  = bigint_scratch().alloc(pl); size_t rm1_l = 0;
    uint64_t* rm2  = bigint_scratch().alloc(pl); size_t rm2_l = 0;
    uint64_t* rinf = bigint_scratch().alloc(pl); size_t rinf_l = 0;

    sqr_u(r0,   a0,  mpn_norm(a0, na0), r0_l);
    sqr_u(r1,   ap1, ap1_l,             r1_l);
    sqr_u(rm1,  am1, am1_l,             rm1_l);
    sqr_u(rm2,  am2, am2_l,             rm2_l);
    sqr_u(rinf, a2,  mpn_norm(a2, na2), rinf_l);

    // Exact same Bodrato interpolation (all r* are non-negative!)
    uint64_t* c3 = bigint_scratch().alloc(pl); size_t c3_l = 0; bool c3_n = false;
    signed_add(c3, c3_l, c3_n, rm2, rm2_l, false, r1, r1_l, true);
    if (c3_l > 0) { mpn_divexact_by3(c3, c3, c3_l); c3_l = mpn_norm(c3, c3_l); }

    uint64_t* c1 = bigint_scratch().alloc(pl); size_t c1_l = 0; bool c1_n = false;
    signed_add(c1, c1_l, c1_n, r1, r1_l, false, rm1, rm1_l, true);
    if (c1_l > 0) { mpn_rshift(c1, c1, c1_l, 1); c1_l = mpn_norm(c1, c1_l); }

    uint64_t* c2 = bigint_scratch().alloc(pl); size_t c2_l = 0; bool c2_n = false;
    signed_add(c2, c2_l, c2_n, rm1, rm1_l, false, r0, r0_l, true);

    signed_add(c3, c3_l, c3_n, c2, c2_l, c2_n, c3, c3_l, !c3_n);
    if (c3_l > 0) { mpn_rshift(c3, c3, c3_l, 1); c3_l = mpn_norm(c3, c3_l); }
    if (rinf_l > 0) {
        uint64_t* tmp = bigint_scratch().alloc(rinf_l + 1);
        uint64_t cy = mpn_lshift(tmp, rinf, rinf_l, 1);
        size_t tl = rinf_l;
        if (cy) tmp[tl++] = cy;
        signed_add(c3, c3_l, c3_n, c3, c3_l, c3_n, tmp, tl, false);
    }

    signed_add(c2, c2_l, c2_n, c2, c2_l, c2_n, c1, c1_l, c1_n);
    signed_add(c2, c2_l, c2_n, c2, c2_l, c2_n, rinf, rinf_l, true);
    signed_add(c1, c1_l, c1_n, c1, c1_l, c1_n, c3, c3_l, !c3_n);

    size_t total = 2 * n;
    std::memset(r, 0, total * sizeof(uint64_t));
    if (r0_l > 0) std::memcpy(r, r0, r0_l * sizeof(uint64_t));
    if (c1_l > 0) mpn_add(r + k, r + k, total - k, c1, c1_l);
    if (c2_l > 0) mpn_add(r + 2 * k, r + 2 * k, total - 2 * k, c2, c2_l);
    if (c3_l > 0 && 3 * k < total) mpn_add(r + 3 * k, r + 3 * k, total - 3 * k, c3, c3_l);
    if (rinf_l > 0 && 4 * k < total) mpn_add(r + 4 * k, r + 4 * k, total - 4 * k, rinf, rinf_l);
}


void mpn_mul_dispatch(uint64_t* r, const uint64_t* a, size_t na, const uint64_t* b, size_t nb) {
    if (na < nb) { std::swap(a, b); std::swap(na, nb); }
    if (nb == 0) return;
    if (nb < KARATSUBA_MUL_THRESH) {
        mpn_mul_basecase(r, a, na, b, nb);
        return;
    }
    // Unbalanced slicing when na >= 2 * nb (keep chunks balanced unless both huge for FFT)
    if (na >= 2 * nb && nb < FFT_MUL_THRESH) {
        ScratchMark mark;
        uint64_t* tmp = bigint_scratch().alloc(2 * nb);
        mpn_mul_dispatch(r, a, nb, b, nb);
        size_t pos = nb;
        while (pos < na) {
            size_t chunk = std::min(nb, na - pos);
            mpn_mul_dispatch(tmp, a + pos, chunk, b, nb);
            uint64_t c = mpn_add_n(r + pos, r + pos, tmp, nb);
            std::memcpy(r + pos + nb, tmp + nb, chunk * sizeof(uint64_t));
            if (c) mpn_add_1(r + pos + nb, r + pos + nb, chunk, c);
            pos += chunk;
        }
        return;
    }
    if (nb >= FFT_MUL_THRESH && (na + nb) >= 2 * FFT_MUL_THRESH) {
        mpn_mul_fft(r, a, na, b, nb, false);
        return;
    }
    if (nb >= TOOM3_MUL_THRESH && na < 2 * nb) {
        mpn_mul_toom3(r, a, na, b, nb);
        return;
    }
    mpn_mul_karatsuba(r, a, na, b, nb);
}

void mpn_sqr_dispatch(uint64_t* r, const uint64_t* a, size_t n) {
    if (n == 0) return;
    if (n < KARATSUBA_SQR_THRESH) {
        mpn_sqr_basecase(r, a, n);
        return;
    }
    if (n >= FFT_SQR_THRESH) {
        mpn_mul_fft(r, a, n, a, n, true);
        return;
    }
    if (n >= TOOM3_SQR_THRESH) {
        mpn_sqr_toom3(r, a, n);
        return;
    }
    mpn_sqr_karatsuba(r, a, n);
}


// ============================================================================
// Section 5: Multi-Tier Division (1-limb GM -> Knuth D 3by2 -> Burnikel-Ziegler)
// ============================================================================

// Single-limb division: q[0..n-1] = a[0..n-1] / d, returns remainder. Allows q == a.
static uint64_t mpn_divrem_1(uint64_t* q, const uint64_t* a, size_t n, uint64_t d) noexcept {
    if (n == 0) return 0;
    if (d == 1) {
        if (q != a) std::memcpy(q, a, n * sizeof(uint64_t));
        return 0;
    }
    unsigned s = static_cast<unsigned>(std::countl_zero(d));
    uint64_t dn = d << s;
    uint64_t inv = invert_limb(dn);
    uint64_t r = 0;
    if (s == 0) {
        for (size_t i = n; i > 0; --i) {
            uint64_t ai = a[i - 1];
            if (r == 0 && ai < dn) {
                q[i - 1] = 0;
                r = ai;
            } else {
                q[i - 1] = div_2by1(r, ai, dn, inv, r);
            }
        }
        return r;
    } else {
        uint64_t prev = a[n - 1];
        r = prev >> (64 - s);
        for (size_t i = n - 1; i > 0; --i) {
            uint64_t cur = a[i - 1];
            uint64_t u0 = (prev << s) | (cur >> (64 - s));
            q[i] = div_2by1(r, u0, dn, inv, r);
            prev = cur;
        }
        q[0] = div_2by1(r, prev << s, dn, inv, r);
        return r >> s;
    }
}

uint64_t mpn_mod_1(const uint64_t* a, size_t n, uint64_t d) noexcept {
    if (n == 0 || d == 1) return 0;
    if ((d & (d - 1)) == 0) return a[0] & (d - 1);
    unsigned s = static_cast<unsigned>(std::countl_zero(d));
    uint64_t dn = d << s;
    uint64_t inv = invert_limb(dn);
    uint64_t r = 0;
    if (s == 0) {
        for (size_t i = n; i > 0; --i) {
            uint64_t ai = a[i - 1];
            if (r == 0 && ai < dn) r = ai;
            else div_2by1(r, ai, dn, inv, r);
        }
        return r;
    } else {
        uint64_t prev = a[n - 1];
        r = prev >> (64 - s);
        for (size_t i = n - 1; i > 0; --i) {
            uint64_t cur = a[i - 1];
            uint64_t u0 = (prev << s) | (cur >> (64 - s));
            div_2by1(r, u0, dn, inv, r);
            prev = cur;
        }
        div_2by1(r, prev << s, dn, inv, r);
        return r >> s;
    }
}

// Knuth Algorithm D with Granlund-Montgomery 3-by-2 normalized reciprocal.
// Assumes b is ALREADY normalized (b[nb-1] >= 2^63), nb >= 2, na >= nb.
// u[0..na] is overwritten in place with remainder in u[0..nb-1]; q[0..na-nb] receives quotient (na-nb+1 limbs).
static void mpn_divrem_knuth_norm(uint64_t* q, uint64_t* u, size_t na, const uint64_t* b, size_t nb) noexcept {
    uint64_t d1 = b[nb - 1];
    uint64_t d0 = b[nb - 2];
    uint64_t inv = invert_2limbs(d1, d0);

    size_t qlen = na - nb;
    // Top limb: check if u[qlen..na-1] >= b[0..nb-1]
    if (mpn_cmp(u + qlen, b, nb) >= 0) {
        mpn_sub_n(u + qlen, u + qlen, b, nb);
        q[qlen] = 1;
    } else {
        q[qlen] = 0;
    }

    for (size_t j = qlen; j > 0; --j) {
        size_t idx = j - 1;
        uint64_t u2 = u[idx + nb];
        uint64_t u1 = u[idx + nb - 1];
        uint64_t u0 = u[idx + nb - 2];
        uint64_t qhat;
        if (u2 == d1 && u1 == d0) {
            qhat = ~0ULL;
            // Subtract qhat * b from u[idx..idx+nb]
            uint64_t br = mpn_submul_1(u + idx, b, nb, qhat);
            if (u[idx + nb] < br) {
                --qhat;
                uint64_t c = mpn_add_n(u + idx, u + idx, b, nb);
                u[idx + nb] = u[idx + nb] - br + c;
            } else {
                u[idx + nb] -= br;
            }
        } else {
            uint64_t r1, r0;
            qhat = div_3by2(u2, u1, u0, d1, d0, inv, r1, r0);
            if (nb > 2) {
                uint64_t br = mpn_submul_1(u + idx, b, nb - 2, qhat);
                uint64_t b2 = 0;
                uint64_t nr0 = sub_borrow(r0, br, 0, b2);
                uint64_t nr1 = r1 - b2;
                u[idx + nb - 2] = nr0;
                u[idx + nb - 1] = nr1;
                if (r1 < b2) { // borrow out -> qhat was 1 too large (extremely rare!)
                    --qhat;
                    uint64_t c = mpn_add_n(u + idx, u + idx, b, nb);
                    (void)c;
                }
            } else {
                u[idx] = r0;
                u[idx + 1] = r1;
            }
            u[idx + nb] = 0;
        }
        q[idx] = qhat;
    }
}

// Forward declaration for Burnikel-Ziegler mutual recursion
static void mpn_divrem_norm(uint64_t* q, uint64_t* u, size_t na, const uint64_t* b, size_t nb);

// Burnikel-Ziegler Div3n2n:
// Input: normalized b of length 2*n (b[2n-1] >= 2^63), u of length 3*n with u[n..3n-1] < b[0..2n-1].
// Output: q of length n, remainder written into u[0..2n-1].
static void bz_div_3n2n(uint64_t* q, uint64_t* u, const uint64_t* b, size_t n);

// Burnikel-Ziegler Div2n1n:
// Input: normalized b of length 2*m (or odd length), u of length 4*m with u[2m..4m-1] < b[0..2m-1].
// Output: q of length 2*m, remainder in u[0..2m-1].
void bz_div_2n1n(uint64_t* q, uint64_t* u, const uint64_t* b, size_t nb) {
    if (nb < BZ_DIV_THRESH || (nb & 1) != 0) {
        // Use Knuth D directly on 2*nb by nb (u has 2*nb limbs, top nb < b so q[nb]==0)
        // Note: mpn_divrem_knuth_norm writes q[0..nb] (nb+1 limbs) and reads u[0..2*nb-1],
        // so pass a temp q_top or handle directly:
        ScratchMark mark;
        uint64_t* qt = bigint_scratch().alloc(nb + 1);
        mpn_divrem_knuth_norm(qt, u, 2 * nb, b, nb);
        std::memcpy(q, qt, nb * sizeof(uint64_t));
        return;
    }
    size_t half = nb >> 1;
    // Upper half: (u[half..4*half-1]) / b -> q[half..2*half-1], rem in u[half..3*half-1]
    bz_div_3n2n(q + half, u + half, b, half);
    // Lower half: (u[0..3*half-1]) / b -> q[0..half-1], rem in u[0..2*half-1]
    bz_div_3n2n(q, u, b, half);
}

static void bz_div_3n2n(uint64_t* q, uint64_t* u, const uint64_t* b, size_t n) {
    // Fast skip when entire 3n-limb dividend u[0..3n-1] < b[0..2n-1] (q == 0!)
    if (mpn_norm(u + 2 * n, n) == 0 && mpn_cmp(u, b, 2 * n) < 0) {
        std::memset(q, 0, n * sizeof(uint64_t));
        return;
    }
    ScratchMark mark;
    const uint64_t* b1 = b + n;
    const uint64_t* b0 = b;
    // Compare top n limbs u[2n..3n-1] against b1[0..n-1]
    if (mpn_cmp(u + 2 * n, b1, n) < 0) {
        // Normal case: divide [u[n..3n-1]] (2n limbs) by b1 (n limbs) -> q (n limbs), rem in u[n..2n-1]
        bz_div_2n1n(q, u + n, b1, n);
    } else {
        // Rare case: u[2n..3n-1] == b1 -> q = B^n - 1
        std::memset(q, 0xFF, n * sizeof(uint64_t));
        // Subtract (B^n - 1) * b1 from u[n..3n-1] = u[n..3n-1] - b1*B^n + b1
        mpn_sub_n(u + 2 * n, u + 2 * n, b1, n);
        uint64_t c = mpn_add_n(u + n, u + n, b1, n);
        u[2 * n] += c;
    }
    // Compute d = q * b0 (2n limbs)
    uint64_t* d = bigint_scratch().alloc(2 * n);
    mpn_mul_dispatch(d, q, n, b0, n);

    // Subtract d from u[0..2n-1] (note u[2n] may be 0 or 1 from rare case above, or 0 in normal case)
    uint64_t top = u[2 * n];
    uint64_t br = mpn_sub_n(u, u, d, 2 * n);
    // While remainder is negative (top < br): decrement q and add b to u[0..2n-1] (at most 2 times!)
    int64_t signed_top = static_cast<int64_t>(top) - static_cast<int64_t>(br);
    while (signed_top < 0) {
        mpn_sub_1(q, q, n, 1);
        uint64_t c = mpn_add_n(u, u, b, 2 * n);
        signed_top += static_cast<int64_t>(c);
    }
    u[2 * n] = 0;
}

static constexpr size_t BARRETT_DIV_THRESH = 1536;

// Newton-Raphson approximate normalized reciprocal:
// Given normalized d[0..n-1] (d[n-1] >= 2^63), computes inv[0..n-1] such that
//   V = B^n + inv  satisfies  0 <= floor((B^(2n) - 1) / d) - V <= 3.
void mpn_invert_appr(uint64_t* inv, const uint64_t* d, size_t n) {
    ScratchMark mark;
    if (n <= 48) {
        // Exact basecase via Knuth D: (B^(2n) - 1 - B^n * d) / d = floor((B^(2n)-1)/d) - B^n
        uint64_t* u = bigint_scratch().alloc(2 * n);
        for (size_t i = 0; i < n; ++i) u[i] = ~0ULL;
        for (size_t i = 0; i < n; ++i) u[n + i] = ~d[i];
        uint64_t* qt = bigint_scratch().alloc(n + 1);
        mpn_divrem_knuth_norm(qt, u, 2 * n, d, n);
        std::memcpy(inv, qt, n * sizeof(uint64_t));
        return;
    }

    size_t h = (n >> 1) + 1;
    size_t l = n - h; // 1 <= l < h, 2*h - n in {1, 2}

    uint64_t* ih = bigint_scratch().alloc(h);
    mpn_invert_appr(ih, d + l, h);

    // T = (B^h + ih) * d (n + h + 1 limbs)
    uint64_t* T = bigint_scratch().alloc(n + h + 1);
    mpn_mul_dispatch(T, d, n, ih, h);
    T[n + h] = mpn_add_n(T + h, T + h, d, n);

    uint64_t vh_top = 1;
    while (T[n + h] > 0) {
        uint64_t br = mpn_sub(T, T, n + h, d, n);
        T[n + h] -= br;
        uint64_t vb = mpn_sub_1(ih, ih, h, 1);
        vh_top -= vb;
    }

    // E = B^(n+h) - T < 5 * B^n; extract E_hi = floor(E / B^h) (l + 1 limbs: E[h..n])
    bool low_nz = false;
    for (size_t i = 0; i < h; ++i) {
        if (T[i] != 0) { low_nz = true; break; }
    }
    uint64_t* eh = bigint_scratch().alloc(l + 1);
    for (size_t i = 0; i <= l; ++i) eh[i] = ~T[h + i];
    if (!low_nz) mpn_add_1(eh, eh, l + 1, 1);

    // V_{h,hi} = floor(V_h / B^(h - l)) (l + 1 limbs)
    uint64_t* vh_hi = bigint_scratch().alloc(l + 1);
    std::memcpy(vh_hi, ih + (h - l), l * sizeof(uint64_t));
    vh_hi[l] = vh_top;

    // P = eh * vh_hi (2*l + 2 limbs); corr = floor(P / B^l) = P[l .. 2*l + 1] (l + 2 limbs)
    uint64_t* P = bigint_scratch().alloc(2 * l + 2);
    mpn_mul_dispatch(P, eh, l + 1, vh_hi, l + 1);
    const uint64_t* corr = P + l;

    // V = V_h * B^l + corr -> inv = (ih * B^l + corr) mod B^n
    std::memcpy(inv, corr, l * sizeof(uint64_t));
    uint64_t c = mpn_add(inv + l, ih, h, corr + l, 2);
    if (vh_top + c > 1) {
        // Clamp defensively (mathematically unreachable for normalized d)
        for (size_t i = 0; i < n; ++i) inv[i] = ~0ULL;
    }
}

// Barrett 2n-by-n division using precomputed approximate reciprocal inv[0..n-1] of normalized b[0..n-1].
// Supports optional `zero_limbs` trailing-zero skip (used by decimal 10^D base conversion).
// Input: u[0..2*n-1] with u[n..2*n-1] < b[0..n-1].
// Output: exact q[0..n-1], exact remainder in u[0..n-1].
static void mpn_divrem_barrett_2n1n(uint64_t* q, uint64_t* u, const uint64_t* b, const uint64_t* inv,
                                    size_t n, size_t zero_limbs = 0) {
    ScratchMark mark;
    const uint64_t* u_hi = u + n;
    uint64_t* prod = bigint_scratch().alloc(2 * n);

    // q_est = floor(u_hi * (B^n + inv) / B^n) = u_hi + floor(u_hi * inv / B^n) <= q_true
    mpn_mul_dispatch(prod, u_hi, n, inv, n);
    uint64_t qc = mpn_add_n(q, u_hi, prod + n, n);
    if (qc != 0) {
        for (size_t i = 0; i < n; ++i) q[i] = ~0ULL;
    }

    // prod = q_est * b (2*n limbs); r = u - prod < 6 * b < 6 * B^n
    if (zero_limbs > 0) std::memset(prod, 0, zero_limbs * sizeof(uint64_t));
    mpn_mul_dispatch(prod + zero_limbs, q, n, b + zero_limbs, n - zero_limbs);
    mpn_sub_n(u, u, prod, n + 1);

    // Adjust q upward (at most 5 times, typically 0-1)
    while (u[n] > 0 || mpn_cmp(u, b, n) >= 0) {
        uint64_t sb = mpn_sub_n(u, u, b, n);
        u[n] -= sb;
        mpn_add_1(q, q, n, 1);
    }
}

void mpn_divrem_barrett_blocks(uint64_t* q, uint64_t* u, size_t na,
                               const uint64_t* b, const uint64_t* inv,
                               size_t nb, size_t zero_limbs) {
    ScratchMark mark;
    size_t t = (na + nb - 1) / nb;
    if (t < 2) t = 2;
    size_t work_len = t * nb;
    uint64_t* up = bigint_scratch().alloc(work_len);
    std::memcpy(up, u, na * sizeof(uint64_t));
    if (work_len > na) std::memset(up + na, 0, (work_len - na) * sizeof(uint64_t));

    uint64_t top_q = 0;
    if (mpn_cmp(up + (t - 1) * nb, b, nb) >= 0) {
        mpn_sub_n(up + (t - 1) * nb, up + (t - 1) * nb, b, nb);
        top_q = 1;
    }

    uint64_t* qfull = bigint_scratch().alloc((t - 1) * nb);
    for (size_t i = t - 1; i > 0; --i) {
        size_t pos = (i - 1) * nb;
        mpn_divrem_barrett_2n1n(qfull + pos, up + pos, b, inv, nb, zero_limbs);
    }

    size_t q_total = na - nb + 1;
    size_t qcopy = std::min(q_total, (t - 1) * nb);
    std::memcpy(q, qfull, qcopy * sizeof(uint64_t));
    if (qcopy < q_total) {
        std::memset(q + qcopy, 0, (q_total - qcopy) * sizeof(uint64_t));
        if (top_q && (t - 1) * nb < q_total) q[(t - 1) * nb] = 1;
    }
    std::memcpy(u, up, nb * sizeof(uint64_t));
}

void mpn_divrem_bz_norm(uint64_t* q, uint64_t* u, size_t na, const uint64_t* b, size_t nb) {
    // Pad b up to an even/power-friendly block size m = ceil(nb / 2^k) * 2^k so bz_div_2n1n can recurse deeply!
    ScratchMark mark;
    size_t k = 0;
    while ((nb >> k) >= BZ_DIV_THRESH) ++k;
    size_t step = size_t(1) << k;
    size_t m = ((nb + step - 1) / step) * step; // multiple of 2^k, m >= nb
    size_t pad = m - nb;

    // Shift both b and u up by `pad` limbs (equivalent to multiplying both by B^pad!)
    uint64_t* bp = bigint_scratch().alloc(m);
    if (pad > 0) std::memset(bp, 0, pad * sizeof(uint64_t));
    std::memcpy(bp + pad, b, nb * sizeof(uint64_t));

    // Break padded u into blocks of size m
    size_t up_len = na + pad;
    size_t t = (up_len + m - 1) / m;
    if (t < 2) t = 2;
    size_t work_len = t * m;
    uint64_t* up = bigint_scratch().alloc(work_len);
    std::memset(up, 0, work_len * sizeof(uint64_t));
    std::memcpy(up + pad, u, na * sizeof(uint64_t));

    uint64_t top_q = 0;
    if (mpn_cmp(up + (t - 1) * m, bp, m) >= 0) {
        mpn_sub_n(up + (t - 1) * m, up + (t - 1) * m, bp, m);
        top_q = 1;
    }

    uint64_t* qfull = bigint_scratch().alloc((t - 1) * m);
    for (size_t i = t - 1; i > 0; --i) {
        size_t pos = (i - 1) * m;
        bz_div_2n1n(qfull + pos, up + pos, bp, m);
    }

    size_t q_total = na - nb + 1;
    size_t qcopy = std::min(q_total, (t - 1) * m);
    std::memcpy(q, qfull, qcopy * sizeof(uint64_t));
    if (qcopy < q_total) {
        std::memset(q + qcopy, 0, (q_total - qcopy) * sizeof(uint64_t));
        if (top_q && (t - 1) * m < q_total) q[(t - 1) * m] = 1;
    }
    std::memcpy(u, up + pad, nb * sizeof(uint64_t));
}

// General normalized division: b[nb-1] >= 2^63, na >= nb >= 2.
// q gets na - nb + 1 limbs, u[0..nb-1] gets remainder.
static void mpn_divrem_norm(uint64_t* q, uint64_t* u, size_t na, const uint64_t* b, size_t nb) {
    size_t qlen = na - nb;
    if (nb < BZ_DIV_THRESH || qlen < BZ_DIV_THRESH / 2) {
        mpn_divrem_knuth_norm(q, u, na, b, nb);
        return;
    }

    if (nb >= BARRETT_DIV_THRESH) {
        ScratchMark mark;
        uint64_t* inv = bigint_scratch().alloc(nb);
        mpn_invert_appr(inv, b, nb);
        mpn_divrem_barrett_blocks(q, u, na, b, inv, nb, 0);
        return;
    }

    mpn_divrem_bz_norm(q, u, na, b, nb);
}

// General unnormalized mpn division: a[0..na-1] / b[0..nb-1], na >= nb >= 1, b[nb-1] != 0.
// q has na - nb + 1 limbs (may be nullptr if only remainder needed), r has nb limbs (may be nullptr).
void mpn_divrem(uint64_t* q, uint64_t* r, const uint64_t* a, size_t na, const uint64_t* b, size_t nb) {
    if (nb == 1) {
        ScratchMark mark;
        uint64_t* qbuf = q ? q : bigint_scratch().alloc(na);
        uint64_t rem = mpn_divrem_1(qbuf, a, na, b[0]);
        if (r) r[0] = rem;
        return;
    }
    ScratchMark mark;
    unsigned s = static_cast<unsigned>(std::countl_zero(b[nb - 1]));
    uint64_t* u = bigint_scratch().alloc(na + 1);
    const uint64_t* bn = b;
    uint64_t* b_buf = nullptr;
    if (s == 0) {
        std::memcpy(u, a, na * sizeof(uint64_t));
        u[na] = 0;
    } else {
        b_buf = bigint_scratch().alloc(nb);
        mpn_lshift(b_buf, b, nb, s);
        bn = b_buf;
        u[na] = mpn_lshift(u, a, na, s);
    }
    size_t qlen = na - nb + 1;
    uint64_t* qbuf = q ? q : bigint_scratch().alloc(qlen);
    if (u[na] != 0) {
        // u has na + 1 limbs, top limb is < bn[nb-1]
        // Note: mpn_divrem_norm writes na + 1 - nb + 1 limbs to q, top one is guaranteed 0!
        uint64_t* qt = bigint_scratch().alloc(qlen + 1);
        mpn_divrem_norm(qt, u, na + 1, bn, nb);
        std::memcpy(qbuf, qt, qlen * sizeof(uint64_t));
    } else {
        mpn_divrem_norm(qbuf, u, na, bn, nb);
    }
    if (r) {
        if (s == 0) std::memcpy(r, u, nb * sizeof(uint64_t));
        else mpn_rshift(r, u, nb, s);
    }
}

} // namespace bigint_detail

using namespace bigint_detail;

BigInt BigInt::mul(BigIntView a, BigIntView b) {
    if (a.is_zero() || b.is_zero()) return BigInt();
    bool neg = (a.neg != b.neg);
    if (a.limbs == b.limbs && a.len == b.len) {
        BigInt res = sqr(a);
        if (neg) res.negate();
        return res;
    }
    // Fast 1x1 path
    if (a.len == 1 && b.len == 1) {
        BigInt res;
        uint64_t hi, lo = mul64(a.limbs[0], b.limbs[0], hi);
        uint64_t* rp = res.alloc_uninit(hi ? 2 : 1);
        rp[0] = lo;
        if (hi) rp[1] = hi;
        res.set_size_and_normalize(hi ? 2 : 1, neg);
        return res;
    }
    BigInt res;
    size_t rn = a.len + b.len;
    uint64_t* rp = res.alloc_uninit(rn);
    mpn_mul_dispatch(rp, a.limbs, a.len, b.limbs, b.len);
    res.set_size_and_normalize(rn, neg);
    return res;
}

BigInt BigInt::sqr(BigIntView a) {
    if (a.is_zero()) return BigInt();
    BigInt res;
    size_t rn = 2 * a.len;
    uint64_t* rp = res.alloc_uninit(rn);
    mpn_sqr_dispatch(rp, a.limbs, a.len);
    res.set_size_and_normalize(rn, false);
    return res;
}

void BigInt::tdiv_qr(BigIntView a, BigIntView b, BigInt& q, BigInt& r) {
    assert(!b.is_zero());
    if (a.is_zero()) {
        q.set_zero();
        r.set_zero();
        return;
    }
    int cmp = mpn_cmp_var(a.limbs, a.len, b.limbs, b.len);
    if (cmp < 0) {
        q.set_zero();
        r = BigInt(a);
        return;
    }
    if (cmp == 0) {
        q.set_si((a.neg == b.neg) ? 1 : -1);
        r.set_zero();
        return;
    }
    bool qneg = (a.neg != b.neg);
    bool rneg = a.neg;
    size_t qlen = a.len - b.len + 1;
    size_t rlen = b.len;
    BigInt q_out, r_out;
    uint64_t* qp = q_out.alloc_uninit(qlen);
    uint64_t* rp = r_out.alloc_uninit(rlen);
    mpn_divrem(qp, rp, a.limbs, a.len, b.limbs, b.len);
    q_out.set_size_and_normalize(qlen, qneg);
    r_out.set_size_and_normalize(rlen, rneg);
    q = std::move(q_out);
    r = std::move(r_out);
}

BigInt BigInt::tdiv_q(BigIntView a, BigIntView b) {
    assert(!b.is_zero());
    if (a.is_zero()) return BigInt();
    int cmp = mpn_cmp_var(a.limbs, a.len, b.limbs, b.len);
    if (cmp < 0) return BigInt();
    if (cmp == 0) return BigInt((a.neg == b.neg) ? int64_t(1) : int64_t(-1));
    size_t qlen = a.len - b.len + 1;
    BigInt q;
    uint64_t* qp = q.alloc_uninit(qlen);
    mpn_divrem(qp, nullptr, a.limbs, a.len, b.limbs, b.len);
    q.set_size_and_normalize(qlen, a.neg != b.neg);
    return q;
}

BigInt BigInt::tdiv_r(BigIntView a, BigIntView b) {
    assert(!b.is_zero());
    if (a.is_zero()) return BigInt();
    int cmp = mpn_cmp_var(a.limbs, a.len, b.limbs, b.len);
    if (cmp < 0) return BigInt(a);
    if (cmp == 0) return BigInt();
    if (b.len == 1) {
        uint64_t rem = mpn_mod_1(a.limbs, a.len, b.limbs[0]);
        BigInt r(rem);
        if (a.neg) r.negate();
        return r;
    }
    BigInt r;
    uint64_t* rp = r.alloc_uninit(b.len);
    mpn_divrem(nullptr, rp, a.limbs, a.len, b.limbs, b.len);
    r.set_size_and_normalize(b.len, a.neg);
    return r;
}

void BigInt::fdiv_qr(BigIntView a, BigIntView b, BigInt& q, BigInt& r) {
    BigInt q_out, r_out;
    tdiv_qr(a, b, q_out, r_out);
    if (!r_out.is_zero() && (a.neg != b.neg)) {
        q_out = sub_ui(q_out, 1);
        r_out = add(r_out, b);
    }
    q = std::move(q_out);
    r = std::move(r_out);
}

BigInt BigInt::fdiv_q(BigIntView a, BigIntView b) {
    BigInt q, r;
    fdiv_qr(a, b, q, r);
    return q;
}

BigInt BigInt::fdiv_r(BigIntView a, BigIntView b) {
    BigInt r = tdiv_r(a, b);
    if (!r.is_zero() && (a.neg != b.neg)) {
        r = add(r, b);
    }
    return r;
}

BigInt BigInt::cdiv_q(BigIntView a, BigIntView b) {
    BigInt q, r;
    tdiv_qr(a, b, q, r);
    if (!r.is_zero() && (a.neg == b.neg)) {
        q = add_ui(q, 1);
    }
    return q;
}

BigInt BigInt::divexact(BigIntView a, BigIntView b) {
    if (b.len == 1) {
        uint64_t d = b.limbs[0];
        if (d == 1) return b.neg ? neg(a) : BigInt(a);
        if (a.is_zero()) return BigInt();
        // Hensel odd exact division mod 2^64 (super fast for 1-limb divisors!)
        unsigned tz = static_cast<unsigned>(std::countr_zero(d));
        uint64_t odd_d = d >> tz;
        uint64_t inv = modinv_u64(odd_d);
        BigInt res;
        uint64_t* rp = res.alloc_uninit(a.len);
        const uint64_t* src = a.limbs;
        size_t n = a.len;
        if (tz > 0) {
            mpn_rshift(rp, src, n, tz);
            src = rp;
            n = mpn_norm(rp, n);
        }
        uint64_t borrow = 0;
        for (size_t i = 0; i < n; ++i) {
            uint64_t ai = src[i];
            uint64_t s = ai - borrow;
            uint64_t b1 = (ai < borrow) ? 1ULL : 0ULL;
            uint64_t qi = s * inv;
            rp[i] = qi;
            uint64_t hi;
            mul64(qi, odd_d, hi);
            borrow = hi + b1;
        }
        res.set_size_and_normalize(n, a.neg != b.neg);
        return res;
    }
    return tdiv_q(a, b);
}

BigInt BigInt::mod(BigIntView a, BigIntView b) {
    BigInt r = tdiv_r(a, b);
    if (r.is_neg()) r = add(r, b.abs_view());
    return r;
}

int64_t BigInt::tdiv_r_si(BigIntView a, int64_t d) noexcept {
    assert(d != 0);
    if (a.is_zero()) return 0;
    uint64_t ud = (d > 0) ? static_cast<uint64_t>(d) : (0ULL - static_cast<uint64_t>(d));
    uint64_t rem = mpn_mod_1(a.limbs, a.len, ud);
    return a.neg ? -static_cast<int64_t>(rem) : static_cast<int64_t>(rem);
}

uint64_t BigInt::mod_ui(BigIntView a, uint64_t d) noexcept {
    assert(d != 0);
    if (a.is_zero()) return 0;
    uint64_t rem = mpn_mod_1(a.limbs, a.len, d);
    if (a.neg && rem != 0) rem = d - rem;
    return rem;
}


} // namespace guile
