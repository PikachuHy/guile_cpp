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

// Internal GC helpers shared across gc.cpp, gc_alloc.cpp, and gc_minor.cpp.

#include "guile_cpp/vm.hpp"
#include <csetjmp>
#include <chrono>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <sys/mman.h>
#include <unordered_map>
#include <unordered_set>

namespace guile {

#if defined(__clang__) || defined(__GNUC__)
__attribute__((no_sanitize("address")))
#endif
static inline uintptr_t read_stack_word_nosan(const uintptr_t* p) noexcept {
    return *p;
}

static inline bool is_bump_skip(const uint8_t* p) noexcept {
    return (*reinterpret_cast<const uint64_t*>(p) & 1ULL) != 0;
}
static inline size_t bump_skip_size(const uint8_t* p) noexcept {
    return static_cast<size_t>(*reinterpret_cast<const uint64_t*>(p) >> 1);
}
static inline void write_bump_skip(uint8_t* p, size_t nbytes) noexcept {
    *reinterpret_cast<uint64_t*>(p) = (static_cast<uint64_t>(nbytes) << 1) | 1ULL;
}
static inline size_t bump_obj_size(const Obj* o) noexcept {
    if (o->tag == ObjTag::Pair) return sizeof(PairObj);
    if (o->tag == ObjTag::Real) return sizeof(RealObj);
    if (o->tag == ObjTag::Box) return sizeof(BoxObj);
    if (o->tag == ObjTag::Struct) {
        return static_cast<const StructObj*>(o)->compact_alloc_size();
    }
    if (o->tag == ObjTag::Closure && (o->flags & OBJ_FLAG_COMPACT_CLOSURE)) {
        return static_cast<const ClosureObj*>(o)->compact_alloc_size();
    }
    return 8;
}

struct InGcGuard {
    bool& flag;
    explicit InGcGuard(bool& f) noexcept : flag(f) { flag = true; }
    ~InGcGuard() noexcept { flag = false; }
    InGcGuard(const InGcGuard&) = delete;
    InGcGuard& operator=(const InGcGuard&) = delete;
};


static inline const uintptr_t* current_hw_sp() noexcept {
#if defined(__aarch64__)
    uintptr_t sp_val = 0;
    asm volatile("mov %0, sp" : "=r"(sp_val));
    return reinterpret_cast<const uintptr_t*>(sp_val);
#elif defined(__x86_64__)
    uintptr_t sp_val = 0;
    asm volatile("mov %%rsp, %0" : "=r"(sp_val));
    return reinterpret_cast<const uintptr_t*>(sp_val);
#else
    return reinterpret_cast<const uintptr_t*>(__builtin_frame_address(0));
#endif
}


// ============================================================================
// Single Source of Truth: Object Reference Layout Table (for_each_ref)
// Shared by Major GC marking, Minor GC remembered-set scanning, and Heap Verifier.
// ============================================================================

enum class RefVisitMode {
    MajorStrong,   // Strong refs only (weak containers/guardians handled separately)
    MinorScan,     // All SCM fields including weak/guardian containers (minor GC does not clear weak refs)
    VerifyAll,     // Same as MinorScan for verifying OLD->YOUNG write barriers
};

template <RefVisitMode Mode, typename F>
static inline void for_each_ref(const Heap& heap, Obj* obj, F&& visit) noexcept {
    switch (obj->tag) {
    case ObjTag::Pair: {
        auto* p = static_cast<PairObj*>(obj);
        visit(p->car);
        visit(p->cdr);
        break;
    }
    case ObjTag::Symbol: {
        auto* s = static_cast<SymbolObj*>(obj);
        visit(s->fref);
        visit(s->pref);
        visit(s->keyword);
        break;
    }
    case ObjTag::Keyword: {
        visit(static_cast<KeywordObj*>(obj)->symbol);
        break;
    }
    case ObjTag::String:
    case ObjTag::Bignum:
    case ObjTag::Real:
    case ObjTag::Complex:
    case ObjTag::RandomState:
    case ObjTag::Regexp:
    case ObjTag::Dir:
    case ObjTag::UniformVector:
    case ObjTag::BitVector:
    case ObjTag::CharSet:
    case ObjTag::CondVar:
    case ObjTag::DynamicLib:
        break;
    case ObjTag::Vector: {
        auto* v = static_cast<VectorObj*>(obj);
        for (SCM e : v->elts) visit(e);
        break;
    }
    case ObjTag::WeakVector: {
        if constexpr (Mode != RefVisitMode::MajorStrong) {
            auto* wv = static_cast<WeakVectorObj*>(obj);
            for (SCM e : wv->elts) visit(e);
        }
        break;
    }
    case ObjTag::Fraction: {
        auto* f = static_cast<FractionObj*>(obj);
        visit(f->num);
        visit(f->den);
        break;
    }
    case ObjTag::Subr: {
        auto* s = static_cast<SubrObj*>(obj);
        visit(s->generic);
        visit(s->props);
        visit(s->setter);
        break;
    }
    case ObjTag::Closure: {
        auto* c = static_cast<ClosureObj*>(obj);
        if (c->is_compact()) {
            visit(c->bytecode);
            uint8_t nuv = c->compact_upval_cnt();
            const SCM* uvp = c->inline_upvals_ptr();
            for (uint8_t i = 0; i < nuv; ++i) visit(uvp[i]);
            break;
        }
        visit(c->full_formals());
        visit(c->full_body());
        visit(c->full_source_body());
        visit(c->full_env());
        visit(c->full_props());
        visit(c->bytecode);
        visit(c->full_upvals());
        for (uint8_t i = 0; i < c->full_inline_upval_cnt(); ++i) visit(c->inline_upvals_ptr()[i]);
        break;
    }
    case ObjTag::Box: {
        visit(static_cast<BoxObj*>(obj)->val);
        break;
    }
    case ObjTag::Bytecode: {
        auto* bc = static_cast<BytecodeObj*>(obj);
        if constexpr (Mode == RefVisitMode::MajorStrong) {
            if (bc->jit_cluster) jit_gc_mark_cluster(bc->jit_cluster);
        }
        visit(bc->eval_closure);
        visit(bc->cached_env);
        visit(bc->source_formals);
        visit(bc->source_body);
        visit(bc->root_bc);
        for (SCM v : bc->consts) visit(v);
        for (SCM v : bc->globals) visit(v);
        for (SCM v : bc->global_syms) visit(v);
        for (SCM v : bc->upval_syms) visit(v);
        for (SCM v : bc->upval_known_bc) visit(v);
        break;
    }
    case ObjTag::Macro: {
        auto* m = static_cast<MacroObj*>(obj);
        visit(m->transformer);
        visit(m->name);
        break;
    }
    case ObjTag::Variable: {
        visit(static_cast<VariableObj*>(obj)->value);
        break;
    }
    case ObjTag::Port: {
        auto* p = static_cast<PortObj*>(obj);
        visit(p->soft_vec);
        visit(p->filename_scm);
        break;
    }
    case ObjTag::Fluid: {
        visit(static_cast<FluidObj*>(obj)->default_val);
        break;
    }
    case ObjTag::DynamicState: {
        auto* ds = static_cast<DynamicStateObj*>(obj);
        for (SCM v : ds->values) visit(v);
        break;
    }
    case ObjTag::HashTable: {
        auto* ht = static_cast<HashTableObj*>(obj);
        if constexpr (Mode == RefVisitMode::MajorStrong) {
            if (ht->weak == WeakKind::None) {
                for (SCM b : ht->buckets) visit(b);
            }
        } else {
            for (SCM b : ht->buckets) visit(b);
        }
        break;
    }
    case ObjTag::Struct: {
        auto* st = static_cast<StructObj*>(obj);
        visit(st->vtable);
        if (!st->is_compact()) {
            visit(st->full_entity_proc());
            visit(st->full_entity_setter());
            visit(st->full_gf_cache_tag());
            visit(st->full_gf_cache_cls0());
            visit(st->full_gf_cache_cls1());
            visit(st->full_gf_cache_clo());
        }
        if (is_struct(st->vtable)) {
            auto* vt = as_obj<StructObj>(st->vtable);
            if (!vt->slots.empty()) {
                SCM layout = SCM(vt->slots[VTABLE_INDEX_LAYOUT]);
                if (is_symbol(layout)) {
                    const std::string& desc = as_obj<SymbolObj>(layout)->name;
                    for (size_t i = 0; i < st->slots.size(); ++i) {
                        auto sd = decode_struct_slot(st, desc, i);
                        if (sd && !sd->is_tail_len && (sd->type == 'p' || sd->type == 's')) {
                            visit(SCM(st->slots[i]));
                        }
                    }
                }
            }
        }
        break;
    }
    case ObjTag::Continuation: {
        auto* k = static_cast<ContinuationObj*>(obj);
        visit(k->dynwind_chain);
        visit(k->stack_id);
        visit(k->outer_k);
        visit(k->outer_val);
        visit(k->outer_post_dw);
        visit(k->owner_thread.get());
        const SCM* sp = k->snap_stack_data();
        size_t sn = k->snap_stack_size();
        for (size_t i = 0; i < sn; ++i) visit(sp[i]);
        const VmFrameSnap* fp = k->snap_frames_data();
        size_t fn = k->snap_frames_size();
        for (size_t i = 0; i < fn; ++i) {
            visit(fp[i].closure);
            visit(fp[i].bytecode);
        }
        break;
    }
    case ObjTag::DynWind: {
        auto* dw = static_cast<DynWindObj*>(obj);
        visit(dw->a);
        visit(dw->b);
        visit(dw->c);
        visit(dw->d);
        visit(dw->parent);
        break;
    }
    case ObjTag::Promise: {
        auto* pr = static_cast<PromiseObj*>(obj);
        visit(pr->expr_or_val);
        visit(pr->env);
        break;
    }
    case ObjTag::Values: {
        visit(static_cast<ValuesObj*>(obj)->values);
        break;
    }
    case ObjTag::Hook: {
        visit(static_cast<HookObj*>(obj)->procs);
        break;
    }
    case ObjTag::Guardian: {
        auto* g = static_cast<GuardianObj*>(obj);
        if constexpr (Mode != RefVisitMode::MajorStrong) {
            for (SCM l : g->live) visit(l);
        }
        for (SCM z : g->zombies()) visit(z);
        break;
    }
    case ObjTag::Arbiter: {
        visit(static_cast<ArbiterObj*>(obj)->name);
        break;
    }
    case ObjTag::Array: {
        visit(static_cast<ArrayObj*>(obj)->base_vec);
        break;
    }
    case ObjTag::ProcWithSetter: {
        auto* ps = static_cast<ProcWithSetterObj*>(obj);
        visit(ps->getter);
        visit(ps->setter);
        break;
    }
    case ObjTag::EvalClosure: {
        visit(static_cast<EvalClosureObj*>(obj)->module);
        break;
    }
    case ObjTag::Smob: {
        auto* sm = static_cast<SmobObj*>(obj);
        if (sm->fin_queued || sm->finalized || sm->children_swept) break;
        if (auto* info = heap.owner_vm().smob_info_opt(sm->smob_type); info && info->mark) {
            try {
                std::function<void(SCM)> cb = [&](SCM s) { visit(s); };
                info->mark(SCM::from_obj(sm), cb);
            } catch (...) {
                // Never propagate exceptions out of GC marking
            }
        }
        break;
    }
    case ObjTag::Stack: {
        auto* st = static_cast<StackObj*>(obj);
        visit(st->id);
        for (SCM f : st->frames) visit(f);
        break;
    }
    case ObjTag::Frame: {
        auto* fr = static_cast<FrameObj*>(obj);
        visit(fr->proc);
        visit(fr->args);
        visit(fr->source);
        visit(fr->next);
        visit(fr->prev);
        visit(fr->live_env.get());
        break;
    }
    case ObjTag::Environment: {
        auto* en = static_cast<EnvironmentObj*>(obj);
        visit(en->table);
        visit(en->local);
        visit(en->imported);
        visit(en->child_obs_1);
        visit(en->child_obs_2);
        for (SCM o : en->strong_observers) visit(o);
        if constexpr (Mode != RefVisitMode::MajorStrong) {
            for (SCM o : en->weak_observers) visit(o);
        }
        break;
    }
    case ObjTag::Observer: {
        auto* obs = static_cast<ObserverObj*>(obj);
        visit(obs->env);
        visit(obs->proc);
        break;
    }
    case ObjTag::Mutex: {
        visit(static_cast<MutexObj*>(obj)->owner);
        break;
    }
    case ObjTag::Thread: {
        visit(static_cast<ThreadObj*>(obj)->result);
        break;
    }
    case ObjTag::Async: {
        visit(static_cast<AsyncObj*>(obj)->thunk);
        break;
    }
    }
}

} // namespace guile
