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

#if defined(__aarch64__) && defined(__APPLE__)

namespace guile {
namespace jit {

JitCodePool& jit_pool() {
    static JitCodePool pool;
    return pool;
}

JitDepState& jit_deps() {
    static JitDepState st;
    return st;
}

void patch_fast_entry_to_redispatch(uint32_t* fast_entry) noexcept {
    if (!fast_entry || jit_deps().forked_child) return;
    void* target = jit_pool().redispatch_target_for(fast_entry);
    if (!target) target = jit_tramps().redispatch;
    if (!target) return;
    intptr_t byte_delta = reinterpret_cast<intptr_t>(target) - reinterpret_cast<intptr_t>(fast_entry);
    intptr_t word_delta = byte_delta >> 2;
    if (word_delta < -(1 << 25) || word_delta >= (1 << 25)) return;
    uint32_t b_insn = 0x14000000u | (static_cast<uint32_t>(word_delta) & 0x03FFFFFFu);
    {
        JitWriteGuard wg;
        *fast_entry = b_insn;
    }
    sys_icache_invalidate(fast_entry, 4);
}

void invalidate_cluster(JitCluster* c) noexcept {
    if (!c || c->zombie) return;
    auto& ds = jit_deps();
    c->valid = 0;
    c->zombie = true;
    c->marked = true; // Stay alive through any in-progress GC; reclaimed on the next full mark-sweep cycle

    auto ait = std::find(ds.active_clusters.begin(), ds.active_clusters.end(), c);
    if (ait != ds.active_clusters.end()) {
        *ait = ds.active_clusters.back();
        ds.active_clusters.pop_back();
    }
    try {
        ds.zombie_clusters.push_back(c);
        ds.has_zombies = true;
    } catch (...) {
        // Pre-reserved by ClusterInstaller; fallback keeps c alive safely without std::terminate.
    }

    // Bidirectional cleanup from all guarded variables
    auto gvars = std::move(c->guarded_vars);
    c->guarded_vars.clear();
    for (VariableObj* vo : gvars) {
        auto it = ds.var_deps.find(vo);
        if (it != ds.var_deps.end()) {
            auto& vec = it->second;
            vec.erase(std::remove(vec.begin(), vec.end(), c), vec.end());
            if (vec.empty()) {
                ds.var_deps.erase(it);
                clear_var_flag(vo, VarFlag::JitGuard);
            }
        }
    }

    // Bidirectional cleanup from all guarded symbols
    auto gsyms = std::move(c->guarded_syms);
    c->guarded_syms.clear();
    for (SymbolObj* so : gsyms) {
        auto it = ds.sym_deps.find(so);
        if (it != ds.sym_deps.end()) {
            auto& vec = it->second;
            vec.erase(std::remove(vec.begin(), vec.end(), c), vec.end());
            if (vec.empty()) ds.sym_deps.erase(it);
        }
    }

    // Detach from ext_callees so freed callee cannot reference us, while keeping pinned_callees
    // intact so jit_gc_mark_cluster_roots pins callee code as long as this zombie stays on-stack!
    auto callees = std::move(c->ext_callees);
    c->ext_callees.clear();
    for (JitCluster* ce : callees) {
        auto& callers = ce->ext_callers;
        callers.erase(std::remove(callers.begin(), callers.end(), c), callers.end());
    }
    c->pinned_callees = std::move(callees);

    // Patch every member's fast_entry nop -> `b redispatch` and detach BytecodeObj pointers.
    // Keep m.bc intact on the zombie cluster (cleared in jit_forget_bytecode if bc is swept)
    // so on-stack zombie backtraces and jit_gc_mark_cluster_roots stay accurate!
    for (auto& m : c->members) {
        patch_fast_entry_to_redispatch(m.fast_entry);
        if (m.bc && m.bc->jit_cluster == c) {
            m.bc->jit_code = nullptr;
            m.bc->jit_code_int = nullptr;
            m.bc->jit_cluster = nullptr;
            m.bc->jit_epoch = 0;
        }
    }

    // Cascade-invalidate any clusters calling us directly via ExternalJit (zero dangling code/valid ptrs!)
    auto callers = std::move(c->ext_callers);
    c->ext_callers.clear();
    for (JitCluster* caller : callers) {
        invalidate_cluster(caller);
    }
}

namespace {
// Zero-allocation rollback for a cluster that was never published into active_clusters
// (so 0 live frames or CompactClosures can reference it; safe to free directly under OOM).
void rollback_unpublished_cluster(JitCluster* c) noexcept {
    if (!c) return;
    auto& ds = jit_deps();
    for (VariableObj* vo : c->guarded_vars) {
        auto it = ds.var_deps.find(vo);
        if (it != ds.var_deps.end()) {
            auto& vec = it->second;
            vec.erase(std::remove(vec.begin(), vec.end(), c), vec.end());
            if (vec.empty()) {
                ds.var_deps.erase(it);
                clear_var_flag(vo, VarFlag::JitGuard);
            }
        }
    }
    for (SymbolObj* so : c->guarded_syms) {
        auto it = ds.sym_deps.find(so);
        if (it != ds.sym_deps.end()) {
            auto& vec = it->second;
            vec.erase(std::remove(vec.begin(), vec.end(), c), vec.end());
            if (vec.empty()) ds.sym_deps.erase(it);
        }
    }
    for (JitCluster* ce : c->ext_callees) {
        auto& callers = ce->ext_callers;
        callers.erase(std::remove(callers.begin(), callers.end(), c), callers.end());
    }
    for (auto& m : c->members) {
        if (m.bc && m.bc->jit_cluster == c) {
            m.bc->jit_code = nullptr;
            m.bc->jit_code_int = nullptr;
            m.bc->jit_cluster = nullptr;
            m.bc->jit_epoch = 0;
        }
    }
    jit_pool().free_code(c->code, c->bytes);
    delete c;
}
} // namespace

bool ClusterInstaller::install(VM& v,
                               std::unique_ptr<JitCluster> cluster_owner,
                               const Arm64Asm& code_buf,
                               std::vector<ClusterMember>& members,
                               bool cluster_has_side_effect,
                               bool cluster_has_tail_indirect,
                               bool cluster_can_bailout,
                               bool cluster_has_non_tail_call) noexcept {
    // Phase 1: Allocate executable memory (grow slab / GC zombies if needed).
    // If allocation fails, zero global state has been mutated!
    size_t aligned_bytes = 0;
    void* mem = jit_pool().emit_code(code_buf.code.data(), code_buf.code.size(), aligned_bytes);
    if (!mem) {
        // Pin every SCM pointer owned by the not-yet-published cluster_owner and members
        // across Major GC so nothing embedded in the generated ARM64 code can be swept!
        ScmRootVec gc_pin(v.heap());
        try {
            for (SCM r : cluster_owner->inline_roots) gc_pin.push_back(r);
            for (const auto& dp : cluster_owner->deopt_points) {
                if (dp.bc) gc_pin.push_back(SCM::from_obj(dp.bc));
            }
            for (const auto& m : members) {
                if (m.bc) gc_pin.push_back(SCM::from_obj(m.bc));
                if (m.owner_var) gc_pin.push_back(SCM::from_obj(m.owner_var));
                if (m.root_cl.is_heap()) gc_pin.push_back(m.root_cl);
                for (BytecodeObj* hbc : m.upval_hint_bc) {
                    if (hbc) gc_pin.push_back(SCM::from_obj(hbc));
                }
                for (VariableObj* vo : m.info.guarded_vars) {
                    if (vo) gc_pin.push_back(SCM::from_obj(vo));
                }
                for (const auto& ci : m.info.call_at) {
                    if (ci.target_bc) gc_pin.push_back(SCM::from_obj(ci.target_bc));
                    if (ci.target_subr) gc_pin.push_back(SCM::from_obj(ci.target_subr));
                    if (ci.guard_var) gc_pin.push_back(SCM::from_obj(ci.guard_var));
                }
            }
        } catch (...) {
            return false;
        }
        uint64_t pre_jit_ep = v.jit_epoch;
        uint64_t pre_mod_ep = v.module_epoch;
        uint64_t pre_sym_ep = v.fast_sym_epoch;
        {
            OldAllocScope old_scope(v.heap());
            v.heap().collect();
        }
        // If Major GC pruned a weak module obarray or ran a SMOB finalizer that mutated
        // epochs/flags/bindings, the pre-GC generated machine code may be stale — abort cleanly!
        if (v.jit_epoch != pre_jit_ep || v.module_epoch != pre_mod_ep || v.fast_sym_epoch != pre_sym_ep ||
            !v.jit_enabled || !v.fast_arith_ok || !v.fast_core_ok) {
            return false;
        }
        for (const auto& m : members) {
            if (!jit_bc_fast_ops_valid(v, m.bc)) return false;
        }
        mem = jit_pool().emit_code(code_buf.code.data(), code_buf.code.size(), aligned_bytes);
        if (!mem) {
            mem = jit_pool().emit_code_grow(code_buf.code.data(), code_buf.code.size(), aligned_bytes);
            if (!mem) return false;
        }
    }

    // Re-check VM JIT invariants unconditionally before Phase 2A/2B publish.
    if (!v.jit_enabled || !v.fast_arith_ok || !v.fast_core_ok) {
        jit_pool().free_code(mem, aligned_bytes);
        return false;
    }
    for (const auto& m : members) {
        if (!jit_bc_fast_ops_valid(v, m.bc)) {
            jit_pool().free_code(mem, aligned_bytes);
            return false;
        }
    }

    // Phase 2A: Detach and invalidate every replaced cluster FIRST (before wiring the
    // new cluster into var_deps / ext_callers so cascade invalidation can never touch us!).
    static uint64_t s_next_cluster_id = 1;
    auto* base_words = static_cast<uint32_t*>(mem);
    auto* cluster = cluster_owner.get();
    cluster->id = s_next_cluster_id++;
    cluster->code = static_cast<uint8_t*>(mem);
    cluster->bytes = aligned_bytes;
    for (auto& crs : cluster->call_ret_sites) {
        crs.ret_addr = reinterpret_cast<uintptr_t>(base_words + crs.ret_word_off);
    }
    std::sort(cluster->call_ret_sites.begin(), cluster->call_ret_sites.end(),
              [](const JitCluster::CallRetSite& a, const JitCluster::CallRetSite& b) {
                  return a.ret_addr < b.ret_addr;
              });

    auto& ds = jit_deps();
    for (auto& m : members) {
        if (m.bc->jit_cluster) {
            invalidate_cluster(m.bc->jit_cluster);
        }
    }

    // Phase 2B: Atomically publish dependency graph, member pointers, and active cluster entry.
    // Keep cluster_owner alive until ownership transfers to ds.active_clusters (or zombie_clusters
    // via invalidate_cluster) so std::bad_alloc never leaks cluster/code or calls std::terminate.
    try {
        // Pre-reserve zombie_clusters capacity so future invalidate_cluster() never allocates under OOM.
        ds.zombie_clusters.reserve(ds.zombie_clusters.size() + ds.active_clusters.size() + 2);
        auto pin_inline_root = [&](SCM r) {
            if (r.is_heap()) cluster->inline_roots.push_back(r);
        };
        for (auto& m : members) {
            for (SCM gsym : m.bc->global_syms) {
                if (!is_symbol(gsym)) continue;
                auto* so = as_obj<SymbolObj>(gsym);
                if (std::find(cluster->guarded_syms.begin(), cluster->guarded_syms.end(), so) == cluster->guarded_syms.end()) {
                    cluster->guarded_syms.push_back(so);
                    ds.sym_deps[so].push_back(cluster);
                }
            }
            for (size_t gi = 0; gi < m.bc->globals.size(); ++gi) {
                if (is_variable(m.bc->globals[gi])) pin_inline_root(m.bc->globals[gi]);
            }
            for (VariableObj* vo : m.info.guarded_vars) {
                if (!vo) continue;
                pin_inline_root(SCM::from_obj(vo));
                if (std::find(cluster->guarded_vars.begin(), cluster->guarded_vars.end(), vo) == cluster->guarded_vars.end()) {
                    cluster->guarded_vars.push_back(vo);
                    ds.var_deps[vo].push_back(cluster);
                    set_var_flag(vo, VarFlag::JitGuard);
                }
            }
            for (const auto& ci : m.info.call_at) {
                if (ci.target_subr) pin_inline_root(SCM::from_obj(ci.target_subr));
                if (ci.guard_var) pin_inline_root(SCM::from_obj(ci.guard_var));
                if (ci.kind == CallKind::ExternalJit && ci.target_bc) {
                    JitCluster* ce = ci.target_bc->jit_cluster;
                    if (!ce || ce->zombie) {
                        // Defense-in-depth: an ExternalJit target was invalidated during Phase 2A;
                        // roll back cleanly without leaving a dangling code pointer!
                        rollback_unpublished_cluster(cluster_owner.release());
                        return false;
                    }
                    if (ce != cluster &&
                        std::find(cluster->ext_callees.begin(), cluster->ext_callees.end(), ce) == cluster->ext_callees.end()) {
                        cluster->ext_callees.push_back(ce);
                        ce->ext_callers.push_back(cluster);
                    }
                }
            }

            if (m.owner_var) {
                pin_inline_root(SCM::from_obj(m.owner_var));
                if (std::find(cluster->guarded_vars.begin(), cluster->guarded_vars.end(), m.owner_var) == cluster->guarded_vars.end()) {
                    cluster->guarded_vars.push_back(m.owner_var);
                    ds.var_deps[m.owner_var].push_back(cluster);
                    set_var_flag(m.owner_var, VarFlag::JitGuard);
                }
            }
            uint32_t* fast_ptr = base_words + m.fast_word_off;
            uintptr_t m_lo = reinterpret_cast<uintptr_t>(base_words + m.start_word_off);
            uintptr_t m_hi = reinterpret_cast<uintptr_t>(base_words + m.end_word_off);
            if (m.root_cl.is_true()) {
                cluster->inline_roots.push_back(m.root_cl);
            }
            cluster->members.push_back({m.bc, fast_ptr, m_lo, m_hi, m.owner_var, m.root_cl});
            m.bc->jit_code = base_words + m.ext_word_off;
            m.bc->jit_code_int = fast_ptr;
            m.bc->jit_cluster = cluster;
            m.bc->jit_epoch = v.jit_epoch;
            m.bc->jit_has_side_effect = cluster_has_side_effect || cluster_has_tail_indirect;
            m.bc->jit_may_gc = m.info.has_nursery_alloc || cluster_has_side_effect || cluster_has_tail_indirect;
            m.bc->jit_can_bailout = cluster_can_bailout;
            m.bc->jit_has_non_tail_call = cluster_has_non_tail_call;
            if (m.mark_has_loop) m.bc->has_loop = true;
            m.bc->ever_in_jit = true;
        }
        ds.active_clusters.push_back(cluster);
        (void)cluster_owner.release();
        return true;
    } catch (...) {
        rollback_unpublished_cluster(cluster_owner.release());
        return false;
    }
}

} // namespace jit

using namespace jit;

bool jit_bc_is_valid(const BytecodeObj* bc) noexcept {
    return bc && bc->jit_code && bc->jit_cluster && bc->jit_cluster->valid != 0;
}

void jit_invalidate_var(VariableObj* var) noexcept {
    if (!var) return;
    auto& ds = jit_deps();
    auto it = ds.var_deps.find(var);
    if (it == ds.var_deps.end()) {
        clear_var_flag(var, VarFlag::JitGuard);
        return;
    }
    auto list = std::move(it->second);
    ds.var_deps.erase(it);
    clear_var_flag(var, VarFlag::JitGuard);
    for (JitCluster* c : list) {
        invalidate_cluster(c);
    }
}

void jit_invalidate_sym(SymbolObj* sym) noexcept {
    if (!sym) return;
    auto& ds = jit_deps();
    auto it = ds.sym_deps.find(sym);
    if (it == ds.sym_deps.end()) return;
    auto list = std::move(it->second);
    ds.sym_deps.erase(it);
    for (JitCluster* c : list) {
        invalidate_cluster(c);
    }
}

void jit_invalidate_all() noexcept {
    auto& ds = jit_deps();
    // Zero-allocation drain loop (no copy of active_clusters vector in noexcept context).
    while (!ds.active_clusters.empty()) {
        size_t before = ds.active_clusters.size();
        invalidate_cluster(ds.active_clusters.back());
        if (ds.active_clusters.size() == before) {
            ds.active_clusters.pop_back();
        }
    }
}

void jit_forget_variable(VariableObj* var) noexcept {
    if (!var) return;
    auto& ds = jit_deps();
    auto it = ds.var_deps.find(var);
    if (it == ds.var_deps.end()) return;
    auto list = std::move(it->second);
    ds.var_deps.erase(it);
    for (JitCluster* c : list) {
        c->guarded_vars.erase(std::remove(c->guarded_vars.begin(), c->guarded_vars.end(), var),
                              c->guarded_vars.end());
        for (auto& m : c->members) {
            if (m.owner_var == var) m.owner_var = nullptr;
        }
        if (!c->zombie) invalidate_cluster(c);
    }
}

void jit_forget_symbol(SymbolObj* sym) noexcept {
    if (!sym) return;
    auto& ds = jit_deps();
    auto it = ds.sym_deps.find(sym);
    if (it == ds.sym_deps.end()) return;
    auto list = std::move(it->second);
    ds.sym_deps.erase(it);
    for (JitCluster* c : list) {
        c->guarded_syms.erase(std::remove(c->guarded_syms.begin(), c->guarded_syms.end(), sym),
                              c->guarded_syms.end());
    }
}

void jit_code_pool_bounds(uintptr_t& lo, uintptr_t& hi) noexcept {
    auto& p = jit_pool();
    if (p.slabs.empty()) { lo = hi = 0; return; }
    uintptr_t min_lo = UINTPTR_MAX;
    uintptr_t max_hi = 0;
    for (const auto& s : p.slabs) {
        uintptr_t slo = reinterpret_cast<uintptr_t>(s.base);
        uintptr_t shi = slo + s.size;
        if (slo < min_lo) min_lo = slo;
        if (shi > max_hi) max_hi = shi;
    }
    lo = min_lo;
    hi = max_hi;
}

void jit_gc_begin_major() noexcept {
    auto& ds = jit_deps();
    for (JitCluster* c : ds.active_clusters) c->marked = false;
    for (JitCluster* c : ds.zombie_clusters) c->marked = false;
}

void jit_gc_mark_cluster(JitCluster* c) noexcept {
    if (c) c->marked = true;
}

void jit_gc_mark_code_addr(uintptr_t addr) noexcept {
    auto& ds = jit_deps();
    for (JitCluster* c : ds.active_clusters) {
        if (c->marked) continue;
        uintptr_t lo = reinterpret_cast<uintptr_t>(c->code);
        if (addr >= lo && addr < lo + c->bytes) {
            c->marked = true;
            return;
        }
    }
    if (!ds.has_zombies) return;
    for (JitCluster* c : ds.zombie_clusters) {
        if (c->marked) continue;
        uintptr_t lo = reinterpret_cast<uintptr_t>(c->code);
        if (addr >= lo && addr < lo + c->bytes) {
            c->marked = true;
            return;
        }
    }
}

void jit_gc_mark_cluster_roots(const std::function<void(SCM)>& mark_cb) noexcept {
    auto& ds = jit_deps();
    // Zero-allocation transitive fixed-point over ext_callees + pinned_callees so an on-stack
    // zombie caller keeps any ExternalJit callee cluster's executable code & roots alive!
    bool changed = true;
    auto propagate = [&](JitCluster* c) noexcept {
        if (!c || !c->marked) return;
        for (JitCluster* ce : c->ext_callees) {
            if (ce && !ce->marked) { ce->marked = true; changed = true; }
        }
        for (JitCluster* ce : c->pinned_callees) {
            if (ce && !ce->marked) { ce->marked = true; changed = true; }
        }
    };
    while (changed) {
        changed = false;
        for (JitCluster* c : ds.active_clusters) propagate(c);
        if (ds.has_zombies) {
            for (JitCluster* c : ds.zombie_clusters) propagate(c);
        }
    }
    auto mark_cluster = [&](JitCluster* c) noexcept {
        if (!c || !c->marked) return;
        for (const auto& dp : c->deopt_points) {
            if (dp.bc) mark_cb(SCM::from_obj(dp.bc));
        }
        for (const auto& m : c->members) {
            if (m.bc) mark_cb(SCM::from_obj(m.bc));
        }
        for (SCM r : c->inline_roots) {
            mark_cb(r);
        }
    };
    for (JitCluster* c : ds.active_clusters) mark_cluster(c);
    if (ds.has_zombies) {
        for (JitCluster* c : ds.zombie_clusters) mark_cluster(c);
    }
}

bool jit_gc_is_zombie_code_addr(uintptr_t addr) noexcept {
    auto& ds = jit_deps();
    if (!ds.has_zombies) return false;
    for (JitCluster* c : ds.zombie_clusters) {
        uintptr_t lo = reinterpret_cast<uintptr_t>(c->code);
        if (addr >= lo && addr < lo + c->bytes) return true;
    }
    return false;
}

void jit_gc_sweep_zombies() noexcept {
    auto& ds = jit_deps();
    if (ds.zombie_clusters.empty()) {
        ds.has_zombies = false;
        return;
    }
    auto& pool = jit_pool();
    // Zero-allocation in-place compaction on zombie_clusters.
    size_t write_idx = 0;
    for (size_t i = 0; i < ds.zombie_clusters.size(); ++i) {
        JitCluster* c = ds.zombie_clusters[i];
        if (c->marked) {
            ds.zombie_clusters[write_idx++] = c;
        } else {
            if (!ds.forked_child) {
                pool.free_code(c->code, c->bytes);
            }
            delete c;
        }
    }
    ds.zombie_clusters.resize(write_idx);
    ds.has_zombies = !ds.zombie_clusters.empty();
}

void jit_reset_state() noexcept {
    auto& ds = jit_deps();
    for (auto& kv : ds.var_deps) {
        if (kv.first) clear_var_flag(kv.first, VarFlag::JitGuard);
    }
    for (JitCluster* c : ds.active_clusters) {
        for (auto& m : c->members) {
            if (m.bc && m.bc->jit_cluster == c) {
                m.bc->jit_code = nullptr;
                m.bc->jit_code_int = nullptr;
                m.bc->jit_cluster = nullptr;
                m.bc->jit_epoch = 0;
            }
        }
        delete c;
    }
    for (JitCluster* c : ds.zombie_clusters) delete c;
    ds.active_clusters.clear();
    ds.zombie_clusters.clear();
    ds.var_deps.clear();
    ds.sym_deps.clear();
    ds.has_zombies = false;
    ds.forked_child = false;
    jit_pool().reset();
    auto& t = jit_tramps();
    t.gc_refill = nullptr;
    t.resolve = nullptr;
    t.slow_op = nullptr;
    t.redispatch = nullptr;
    t.deopt = nullptr;
    t.ret_only = nullptr;
}

void jit_reset_after_fork() noexcept {
    // On Apple Silicon macOS, MAP_JIT mappings are not safely writable/patchable across fork():
    // writing to an inherited MAP_JIT page triggers kernel SIGKILL. Detach all JIT metadata in
    // plain heap RAM, disable JIT in the forked child, and retain clusters as zombies (rather
    // than deleting them immediately) so any JIT frame still live on the call stack across fork
    // never dereferences a freed JitCluster!
    auto& v = vm();
    v.jit_enabled = false;
    auto& ds = jit_deps();
    ds.forked_child = true;
    for (auto& kv : ds.var_deps) {
        if (kv.first) clear_var_flag(kv.first, VarFlag::JitGuard);
    }
    for (JitCluster* c : ds.active_clusters) {
        c->valid = 0;
        c->zombie = true;
        c->marked = true;
        c->guarded_vars.clear();
        c->guarded_syms.clear();
        c->pinned_callees = std::move(c->ext_callees);
        c->ext_callees.clear();
        c->ext_callers.clear();
        for (auto& m : c->members) {
            if (m.bc && m.bc->jit_cluster == c) {
                m.bc->jit_code = nullptr;
                m.bc->jit_code_int = nullptr;
                m.bc->jit_cluster = nullptr;
                m.bc->jit_epoch = 0;
            }
        }
        try { ds.zombie_clusters.push_back(c); } catch (...) {}
    }
    ds.active_clusters.clear();
    ds.var_deps.clear();
    ds.sym_deps.clear();
    ds.has_zombies = !ds.zombie_clusters.empty();
    v.heap().invalidate_jit_closures();
}

void jit_invalidate_bytecode(BytecodeObj* bc) noexcept {
    if (!bc) return;
    if (JitCluster* c = bc->jit_cluster) {
        invalidate_cluster(c);
    }
    bc->jit_cluster = nullptr;
    bc->jit_code = nullptr;
    bc->jit_code_int = nullptr;
    bc->jit_epoch = 0;
}

void jit_forget_bytecode(BytecodeObj* bc) noexcept {
    if (!bc || !bc->ever_in_jit) return;
    auto& ds = jit_deps();
    if (JitCluster* c = bc->jit_cluster) {
        for (auto& m : c->members) {
            if (m.bc == bc) m.bc = nullptr;
        }
        for (auto& dp : c->deopt_points) {
            if (dp.bc == bc) dp.bc = nullptr;
        }
        bc->jit_cluster = nullptr;
        bc->jit_code = nullptr;
        bc->jit_code_int = nullptr;
        if (!c->zombie) {
            // Check if all BytecodeObj members of this active cluster are dead -> move to zombie for reclamation
            bool any_live = false;
            for (const auto& m : c->members) {
                if (m.bc != nullptr) { any_live = true; break; }
            }
            if (!any_live) invalidate_cluster(c);
        }
    }
    if (ds.has_zombies) {
        for (JitCluster* c : ds.zombie_clusters) {
            for (auto& m : c->members) {
                if (m.bc == bc) m.bc = nullptr;
            }
            for (auto& dp : c->deopt_points) {
                if (dp.bc == bc) dp.bc = nullptr;
            }
        }
    }
}

} // namespace guile

