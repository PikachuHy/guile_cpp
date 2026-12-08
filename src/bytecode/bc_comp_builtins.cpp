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

#include "bc_compiler_internal.hpp"

namespace guile::bc_detail {

FnCompiler::FastBuiltinResult FnCompiler::try_compile_fast_builtin(
    FastBuiltinId fb, SCM /*orig_expr*/, SCM op_expr, SCM arg_exprs, bool tail) {
    auto run = [&]() -> std::optional<bool> {
        std::vector<SCM> cargs;
        SCM a = arg_exprs;
        SCM a_slow = a;
        bool a_step = false;
        bool a_cyc = false;
        while (is_pair(a)) {
            cargs.push_back(car(a));
            a = cdr(a);
            if (a_step) a_slow = cdr(a_slow);
            a_step = !a_step;
            if (a == a_slow) { a_cyc = true; break; }
        }
        if (!a_cyc && a.is_null()) {
            size_t na = cargs.size();
            ScopedFlag ftg(allow_top_define, false);

            auto emit_fast = [&](Op op, uint8_t a_field = 0) -> std::optional<bool> {
                uint32_t gi = add_global(op_expr, fb);
                if (failed) return false;
                if (gi > 0xFFFFu) {
                    // Fall back to general call compilation so OP_CHECK_MACRO is always emitted.
                    return std::nullopt;
                }
                for (SCM ae : cargs) if (!compile_expr(ae, false)) return false;
                emit(enc_ab(op, a_field, static_cast<uint16_t>(gi)));
                if (tail) emit(enc0(OP_RETURN));
                return true;
            };

            // Minimal high-ROI core hot builtin set (all single-word 32-bit ops):
            // arithmetic & comparisons (11 ops)
            if (fb == FB_ADD && na == 2) return emit_fast(OP_ADD2);
            if (fb == FB_SUB && na == 2) return emit_fast(OP_SUB2);
            if (fb == FB_MUL && na == 2) return emit_fast(OP_MUL2);
            if (fb == FB_DIV && na == 2) return emit_fast(OP_DIV2);
            if (fb == FB_ADD1 && na == 1) return emit_fast(OP_ADD1);
            if (fb == FB_SUB1 && na == 1) return emit_fast(OP_SUB1);
            if (fb == FB_NUMEQ && na == 2) return emit_fast(OP_NUMEQ2);
            if (fb == FB_LT && na == 2) return emit_fast(OP_LT2);
            if (fb == FB_LE && na == 2) return emit_fast(OP_LE2);
            if (fb == FB_GT && na == 2) return emit_fast(OP_GT2);
            if (fb == FB_GE && na == 2) return emit_fast(OP_GE2);
            // core predicates, pairs & vectors (12 ops)
            if (fb == FB_EQ && na == 2) return emit_fast(OP_EQ);
            if (fb == FB_NULLP && na == 1) return emit_fast(OP_NULLP);
            if (fb == FB_PAIRP && na == 1) return emit_fast(OP_PAIRP);
            if (fb == FB_NOT && na == 1) return emit_fast(OP_NOT);
            if (fb == FB_CAR && na == 1) return emit_fast(OP_CAR);
            if (fb == FB_CDR && na == 1) return emit_fast(OP_CDR);
            if (fb == FB_CONS && na == 2) return emit_fast(OP_CONS);
            if (fb == FB_SET_CAR && na == 2) return emit_fast(OP_SET_CAR);
            if (fb == FB_SET_CDR && na == 2) return emit_fast(OP_SET_CDR);
            if (fb == FB_VEC_REF && na == 2) return emit_fast(OP_VEC_REF);
            if (fb == FB_VEC_SET && na == 3) return emit_fast(OP_VEC_SET);
            if (fb == FB_VEC_LEN && na == 1) return emit_fast(OP_VEC_LEN);
        }
        return std::nullopt;
    };
    auto res = run();
    if (!res.has_value()) return FastBuiltinResult::NotMatched;
    return *res ? FastBuiltinResult::Emitted : FastBuiltinResult::Failed;
}

} // namespace guile::bc_detail
