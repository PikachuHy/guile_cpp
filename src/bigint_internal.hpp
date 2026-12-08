#pragma once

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

#include "guile_cpp/bigint.hpp"
#include <bit>
#include <vector>
#include <array>
#include <memory>
#include <stdexcept>
#include <cassert>
#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
#endif

namespace guile::bigint_detail {

// ============================================================================
// Section 1: Portable 64x64->128 & 128/64 Primitives
// ============================================================================

#if defined(__SIZEOF_INT128__)
using u128 = unsigned __int128;
using i128 = __int128;
#endif

static inline uint64_t mul64(uint64_t a, uint64_t b, uint64_t& hi) noexcept {
#if defined(__SIZEOF_INT128__)
    u128 p = static_cast<u128>(a) * static_cast<u128>(b);
    hi = static_cast<uint64_t>(p >> 64);
    return static_cast<uint64_t>(p);
#elif defined(_MSC_VER) && defined(_M_X64)
    return _umul128(a, b, &hi);
#else
    uint64_t a0 = a & 0xFFFFFFFFULL, a1 = a >> 32;
    uint64_t b0 = b & 0xFFFFFFFFULL, b1 = b >> 32;
    uint64_t p00 = a0 * b0;
    uint64_t p01 = a0 * b1;
    uint64_t p10 = a1 * b0;
    uint64_t p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (p01 & 0xFFFFFFFFULL) + (p10 & 0xFFFFFFFFULL);
    hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
    return (mid << 32) | (p00 & 0xFFFFFFFFULL);
#endif
}

static inline uint64_t add_carry(uint64_t a, uint64_t b, uint64_t cin, uint64_t& cout) noexcept {
#if defined(__SIZEOF_INT128__)
    u128 s = static_cast<u128>(a) + static_cast<u128>(b) + static_cast<u128>(cin);
    cout = static_cast<uint64_t>(s >> 64);
    return static_cast<uint64_t>(s);
#elif defined(_MSC_VER) && defined(_M_X64)
    unsigned long long r = 0;
    cout = _addcarry_u64(static_cast<unsigned char>(cin), a, b, &r);
    return static_cast<uint64_t>(r);
#else
    uint64_t s1 = a + b;
    uint64_t c1 = (s1 < a) ? 1ULL : 0ULL;
    uint64_t s2 = s1 + cin;
    uint64_t c2 = (s2 < s1) ? 1ULL : 0ULL;
    cout = c1 + c2;
    return s2;
#endif
}

static inline uint64_t sub_borrow(uint64_t a, uint64_t b, uint64_t bin, uint64_t& bout) noexcept {
#if defined(__SIZEOF_INT128__)
    u128 d = static_cast<u128>(a) - static_cast<u128>(b) - static_cast<u128>(bin);
    bout = static_cast<uint64_t>((d >> 64) & 1ULL);
    return static_cast<uint64_t>(d);
#elif defined(_MSC_VER) && defined(_M_X64)
    unsigned long long r = 0;
    bout = _subborrow_u64(static_cast<unsigned char>(bin), a, b, &r);
    return static_cast<uint64_t>(r);
#else
    uint64_t d1 = a - b;
    uint64_t b1 = (a < b) ? 1ULL : 0ULL;
    uint64_t d2 = d1 - bin;
    uint64_t b2 = (d1 < bin) ? 1ULL : 0ULL;
    bout = b1 + b2;
    return d2;
#endif
}

// Compute v = floor((2^128 - 1) / d) - 2^64 for normalized d >= 2^63.
static inline uint64_t invert_limb(uint64_t d) noexcept {
    // 2-step 32-bit exact division refinement + exact adjustment
    uint64_t d_hi = (d >> 32) + 1ULL;
    uint64_t v = 0;
    if (d_hi < (1ULL << 32)) {
        uint64_t q0 = (~0ULL) / d_hi; // in [2^32, 2^33 - 1]
        v = (q0 - (1ULL << 32)) << 32;
    }
    // Compute R = (2^128 - 1) - (2^64 + v) * d
    uint64_t p_hi, p_lo = mul64(v, d, p_hi);
    uint64_t r_lo = ~p_lo;
    uint64_t r_hi = (~d) - p_hi;
    // Refine by 32 more bits
    while (r_hi >= d_hi) {
        v += (1ULL << 32);
        p_lo = mul64(v, d, p_hi);
        r_lo = ~p_lo;
        r_hi = (~d) - p_hi;
    }
    // Now r_hi < d_hi <= 2^32, so (r_hi << 32) | (r_lo >> 32) does not overflow
    uint64_t r_top = (r_hi << 32) | (r_lo >> 32);
    uint64_t delta = r_top / d_hi;
    v += delta;
    p_lo = mul64(v, d, p_hi);
    r_lo = ~p_lo;
    r_hi = (~d) - p_hi;
    // At most 2 exact corrections
    while (r_hi > 0 || r_lo >= d) {
        uint64_t b = 0;
        r_lo = sub_borrow(r_lo, d, 0, b);
        r_hi -= b;
        ++v;
    }
    return v;
}

// Granlund-Montgomery Algorithm 4: exact (u1 * 2^64 + u0) / d for u1 < d, d >= 2^63.
static inline uint64_t div_2by1(uint64_t u1, uint64_t u0, uint64_t d, uint64_t v, uint64_t& rem) noexcept {
    uint64_t q1, q0 = mul64(v, u1, q1);
    uint64_t c = 0;
    q0 = add_carry(q0, u0, 0, c);
    q1 = q1 + u1 + c + 1ULL;
    uint64_t r = u0 - q1 * d;
    if (r > q0) {
        --q1;
        r += d;
    }
    if (r >= d) {
        ++q1;
        r -= d;
    }
    rem = r;
    return q1;
}

// Granlund-Montgomery Algorithm 3: reciprocal for 2-limb normalized divisor (d1, d0), d1 >= 2^63.
static inline uint64_t invert_2limbs(uint64_t d1, uint64_t d0) noexcept {
    uint64_t v = invert_limb(d1);
    uint64_t p = d1 * v + d0;
    if (p < d0) {
        --v;
        if (p >= d1) {
            --v;
            p -= d1;
        }
        p -= d1;
    }
    uint64_t t1, t0 = mul64(v, d0, t1);
    p += t1;
    if (p < t1) {
        --v;
        if (p > d1 || (p == d1 && t0 >= d0)) --v;
    }
    return v;
}

// Granlund-Montgomery Algorithm 5: exact 3-by-2 division for (u2, u1) < (d1, d0), d1 >= 2^63.
static inline uint64_t div_3by2(uint64_t u2, uint64_t u1, uint64_t u0,
                                uint64_t d1, uint64_t d0, uint64_t v,
                                uint64_t& r1_out, uint64_t& r0_out) noexcept {
    uint64_t q1, q0 = mul64(v, u2, q1);
    uint64_t c = 0;
    q0 = add_carry(q0, u1, 0, c);
    q1 = q1 + u2 + c;

    uint64_t r1 = u1 - q1 * d1;
    uint64_t t1, t0 = mul64(d0, q1, t1);
    uint64_t b = 0;
    uint64_t r0 = sub_borrow(u0, t0, 0, b);
    r1 = r1 - t1 - b;

    ++q1;
    b = 0;
    r0 = sub_borrow(r0, d0, 0, b);
    r1 = r1 - d1 - b;

    if (r1 >= q0) {
        --q1;
        c = 0;
        r0 = add_carry(r0, d0, 0, c);
        r1 = r1 + d1 + c;
    }
    if (r1 > d1 || (r1 == d1 && r0 >= d0)) {
        ++q1;
        b = 0;
        r0 = sub_borrow(r0, d0, 0, b);
        r1 = r1 - d1 - b;
    }
    r1_out = r1;
    r0_out = r0;
    return q1;
}

// Exact odd inverse modulo 2^64 (Newton's method, 5 steps: 3->6->12->24->48->64 bits)
static inline uint64_t modinv_u64(uint64_t a) noexcept {
    uint64_t x = a; // valid mod 2^3 for odd a
    x *= 2ULL - a * x;
    x *= 2ULL - a * x;
    x *= 2ULL - a * x;
    x *= 2ULL - a * x;
    x *= 2ULL - a * x;
    return x;
}

// ============================================================================
// Section 2: Fast Limb Buffer Pool & Non-Moving Scratch Arena
// ============================================================================

struct LimbPool {
    static constexpr size_t NUM_BUCKETS = 6; // 8, 16, 32, 64, 128, 256 limbs
    static constexpr size_t MAX_PER_BUCKET = 32;
    struct Bucket {
        uint64_t* ptrs[MAX_PER_BUCKET];
        size_t count = 0;
    };
    Bucket buckets[NUM_BUCKETS];
    bool destroyed = false;

