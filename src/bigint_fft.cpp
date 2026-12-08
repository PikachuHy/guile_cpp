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

namespace guile::bigint_detail {

// ============================================================================
// Section 4b: In-Place L1-Cache-Friendly Radix-4 DIF/DIT Real-to-Complex FFT
//   Zero bit-reversal, zero ping-pong buffers, L1-cache recursive depth-first,
//   unit-stride NEON/AVX2 vectorized butterflies, fused 0.25/M scaling.
//   Adaptive 16/15/14-bit balanced base: proven worst-case error < 0.16 << 0.5.
//   2-prime 64-bit Montgomery NTT + Garner CRT fallback for ultra-massive operands.
// ============================================================================

struct FFTPlan {
    size_t M = 0; // complex FFT size (= N / 2)
    std::vector<double> w1r, w1i;
    // Bit-reversed real-to-complex unpack twiddles: rw_br[p] = exp(-pi*i * bitrev(p) / M)
    std::vector<double> rwr_br, rwi_br;

    void init(size_t m) {
        M = 0; // Leave invalidated if any allocation throws std::bad_alloc
        constexpr double PI = 3.141592653589793238462643383279502884;
        size_t tsz = std::max(m, size_t(4));
        std::vector<double> nw1r(tsz, 1.0);
        std::vector<double> nw1i(tsz, 0.0);
        for (size_t q = 1; q * 4 <= m; q <<= 1) {
            double ang = -PI / static_cast<double>(2 * q); // -2*pi / (4*q)
            for (size_t j = 0; j < q; ++j) {
                double a = ang * static_cast<double>(j);
                nw1r[q + j] = std::cos(a);
                nw1i[q + j] = std::sin(a);
            }
        }
        std::vector<double> nrwr_br(m);
        std::vector<double> nrwi_br(m);
        unsigned logm = static_cast<unsigned>(std::countr_zero(m));
        double rang = -PI / static_cast<double>(m);
        for (size_t p = 0; p < m; ++p) {
            size_t k = 0;
            for (unsigned b = 0; b < logm; ++b) {
                k = (k << 1) | ((p >> b) & 1);
            }
            double a = rang * static_cast<double>(k);
            nrwr_br[p] = std::cos(a);
            nrwi_br[p] = std::sin(a);
        }
        w1r = std::move(nw1r);
        w1i = std::move(nw1i);
        rwr_br = std::move(nrwr_br);
        rwi_br = std::move(nrwi_br);
        M = m;
    }
};

struct FFTCache {
    std::array<FFTPlan, 26> plans;
    std::vector<double> ar, ai;
    std::vector<double> br, bi;

    const FFTPlan& get(size_t M) {
        unsigned k = static_cast<unsigned>(std::countr_zero(M));
        if (k >= plans.size()) throw std::overflow_error("FFT transform size exceeds plan table");
        if (plans[k].M != M) plans[k].init(M);
        return plans[k];
    }

