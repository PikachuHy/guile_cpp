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
#include <cstring>
#include <random>

namespace guile {

namespace {

inline uint64_t rotl(uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }

uint64_t rstate_next_u64(RandomStateObj* st) {
    uint64_t result = rotl(st->s[1] * 5, 7) * 9;
    uint64_t t = st->s[1] << 17;
    st->s[2] ^= st->s[0];
    st->s[3] ^= st->s[1];
    st->s[1] ^= st->s[2];
    st->s[0] ^= st->s[3];
    st->s[2] ^= t;
    st->s[3] = rotl(st->s[3], 45);
    return result;
}

double rstate_uniform(RandomStateObj* st) {
    return (rstate_next_u64(st) >> 11) * (1.0 / 9007199254740992.0);
}

double rstate_normal(RandomStateObj* st) {
    if (st->has_normal) {
        st->has_normal = false;
        return st->cached_normal;
    }
    double u1, u2, s;
    do {
        u1 = 2.0 * rstate_uniform(st) - 1.0;
        u2 = 2.0 * rstate_uniform(st) - 1.0;
        s = u1 * u1 + u2 * u2;
    } while (s >= 1.0 || s == 0.0);
    double m = std::sqrt(-2.0 * std::log(s) / s);
    st->cached_normal = u2 * m;
    st->has_normal = true;
    return u1 * m;
}

void seed_rstate(RandomStateObj* st, uint64_t seed) {
    // SplitMix64 seeding
    for (int i = 0; i < 4; ++i) {
        uint64_t z = (seed += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        st->s[i] = z ^ (z >> 31);
    }
    st->has_normal = false;
}

RandomStateObj* get_rstate(const SCM* a, size_t nargs, size_t idx, const char* subr) {
    SCM rs = (nargs > idx && !a[idx].is_undefined()) ? a[idx] : as_obj<VariableObj>(vm().random_state_var)->value;
    if (!is_random_state(rs)) vm().wrong_type_arg(subr, static_cast<int>(idx + 1), rs, "random-state");
    return as_obj<RandomStateObj>(rs);
}

} // namespace

void VM::init_random() {
    auto* def_rs = heap_.alloc<RandomStateObj>();
    seed_rstate(def_rs, 0x123456789abcdef0ULL);
    random_state_var = define("*random-state*", SCM::from_obj(def_rs));

    define_proc("random-state?", 1, 0, false, [](const SCM* a, size_t) -> SCM { return SCM::from_bool(is_random_state(a[0])); });
    define_proc("seed->random-state", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        uint64_t h = scm_ihash(a[0], UINT64_MAX);
        auto* rs = heap_.alloc<RandomStateObj>();
        seed_rstate(rs, h);
        return SCM::from_obj(rs);
    });
    define_proc("copy-random-state", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        auto* src = get_rstate(a, nargs, 0, "copy-random-state");
        uint64_t s0 = src->s[0], s1 = src->s[1], s2 = src->s[2], s3 = src->s[3];
        bool has_norm = src->has_normal;
        double cached_norm = src->cached_normal;
        auto* dst = heap_.alloc<RandomStateObj>();
        dst->s[0] = s0; dst->s[1] = s1; dst->s[2] = s2; dst->s[3] = s3;
        dst->has_normal = has_norm;
        dst->cached_normal = cached_norm;
        return SCM::from_obj(dst);
    });
    define_proc("random-state-from-platform", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        std::random_device rd;
        uint64_t seed = (static_cast<uint64_t>(rd()) << 32) ^ rd();
        auto* rs = heap_.alloc<RandomStateObj>();
        seed_rstate(rs, seed);
        return SCM::from_obj(rs);
    });
    define_proc("datum->random-state", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        // Exact round-trip for 4-element (legacy) or 6-element (with Box-Muller cache) list
        int64_t dlen = scm_ilength(a[0]);
        if (dlen == 4 || dlen == 6) {
            uint64_t vals[4];
            bool ok = true;
            SCM p = a[0];
            for (int i = 0; i < 4; ++i, p = cdr(p)) {
                SCM e = car(p);
                if (!is_exact_integer(e)) { ok = false; break; }
                if (e.is_fixnum()) {
                    int64_t v = e.to_fixnum();
                    if (v < 0) { ok = false; break; }
                    vals[i] = static_cast<uint64_t>(v);
                } else {
                    const BigInt& b = as_obj<BignumObj>(e)->val;
                    if (b.is_neg() || b.bit_length_abs() > 64) { ok = false; break; }
                    vals[i] = b.low_u64();
                }
            }
            bool has_norm = false;
            double cached_norm = 0.0;
            if (ok && dlen == 6) {
                SCM h_flag = car(p);
                SCM c_val = car(cdr(p));
                if (!h_flag.is_bool()) {
                    ok = false;
                } else {
                    has_norm = h_flag.is_true();
                    if (is_real_obj(c_val)) {
                        cached_norm = as_obj<RealObj>(c_val)->val;
                        if (!std::isfinite(cached_norm)) ok = false;
                    } else if (c_val.is_fixnum()) {
                        cached_norm = static_cast<double>(c_val.to_fixnum());
                    } else {
                        ok = false;
                    }
                }
            }
            if (ok && (vals[0] | vals[1] | vals[2] | vals[3]) != 0) {
                auto* rs = heap_.alloc<RandomStateObj>();
                for (int i = 0; i < 4; ++i) rs->s[i] = vals[i];
                rs->has_normal = has_norm;
                rs->cached_normal = has_norm ? cached_norm : 0.0;
                return SCM::from_obj(rs);
            }
        }
        uint64_t h = scm_ihash(a[0], UINT64_MAX);
        auto* rs = heap_.alloc<RandomStateObj>();
        seed_rstate(rs, h);
        return SCM::from_obj(rs);
    });
    define_proc("random-state->datum", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_random_state(a[0])) wrong_type_arg("random-state->datum", 1, a[0], "random-state");
        auto* rs = as_obj<RandomStateObj>(a[0]);
        uint64_t s0 = rs->s[0], s1 = rs->s[1], s2 = rs->s[2], s3 = rs->s[3];
        bool has_norm = rs->has_normal;
        double cached_norm = has_norm ? rs->cached_normal : 0.0;
        HandleScope hs(heap_);
        Handle h0 = hs.create(make_uinteger(s0));
        Handle h1 = hs.create(make_uinteger(s1));
        Handle h2 = hs.create(make_uinteger(s2));
        Handle h3 = hs.create(make_uinteger(s3));
        Handle h4 = hs.create(SCM::from_bool(has_norm));
        Handle h5 = hs.create(make_real(cached_norm));
        Handle htail = hs.create(list2(h4, h5));
        Handle h34 = hs.create(cons(h3, htail));
        Handle h23 = hs.create(cons(h2, h34));
        Handle h12 = hs.create(cons(h1, h23));
        return cons(h0, h12);
    });

    define_proc("random", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        auto* rs = get_rstate(a, nargs, 1, "random");
        if (is_exact_integer(a[0])) {
            if (a[0].is_fixnum()) {
                int64_t n = a[0].to_fixnum();
                if (n <= 0) out_of_range("random", a[0]);
                uint64_t un = static_cast<uint64_t>(n);
                uint64_t threshold = (0ULL - un) % un;
                uint64_t r;
                do { r = rstate_next_u64(rs); } while (r < threshold);
                return make_uinteger(r % un);
            }
            uint64_t scratch = 0;
            BigIntView zn = scm_to_bigint_view(a[0], scratch, "random", 1);
            if (zn.sgn() <= 0) out_of_range("random", a[0]);
            size_t bits = zn.bit_length_abs();
            size_t nlimbs = (bits + 63) >> 6;
            unsigned top_bits = static_cast<unsigned>(bits & 63);
            uint64_t top_mask = top_bits ? ((1ULL << top_bits) - 1ULL) : ~0ULL;
            BigInt zr;
            for (;;) {
                uint64_t* rp = zr.alloc_uninit(nlimbs);
                for (size_t i = 0; i < nlimbs; ++i) rp[i] = rstate_next_u64(rs);
                rp[nlimbs - 1] &= top_mask;
                zr.set_size_and_normalize(nlimbs, false);
                if (BigInt::cmp(zr, zn) < 0) return scm_from_bigint(std::move(zr));
            }
        }
        if (is_real_obj(a[0])) {
            double n = as_obj<RealObj>(a[0])->val;
            if (!std::isfinite(n) || n <= 0.0) out_of_range("random", a[0]);
            double r = rstate_uniform(rs) * n;
            // For subnormal n, (1 - 2^-53) * n can round up to n; clamp strictly below n!
            if (r >= n) r = std::nextafter(n, 0.0);
            return make_real(r);
        }
        wrong_type_arg("random", 1, a[0], "positive real");
    });

    define_proc("random:uniform", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        return make_real(rstate_uniform(get_rstate(a, nargs, 0, "random:uniform")));
    });
    define_proc("random:normal", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        return make_real(rstate_normal(get_rstate(a, nargs, 0, "random:normal")));
    });
    define_proc("random:exp", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        double u = rstate_uniform(get_rstate(a, nargs, 0, "random:exp"));
        return make_real(-std::log(1.0 - u));
    });
    define_proc("random:normal-vector!", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        auto* rs = get_rstate(a, nargs, 1, "random:normal-vector!");
        HandleScope hs(heap_);
        Handle h_rs = hs.create(SCM::from_obj(rs));
        Handle h_dst = hs.create(a[0]);
        if (is_vector(a[0])) {
            size_t len = as_obj<VectorObj>(a[0])->elts.size();
            for (size_t i = 0; i < len; ++i) {
                SCM rv = make_real(rstate_normal(as_obj<RandomStateObj>(h_rs.get())));
                auto* v = as_obj<VectorObj>(h_dst.get());
                v->elts.set(heap_, v, i, rv);
            }
            return SCM_UNSPECIFIED;
        }
        if (is_uniform_vector(a[0])) {
            auto* uv = as_obj<UniformVectorObj>(a[0]);
            if (uv->utype == UniformType::F64) {
                for (size_t i = 0; i < uv->length; ++i) {
                    double val = rstate_normal(rs);
                    std::memcpy(uv->bytes.data() + i * sizeof(double), &val, sizeof(double));
                }
                return SCM_UNSPECIFIED;
            }
            if (uv->utype == UniformType::F32) {
                for (size_t i = 0; i < uv->length; ++i) {
                    float val = static_cast<float>(rstate_normal(rs));
                    std::memcpy(uv->bytes.data() + i * sizeof(float), &val, sizeof(float));
                }
                return SCM_UNSPECIFIED;
            }
            wrong_type_arg("random:normal-vector!", 1, a[0], "f32/f64 vector");
        }
        if (is_array(a[0])) {
            auto* ar = as_obj<ArrayObj>(a[0]);
            if (ar->enclosed) wrong_type_arg("random:normal-vector!", 1, a[0], "non-enclosed array");
            if (ar->dims.size() != 1) wrong_type_arg("random:normal-vector!", 1, a[0], "rank-1 array");
            int64_t lo = ar->dims[0].lbnd, hi = ar->dims[0].ubnd, inc = ar->dims[0].inc;
            int64_t base_off = ar->base_offset;
            Handle h_base = hs.create(ar->base_vec);
            bool base_ok = is_vector(h_base.get());
            if (!base_ok && is_uniform_vector(h_base.get())) {
                auto ut = as_obj<UniformVectorObj>(h_base.get())->utype;
                base_ok = (ut == UniformType::F64 || ut == UniformType::F32);
            }
            if (!base_ok) wrong_type_arg("random:normal-vector!", 1, a[0], "vector");
            __int128 cnt = static_cast<__int128>(hi) - static_cast<__int128>(lo) + 1;
            if (cnt <= 0) return SCM_UNSPECIFIED;
            if (cnt > (1LL << 26)) out_of_range("random:normal-vector!", a[0]);
            auto check_idx = [&](__int128 pos, size_t len) -> size_t {
                if (pos < 0 || pos >= static_cast<__int128>(len)) out_of_range("random:normal-vector!", h_dst.get());
                return static_cast<size_t>(pos);
            };
            if (is_vector(h_base.get())) {
                for (__int128 off = 0; off < cnt; ++off) {
                    __int128 pos = static_cast<__int128>(base_off) + off * static_cast<__int128>(inc);
                    auto* v = as_obj<VectorObj>(h_base.get());
                    size_t idx = check_idx(pos, v->elts.size());
                    SCM rv = make_real(rstate_normal(as_obj<RandomStateObj>(h_rs.get())));
                    v = as_obj<VectorObj>(h_base.get());
                    v->elts.set(heap_, v, idx, rv);
                }
                return SCM_UNSPECIFIED;
            }
            if (is_uniform_vector(h_base.get())) {
                auto* uv = as_obj<UniformVectorObj>(h_base.get());
                if (uv->utype == UniformType::F64) {
                    for (__int128 off = 0; off < cnt; ++off) {
                        __int128 pos = static_cast<__int128>(base_off) + off * static_cast<__int128>(inc);
                        size_t idx = check_idx(pos, uv->length);
                        double val = rstate_normal(rs);
                        std::memcpy(uv->bytes.data() + idx * sizeof(double), &val, sizeof(double));
                    }
                    return SCM_UNSPECIFIED;
                }
                if (uv->utype == UniformType::F32) {
                    for (__int128 off = 0; off < cnt; ++off) {
                        __int128 pos = static_cast<__int128>(base_off) + off * static_cast<__int128>(inc);
                        size_t idx = check_idx(pos, uv->length);
                        float val = static_cast<float>(rstate_normal(rs));
                        std::memcpy(uv->bytes.data() + idx * sizeof(float), &val, sizeof(float));
                    }
                    return SCM_UNSPECIFIED;
                }
            }
        }
        wrong_type_arg("random:normal-vector!", 1, a[0], "vector");
    });

    auto fill_sphere = [this](const SCM* a, size_t nargs, const char* subr, bool solid) -> SCM {
        auto* rs = get_rstate(a, nargs, 1, subr);
        HandleScope hs(heap_);
        Handle h_rs = hs.create(SCM::from_obj(rs));
        Handle h_dst = hs.create(a[0]);
        Handle h_base = hs.create(a[0]);
        int64_t base_off = 0, inc = 1;
        size_t cnt = 0;
        if (is_vector(a[0])) {
            cnt = as_obj<VectorObj>(a[0])->elts.size();
        } else if (is_uniform_vector(a[0])) {
            auto* uv = as_obj<UniformVectorObj>(a[0]);
            if (uv->utype != UniformType::F64 && uv->utype != UniformType::F32) {
                wrong_type_arg(subr, 1, a[0], "f32/f64 vector");
            }
            cnt = uv->length;
        } else if (is_array(a[0])) {
            auto* ar = as_obj<ArrayObj>(a[0]);
            if (ar->enclosed) wrong_type_arg(subr, 1, a[0], "non-enclosed array");
            if (ar->dims.size() != 1) wrong_type_arg(subr, 1, a[0], "rank-1 array");
            h_base.set(ar->base_vec);
            bool base_ok = is_vector(h_base.get());
            if (!base_ok && is_uniform_vector(h_base.get())) {
                auto ut = as_obj<UniformVectorObj>(h_base.get())->utype;
                base_ok = (ut == UniformType::F64 || ut == UniformType::F32);
            }
            if (!base_ok) wrong_type_arg(subr, 1, a[0], "vector");
            base_off = ar->base_offset;
            inc = ar->dims[0].inc;
            __int128 c128 = static_cast<__int128>(ar->dims[0].ubnd) - static_cast<__int128>(ar->dims[0].lbnd) + 1;
            if (c128 <= 0) return SCM_UNSPECIFIED;
            if (c128 > (1LL << 26)) out_of_range(subr, a[0]);
            cnt = static_cast<size_t>(c128);
        } else {
            wrong_type_arg(subr, 1, a[0], "vector");
        }
        if (cnt == 0) return SCM_UNSPECIFIED;
        std::vector<double> vals(cnt);
        double sum = 0.0;
        auto* rso = as_obj<RandomStateObj>(h_rs.get());
        do {
            sum = 0.0;
            for (size_t i = 0; i < cnt; ++i) {
                double x = rstate_normal(rso);
                vals[i] = x;
                sum += x * x;
            }
            if (solid) {
                // Knuth / Guile 1.8.8: two extra standard normals project uniformly inside the d-ball.
                double z1 = rstate_normal(rso);
                double z2 = rstate_normal(rso);
                sum += z1 * z1 + z2 * z2;
            }
        } while (sum <= 0.0 || !std::isfinite(sum));
        double inv_norm = 1.0 / std::sqrt(sum);
        auto check_idx = [&](__int128 pos, size_t len) -> size_t {
            if (pos < 0 || pos >= static_cast<__int128>(len)) out_of_range(subr, h_dst.get());
            return static_cast<size_t>(pos);
        };
        if (is_vector(h_base.get())) {
            for (size_t i = 0; i < cnt; ++i) {
                __int128 pos = static_cast<__int128>(base_off) + static_cast<__int128>(i) * static_cast<__int128>(inc);
                auto* v = as_obj<VectorObj>(h_base.get());
                size_t idx = check_idx(pos, v->elts.size());
                SCM rv = make_real(vals[i] * inv_norm);
                v = as_obj<VectorObj>(h_base.get());
                v->elts.set(heap_, v, idx, rv);
            }
            return SCM_UNSPECIFIED;
        }
        auto* uv = as_obj<UniformVectorObj>(h_base.get());
        if (uv->utype == UniformType::F64) {
            for (size_t i = 0; i < cnt; ++i) {
                __int128 pos = static_cast<__int128>(base_off) + static_cast<__int128>(i) * static_cast<__int128>(inc);
                size_t idx = check_idx(pos, uv->length);
                double val = vals[i] * inv_norm;
                std::memcpy(uv->bytes.data() + idx * sizeof(double), &val, sizeof(double));
            }
            return SCM_UNSPECIFIED;
        }
        for (size_t i = 0; i < cnt; ++i) {
            __int128 pos = static_cast<__int128>(base_off) + static_cast<__int128>(i) * static_cast<__int128>(inc);
            size_t idx = check_idx(pos, uv->length);
            float val = static_cast<float>(vals[i] * inv_norm);
            std::memcpy(uv->bytes.data() + idx * sizeof(float), &val, sizeof(float));
        }
        return SCM_UNSPECIFIED;
    };
    define_proc("random:hollow-sphere!", 1, 1, false, [fill_sphere](const SCM* a, size_t nargs) -> SCM {
        return fill_sphere(a, nargs, "random:hollow-sphere!", false);
    });
    define_proc("random:solid-sphere!", 1, 1, false, [fill_sphere](const SCM* a, size_t nargs) -> SCM {
        return fill_sphere(a, nargs, "random:solid-sphere!", true);
    });
}

} // namespace guile
