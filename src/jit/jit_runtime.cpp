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

using namespace jit;

bool jit_try_compile(ClosureObj* cl, BytecodeObj* root_bc, bool force_osr) {
    auto& v = vm();
    if (!v.jit_enabled || !v.fast_arith_ok || !v.fast_core_ok || v.debug_opts.debug) return false;
    if (!jit_bc_fast_ops_valid(v, root_bc)) return false;
    if (jit_bc_is_valid(root_bc) && (!force_osr || !root_bc->jit_can_bailout)) return true;

    // Verify ClosureObj prefix matches unified CompactClosure layout (checked once)
    if (closure_bytecode_offset() != 16u ||
        closure_upvals_offset() != 24u) {
        root_bc->mark_jit_declined();
        return false;
    }

    jit_tramps().ensure_init();
    if (!jit_tramps().gc_refill || !jit_tramps().resolve || !jit_tramps().slow_op ||
        !jit_tramps().redispatch || !jit_tramps().deopt ||
        !jit_tramps().ret_only) {
        root_bc->mark_jit_declined();
        return false;
    }

    auto get_cl_upval_ptr = [](ClosureObj* c) noexcept -> const SCM* {
        if (!c) return nullptr;
        if (c->get_inline_upval_cnt() > 0) return c->inline_upvals_ptr();
        SCM uv = c->get_upvals_vec();
        return is_vector(uv) ? as_obj<VectorObj>(uv)->elts.data() : nullptr;
    };

    // Phase 1: Collect closure cluster via BFS over OP_MAKE_CLOSURE consts and upval_known_bc
    uint64_t pre_jit_ep = v.jit_epoch;
    uint64_t pre_mod_ep = v.module_epoch;
    uint64_t pre_sym_ep = v.fast_sym_epoch;
    ScmRootVec compile_roots(v.heap());
    if (cl) compile_roots.push_back(SCM::from_obj(cl));
    std::vector<ClusterMember> members;
    std::vector<bool> member_is_optional; // true for opportunistically pulled-in global callees
    std::unordered_map<BytecodeObj*, int> cluster_map;
    auto add_member = [&](BytecodeObj* mbc, bool optional = false) -> int {
        if (!mbc || !jit_bc_fast_ops_valid(v, mbc) || mbc->is_jit_declined()) return -1;
        if (optional && mbc->has_memo_macro && mbc->code.size() > 512 &&
            mbc->jit_calls < (mbc->has_loop ? 16u : 320u)) return -1;
        auto it = cluster_map.find(mbc);
        if (it != cluster_map.end()) {
            if (!optional) member_is_optional[static_cast<size_t>(it->second)] = false;
            return it->second;
        }
        if (members.size() >= 256) return -1;
        int idx = static_cast<int>(members.size());
        cluster_map[mbc] = idx;
        compile_roots.push_back(SCM::from_obj(mbc));
        members.push_back(ClusterMember{mbc, {}, std::vector<BytecodeObj*>(mbc->num_upvals, nullptr), {}, {}, {}, -1, -1, -1, 0, 0, nullptr, SCM_BOOL_F, false});
        member_is_optional.push_back(optional);
        return idx;
    };

    if (add_member(root_bc) < 0) return false;
    if (cl && root_bc->num_upvals == 0) {
        members[0].root_cl = SCM::from_obj(cl);
    }
    // Collect which upval indices root_bc ACTUALLY references in its bytecode!
    // (capture_all_enclosing may capture 40+ unreferenced sibling closures for procedure-environment!)
    std::vector<bool> used_upval(root_bc->num_upvals, false);
    {
        const auto& rcode = root_bc->code;
        for (size_t pc = 0; pc < rcode.size(); ) {
            uint8_t op = dec_op(rcode[pc]);
            if (op == OP_UPVAL_REF || op == OP_UPVAL_BOX_REF || op == OP_UPVAL_BOX_REF_CHK ||
                op == OP_UPVAL_BOX_SET || op == OP_CELL_CAR_REF || op == OP_CELL_CAR_SET ||
                op == OP_CELL_CDR_REF || op == OP_CELL_CDR_SET) {
                uint32_t ui = dec_upval_idx(rcode[pc]).v;
                if (ui < used_upval.size()) used_upval[ui] = true;
            }
            ++pc;
        }
    }
    // Seed root_bc's upval_hint_bc from live root_cl upvalues (ONLY actually-referenced upvals, max 8 members!)
    if (cl && root_bc->num_upvals <= JIT_MAX_UPVALS) {
        const SCM* uvp = get_cl_upval_ptr(cl);
        for (uint16_t i = 0; uvp && i < root_bc->num_upvals; ++i) {
            if (!used_upval[i]) continue;
            UpvalKind uk = (i < root_bc->upval_kinds.size()) ? root_bc->upval_kinds[i] : UpvalKind::Val;
            SCM cell = uvp[i];
            SCM val = SCM_UNDEFINED;
            if (uk == UpvalKind::Box && is_box(cell)) val = as_obj<BoxObj>(cell)->val;
            else if (uk == UpvalKind::CellCar && is_pair(cell)) val = car(cell);
            else if (uk == UpvalKind::CellCdr && is_pair(cell)) val = cdr(cell);
            if (is_closure(val) && is_bytecode(as_obj<ClosureObj>(val)->bytecode)) {
                auto* t_cl = as_obj<ClosureObj>(val);
                auto* tbc = as_obj<BytecodeObj>(t_cl->bytecode);
                members[0].upval_hint_bc[i] = tbc;
                compile_roots.push_back(SCM::from_obj(tbc));
                // Only pull small uncompiled siblings into this cluster (cap at 8 to prevent mega-cluster thrashing!)
                if (tbc != root_bc && !jit_bc_is_valid(tbc) && members.size() < 8 && tbc->code.size() <= 512) {
                    int tidx = add_member(tbc, /*optional=*/true);
                    // Also seed the newly added target's own hints from its live ClosureObj!
                    if (tidx >= 0 && tbc->num_upvals <= JIT_MAX_UPVALS) {
                        const SCM* tuvp = get_cl_upval_ptr(t_cl);
                        for (uint16_t j = 0; tuvp && j < tbc->num_upvals; ++j) {
                            UpvalKind tuk = (j < tbc->upval_kinds.size()) ? tbc->upval_kinds[j] : UpvalKind::Val;
                            SCM tc = tuvp[j];
                            SCM tv = SCM_UNDEFINED;
                            if (tuk == UpvalKind::Box && is_box(tc)) tv = as_obj<BoxObj>(tc)->val;
                            else if (tuk == UpvalKind::CellCar && is_pair(tc)) tv = car(tc);
                            else if (tuk == UpvalKind::CellCdr && is_pair(tc)) tv = cdr(tc);
                            if (is_closure(tv) && is_bytecode(as_obj<ClosureObj>(tv)->bytecode)) {
                                auto* hbc = as_obj<BytecodeObj>(as_obj<ClosureObj>(tv)->bytecode);
                                members[static_cast<size_t>(tidx)].upval_hint_bc[j] = hbc;
                                compile_roots.push_back(SCM::from_obj(hbc));
                            }
                        }
                    }
                }
            }
        }
    }

    for (size_t qi = 0; qi < members.size(); ++qi) {
        BytecodeObj* cur = members[qi].bc;
        // Scan OP_MAKE_CLOSURE consts and propagate upval_hint_bc from parent -> child!
        const auto& code = cur->code;
        for (size_t pc = 0; pc < code.size(); ) {
            uint8_t op = dec_op(code[pc]);
            if (op == OP_MAKE_CLOSURE) {
                uint32_t ci = dec_const_idx(code[pc]).v;
                if (ci >= cur->consts.size() || !is_bytecode(cur->consts[ci])) {
                    root_bc->mark_jit_declined();
                    return false;
                }
                auto* child_bc = as_obj<BytecodeObj>(cur->consts[ci]);
                int cidx = (!child_bc->is_jit_declined()) ? add_member(child_bc, /*optional=*/true) : -1;
                if (cidx >= 0) {
                    // Propagate upvalue hints: if child captures parent upval `idx`, inherit its hint!
                    for (uint16_t u = 0; u < child_bc->num_upvals; ++u) {
                        UpvalDesc desc = child_bc->upval_descs[u];
                        if (desc.src == UpvalSrcKind::ParentUpval && desc.idx < members[qi].upval_hint_bc.size() && members[qi].upval_hint_bc[desc.idx]) {
                            members[static_cast<size_t>(cidx)].upval_hint_bc[u] = members[qi].upval_hint_bc[desc.idx];
                        }
                    }
                }
            } else if (op == OP_GLOBAL_REF) {
                // Lazily bytecode-compile global callee closures so already-compiled targets can be
                // called via ExternalJit, WITHOUT merging unrelated global functions into this cluster
                // (merging globals caused 60-member mega-clusters and O(N^2) cascade invalidations!).
                uint32_t gi = dec_global_idx(code[pc]).v;
                if (jit_ensure_global_cache(v, cur, gi)) {
                    SCM val = as_obj<VariableObj>(cur->globals[gi])->value;
                    if (is_closure(val)) {
                        auto* tcl = as_obj<ClosureObj>(val);
                        if (tcl->bytecode.is_false()) {
                            OldAllocScope old_scope(v.heap());
                            bytecode_compile_closure(tcl);
                        }
                    }
                }
            }
            ++pc;
        }
        // Scan upval_known_bc
        for (SCM kbc : cur->upval_known_bc) {
            if (is_bytecode(kbc)) {
                if (add_member(as_obj<BytecodeObj>(kbc)) < 0) {
                    root_bc->mark_jit_declined();
                    return false;
                }
            }
        }
    }

    // Re-validate VM epochs/flags after Phase 1 (bytecode_compile_closure may have triggered GC
    // that pruned weak module obarrays or ran SMOB finalizers mutating epochs/bindings).
    if (!v.jit_enabled || !v.fast_arith_ok || !v.fast_core_ok || v.debug_opts.debug ||
        v.jit_epoch != pre_jit_ep || v.module_epoch != pre_mod_ep || v.fast_sym_epoch != pre_sym_ep) {
        return false;
    }
    for (const auto& m : members) {
        if (!jit_bc_fast_ops_valid(v, m.bc)) return false;
    }

    // Phase 2: Pre-pass every member in the cluster (prune optional global callees that fail prepass!)
    bool cluster_has_side_effect = false;
    bool cluster_has_tail_indirect = false;
    bool cluster_has_non_tail_call = false;
    bool cluster_has_alloc = false;
    bool cluster_calls_bailout_external = false;
    bool cluster_tail_calls_bailout_external = false;
    while (true) {
        cluster_has_side_effect = false;
        cluster_has_tail_indirect = false;
        cluster_has_non_tail_call = false;
        cluster_has_alloc = false;
        cluster_calls_bailout_external = false;
        cluster_tail_calls_bailout_external = false;
        bool pruned = false;
        for (size_t i = 0; i < members.size(); ++i) {
            ClosureObj* mcl = (i == 0) ? cl : nullptr;
            if ((!run_prepass(mcl, members[i].bc, static_cast<int>(i), cluster_map,
                              members[i].upval_hint_bc, members[i].info, false) ||
                 !members[i].info.ok) &&
                (!run_prepass(mcl, members[i].bc, static_cast<int>(i), cluster_map,
                              members[i].upval_hint_bc, members[i].info, true) ||
                 !members[i].info.ok)) {
                if (member_is_optional[i]) {
                    members.erase(members.begin() + static_cast<ptrdiff_t>(i));
                    member_is_optional.erase(member_is_optional.begin() + static_cast<ptrdiff_t>(i));
                    cluster_map.clear();
                    for (size_t k = 0; k < members.size(); ++k) cluster_map[members[k].bc] = static_cast<int>(k);
                    pruned = true;
                    break;
                }
                root_bc->mark_jit_declined();
                return false;
            }
            if (members[i].info.has_side_effect) cluster_has_side_effect = true;
            if (members[i].info.has_tail_indirect) cluster_has_tail_indirect = true;
            if (members[i].info.has_non_tail_call) cluster_has_non_tail_call = true;
            if (members[i].info.has_nursery_alloc) cluster_has_alloc = true;
            if (members[i].info.calls_bailout_external) cluster_calls_bailout_external = true;
            if (members[i].info.tail_calls_bailout_external) cluster_tail_calls_bailout_external = true;
        }
        if (!pruned) break;
    }
    if (force_osr) {
        cluster_has_side_effect = true;
    }
    if (cluster_has_tail_indirect && cluster_has_non_tail_call && !cluster_has_side_effect) {
        // A non-tail call inside a pure cluster may reach an indirect tail callback (e.g. dispatch),
        // which could perform arbitrary side effects before a later bailout op in the caller:
        // promote to OSR side-effecting mode so it compiles cleanly with zero replay hazard!
        cluster_has_side_effect = true;
    }
    // If any cluster member has side effects or a loop (which can run signal handlers / GOOPS methods),
    // re-run prepass with forbid_global_elision=true so every OP_GLOBAL_REF snapshots the operator
    // closure at its exact lexical evaluation point (preserving operator-snapshot & rebind semantics!).
    bool cluster_has_loop = false;
    for (const auto& m : members) {
        if (m.bc->has_loop) cluster_has_loop = true;
    }
    if (cluster_has_side_effect || cluster_has_loop) {
        while (true) {
            cluster_calls_bailout_external = false;
            cluster_tail_calls_bailout_external = false;
            bool pruned = false;
            for (size_t i = 0; i < members.size(); ++i) {
                if (cluster_has_loop) members[i].mark_has_loop = true;
                ClosureObj* mcl = (i == 0) ? cl : nullptr;
                if (!run_prepass(mcl, members[i].bc, static_cast<int>(i), cluster_map,
                                 members[i].upval_hint_bc, members[i].info, true) ||
                    !members[i].info.ok) {
                    if (member_is_optional[i]) {
                        members.erase(members.begin() + static_cast<ptrdiff_t>(i));
                        member_is_optional.erase(member_is_optional.begin() + static_cast<ptrdiff_t>(i));
                        cluster_map.clear();
                        for (size_t k = 0; k < members.size(); ++k) cluster_map[members[k].bc] = static_cast<int>(k);
                        pruned = true;
                        break;
                    }
                    root_bc->mark_jit_declined();
                    return false;
                }
                if (members[i].info.has_side_effect) cluster_has_side_effect = true;
                if (members[i].info.has_nursery_alloc) cluster_has_alloc = true;
                if (members[i].info.has_tail_indirect) cluster_has_tail_indirect = true;
                if (members[i].info.has_non_tail_call) cluster_has_non_tail_call = true;
                if (members[i].info.calls_bailout_external) cluster_calls_bailout_external = true;
                if (members[i].info.tail_calls_bailout_external) cluster_tail_calls_bailout_external = true;
            }
            if (!pruned) break;
        }
        if (cluster_has_tail_indirect && cluster_has_non_tail_call) {
            cluster_has_side_effect = true;
        }
    }
    if (cluster_has_side_effect) {
        // Hard cross-function invariants for side-effecting clusters:
        // Never TAIL-call a bailout-capable ExternalJit callee (non-tail OP_CALL converts
        // pure ExternalJit bailout into OSR deopt at the OP_CALL site without replay!).
        // Runtime jit_invoke guards active signal/pre-unwind handlers when cluster_has_non_tail_call!
        if (cluster_tail_calls_bailout_external) {
            static const bool jit_stats = (std::getenv("GUILE_JIT_STATS") != nullptr);
            if (jit_stats) {
                std::fprintf(stderr, "[JIT] TAIL_BAILOUT_EXT_FAIL root_bc=%p code=%zu\n",
                             (void*)root_bc, root_bc->code.size());
            }
            root_bc->mark_jit_declined();
            return false;
        }
        for (auto& m : members) {
            m.info.has_side_effect = true;
            const auto& mcode = m.bc->code;
            for (size_t pc = 0; pc < mcode.size(); ++pc) {
                uint8_t op = dec_op(mcode[pc]);
                if (op == OP_CHECK_MACRO && pc < m.info.skip_op_at.size()) {
                    m.info.skip_op_at[pc] = false;
                }
            }
        }
    }
    if (cluster_has_alloc) {
        for (auto& m : members) m.info.has_nursery_alloc = true;
    }


    static const bool jit_stats = (std::getenv("GUILE_JIT_STATS") != nullptr);
    auto log_jit = [&](const char* status) {
        if (jit_stats) {
            std::fprintf(stderr, "[JIT] %s root_bc=%p members=%zu code=%zu locals=%u se=%d\n",
                         status, (void*)root_bc, members.size(), root_bc->code.size(),
                         root_bc->max_locals, cluster_has_side_effect ? 1 : 0);
        }
    };
    // Phase 3: Emit all cluster members into ONE contiguous ARM64 code buffer!
    auto cluster_owner = std::make_unique<JitCluster>();
    cluster_owner->valid = 1;
    Arm64Asm a;
    bool cluster_used_bailout = false;
    if (!jit_emit_cluster(a, members, cluster_map, cluster_owner.get(), cluster_used_bailout)) {
        if (a.tbz_overflow && !a.long_tbz) {
            // Auto-retry once with long_tbz=true for dense functions whose tbz/tbnz exceeded imm14!
            // Reset all member entry labels and word offsets so Pass 2 never inherits stale Pass-1 positions/patches!
            for (auto& m : members) {
                m.ext_entry_lbl.reset();
                m.fast_entry_lbl.reset();
                m.int_entry_lbl.reset();
                m.ext_word_off = -1;
                m.fast_word_off = -1;
                m.int_word_off = -1;
                m.start_word_off = 0;
                m.end_word_off = 0;
            }
            cluster_owner = std::make_unique<JitCluster>();
            cluster_owner->valid = 1;
            a = Arm64Asm{};
            a.long_tbz = true;
            cluster_used_bailout = false;
            if (!jit_emit_cluster(a, members, cluster_map, cluster_owner.get(), cluster_used_bailout)) {
                log_jit("EMIT_FAIL");
                root_bc->mark_jit_declined();
                return false;
            }
        } else {
            log_jit("EMIT_FAIL");
            root_bc->mark_jit_declined();
            return false;
        }
    }
    bool cluster_can_bailout = cluster_used_bailout ||
                               (cluster_has_side_effect ? cluster_tail_calls_bailout_external
                                                        : cluster_calls_bailout_external);
    if (cluster_has_side_effect && cluster_can_bailout) {
        log_jit("SE_BAILOUT_FAIL");
        root_bc->mark_jit_declined();
        return false;
    }

    // Phase 4: Transactional two-phase cluster install (detach old -> publish new)
    bool ok = ClusterInstaller::install(v, std::move(cluster_owner), a, members,
                                        cluster_has_side_effect, cluster_has_tail_indirect,
                                        cluster_can_bailout, cluster_has_non_tail_call);
    log_jit(ok ? "COMPILED" : "INSTALL_FAIL");
    return ok;
}

