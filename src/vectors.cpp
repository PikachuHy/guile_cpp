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

namespace guile {

SCM VM::make_vector(size_t n, SCM fill) {
    constexpr size_t MAX_VEC_LEN = 1ULL << 27; // 1 GiB (128M SCM slots)
    if (n > MAX_VEC_LEN) out_of_range("make-vector", make_uinteger(n));
    try {
        return heap_.alloc_scm<VectorObj>(n, fill);
    } catch (const std::bad_alloc&) {
        out_of_range("make-vector", make_uinteger(n));
    } catch (const std::length_error&) {
        out_of_range("make-vector", make_uinteger(n));
    }
}

void VM::init_vectors() {
    define_proc("vector?", 1, 0, false, [](const SCM* args, size_t) -> SCM {
        return SCM::from_bool(is_vector(args[0]) || is_weak_vector(args[0]));
    });

    define_proc("make-vector", 1, 1, false, [this](const SCM* args, size_t nargs) -> SCM {
        int64_t n = scm_to_int64(args[0], "make-vector", 1);
        constexpr int64_t MAX_VEC_LEN = 1LL << 27; // 1 GiB (128M SCM slots)
        if (n < 0 || n > MAX_VEC_LEN) out_of_range("make-vector", args[0]);
        SCM fill = (nargs >= 2 && !args[1].is_undefined()) ? args[1] : SCM_UNSPECIFIED;
        try {
            return make_vector(static_cast<size_t>(n), fill);
        } catch (const std::bad_alloc&) {
            out_of_range("make-vector", args[0]);
        } catch (const std::length_error&) {
            out_of_range("make-vector", args[0]);
        }
    });

    define_proc("vector", 0, 0, true, [this](const SCM* args, size_t nargs) -> SCM {
        SCM lst = nargs > 0 ? args[0] : SCM_EOL;
        ScmRootVec elts(heap_);
        while (is_pair(lst)) {
            elts.push_back(car(lst));
            lst = cdr(lst);
        }
        return heap_.alloc_scm<VectorObj>(std::move(elts.vec));
    });

    auto is_1d_zero_vec_array = [](SCM x) -> ArrayObj* {
        if (!is_array(x)) return nullptr;
        auto* ar = as_obj<ArrayObj>(x);
        if (ar->dims.size() == 1 && ar->dims[0].lbnd == 0 && is_vector(ar->base_vec)) return ar;
        return nullptr;
    };

    define_proc("vector-length", 1, 0, false, [this, is_1d_zero_vec_array](const SCM* args, size_t) -> SCM {
        if (is_vector(args[0])) return make_integer(static_cast<int64_t>(as_obj<VectorObj>(args[0])->elts.size()));
        if (is_weak_vector(args[0])) return make_integer(static_cast<int64_t>(as_obj<WeakVectorObj>(args[0])->elts.size()));
        if (auto* ar = is_1d_zero_vec_array(args[0])) {
            int64_t len = ar->dims[0].ubnd < ar->dims[0].lbnd ? 0 : (ar->dims[0].ubnd - ar->dims[0].lbnd + 1);
            return make_integer(len);
        }
        wrong_type_arg("vector-length", 1, args[0], "vector");
    });

    define_proc("vector-ref", 2, 0, false, [this, is_1d_zero_vec_array](const SCM* args, size_t) -> SCM {
        int64_t k = scm_to_int64(args[1], "vector-ref", 2);
        if (is_vector(args[0])) {
            auto* v = as_obj<VectorObj>(args[0]);
            if (k < 0 || static_cast<size_t>(k) >= v->elts.size()) out_of_range("vector-ref", args[1]);
            return v->elts[static_cast<size_t>(k)];
        }
        if (is_weak_vector(args[0])) {
            auto* v = as_obj<WeakVectorObj>(args[0]);
            if (k < 0 || static_cast<size_t>(k) >= v->elts.size()) out_of_range("vector-ref", args[1]);
            return v->elts[static_cast<size_t>(k)];
        }
        if (auto* ar = is_1d_zero_vec_array(args[0])) {
            if (k < ar->dims[0].lbnd || k > ar->dims[0].ubnd) out_of_range("vector-ref", args[1]);
            auto* v = as_obj<VectorObj>(ar->base_vec);
            int64_t idx = ar->base_offset + k * ar->dims[0].inc;
            return v->elts[static_cast<size_t>(idx)];
        }
        wrong_type_arg("vector-ref", 1, args[0], "vector");
    });

    define_proc("vector-set!", 3, 0, false, [this, is_1d_zero_vec_array](const SCM* args, size_t) -> SCM {
        int64_t k = scm_to_int64(args[1], "vector-set!", 2);
        if (is_vector(args[0])) {
            auto* v = as_obj<VectorObj>(args[0]);
            if (k < 0 || static_cast<size_t>(k) >= v->elts.size()) out_of_range("vector-set!", args[1]);
            v->elts[static_cast<size_t>(k)] = args[2];
            heap_.write_barrier(v, args[2]);
            return SCM_UNSPECIFIED;
        }
        if (is_weak_vector(args[0])) {
            auto* v = as_obj<WeakVectorObj>(args[0]);
            if (k < 0 || static_cast<size_t>(k) >= v->elts.size()) out_of_range("vector-set!", args[1]);
            v->elts[static_cast<size_t>(k)] = args[2];
            heap_.write_barrier(v, args[2]);
            return SCM_UNSPECIFIED;
        }
        if (auto* ar = is_1d_zero_vec_array(args[0])) {
            if (k < ar->dims[0].lbnd || k > ar->dims[0].ubnd) out_of_range("vector-set!", args[1]);
            auto* v = as_obj<VectorObj>(ar->base_vec);
            int64_t idx = ar->base_offset + k * ar->dims[0].inc;
            v->elts[static_cast<size_t>(idx)] = args[2];
            heap_.write_barrier(v, args[2]);
            return SCM_UNSPECIFIED;
        }
        wrong_type_arg("vector-set!", 1, args[0], "vector");
    });

    define_proc("vector->list", 1, 0, false, [this, is_1d_zero_vec_array](const SCM* args, size_t) -> SCM {
        if (is_vector(args[0])) {
            auto* v = as_obj<VectorObj>(args[0]);
            SCM res = SCM_EOL;
            for (size_t i = v->elts.size(); i > 0; --i) res = cons(v->elts[i - 1], res);
            return res;
        }
        if (is_weak_vector(args[0])) {
            auto* v = as_obj<WeakVectorObj>(args[0]);
            SCM res = SCM_EOL;
            for (size_t i = v->elts.size(); i > 0; --i) res = cons(v->elts[i - 1], res);
            return res;
        }
        if (auto* ar = is_1d_zero_vec_array(args[0])) {
            auto* v = as_obj<VectorObj>(ar->base_vec);
            SCM res = SCM_EOL;
            for (int64_t i = ar->dims[0].ubnd; i >= 0; --i) {
                int64_t idx = ar->base_offset + i * ar->dims[0].inc;
                res = cons(v->elts[static_cast<size_t>(idx)], res);
            }
            return res;
        }
        wrong_type_arg("vector->list", 1, args[0], "vector");
    });

    define_proc("list->vector", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        int64_t n = scm_ilength(args[0]);
        if (n < 0) wrong_type_arg("list->vector", 1, args[0], "proper list");
        ScmRootVec elts(heap_);
        elts.vec.reserve(static_cast<size_t>(n));
        SCM cur = args[0];
        while (is_pair(cur)) {
            elts.push_back(car(cur));
            cur = cdr(cur);
        }
        return heap_.alloc_scm<VectorObj>(std::move(elts.vec));
    });

