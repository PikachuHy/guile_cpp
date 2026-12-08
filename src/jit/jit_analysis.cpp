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
#include <unordered_set>

#if defined(__aarch64__) && defined(__APPLE__)

namespace guile::jit {

bool run_prepass(ClosureObj* root_cl, BytecodeObj* bc, int my_cluster_idx,
                 const std::unordered_map<BytecodeObj*, int>& cluster_map,
                 const std::vector<BytecodeObj*>& upval_hint_bc,
                 PrepassInfo& info,
                 bool forbid_global_elision) {
    static const bool jit_stats = (std::getenv("GUILE_JIT_STATS") != nullptr);
    auto rej = [&](const char* reason, size_t pc = 0, uint8_t op = 0) -> bool {
        if (jit_stats) {
            std::fprintf(stderr, "[JIT_REJ] prepass bc=%p arity=%u locals=%u upv=%u len=%zu reason=%s pc=%zu op=%u\n",
                         (void*)bc, bc->arity_req, bc->max_locals, bc->num_upvals, bc->code.size(), reason, pc, op);
        }
        return false;
    };
    size_t n_params = static_cast<size_t>(bc->arity_req) + (bc->has_rest ? 1u : 0u);
    if (n_params > 16 || bc->max_locals > 192) return rej("header_limits");
    if (bc->num_upvals > JIT_MAX_UPVALS) return rej("upvals_limit");
    for (UpvalKind k : bc->upval_kinds) {
        if (static_cast<uint8_t>(k) > 3) return rej("upval_kind"); // Val/Box/CellCar/CellCdr
    }

    const auto& code = bc->code;
    size_t n = code.size();
    if (n == 0 || n > 16384) return rej("code_size");

    info.sd_at.assign(n, -1);
    info.call_at.resize(n);
    info.skip_op_at.assign(n, false);
    info.max_sd = 0;
    info.has_self_loop = false;
    info.has_non_tail_call = false;
    info.has_nursery_alloc = false;
    info.has_side_effect = false;
    info.has_tail_indirect = false;
    info.calls_bailout_external = false;
    info.tail_calls_bailout_external = false;
    info.guarded_vars.clear();

    // Transitive closure of all clusters that will be invalidated when installing this cluster:
    // direct replaced clusters PLUS their transitive ext_callers!
    std::unordered_set<JitCluster*> replaced_clusters;
    {
        std::vector<JitCluster*> q;
        for (const auto& kv : cluster_map) {
            if (kv.first && kv.first->jit_cluster && replaced_clusters.insert(kv.first->jit_cluster).second) {
                q.push_back(kv.first->jit_cluster);
            }
        }
        for (size_t qi = 0; qi < q.size(); ++qi) {
            for (JitCluster* caller_c : q[qi]->ext_callers) {
                if (caller_c && replaced_clusters.insert(caller_c).second) {
                    q.push_back(caller_c);
                }
            }
        }
    }
    auto in_replaced_cluster = [&](BytecodeObj* target) -> bool {
        return target && target->jit_cluster && replaced_clusters.count(target->jit_cluster) != 0;
    };

    // Abstract stack entry (embeds CallInfo directly so abstract-join never drops a field!)
    struct AbsSlot {
        CallInfo call;
        int producer_pc = -1;
        bool elided = false; // true if producer won't occupy a runtime slot
    };

    auto active_depth = [](const std::vector<AbsSlot>& stk) -> int {
        int d = 0;
        for (const auto& s : stk) if (!s.elided) ++d;
        return d;
    };

    std::vector<std::pair<size_t, std::vector<AbsSlot>>> worklist;
    std::vector<std::vector<AbsSlot>> state_at(n);
    worklist.push_back({0, {}});
    info.sd_at[0] = 0;

    auto push_succ = [&](size_t tgt, const std::vector<AbsSlot>& stk) -> bool {
        if (tgt >= n) return false;
        int d = active_depth(stk);
        if (info.sd_at[tgt] >= 0) {
            if (info.sd_at[tgt] != d) return false;
            auto& prev = state_at[tgt];
            if (prev.size() != stk.size()) return false;
            bool changed = false;
            for (size_t i = 0; i < prev.size(); ++i) {
                if (prev[i].elided != stk[i].elided) return false;
                if (prev[i].elided && prev[i].producer_pc != stk[i].producer_pc) return false;
                if (!prev[i].call.metadata_equals(stk[i].call)) {
                    if (prev[i].elided) return false;
                    CallInfo empty_call;
                    if (!prev[i].call.metadata_equals(empty_call)) {
                        prev[i].call = empty_call;
                        prev[i].producer_pc = -1;
                        changed = true;
                    }
                }
            }
            if (changed) {
                worklist.push_back({tgt, prev});
            }
            return true;
        }
        info.sd_at[tgt] = d;
        state_at[tgt] = stk;
        worklist.push_back({tgt, stk});
        return true;
    };

    while (!worklist.empty()) {
        auto [pc, stk] = std::move(worklist.back());
        worklist.pop_back();

        while (pc < n) {
            uint32_t insn = code[pc];
            uint8_t op = dec_op(insn);
            if (!op_jit_eligible(op)) return rej("op_ineligible", pc, op);
            if (op_has_side_effect(op)) info.has_side_effect = true;
            size_t next_pc = pc + 1;

            auto push_val = [&]() {
                stk.push_back({});
                int d = active_depth(stk);
                if (d > info.max_sd) info.max_sd = d;
            };
            auto pop_val = [&](size_t cnt) -> bool {
                if (stk.size() < cnt) return false;
                for (size_t i = 0; i < cnt; ++i) {
                    if (stk.back().elided) return false;
                    stk.pop_back();
                }
                return true;
            };

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic error "-Wswitch"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic error "-Wswitch"
#endif
            switch (static_cast<Op>(op)) {
            case OP_CONST:
            case OP_FIXNUM:
            case OP_TRUE:
            case OP_FALSE:
            case OP_NIL:
            case OP_UNSPEC:
            case OP_LOCAL_REF:
            case OP_UPVAL_REF:
            case OP_BOX_REF:
            case OP_BOX_REF_CHK:
                push_val();
                break;
            case OP_UPVAL_BOX_REF:
            case OP_UPVAL_BOX_REF_CHK:
            case OP_CELL_CAR_REF:
            case OP_CELL_CDR_REF: {
                uint32_t ui = dec_upval_idx(insn).v;
                if (ui >= bc->num_upvals) return false;
                BytecodeObj* kbc = nullptr;
                bool is_known_immut = false;
                if ((op == OP_UPVAL_BOX_REF || op == OP_UPVAL_BOX_REF_CHK) &&
                    ui < bc->upval_known_bc.size() && is_bytecode(bc->upval_known_bc[ui])) {
                    kbc = as_obj<BytecodeObj>(bc->upval_known_bc[ui]);
                    is_known_immut = true;
                } else if (ui < upval_hint_bc.size() && upval_hint_bc[ui] != nullptr) {
                    kbc = upval_hint_bc[ui];
                }
                auto cit = kbc ? cluster_map.find(kbc) : cluster_map.end();
                if (cit != cluster_map.end()) {
                    AbsSlot as;
                    as.call.target_bc = kbc;
                    as.call.cluster_idx = cit->second;
                    as.producer_pc = static_cast<int>(pc);
                    // Only statically immutable letrec bindings (upval_known_bc) can use unguarded
                    // Self/ClusterDirect; mutable upvalue hints use inline GuardedCluster checks so
                    // closures keep OBJ_FLAG_JIT_FAST with zero C++ verify_hint_checks overhead!
                    if (is_known_immut) {
                        as.call.kind = (cit->second == my_cluster_idx) ? CallKind::Self : CallKind::ClusterDirect;
                    } else {
                        as.call.kind = CallKind::GuardedCluster;
                    }
                    as.elided = false;
                    stk.push_back(as);
                    int d = active_depth(stk);
                    if (d > info.max_sd) info.max_sd = d;
                } else if (is_known_immut && kbc && jit_bc_is_valid(kbc) &&
                           jit_bc_fast_ops_valid(vm(), kbc) && !in_replaced_cluster(kbc)) {
                    // Already JIT-compiled immutable target (do not overwrite its cluster!): direct ExternalJit call!
                    AbsSlot as;
                    as.call.target_bc = kbc;
                    as.producer_pc = static_cast<int>(pc);
                    as.call.kind = CallKind::ExternalJit;
                    as.elided = false;
                    stk.push_back(as);
                    int d = active_depth(stk);
                    if (d > info.max_sd) info.max_sd = d;
                } else {
                    push_val();
                }
                break;
            }
            case OP_MAKE_CLOSURE: {
                uint32_t ci = dec_const_idx(insn).v;
                if (ci >= bc->consts.size() || !is_bytecode(bc->consts[ci])) return false;
                auto* child_bc = as_obj<BytecodeObj>(bc->consts[ci]);
                if (child_bc->num_upvals > JIT_MAX_UPVALS) return rej("child_upvals_limit", pc, op);
                info.has_nursery_alloc = true;
                push_val();
                break;
            }
            case OP_REIFY_ENV:
                info.has_side_effect = true;
                push_val();
                break;
            case OP_MACRO_EXPAND:
            case OP_EXEC_DYNAMIC_BODY:
            case OP_SET_DYNAMIC:
                if (!pop_val(1)) return false;
                info.has_side_effect = true;
                push_val();
                break;
            case OP_TAIL_MACRO_EXPAND:
            case OP_TAIL_EXEC_DYNAMIC_BODY:
            case OP_TAIL_SET_DYNAMIC:
                if (!pop_val(1)) return false;
                info.has_side_effect = true;
                pc = n;
                continue;
            case OP_GLOBAL_REF: {
                uint32_t gi = dec_global_idx(insn).v;
                if (!jit_ensure_global_cache(vm(), bc, gi)) {
                    // Cold/unbound global reference (e.g. untaken error branch): emit OSR deopt at this PC
                    // instead of blacklisting the entire function!
                    info.has_side_effect = true;
                    push_val();
                    break;
                }
                SCM gv = bc->globals[gi];
                auto* vo = as_obj<VariableObj>(gv);
                SCM val = vo->value;

                AbsSlot as;
                as.producer_pc = static_cast<int>(pc);
                if (!val.is_undefined() && is_closure(val)) {
                    auto* tcl = as_obj<ClosureObj>(val);
                    if (is_bytecode(tcl->bytecode)) {
                        auto* tbc = as_obj<BytecodeObj>(tcl->bytecode);
                        auto cit = cluster_map.find(tbc);
                        if (cit != cluster_map.end() && tbc->num_upvals <= JIT_MAX_UPVALS) {
                            as.call.guard_var = vo;
                            as.call.target_bc = tbc;
                            as.call.kind = (cit->second == my_cluster_idx) ? CallKind::Self : CallKind::ClusterDirect;
                            as.call.cluster_idx = cit->second;
                            as.elided = !forbid_global_elision;
                        } else if (root_cl && tcl == root_cl && tbc == bc && tbc->num_upvals <= JIT_MAX_UPVALS) {
                            as.call.guard_var = vo;
                            as.call.target_bc = tbc;
                            as.call.kind = CallKind::Self;
                            as.call.cluster_idx = my_cluster_idx;
                            as.elided = !forbid_global_elision;
                        } else if (jit_bc_is_valid(tbc) && jit_bc_fast_ops_valid(vm(), tbc) &&
                                   tbc->num_upvals <= JIT_MAX_UPVALS && !in_replaced_cluster(tbc)) {
                            as.call.guard_var = vo;
                            as.call.target_bc = tbc;
                            as.call.kind = CallKind::ExternalJit;
                            as.elided = !forbid_global_elision;
                        }
                    }
                } else if (!val.is_undefined() && is_subr(val)) {
                    auto* sb = as_obj<SubrObj>(val);
                    if (sb->jit_leaf && sb->generic.is_false()) {
                        as.call.guard_var = vo;
                        as.call.target_subr = sb;
                        as.call.kind = CallKind::SubrDirect;
                        as.elided = !forbid_global_elision;
                    }
                }
                stk.push_back(as);
                if (!as.elided) {
                    int d = active_depth(stk);
                    if (d > info.max_sd) info.max_sd = d;
                }
                break;
            }
            case OP_GLOBAL_SET: {
                uint32_t gi = dec_global_idx(insn).v;
                if (!jit_ensure_global_cache(vm(), bc, gi)) return rej("global_set_cache", pc, op);
                if (!pop_val(1)) return false;
                break;
            }
            case OP_POP:
                if (!pop_val(1)) return false;
                break;
            case OP_DUP:
                if (stk.empty() || stk.back().elided) return false;
                push_val();
                break;
            case OP_LOCAL_SET:
                if (!pop_val(1)) return false;
                break;
            case OP_BOX_INIT:
            case OP_BOX_NEW_UNDEF:
                info.has_nursery_alloc = true;
                break;
            case OP_BOX_SET:
            case OP_UPVAL_BOX_SET:
            case OP_CELL_CAR_SET:
            case OP_CELL_CDR_SET:
                if (!pop_val(1)) return false;
                info.has_side_effect = true;
                break;
            case OP_CLEAR_LOCALS:
                break;
            case OP_ADD2:
            case OP_SUB2:
            case OP_MUL2:
            case OP_DIV2:
                if (!pop_val(2)) return false;
                info.has_nursery_alloc = true; // FP path may bump-alloc a 24-byte RealObj
                push_val();
                break;
            case OP_CONS:
            case OP_PRIM_CONS:
                if (!pop_val(2)) return false;
                info.has_nursery_alloc = true;
                push_val();
                break;
            case OP_VEC_LEN:
                if (!vector_layout_verified() || !pop_val(1)) return false;
                push_val();
                break;
            case OP_VEC_REF:
                if (!vector_layout_verified() || !pop_val(2)) return false;
                push_val();
                break;
            case OP_VEC_SET:
                if (!vector_layout_verified() || !pop_val(3)) return false;
                info.has_side_effect = true;
                push_val();
                break;
            case OP_SET_CAR:
            case OP_SET_CDR:
                if (!pop_val(2)) return false;
                info.has_side_effect = true;
                push_val();
                break;
            case OP_NUMEQ2:
            case OP_LT2:
            case OP_LE2:
            case OP_GT2:
            case OP_GE2:
            case OP_EQ:
            case OP_PRIM_EQ:
            case OP_PRIM_MEMV:
                if (!pop_val(2)) return false;
                if (is_subr(vm().subr_eqv_p) && as_obj<SubrObj>(vm().subr_eqv_p)->generic.is_true()) {
                    info.has_side_effect = true;
                }
                push_val();
                break;
            case OP_ADD1:
            case OP_SUB1:
            case OP_NULLP:
            case OP_PAIRP:
            case OP_NOT:
            case OP_CAR:
            case OP_CDR:
                if (!pop_val(1)) return false;
                push_val();
                break;
            case OP_JUMP: {
                int32_t tgt = static_cast<int32_t>(next_pc) + dec_s24(insn);
                if (tgt < 0 || !push_succ(static_cast<size_t>(tgt), stk)) return false;
                pc = n;
                continue;
            }
            case OP_JUMP_IF_FALSE:
            case OP_JUMP_IF_TRUE: {
                if (!pop_val(1)) return false;
                int32_t tgt = static_cast<int32_t>(next_pc) + dec_s24(insn);
                if (tgt < 0 || !push_succ(static_cast<size_t>(tgt), stk)) return false;
                break;
            }
            case OP_JUMP_IF_FALSE_KEEP:
            case OP_JUMP_IF_TRUE_KEEP: {
                if (stk.empty() || stk.back().elided) return false;
                int32_t tgt = static_cast<int32_t>(next_pc) + dec_s24(insn);
                if (tgt < 0 || !push_succ(static_cast<size_t>(tgt), stk)) return false;
                stk.pop_back();
                break;
            }
            case OP_CHECK_MACRO:
                if (stk.empty()) return false;
                if (bc_check_macro_is_memoized(bc, dec_const_idx(insn).v)) {
                    // Already memoized in-place: never elide OP_CHECK_MACRO or its producer;
                    // force SE mode so OP_GLOBAL_REF stays materialized and JIT OSR-deopts here.
                    info.has_side_effect = true;
                } else if (stk.back().elided) {
                    info.skip_op_at[pc] = true;
                }
                break;
            case OP_CALL:
            case OP_TAIL_CALL: {
                size_t na = dec_call_argc(insn).v;
                if (na > 16) return false;
                if (stk.size() < na + 1) return false;
                if (!pop_val(na)) return false;
                AbsSlot callee = stk.back();
                stk.pop_back();

                CallInfo ci;
                const CallInfo& cc = callee.call;
                if (cc.kind == CallKind::Self || cc.kind == CallKind::ClusterDirect ||
                    cc.kind == CallKind::GuardedCluster || cc.kind == CallKind::ExternalJit) {
                    bool arity_ok = cc.target_bc->has_rest
                                  ? (na >= cc.target_bc->arity_req && cc.target_bc->arity_req <= 15)
                                  : (na == cc.target_bc->arity_req);
                    bool forbid_guarded_rest = (cc.kind == CallKind::GuardedCluster && cc.target_bc->has_rest);
                    bool forbid_bailout_ext_tail = (forbid_global_elision && op == OP_TAIL_CALL &&
                                                    cc.kind == CallKind::ExternalJit &&
                                                    cc.target_bc->jit_can_bailout);
                    if (!arity_ok || forbid_guarded_rest || forbid_bailout_ext_tail) {
                        if (cc.kind == CallKind::GuardedCluster || forbid_bailout_ext_tail) {
                            ci.kind = CallKind::Indirect;
                            ci.skip_callee_slot = false;
                        } else {
                            return rej("call_arity_mismatch", pc, op);
                        }
                    } else {
                        ci = cc;
                        ci.skip_callee_slot = callee.elided;
                        if (cc.target_bc->has_rest && na > cc.target_bc->arity_req) {
                            info.has_nursery_alloc = true;
                        }
                        if (callee.elided) {
                            info.skip_op_at[static_cast<size_t>(callee.producer_pc)] = true;
                        }
                        if (cc.guard_var) {
                            info.guarded_vars.push_back(cc.guard_var);
                        }
                    }
                } else if (cc.kind == CallKind::SubrDirect && cc.target_subr) {
                    auto* sb = cc.target_subr;
                    if (static_cast<int>(na) < sb->req || (!sb->rst && static_cast<int>(na) > sb->req + sb->opt) ||
                        static_cast<size_t>(sb->req + sb->opt) + (sb->rst ? 1u : 0u) > 16u) {
                        return false;
                    }
                    ci = cc;
                    ci.skip_callee_slot = callee.elided;
                    if (callee.elided) {
                        info.skip_op_at[static_cast<size_t>(callee.producer_pc)] = true;
                    }
                    if (cc.guard_var) {
                        info.guarded_vars.push_back(cc.guard_var);
                    }
                    if (sb->jit_leaf_mutates) info.has_side_effect = true;
                    // Conservative GC-safety: any SubrDirect leaf may allocate / trigger GC
                    // (ensures framed callers zero spill & LICM slots in prologue).
                    info.has_nursery_alloc = true;
                } else {
                    if (callee.elided) return false;
                    ci.kind = CallKind::Indirect;
                    ci.skip_callee_slot = false;
                }
                if (ci.kind == CallKind::ExternalJit && ci.target_bc) {
                    if (ci.target_bc->jit_may_gc) {
                        info.has_nursery_alloc = true;
                    }
                    if (ci.target_bc->jit_can_bailout) {
                        info.calls_bailout_external = true;
                        if (op == OP_TAIL_CALL) info.tail_calls_bailout_external = true;
                    }
                    if (ci.target_bc->jit_has_side_effect) {
                        // A non-tail call to a side-effecting external callee means THIS function
                        // performs a side effect before subsequent ops (must never bail out!).
                        // A tail call performs no ops afterward, so this function stays pure
                        // before the tail call while propagating jit_has_side_effect to its own callers.
                        if (op == OP_CALL) info.has_side_effect = true;
                        else info.has_tail_indirect = true;
                    }
                }
                if (ci.kind == CallKind::Indirect) {
                    info.has_nursery_alloc = true;
                    if (op == OP_TAIL_CALL) {
                        info.has_tail_indirect = true;
                    } else {
                        // A non-tail indirect call may perform arbitrary side effects before later ops;
                        // mark has_side_effect=true so it compiles as an OSR DeoptStub uncommon trap
                        // and later ops can never replay it via restart bailout!
                        info.has_side_effect = true;
                    }
                } else if (ci.kind == CallKind::GuardedCluster) {
                    info.has_nursery_alloc = true;
                    if (op == OP_TAIL_CALL) info.has_tail_indirect = true;
                }
                info.call_at[pc] = ci;

                if (op == OP_CALL) {
                    if (ci.kind != CallKind::SubrDirect) {
                        info.has_non_tail_call = true;
                    }
                    push_val();
                } else {
                    pc = n;
                    continue;
                }
                break;
            }
            case OP_RETURN: {
                if (!pop_val(1)) return false;
                pc = n;
                continue;
            }
            // Exhaustive list of VM-only ops (already rejected by op_jit_eligible(op) above):
            case OP_UNDEF:
            case OP_LOCAL_REF_CHK:
            case OP_DYNWIND_PUSH:
            case OP_DYNWIND_POP:
            case OP_TAIL_CALL_VALUES:
            case OP_DYN_GUARD_POP:
            case OP_FORCE_FINISH:
            case OP_CATCH_POP:
            case OP_APPLY_THROW_ARGS:
            case OP_RETHROW:
            case OP_PRE_UNWIND_FINISH:
            case OP_PRIM_APPEND2:
            case OP_PRIM_QQ_CHECK:
            case OP_PRIM_LIST_TO_VEC:
            case OP_SYNTAX_ERROR:
            case OP_WRONG_NUM_ARGS:
            case OP_VAR_REF:
            case OP_VAR_SET:
            case OP_DEFINE_GLOBAL:
            case OP_MODULE_REF:
            case OP_MODULE_REF_PRIV:
            case OP_MAKE_PROMISE:
            case OP_CALL_VALUES:
            case OP_MAKE_LAZY_CLOSURE:
            case OP_TOP_BEGIN:
            case OP_TAIL_TOP_BEGIN:
            case OP_EVAL_FINISH_MACRO:
            case OP_TOP_BEGIN_STEP:
            case OP_EVAL_XFORM_FINISH:
            case OP_APPLY_SPECIAL_TRAMP:
            case OP_MACRO_WB_FINISH:
            case OP_NUM_OPS:
                return false;
            }
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

            if (next_pc < n) {
                if (!push_succ(next_pc, stk)) return false;
                break;
            }
            pc = next_pc;
        }
    }

    // Re-derive call-dependent flags & guarded_vars from finalized `info.call_at` so CFG join
    // widening can never leave sticky pre-widening guarded_vars or bailout flags behind!
    info.guarded_vars.clear();
    info.calls_bailout_external = false;
    info.tail_calls_bailout_external = false;
    for (size_t i = 0; i < n; ) {
        uint8_t op = dec_op(code[i]);
        if (info.sd_at[i] >= 0 && (op == OP_CALL || op == OP_TAIL_CALL)) {
            const CallInfo& ci = info.call_at[i];
            if (ci.guard_var) info.guarded_vars.push_back(ci.guard_var);
            if (ci.kind == CallKind::ExternalJit && ci.target_bc && ci.target_bc->jit_can_bailout) {
                info.calls_bailout_external = true;
                if (op == OP_TAIL_CALL) info.tail_calls_bailout_external = true;
            }
            if (op == OP_TAIL_CALL &&
                (ci.kind == CallKind::Self ||
                 (ci.kind == CallKind::GuardedCluster && ci.cluster_idx == my_cluster_idx))) {
                info.has_self_loop = true;
            }
        }
        ++i;
    }

    // In pure functions, an OP_CHECK_MACRO followed exclusively by non-throwing,
    // non-bailing operand pushes into an Indirect OP_TAIL_CALL is redundant because
    // CallKind::Indirect already checks ObjTag::Closure and bails out to the VM!
    if (!info.has_side_effect) {
        for (size_t i = 0; i < n; ++i) {
            uint8_t op = dec_op(code[i]);
            if (info.sd_at[i] >= 0 && !info.skip_op_at[i] && op == OP_CHECK_MACRO) {
                size_t j = i + 1;
                size_t pushed = 0;
                while (j < n && pushed <= 6) {
                    uint8_t opj = dec_op(code[j]);
                    if (opj == OP_LOCAL_REF || opj == OP_UPVAL_REF || opj == OP_FIXNUM ||
                        opj == OP_CONST || opj == OP_TRUE || opj == OP_FALSE || opj == OP_NIL) {
                        ++pushed;
                        ++j;
                    } else {
                        break;
                    }
                }
                if (j < n && dec_op(code[j]) == OP_TAIL_CALL &&
                    dec_call_argc(code[j]).v == pushed &&
                    info.call_at[j].kind == CallKind::Indirect) {
                    info.skip_op_at[i] = true;
                }
            }
        }
    }

    info.ok = true;
    return true;
}

// ============================================================================
// Early-Exit Leaf Fast-Path Detector (Shrink-Wrapping for Non-Tail Recursive Fns)
// ============================================================================



static bool match_simple_return(const BytecodeObj* bc, size_t pc,
                                bool& is_local, uint16_t& slot, uint64_t& imm_bits) {
    const auto& code = bc->code;
    if (pc + 1 >= code.size()) return false;
    if (dec_op(code[pc + 1]) != OP_RETURN) return false;
    uint32_t insn = code[pc];
    uint8_t op = dec_op(insn);
    if (op == OP_LOCAL_REF) {
        uint32_t s = dec_local_slot(insn).v;
        if (s < bc->arity_req) {
            is_local = true;
            slot = static_cast<uint16_t>(s);
            return true;
        }
        return false;
    }
    if (op == OP_FIXNUM) {
        is_local = false;
        imm_bits = SCM::from_fixnum(dec_s16(insn)).bits;
        return true;
    }
    if (op == OP_CONST) {
        uint32_t ci = dec_const_idx(insn).v;
        if (ci >= bc->consts.size()) return false;
        SCM c = bc->consts[ci];
        if (c.is_heap()) return false;
        is_local = false;
        imm_bits = c.bits;
        return true;
    }
    if (op == OP_TRUE) { is_local = false; imm_bits = SCM_BOOL_T.bits; return true; }
    if (op == OP_FALSE) { is_local = false; imm_bits = SCM_BOOL_F.bits; return true; }
    if (op == OP_NIL) { is_local = false; imm_bits = SCM_EOL.bits; return true; }
    return false;
}

bool detect_leaf_early_exit(const BytecodeObj* bc, const PrepassInfo& info, LeafEarlyExit& out) {
    if (!info.has_non_tail_call || bc->has_rest || bc->num_upvals > 0 || bc->arity_req > 6) return false;
    const auto& code = bc->code;
    size_t n = code.size();
    if (n < 5) return false;

    if (dec_op(code[0]) == OP_LOCAL_REF && (dec_op(code[1]) == OP_LOCAL_REF || dec_op(code[1]) == OP_FIXNUM)) {
        uint32_t sa = dec_local_slot(code[0]).v;
        if (sa >= bc->arity_req) return false;
        bool is_imm = (dec_op(code[1]) == OP_FIXNUM);
        uint32_t sb = is_imm ? 0u : dec_local_slot(code[1]).v;
        if (!is_imm && sb >= bc->arity_req) return false;
        int16_t imm_val = is_imm ? dec_s16(code[1]) : 0;
        uint8_t cop = dec_op(code[2]);
        Cond c;
        switch (cop) {
        case OP_LT2: c = COND_LT; break;
        case OP_LE2: c = COND_LE; break;
        case OP_GT2: c = COND_GT; break;
        case OP_GE2: c = COND_GE; break;
        case OP_NUMEQ2: c = COND_EQ; break;
        default: return false;
        }
        size_t jpc = 3;
        bool negated = false;
        if (jpc < n && dec_op(code[jpc]) == OP_NOT) { negated = true; ++jpc; }
        if (jpc >= n) return false;
        uint8_t jop = dec_op(code[jpc]);
        if (jop != OP_JUMP_IF_FALSE && jop != OP_JUMP_IF_TRUE) return false;
        size_t fall_pc = jpc + 1;
        int32_t jump_tgt = static_cast<int32_t>(fall_pc) + dec_s24(code[jpc]);
        if (jump_tgt < 0 || static_cast<size_t>(jump_tgt) >= n) return false;
        size_t jump_pc = static_cast<size_t>(jump_tgt);
        Cond cond_after_not = negated ? invert_cond(c) : c;
        Cond jump_cond = (jop == OP_JUMP_IF_FALSE) ? invert_cond(cond_after_not) : cond_after_not;

        auto fill = [&](Cond rec_cond, size_t rec_pc) {
            out.valid = true;
            out.cmp_kind = is_imm ? LeafCmpKind::RegImm : LeafCmpKind::RegReg;
            out.a_slot = static_cast<uint16_t>(sa);
            out.b_slot = static_cast<uint16_t>(sb);
            out.imm = imm_val;
            out.recurse_cond = rec_cond;
            out.recurse_pc = rec_pc;
        };
        if (match_simple_return(bc, fall_pc, out.ret_is_local, out.ret_slot, out.ret_imm_bits)) {
            fill(jump_cond, jump_pc);
            return true;
        }
        if (match_simple_return(bc, jump_pc, out.ret_is_local, out.ret_slot, out.ret_imm_bits)) {
            fill(invert_cond(jump_cond), fall_pc);
            return true;
        }
    }
    return false;
}

} // namespace guile::jit

#endif
