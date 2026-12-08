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
// Section 7: Fast Base Conversion Tables
// ============================================================================

struct RadixInfo {
    uint64_t big_base; // largest power of radix fitting in uint64_t
    unsigned digits_per_limb;
    unsigned bits_per_digit; // non-zero only for power-of-2 radices (2,4,8,16,32)
};

static inline RadixInfo get_radix_info(int radix) noexcept {
    static constexpr RadixInfo table[37] = {
        {0, 0, 0}, {0, 0, 0},
        {0, 64, 1},                          // 2
        {12157665459056928801ULL, 40, 0},    // 3
        {0, 32, 2},                          // 4
        {7450580596923828125ULL, 27, 0},     // 5
        {4738381338321616896ULL, 24, 0},     // 6
        {3909821048582988049ULL, 22, 0},     // 7
        {0, 21, 3},                          // 8
        {12157665459056928801ULL, 20, 0},    // 9
        {10000000000000000000ULL, 19, 0},    // 10
        {5559917313492231481ULL, 18, 0},     // 11
        {2218611106740436992ULL, 17, 0},     // 12
        {8650415919381337933ULL, 17, 0},     // 13
        {2177953337809371136ULL, 16, 0},     // 14
        {6568408355712890625ULL, 16, 0},     // 15
        {0, 16, 4},                          // 16
        {2862423051509815793ULL, 15, 0},     // 17
        {6746640616477458432ULL, 15, 0},     // 18
        {15181127029874798299ULL, 15, 0},    // 19
        {1638400000000000000ULL, 14, 0},     // 20
        {3243919932521508681ULL, 14, 0},     // 21
        {6221821273427820544ULL, 14, 0},     // 22
        {11592836324538749809ULL, 14, 0},    // 23
        {876488338465357824ULL, 13, 0},      // 24
        {1490116119384765625ULL, 13, 0},     // 25
        {2481152873203736576ULL, 13, 0},     // 26
        {4052555153018976267ULL, 13, 0},     // 27
        {6502111422497947648ULL, 13, 0},     // 28
        {10260628712958602189ULL, 13, 0},    // 29
        {15943230000000000000ULL, 13, 0},    // 30
        {787662783788549761ULL, 12, 0},      // 31
        {0, 12, 5},                          // 32
        {1667889514952984961ULL, 12, 0},     // 33
        {2386420683693101056ULL, 12, 0},     // 34
        {3379220508056640625ULL, 12, 0},     // 35
        {4738381338321616896ULL, 12, 0},     // 36
    };
    return table[radix];
}

// Fast 2-digit decimal table
static constexpr char DEC_PAIRS[201] =
    "0001020304050607080910111213141516171819"
    "2021222324252627282930313233343536373839"
    "4041424344454647484950515253545556575859"
    "6061626364656667686970717273747576777879"
    "8081828384858687888990919293949596979899";

static inline void format_u64_dec_padded(uint64_t v, char* out, unsigned width) noexcept {
    unsigned pos = width;
    while (pos >= 2) {
        pos -= 2;
        uint64_t q = v / 100;
        unsigned rem = static_cast<unsigned>(v - q * 100);
        v = q;
        out[pos]     = DEC_PAIRS[2 * rem];
        out[pos + 1] = DEC_PAIRS[2 * rem + 1];
    }
    if (pos == 1) out[0] = static_cast<char>('0' + v);
}

static inline void format_u64_radix_padded(uint64_t v, int radix, const char* digs, char* out, unsigned width) noexcept {
    if (radix == 10) {
        format_u64_dec_padded(v, out, width);
        return;
    }
    for (unsigned i = width; i > 0; --i) {
        uint64_t q = v / static_cast<uint64_t>(radix);
        out[i - 1] = digs[v - q * static_cast<uint64_t>(radix)];
        v = q;
    }
}

