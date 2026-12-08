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

using namespace bigint_detail;

namespace {

// ============================================================================
// Section 6: Fast GCD (1-limb Binary -> 64-bit Lehmer -> Half-GCD) & ModInv
// ============================================================================

static inline uint64_t gcd_u64(uint64_t a, uint64_t b) noexcept {
    if (a == 0) return b;
    if (b == 0) return a;
    unsigned sa = static_cast<unsigned>(std::countr_zero(a));
    unsigned sb = static_cast<unsigned>(std::countr_zero(b));
    unsigned shift = std::min(sa, sb);
    a >>= sa;
    b >>= sb;
    while (a != b) {
        if (a > b) {
            a -= b;
            a >>= std::countr_zero(a);
        } else {
            b -= a;
            b >>= std::countr_zero(b);
        }
    }
    return a << shift;
}

// Lehmer 64-bit inner step: given top 64-bit approximations (ah, bh) with ah >= bh,
// compute unimodular 2x2 matrix [[u00, -u01], [-u10, u11]] (or opposite parity) such that
// [a', b'] = M * [a, b] reduces a, b by ~30-60 bits without division on full bignums!
struct LehmerMat {
    uint64_t u00, u01, u10, u11;
    bool odd_steps;
};

// Unified 64-bit Lehmer step with zero-division q=1/q=2 fast paths!
// StrictBound=false: standard GCD Lehmer step (r < n01 / r < n00).
// StrictBound=true:  raw HGCD step above target_limbs (r <= n01 / r <= n00, guarantees b_new >= B^target_limbs).
// Matrix entries are strictly clamped to < 2^62 so apply_lehmer's signed i128 products never overflow!
template <bool StrictBound>
static inline bool lehmer_step64_impl(uint64_t ah, uint64_t bh, LehmerMat& m) noexcept {
    constexpr uint64_t MAX_U = (1ULL << 62);
    uint64_t u00 = 1, u01 = 0, u10 = 0, u11 = 1;
    bool odd = false;
    while (bh > 0) {
        uint64_t r, n00, n01;
        uint64_t diff = ah - bh;
        if (diff < bh) {
            r = diff;
            n00 = u00 + u10;
            n01 = u01 + u11;
        } else {
            uint64_t diff2 = diff - bh;
            if (diff2 < bh) {
                r = diff2;
                n00 = u00 + (u10 << 1);
                n01 = u01 + (u11 << 1);
            } else {
                uint64_t q = ah / bh;
                if (q > 0xFFFFFFFFULL) break;
                if (u10 > 0 && q > (MAX_U - u00) / u10) break;
                if (u11 > 0 && q > (MAX_U - u01) / u11) break;
                r = ah - q * bh;
                n00 = u00 + q * u10;
                n01 = u01 + q * u11;
            }
        }
        if (n00 >= MAX_U || n01 >= MAX_U) break;
        if (!odd) {
            if constexpr (StrictBound) {
                if (r <= n01 || bh - r < n00 + u10) break;
            } else {
                if (r < n01 || bh - r < n00 + u10) break;
            }
        } else {
            if constexpr (StrictBound) {
                if (r <= n00 || bh - r < n01 + u11) break;
            } else {
                if (r < n00 || bh - r < n01 + u11) break;
            }
        }
        ah = bh; bh = r;
        u00 = u10; u10 = n00;
        u01 = u11; u11 = n01;
        odd = !odd;
    }
    if (u10 == 0) return false;
    m = {u00, u01, u10, u11, odd};
    return true;
}

static inline bool lehmer_step64(uint64_t ah, uint64_t bh, LehmerMat& m) noexcept {
    return lehmer_step64_impl<false>(ah, bh, m);
}

// Helper: extract top 64 bits of (a, b) aligned to bit-length of a (na >= nb >= 1, a[na-1] != 0)
static inline void extract_top64(const uint64_t* a, size_t na, const uint64_t* b, size_t nb,
                                 uint64_t& ah, uint64_t& bh) noexcept {
    unsigned lz = static_cast<unsigned>(std::countl_zero(a[na - 1]));
    if (lz == 0) {
        ah = a[na - 1];
        bh = (nb == na) ? b[nb - 1] : 0ULL;
    } else {
        ah = (a[na - 1] << lz) | (na >= 2 ? (a[na - 2] >> (64 - lz)) : 0ULL);
        uint64_t b_hi = (nb == na) ? b[nb - 1] : 0ULL;
        uint64_t b_lo = (nb >= na - 1 && na >= 2) ? b[na - 2] : 0ULL;
        bh = (b_hi << lz) | (b_lo >> (64 - lz));
    }
}

// Dispatch Lehmer: 64-bit Lehmer for <= 48 limbs (fastest per step), 128-bit double-limb for > 48 limbs!
static inline bool lehmer_step_auto(const uint64_t* a, size_t na, const uint64_t* b, size_t nb, LehmerMat& m) noexcept {
#if defined(__SIZEOF_INT128__)
    if (na > 48) {
        unsigned lz = static_cast<unsigned>(std::countl_zero(a[na - 1]));
        auto get_b = [&](size_t idx) -> uint64_t { return idx < nb ? b[idx] : 0ULL; };
        u128 ah, bh;
        if (lz == 0) {
            ah = (static_cast<u128>(a[na - 1]) << 64) | a[na - 2];
            bh = (static_cast<u128>(get_b(na - 1)) << 64) | get_b(na - 2);
        } else {
            uint64_t a2 = (a[na - 1] << lz) | (a[na - 2] >> (64 - lz));
            uint64_t a1 = (a[na - 2] << lz) | (a[na - 3] >> (64 - lz));
            ah = (static_cast<u128>(a2) << 64) | a1;
            uint64_t bv2 = get_b(na - 1), bv1 = get_b(na - 2), bv0 = get_b(na - 3);
            uint64_t b2 = (bv2 << lz) | (bv1 >> (64 - lz));
            uint64_t b1 = (bv1 << lz) | (bv0 >> (64 - lz));
            bh = (static_cast<u128>(b2) << 64) | b1;
        }
        uint64_t u00 = 1, u01 = 0, u10 = 0, u11 = 1;
        bool odd = false;
        constexpr uint64_t MAX_U = 1ULL << 62;
        while (bh > 0) {
            uint64_t n00, n01;
            u128 r;
            u128 diff = ah - bh;
            if (diff < bh) {
                // Fast q = 1 (zero division!)
                r = diff;
                n00 = u00 + u10;
                n01 = u01 + u11;
                if ((n00 | n01) >= MAX_U) break;
            } else {
                u128 diff2 = diff - bh;
                if (diff2 < bh) {
                    // Fast q = 2 (zero division!)
                    r = diff2;
                    n00 = u00 + (u10 << 1);
                    n01 = u01 + (u11 << 1);
                    if ((n00 | n01) >= MAX_U) break;
                } else {
                    uint64_t q;
                    uint64_t bhi = static_cast<uint64_t>(bh >> 64);
                    if (bhi >= (1ULL << 32)) {
                        uint64_t ahi = static_cast<uint64_t>(ah >> 64);
                        q = ahi / (bhi + 1ULL);
                        r = ah - static_cast<u128>(q) * bh;
                        while (r >= bh) { r -= bh; ++q; }
                    } else {
                        u128 q128 = ah / bh;
                        if (q128 > 0xFFFFFFFFULL) break;
                        q = static_cast<uint64_t>(q128);
                        r = ah - q128 * bh;
                    }
                    if ((u10 >= (1ULL << 30) && q > (MAX_U - u00) / u10) ||
                        (u11 >= (1ULL << 30) && q > (MAX_U - u01) / u11)) break;
                    n00 = u00 + q * u10;
                    n01 = u01 + q * u11;
                    if ((n00 | n01) >= MAX_U) break;
                }
            }
            if (!odd) {
                if (r < n01 || bh - r < static_cast<u128>(n00) + u10) break;
            } else {
                if (r < n00 || bh - r < static_cast<u128>(n01) + u11) break;
            }
            ah = bh; bh = r;
            u00 = u10; u10 = n00;
            u01 = u11; u11 = n01;
            odd = !odd;
        }
        if (u10 > 0) {
            m = {u00, u01, u10, u11, odd};
            return true;
        }
        return false;
    }
#endif
    uint64_t ah, bh;
    extract_top64(a, na, b, nb, ah, bh);
    return lehmer_step64(ah, bh, m);
}

// Fused single-pass apply_lehmer: reads a[i], b[i] once instead of 4 passes!
static void apply_lehmer(uint64_t* a, size_t& na, uint64_t* b, size_t& nb, const LehmerMat& m) {
#if defined(__SIZEOF_INT128__)
    ScratchMark mark;
    size_t n = na;
    uint64_t* na_buf = bigint_scratch().alloc(n + 1);
    uint64_t* nb_buf = bigint_scratch().alloc(n + 1);
    // Compute a' = (-1)^odd * (u00*a - u01*b), b' = (-1)^odd * (-u10*a + u11*b)
    // Both a' and b' are guaranteed non-negative!
    i128 ca = 0, cb = 0;
    if (!m.odd_steps) {
        for (size_t i = 0; i < n; ++i) {
            uint64_t ai = a[i];
            uint64_t bi = (i < nb) ? b[i] : 0ULL;
            // u00*ai - u01*bi + ca
            i128 pa = static_cast<i128>(static_cast<u128>(ai) * m.u00) - static_cast<i128>(static_cast<u128>(bi) * m.u01) + ca;
            // Note: u00, u01 < 2^62, so ai*u00 < 2^126 fits in signed i128 without overflow!
            na_buf[i] = static_cast<uint64_t>(pa);
            ca = pa >> 64;

            i128 pb = static_cast<i128>(static_cast<u128>(bi) * m.u11) - static_cast<i128>(static_cast<u128>(ai) * m.u10) + cb;
            nb_buf[i] = static_cast<uint64_t>(pb);
            cb = pb >> 64;
        }
    } else {
        for (size_t i = 0; i < n; ++i) {
            uint64_t ai = a[i];
            uint64_t bi = (i < nb) ? b[i] : 0ULL;
            i128 pa = static_cast<i128>(static_cast<u128>(bi) * m.u01) - static_cast<i128>(static_cast<u128>(ai) * m.u00) + ca;
            na_buf[i] = static_cast<uint64_t>(pa);
            ca = pa >> 64;

            i128 pb = static_cast<i128>(static_cast<u128>(ai) * m.u10) - static_cast<i128>(static_cast<u128>(bi) * m.u11) + cb;
            nb_buf[i] = static_cast<uint64_t>(pb);
            cb = pb >> 64;
        }
    }
    na_buf[n] = static_cast<uint64_t>(ca);
    nb_buf[n] = static_cast<uint64_t>(cb);
    size_t nna = mpn_norm(na_buf, n + 1);
    size_t nnb = mpn_norm(nb_buf, n + 1);
    if (nna > 0) std::memcpy(a, na_buf, nna * sizeof(uint64_t));
    na = nna;
    if (nnb > 0) std::memcpy(b, nb_buf, nnb * sizeof(uint64_t));
    nb = nnb;
#else
    ScratchMark mark;
    size_t sz = na + 1;
    uint64_t* t1 = bigint_scratch().alloc(sz);
    uint64_t* t2 = bigint_scratch().alloc(sz);
    uint64_t* na_buf = bigint_scratch().alloc(sz);
    uint64_t* nb_buf = bigint_scratch().alloc(sz);

    t1[na] = mpn_mul_1(t1, a, na, m.u00);
    size_t l1 = mpn_norm(t1, na + 1);
    t2[nb] = mpn_mul_1(t2, b, nb, m.u01);
    size_t l2 = mpn_norm(t2, nb + 1);
    size_t nna;
    if (!m.odd_steps) { mpn_sub(na_buf, t1, l1, t2, l2); nna = mpn_norm(na_buf, l1); }
    else              { mpn_sub(na_buf, t2, l2, t1, l1); nna = mpn_norm(na_buf, l2); }

    t1[na] = mpn_mul_1(t1, a, na, m.u10);
    l1 = mpn_norm(t1, na + 1);
    t2[nb] = mpn_mul_1(t2, b, nb, m.u11);
    l2 = mpn_norm(t2, nb + 1);
    size_t nnb;
    if (!m.odd_steps) { mpn_sub(nb_buf, t2, l2, t1, l1); nnb = mpn_norm(nb_buf, l2); }
    else              { mpn_sub(nb_buf, t1, l1, t2, l2); nnb = mpn_norm(nb_buf, l1); }

    if (nna > 0) std::memcpy(a, na_buf, nna * sizeof(uint64_t));
    na = nna;
    if (nnb > 0) std::memcpy(b, nb_buf, nnb * sizeof(uint64_t));
    nb = nnb;
#endif
}

struct HgcdMat {
    BigInt u00, u01, u10, u11;
    bool odd = false;