    ~LimbPool() {
        destroyed = true;
        for (size_t b = 0; b < NUM_BUCKETS; ++b) {
            for (size_t i = 0; i < buckets[b].count; ++i) {
                delete[] buckets[b].ptrs[i];
            }
            buckets[b].count = 0;
        }
    }

    static inline size_t bucket_for(size_t n, uint32_t& cap_out) noexcept {
        if (n <= 8) { cap_out = 8; return 0; }
        if (n > 256) { cap_out = static_cast<uint32_t>(n); return NUM_BUCKETS; }
        size_t p = std::bit_ceil(n);
        cap_out = static_cast<uint32_t>(p);
        return static_cast<size_t>(std::countr_zero(p) - 3);
    }

    BigInt::LimbAlloc alloc(size_t n) {
        if (n > BigInt::MAX_LIMBS) {
            throw std::overflow_error("bignum limb allocation overflow");
        }
        uint32_t cap = 0;
        size_t b = bucket_for(n, cap);
        if (b < NUM_BUCKETS && buckets[b].count > 0) {
            return {buckets[b].ptrs[--buckets[b].count], cap};
        }
        return {new uint64_t[cap], cap};
    }

    void free(uint64_t* p, uint32_t cap) noexcept {
        if (!destroyed && cap >= 8 && cap <= 256 && (cap & (cap - 1)) == 0) {
            size_t b = static_cast<size_t>(std::countr_zero(cap) - 3);
            if (buckets[b].count < MAX_PER_BUCKET) {
                buckets[b].ptrs[buckets[b].count++] = p;
                return;
            }
        }
        delete[] p;
    }
};

LimbPool& bigint_limb_pool() noexcept;


struct ScratchArena {
    struct Chunk {
        std::unique_ptr<uint64_t[]> data;
        size_t cap = 0;
        size_t used = 0;
    };
    std::vector<Chunk> chunks;
    size_t active_chunk_ = 0;

