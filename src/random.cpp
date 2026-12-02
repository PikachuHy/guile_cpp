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
        auto* rs = heap_.alloc<RandomStateObj>();
        uint64_t h = scm_ihash(a[0], UINT64_MAX);
        seed_rstate(rs, h);
        return SCM::from_obj(rs);
    });
    define_proc("copy-random-state", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        auto* src = get_rstate(a, nargs, 0, "copy-random-state");
        auto* dst = heap_.alloc<RandomStateObj>();
        for (int i = 0; i < 4; ++i) dst->s[i] = src->s[i];
        dst->has_normal = src->has_normal;
        dst->cached_normal = src->cached_normal;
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
        auto* rs = heap_.alloc<RandomStateObj>();
        // Exact round-trip for 4-element uint64 list produced by random-state->datum
        if (scm_ilength(a[0]) == 4) {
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
            if (ok && (vals[0] | vals[1] | vals[2] | vals[3]) != 0) {
                for (int i = 0; i < 4; ++i) rs->s[i] = vals[i];
                rs->has_normal = false;
                return SCM::from_obj(rs);
            }
        }
        seed_rstate(rs, scm_ihash(a[0], UINT64_MAX));
        return SCM::from_obj(rs);
    });
    define_proc("random-state->datum", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_random_state(a[0])) wrong_type_arg("random-state->datum", 1, a[0], "random-state");
        auto* rs = as_obj<RandomStateObj>(a[0]);
        return list4(make_uinteger(rs->s[0]), make_uinteger(rs->s[1]), make_uinteger(rs->s[2]), make_uinteger(rs->s[3]));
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
            if (n <= 0.0) out_of_range("random", a[0]);
            return make_real(rstate_uniform(rs) * n);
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
        if (is_vector(a[0])) {
            auto* v = as_obj<VectorObj>(a[0]);
            for (SCM& e : v->elts) {
                e = make_real(rstate_normal(rs));
                heap_.write_barrier(v, e);
            }
            return SCM_UNSPECIFIED;
        }
        if (is_uniform_vector(a[0])) {
            auto* uv = as_obj<UniformVectorObj>(a[0]);
            if (uv->utype == UniformType::F64) {
                double* p = reinterpret_cast<double*>(uv->bytes.data());
                for (size_t i = 0; i < uv->length; ++i) p[i] = rstate_normal(rs);
                return SCM_UNSPECIFIED;
            }
            if (uv->utype == UniformType::F32) {
                float* p = reinterpret_cast<float*>(uv->bytes.data());
                for (size_t i = 0; i < uv->length; ++i) p[i] = static_cast<float>(rstate_normal(rs));
                return SCM_UNSPECIFIED;
            }
            wrong_type_arg("random:normal-vector!", 1, a[0], "f32/f64 vector");
        }
        if (is_array(a[0])) {
            auto* ar = as_obj<ArrayObj>(a[0]);
            if (ar->dims.size() != 1) wrong_type_arg("random:normal-vector!", 1, a[0], "rank-1 array");
            int64_t lo = ar->dims[0].lbnd, hi = ar->dims[0].ubnd, inc = ar->dims[0].inc;
            if (is_vector(ar->base_vec)) {
                auto* v = as_obj<VectorObj>(ar->base_vec);
                for (int64_t i = lo; i <= hi; ++i) {
                    size_t idx = static_cast<size_t>(ar->base_offset + (i - lo) * inc);
                    v->elts[idx] = make_real(rstate_normal(rs));
                    heap_.write_barrier(v, v->elts[idx]);
                }
                return SCM_UNSPECIFIED;
            }
            if (is_uniform_vector(ar->base_vec)) {
                auto* uv = as_obj<UniformVectorObj>(ar->base_vec);
                if (uv->utype == UniformType::F64) {
                    double* p = reinterpret_cast<double*>(uv->bytes.data());
                    for (int64_t i = lo; i <= hi; ++i) {
                        size_t idx = static_cast<size_t>(ar->base_offset + (i - lo) * inc);
                        p[idx] = rstate_normal(rs);
                    }
                    return SCM_UNSPECIFIED;
                }
                if (uv->utype == UniformType::F32) {
                    float* p = reinterpret_cast<float*>(uv->bytes.data());
                    for (int64_t i = lo; i <= hi; ++i) {
                        size_t idx = static_cast<size_t>(ar->base_offset + (i - lo) * inc);
                        p[idx] = static_cast<float>(rstate_normal(rs));
                    }
                    return SCM_UNSPECIFIED;
                }
            }
        }
        wrong_type_arg("random:normal-vector!", 1, a[0], "vector");
    });
}

} // namespace guile