    define_proc("vector-fill!", 2, 0, false, [this, is_1d_zero_vec_array](const SCM* args, size_t) -> SCM {
        if (is_vector(args[0])) {
            auto* v = as_obj<VectorObj>(args[0]);
            for (SCM& e : v->elts) e = args[1];
            heap_.write_barrier(v, args[1]);
            return SCM_UNSPECIFIED;
        }
        if (is_weak_vector(args[0])) {
            auto* v = as_obj<WeakVectorObj>(args[0]);
            for (SCM& e : v->elts) e = args[1];
            heap_.write_barrier(v, args[1]);
            return SCM_UNSPECIFIED;
        }
        if (auto* ar = is_1d_zero_vec_array(args[0])) {
            auto* v = as_obj<VectorObj>(ar->base_vec);
            for (int64_t i = ar->dims[0].lbnd; i <= ar->dims[0].ubnd; ++i) {
                int64_t idx = ar->base_offset + i * ar->dims[0].inc;
                v->elts[static_cast<size_t>(idx)] = args[1];
            }
            heap_.write_barrier(v, args[1]);
            return SCM_UNSPECIFIED;
        }
        wrong_type_arg("vector-fill!", 1, args[0], "vector");
    });

    auto vec_elts_ptr = [this](SCM v, const char* name, int pos) -> std::vector<SCM>& {
        if (is_vector(v)) return as_obj<VectorObj>(v)->elts;
        if (is_weak_vector(v)) return as_obj<WeakVectorObj>(v)->elts;
        wrong_type_arg(name, pos, v, "vector");
    };

