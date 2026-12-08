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
#include <unordered_set>

namespace guile {

static bool real_eqv_bits(double a, double b) {
    if (std::isnan(a) && std::isnan(b)) return true;
    return std::memcmp(&a, &b, sizeof(double)) == 0;
}

static bool scm_eqv_builtin(SCM a, SCM b) {
    if (a == b) return true;
    if (a.is_imp() || b.is_imp()) return false;

    ObjTag ta = a.to_obj()->tag;
    ObjTag tb = b.to_obj()->tag;

    // Keywords with same symbol are eqv? in Guile 1.8.8!
    if (ta == ObjTag::Keyword && tb == ObjTag::Keyword) {
        return as_obj<KeywordObj>(a)->symbol == as_obj<KeywordObj>(b)->symbol;
    }

    // Numbers: same exactness and equal value
    if (is_number(a) && is_number(b)) {
        if (is_exact(a) != is_exact(b)) return false;
        if (ta == ObjTag::Real && tb == ObjTag::Real) {
            return real_eqv_bits(as_obj<RealObj>(a)->val, as_obj<RealObj>(b)->val);
        }
        if (ta == ObjTag::Real && tb == ObjTag::Complex) {
            auto* cb = as_obj<ComplexObj>(b);
            return real_eqv_bits(as_obj<RealObj>(a)->val, cb->real) && cb->imag == 0.0;
        }
        if (ta == ObjTag::Complex && tb == ObjTag::Real) {
            auto* ca = as_obj<ComplexObj>(a);
            return real_eqv_bits(ca->real, as_obj<RealObj>(b)->val) && ca->imag == 0.0;
        }
        if (ta == ObjTag::Complex && tb == ObjTag::Complex) {
            auto* ca = as_obj<ComplexObj>(a);
            auto* cb = as_obj<ComplexObj>(b);
            return real_eqv_bits(ca->real, cb->real) && real_eqv_bits(ca->imag, cb->imag);
        }
        if (ta == ObjTag::Bignum && tb == ObjTag::Bignum) {
            return BigInt::cmp(as_obj<BignumObj>(a)->val, as_obj<BignumObj>(b)->val) == 0;
        }
        if (ta == ObjTag::Fraction && tb == ObjTag::Fraction) {
            auto* fa = as_obj<FractionObj>(a);
            auto* fb = as_obj<FractionObj>(b);
            return scm_eqv_builtin(fa->num, fb->num) && scm_eqv_builtin(fa->den, fb->den);
        }
        return false;
    }

    return false;
}

bool scm_eqv(SCM a, SCM b) {
    if (scm_eqv_builtin(a, b)) return true;
    // GNU Guile decides numeric eqv? strictly via built-in rules before GOOPS generic dispatch.
    if (is_number(a) && is_number(b)) return false;
    auto& v = vm();
    if (is_subr(v.subr_eqv_p)) {
        SCM gf = as_obj<SubrObj>(v.subr_eqv_p)->generic;
        if (gf.is_true()) {
            HandleScope hs(v.heap());
            Handle h_a = hs.create(a);
            Handle h_b = hs.create(b);
            Handle h_gf = hs.create(gf);
            if (goops_generic_has_methods(h_gf.get())) {
                SCM args[2] = {h_a.get(), h_b.get()};
                return goops_apply_generic(h_gf.get(), args, 2).is_true();
            }
        }
    }
    return false;
}

namespace {

struct ScmPairBitsHash {
    size_t operator()(const std::pair<uint64_t, uint64_t>& p) const noexcept {
        uint64_t h = p.first * 0x9e3779b97f4a7c15ULL ^ (p.second + 0x517cc1b727220a95ULL);
        h ^= h >> 33;
        h *= 0xff51afd7ed558ccdULL;
        h ^= h >> 33;
        return static_cast<size_t>(h);
    }
};

static inline bool equal_goops_fallback(SCM a, SCM b) {
    if (is_number(a) && is_number(b)) return false;
    auto& v = vm();
    if (is_subr(v.subr_equal_p)) {
        SCM gf = as_obj<SubrObj>(v.subr_equal_p)->generic;
        if (gf.is_true()) {
            HandleScope hs(v.heap());
            Handle h_a = hs.create(a);
            Handle h_b = hs.create(b);
            Handle h_gf = hs.create(gf);
            if (goops_generic_has_methods(h_gf.get())) {
                SCM args[2] = {h_a.get(), h_b.get()};
                return goops_apply_generic(h_gf.get(), args, 2).is_true();
            }
        }
    }
    return false;
}

static inline bool real_equal_val(double a, double b) noexcept {
    // GNU Guile 1.8.8 (numbers.test): equal? on reals uses numeric IEEE ==
    // so (equal? +nan.0 +nan.0) => #f and (equal? 0.0 -0.0) => #t.
    return a == b;
}

static bool equal_leaf(SCM a, SCM b, int depth, bool allow_callbacks = true) {
    ObjTag ta = a.to_obj()->tag;
    ObjTag tb = b.to_obj()->tag;

    if (is_number(a) && is_number(b)) {
        if (is_exact(a) != is_exact(b)) return false;
        if (ta == ObjTag::Real && tb == ObjTag::Real) {
            return real_equal_val(as_obj<RealObj>(a)->val, as_obj<RealObj>(b)->val);
        }
        if (ta == ObjTag::Real && tb == ObjTag::Complex) {
            auto* cb = as_obj<ComplexObj>(b);
            return real_equal_val(as_obj<RealObj>(a)->val, cb->real) && cb->imag == 0.0;
        }
        if (ta == ObjTag::Complex && tb == ObjTag::Real) {
            auto* ca = as_obj<ComplexObj>(a);
            return real_equal_val(ca->real, as_obj<RealObj>(b)->val) && ca->imag == 0.0;
        }
        if (ta == ObjTag::Complex && tb == ObjTag::Complex) {
            auto* ca = as_obj<ComplexObj>(a);
            auto* cb = as_obj<ComplexObj>(b);
            return real_equal_val(ca->real, cb->real) && real_equal_val(ca->imag, cb->imag);
        }
        return scm_eqv_builtin(a, b);
    }

    if (ta == ObjTag::Keyword && tb == ObjTag::Keyword) {
        return as_obj<KeywordObj>(a)->symbol == as_obj<KeywordObj>(b)->symbol;
    }

    if (ta == ObjTag::String && tb == ObjTag::String) {
        return as_obj<StringObj>(a)->equals(*as_obj<StringObj>(b));
    }

    if (ta == ObjTag::CharSet && tb == ObjTag::CharSet) {
        auto* ca = as_obj<CharSetObj>(a);
        auto* cb = as_obj<CharSetObj>(b);
        return std::memcmp(ca->bits, cb->bits, sizeof(ca->bits)) == 0;
    }

    if (ta == ObjTag::Struct && tb == ObjTag::Struct && !is_goops_instance(a) && !is_goops_instance(b)) {
        return struct_equal(a, b, depth + 1);
    }

    if (is_any_array(a) && is_any_array(b)) {
        return array_equal(a, b, depth + 1);
    }

    if (allow_callbacks && ta == ObjTag::Smob && tb == ObjTag::Smob) {
        auto* sa = as_obj<SmobObj>(a);
        auto* sb = as_obj<SmobObj>(b);
        if (sa->smob_type == sb->smob_type) {
            auto& info = vm().smob_info(sa->smob_type);
            if (info.equalp) return info.equalp(a, b).is_true();
        }
    }

    // GOOPS generic equal? dispatch
    if (allow_callbacks) {
        auto& v = vm();
        if (is_subr(v.subr_equal_p)) {
            SCM gf = as_obj<SubrObj>(v.subr_equal_p)->generic;
            if (gf.is_true()) {
                HandleScope hs(v.heap());
                Handle h_a = hs.create(a);
                Handle h_b = hs.create(b);
                Handle h_gf = hs.create(gf);
                if (goops_generic_has_methods(h_gf.get())) {
                    SCM args[2] = {h_a.get(), h_b.get()};
                    return goops_apply_generic(h_gf.get(), args, 2).is_true();
                }
            }
        }
    }

    return false;
}

// Iterative, cycle-safe structural equality for deep or cyclic graphs (never conflates
// deep finite trees with cycles, and never overflows the C++ call stack).
static bool equal_iterative(SCM init_a, SCM init_b) {
    auto& heap = vm().heap();
    HandleScope hs(heap);
    Handle h_a = hs.create(SCM_BOOL_F);
    Handle h_b = hs.create(SCM_BOOL_F);
    ScmRootVec work_a(heap);
    ScmRootVec work_b(heap);
    std::unordered_set<std::pair<uint64_t, uint64_t>, ScmPairBitsHash> visited;
    work_a.push_back(init_a);
    work_b.push_back(init_b);

    while (!work_a.empty()) {
        h_a.set(work_a.back()); work_a.pop_back();
        h_b.set(work_b.back()); work_b.pop_back();

        while (true) {
            SCM a = h_a.get();
            SCM b = h_b.get();
            if (a == b) break;
            if (a.is_imp() || b.is_imp()) {
                if (!equal_goops_fallback(a, b)) return false;
                break;
            }

            ObjTag ta = a.to_obj()->tag;
            ObjTag tb = b.to_obj()->tag;

            if (ta == ObjTag::Pair && tb == ObjTag::Pair) {
                if (!visited.insert({a.bits, b.bits}).second) break;
                SCM ca = car(a), cb = car(b);
                if (ca != cb) {
                    work_a.push_back(ca);
                    work_b.push_back(cb);
                }
                h_a.set(cdr(a));
                h_b.set(cdr(b));
                continue;
            }

            if (ta == ObjTag::Vector && tb == ObjTag::Vector) {
                if (!visited.insert({a.bits, b.bits}).second) break;
                auto* va = as_obj<VectorObj>(a);
                auto* vb = as_obj<VectorObj>(b);
                if (va->elts.size() != vb->elts.size()) return false;
                for (size_t i = va->elts.size(); i > 0; --i) {
                    SCM ea = va->elts[i - 1], eb = vb->elts[i - 1];
                    if (ea != eb) {
                        work_a.push_back(ea);
                        work_b.push_back(eb);
                    }
                }
                break;
            }

            if (ta == ObjTag::WeakVector && tb == ObjTag::WeakVector) {
                if (!visited.insert({a.bits, b.bits}).second) break;
                auto* va = as_obj<WeakVectorObj>(a);
                auto* vb = as_obj<WeakVectorObj>(b);
                if (va->elts.size() != vb->elts.size()) return false;
                for (size_t i = va->elts.size(); i > 0; --i) {
                    SCM ea = va->elts[i - 1], eb = vb->elts[i - 1];
                    if (ea != eb) {
                        work_a.push_back(ea);
                        work_b.push_back(eb);
                    }
                }
                break;
            }

            if (ta == ObjTag::Values && tb == ObjTag::Values) {
                if (!visited.insert({a.bits, b.bits}).second) break;
                h_a.set(as_obj<ValuesObj>(a)->values);
                h_b.set(as_obj<ValuesObj>(b)->values);
                continue;
            }

            if (ta == ObjTag::Struct && tb == ObjTag::Struct &&
                !is_goops_instance(a) && !is_goops_instance(b)) {
                if (!visited.insert({a.bits, b.bits}).second) break;
                auto* sa = as_obj<StructObj>(a);
                auto* sb = as_obj<StructObj>(b);
                if (sa->vtable != sb->vtable) return false;
                if (sa->slots.size() != sb->slots.size()) return false;
                SCM layout = struct_layout(a);
                if (!is_symbol(layout)) return false;
                const std::string& desc = as_obj<SymbolObj>(layout)->name;
                for (size_t i = sa->slots.size(); i > 0; --i) {
                    size_t idx = i - 1;
                    auto sd = decode_struct_slot(sa, desc, idx);
                    if (!sd) return false;
                    if (sd->is_tail_len || sd->type == 'u') {
                        if (sa->slots[idx] != sb->slots[idx]) return false;
                    } else if (sd->type == 's') {
                        continue;
                    } else if (sa->slots[idx] != sb->slots[idx]) {
                        work_a.push_back(SCM(sa->slots[idx]));
                        work_b.push_back(SCM(sb->slots[idx]));
                    }
                }
                break;
            }

            if (is_any_array(a) && is_any_array(b)) {
                bool enc_a = is_array(a) && as_obj<ArrayObj>(a)->enclosed;
                bool enc_b = is_array(b) && as_obj<ArrayObj>(b)->enclosed;
                if (enc_a != enc_b) return false;
                if (!visited.insert({a.bits, b.bits}).second) break;
                SCM ba, bb;
                int64_t oa = 0, ob = 0;
                std::vector<ArrayDim> da, db;
                array_extract_info(a, ba, oa, da);
                array_extract_info(b, bb, ob, db);
                if (is_weak_vector(ba) != is_weak_vector(bb)) return false;
                if ((is_vector(ba) || is_weak_vector(ba)) && (is_vector(bb) || is_weak_vector(bb))) {
                    if (da.size() != db.size()) return false;
                    bool any_empty = false;
                    for (size_t i = 0; i < da.size(); ++i) {
                        if (da[i].lbnd != db[i].lbnd || da[i].ubnd != db[i].ubnd) return false;
                        if (da[i].ubnd < da[i].lbnd) any_empty = true;
                    }
                    if (any_empty) break;
                    std::function<void(size_t, __int128, __int128)> enqueue = [&](size_t d, __int128 pa, __int128 pb) {
                        if (d == da.size()) {
                            SCM ea = array_base_vec_ref(ba, static_cast<size_t>(pa));
                            SCM eb = array_base_vec_ref(bb, static_cast<size_t>(pb));
                            if (ea != eb) {
                                work_a.push_back(ea);
                                work_b.push_back(eb);
                            }
                            return;
                        }
                        __int128 cnt = static_cast<__int128>(da[d].ubnd) - static_cast<__int128>(da[d].lbnd) + 1;
                        if (cnt <= 0) return;
                        if (da[d].inc == 0 && db[d].inc == 0) {
                            enqueue(d + 1, pa, pb);
                            return;
                        }
                        for (__int128 off = cnt - 1; off >= 0; --off) {
                            enqueue(d + 1, pa + off * static_cast<__int128>(da[d].inc),
                                    pb + off * static_cast<__int128>(db[d].inc));
                        }
                    };
                    enqueue(0, oa, ob);
                    break;
                }
            }

            if (!equal_leaf(a, b, 64)) return false;
            break;
        }
    }
    return true;
}

} // namespace

enum class EqFast : uint8_t { False, True, Fallback };

static inline bool equal_has_user_callbacks() noexcept {
    auto& v = vm();
    if (v.has_smob_types()) return true;
    if (is_subr(v.subr_equal_p) && as_obj<SubrObj>(v.subr_equal_p)->generic.is_true()) {
        return true;
    }
    return false;
}

static EqFast equal_fast(SCM a, SCM b, int depth, size_t& visits) {
    if (a == b) return EqFast::True;
    if (a.is_imp() || b.is_imp()) return EqFast::False;
    if (depth >= 32 || ++visits > 256) return EqFast::Fallback;

    ObjTag ta = a.to_obj()->tag;
    ObjTag tb = b.to_obj()->tag;

    if (ta == ObjTag::Pair && tb == ObjTag::Pair) {
        while (is_pair(a) && is_pair(b)) {
            if (a == b) return EqFast::True;
            if (++visits > 256) return EqFast::Fallback;
            EqFast r = equal_fast(car(a), car(b), depth + 1, visits);
            if (r != EqFast::True) return r;
            a = cdr(a);
            b = cdr(b);
        }
        return equal_fast(a, b, depth + 1, visits);
    }

    if (ta == ObjTag::Vector && tb == ObjTag::Vector) {
        auto* va = as_obj<VectorObj>(a);
        auto* vb = as_obj<VectorObj>(b);
        if (va->elts.size() != vb->elts.size()) return EqFast::False;
        for (size_t i = 0; i < va->elts.size(); ++i) {
            EqFast r = equal_fast(va->elts[i], vb->elts[i], depth + 1, visits);
            if (r != EqFast::True) return r;
        }
        return EqFast::True;
    }

    if (ta == ObjTag::WeakVector && tb == ObjTag::WeakVector) {
        auto* va = as_obj<WeakVectorObj>(a);
        auto* vb = as_obj<WeakVectorObj>(b);
        if (va->elts.size() != vb->elts.size()) return EqFast::False;
        for (size_t i = 0; i < va->elts.size(); ++i) {
            EqFast r = equal_fast(va->elts[i], vb->elts[i], depth + 1, visits);
            if (r != EqFast::True) return r;
        }
        return EqFast::True;
    }

    if (ta == ObjTag::Values && tb == ObjTag::Values) {
        return equal_fast(as_obj<ValuesObj>(a)->values, as_obj<ValuesObj>(b)->values, depth + 1, visits);
    }

    // Arrays (including UniformVector/BitVector or cross-type array comparisons which may
    // allocate boxed elements in array_equal) and structs must go through GC-rooted,
    // cycle-safe equal_iterative outside NoGcScope.
    if (ta == ObjTag::Array || tb == ObjTag::Array ||
        ta == ObjTag::UniformVector || tb == ObjTag::UniformVector ||
        ta == ObjTag::BitVector || tb == ObjTag::BitVector ||
        (ta != tb && is_any_array(a) && is_any_array(b)) ||
        (ta == ObjTag::Struct && tb == ObjTag::Struct && !is_goops_instance(a) && !is_goops_instance(b))) {
        return EqFast::Fallback;
    }

    return equal_leaf(a, b, depth, false) ? EqFast::True : EqFast::False;
}

bool scm_equal_rec(SCM a, SCM b, int depth) {
    if (a == b) return true;
    if (depth >= 32 || equal_has_user_callbacks()) return equal_iterative(a, b);
    EqFast r;
    {
        NoGcScope no_gc(vm().heap());
        size_t visits = 0;
        r = equal_fast(a, b, depth, visits);
    }
    if (r == EqFast::Fallback) return equal_iterative(a, b);
    return r == EqFast::True;
}

bool scm_equal(SCM a, SCM b) {
    if (a == b) return true;
    if (equal_has_user_callbacks()) return equal_iterative(a, b);
    EqFast r;
    {
        NoGcScope no_gc(vm().heap());
        size_t visits = 0;
        r = equal_fast(a, b, 0, visits);
    }
    if (r == EqFast::Fallback) return equal_iterative(a, b);
    return r == EqFast::True;
}

void VM::init_eq() {
    auto eq_pair = [](SCM a, SCM b) -> bool {
        if (a == b) return true;
        if (is_keyword(a) && is_keyword(b)) {
            return as_obj<KeywordObj>(a)->symbol == as_obj<KeywordObj>(b)->symbol;
        }
        return false;
    };
    SCM p_eq = define_proc("eq?", 0, 0, true, [eq_pair](const SCM* args, size_t nargs) -> SCM {
        if (nargs < 2) return SCM_BOOL_T;
        if (nargs == 2) return SCM::from_bool(eq_pair(args[0], args[1]));
        for (size_t i = 1; i < nargs; ++i) {
            if (!eq_pair(args[i - 1], args[i])) return SCM_BOOL_F;
        }
        return SCM_BOOL_T;
    });
    as_obj<SubrObj>(p_eq)->raw_varargs = true;

    subr_eqv_p = define_proc("eqv?", 0, 0, true, [this](const SCM* args, size_t nargs) -> SCM {
        if (nargs < 2) return SCM_BOOL_T;
        if (nargs == 2) return SCM::from_bool(scm_eqv(args[0], args[1]));
        SafeArgSpan args_span(heap_, args, nargs);
        if (as_obj<SubrObj>(subr_eqv_p)->generic.is_true()) {
            args_span.materialize();
        }
        for (size_t i = 1; i < nargs; ++i) {
            if (!scm_eqv(args_span[i - 1], args_span[i])) return SCM_BOOL_F;
        }
        return SCM_BOOL_T;
    });
    as_obj<SubrObj>(subr_eqv_p)->generic_capable = true;
    as_obj<SubrObj>(subr_eqv_p)->raw_varargs = true;

    auto equal_raw = [](const SCM* args, size_t nargs) -> SCM {
        if (nargs < 2) return SCM_BOOL_T;
        if (nargs == 2) return SCM::from_bool(args[0] == args[1] || scm_equal(args[0], args[1]));
        auto& v = vm();
        SafeArgSpan args_span(v.heap(), args, nargs);
        if (as_obj<SubrObj>(v.subr_equal_p)->generic.is_true() || v.has_smob_types()) {
            args_span.materialize();
        }
        for (size_t i = 1; i < nargs; ++i) {
            if (args_span[i - 1] != args_span[i] && !scm_equal(args_span[i - 1], args_span[i])) return SCM_BOOL_F;
        }
        return SCM_BOOL_T;
    };
    subr_equal_p = define_proc("equal?", 0, 0, true, equal_raw);
    as_obj<SubrObj>(subr_equal_p)->generic_capable = true;
    as_obj<SubrObj>(subr_equal_p)->raw_varargs = true;
    as_obj<SubrObj>(subr_equal_p)->raw_fn = equal_raw;
    if (SCM p = define_proc("not", 1, 0, false, [](const SCM* args, size_t) -> SCM {
        return SCM::from_bool(args[0].is_false());
    }); is_subr(p)) {
        as_obj<SubrObj>(p)->raw_fn = [](const SCM* args, size_t) -> SCM {
            return SCM::from_bool(args[0].is_false());
        };
    }
    define_proc("boolean?", 1, 0, false, [](const SCM* args, size_t) -> SCM {
        return SCM::from_bool(args[0].is_bool());
    });
}

} // namespace guile
