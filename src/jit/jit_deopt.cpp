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

uint64_t jit_deopt_c(JitCtx* ctx, const uint64_t* saved_regs, uintptr_t caller_sp, uint32_t deopt_id) noexcept {
    auto& v = vm();
    // Entering OSR deopt supersedes any pure-callee sig_bailout flag so jit_invoke
    // never hijacks JIT_DEOPT or a normal resumed return value as JIT_SIG_BAILOUT.
    ctx->sig_bailout = 0;
    auto* cluster = reinterpret_cast<JitCluster*>(ctx->call_args[0]);
    if (!cluster || deopt_id >= cluster->deopt_points.size()) {
        return JIT_BAILOUT;
    }
    const DeoptPoint& dp = cluster->deopt_points[deopt_id];
    if (!dp.bc) return JIT_BAILOUT;

    ctx->heap->mark_cur_block_jit_fast();
    OldAllocScope old_scope(*ctx->heap);
    ReboundSyncGuard rebound_sync{ctx, v};
    try {
        struct RawDeoptFrame {
            JitCluster* clus = nullptr;
            const DeoptPoint* dp = nullptr;
            SCM cl_hint = SCM_BOOL_F;
            size_t slot_off = 0;
        };
        ScmRootVec all_slots(*ctx->heap);
        std::vector<RawDeoptFrame> raw_frames;
        raw_frames.reserve(8);

        // 1. Capture innermost deopting frame's exact live locals + operand stack (no GC yet!)
        auto read_mapped_frame_vslot = [](const DeoptPoint& fdp, const uint64_t* regs7, uintptr_t fp, int vs) noexcept -> SCM {
            int below = 0;
            for (int r = 0; r < 7; ++r) {
                int rv = fdp.reg_vslots[r];
                if (rv == vs) return SCM(regs7[r]);
                if (rv >= 0 && rv < vs) ++below;
            }
            uintptr_t addr = fp + fdp.spill_base_off + static_cast<uintptr_t>(vs - below) * 8u;
            return SCM(*reinterpret_cast<const uint64_t*>(addr));
        };
        auto read_inner_vslot = [&](int vs) noexcept -> SCM {
            if (dp.zero_frame) {
                static constexpr int ZF_IDX[14] = {0, 1, 2, 3, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14};
                return SCM(saved_regs[ZF_IDX[vs]]);
            }
            return read_mapped_frame_vslot(dp, saved_regs + 16, caller_sp, vs);
        };
        {
            RawDeoptFrame rf;
            rf.clus = cluster;
            rf.dp = &dp;
            rf.slot_off = all_slots.size();
            all_slots.reserve(static_cast<size_t>(dp.num_locals) + dp.stack_depth);
            if (dp.args_in_arg_regs) {
                for (uint16_t i = 0; i < dp.num_locals; ++i) {
                    all_slots.push_back(i < 6 ? SCM(saved_regs[i]) : SCM(ctx->call_args[i]));
                }
            } else {
                for (uint16_t i = 0; i < dp.num_locals; ++i) {
                    all_slots.push_back(read_inner_vslot(static_cast<int>(i)));
                }
                int stack_base = (dp.self_slot >= 0) ? (static_cast<int>(dp.num_locals) + 1)
                                                     : static_cast<int>(dp.num_locals);
                for (uint16_t i = 0; i < dp.stack_depth; ++i) {
                    all_slots.push_back(read_inner_vslot(stack_base + static_cast<int>(i)));
                }
            }
            if (dp.bc->num_upvals > 0 && (dp.zero_frame || dp.args_in_arg_regs)) {
                SCM cand(saved_regs[6]); // X6 = self/target closure
                if (is_closure(cand) && as_obj<ClosureObj>(cand)->bytecode == SCM::from_obj(dp.bc)) {
                    rf.cl_hint = cand;
                }
            }
            if (!is_closure(rf.cl_hint) && dp.self_slot >= 0) {
                rf.cl_hint = read_inner_vslot(dp.self_slot);
            }
            raw_frames.push_back(rf);
        }

        // 2. Walk any enclosing native ARM64 JIT caller frames up to ctx->ext_fp so that
        //    call/cc inside bytecode_resume_from_deopt captures the COMPLETE Scheme continuation!
        uint64_t cur_regs[7];
        for (int i = 0; i < 7; ++i) cur_regs[i] = saved_regs[16 + i];
        uintptr_t walk_fp = 0;
        uintptr_t walk_lr = 0;
        if (dp.zero_frame) {
            walk_fp = *reinterpret_cast<const uintptr_t*>(caller_sp - 16u);
            walk_lr = *reinterpret_cast<const uintptr_t*>(caller_sp - 8u);
        } else {
            walk_fp = *reinterpret_cast<const uintptr_t*>(caller_sp);
            walk_lr = *reinterpret_cast<const uintptr_t*>(caller_sp + 8u);
            size_t nsaved = std::min<size_t>(dp.num_reg_slots, 7u);
            for (size_t i = 0; i < nsaved; ++i) {
                cur_regs[i] = *reinterpret_cast<const uint64_t*>(caller_sp + 16u + i * 8u);
            }
        }
        auto find_call_ret_site = [&](uintptr_t lr, JitCluster*& out_c, const DeoptPoint*& out_dp) noexcept -> bool {
            auto& ds = jit_deps();
            auto search = [&](const std::vector<JitCluster*>& vec) noexcept -> bool {
                for (JitCluster* c : vec) {
                    uintptr_t lo = reinterpret_cast<uintptr_t>(c->code);
                    if (lr < lo || lr >= lo + c->bytes) continue;
                    const auto& sites = c->call_ret_sites;
                    auto it = std::lower_bound(sites.begin(), sites.end(), lr,
                        [](const JitCluster::CallRetSite& s, uintptr_t v_lr) { return s.ret_addr < v_lr; });
                    if (it != sites.end() && it->ret_addr == lr && it->deopt_id < c->deopt_points.size()) {
                        out_c = c;
                        out_dp = &c->deopt_points[it->deopt_id];
                        return true;
                    }
                    return false;
                }
                return false;
            };
            return search(ds.active_clusters) || search(ds.zombie_clusters);
        };
        int walk_guard = 0;
        bool full_unwind_ok = true;
        while (walk_fp != 0 && ctx->ext_fp != 0 && walk_fp < ctx->ext_fp && walk_guard++ < 131072) {
            JitCluster* cc = nullptr;
            const DeoptPoint* cdp = nullptr;
            if (!find_call_ret_site(walk_lr, cc, cdp) || !cdp || !cdp->bc) {
                // Unexpected non-JIT frame: abort multi-frame unwind and fall back to single-frame in-place deopt
                raw_frames.resize(1);
                full_unwind_ok = false;
                break;
            }
            auto read_frame_vslot = [&](int vs) noexcept -> SCM {
                return read_mapped_frame_vslot(*cdp, cur_regs, walk_fp, vs);
            };
            RawDeoptFrame rf;
            rf.clus = cc;
            rf.dp = cdp;
            rf.slot_off = all_slots.size();
            for (uint16_t i = 0; i < cdp->num_locals; ++i) {
                all_slots.push_back(read_frame_vslot(static_cast<int>(i)));
            }
            int stack_base = (cdp->self_slot >= 0) ? (static_cast<int>(cdp->num_locals) + 1)
                                                   : static_cast<int>(cdp->num_locals);
            for (uint16_t i = 0; i < cdp->stack_depth; ++i) {
                all_slots.push_back(read_frame_vslot(stack_base + static_cast<int>(i)));
            }
            if (cdp->self_slot >= 0) {
                rf.cl_hint = read_frame_vslot(cdp->self_slot);
            }
            raw_frames.push_back(rf);

            uintptr_t next_fp = *reinterpret_cast<const uintptr_t*>(walk_fp);
            uintptr_t next_lr = *reinterpret_cast<const uintptr_t*>(walk_fp + 8u);
            size_t nsaved = std::min<size_t>(cdp->num_reg_slots, 7u);
            for (size_t i = 0; i < nsaved; ++i) {
                cur_regs[i] = *reinterpret_cast<const uint64_t*>(walk_fp + 16u + i * 8u);
            }
            if (next_fp <= walk_fp) {
                raw_frames.resize(1);
                full_unwind_ok = false;
                break;
            }
            walk_fp = next_fp;
            walk_lr = next_lr;
        }
        if (full_unwind_ok && ctx->ext_fp != 0 && walk_fp != ctx->ext_fp) {
            // Never unwind to ext_fp unless every enclosing native frame up to ext_fp was captured!
            raw_frames.resize(1);
            full_unwind_ok = false;
        }

        // 3. Snapshot all DeoptPoint metadata BY VALUE & GC-root every BytecodeObj BEFORE any allocation!
        //    (Allocating fallback ClosureObjs below may trigger Major GC and sweep zombie JitClusters,
        //     which would invalidate raw DeoptPoint* pointers into cc->deopt_points!)
        size_t n_frames = raw_frames.size();
        struct SnapFrameMeta {
            uint32_t bc_pc;
            size_t slot_off;
            uint16_t num_locals;
            uint16_t stack_depth;
        };
        std::vector<SnapFrameMeta> frame_meta;
        frame_meta.reserve(n_frames);
        ScmRootVec frame_bcs(*ctx->heap);
        frame_bcs.reserve(n_frames);
        ScmRootVec frame_cls(*ctx->heap);
        frame_cls.reserve(n_frames);
        for (size_t fi = 0; fi < n_frames; ++fi) {
            const auto& rf = raw_frames[n_frames - 1 - fi];
            const DeoptPoint& fdp = *rf.dp;
            frame_meta.push_back({fdp.bc_pc, rf.slot_off, fdp.num_locals, fdp.stack_depth});
            frame_bcs.push_back(SCM::from_obj(fdp.bc));
            SCM cl_scm = rf.cl_hint;
            if (!is_closure(cl_scm) && fdp.bc == ctx->root_bc && is_closure(ctx->root_cl)) {
                cl_scm = ctx->root_cl;
            }
            if (!is_closure(cl_scm)) {
                for (const auto& m : rf.clus->members) {
                    if (m.bc == fdp.bc) {
                        if (m.owner_var && is_closure(m.owner_var->value) &&
                            as_obj<ClosureObj>(m.owner_var->value)->bytecode == SCM::from_obj(fdp.bc)) {
                            cl_scm = m.owner_var->value;
                            break;
                        }
                        if (is_closure(m.root_cl) &&
                            as_obj<ClosureObj>(m.root_cl)->bytecode == SCM::from_obj(fdp.bc)) {
                            cl_scm = m.root_cl;
                            break;
                        }
                    }
                }
            }
            frame_cls.push_back(cl_scm);
        }
        const uint32_t dp_bc_pc = dp.bc_pc;
        const uint16_t dp_num_locals = dp.num_locals;
        const uint16_t dp_stack_depth = dp.stack_depth;
        const bool dp_is_uncommon_trap = dp.is_uncommon_trap;
        const uint64_t orig_cluster_id = cluster->id;

        // Now safely allocate fallback closures (zero dereferences of rf.clus / rf.dp / dp after this point!)
        for (size_t fi = 0; fi < n_frames; ++fi) {
            if (!is_closure(frame_cls[fi])) {
                auto* fbc = as_obj<BytecodeObj>(frame_bcs[fi]);
                if (fbc->arity_req <= 6 && !fbc->has_rest) {
                    auto* tmp_cl = ctx->heap->alloc_compact_closure(frame_bcs[fi],
                                                                    static_cast<uint8_t>(fbc->arity_req),
                                                                    0, nullptr, false);
                    frame_cls[fi] = SCM::from_obj(tmp_cl);
                } else {
                    auto* tmp_cl = ctx->heap->alloc<ClosureObj>(fbc->source_formals, fbc->source_body, fbc->cached_env);
                    tmp_cl->bytecode.set(*ctx->heap, tmp_cl, frame_bcs[fi]);
                    frame_cls[fi] = SCM::from_obj(tmp_cl);
                }
            }
        }

        auto* dp_bc = as_obj<BytecodeObj>(frame_bcs[n_frames - 1]);
        uint8_t deopt_op = (dp_bc_pc < dp_bc->code.size()) ? dec_op(dp_bc->code[dp_bc_pc]) : 255;
        static const bool jit_stats = (std::getenv("GUILE_JIT_STATS") != nullptr);
        if (jit_stats) {
            std::string cname;
            if ((deopt_op == OP_CALL || deopt_op == OP_TAIL_CALL) && dp_bc_pc < dp_bc->code.size()) {
                uint32_t na = dec_call_argc(dp_bc->code[dp_bc_pc]).v;
                if (dp_stack_depth >= na + 1) {
                    SCM cal = all_slots.data()[dp_num_locals + dp_stack_depth - 1 - na];
                    if (is_subr(cal)) {
                        cname = std::string("subr:") + as_obj<SubrObj>(cal)->name;
                    } else if (is_closure(cal)) {
                        SCM np = v.procedure_property(cal, v.sym_name);
                        auto* ccl = as_obj<ClosureObj>(cal);
                        auto* cbc = is_bytecode(ccl->bytecode) ? as_obj<BytecodeObj>(ccl->bytecode) : nullptr;
                        cname = std::string("cl:") + (is_symbol(np) ? as_obj<SymbolObj>(np)->name : "?") +
                                (cbc ? (std::string("(ar=") + std::to_string(cbc->arity_req) +
                                        (cbc->has_rest ? "+" : "") + ",uv=" + std::to_string(cbc->num_upvals) +
                                        ",len=" + std::to_string(cbc->code.size()) +
                                        (cbc->is_jit_declined() ? ",BL" : "") + ")") : "(uncomp)");
                    } else {
                        cname = "other";
                    }
                }
            }
            dp_bc = as_obj<BytecodeObj>(frame_bcs[n_frames - 1]);
            std::fprintf(stderr, "[JIT_DEOPT] bc=%p pc=%u op=%u uncom=%d bail=%u frames=%zu callee=%s\n",
                         (void*)dp_bc, dp_bc_pc, deopt_op, dp_is_uncommon_trap ? 1 : 0, dp_bc->jit_bailouts,
                         n_frames, cname.c_str());
        }
        if (deopt_op == OP_REIFY_ENV && dp_bc->has_memo_macro) {
            // Child closures with root_bc will be recompiled cleanly when root_bc runs next;
            // never permanently blacklist them while root_bc's first call warms up macro branches.
            if (dp_bc->is_child_closure && is_bytecode(dp_bc->root_bc)) {
                // Leave compiled; root_bc->memo_dirty invalidation will replace this bc cleanly.
            } else {
                uint32_t recompile_thresh = (dp_bc->code.size() > 512) ? 64u : 4u;
                if (dp_bc->jit_cluster == cluster && dp_bc->jit_cluster->id == orig_cluster_id && ++dp_bc->jit_bailouts >= recompile_thresh) {
                    invalidate_cluster(cluster);
                    // Allow one clean recompile+re-JIT for top-level memoized closures; blacklist if it persists.
                    if (!dp_bc->is_child_closure && dp_bc->jit_bailouts == recompile_thresh) {
                        dp_bc->jit_calls = 0;
                    } else {
                        dp_bc->mark_jit_declined();
                    }
                }
            }
        } else if (dp_is_uncommon_trap && dp_bc->jit_cluster == cluster && dp_bc->jit_cluster->id == orig_cluster_id) {
            // Polymorphic higher-order loops (core/SRFI-1 map, for-each, fold, optimize loops, ...)
            // should not be permanently blacklisted after warmup calls with a few non-JIT callbacks.
            uint32_t bail_thresh = ((deopt_op == OP_CALL || deopt_op == OP_TAIL_CALL) &&
                                    dp_bc->has_loop) ? 4096u : 4u;
            if (++dp_bc->jit_bailouts >= bail_thresh) {
                // Hot uncommon-trap call site: deopt cluster so future calls run directly in Bytecode VM
                invalidate_cluster(cluster);
                dp_bc->mark_jit_declined();
            }
        }
        if (full_unwind_ok && ctx->ext_fp != 0) {
            // Unwind ALL native JIT frames cleanly back to jit_invoke -> run_bytecode_loop!
            // Zero recursive C++ stack growth and 100% complete call/cc continuation capture!
            v.pending_deopt_frames.clear();
            v.pending_deopt_frames.reserve(n_frames);
            v.pending_deopt_slots = all_slots.take_out();
            for (size_t fi = 0; fi < n_frames; ++fi) {
                const auto& fm = frame_meta[fi];
                v.pending_deopt_frames.push_back({
                    frame_cls[fi],
                    frame_bcs[fi],
                    fm.bc_pc,
                    fm.slot_off,
                    fm.num_locals,
                    fm.stack_depth
                });
            }
            ctx->deopt_unwound_to_ext = 1;
            return JIT_DEOPT;
        }
        BytecodeDeoptFrame single_f;
        single_f.cl = as_obj<ClosureObj>(frame_cls[0]);
        single_f.bc = dp_bc;
        single_f.pc_off = dp_bc_pc;
        single_f.locals_and_stack = all_slots.data();
        single_f.num_locals = dp_num_locals;
        single_f.stack_depth = dp_stack_depth;
        BytecodeDeoptResume req{&single_f, 1};
        SCM res = bytecode_resume_from_deopt(req);
        return res.bits;
    } catch (const SchemeThrow&) {
        jit_capture_frames_for_throw(v, ctx, reinterpret_cast<uintptr_t>(__builtin_frame_address(0)));
        ctx->pending_exc = std::current_exception();
        return JIT_BAILOUT;
    } catch (const std::exception&) {
        try {
            v.rethrow_cpp_exception_as_scheme("jit-deopt");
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

} // namespace jit
} // namespace guile

#endif
