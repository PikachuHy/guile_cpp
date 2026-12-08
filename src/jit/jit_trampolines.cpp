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

#include "jit_internal.hpp"
#include "jit_ir.hpp"

#if defined(__aarch64__) && defined(__APPLE__)

namespace guile {
namespace jit {

void jit_bump_refill_c(JitCtx* ctx, uint64_t* saved_regs, uint32_t live_mask,
                       uintptr_t caller_fp, uint8_t* cur_ptr) noexcept {
    ReboundSyncGuard rebound_sync{ctx, vm()};
    ctx->heap->jit_bump_refill(cur_ptr, saved_regs, live_mask, caller_fp, ctx->ext_fp);
}

static inline bool jit_display_val_is_leaf(SCM val) noexcept {
    if (!val.is_heap()) return true;
    switch (val.to_obj()->tag) {
    case ObjTag::String:
    case ObjTag::Symbol:
    case ObjTag::Keyword:
    case ObjTag::Real:
    case ObjTag::Bignum:
    case ObjTag::Fraction:
    case ObjTag::Complex:
    case ObjTag::UniformVector:
    case ObjTag::BitVector:
    case ObjTag::CharSet:
    case ObjTag::Regexp:
    case ObjTag::Port:
    case ObjTag::Subr:
        return true;
    default:
        return false;
    }
}

static inline bool jit_leaf_guard_allows(VM& v, const SubrObj* sb, const SCM* args, size_t na) noexcept {
    switch (sb->jit_leaf_guard) {
    case JitLeafGuard::None:
        return true;
    case JitLeafGuard::EqualGeneric:
        return !v.has_smob_types() &&
               (!is_subr(v.subr_equal_p) || as_obj<SubrObj>(v.subr_equal_p)->generic.is_false());
    case JitLeafGuard::EqvGeneric:
        return !is_subr(v.subr_eqv_p) || as_obj<SubrObj>(v.subr_eqv_p)->generic.is_false();
    case JitLeafGuard::AddGeneric:
        return !is_subr(v.subr_add) || as_obj<SubrObj>(v.subr_add)->generic.is_false();
    case JitLeafGuard::SubGeneric:
        return !is_subr(v.subr_sub) || as_obj<SubrObj>(v.subr_sub)->generic.is_false();
    case JitLeafGuard::Display: {
        if (na < 1 || !jit_display_val_is_leaf(args[0])) return false;
        SCM port = (na >= 2 ? args[1] : v.current_output_port());
        if (!is_port(port)) return false;
        PortKind pk = as_obj<PortObj>(port)->kind;
        if (pk == PortKind::String) return true;
        if (pk == PortKind::Soft) return false;
        return v.active_sig_handler_count == 0 && v.pending_asyncs.empty();
    }
    case JitLeafGuard::SoftPortArg0: {
        SCM port = (na >= 1 ? args[0] : v.current_output_port());
        if (!is_port(port)) return false;
        PortKind pk = as_obj<PortObj>(port)->kind;
        if (pk == PortKind::String) return true;
        if (pk == PortKind::Soft) return false;
        return v.active_sig_handler_count == 0 && v.pending_asyncs.empty();
    }
    case JitLeafGuard::SoftPortArg1: {
        SCM port = (na >= 2 ? args[1] : v.current_output_port());
        if (!is_port(port)) return false;
        PortKind pk = as_obj<PortObj>(port)->kind;
        if (pk == PortKind::String) return true;
        if (pk == PortKind::Soft) return false;
        return v.active_sig_handler_count == 0 && v.pending_asyncs.empty();
    }
    }
    return false;
}

static inline SCM jit_invoke_subr_fast(VM& v, SubrObj* sb, SCM* argv, size_t na) {
    if (sb->raw_varargs || (!sb->rst && static_cast<int>(na) == sb->req + sb->opt)) {
        return v.call_subr(sb, argv, na);
    }
    size_t fixed = static_cast<size_t>(sb->req + sb->opt);
    if (!sb->rst) {
        for (size_t i = na; i < fixed; ++i) argv[i] = SCM_UNDEFINED;
        return v.call_subr(sb, argv, na);
    }
    SCM rest_lst = v.list_n_rooted(argv + fixed, na > fixed ? na - fixed : 0);
    for (size_t i = na; i < fixed; ++i) argv[i] = SCM_UNDEFINED;
    argv[fixed] = rest_lst;
    return v.call_subr(sb, argv, fixed + 1);
}

uint64_t jit_slow_op_c(JitCtx* ctx, uint32_t kind, uint64_t a_bits, uint64_t b_bits, uint64_t c_bits) noexcept {
    auto& v = vm();
    // Any inline JIT OP_MAKE_CLOSURE prior to this slow-op may have placed OBJ_FLAG_JIT_FAST
    // CompactClosures in cur_block_; mark cur_block_ BEFORE any slow-op allocation/GC can flush it!
    v.heap().mark_cur_block_jit_fast();
    VariableObj* fb_var = reinterpret_cast<VariableObj*>(ctx->fallback_var);
    ctx->fallback_var = 0;
    try {
        SCM a(a_bits), b(b_bits), c(c_bits);
        SlowOpKind sk = static_cast<SlowOpKind>(kind);
        auto ctx_core_ops_ok = [&]() noexcept -> bool {
            return v.fast_core_ok && v.fast_sym_epoch == ctx->entry_fast_sym_epoch;
        };
        auto ctx_arith_ops_ok = [&]() noexcept -> bool {
            return v.fast_arith_ok && v.fast_sym_epoch == ctx->entry_fast_sym_epoch;
        };
        // Direct leaf C++ subr fast path (always syncs rebound/epoch flags in case GC prunes weak obarrays)
        if (sk == SLOW_CALL_SUBR) [[likely]] {
            auto* sb = reinterpret_cast<SubrObj*>(a_bits);
            size_t na = static_cast<size_t>(b_bits);
            if (!sb || na > 16 || !sb->generic.is_false() ||
                static_cast<size_t>(sb->req + sb->opt) + (sb->rst ? 1u : 0u) > 16u) return JIT_DEOPT;
            size_t root_n = std::min<size_t>(
                std::max(na, static_cast<size_t>(sb->req + sb->opt) + (sb->rst ? 1u : 0u)), 16u);
            SCM* argv = reinterpret_cast<SCM*>(ctx->call_args);
            for (size_t i = na; i < root_n; ++i) argv[i] = SCM_UNSPECIFIED;
            if (sb->jit_leaf_guard != JitLeafGuard::None && !jit_leaf_guard_allows(v, sb, argv, na)) [[unlikely]] {
                return JIT_DEOPT;
            }
            ReboundSyncGuard subr_sync{ctx, v};
            ScmRootSpan arg_span(v.heap(), argv, root_n);
            return jit_invoke_subr_fast(v, sb, argv, na).bits;
        }
        // Fast non-tenuring YOUNG-gen paths (zero OldAllocScope / zero nursery tenuring!)
        if (sk == SLOW_VEC_SET && ctx_core_ops_ok() && is_vector(a) && b.is_fixnum()) {
            int64_t k = b.to_fixnum();
            auto* vo = as_obj<VectorObj>(a);
            if (k >= 0 && static_cast<size_t>(k) < vo->elts.size()) {
                vo->elts.set(v.heap(), vo, static_cast<size_t>(k), c);
                return SCM_UNSPECIFIED.bits;
            }
        }
        if (sk == SLOW_SET_CAR && ctx_core_ops_ok() && is_pair(a)) {
            ReboundSyncGuard pair_sync{ctx, v};
            set_car_raw(a, b);
            return SCM_UNSPECIFIED.bits;
        }
        if (sk == SLOW_SET_CDR && ctx_core_ops_ok() && is_pair(a)) {
            ReboundSyncGuard pair_sync{ctx, v};
            set_cdr_raw(a, b);
            return SCM_UNSPECIFIED.bits;
        }
        if (sk == SLOW_BOX_SET && is_box(a)) {
            auto* bx = as_obj<BoxObj>(a);
            bx->val.set(v.heap(), bx, b);
            return SCM_UNSPECIFIED.bits;
        }
        if (sk == SLOW_CELL_CAR_SET && is_pair(a)) {
            set_car_raw(a, b);
            if (!v.env_cell_upval_links.empty()) {
                auto it = v.env_cell_upval_links.find(a);
                if (it != v.env_cell_upval_links.end()) {
                    auto* lcl = as_obj<ClosureObj>(it->second.first);
                    uint16_t lidx = it->second.second;
                    if (lidx < lcl->get_inline_upval_cnt()) {
                        lcl->set_inline_upval(v.heap(), lidx, b);
                    } else if (is_vector(lcl->get_upvals_vec())) {
                        auto* luv = as_obj<VectorObj>(lcl->get_upvals_vec());
                        if (lidx < luv->elts.size()) {
                            luv->elts.set(v.heap(), luv, lidx, b);
                        }
                    }
                }
            }
            return SCM_UNSPECIFIED.bits;
        }
        if (sk == SLOW_CELL_CDR_SET && is_pair(a)) {
            set_cdr_raw(a, b);
            return SCM_UNSPECIFIED.bits;
        }
        if (sk == SLOW_NUM_CMP && ctx_arith_ops_ok() && is_number(a) && is_number(b)) {
            uint8_t cmp_op = static_cast<uint8_t>(c_bits);
            if (cmp_op == OP_NUMEQ2) {
                return SCM::from_bool(scm_num_eq(a, b)).bits;
            }
            auto is_real_num = [](SCM x) noexcept {
                return x.is_fixnum() || is_bignum(x) || is_fraction(x) || is_real_obj(x) ||
                       (is_complex_obj(x) && as_obj<ComplexObj>(x)->imag == 0.0);
            };
            if (!is_real_num(a) || !is_real_num(b)) return JIT_DEOPT;
            // Fast 3-cycle path for (Fixnum, Bignum) and (Bignum, Fixnum): Bignum is strictly outside Fixnum range!
            int cmp = 0;
            if (a.is_fixnum() && is_bignum(b)) {
                cmp = as_obj<BignumObj>(b)->val.is_neg() ? 1 : -1;
            } else if (is_bignum(a) && b.is_fixnum()) {
                cmp = as_obj<BignumObj>(a)->val.is_neg() ? -1 : 1;
            } else {
                if ((is_real_obj(a) && std::isnan(as_obj<RealObj>(a)->val)) ||
                    (is_real_obj(b) && std::isnan(as_obj<RealObj>(b)->val)) ||
                    (is_complex_obj(a) && std::isnan(as_obj<ComplexObj>(a)->real)) ||
                    (is_complex_obj(b) && std::isnan(as_obj<ComplexObj>(b)->real))) {
                    return SCM_BOOL_F.bits;
                }
                cmp = scm_num_cmp(a, b);
            }
            bool res = (cmp_op == OP_LT2) ? (cmp < 0)
                     : (cmp_op == OP_LE2) ? (cmp <= 0)
                     : (cmp_op == OP_GT2) ? (cmp > 0)
                     : (cmp >= 0);
            return SCM::from_bool(res).bits;
        }
        if (sk == SLOW_ARITH_BINOP && ctx_arith_ops_ok() && is_exact_integer(a) && is_exact_integer(b)) {
            uint8_t aop = static_cast<uint8_t>(c_bits);
            ReboundSyncGuard arith_sync{ctx, v};
            SCM roots[2] = {a, b};
            ScmRootSpan ab_roots(v.heap(), roots, 2);
            if (aop == OP_ADD2) return scm_num_add(roots[0], roots[1]).bits;
            if (aop == OP_SUB2) return scm_num_sub(roots[0], roots[1]).bits;
            if (aop == OP_MUL2) return scm_num_mul(roots[0], roots[1]).bits;
            return JIT_DEOPT;
        }
        ReboundSyncGuard rebound_sync{ctx, v};
        if (sk == SLOW_GLOBAL_SET) {
            auto* bc_cur = reinterpret_cast<BytecodeObj*>(a_bits);
            uint32_t gi = static_cast<uint32_t>(c_bits);
            if (!bc_cur || !jit_global_cache_valid(v, bc_cur, gi)) {
                return JIT_DEOPT;
            }
            auto* vo = as_obj<VariableObj>(bc_cur->globals[gi]);
            v.set_variable_value(vo, b);
            return SCM_UNSPECIFIED.bits;
        }
        if (sk == SLOW_MAKE_CLOSURE) {
            auto* cbc = reinterpret_cast<BytecodeObj*>(a_bits);
            size_t nuv = static_cast<size_t>(b_bits);
            if (!cbc || nuv > JIT_MAX_UPVALS) return JIT_DEOPT;
            HandleScope hs(v.heap());
            Handle h_cbc = hs.create(SCM::from_obj(cbc));
            SCM upv_arr[JIT_MAX_UPVALS];
            for (size_t i = 0; i < nuv; ++i) upv_arr[i] = SCM(ctx->tmp_upvals[i]);
            ScmRootSpan uv_span(v.heap(), upv_arr, nuv);
            auto* ncl = v.heap().alloc<ClosureObj>(cbc->source_formals, cbc->source_body, cbc->cached_env);
            Handle h_cl = hs.create(SCM::from_obj(ncl));
            cbc = as_obj<BytecodeObj>(h_cbc.get());
            ncl = as_obj<ClosureObj>(h_cl.get());
            ncl->bytecode.set(v.heap(), ncl, SCM::from_obj(cbc));
            if (nuv > 0) {
                if (nuv <= ClosureObj::INLINE_UPVAL_CAP) {
                    ncl->set_full_inline_upval_cnt(static_cast<uint8_t>(nuv));
                    for (size_t i = 0; i < nuv; ++i) {
                        ncl->set_inline_upval(v.heap(), i, upv_arr[i]);
                    }
                } else {
                    auto* uv = v.heap().alloc<VectorObj>(nuv, SCM_BOOL_F);
                    ncl = as_obj<ClosureObj>(h_cl.get());
                    for (size_t i = 0; i < nuv; ++i) {
                        uv->elts.set(v.heap(), uv, i, upv_arr[i]);
                    }
                    ncl->full_upvals().set(v.heap(), ncl, SCM::from_obj(uv));
                }
            }
            return SCM::from_obj(ncl).bits;
        }

        // All other slow ops may invoke arbitrary C++ runtime / GC: mark any JIT-emitted
        // CompactClosures in cur_block_ before switching cleanly to OLD alloc scope!
        v.heap().mark_cur_block_jit_fast();
        OldAllocScope old_scope(v.heap());
        (void)fb_var;
        switch (sk) {
        case SLOW_STACK_OVERFLOW: {
            v.error(v.make_symbol("stack-overflow"), nullptr, "Stack overflow", SCM_EOL, SCM_BOOL_F);
        }
        case SLOW_VEC_SET: {
            if (!ctx_core_ops_ok()) {
                return JIT_DEOPT;
            }
            scm_vector_set(a, b, c);
            return SCM_UNSPECIFIED.bits;
        }
        case SLOW_DELIVER_SIGNALS: {
            if (v.async_block_count > 0) {
                // Asyncs are blocked: stay in JIT without bailing out or blacklisting!
                return SCM_UNSPECIFIED.bits;
            }
            if (b_bits == 2ULL) {
                // Side-effecting JIT: OSR side-exit to Bytecode VM BEFORE delivering signals
                // so the loop/tail-call frame is materialized on eng.stack (call/cc-safe!).
                return JIT_DEOPT;
            }
            // Pure JIT (b_bits == 1ULL): unwind all native JIT frames BEFORE delivering signals
            // so run_bytecode_loop delivers signals at a proper pre-call safepoint (call/cc-safe!)
            // and any global rebinds take effect across all callers with zero replay hazard.
            ctx->sig_bailout = 1;
            return JIT_BAILOUT;
        }
        default:
            return JIT_DEOPT;
        }
        return JIT_BAILOUT;
    } catch (const SchemeThrow&) {
        jit_capture_frames_for_throw(v, ctx, reinterpret_cast<uintptr_t>(__builtin_frame_address(0)));
        ctx->pending_exc = std::current_exception();
        return JIT_BAILOUT;
    } catch (const std::exception&) {
        try {
            v.rethrow_cpp_exception_as_scheme("jit-op");
        } catch (const SchemeThrow&) {
            jit_capture_frames_for_throw(v, ctx, reinterpret_cast<uintptr_t>(__builtin_frame_address(0)));
            ctx->pending_exc = std::current_exception();
        } catch (...) {
            ctx->pending_exc = std::current_exception();
        }
        return JIT_BAILOUT;
    } catch (...) {
        ctx->pending_exc = std::current_exception();
        return JIT_BAILOUT;
    }
}


// Slow-path indirect call resolver for full ClosureObj*, unpatched CompactClosure*,
// has_rest closures, and jit_leaf SubrObjs!
// nargs_flags: low 16 bits = nargs; bit 16 (0x10000) = require !bc->jit_can_bailout (SE tail call).
void* jit_resolve_indirect_c(JitCtx* ctx, uint64_t callee_bits, uint32_t nargs_flags, uint64_t* saved_args) noexcept {
    auto& v = vm();
    // Mark cur_block_ before any rest-list/SubrObj/apply allocation or GC can flush JIT CompactClosures!
    v.heap().mark_cur_block_jit_fast();
    const bool no_bailout = (nargs_flags & 0x10000u) != 0;
    const uint32_t nargs = nargs_flags & 0xFFFFu;
    try {
        static void* const k_ret_only = jit_tramps().ret_only;
        SCM callee(callee_bits);
        // Ultra-fast path for pure direct-raw_fn SubrObj calls (car/cdr/cadr/null?/pair?/not/equal?/etc.)
        if (is_subr(callee) && saved_args && nargs <= 6) {
            auto* sb = as_obj<SubrObj>(callee);
            if (sb->special == SpecialSubr::None && sb->jit_leaf && !sb->jit_leaf_mutates &&
                sb->raw_fn && sb->generic.is_false() &&
                static_cast<int>(nargs) >= sb->req &&
                (sb->raw_varargs || (!sb->rst && static_cast<int>(nargs) == sb->req + sb->opt))) {
                SCM* argv = reinterpret_cast<SCM*>(saved_args);
                if (sb->jit_leaf_guard == JitLeafGuard::None || jit_leaf_guard_allows(v, sb, argv, nargs)) [[likely]] {
                    ReboundSyncGuard subr_sync{ctx, v};
                    ScmRootSpan arg_span(v.heap(), argv, nargs);
                    SCM res = v.call_subr(sb, argv, nargs);
                    saved_args[0] = res.bits;
                    return k_ret_only;
                }
                return nullptr;
            }
        }
        if (is_subr(callee) && nargs <= 16 && saved_args) {
            auto* sb = as_obj<SubrObj>(callee);
            if (sb->jit_leaf && sb->generic.is_false() &&
                static_cast<int>(nargs) >= sb->req &&
                (sb->rst || static_cast<int>(nargs) <= sb->req + sb->opt) &&
                static_cast<size_t>(sb->req + sb->opt) + (sb->rst ? 1u : 0u) <= 16u) {
                size_t root_n = std::min<size_t>(
                    std::max<size_t>(nargs, static_cast<size_t>(sb->req + sb->opt) + (sb->rst ? 1u : 0u)), 16u);
                SCM argv[16];
                for (size_t i = 0; i < nargs; ++i) {
                    argv[i] = SCM(i < 6 ? saved_args[i] : ctx->call_args[i]);
                }
                for (size_t i = nargs; i < root_n; ++i) argv[i] = SCM_UNSPECIFIED;
                if (sb->jit_leaf_guard != JitLeafGuard::None && !jit_leaf_guard_allows(v, sb, argv, nargs)) [[unlikely]] {
                    return nullptr;
                }
                ReboundSyncGuard rebound_sync{ctx, v};
                ScmRootSpan arg_span(v.heap(), argv, root_n);
                SCM res = jit_invoke_subr_fast(v, sb, argv, nargs);
                saved_args[0] = res.bits;
                return jit_tramps().ret_only;
            }
            return nullptr;
        }
        if (!is_closure(callee)) return nullptr;
        if (!v.jit_enabled || !v.fast_arith_ok || !v.fast_core_ok || v.debug_opts.debug) return nullptr;

        // Zero-allocation / nursery fast path for ALREADY-valid JIT closures!
        {
            auto* fcl = as_obj<ClosureObj>(callee);
            if (is_bytecode(fcl->bytecode)) {
                auto* fbc = as_obj<BytecodeObj>(fcl->bytecode);
                if (jit_bc_is_valid(fbc) && (!no_bailout || !fbc->jit_can_bailout) &&
                    fbc->num_upvals <= JIT_MAX_UPVALS && jit_bc_fast_ops_valid(v, fbc)) {
                    if (fbc->has_param_call && !fbc->all_locals_boxed && !fbc->is_child_closure) {
                        for (size_t i = 0; i < nargs; ++i) {
                            SCM arg = (i < 6) ? (saved_args ? SCM(saved_args[i]) : SCM_BOOL_F) : SCM(ctx->call_args[i]);
                            if (is_macro(arg)) return nullptr;
                        }
                    }
                    if (!fbc->has_rest && nargs == fbc->arity_req && nargs <= 16) {
                        if (fcl->is_compact() && fbc->arity_req <= 6 && fbc->jit_code_int) {
                            fcl->set_compact_jit_entry(v.heap(), fbc->jit_code_int, static_cast<uint8_t>(fbc->arity_req));
                        }
                        return fbc->jit_code_int;
                    }
                    if (fbc->has_rest && nargs >= fbc->arity_req && nargs <= 16 && fbc->arity_req <= 15 && saved_args) {
                        size_t req = fbc->arity_req;
                        if (nargs == req) {
                            if (req < 6) saved_args[req] = SCM_EOL.bits;
                            else ctx->call_args[req] = SCM_EOL.bits;
                            return fbc->jit_code_int;
                        }
                        // Pack rest list directly in young nursery (zero OldAllocScope tenuring!)
                        ReboundSyncGuard rest_sync{ctx, v};
                        SCM rooted[17];
                        size_t n_reg = std::min<size_t>(nargs, 6u);
                        for (size_t i = 0; i < 6; ++i) rooted[i] = (i < n_reg) ? SCM(saved_args[i]) : SCM_BOOL_F;
                        rooted[6] = callee;
                        size_t n_ext = (nargs > 6) ? std::min<size_t>(nargs - 6, 10u) : 0u;
                        for (size_t i = 0; i < n_ext; ++i) rooted[7 + i] = SCM(ctx->call_args[6 + i]);
                        ScmRootSpan rspan(v.heap(), rooted, 7 + n_ext);
                        size_t n_rest = nargs - req;
                        SCM rest_lst;
                        if (n_rest == 1) {
                            size_t ridx = (req < 6) ? req : (7 + (req - 6));
                            rest_lst = v.cons(rspan.rooted(ridx), SCM_EOL_R);
                        } else {
                            SCM rest_arr[16];
                            for (size_t i = 0; i < n_rest; ++i) {
                                size_t ai = req + i;
                                rest_arr[i] = (ai < 6) ? rooted[ai] : rooted[7 + (ai - 6)];
                            }
                            ScmRootSpan rest_span(v.heap(), rest_arr, n_rest);
                            rest_lst = v.list_n(rest_span);
                        }
                        for (size_t i = 0; i < n_reg; ++i) saved_args[i] = rooted[i].bits;
                        saved_args[6] = rooted[6].bits;
                        for (size_t i = 0; i < n_ext; ++i) ctx->call_args[6 + i] = rooted[7 + i].bits;
                        fcl = as_obj<ClosureObj>(rooted[6]);
                        fbc = as_obj<BytecodeObj>(fcl->bytecode);
                        if (!jit_bc_is_valid(fbc)) return nullptr;
                        if (req < 6) saved_args[req] = rest_lst.bits;
                        else ctx->call_args[req] = rest_lst.bits;
                        return fbc->jit_code_int;
                    }
                }
            }
        }

        ReboundSyncGuard resolve_sync{ctx, v};
        v.heap().mark_cur_block_jit_fast();
        OldAllocScope old_scope(v.heap());
        // Root saved_args[0..6] (args 0..5 + X6 callee) and overflow call_args[6..nargs-1] across GC!
        SCM rooted[17];
        size_t n_reg_args = std::min<size_t>(nargs, 6u);
        for (size_t i = 0; i < 6; ++i) rooted[i] = (saved_args && i < n_reg_args) ? SCM(saved_args[i]) : SCM_BOOL_F;
        rooted[6] = callee;
        size_t n_extra = (nargs > 6) ? std::min<size_t>(nargs - 6, 10u) : 0u;
        for (size_t i = 0; i < n_extra; ++i) rooted[7 + i] = SCM(ctx->call_args[6 + i]);
        ScmRootSpan root_span(v.heap(), rooted, 7 + n_extra);
        auto sync_back = [&]() noexcept {
            if (saved_args) {
                for (size_t i = 0; i < n_reg_args; ++i) saved_args[i] = rooted[i].bits;
                saved_args[6] = rooted[6].bits;
            }
            for (size_t i = 0; i < n_extra; ++i) ctx->call_args[6 + i] = rooted[7 + i].bits;
        };

        auto* cl = as_obj<ClosureObj>(rooted[6]);
        if (cl->bytecode.is_false()) {
            if (!bytecode_compile_closure(cl)) { sync_back(); return nullptr; }
            cl = as_obj<ClosureObj>(rooted[6]);
        }
        if (!is_bytecode(cl->bytecode)) { sync_back(); return nullptr; }
        auto* bc = as_obj<BytecodeObj>(cl->bytecode);
        bool arity_ok = bc->has_rest
                      ? (nargs >= bc->arity_req && nargs <= 16 && bc->arity_req <= 15 && saved_args != nullptr)
                      : (nargs == bc->arity_req && nargs <= 16);
        if (!arity_ok || bc->num_upvals > JIT_MAX_UPVALS || !jit_bc_fast_ops_valid(v, bc)) {
            sync_back();
            return nullptr;
        }
        if (bc->has_param_call && !bc->all_locals_boxed && !bc->is_child_closure) {
            for (size_t i = 0; i < nargs; ++i) {
                SCM arg = (i < 6) ? rooted[i] : rooted[7 + (i - 6)];
                if (is_macro(arg)) { sync_back(); return nullptr; }
            }
        }
        if (!jit_bc_is_valid(bc)) {
            if (bc->is_jit_declined()) { sync_back(); return nullptr; }
            if (bc->has_memo_macro && !bc->is_child_closure && bc->compiled_memo_epoch != v.macro_memo_epoch &&
                (bc->dyn_body_dirty || bc->memo_dirty >= 16 || (bc->code.size() <= 512 && bc->memo_dirty > 0))) {
                sync_back();
                return nullptr;
            }
            if (!jit_try_compile(cl, bc)) { sync_back(); return nullptr; }
            cl = as_obj<ClosureObj>(rooted[6]);
            bc = as_obj<BytecodeObj>(cl->bytecode);
            if (!jit_bc_is_valid(bc)) { sync_back(); return nullptr; }
        }
        if (no_bailout && bc->jit_can_bailout) {
            if (!jit_try_compile(cl, bc, /*force_osr=*/true)) { sync_back(); return nullptr; }
            cl = as_obj<ClosureObj>(rooted[6]);
            bc = as_obj<BytecodeObj>(cl->bytecode);
            if (!jit_bc_is_valid(bc) || bc->jit_can_bailout) {
                sync_back();
                return nullptr;
            }
        }
        if (bc->has_rest) {
            size_t req = bc->arity_req;
            SCM rest_lst = SCM_EOL;
            if (nargs > req) {
                SCM rest_arr[16];
                size_t n_rest = nargs - req;
                for (size_t i = 0; i < n_rest; ++i) {
                    size_t ai = req + i;
                    rest_arr[i] = (ai < 6) ? rooted[ai] : rooted[7 + (ai - 6)];
                }
                ScmRootSpan rest_span(v.heap(), rest_arr, n_rest);
                rest_lst = v.list_n(rest_span);
                cl = as_obj<ClosureObj>(rooted[6]);
                bc = as_obj<BytecodeObj>(cl->bytecode);
                if (!jit_bc_is_valid(bc)) { sync_back(); return nullptr; }
            }
            sync_back();
            if (req < 6) saved_args[req] = rest_lst.bits;
            else ctx->call_args[req] = rest_lst.bits;
            return bc->jit_code_int;
        }
        sync_back();
        if (cl->is_compact() && bc->arity_req <= 6 && bc->jit_code_int) {
            cl->set_compact_jit_entry(v.heap(), bc->jit_code_int, static_cast<uint8_t>(bc->arity_req));
        }
        return bc->jit_code_int;
    } catch (const SchemeThrow&) {
        if (is_subr(SCM(callee_bits)) && saved_args) {
            jit_capture_frames_for_throw(v, ctx, reinterpret_cast<uintptr_t>(__builtin_frame_address(0)));
            ctx->pending_exc = std::current_exception();
            saved_args[0] = JIT_BAILOUT;
            return jit_tramps().ret_only;
        }
        return nullptr;
    } catch (const std::bad_alloc&) {
        if (is_subr(SCM(callee_bits)) && saved_args) {
            try {
                v.rethrow_cpp_exception_as_scheme("jit-call");
            } catch (const SchemeThrow&) {
                jit_capture_frames_for_throw(v, ctx, reinterpret_cast<uintptr_t>(__builtin_frame_address(0)));
                ctx->pending_exc = std::current_exception();
            } catch (...) {
                ctx->pending_exc = std::current_exception();
            }
            saved_args[0] = JIT_BAILOUT;
            return jit_tramps().ret_only;
        }
        return nullptr;
    } catch (const std::exception&) {
        if (saved_args) {
            try {
                v.rethrow_cpp_exception_as_scheme("jit-call");
            } catch (const SchemeThrow&) {
                jit_capture_frames_for_throw(v, ctx, reinterpret_cast<uintptr_t>(__builtin_frame_address(0)));
                ctx->pending_exc = std::current_exception();
            } catch (...) {
                ctx->pending_exc = std::current_exception();
            }
            saved_args[0] = JIT_BAILOUT;
            return jit_tramps().ret_only;
        }
        return nullptr;
    } catch (...) {
        if (is_subr(SCM(callee_bits)) && saved_args) {
            ctx->pending_exc = std::current_exception();
            saved_args[0] = JIT_BAILOUT;
            return jit_tramps().ret_only;
        }
        return nullptr;
    }
}

void jit_capture_frames_for_throw(VM& v, JitCtx* ctx, uintptr_t start_fp) noexcept {
    auto& ds = jit_deps();
    uintptr_t fp = start_fp;
    uintptr_t ext_fp = ctx ? ctx->ext_fp : 0;
    auto resolve_lr = [&](uintptr_t lr) noexcept -> SCM {
        auto scan_clusters = [&](const std::vector<JitCluster*>& clusters) noexcept -> SCM {
            for (JitCluster* c : clusters) {
                uintptr_t clo = reinterpret_cast<uintptr_t>(c->code);
                if (lr < clo || lr >= clo + c->bytes) continue;
                for (const auto& m : c->members) {
                    if (lr >= m.code_lo && lr < m.code_hi) {
                        if (m.owner_var && is_closure(m.owner_var->value) &&
                            as_obj<ClosureObj>(m.owner_var->value)->bytecode == SCM::from_obj(m.bc)) {
                            return m.owner_var->value;
                        }
                        if (is_closure(m.root_cl) &&
                            as_obj<ClosureObj>(m.root_cl)->bytecode == SCM::from_obj(m.bc)) {
                            return m.root_cl;
                        }
                        if (ctx && m.bc && m.bc == ctx->root_bc && ctx->root_cl.is_true()) {
                            return ctx->root_cl;
                        }
                        return SCM_BOOL_F;
                    }
                }
            }
            return SCM_UNDEFINED;
        };
        SCM r = scan_clusters(ds.active_clusters);
        if (!r.is_undefined()) return r;
        return scan_clusters(ds.zombie_clusters);
    };
    v.pending_throw_stack_id = v.current_stack_id;
    v.pending_throw_stack_epoch = v.current_stack_epoch;
    int guard = 0;
    constexpr size_t MAX_CAPTURE_FRAMES = 200;
    while (fp != 0 && guard++ < 16384 && v.pending_throw_frames.size() < MAX_CAPTURE_FRAMES) {
        uintptr_t prev_fp = *reinterpret_cast<uintptr_t*>(fp);
        uintptr_t lr = *reinterpret_cast<uintptr_t*>(fp + 8);
        SCM proc = resolve_lr(lr);
        if (!proc.is_undefined()) {
            try {
                v.pending_throw_frames.push_back(proc);
            } catch (...) {
                break;
            }
        }
        if (fp == ext_fp || prev_fp <= fp) break;
        if (ext_fp != 0 && prev_fp > ext_fp) break;
        fp = prev_fp;
    }
}

} // namespace jit
} // namespace guile

#endif