    ScratchArena() noexcept = default;

    struct Mark {
        size_t chunk_idx = 0;
        size_t used = 0;
        bool has_chunk = false;
    };

    Mark mark() const noexcept {
        if (chunks.empty()) return {0, 0, false};
        return {active_chunk_, chunks[active_chunk_].used, true};
    }

    void restore(Mark m) noexcept {
        if (chunks.empty()) return;
        if (!m.has_chunk) {
            if (chunks[0].cap > size_t(131072)) {
                chunks.clear();
                active_chunk_ = 0;
                return;
            }
            chunks[0].used = 0;
            active_chunk_ = 0;
            if (chunks.size() > 1) chunks.resize(1);
            return;
        }
        for (size_t i = m.chunk_idx + 1; i < chunks.size(); ++i) {
            chunks[i].used = 0;
        }
        chunks[m.chunk_idx].used = m.used;
        active_chunk_ = m.chunk_idx;
        // Release any extra chunks beyond the restored active chunk so oversized
        // chunks are never pinned permanently across nested mark/restore cycles.
        if (chunks.size() > m.chunk_idx + 1) {
            chunks.resize(m.chunk_idx + 1);
        }
        if (m.chunk_idx == 0 && m.used == 0 && chunks[0].cap > size_t(131072)) {
            chunks.clear();
            active_chunk_ = 0;
        }
    }