uint64_t jit_invoke(ClosureObj* cl, BytecodeObj* bc, const SCM* args, size_t nargs) {
    if (!jit_bc_is_valid(bc)) return JIT_BAILOUT;

    auto& v = vm();
    return v.guard_cpp_exceptions("jit-invoke", [&]() -> uint64_t {
    if (bc->jit_has_side_effect && bc->jit_has_non_tail_call &&
        (v.active_sig_handler_count > 0 || !v.pending_asyncs.empty() || g_any_sig_pending)) {
        return JIT_BAILOUT;
    }
    for (SCM cur = v.current_dynwind; cur.is_heap() && cur.to_obj()->tag == ObjTag::DynWind; ) {
        auto* dw = as_obj<DynWindObj>(cur);
        if (dw->kind == DynWindKind::LazyCatch ||
            dw->kind == DynWindKind::ThrowHandler ||
            (dw->kind == DynWindKind::Catch && !dw->c.is_false())) {
            return JIT_BAILOUT;
        }
        cur = dw->parent;
    }
    uintptr_t cur_sp = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
    size_t c_used = v.c_stack_used();
    size_t c_lim = v.c_stack_limit_bytes();
    size_t avail = (c_lim > c_used) ? (c_lim - c_used) : 0;
    size_t safe_avail = (avail > (512ULL << 10)) ? (avail - (256ULL << 10)) : avail;
    size_t jit_budget = std::min<size_t>(4ULL << 20, safe_avail);
    uintptr_t stack_limit = (cur_sp > jit_budget) ? (cur_sp - jit_budget) : cur_sp;

    auto& h = v.heap();
    auto& tr = jit_tramps();
    tr.ensure_init();

    JitCluster* entered_cluster = bc->jit_cluster;
    uint64_t entered_cluster_id = entered_cluster ? entered_cluster->id : 0;

    // Seamlessly share Heap's unified BumpArena & young generation (zero copy on exit!)
    YoungAllocScope young_scope(h);

    SCM pass_buf[16];
    const SCM* pass_args = args;
    size_t pass_n = nargs;
    if (bc->has_rest) {
        size_t req = bc->arity_req;
        if (nargs < req || req > 15) return JIT_BAILOUT;
        HandleScope hs(h);
        Handle h_cl = hs.create(SCM::from_obj(cl));
        Handle h_bc = hs.create(SCM::from_obj(bc));
        for (size_t i = 0; i < req; ++i) pass_buf[i] = args[i];
        pass_buf[req] = SCM_EOL;
        ScmRootSpan pspan(h, pass_buf, req + 1);
        if (nargs > req) {
            pass_buf[req] = v.list_n_rooted(args + req, nargs - req);
            cl = as_obj<ClosureObj>(h_cl.get());
            bc = as_obj<BytecodeObj>(h_bc.get());
            entered_cluster = bc->jit_cluster;
            entered_cluster_id = entered_cluster ? entered_cluster->id : 0;
            if (!jit_bc_is_valid(bc)) return JIT_BAILOUT;
        }
        pass_args = pass_buf;
        pass_n = req + 1;
    }

    JitCtx ctx{};
    ctx.stack_limit = stack_limit;
    ctx.bump_cursor = h.bump_cursor();
    ctx.heap = &h;
    ctx.ext_fp = 0;
    ctx.cluster_valid_ptr = &entered_cluster->valid;
    ctx.gc_refill_tramp = tr.gc_refill;
    ctx.resolve_tramp = tr.resolve;
    ctx.slow_op_tramp = tr.slow_op;
    ctx.sig_pending_ptr = &g_any_sig_pending;
    ctx.deopt_tramp = tr.deopt;
    ctx.fallback_var = 0;
    ctx.arith_rebound = 0;
    ctx.core_rebound = 0;
    ctx.sig_bailout = 0;
    ctx.deopt_unwound_to_ext = 0;
    ctx.root_cl = SCM::from_obj(cl);
    ctx.root_bc = bc;
    ctx.root_cluster = entered_cluster;
    ctx.entry_fast_sym_epoch = v.fast_sym_epoch;

    uint64_t a0 = pass_n > 0 ? pass_args[0].bits : 0;
    uint64_t a1 = pass_n > 1 ? pass_args[1].bits : 0;
    uint64_t a2 = pass_n > 2 ? pass_args[2].bits : 0;
    uint64_t a3 = pass_n > 3 ? pass_args[3].bits : 0;
    uint64_t a4 = pass_n > 4 ? pass_args[4].bits : 0;
    uint64_t a5 = pass_n > 5 ? pass_args[5].bits : 0;
    for (size_t i = 6; i < pass_n && i < 16; ++i) {
        ctx.call_args[i] = pass_args[i].bits;
    }
    uint64_t self_bits = reinterpret_cast<uint64_t>(cl);
    uint64_t ctx_bits = reinterpret_cast<uint64_t>(&ctx);

    using JitFn = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t);
    auto fn = reinterpret_cast<JitFn>(bc->jit_code);
    uint64_t res = fn(a0, a1, a2, a3, a4, a5, self_bits, ctx_bits);
    h.mark_cur_block_jit_fast();

    if (ctx.pending_exc) {
        std::rethrow_exception(ctx.pending_exc);
    }

    if (res == JIT_BAILOUT && ctx.sig_bailout) {
        // Pure JIT unwound cleanly to let run_bytecode_loop deliver signals at a proper
        // pre-call safepoint; never count signal bailouts toward jit_bailouts blacklisting.
        return JIT_SIG_BAILOUT;
    }

    if (res == JIT_BAILOUT && bc->jit_cluster == entered_cluster &&
        entered_cluster->id == entered_cluster_id &&
        entered_cluster->valid != 0 && ++bc->jit_bailouts >= 4) {
        // Repeated bailouts (e.g. deep non-tail stack > 2MB or unsupported runtime op): deopt cleanly!
        invalidate_cluster(entered_cluster);
        bc->mark_jit_declined();
    }

    return res;
    });
}

} // namespace guile

#endif