    static HgcdMat identity() {
        HgcdMat m;
        m.u00.set_ui(1); m.u11.set_ui(1);
        return m;
    }

    static HgcdMat compose(const HgcdMat& m2, const HgcdMat& m1) {
        HgcdMat r;
        r.odd = (m2.odd != m1.odd);
        r.u00 = BigInt::add(BigInt::mul(m2.u00, m1.u00), BigInt::mul(m2.u01, m1.u10));
        r.u01 = BigInt::add(BigInt::mul(m2.u00, m1.u01), BigInt::mul(m2.u01, m1.u11));
        r.u10 = BigInt::add(BigInt::mul(m2.u10, m1.u00), BigInt::mul(m2.u11, m1.u10));
        r.u11 = BigInt::add(BigInt::mul(m2.u10, m1.u01), BigInt::mul(m2.u11, m1.u11));
        return r;
    }

    // Fast O(n) left-multiply by single-limb LehmerMat: M = L * M (zero BigInt::mul!)
    void left_mul_lehmer(const LehmerMat& L) {
        odd = (odd != L.odd_steps);
        BigInt n00 = BigInt::add(BigInt::mul_ui(u00, L.u00), BigInt::mul_ui(u10, L.u01));
        BigInt n01 = BigInt::add(BigInt::mul_ui(u01, L.u00), BigInt::mul_ui(u11, L.u01));
        BigInt n10 = BigInt::add(BigInt::mul_ui(u00, L.u10), BigInt::mul_ui(u10, L.u11));
        BigInt n11 = BigInt::add(BigInt::mul_ui(u01, L.u10), BigInt::mul_ui(u11, L.u11));
        u00 = std::move(n00); u01 = std::move(n01);
        u10 = std::move(n10); u11 = std::move(n11);
    }