    uint64_t* alloc(size_t n) {
        if (n == 0) n = 1;
        if (chunks.empty()) {
            size_t init_cap = std::max(n, size_t(131072));
            chunks.push_back({std::make_unique<uint64_t[]>(init_cap), init_cap, n});
            active_chunk_ = 0;
            return chunks[0].data.get();
        }
        auto& cur = chunks[active_chunk_];
        if (cur.used <= cur.cap && n <= cur.cap - cur.used) {
            uint64_t* p = cur.data.get() + cur.used;
            cur.used += n;
            return p;
        }
        // Advance forward to a new chunk (never scan below active_chunk_!).
        // Avoid doubling already-large (>= 1 MiB) allocations so OOM pressure near MAX_LIMBS stays bounded.
        size_t new_cap = (n >= size_t(131072))
            ? n : std::max(n * 2, size_t(131072));
        chunks.push_back({std::make_unique<uint64_t[]>(new_cap), new_cap, n});
        active_chunk_ = chunks.size() - 1;
        return chunks[active_chunk_].data.get();
    }
};

ScratchArena& bigint_scratch() noexcept;


struct ScratchMark {
    ScratchArena::Mark saved;
    ScratchMark() noexcept : saved(bigint_scratch().mark()) {}
    ~ScratchMark() noexcept { bigint_scratch().restore(saved); }
    ScratchMark(const ScratchMark&) = delete;
    ScratchMark& operator=(const ScratchMark&) = delete;
    ScratchMark(ScratchMark&&) = delete;
    ScratchMark& operator=(ScratchMark&&) = delete;
};

// ============================================================================
// Section 3: Low-Level mpn Kernels (Little-Endian uint64_t Limbs)
// ============================================================================

static inline size_t mpn_norm(const uint64_t* a, size_t n) noexcept {
    while (n > 0 && a[n - 1] == 0) --n;
    return n;
}

static inline int mpn_cmp(const uint64_t* a, const uint64_t* b, size_t n) noexcept {
    for (size_t i = n; i > 0; --i) {
        if (a[i - 1] != b[i - 1]) return (a[i - 1] < b[i - 1]) ? -1 : 1;
    }
    return 0;
}

static inline int mpn_cmp_var(const uint64_t* a, size_t na, const uint64_t* b, size_t nb) noexcept {
    if (na != nb) return (na < nb) ? -1 : 1;
    return mpn_cmp(a, b, na);
}

static inline uint64_t mpn_add_n(uint64_t* r, const uint64_t* a, const uint64_t* b, size_t n) noexcept {
    uint64_t c = 0;
    for (size_t i = 0; i < n; ++i) {
        r[i] = add_carry(a[i], b[i], c, c);
    }
    return c;
}

static inline uint64_t mpn_sub_n(uint64_t* r, const uint64_t* a, const uint64_t* b, size_t n) noexcept {
    uint64_t br = 0;
    for (size_t i = 0; i < n; ++i) {
        r[i] = sub_borrow(a[i], b[i], br, br);
    }
    return br;
}

static inline uint64_t mpn_add_1(uint64_t* r, const uint64_t* a, size_t n, uint64_t w) noexcept {
    uint64_t c = w;
    size_t i = 0;
    for (; i < n && c != 0; ++i) {
        uint64_t s = a[i] + c;
        c = (s < a[i]) ? 1ULL : 0ULL;
        r[i] = s;
    }
    if (r != a && i < n) {
        std::memcpy(r + i, a + i, (n - i) * sizeof(uint64_t));
    }
    return c;
}

static inline uint64_t mpn_sub_1(uint64_t* r, const uint64_t* a, size_t n, uint64_t w) noexcept {
    uint64_t br = w;
    size_t i = 0;
    for (; i < n && br != 0; ++i) {
        uint64_t ai = a[i];
        r[i] = ai - br;
        br = (ai < br) ? 1ULL : 0ULL;
    }
    if (r != a && i < n) {
        std::memcpy(r + i, a + i, (n - i) * sizeof(uint64_t));
    }
    return br;
}

// Requires na >= nb
static inline uint64_t mpn_add(uint64_t* r, const uint64_t* a, size_t na, const uint64_t* b, size_t nb) noexcept {
    uint64_t c = mpn_add_n(r, a, b, nb);
    if (na > nb) return mpn_add_1(r + nb, a + nb, na - nb, c);
    return c;
}

// Requires na >= nb
static inline uint64_t mpn_sub(uint64_t* r, const uint64_t* a, size_t na, const uint64_t* b, size_t nb) noexcept {
    uint64_t br = mpn_sub_n(r, a, b, nb);
    if (na > nb) return mpn_sub_1(r + nb, a + nb, na - nb, br);
    return br;
}

// Shift left by 0 < cnt < 64 bits; returns shifted-out high bits. Allows r == a or r > a.
static inline uint64_t mpn_lshift(uint64_t* r, const uint64_t* a, size_t n, unsigned cnt) noexcept {
    if (n == 0) return 0;
    unsigned rcnt = 64 - cnt;
    uint64_t retval = a[n - 1] >> rcnt;
    for (size_t i = n - 1; i > 0; --i) {
        r[i] = (a[i] << cnt) | (a[i - 1] >> rcnt);
    }
    r[0] = a[0] << cnt;
    return retval;
}

// Shift right by 0 < cnt < 64 bits; returns shifted-out low bits. Allows r == a or r < a.
static inline uint64_t mpn_rshift(uint64_t* r, const uint64_t* a, size_t n, unsigned cnt) noexcept {
    if (n == 0) return 0;
    unsigned lcnt = 64 - cnt;
    uint64_t retval = a[0] << lcnt;
    for (size_t i = 0; i + 1 < n; ++i) {
        r[i] = (a[i] >> cnt) | (a[i + 1] << lcnt);
    }
    r[n - 1] = a[n - 1] >> cnt;
    return retval;
}

#if defined(__clang__) || defined(__GNUC__)
#define GUILE_ALWAYS_INLINE __attribute__((always_inline)) inline
#elif defined(_MSC_VER)
#define GUILE_ALWAYS_INLINE __forceinline
#else
#define GUILE_ALWAYS_INLINE inline
#endif

// r[0..n-1] = a[0..n-1] * w, returns carry out (r and a must not overlap)
static GUILE_ALWAYS_INLINE uint64_t mpn_mul_1(uint64_t* __restrict__ r, const uint64_t* __restrict__ a, size_t n, uint64_t w) noexcept {
#if defined(__SIZEOF_INT128__) && (defined(__clang__) || defined(__GNUC__))
    uint64_t c = 0;
    size_t i = 0;
#if defined(__clang__)
    for (; i + 8 <= n; i += 8) {
        u128 p0 = static_cast<u128>(a[i])     * w;
        u128 p1 = static_cast<u128>(a[i + 1]) * w;
        u128 p2 = static_cast<u128>(a[i + 2]) * w;
        u128 p3 = static_cast<u128>(a[i + 3]) * w;
        u128 p4 = static_cast<u128>(a[i + 4]) * w;
        u128 p5 = static_cast<u128>(a[i + 5]) * w;
        u128 p6 = static_cast<u128>(a[i + 6]) * w;
        u128 p7 = static_cast<u128>(a[i + 7]) * w;
        unsigned long long cf = 0;
        r[i]     = __builtin_addcll(static_cast<unsigned long long>(p0), c, 0, &cf);
        r[i + 1] = __builtin_addcll(static_cast<unsigned long long>(p1), static_cast<unsigned long long>(p0 >> 64), cf, &cf);
        r[i + 2] = __builtin_addcll(static_cast<unsigned long long>(p2), static_cast<unsigned long long>(p1 >> 64), cf, &cf);
        r[i + 3] = __builtin_addcll(static_cast<unsigned long long>(p3), static_cast<unsigned long long>(p2 >> 64), cf, &cf);
        r[i + 4] = __builtin_addcll(static_cast<unsigned long long>(p4), static_cast<unsigned long long>(p3 >> 64), cf, &cf);
        r[i + 5] = __builtin_addcll(static_cast<unsigned long long>(p5), static_cast<unsigned long long>(p4 >> 64), cf, &cf);
        r[i + 6] = __builtin_addcll(static_cast<unsigned long long>(p6), static_cast<unsigned long long>(p5 >> 64), cf, &cf);
        r[i + 7] = __builtin_addcll(static_cast<unsigned long long>(p7), static_cast<unsigned long long>(p6 >> 64), cf, &cf);
        c = static_cast<uint64_t>(p7 >> 64) + static_cast<uint64_t>(cf);
    }
#endif
    for (; i + 4 <= n; i += 4) {
        u128 p0 = static_cast<u128>(a[i])     * w;
        u128 p1 = static_cast<u128>(a[i + 1]) * w;
        u128 p2 = static_cast<u128>(a[i + 2]) * w;
        u128 p3 = static_cast<u128>(a[i + 3]) * w;
#if defined(__clang__)
        unsigned long long cf = 0;
        r[i]     = __builtin_addcll(static_cast<unsigned long long>(p0), c, 0, &cf);
        r[i + 1] = __builtin_addcll(static_cast<unsigned long long>(p1), static_cast<unsigned long long>(p0 >> 64), cf, &cf);
        r[i + 2] = __builtin_addcll(static_cast<unsigned long long>(p2), static_cast<unsigned long long>(p1 >> 64), cf, &cf);
        r[i + 3] = __builtin_addcll(static_cast<unsigned long long>(p3), static_cast<unsigned long long>(p2 >> 64), cf, &cf);
        c = static_cast<uint64_t>(p3 >> 64) + static_cast<uint64_t>(cf);
#else
        uint64_t cf = 0;
        r[i]     = add_carry(static_cast<uint64_t>(p0), c, 0, cf);
        r[i + 1] = add_carry(static_cast<uint64_t>(p1), static_cast<uint64_t>(p0 >> 64), cf, cf);
        r[i + 2] = add_carry(static_cast<uint64_t>(p2), static_cast<uint64_t>(p1 >> 64), cf, cf);
        r[i + 3] = add_carry(static_cast<uint64_t>(p3), static_cast<uint64_t>(p2 >> 64), cf, cf);
        c = static_cast<uint64_t>(p3 >> 64) + cf;
#endif
    }
    for (; i < n; ++i) {
        u128 p = static_cast<u128>(a[i]) * w + c;
        r[i] = static_cast<uint64_t>(p);
        c = static_cast<uint64_t>(p >> 64);
    }
    return c;
#else
    uint64_t c = 0;
    for (size_t i = 0; i < n; ++i) {
        uint64_t hi, lo = mul64(a[i], w, hi);
        uint64_t s = lo + c;
        c = hi + (s < lo ? 1ULL : 0ULL);
        r[i] = s;
    }
    return c;
#endif
}

// r[0..n-1] += a[0..n-1] * w, returns carry out (r and a must not overlap)
static GUILE_ALWAYS_INLINE uint64_t mpn_addmul_1(uint64_t* __restrict__ r, const uint64_t* __restrict__ a, size_t n, uint64_t w) noexcept {
#if defined(__SIZEOF_INT128__) && defined(__clang__)
    uint64_t c = 0;
    size_t i = 0;
    // 8-way zero-dep Chain-1 (r + lo(p)) + Chain-2 (u + [c, hi0..hi6]):
    // ONLY 9 cycles loop-carried latency per 8 limbs = 1.125 cycles/limb on ARM64!
    for (; i + 8 <= n; i += 8) {
        u128 p0 = static_cast<u128>(a[i])     * w;
        u128 p1 = static_cast<u128>(a[i + 1]) * w;
        u128 p2 = static_cast<u128>(a[i + 2]) * w;
        u128 p3 = static_cast<u128>(a[i + 3]) * w;
        u128 p4 = static_cast<u128>(a[i + 4]) * w;
        u128 p5 = static_cast<u128>(a[i + 5]) * w;
        u128 p6 = static_cast<u128>(a[i + 6]) * w;
        u128 p7 = static_cast<u128>(a[i + 7]) * w;
        unsigned long long c1 = 0, c2 = 0;
        uint64_t u0 = __builtin_addcll(r[i],     static_cast<unsigned long long>(p0), 0,  &c1);
        uint64_t u1 = __builtin_addcll(r[i + 1], static_cast<unsigned long long>(p1), c1, &c1);
        uint64_t u2 = __builtin_addcll(r[i + 2], static_cast<unsigned long long>(p2), c1, &c1);
        uint64_t u3 = __builtin_addcll(r[i + 3], static_cast<unsigned long long>(p3), c1, &c1);
        uint64_t u4 = __builtin_addcll(r[i + 4], static_cast<unsigned long long>(p4), c1, &c1);
        uint64_t u5 = __builtin_addcll(r[i + 5], static_cast<unsigned long long>(p5), c1, &c1);
        uint64_t u6 = __builtin_addcll(r[i + 6], static_cast<unsigned long long>(p6), c1, &c1);
        uint64_t u7 = __builtin_addcll(r[i + 7], static_cast<unsigned long long>(p7), c1, &c1);
        uint64_t hi7_c1 = static_cast<uint64_t>(p7 >> 64) + static_cast<uint64_t>(c1);
        r[i]     = __builtin_addcll(u0, c, 0, &c2);
        r[i + 1] = __builtin_addcll(u1, static_cast<unsigned long long>(p0 >> 64), c2, &c2);
        r[i + 2] = __builtin_addcll(u2, static_cast<unsigned long long>(p1 >> 64), c2, &c2);
        r[i + 3] = __builtin_addcll(u3, static_cast<unsigned long long>(p2 >> 64), c2, &c2);
        r[i + 4] = __builtin_addcll(u4, static_cast<unsigned long long>(p3 >> 64), c2, &c2);
        r[i + 5] = __builtin_addcll(u5, static_cast<unsigned long long>(p4 >> 64), c2, &c2);
        r[i + 6] = __builtin_addcll(u6, static_cast<unsigned long long>(p5 >> 64), c2, &c2);
        r[i + 7] = __builtin_addcll(u7, static_cast<unsigned long long>(p6 >> 64), c2, &c2);
        c = hi7_c1 + static_cast<uint64_t>(c2);
    }
    if (i + 4 <= n) {
        u128 p0 = static_cast<u128>(a[i])     * w;
        u128 p1 = static_cast<u128>(a[i + 1]) * w;
        u128 p2 = static_cast<u128>(a[i + 2]) * w;
        u128 p3 = static_cast<u128>(a[i + 3]) * w;
        unsigned long long c1 = 0, c2 = 0;
        uint64_t u0 = __builtin_addcll(r[i],     static_cast<unsigned long long>(p0), 0,  &c1);
        uint64_t u1 = __builtin_addcll(r[i + 1], static_cast<unsigned long long>(p1), c1, &c1);
        uint64_t u2 = __builtin_addcll(r[i + 2], static_cast<unsigned long long>(p2), c1, &c1);
        uint64_t u3 = __builtin_addcll(r[i + 3], static_cast<unsigned long long>(p3), c1, &c1);
        uint64_t hi3_c1 = static_cast<uint64_t>(p3 >> 64) + static_cast<uint64_t>(c1);
        r[i]     = __builtin_addcll(u0, c, 0, &c2);
        r[i + 1] = __builtin_addcll(u1, static_cast<unsigned long long>(p0 >> 64), c2, &c2);
        r[i + 2] = __builtin_addcll(u2, static_cast<unsigned long long>(p1 >> 64), c2, &c2);
        r[i + 3] = __builtin_addcll(u3, static_cast<unsigned long long>(p2 >> 64), c2, &c2);
        c = hi3_c1 + static_cast<uint64_t>(c2);
        i += 4;
    }
    for (; i < n; ++i) {
        u128 p = static_cast<u128>(a[i]) * w + r[i] + c;
        r[i] = static_cast<uint64_t>(p);
        c = static_cast<uint64_t>(p >> 64);
    }
    return c;
#elif defined(__SIZEOF_INT128__)
    uint64_t c = 0;
    for (size_t i = 0; i < n; ++i) {
        u128 p = static_cast<u128>(a[i]) * w + r[i] + c;
        r[i] = static_cast<uint64_t>(p);
        c = static_cast<uint64_t>(p >> 64);
    }
    return c;
#else
    uint64_t c = 0;
    for (size_t i = 0; i < n; ++i) {
        uint64_t hi, lo = mul64(a[i], w, hi);
        uint64_t c1 = 0, c2 = 0;
        lo = add_carry(lo, c, 0, c1);
        uint64_t s = add_carry(r[i], lo, 0, c2);
        r[i] = s;
        c = hi + c1 + c2;
    }
    return c;
#endif
}

// r[0..n-1] -= a[0..n-1] * w, returns borrow out (r and a must not overlap)
static inline uint64_t mpn_submul_1(uint64_t* __restrict__ r, const uint64_t* __restrict__ a, size_t n, uint64_t w) noexcept {
#if defined(__SIZEOF_INT128__) && defined(__clang__)
    uint64_t br = 0;
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        u128 p0 = static_cast<u128>(a[i])     * w;
        u128 p1 = static_cast<u128>(a[i + 1]) * w;
        u128 p2 = static_cast<u128>(a[i + 2]) * w;
        u128 p3 = static_cast<u128>(a[i + 3]) * w;
        unsigned long long cf = 0;
        uint64_t s0 = __builtin_addcll(static_cast<unsigned long long>(p0), br, 0, &cf);
        uint64_t s1 = __builtin_addcll(static_cast<unsigned long long>(p1), static_cast<unsigned long long>(p0 >> 64), cf, &cf);
        uint64_t s2 = __builtin_addcll(static_cast<unsigned long long>(p2), static_cast<unsigned long long>(p1 >> 64), cf, &cf);
        uint64_t s3 = __builtin_addcll(static_cast<unsigned long long>(p3), static_cast<unsigned long long>(p2 >> 64), cf, &cf);
        unsigned long long bf = 0;
        r[i]     = __builtin_subcll(r[i],     s0, 0,  &bf);
        r[i + 1] = __builtin_subcll(r[i + 1], s1, bf, &bf);
        r[i + 2] = __builtin_subcll(r[i + 2], s2, bf, &bf);
        r[i + 3] = __builtin_subcll(r[i + 3], s3, bf, &bf);
        br = static_cast<uint64_t>(p3 >> 64) + static_cast<uint64_t>(cf) + static_cast<uint64_t>(bf);
    }
    for (; i < n; ++i) {
        u128 p = static_cast<u128>(a[i]) * w + br;
        uint64_t lo = static_cast<uint64_t>(p);
        br = static_cast<uint64_t>(p >> 64) + (r[i] < lo ? 1ULL : 0ULL);
        r[i] -= lo;
    }
    return br;
#elif defined(__SIZEOF_INT128__)
    uint64_t br = 0;
    for (size_t i = 0; i < n; ++i) {
        u128 p = static_cast<u128>(a[i]) * w + br;
        uint64_t lo = static_cast<uint64_t>(p);
        br = static_cast<uint64_t>(p >> 64) + (r[i] < lo ? 1ULL : 0ULL);
        r[i] -= lo;
    }
    return br;
#else
    uint64_t br = 0;
    for (size_t i = 0; i < n; ++i) {
        uint64_t hi, lo = mul64(a[i], w, hi);
        uint64_t c1 = 0, b2 = 0;
        lo = add_carry(lo, br, 0, c1);
        uint64_t d = sub_borrow(r[i], lo, 0, b2);
        r[i] = d;
        br = hi + c1 + b2;
    }
    return br;
#endif
}

