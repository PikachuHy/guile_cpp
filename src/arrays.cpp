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
#include "guile_cpp/scoped_resources.hpp"
#include "guile_cpp/checked_ops.hpp"
#include <cstring>
#include <cmath>
#include <limits>
#include <algorithm>
#include <unistd.h>
#include <cerrno>

namespace guile {

// ============================================================================
// UniformVectorObj & BitVectorObj methods
// ============================================================================

size_t UniformVectorObj::elem_size() const noexcept {
    switch (utype) {
    case UniformType::U8:  case UniformType::S8:  return 1;
    case UniformType::U16: case UniformType::S16: return 2;
    case UniformType::U32: case UniformType::S32: case UniformType::F32: return 4;
    case UniformType::U64: case UniformType::S64: case UniformType::F64: case UniformType::C32: return 8;
    case UniformType::C64: return 16;
    }
    return 1;
}

UniformVectorObj::UniformVectorObj(UniformType ut, size_t n)
    : Obj(ObjTag::UniformVector), utype(ut), length(n) {
    bytes.resize(n * elem_size(), 0);
}

BitVectorObj::BitVectorObj(size_t n, bool fill)
    : Obj(ObjTag::BitVector), words((n + 63) / 64, fill ? ~0ULL : 0ULL), length(n) {
    if (fill && (n % 64) != 0) {
        words.back() &= (1ULL << (n % 64)) - 1ULL;
    }
}

bool BitVectorObj::get(size_t i) const noexcept {
    return (words[i >> 6] >> (i & 63)) & 1ULL;
}

void BitVectorObj::set(size_t i, bool v) noexcept {
    if (v) words[i >> 6] |= (1ULL << (i & 63));
    else words[i >> 6] &= ~(1ULL << (i & 63));
}

const char* uniform_type_tag(UniformType ut) {
    switch (ut) {
    case UniformType::U8:  return "u8";
    case UniformType::S8:  return "s8";
    case UniformType::U16: return "u16";
    case UniformType::S16: return "s16";
    case UniformType::U32: return "u32";
    case UniformType::S32: return "s32";
    case UniformType::U64: return "u64";
    case UniformType::S64: return "s64";
    case UniformType::F32: return "f32";
    case UniformType::F64: return "f64";
    case UniformType::C32: return "c32";
    case UniformType::C64: return "c64";
    }
    return "u8";
}

SCM uniform_vector_ref(UniformVectorObj* uv, size_t i) {
    const uint8_t* p = uv->bytes.data() + i * uv->elem_size();
    switch (uv->utype) {
    case UniformType::U8:  { uint8_t  v; std::memcpy(&v, p, 1); return vm().make_uinteger(v); }
    case UniformType::S8:  { int8_t   v; std::memcpy(&v, p, 1); return vm().make_integer(v); }
    case UniformType::U16: { uint16_t v; std::memcpy(&v, p, 2); return vm().make_uinteger(v); }
    case UniformType::S16: { int16_t  v; std::memcpy(&v, p, 2); return vm().make_integer(v); }
    case UniformType::U32: { uint32_t v; std::memcpy(&v, p, 4); return vm().make_uinteger(v); }
    case UniformType::S32: { int32_t  v; std::memcpy(&v, p, 4); return vm().make_integer(v); }
    case UniformType::U64: { uint64_t v; std::memcpy(&v, p, 8); return vm().make_uinteger(v); }
    case UniformType::S64: { int64_t  v; std::memcpy(&v, p, 8); return vm().make_integer(v); }
    case UniformType::F32: { float    v; std::memcpy(&v, p, 4); return vm().make_real(v); }
    case UniformType::F64: { double   v; std::memcpy(&v, p, 8); return vm().make_real(v); }
    case UniformType::C32: {
        float r, im; std::memcpy(&r, p, 4); std::memcpy(&im, p + 4, 4);
        return vm().make_complex(r, im);
    }
    case UniformType::C64: {
        double r, im; std::memcpy(&r, p, 8); std::memcpy(&im, p + 8, 8);
        return vm().make_complex(r, im);
    }
    }
    return SCM::from_fixnum(0);
}

static size_t uniform_type_elem_size(UniformType ut) noexcept {
    switch (ut) {
    case UniformType::U8:  case UniformType::S8:  return 1;
    case UniformType::U16: case UniformType::S16: return 2;
    case UniformType::U32: case UniformType::S32: case UniformType::F32: return 4;
    case UniformType::U64: case UniformType::S64: case UniformType::F64: case UniformType::C32: return 8;
    case UniformType::C64: return 16;
    }
    return 1;
}

static size_t encode_uniform_elem(UniformType ut, SCM val, uint8_t out[16], const char* subr = nullptr, int pos = 3) {
    switch (ut) {
    case UniformType::U8: {
        const char* sn = subr ? subr : "u8vector-set!";
        uint64_t x = scm_to_uint64(val, sn, pos);
        if (x > 255) vm().out_of_range(sn, val);
        uint8_t v = static_cast<uint8_t>(x); std::memcpy(out, &v, 1); return 1;
    }
    case UniformType::S8: {
        const char* sn = subr ? subr : "s8vector-set!";
        int64_t x = scm_to_int64(val, sn, pos);
        if (x < -128 || x > 127) vm().out_of_range(sn, val);
        int8_t v = static_cast<int8_t>(x); std::memcpy(out, &v, 1); return 1;
    }
    case UniformType::U16: {
        const char* sn = subr ? subr : "u16vector-set!";
        uint64_t x = scm_to_uint64(val, sn, pos);
        if (x > 65535) vm().out_of_range(sn, val);
        uint16_t v = static_cast<uint16_t>(x); std::memcpy(out, &v, 2); return 2;
    }
    case UniformType::S16: {
        const char* sn = subr ? subr : "s16vector-set!";
        int64_t x = scm_to_int64(val, sn, pos);
        if (x < -32768 || x > 32767) vm().out_of_range(sn, val);
        int16_t v = static_cast<int16_t>(x); std::memcpy(out, &v, 2); return 2;
    }
    case UniformType::U32: {
        const char* sn = subr ? subr : "u32vector-set!";
        uint64_t x = scm_to_uint64(val, sn, pos);
        if (x > 0xFFFFFFFFULL) vm().out_of_range(sn, val);
        uint32_t v = static_cast<uint32_t>(x); std::memcpy(out, &v, 4); return 4;
    }
    case UniformType::S32: {
        const char* sn = subr ? subr : "s32vector-set!";
        int64_t x = scm_to_int64(val, sn, pos);
        if (x < INT32_MIN || x > INT32_MAX) vm().out_of_range(sn, val);
        int32_t v = static_cast<int32_t>(x); std::memcpy(out, &v, 4); return 4;
    }
    case UniformType::U64: {
        const char* sn = subr ? subr : "u64vector-set!";
        uint64_t v = scm_to_uint64(val, sn, pos);
        std::memcpy(out, &v, 8); return 8;
    }
    case UniformType::S64: {
        const char* sn = subr ? subr : "s64vector-set!";
        int64_t v = scm_to_int64(val, sn, pos);
        std::memcpy(out, &v, 8); return 8;
    }
    case UniformType::F32: {
        const char* sn = subr ? subr : "f32vector-set!";
        float v = static_cast<float>(scm_to_double(val, sn, pos));
        std::memcpy(out, &v, 4); return 4;
    }
    case UniformType::F64: {
        const char* sn = subr ? subr : "f64vector-set!";
        double v = scm_to_double(val, sn, pos);
        std::memcpy(out, &v, 8); return 8;
    }
    case UniformType::C32: {
        const char* sn = subr ? subr : "c32vector-set!";
        float r = 0, im = 0;
        if (is_complex_obj(val)) { r = static_cast<float>(as_obj<ComplexObj>(val)->real); im = static_cast<float>(as_obj<ComplexObj>(val)->imag); }
        else { r = static_cast<float>(scm_to_double(val, sn, pos)); }
        std::memcpy(out, &r, 4); std::memcpy(out + 4, &im, 4); return 8;
    }
    case UniformType::C64: {
        const char* sn = subr ? subr : "c64vector-set!";
        double r = 0, im = 0;
        if (is_complex_obj(val)) { r = as_obj<ComplexObj>(val)->real; im = as_obj<ComplexObj>(val)->imag; }
        else { r = scm_to_double(val, sn, pos); }
        std::memcpy(out, &r, 8); std::memcpy(out + 8, &im, 8); return 16;
    }
    }
    return 1;
}

static void uniform_vector_set_named(UniformVectorObj* uv, size_t i, SCM val, const char* subr, int pos) {
    uint8_t buf[16];
    size_t esz = encode_uniform_elem(uv->utype, val, buf, subr, pos);
    std::memcpy(uv->bytes.data() + i * esz, buf, esz);
}

void uniform_vector_set(UniformVectorObj* uv, size_t i, SCM val) {
    uniform_vector_set_named(uv, i, val, nullptr, 3);
}

static SCM read_uniform_vector_body_named(UniformType ut, SCM list_val, const char* subr, int pos) {
    int64_t n = scm_ilength(list_val);
    if (n < 0) vm().wrong_type_arg(subr, pos, list_val, "proper list");
    HandleScope hs(vm().heap());
    Handle h_list = hs.create(list_val);
    auto* uv = vm().heap().alloc<UniformVectorObj>(ut, static_cast<size_t>(n));
    SCM cur = h_list.get();
    size_t i = 0;
    while (is_pair(cur)) {
        uniform_vector_set_named(uv, i++, car(cur), subr, pos);
        cur = cdr(cur);
    }
    return SCM::from_obj(uv);
}

SCM read_uniform_vector_body(UniformType ut, SCM list_val) {
    return read_uniform_vector_body_named(ut, list_val, "list->uvec", 1);
}

// ============================================================================
// Generalized Array Helpers
// ============================================================================

bool is_any_array(SCM x) {
    return is_array(x) || is_vector(x) || is_weak_vector(x) || is_string(x) || is_bitvector(x) || is_uniform_vector(x);
}

static size_t base_vec_length(SCM bv) {
    if (is_vector(bv)) return as_obj<VectorObj>(bv)->elts.size();
    if (is_weak_vector(bv)) return as_obj<WeakVectorObj>(bv)->elts.size();
    if (is_string(bv)) return as_obj<StringObj>(bv)->len;
    if (is_bitvector(bv)) return as_obj<BitVectorObj>(bv)->length;
    if (is_uniform_vector(bv)) return as_obj<UniformVectorObj>(bv)->length;
    return 0;
}

SCM array_base_vec_ref(SCM bv, size_t idx) {
    if (is_vector(bv)) return as_obj<VectorObj>(bv)->elts[idx];
    if (is_weak_vector(bv)) return as_obj<WeakVectorObj>(bv)->elts[idx];
    if (is_string(bv)) return SCM::from_char(static_cast<unsigned char>(as_obj<StringObj>(bv)->char_at(idx)));
    if (is_bitvector(bv)) return SCM::from_bool(as_obj<BitVectorObj>(bv)->get(idx));
    if (is_uniform_vector(bv)) return uniform_vector_ref(as_obj<UniformVectorObj>(bv), idx);
    return SCM_UNSPECIFIED;
}

void array_base_vec_set(SCM bv, size_t idx, SCM val) {
    if (is_vector(bv)) {
        auto* vo = as_obj<VectorObj>(bv);
        vo->elts.set(vm().heap(), vo, idx, val);
        return;
    }
    if (is_weak_vector(bv)) {
        auto* wv = as_obj<WeakVectorObj>(bv);
        wv->elts.set(vm().heap(), wv, idx, val);
        return;
    }
    if (is_string(bv)) {
        auto* so = as_obj<StringObj>(bv);
        if (so->is_read_only()) {
            HandleScope hs(vm().heap());
            Handle h_bv = hs.create(bv);
            vm().misc_error("array-set!", "string is read-only: ~S", vm().list1(h_bv));
        }
        if (!val.is_char()) vm().wrong_type_arg("array-set!", 2, val, "char");
        {
            NoGcScope no_gc(vm().heap());
            so->mutable_data(no_gc)[idx] = static_cast<char>(val.to_char());
        }
        return;
    }
    if (is_bitvector(bv)) {
        if (!val.is_bool()) vm().wrong_type_arg("array-set!", 2, val, "boolean");
        as_obj<BitVectorObj>(bv)->set(idx, val.is_true());
        return;
    }
    if (is_uniform_vector(bv)) { uniform_vector_set(as_obj<UniformVectorObj>(bv), idx, val); return; }
}

void array_extract_info(SCM arr, SCM& base, int64_t& offset, std::vector<ArrayDim>& dims, const char* subr, int pos) {
    if (is_array(arr)) {
        auto* a = as_obj<ArrayObj>(arr);
        base = a->base_vec;
        offset = a->base_offset;
        dims = a->dims;
    } else if (is_vector(arr) || is_weak_vector(arr) || is_string(arr) || is_bitvector(arr) || is_uniform_vector(arr)) {
        base = arr;
        offset = 0;
        size_t len = base_vec_length(arr);
        dims = {{0, static_cast<int64_t>(len) - 1, 1}};
    } else {
        vm().wrong_type_arg(subr ? subr : "array", pos, arr, "array");
    }
}

static SCM base_vec_ref(SCM bv, size_t idx) { return array_base_vec_ref(bv, idx); }
static void base_vec_set(SCM bv, size_t idx, SCM val) { array_base_vec_set(bv, idx, val); }
static void get_array_info(SCM arr, SCM& base, int64_t& offset, std::vector<ArrayDim>& dims, const char* subr = "array", int pos = 1) {
    array_extract_info(arr, base, offset, dims, subr, pos);
}

enum class ArrayElemKind : uint8_t {
    Scm, WeakScm, Char, Bit,
    U8, S8, U16, S16, U32, S32, U64, S64, F32, F64, C32, C64,
    Invalid
};

static ArrayElemKind array_elem_kind(SCM arr) noexcept {
    SCM base = is_array(arr) ? as_obj<ArrayObj>(arr)->base_vec : arr;
    if (is_vector(base)) return ArrayElemKind::Scm;
    if (is_weak_vector(base)) return ArrayElemKind::WeakScm;
    if (is_string(base)) return ArrayElemKind::Char;
    if (is_bitvector(base)) return ArrayElemKind::Bit;
    if (is_uniform_vector(base)) {
        switch (as_obj<UniformVectorObj>(base)->utype) {
        case UniformType::U8:  return ArrayElemKind::U8;
        case UniformType::S8:  return ArrayElemKind::S8;
        case UniformType::U16: return ArrayElemKind::U16;
        case UniformType::S16: return ArrayElemKind::S16;
        case UniformType::U32: return ArrayElemKind::U32;
        case UniformType::S32: return ArrayElemKind::S32;
        case UniformType::U64: return ArrayElemKind::U64;
        case UniformType::S64: return ArrayElemKind::S64;
        case UniformType::F32: return ArrayElemKind::F32;
        case UniformType::F64: return ArrayElemKind::F64;
        case UniformType::C32: return ArrayElemKind::C32;
        case UniformType::C64: return ArrayElemKind::C64;
        }
    }
    return ArrayElemKind::Invalid;
}

static SCM array_type_sym(SCM arr) {
    SCM base = is_array(arr) ? as_obj<ArrayObj>(arr)->base_vec : arr;
    if (is_vector(base) || is_weak_vector(base)) return SCM_BOOL_T;
    if (is_string(base)) return vm().make_symbol("a");
    if (is_bitvector(base)) return vm().make_symbol("b");
    if (is_uniform_vector(base)) return vm().make_symbol(uniform_type_tag(as_obj<UniformVectorObj>(base)->utype));
    return SCM_BOOL_F;
}

static bool parse_uniform_type_sym(SCM sym, UniformType& out) {
    if (!is_symbol(sym)) return false;
    const std::string& s = as_obj<SymbolObj>(sym)->name;
    if (s == "u8")  { out = UniformType::U8; return true; }
    if (s == "s8")  { out = UniformType::S8; return true; }
    if (s == "u16") { out = UniformType::U16; return true; }
    if (s == "s16") { out = UniformType::S16; return true; }
    if (s == "u32") { out = UniformType::U32; return true; }
    if (s == "s32") { out = UniformType::S32; return true; }
    if (s == "u64") { out = UniformType::U64; return true; }
    if (s == "s64") { out = UniformType::S64; return true; }
    if (s == "f32") { out = UniformType::F32; return true; }
    if (s == "f64") { out = UniformType::F64; return true; }
    if (s == "c32") { out = UniformType::C32; return true; }
    if (s == "c64") { out = UniformType::C64; return true; }
    return false;
}

static SCM make_base_vec_for_type(SCM type_sym, size_t total_len, SCM fill) {
    if (type_sym == SCM_BOOL_T) {
        return vm().make_vector(total_len, fill.is_undefined() ? SCM_UNSPECIFIED : fill);
    }
    if (is_symbol(type_sym)) {
        const std::string& nm = as_obj<SymbolObj>(type_sym)->name;
        if (nm == "a") {
            char ch = '\0';
            if (!fill.is_undefined() && !fill.is_unspecified()) {
                if (!fill.is_char()) vm().wrong_type_arg("make-typed-array", 2, fill, "char");
                ch = static_cast<char>(fill.to_char());
            }
            return vm().make_string(std::string(total_len, ch));
        }
        if (nm == "b") {
            bool b = false;
            if (!fill.is_undefined() && !fill.is_unspecified()) {
                b = fill.is_true();
            }
            return vm().heap().alloc_scm<BitVectorObj>(total_len, b);
        }
        UniformType ut;
        if (parse_uniform_type_sym(type_sym, ut)) {
            uint8_t fill_buf[16];
            size_t esz = 0;
            bool has_fill = !fill.is_undefined() && !fill.is_unspecified();
            if (has_fill && total_len > 0) {
                esz = encode_uniform_elem(ut, fill, fill_buf, "make-typed-array", 2);
            }
            auto* uv = vm().heap().alloc<UniformVectorObj>(ut, total_len);
            if (has_fill && total_len > 0) {
                uint8_t* dst = uv->bytes.data();
                if (esz == 1) {
                    std::memset(dst, fill_buf[0], total_len);
                } else {
                    for (size_t i = 0; i < total_len; ++i) std::memcpy(dst + i * esz, fill_buf, esz);
                }
            }
            return SCM::from_obj(uv);
        }
    }
    HandleScope hs(vm().heap());
    Handle h_type = hs.create(type_sym);
    vm().misc_error("make-typed-array", "unknown array type: ~S", vm().list1(h_type));
}

static constexpr size_t MAX_ARRAY_RANK = 256;

static SCM make_typed_array_core(SCM type_sym, SCM fill, SCM bounds_list,
                                 const char* subr = "make-typed-array", int bounds_pos = 3) {
    auto& v = vm();
    std::vector<ArrayDim> dims;
    SCM cur = bounds_list;
    while (is_pair(cur)) {
        if (dims.size() >= MAX_ARRAY_RANK) v.out_of_range(subr, bounds_list);
        SCM b = car(cur);
        ArrayDim d;
        if (is_pair(b)) {
            if (!is_pair(cdr(b)) || !cdr(cdr(b)).is_null()) {
                v.wrong_type_arg(subr, bounds_pos, b, "bounds");
            }
            d.lbnd = scm_to_int64(car(b), subr, bounds_pos);
            d.ubnd = scm_to_int64(car(cdr(b)), subr, bounds_pos);
            if (static_cast<__int128>(d.ubnd) < static_cast<__int128>(d.lbnd) - 1) v.out_of_range(subr, b);
        } else {
            int64_t n = scm_to_int64(b, subr, bounds_pos);
            if (n < 0) v.out_of_range(subr, b);
            d.lbnd = 0;
            d.ubnd = n - 1;
        }
        dims.push_back(d);
        cur = cdr(cur);
    }
    if (!cur.is_null()) v.wrong_type_arg(subr, bounds_pos, bounds_list, "proper list");
    int64_t total = 1;
    bool has_zero = false;
    for (const auto& d : dims) {
        if (d.ubnd < d.lbnd) { has_zero = true; break; }
    }
    for (size_t i = dims.size(); i > 0; --i) {
        dims[i - 1].inc = total;
        int64_t sz = 0;
        if (!has_zero) {
            if (!checked_span_len(dims[i - 1].lbnd, dims[i - 1].ubnd, sz, 1LL << 27) ||
                !checked_mul_cap(total, sz, 1LL << 27, total)) {
                v.out_of_range(subr, bounds_list);
            }
        } else {
            if (!checked_span_len(dims[i - 1].lbnd, dims[i - 1].ubnd, sz) || sz == 0) {
                total = 0;
            } else if (total > 0) {
                int64_t next_t = 0;
                total = checked_mul_cap(total, sz, INT64_MAX, next_t) ? next_t : 0;
            }
        }
    }
    size_t alloc_len = has_zero ? 0 : static_cast<size_t>(total);
    HandleScope hs(v.heap());
    Handle h_base = hs.create(SCM_BOOL_F);
    try {
        h_base.set(make_base_vec_for_type(type_sym, alloc_len, fill));
    } catch (const std::bad_alloc&) {
        v.out_of_range(subr, bounds_list);
    }
    if (dims.size() == 1 && dims[0].lbnd == 0) return h_base.get();
    auto* ar = v.heap().alloc<ArrayObj>();
    ar->base_vec.set(v.heap(), ar, h_base.get());
    ar->base_offset = 0;
    ar->dims = std::move(dims);
    ar->contiguous = true;
    return SCM::from_obj(ar);
}

SCM array_to_list_impl(SCM arr) {
    SCM base; int64_t off; std::vector<ArrayDim> dims;
    get_array_info(arr, base, off, dims, "array->list", 1);
    __int128 total = 1;
    for (const auto& d : dims) {
        __int128 len = (d.ubnd < d.lbnd) ? 0 : (static_cast<__int128>(d.ubnd) - static_cast<__int128>(d.lbnd) + 1);
        if (len == 0) { total = 0; break; }
        if (total > (1LL << 26) / len) vm().out_of_range("array->list", arr);
        total *= len;
    }
    HandleScope hs_top(vm().heap());
    Handle h_base = hs_top.create(base);
    size_t blen = base_vec_length(base);
    std::function<SCM(size_t, int64_t)> build = [&](size_t d, int64_t pos) -> SCM {
        if (d == dims.size()) {
            return base_vec_ref(h_base.get(), ArrayBaseView::checked_pos(vm(), pos, blen, "array->list"));
        }
        HandleScope hs(vm().heap());
        Handle h_res = hs.create(SCM_EOL);
        Handle h_elt = hs.create(SCM_BOOL_F);
        __int128 lb = dims[d].lbnd, ub = dims[d].ubnd, inc = dims[d].inc;
        for (__int128 i = ub; i >= lb; --i) {
            int64_t np = static_cast<int64_t>(static_cast<__int128>(pos) + (i - lb) * inc);
            h_elt.set(build(d + 1, np));
            h_res.set(vm().cons(h_elt, h_res));
        }
        return h_res.get();
    };
    return build(0, off);
}

static SCM list_to_typed_array_named(SCM type_sym, SCM shape, SCM lst,
                                     const char* subr, int shape_pos, int list_pos) {
    auto& v = vm();
    HandleScope hs(v.heap());
    Handle h_type = hs.create(type_sym);
    Handle h_shape = hs.create(shape);
    Handle h_lst = hs.create(lst);
    Handle h_bounds = hs.create(SCM_EOL);
    if (is_exact_integer(h_shape.get())) {
        int64_t rank = scm_to_int64(h_shape.get(), subr, shape_pos);
        if (rank < 0 || static_cast<size_t>(rank) > MAX_ARRAY_RANK) v.out_of_range(subr, h_shape.get());
        Handle h_cur = hs.create(h_lst.get());
        Handle h_rev_b = hs.create(SCM_EOL);
        Handle h_len = hs.create(SCM_BOOL_F);
        for (int64_t r = 0; r < rank; ++r) {
            int64_t len = scm_ilength(h_cur.get());
            if (len < 0) v.wrong_type_arg(subr, list_pos, h_lst.get(), "list");
            h_len.set(v.make_integer(len));
            h_rev_b.set(v.cons(h_len, h_rev_b));
            h_cur.set((len > 0 && is_pair(h_cur.get())) ? car(h_cur.get()) : SCM_EOL);
        }
        h_bounds.set(scm_reverse_x(h_rev_b.get(), SCM_EOL, subr));
    } else if (is_pair(h_shape.get()) || h_shape.get().is_null()) {
        // In Guile 1.8.8, integer elements in a list shape specify lower bounds (not lengths);
        // upper bounds are inferred from the list structure: (lb . (lb + len - 1)).
        Handle h_cur = hs.create(h_lst.get());
        Handle h_sp = hs.create(h_shape.get());
        Handle h_rev_b = hs.create(SCM_EOL);
        Handle h_lo = hs.create(SCM_BOOL_F);
        Handle h_hi = hs.create(SCM_BOOL_F);
        Handle h_pair = hs.create(SCM_BOOL_F);
        size_t rank_cnt = 0;
        while (is_pair(h_sp.get())) {
            if (++rank_cnt > MAX_ARRAY_RANK) v.out_of_range(subr, h_shape.get());
            SCM spec = car(h_sp.get());
            if (is_pair(spec)) {
                if (!is_pair(cdr(spec)) || !cdr(cdr(spec)).is_null()) {
                    v.wrong_type_arg(subr, shape_pos, spec, "bounds");
                }
                int64_t lb = scm_to_int64(car(spec), subr, shape_pos);
                int64_t ub = scm_to_int64(car(cdr(spec)), subr, shape_pos);
                if (static_cast<__int128>(ub) < static_cast<__int128>(lb) - 1) v.out_of_range(subr, spec);
                h_pair.set(spec);
                h_rev_b.set(v.cons(h_pair, h_rev_b));
                h_cur.set((ub >= lb && is_pair(h_cur.get())) ? car(h_cur.get()) : SCM_EOL);
            } else {
                int64_t lb = scm_to_int64(spec, subr, shape_pos);
                int64_t len = scm_ilength(h_cur.get());
                if (len < 0) v.wrong_type_arg(subr, list_pos, h_lst.get(), "list");
                __int128 ub128 = static_cast<__int128>(lb) + static_cast<__int128>(len) - 1;
                if (ub128 < std::numeric_limits<int64_t>::min() || ub128 > std::numeric_limits<int64_t>::max()) {
                    v.out_of_range(subr, spec);
                }
                h_lo.set(v.make_integer(lb));
                h_hi.set(v.make_integer(static_cast<int64_t>(ub128)));
                h_pair.set(v.list2(h_lo, h_hi));
                h_rev_b.set(v.cons(h_pair, h_rev_b));
                h_cur.set((len > 0 && is_pair(h_cur.get())) ? car(h_cur.get()) : SCM_EOL);
            }
            h_sp.set(cdr(h_sp.get()));
        }
        if (!h_sp.get().is_null()) v.wrong_type_arg(subr, shape_pos, h_shape.get(), "proper list");
        h_bounds.set(scm_reverse_x(h_rev_b.get(), SCM_EOL, subr));
    } else {
        v.wrong_type_arg(subr, shape_pos, h_shape.get(), "shape");
    }
    Handle h_arr = hs.create(make_typed_array_core(h_type.get(), SCM_UNDEFINED, h_bounds.get(), subr, shape_pos));
    SCM base; int64_t off; std::vector<ArrayDim> dims;
    get_array_info(h_arr.get(), base, off, dims, subr, 1);
    Handle h_base = hs.create(base);
    std::function<void(size_t, int64_t, SCM)> fill = [&](size_t d, int64_t pos, SCM cur) {
        if (d == dims.size()) { base_vec_set(h_base.get(), static_cast<size_t>(pos), cur); return; }
        SCM p = cur;
        __int128 lb = dims[d].lbnd, ub = dims[d].ubnd, inc = dims[d].inc;
        for (__int128 i = lb; i <= ub; ++i) {
            if (!is_pair(p)) v.misc_error(subr, "list has wrong length");
            int64_t np = static_cast<int64_t>(static_cast<__int128>(pos) + (i - lb) * inc);
            fill(d + 1, np, car(p));
            p = cdr(p);
        }
        if (!p.is_null()) v.misc_error(subr, "list has wrong length");
    };
    fill(0, off, h_lst.get());
    return h_arr.get();
}

SCM list_to_typed_array_impl(SCM type_sym, SCM shape, SCM lst) {
    return list_to_typed_array_named(type_sym, shape, lst, "list->typed-array", 2, 3);
}

static bool unwrap_1d_typed_uvec(SCM x, UniformType ut, UniformVectorObj*& uv, int64_t& off, int64_t& inc, size_t& len) {
    if (is_uniform_vector(x)) {
        auto* u = as_obj<UniformVectorObj>(x);
        if (u->utype != ut) return false;
        uv = u; off = 0; inc = 1; len = u->length;
        return true;
    }
    if (is_array(x)) {
        auto* ar = as_obj<ArrayObj>(x);
        if (ar->dims.size() == 1 && ar->dims[0].lbnd == 0 && is_uniform_vector(ar->base_vec)) {
            auto* u = as_obj<UniformVectorObj>(ar->base_vec);
            if (u->utype != ut) return false;
            uv = u;
            off = ar->base_offset;
            inc = ar->dims[0].inc;
            __int128 len128 = (ar->dims[0].ubnd < 0) ? 0 : (static_cast<__int128>(ar->dims[0].ubnd) + 1);
            len = static_cast<size_t>(len128);
            return true;
        }
    }
    return false;
}

static bool unwrap_1d_any_uvec(SCM x, SCM& base, int64_t& off, int64_t& inc, size_t& len) {
    if (is_uniform_vector(x)) {
        base = x; off = 0; inc = 1; len = as_obj<UniformVectorObj>(x)->length;
        return true;
    }
    if (is_array(x)) {
        auto* ar = as_obj<ArrayObj>(x);
        if (ar->dims.size() == 1 && ar->dims[0].lbnd == 0 && is_uniform_vector(ar->base_vec)) {
            base = ar->base_vec;
            off = ar->base_offset;
            inc = ar->dims[0].inc;
            __int128 len128 = (ar->dims[0].ubnd < 0) ? 0 : (static_cast<__int128>(ar->dims[0].ubnd) + 1);
            len = static_cast<size_t>(len128);
            return true;
        }
    }
    return false;
}

static bool unwrap_1d_bitvector(SCM x, BitVectorObj*& bv, int64_t& off, int64_t& inc, size_t& len) {
    if (is_bitvector(x)) {
        bv = as_obj<BitVectorObj>(x);
        off = 0; inc = 1; len = bv->length;
        return true;
    }
    if (is_array(x)) {
        auto* ar = as_obj<ArrayObj>(x);
        if (!ar->enclosed && ar->dims.size() == 1 && ar->dims[0].lbnd == 0 && is_bitvector(ar->base_vec)) {
            bv = as_obj<BitVectorObj>(ar->base_vec);
            off = ar->base_offset;
            inc = ar->dims[0].inc;
            __int128 len128 = (ar->dims[0].ubnd < 0) ? 0 : (static_cast<__int128>(ar->dims[0].ubnd) + 1);
            len = static_cast<size_t>(len128);
            return true;
        }
    }
    return false;
}

bool array_equal(SCM a, SCM b, int depth) {
    if (depth > 1000) return true;
    bool a_enc = is_array(a) && as_obj<ArrayObj>(a)->enclosed;
    bool b_enc = is_array(b) && as_obj<ArrayObj>(b)->enclosed;
    if (a_enc != b_enc) return false;
    // Zero-allocation element kind check (safe inside NoGcScope hash lookups!)
    if (array_elem_kind(a) != array_elem_kind(b)) return false;
    SCM ba, bb;
    int64_t oa = 0, ob = 0;
    std::vector<ArrayDim> da, db;
    get_array_info(a, ba, oa, da);
    get_array_info(b, bb, ob, db);
    if (da.size() != db.size()) return false;
    bool any_empty = false;
    for (size_t i = 0; i < da.size(); ++i) {
        if (da[i].lbnd != db[i].lbnd || da[i].ubnd != db[i].ubnd) return false;
        if (da[i].ubnd < da[i].lbnd) any_empty = true;
    }
    if (any_empty) return true;
    if (is_uniform_vector(ba) && is_uniform_vector(bb)) {
        auto* ua = as_obj<UniformVectorObj>(ba);
        auto* ub = as_obj<UniformVectorObj>(bb);
        const size_t esz = ua->elem_size();
        const size_t la = ua->length, lb = ub->length;
        std::function<bool(size_t, int64_t, int64_t)> cmp_u = [&](size_t d, int64_t pa, int64_t pb) -> bool {
            if (d == da.size()) {
                size_t ia = ArrayBaseView::checked_pos(vm(), pa, la, "equal?");
                size_t ib = ArrayBaseView::checked_pos(vm(), pb, lb, "equal?");
                return std::memcmp(ua->bytes.data() + ia * esz,
                                   ub->bytes.data() + ib * esz, esz) == 0;
            }
            __int128 lb = da[d].lbnd, ubd = da[d].ubnd;
            __int128 inca = da[d].inc, incb = db[d].inc;
            if (ubd >= lb && inca == 0 && incb == 0) return cmp_u(d + 1, pa, pb);
            for (__int128 i = lb; i <= ubd; ++i) {
                __int128 off = i - lb;
                int64_t npa = static_cast<int64_t>(static_cast<__int128>(pa) + off * inca);
                int64_t npb = static_cast<int64_t>(static_cast<__int128>(pb) + off * incb);
                if (!cmp_u(d + 1, npa, npb)) return false;
            }
            return true;
        };
        return cmp_u(0, oa, ob);
    }
    HandleScope hs(vm().heap());
    Handle h_ba = hs.create(ba);
    Handle h_bb = hs.create(bb);
    Handle h_ea = hs.create(SCM_BOOL_F);
    Handle h_eb = hs.create(SCM_BOOL_F);
    std::function<bool(size_t, int64_t, int64_t)> cmp = [&](size_t d, int64_t pa, int64_t pb) -> bool {
        if (d == da.size()) {
            h_ea.set(base_vec_ref(h_ba.get(), static_cast<size_t>(pa)));
            h_eb.set(base_vec_ref(h_bb.get(), static_cast<size_t>(pb)));
            return scm_equal_rec(h_ea.get(), h_eb.get(), depth + 1);
        }
        __int128 lb = da[d].lbnd, ub = da[d].ubnd;
        __int128 inca = da[d].inc, incb = db[d].inc;
        // 0-stride shortcut when both sides have inc == 0 on a non-empty dimension
        if (ub >= lb && inca == 0 && incb == 0) {
            return cmp(d + 1, pa, pb);
        }
        for (__int128 i = lb; i <= ub; ++i) {
            __int128 off = i - lb;
            int64_t npa = static_cast<int64_t>(static_cast<__int128>(pa) + off * inca);
            int64_t npb = static_cast<int64_t>(static_cast<__int128>(pb) + off * incb);
            if (!cmp(d + 1, npa, npb)) return false;
        }
        return true;
    };
    return cmp(0, oa, ob);
}

void VM::init_arrays() {
    // ========================================================================
    // SRFI-4 Uniform Numeric Vectors
    // ========================================================================
    auto reg_uvec = [this](UniformType ut, const std::string& pfx) {
        define_proc(pfx + "vector?", 1, 0, false, [ut](const SCM* a, size_t) -> SCM {
            UniformVectorObj* uv = nullptr; int64_t off = 0, inc = 0; size_t len = 0;
            return SCM::from_bool(unwrap_1d_typed_uvec(a[0], ut, uv, off, inc, len));
        });
        define_proc("make-" + pfx + "vector", 1, 1, false, [this, ut, pfx](const SCM* a, size_t nargs) -> SCM {
            std::string sn = "make-" + pfx + "vector";
            int64_t n = scm_to_int64(a[0], sn.c_str(), 1);
            constexpr int64_t MAX_UVEC_BYTES = 1LL << 30;
            size_t esz = uniform_type_elem_size(ut);
            if (n < 0 || static_cast<uint64_t>(n) > static_cast<uint64_t>(MAX_UVEC_BYTES) / esz) {
                out_of_range(sn.c_str(), a[0]);
            }
            uint8_t fill_buf[16];
            bool has_fill = (nargs >= 2 && !a[1].is_undefined());
            if (has_fill && n > 0) {
                encode_uniform_elem(ut, a[1], fill_buf, sn.c_str(), 2);
            }
            try {
                auto* uv = heap_.alloc<UniformVectorObj>(ut, static_cast<size_t>(n));
                if (has_fill && n > 0) {
                    uint8_t* dst = uv->bytes.data();
                    if (esz == 1) {
                        std::memset(dst, fill_buf[0], static_cast<size_t>(n));
                    } else {
                        for (size_t i = 0; i < static_cast<size_t>(n); ++i) std::memcpy(dst + i * esz, fill_buf, esz);
                    }
                }
                return SCM::from_obj(uv);
            } catch (const std::bad_alloc&) {
                out_of_range(sn.c_str(), a[0]);
            }
        });
        define_proc(pfx + "vector", 0, 0, true, [ut, pfx](const SCM* a, size_t nargs) -> SCM {
            std::string sn = pfx + "vector";
            return read_uniform_vector_body_named(ut, nargs > 0 ? a[0] : SCM_EOL, sn.c_str(), 1);
        });
        define_proc(pfx + "vector-length", 1, 0, false, [this, ut, pfx](const SCM* a, size_t) -> SCM {
            UniformVectorObj* uv = nullptr; int64_t off = 0, inc = 0; size_t len = 0;
            if (!unwrap_1d_typed_uvec(a[0], ut, uv, off, inc, len))
                wrong_type_arg((pfx + "vector-length").c_str(), 1, a[0], (pfx + "vector").c_str());
            return make_uinteger(len);
        });
        define_proc(pfx + "vector-ref", 2, 0, false, [this, ut, pfx](const SCM* a, size_t) -> SCM {
            UniformVectorObj* uv = nullptr; int64_t off = 0, inc = 0; size_t len = 0;
            if (!unwrap_1d_typed_uvec(a[0], ut, uv, off, inc, len))
                wrong_type_arg((pfx + "vector-ref").c_str(), 1, a[0], (pfx + "vector").c_str());
            int64_t k = scm_to_int64(a[1], (pfx + "vector-ref").c_str(), 2);
            if (k < 0 || static_cast<size_t>(k) >= len) out_of_range((pfx + "vector-ref").c_str(), a[1]);
            __int128 pos = static_cast<__int128>(off) + static_cast<__int128>(k) * static_cast<__int128>(inc);
            if (pos < 0 || pos >= static_cast<__int128>(uv->length)) out_of_range((pfx + "vector-ref").c_str(), a[1]);
            return uniform_vector_ref(uv, static_cast<size_t>(pos));
        });
        define_proc(pfx + "vector-set!", 3, 0, false, [this, ut, pfx](const SCM* a, size_t) -> SCM {
            UniformVectorObj* uv = nullptr; int64_t off = 0, inc = 0; size_t len = 0;
            if (!unwrap_1d_typed_uvec(a[0], ut, uv, off, inc, len))
                wrong_type_arg((pfx + "vector-set!").c_str(), 1, a[0], (pfx + "vector").c_str());
            int64_t k = scm_to_int64(a[1], (pfx + "vector-set!").c_str(), 2);
            if (k < 0 || static_cast<size_t>(k) >= len) out_of_range((pfx + "vector-set!").c_str(), a[1]);
            __int128 pos = static_cast<__int128>(off) + static_cast<__int128>(k) * static_cast<__int128>(inc);
            if (pos < 0 || pos >= static_cast<__int128>(uv->length)) out_of_range((pfx + "vector-set!").c_str(), a[1]);
            uniform_vector_set(uv, static_cast<size_t>(pos), a[2]);
            return SCM_UNSPECIFIED;
        });
        define_proc(pfx + "vector->list", 1, 0, false, [this, ut, pfx](const SCM* a, size_t) -> SCM {
            UniformVectorObj* uv = nullptr; int64_t off = 0, inc = 0; size_t len = 0;
            if (!unwrap_1d_typed_uvec(a[0], ut, uv, off, inc, len))
                wrong_type_arg((pfx + "vector->list").c_str(), 1, a[0], (pfx + "vector").c_str());
            if (len > (1ULL << 26)) out_of_range((pfx + "vector->list").c_str(), a[0]);
            HandleScope hs(heap_);
            Handle h_orig = hs.create(a[0]);
            Handle h_uv = hs.create(SCM::from_obj(uv));
            Handle h_res = hs.create(SCM_EOL);
            Handle h_elt = hs.create(SCM_BOOL_F);
            for (size_t i = len; i > 0; --i) {
                auto* uvp = as_obj<UniformVectorObj>(h_uv.get());
                __int128 pos = static_cast<__int128>(off) + static_cast<__int128>(i - 1) * static_cast<__int128>(inc);
                if (pos < 0 || pos >= static_cast<__int128>(uvp->length)) out_of_range((pfx + "vector->list").c_str(), h_orig.get());
                h_elt.set(uniform_vector_ref(uvp, static_cast<size_t>(pos)));
                h_res.set(cons(h_elt, h_res));
            }
            return h_res.get();
        });
        define_proc("list->" + pfx + "vector", 1, 0, false, [ut, pfx](const SCM* a, size_t) -> SCM {
            std::string sn = "list->" + pfx + "vector";
            return read_uniform_vector_body_named(ut, a[0], sn.c_str(), 1);
        });
    };
    reg_uvec(UniformType::U8, "u8");   reg_uvec(UniformType::S8, "s8");
    reg_uvec(UniformType::U16, "u16"); reg_uvec(UniformType::S16, "s16");
    reg_uvec(UniformType::U32, "u32"); reg_uvec(UniformType::S32, "s32");
    reg_uvec(UniformType::U64, "u64"); reg_uvec(UniformType::S64, "s64");
    reg_uvec(UniformType::F32, "f32"); reg_uvec(UniformType::F64, "f64");
    reg_uvec(UniformType::C32, "c32"); reg_uvec(UniformType::C64, "c64");

    define_proc("uniform-vector?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        SCM base; int64_t off = 0, inc = 0; size_t len = 0;
        return SCM::from_bool(unwrap_1d_any_uvec(a[0], base, off, inc, len));
    });
    define_proc("uniform-vector-length", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        SCM base; int64_t off = 0, inc = 0; size_t len = 0;
        if (!unwrap_1d_any_uvec(a[0], base, off, inc, len)) wrong_type_arg("uniform-vector-length", 1, a[0], "uniform vector");
        return make_uinteger(len);
    });
    define_proc("uniform-vector-ref", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        SCM base; int64_t off = 0, inc = 0; size_t len = 0;
        if (!unwrap_1d_any_uvec(a[0], base, off, inc, len)) wrong_type_arg("uniform-vector-ref", 1, a[0], "uniform vector");
        int64_t k = scm_to_int64(a[1], "uniform-vector-ref", 2);
        if (k < 0 || static_cast<size_t>(k) >= len) out_of_range("uniform-vector-ref", a[1]);
        __int128 pos128 = static_cast<__int128>(off) + static_cast<__int128>(k) * static_cast<__int128>(inc);
        auto* uv = as_obj<UniformVectorObj>(base);
        if (pos128 < 0 || pos128 >= static_cast<__int128>(uv->length)) out_of_range("uniform-vector-ref", a[1]);
        return uniform_vector_ref(uv, static_cast<size_t>(pos128));
    });
    define_proc("uniform-vector-set!", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        SCM base; int64_t off = 0, inc = 0; size_t len = 0;
        if (!unwrap_1d_any_uvec(a[0], base, off, inc, len)) wrong_type_arg("uniform-vector-set!", 1, a[0], "uniform vector");
        int64_t k = scm_to_int64(a[1], "uniform-vector-set!", 2);
        if (k < 0 || static_cast<size_t>(k) >= len) out_of_range("uniform-vector-set!", a[1]);
        __int128 pos128 = static_cast<__int128>(off) + static_cast<__int128>(k) * static_cast<__int128>(inc);
        auto* uv = as_obj<UniformVectorObj>(base);
        if (pos128 < 0 || pos128 >= static_cast<__int128>(uv->length)) out_of_range("uniform-vector-set!", a[1]);
        uniform_vector_set_named(uv, static_cast<size_t>(pos128), a[2], "uniform-vector-set!", 3);
        return SCM_UNSPECIFIED;
    });
    define_proc("uniform-vector-element-type", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        SCM base; int64_t off = 0, inc = 0; size_t len = 0;
        if (!unwrap_1d_any_uvec(a[0], base, off, inc, len)) wrong_type_arg("uniform-vector-element-type", 1, a[0], "uniform vector");
        return make_symbol(uniform_type_tag(as_obj<UniformVectorObj>(base)->utype));
    });
    define_proc("uniform-vector-element-size", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        SCM base; int64_t off = 0, inc = 0; size_t len = 0;
        if (unwrap_1d_any_uvec(a[0], base, off, inc, len)) {
            return make_uinteger(as_obj<UniformVectorObj>(base)->elem_size());
        }
        wrong_type_arg("uniform-vector-element-size", 1, a[0], "uniform vector");
    });

    // Helper for uniform-vector-read! / uniform-vector-write / uniform-array-read! / uniform-array-write
    auto read_bytes_from_src = [this](SCM port_or_fd, uint8_t* dst, size_t nbytes, const char* subr) -> size_t {
        if (port_or_fd.is_fixnum() || is_bignum(port_or_fd)) {
            int fd = scm_to_c_int_checked(*this, port_or_fd, subr, 2);
            if (fd < 0) out_of_range(subr, port_or_fd);
            size_t got = 0;
            while (got < nbytes) {
                ssize_t r = retry_eintr([&]() { return ::read(fd, dst + got, nbytes - got); },
                                        [&]() { check_pending_signals(); });
                if (r < 0) syserror(subr, errno);
                if (r == 0) break;
                got += static_cast<size_t>(r);
            }
            return got;
        }
        if (!is_port(port_or_fd)) wrong_type_arg(subr, 2, port_or_fd, "open input port or file descriptor");
        auto* p = as_obj<PortObj>(port_or_fd);
        if (p->closed || !p->is_input) wrong_type_arg(subr, 2, port_or_fd, "open input port");
        HandleScope hs(heap_);
        Handle h_p = hs.create(port_or_fd);
        size_t got = 0;
        while (got < nbytes) {
            auto* cur_p = as_obj<PortObj>(h_p.get());
            if (cur_p->closed) misc_error(subr, "port closed during read");
            int c = port_getc(cur_p);
            if (c == EOF) break;
            dst[got++] = static_cast<uint8_t>(c & 0xFF);
        }
        return got;
    };
    auto write_bytes_to_dst = [this](SCM port_or_fd, const uint8_t* src, size_t nbytes, const char* subr) -> size_t {
        if (port_or_fd.is_fixnum() || is_bignum(port_or_fd)) {
            int fd = scm_to_c_int_checked(*this, port_or_fd, subr, 2);
            if (fd < 0) out_of_range(subr, port_or_fd);
            size_t put = 0;
            while (put < nbytes) {
                ssize_t w = retry_eintr([&]() { return ::write(fd, src + put, nbytes - put); },
                                        [&]() { check_pending_signals(); });
                if (w < 0) syserror(subr, errno);
                if (w == 0) break;
                put += static_cast<size_t>(w);
            }
            return put;
        }
        if (!is_port(port_or_fd)) wrong_type_arg(subr, 2, port_or_fd, "open output port or file descriptor");
        auto* p = as_obj<PortObj>(port_or_fd);
        if (p->closed || !p->is_output) wrong_type_arg(subr, 2, port_or_fd, "open output port");
        HandleScope hs(heap_);
        Handle h_p = hs.create(port_or_fd);
        for (size_t i = 0; i < nbytes; ++i) {
            auto* cur_p = as_obj<PortObj>(h_p.get());
            if (cur_p->closed) misc_error(subr, "port closed during write");
            port_putc(cur_p, static_cast<char>(src[i]));
        }
        return nbytes;
    };

    define_proc("uniform-vector-read!", 1, 3, false, [this, read_bytes_from_src](const SCM* a, size_t nargs) -> SCM {
        SCM base; int64_t off = 0, inc = 0; size_t len = 0;
        if (!unwrap_1d_any_uvec(a[0], base, off, inc, len)) {
            wrong_type_arg("uniform-vector-read!", 1, a[0], "uniform vector");
        }
        SCM port = (nargs >= 2 && !a[1].is_undefined()) ? a[1] : current_input_port();
        uint64_t start_u = (nargs >= 3 && !a[2].is_undefined()) ? scm_to_uint64(a[2], "uniform-vector-read!", 3) : 0ULL;
        uint64_t end_u = (nargs >= 4 && !a[3].is_undefined()) ? scm_to_uint64(a[3], "uniform-vector-read!", 4) : static_cast<uint64_t>(len);
        if (start_u > len) out_of_range("uniform-vector-read!", nargs >= 3 ? a[2] : make_uinteger(start_u));
        if (end_u < start_u || end_u > len) out_of_range("uniform-vector-read!", nargs >= 4 ? a[3] : make_uinteger(end_u));
        uint64_t count = end_u - start_u;
        if (count == 0) return SCM::from_fixnum(0);
        auto* uv = as_obj<UniformVectorObj>(base);
        size_t esz = uv->elem_size();
        HandleScope hs(heap_);
        Handle h_orig = hs.create(a[0]);
        Handle h_base = hs.create(base);
        Handle h_port = hs.create(port);
        static constexpr size_t CHUNK_BYTES = 65536;
        size_t chunk_elems = std::max<size_t>(1, CHUNK_BYTES / esz);
        std::vector<uint8_t> buf(chunk_elems * esz);
        uint64_t total_elems = 0;
        while (total_elems < count) {
            size_t batch = static_cast<size_t>(std::min<uint64_t>(count - total_elems, chunk_elems));
            size_t want_bytes = batch * esz;
            size_t got = read_bytes_from_src(h_port.get(), buf.data(), want_bytes, "uniform-vector-read!");
            size_t full_elems = got / esz;
            auto* uv_now = as_obj<UniformVectorObj>(h_base.get());
            for (size_t i = 0; i < full_elems; ++i) {
                __int128 pos128 = static_cast<__int128>(off) +
                                  static_cast<__int128>(start_u + total_elems + i) * static_cast<__int128>(inc);
                if (pos128 < 0 || pos128 >= static_cast<__int128>(uv_now->length)) {
                    out_of_range("uniform-vector-read!", h_orig.get());
                }
                std::memcpy(uv_now->bytes.data() + static_cast<size_t>(pos128) * esz, buf.data() + i * esz, esz);
            }
            total_elems += full_elems;
            if ((got % esz) != 0) {
                misc_error("uniform-vector-read!", "unexpected end of file while reading uniform vector");
            }
            if (got < want_bytes) break;
            check_pending_signals();
        }
        return make_uinteger(total_elems);
    });

    define_proc("uniform-vector-write", 1, 3, false, [this, write_bytes_to_dst](const SCM* a, size_t nargs) -> SCM {
        SCM base; int64_t off = 0, inc = 0; size_t len = 0;
        if (!unwrap_1d_any_uvec(a[0], base, off, inc, len)) {
            wrong_type_arg("uniform-vector-write", 1, a[0], "uniform vector");
        }
        SCM port = (nargs >= 2 && !a[1].is_undefined()) ? a[1] : current_output_port();
        uint64_t start_u = (nargs >= 3 && !a[2].is_undefined()) ? scm_to_uint64(a[2], "uniform-vector-write", 3) : 0ULL;
        uint64_t end_u = (nargs >= 4 && !a[3].is_undefined()) ? scm_to_uint64(a[3], "uniform-vector-write", 4) : static_cast<uint64_t>(len);
        if (start_u > len) out_of_range("uniform-vector-write", nargs >= 3 ? a[2] : make_uinteger(start_u));
        if (end_u < start_u || end_u > len) out_of_range("uniform-vector-write", nargs >= 4 ? a[3] : make_uinteger(end_u));
        uint64_t count = end_u - start_u;
        if (count == 0) return SCM::from_fixnum(0);
        auto* uv = as_obj<UniformVectorObj>(base);
        size_t esz = uv->elem_size();
        HandleScope hs(heap_);
        Handle h_orig = hs.create(a[0]);
        Handle h_base = hs.create(base);
        Handle h_port = hs.create(port);
        static constexpr size_t CHUNK_BYTES = 65536;
        size_t chunk_elems = std::max<size_t>(1, CHUNK_BYTES / esz);
        std::vector<uint8_t> buf(chunk_elems * esz);
        uint64_t total_elems = 0;
        while (total_elems < count) {
            size_t batch = static_cast<size_t>(std::min<uint64_t>(count - total_elems, chunk_elems));
            auto* uv_now = as_obj<UniformVectorObj>(h_base.get());
            for (size_t i = 0; i < batch; ++i) {
                __int128 pos128 = static_cast<__int128>(off) +
                                  static_cast<__int128>(start_u + total_elems + i) * static_cast<__int128>(inc);
                if (pos128 < 0 || pos128 >= static_cast<__int128>(uv_now->length)) {
                    out_of_range("uniform-vector-write", h_orig.get());
                }
                std::memcpy(buf.data() + i * esz, uv_now->bytes.data() + static_cast<size_t>(pos128) * esz, esz);
            }
            size_t want_bytes = batch * esz;
            size_t put = write_bytes_to_dst(h_port.get(), buf.data(), want_bytes, "uniform-vector-write");
            total_elems += put / esz;
            if (put < want_bytes) break;
            check_pending_signals();
        }
        return make_uinteger(total_elems);
    });

    define_proc("uniform-array-read!", 1, 3, false, [this, read_bytes_from_src](const SCM* a, size_t nargs) -> SCM {
        if (is_array(a[0]) && as_obj<ArrayObj>(a[0])->enclosed) {
            wrong_type_arg("uniform-array-read!", 1, a[0], "uniform array");
        }
        SCM base; int64_t off = 0; std::vector<ArrayDim> dims;
        get_array_info(a[0], base, off, dims, "uniform-array-read!", 1);
        if (!is_uniform_vector(base)) wrong_type_arg("uniform-array-read!", 1, a[0], "uniform array");
        if (dims.empty()) out_of_range("uniform-array-read!", a[0]);
        SCM port = (nargs >= 2 && !a[1].is_undefined()) ? a[1] : current_input_port();
        int64_t start = (nargs >= 3 && !a[2].is_undefined()) ? scm_to_int64(a[2], "uniform-array-read!", 3) : 0;
        bool has_end = (nargs >= 4 && !a[3].is_undefined());
        int64_t end_arg = has_end ? scm_to_int64(a[3], "uniform-array-read!", 4) : 0;
        __int128 total128 = 1;
        for (const auto& d : dims) {
            if (d.ubnd < d.lbnd) { total128 = 0; break; }
            __int128 dlen = static_cast<__int128>(d.ubnd) - static_cast<__int128>(d.lbnd) + 1;
            if (total128 > (1LL << 28) / dlen) out_of_range("uniform-array-read!", a[0]);
            total128 *= dlen;
        }
        size_t total = static_cast<size_t>(total128);
        int64_t end = has_end ? end_arg : static_cast<int64_t>(total);
        if (start < 0 || static_cast<size_t>(start) > total) out_of_range("uniform-array-read!", nargs >= 3 ? a[2] : make_integer(start));
        if (end < start || static_cast<size_t>(end) > total) out_of_range("uniform-array-read!", nargs >= 4 ? a[3] : make_integer(end));
        size_t count = static_cast<size_t>(end - start);
        if (count == 0) return SCM::from_fixnum(0);
        auto* uv = as_obj<UniformVectorObj>(base);
        size_t esz = uv->elem_size();
        if (count > (1ULL << 28) / esz) out_of_range("uniform-array-read!", a[0]);
        HandleScope hs(heap_);
        Handle h_orig = hs.create(a[0]);
        Handle h_base = hs.create(base);
        Handle h_port = hs.create(port);
        std::vector<uint8_t> buf(count * esz);
        size_t got = read_bytes_from_src(h_port.get(), buf.data(), buf.size(), "uniform-array-read!");
        size_t full_elems = got / esz;
        auto* uv_now = as_obj<UniformVectorObj>(h_base.get());
        size_t idx = 0;
        std::function<void(size_t, int64_t)> scatter = [&](size_t d, int64_t pos) {
            if (idx >= static_cast<size_t>(start) + full_elems) return;
            if (d == dims.size()) {
                if (idx >= static_cast<size_t>(start)) {
                    size_t bi = idx - static_cast<size_t>(start);
                    if (pos < 0 || static_cast<size_t>(pos) >= uv_now->length) out_of_range("uniform-array-read!", h_orig.get());
                    std::memcpy(uv_now->bytes.data() + static_cast<size_t>(pos) * esz, buf.data() + bi * esz, esz);
                }
                ++idx;
                return;
            }
            __int128 lb = dims[d].lbnd, ub = dims[d].ubnd, inc = dims[d].inc;
            for (__int128 i = lb; i <= ub; ++i) {
                if (idx >= static_cast<size_t>(start) + full_elems) return;
                int64_t np = static_cast<int64_t>(static_cast<__int128>(pos) + (i - lb) * inc);
                scatter(d + 1, np);
            }
        };
        scatter(0, off);
        if ((got % esz) != 0) {
            misc_error("uniform-array-read!", "unexpected end of file while reading uniform array");
        }
        return make_uinteger(full_elems);
    });

    define_proc("uniform-array-write", 1, 3, false, [this, write_bytes_to_dst](const SCM* a, size_t nargs) -> SCM {
        if (is_array(a[0]) && as_obj<ArrayObj>(a[0])->enclosed) {
            wrong_type_arg("uniform-array-write", 1, a[0], "uniform array");
        }
        SCM base; int64_t off = 0; std::vector<ArrayDim> dims;
        get_array_info(a[0], base, off, dims, "uniform-array-write", 1);
        if (!is_uniform_vector(base)) wrong_type_arg("uniform-array-write", 1, a[0], "uniform array");
        if (dims.empty()) out_of_range("uniform-array-write", a[0]);
        SCM port = (nargs >= 2 && !a[1].is_undefined()) ? a[1] : current_output_port();
        int64_t start = (nargs >= 3 && !a[2].is_undefined()) ? scm_to_int64(a[2], "uniform-array-write", 3) : 0;
        bool has_end = (nargs >= 4 && !a[3].is_undefined());
        int64_t end_arg = has_end ? scm_to_int64(a[3], "uniform-array-write", 4) : 0;
        __int128 total128 = 1;
        for (const auto& d : dims) {
            if (d.ubnd < d.lbnd) { total128 = 0; break; }
            __int128 dlen = static_cast<__int128>(d.ubnd) - static_cast<__int128>(d.lbnd) + 1;
            if (total128 > (1LL << 28) / dlen) out_of_range("uniform-array-write", a[0]);
            total128 *= dlen;
        }
        size_t total = static_cast<size_t>(total128);
        int64_t end = has_end ? end_arg : static_cast<int64_t>(total);
        if (start < 0 || static_cast<size_t>(start) > total) out_of_range("uniform-array-write", nargs >= 3 ? a[2] : make_integer(start));
        if (end < start || static_cast<size_t>(end) > total) out_of_range("uniform-array-write", nargs >= 4 ? a[3] : make_integer(end));
        size_t count = static_cast<size_t>(end - start);
        if (count == 0) return SCM::from_fixnum(0);
        auto* uv = as_obj<UniformVectorObj>(base);
        size_t esz = uv->elem_size();
        if (count > (1ULL << 28) / esz) out_of_range("uniform-array-write", a[0]);
        std::vector<uint8_t> buf(count * esz);
        size_t idx = 0;
        std::function<void(size_t, int64_t)> gather = [&](size_t d, int64_t pos) {
            if (idx >= static_cast<size_t>(end)) return;
            if (d == dims.size()) {
                if (idx >= static_cast<size_t>(start)) {
                    size_t bi = idx - static_cast<size_t>(start);
                    if (pos < 0 || static_cast<size_t>(pos) >= uv->length) out_of_range("uniform-array-write", a[0]);
                    std::memcpy(buf.data() + bi * esz, uv->bytes.data() + static_cast<size_t>(pos) * esz, esz);
                }
                ++idx;
                return;
            }
            __int128 lb = dims[d].lbnd, ub = dims[d].ubnd, inc = dims[d].inc;
            for (__int128 i = lb; i <= ub; ++i) {
                if (idx >= static_cast<size_t>(end)) return;
                int64_t np = static_cast<int64_t>(static_cast<__int128>(pos) + (i - lb) * inc);
                gather(d + 1, np);
            }
        };
        gather(0, off);
        HandleScope hs(heap_);
        Handle h_port = hs.create(port);
        size_t put = write_bytes_to_dst(h_port.get(), buf.data(), buf.size(), "uniform-array-write");
        return make_uinteger(put / esz);
    });

    // ========================================================================
    // BitVectors
    // ========================================================================
    define_proc("bitvector?", 1, 0, false, [](const SCM* a, size_t) -> SCM { return SCM::from_bool(is_bitvector(a[0])); });
    define_proc("make-bitvector", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        int64_t n = scm_to_int64(a[0], "make-bitvector", 1);
        constexpr int64_t MAX_BV_LEN = 1LL << 33; // 1 GiB
        if (n < 0 || n > MAX_BV_LEN) out_of_range("make-bitvector", a[0]);
        bool fill = false;
        if (nargs >= 2 && !a[1].is_undefined()) {
            fill = a[1].is_true();
        }
        try {
            return heap_.alloc_scm<BitVectorObj>(static_cast<size_t>(n), fill);
        } catch (const std::bad_alloc&) {
            out_of_range("make-bitvector", a[0]);
        }
    });
    define_proc("bitvector", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        SCM lst = nargs > 0 ? a[0] : SCM_EOL;
        int64_t n = scm_ilength(lst);
        if (n < 0) wrong_type_arg("bitvector", 1, lst, "list");
        HandleScope hs(heap_);
        Handle h_lst = hs.create(lst);
        auto* bv = heap_.alloc<BitVectorObj>(static_cast<size_t>(n), false);
        size_t i = 0;
        for (SCM cur = h_lst.get(); is_pair(cur); cur = cdr(cur)) {
            bv->set(i++, car(cur).is_true());
        }
        return SCM::from_obj(bv);
    });
    define_proc("bitvector-length", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_bitvector(a[0])) wrong_type_arg("bitvector-length", 1, a[0], "bitvector");
        return make_uinteger(as_obj<BitVectorObj>(a[0])->length);
    });
    define_proc("bitvector-ref", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        BitVectorObj* bv = nullptr; int64_t off = 0, inc = 0; size_t len = 0;
        if (!unwrap_1d_bitvector(a[0], bv, off, inc, len)) wrong_type_arg("bitvector-ref", 1, a[0], "bitvector");
        int64_t k = scm_to_int64(a[1], "bitvector-ref", 2);
        if (k < 0 || static_cast<size_t>(k) >= len) out_of_range("bitvector-ref", a[1]);
        __int128 pos = static_cast<__int128>(off) + static_cast<__int128>(k) * static_cast<__int128>(inc);
        if (pos < 0 || pos >= static_cast<__int128>(bv->length)) out_of_range("bitvector-ref", a[1]);
        return SCM::from_bool(bv->get(static_cast<size_t>(pos)));
    });
    define_proc("bitvector-set!", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        BitVectorObj* bv = nullptr; int64_t off = 0, inc = 0; size_t len = 0;
        if (!unwrap_1d_bitvector(a[0], bv, off, inc, len)) wrong_type_arg("bitvector-set!", 1, a[0], "bitvector");
        int64_t k = scm_to_int64(a[1], "bitvector-set!", 2);
        if (k < 0 || static_cast<size_t>(k) >= len) out_of_range("bitvector-set!", a[1]);
        __int128 pos = static_cast<__int128>(off) + static_cast<__int128>(k) * static_cast<__int128>(inc);
        if (pos < 0 || pos >= static_cast<__int128>(bv->length)) out_of_range("bitvector-set!", a[1]);
        bv->set(static_cast<size_t>(pos), a[2].is_true());
        return SCM_UNSPECIFIED;
    });
    define_proc("bitvector->list", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        BitVectorObj* bv = nullptr; int64_t off = 0, inc = 0; size_t len = 0;
        if (!unwrap_1d_bitvector(a[0], bv, off, inc, len)) wrong_type_arg("bitvector->list", 1, a[0], "bitvector");
        if (len > (1ULL << 26)) out_of_range("bitvector->list", a[0]);
        HandleScope hs(heap_);
        Handle h_orig = hs.create(a[0]);
        Handle h_bv = hs.create(SCM::from_obj(bv));
        Handle h_res = hs.create(SCM_EOL);
        for (size_t i = len; i > 0; --i) {
            auto* bvp = as_obj<BitVectorObj>(h_bv.get());
            __int128 pos = static_cast<__int128>(off) + static_cast<__int128>(i - 1) * static_cast<__int128>(inc);
            if (pos < 0 || pos >= static_cast<__int128>(bvp->length)) out_of_range("bitvector->list", h_orig.get());
            h_res.set(cons(imm_bool(bvp->get(static_cast<size_t>(pos))), h_res));
        }
        return h_res.get();
    });
    define_proc("list->bitvector", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        int64_t n = scm_ilength(a[0]);
        if (n < 0) wrong_type_arg("list->bitvector", 1, a[0], "list");
        HandleScope hs(heap_);
        Handle h_lst = hs.create(a[0]);
        auto* bv = heap_.alloc<BitVectorObj>(static_cast<size_t>(n), false);
        size_t i = 0;
        for (SCM cur = h_lst.get(); is_pair(cur); cur = cdr(cur)) {
            bv->set(i++, car(cur).is_true());
        }
        return SCM::from_obj(bv);
    });
    define_proc("bitvector-fill!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        BitVectorObj* bv = nullptr; int64_t off = 0, inc = 0; size_t len = 0;
        if (!unwrap_1d_bitvector(a[0], bv, off, inc, len)) wrong_type_arg("bitvector-fill!", 1, a[0], "bitvector");
        bool v = a[1].is_true();
        if (len == 0) return SCM_UNSPECIFIED;
        if (inc == 0) {
            if (off < 0 || static_cast<size_t>(off) >= bv->length) out_of_range("bitvector-fill!", a[0]);
            bv->set(static_cast<size_t>(off), v);
            return SCM_UNSPECIFIED;
        }
        for (size_t i = 0; i < len; ++i) {
            __int128 pos = static_cast<__int128>(off) + static_cast<__int128>(i) * static_cast<__int128>(inc);
            if (pos < 0 || pos >= static_cast<__int128>(bv->length)) out_of_range("bitvector-fill!", a[0]);
            bv->set(static_cast<size_t>(pos), v);
        }
        return SCM_UNSPECIFIED;
    });
    define_proc("bit-count", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!a[0].is_bool()) wrong_type_arg("bit-count", 1, a[0], "boolean");
        BitVectorObj* bv = nullptr; int64_t off = 0, inc = 0; size_t len = 0;
        if (!unwrap_1d_bitvector(a[1], bv, off, inc, len)) wrong_type_arg("bit-count", 2, a[1], "bitvector");
        bool target = a[0].is_true();
        if (len == 0) return SCM::from_fixnum(0);
        if (inc == 0) {
            if (off < 0 || static_cast<size_t>(off) >= bv->length) out_of_range("bit-count", a[1]);
            return make_uinteger(bv->get(static_cast<size_t>(off)) == target ? len : 0u);
        }
        size_t cnt = 0;
        for (size_t i = 0; i < len; ++i) {
            __int128 pos = static_cast<__int128>(off) + static_cast<__int128>(i) * static_cast<__int128>(inc);
            if (pos < 0 || pos >= static_cast<__int128>(bv->length)) out_of_range("bit-count", a[1]);
            if (bv->get(static_cast<size_t>(pos)) == target) ++cnt;
        }
        return make_uinteger(cnt);
    });
    define_proc("bit-position", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!a[0].is_bool()) wrong_type_arg("bit-position", 1, a[0], "boolean");
        BitVectorObj* bv = nullptr; int64_t off = 0, inc = 0; size_t len = 0;
        if (!unwrap_1d_bitvector(a[1], bv, off, inc, len)) wrong_type_arg("bit-position", 2, a[1], "bitvector");
        bool target = a[0].is_true();
        int64_t k = scm_to_int64(a[2], "bit-position", 3);
        if (k < 0 || static_cast<size_t>(k) > len) out_of_range("bit-position", a[2]);
        if (static_cast<size_t>(k) == len) return SCM_BOOL_F;
        if (inc == 0) {
            if (off < 0 || static_cast<size_t>(off) >= bv->length) out_of_range("bit-position", a[1]);
            return bv->get(static_cast<size_t>(off)) == target ? make_uinteger(static_cast<size_t>(k)) : SCM_BOOL_F;
        }
        for (size_t i = static_cast<size_t>(k); i < len; ++i) {
            __int128 pos = static_cast<__int128>(off) + static_cast<__int128>(i) * static_cast<__int128>(inc);
            if (pos < 0 || pos >= static_cast<__int128>(bv->length)) out_of_range("bit-position", a[1]);
            if (bv->get(static_cast<size_t>(pos)) == target) return make_uinteger(i);
        }
        return SCM_BOOL_F;
    });
    define_proc("bit-invert!", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_a0 = hs.create(a[0]);
        BitVectorObj* bv = nullptr; int64_t off = 0, inc = 0; size_t len = 0;
        if (!unwrap_1d_bitvector(h_a0.get(), bv, off, inc, len)) wrong_type_arg("bit-invert!", 1, h_a0.get(), "bitvector");
        if (len == 0) return SCM_UNSPECIFIED;
        if (inc == 0) {
            if (off < 0 || static_cast<size_t>(off) >= bv->length) out_of_range("bit-invert!", h_a0.get());
            if ((len & 1u) != 0) {
                size_t pos = static_cast<size_t>(off);
                bv->set(pos, !bv->get(pos));
            }
            return SCM_UNSPECIFIED;
        }
        for (size_t i = 0; i < len; ++i) {
            if ((i & 0xFFFFu) == 0 && i > 0) check_pending_signals();
            __int128 pos = static_cast<__int128>(off) + static_cast<__int128>(i) * static_cast<__int128>(inc);
            if (pos < 0 || pos >= static_cast<__int128>(bv->length)) out_of_range("bit-invert!", h_a0.get());
            bv->set(static_cast<size_t>(pos), !bv->get(static_cast<size_t>(pos)));
        }
        return SCM_UNSPECIFIED;
    });
    define_proc("bit-set*!", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_a0 = hs.create(a[0]);
        Handle h_a1 = hs.create(a[1]);
        Handle h_a2 = hs.create(a[2]);
        BitVectorObj* bv = nullptr; int64_t boff = 0, binc = 0; size_t blen = 0;
        if (!unwrap_1d_bitvector(h_a0.get(), bv, boff, binc, blen)) wrong_type_arg("bit-set*!", 1, h_a0.get(), "bitvector");
        if (!h_a2.get().is_bool()) wrong_type_arg("bit-set*!", 3, h_a2.get(), "boolean");
        bool val = h_a2.get().is_true();
        BitVectorObj* kv = nullptr; int64_t koff = 0, kinc = 0; size_t klen = 0;
        if (unwrap_1d_bitvector(h_a1.get(), kv, koff, kinc, klen)) {
            if (klen != blen) out_of_range("bit-set*!", h_a1.get());
            if (blen == 0) return SCM_UNSPECIFIED;
            if (kinc == 0) {
                if (koff < 0 || static_cast<size_t>(koff) >= kv->length) out_of_range("bit-set*!", h_a1.get());
                if (!kv->get(static_cast<size_t>(koff))) return SCM_UNSPECIFIED;
                if (binc == 0) {
                    if (boff < 0 || static_cast<size_t>(boff) >= bv->length) out_of_range("bit-set*!", h_a0.get());
                    bv->set(static_cast<size_t>(boff), val);
                    return SCM_UNSPECIFIED;
                }
            }
            for (size_t i = 0; i < blen; ++i) {
                if ((i & 0xFFFFu) == 0 && i > 0) check_pending_signals();
                __int128 kpos = static_cast<__int128>(koff) + static_cast<__int128>(i) * static_cast<__int128>(kinc);
                if (kpos < 0 || kpos >= static_cast<__int128>(kv->length)) out_of_range("bit-set*!", h_a1.get());
                if (kv->get(static_cast<size_t>(kpos))) {
                    __int128 bpos = static_cast<__int128>(boff) + static_cast<__int128>(i) * static_cast<__int128>(binc);
                    if (bpos < 0 || bpos >= static_cast<__int128>(bv->length)) out_of_range("bit-set*!", h_a0.get());
                    bv->set(static_cast<size_t>(bpos), val);
                }
            }
            return SCM_UNSPECIFIED;
        }
        UniformVectorObj* uv = nullptr; int64_t off = 0, inc = 0; size_t len = 0;
        if (unwrap_1d_typed_uvec(h_a1.get(), UniformType::U32, uv, off, inc, len)) {
            size_t eff_len = (inc == 0 && len > 0) ? 1u : len;
            for (size_t i = 0; i < eff_len; ++i) {
                if ((i & 0xFFFFu) == 0 && i > 0) check_pending_signals();
                __int128 pos128 = static_cast<__int128>(off) + static_cast<__int128>(i) * static_cast<__int128>(inc);
                if (pos128 < 0 || pos128 >= static_cast<__int128>(uv->length)) out_of_range("bit-set*!", h_a1.get());
                uint32_t idx = 0;
                std::memcpy(&idx, uv->bytes.data() + static_cast<size_t>(pos128) * 4, 4);
                if (static_cast<size_t>(idx) >= blen) out_of_range("bit-set*!", make_uinteger(idx));
            }
            for (size_t i = 0; i < eff_len; ++i) {
                __int128 pos128 = static_cast<__int128>(off) + static_cast<__int128>(i) * static_cast<__int128>(inc);
                uint32_t idx = 0;
                std::memcpy(&idx, uv->bytes.data() + static_cast<size_t>(pos128) * 4, 4);
                __int128 bpos = static_cast<__int128>(boff) + static_cast<__int128>(idx) * static_cast<__int128>(binc);
                if (bpos < 0 || bpos >= static_cast<__int128>(bv->length)) out_of_range("bit-set*!", h_a0.get());
                bv->set(static_cast<size_t>(bpos), val);
            }
            return SCM_UNSPECIFIED;
        }
        wrong_type_arg("bit-set*!", 2, h_a1.get(), "bitvector or u32vector");
    });
    define_proc("bit-count*", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_a0 = hs.create(a[0]);
        Handle h_a1 = hs.create(a[1]);
        Handle h_a2 = hs.create(a[2]);
        BitVectorObj* bv = nullptr; int64_t boff = 0, binc = 0; size_t blen = 0;
        if (!unwrap_1d_bitvector(h_a0.get(), bv, boff, binc, blen)) wrong_type_arg("bit-count*", 1, h_a0.get(), "bitvector");
        if (!h_a2.get().is_bool()) wrong_type_arg("bit-count*", 3, h_a2.get(), "boolean");
        bool val = h_a2.get().is_true();
        size_t cnt = 0;
        BitVectorObj* kv = nullptr; int64_t koff = 0, kinc = 0; size_t klen = 0;
        if (unwrap_1d_bitvector(h_a1.get(), kv, koff, kinc, klen)) {
            if (klen != blen) out_of_range("bit-count*", h_a1.get());
            if (blen == 0) return SCM::from_fixnum(0);
            if (kinc == 0) {
                if (koff < 0 || static_cast<size_t>(koff) >= kv->length) out_of_range("bit-count*", h_a1.get());
                if (!kv->get(static_cast<size_t>(koff))) return SCM::from_fixnum(0);
                if (binc == 0) {
                    if (boff < 0 || static_cast<size_t>(boff) >= bv->length) out_of_range("bit-count*", h_a0.get());
                    return make_uinteger(bv->get(static_cast<size_t>(boff)) == val ? blen : 0u);
                }
            }
            for (size_t i = 0; i < blen; ++i) {
                if ((i & 0xFFFFu) == 0 && i > 0) check_pending_signals();
                __int128 kpos = static_cast<__int128>(koff) + static_cast<__int128>(i) * static_cast<__int128>(kinc);
                if (kpos < 0 || kpos >= static_cast<__int128>(kv->length)) out_of_range("bit-count*", h_a1.get());
                if (kv->get(static_cast<size_t>(kpos))) {
                    __int128 bpos = static_cast<__int128>(boff) + static_cast<__int128>(i) * static_cast<__int128>(binc);
                    if (bpos < 0 || bpos >= static_cast<__int128>(bv->length)) out_of_range("bit-count*", h_a0.get());
                    if (bv->get(static_cast<size_t>(bpos)) == val) ++cnt;
                }
            }
            return make_uinteger(cnt);
        }
        UniformVectorObj* uv = nullptr; int64_t off = 0, inc = 0; size_t len = 0;
        if (unwrap_1d_typed_uvec(h_a1.get(), UniformType::U32, uv, off, inc, len)) {
            if (inc == 0 && len > 0) {
                __int128 pos128 = static_cast<__int128>(off);
                if (pos128 < 0 || pos128 >= static_cast<__int128>(uv->length)) out_of_range("bit-count*", h_a1.get());
                uint32_t idx = 0;
                std::memcpy(&idx, uv->bytes.data() + static_cast<size_t>(pos128) * 4, 4);
                if (static_cast<size_t>(idx) >= blen) out_of_range("bit-count*", make_uinteger(idx));
                __int128 bpos = static_cast<__int128>(boff) + static_cast<__int128>(idx) * static_cast<__int128>(binc);
                if (bpos < 0 || bpos >= static_cast<__int128>(bv->length)) out_of_range("bit-count*", h_a0.get());
                return make_uinteger(bv->get(static_cast<size_t>(bpos)) == val ? len : 0u);
            }
            for (size_t i = 0; i < len; ++i) {
                __int128 pos128 = static_cast<__int128>(off) + static_cast<__int128>(i) * static_cast<__int128>(inc);
                if (pos128 < 0 || pos128 >= static_cast<__int128>(uv->length)) out_of_range("bit-count*", h_a1.get());
                uint32_t idx = 0;
                std::memcpy(&idx, uv->bytes.data() + static_cast<size_t>(pos128) * 4, 4);
                if (static_cast<size_t>(idx) >= blen) out_of_range("bit-count*", make_uinteger(idx));
                __int128 bpos = static_cast<__int128>(boff) + static_cast<__int128>(idx) * static_cast<__int128>(binc);
                if (bpos < 0 || bpos >= static_cast<__int128>(bv->length)) out_of_range("bit-count*", h_a0.get());
                if (bv->get(static_cast<size_t>(bpos)) == val) ++cnt;
            }
            return make_uinteger(cnt);
        }
        wrong_type_arg("bit-count*", 2, h_a1.get(), "bitvector or u32vector");
    });

    // ========================================================================
    // Multi-Dimensional Arrays (unif.c, ramap.c)
    // ========================================================================
    define_proc("array?", 1, 0, false, [](const SCM* a, size_t) -> SCM { return SCM::from_bool(is_any_array(a[0])); });
    define_proc("typed-array?", 2, 0, false, [](const SCM* a, size_t) -> SCM {
        if (!is_any_array(a[0])) return SCM_BOOL_F;
        return SCM::from_bool(array_type_sym(a[0]) == a[1]);
    });
    define_proc("array-type", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_any_array(a[0]) || (is_array(a[0]) && as_obj<ArrayObj>(a[0])->enclosed)) {
            wrong_type_arg("array-type", 1, a[0], "array");
        }
        return array_type_sym(a[0]);
    });
    define_proc("array-prototype", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_any_array(a[0])) wrong_type_arg("array-prototype", 1, a[0], "array");
        if (is_array(a[0]) && as_obj<ArrayObj>(a[0])->enclosed) return SCM_UNSPECIFIED;
        SCM base = is_array(a[0]) ? as_obj<ArrayObj>(a[0])->base_vec : a[0];
        if (is_vector(base) || is_weak_vector(base)) return SCM_EOL;
        if (is_string(base)) return SCM::from_char('a');
        if (is_bitvector(base)) return SCM_BOOL_T;
        if (is_uniform_vector(base)) {
            switch (as_obj<UniformVectorObj>(base)->utype) {
            case UniformType::S8:  return SCM::from_char('\0');
            case UniformType::S16: return make_symbol("s");
            case UniformType::U32: return SCM::from_fixnum(1);
            case UniformType::S32: return SCM::from_fixnum(-1);
            case UniformType::S64: return make_symbol("l");
            case UniformType::F32: return make_real(1.0);
            case UniformType::F64: return make_fraction(imm_fixnum(1), imm_fixnum(3));
            case UniformType::C64: return make_complex(0.0, 1.0);
            default: {
                HandleScope hs(heap_);
                Handle h_sym = hs.create(make_symbol(uniform_type_tag(as_obj<UniformVectorObj>(base)->utype)));
                misc_error("array-prototype", "no prototype for array type ~S", list1(h_sym));
            }
            }
        }
        wrong_type_arg("array-prototype", 1, a[0], "array");
    });
    define_proc("array-contents", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_any_array(a[0]) || (is_array(a[0]) && as_obj<ArrayObj>(a[0])->enclosed)) {
            wrong_type_arg("array-contents", 1, a[0], "array");
        }
        bool strict = (nargs >= 2 && !a[1].is_undefined() && a[1].is_true());
        if (!is_array(a[0])) return a[0];
        auto* ar = as_obj<ArrayObj>(a[0]);
        if (ar->dims.size() == 1) {
            // In Guile 1.8.8, 1D bitvector slices with non-zero offset or non-unit stride fail under strict=#t.
            if (strict && is_bitvector(ar->base_vec)) {
                size_t bv_len = as_obj<BitVectorObj>(ar->base_vec)->length;
                __int128 dlen = (ar->dims[0].ubnd < ar->dims[0].lbnd) ? 0
                    : (static_cast<__int128>(ar->dims[0].ubnd) - static_cast<__int128>(ar->dims[0].lbnd) + 1);
                if (ar->base_offset != 0 || (dlen > 1 && ar->dims[0].inc != 1) ||
                    static_cast<__int128>(bv_len) != dlen) {
                    return SCM_BOOL_F;
                }
            }
            return a[0];
        }
        // Check contiguity in row-major order and compute total length.
        bool any_empty = false;
        for (const auto& d : ar->dims) {
            if (d.ubnd < d.lbnd) { any_empty = true; break; }
        }
        if (any_empty) {
            HandleScope hs(heap_);
            Handle h_type = hs.create(array_type_sym(a[0]));
            return make_base_vec_for_type(h_type.get(), 0, SCM_UNDEFINED);
        }
        if (ar->dims.empty()) {
            // 0D array -> 1-element 1D view (or base vec if length == 1 and offset == 0)
            if (ar->base_offset == 0 && base_vec_length(ar->base_vec) == 1) return ar->base_vec;
            if (strict && is_bitvector(ar->base_vec)) return SCM_BOOL_F;
            HandleScope hs(heap_);
            Handle h_base = hs.create(ar->base_vec);
            auto* out = heap_.alloc<ArrayObj>();
            out->base_vec.set(heap_, out, h_base.get());
            out->base_offset = ar->base_offset;
            out->dims = {{0, 0, 1}};
            out->contiguous = true;
            return SCM::from_obj(out);
        }
        // Skip length-1 dimensions (which may have inc == 0 in make-shared-array)
        bool have_inc = false;
        int64_t expected_inc = 1;
        int64_t inner_inc = 1;
        __int128 total = 1;
        for (size_t i = ar->dims.size(); i > 0; --i) {
            const auto& d = ar->dims[i - 1];
            __int128 dlen = static_cast<__int128>(d.ubnd) - static_cast<__int128>(d.lbnd) + 1;
            if (dlen > 1) {
                if (!have_inc) {
                    expected_inc = d.inc;
                    inner_inc = d.inc;
                    have_inc = true;
                } else if (d.inc != expected_inc) {
                    return SCM_BOOL_F;
                }
                __int128 next_inc = static_cast<__int128>(expected_inc) * dlen;
                if (next_inc < std::numeric_limits<int64_t>::min() || next_inc > std::numeric_limits<int64_t>::max()) {
                    return SCM_BOOL_F;
                }
                expected_inc = static_cast<int64_t>(next_inc);
            }
            if (total > static_cast<__int128>(std::numeric_limits<int64_t>::max()) / dlen) return SCM_BOOL_F;
            total *= dlen;
        }
        if (ar->base_offset == 0 && inner_inc == 1 &&
            static_cast<__int128>(base_vec_length(ar->base_vec)) == total) {
            return ar->base_vec;
        }
        if (strict && is_bitvector(ar->base_vec)) return SCM_BOOL_F;
        HandleScope hs(heap_);
        Handle h_base = hs.create(ar->base_vec);
        auto* out = heap_.alloc<ArrayObj>();
        out->base_vec.set(heap_, out, h_base.get());
        out->base_offset = ar->base_offset;
        out->dims = {{0, static_cast<int64_t>(total) - 1, inner_inc}};
        out->contiguous = (inner_inc == 1);
        return SCM::from_obj(out);
    });
    define_proc("array-rank", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_any_array(a[0])) wrong_type_arg("array-rank", 1, a[0], "array");
        if (is_array(a[0])) return make_uinteger(as_obj<ArrayObj>(a[0])->dims.size());
        return make_integer(1);
    });
    define_proc("array-dimensions", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        SCM base; int64_t off; std::vector<ArrayDim> dims;
        get_array_info(a[0], base, off, dims, "array-dimensions", 1);
        HandleScope hs(heap_);
        Handle h_res = hs.create(SCM_EOL);
        Handle h_spec = hs.create(SCM_BOOL_F);
        for (size_t i = dims.size(); i > 0; --i) {
            auto& d = dims[i - 1];
            if (d.lbnd == 0) {
                int64_t sz = 0;
                if (checked_span_len(0, d.ubnd, sz)) {
                    h_spec.set(make_integer(sz));
                } else {
                    Handle h_ub = hs.create(make_integer(d.ubnd));
                    h_spec.set(scm_num_add(h_ub.get(), SCM::from_fixnum(1)));
                }
            } else {
                Handle h_lo = hs.create(make_integer(d.lbnd));
                Handle h_hi = hs.create(make_integer(d.ubnd));
                h_spec.set(list2(h_lo, h_hi));
            }
            h_res.set(cons(h_spec, h_res));
        }
        return h_res.get();
    });

    define_proc("make-typed-array", 2, 0, true, [](const SCM* a, size_t nargs) -> SCM {
        SCM bounds = nargs > 2 ? a[2] : SCM_EOL;
        return make_typed_array_core(a[0], a[1], bounds, "make-typed-array", 3);
    });
    define_proc("make-array", 1, 0, true, [](const SCM* a, size_t nargs) -> SCM {
        SCM bounds = nargs > 1 ? a[1] : SCM_EOL;
        return make_typed_array_core(SCM_BOOL_T, a[0], bounds, "make-array", 2);
    });

    define_proc("array-in-bounds?", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        SCM base; int64_t off; std::vector<ArrayDim> dims;
        get_array_info(a[0], base, off, dims, "array-in-bounds?", 1);
        SCM idxs = nargs > 1 ? a[1] : SCM_EOL;
        int64_t nidxs = scm_ilength(idxs);
        if (nidxs < 0 || static_cast<size_t>(nidxs) != dims.size()) {
            wrong_num_args("array-in-bounds?");
        }
        size_t d = 0;
        bool in_bounds = true;
        while (is_pair(idxs)) {
            SCM ix = car(idxs);
            if (!is_exact_integer(ix)) wrong_type_arg("array-in-bounds?", 2, ix, "integer");
            if (is_bignum(ix)) {
                auto& bv = as_obj<BignumObj>(ix)->val;
                if (bv.fits_i64()) {
                    int64_t v64 = bv.to_i64();
                    if (v64 < dims[d].lbnd || v64 > dims[d].ubnd) in_bounds = false;
                } else {
                    in_bounds = false;
                }
            } else {
                int64_t idx = ix.to_fixnum();
                if (idx < dims[d].lbnd || idx > dims[d].ubnd) in_bounds = false;
            }
            ++d; idxs = cdr(idxs);
        }
        return SCM::from_bool(in_bounds);
    });

    define_proc("array-ref", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        SCM base; int64_t off; std::vector<ArrayDim> dims;
        get_array_info(a[0], base, off, dims, "array-ref", 1);
        SCM idxs = nargs > 1 ? a[1] : SCM_EOL;
        size_t d = 0;
        __int128 pos = off;
        while (is_pair(idxs)) {
            if (d >= dims.size()) wrong_num_args("array-ref");
            int64_t idx = scm_to_int64(car(idxs), "array-ref", 2);
            if (idx < dims[d].lbnd || idx > dims[d].ubnd) out_of_range("array-ref", car(idxs));
            pos += (static_cast<__int128>(idx) - static_cast<__int128>(dims[d].lbnd)) * static_cast<__int128>(dims[d].inc);
            ++d; idxs = cdr(idxs);
        }
        if (d != dims.size()) wrong_num_args("array-ref");
        if (pos < 0 || pos >= static_cast<__int128>(base_vec_length(base))) out_of_range("array-ref", a[0]);
        return base_vec_ref(base, static_cast<size_t>(pos));
    });

    define_proc("array-set!", 2, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (is_array(a[0]) && as_obj<ArrayObj>(a[0])->enclosed) {
            wrong_type_arg("array-set!", 1, a[0], "non-enclosed array");
        }
        SCM base; int64_t off; std::vector<ArrayDim> dims;
        get_array_info(a[0], base, off, dims, "array-set!", 1);
        SCM val = a[1];
        SCM idxs = nargs > 2 ? a[2] : SCM_EOL;
        size_t d = 0;
        __int128 pos = off;
        while (is_pair(idxs)) {
            if (d >= dims.size()) misc_error("array-set!", "wrong number of indices");
            int64_t idx = scm_to_int64(car(idxs), "array-set!", 3);
            if (idx < dims[d].lbnd || idx > dims[d].ubnd) out_of_range("array-set!", car(idxs));
            pos += (static_cast<__int128>(idx) - static_cast<__int128>(dims[d].lbnd)) * static_cast<__int128>(dims[d].inc);
            ++d; idxs = cdr(idxs);
        }
        if (d != dims.size()) misc_error("array-set!", "wrong number of indices");
        if (pos < 0 || pos >= static_cast<__int128>(base_vec_length(base))) out_of_range("array-set!", a[0]);
        base_vec_set(base, static_cast<size_t>(pos), val);
        return SCM_UNSPECIFIED;
    });

    define_proc("array->list", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return array_to_list_impl(a[0]);
    });

    define_proc("list->typed-array", 3, 0, false, [](const SCM* a, size_t) -> SCM {
        return list_to_typed_array_named(a[0], a[1], a[2], "list->typed-array", 2, 3);
    });
    define_proc("list->array", 2, 0, false, [](const SCM* a, size_t) -> SCM {
        return list_to_typed_array_named(SCM_BOOL_T, a[0], a[1], "list->array", 1, 2);
    });

    auto prot_to_type = [this](SCM prot, const char* subr) -> SCM {
        if (prot == SCM_BOOL_T) return make_symbol("b");
        if (prot == SCM_EOL || prot == SCM_BOOL_F) return SCM_BOOL_T;
        if (prot.is_char()) {
            if (prot.to_char() == 0) return make_symbol("s8");
            return make_symbol("a");
        }
        if (prot.is_fixnum()) {
            int64_t v = prot.to_fixnum();
            if (v > 0) return make_symbol("u32");
            return make_symbol("s32");
        }
        if (is_bignum(prot)) {
            return as_obj<BignumObj>(prot)->val.is_neg() ? make_symbol("s32") : make_symbol("u32");
        }
        if (is_fraction(prot)) return make_symbol("f64");
        if (is_real_obj(prot)) return make_symbol("f32");
        if (is_complex_obj(prot)) return make_symbol("c64");
        if (is_symbol(prot)) {
            const std::string& nm = as_obj<SymbolObj>(prot)->name;
            if (nm == "s" || nm == "l") {
                wrong_type_arg(subr, 2, prot, "prototype");
            }
        }
        return SCM_BOOL_T;
    };
    define_proc("dimensions->uniform-array", 2, 1, false, [this, prot_to_type](const SCM* a, size_t nargs) -> SCM {
        HandleScope hs(heap_);
        Handle h_a0 = hs.create(a[0]);
        Handle h_a1 = hs.create(a[1]);
        Handle h_fill = hs.create((nargs >= 3 && !a[2].is_undefined()) ? a[2] : SCM_UNDEFINED);
        Handle h_dims = hs.create(is_exact_integer(h_a0.get()) ? list1(h_a0) : h_a0.get());
        Handle h_type = hs.create(prot_to_type(h_a1.get(), "dimensions->uniform-array"));
        return make_typed_array_core(h_type.get(), h_fill.get(), h_dims.get());
    });
    define_proc("list->uniform-array", 3, 0, false, [prot_to_type](const SCM* a, size_t) -> SCM {
        SCM type_sym = prot_to_type(a[1], "list->uniform-array");
        return list_to_typed_array_impl(type_sym, a[0], a[2]);
    });

    define_proc("array-equal?", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        SCM lst = nargs > 0 ? a[0] : SCM_EOL;
        if (!is_pair(lst)) return SCM_BOOL_T;
        HandleScope hs(heap_);
        Handle h_prev = hs.create(car(lst));
        Handle h_lst = hs.create(cdr(lst));
        while (is_pair(h_lst.get())) {
            if (!scm_equal(h_prev.get(), car(h_lst.get()))) return SCM_BOOL_F;
            h_prev.set(car(h_lst.get()));
            h_lst.set(cdr(h_lst.get()));
        }
        return SCM_BOOL_T;
    });

    define_proc("array-fill!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_array(a[0]) && as_obj<ArrayObj>(a[0])->enclosed) {
            HandleScope hs(heap_);
            Handle h_arr = hs.create(a[0]);
            misc_error("array-fill!", "array shape mismatch: ~S", list1(h_arr));
        }
        SCM base; int64_t off; std::vector<ArrayDim> dims;
        get_array_info(a[0], base, off, dims, "array-fill!", 1);
        for (const auto& d : dims) {
            if (d.ubnd < d.lbnd) return SCM_UNSPECIFIED;
        }
        uint8_t ubuf[16];
        size_t uesz = 0;
        if (is_string(base)) {
            auto* so = as_obj<StringObj>(base);
            if (so->is_read_only()) {
                HandleScope hs(heap_);
                Handle h_base = hs.create(base);
                misc_error("array-fill!", "string is read-only: ~S", list1(h_base));
            }
            if (!a[1].is_char()) wrong_type_arg("array-fill!", 2, a[1], "char");
        } else if (is_uniform_vector(base)) {
            uesz = encode_uniform_elem(as_obj<UniformVectorObj>(base)->utype, a[1], ubuf, "array-fill!", 2);
        }
        const size_t blen = base_vec_length(base);
        std::function<void(size_t, int64_t)> go = [&](size_t d, int64_t pos) {
            if (d == dims.size()) {
                size_t ip = ArrayBaseView::checked_pos(*this, pos, blen, "array-fill!");
                if (uesz > 0) {
                    auto* uv = as_obj<UniformVectorObj>(base);
                    std::memcpy(uv->bytes.data() + ip * uesz, ubuf, uesz);
                } else if (is_bitvector(base)) {
                    as_obj<BitVectorObj>(base)->set(ip, a[1].is_true());
                } else {
                    base_vec_set(base, ip, a[1]);
                }
                return;
            }
            __int128 lb = dims[d].lbnd, ub = dims[d].ubnd, inc = dims[d].inc;
            if (ub >= lb && inc == 0) { go(d + 1, pos); return; }
            for (__int128 i = lb; i <= ub; ++i) {
                int64_t np = static_cast<int64_t>(static_cast<__int128>(pos) + (i - lb) * inc);
                go(d + 1, np);
            }
        };
        go(0, off);
        return SCM_UNSPECIFIED;
    });

    define_proc("array-copy!", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_array(a[1]) && as_obj<ArrayObj>(a[1])->enclosed) {
            wrong_type_arg("array-copy!", 2, a[1], "non-enclosed array");
        }
        SCM b1, b2; int64_t o1, o2; std::vector<ArrayDim> d1, d2;
        get_array_info(a[0], b1, o1, d1, "array-copy!", 1);
        get_array_info(a[1], b2, o2, d2, "array-copy!", 2);
        int64_t dst_start = o2;
        bool allow_shifted_1d = is_1d_shiftable_array(a[0]) && is_1d_shiftable_array(a[1]);
        match_array_domain(*this, d1, d2, dst_start, "array-copy!", a[1], true, allow_shifted_1d);
        if (is_string(b2)) {
            auto* so = as_obj<StringObj>(b2);
            if (so->is_read_only()) {
                HandleScope hs(heap_);
                Handle h_b2 = hs.create(b2);
                misc_error("array-copy!", "string is read-only: ~S", list1(h_b2));
            }
        }
        for (const auto& d : d1) {
            if (d.ubnd < d.lbnd) return SCM_UNSPECIFIED;
        }
        bool aliased = (b1 == b2) ||
                       (is_string(b1) && is_string(b2) &&
                        as_obj<StringObj>(b1)->shares_buffer_with(*as_obj<StringObj>(b2)));
        HandleScope hs(heap_);
        Handle h_b1 = hs.create(b1);
        Handle h_b2 = hs.create(b2);
        const size_t blen1 = base_vec_length(b1);
        const size_t blen2 = base_vec_length(b2);
        if (aliased) {
            ScmRootVec snap(heap_);
            std::function<void(size_t, int64_t, int64_t)> collect = [&](size_t d, int64_t p1, int64_t p2) {
                if (d == d1.size()) { snap.push_back(base_vec_ref(h_b1.get(), ArrayBaseView::checked_pos(*this, p1, blen1, "array-copy!"))); return; }
                __int128 len = (d1[d].ubnd < d1[d].lbnd) ? 0 : (static_cast<__int128>(d1[d].ubnd) - static_cast<__int128>(d1[d].lbnd) + 1);
                if (len > 0 && d1[d].inc == 0 && d2[d].inc == 0) { collect(d + 1, p1, p2); return; }
                for (__int128 i = 0; i < len; ++i) {
                    int64_t np1 = static_cast<int64_t>(static_cast<__int128>(p1) + i * static_cast<__int128>(d1[d].inc));
                    int64_t np2 = static_cast<int64_t>(static_cast<__int128>(p2) + i * static_cast<__int128>(d2[d].inc));
                    collect(d + 1, np1, np2);
                }
            };
            collect(0, o1, dst_start);
            size_t idx = 0;
            std::function<void(size_t, int64_t, int64_t)> scatter = [&](size_t d, int64_t p1, int64_t p2) {
                if (d == d1.size()) { base_vec_set(h_b2.get(), ArrayBaseView::checked_pos(*this, p2, blen2, "array-copy!"), snap[idx++]); return; }
                __int128 len = (d1[d].ubnd < d1[d].lbnd) ? 0 : (static_cast<__int128>(d1[d].ubnd) - static_cast<__int128>(d1[d].lbnd) + 1);
                if (len > 0 && d1[d].inc == 0 && d2[d].inc == 0) { scatter(d + 1, p1, p2); return; }
                for (__int128 i = 0; i < len; ++i) {
                    int64_t np1 = static_cast<int64_t>(static_cast<__int128>(p1) + i * static_cast<__int128>(d1[d].inc));
                    int64_t np2 = static_cast<int64_t>(static_cast<__int128>(p2) + i * static_cast<__int128>(d2[d].inc));
                    scatter(d + 1, np1, np2);
                }
            };
            scatter(0, o1, dst_start);
            return SCM_UNSPECIFIED;
        }
        Handle h_elt = hs.create(SCM_BOOL_F);
        std::function<void(size_t, int64_t, int64_t)> go = [&](size_t d, int64_t p1, int64_t p2) {
            if (d == d1.size()) {
                h_elt.set(base_vec_ref(h_b1.get(), ArrayBaseView::checked_pos(*this, p1, blen1, "array-copy!")));
                base_vec_set(h_b2.get(), ArrayBaseView::checked_pos(*this, p2, blen2, "array-copy!"), h_elt.get());
                return;
            }
            __int128 len = (d1[d].ubnd < d1[d].lbnd) ? 0 : (static_cast<__int128>(d1[d].ubnd) - static_cast<__int128>(d1[d].lbnd) + 1);
            if (len > 0 && d1[d].inc == 0 && d2[d].inc == 0) { go(d + 1, p1, p2); return; }
            for (__int128 i = 0; i < len; ++i) {
                int64_t np1 = static_cast<int64_t>(static_cast<__int128>(p1) + i * static_cast<__int128>(d1[d].inc));
                int64_t np2 = static_cast<int64_t>(static_cast<__int128>(p2) + i * static_cast<__int128>(d2[d].inc));
                go(d + 1, np1, np2);
            }
        };
        go(0, o1, dst_start);
        return SCM_UNSPECIFIED;
    });

    // Pure C++ leaf helpers for call/cc-reentrant Scheme array-map! / array-for-each /
    // array-index-map! (installed in init_core_ho_scheme_prims).
    define_proc("%array-prepare-iter", 4, 0, false, [this](const SCM* a, size_t) -> SCM {
        // Here: a[0]=amode (0=map!, 1=for-each, 2=index-map!), a[1]=subr-str, a[2]=cb, a[3]=arrays-list (lead . srcs)
        if (!a[0].is_fixnum()) wrong_type_arg("%array-prepare-iter", 1, a[0], "integer");
        int amode = static_cast<int>(a[0].to_fixnum());
        if (amode < 0 || amode > 2) out_of_range("%array-prepare-iter", a[0]);
        std::string sname = is_string(a[1]) ? as_obj<StringObj>(a[1])->to_std_string() : std::string("array-map!");
        SCM cb = a[2];
        if (!is_procedure(cb)) wrong_type_arg(sname.c_str(), amode == 1 ? 1 : 2, cb, "procedure");
        SCM arrs = a[3];
        if (!is_pair(arrs)) wrong_type_arg("%array-prepare-iter", 4, arrs, "non-empty list");
        SCM lead = car(arrs);
        if (amode != 1 && is_array(lead) && as_obj<ArrayObj>(lead)->enclosed) {
            wrong_type_arg(sname.c_str(), 1, lead, "non-enclosed array");
        }
        SCM db; int64_t doff; std::vector<ArrayDim> dd;
        array_extract_info(lead, db, doff, dd, sname.c_str(), amode == 1 ? 2 : 1);
        if (amode != 1 && is_string(db)) {
            auto* so = as_obj<StringObj>(db);
            if (so->is_read_only()) {
                HandleScope hs(heap_);
                Handle h_db = hs.create(db);
                misc_error(sname.c_str(), "string is read-only: ~S", list1(h_db));
            }
        }

        struct SrcInfo { int64_t off; std::vector<ArrayDim> dims; };
        std::vector<SrcInfo> srcs;
        ScmRootVec src_bases(heap_);
        if (amode == 1) {
            src_bases.push_back(db);
            srcs.push_back({doff, dd});
        }
        if (amode == 0 || amode == 1) {
            if (scm_ilength(arrs) < 0) wrong_type_arg(sname.c_str(), 1, arrs, "proper list");
            int src_pos = 3;
            for (SCM cur = cdr(arrs); is_pair(cur); cur = cdr(cur), ++src_pos) {
                SCM sa = car(cur);
                SCM sb; SrcInfo si;
                array_extract_info(sa, sb, si.off, si.dims, sname.c_str(), src_pos);
                bool allow_shifted_1d = is_1d_shiftable_array(lead) && is_1d_shiftable_array(sa);
                match_array_domain(*this, dd, si.dims, si.off, sname.c_str(), sa, false, allow_shifted_1d);
                src_bases.push_back(sb);
                srcs.push_back(std::move(si));
            }
        }
        bool dsubr_1arg = false;
        if (amode == 0 && is_subr(cb)) {
            auto* csub = as_obj<SubrObj>(cb);
            if (srcs.size() >= 2 && csub->req == 1 && csub->opt == 0 && !csub->rst) {
                if (!csub->name.empty() && csub->name[0] == '$') {
                    dsubr_1arg = true;
                } else {
                    wrong_type_arg(sname.c_str(), 2, cb, "procedure");
                }
            }
        }
        bool has_empty_dim = false;
        for (const auto& d : dd) {
            if (d.ubnd < d.lbnd) { has_empty_dim = true; break; }
        }
        if (has_empty_dim) return SCM_BOOL_F;
        __int128 total_n128 = 1;
        for (const auto& d : dd) {
            __int128 len = static_cast<__int128>(d.ubnd) - static_cast<__int128>(d.lbnd) + 1;
            if (total_n128 > static_cast<__int128>(std::numeric_limits<int64_t>::max()) / len) {
                out_of_range(sname.c_str(), lead);
            }
            total_n128 *= len;
        }
        int64_t total_n = static_cast<int64_t>(total_n128);
        if (total_n == 0) return SCM_BOOL_F;

        size_t rank = dd.size();
        size_t nsrcs = srcs.size();
        ScmRootVec meta(heap_);
        meta.reserve(8 + 3 * rank + nsrcs * (2 + rank));
        meta.push_back(SCM::from_fixnum(amode));
        meta.push_back(cb);
        meta.push_back(db);
        meta.push_back(make_integer(doff));
        meta.push_back(SCM::from_bool(dsubr_1arg));
        meta.push_back(make_integer(total_n));
        meta.push_back(SCM::from_fixnum(static_cast<int64_t>(rank)));
        meta.push_back(SCM::from_fixnum(static_cast<int64_t>(nsrcs)));
        for (size_t d = 0; d < rank; ++d) {
            meta.push_back(make_integer(dd[d].lbnd));
            __int128 dlen = static_cast<__int128>(dd[d].ubnd) - static_cast<__int128>(dd[d].lbnd) + 1;
            meta.push_back(make_integer(static_cast<int64_t>(dlen)));
            meta.push_back(make_integer(dd[d].inc));
        }
        for (size_t s = 0; s < nsrcs; ++s) {
            meta.push_back(src_bases[s]);
            meta.push_back(make_integer(srcs[s].off));
            for (size_t d = 0; d < rank; ++d) {
                meta.push_back(make_integer(srcs[s].dims[d].inc));
            }
        }
        return heap_.alloc_vector(meta);
    });

    auto validate_array_base_index = [this](SCM base, int64_t pos, const char* subr) -> size_t {
        if (pos < 0) out_of_range(subr, make_integer(pos));
        size_t len = 0;
        if (is_vector(base)) len = as_obj<VectorObj>(base)->elts.size();
        else if (is_weak_vector(base)) len = as_obj<WeakVectorObj>(base)->elts.size();
        else if (is_string(base)) len = as_obj<StringObj>(base)->len;
        else if (is_uniform_vector(base)) len = as_obj<UniformVectorObj>(base)->length;
        else if (is_bitvector(base)) len = as_obj<BitVectorObj>(base)->length;
        else wrong_type_arg(subr, 1, base, "array base vector");
        if (static_cast<size_t>(pos) >= len) out_of_range(subr, make_integer(pos));
        return static_cast<size_t>(pos);
    };

    define_proc("%array-step-args", 2, 0, false, [this, validate_array_base_index](const SCM* a, size_t) -> SCM {
        // (%array-step-args meta k) -> (dst_pos . args_list) or #f if k >= total_n
        if (!is_vector(a[0])) wrong_type_arg("%array-step-args", 1, a[0], "array iterator state");
        auto* mv = as_obj<VectorObj>(a[0]);
        if (mv->elts.size() < 8) wrong_type_arg("%array-step-args", 1, a[0], "array iterator state");
        int64_t k = scm_to_int64(a[1], "array-map!", 2);
        if (k < 0) out_of_range("%array-step-args", a[1]);
        int64_t total_n = scm_to_int64(mv->elts[5], "array-map!", 1);
        if (k >= total_n) return SCM_BOOL_F;
        if (!mv->elts[0].is_fixnum() || !mv->elts[6].is_fixnum() || !mv->elts[7].is_fixnum()) {
            wrong_type_arg("%array-step-args", 1, a[0], "array iterator state");
        }
        int amode = static_cast<int>(mv->elts[0].to_fixnum());
        int64_t rank_i = mv->elts[6].to_fixnum();
        int64_t nsrcs_i = mv->elts[7].to_fixnum();
        if (rank_i < 0 || nsrcs_i < 0) wrong_type_arg("%array-step-args", 1, a[0], "array iterator state");
        size_t rank = static_cast<size_t>(rank_i);
        size_t nsrcs = static_cast<size_t>(nsrcs_i);
        size_t needed = 8 + 3 * rank + nsrcs * (2 + rank);
        if (rank > MAX_ARRAY_RANK || nsrcs > 65536 || mv->elts.size() < needed) {
            wrong_type_arg("%array-step-args", 1, a[0], "array iterator state");
        }
        bool dsubr_1arg = mv->elts[4].is_true();

        std::vector<int64_t> coords(rank, 0);
        int64_t rem = k;
        for (size_t d = rank; d > 0; --d) {
            int64_t dlen = scm_to_int64(mv->elts[8 + 3 * (d - 1) + 1], "array-map!", 1);
            if (dlen <= 0) wrong_type_arg("%array-step-args", 1, a[0], "array iterator state");
            coords[d - 1] = rem % dlen;
            rem /= dlen;
        }
        int64_t dst_pos = scm_to_int64(mv->elts[3], "array-map!", 1);
        for (size_t d = 0; d < rank; ++d) {
            int64_t dinc = scm_to_int64(mv->elts[8 + 3 * d + 2], "array-map!", 1);
            int64_t term = 0;
            if (__builtin_mul_overflow(coords[d], dinc, &term) ||
                __builtin_add_overflow(dst_pos, term, &dst_pos)) {
                out_of_range("%array-step-args", a[1]);
            }
        }
        HandleScope hs(heap_);
        Handle h_mv = hs.create(a[0]);
        Handle h_args = hs.create(SCM_EOL);
        Handle h_tmp = hs.create(SCM_BOOL_F);
        if (amode == 2) {
            for (size_t d = rank; d > 0; --d) {
                auto* mvp = as_obj<VectorObj>(h_mv.get());
                int64_t lbnd = scm_to_int64(mvp->elts[8 + 3 * (d - 1)], "array-index-map!", 1);
                int64_t idx_val = 0;
                if (__builtin_add_overflow(lbnd, coords[d - 1], &idx_val)) {
                    out_of_range("%array-step-args", a[1]);
                }
                h_tmp.set(make_integer(idx_val));
                h_args.set(cons(h_tmp, h_args));
            }
        } else {
            size_t src_base_off = 8 + 3 * rank;
            size_t stride = 2 + rank;
            size_t count = dsubr_1arg ? (nsrcs > 0 ? 1 : 0) : nsrcs;
            for (size_t s = count; s > 0; --s) {
                auto* mvp = as_obj<VectorObj>(h_mv.get());
                size_t si = src_base_off + (s - 1) * stride;
                SCM sb = mvp->elts[si];
                int64_t spos = scm_to_int64(mvp->elts[si + 1], "array-map!", 1);
                for (size_t d = 0; d < rank; ++d) {
                    int64_t sinc = scm_to_int64(mvp->elts[si + 2 + d], "array-map!", 1);
                    int64_t term = 0;
                    if (__builtin_mul_overflow(coords[d], sinc, &term) ||
                        __builtin_add_overflow(spos, term, &spos)) {
                        out_of_range("%array-step-args", a[1]);
                    }
                }
                size_t upos = validate_array_base_index(sb, spos, "%array-step-args");
                h_tmp.set(array_base_vec_ref(sb, upos));
                h_args.set(cons(h_tmp, h_args));
            }
        }
        h_tmp.set(make_integer(dst_pos));
        return cons(h_tmp, h_args);
    });

    define_proc("%array-step-write!", 3, 0, false, [this, validate_array_base_index](const SCM* a, size_t) -> SCM {
        if (!is_vector(a[0])) wrong_type_arg("%array-step-write!", 1, a[0], "array iterator state");
        auto* mv = as_obj<VectorObj>(a[0]);
        if (mv->elts.size() < 8) wrong_type_arg("%array-step-write!", 1, a[0], "array iterator state");
        int64_t dst_pos = scm_to_int64(a[1], "array-map!", 2);
        size_t upos = validate_array_base_index(mv->elts[2], dst_pos, "%array-step-write!");
        if (is_bitvector(mv->elts[2])) {
            as_obj<BitVectorObj>(mv->elts[2])->set(upos, a[2].is_true());
        } else {
            array_base_vec_set(mv->elts[2], upos, a[2]);
        }
        return SCM_UNSPECIFIED;
    });

    define_proc("make-shared-array", 2, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        SCM oldarr = a[0], mapfunc = a[1];
        SCM base; int64_t old_off; std::vector<ArrayDim> old_dims;
        get_array_info(oldarr, base, old_off, old_dims, "make-shared-array", 1);
        if (!is_procedure(mapfunc)) wrong_type_arg("make-shared-array", 2, mapfunc, "procedure");
        SCM bounds = nargs > 2 ? a[2] : SCM_EOL;

        std::vector<ArrayDim> new_dims;
        SCM cur = bounds;
        while (is_pair(cur)) {
            if (new_dims.size() >= MAX_ARRAY_RANK) out_of_range("make-shared-array", bounds);
            SCM b = car(cur);
            ArrayDim d;
            if (is_pair(b)) {
                if (!is_pair(cdr(b)) || !cdr(cdr(b)).is_null()) {
                    wrong_type_arg("make-shared-array", 3, b, "bounds");
                }
                d.lbnd = scm_to_int64(car(b), "make-shared-array", 3);
                d.ubnd = scm_to_int64(car(cdr(b)), "make-shared-array", 3);
                if (static_cast<__int128>(d.ubnd) < static_cast<__int128>(d.lbnd) - 1) out_of_range("make-shared-array", b);
            } else {
                int64_t n = scm_to_int64(b, "make-shared-array", 3);
                if (n < 0) out_of_range("make-shared-array", b);
                d.lbnd = 0;
                d.ubnd = n - 1;
            }
            new_dims.push_back(d);
            cur = cdr(cur);
        }
        if (!cur.is_null()) wrong_type_arg("make-shared-array", 3, bounds, "proper list");

        HandleScope hs(heap_);
        Handle h_base = hs.create(base);
        Handle h_mapfunc = hs.create(mapfunc);
        Handle h_bounds = hs.create(bounds);
        bool old_enclosed = (is_array(oldarr) && as_obj<ArrayObj>(oldarr)->enclosed);

        auto eval_coords = [&](const std::vector<SCM>& idxs) -> std::vector<int64_t> {
            SCM mapped = apply(h_mapfunc.get(), idxs.data(), idxs.size());
            std::vector<int64_t> coords;
            coords.reserve(old_dims.size());
            while (is_pair(mapped)) {
                if (coords.size() >= old_dims.size()) misc_error("make-shared-array", "mapping out of range");
                coords.push_back(scm_to_int64(car(mapped), "make-shared-array", 2));
                mapped = cdr(mapped);
            }
            if (!mapped.is_null() || coords.size() != old_dims.size()) {
                misc_error("make-shared-array", "mapping out of range");
            }
            return coords;
        };

        bool non_empty = true;
        for (const auto& nd : new_dims) {
            if (nd.ubnd < nd.lbnd) { non_empty = false; break; }
        }
        int64_t new_off = 0;
        if (non_empty) {
            ScmRootVec zero_idx(heap_);
            zero_idx.resize(new_dims.size(), SCM_BOOL_F);
            for (size_t d = 0; d < new_dims.size(); ++d) zero_idx[d] = make_integer(new_dims[d].lbnd);
            auto orig = eval_coords(zero_idx.as_vector());
            for (size_t j = 0; j < old_dims.size(); ++j) {
                if (orig[j] < old_dims[j].lbnd || orig[j] > old_dims[j].ubnd) {
                    out_of_range("make-shared-array", make_integer(orig[j]));
                }
            }
            __int128 new_off128 = old_off;
            for (size_t j = 0; j < old_dims.size(); ++j) {
                new_off128 += (static_cast<__int128>(orig[j]) - static_cast<__int128>(old_dims[j].lbnd)) * static_cast<__int128>(old_dims[j].inc);
            }
            if (new_off128 < std::numeric_limits<int64_t>::min() ||
                new_off128 > std::numeric_limits<int64_t>::max()) {
                out_of_range("make-shared-array", h_bounds.get());
            }
            new_off = static_cast<int64_t>(new_off128);
            std::vector<__int128> min_c(old_dims.size());
            std::vector<__int128> max_c(old_dims.size());
            for (size_t j = 0; j < old_dims.size(); ++j) {
                min_c[j] = orig[j];
                max_c[j] = orig[j];
            }
            ScmRootVec probe(heap_);
            for (size_t d = 0; d < new_dims.size(); ++d) {
                if (new_dims[d].ubnd > new_dims[d].lbnd) {
                    probe.assign(zero_idx.as_vector());
                    probe[d] = make_integer(new_dims[d].lbnd + 1);
                    auto pcoords = eval_coords(probe.as_vector());
                    __int128 span = static_cast<__int128>(new_dims[d].ubnd) - static_cast<__int128>(new_dims[d].lbnd);
                    __int128 inc128 = 0;
                    for (size_t j = 0; j < old_dims.size(); ++j) {
                        if (pcoords[j] < old_dims[j].lbnd || pcoords[j] > old_dims[j].ubnd) {
                            out_of_range("make-shared-array", make_integer(pcoords[j]));
                        }
                        __int128 delta = static_cast<__int128>(pcoords[j]) - static_cast<__int128>(orig[j]);
                        inc128 += delta * static_cast<__int128>(old_dims[j].inc);
                        if (delta != 0) {
                            __int128 old_span = static_cast<__int128>(old_dims[j].ubnd) - static_cast<__int128>(old_dims[j].lbnd);
                            __int128 abs_delta = delta < 0 ? -delta : delta;
                            if (span > old_span / abs_delta) {
                                misc_error("make-shared-array", "mapping out of range");
                            }
                            __int128 prod = span * delta;
                            if (delta < 0) min_c[j] += prod;
                            else           max_c[j] += prod;
                        }
                    }
                    if (inc128 < std::numeric_limits<int64_t>::min() ||
                        inc128 > std::numeric_limits<int64_t>::max()) {
                        out_of_range("make-shared-array", h_bounds.get());
                    }
                    new_dims[d].inc = static_cast<int64_t>(inc128);
                } else {
                    new_dims[d].inc = 0;
                }
            }
            for (size_t j = 0; j < old_dims.size(); ++j) {
                if (min_c[j] < static_cast<__int128>(old_dims[j].lbnd) ||
                    max_c[j] > static_cast<__int128>(old_dims[j].ubnd)) {
                    misc_error("make-shared-array", "mapping out of range");
                }
            }
        } else {
            for (auto& nd : new_dims) nd.inc = 0;
        }
        // GNU Guile 1.8.8: simplify 1D 0-based unit-stride full-length identity views back to base object.
        if (!old_enclosed && new_dims.size() == 1 && new_off == 0 && new_dims[0].lbnd == 0) {
            SCM b = h_base.get();
            size_t blen = 0;
            bool is_1d_base = false;
            if (is_string(b)) { blen = as_obj<StringObj>(b)->len; is_1d_base = true; }
            else if (is_vector(b)) { blen = as_obj<VectorObj>(b)->elts.size(); is_1d_base = true; }
            else if (is_weak_vector(b)) { blen = as_obj<WeakVectorObj>(b)->elts.size(); is_1d_base = true; }
            else if (is_bitvector(b)) { blen = as_obj<BitVectorObj>(b)->length; is_1d_base = true; }
            else if (is_uniform_vector(b)) { blen = as_obj<UniformVectorObj>(b)->length; is_1d_base = true; }
            if (is_1d_base) {
                __int128 new_len = static_cast<__int128>(new_dims[0].ubnd) - static_cast<__int128>(new_dims[0].lbnd) + 1;
                if (new_len == static_cast<__int128>(blen) && (blen <= 1 || new_dims[0].inc == 1)) {
                    return b;
                }
            }
        }
        auto* ar = heap_.alloc<ArrayObj>();
        ar->base_vec.set(heap_, ar, h_base.get());
        ar->base_offset = new_off;
        ar->dims = std::move(new_dims);
        ar->contiguous = false;
        ar->enclosed = old_enclosed;
        return SCM::from_obj(ar);
    });

    define_proc("shared-array-root", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_any_array(a[0])) wrong_type_arg("shared-array-root", 1, a[0], "array");
        return is_array(a[0]) ? as_obj<ArrayObj>(a[0])->base_vec : a[0];
    });
    define_proc("shared-array-offset", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_any_array(a[0])) wrong_type_arg("shared-array-offset", 1, a[0], "array");
        return make_integer(is_array(a[0]) ? as_obj<ArrayObj>(a[0])->base_offset : 0);
    });
    define_proc("shared-array-increments", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        SCM base; int64_t off; std::vector<ArrayDim> dims;
        get_array_info(a[0], base, off, dims, "shared-array-increments", 1);
        HandleScope hs(heap_);
        Handle h_res = hs.create(SCM_EOL);
        Handle h_inc = hs.create(SCM_BOOL_F);
        for (size_t i = dims.size(); i > 0; --i) {
            h_inc.set(make_integer(dims[i - 1].inc));
            h_res.set(cons(h_inc, h_res));
        }
        return h_res.get();
    });
    define_proc("transpose-array", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        SCM base; int64_t off; std::vector<ArrayDim> dims;
        get_array_info(a[0], base, off, dims, "transpose-array", 1);
        SCM args = nargs > 1 ? a[1] : SCM_EOL;
        std::vector<int64_t> perm;
        int64_t max_d = -1;
        SCM bad_axis = SCM_UNDEFINED;
        while (is_pair(args)) {
            int64_t p = scm_to_int64(car(args), "transpose-array", 2);
            if (p < 0) out_of_range("transpose-array", car(args));
            if (p >= static_cast<int64_t>(dims.size()) && bad_axis.is_undefined()) {
                bad_axis = car(args);
            }
            perm.push_back(p);
            if (p > max_d) max_d = p;
            args = cdr(args);
        }
        if (perm.size() != dims.size()) {
            misc_error("transpose-array", "wrong number of dimensions");
        }
        if (!bad_axis.is_undefined()) {
            out_of_range("transpose-array", bad_axis);
        }
        std::vector<ArrayDim> ndims(static_cast<size_t>(max_d + 1));
        std::vector<bool> seen(ndims.size(), false);
        for (size_t i = 0; i < perm.size(); ++i) {
            size_t t = static_cast<size_t>(perm[i]);
            if (!seen[t]) {
                ndims[t] = dims[i];
                seen[t] = true;
            } else {
                int64_t new_lb = std::max(ndims[t].lbnd, dims[i].lbnd);
                int64_t new_ub = std::min(ndims[t].ubnd, dims[i].ubnd);
                if (new_ub < new_lb) {
                    new_ub = (new_lb == std::numeric_limits<int64_t>::min()) ? new_lb : (new_lb - 1);
                    if (new_lb == std::numeric_limits<int64_t>::min()) { new_lb = 0; new_ub = -1; }
                } else {
                    __int128 off128 = off;
                    if (new_lb > ndims[t].lbnd) off128 += (static_cast<__int128>(new_lb) - static_cast<__int128>(ndims[t].lbnd)) * static_cast<__int128>(ndims[t].inc);
                    if (new_lb > dims[i].lbnd)  off128 += (static_cast<__int128>(new_lb) - static_cast<__int128>(dims[i].lbnd))  * static_cast<__int128>(dims[i].inc);
                    if (off128 < std::numeric_limits<int64_t>::min() || off128 > std::numeric_limits<int64_t>::max()) {
                        out_of_range("transpose-array", a[0]);
                    }
                    off = static_cast<int64_t>(off128);
                }
                ndims[t].lbnd = new_lb;
                ndims[t].ubnd = new_ub;
                __int128 inc128 = static_cast<__int128>(ndims[t].inc) + static_cast<__int128>(dims[i].inc);
                if (inc128 < std::numeric_limits<int64_t>::min() || inc128 > std::numeric_limits<int64_t>::max()) {
                    out_of_range("transpose-array", a[1]);
                }
                ndims[t].inc = static_cast<int64_t>(inc128);
            }
        }
        for (size_t t = 0; t < seen.size(); ++t) {
            if (!seen[t]) misc_error("transpose-array", "bad dimension index");
        }
        bool enclosed_flag = (is_array(a[0]) && as_obj<ArrayObj>(a[0])->enclosed);
        HandleScope hs(heap_);
        Handle h_base = hs.create(base);
        auto* ar = heap_.alloc<ArrayObj>();
        ar->base_vec.set(heap_, ar, h_base.get());
        ar->base_offset = off;
        ar->dims = std::move(ndims);
        ar->contiguous = false;
        ar->enclosed = enclosed_flag;
        return SCM::from_obj(ar);
    });

    define_proc("enclose-array", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        SCM base; int64_t off; std::vector<ArrayDim> dims;
        get_array_info(a[0], base, off, dims, "enclose-array", 1);
        SCM args = nargs > 1 ? a[1] : SCM_EOL;
        std::vector<size_t> enclosed_axes;
        std::vector<bool> is_enclosed(dims.size(), false);
        if (args.is_null()) {
            if (dims.empty()) wrong_num_args("enclose-array");
            enclosed_axes.push_back(dims.size() - 1);
            is_enclosed[dims.size() - 1] = true;
        } else {
            while (is_pair(args)) {
                int64_t ax = scm_to_int64(car(args), "enclose-array", 2);
                if (ax < 0 || static_cast<size_t>(ax) >= dims.size()) out_of_range("enclose-array", car(args));
                if (is_enclosed[static_cast<size_t>(ax)]) misc_error("enclose-array", "duplicate axis");
                is_enclosed[static_cast<size_t>(ax)] = true;
                enclosed_axes.push_back(static_cast<size_t>(ax));
                args = cdr(args);
            }
        }
        std::vector<ArrayDim> outer_dims;
        std::vector<ArrayDim> inner_dims;
        for (size_t i = 0; i < dims.size(); ++i) {
            if (!is_enclosed[i]) outer_dims.push_back(dims[i]);
        }
        for (size_t ax : enclosed_axes) inner_dims.push_back(dims[ax]);

        // Build outer ArrayObj (marked `enclosed = true`) whose elements are shared sub-arrays over inner_dims.
        // Always wrap in ArrayObj (even when 1D with lbnd == 0) so enclosed-array immutability is preserved.
        std::vector<ArrayDim> out_d = outer_dims;
        bool outer_has_zero = false;
        for (const auto& d : out_d) {
            if (d.ubnd < d.lbnd) { outer_has_zero = true; break; }
        }
        int64_t stride = 1;
        for (size_t i = out_d.size(); i > 0; --i) {
            out_d[i - 1].inc = stride;
            int64_t len = 0;
            if (!outer_has_zero) {
                if (!checked_span_len(out_d[i - 1].lbnd, out_d[i - 1].ubnd, len, 1LL << 27) ||
                    !checked_mul_cap(stride, len, 1LL << 27, stride)) {
                    out_of_range("enclose-array", a[0]);
                }
            } else {
                if (!checked_span_len(out_d[i - 1].lbnd, out_d[i - 1].ubnd, len) || len == 0) {
                    stride = 0;
                } else if (stride > 0) {
                    int64_t next_s = 0;
                    stride = checked_mul_cap(stride, len, INT64_MAX, next_s) ? next_s : 0;
                }
            }
        }
        size_t alloc_outer = outer_has_zero ? 0 : static_cast<size_t>(stride);
        const bool parent_enclosed = is_array(a[0]) && as_obj<ArrayObj>(a[0])->enclosed;
        HandleScope hs(heap_);
        Handle h_orig = hs.create(a[0]);
        Handle h_base = hs.create(base);
        Handle h_out_base = hs.create(heap_.alloc_scm<VectorObj>(alloc_outer, SCM_UNSPECIFIED));
        auto* out_ar = heap_.alloc<ArrayObj>();
        out_ar->base_vec.set(heap_, out_ar, h_out_base.get());
        out_ar->base_offset = 0;
        out_ar->dims = out_d;
        out_ar->contiguous = true;
        out_ar->enclosed = true;
        Handle h_out_arr = hs.create(SCM::from_obj(out_ar));
        if (!outer_has_zero) {
            std::function<void(size_t, int64_t, int64_t)> fill_outer = [&](size_t d, int64_t src_pos, int64_t dst_pos) {
                if (d == outer_dims.size()) {
                    auto* sub = heap_.alloc<ArrayObj>();
                    sub->base_vec.set(heap_, sub, h_base.get());
                    sub->base_offset = src_pos;
                    sub->dims = inner_dims;
                    sub->contiguous = false;
                    sub->enclosed = parent_enclosed;
                    base_vec_set(h_out_base.get(), static_cast<size_t>(dst_pos), SCM::from_obj(sub));
                    return;
                }
                if (outer_dims[d].ubnd < outer_dims[d].lbnd) return;
                __int128 dlen = static_cast<__int128>(outer_dims[d].ubnd) - static_cast<__int128>(outer_dims[d].lbnd) + 1;
                for (__int128 k128 = 0; k128 < dlen; ++k128) {
                    __int128 nsrc = static_cast<__int128>(src_pos) + k128 * static_cast<__int128>(outer_dims[d].inc);
                    __int128 ndst = static_cast<__int128>(dst_pos) + k128 * static_cast<__int128>(out_d[d].inc);
                    if (nsrc < std::numeric_limits<int64_t>::min() || nsrc > std::numeric_limits<int64_t>::max() ||
                        ndst < std::numeric_limits<int64_t>::min() || ndst > std::numeric_limits<int64_t>::max()) {
                        out_of_range("enclose-array", h_orig.get());
                    }
                    fill_outer(d + 1, static_cast<int64_t>(nsrc), static_cast<int64_t>(ndst));
                }
            };
            fill_outer(0, off, 0);
        }
        return h_out_arr.get();
    });
}

} // namespace guile
