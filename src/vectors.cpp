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
#include "guile_cpp/runtime_views.hpp"

namespace guile {

SCM VM::make_vector(size_t n, SCM fill) {
    constexpr size_t MAX_VEC_LEN = 1ULL << 27; // 1 GiB (128M SCM slots)
    if (n > MAX_VEC_LEN) out_of_range("make-vector", make_uinteger(n));
    HandleScope hs(heap_);
    Handle h_fill = hs.create(fill);
    try {
        return heap_.alloc_scm<VectorObj>(n, h_fill.get());
    } catch (const std::bad_alloc&) {
        out_of_range("make-vector", make_uinteger(n));
    } catch (const std::length_error&) {
        out_of_range("make-vector", make_uinteger(n));
    }
}

static inline ArrayObj* is_1d_zero_vec_array_impl(SCM x) noexcept {
    if (!is_array(x)) return nullptr;
    auto* ar = as_obj<ArrayObj>(x);
    if (!ar->enclosed && ar->dims.size() == 1 && ar->dims[0].lbnd == 0 &&
        (is_vector(ar->base_vec) || is_weak_vector(ar->base_vec))) {
        return ar;
    }
    return nullptr;
}

SCM scm_vector_ref(SCM vec, SCM idx_scm) {
    auto& v = vm();
    if (is_vector(vec)) {
        int64_t k = scm_to_int64(idx_scm, "vector-ref", 2);
        auto* vo = as_obj<VectorObj>(vec);
        if (k < 0 || static_cast<size_t>(k) >= vo->elts.size()) v.out_of_range("vector-ref", idx_scm);
        return vo->elts[static_cast<size_t>(k)];
    }
    if (is_weak_vector(vec)) {
        int64_t k = scm_to_int64(idx_scm, "vector-ref", 2);
        auto* vo = as_obj<WeakVectorObj>(vec);
        if (k < 0 || static_cast<size_t>(k) >= vo->elts.size()) v.out_of_range("vector-ref", idx_scm);
        return vo->elts[static_cast<size_t>(k)];
    }
        if (auto* ar = is_1d_zero_vec_array_impl(vec)) {
            int64_t k = scm_to_int64(idx_scm, "vector-ref", 2);
            if (k < ar->dims[0].lbnd || k > ar->dims[0].ubnd) v.out_of_range("vector-ref", idx_scm);
            __int128 idx = static_cast<__int128>(ar->base_offset) + static_cast<__int128>(k) * static_cast<__int128>(ar->dims[0].inc);
            if (is_vector(ar->base_vec)) {
                auto* vo = as_obj<VectorObj>(ar->base_vec);
                return vo->elts[ArrayBaseView::checked_pos(v, idx, vo->elts.size(), "vector-ref")];
            }
            auto* vo = as_obj<WeakVectorObj>(ar->base_vec);
            return vo->elts[ArrayBaseView::checked_pos(v, idx, vo->elts.size(), "vector-ref")];
        }
    v.wrong_type_arg("vector-ref", 1, vec, "vector");
}

void scm_vector_set(SCM vec, SCM idx_scm, SCM val) {
    auto& v = vm();
    if (is_vector(vec)) {
        int64_t k = scm_to_int64(idx_scm, "vector-set!", 2);
        auto* vo = as_obj<VectorObj>(vec);
        if (k < 0 || static_cast<size_t>(k) >= vo->elts.size()) v.out_of_range("vector-set!", idx_scm);
        vo->elts.set(v.heap(), vo, static_cast<size_t>(k), val);
        return;
    }
    if (is_weak_vector(vec)) {
        int64_t k = scm_to_int64(idx_scm, "vector-set!", 2);
        auto* vo = as_obj<WeakVectorObj>(vec);
        if (k < 0 || static_cast<size_t>(k) >= vo->elts.size()) v.out_of_range("vector-set!", idx_scm);
        vo->elts.set(v.heap(), vo, static_cast<size_t>(k), val);
        return;
    }
    if (auto* ar = is_1d_zero_vec_array_impl(vec)) {
        int64_t k = scm_to_int64(idx_scm, "vector-set!", 2);
        if (k < ar->dims[0].lbnd || k > ar->dims[0].ubnd) v.out_of_range("vector-set!", idx_scm);
        __int128 idx = static_cast<__int128>(ar->base_offset) + static_cast<__int128>(k) * static_cast<__int128>(ar->dims[0].inc);
        if (is_vector(ar->base_vec)) {
            auto* vo = as_obj<VectorObj>(ar->base_vec);
            vo->elts.set(v.heap(), vo, ArrayBaseView::checked_pos(v, idx, vo->elts.size(), "vector-set!"), val);
        } else {
            auto* vo = as_obj<WeakVectorObj>(ar->base_vec);
            vo->elts.set(v.heap(), vo, ArrayBaseView::checked_pos(v, idx, vo->elts.size(), "vector-set!"), val);
        }
        return;
    }
    v.wrong_type_arg("vector-set!", 1, vec, "vector");
}

void VM::init_vectors() {
    auto is_1d_zero_vec_array = [](SCM x) -> ArrayObj* {
        return is_1d_zero_vec_array_impl(x);
    };

    define_proc("vector?", 1, 0, false, [is_1d_zero_vec_array](const SCM* args, size_t) -> SCM {
        return SCM::from_bool(is_vector(args[0]) || is_weak_vector(args[0]) || is_1d_zero_vec_array(args[0]) != nullptr);
    });

    auto make_vector_raw = [](const SCM* args, size_t nargs) -> SCM {
        auto& v = vm();
        int64_t n = args[0].is_fixnum() ? args[0].to_fixnum() : scm_to_int64(args[0], "make-vector", 1);
        constexpr int64_t MAX_VEC_LEN = 1LL << 27; // 1 GiB (128M SCM slots)
        if (n < 0 || n > MAX_VEC_LEN) v.out_of_range("make-vector", args[0]);
        SCM fill = (nargs >= 2 && !args[1].is_undefined()) ? args[1] : SCM_UNSPECIFIED;
        try {
            return v.make_vector(static_cast<size_t>(n), fill);
        } catch (const std::bad_alloc&) {
            v.out_of_range("make-vector", args[0]);
        } catch (const std::length_error&) {
            v.out_of_range("make-vector", args[0]);
        }
    };
    if (SCM p = define_proc("make-vector", 1, 1, false, make_vector_raw); is_subr(p)) {
        as_obj<SubrObj>(p)->raw_fn = make_vector_raw;
    }

    auto vector_raw = [](const SCM* args, size_t nargs) -> SCM {
        auto& v = vm();
        if (nargs <= 16) {
            SCM tmp[16];
            for (size_t i = 0; i < nargs; ++i) tmp[i] = args[i];
            ScmRootSpan sp(v.heap(), tmp, nargs);
            auto* vo = v.heap().alloc<VectorObj>(nargs, SCM_UNSPECIFIED);
            for (size_t i = 0; i < nargs; ++i) {
                vo->elts.set(v.heap(), vo, i, tmp[i]);
            }
            return SCM::from_obj(vo);
        }
        ScmRootVec elts(v.heap());
        elts.assign(args, args + nargs);
        return v.heap().alloc_vector(elts);
    };
    if (SCM p = define_proc("vector", 0, 0, true, vector_raw); is_subr(p)) {
        as_obj<SubrObj>(p)->raw_varargs = true;
        as_obj<SubrObj>(p)->raw_fn = vector_raw;
    }

    define_proc("vector-length", 1, 0, false, [this, is_1d_zero_vec_array](const SCM* args, size_t) -> SCM {
        if (is_vector(args[0])) return make_integer(static_cast<int64_t>(as_obj<VectorObj>(args[0])->elts.size()));
        if (is_weak_vector(args[0])) return make_integer(static_cast<int64_t>(as_obj<WeakVectorObj>(args[0])->elts.size()));
        if (auto* ar = is_1d_zero_vec_array(args[0])) {
            __int128 len = ar->dims[0].ubnd < ar->dims[0].lbnd
                ? 0 : (static_cast<__int128>(ar->dims[0].ubnd) - static_cast<__int128>(ar->dims[0].lbnd) + 1);
            return make_uinteger(static_cast<uint64_t>(len));
        }
        wrong_type_arg("vector-length", 1, args[0], "vector");
    });

    define_proc("vector-ref", 2, 0, false, [](const SCM* args, size_t) -> SCM {
        return scm_vector_ref(args[0], args[1]);
    });

    define_proc("vector-set!", 3, 0, false, [](const SCM* args, size_t) -> SCM {
        scm_vector_set(args[0], args[1], args[2]);
        return SCM_UNSPECIFIED;
    });

    define_proc("vector->list", 1, 0, false, [this, is_1d_zero_vec_array](const SCM* args, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_arg = hs.create(args[0]);
        Handle h_res = hs.create(SCM_EOL);
        Handle h_elt = hs.create(SCM_BOOL_F);
        if (is_vector(h_arg.get())) {
            size_t len = as_obj<VectorObj>(h_arg.get())->elts.size();
            for (size_t i = len; i > 0; --i) {
                h_elt.set(as_obj<VectorObj>(h_arg.get())->elts[i - 1]);
                h_res.set(cons(h_elt, h_res));
            }
            return h_res.get();
        }
        if (is_weak_vector(h_arg.get())) {
            size_t len = as_obj<WeakVectorObj>(h_arg.get())->elts.size();
            for (size_t i = len; i > 0; --i) {
                h_elt.set(as_obj<WeakVectorObj>(h_arg.get())->elts[i - 1]);
                h_res.set(cons(h_elt, h_res));
            }
            return h_res.get();
        }
        if (auto* ar = is_1d_zero_vec_array(h_arg.get())) {
            __int128 len = (ar->dims[0].ubnd < ar->dims[0].lbnd)
                ? 0 : (static_cast<__int128>(ar->dims[0].ubnd) - static_cast<__int128>(ar->dims[0].lbnd) + 1);
            if (len > (1LL << 26)) out_of_range("vector->list", h_arg.get());
            Handle h_base = hs.create(ar->base_vec);
            int64_t boff = ar->base_offset, inc = ar->dims[0].inc;
            bool base_is_vec = is_vector(h_base.get());
            for (__int128 i = len - 1; i >= 0; --i) {
                __int128 idx = static_cast<__int128>(boff) + i * static_cast<__int128>(inc);
                if (base_is_vec) {
                    auto* vo = as_obj<VectorObj>(h_base.get());
                    h_elt.set(vo->elts[ArrayBaseView::checked_pos(*this, idx, vo->elts.size(), "vector->list")]);
                } else {
                    auto* vo = as_obj<WeakVectorObj>(h_base.get());
                    h_elt.set(vo->elts[ArrayBaseView::checked_pos(*this, idx, vo->elts.size(), "vector->list")]);
                }
                h_res.set(cons(h_elt, h_res));
            }
            return h_res.get();
        }
        wrong_type_arg("vector->list", 1, h_arg.get(), "vector");
    });

    auto list_to_vector_raw = [](const SCM* args, size_t) -> SCM {
        auto& v = vm();
        int64_t n = scm_ilength(args[0]);
        if (n < 0) v.wrong_type_arg("list->vector", 1, args[0], "proper list");
        HandleScope hs(v.heap());
        Handle h_lst = hs.create(args[0]);
        auto* vo = v.heap().alloc<VectorObj>(static_cast<size_t>(n), SCM_UNSPECIFIED);
        SCM cur = h_lst.get();
        size_t i = 0;
        while (is_pair(cur)) {
            SCM x = car(cur);
            vo->elts.set(v.heap(), vo, i++, x);
            cur = cdr(cur);
        }
        return SCM::from_obj(vo);
    };
    if (SCM p = define_proc("list->vector", 1, 0, false, list_to_vector_raw); is_subr(p)) {
        as_obj<SubrObj>(p)->raw_fn = list_to_vector_raw;
    }

    auto vector_fill_raw = [](const SCM* args, size_t) -> SCM {
        auto& v = vm();
        if (is_vector(args[0])) {
            auto* vo = as_obj<VectorObj>(args[0]);
            vo->elts.fill(v.heap(), vo, args[1]);
            return SCM_UNSPECIFIED;
        }
        if (is_weak_vector(args[0])) {
            auto* vo = as_obj<WeakVectorObj>(args[0]);
            vo->elts.fill(v.heap(), vo, args[1]);
            return SCM_UNSPECIFIED;
        }
        if (auto* ar = is_1d_zero_vec_array_impl(args[0])) {
            Obj* base_owner = ar->base_vec.to_obj();
            auto& elts = is_vector(ar->base_vec) ? as_obj<VectorObj>(ar->base_vec)->elts : as_obj<WeakVectorObj>(ar->base_vec)->elts;
            __int128 lb = ar->dims[0].lbnd, ub = ar->dims[0].ubnd, inc = ar->dims[0].inc;
            if (ub >= lb && inc == 0) {
                elts.set(v.heap(), base_owner, ArrayBaseView::checked_pos(v, ar->base_offset, elts.size(), "vector-fill!"), args[1]);
            } else {
                for (__int128 i = lb; i <= ub; ++i) {
                    __int128 idx = static_cast<__int128>(ar->base_offset) + (i - lb) * inc;
                    elts.set(v.heap(), base_owner, ArrayBaseView::checked_pos(v, idx, elts.size(), "vector-fill!"), args[1]);
                }
            }
            return SCM_UNSPECIFIED;
        }
        v.wrong_type_arg("vector-fill!", 1, args[0], "vector");
    };
    if (SCM p = define_proc("vector-fill!", 2, 0, false, vector_fill_raw); is_subr(p)) {
        as_obj<SubrObj>(p)->raw_fn = vector_fill_raw;
    }

    auto vec_elts_ptr = [this](SCM v, const char* name, int pos) -> const GcVec& {
        if (is_vector(v)) return as_obj<VectorObj>(v)->elts;
        if (is_weak_vector(v)) return as_obj<WeakVectorObj>(v)->elts;
        wrong_type_arg(name, pos, v, "vector");
    };

    define_proc("vector-copy", 1, 0, false, [this, vec_elts_ptr, is_1d_zero_vec_array](const SCM* args, size_t) -> SCM {
        if (auto* ar = is_1d_zero_vec_array(args[0])) {
            auto& elts = is_vector(ar->base_vec) ? as_obj<VectorObj>(ar->base_vec)->elts : as_obj<WeakVectorObj>(ar->base_vec)->elts;
            __int128 len = ar->dims[0].ubnd < ar->dims[0].lbnd
                ? 0 : (static_cast<__int128>(ar->dims[0].ubnd) - static_cast<__int128>(ar->dims[0].lbnd) + 1);
            if (len > (1LL << 26)) out_of_range("vector-copy", args[0]);
            try {
                ScmRootVec out(heap_);
                out.reserve(static_cast<size_t>(len));
                for (__int128 i = 0; i < len; ++i) {
                    __int128 idx = static_cast<__int128>(ar->base_offset) + i * static_cast<__int128>(ar->dims[0].inc);
                    if (idx < 0 || idx >= static_cast<__int128>(elts.size())) out_of_range("vector-copy", args[0]);
                    out.push_back(elts[static_cast<size_t>(idx)]);
                }
                return heap_.alloc_vector(out);
            } catch (const std::bad_alloc&) {
                out_of_range("vector-copy", args[0]);
            }
        }
        const GcVec& elts = vec_elts_ptr(args[0], "vector-copy", 1);
        try {
            HandleScope hs(heap_);
            Handle h_src = hs.create(args[0]);
            auto* vo = heap_.alloc<VectorObj>(elts.size(), SCM_UNSPECIFIED);
            const GcVec& src = vec_elts_ptr(h_src.get(), "vector-copy", 1);
            vo->elts.assign_from(heap_, vo, src.data(), src.size());
            return SCM::from_obj(vo);
        } catch (const std::bad_alloc&) {
            out_of_range("vector-copy", args[0]);
        }
    });

    struct VecSlice {
        GcVec* elts;
        Obj* owner;
        int64_t base;
        int64_t inc;
        size_t len;
    };
    auto get_vec_slice = [this, is_1d_zero_vec_array](SCM v, const char* name, int pos) -> VecSlice {
        if (is_vector(v)) {
            auto* vo = as_obj<VectorObj>(v);
            return {&vo->elts, vo, 0, 1, vo->elts.size()};
        }
        if (is_weak_vector(v)) {
            auto* wv = as_obj<WeakVectorObj>(v);
            return {&wv->elts, wv, 0, 1, wv->elts.size()};
        }
        if (auto* ar = is_1d_zero_vec_array(v)) {
            __int128 alen = (ar->dims[0].ubnd < ar->dims[0].lbnd)
                ? 0 : (static_cast<__int128>(ar->dims[0].ubnd) - static_cast<__int128>(ar->dims[0].lbnd) + 1);
            if (is_vector(ar->base_vec)) {
                auto* vo = as_obj<VectorObj>(ar->base_vec);
                return {&vo->elts, vo, ar->base_offset, ar->dims[0].inc, static_cast<size_t>(alen)};
            }
            auto* wv = as_obj<WeakVectorObj>(ar->base_vec);
            return {&wv->elts, wv, ar->base_offset, ar->dims[0].inc, static_cast<size_t>(alen)};
        }
        wrong_type_arg(name, pos, v, "vector");
    };

    define_proc("vector-move-left!", 5, 0, false, [this, get_vec_slice](const SCM* args, size_t) -> SCM {
        VecSlice v1 = get_vec_slice(args[0], "vector-move-left!", 1);
        VecSlice v2 = get_vec_slice(args[3], "vector-move-left!", 4);
        int64_t s1 = scm_to_int64(args[1], "vector-move-left!", 2);
        int64_t e1 = scm_to_int64(args[2], "vector-move-left!", 3);
        int64_t s2 = scm_to_int64(args[4], "vector-move-left!", 5);
        if (s1 < 0 || static_cast<size_t>(s1) > v1.len) out_of_range("vector-move-left!", args[1]);
        if (e1 < s1 || static_cast<size_t>(e1) > v1.len) out_of_range("vector-move-left!", args[2]);
        if (s2 < 0 || static_cast<size_t>(s2) > v2.len) out_of_range("vector-move-left!", args[4]);
        if (static_cast<size_t>(e1 - s1) > v2.len - static_cast<size_t>(s2)) out_of_range("vector-move-left!", args[2]);
        if (e1 > s1) {
            if (v1.inc == 0 && v2.inc == 0) {
                if (v1.base < 0 || static_cast<__int128>(v1.base) >= static_cast<__int128>(v1.elts->size())) out_of_range("vector-move-left!", args[0]);
                if (v2.base < 0 || static_cast<__int128>(v2.base) >= static_cast<__int128>(v2.elts->size())) out_of_range("vector-move-left!", args[3]);
                SCM val = (*v1.elts)[static_cast<size_t>(v1.base)];
                v2.elts->set(heap_, v2.owner, static_cast<size_t>(v2.base), val);
                return SCM_UNSPECIFIED;
            }
            int64_t len = e1 - s1;
            for (int64_t k = 0; k < len; ++k) {
                __int128 idx1 = static_cast<__int128>(v1.base) + (static_cast<__int128>(s1) + k) * static_cast<__int128>(v1.inc);
                __int128 idx2 = static_cast<__int128>(v2.base) + (static_cast<__int128>(s2) + k) * static_cast<__int128>(v2.inc);
                if (idx1 < 0 || idx1 >= static_cast<__int128>(v1.elts->size())) out_of_range("vector-move-left!", args[0]);
                if (idx2 < 0 || idx2 >= static_cast<__int128>(v2.elts->size())) out_of_range("vector-move-left!", args[3]);
                SCM val = (*v1.elts)[static_cast<size_t>(idx1)];
                v2.elts->set(heap_, v2.owner, static_cast<size_t>(idx2), val);
            }
        }
        return SCM_UNSPECIFIED;
    });

    define_proc("vector-move-right!", 5, 0, false, [this, get_vec_slice](const SCM* args, size_t) -> SCM {
        VecSlice v1 = get_vec_slice(args[0], "vector-move-right!", 1);
        VecSlice v2 = get_vec_slice(args[3], "vector-move-right!", 4);
        int64_t s1 = scm_to_int64(args[1], "vector-move-right!", 2);
        int64_t e1 = scm_to_int64(args[2], "vector-move-right!", 3);
        int64_t s2 = scm_to_int64(args[4], "vector-move-right!", 5);
        if (s1 < 0 || static_cast<size_t>(s1) > v1.len) out_of_range("vector-move-right!", args[1]);
        if (e1 < s1 || static_cast<size_t>(e1) > v1.len) out_of_range("vector-move-right!", args[2]);
        if (s2 < 0 || static_cast<size_t>(s2) > v2.len) out_of_range("vector-move-right!", args[4]);
        if (static_cast<size_t>(e1 - s1) > v2.len - static_cast<size_t>(s2)) out_of_range("vector-move-right!", args[2]);
        int64_t len = e1 - s1;
        if (len > 0) {
            if (v1.inc == 0 && v2.inc == 0) {
                if (v1.base < 0 || static_cast<__int128>(v1.base) >= static_cast<__int128>(v1.elts->size())) out_of_range("vector-move-right!", args[0]);
                if (v2.base < 0 || static_cast<__int128>(v2.base) >= static_cast<__int128>(v2.elts->size())) out_of_range("vector-move-right!", args[3]);
                SCM val = (*v1.elts)[static_cast<size_t>(v1.base)];
                v2.elts->set(heap_, v2.owner, static_cast<size_t>(v2.base), val);
                return SCM_UNSPECIFIED;
            }
            int64_t j_end = 0;
            if (__builtin_add_overflow(s2, len - 1, &j_end)) out_of_range("vector-move-right!", args[4]);
            for (int64_t i = e1 - 1, j = j_end; i >= s1; --i, --j) {
                __int128 idx1 = static_cast<__int128>(v1.base) + static_cast<__int128>(i) * static_cast<__int128>(v1.inc);
                __int128 idx2 = static_cast<__int128>(v2.base) + static_cast<__int128>(j) * static_cast<__int128>(v2.inc);
                if (idx1 < 0 || idx1 >= static_cast<__int128>(v1.elts->size())) out_of_range("vector-move-right!", args[0]);
                if (idx2 < 0 || idx2 >= static_cast<__int128>(v2.elts->size())) out_of_range("vector-move-right!", args[3]);
                SCM val = (*v1.elts)[static_cast<size_t>(idx1)];
                v2.elts->set(heap_, v2.owner, static_cast<size_t>(idx2), val);
            }
        }
        return SCM_UNSPECIFIED;
    });

    // Weak vectors & weak alist vectors
    auto define_weaks = [this]() {
        constexpr int64_t MAX_WVEC_LEN = 1LL << 27;
        define_proc("make-weak-vector", 1, 1, false, [this](const SCM* args, size_t nargs) -> SCM {
            int64_t n = scm_to_int64(args[0], "make-weak-vector", 1);
            if (n < 0 || n > MAX_WVEC_LEN) out_of_range("make-weak-vector", args[0]);
            HandleScope hs(heap_);
            Handle h_fill = hs.create((nargs >= 2 && !args[1].is_undefined()) ? args[1] : SCM_UNSPECIFIED);
            try {
                return heap_.alloc_scm<WeakVectorObj>(static_cast<size_t>(n), h_fill.get(), WeakKind::Vector);
            } catch (const std::bad_alloc&) {
                out_of_range("make-weak-vector", args[0]);
            }
        });
        define_proc("weak-vector", 0, 0, true, [this](const SCM* args, size_t nargs) -> SCM {
            SCM lst = nargs > 0 ? args[0] : SCM_EOL;
            int64_t n = scm_ilength(lst);
            if (n < 0) wrong_type_arg("weak-vector", 1, lst, "list");
            HandleScope hs(heap_);
            Handle h_lst = hs.create(lst);
            SCM wv = heap_.alloc_scm<WeakVectorObj>(static_cast<size_t>(n), SCM_BOOL_F, WeakKind::Vector);
            auto* o = as_obj<WeakVectorObj>(wv);
            size_t i = 0;
            for (SCM cur = h_lst.get(); is_pair(cur); cur = cdr(cur)) {
                gc_store_vec(heap_, o, o->elts, i++, car(cur));
            }
            return wv;
        });
        define_proc("list->weak-vector", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
            int64_t n = scm_ilength(args[0]);
            if (n < 0) wrong_type_arg("list->weak-vector", 1, args[0], "proper list");
            HandleScope hs(heap_);
            Handle h_lst = hs.create(args[0]);
            SCM wv = heap_.alloc_scm<WeakVectorObj>(static_cast<size_t>(n), SCM_BOOL_F, WeakKind::Vector);
            auto* o = as_obj<WeakVectorObj>(wv);
            size_t i = 0;
            for (SCM cur = h_lst.get(); is_pair(cur); cur = cdr(cur)) {
                gc_store_vec(heap_, o, o->elts, i++, car(cur));
            }
            return wv;
        });
        define_proc("weak-vector?", 1, 0, false, [](const SCM* args, size_t) -> SCM {
            return SCM::from_bool(is_weak_vector(args[0]) && as_obj<WeakVectorObj>(args[0])->kind == WeakKind::Vector);
        });
        auto reg_alist_vec = [this](const std::string& name, WeakKind wk) {
            define_proc("make-" + name, 0, 1, false, [this, name, wk](const SCM* args, size_t nargs) -> SCM {
                int64_t n = 31;
                if (nargs >= 1 && !args[0].is_undefined()) {
                    n = scm_to_int64(args[0], ("make-" + name).c_str(), 1);
                    if (n < 0 || n > MAX_WVEC_LEN) out_of_range(("make-" + name).c_str(), args[0]);
                }
                try {
                    return heap_.alloc_scm<WeakVectorObj>(static_cast<size_t>(n), SCM_EOL, wk);
                } catch (const std::bad_alloc&) {
                    out_of_range(("make-" + name).c_str(), nargs >= 1 ? args[0] : make_integer(n));
                }
            });
            define_proc(name + "?", 1, 0, false, [wk](const SCM* args, size_t) -> SCM {
                return SCM::from_bool(is_weak_vector(args[0]) && as_obj<WeakVectorObj>(args[0])->kind == wk);
            });
        };
        reg_alist_vec("weak-key-alist-vector", WeakKind::KeyAlist);
        reg_alist_vec("weak-value-alist-vector", WeakKind::ValueAlist);
        reg_alist_vec("doubly-weak-alist-vector", WeakKind::DoublyWeakAlist);
    };
    define_proc("%init-weaks-builtins", 0, 0, false, [define_weaks](const SCM*, size_t) -> SCM {
        define_weaks();
        return SCM_UNSPECIFIED;
    });
}

} // namespace guile