// Fast pre-inverted single-limb divrem for repeated base conversion (avoids recomputing invert_limb!)
static inline uint64_t mpn_divrem_1_preinv(uint64_t* a, size_t n, uint64_t dn, uint64_t inv, unsigned s) noexcept {
    uint64_t r = 0;
    if (s == 0) {
        for (size_t i = n; i > 0; --i) {
            uint64_t ai = a[i - 1];
            if (r == 0 && ai < dn) { a[i - 1] = 0; r = ai; }
            else a[i - 1] = div_2by1(r, ai, dn, inv, r);
        }
        return r;
    } else {
        uint64_t prev = a[n - 1];
        r = prev >> (64 - s);
        for (size_t i = n - 1; i > 0; --i) {
            uint64_t cur = a[i - 1];
            uint64_t u0 = (prev << s) | (cur >> (64 - s));
            a[i] = div_2by1(r, u0, dn, inv, r);
            prev = cur;
        }
        a[0] = div_2by1(r, prev << s, dn, inv, r);
        return r >> s;
    }
}

struct DecPow10Entry {
    BigInt val;
    std::vector<uint64_t> b_norm;
    std::vector<uint64_t> inv;
    size_t zero_limbs = 0; // trailing zero limbs in b_norm (30% of limbs for 10^D!)
    unsigned shift = 0;
    bool has_inv = false;
    uint32_t uses = 0;
};

static void tdiv_qr_dec_pow10(const BigInt& a, DecPow10Entry& d, BigInt& q, BigInt& r) {
    size_t na = a.size();
    size_t nb = d.val.size();
    if (nb < 96 || na < nb || (na - nb) < 16) {
        BigInt::tdiv_qr(a, d.val, q, r);
        return;
    }
    ++d.uses;
    // Build & cache Barrett reciprocal for all reused levels (and large levels on 2nd call)
    if (!d.has_inv && (d.uses >= 2 || nb <= 1200)) {
        d.shift = static_cast<unsigned>(std::countl_zero(d.val.data()[nb - 1]));
        d.b_norm.resize(nb);
        if (d.shift == 0) std::memcpy(d.b_norm.data(), d.val.data(), nb * sizeof(uint64_t));
        else mpn_lshift(d.b_norm.data(), d.val.data(), nb, d.shift);
        size_t zl = 0;
        while (zl < nb && d.b_norm[zl] == 0) ++zl;
        d.zero_limbs = zl;
        d.inv.resize(nb);
        mpn_invert_appr(d.inv.data(), d.b_norm.data(), nb);
        d.has_inv = true;
    }
    ScratchMark mark;
    unsigned s = d.has_inv ? d.shift : static_cast<unsigned>(std::countl_zero(d.val.data()[nb - 1]));
    size_t una = na;
    uint64_t* u = bigint_scratch().alloc(na + 1);
    const uint64_t* bn = d.has_inv ? d.b_norm.data() : d.val.data();
    if (s == 0) {
        std::memcpy(u, a.data(), na * sizeof(uint64_t));
    } else {
        if (!d.has_inv) {
            uint64_t* bbuf = bigint_scratch().alloc(nb);
            mpn_lshift(bbuf, d.val.data(), nb, s);
            bn = bbuf;
        }
        uint64_t hi = mpn_lshift(u, a.data(), na, s);
        if (hi) u[una++] = hi;
    }
    size_t q_total = una - nb + 1;
    uint64_t* qp = q.alloc_uninit(q_total);
    if (!d.has_inv) {
        // 1-use root on cold call: delegate directly to unified Burnikel-Ziegler kernel!
        mpn_divrem_bz_norm(qp, u, una, bn, nb);
    } else {
        // Reused level: delegate directly to unified Barrett block-division kernel with zero-limb skip!
        mpn_divrem_barrett_blocks(qp, u, una, bn, d.inv.data(), nb, d.zero_limbs);
    }
    q.set_size_and_normalize(q_total, false);

    uint64_t* rp = r.alloc_uninit(nb);
    if (s == 0) std::memcpy(rp, u, nb * sizeof(uint64_t));
    else mpn_rshift(rp, u, nb, s);
    r.set_size_and_normalize(nb, false);
}

