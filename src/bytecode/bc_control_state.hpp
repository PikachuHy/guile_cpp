#pragma once

// guile_cpp -- a C++20 reimplementation of GNU Guile 1.8.8.
//
// Copyright (C) 2026 PikachuHy
//
// This library is free software; you can redistribute it and/or modify it
// under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation; either version 2.1 of the License, or (at
// your option) any later version.

// Strongly-typed VM control-flow & continuation-reentry state machine.
// Centralizes GC-rooted outer continuation state, takeover ExecAct RAII,
// bottom-frame exit protocol, and rewound/resumed catch-frame discovery so
// run_bytecode_loop never maintains scattered implicit control flags.

#include "bc_internal.hpp"
#include <optional>

namespace guile::bc_detail {

enum class PendingThrowAction : uint8_t {
    None = 0,
    CallHelper,
    TailCallHelper,
};

// Commit-on-success RAII transaction for VM::current_dynwind transitions.
// If any fallible compilation, helper allocation, or stack growth throws before commit(),
// rolls back dynamic-wind state (module, fluid, dynstate, async_block_count, stack_id, catch).
struct DynWindTxn {
    VM& v;
    SCM saved_dw;
    SCM installed_dw = SCM_BOOL_F;
    ScmRootSpan root_span;
    bool committed = false;

    explicit DynWindTxn(VM& vm_ref) noexcept
        : v(vm_ref), saved_dw(vm_ref.current_dynwind), root_span(vm_ref.heap(), &saved_dw, 2) {}
    void set_installed(SCM dw) noexcept { installed_dw = dw; }
    void commit() noexcept { committed = true; }
    ~DynWindTxn() noexcept {
        if (!committed && v.current_dynwind != saved_dw) {
            // If an explicit installed_dw was recorded, only roll back when v.current_dynwind
            // still descends from it (avoid clobbering a ContinuationEscape's target dynwind).
            bool should_rollback = true;
            if (is_a<DynWindObj>(installed_dw, ObjTag::DynWind)) {
                should_rollback = false;
                SCM cur = v.current_dynwind;
                while (is_a<DynWindObj>(cur, ObjTag::DynWind)) {
                    if (cur == installed_dw) { should_rollback = true; break; }
                    if (cur == saved_dw) break;
                    cur = as_obj<DynWindObj>(cur)->parent;
                }
            }
            if (should_rollback) {
                // Zero-allocation fast path when saved_dw is a direct ancestor with no Wind thunks:
                // guarantees fluid/dynstate/async-block/stack-id restoration even under OOM!
                bool direct_no_wind = false;
                for (SCM cur = v.current_dynwind; ; cur = as_obj<DynWindObj>(cur)->parent) {
                    if (cur == saved_dw) { direct_no_wind = true; break; }
                    if (!is_a<DynWindObj>(cur, ObjTag::DynWind)) break;
                    if (as_obj<DynWindObj>(cur)->kind == DynWindKind::Wind) break;
                }
                if (direct_no_wind) {
                    while (v.current_dynwind != saved_dw &&
                           is_a<DynWindObj>(v.current_dynwind, ObjTag::DynWind)) {
                        auto* dw = as_obj<DynWindObj>(v.current_dynwind);
                        DynWindKind kind = dw->kind;
                        if (kind == DynWindKind::Fluid || kind == DynWindKind::DynState ||
                            kind == DynWindKind::AsyncBlock || kind == DynWindKind::StackId) {
                            try {
                                swap_fluid_node_pub(dw, true);
                            } catch (...) {
                                // Best-effort under extreme OOM; continue unwinding parents.
                            }
                        } else if (kind == DynWindKind::FlagReset &&
                                   is_a<DynWindObj>(dw->a, ObjTag::DynWind)) {
                            as_obj<DynWindObj>(dw->a)->set_flag_mask(dw->flag_reset_mask(), false);
                        }
                        v.current_dynwind = dw->parent;
                    }
                } else {
                    try {
                        switch_dynwind_pub(saved_dw);
                    } catch (...) {
                        v.current_dynwind = saved_dw;
                    }
                }
            }
        }
    }
    DynWindTxn(const DynWindTxn&) = delete;
    DynWindTxn& operator=(const DynWindTxn&) = delete;
};

struct RewoundCatchMatch {
    SCM k_obj = SCM_BOOL_F;
    size_t snap_frame_idx = 0;
    bool matched() const noexcept { return is_continuation(k_obj); }
};

class VmControlState {
public:
    explicit VmControlState(VM& vm_ref, BytecodeEngine& eng_ref) noexcept
        : v_(vm_ref),
          eng_(eng_ref),
          roots_{SCM_BOOL_F, vm_ref.rewinding_k, SCM_UNDEFINED, SCM_BOOL_F},
          root_span_(vm_ref.heap(), roots_, 4) {}

