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
#include "guile_cpp/checked_ops.hpp"
#include <algorithm>
#include <unordered_set>
#include <vector>

namespace guile {

static void validate_sort_less(VM& v, SCM less, const char* sname, int pos) {
    require_procedure_arity(v, less, 2, sname, pos, false);
}

void VM::init_sort() {
    // Pure C++ leaf validation / extraction / writeback helpers for call/cc-reentrant
    // Scheme sort / sort! / stable-sort / stable-sort! / restricted-vector-sort! /
    // sorted? / merge / merge! (installed in init_core_ho_scheme_prims).

    define_proc("%sort-prepare", 5, 0, false, [this](const SCM* a, size_t) -> SCM {
        // (%sort-prepare seq less destructive? is-sorted? subr-str)
        // Returns #f if seq is '(), else (smode len cell-mode? . items)
        SCM seq = a[0], less = a[1];
        bool destructive = a[2].is_true();
        bool is_sorted_q = a[3].is_true();
        std::string sname = is_string(a[4]) ? as_obj<StringObj>(a[4])->to_std_string() : std::string("sort");
        validate_sort_less(*this, less, sname.c_str(), 2);

        if (seq.is_null()) return SCM_BOOL_F;

        HandleScope hs(heap_);
        Handle h_seq = hs.create(seq);
        Handle h_items = hs.create(SCM_EOL);
        Handle h_elt = hs.create(SCM_EOL);
        size_t len = 0;
        int smode = 0;
        bool cell_mode = false;
        if (is_pair(seq)) {
            int64_t il = scm_ilength(seq);
            if (il < 0) wrong_type_arg(sname.c_str(), 1, seq, "proper list");
            len = static_cast<size_t>(il);
            smode = destructive ? 1 : 0;
            cell_mode = destructive && !is_sorted_q;
            Handle h_head = hs.create(SCM_EOL);
            Handle h_tail = hs.create(SCM_EOL);
            Handle h_p = hs.create(seq);
            Handle h_cell = hs.create(SCM_EOL);
            for (; is_pair(h_p.get()); h_p.set(cdr(h_p.get()))) {
                h_elt.set(cell_mode ? h_p.get() : car(h_p.get()));
                h_cell.set(cons(h_elt, SCM_EOL_R));
                if (h_head.get().is_null()) { h_head.set(h_cell.get()); h_tail.set(h_cell.get()); }
                else { set_cdr(h_tail, h_cell); h_tail.set(h_cell.get()); }
            }
            h_items.set(h_head.get());
        } else if (is_vector(seq)) {
            len = as_obj<VectorObj>(seq)->elts.size();
            smode = destructive ? 3 : 2;
            for (size_t i = len; i > 0; --i) {
                h_elt.set(as_obj<VectorObj>(h_seq.get())->elts[i - 1]);
                h_items.set(cons(h_elt, h_items));
            }
        } else if (is_weak_vector(seq)) {
            len = as_obj<WeakVectorObj>(seq)->elts.size();
            smode = destructive ? 12 : 2;
            for (size_t i = len; i > 0; --i) {
                h_elt.set(as_obj<WeakVectorObj>(h_seq.get())->elts[i - 1]);
                h_items.set(cons(h_elt, h_items));
            }
        } else if (is_uniform_vector(seq)) {
            len = as_obj<UniformVectorObj>(seq)->length;
            smode = destructive ? 5 : 4;
            for (size_t i = len; i > 0; --i) {
                h_elt.set(uniform_vector_ref(as_obj<UniformVectorObj>(h_seq.get()), i - 1));
                h_items.set(cons(h_elt, h_items));
            }
        } else if (is_array(seq)) {
            auto* ar = as_obj<ArrayObj>(seq);
            if (ar->enclosed) {
                wrong_type_arg(sname.c_str(), 1, seq, "non-enclosed array");
            }
            if (ar->dims.size() != 1 || (!is_vector(ar->base_vec) && !is_weak_vector(ar->base_vec) && !is_uniform_vector(ar->base_vec))) {
                wrong_type_arg(sname.c_str(), 1, seq, "list or vector");
            }
            __int128 alen128 = (ar->dims[0].ubnd < ar->dims[0].lbnd)
                ? 0 : (static_cast<__int128>(ar->dims[0].ubnd) - static_cast<__int128>(ar->dims[0].lbnd) + 1);
            if (alen128 > (1LL << 26)) out_of_range(sname.c_str(), seq);
            int64_t alen = static_cast<int64_t>(alen128);
            len = static_cast<size_t>(alen);
            int64_t base_off = ar->base_offset;
            int64_t inc = ar->dims[0].inc;
            Handle h_base = hs.create(ar->base_vec);
            if (is_vector(h_base.get())) {
                smode = destructive ? 7 : 6;
                for (int64_t i = alen - 1; i >= 0; --i) {
                    __int128 pos = static_cast<__int128>(base_off) + static_cast<__int128>(i) * static_cast<__int128>(inc);
                    auto* vo = as_obj<VectorObj>(h_base.get());
                    if (pos < 0 || static_cast<size_t>(pos) >= vo->elts.size()) out_of_range(sname.c_str(), h_seq.get());
                    h_elt.set(vo->elts[static_cast<size_t>(pos)]);
                    h_items.set(cons(h_elt, h_items));
                }
            } else if (is_weak_vector(h_base.get())) {
                smode = destructive ? 13 : 6;
                for (int64_t i = alen - 1; i >= 0; --i) {
                    __int128 pos = static_cast<__int128>(base_off) + static_cast<__int128>(i) * static_cast<__int128>(inc);
                    auto* wv = as_obj<WeakVectorObj>(h_base.get());
                    if (pos < 0 || static_cast<size_t>(pos) >= wv->elts.size()) out_of_range(sname.c_str(), h_seq.get());
                    h_elt.set(wv->elts[static_cast<size_t>(pos)]);
                    h_items.set(cons(h_elt, h_items));
                }
            } else {
                smode = destructive ? 9 : 8;
                for (int64_t i = alen - 1; i >= 0; --i) {
                    __int128 pos = static_cast<__int128>(base_off) + static_cast<__int128>(i) * static_cast<__int128>(inc);
                    auto* uv = as_obj<UniformVectorObj>(h_base.get());
                    if (pos < 0 || static_cast<size_t>(pos) >= uv->length) out_of_range(sname.c_str(), h_seq.get());
                    h_elt.set(uniform_vector_ref(uv, static_cast<size_t>(pos)));
                    h_items.set(cons(h_elt, h_items));
                }
            }
        } else {
            wrong_type_arg(sname.c_str(), 1, seq, "list or vector");
        }
        Handle h_tail3 = hs.create(cons(imm_bool(cell_mode), h_items));
        Handle h_len = hs.create(make_uinteger(len));
        Handle h_tail2 = hs.create(cons(h_len, h_tail3));
        return cons(imm_fixnum(smode), h_tail2);
    });

    define_proc("%sort-prepare-restricted", 4, 0, false, [this](const SCM* a, size_t) -> SCM {
        // (%sort-prepare-restricted vec less start end) -> #f if len <= 1, else (len . items)
        SCM vec = a[0], less = a[1];
        enum class RKind { None, Vec, WeakVec, UVec };
        RKind rk = RKind::None;
        SCM base_scm = SCM_BOOL_F;
        int64_t voff = 0, vinc = 1;
        __int128 vlen128 = 0;
        if (is_vector(vec)) {
            rk = RKind::Vec;
            base_scm = vec;
            vlen128 = static_cast<__int128>(as_obj<VectorObj>(vec)->elts.size());
        } else if (is_weak_vector(vec)) {
            rk = RKind::WeakVec;
            base_scm = vec;
            vlen128 = static_cast<__int128>(as_obj<WeakVectorObj>(vec)->elts.size());
        } else if (is_uniform_vector(vec)) {
            rk = RKind::UVec;
            base_scm = vec;
            vlen128 = static_cast<__int128>(as_obj<UniformVectorObj>(vec)->length);
        } else if (is_array(vec)) {
            auto* ar = as_obj<ArrayObj>(vec);
            if (ar->enclosed) wrong_type_arg("restricted-vector-sort!", 1, vec, "non-enclosed array");
            if (ar->dims.size() == 1) {
                __int128 alen128 = (ar->dims[0].ubnd < ar->dims[0].lbnd)
                    ? 0 : (static_cast<__int128>(ar->dims[0].ubnd) - static_cast<__int128>(ar->dims[0].lbnd) + 1);
                if (is_vector(ar->base_vec)) {
                    rk = RKind::Vec;
                    base_scm = ar->base_vec;
                    voff = ar->base_offset;
                    vinc = ar->dims[0].inc;
                    vlen128 = alen128;
                } else if (is_weak_vector(ar->base_vec)) {
                    rk = RKind::WeakVec;
                    base_scm = ar->base_vec;
                    voff = ar->base_offset;
                    vinc = ar->dims[0].inc;
                    vlen128 = alen128;
                } else if (is_uniform_vector(ar->base_vec)) {
                    rk = RKind::UVec;
                    base_scm = ar->base_vec;
                    voff = ar->base_offset;
                    vinc = ar->dims[0].inc;
                    vlen128 = alen128;
                }
            }
        }
        if (rk == RKind::None) wrong_type_arg("restricted-vector-sort!", 1, vec, "vector");
        validate_sort_less(*this, less, "restricted-vector-sort!", 2);
        int64_t start = scm_to_int64(a[2], "restricted-vector-sort!", 3);
        int64_t end = scm_to_int64(a[3], "restricted-vector-sort!", 4);
        if (start < 0 || static_cast<__int128>(start) > vlen128) {
            out_of_range("restricted-vector-sort!", a[2]);
        }
        if (end < start || static_cast<__int128>(end) > vlen128) {
            out_of_range("restricted-vector-sort!", a[3]);
        }
        __int128 len128 = static_cast<__int128>(end) - static_cast<__int128>(start);
        if (len128 > (1LL << 26)) out_of_range("restricted-vector-sort!", a[3]);
        size_t len = static_cast<size_t>(len128);
        if (len <= 1) return SCM_BOOL_F;
        HandleScope hs(heap_);
        Handle h_base = hs.create(base_scm);
        Handle h_items = hs.create(SCM_EOL);
        Handle h_elt = hs.create(SCM_EOL);
        for (int64_t i = end - 1; i >= start; --i) {
            __int128 pos = static_cast<__int128>(voff) + static_cast<__int128>(i) * static_cast<__int128>(vinc);
            if (rk == RKind::Vec) {
                auto* vo = as_obj<VectorObj>(h_base.get());
                if (pos < 0 || pos >= static_cast<__int128>(vo->elts.size())) out_of_range("restricted-vector-sort!", a[2]);
                h_elt.set(vo->elts[static_cast<size_t>(pos)]);
                h_items.set(cons(h_elt, h_items));
            } else if (rk == RKind::WeakVec) {
                auto* wv = as_obj<WeakVectorObj>(h_base.get());
                if (pos < 0 || pos >= static_cast<__int128>(wv->elts.size())) out_of_range("restricted-vector-sort!", a[2]);
                h_elt.set(wv->elts[static_cast<size_t>(pos)]);
                h_items.set(cons(h_elt, h_items));
            } else {
                auto* uv = as_obj<UniformVectorObj>(h_base.get());
                if (pos < 0 || pos >= static_cast<__int128>(uv->length)) out_of_range("restricted-vector-sort!", a[2]);
                h_elt.set(uniform_vector_ref(uv, static_cast<size_t>(pos)));
                h_items.set(cons(h_elt, h_items));
            }
        }
        Handle h_len = hs.create(make_uinteger(len));
        return cons(h_len, h_items);
    });

    define_proc("%sort-prepare-merge", 5, 0, false, [this](const SCM* a, size_t) -> SCM {
        // (%sort-prepare-merge l1 l2 less destructive? subr-str)
        // Validates args; returns (m1 . m2) where elements are original cons cells if destructive?
        SCM l1 = a[0], l2 = a[1], less = a[2];
        bool cell_mode = a[3].is_true();
        std::string sname = is_string(a[4]) ? as_obj<StringObj>(a[4])->to_std_string() : std::string("merge");
        if (scm_ilength(l1) < 0) wrong_type_arg(sname.c_str(), 1, l1, "proper list");
        if (scm_ilength(l2) < 0) wrong_type_arg(sname.c_str(), 2, l2, "proper list");
        validate_sort_less(*this, less, sname.c_str(), 3);
        if (l1.is_null() || l2.is_null()) return SCM_BOOL_F;
        if (!cell_mode) {
            auto snapshot_vals = [this](SCM lst) -> SCM {
                HandleScope hs(heap_);
                Handle h_h = hs.create(SCM_EOL);
                Handle h_t = hs.create(SCM_EOL);
                Handle h_cur = hs.create(lst);
                Handle h_elt = hs.create(SCM_EOL);
                while (is_pair(h_cur.get())) {
                    h_elt.set(car(h_cur.get()));
                    h_cur.set(cdr(h_cur.get()));
                    SCM nc = cons(h_elt, SCM_EOL_R);
                    if (h_h.get().is_null()) { h_h.set(nc); h_t.set(nc); }
                    else { set_cdr(h_t, RootedScm::from_rooted(nc)); h_t.set(nc); }
                }
                return h_h.get();
            };
            HandleScope hs(heap_);
            Handle h_l2 = hs.create(l2);
            Handle h_s1 = hs.create(snapshot_vals(l1));
            Handle h_s2 = hs.create(snapshot_vals(h_l2.get()));
            return cons(h_s1, h_s2);
        }
        // No-GC pass: detect any cons cells in l2 that alias cells in l1 so
        // destructive merge! never links the same pair twice (dropping elements or cycling).
        std::unordered_set<uint64_t> l1_bits;
        for (SCM p = l1; is_pair(p); p = cdr(p)) l1_bits.insert(p.bits);
        std::vector<uint8_t> dup_l2;
        bool any_dup = false;
        for (SCM p = l2; is_pair(p); p = cdr(p)) {
            uint8_t d = l1_bits.count(p.bits) ? 1 : 0;
            if (d) any_dup = true;
            dup_l2.push_back(d);
        }
        auto snapshot_cells = [this](SCM lst, const std::vector<uint8_t>* dups) -> SCM {
            HandleScope hs(heap_);
            Handle h_h = hs.create(SCM_EOL);
            Handle h_t = hs.create(SCM_EOL);
            Handle h_p = hs.create(lst);
            Handle h_cell = hs.create(SCM_EOL);
            Handle h_car = hs.create(SCM_EOL);
            Handle h_c = hs.create(SCM_EOL);
            size_t idx = 0;
            for (; is_pair(h_p.get()); h_p.set(cdr(h_p.get())), ++idx) {
                if (dups && idx < dups->size() && (*dups)[idx]) {
                    h_car.set(car(h_p.get()));
                    h_cell.set(cons(h_car, SCM_EOL_R));
                } else {
                    h_cell.set(h_p.get());
                }
                h_c.set(cons(h_cell, SCM_EOL_R));
                if (h_h.get().is_null()) { h_h.set(h_c.get()); h_t.set(h_c.get()); }
                else { set_cdr(h_t, h_c); h_t.set(h_c.get()); }
            }
            return h_h.get();
        };
        HandleScope hs(heap_);
        Handle h_l2 = hs.create(l2);
        Handle h_m1 = hs.create(snapshot_cells(l1, nullptr));
        Handle h_m2 = hs.create(snapshot_cells(h_l2.get(), any_dup ? &dup_l2 : nullptr));
        return cons(h_m1, h_m2);
    });

    define_proc("%sort-finish!", 4, 0, false, [this](const SCM* a, size_t) -> SCM {
        // (%sort-finish! seq smode start-off sorted)
        SCM seq = a[0];
        int64_t smode = scm_to_int64(a[1], "%sort-finish!", 2);
        int64_t start_off = scm_to_int64(a[2], "%sort-finish!", 3);
        if (start_off < 0) out_of_range("%sort-finish!", a[2]);
        SCM sorted = a[3];
        int64_t slen = scm_ilength(sorted);
        if (slen < 0) wrong_type_arg("%sort-finish!", 4, sorted, "proper list");
        switch (smode) {
        case 0:
            return sorted;
        case 1:
        case 11: {
            if (!is_pair(sorted)) return SCM_EOL;
            // Pre-validate all elements are pairs BEFORE mutating any cdr (atomic on throw)
            for (SCM s = sorted; is_pair(s); s = cdr(s)) {
                if (!is_pair(car(s))) wrong_type_arg("%sort-finish!", 4, car(s), "pair");
            }
            HandleScope hs(heap_);
            Handle h_head = hs.create(car(sorted));
            Handle h_prev = hs.create(h_head.get());
            Handle h_cell = hs.create(SCM_EOL);
            for (SCM s = cdr(sorted); is_pair(s); s = cdr(s)) {
                h_cell.set(car(s));
                set_cdr(h_prev, h_cell);
                h_prev.set(h_cell.get());
            }
            set_cdr(h_prev, SCM_EOL_R);
            return h_head.get();
        }
        case 2:
        case 6: {
            ScmRootVec out(heap_);
            for (SCM s = sorted; is_pair(s); s = cdr(s)) out.push_back(car(s));
            return heap_.alloc_vector(out);
        }
        case 3: {
            if (!is_vector(seq)) wrong_type_arg("%sort-finish!", 1, seq, "vector");
            auto* vo = as_obj<VectorObj>(seq);
            size_t i = 0;
            for (SCM s = sorted; is_pair(s) && i < vo->elts.size(); s = cdr(s), ++i) {
                vo->elts.set(heap_, vo, i, car(s));
            }
            return seq;
        }
        case 4:
        case 8: {
            UniformType ut;
            if (is_uniform_vector(seq)) {
                ut = as_obj<UniformVectorObj>(seq)->utype;
            } else if (is_array(seq) && is_uniform_vector(as_obj<ArrayObj>(seq)->base_vec)) {
                ut = as_obj<UniformVectorObj>(as_obj<ArrayObj>(seq)->base_vec)->utype;
            } else {
                wrong_type_arg("%sort-finish!", 1, seq, "uniform vector");
            }
            size_t n = static_cast<size_t>(slen);
            HandleScope hs(heap_);
            Handle h_sorted = hs.create(sorted);
            Handle h_nuv = hs.create(heap_.alloc_scm<UniformVectorObj>(ut, n));
            auto* nuv = as_obj<UniformVectorObj>(h_nuv.get());
            size_t i = 0;
            for (SCM s = h_sorted.get(); is_pair(s) && i < n; s = cdr(s), ++i) {
                uniform_vector_set(nuv, i, car(s));
            }
            return h_nuv.get();
        }
        case 5: {
            if (!is_uniform_vector(seq)) wrong_type_arg("%sort-finish!", 1, seq, "uniform vector");
            auto* uv = as_obj<UniformVectorObj>(seq);
            size_t i = 0;
            for (SCM s = sorted; is_pair(s) && i < uv->length; s = cdr(s), ++i) {
                uniform_vector_set(uv, i, car(s));
            }
            return seq;
        }
        case 7: {
            if (!is_array(seq)) wrong_type_arg("%sort-finish!", 1, seq, "array");
            auto* ar = as_obj<ArrayObj>(seq);
            if (ar->enclosed) wrong_type_arg("%sort-finish!", 1, seq, "non-enclosed array");
            if (ar->dims.size() != 1 || !is_vector(ar->base_vec)) wrong_type_arg("%sort-finish!", 1, seq, "rank-1 vector array");
            auto* vo = as_obj<VectorObj>(ar->base_vec);
            __int128 alen128 = (ar->dims[0].ubnd < ar->dims[0].lbnd)
                ? 0 : (static_cast<__int128>(ar->dims[0].ubnd) - static_cast<__int128>(ar->dims[0].lbnd) + 1);
            __int128 i = 0;
            for (SCM s = sorted; is_pair(s) && i < alen128; s = cdr(s), ++i) {
                __int128 pos = static_cast<__int128>(ar->base_offset) + i * static_cast<__int128>(ar->dims[0].inc);
                if (pos < 0 || pos >= static_cast<__int128>(vo->elts.size())) out_of_range("%sort-finish!", seq);
                size_t idx = static_cast<size_t>(pos);
                vo->elts.set(heap_, vo, idx, car(s));
            }
            return seq;
        }
        case 9: {
            if (!is_array(seq)) wrong_type_arg("%sort-finish!", 1, seq, "array");
            auto* ar = as_obj<ArrayObj>(seq);
            if (ar->enclosed) wrong_type_arg("%sort-finish!", 1, seq, "non-enclosed array");
            if (ar->dims.size() != 1 || !is_uniform_vector(ar->base_vec)) wrong_type_arg("%sort-finish!", 1, seq, "rank-1 uniform array");
            auto* uv = as_obj<UniformVectorObj>(ar->base_vec);
            __int128 alen128 = (ar->dims[0].ubnd < ar->dims[0].lbnd)
                ? 0 : (static_cast<__int128>(ar->dims[0].ubnd) - static_cast<__int128>(ar->dims[0].lbnd) + 1);
            __int128 i = 0;
            for (SCM s = sorted; is_pair(s) && i < alen128; s = cdr(s), ++i) {
                __int128 pos = static_cast<__int128>(ar->base_offset) + i * static_cast<__int128>(ar->dims[0].inc);
                if (pos < 0 || pos >= static_cast<__int128>(uv->length)) out_of_range("%sort-finish!", seq);
                uniform_vector_set(uv, static_cast<size_t>(pos), car(s));
            }
            return seq;
        }
        case 10: {
            if (is_vector(seq)) {
                auto* vo = as_obj<VectorObj>(seq);
                size_t i = static_cast<size_t>(start_off);
                for (SCM s = sorted; is_pair(s) && i < vo->elts.size(); s = cdr(s), ++i) {
                    vo->elts.set(heap_, vo, i, car(s));
                }
            } else if (is_weak_vector(seq)) {
                auto* wv = as_obj<WeakVectorObj>(seq);
                size_t i = static_cast<size_t>(start_off);
                for (SCM s = sorted; is_pair(s) && i < wv->elts.size(); s = cdr(s), ++i) {
                    wv->elts.set(heap_, wv, i, car(s));
                }
            } else if (is_uniform_vector(seq)) {
                auto* uv = as_obj<UniformVectorObj>(seq);
                size_t i = static_cast<size_t>(start_off);
                for (SCM s = sorted; is_pair(s) && i < uv->length; s = cdr(s), ++i) {
                    uniform_vector_set(uv, i, car(s));
                }
            } else if (is_array(seq)) {
                auto* ar = as_obj<ArrayObj>(seq);
                if (ar->enclosed) wrong_type_arg("%sort-finish!", 1, seq, "non-enclosed array");
                if (ar->dims.size() != 1 ||
                    (!is_vector(ar->base_vec) && !is_weak_vector(ar->base_vec) && !is_uniform_vector(ar->base_vec))) {
                    wrong_type_arg("%sort-finish!", 1, seq, "rank-1 vector array");
                }
                __int128 alen128 = (ar->dims[0].ubnd < ar->dims[0].lbnd)
                    ? 0 : (static_cast<__int128>(ar->dims[0].ubnd) - static_cast<__int128>(ar->dims[0].lbnd) + 1);
                __int128 i = start_off;
                if (is_vector(ar->base_vec)) {
                    auto* vo = as_obj<VectorObj>(ar->base_vec);
                    for (SCM s = sorted; is_pair(s) && i < alen128; s = cdr(s), ++i) {
                        __int128 pos = static_cast<__int128>(ar->base_offset) + i * static_cast<__int128>(ar->dims[0].inc);
                        if (pos < 0 || pos >= static_cast<__int128>(vo->elts.size())) out_of_range("%sort-finish!", seq);
                        size_t idx = static_cast<size_t>(pos);
                        vo->elts.set(heap_, vo, idx, car(s));
                    }
                } else if (is_weak_vector(ar->base_vec)) {
                    auto* wv = as_obj<WeakVectorObj>(ar->base_vec);
                    for (SCM s = sorted; is_pair(s) && i < alen128; s = cdr(s), ++i) {
                        __int128 pos = static_cast<__int128>(ar->base_offset) + i * static_cast<__int128>(ar->dims[0].inc);
                        if (pos < 0 || pos >= static_cast<__int128>(wv->elts.size())) out_of_range("%sort-finish!", seq);
                        size_t idx = static_cast<size_t>(pos);
                        wv->elts.set(heap_, wv, idx, car(s));
                    }
                } else {
                    auto* uv = as_obj<UniformVectorObj>(ar->base_vec);
                    for (SCM s = sorted; is_pair(s) && i < alen128; s = cdr(s), ++i) {
                        __int128 pos = static_cast<__int128>(ar->base_offset) + i * static_cast<__int128>(ar->dims[0].inc);
                        if (pos < 0 || pos >= static_cast<__int128>(uv->length)) out_of_range("%sort-finish!", seq);
                        uniform_vector_set(uv, static_cast<size_t>(pos), car(s));
                    }
                }
            } else {
                wrong_type_arg("%sort-finish!", 1, seq, "vector");
            }
            return SCM_UNSPECIFIED;
        }
        case 12: {
            if (!is_weak_vector(seq)) wrong_type_arg("%sort-finish!", 1, seq, "weak vector");
            auto* wv = as_obj<WeakVectorObj>(seq);
            size_t i = 0;
            for (SCM s = sorted; is_pair(s) && i < wv->elts.size(); s = cdr(s), ++i) {
                wv->elts.set(heap_, wv, i, car(s));
            }
            return seq;
        }
        case 13: {
            if (!is_array(seq)) wrong_type_arg("%sort-finish!", 1, seq, "array");
            auto* ar = as_obj<ArrayObj>(seq);
            if (ar->enclosed) wrong_type_arg("%sort-finish!", 1, seq, "non-enclosed array");
            if (ar->dims.size() != 1 || !is_weak_vector(ar->base_vec)) wrong_type_arg("%sort-finish!", 1, seq, "rank-1 weak-vector array");
            auto* wv = as_obj<WeakVectorObj>(ar->base_vec);
            __int128 alen128 = (ar->dims[0].ubnd < ar->dims[0].lbnd)
                ? 0 : (static_cast<__int128>(ar->dims[0].ubnd) - static_cast<__int128>(ar->dims[0].lbnd) + 1);
            __int128 i = 0;
            for (SCM s = sorted; is_pair(s) && i < alen128; s = cdr(s), ++i) {
                __int128 pos = static_cast<__int128>(ar->base_offset) + i * static_cast<__int128>(ar->dims[0].inc);
                if (pos < 0 || pos >= static_cast<__int128>(wv->elts.size())) out_of_range("%sort-finish!", seq);
                size_t idx = static_cast<size_t>(pos);
                wv->elts.set(heap_, wv, idx, car(s));
            }
            return seq;
        }
        default:
            return sorted;
        }
    });
}

} // namespace guile