    define_proc("vector-copy", 1, 0, false, [this, vec_elts_ptr, is_1d_zero_vec_array](const SCM* args, size_t) -> SCM {
        if (auto* ar = is_1d_zero_vec_array(args[0])) {
            auto* v = as_obj<VectorObj>(ar->base_vec);
            int64_t len = ar->dims[0].ubnd < ar->dims[0].lbnd ? 0 : (ar->dims[0].ubnd - ar->dims[0].lbnd + 1);
            ScmRootVec out(heap_);
            out.vec.reserve(static_cast<size_t>(len));
            for (int64_t i = 0; i < len; ++i) {
                out.push_back(v->elts[static_cast<size_t>(ar->base_offset + i * ar->dims[0].inc)]);
            }
            return heap_.alloc_scm<VectorObj>(std::move(out.vec));
        }
        auto& elts = vec_elts_ptr(args[0], "vector-copy", 1);
        return heap_.alloc_scm<VectorObj>(elts);
    });

    define_proc("vector-move-left!", 5, 0, false, [this, vec_elts_ptr](const SCM* args, size_t) -> SCM {
        auto& e1_vec = vec_elts_ptr(args[0], "vector-move-left!", 1);
        auto& e2_vec = vec_elts_ptr(args[3], "vector-move-left!", 4);
        int64_t s1 = scm_to_int64(args[1], "vector-move-left!", 2);
        int64_t e1 = scm_to_int64(args[2], "vector-move-left!", 3);
        int64_t s2 = scm_to_int64(args[4], "vector-move-left!", 5);
        if (s1 < 0 || e1 < s1 || static_cast<size_t>(e1) > e1_vec.size() ||
            s2 < 0 || static_cast<size_t>(s2) > e2_vec.size() ||
            static_cast<size_t>(e1 - s1) > e2_vec.size() - static_cast<size_t>(s2)) {
            out_of_range("vector-move-left!", args[1]);
        }
        Obj* dst_obj = args[3].to_obj();
        for (int64_t i = s1, j = s2; i < e1; ++i, ++j) {
            SCM val = e1_vec[static_cast<size_t>(i)];
            e2_vec[static_cast<size_t>(j)] = val;
            heap_.write_barrier(dst_obj, val);
        }
        return SCM_UNSPECIFIED;
    });