    // Fast left-multiply by single Euclidean step [[0, -1], [-1, q]] with odd=true
    void left_mul_quotient(BigIntView q) {
        odd = !odd;
        BigInt n00 = std::move(u10);
        BigInt n01 = std::move(u11);
        BigInt n10 = BigInt::add(u00, BigInt::mul(q, n00));
        BigInt n11 = BigInt::add(u01, BigInt::mul(q, n01));
        u00 = std::move(n00); u01 = std::move(n01);
        u10 = std::move(n10); u11 = std::move(n11);
    }

    // Apply this matrix to (a, b) -> (a', b')
    void apply(BigInt& a, BigInt& b) const {
        BigInt t1 = BigInt::mul(u00, a);
        BigInt t2 = BigInt::mul(u01, b);
        BigInt t3 = BigInt::mul(u10, a);
        BigInt t4 = BigInt::mul(u11, b);
        if (!odd) {
            a = BigInt::sub(t1, t2);
            b = BigInt::sub(t4, t3);
        } else {
            a = BigInt::sub(t2, t1);
            b = BigInt::sub(t3, t4);
        }
    }
    // Apply this matrix to (a, b) where a_hi = a >> (s*64), b_hi = b >> (s*64) have ALREADY been
    // reduced to (a_hi_red, b_hi_red) = M * (a_hi, b_hi):
    //   M * (a_hi*B^s + a_lo, b_hi*B^s + b_lo) = (a_hi_red*B^s, b_hi_red*B^s) + M * (a_lo, b_lo)!!
    // Cuts the matrix-vector multiplication size in HALF!
    void apply_split(BigInt& a, BigInt& b, size_t s, const BigInt& a_hi_red, const BigInt& b_hi_red) const {
        auto low_slice = [&](const BigInt& x) -> BigIntView {
            size_t l = std::min(x.size(), s);
            l = mpn_norm(x.data(), l);
            return {x.data(), l, false};
        };
        BigIntView alo = low_slice(a);
        BigIntView blo = low_slice(b);
        BigInt t1 = BigInt::mul(u00, alo);
        BigInt t2 = BigInt::mul(u01, blo);
        BigInt t3 = BigInt::mul(u10, alo);
        BigInt t4 = BigInt::mul(u11, blo);
        BigInt da = !odd ? BigInt::sub(t1, t2) : BigInt::sub(t2, t1);
        BigInt db = !odd ? BigInt::sub(t4, t3) : BigInt::sub(t3, t4);
        a = BigInt::add(BigInt::mul_2exp(a_hi_red, s * 64), da);
        b = BigInt::add(BigInt::mul_2exp(b_hi_red, s * 64), db);
    }
};

static constexpr size_t HGCD_THRESH = 64; // limbs

// Raw 64-bit Lehmer step on unshifted top limbs (ah, bh) above target_limbs (single-source template!).
static inline bool lehmer_step64_raw(uint64_t ah, uint64_t bh, LehmerMat& m) noexcept {
    return lehmer_step64_impl<true>(ah, bh, m);
}

static HgcdMat hgcd_rec(BigInt& a, BigInt& b);

// Flat-array zero-allocation hgcd_basecase: keeps M = (u00, u01, u10, u11) on ScratchArena!
static HgcdMat hgcd_basecase(BigInt& a, BigInt& b, size_t target_limbs) {
    ScratchMark mark;
    size_t cap = a.size() + 4;
    uint64_t* u00 = bigint_scratch().alloc(cap); size_t l00 = 1; u00[0] = 1;
    uint64_t* u01 = bigint_scratch().alloc(cap); size_t l01 = 0;
    uint64_t* u10 = bigint_scratch().alloc(cap); size_t l10 = 0;
    uint64_t* u11 = bigint_scratch().alloc(cap); size_t l11 = 1; u11[0] = 1;
    uint64_t* t0  = bigint_scratch().alloc(cap);
    uint64_t* t1  = bigint_scratch().alloc(cap);
    bool odd = false;

    auto mul_add_col = [&](uint64_t* x, size_t& lx, uint64_t* y, size_t& ly, const LehmerMat& L) {
        size_t n = std::max(lx, ly);
        if (n == 0) return;
        // nx = L.u00*x + L.u01*y, ny = L.u10*x + L.u11*y
#if defined(__SIZEOF_INT128__)
        u128 cx = 0, cy = 0;
        for (size_t i = 0; i < n; ++i) {
            uint64_t xi = (i < lx) ? x[i] : 0ULL;
            uint64_t yi = (i < ly) ? y[i] : 0ULL;
            u128 px = static_cast<u128>(xi) * L.u00 + static_cast<u128>(yi) * L.u01 + cx;
            t0[i] = static_cast<uint64_t>(px);
            cx = px >> 64;
            u128 py = static_cast<u128>(xi) * L.u10 + static_cast<u128>(yi) * L.u11 + cy;
            t1[i] = static_cast<uint64_t>(py);
            cy = py >> 64;
        }
        size_t nlx = n, nly = n;
        while (cx > 0) { t0[nlx++] = static_cast<uint64_t>(cx); cx >>= 64; }
        while (cy > 0) { t1[nly++] = static_cast<uint64_t>(cy); cy >>= 64; }
        nlx = mpn_norm(t0, nlx);
        nly = mpn_norm(t1, nly);
        if (nlx > 0) std::memcpy(x, t0, nlx * sizeof(uint64_t));
        if (nly > 0) std::memcpy(y, t1, nly * sizeof(uint64_t));
        lx = nlx; ly = nly;
#else
        BigInt bx(BigIntView{x, lx, false}), by(BigIntView{y, ly, false});
        BigInt nx = BigInt::add(BigInt::mul_ui(bx, L.u00), BigInt::mul_ui(by, L.u01));
        BigInt ny = BigInt::add(BigInt::mul_ui(bx, L.u10), BigInt::mul_ui(by, L.u11));
        lx = nx.size(); ly = ny.size();
        if (lx > 0) std::memcpy(x, nx.data(), lx * sizeof(uint64_t));
        if (ly > 0) std::memcpy(y, ny.data(), ly * sizeof(uint64_t));
#endif
    };

    auto apply_q = [&](const BigInt& q) {
        odd = !odd;
        // (u00, u10) -> (u10, u00 + q*u10); (u01, u11) -> (u11, u01 + q*u11)
        auto step_col = [&](uint64_t* x, size_t& lx, uint64_t* y, size_t& ly) {
            if (ly == 0) {
                if (lx > 0) std::memcpy(y, x, lx * sizeof(uint64_t));
                ly = lx; lx = 0;
                return;
            }
            size_t ql = q.size();
            size_t pl = ql + ly;
            if (ql >= ly) mpn_mul_dispatch(t0, q.data(), ql, y, ly);
            else mpn_mul_dispatch(t0, y, ly, q.data(), ql);
            pl = mpn_norm(t0, pl);
            // t0 += x
            if (lx > 0) {
                if (pl >= lx) {
                    uint64_t c = mpn_add(t0, t0, pl, x, lx);
                    if (c) t0[pl++] = c;
                } else {
                    uint64_t c = mpn_add(t0, x, lx, t0, pl);
                    pl = lx;
                    if (c) t0[pl++] = c;
                }
            }
            // x = old y; y = t0
            std::memcpy(x, y, ly * sizeof(uint64_t));
            lx = ly;
            if (pl > 0) std::memcpy(y, t0, pl * sizeof(uint64_t));
            ly = pl;
        };
        step_col(u00, l00, u10, l10);
        step_col(u01, l01, u11, l11);
    };

    auto apply_q1 = [&]() {
        odd = !odd;
        auto step_col1 = [&](uint64_t* x, size_t& lx, uint64_t* y, size_t& ly) {
            // (x, y) -> (y, x + y)
            if (lx == 0) {
                std::memcpy(x, y, ly * sizeof(uint64_t));
                lx = ly;
                return;
            }
            if (ly == 0) {
                std::memcpy(y, x, lx * sizeof(uint64_t));
                ly = lx; lx = 0;
                return;
            }
            size_t pl = std::max(lx, ly);
            uint64_t c = (lx >= ly) ? mpn_add(t0, x, lx, y, ly) : mpn_add(t0, y, ly, x, lx);
            if (c) t0[pl++] = c;
            std::memcpy(x, y, ly * sizeof(uint64_t));
            lx = ly;
            std::memcpy(y, t0, pl * sizeof(uint64_t));
            ly = pl;
        };
        step_col1(u00, l00, u10, l10);
        step_col1(u01, l01, u11, l11);
    };

    while (b.size() > target_limbs) {
        if (BigInt::cmp_abs(a, b) < 0) break;
        LehmerMat lm;
        if (a.size() >= 2 && a.size() <= b.size() + 1 && b.size() >= target_limbs + 2 && lehmer_step_auto(a.data(), a.size(), b.data(), b.size(), lm)) {
            size_t na = a.size(), nb = b.size();
            apply_lehmer(a.data(), na, b.data(), nb, lm);
            a.set_size_and_normalize(na, false);
            b.set_size_and_normalize(nb, false);
            odd = (odd != lm.odd_steps);
            mul_add_col(u00, l00, u10, l10, lm);
            mul_add_col(u01, l01, u11, l11, lm);
            continue;
        }
        // Near target_limbs: use exact unshifted top-limb Lehmer so we NEVER overshoot target_limbs!
        if (a.size() == target_limbs + 1 && b.size() == target_limbs + 1 &&
            lehmer_step64_raw(a.data()[target_limbs], b.data()[target_limbs], lm)) {
            size_t na = a.size(), nb = b.size();
            apply_lehmer(a.data(), na, b.data(), nb, lm);
            a.set_size_and_normalize(na, false);
            b.set_size_and_normalize(nb, false);
            odd = (odd != lm.odd_steps);
            mul_add_col(u00, l00, u10, l10, lm);
            mul_add_col(u01, l01, u11, l11, lm);
            continue;
        }
        // Fast q = 1 check (avoids Knuth D division completely on Fibonacci-like steps!)
        BigInt diff = BigInt::sub(a, b);
        if (BigInt::cmp_abs(diff, b) < 0) {
            if (diff.size() <= target_limbs) break;
            apply_q1();
            a = std::move(b);
            b = std::move(diff);
            continue;
        }
        BigInt q, r;
        BigInt::tdiv_qr(a, b, q, r);
        if (r.size() <= target_limbs) break;
        apply_q(q);
        a = std::move(b);
        b = std::move(r);
    }

    HgcdMat M;
    M.odd = odd;
    M.u00 = BigInt(BigIntView{u00, l00, false});
    M.u01 = BigInt(BigIntView{u01, l01, false});
    M.u10 = BigInt(BigIntView{u10, l10, false});
    M.u11 = BigInt(BigIntView{u11, l11, false});
    return M;
}

static HgcdMat hgcd_rec(BigInt& a, BigInt& b) {
    size_t n = a.size();
    size_t s = (n + 1) >> 1;
    if (b.size() <= s) return HgcdMat::identity();
    if (n < HGCD_THRESH) {
        return hgcd_basecase(a, b, s);
    }

    // 1. Recursive HGCD on top half (a >> s limbs, b >> s limbs), returning BOTH M1 and reduced (a_hi, b_hi)!
    BigInt a_hi = BigInt::tdiv_q_2exp(a, s * 64);
    BigInt b_hi = BigInt::tdiv_q_2exp(b, s * 64);
    HgcdMat M1 = hgcd_rec(a_hi, b_hi);
    M1.apply_split(a, b, s, a_hi, b_hi);
    if (a.is_neg() || b.is_neg() || b.size() <= s) return M1;
    if (BigInt::cmp_abs(a, b) < 0) return M1;

    // 2. One Euclidean quotient step on full (a, b)
    BigInt q, r;
    BigInt::tdiv_qr(a, b, q, r);
    if (r.size() <= s) return M1;
    M1.left_mul_quotient(q);
    a = std::move(b);
    b = std::move(r);
    if (b.size() <= s) return M1;

    // 3. Second recursive HGCD on remaining excess above s
    size_t shift = (2 * s > a.size()) ? (2 * s - a.size()) : 0;
    if (shift >= a.size() || b.size() <= shift) return M1;
    BigInt a2 = BigInt::tdiv_q_2exp(a, shift * 64);
    BigInt b2 = BigInt::tdiv_q_2exp(b, shift * 64);
    if (BigInt::cmp_abs(a2, b2) < 0) return M1;
    HgcdMat M2 = hgcd_rec(a2, b2);
    M2.apply_split(a, b, shift, a2, b2);
    return HgcdMat::compose(M2, M1);
}

// Top-level Half-GCD reduction for BigInt::gcd: reduces (a, b) from n limbs down to ~n/2 limbs
// WITHOUT computing the expensive top-level HgcdMat::compose(M2, M1) (8 large multiplications saved!).
static void hgcd_reduce_inplace(BigInt& a, BigInt& b) {
    size_t n = a.size();
    size_t s = (n + 1) >> 1;
    if (b.size() <= s) return;
    if (n < HGCD_THRESH) {
        (void)hgcd_basecase(a, b, s);
        a.abs_inplace();
        b.abs_inplace();
        if (BigInt::cmp_abs(a, b) < 0) std::swap(a, b);
        return;
    }

    // 1. Reduce top half and apply M1 only to low half (no compose!)
    BigInt a_hi = BigInt::tdiv_q_2exp(a, s * 64);
    BigInt b_hi = BigInt::tdiv_q_2exp(b, s * 64);
    HgcdMat M1 = hgcd_rec(a_hi, b_hi);
    M1.apply_split(a, b, s, a_hi, b_hi);
    a.abs_inplace();
    b.abs_inplace();
    if (BigInt::cmp_abs(a, b) < 0) std::swap(a, b);
    if (b.is_zero() || b.size() <= s) return;

    // 2. One Euclidean remainder step (no matrix update needed!)
    BigInt r = BigInt::tdiv_r(a, b);
    a = std::move(b);
    b = std::move(r);
    if (b.is_zero() || b.size() <= s) return;

    // 3. Second HGCD on remaining excess above s (no compose!)
    size_t shift = (2 * s > a.size()) ? (2 * s - a.size()) : 0;
    if (shift >= a.size() || b.size() <= shift) return;
    BigInt a2 = BigInt::tdiv_q_2exp(a, shift * 64);
    BigInt b2 = BigInt::tdiv_q_2exp(b, shift * 64);
    if (BigInt::cmp_abs(a2, b2) < 0) return;
    HgcdMat M2 = hgcd_rec(a2, b2);
    M2.apply_split(a, b, shift, a2, b2);
    a.abs_inplace();
    b.abs_inplace();
    if (BigInt::cmp_abs(a, b) < 0) std::swap(a, b);
}


// ============================================================================
// Section 8: Montgomery Multiplication & Sliding-Window Modular Exponentiation
// ============================================================================

// CIOS Montgomery multiplication: r[0..n-1] = a * b * R^-1 mod m (a, b < m, m odd, n limbs)
// n0inv = -m[0]^-1 mod 2^64. r must not alias a or b.
static void mont_mul_cios(uint64_t* r, const uint64_t* a, const uint64_t* b,
                          const uint64_t* m, size_t n, uint64_t n0inv) {
    ScratchMark mark;
    uint64_t* t = bigint_scratch().alloc(n + 2);
    std::memset(t, 0, (n + 2) * sizeof(uint64_t));

    for (size_t i = 0; i < n; ++i) {
        // t += a * b[i]
        uint64_t c1 = mpn_addmul_1(t, a, n, b[i]);
        uint64_t s1 = t[n] + c1;
        uint64_t c2 = (s1 < c1) ? 1ULL : 0ULL;
        t[n] = s1;
        t[n + 1] = c2;

        // Reduction step: u = t[0] * n0inv mod 2^64; t = (t + u * m) / 2^64
        uint64_t u = t[0] * n0inv;
#if defined(__SIZEOF_INT128__)
        u128 p0 = static_cast<u128>(m[0]) * u + t[0];
        uint64_t cy = static_cast<uint64_t>(p0 >> 64);
        for (size_t j = 1; j < n; ++j) {
            u128 p = static_cast<u128>(m[j]) * u + t[j] + cy;
            t[j - 1] = static_cast<uint64_t>(p);
            cy = static_cast<uint64_t>(p >> 64);
        }
        u128 last = static_cast<u128>(t[n]) + cy;
        t[n - 1] = static_cast<uint64_t>(last);
        t[n] = t[n + 1] + static_cast<uint64_t>(last >> 64);
#else
        uint64_t cy = mpn_addmul_1(t, m, n, u);
        uint64_t s2 = t[n] + cy;
        uint64_t cy2 = (s2 < cy) ? 1ULL : 0ULL;
        for (size_t j = 0; j < n - 1; ++j) t[j] = t[j + 1];
        t[n - 1] = s2;
        t[n] = t[n + 1] + cy2;
#endif
    }
    if (t[n] != 0 || mpn_cmp(t, m, n) >= 0) {
        mpn_sub_n(r, t, m, n);
    } else {
        std::memcpy(r, t, n * sizeof(uint64_t));
    }
}

// Separate fast multiply/square + carry-saving Montgomery REDC (zero-dep Chain-1 mpn_addmul_1)!
static void mont_redc(uint64_t* __restrict__ r, uint64_t* __restrict__ prod,
                      const uint64_t* __restrict__ m, size_t n, uint64_t n0inv) noexcept {
    uint64_t cy = 0;
    for (size_t i = 0; i < n; ++i) {
        uint64_t u = prod[i] * n0inv;
        uint64_t c = mpn_addmul_1(prod + i, m, n, u);
        uint64_t c2 = 0;
        prod[i + n] = add_carry(prod[i + n], c, cy, c2);
        cy = c2;
    }
    if (cy != 0 || mpn_cmp(prod + n, m, n) >= 0) {
        mpn_sub_n(r, prod + n, m, n);
    } else {
        std::memcpy(r, prod + n, n * sizeof(uint64_t));
    }
}

// Powm for odd modulus m > 1 using sliding-window Montgomery exponentiation
static BigInt powm_odd(BigIntView base, BigIntView exp, BigIntView m) {
    size_t n = m.len;
    uint64_t n0inv = 0ULL - modinv_u64(m.limbs[0]);

    // Reduce base mod m into [0, m-1]
    if (exp.is_zero()) return BigInt(int64_t(1));
    BigInt bmod = BigInt::mod(base, m);
    if (bmod.is_zero()) return BigInt(int64_t(0));

    // Compute R^2 mod m (where R = 2^(64*n))
    BigInt r2_num;
    uint64_t* rp = r2_num.alloc_uninit(2 * n + 1);
    std::memset(rp, 0, 2 * n * sizeof(uint64_t));
    rp[2 * n] = 1;
    BigInt r2 = BigInt::mod(r2_num, m);

    // Choose optimal sliding window size w based on exponent bit length
    size_t ebits = exp.bit_length_abs();
    unsigned w = 1;
    if (ebits >= 1536) w = 6;
    else if (ebits >= 512) w = 5;
    else if (ebits >= 128) w = 4;
    else if (ebits >= 32) w = 3;
    else if (ebits >= 8) w = 2;

    size_t table_cnt = size_t(1) << (w - 1); // odd powers: 1, 3, 5, ..., 2^w - 1

    ScratchMark mark;
    uint64_t* m_limbs  = bigint_scratch().alloc(n);
    uint64_t* r2_limbs = bigint_scratch().alloc(n);
    uint64_t* b_pad    = bigint_scratch().alloc(n);
    uint64_t* tbl      = bigint_scratch().alloc(table_cnt * n);
    uint64_t* acc      = bigint_scratch().alloc(n);
    uint64_t* tmp      = bigint_scratch().alloc(n);
    uint64_t* prod     = bigint_scratch().alloc(2 * n);

    std::memcpy(m_limbs, m.limbs, n * sizeof(uint64_t));
    std::memset(r2_limbs, 0, n * sizeof(uint64_t));
    if (r2.size() > 0) std::memcpy(r2_limbs, r2.data(), r2.size() * sizeof(uint64_t));
    std::memset(b_pad, 0, n * sizeof(uint64_t));
    std::memcpy(b_pad, bmod.data(), bmod.size() * sizeof(uint64_t));

    auto do_mont_sqr = [&](uint64_t* out_r, const uint64_t* a) {
        if (n < KARATSUBA_SQR_THRESH) mpn_sqr_basecase(prod, a, n);
        else mpn_sqr_dispatch(prod, a, n);
        mont_redc(out_r, prod, m_limbs, n, n0inv);
    };
    auto do_mont_mul = [&](uint64_t* out_r, const uint64_t* a, const uint64_t* b) {
        if (n <= 12) {
            mont_mul_cios(out_r, a, b, m_limbs, n, n0inv);
        } else {
            if (n < KARATSUBA_MUL_THRESH) mpn_mul_basecase(prod, a, n, b, n);
            else mpn_mul_dispatch(prod, a, n, b, n);
            mont_redc(out_r, prod, m_limbs, n, n0inv);
        }
    };

    do_mont_mul(tbl, b_pad, r2_limbs);

    if (table_cnt > 1) {
        uint64_t* b2 = bigint_scratch().alloc(n);
        do_mont_sqr(b2, tbl);
        for (size_t i = 1; i < table_cnt; ++i) {
            do_mont_mul(tbl + i * n, tbl + (i - 1) * n, b2);
        }
    }

    auto get_bit = [&](size_t idx) -> bool {
        return ((exp.limbs[idx >> 6] >> (idx & 63)) & 1ULL) != 0;
    };

    // Initialize acc from top window (avoiding initial squaring of 1!)
    size_t bit = ebits;
    bool started = false;
    while (bit > 0) {
        if (!get_bit(bit - 1)) {
            --bit;
            if (started) {
                do_mont_sqr(tmp, acc);
                std::swap(acc, tmp);
            }
            continue;
        }
        // Extract sliding window of length <= w ending in a 1-bit
        size_t wlen = std::min(static_cast<size_t>(w), bit);
        uint32_t win = 0;
        for (size_t k = 0; k < wlen; ++k) {
            win = (win << 1) | (get_bit(bit - 1 - k) ? 1U : 0U);
        }
        while ((win & 1U) == 0) {
            win >>= 1;
            --wlen;
        }
        if (!started) {
            std::memcpy(acc, tbl + (win >> 1) * n, n * sizeof(uint64_t));
            started = true;
        } else {
            for (size_t k = 0; k < wlen; ++k) {
                do_mont_sqr(tmp, acc);
                std::swap(acc, tmp);
            }
            do_mont_mul(tmp, acc, tbl + (win >> 1) * n);
            std::swap(acc, tmp);
        }
        bit -= wlen;
    }

    // Convert out of Montgomery form: mont_redc(acc) directly (no multiply by 1!)
    std::memcpy(prod, acc, n * sizeof(uint64_t));
    std::memset(prod + n, 0, n * sizeof(uint64_t));
    mont_redc(tmp, prod, m_limbs, n, n0inv);

    BigInt res;
    uint64_t* out = res.alloc_uninit(n);
    std::memcpy(out, tmp, n * sizeof(uint64_t));
    res.set_size_and_normalize(n, false);
    return res;
}

// Powm modulo 2^k (k >= 1)
static BigInt powm_2exp(BigIntView base, BigIntView exp, size_t k) {
    size_t nlimbs = (k + 63) >> 6;
    uint64_t top_mask = ((k & 63) == 0) ? ~0ULL : ((1ULL << (k & 63)) - 1ULL);

    // Reduce base mod 2^k (two's complement if negative!)
    BigInt b;
    if (base.sgn() >= 0) {
        uint64_t* bp = b.alloc_uninit(nlimbs);
        size_t copy = std::min(base.len, nlimbs);
        if (copy > 0) std::memcpy(bp, base.limbs, copy * sizeof(uint64_t));
        if (copy < nlimbs) std::memset(bp + copy, 0, (nlimbs - copy) * sizeof(uint64_t));
        bp[nlimbs - 1] &= top_mask;
        b.set_size_and_normalize(nlimbs, false);
    } else {
        BigInt mod2k = BigInt::mul_2exp(BigInt(int64_t(1)), k);
        b = BigInt::mod(base, mod2k);
    }

    if (exp.is_zero()) return BigInt(int64_t(1));
    if (b.is_zero()) return BigInt(int64_t(0));

    // Even base: 2^tz divides b => if tz * exp >= k, b^exp == 0 (mod 2^k) in O(1)
    if (!b.is_odd()) {
        size_t tz = BigInt::scan1(b, 0);
        size_t need = (k + tz - 1) / tz;
        if (exp.len > 1 || exp.limbs[0] >= need) {
            return BigInt(int64_t(0));
        }
    } else {
        // Odd base: Carmichael lambda(2^k) = 1 (k=1), 2 (k=2), 2^(k-2) (k>=3)
        if (k == 1) return BigInt(int64_t(1));
        size_t red_bits = (k == 2) ? 1 : (k - 2);
        if (exp.bit_length_abs() > red_bits) {
            size_t rlimbs = (red_bits + 63) >> 6;
            uint64_t rmask = ((red_bits & 63) == 0) ? ~0ULL : ((1ULL << (red_bits & 63)) - 1ULL);
            BigInt red_exp;
            uint64_t* ep = red_exp.alloc_uninit(rlimbs);
            std::memcpy(ep, exp.limbs, rlimbs * sizeof(uint64_t));
            ep[rlimbs - 1] &= rmask;
            red_exp.set_size_and_normalize(rlimbs, false);
            if (red_exp.is_zero()) return BigInt(int64_t(1));
            return powm_2exp(b, red_exp, k);
        }
    }

    BigInt acc(int64_t(1));
    size_t ebits = exp.bit_length_abs();
    auto mask_to_k = [&](BigInt& x) {
        if (x.size() > nlimbs) x.set_size_and_normalize(nlimbs, false);
        if (x.size() == nlimbs) {
            x.data()[nlimbs - 1] &= top_mask;
            x.normalize();
        }
    };
    for (size_t i = ebits; i > 0; --i) {
        acc = BigInt::sqr(acc);
        mask_to_k(acc);
        if (((exp.limbs[(i - 1) >> 6] >> ((i - 1) & 63)) & 1ULL) != 0) {
            acc = BigInt::mul(acc, b);
            mask_to_k(acc);
        }
    }
    return acc;
}

} // namespace