// Exact division by 3: r[0..n-1] = a[0..n-1] / 3 (for exact multiples of 3; returns carry/remainder)
static inline uint64_t mpn_divexact_by3(uint64_t* r, const uint64_t* a, size_t n) noexcept {
    constexpr uint64_t INV3 = 0xAAAAAAAAAAAAAAABULL; // 3^-1 mod 2^64
    uint64_t borrow = 0;
    for (size_t i = 0; i < n; ++i) {
        uint64_t ai = a[i];
        uint64_t s = ai - borrow;
        uint64_t b1 = (ai < borrow) ? 1ULL : 0ULL;
        uint64_t q = s * INV3;
        r[i] = q;
        // High word of q * 3:
        // If q >= ceil(2^64/3) = 0x5555555555555556ULL, hi >= 1; if q >= ceil(2*2^64/3) = 0xAAAAAAAAAAAAAAABULL, hi = 2
        uint64_t hi = (q >= 0x5555555555555556ULL ? 1ULL : 0ULL) + (q >= 0xAAAAAAAAAAAAAAABULL ? 1ULL : 0ULL);
        borrow = hi + b1;
    }
    return borrow;
}


// Algorithm dispatch thresholds
inline constexpr size_t KARATSUBA_MUL_THRESH = 28;
inline constexpr size_t KARATSUBA_SQR_THRESH = 38;
inline constexpr size_t TOOM3_MUL_THRESH     = 110;
inline constexpr size_t TOOM3_SQR_THRESH     = 140;
inline constexpr size_t FFT_MUL_THRESH       = 192;
inline constexpr size_t FFT_SQR_THRESH       = 200;
inline constexpr size_t BZ_DIV_THRESH        = 64;