#else

namespace guile {
bool jit_bc_is_valid(const BytecodeObj*) noexcept { return false; }
void jit_invalidate_var(VariableObj*) noexcept {}
void jit_invalidate_sym(SymbolObj*) noexcept {}
void jit_invalidate_all() noexcept {}
void jit_forget_variable(VariableObj*) noexcept {}
void jit_forget_symbol(SymbolObj*) noexcept {}
void jit_gc_begin_major() noexcept {}
void jit_gc_mark_cluster(JitCluster*) noexcept {}
void jit_gc_mark_code_addr(uintptr_t) noexcept {}
void jit_gc_mark_cluster_roots(const std::function<void(SCM)>&) noexcept {}
bool jit_gc_is_zombie_code_addr(uintptr_t) noexcept { return false; }
void jit_gc_sweep_zombies() noexcept {}
void jit_code_pool_bounds(uintptr_t& lo, uintptr_t& hi) noexcept { lo = hi = 0; }
bool jit_try_compile(ClosureObj*, BytecodeObj* bc, bool) {
    bc->mark_jit_declined();
    return false;
}
uint64_t jit_invoke(ClosureObj*, BytecodeObj*, const SCM*, size_t) {
    return JIT_BAILOUT;
}
void jit_reset_state() noexcept {}
void jit_reset_after_fork() noexcept {}
void jit_forget_bytecode(BytecodeObj*) noexcept {}
void jit_invalidate_bytecode(BytecodeObj*) noexcept {}
} // namespace guile

#endif