BigInt BigInt::gcd(BigIntView a_in, BigIntView b_in) {
    if (a_in.is_zero()) return abs(b_in);
    if (b_in.is_zero()) return abs(a_in);
    if (a_in.len == 1 && b_in.len == 1) {
        return BigInt(gcd_u64(a_in.limbs[0], b_in.limbs[0]));
    }
    // Single-limb fast path
    if (a_in.len == 1) {
        uint64_t r = mpn_mod_1(b_in.limbs, b_in.len, a_in.limbs[0]);
        return BigInt(gcd_u64(a_in.limbs[0], r));
    }
    if (b_in.len == 1) {
        uint64_t r = mpn_mod_1(a_in.limbs, a_in.len, b_in.limbs[0]);
        return BigInt(gcd_u64(b_in.limbs[0], r));
    }

    BigInt a = abs(a_in);
    BigInt b = abs(b_in);
    if (cmp_abs(a, b) < 0) std::swap(a, b);

    // Strip common factors of 2
    size_t ta = scan1(a, 0);
    size_t tb = scan1(b, 0);
    size_t common2 = std::min(ta, tb);
    if (ta > 0) a = tdiv_q_2exp(a, ta);
    if (tb > 0) b = tdiv_q_2exp(b, tb);
    if (cmp_abs(a, b) < 0) std::swap(a, b);

    while (!b.is_zero()) {
        if (a.size() == 1) {
            a.set_ui(gcd_u64(a.data()[0], b.data()[0]));
            break;
        }
        if (b.size() == 1) {
            uint64_t r = mpn_mod_1(a.data(), a.size(), b.data()[0]);
            a.set_ui(gcd_u64(b.data()[0], r));
            break;
        }
        // Use Half-GCD reduce for large inputs (skips top-level matrix compose!)
        if (a.size() >= HGCD_THRESH && b.size() > (a.size() >> 1)) {
            size_t old_sum = a.size() + b.size();
            hgcd_reduce_inplace(a, b);
            if (b.is_zero()) break;
            if (a.size() + b.size() < old_sum) {
                if (a.size() > b.size() + 1) {
                    a = tdiv_r(a, b);
                    std::swap(a, b);
                }
                continue;
            }
            // Fall through to Lehmer / division if HGCD made no progress
        }
        // Double-limb Lehmer step when a and b have similar sizes
        if (a.size() <= b.size() + 1) {
            LehmerMat lm;
            if (lehmer_step_auto(a.data(), a.size(), b.data(), b.size(), lm)) {
                size_t na = a.size(), nb = b.size();
                apply_lehmer(a.data(), na, b.data(), nb, lm);
                a.set_size_and_normalize(na, false);
                b.set_size_and_normalize(nb, false);
                if (cmp_abs(a, b) < 0) std::swap(a, b);
                continue;
            }
        }
        // Fallback single division step
        BigInt r = tdiv_r(a, b);
        a = std::move(b);
        b = std::move(r);
    }
    return common2 > 0 ? mul_2exp(a, common2) : a;
}