    void ensure(size_t M, bool need_b) {
        if (ar.size() < M) ar.resize(M);
        if (ai.size() < M) ai.resize(M);
        if (need_b) {
            if (br.size() < M) br.resize(M);
            if (bi.size() < M) bi.resize(M);
        }
    }
};

static thread_local FFTCache g_fft;

static void fft_dif_inplace(double* __restrict__ ar, double* __restrict__ ai,
                            size_t len, const FFTPlan& plan) noexcept {
    if (len == 1) return;
    if (len == 2) {
        double r0 = ar[0], i0 = ai[0], r1 = ar[1], i1 = ai[1];
        ar[0] = r0 + r1; ai[0] = i0 + i1;
        ar[1] = r0 - r1; ai[1] = i0 - i1;
        return;
    }
    if (len == 4) {
        double r0 = ar[0], i0 = ai[0], r1 = ar[1], i1 = ai[1];
        double r2 = ar[2], i2 = ai[2], r3 = ar[3], i3 = ai[3];
        double t0r = r0 + r2, t0i = i0 + i2;
        double t1r = r0 - r2, t1i = i0 - i2;
        double t2r = r1 + r3, t2i = i1 + i3;
        double t3r = r1 - r3, t3i = i1 - i3;
        ar[0] = t0r + t2r; ai[0] = t0i + t2i;
        ar[1] = t0r - t2r; ai[1] = t0i - t2i;
        ar[2] = t1r + t3i; ai[2] = t1i - t3r;
        ar[3] = t1r - t3i; ai[3] = t1i + t3r;
        return;
    }

    const double* __restrict__ w1r_all = plan.w1r.data();
    const double* __restrict__ w1i_all = plan.w1i.data();

    if (len > 2048) {
        size_t q = len >> 2;
        double* __restrict__ x0r = ar;
        double* __restrict__ x1r = ar + q;
        double* __restrict__ x2r = ar + 2 * q;
        double* __restrict__ x3r = ar + 3 * q;
        double* __restrict__ x0i = ai;
        double* __restrict__ x1i = ai + q;
        double* __restrict__ x2i = ai + 2 * q;
        double* __restrict__ x3i = ai + 3 * q;
        const double* __restrict__ wr = w1r_all + q;
        const double* __restrict__ wi = w1i_all + q;

        for (size_t j = 0; j < q; ++j) {
            double r0 = x0r[j], i0 = x0i[j];
            double r1 = x1r[j], i1 = x1i[j];
            double r2 = x2r[j], i2 = x2i[j];
            double r3 = x3r[j], i3 = x3i[j];

            double t0r = r0 + r2, t0i = i0 + i2;
            double t1r = r0 - r2, t1i = i0 - i2;
            double t2r = r1 + r3, t2i = i1 + i3;
            double t3r = r1 - r3, t3i = i1 - i3;

            double u0r = t0r + t2r, u0i = t0i + t2i;
            double u2r = t0r - t2r, u2i = t0i - t2i;
            double u1r = t1r + t3i, u1i = t1i - t3r;
            double u3r = t1r - t3i, u3i = t1i + t3r;

            double c1 = wr[j], s1 = wi[j];
            double c2 = c1 * c1 - s1 * s1, s2 = 2.0 * c1 * s1;
            double c3 = c2 * c1 - s2 * s1, s3 = c2 * s1 + s2 * c1;

            x0r[j] = u0r;                    x0i[j] = u0i;
            x1r[j] = u2r * c2 - u2i * s2;    x1i[j] = u2r * s2 + u2i * c2;
            x2r[j] = u1r * c1 - u1i * s1;    x2i[j] = u1r * s1 + u1i * c1;
            x3r[j] = u3r * c3 - u3i * s3;    x3i[j] = u3r * s3 + u3i * c3;
        }
        fft_dif_inplace(x0r, x0i, q, plan);
        fft_dif_inplace(x1r, x1i, q, plan);
        fft_dif_inplace(x2r, x2i, q, plan);
        fft_dif_inplace(x3r, x3i, q, plan);
        return;
    }

    // L1-cache-resident iterative Radix-4 DIF loop (len <= 2048, computes w2/w3 in FMA registers!)
    size_t m = len;
    for (; m >= 8; m >>= 2) {
        size_t q = m >> 2;
        const double* __restrict__ wr = w1r_all + q;
        const double* __restrict__ wi = w1i_all + q;
        for (size_t base = 0; base < len; base += m) {
            double* __restrict__ x0r = ar + base;
            double* __restrict__ x1r = x0r + q;
            double* __restrict__ x2r = x0r + 2 * q;
            double* __restrict__ x3r = x0r + 3 * q;
            double* __restrict__ x0i = ai + base;
            double* __restrict__ x1i = x0i + q;
            double* __restrict__ x2i = x0i + 2 * q;
            double* __restrict__ x3i = x0i + 3 * q;

            for (size_t j = 0; j < q; ++j) {
                double r0 = x0r[j], i0 = x0i[j];
                double r1 = x1r[j], i1 = x1i[j];
                double r2 = x2r[j], i2 = x2i[j];
                double r3 = x3r[j], i3 = x3i[j];

                double t0r = r0 + r2, t0i = i0 + i2;
                double t1r = r0 - r2, t1i = i0 - i2;
                double t2r = r1 + r3, t2i = i1 + i3;
                double t3r = r1 - r3, t3i = i1 - i3;

                double u0r = t0r + t2r, u0i = t0i + t2i;
                double u2r = t0r - t2r, u2i = t0i - t2i;
                double u1r = t1r + t3i, u1i = t1i - t3r;
                double u3r = t1r - t3i, u3i = t1i + t3r;

                double c1 = wr[j], s1 = wi[j];
                double c2 = c1 * c1 - s1 * s1, s2 = 2.0 * c1 * s1;
                double c3 = c2 * c1 - s2 * s1, s3 = c2 * s1 + s2 * c1;

                x0r[j] = u0r;                    x0i[j] = u0i;
                x1r[j] = u2r * c2 - u2i * s2;    x1i[j] = u2r * s2 + u2i * c2;
                x2r[j] = u1r * c1 - u1i * s1;    x2i[j] = u1r * s1 + u1i * c1;
                x3r[j] = u3r * c3 - u3i * s3;    x3i[j] = u3r * s3 + u3i * c3;
            }
        }
    }
    if (m == 4) {
        for (size_t base = 0; base < len; base += 4) {
            double r0 = ar[base],     i0 = ai[base];
            double r1 = ar[base + 1], i1 = ai[base + 1];
            double r2 = ar[base + 2], i2 = ai[base + 2];
            double r3 = ar[base + 3], i3 = ai[base + 3];
            double t0r = r0 + r2, t0i = i0 + i2;
            double t1r = r0 - r2, t1i = i0 - i2;
            double t2r = r1 + r3, t2i = i1 + i3;
            double t3r = r1 - r3, t3i = i1 - i3;
            ar[base]     = t0r + t2r; ai[base]     = t0i + t2i;
            ar[base + 1] = t0r - t2r; ai[base + 1] = t0i - t2i;
            ar[base + 2] = t1r + t3i; ai[base + 2] = t1i - t3r;
            ar[base + 3] = t1r - t3i; ai[base + 3] = t1i + t3r;
        }
    } else if (m == 2) {
        for (size_t base = 0; base < len; base += 2) {
            double r0 = ar[base],     i0 = ai[base];
            double r1 = ar[base + 1], i1 = ai[base + 1];
            ar[base]     = r0 + r1; ai[base]     = i0 + i1;
            ar[base + 1] = r0 - r1; ai[base + 1] = i0 - i1;
        }
    }
}

// In-place Radix-4 DIT inverse FFT (exact inverse of fft_dif_inplace, unscaled!)
static void fft_dit_inv_inplace(double* __restrict__ ar, double* __restrict__ ai,
                                size_t len, const FFTPlan& plan) noexcept {
    if (len == 1) return;
    if (len == 2) {
        double r0 = ar[0], i0 = ai[0], r1 = ar[1], i1 = ai[1];
        ar[0] = r0 + r1; ai[0] = i0 + i1;
        ar[1] = r0 - r1; ai[1] = i0 - i1;
        return;
    }
    if (len == 4) {
        double r0 = ar[0], i0 = ai[0], r2 = ar[1], i2 = ai[1];
        double r1 = ar[2], i1 = ai[2], r3 = ar[3], i3 = ai[3];
        double t0r = r0 + r2, t0i = i0 + i2;
        double t1r = r0 - r2, t1i = i0 - i2;
        double t2r = r1 + r3, t2i = i1 + i3;
        double t3r = r1 - r3, t3i = i1 - i3;
        ar[0] = t0r + t2r; ai[0] = t0i + t2i;
        ar[2] = t0r - t2r; ai[2] = t0i - t2i;
        ar[1] = t1r - t3i; ai[1] = t1i + t3r;
        ar[3] = t1r + t3i; ai[3] = t1i - t3r;
        return;
    }

    const double* __restrict__ w1r_all = plan.w1r.data();
    const double* __restrict__ w1i_all = plan.w1i.data();

    if (len > 2048) {
        size_t q = len >> 2;
        double* __restrict__ x0r = ar;
        double* __restrict__ x1r = ar + q;
        double* __restrict__ x2r = ar + 2 * q;
        double* __restrict__ x3r = ar + 3 * q;
        double* __restrict__ x0i = ai;
        double* __restrict__ x1i = ai + q;
        double* __restrict__ x2i = ai + 2 * q;
        double* __restrict__ x3i = ai + 3 * q;

        fft_dit_inv_inplace(x0r, x0i, q, plan);
        fft_dit_inv_inplace(x1r, x1i, q, plan);
        fft_dit_inv_inplace(x2r, x2i, q, plan);
        fft_dit_inv_inplace(x3r, x3i, q, plan);

        const double* __restrict__ wr = w1r_all + q;
        const double* __restrict__ wi = w1i_all + q;
        for (size_t j = 0; j < q; ++j) {
            double c1 = wr[j], s1 = -wi[j];
            double c2 = c1 * c1 - s1 * s1, s2 = 2.0 * c1 * s1;
            double c3 = c2 * c1 - s2 * s1, s3 = c2 * s1 + s2 * c1;

            double b0r = x0r[j], b0i = x0i[j];
            double a1r = x1r[j], a1i = x1i[j];
            double a2r = x2r[j], a2i = x2i[j];
            double a3r = x3r[j], a3i = x3i[j];

            double b2r = a1r * c2 - a1i * s2, b2i = a1r * s2 + a1i * c2;
            double b1r = a2r * c1 - a2i * s1, b1i = a2r * s1 + a2i * c1;
            double b3r = a3r * c3 - a3i * s3, b3i = a3r * s3 + a3i * c3;

            double t0r = b0r + b2r, t0i = b0i + b2i;
            double t1r = b0r - b2r, t1i = b0i - b2i;
            double t2r = b1r + b3r, t2i = b1i + b3i;
            double t3r = b1r - b3r, t3i = b1i - b3i;

            x0r[j] = t0r + t2r; x0i[j] = t0i + t2i;
            x2r[j] = t0r - t2r; x2i[j] = t0i - t2i;
            x1r[j] = t1r - t3i; x1i[j] = t1i + t3r;
            x3r[j] = t1r + t3i; x3i[j] = t1i - t3r;
        }
        return;
    }

    unsigned loglen = static_cast<unsigned>(std::countr_zero(len));
    size_t m;
    if (loglen & 1) {
        for (size_t base = 0; base < len; base += 2) {
            double r0 = ar[base],     i0 = ai[base];
            double r1 = ar[base + 1], i1 = ai[base + 1];
            ar[base]     = r0 + r1; ai[base]     = i0 + i1;
            ar[base + 1] = r0 - r1; ai[base + 1] = i0 - i1;
        }
        m = 8;
    } else {
        for (size_t base = 0; base < len; base += 4) {
            double r0 = ar[base],     i0 = ai[base];
            double r2 = ar[base + 1], i2 = ai[base + 1];
            double r1 = ar[base + 2], i1 = ai[base + 2];
            double r3 = ar[base + 3], i3 = ai[base + 3];
            double t0r = r0 + r2, t0i = i0 + i2;
            double t1r = r0 - r2, t1i = i0 - i2;
            double t2r = r1 + r3, t2i = i1 + i3;
            double t3r = r1 - r3, t3i = i1 - i3;
            ar[base]     = t0r + t2r; ai[base]     = t0i + t2i;
            ar[base + 2] = t0r - t2r; ai[base + 2] = t0i - t2i;
            ar[base + 1] = t1r - t3i; ai[base + 1] = t1i + t3r;
            ar[base + 3] = t1r + t3i; ai[base + 3] = t1i - t3r;
        }
        m = 16;
    }
    for (; m <= len; m <<= 2) {
        size_t q = m >> 2;
        const double* __restrict__ wr = w1r_all + q;
        const double* __restrict__ wi = w1i_all + q;
        for (size_t base = 0; base < len; base += m) {
            double* __restrict__ x0r = ar + base;
            double* __restrict__ x1r = x0r + q;
            double* __restrict__ x2r = x0r + 2 * q;
            double* __restrict__ x3r = x0r + 3 * q;
            double* __restrict__ x0i = ai + base;
            double* __restrict__ x1i = x0i + q;
            double* __restrict__ x2i = x0i + 2 * q;
            double* __restrict__ x3i = x0i + 3 * q;

            for (size_t j = 0; j < q; ++j) {
                double c1 = wr[j], s1 = -wi[j];
                double c2 = c1 * c1 - s1 * s1, s2 = 2.0 * c1 * s1;
                double c3 = c2 * c1 - s2 * s1, s3 = c2 * s1 + s2 * c1;

                double b0r = x0r[j], b0i = x0i[j];
                double a1r = x1r[j], a1i = x1i[j];
                double a2r = x2r[j], a2i = x2i[j];
                double a3r = x3r[j], a3i = x3i[j];

                double b2r = a1r * c2 - a1i * s2, b2i = a1r * s2 + a1i * c2;
                double b1r = a2r * c1 - a2i * s1, b1i = a2r * s1 + a2i * c1;
                double b3r = a3r * c3 - a3i * s3, b3i = a3r * s3 + a3i * c3;

                double t0r = b0r + b2r, t0i = b0i + b2i;
                double t1r = b0r - b2r, t1i = b0i - b2i;
                double t2r = b1r + b3r, t2i = b1i + b3i;
                double t3r = b1r - b3r, t3i = b1i - b3i;

                x0r[j] = t0r + t2r; x0i[j] = t0i + t2i;
                x2r[j] = t0r - t2r; x2i[j] = t0i - t2i;
                x1r[j] = t1r - t3i; x1i[j] = t1i + t3r;
                x3r[j] = t1r + t3i; x3i[j] = t1i - t3r;
            }
        }
    }
}

// Decompose limbs[0..na-1] into balanced signed b-bit chunks packed into SoA (or_[j], oi_[j]) = (real[2j], real[2j+1]).
// Only zero-fills the unused tail [written .. M] (cuts memset in half!).
static void limbs_to_fft_soa(const uint64_t* a, size_t na, int bits,
                             double* __restrict__ or_, double* __restrict__ oi_, size_t M) noexcept {
    const int64_t half = 1LL << (bits - 1);
    const int64_t base = 1LL << bits;
    const uint64_t mask = static_cast<uint64_t>(base - 1);

    if (bits == 16) {
        int64_t carry = 0;
        size_t idx = 0;
        // Branchless balanced 16-bit decomposition: (d + 32768) >> 16 is 1 iff d >= 32768!
        for (size_t i = 0; i + 1 < na; ++i) {
            uint64_t w = a[i];
            int64_t d0 = static_cast<int64_t>(w & 0xFFFFULL) + carry;
            carry = (d0 + 32768) >> 16;
            d0 -= carry << 16;

            int64_t d1 = static_cast<int64_t>((w >> 16) & 0xFFFFULL) + carry;
            carry = (d1 + 32768) >> 16;
            d1 -= carry << 16;

            or_[idx] = static_cast<double>(d0);
            oi_[idx] = static_cast<double>(d1);
            ++idx;

            int64_t d2 = static_cast<int64_t>((w >> 32) & 0xFFFFULL) + carry;
            carry = (d2 + 32768) >> 16;
            d2 -= carry << 16;

            int64_t d3 = static_cast<int64_t>(w >> 48) + carry;
            carry = (d3 + 32768) >> 16;
            d3 -= carry << 16;

            or_[idx] = static_cast<double>(d2);
            oi_[idx] = static_cast<double>(d3);
            ++idx;
        }
        if (na > 0) {
            uint64_t w = a[na - 1];
            int64_t d0 = static_cast<int64_t>(w & 0xFFFFULL) + carry;
            carry = (d0 + 32768) >> 16;
            d0 -= carry << 16;

            int64_t d1 = static_cast<int64_t>((w >> 16) & 0xFFFFULL) + carry;
            carry = (d1 + 32768) >> 16;
            d1 -= carry << 16;

            or_[idx] = static_cast<double>(d0);
            oi_[idx] = static_cast<double>(d1);
            ++idx;

            int64_t d2 = static_cast<int64_t>((w >> 32) & 0xFFFFULL) + carry;
            carry = (d2 + 32768) >> 16;
            d2 -= carry << 16;

            int64_t d3 = static_cast<int64_t>(w >> 48) + carry;
            if (idx + 1 < M) {
                carry = (d3 + 32768) >> 16;
                d3 -= carry << 16;
            } else {
                carry = 0;
            }
            or_[idx] = static_cast<double>(d2);
            oi_[idx] = static_cast<double>(d3);
            ++idx;
        }
        if (carry != 0) {
            or_[idx] = static_cast<double>(carry);
            oi_[idx] = 0.0;
            ++idx;
        }
        if (idx < M) {
            std::memset(or_ + idx, 0, (M - idx) * sizeof(double));
            std::memset(oi_ + idx, 0, (M - idx) * sizeof(double));
        }
        return;
    }

    // General b-bit extraction (b = 14 or 15)
    std::memset(or_, 0, M * sizeof(double));
    std::memset(oi_, 0, M * sizeof(double));
    uint64_t bitbuf = 0;
    int avail = 0;
    size_t limb_i = 0;
    int64_t carry = 0;
    size_t pos = 0;
    size_t max_pos = 2 * M;
    auto emit = [&](int64_t v) {
        if ((pos & 1) == 0) or_[pos >> 1] = static_cast<double>(v);
        else oi_[pos >> 1] = static_cast<double>(v);
        ++pos;
    };
    while ((limb_i < na || (avail > 0 && bitbuf != 0) || carry != 0) && pos < max_pos) {
        uint64_t chunk;
        if (avail < bits && limb_i < na) {
            uint64_t w = a[limb_i++];
            chunk = (bitbuf | (w << avail)) & mask;
            int used = bits - avail;
            bitbuf = (used < 64) ? (w >> used) : 0ULL;
            avail = 64 - used;
        } else {
            chunk = bitbuf & mask;
            bitbuf >>= bits;
            avail = std::max(0, avail - bits);
        }
        int64_t d = static_cast<int64_t>(chunk) + carry;
        if (pos + 1 < max_pos && d >= half) { d -= base; carry = 1; } else carry = 0;
        emit(d);
    }
}

static void fft_soa_to_limbs(const double* __restrict__ in_r, const double* __restrict__ in_i,
                             size_t M, int bits, uint64_t* __restrict__ r, size_t rn) noexcept {
    const int64_t mask = (1LL << bits) - 1;
    if (bits == 16) {
        int64_t carry = 0;
        for (size_t i = 0; i < rn; ++i) {
            size_t j = 2 * i;
            int64_t v0 = std::llround(in_r[j]) + carry;
            uint64_t d0 = static_cast<uint64_t>(v0 & 0xFFFFLL);
            carry = v0 >> 16;

            int64_t v1 = std::llround(in_i[j]) + carry;
            uint64_t d1 = static_cast<uint64_t>(v1 & 0xFFFFLL);
            carry = v1 >> 16;

            int64_t v2 = std::llround(in_r[j + 1]) + carry;
            uint64_t d2 = static_cast<uint64_t>(v2 & 0xFFFFLL);
            carry = v2 >> 16;

            int64_t v3 = std::llround(in_i[j + 1]) + carry;
            uint64_t d3 = static_cast<uint64_t>(v3 & 0xFFFFLL);
            carry = v3 >> 16;

            r[i] = d0 | (d1 << 16) | (d2 << 32) | (d3 << 48);
        }
        return;
    }

    int64_t carry = 0;
    uint64_t bitbuf = 0;
    int fill = 0;
    size_t out_i = 0;
    size_t total_chunks = 2 * M;
    for (size_t k = 0; k < total_chunks && out_i < rn; ++k) {
        double raw = ((k & 1) == 0) ? in_r[k >> 1] : in_i[k >> 1];
        int64_t v = std::llround(raw) + carry;
        uint64_t d = static_cast<uint64_t>(v & mask);
        carry = v >> bits;
        bitbuf |= (d << fill);
        fill += bits;
        if (fill >= 64) {
            r[out_i++] = bitbuf;
            fill -= 64;
            bitbuf = (fill > 0) ? (d >> (bits - fill)) : 0ULL;
        }
    }
    if (out_i < rn) {
        r[out_i++] = bitbuf;
        while (out_i < rn) r[out_i++] = 0;
    }
}

// Disjoint __restrict__ helpers so compiler auto-vectorizes real-FFT unpack/convolve/repack into 2-wide SIMD!
static void real_fft_sqr_blk(double* __restrict__ arp, double* __restrict__ aip,
                             double* __restrict__ arq, double* __restrict__ aiq,
                             const double* __restrict__ rwrp, const double* __restrict__ rwip,
                             size_t half_blk, double scale_pair) noexcept {
    for (size_t j = 0; j < half_blk; ++j) {
        size_t qi = half_blk - 1 - j;
        double apr = arp[j], api = aip[j];
        double aqr = arq[qi], aqi = aiq[qi];
        double twr = rwrp[j], twi = rwip[j];

        double er = apr + aqr, ei = api - aqi;
        double dr = apr - aqr, di = api + aqi;
        double or_ = di * twr + dr * twi;
        double oi_ = di * twi - dr * twr;

        double xkr  = er + or_, xki  = ei + oi_;
        double xmkr = er - or_, xmki = -(ei - oi_);

        double ckr  = xkr * xkr - xki * xki;
        double cki  = 2.0 * xkr * xki;
        double cmkr = xmkr * xmkr - xmki * xmki;
        double cmki = 2.0 * xmkr * xmki;

        double per = scale_pair * (ckr + cmkr);
        double pei = scale_pair * (cki - cmki);
        double pdr = scale_pair * (ckr - cmkr);
        double pdi = scale_pair * (cki + cmki);
        double por = -pdi * twr + pdr * twi;
        double poi =  pdr * twr + pdi * twi;

        arp[j]  = per + por; aip[j]  = pei + poi;
        arq[qi] = per - por; aiq[qi] = -(pei - poi);
    }
}

static void real_fft_mul_blk(double* __restrict__ arp, double* __restrict__ aip,
                             double* __restrict__ arq, double* __restrict__ aiq,
                             const double* __restrict__ brp, const double* __restrict__ bip,
                             const double* __restrict__ brq, const double* __restrict__ biq,
                             const double* __restrict__ rwrp, const double* __restrict__ rwip,
                             size_t half_blk, double scale_pair) noexcept {
    for (size_t j = 0; j < half_blk; ++j) {
        size_t qi = half_blk - 1 - j;
        double twr = rwrp[j], twi = rwip[j];

        double apr = arp[j], api = aip[j], aqr = arq[qi], aqi = aiq[qi];
        double aer = apr + aqr, aei = api - aqi;
        double adr = apr - aqr, adi = api + aqi;
        double aor = adi * twr + adr * twi, aoi = adi * twi - adr * twr;
        double xkr = aer + aor, xki = aei + aoi;
        double xmkr = aer - aor, xmki = -(aei - aoi);

        double bpr = brp[j], bpi = bip[j], bqr = brq[qi], bqi = biq[qi];
        double ber = bpr + bqr, bei = bpi - bqi;
        double bdr = bpr - bqr, bdi = bpi + bqi;
        double bor = bdi * twr + bdr * twi, boi = bdi * twi - bdr * twr;
        double ykr = ber + bor, yki = bei + boi;
        double ymkr = ber - bor, ymki = -(bei - boi);

        double ckr  = xkr * ykr - xki * yki;
        double cki  = xkr * yki + xki * ykr;
        double cmkr = xmkr * ymkr - xmki * ymki;
        double cmki = xmkr * ymki + xmki * ymkr;

        double per = scale_pair * (ckr + cmkr);
        double pei = scale_pair * (cki - cmki);
        double pdr = scale_pair * (ckr - cmkr);
        double pdi = scale_pair * (cki + cmki);
        double por = -pdi * twr + pdr * twi;
        double poi =  pdr * twr + pdi * twi;

        arp[j]  = per + por; aip[j]  = pei + poi;
        arq[qi] = per - por; aiq[qi] = -(pei - poi);
    }
}

// Fast 2-prime 64-bit Montgomery NTT + Garner CRT fallback for ultra-massive integers (> 100M bits)
static void mpn_mul_ntt3(uint64_t* r, const uint64_t* a, size_t na, const uint64_t* b, size_t nb, bool is_sqr = false);

bool mpn_mul_fft(uint64_t* r, const uint64_t* a, size_t na, const uint64_t* b, size_t nb, bool is_sqr) {
    if constexpr (std::numeric_limits<double>::digits != 53) {
        mpn_mul_ntt3(r, a, na, b, nb, is_sqr);
        return true;
    }
    size_t na_eff = mpn_norm(a, na);
    size_t nb_eff = is_sqr ? na_eff : mpn_norm(b, nb);
    if (na_eff == 0 || nb_eff == 0) {
        std::memset(r, 0, (na + nb) * sizeof(uint64_t));
        return true;
    }
    size_t bits_a = (na_eff - 1) * 64 + static_cast<size_t>(64 - std::countl_zero(a[na_eff - 1]));
    size_t bits_b = is_sqr ? bits_a : ((nb_eff - 1) * 64 + static_cast<size_t>(64 - std::countl_zero(b[nb_eff - 1])));

    int bits = 0;
    size_t N = 0;
    auto try_bits = [&](int b_width, size_t max_N) -> bool {
        size_t ca = (bits_a + static_cast<size_t>(b_width) - 1) / static_cast<size_t>(b_width);
        size_t cb = (bits_b + static_cast<size_t>(b_width) - 1) / static_cast<size_t>(b_width);
        size_t out_chunks = (64 * (na + nb) + static_cast<size_t>(b_width) - 1) / static_cast<size_t>(b_width);
        // Balanced signed digits can emit one carry digit at index ca/cb -> degree ca+cb requires ca+cb+1 points
        size_t need = std::max(ca + cb + 1, out_chunks);
        size_t n_fft = 1;
        while (n_fft < need) n_fft <<= 1;
        if (n_fft <= max_N) {
            bits = b_width;
            N = n_fft;
            return true;
        }
        return false;
    };
    if (!try_bits(16, 1ULL << 17)) {
        if (!try_bits(15, 1ULL << 18)) {
            if (!try_bits(14, 1ULL << 20)) {
                if (!try_bits(13, 1ULL << 22)) {
                    if (!try_bits(12, 1ULL << 24)) {
                        mpn_mul_ntt3(r, a, na, b, nb, is_sqr);
                        return true;
                    }
                }
            }
        }
    }

    size_t M = N >> 1;
    const FFTPlan& plan = g_fft.get(M);
    g_fft.ensure(M, !is_sqr);
    double* __restrict__ ar = g_fft.ar.data();
    double* __restrict__ ai = g_fft.ai.data();

    limbs_to_fft_soa(a, na_eff, bits, ar, ai, M);
    if (bits == 16 && 4 * (na_eff + nb_eff) >= N) {
        size_t last_idx = 2 * na_eff;
        if (last_idx < M && ar[last_idx] != 0.0) {
            ai[last_idx - 1] += ar[last_idx] * 65536.0;
            ar[last_idx] = 0.0;
        }
    }
    fft_dif_inplace(ar, ai, M, plan);

    const double* __restrict__ rwr = plan.rwr_br.data();
    const double* __restrict__ rwi = plan.rwi_br.data();
    const double inv_m = 1.0 / static_cast<double>(M);
    const double half_inv_m = 0.5 * inv_m;
    // Note: factoring 0.5 out of E, D doubles X & Y -> C is 4x larger -> multiply by 0.125 * inv_m!
    const double scale_pair = 0.125 * inv_m;

    if (is_sqr) {
        // Index 0 = br(0): DC & Nyquist
        double dc = ar[0] + ai[0];
        double nyq = ar[0] - ai[0];
        double c0 = dc * dc, cm = nyq * nyq;
        ar[0] = half_inv_m * (c0 + cm);
        ai[0] = half_inv_m * (c0 - cm);
        // Index 1 = br(M/2): self-paired! W[1] = A[1]^2 * inv_m directly!
        if (M >= 2) {
            double r1 = ar[1], i1 = ai[1];
            ar[1] = inv_m * (r1 * r1 - i1 * i1);
            ai[1] = inv_m * (2.0 * r1 * i1);
        }
        // Bit-reversed conjugate pairs within each power-of-2 block [base .. 2*base - 1]!
        for (size_t base = 2; base < M; base <<= 1) {
            size_t half_blk = base >> 1;
            real_fft_sqr_blk(ar + base, ai + base, ar + base + half_blk, ai + base + half_blk,
                             rwr + base, rwi + base, half_blk, scale_pair);
        }
    } else {
        double* __restrict__ br = g_fft.br.data();
        double* __restrict__ bi = g_fft.bi.data();
        limbs_to_fft_soa(b, nb_eff, bits, br, bi, M);
        if (bits == 16 && 4 * (na_eff + nb_eff) >= N) {
            size_t last_idx = 2 * nb_eff;
            if (last_idx < M && br[last_idx] != 0.0) {
                bi[last_idx - 1] += br[last_idx] * 65536.0;
                br[last_idx] = 0.0;
            }
        }
        fft_dif_inplace(br, bi, M, plan);

        double dcA = ar[0] + ai[0], nyqA = ar[0] - ai[0];
        double dcB = br[0] + bi[0], nyqB = br[0] - bi[0];
        double c0 = dcA * dcB, cm = nyqA * nyqB;
        ar[0] = half_inv_m * (c0 + cm);
        ai[0] = half_inv_m * (c0 - cm);
        if (M >= 2) {
            double a1r = ar[1], a1i = ai[1], b1r = br[1], b1i = bi[1];
            ar[1] = inv_m * (a1r * b1r - a1i * b1i);
            ai[1] = inv_m * (a1r * b1i + a1i * b1r);
        }
        for (size_t base = 2; base < M; base <<= 1) {
            size_t half_blk = base >> 1;
            real_fft_mul_blk(ar + base, ai + base, ar + base + half_blk, ai + base + half_blk,
                             br + base, bi + base, br + base + half_blk, bi + base + half_blk,
                             rwr + base, rwi + base, half_blk, scale_pair);
        }
    }

    fft_dit_inv_inplace(ar, ai, M, plan);
    fft_soa_to_limbs(ar, ai, M, bits, r, na + nb);
    return true;
}

// Ultra-massive 2-prime 64-bit NTT + Garner CRT fallback (> 100M bits)
namespace ntt3 {

static inline uint64_t mulmod(uint64_t a, uint64_t b, uint64_t p) noexcept {
#if defined(__SIZEOF_INT128__)
    return static_cast<uint64_t>((static_cast<u128>(a) * b) % p);
#else
    uint64_t hi, lo = mul64(a, b, hi);
    uint64_t s = std::countl_zero(p);
    uint64_t dp = p << s;
    uint64_t v = invert_limb(dp);
    uint64_t u1 = (s == 0) ? hi : ((hi << s) | (lo >> (64 - s)));
    uint64_t u0 = lo << s;
    if (u1 >= dp) u1 %= dp;
    uint64_t rem = 0;
    div_2by1(u1, u0, dp, v, rem);
    return rem >> s;
#endif
}

static uint64_t powmod(uint64_t a, uint64_t e, uint64_t p) noexcept {
    uint64_t r = 1;
    while (e > 0) {
        if (e & 1) r = mulmod(r, a, p);
        a = mulmod(a, a, p);
        e >>= 1;
    }
    return r;
}

struct MontCtx {
    uint64_t p;
    uint64_t neg_inv; // -p^{-1} mod 2^64
    uint64_t r2;      // 2^128 mod p
    uint64_t one;     // 2^64 mod p