    define_proc("vector-move-right!", 5, 0, false, [this, vec_elts_ptr](const SCM* args, size_t) -> SCM {
        auto& e1_vec = vec_elts_ptr(args[0], "vector-move-right!", 1);
        auto& e2_vec = vec_elts_ptr(args[3], "vector-move-right!", 4);
        int64_t s1 = scm_to_int64(args[1], "vector-move-right!", 2);
        int64_t e1 = scm_to_int64(args[2], "vector-move-right!", 3);
        int64_t s2 = scm_to_int64(args[4], "vector-move-right!", 5);
        if (s1 < 0 || e1 < s1 || static_cast<size_t>(e1) > e1_vec.size() ||
            s2 < 0 || static_cast<size_t>(s2) > e2_vec.size() ||
            static_cast<size_t>(e1 - s1) > e2_vec.size() - static_cast<size_t>(s2)) {
            out_of_range("vector-move-right!", args[1]);
        }
        int64_t len = e1 - s1;
        Obj* dst_obj = args[3].to_obj();
        for (int64_t i = e1 - 1, j = s2 + len - 1; i >= s1; --i, --j) {
            SCM val = e1_vec[static_cast<size_t>(i)];
            e2_vec[static_cast<size_t>(j)] = val;
            heap_.write_barrier(dst_obj, val);
        }
        return SCM_UNSPECIFIED;
    });

    // Weak vectors & weak alist vectors
    auto define_weaks = [this]() {
        constexpr int64_t MAX_WVEC_LEN = 1LL << 27;
        define_proc("make-weak-vector", 1, 1, false, [this](const SCM* args, size_t nargs) -> SCM {
            int64_t n = scm_to_int64(args[0], "make-weak-vector", 1);
            if (n < 0 || n > MAX_WVEC_LEN) out_of_range("make-weak-vector", args[0]);
            SCM fill = (nargs >= 2 && !args[1].is_undefined()) ? args[1] : SCM_BOOL_F;
            try {
                return heap_.alloc_scm<WeakVectorObj>(static_cast<size_t>(n), fill, WeakKind::Vector);
            } catch (const std::bad_alloc&) {
                out_of_range("make-weak-vector", args[0]);
            }
        });
        define_proc("weak-vector", 0, 0, true, [this](const SCM* args, size_t nargs) -> SCM {
            SCM lst = nargs > 0 ? args[0] : SCM_EOL;
            int64_t n = scm_ilength(lst);
            if (n < 0) wrong_type_arg("weak-vector", 1, lst, "list");
            SCM wv = heap_.alloc_scm<WeakVectorObj>(static_cast<size_t>(n), SCM_BOOL_F, WeakKind::Vector);
            auto* o = as_obj<WeakVectorObj>(wv);
            size_t i = 0;
            while (is_pair(lst)) { o->elts[i++] = car(lst); lst = cdr(lst); }
            return wv;
        });
        define_proc("list->weak-vector", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
            int64_t n = scm_ilength(args[0]);
            if (n < 0) wrong_type_arg("list->weak-vector", 1, args[0], "proper list");
            SCM wv = heap_.alloc_scm<WeakVectorObj>(static_cast<size_t>(n), SCM_BOOL_F, WeakKind::Vector);
            auto* o = as_obj<WeakVectorObj>(wv);
            SCM lst = args[0];
            size_t i = 0;
            while (is_pair(lst)) { o->elts[i++] = car(lst); lst = cdr(lst); }
            return wv;
        });
        define_proc("weak-vector?", 1, 0, false, [](const SCM* args, size_t) -> SCM {
            return SCM::from_bool(is_weak_vector(args[0]) && as_obj<WeakVectorObj>(args[0])->kind == WeakKind::Vector);
        });
        auto reg_alist_vec = [this](const std::string& name, WeakKind wk) {
            define_proc("make-" + name, 1, 0, false, [this, name, wk](const SCM* args, size_t) -> SCM {
                int64_t n = scm_to_int64(args[0], ("make-" + name).c_str(), 1);
                if (n < 0 || n > MAX_WVEC_LEN) out_of_range(("make-" + name).c_str(), args[0]);
                try {
                    return heap_.alloc_scm<WeakVectorObj>(static_cast<size_t>(n), SCM_EOL, wk);
                } catch (const std::bad_alloc&) {
                    out_of_range(("make-" + name).c_str(), args[0]);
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