BigInt BigInt::lcm(BigIntView a, BigIntView b) {
    if (a.is_zero() || b.is_zero()) return BigInt();
    BigInt g = gcd(a, b);
    BigInt q = divexact(a.abs_view(), g);
    return mul(q, b.abs_view());
}

bool BigInt::modinv(BigIntView a_in, BigIntView m_in, BigInt& out) {
    if (m_in.sgn() <= 0) return false;
    if (m_in.len == 1 && m_in.limbs[0] == 1) {
        out.set_zero();
        return true;
    }
    BigInt r0(m_in);
    BigInt r1 = mod(a_in, m_in);
    if (r1.is_zero()) return false;
    BigInt t0(int64_t(0)), t1(int64_t(1));
    while (!r1.is_zero()) {
        BigInt q, r;
        tdiv_qr(r0, r1, q, r);
        BigInt t2 = sub(t0, mul(q, t1));
        r0 = std::move(r1);
        r1 = std::move(r);
        t0 = std::move(t1);
        t1 = std::move(t2);
    }
    if (r0.size() != 1 || r0.data()[0] != 1) return false;
    if (t0.is_neg()) t0 = add(t0, m_in);
    out = std::move(t0);
    return true;
}

BigInt BigInt::pow_ui(BigIntView base, uint64_t exp) {
    if (exp == 0) return BigInt(int64_t(1));
    if (base.is_zero()) return BigInt();
    if (exp == 1) return BigInt(base);
    if (base.len == 1 && base.limbs[0] == 1) {
        return BigInt((base.neg && (exp & 1)) ? int64_t(-1) : int64_t(1));
    }
    // Power-of-2 fast path: (+/- 2^k)^exp = (+/-1)^exp * 2^(k*exp)
    if (base.len == 1 && (base.limbs[0] & (base.limbs[0] - 1)) == 0) {
        size_t tz = static_cast<size_t>(std::countr_zero(base.limbs[0]));
        size_t total_bits = 0;
        if (__builtin_mul_overflow(tz, static_cast<size_t>(exp), &total_bits) ||
            (total_bits >> 6) >= BigInt::MAX_LIMBS) {
            throw std::overflow_error("bignum exponent overflow");
        }
        BigInt r = mul_2exp(BigInt(int64_t(1)), total_bits);
        if (base.neg && (exp & 1)) r.negate();
        return r;
    }
    // Strip trailing zeros from base (factor out 2^tz)
    size_t tz = scan1(base, 0);
    size_t total_tz_bits = 0;
    if (tz > 0 && (__builtin_mul_overflow(tz, static_cast<size_t>(exp), &total_tz_bits) ||
                   (total_tz_bits >> 6) >= BigInt::MAX_LIMBS)) {
        throw std::overflow_error("bignum exponent overflow");
    }
    BigInt b = (tz > 0) ? tdiv_q_2exp(base.abs_view(), tz) : abs(base);
    // Upfront bit-length guard for non-power-of-2 bases (|b| >= 3 => bit_len(b) >= 2):
    // lower bound on result bits is (bit_len(b) - 1) * exp + total_tz_bits.
    size_t b_bits = b.view().bit_length_abs();
    if (b_bits > 1) {
        size_t min_bits = 0;
        if (__builtin_mul_overflow(b_bits - 1, static_cast<size_t>(exp), &min_bits) ||
            __builtin_add_overflow(min_bits, total_tz_bits, &min_bits) ||
            (min_bits >> 6) >= BigInt::MAX_LIMBS) {
            throw std::overflow_error("bignum exponent overflow");
        }
    }
    bool res_neg = base.neg && ((exp & 1) != 0);

    // Left-to-right binary exponentiation with dedicated squaring
    unsigned top_bit = static_cast<unsigned>(63 - std::countl_zero(exp));
    BigInt acc = b;
    for (unsigned i = top_bit; i > 0; --i) {
        acc = sqr(acc);
        if ((exp >> (i - 1)) & 1ULL) {
            acc = mul(acc, b);
        }
    }
    if (tz > 0) acc = mul_2exp(acc, total_tz_bits);
    if (res_neg) acc.negate();
    return acc;
}