// Subquadratic base-conversion helper for to_string
static void to_string_dc(const BigInt& x, std::vector<DecPow10Entry>* dec_pows,
                         const std::vector<BigInt>* gen_pows, size_t level,
                         unsigned dpl, int radix, const char* digs,
                         uint64_t dn, uint64_t inv, unsigned s_shift,
                         std::string& out, bool pad_zeros, size_t expected_digits) {
    if (x.size() <= 16 || level == 0) {
        ScratchMark mark;
        size_t n = x.size();
        if (n == 0) {
            if (pad_zeros) out.append(expected_digits, '0');
            else out.push_back('0');
            return;
        }
        uint64_t* tmp = bigint_scratch().alloc(n);
        uint64_t* chunks = bigint_scratch().alloc(n * 2 + 4);
        std::memcpy(tmp, x.data(), n * sizeof(uint64_t));
        size_t total_chunks = 0;
        while (n > 0) {
            chunks[total_chunks++] = mpn_divrem_1_preinv(tmp, n, dn, inv, s_shift);
            n = mpn_norm(tmp, n);
        }
        char buf[64];
        if (pad_zeros) {
            size_t top_idx = total_chunks - 1;
            size_t lower_digits = top_idx * dpl;
            size_t rem_digits = (expected_digits > lower_digits) ? (expected_digits - lower_digits) : dpl;
            if (rem_digits > dpl) {
                out.append(rem_digits - dpl, '0');
                rem_digits = dpl;
            }
            format_u64_radix_padded(chunks[top_idx], radix, digs, buf, static_cast<unsigned>(rem_digits));
            out.append(buf, rem_digits);
            for (size_t i = top_idx; i > 0; --i) {
                format_u64_radix_padded(chunks[i - 1], radix, digs, buf, dpl);
                out.append(buf, dpl);
            }
        } else {
            uint64_t top = chunks[total_chunks - 1];
            int len = 0;
            do {
                buf[len++] = digs[top % static_cast<uint64_t>(radix)];
                top /= static_cast<uint64_t>(radix);
            } while (top > 0);
            for (int i = len - 1; i >= 0; --i) out.push_back(buf[i]);
            for (size_t i = total_chunks - 1; i > 0; --i) {
                format_u64_radix_padded(chunks[i - 1], radix, digs, buf, dpl);
                out.append(buf, dpl);
            }
        }
        return;
    }

    size_t low_digits = static_cast<size_t>(dpl) << (level - 1);
    const BigInt& dv = (radix == 10) ? (*dec_pows)[level - 1].val : (*gen_pows)[level - 1];
    if (BigInt::cmp_abs(x, dv) < 0) {
        if (pad_zeros && expected_digits > low_digits) {
            out.append(expected_digits - low_digits, '0');
        }
        to_string_dc(x, dec_pows, gen_pows, level - 1, dpl, radix, digs, dn, inv, s_shift, out, pad_zeros, low_digits);
        return;
    }
    BigInt q, r;
    if (radix == 10) tdiv_qr_dec_pow10(x, (*dec_pows)[level - 1], q, r);
    else BigInt::tdiv_qr(x, dv, q, r);
    to_string_dc(q, dec_pows, gen_pows, level - 1, dpl, radix, digs, dn, inv, s_shift, out, pad_zeros,
                 pad_zeros ? (expected_digits - low_digits) : 0);
    to_string_dc(r, dec_pows, gen_pows, level - 1, dpl, radix, digs, dn, inv, s_shift, out, true, low_digits);
}

} // namespace

// ============================================================================
// Section 12: Big-Endian Byte Import / Export & Base Conversion
// ============================================================================

BigInt BigInt::from_be_bytes(const uint8_t* data, size_t len) {
    while (len > 0 && *data == 0) { ++data; --len; }
    if (len == 0) return BigInt();
    size_t nlimbs = (len + 7) >> 3;
    BigInt res;
    uint64_t* rp = res.alloc_uninit(nlimbs);
    std::memset(rp, 0, nlimbs * sizeof(uint64_t));
    for (size_t i = 0; i < len; ++i) {
        size_t pos = len - 1 - i;
        rp[pos >> 3] |= static_cast<uint64_t>(data[i]) << ((pos & 7) * 8);
    }
    res.set_size_and_normalize(nlimbs, false);
    return res;
}