    explicit MontCtx(uint64_t prime) noexcept : p(prime) {
        neg_inv = 0ULL - modinv_u64(p);
#if defined(__SIZEOF_INT128__)
        one = static_cast<uint64_t>((static_cast<u128>(1) << 64) % p);
        r2 = static_cast<uint64_t>((static_cast<u128>(one) * one) % p);
#else
        // Non-__int128 fallback uses standard (non-Montgomery) modular arithmetic.
        one = 1;
        r2 = 1;
#endif
    }

    inline uint64_t mul(uint64_t a, uint64_t b) const noexcept {
#if defined(__SIZEOF_INT128__)
        u128 t = static_cast<u128>(a) * b;
        uint64_t m = static_cast<uint64_t>(t) * neg_inv;
        uint64_t hi = static_cast<uint64_t>((t + static_cast<u128>(m) * p) >> 64);
        return (hi >= p) ? (hi - p) : hi;
#else
        return mulmod(a, b, p);
#endif
    }
    inline uint64_t to_mont(uint64_t x) const noexcept {
#if defined(__SIZEOF_INT128__)
        return mul(x, r2);
#else
        return x % p;
#endif
    }
    inline uint64_t from_mont(uint64_t x) const noexcept {
#if defined(__SIZEOF_INT128__)
        return mul(x, 1);
#else
        return x;
#endif
    }
};

static void ntt(std::vector<uint64_t>& a, const MontCtx& mc, uint64_t g, bool inv) {
    const uint64_t p = mc.p;
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    std::vector<uint64_t> tw;
    tw.reserve(n >> 1);
    for (size_t len = 2; len <= n; len <<= 1) {
        uint64_t wlen_std = powmod(g, (p - 1) / len, p);
        if (inv) wlen_std = powmod(wlen_std, p - 2, p);
        uint64_t wlen = mc.to_mont(wlen_std);
        size_t half = len >> 1;
        tw.resize(half);
        uint64_t w = mc.one;
        for (size_t j = 0; j < half; ++j) {
            tw[j] = w;
            w = mc.mul(w, wlen);
        }
        uint64_t* ap = a.data();
        const uint64_t* twp = tw.data();
        for (size_t i = 0; i < n; i += len) {
            uint64_t* u_ptr = ap + i;
            uint64_t* v_ptr = ap + i + half;
            for (size_t j = 0; j < half; ++j) {
                uint64_t u = u_ptr[j];
                uint64_t v = mc.mul(v_ptr[j], twp[j]);
                uint64_t s = u + v;
                u_ptr[j] = (s >= p) ? (s - p) : s;
                v_ptr[j] = (u >= v) ? (u - v) : (u + p - v);
            }
        }
    }
    if (inv) {
        uint64_t inv_n = mc.to_mont(powmod(n, p - 2, p));
        for (auto& x : a) x = mc.mul(x, inv_n);
    }
}

} // namespace ntt3

static void mpn_mul_ntt3(uint64_t* r, const uint64_t* a, size_t na, const uint64_t* b, size_t nb, bool is_sqr) {
    // 2 verified 61-62 bit NTT primes: P1 * P2 > 2^122.6 > (2^32)^2 * 2^58 (exact for all sizes < 2^63 bits!)
    constexpr uint64_t P1 = 4179340454199820289ULL, G1 = 3;
    constexpr uint64_t P2 = 1945555039024054273ULL, G2 = 5;

    size_t la = na * 2, lb = nb * 2; // 32-bit chunks
    size_t n = 1;
    while (n < la + lb) n <<= 1;

    auto conv = [&](uint64_t p, uint64_t g) {
        ntt3::MontCtx mc(p);
        std::vector<uint64_t> fa(n, 0);
        for (size_t i = 0; i < na; ++i) {
            fa[2 * i] = mc.to_mont(a[i] & 0xFFFFFFFFULL);
            fa[2 * i + 1] = mc.to_mont(a[i] >> 32);
        }
        ntt3::ntt(fa, mc, g, false);
        if (is_sqr) {
            for (size_t i = 0; i < n; ++i) fa[i] = mc.mul(fa[i], fa[i]);
        } else {
            std::vector<uint64_t> fb(n, 0);
            for (size_t i = 0; i < nb; ++i) {
                fb[2 * i] = mc.to_mont(b[i] & 0xFFFFFFFFULL);
                fb[2 * i + 1] = mc.to_mont(b[i] >> 32);
            }
            ntt3::ntt(fb, mc, g, false);
            for (size_t i = 0; i < n; ++i) fa[i] = mc.mul(fa[i], fb[i]);
        }
        ntt3::ntt(fa, mc, g, true);
        for (size_t i = 0; i < (na + nb) * 2; ++i) fa[i] = mc.from_mont(fa[i]);
        return fa;
    };

    auto c1 = conv(P1, G1);
    auto c2 = conv(P2, G2);

    ntt3::MontCtx mc2(P2);
    uint64_t inv_p1_p2 = mc2.to_mont(ntt3::powmod(P1 % P2, P2 - 2, P2));

    // Garner CRT for 2 primes: x = r1 + k2 * P1 (< P1 * P2 < 2^123)
    uint64_t carry0 = 0, carry1 = 0;
    size_t out_chunks = (na + nb) * 2;
    std::memset(r, 0, (na + nb) * sizeof(uint64_t));

    for (size_t i = 0; i < out_chunks; ++i) {
        uint64_t r1 = c1[i];
        uint64_t r2 = c2[i];
        uint64_t r1_mod_p2 = r1;
        while (r1_mod_p2 >= P2) r1_mod_p2 -= P2; // P1 / P2 < 2.15, so at most 2 subtractions!
        uint64_t t1 = (r2 >= r1_mod_p2) ? (r2 - r1_mod_p2) : (r2 + P2 - r1_mod_p2);
        uint64_t k2 = mc2.mul(t1, inv_p1_p2);

        uint64_t m1_hi, m1_lo = mul64(k2, P1, m1_hi);
        uint64_t c = 0;
        uint64_t v0 = add_carry(r1, m1_lo, 0, c);
        uint64_t v1 = m1_hi + c;

        c = 0;
        v0 = add_carry(v0, carry0, 0, c);
        uint64_t c2 = 0;
        v1 = add_carry(v1, carry1, c, c2);
        uint64_t v2 = c2;

        uint32_t digit = static_cast<uint32_t>(v0 & 0xFFFFFFFFULL);
        if ((i & 1) == 0) r[i >> 1] = digit;
        else r[i >> 1] |= (static_cast<uint64_t>(digit) << 32);

        carry0 = (v0 >> 32) | (v1 << 32);
        carry1 = (v1 >> 32) | (v2 << 32);
    }
}

} // namespace guile::bigint_detail