BigInt BigInt::ui_pow_ui(uint64_t base, uint64_t exp) {
    SmallIntView sb(base);
    return pow_ui(sb, exp);
}

BigInt BigInt::powm(BigIntView base, BigIntView exp, BigIntView m) {
    if (m.sgn() <= 0) {
        throw std::invalid_argument("BigInt::powm: modulus must be positive");
    }
    if (exp.sgn() < 0) {
        throw std::invalid_argument("BigInt::powm: exponent must be non-negative");
    }
    if (m.len == 1 && m.limbs[0] == 1) return BigInt();
    if (exp.is_zero()) return BigInt(int64_t(1));
    if (m.is_odd()) {
        return powm_odd(base, exp, m);
    }
    // Even modulus: split m = 2^k * m_odd and combine via CRT
    size_t k = scan1(m, 0);
    BigInt m_odd = tdiv_q_2exp(m, k);
    if (m_odd.size() == 1 && m_odd.data()[0] == 1) {
        return powm_2exp(base, exp, k);
    }
    BigInt r_odd = powm_odd(base, exp, m_odd);
    BigInt r_even = powm_2exp(base, exp, k);
    // CRT: x = r_odd + m_odd * ((r_even - r_odd) * m_odd^{-1} mod 2^k)
    BigInt m_odd_inv;
    BigInt mod2k = mul_2exp(BigInt(int64_t(1)), k);
    modinv(m_odd, mod2k, m_odd_inv);
    BigInt diff = mod(sub(r_even, r_odd), mod2k);
    BigInt h = mod(mul(diff, m_odd_inv), mod2k);
    return add(r_odd, mul(m_odd, h));
}


} // namespace guile