bool BigInt::to_be_bytes(BigIntView a, uint8_t* out, size_t len) noexcept {
    if (a.neg) return false;
    size_t bits = a.bit_length_abs();
    if (len < (std::numeric_limits<size_t>::max() >> 3) && bits > len * 8) return false;
    if (len > 0) std::memset(out, 0, len);
    if (a.is_zero()) return true;
    size_t nbytes = (bits + 7) >> 3;
    if (nbytes > len) return false;
    for (size_t i = 0; i < nbytes; ++i) {
        uint8_t byte = static_cast<uint8_t>((a.limbs[i >> 3] >> ((i & 7) * 8)) & 0xFFU);
        out[len - 1 - i] = byte;
    }
    return true;
}

std::string BigInt::to_string(BigIntView a, int radix) {
    if (radix < -36 || (radix > -2 && radix < 2) || radix > 36) {
        throw std::invalid_argument("BigInt::to_string: radix must be in [2, 36] or [-36, -2]");
    }
    bool upper = false;
    if (radix < 0) { upper = true; radix = -radix; }
    if (a.is_zero()) return "0";
    const char* digs = upper ? "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                             : "0123456789abcdefghijklmnopqrstuvwxyz";

    RadixInfo ri = get_radix_info(radix);

    // Fast O(n) path for power-of-2 radices (2, 4, 8, 16, 32)
    if (ri.bits_per_digit > 0) {
        unsigned bpd = ri.bits_per_digit;
        size_t bits = a.bit_length_abs();
        size_t ndigits = (bits + bpd - 1) / bpd;
        std::string out;
        out.resize(ndigits + (a.neg ? 1 : 0));
        char* p = out.data();
        if (a.neg) *p++ = '-';

        if (bpd == 4) {
            // Ultra-fast hex extraction
            size_t pos = ndigits;
            for (size_t i = 0; i < a.len; ++i) {
                uint64_t w = a.limbs[i];
                size_t cnt = (i + 1 < a.len) ? 16 : pos;
                for (size_t k = 0; k < cnt; ++k) {
                    p[--pos] = digs[w & 0xFULL];
                    w >>= 4;
                }
            }
            return out;
        }
        uint64_t mask = (1ULL << bpd) - 1ULL;
        for (size_t d = 0; d < ndigits; ++d) {
            size_t bitpos = (ndigits - 1 - d) * bpd;
            size_t wi = bitpos >> 6;
            unsigned bi = static_cast<unsigned>(bitpos & 63);
            uint64_t val = a.limbs[wi] >> bi;
            if (bi + bpd > 64 && wi + 1 < a.len) {
                val |= a.limbs[wi + 1] << (64 - bi);
            }
            p[d] = digs[val & mask];
        }
        return out;
    }

    // Single-limb fast path
    if (a.len == 1) {
        char buf[66];
        int len = 0;
        uint64_t v = a.limbs[0];
        if (radix == 10) {
            while (v >= 100) {
                uint64_t q = v / 100;
                unsigned rem = static_cast<unsigned>(v - q * 100);
                v = q;
                buf[len++] = DEC_PAIRS[2 * rem + 1];
                buf[len++] = DEC_PAIRS[2 * rem];
            }
            if (v >= 10) {
                buf[len++] = DEC_PAIRS[2 * v + 1];
                buf[len++] = DEC_PAIRS[2 * v];
            } else {
                buf[len++] = static_cast<char>('0' + v);
            }
        } else {
            while (v > 0) {
                uint64_t q = v / static_cast<uint64_t>(radix);
                buf[len++] = digs[v - q * static_cast<uint64_t>(radix)];
                v = q;
            }
        }
        std::string out;
        out.reserve(static_cast<size_t>(len) + (a.neg ? 1 : 0));
        if (a.neg) out.push_back('-');
        for (int i = len - 1; i >= 0; --i) out.push_back(buf[i]);
        return out;
    }

    // Small/medium basecase (<= 32 limbs)
    unsigned s_shift = static_cast<unsigned>(std::countl_zero(ri.big_base));
    uint64_t dn = ri.big_base << s_shift;
    uint64_t inv = invert_limb(dn);
    if (a.len <= 32) {
        ScratchMark mark;
        uint64_t* tmp = bigint_scratch().alloc(a.len);
        uint64_t* chunks = bigint_scratch().alloc(a.len * 2 + 4);
        std::memcpy(tmp, a.limbs, a.len * sizeof(uint64_t));
        size_t n = a.len;
        size_t total_chunks = 0;
        while (n > 0) {
            chunks[total_chunks++] = mpn_divrem_1_preinv(tmp, n, dn, inv, s_shift);
            n = mpn_norm(tmp, n);
        }
        std::string out;
        out.reserve(total_chunks * ri.digits_per_limb + 2);
        if (a.neg) out.push_back('-');
        char buf[64];
        uint64_t top = chunks[total_chunks - 1];
        int len = 0;
        do {
            buf[len++] = digs[top % static_cast<uint64_t>(radix)];
            top /= static_cast<uint64_t>(radix);
        } while (top > 0);
        for (int i = len - 1; i >= 0; --i) out.push_back(buf[i]);
        for (size_t i = total_chunks - 1; i > 0; --i) {
            format_u64_radix_padded(chunks[i - 1], radix, digs, buf, ri.digits_per_limb);
            out.append(buf, ri.digits_per_limb);
        }
        return out;
    }

    // Large numbers: subquadratic Divide-and-Conquer base conversion
    // For radix 10: cache pow10[k] = (10^19)^(2^k) + Barrett reciprocal (t == 2 ALWAYS!)
    static thread_local std::vector<DecPow10Entry> dec_pow10;
    std::vector<BigInt> local_pows;
    size_t start_level = 1;
    if (radix == 10) {
        if (dec_pow10.empty()) {
            DecPow10Entry e;
            e.val = BigInt(ri.big_base); // 10^19
            dec_pow10.push_back(std::move(e));
        }
        // Only build up to largest k such that pow10[k] <= a (never build unused k+1!)
        while (2 * dec_pow10.back().val.size() <= a.len + 1) {
            DecPow10Entry e;
            e.val = sqr(dec_pow10.back().val);
            dec_pow10.push_back(std::move(e));
        }
        while (start_level < dec_pow10.size() && dec_pow10[start_level - 1].val.size() <= a.len) ++start_level;
    } else {
        local_pows.emplace_back(ri.big_base);
        while (2 * local_pows.back().size() <= a.len + 1) {
            local_pows.push_back(sqr(local_pows.back()));
        }
        while (start_level < local_pows.size() && local_pows[start_level - 1].size() <= a.len) ++start_level;
    }

    std::string out;
    size_t est = static_cast<size_t>(static_cast<double>(a.bit_length_abs()) * (std::log(2.0) / std::log(static_cast<double>(radix)))) + 4;
    out.reserve(est);
    if (a.neg) out.push_back('-');
    BigInt abs_a(a.abs_view());
    to_string_dc(abs_a, radix == 10 ? &dec_pow10 : nullptr, radix == 10 ? nullptr : &local_pows,
                 start_level, ri.digits_per_limb, radix, digs, dn, inv, s_shift, out, false, 0);
    return out;
}

