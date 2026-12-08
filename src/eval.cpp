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
#include "guile_cpp/bytecode_ops.hpp"
#include "guile_cpp/checked_ops.hpp"
#include <algorithm>
#include <cstring>

#include "eval_internal.hpp"

namespace guile {

using namespace eval_detail;


// ============================================================================
// Subr / Closure / Macro / Values Constructors
// ============================================================================

SCM VM::make_subr(const std::string& name, int req, int opt, bool rst, SubrFn fn, SpecialSubr sp, std::source_location loc) {
    return heap_.alloc_scm<SubrObj>(name, req, opt, rst, std::move(fn), sp, loc);
}

SCM VM::make_closure(RootedScm formals, RootedScm body, RootedScm env) {
    return heap_.alloc_scm<ClosureObj>(formals.get(), body.get(), env.get());
}

SCM VM::make_macro(MacroKind kind, RootedScm transformer, RootedScm name) {
    return heap_.alloc_scm<MacroObj>(kind, transformer.get(), name.get());
}

SCM VM::make_values(SCM list_of_vals) {
    if (is_pair(list_of_vals) && cdr(list_of_vals).is_null()) {
        return car(list_of_vals);
    }
    HandleScope hs(heap_);
    Handle h_vals = hs.create(list_of_vals);
    return heap_.alloc_scm<ValuesObj>(h_vals.get());
}

bool VM::is_procedure(SCM x) const {
    if (is_subr(x) || is_closure(x) || is_continuation(x) || is_proc_with_setter(x) ||
        is_eval_closure(x) || is_guardian(x)) {
        return true;
    }
    if (is_struct(x)) {
        auto* st = as_obj<StructObj>(x);
        if (st->is_compact()) return false;
        if (st->is_entity || st->is_operator) return true;
        uint32_t of = obj_class_flags(x);
        if ((of & (CLASSF_ENTITY | CLASSF_OPERATOR | CLASSF_PURE_GENERIC)) != 0) return true;
    }
    if (is_smob(x)) {
        auto* sm = as_obj<SmobObj>(x);
        return sm->smob_type < smob_types_.size() && static_cast<bool>(smob_types_[sm->smob_type].apply);
    }
    return false;
}

SCM build_stack_from_exec_acts(VM& v, SCM id);

namespace {

// ============================================================================
// Dynamic-Wind Switching (Full Multi-Shot Call/CC + Fluids + Dynamic State)
// ============================================================================

void swap_fluid_node(DynWindObj* dw, bool unwinding) {
    auto& h = vm().heap();
    if (dw->kind == DynWindKind::Fluid) {
        SCM fl = dw->a;
        SCM cur_val = vm().fluid_raw_ref(fl);
        if (unwinding) {
            // Exiting extent: save current raw slot in b, restore old raw slot from c
            // (preserving SCM_UNDEFINED so unbound fluids never pin default_val forever!)
            dw->b.set(h, dw, cur_val);
            vm().fluid_raw_set(fl, dw->c);
        } else {
            // Re-entering extent: save current raw slot in c, restore extent value from b
            dw->c.set(h, dw, cur_val);
            vm().fluid_raw_set(fl, dw->b);
        }
    } else if (dw->kind == DynWindKind::DynState) {
        SCM cur_ds = vm().current_dynamic_state();
        if (unwinding) {
            dw->a.set(h, dw, cur_ds);
            vm().set_current_dynamic_state(dw->b);
        } else {
            dw->b.set(h, dw, cur_ds);
            vm().set_current_dynamic_state(dw->a);
        }
    } else if (dw->kind == DynWindKind::AsyncBlock) {
        int delta = static_cast<int>(dw->a.get().to_fixnum());
        if (unwinding) {
            vm().async_block_count -= delta;
            if (vm().async_block_count < 0) vm().async_block_count = 0;
        } else {
            if (delta < 0 && vm().async_block_count + delta < 0) {
                vm().misc_error("call-with-unblocked-asyncs", "asyncs already unblocked");
            }
            vm().async_block_count += delta;
        }
    } else if (dw->kind == DynWindKind::StackId) {
        SCM cur_id = vm().current_stack_id;
        uint64_t cur_ep = vm().current_stack_epoch;
        if (unwinding) {
            dw->a.set(h, dw, cur_id);
            vm().current_stack_id = dw->b;
            dw->c.set(h, dw, SCM::from_fixnum(static_cast<int64_t>(cur_ep)));
            vm().current_stack_epoch = static_cast<uint64_t>(dw->d.get().to_fixnum());
        } else {
            dw->b.set(h, dw, cur_id);
            vm().current_stack_id = dw->a;
            dw->d.set(h, dw, SCM::from_fixnum(static_cast<int64_t>(cur_ep)));
            vm().current_stack_epoch = static_cast<uint64_t>(dw->c.get().to_fixnum());
        }
    }
}

void switch_dynwind(SCM target_dw) {
    SCM cur = vm().current_dynwind;
    if (cur == target_dw) return;

    // Fast path: unwinding a single dynwind frame (99.9% of call/cc escapes inside dynamic-wind!).
    // Skip fast path when unwinding a Wind directly into an unwinding LazyCatch so the general path
    // pushes FlagReset(LazyCatch, DW_FLAG_UNWINDING) around the after-thunk.
    if (is_a<DynWindObj>(cur, ObjTag::DynWind) && as_obj<DynWindObj>(cur)->parent == target_dw &&
        !(as_obj<DynWindObj>(cur)->kind == DynWindKind::Wind &&
          is_a<DynWindObj>(target_dw, ObjTag::DynWind) &&
          as_obj<DynWindObj>(target_dw)->kind == DynWindKind::LazyCatch &&
          as_obj<DynWindObj>(target_dw)->is_unwinding())) [[likely]] {
        auto* dw = as_obj<DynWindObj>(cur);
        DynWindKind kind = dw->kind;
        vm().current_dynwind = target_dw;
        if (kind == DynWindKind::Wind) {
            SCM after = dw->b;
            if (is_closure(after)) [[likely]] {
                auto* acl = as_obj<ClosureObj>(after);
                if (is_bytecode(acl->bytecode)) [[likely]] {
                    auto* abc = as_obj<BytecodeObj>(acl->bytecode);
                    // Zero-overhead skip for provably pure 2-op constant-return after thunks (e.g. (lambda () #f))
                    if (abc->arity_req == 0 && !abc->has_rest && abc->code.size() == 2 &&
                        dec_op(abc->code[1]) == OP_RETURN) {
                        uint8_t op0 = dec_op(abc->code[0]);
                        if (op0 == OP_FALSE || op0 == OP_TRUE || op0 == OP_NIL || op0 == OP_UNSPEC ||
                            op0 == OP_CONST || op0 == OP_FIXNUM) {
                            return;
                        }
                    }
                    bytecode_run_closure(acl, nullptr, 0);
                    return;
                }
                if (acl->bytecode.is_false()) {
                    HandleScope hs(vm().heap());
                    Handle h_after = hs.create(after);
                    bool compiled = false;
                    {
                        OldAllocScope old_scope(vm().heap());
                        compiled = bytecode_compile_closure(as_obj<ClosureObj>(h_after.get()));
                    }
                    if (compiled) {
                        bytecode_run_closure(as_obj<ClosureObj>(h_after.get()), nullptr, 0);
                        return;
                    }
                    vm().call0(h_after.get());
                    return;
                }
            }
            vm().call0(after);
        } else if (kind == DynWindKind::Fluid || kind == DynWindKind::DynState ||
                   kind == DynWindKind::AsyncBlock || kind == DynWindKind::StackId) {
            swap_fluid_node(dw, true);
            if (kind == DynWindKind::AsyncBlock && vm().async_block_count == 0) {
                vm().check_pending_signals();
            }
        } else if (kind == DynWindKind::Catch || kind == DynWindKind::LazyCatch) {
            dw->set_unwinding(false);
        } else if (kind == DynWindKind::FlagReset) {
            uint32_t mask = dw->flag_reset_mask();
            if (is_a<DynWindObj>(dw->a, ObjTag::DynWind)) {
                as_obj<DynWindObj>(dw->a)->set_flag_mask(mask, false);
            }
            if ((mask & DW_FLAG_PREUNWIND) != 0 && vm().rewinding_k.is_true()) {
                vm().pending_throw_frames.clear();
            }
        }
        return;
    }

    // Collect ancestors of target_dw (GC-rooted across before/after callbacks!)
    ScmRootVec target_path(vm().heap());
    SCM t = target_dw;
    while (is_a<DynWindObj>(t, ObjTag::DynWind)) {
        target_path.push_back(t);
        t = as_obj<DynWindObj>(t)->parent;
    }

    // Find LCA by walking cur up
    SCM lca = SCM_EOL;
    SCM c = cur;
    ScmRootVec unwind_list(vm().heap());
    while (is_a<DynWindObj>(c, ObjTag::DynWind)) {
        auto it = std::find(target_path.begin(), target_path.end(), c);
        if (it != target_path.end()) {
            lca = c;
            target_path.erase(it, target_path.end());
            break;
        }
        unwind_list.push_back(c);
        c = as_obj<DynWindObj>(c)->parent;
    }
    if (lca.is_null()) {
        // target_path has full path from target down to root
    }

    // 1. Unwind from cur to lca
    for (size_t ui = 0; ui < unwind_list.size(); ++ui) {
        SCM node = unwind_list[ui];
        auto* dw = as_obj<DynWindObj>(node);
        DynWindKind kind = dw->kind;
        vm().current_dynwind = dw->parent;
        if (kind == DynWindKind::Wind) {
            // For EVERY enclosing Catch/LazyCatch node still in unwind_list with DW_FLAG_UNWINDING set,
            // push a temporary FlagReset(DW_FLAG_UNWINDING) node around the after-thunk so a multi-shot
            // call/cc captured inside the after-thunk restores DW_FLAG_UNWINDING on re-entry for ALL
            // nested unwinding catches!
            auto& v = vm();
            ScmRootVec unwinding_catches(v.heap());
            for (size_t cj = ui + 1; cj < unwind_list.size(); ++cj) {
                SCM cn = unwind_list[cj];
                if (is_a<DynWindObj>(cn, ObjTag::DynWind)) {
                    auto* cdw = as_obj<DynWindObj>(cn);
                    if ((cdw->kind == DynWindKind::Catch || cdw->kind == DynWindKind::LazyCatch) &&
                        cdw->is_unwinding()) {
                        unwinding_catches.push_back(cn);
                    }
                }
            }
            // Also guard an unwinding LazyCatch at `lca` itself: lazy_catch_after_helper unwinds
            // to target_dw == LazyCatch (not its parent), so if an inner after-thunk escapes back
            // inside LazyCatch (via an inner catch or call/cc), unwinding FlagReset clears DW_FLAG_UNWINDING!
            if (is_a<DynWindObj>(lca, ObjTag::DynWind)) {
                auto* ldw = as_obj<DynWindObj>(lca);
                if (ldw->kind == DynWindKind::LazyCatch && ldw->is_unwinding()) {
                    unwinding_catches.push_back(lca);
                }
            }
            if (!unwinding_catches.empty()) {
                HandleScope hs_u(v.heap());
                Handle h_parent = hs_u.create(dw->parent);
                Handle h_after = hs_u.create(dw->b);
                Handle h_top_fr = hs_u.create(h_parent.get());
                {
                    OldAllocScope old_scope(v.heap());
                    // Link from outermost to innermost so innermost FlagReset is nearest to current_dynwind
                    for (size_t k = unwinding_catches.size(); k > 0; --k) {
                        SCM c_node = unwinding_catches[k - 1];
                        h_top_fr.set(v.heap().alloc_scm<DynWindObj>(
                            DynWindKind::FlagReset, c_node, SCM::from_fixnum(DW_FLAG_UNWINDING),
                            SCM_BOOL_F, SCM_BOOL_F, h_top_fr.get(), v.next_dw_id++));
                    }
                }
                v.current_dynwind = h_top_fr.get();
                v.call0(h_after.get());
                // Only pop the temporary FlagReset on normal return (continuing this unwind loop).
                // On SchemeThrow / ContinuationEscape, leave FlagReset on current_dynwind so the
                // target's switch_dynwind unwinds it (clearing DW_FLAG_UNWINDING on inner escapes
                // while keeping it set across outer escapes until the Catch/LazyCatch itself pops).
                if (v.current_dynwind == h_top_fr.get()) v.current_dynwind = h_parent.get();
            } else {
                vm().call0(dw->b); // after thunk
            }
        } else if (kind == DynWindKind::Fluid || kind == DynWindKind::DynState ||
                   kind == DynWindKind::AsyncBlock || kind == DynWindKind::StackId) {
            swap_fluid_node(dw, true);
            // Deliver pending asyncs IMMEDIATELY upon leaving an AsyncBlock extent while
            // enclosing fluid/dynamic-state bindings are still active (matches GNU Guile 1.8)!
            if (kind == DynWindKind::AsyncBlock && vm().async_block_count == 0) {
                vm().check_pending_signals();
            }
        } else if (kind == DynWindKind::Catch || kind == DynWindKind::LazyCatch) {
            dw->set_unwinding(false);
        } else if (kind == DynWindKind::FlagReset) {
            uint32_t mask = dw->flag_reset_mask();
            if (is_a<DynWindObj>(dw->a, ObjTag::DynWind)) {
                // If this FlagReset guards DW_FLAG_UNWINDING for a Catch/LazyCatch that is STILL
                // present later in unwind_list, do NOT clear DW_FLAG_UNWINDING prematurely before
                // enclosing after-thunks run (the Catch/LazyCatch itself will clear it when popped!).
                bool target_still_unwinding = false;
                if ((mask & DW_FLAG_UNWINDING) != 0) {
                    for (size_t cj = ui + 1; cj < unwind_list.size(); ++cj) {
                        if (unwind_list[cj] == dw->a) {
                            target_still_unwinding = true;
                            break;
                        }
                    }
                }
                uint32_t eff_mask = target_still_unwinding ? (mask & ~DW_FLAG_UNWINDING) : mask;
                if (eff_mask != 0) {
                    as_obj<DynWindObj>(dw->a)->set_flag_mask(eff_mask, false);
                }
            }
            if ((mask & DW_FLAG_PREUNWIND) != 0 && vm().rewinding_k.is_true()) {
                vm().pending_throw_frames.clear();
            }
        }
    }

    // 2. Rewind from lca down to target_dw (reverse order of target_path)
    for (size_t ri = target_path.size(); ri > 0; --ri) {
        SCM node = target_path[ri - 1];
        auto* dw = as_obj<DynWindObj>(node);
        DynWindKind kind = dw->kind;
        if (kind == DynWindKind::Wind) {
            VM::ExecAct* ract = (vm().act_top && vm().act_top->kind == VM::ExecActKind::Reentry)
                                ? vm().act_top : nullptr;
            HandleScope pbd_hs(vm().heap());
            Handle h_saved_pbd = pbd_hs.create(ract ? ract->post_before_dw : SCM_BOOL_F);
            struct PbdGuard {
                VM::ExecAct* a;
                Handle& saved;
                ~PbdGuard() { if (a) a->post_before_dw = saved.get(); }
            } pbd_guard{ract, h_saved_pbd};
            if (ract) ract->post_before_dw = node;
            vm().call0(dw->a); // before thunk (runs in outer dynwind!)
            vm().current_dynwind = target_path[ri - 1];
        } else if (kind == DynWindKind::Fluid || kind == DynWindKind::DynState ||
                   kind == DynWindKind::AsyncBlock || kind == DynWindKind::StackId) {
            swap_fluid_node(dw, false);
            vm().current_dynwind = target_path[ri - 1];
            if (kind == DynWindKind::AsyncBlock && vm().async_block_count == 0) {
                vm().check_pending_signals();
            }
        } else if (kind == DynWindKind::FlagReset) {
            if (is_a<DynWindObj>(dw->a, ObjTag::DynWind)) {
                as_obj<DynWindObj>(dw->a)->set_flag_mask(dw->flag_reset_mask(), true);
            }
            vm().current_dynwind = target_path[ri - 1];
        } else {
            vm().current_dynwind = target_path[ri - 1];
        }
    }
}

} // namespace

void capture_outer_continuations(VM& v, ContinuationObj* inner_k, VM::ExecAct* start_act) {
    HandleScope hs(v.heap());
    Handle h_inner = hs.create(SCM::from_obj(inner_k));
    Handle h_cur = hs.create(h_inner.get());
    (void)h_inner;
    for (VM::ExecAct* act = start_act; act != nullptr; act = act->prev) {
        auto* cur = as_obj<ContinuationObj>(h_cur.get());
        if (act->kind == VM::ExecActKind::Reentry) {
            cur->outer_k.set(v.heap(), cur, act->outer_k);
            cur->outer_val.set(v.heap(), cur, act->reentry_val);
            cur->outer_post_dw.set(v.heap(), cur, act->post_before_dw);
            break;
        }
        if (act->kind == VM::ExecActKind::BC) {
            ContinuationObj* ok = bytecode_snapshot_from_act(v, act);
            if (ok) {
                cur = as_obj<ContinuationObj>(h_cur.get());
                cur->outer_k.set(v.heap(), cur, SCM::from_obj(ok));
                h_cur.set(SCM::from_obj(ok));
            }
        }
    }
}

SCM invoke_continuation_chain(VM& v, SCM k_scm, SCM rval, bool switched_dw) {
    HandleScope hs(v.heap());
    Handle h_k = hs.create(k_scm);
    Handle h_rval = hs.create(rval);
    while (is_continuation(h_k.get())) {
        auto* k = as_obj<ContinuationObj>(h_k.get());
        if (k->owner_thread.get().is_true() && k->owner_thread.get() != v.current_thread_) {
            v.misc_error(nullptr, "continuation called from wrong thread");
        }
        bool need_sw = (!switched_dw || v.current_dynwind != k->dynwind_chain);
        if (k->vm_depth > 0 && v.is_bc_inv_active(k->vm_depth)) {
            if (need_sw) {
                ReentryActGuard ract_guard(v, h_k.get(), h_rval.get(), k->dynwind_chain);
                RewindingKScope rk_scope(v, h_k.get());
                switch_dynwind(k->dynwind_chain);
                switched_dw = true;
            }
            k = as_obj<ContinuationObj>(h_k.get());
            ContinuationEscape esc;
            esc.target_dw = k->dynwind_chain;
            esc.return_val = h_rval.get();
            esc.target_vm_depth = k->vm_depth;
            esc.target_k_obj = h_k.get();
            throw esc;
        }
        if (need_sw) {
            ReentryActGuard sw_guard(v, h_k.get(), h_rval.get(), k->dynwind_chain);
            RewindingKScope rk_scope(v, h_k.get());
            switch_dynwind(k->dynwind_chain);
            switched_dw = true;
            k = as_obj<ContinuationObj>(h_k.get());
        }
        SCM res = h_rval.get();
        if (k->snap_frames_size() > 0) {
            ReentryActGuard ract_guard(v, k->outer_k, k->outer_val.get(), k->dynwind_chain, k->outer_post_dw.get());
            res = bytecode_resume_continuation(k, h_rval.get(), false);
        }
        k = as_obj<ContinuationObj>(h_k.get());
        if (is_a<DynWindObj>(k->outer_post_dw.get(), ObjTag::DynWind) || k->outer_post_dw.get().is_null()) {
            v.current_dynwind = k->outer_post_dw.get();
        }
        if (is_continuation(k->outer_k)) {
            SCM next_val = k->outer_val.get().is_undefined() ? res : k->outer_val.get();
            h_k.set(k->outer_k);
            h_rval.set(next_val);
            continue;
        }
        h_rval.set(res);
        break;
    }
    // Escaped top-level continuation finished with no outer continuation:
    // abandon the rest of the current top-level evaluation (never return to caller!).
    if (!v.active_bc_invs.empty()) {
        ContinuationEscape esc;
        esc.target_dw = SCM_EOL;
        esc.return_val = h_rval.get();
        esc.target_vm_depth = v.active_bc_invs.front();
        esc.target_k_obj = SCM_BOOL_F;
        throw esc;
    }
    return h_rval.get();
}

// ============================================================================
// Public VM eval / apply / call methods
// ============================================================================

SCM VM::eval(SCM expr, SCM env) {
    return guard_cpp_exceptions("eval", [&]() -> SCM {
    if (!is_pair(expr)) {
        if (expr.is_null()) {
            error(sym_syntax_error, "eval", "Illegal empty combination: ()");
        }
        if (is_symbol(expr)) {
            return eval_lookup_symbol_pub(expr, env);
        }
        if (is_variable(expr)) {
            SCM val = as_obj<VariableObj>(expr)->value;
            if (val.is_undefined()) {
                error(sym_unbound_variable, nullptr, "Unbound variable", SCM_EOL, SCM_BOOL_F);
            }
            return val;
        }
        return expr;
    }
    ClosureObj* cl = bytecode_compile_top_expr(expr, env);
    return bytecode_run_closure(cl, nullptr, 0);
    });
}

SCM VM::primitive_eval(SCM expr) {
    return guard_cpp_exceptions("primitive-eval", [&]() -> SCM {
    HandleScope hs(heap_);
    Handle h_expr = hs.create(is_pair(expr) ? copy_tree_preserving_source_props(*this, expr) : expr);
    SCM xform = current_module_transformer();
    if (xform.is_true() && is_procedure(xform)) {
        h_expr.set(call1(xform, h_expr.get()));
    }
    Handle h_tl = hs.create(current_module_lookup_closure());
    SCM env = h_tl.get().is_true() ? list1(h_tl) : SCM_EOL;
    return eval(h_expr.get(), env);
    });
}

SCM VM::eval_string(std::string_view code) {
    return guard_cpp_exceptions("eval-string", [&]() -> SCM {
    HandleScope hs(heap_);
    Handle h_port = hs.create(make_input_string_port(std::string(code)));
    Handle h_res = hs.create(SCM_UNSPECIFIED);
    while (true) {
        SCM form = read_from_port(h_port.get());
        if (form.is_eof()) break;
        h_res.set(primitive_eval(form));
    }
    return h_res.get();
    });
}

void switch_dynwind_pub(SCM target_dw) {
    switch_dynwind(target_dw);
}

void swap_fluid_node_pub(DynWindObj* dw, bool unwinding) {
    swap_fluid_node(dw, unwinding);
}

bool memoize_macro_in_place_pub(SCM orig_pair, SCM expanded) {
    return memoize_macro_in_place(orig_pair, expanded);
}

bool transform_internal_defines_pub(SCM& body, SCM env, SCM& out_expr,
                                    SCM* out_printable, SCM* out_memo_expr) {
    return transform_internal_defines(body, env, out_expr, out_printable, out_memo_expr);
}

SCM copy_tree_preserving_source_props_pub(VM& v, SCM x) {
    return copy_tree_preserving_source_props(v, x);
}

SCM lookup_env_opt_pub(SCM sym, SCM env) {
    return lookup_env_opt(sym, env);
}

SCM eval_lookup_symbol_pub(SCM sym, SCM env) {
    auto loc = lookup_binding(sym, env, false);
    return get_binding_value(loc, sym);
}

[[gnu::noinline]] static SCM call_subr_safepoint(Heap& heap, SCM res) {
    OldAllocScope old_scope(heap);
    HandleScope hs(heap);
    Handle h_res = hs.create(res);
    heap.safepoint();
    return h_res.get();
}

[[gnu::noinline]] static SCM apply_safepoint(Heap& heap, SCM proc, SafeArgSpan& safe_args) {
    OldAllocScope old_scope(heap);
    HandleScope hs(heap);
    Handle h_proc = hs.create(proc);
    safe_args.materialize();
    heap.safepoint();
    return h_proc.get();
}

SCM VM::call_subr(SubrObj* sub, const SCM* args, size_t nargs) {
    SCM res;
    try {
        res = sub->raw_fn ? sub->raw_fn(args, nargs) : sub->fn(args, nargs);
    } catch (const SchemeThrow&) {
        if (debug_opts.debug && pending_throw_frames.empty() && sub->special == SpecialSubr::None) {
            pending_throw_stack_id = current_stack_id;
            pending_throw_stack_epoch = current_stack_epoch;
            pending_throw_frames.push_back(SCM::from_obj(sub));
        }
        throw;
    } catch (const std::exception&) {
        rethrow_cpp_exception_as_scheme(sub->name.c_str());
    }
    if (heap_.has_pending_gc()) [[unlikely]] {
        res = call_subr_safepoint(heap_, res);
    }
    return res;
}

SCM VM::apply(SCM proc, const SCM* args, size_t nargs) {
    return guard_cpp_exceptions("apply", [&]() -> SCM {
    SafeArgSpan safe_args(heap_, args, nargs);
    if (heap_.has_pending_gc()) [[unlikely]] {
        proc = apply_safepoint(heap_, proc, safe_args);
    }
    size_t entity_hops = 0;
    while (true) {
        const SCM* cur_args = safe_args.data();
        size_t cur_nargs = safe_args.size();
        if (is_closure(proc)) {
            auto* cl = as_obj<ClosureObj>(proc);
            if (!is_bytecode(cl->bytecode)) {
                safe_args.materialize();
                HandleScope hs(heap_);
                Handle h_proc = hs.create(proc);
                {
                    OldAllocScope old_scope(heap_);
                    bytecode_compile_closure(as_obj<ClosureObj>(h_proc.get()));
                }
                cl = as_obj<ClosureObj>(h_proc.get());
                cur_args = safe_args.data();
            }
            return bytecode_run_closure(cl, cur_args, cur_nargs);
        }
        if (is_subr(proc)) {
            auto* sub = as_obj<SubrObj>(proc);
            if (sub->special != SpecialSubr::None) {
                return bytecode_apply_special_subr(proc, cur_args, cur_nargs);
            }
            int req = sub->req, opt = sub->opt;
            if (cur_nargs < static_cast<size_t>(req) || (!sub->rst && cur_nargs > static_cast<size_t>(req + opt))) {
                wrong_num_args(sub->name.c_str(), proc);
            }
            if (sub->raw_varargs) {
                return call_subr(sub, cur_args, cur_nargs);
            }
            if (!sub->rst) {
                if (static_cast<int>(cur_nargs) == req + opt) {
                    return call_subr(sub, cur_args, cur_nargs);
                }
                size_t total = static_cast<size_t>(req + opt);
                if (total <= 16) {
                    SCM full_args[16];
                    for (size_t i = 0; i < cur_nargs; ++i) full_args[i] = cur_args[i];
                    for (size_t i = cur_nargs; i < total; ++i) full_args[i] = SCM_UNDEFINED;
                    ScmRootSpan span(heap_, full_args, cur_nargs);
                    return call_subr(sub, full_args, cur_nargs);
                }
                ScmRootVec padded(heap_, total);
                for (size_t i = 0; i < cur_nargs; ++i) padded.push_back(cur_args[i]);
                for (size_t i = cur_nargs; i < total; ++i) padded.push_back(SCM_UNDEFINED);
                return call_subr(sub, padded.data(), cur_nargs);
            }
            // Rest subr
            size_t fixed = static_cast<size_t>(req + opt);
            HandleScope hs(heap_);
            Handle h_proc = hs.create(proc);
            safe_args.materialize();
            cur_args = safe_args.data();
            size_t rest_n = cur_nargs > fixed ? cur_nargs - fixed : 0;
            SCM rest_l = rest_n > 0 ? list_n_rooted(cur_args + fixed, rest_n) : SCM_EOL;
            sub = as_obj<SubrObj>(h_proc.get());
            if (fixed < 16) {
                SCM full_args[16];
                size_t keep = std::min<size_t>(cur_nargs, fixed);
                for (size_t i = 0; i < keep; ++i) full_args[i] = cur_args[i];
                for (size_t i = keep; i < fixed; ++i) full_args[i] = SCM_UNDEFINED;
                full_args[fixed] = rest_l;
                ScmRootSpan span(heap_, full_args, fixed + 1);
                return call_subr(sub, full_args, fixed + 1);
            }
            ScmRootVec padded(heap_, fixed + 1);
            size_t keep = std::min<size_t>(cur_nargs, fixed);
            for (size_t i = 0; i < keep; ++i) padded.push_back(cur_args[i]);
            for (size_t i = keep; i < fixed; ++i) padded.push_back(SCM_UNDEFINED);
            padded.push_back(rest_l);
            return call_subr(sub, padded.data(), fixed + 1);
        }
        if (is_continuation(proc)) {
            auto* k = as_obj<ContinuationObj>(proc);
            if (k->owner_thread.get().is_true() && k->owner_thread.get() != current_thread_) {
                misc_error(nullptr, "continuation called from wrong thread");
            }
            HandleScope hs(heap_);
            Handle h_proc = hs.create(proc);
            SCM ret_val = SCM_UNSPECIFIED;
            if (cur_nargs == 0) {
                ret_val = make_values(SCM_EOL);
            } else if (cur_nargs == 1) {
                ret_val = cur_args[0];
            } else {
                Handle h_vals = hs.create(list_n(safe_args.materialized_vec()));
                ret_val = make_values(h_vals.get());
            }
            return invoke_continuation_chain(*this, h_proc.get(), ret_val, false);
        }
        if (is_proc_with_setter(proc)) {
            proc = as_obj<ProcWithSetterObj>(proc)->getter;
            continue;
        }
        if (is_eval_closure(proc)) {
            if (cur_nargs != 2) wrong_num_args("eval-closure", proc);
            return eval_closure_lookup(proc, cur_args[0], cur_args[1].is_true());
        }
        if (is_guardian(proc)) {
            auto* g = as_obj<GuardianObj>(proc);
            if (g->destroyed) misc_error("guardian", "Guardian is destroyed");
            if (cur_nargs == 0) {
                return g->pop_zombie();
            }
            if (cur_nargs == 1) {
                if (cur_args[0].is_heap()) {
                    g->live.push_back(heap_, g, cur_args[0]);
                }
                return SCM_UNSPECIFIED;
            }
            wrong_num_args("guardian", proc);
        }
        if (is_struct(proc)) {
            auto* so = as_obj<StructObj>(proc);
            if (so->is_compact()) {
                HandleScope hs(heap_);
                Handle h_proc = hs.create(proc);
                misc_error(nullptr, "Wrong type to apply: ~S", list1(h_proc));
            }
            uint32_t of = obj_class_flags(proc);
            if ((of & CLASSF_PURE_GENERIC) != 0 ||
                (((of & CLASSF_ENTITY) != 0 || so->is_entity) && is_pair(so->get_entity_proc()))) {
                safe_args.materialize();
                bool is_clo = false;
                SCM res = goops_resolve_generic(proc, safe_args.data(), safe_args.size(), is_clo);
                if (is_clo) {
                    proc = res;
                    continue;
                }
                return res;
            }
            if ((of & CLASSF_OPERATOR) != 0 || (of & CLASSF_ENTITY) != 0 || so->is_entity || so->is_operator) {
                SCM target = SCM_BOOL_F;
                if ((of & CLASSF_ENTITY) != 0 || so->is_entity) {
                    target = so->get_entity_proc();
                } else if (auto opv = OperatorVTableView::try_from_instance(proc)) {
                    target = opv->procedure();
                }
                if (target.is_true() && is_procedure(target)) {
                    if (++entity_hops > 256) {
                        misc_error(nullptr, "Circular entity/operator procedure");
                    }
                    check_c_stack();
                    check_pending_signals();
                    safe_args.prepend(proc);
                    proc = target;
                    continue;
                }
            }
            HandleScope hs(heap_);
            Handle h_proc = hs.create(proc);
            misc_error(nullptr, "Wrong type to apply: ~S", list1(h_proc));
        }
        if (is_smob(proc)) {
            auto* sm = as_obj<SmobObj>(proc);
            auto& info = smob_info(sm->smob_type);
            if (info.apply) {
                ScmRootVec full(heap_, cur_nargs + 1);
                full.push_back(proc);
                for (size_t i = 0; i < cur_nargs; ++i) full.push_back(cur_args[i]);
                return info.apply(full.data(), full.size());
            }
        }
        HandleScope hs(heap_);
        Handle h_proc = hs.create(proc);
        misc_error(nullptr, "Wrong type to apply: ~S", list1(h_proc));
    }
    });
}

SCM VM::apply_list(SCM proc, SCM arg_list) {
    return guard_cpp_exceptions("apply", [&]() -> SCM {
    ScmRootVec v(heap_);
    SCM cur = arg_list;
    SCM slow = arg_list;
    size_t step = 0;
    while (is_pair(cur)) {
        v.push_back(car(cur));
        cur = cdr(cur);
        if (++step > 0 && cur == slow) {
            wrong_type_arg("apply", 2, arg_list, "proper list");
        }
        if ((step & 1) == 0 && is_pair(slow)) slow = cdr(slow);
    }
    if (!cur.is_null()) {
        wrong_type_arg("apply", 2, arg_list, "proper list");
    }
    return apply(proc, v.data(), v.size());
    });
}

SCM VM::call0(SCM proc) { return apply(proc, nullptr, 0); }
SCM VM::call1(SCM proc, SCM a) { SCM args[1] = {a}; ScmRootSpan sp(heap_, args, 1); return apply(proc, args, 1); }
SCM VM::call2(SCM proc, SCM a, SCM b) { SCM args[2] = {a, b}; ScmRootSpan sp(heap_, args, 2); return apply(proc, args, 2); }
SCM VM::call3(SCM proc, SCM a, SCM b, SCM c) { SCM args[3] = {a, b, c}; ScmRootSpan sp(heap_, args, 3); return apply(proc, args, 3); }
SCM VM::call4(SCM proc, SCM a, SCM b, SCM c, SCM d) { SCM args[4] = {a, b, c, d}; ScmRootSpan sp(heap_, args, 4); return apply(proc, args, 4); }

// ============================================================================
// Stack & Backtrace Support
// ============================================================================

static SCM read_live_frame_args(VM& v, SCM live_env) {
    HandleScope hs(v.heap());
    Handle h_vars = hs.create(car(live_env));
    Handle h_vals = hs.create(cdr(live_env));
    Handle h_head = hs.create(SCM_EOL);
    Handle h_tail = hs.create(SCM_EOL);
    Handle h_x = hs.create(SCM_BOOL_F);
    Handle h_cell = hs.create(SCM_BOOL_F);
    while (is_pair(h_vars.get()) && is_pair(h_vals.get())) {
        SCM x = car(h_vals.get());
        if (is_box(x)) x = as_obj<BoxObj>(x)->val;
        h_x.set(x);
        h_cell.set(v.cons(h_x, SCM_EOL_R));
        if (h_head.get().is_null()) { h_head.set(h_cell.get()); h_tail.set(h_cell.get()); }
        else { set_cdr(h_tail, h_cell); h_tail.set(h_cell.get()); }
        h_vars.set(cdr(h_vars.get()));
        h_vals.set(cdr(h_vals.get()));
    }
    if (is_symbol(h_vars.get())) {
        SCM r = h_vals.get();
        if (is_box(r)) r = as_obj<BoxObj>(r)->val;
        h_x.set(r);
        if (h_head.get().is_null()) h_head.set(h_x.get());
        else set_cdr(h_tail, h_x);
    }
    return h_head.get();
}

static void append_continuation_chain_frames(VM& v, SCM k_scm, ScmRootVec& out_frames, int& limit) {
    HandleScope hs(v.heap());
    Handle h_k = hs.create(k_scm);
    Handle h_fr = hs.create(SCM_BOOL_F);
    Handle h_tail = hs.create(SCM_EOL);
    Handle h_val = hs.create(SCM_BOOL_F);
    int k_hops = 0;
    while (is_continuation(h_k.get()) && limit > 0 && k_hops++ < 256) {
        size_t fn = as_obj<ContinuationObj>(h_k.get())->snap_frames_size();
        for (size_t i = fn; i > 0 && limit > 0; --i) {
            const VmFrameSnap* fd = as_obj<ContinuationObj>(h_k.get())->snap_frames_data();
            if (is_bytecode(fd[i - 1].bytecode)) {
                auto* fbc = as_obj<BytecodeObj>(fd[i - 1].bytecode);
                if (fbc->is_stack_id_barrier) return;
                if (fbc->is_internal_helper && fbc->source_body.get().is_null()) continue;
            }
            auto* fr = v.heap().alloc<FrameObj>();
            h_fr.set(SCM::from_obj(fr));
            fd = as_obj<ContinuationObj>(h_k.get())->snap_frames_data();
            fr->proc.set(v.heap(), fr, fd[i - 1].closure);
            fr->is_proc = true;
            if (is_bytecode(fd[i - 1].bytecode)) {
                auto* fbc = as_obj<BytecodeObj>(fd[i - 1].bytecode);
                size_t arity = fbc->arity_req;
                bool has_rest = fbc->has_rest;
                size_t n_slots = arity + (has_rest ? 1 : 0);
                size_t boff = fd[i - 1].base_off;
                size_t sn = as_obj<ContinuationObj>(h_k.get())->snap_stack_size();
                if (boff + n_slots <= sn) {
                    h_tail.set(SCM_EOL);
                    if (has_rest) {
                        SCM r = as_obj<ContinuationObj>(h_k.get())->snap_stack_data()[boff + arity];
                        if (is_box(r)) r = as_obj<BoxObj>(r)->val;
                        if (is_pair(r) || r.is_null()) h_tail.set(r);
                    }
                    for (size_t ai = arity; ai > 0; --ai) {
                        SCM val = as_obj<ContinuationObj>(h_k.get())->snap_stack_data()[boff + ai - 1];
                        if (is_box(val)) val = as_obj<BoxObj>(val)->val;
                        h_val.set(val);
                        h_tail.set(v.cons(h_val, h_tail));
                    }
                    fr = as_obj<FrameObj>(h_fr.get());
                    fr->args.set(v.heap(), fr, h_tail.get());
                }
            }
            out_frames.push_back(h_fr.get());
            --limit;
        }
        h_k.set(as_obj<ContinuationObj>(h_k.get())->outer_k);
    }
}

static SCM finalize_stack_obj(VM& v, ScmRootVec& frames, SCM id) {
    HandleScope hs(v.heap());
    Handle h_id = hs.create(id);
    auto* st = v.heap().alloc<StackObj>();
    st->id.set(v.heap(), st, h_id.get());
    st->frames.assign_from(v.heap(), st, frames.data(), frames.size());
    frames.clear();
    for (size_t i = 0; i < st->frames.size(); ++i) {
        auto* fr = as_obj<FrameObj>(st->frames[i]);
        fr->prev.set(v.heap(), fr, (i + 1 < st->frames.size()) ? st->frames[i + 1] : SCM_BOOL_F);
        fr->next.set(v.heap(), fr, (i > 0) ? st->frames[i - 1] : SCM_BOOL_F);
    }
    return SCM::from_obj(st);
}

SCM build_stack_from_exec_acts(VM& v, SCM id) {
    HandleScope hs(v.heap());
    Handle h_id = hs.create(id);
    ScmRootVec frames(v.heap());
    int limit = 200;
    if (!v.pending_throw_frames.empty() &&
        h_id.get() == v.pending_throw_stack_id &&
        v.current_stack_epoch == v.pending_throw_stack_epoch) {
        for (size_t i = 0; i < v.pending_throw_frames.size() && limit > 0; ++i) {
            auto* fr = v.heap().alloc<FrameObj>();
            fr->is_proc = true;
            fr->proc.set(v.heap(), fr, v.pending_throw_frames[i]);
            fr->args.set(v.heap(), fr, SCM_EOL);
            fr->source.set(v.heap(), fr, SCM_BOOL_F);
            frames.push_back(SCM::from_obj(fr));
            --limit;
        }
    }
    const VM::ExecAct* top_bc_act = nullptr;
    for (const VM::ExecAct* a = v.act_top; a; a = a->prev) {
        if (a->kind == VM::ExecActKind::BC) { top_bc_act = a; break; }
    }
    if (bytecode_append_untracked_frames(v, top_bc_act, frames, limit)) {
        return finalize_stack_obj(v, frames, h_id.get());
    }
    for (const VM::ExecAct* act = v.act_top; act && limit > 0; act = act->prev) {
        if (act->kind == VM::ExecActKind::BC) {
            if (bytecode_append_stack_frames(v, act, frames, limit)) {
                break;
            }
        } else if (act->kind == VM::ExecActKind::Reentry) {
            if (is_continuation(act->outer_k)) {
                append_continuation_chain_frames(v, act->outer_k, frames, limit);
            }
            break;
        }
    }
    return finalize_stack_obj(v, frames, h_id.get());
}

void display_backtrace_impl(SCM stack, SCM port, int64_t first, bool has_depth, int64_t depth) {
    auto& v = vm();
    if (!is_stack(stack)) v.wrong_type_arg("display-backtrace", 1, stack, "stack");
    if (!is_port(port) || !as_obj<PortObj>(port)->is_output || as_obj<PortObj>(port)->closed) {
        v.wrong_type_arg("display-backtrace", 2, port, "open output port");
    }
    if (first < 0) v.out_of_range("display-backtrace", v.make_integer(first));
    if (has_depth && depth < 0) v.out_of_range("display-backtrace", v.make_integer(depth));
    HandleScope hs(v.heap());
    Handle h_stack = hs.create(stack);
    Handle h_port = hs.create(port);
    port_puts(as_obj<PortObj>(h_port.get()), "Backtrace:\n");
    size_t count = as_obj<StackObj>(h_stack.get())->frames.size();
    size_t start = (static_cast<uint64_t>(first) >= count) ? count : static_cast<size_t>(first);
    size_t end = (!has_depth || static_cast<uint64_t>(depth) >= count - start) ? count : (start + static_cast<size_t>(depth));
    for (size_t i = start; i < end; ++i) {
        auto* st = as_obj<StackObj>(h_stack.get());
        if (i >= st->frames.size()) break;
        SCM fr_scm = st->frames[i];
        auto* p = as_obj<PortObj>(h_port.get());
        port_puts(p, "  ");
        port_puts(p, std::to_string(i));
        port_puts(p, ": ");
        auto* fr = as_obj<FrameObj>(fr_scm);
        if (fr->proc.is_true()) {
            v.write_to_port(fr->proc, h_port.get(), false);
        } else {
            port_puts(p, "<eval>");
        }
        port_putc(as_obj<PortObj>(h_port.get()), '\n');
    }
}

void display_error_impl(SCM stack, SCM port, SCM subr, SCM message, SCM args, SCM rest) {
    if (!is_port(port) || !as_obj<PortObj>(port)->is_output || as_obj<PortObj>(port)->closed) {
        vm().wrong_type_arg("display-error", 2, port, "open output port");
    }
    HandleScope hs(vm().heap());
    Handle h_port = hs.create(port);
    Handle h_subr = hs.create(subr);
    Handle h_msg = hs.create(message);
    Handle h_args = hs.create(args);
    auto* p = as_obj<PortObj>(h_port.get());
    if (is_string(h_subr.get())) {
        PinnedStringView psv(h_subr.get());
        port_puts(p, psv.view());
        port_puts(p, ": ");
    } else if (is_symbol(h_subr.get())) {
        port_puts(p, as_obj<SymbolObj>(h_subr.get())->name);
        port_puts(p, ": ");
    }
    if (is_string(h_msg.get())) {
        PinnedStringView mpin(h_msg.get());
        if (h_args.get().is_false()) {
            port_puts(as_obj<PortObj>(h_port.get()), mpin.view());
        } else {
            simple_format_to_port(h_port.get(), mpin.view(),
                                  is_pair(h_args.get()) ? h_args.get() : SCM_EOL, false);
        }
    } else {
        vm().write_to_port(h_msg.get(), h_port.get(), true);
    }
    port_putc(as_obj<PortObj>(h_port.get()), '\n');
}

// ============================================================================
// Eval / Macro / Control / Stack Primitives Registration
// ============================================================================

void VM::init_eval() {
    the_last_stack_fluid = make_fluid(SCM_BOOL_F);
    define("the-last-stack", the_last_stack_fluid);
    current_stack_id = SCM_BOOL_T;

    // Register built-in syntax macros
    auto reg_syntax = [this](const char* name, BuiltinSyntax bs,
                             std::source_location loc = std::source_location::current()) -> SCM {
        HandleScope hs(heap_);
        Handle h_sym = hs.create(make_symbol(name));
        auto* m = heap_.alloc<MacroObj>(MacroKind::BuiltinMacro, SCM_BOOL_F, h_sym.get());
        m->set_builtin_syntax_id(static_cast<uint32_t>(bs));
        Handle h_ms = hs.create(SCM::from_obj(m));
        define_sym(h_sym, h_ms);
        record_builtin_source_loc(name, loc);
        return h_ms.get();
    };
    builtin_quote_macro = reg_syntax("quote", BuiltinSyntax::Quote);
    reg_syntax("quasiquote", BuiltinSyntax::Quasiquote);
    builtin_lambda_macro = reg_syntax("lambda", BuiltinSyntax::Lambda);
    reg_syntax("if", BuiltinSyntax::If);
    builtin_set_x_macro = reg_syntax("set!", BuiltinSyntax::SetX);
    reg_syntax("define", BuiltinSyntax::Define);
    builtin_begin_macro = reg_syntax("begin", BuiltinSyntax::Begin);
    builtin_let_macro = reg_syntax("let", BuiltinSyntax::Let);
    reg_syntax("let*", BuiltinSyntax::LetStar);
    builtin_letrec_macro = reg_syntax("letrec", BuiltinSyntax::Letrec);
    reg_syntax("cond", BuiltinSyntax::Cond);
    reg_syntax("case", BuiltinSyntax::Case);
    reg_syntax("do", BuiltinSyntax::Do);
    reg_syntax("and", BuiltinSyntax::And);
    reg_syntax("or", BuiltinSyntax::Or);
    reg_syntax("delay", BuiltinSyntax::Delay);
    reg_syntax("@", BuiltinSyntax::At);
    reg_syntax("@@", BuiltinSyntax::AtAt);
    reg_syntax("the-environment", BuiltinSyntax::TheEnvironment);

    // defined? is a regular procedure in Guile 1.8.8: (defined? sym [module])
    define_proc("defined?", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_symbol(a[0])) wrong_type_arg("defined?", 1, a[0], "symbol");
        bool has_env = (nargs >= 2 && !a[1].is_undefined() && !a[1].is_false());
        SCM mod = has_env ? a[1] : current_module();
        if (is_module(mod)) {
            SCM var = module_variable(mod, a[0]);
            return SCM::from_bool(is_variable(var) && !as_obj<VariableObj>(var)->value.is_undefined());
        }
        if (mod.is_false()) {
            SCM var = lookup_sym(a[0]);
            return SCM::from_bool(is_variable(var) && !as_obj<VariableObj>(var)->value.is_undefined());
        }
        if (!is_pair(mod) && !mod.is_null()) {
            wrong_type_arg("defined?", 2, mod, "module or environment");
        }
        // Lexical env
        SCM val = lookup_env_opt(a[0], mod);
        return SCM::from_bool(!val.is_undefined());
    });

    // Bytecode VM Special Subrs
    auto noop_fn = [](const SCM*, size_t) -> SCM { return SCM_UNSPECIFIED; };
    define_proc("apply", 2, 0, true, noop_fn, SpecialSubr::Apply);
    define_proc("@apply", 2, 0, true, noop_fn, SpecialSubr::Apply);
    subr_call_cc = define_proc("call-with-current-continuation", 1, 0, false, noop_fn, SpecialSubr::CallCC);
    define_proc("@call-with-current-continuation", 1, 0, false, noop_fn, SpecialSubr::CallCC);
    define_proc("call-with-values", 2, 0, false, noop_fn, SpecialSubr::CallWithValues);
    define_proc("@call-with-values", 2, 0, false, noop_fn, SpecialSubr::CallWithValues);
    define_proc("apply:nconc2last", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        SCM lst = a[0];
        int64_t n = scm_ilength(lst);
        if (n <= 0) wrong_type_arg("apply:nconc2last", 1, lst, "non-empty proper list");
        if (n == 1) {
            SCM last = car(lst);
            if (scm_ilength(last) < 0) wrong_type_arg("apply:nconc2last", 1, last, "proper list");
            return last;
        }
        HandleScope hs(heap_);
        Handle h_lst = hs.create(lst);
        Handle h_elem = hs.create(car(h_lst.get()));
        Handle h_head = hs.create(cons(h_elem, SCM_EOL_R));
        Handle h_tail = hs.create(h_head.get());
        Handle h_cur = hs.create(cdr(h_lst.get()));
        Handle h_node = hs.create(SCM_BOOL_F);
        while (is_pair(h_cur.get()) && is_pair(cdr(h_cur.get()))) {
            h_elem.set(car(h_cur.get()));
            h_node.set(cons(h_elem, SCM_EOL_R));
            set_cdr(h_tail, h_node);
            h_tail.set(h_node.get());
            h_cur.set(cdr(h_cur.get()));
        }
        Handle h_last = hs.create(car(h_cur.get()));
        if (scm_ilength(h_last.get()) < 0) wrong_type_arg("apply:nconc2last", 1, h_last.get(), "proper list");
        set_cdr(h_tail, h_last);
        return h_head.get();
    });
    subr_dynamic_wind = define_proc("dynamic-wind", 3, 0, false, noop_fn, SpecialSubr::DynamicWind);
    define_proc("catch", 3, 1, false, noop_fn, SpecialSubr::Catch);
    define_proc("lazy-catch", 3, 0, false, noop_fn, SpecialSubr::LazyCatch);
    define_proc("with-throw-handler", 3, 0, false, noop_fn, SpecialSubr::WithThrowHandler);
    define_proc("with-fluid*", 3, 0, false, noop_fn, SpecialSubr::WithFluidStar);
    subr_with_stack_id = make_subr("start-stack", 2, 0, false, noop_fn, SpecialSubr::WithStackId);
    define_proc("with-fluids*", 3, 0, false, noop_fn, SpecialSubr::WithFluidsStar);
    define_proc("with-dynamic-state", 2, 0, false, noop_fn, SpecialSubr::WithDynamicState);
    define_proc("call-with-blocked-asyncs", 1, 0, false, noop_fn, SpecialSubr::CallWithBlockedAsyncs);
    define_proc("call-with-unblocked-asyncs", 1, 0, false, noop_fn, SpecialSubr::CallWithUnblockedAsyncs);
    define_proc("eval", 2, 0, false, noop_fn, SpecialSubr::Eval);
    define_proc("primitive-eval", 1, 0, false, noop_fn, SpecialSubr::PrimitiveEval);
    define_proc("local-eval", 1, 1, false, noop_fn, SpecialSubr::LocalEval);
    define_proc("force", 1, 0, false, noop_fn, SpecialSubr::Force);
    // map, map-in-order, for-each, and-map, or-map are installed as pure
    // call/cc-reentrant Scheme procedures in init_core_ho_scheme_prims().

    // Throw
    define_proc("throw", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_symbol(a[0])) wrong_type_arg("throw", 1, a[0], "symbol");
        SCM rest = nargs > 1 ? a[1] : SCM_EOL;
        throw_scm(a[0], rest);
    });

    // Values
    define_proc("values", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        SCM lst = nargs > 0 ? a[0] : SCM_EOL;
        return make_values(lst);
    });

    // Promises
    define_proc("promise?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_promise(a[0]));
    });

    // Procedures & Procedures with setter
    define_proc("procedure?", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_procedure(a[0]));
    });
    define_proc("closure?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_closure(a[0]));
    });
    define_proc("thunk?", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        SCM p = a[0];
        for (int hop = 0; is_proc_with_setter(p) && hop < 256; ++hop) {
            p = as_obj<ProcWithSetterObj>(p)->getter;
        }
        if (!is_procedure(p)) return SCM_BOOL_F;
        if (is_eval_closure(p)) return SCM_BOOL_F;
        if (is_subr(p)) return SCM::from_bool(as_obj<SubrObj>(p)->req == 0);
        if (is_closure(p)) {
            SCM f = as_obj<ClosureObj>(p)->get_formals();
            return SCM::from_bool(f.is_null() || is_symbol(f));
        }
        return SCM_BOOL_T;
    });
    define_proc("procedure-environment", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_closure(a[0])) {
            auto* cl = as_obj<ClosureObj>(a[0]);
            uint8_t icnt = cl->get_inline_upval_cnt();
            SCM uv_vec = cl->get_upvals_vec();
            if (is_bytecode(cl->bytecode) && (icnt > 0 || is_vector(uv_vec))) {
                auto* bc = as_obj<BytecodeObj>(cl->bytecode);
                size_t uv_len = icnt > 0 ? static_cast<size_t>(icnt) : as_obj<VectorObj>(uv_vec)->elts.size();
                if (!bc->upval_syms.empty() && bc->upval_syms.size() == uv_len) {
                    HandleScope hs(heap_);
                    Handle h_clo = hs.create(a[0]);
                    Handle h_bc = hs.create(cl->bytecode);
                    Handle h_uv_vec = hs.create(uv_vec);
                    Handle env_out = hs.create(cl->get_env());
                    Handle names_h = hs.create(SCM_EOL);
                    Handle names_t = hs.create(SCM_EOL);
                    Handle vals_h = hs.create(SCM_EOL);
                    Handle vals_t = hs.create(SCM_EOL);
                    Handle h_tmp = hs.create(SCM_EOL);
                    Handle h_nc = hs.create(SCM_EOL);
                    Handle h_sym = hs.create(SCM_BOOL_F);
                    Handle h_vc = hs.create(SCM_EOL);
                    bool compact = cl->is_compact();
                    bool has_live_env_frames = !compact && !bc->is_child_closure;
                    size_t n_up = bc->upval_syms.size();
                    for (size_t i = 0; i < n_up; ++i) {
                        bc = as_obj<BytecodeObj>(h_bc.get());
                        cl = as_obj<ClosureObj>(h_clo.get());
                        const SCM* uv_data = icnt > 0 ? cl->inline_upvals_ptr()
                                                      : as_obj<VectorObj>(h_uv_vec.get())->elts.data();
                        UpvalKind k = i < bc->upval_kinds.size() ? bc->upval_kinds[i] : UpvalKind::Val;
                        // Top-level non-compact closures already carry CellCar/CellCdr live in cl->get_env().
                        // CompactClosures and non-compact child closures only carry top-level eval_closure in
                        // get_env() (proto->cached_env), so expose CellCar/CellCdr via live cell frames!
                        if (k == UpvalKind::CellCar || k == UpvalKind::CellCdr) {
                            if (has_live_env_frames) continue;
                            h_tmp.set(uv_data[i]);
                            h_sym.set(bc->upval_syms[i]);
                            h_nc.set((k == UpvalKind::CellCar) ? cons(h_sym, SCM_EOL_R)
                                                               : cons(SCM_BOOL_F_R, h_sym));
                            h_tmp.set(cons(h_nc, h_tmp));
                            env_out.set(cons(h_tmp, env_out));
                            continue;
                        }
                        h_tmp.set(uv_data[i]);
                        // For Box, keep the live BoxObj directly so local-eval/set! and closure share storage!
                        h_sym.set(bc->upval_syms[i]);
                        h_nc.set(cons(h_sym, SCM_EOL_R));
                        h_vc.set(cons(h_tmp, SCM_EOL_R));
                        if (k == UpvalKind::Val) {
                            env_cell_upval_links[h_vc.get()] = {h_clo.get(), static_cast<uint32_t>(i)};
                        }
                        if (names_h.get().is_null()) {
                            names_h.set(h_nc.get()); names_t.set(h_nc.get());
                            vals_h.set(h_vc.get()); vals_t.set(h_vc.get());
                        } else {
                            set_cdr(names_t, h_nc); names_t.set(h_nc.get());
                            set_cdr(vals_t, h_vc); vals_t.set(h_vc.get());
                        }
                    }
                    if (!names_h.get().is_null()) {
                        h_tmp.set(cons(names_h, vals_h));
                        return cons(h_tmp, env_out);
                    }
                    return env_out.get();
                }
            }
            return cl->get_env();
        }
        if (is_procedure(a[0])) return SCM_BOOL_F;
        wrong_type_arg("procedure-environment", 1, a[0], "procedure");
    });
    define_proc("make-procedure-with-setter", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_procedure(a[0])) wrong_type_arg("make-procedure-with-setter", 1, a[0], "procedure");
        if (!is_procedure(a[1])) wrong_type_arg("make-procedure-with-setter", 2, a[1], "procedure");
        return heap_.alloc_scm<ProcWithSetterObj>(a[0], a[1]);
    });
    define_proc("procedure-with-setter?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_proc_with_setter(a[0]));
    });
    define_proc("procedure", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_proc_with_setter(a[0])) return as_obj<ProcWithSetterObj>(a[0])->getter;
        wrong_type_arg("procedure", 1, a[0], "procedure-with-setter");
    });
    subr_setter = define_proc("setter", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_proc_with_setter(a[0])) return as_obj<ProcWithSetterObj>(a[0])->setter;
        if (is_struct(a[0]) && !as_obj<StructObj>(a[0])->is_compact()) {
            auto* so = as_obj<StructObj>(a[0]);
            uint32_t of = obj_class_flags(a[0]);
            if (((of & CLASSF_ENTITY) != 0 || so->is_entity) && so->get_entity_setter().is_true()) {
                return so->get_entity_setter();
            }
            if (auto opv = OperatorVTableView::try_from_instance(a[0])) {
                SCM op_setter = opv->setter();
                if (op_setter.is_true()) {
                    return op_setter;
                }
            }
        }
        // Standard R5RS / Guile immutable primitive setters attached directly to SubrObj
        if (is_subr(a[0]) && as_obj<SubrObj>(a[0])->setter.is_true()) {
            return as_obj<SubrObj>(a[0])->setter;
        }
        wrong_type_arg("setter", 1, a[0], "procedure-with-setter");
    });

    {
        auto bind_prim_setter = [this](const char* gname, const char* sname) {
            SCM gv = lookup(gname);
            SCM sv = lookup(sname);
            if (is_variable(gv) && is_variable(sv)) {
                SCM gval = as_obj<VariableObj>(gv)->value;
                SCM sval = as_obj<VariableObj>(sv)->value;
                if (is_subr(gval) && is_procedure(sval)) {
                    auto* sb = as_obj<SubrObj>(gval);
                    sb->setter.set(heap_, sb, sval);
                }
            }
        };
        bind_prim_setter("car", "set-car!");
        bind_prim_setter("cdr", "set-cdr!");
        bind_prim_setter("vector-ref", "vector-set!");
        bind_prim_setter("string-ref", "string-set!");
        bind_prim_setter("struct-ref", "struct-set!");
        bind_prim_setter("fluid-ref", "fluid-set!");
        bind_prim_setter("variable-ref", "variable-set!");
        bind_prim_setter("hash-ref", "hash-set!");
        bind_prim_setter("hashq-ref", "hashq-set!");
        bind_prim_setter("hashv-ref", "hashv-set!");
        bind_prim_setter("procedure-property", "set-procedure-property!");
        bind_prim_setter("object-property", "set-object-property!");
        bind_prim_setter("source-property", "set-source-property!");
        bind_prim_setter("port-line", "set-port-line!");
        bind_prim_setter("port-column", "set-port-column!");
    }

    // Macros
    define_proc("procedure->syntax", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_procedure(a[0])) wrong_type_arg("procedure->syntax", 1, a[0], "procedure");
        return make_macro(MacroKind::Syntax, RootedScm::from_rooted(a[0]));
    });
    define_proc("procedure->macro", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_procedure(a[0])) wrong_type_arg("procedure->macro", 1, a[0], "procedure");
        return make_macro(MacroKind::Macro, RootedScm::from_rooted(a[0]));
    });
    define_proc("procedure->memoizing-macro", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_procedure(a[0])) wrong_type_arg("procedure->memoizing-macro", 1, a[0], "procedure");
        return make_macro(MacroKind::MemoizingMacro, RootedScm::from_rooted(a[0]));
    });
    define_proc("macro?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_macro(a[0]));
    });
    define_proc("macro-type", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_macro(a[0])) return SCM_BOOL_F;
        switch (as_obj<MacroObj>(a[0])->kind) {
        case MacroKind::Syntax: return make_symbol("syntax");
        case MacroKind::Macro: return make_symbol("macro");
        case MacroKind::MemoizingMacro: return make_symbol("macro!");
        case MacroKind::BuiltinMacro: return make_symbol("builtin-macro!");
        }
        return SCM_BOOL_F;
    });
    define_proc("macro-name", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_macro(a[0])) wrong_type_arg("macro-name", 1, a[0], "macro");
        auto* m = as_obj<MacroObj>(a[0]);
        if (m->name.is_true()) return m->name;
        if (is_procedure(m->transformer)) return procedure_property(m->transformer, sym_name);
        return SCM_BOOL_F;
    });
    define_proc("macro-transformer", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_macro(a[0])) wrong_type_arg("macro-transformer", 1, a[0], "macro");
        return as_obj<MacroObj>(a[0])->transformer;
    });

    // evalext
    define_proc("self-evaluating?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(!is_pair(a[0]) && !is_symbol(a[0]) && !a[0].is_null());
    });
    define_proc("%module?", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_module(a[0]));
    });
    // eval-string is installed as a pure call/cc-reentrant Scheme procedure in
    // init_core_ho_scheme_prims() so dynamic-wind restores module on continuation reentry.

    // Stack & Backtrace primitives
    auto build_stack_for_target = [this](SCM target, const char* subr) -> SCM {
        if (is_stack(target)) return target;
        if (is_continuation(target)) {
            HandleScope hs(heap_);
            Handle h_target = hs.create(target);
            ScmRootVec frames(heap_);
            int limit = 200;
            if (is_subr(subr_call_cc) && limit > 0) {
                auto* fr = heap_.alloc<FrameObj>();
                fr->proc.set(heap_, fr, subr_call_cc);
                fr->is_proc = true;
                frames.push_back(SCM::from_obj(fr));
                --limit;
            }
            append_continuation_chain_frames(*this, h_target.get(), frames, limit);
            return finalize_stack_obj(*this, frames, as_obj<ContinuationObj>(h_target.get())->stack_id);
        }
        if (target == SCM_BOOL_T) {
            return build_stack_from_exec_acts(*this, current_stack_id);
        }
        wrong_type_arg(subr, 1, target, "stack");
    };
    define_proc("make-stack", 1, 0, true, [this, build_stack_for_target](const SCM* a, size_t nargs) -> SCM {
        HandleScope hs(heap_);
        Handle h_orig = hs.create(a[0]);
        Handle h_cuts = hs.create((nargs >= 2) ? a[1] : SCM_EOL);
        Handle h_stk = hs.create(build_stack_for_target(h_orig.get(), "make-stack"));
        size_t n = as_obj<StackObj>(h_stk.get())->frames.size();
        size_t lo = 0, hi = n;
        bool has_cuts = is_pair(h_cuts.get());

        auto frame_matches_proc_or_sym = [this](SCM frame_scm, SCM target) -> bool {
            auto* fr = as_obj<FrameObj>(frame_scm);
            if (!fr->is_proc) return false;
            if (fr->proc == target) return true;
            if (is_symbol(target)) {
                if (is_subr(fr->proc) && as_obj<SubrObj>(fr->proc)->name == as_obj<SymbolObj>(target)->name) return true;
                if (is_closure(fr->proc) && procedure_property(fr->proc, sym_name) == target) return true;
            }
            return false;
        };

        while (is_pair(h_cuts.get()) && lo < hi) {
            SCM inner = car(h_cuts.get());
            h_cuts.set(cdr(h_cuts.get()));
            // Apply inner cut (trim from index lo inward)
            if (is_exact_integer(inner)) {
                if (is_bignum(inner)) {
                    if (as_obj<BignumObj>(inner)->val.is_neg()) out_of_range("make-stack", inner);
                    lo = hi;
                } else {
                    int64_t k = inner.to_fixnum();
                    if (k < 0) out_of_range("make-stack", inner);
                    lo = (static_cast<size_t>(k) >= hi - lo) ? hi : (lo + static_cast<size_t>(k));
                }
            } else if (inner.is_false()) {
                // no-op
            } else if (inner == SCM_BOOL_T) {
                // Guile #t inner cut: drop leading non-source frames if any (without emptying unless all are non-source)
            } else if (is_procedure(inner) || is_symbol(inner)) {
                auto* src_st = as_obj<StackObj>(h_stk.get());
                bool found = false;
                for (size_t i = lo; i < hi; ++i) {
                    if (frame_matches_proc_or_sym(src_st->frames[i], inner)) {
                        lo = i + 1;
                        found = true;
                        break;
                    }
                }
                if (!found) lo = hi;
            }

            if (!is_pair(h_cuts.get()) || lo >= hi) break;
            SCM outer = car(h_cuts.get());
            h_cuts.set(cdr(h_cuts.get()));
            // Apply outer cut (trim from index hi outward)
            if (is_exact_integer(outer)) {
                if (is_bignum(outer)) {
                    if (as_obj<BignumObj>(outer)->val.is_neg()) out_of_range("make-stack", outer);
                    hi = lo;
                } else {
                    int64_t k = outer.to_fixnum();
                    if (k < 0) out_of_range("make-stack", outer);
                    hi = (static_cast<size_t>(k) >= hi - lo) ? lo : (hi - static_cast<size_t>(k));
                }
            } else if (outer.is_false() || outer == SCM_BOOL_T) {
                // no-op
            } else if (is_procedure(outer) || is_symbol(outer)) {
                auto* src_st = as_obj<StackObj>(h_stk.get());
                bool found = false;
                for (size_t i = hi; i > lo; --i) {
                    if (frame_matches_proc_or_sym(src_st->frames[i - 1], outer)) {
                        hi = i - 1;
                        found = true;
                        break;
                    }
                }
                if (!found) hi = lo;
            }
        }

        if (lo >= hi) {
            return SCM_BOOL_F;
        }
        if (!has_cuts || (lo == 0 && hi == n && !is_stack(h_orig.get()))) {
            return h_stk.get();
        }
        // Build fresh narrowed StackObj with cloned FrameObjs so original StackObj is never mutated!
        Handle h_nst = hs.create(SCM::from_obj(heap_.alloc<StackObj>()));
        auto* nst = as_obj<StackObj>(h_nst.get());
        nst->id.set(heap_, nst, as_obj<StackObj>(h_stk.get())->id);
        nst->frames.reserve(hi - lo);
        for (size_t i = lo; i < hi; ++i) {
            auto* nfr = heap_.alloc<FrameObj>();
            auto* src_st = as_obj<StackObj>(h_stk.get());
            auto* ofr = as_obj<FrameObj>(src_st->frames[i]);
            nst = as_obj<StackObj>(h_nst.get());
            nfr->is_proc = ofr->is_proc;
            nfr->proc.set(heap_, nfr, ofr->proc);
            nfr->args.set(heap_, nfr, ofr->args);
            nfr->source.set(heap_, nfr, ofr->source);
            nfr->live_env.set(heap_, nfr, ofr->live_env.get());
            SCM nfr_scm = SCM::from_obj(nfr);
            nst->frames.push_back(heap_, nst, nfr_scm);
        }
        nst = as_obj<StackObj>(h_nst.get());
        for (size_t i = 0; i < nst->frames.size(); ++i) {
            auto* fr = as_obj<FrameObj>(nst->frames[i]);
            fr->prev.set(heap_, fr, (i + 1 < nst->frames.size()) ? nst->frames[i + 1] : SCM_BOOL_F);
            fr->next.set(heap_, fr, (i > 0) ? nst->frames[i - 1] : SCM_BOOL_F);
        }
        return h_nst.get();
    });
    define_proc("stack?", 1, 0, false, [](const SCM* a, size_t) -> SCM { return SCM::from_bool(is_stack(a[0])); });
    define_proc("stack-id", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (is_stack(a[0])) return as_obj<StackObj>(a[0])->id;
        if (is_continuation(a[0])) return as_obj<ContinuationObj>(a[0])->stack_id;
        if (a[0] == SCM_BOOL_T) return current_stack_id;
        wrong_type_arg("stack-id", 1, a[0], "stack");
    });
    define_proc("stack-length", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_stack(a[0])) wrong_type_arg("stack-length", 1, a[0], "stack");
        return make_uinteger(as_obj<StackObj>(a[0])->frames.size());
    });
    define_proc("stack-ref", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_stack(a[0])) wrong_type_arg("stack-ref", 1, a[0], "stack");
        int64_t idx = scm_to_int64(a[1], "stack-ref", 2);
        auto* st = as_obj<StackObj>(a[0]);
        if (idx < 0 || static_cast<size_t>(idx) >= st->frames.size()) out_of_range("stack-ref", a[1]);
        // Guile 1.8 frames are (stack . index) pairs, matching last-stack-frame & resolve_frame_obj.
        return cons(RootedScm::from_rooted(a[0]), imm_fixnum(idx));
    });
    auto resolve_frame_obj = [](SCM x) noexcept -> FrameObj* {
        if (is_frame(x)) return as_obj<FrameObj>(x);
        if (is_pair(x) && is_stack(car(x)) && cdr(x).is_fixnum()) {
            auto* st = as_obj<StackObj>(car(x));
            int64_t idx = cdr(x).to_fixnum();
            if (idx >= 0 && static_cast<size_t>(idx) < st->frames.size() &&
                is_frame(st->frames[static_cast<size_t>(idx)])) {
                return as_obj<FrameObj>(st->frames[static_cast<size_t>(idx)]);
            }
        }
        return nullptr;
    };
    define_proc("frame?", 1, 0, false, [resolve_frame_obj](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(resolve_frame_obj(a[0]) != nullptr);
    });
    define_proc("frame-procedure?", 1, 0, false, [this, resolve_frame_obj](const SCM* a, size_t) -> SCM {
        auto* fr = resolve_frame_obj(a[0]);
        if (!fr) wrong_type_arg("frame-procedure?", 1, a[0], "frame");
        return SCM::from_bool(fr->is_proc);
    });
    define_proc("frame-procedure", 1, 0, false, [this, resolve_frame_obj](const SCM* a, size_t) -> SCM {
        auto* fr = resolve_frame_obj(a[0]);
        if (!fr) wrong_type_arg("frame-procedure", 1, a[0], "frame");
        return fr->proc;
    });
    define_proc("frame-arguments", 1, 0, false, [this, resolve_frame_obj](const SCM* a, size_t) -> SCM {
        auto* fr = resolve_frame_obj(a[0]);
        if (!fr) wrong_type_arg("frame-arguments", 1, a[0], "frame");
        if (is_pair(fr->live_env.get())) {
            return read_live_frame_args(*this, fr->live_env.get());
        }
        return fr->args;
    });
    define_proc("frame-source", 1, 0, false, [this, resolve_frame_obj](const SCM* a, size_t) -> SCM {
        auto* fr = resolve_frame_obj(a[0]);
        if (!fr) wrong_type_arg("frame-source", 1, a[0], "frame");
        return fr->source;
    });
    define_proc("frame-next", 1, 0, false, [this, resolve_frame_obj](const SCM* a, size_t) -> SCM {
        auto* fr = resolve_frame_obj(a[0]);
        if (!fr) wrong_type_arg("frame-next", 1, a[0], "frame");
        if (is_pair(a[0]) && is_stack(car(a[0])) && cdr(a[0]).is_fixnum()) {
            int64_t idx = cdr(a[0]).to_fixnum();
            if (idx <= 0) return SCM_BOOL_F;
            HandleScope hs(heap_);
            Handle h_st = hs.create(car(a[0]));
            return cons(h_st, imm_fixnum(idx - 1));
        }
        return fr->next;
    });
    define_proc("frame-previous", 1, 0, false, [this, resolve_frame_obj](const SCM* a, size_t) -> SCM {
        auto* fr = resolve_frame_obj(a[0]);
        if (!fr) wrong_type_arg("frame-previous", 1, a[0], "frame");
        if (is_pair(a[0]) && is_stack(car(a[0])) && cdr(a[0]).is_fixnum()) {
            int64_t idx = cdr(a[0]).to_fixnum();
            auto* st = as_obj<StackObj>(car(a[0]));
            if (static_cast<size_t>(idx + 1) >= st->frames.size()) return SCM_BOOL_F;
            HandleScope hs(heap_);
            Handle h_st = hs.create(car(a[0]));
            return cons(h_st, imm_fixnum(idx + 1));
        }
        return fr->prev;
    });
    define_proc("frame-real?", 1, 0, false, [this, resolve_frame_obj](const SCM* a, size_t) -> SCM {
        auto* fr = resolve_frame_obj(a[0]);
        if (!fr) wrong_type_arg("frame-real?", 1, a[0], "frame");
        return SCM_BOOL_T;
    });
    define_proc("frame-evaluating-args?", 1, 0, false, [this, resolve_frame_obj](const SCM* a, size_t) -> SCM {
        auto* fr = resolve_frame_obj(a[0]);
        if (!fr) wrong_type_arg("frame-evaluating-args?", 1, a[0], "frame");
        return SCM_BOOL_F;
    });
    define_proc("frame-overflow?", 1, 0, false, [this, resolve_frame_obj](const SCM* a, size_t) -> SCM {
        auto* fr = resolve_frame_obj(a[0]);
        if (!fr) wrong_type_arg("frame-overflow?", 1, a[0], "frame");
        return SCM_BOOL_F;
    });
    define_proc("frame-number", 1, 0, false, [this, resolve_frame_obj](const SCM* a, size_t) -> SCM {
        auto* fr = resolve_frame_obj(a[0]);
        if (!fr) wrong_type_arg("frame-number", 1, a[0], "frame");
        if (is_pair(a[0]) && is_stack(car(a[0])) && cdr(a[0]).is_fixnum()) {
            auto* st = as_obj<StackObj>(car(a[0]));
            int64_t idx = cdr(a[0]).to_fixnum();
            int64_t num = static_cast<int64_t>(st->frames.size()) - idx;
            return make_integer(num > 0 ? num : 0);
        }
        return make_integer(0);
    });
    define_proc("last-stack-frame", 1, 0, false, [this, build_stack_for_target](const SCM* a, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_stk = hs.create(build_stack_for_target(a[0], "last-stack-frame"));
        auto* s = as_obj<StackObj>(h_stk.get());
        if (s->frames.empty()) return SCM_BOOL_F;
        Handle h_ofr = hs.create(s->frames.front());
        Handle h_id = hs.create(s->id);
        auto* nfr = heap_.alloc<FrameObj>();
        Handle h_nfr = hs.create(SCM::from_obj(nfr));
        auto* ofr = as_obj<FrameObj>(h_ofr.get());
        nfr->is_proc = ofr->is_proc;
        nfr->proc.set(heap_, nfr, ofr->proc);
        nfr->args.set(heap_, nfr, ofr->args);
        nfr->source.set(heap_, nfr, ofr->source);
        nfr->live_env.set(heap_, nfr, ofr->live_env.get());
        nfr->prev.set(heap_, nfr, SCM_BOOL_F);
        nfr->next.set(heap_, nfr, SCM_BOOL_F);
        auto* nst = heap_.alloc<StackObj>();
        Handle h_nst = hs.create(SCM::from_obj(nst));
        nst->id.set(heap_, nst, h_id.get());
        nst->frames.push_back(heap_, nst, h_nfr.get());
        // Guile 1.8 frames are (stack . index) pairs, so both (pair? f) and (frame? f) hold!
        return cons(h_nst, imm_fixnum(0));
    });
    define_proc("display-backtrace", 2, 3, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_stack(a[0])) wrong_type_arg("display-backtrace", 1, a[0], "stack");
        if (!is_port(a[1]) || !as_obj<PortObj>(a[1])->is_output || as_obj<PortObj>(a[1])->closed) {
            wrong_type_arg("display-backtrace", 2, a[1], "open output port");
        }
        int64_t first = (nargs >= 3 && !a[2].is_undefined() && a[2].is_true()) ? scm_to_int64(a[2], "display-backtrace", 3) : 0;
        bool has_depth = (nargs >= 4 && !a[3].is_undefined() && a[3].is_true());
        int64_t depth = has_depth ? scm_to_int64(a[3], "display-backtrace", 4) : 0;
        display_backtrace_impl(a[0], a[1], first, has_depth, depth);
        return SCM_UNSPECIFIED;
    });
    define_proc("display-error", 6, 0, false, [](const SCM* a, size_t) -> SCM {
        display_error_impl(a[0], a[1], a[2], a[3], a[4], a[5]);
        return SCM_UNSPECIFIED;
    });
    define_proc("display-application", 1, 2, false, [this](const SCM* a, size_t nargs) -> SCM {
        SCM port = (nargs >= 2 && !a[1].is_undefined()) ? a[1] : current_output_port();
        if (!is_port(port) || !as_obj<PortObj>(port)->is_output || as_obj<PortObj>(port)->closed) {
            wrong_type_arg("display-application", 2, port, "open output port");
        }
        write_to_port(a[0], port, false);
        return SCM_UNSPECIFIED;
    });
    // start-stack syntax: (start-stack id exp) => (%with-stack-id id (lambda () exp))
    {
        HandleScope hs_m(heap_);
        Handle h_fn = hs_m.create(make_subr("start-stack", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
            SCM form = a[0];
            if (!is_pair(form) || !is_pair(cdr(form)) || !is_pair(cdr(cdr(form))) || !cdr(cdr(cdr(form))).is_null()) {
                error(sym_syntax_error, "start-stack", "Bad start-stack form: ~S", list1(RootedScm::from_rooted(a[0])));
            }
            HandleScope hs(heap_);
            Handle h_id_expr = hs.create(car(cdr(form)));
            Handle h_body = hs.create(cdr(cdr(form)));
            Handle h_params_body = hs.create(cons(SCM_EOL_R, h_body));
            Handle h_thunk = hs.create(cons(RootedScm::from_rooted(builtin_lambda_macro), h_params_body));
            return list3(RootedScm::from_rooted(subr_with_stack_id), h_id_expr, h_thunk);
        }));
        Handle h_nm = hs_m.create(make_symbol("start-stack"));
        define("start-stack", make_macro(MacroKind::MemoizingMacro, h_fn, h_nm));
    }

    // @bind dynamic scoping syntax: (@bind ((var val) ...) body ...)
    {
        HandleScope hs_m(heap_);
        Handle h_fn = hs_m.create(make_subr("@bind", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
            SCM form = a[0];
            if (!is_pair(form) || !is_pair(cdr(form)) || !is_pair(cdr(cdr(form)))) {
                error(sym_syntax_error, "@bind", "Missing expression");
            }
            HandleScope hs(heap_);
            Handle h_bindings = hs.create(car(cdr(form)));
            Handle h_body = hs.create(cdr(cdr(form)));
            if (scm_ilength(h_bindings.get()) < 0) {
                error(sym_syntax_error, "@bind", "Bad binding: ~S", list1(h_bindings));
            }
            ScmRootVec vars(heap_), vals(heap_), tmps(heap_), olds(heap_);
            Handle h_cur = hs.create(h_bindings.get());
            while (is_pair(h_cur.get())) {
                SCM b = car(h_cur.get());
                if (!is_pair(b) || !is_symbol(car(b)) || !is_pair(cdr(b)) || !cdr(cdr(b)).is_null()) {
                    Handle h_b = hs.create(b);
                    error(sym_syntax_error, "@bind", "Bad binding: ~S", list1(h_b));
                }
                SCM v = car(b);
                for (SCM prev : vars) {
                    if (prev == v) {
                        Handle h_v = hs.create(v);
                        error(sym_syntax_error, "@bind", "Duplicate binding: ~S", list1(h_v));
                    }
                }
                vars.push_back(v);
                vals.push_back(car(cdr(b)));
                tmps.push_back(make_uninterned_symbol("bind-tmp"));
                olds.push_back(make_uninterned_symbol("bind-old"));
                h_cur.set(cdr(h_cur.get()));
            }
            // Build (let ((tmp val) ...) (dynamic-wind swap (lambda () body ...) swap))
            Handle h_let_binds = hs.create(SCM_EOL);
            Handle h_entry = hs.create(SCM_BOOL_F);
            for (size_t i = vars.size(); i > 0; --i) {
                h_entry.set(list2(tmps.rooted(i - 1), vals.rooted(i - 1)));
                h_let_binds.set(cons(h_entry, h_let_binds));
            }
            Handle h_swap_binds = hs.create(SCM_EOL);
            Handle h_swap_body = hs.create(SCM_EOL);
            for (size_t i = vars.size(); i > 0; --i) {
                h_entry.set(list2(olds.rooted(i - 1), vars.rooted(i - 1)));
                h_swap_binds.set(cons(h_entry, h_swap_binds));
                h_entry.set(list3(RootedScm::from_rooted(builtin_set_x_macro), tmps.rooted(i - 1), olds.rooted(i - 1)));
                h_swap_body.set(cons(h_entry, h_swap_body));
                h_entry.set(list3(RootedScm::from_rooted(builtin_set_x_macro), vars.rooted(i - 1), tmps.rooted(i - 1)));
                h_swap_body.set(cons(h_entry, h_swap_body));
            }
            Handle h_swap_let = hs.create(SCM_BOOL_F);
            if (!vars.empty()) {
                h_entry.set(cons(h_swap_binds, h_swap_body));
                h_swap_let.set(cons(RootedScm::from_rooted(builtin_let_macro), h_entry));
            }
            Handle h_swap_thunk = hs.create(list3(RootedScm::from_rooted(builtin_lambda_macro), SCM_EOL_R, h_swap_let));
            h_entry.set(cons(SCM_EOL_R, h_body));
            Handle h_body_thunk = hs.create(cons(RootedScm::from_rooted(builtin_lambda_macro), h_entry));
            Handle h_dw_call = hs.create(list4(RootedScm::from_rooted(subr_dynamic_wind), h_swap_thunk, h_body_thunk, h_swap_thunk));
            return list3(RootedScm::from_rooted(builtin_let_macro), h_let_binds, h_dw_call);
        }));
        Handle h_nm = hs_m.create(make_symbol("@bind"));
        define("@bind", make_macro(MacroKind::MemoizingMacro, h_fn, h_nm));
    }
}

} // namespace guile