// Cross-module internal mpn kernels
void mpn_mul_basecase(uint64_t* r, const uint64_t* a, size_t na, const uint64_t* b, size_t nb) noexcept;
void mpn_sqr_basecase(uint64_t* __restrict__ r, const uint64_t* __restrict__ a, size_t n) noexcept;
bool mpn_mul_fft(uint64_t* r, const uint64_t* a, size_t na, const uint64_t* b, size_t nb, bool is_sqr);
void mpn_mul_dispatch(uint64_t* r, const uint64_t* a, size_t na, const uint64_t* b, size_t nb);
void mpn_sqr_dispatch(uint64_t* r, const uint64_t* a, size_t n);
uint64_t mpn_mod_1(const uint64_t* a, size_t n, uint64_t d) noexcept;
void bz_div_2n1n(uint64_t* q, uint64_t* u, const uint64_t* b, size_t nb);
void mpn_invert_appr(uint64_t* inv, const uint64_t* d, size_t n);
void mpn_divrem_barrett_blocks(uint64_t* q, uint64_t* u, size_t na,
                               const uint64_t* b, const uint64_t* inv,
                               size_t nb, size_t zero_limbs = 0);
void mpn_divrem_bz_norm(uint64_t* q, uint64_t* u, size_t na, const uint64_t* b, size_t nb);
void mpn_divrem(uint64_t* q, uint64_t* r, const uint64_t* a, size_t na, const uint64_t* b, size_t nb);

} // namespace guile::bigint_detail