static inline int parse_digit(char c, int radix) noexcept {
    int d = -1;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
    else if (c >= 'A' && c <= 'Z') d = c - 'A' + 10;
    return (d >= 0 && d < radix) ? d : -1;
}

bool BigInt::from_string_unsigned(std::string_view s, int radix, BigInt& out) {
    if (s.empty() || radix < 2 || radix > 36) return false;
    // Validate & strip leading zeros
    size_t first_nz = 0;
    while (first_nz < s.size() && s[first_nz] == '0') ++first_nz;
    if (first_nz == s.size()) {
        out.set_zero();
        return true;
    }
    s.remove_prefix(first_nz);

    RadixInfo ri = get_radix_info(radix);

    // Fast O(n) path for power-of-2 radices (2, 4, 8, 16, 32)
    if (ri.bits_per_digit > 0) {
        unsigned bpd = ri.bits_per_digit;
        size_t total_bits = s.size() * bpd;
        size_t nlimbs = (total_bits + 63) >> 6;
        BigInt res;
        uint64_t* rp = res.alloc_uninit(nlimbs);
        std::memset(rp, 0, nlimbs * sizeof(uint64_t));

        if (bpd == 4) {
            size_t len = s.size();
            for (size_t i = 0; i < len; ++i) {
                int d = parse_digit(s[len - 1 - i], 16);
                if (d < 0) return false;
                rp[i >> 4] |= static_cast<uint64_t>(d) << ((i & 15) * 4);
            }
        } else {
            size_t len = s.size();
            for (size_t i = 0; i < len; ++i) {
                int d = parse_digit(s[len - 1 - i], radix);
                if (d < 0) return false;
                size_t bitpos = i * bpd;
                size_t wi = bitpos >> 6;
                unsigned bi = static_cast<unsigned>(bitpos & 63);
                rp[wi] |= static_cast<uint64_t>(d) << bi;
                if (bi + bpd > 64) {
                    rp[wi + 1] |= static_cast<uint64_t>(d) >> (64 - bi);
                }
            }
        }
        res.set_size_and_normalize(nlimbs, false);
        out = std::move(res);
        return true;
    }

    // Fast chunked path for small strings
    unsigned dpl = ri.digits_per_limb;
    if (s.size() <= dpl) {
        uint64_t v = 0;
        for (char c : s) {
            int d = parse_digit(c, radix);
            if (d < 0) return false;
            v = v * static_cast<uint64_t>(radix) + static_cast<uint64_t>(d);
        }
        out.set_ui(v);
        return true;
    }

    // Parse into chunks of size dpl (aligned to the right so every chunk except top has exact width dpl)
    size_t n = s.size();
    size_t num_chunks = (n + dpl - 1) / dpl;
    std::vector<uint64_t> chunks(num_chunks);
    size_t top_len = n - (num_chunks - 1) * dpl;
    size_t pos = 0;
    for (size_t ci = 0; ci < num_chunks; ++ci) {
        size_t w = (ci == 0) ? top_len : static_cast<size_t>(dpl);
        uint64_t v = 0;
        for (size_t k = 0; k < w; ++k) {
            int d = parse_digit(s[pos++], radix);
            if (d < 0) return false;
            v = v * static_cast<uint64_t>(radix) + static_cast<uint64_t>(d);
        }
        chunks[num_chunks - 1 - ci] = v; // little-endian chunk order!
    }

    // Small/medium: simple Horner accumulation in uint64_t chunks
    if (num_chunks <= 32) {
        BigInt acc(chunks.back());
        for (size_t i = num_chunks - 1; i > 0; --i) {
            acc = mul_ui(acc, ri.big_base);
            if (chunks[i - 1] != 0) acc = add_ui(acc, chunks[i - 1]);
        }
        out = std::move(acc);
        return true;
    }

    // Large: subquadratic Divide-and-Conquer bottom-up binary tree!
    std::vector<BigInt> level;
    level.reserve(num_chunks);
    for (uint64_t c : chunks) level.emplace_back(c);

    BigInt base_pow(ri.big_base);
    while (level.size() > 1) {
        size_t pairs = level.size() >> 1;
        bool has_odd = (level.size() & 1) != 0;
        std::vector<BigInt> next;
        next.reserve(pairs + (has_odd ? 1 : 0));
        for (size_t i = 0; i < pairs; ++i) {
            BigInt hi = mul(level[2 * i + 1], base_pow);
            next.push_back(add(level[2 * i], hi));
        }
        if (has_odd) next.push_back(std::move(level.back()));
        level = std::move(next);
        if (level.size() > 1) base_pow = sqr(base_pow);
    }
    out = std::move(level[0]);
    return true;
}


} // namespace guile