    VmControlState(const VmControlState&) = delete;
    VmControlState& operator=(const VmControlState&) = delete;

    ~VmControlState() {
        if (has_takeover_act_) {
            v_.act_top = takeover_act_.prev;
        }
    }

    PendingThrowAction pending_throw = PendingThrowAction::None;
    std::optional<ContinuationEscape> pending_esc;

    SCM pending_outer_k() const noexcept { return roots_[0]; }
    SCM outer_saved_rk() const noexcept { return roots_[1]; }
    SCM pending_outer_val() const noexcept { return roots_[2]; }
    SCM pending_outer_post_dw() const noexcept { return roots_[3]; }
    bool took_over_rewound_k() const noexcept { return took_over_rewound_k_; }

    void snapshot_outer_rewinding_k() noexcept {
        roots_[1] = v_.rewinding_k;
    }

    void restore_outer_rewinding_k() noexcept {
        v_.rewinding_k = roots_[1];
    }

    // Record takeover of a rewound/resumed continuation `rk` when catching a throw
    // whose catch_helper lives in `rk`'s snapshotted frames. Atomically updates
    // outer continuation roots, masks aborted Reentry acts on `v_.act_top`, and
    // bumps `my_vm_depth` so earlier-captured continuations do not bypass `outer_k`.
    void install_takeover(ContinuationObj* rk, int& my_vm_depth) noexcept {
        took_over_rewound_k_ = true;
        takeover_target_depth_ = (rk->vm_depth > 0 && v_.is_bc_inv_active(rk->vm_depth))
                                 ? rk->vm_depth
                                 : (!v_.active_bc_invs.empty() ? v_.active_bc_invs.front() : 0);
        roots_[0] = is_continuation(rk->outer_k.get()) ? rk->outer_k.get() : SCM_BOOL_F;
        roots_[2] = rk->outer_val.get();
        roots_[3] = rk->outer_post_dw.get();
        takeover_act_.kind = VM::ExecActKind::Reentry;
        takeover_act_.outer_k = roots_[0];
        takeover_act_.reentry_val = roots_[2];
        takeover_act_.post_before_dw = roots_[3];
        if (!has_takeover_act_) {
            takeover_act_.prev = v_.act_top;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
            v_.act_top = &takeover_act_;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
            has_takeover_act_ = true;
        }
        my_vm_depth = ++v_.next_bc_inv_id;
        v_.active_bc_invs.back() = my_vm_depth;
    }

    // When capturing a new continuation inside a taken-over activation, propagate
    // the taken-over outer continuation chain atomically; otherwise capture enclosing acts.
    void capture_or_attach_outer(ContinuationObj* k) {
        if (took_over_rewound_k_) {
            k->outer_k.set(v_.heap(), k, roots_[0]);
            k->outer_val.set(v_.heap(), k, roots_[2]);
            k->outer_post_dw.set(v_.heap(), k, roots_[3]);
        } else {
            capture_outer_continuations(v_, k, v_.act_top);
        }
    }

