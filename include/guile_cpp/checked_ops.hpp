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

// Shared overflow-checked arithmetic, list/procedure validators, and array domain
// matching primitives used across arrays, strings, SRFI-1/13, and eval.

#include "guile_cpp/vm.hpp"
#include <cstdint>
#include <limits>
#include <vector>

namespace guile {

// Overflow-safe span length for inclusive integer bounds [lbnd, ubnd].
// Returns false if the span overflows int64_t or exceeds max_span.
// If ubnd < lbnd, sets out = 0 and returns true.
inline bool checked_span_len(int64_t lbnd, int64_t ubnd, int64_t& out,
                             int64_t max_span = std::numeric_limits<int64_t>::max()) noexcept {
    if (ubnd < lbnd) {
        out = 0;
        return true;
    }
    __int128 span = static_cast<__int128>(ubnd) - static_cast<__int128>(lbnd) + 1;
    if (span < 0 || span > static_cast<__int128>(max_span)) return false;
    out = static_cast<int64_t>(span);
    return true;
}

// Overflow-safe non-negative multiplication bounded by cap.
inline bool checked_mul_cap(int64_t a, int64_t b, int64_t cap, int64_t& out) noexcept {
    if (a < 0 || b < 0) return false;
    __int128 prod = static_cast<__int128>(a) * static_cast<__int128>(b);
    if (prod > static_cast<__int128>(cap)) return false;
    out = static_cast<int64_t>(prod);
    return true;
}

// Overflow-safe signed int64 addition / multiplication.
inline bool checked_add_i64(int64_t a, int64_t b, int64_t& out) noexcept {
    __int128 sum = static_cast<__int128>(a) + static_cast<__int128>(b);
    if (sum < std::numeric_limits<int64_t>::min() || sum > std::numeric_limits<int64_t>::max()) return false;
    out = static_cast<int64_t>(sum);
    return true;
}

inline bool checked_mul_i64(int64_t a, int64_t b, int64_t& out) noexcept {
    __int128 prod = static_cast<__int128>(a) * static_cast<__int128>(b);
    if (prod < std::numeric_limits<int64_t>::min() || prod > std::numeric_limits<int64_t>::max()) return false;
    out = static_cast<int64_t>(prod);
    return true;
}

// Validates that an SCM integer fits in C `int`; throws wrong-type-arg or out-of-range.
inline int scm_to_c_int_checked(VM& v, SCM x, const char* subr, int pos) {
    int64_t val = scm_to_int64(x, subr, pos);
    if (val < std::numeric_limits<int>::min() || val > std::numeric_limits<int>::max()) {
        v.out_of_range(subr, x);
    }
    return static_cast<int>(val);
}

// Extracts an SCM string as a NUL-free std::string for C/POSIX APIs; throws wrong-type-arg or misc-error.
inline std::string scm_to_cstr_no_nul(VM& v, SCM x, const char* subr, int pos) {
    if (!is_string(x)) v.wrong_type_arg(subr, pos, x, "string");
    PinnedStringView psv(x);
    auto sv = psv.view();
    if (sv.find('\0') != std::string_view::npos) {
        HandleScope hs(v.heap());
        Handle h_x = hs.create(x);
        v.misc_error(subr, "string contains #\\nul character: ~S", v.list1(h_x));
    }
    return std::string(sv);
}

// Validates that an SCM integer index lies in [0, len); throws wrong-type-arg or out-of-range.
inline size_t require_index_in_range(VM& v, SCM idx_scm, size_t len, const char* subr, int pos) {
    int64_t k = scm_to_int64(idx_scm, subr, pos);
    if (k < 0 || static_cast<size_t>(k) >= len) v.out_of_range(subr, idx_scm);
    return static_cast<size_t>(k);
}

// Floyd cycle-checked proper list validation; returns exact length or throws wrong-type-arg.
inline size_t require_proper_list(VM& v, SCM lst, const char* subr, int pos) {
    int64_t n = scm_ilength(lst);
    if (n < 0) v.wrong_type_arg(subr, pos, lst, "proper list");
    return static_cast<size_t>(n);
}

struct ProcArity {
    int req = 0;
    int opt = 0;
    bool rst = false;
    bool known = false;
    bool accepts(int arity) const noexcept {
        if (!known) return true;
        return arity >= req && (rst || arity <= req + opt);
    }
};

inline ProcArity get_procedure_arity(SCM proc) noexcept {
    SCM fn = proc;
    for (int hop = 0; is_proc_with_setter(fn) && hop < 256; ++hop) {
        fn = as_obj<ProcWithSetterObj>(fn)->getter;
    }
    if (is_closure(fn)) {
        auto* c = as_obj<ClosureObj>(fn);
        if (is_bytecode(c->bytecode)) {
            auto* b = as_obj<BytecodeObj>(c->bytecode);
            return ProcArity{b->arity_req, 0, b->has_rest, true};
        }
        int req = 0;
        SCM slow = c->get_formals();
        SCM fast = slow;
        while (is_pair(fast)) {
            ++req;
            fast = cdr(fast);
            if (!is_pair(fast)) break;
            ++req;
            fast = cdr(fast);
            slow = cdr(slow);
            if (fast == slow) return ProcArity{req, 0, true, false};
        }
        return ProcArity{req, 0, !fast.is_null(), true};
    }
    if (is_subr(fn)) {
        auto* s0 = as_obj<SubrObj>(fn);
        return ProcArity{s0->req, s0->opt, s0->rst, true};
    }
    return ProcArity{};
}

// Validates that proc is a procedure accepting `arity` arguments.
inline void require_procedure_arity(VM& v, SCM proc, int arity, const char* subr, int pos,
                                    bool use_wrong_num_args = false) {
    if (!v.is_procedure(proc)) {
        v.wrong_type_arg(subr, pos, proc, "procedure");
    }
    ProcArity pa = get_procedure_arity(proc);
    if (!pa.accepts(arity)) {
        if (use_wrong_num_args) {
            v.wrong_num_args(subr);
        } else {
            static const char* const kArityDesc[] = {
                "0-argument procedure", "1-argument procedure", "2-argument procedure", "3-argument procedure"
            };
            const char* desc = (arity >= 0 && arity <= 3) ? kArityDesc[arity] : "procedure with matching arity";
            v.wrong_type_arg(subr, pos, proc, desc);
        }
    }
}

// Validates that proc is a procedure accepting 1 argument (even if invoked 0 times).
inline void require_1arg_procedure(VM& v, SCM proc, const char* subr, int pos) {
    require_procedure_arity(v, proc, 1, subr, pos, false);
}

// GNU Guile 1.8.8 (scm_ra_matchp): rank-1 equal-length shifted-bound matching applies
// when both arrays are direct 1D vectors/strings/bitvectors/uniform-vectors OR 1D
// non-enclosed ArrayObj backed by VectorObj / WeakVectorObj / UniformVectorObj
// (NOT ArrayObj backed by StringObj `'a` or BitVectorObj `'b`).
inline bool is_1d_shiftable_array(SCM x) noexcept {
    if (is_vector(x) || is_weak_vector(x) || is_string(x) || is_bitvector(x) || is_uniform_vector(x)) {
        return true;
    }
    if (is_array(x)) {
        auto* ar = as_obj<ArrayObj>(x);
        return !ar->enclosed && ar->dims.size() == 1 &&
               (is_vector(ar->base_vec) || is_weak_vector(ar->base_vec) || is_uniform_vector(ar->base_vec));
    }
    return false;
}

// Canonical GNU Guile 1.8.8 (scm_ra_matchp) array domain matcher shared by
// array-copy!, array-map!, and array-for-each:
//   - Ranks must match.
//   - Rank-1 equal-length arrays match regardless of lower bound (shifted 1D vectors/strings).
//   - Rank >= 2 (or unequal-length rank-1): every non-empty lead dimension [lbnd, ubnd]
//     must lie inside other's [lbnd, ubnd], and other_off is adjusted by
//     (lead.lbnd - other.lbnd) * other.inc.
inline void match_array_domain(VM& v,
                               const std::vector<ArrayDim>& lead_dims,
                               const std::vector<ArrayDim>& other_dims,
                               int64_t& other_off,
                               const char* subr,
                               SCM err_arg,
                               bool subrange_out_of_range = false,
                               bool allow_shifted_1d = true) {
    if (lead_dims.size() != other_dims.size()) {
        v.misc_error(subr, "arrays have different ranks");
    }
    for (size_t d = 0; d < lead_dims.size(); ++d) {
        int64_t len_lead = 0;
        int64_t len_other = 0;
        if (!checked_span_len(lead_dims[d].lbnd, lead_dims[d].ubnd, len_lead) ||
            !checked_span_len(other_dims[d].lbnd, other_dims[d].ubnd, len_other)) {
            v.out_of_range(subr, err_arg);
        }
        if (len_lead == 0) continue;
        if (allow_shifted_1d && lead_dims.size() == 1 && len_lead == len_other) {
            // GNU Guile 1.8.8: rank-1 equal-length general/numeric arrays match regardless of lower bound!
            continue;
        }
        if (len_lead > len_other) {
            v.misc_error(subr, "arrays have different dimensions");
        }
        if (lead_dims[d].lbnd < other_dims[d].lbnd || lead_dims[d].ubnd > other_dims[d].ubnd) {
            if (subrange_out_of_range && len_lead != len_other) {
                v.out_of_range(subr, err_arg);
            }
            v.misc_error(subr, "arrays have different dimensions");
        }
        __int128 adj = (static_cast<__int128>(lead_dims[d].lbnd) - static_cast<__int128>(other_dims[d].lbnd)) *
                       static_cast<__int128>(other_dims[d].inc);
        __int128 next_off = static_cast<__int128>(other_off) + adj;
        if (next_off < std::numeric_limits<int64_t>::min() ||
            next_off > std::numeric_limits<int64_t>::max()) {
            v.out_of_range(subr, err_arg);
        }
        other_off = static_cast<int64_t>(next_off);
    }
}

} // namespace guile