    // Single bottom-frame return protocol for run_bytecode_loop.
    SCM finish_bottom_return(SCM ret, int my_vm_depth) {
        if (is_continuation(roots_[0])) {
            SCM ok = roots_[0];
            SCM ov = roots_[2];
            SCM opd = roots_[3];
            roots_[0] = SCM_BOOL_F;
            roots_[2] = SCM_UNDEFINED;
            roots_[3] = SCM_BOOL_F;
            took_over_rewound_k_ = false;
            takeover_target_depth_ = 0;
            if (has_takeover_act_) {
                v_.act_top = takeover_act_.prev;
                has_takeover_act_ = false;
            }
            if (is_a<DynWindObj>(opd, ObjTag::DynWind) || opd.is_null()) {
                v_.current_dynwind = opd;
            }
            return invoke_continuation_chain(v_, ok, !ov.is_undefined() ? ov : ret, false);
        }
        if (took_over_rewound_k_) {
            took_over_rewound_k_ = false;
            int target_d = (takeover_target_depth_ > 0 && v_.is_bc_inv_active(takeover_target_depth_))
                           ? takeover_target_depth_
                           : (!v_.active_bc_invs.empty() ? v_.active_bc_invs.front() : 0);
            takeover_target_depth_ = 0;
            if (target_d > 0 && target_d != my_vm_depth) {
                ContinuationEscape esc;
                esc.target_dw = SCM_EOL;
                esc.return_val = ret;
                esc.target_vm_depth = target_d;
                esc.target_k_obj = SCM_BOOL_F;
                throw esc;
            }
        }
        return ret;
    }

    // Single-source rewound/resumed catch_helper lookup shared by L_PRE_UNWIND_FINISH
    // and catch (const SchemeThrow&). Searches v.rewinding_k, pending_outer_k, and any
    // enclosing ExecActKind::Reentry::outer_k chain, never hijacking a catch_helper that
    // is still live in an outer VM activation on eng.frames[0 .. entry_fp - 1].
    RewoundCatchMatch find_rewound_catch(SCM dw_scm, size_t entry_fp, int my_vm_depth) const noexcept {
        bool live_in_outer = false;
        for (size_t i = entry_fp; i > 0; --i) {
            const auto& f = eng_.frames[i - 1];
            if (as_obj<BytecodeObj>(f.bytecode)->is_catch_helper &&
                eng_.stack[f.base_off + 0] == dw_scm) {
                live_in_outer = true;
                break;
            }
        }
        auto search_chain = [&](SCM rk_cur) -> RewoundCatchMatch {
            while (is_continuation(rk_cur)) {
                auto* rk = as_obj<ContinuationObj>(rk_cur);
                // Never hijack a catch_helper that is currently live on eng_.frames[0 .. entry_fp - 1]:
                // multi-shot continuation resumes reuse the original capture vm_depth, so checking
                // !is_bc_inv_active(rk->vm_depth) would falsely hijack a live 2nd-shot catch frame!
                if (!live_in_outer && rk->snap_frames_size() > 0) {
                    const VmFrameSnap* fd = rk->snap_frames_data();
                    const SCM* sd = rk->snap_stack_data();
                    size_t fn = rk->snap_frames_size();
                    size_t sn = rk->snap_stack_size();
                    for (size_t i = fn; i > 0; --i) {
                        const auto& sf = fd[i - 1];
                        if (as_obj<BytecodeObj>(sf.bytecode)->is_catch_helper &&
                            sf.base_off < sn && sd[sf.base_off + 0] == dw_scm) {
                            return RewoundCatchMatch{rk_cur, i - 1};
                        }
                    }
                }
                rk_cur = rk->outer_k;
            }
            return {};
        };
        if (auto m = search_chain(v_.rewinding_k); m.matched()) return m;
        if (auto m = search_chain(roots_[0]); m.matched()) return m;
        for (const VM::ExecAct* a = v_.act_top; a; a = a->prev) {
            if (a->kind == VM::ExecActKind::Reentry && is_continuation(a->outer_k)) {
                if (auto m = search_chain(a->outer_k); m.matched()) return m;
            }
        }
        return {};
    }

private:
    VM& v_;
    BytecodeEngine& eng_;
    SCM roots_[4]; // [0]=pending_outer_k, [1]=outer_saved_rk, [2]=pending_outer_val, [3]=pending_outer_post_dw
    ScmRootSpan root_span_;
    bool took_over_rewound_k_ = false;
    int takeover_target_depth_ = 0;
    VM::ExecAct takeover_act_{};
    bool has_takeover_act_ = false;
};

} // namespace guile::bc_detail
