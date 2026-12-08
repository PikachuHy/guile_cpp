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

#include "gc_internal.hpp"

namespace guile {

VM& Heap::owner_vm() const noexcept {
    return owner_vm_ ? *owner_vm_ : vm();
}

namespace {

static inline size_t obj_total_bytes(const Obj* obj, uint32_t epoch) noexcept {
    switch (obj->tag) {
    case ObjTag::Pair: return sizeof(PairObj);
    case ObjTag::Real: return sizeof(RealObj);
    case ObjTag::Box:  return sizeof(BoxObj);
    case ObjTag::Closure: {
        auto* c = static_cast<const ClosureObj*>(obj);
        return c->is_compact() ? c->compact_alloc_size() : sizeof(ClosureObj);
    }
    case ObjTag::String: {
        auto* s = static_cast<const StringObj*>(obj);
        return sizeof(StringObj) + s->gc_account_buf_bytes(epoch);
    }
    case ObjTag::Bignum: {
        auto* b = static_cast<const BignumObj*>(obj);
        size_t ext = (b->val.size() > BigInt::INLINE_CAP) ? (b->val.size() * sizeof(uint64_t)) : 0;
        return sizeof(BignumObj) + ext;
    }
    case ObjTag::Vector:
        return sizeof(VectorObj) + static_cast<const VectorObj*>(obj)->elts.capacity() * sizeof(SCM);
    case ObjTag::WeakVector:
        return sizeof(WeakVectorObj) + static_cast<const WeakVectorObj*>(obj)->elts.capacity() * sizeof(SCM);
    case ObjTag::UniformVector:
        return sizeof(UniformVectorObj) + static_cast<const UniformVectorObj*>(obj)->bytes.capacity();
    case ObjTag::BitVector:
        return sizeof(BitVectorObj) + static_cast<const BitVectorObj*>(obj)->words.capacity() * sizeof(uint64_t);
    case ObjTag::HashTable:
        return sizeof(HashTableObj) + static_cast<const HashTableObj*>(obj)->buckets.capacity() * sizeof(SCM);
    case ObjTag::Bytecode: {
        auto* bc = static_cast<const BytecodeObj*>(obj);
        return sizeof(BytecodeObj) + bc->code.capacity() * sizeof(uint32_t) +
               bc->global_epochs.capacity() * sizeof(uint64_t) +
               bc->upval_descs.capacity() * sizeof(UpvalDesc) +
               bc->upval_kinds.capacity() * sizeof(UpvalKind) +
               (bc->consts.capacity() + bc->globals.capacity() + bc->global_syms.capacity() +
                bc->upval_syms.capacity() + bc->upval_known_bc.capacity()) * sizeof(SCM);
    }
    case ObjTag::Variable: return sizeof(VariableObj);
    case ObjTag::Symbol: return sizeof(SymbolObj) + static_cast<const SymbolObj*>(obj)->name.capacity();
    case ObjTag::Port: {
        auto* p = static_cast<const PortObj*>(obj);
        return sizeof(PortObj) + p->str_buf.capacity() + p->read_buf.capacity() +
               p->write_buf.capacity() + p->unread_buf.capacity() +
               p->filename.capacity() + p->mode_str.capacity();
    }
    case ObjTag::Struct: {
        auto* s = static_cast<const StructObj*>(obj);
        if (s->is_compact()) return s->compact_alloc_size();
        return sizeof(StructObj) + s->slots.overflow_bytes();
    }
    case ObjTag::Continuation: {
        auto* k = static_cast<const ContinuationObj*>(obj);
        return sizeof(ContinuationObj) + k->snap_capacity_bytes();
    }
    case ObjTag::DynamicState:
        return sizeof(DynamicStateObj) + static_cast<const DynamicStateObj*>(obj)->values.capacity() * sizeof(SCM);
    case ObjTag::Guardian: {
        auto* g = static_cast<const GuardianObj*>(obj);
        return sizeof(GuardianObj) + g->live.capacity() * sizeof(SCM) + g->zombies().size() * sizeof(SCM);
    }
    case ObjTag::Stack:
        return sizeof(StackObj) + static_cast<const StackObj*>(obj)->frames.capacity() * sizeof(SCM);
    case ObjTag::Environment: {
        auto* en = static_cast<const EnvironmentObj*>(obj);
        return sizeof(EnvironmentObj) + (en->strong_observers.capacity() + en->weak_observers.capacity()) * sizeof(SCM);
    }
    case ObjTag::Array:
        return sizeof(ArrayObj) + static_cast<const ArrayObj*>(obj)->dims.capacity() * sizeof(ArrayDim);
    case ObjTag::Subr:
        return sizeof(SubrObj) + static_cast<const SubrObj*>(obj)->name.capacity();
    case ObjTag::Regexp:
        return sizeof(RegexpObj) + static_cast<const RegexpObj*>(obj)->pattern.capacity();
    default: return 64;
    }
}

__attribute__((noinline))
static size_t obj_total_bytes_cold(const Obj* obj, uint32_t epoch) noexcept {
    return obj_total_bytes(obj, epoch);
}

__attribute__((always_inline))
static inline void mark_obj_only(Obj* obj, size_t& live_bytes, uint32_t epoch) noexcept {
    if (!obj || obj->gc_mark) return;
    obj->gc_mark = 1;
    if (obj->tag == ObjTag::Pair) [[likely]] {
        ++BumpBlock::from_ptr(obj)->live_objs;
        live_bytes += sizeof(PairObj);
        return;
    }
    if (obj->flags & OBJ_FLAG_BUMP) {
        ++BumpBlock::from_ptr(obj)->live_objs;
        if (obj->tag == ObjTag::Struct) {
            live_bytes += static_cast<const StructObj*>(obj)->compact_alloc_size();
            return;
        }
        if (obj->tag == ObjTag::Closure) {
            live_bytes += static_cast<const ClosureObj*>(obj)->compact_alloc_size();
            return;
        }
        if (obj->tag == ObjTag::Real) {
            live_bytes += sizeof(RealObj);
            return;
        }
        if (obj->tag == ObjTag::Box) {
            live_bytes += sizeof(BoxObj);
            return;
        }
    }
    live_bytes += obj_total_bytes_cold(obj, epoch);
}

} // namespace


void Heap::mark_scm(SCM x, std::vector<Obj*>& worklist) noexcept {
    if (!x.is_heap()) return;
    Obj* obj = x.to_obj();
    if (!obj || obj->gc_mark) return;
    mark_obj_only(obj, live_bytes_, mark_epoch_);
    try {
        worklist.push_back(obj);
    } catch (...) {
        mark_overflow_ = true;
    }
}

void Heap::trace_obj(Obj* obj, std::vector<Obj*>& worklist) noexcept {
    for_each_ref<RefVisitMode::MajorStrong>(*this, obj, [&](SCM s) { mark_scm(s, worklist); });
}

void Heap::drain_worklist(std::vector<Obj*>& worklist) noexcept {
    while (true) {
        while (!worklist.empty()) {
            Obj* obj = worklist.back();
            worklist.pop_back();
            // Fast inline cdr-chaining for PairObj (~85% of live heap objects): zero worklist push/pop on spine!
            while (obj->tag == ObjTag::Pair) {
                auto* p = static_cast<PairObj*>(obj);
                SCM a = p->car;
                SCM d = p->cdr;
                if (a.is_heap()) {
                    Obj* ao = a.to_obj();
                    if (ao && !ao->gc_mark) {
                        mark_obj_only(ao, live_bytes_, mark_epoch_);
                        try {
                            worklist.push_back(ao);
                        } catch (...) {
                            mark_overflow_ = true;
                        }
                    }
                }
                if (!d.is_heap()) goto next_item;
                Obj* dobj = d.to_obj();
                if (!dobj || dobj->gc_mark) goto next_item;
                mark_obj_only(dobj, live_bytes_, mark_epoch_);
                obj = dobj;
            }
            trace_obj(obj, worklist);
        next_item:;
        }
        if (!mark_overflow_) break;
        // Classic Boehm/JVM mark-stack overflow rescan: zero-alloc sweep over all marked heap objects!
        mark_overflow_ = false;
        auto rescan_bump = [&](BumpBlock* blist) noexcept {
            for (BumpBlock* b = blist; b; b = b->next) {
                uint8_t* p = b->data_start();
                uint8_t* end = b->cursor;
                while (p < end) {
                    if (is_bump_skip(p)) {
                        size_t ssz = bump_skip_size(p);
                        if (ssz == 0) break;
                        p += ssz;
                    } else {
                        auto* o = reinterpret_cast<Obj*>(p);
                        if (o->gc_mark) trace_obj(o, worklist);
                        p += bump_obj_size(o);
                    }
                }
            }
        };
        rescan_bump(young_blocks_);
        rescan_bump(old_blocks_);
        rescan_bump(recyclable_blocks_);
        auto rescan_obj = [&](Obj* o) noexcept {
            if (o->gc_mark) trace_obj(o, worklist);
        };
        closure_pool_.for_each_live(rescan_obj);
        var_pool_.for_each_live(rescan_obj);
        frac_pool_.for_each_live(rescan_obj);
        bignum_pool_.for_each_live(rescan_obj);
        eval_closure_pool_.for_each_live(rescan_obj);
        dynwind_pool_.for_each_live(rescan_obj);
        continuation_pool_.for_each_live(rescan_obj);
        string_pool_.for_each_live(rescan_obj);
        symbol_pool_.for_each_live(rescan_obj);
        struct_pool_.for_each_live(rescan_obj);
        vector_pool_.for_each_live(rescan_obj);
        hashtable_pool_.for_each_live(rescan_obj);
        for (Obj* cur = head_; cur; cur = cur->gc_next) {
            if (cur->gc_mark) trace_obj(cur, worklist);
        }
    }
}

static bool is_alive(SCM x) noexcept {
    if (!x.is_heap()) return true;
    return x.to_obj()->gc_mark != 0;
}

void Heap::process_guardians(std::vector<Obj*>& worklist) noexcept {
    // Unified fixed-point over weak_containers_ (ephemerons) AND guardians_.
    // Must iterate together until quiescence:
    // - A guardian resurrecting a key (or weak table) must mark its weak-table value & spine (no UAF).
    // - A live guardian resurrecting another unmarked guardian must process the resurrected
    //   guardian's live list so its dead entries become marked zombies (guardian-guarding-guardian).
    if (!weak_containers_.empty() || !guardians_.empty()) {
        bool outer_changed = true;
        auto process_weak_buckets = [&](std::vector<SCM>& buckets, WeakKind wk, bool& changed) {
            if (wk == WeakKind::KeyAlist) {
                for (SCM b : buckets) {
                    SCM p = b;
                    SCM slow = b;
                    bool step_slow = false;
                    while (is_pair(p)) {
                        SCM entry = car(p);
                        if (is_pair(entry) && is_alive(car(entry)) && !is_alive(cdr(entry))) {
                            mark_scm(cdr(entry), worklist);
                            changed = true;
                        }
                        p = cdr(p);
                        if (step_slow) {
                            slow = cdr(slow);
                            if (p == slow) break;
                        }
                        step_slow = !step_slow;
                    }
                }
            } else if (wk == WeakKind::ValueAlist) {
                for (SCM b : buckets) {
                    SCM p = b;
                    SCM slow = b;
                    bool step_slow = false;
                    while (is_pair(p)) {
                        SCM entry = car(p);
                        if (is_pair(entry) && is_alive(cdr(entry)) && !is_alive(car(entry))) {
                            mark_scm(car(entry), worklist);
                            changed = true;
                        }
                        p = cdr(p);
                        if (step_slow) {
                            slow = cdr(slow);
                            if (p == slow) break;
                        }
                        step_slow = !step_slow;
                    }
                }
            }
        };
        auto mark_surviving_weak_buckets = [&](std::vector<SCM>& buckets, WeakKind wk, bool& changed) {
            for (SCM b : buckets) {
                SCM p = b;
                SCM slow = b;
                bool step_slow = false;
                while (is_pair(p)) {
                    auto* node = as_obj<PairObj>(p);
                    SCM entry = node->car;
                    if (is_pair(entry)) {
                        bool ka = is_alive(car(entry));
                        bool va = is_alive(cdr(entry));
                        bool keep = true;
                        if (wk == WeakKind::KeyAlist && !ka) keep = false;
                        else if (wk == WeakKind::ValueAlist && !va) keep = false;
                        else if (wk == WeakKind::DoublyWeakAlist && (!ka || !va)) keep = false;
                        if (keep) {
                            if (!node->gc_mark) { mark_obj_only(node, live_bytes_, mark_epoch_); changed = true; }
                            auto* ep = as_obj<PairObj>(entry);
                            if (!ep->gc_mark) { mark_obj_only(ep, live_bytes_, mark_epoch_); changed = true; }
                        }
                    } else {
                        if (!node->gc_mark) { mark_obj_only(node, live_bytes_, mark_epoch_); changed = true; }
                        if (!is_alive(entry)) { mark_scm(entry, worklist); changed = true; }
                    }
                    p = node->cdr;
                    if (step_slow) {
                        slow = cdr(slow);
                        if (p == slow) { p = SCM_EOL; break; }
                    }
                    step_slow = !step_slow;
                }
                // Preserve non-pair slot values and improper-list tails!
                if (!p.is_null() && !is_alive(p)) {
                    mark_scm(p, worklist);
                    changed = true;
                }
            }
        };

        auto mark_src_pos_filenames = [&](bool& changed) {
            auto& spm = owner_vm().src_pos_map;
            if (spm.empty()) return;
            bool local = false;
            for (const auto& kv : spm) {
                if (kv.first->gc_mark && kv.second.filename.is_heap()) {
                    Obj* fo = kv.second.filename.to_obj();
                    if (fo && !fo->gc_mark) {
                        mark_scm(kv.second.filename, worklist);
                        local = true;
                    }
                }
            }
            if (local) {
                changed = true;
                drain_worklist(worklist);
            }
        };

        while (outer_changed) {
            outer_changed = false;
            mark_src_pos_filenames(outer_changed);
            // 1. Ephemeron fixed-point over marked weak containers
            if (!weak_containers_.empty()) {
                bool eph_changed = true;
                while (eph_changed) {
                    eph_changed = false;
                    for (Obj* cur : weak_containers_) {
                        if (!cur->gc_mark) continue;
                        if (cur->tag == ObjTag::HashTable) {
                            auto* ht = static_cast<HashTableObj*>(cur);
                            process_weak_buckets(ht->buckets.gc_raw_vec(), ht->weak, eph_changed);
                        } else if (cur->tag == ObjTag::WeakVector) {
                            auto* wv = static_cast<WeakVectorObj*>(cur);
                            if (wv->kind != WeakKind::Vector) process_weak_buckets(wv->elts.gc_raw_vec(), wv->kind, eph_changed);
                        }
                    }
                    if (eph_changed) {
                        outer_changed = true;
                        drain_worklist(worklist);
                    }
                }
                // Mark surviving weak bucket spines & entry pairs before checking guardians
                bool spine_changed = false;
                for (Obj* cur : weak_containers_) {
                    if (!cur->gc_mark) continue;
                    if (cur->tag == ObjTag::HashTable) {
                        auto* ht = static_cast<HashTableObj*>(cur);
                        if (ht->weak != WeakKind::None) mark_surviving_weak_buckets(ht->buckets.gc_raw_vec(), ht->weak, spine_changed);
                    } else if (cur->tag == ObjTag::WeakVector) {
                        auto* wv = static_cast<WeakVectorObj*>(cur);
                        if (wv->kind != WeakKind::Vector) mark_surviving_weak_buckets(wv->elts.gc_raw_vec(), wv->kind, spine_changed);
                    }
                }
                if (spine_changed) {
                    outer_changed = true;
                    if (!worklist.empty() || mark_overflow_) drain_worklist(worklist);
                }
            }

            // 2. Process all currently live guardians
            if (!guardians_.empty()) {
                // 2a. Greedy guardians first: zero-allocation in-place compaction on g->live!
                bool greedy_changed = false;
                bool has_non_greedy = false;
                for (GuardianObj* g : guardians_) {
                    if (!g->gc_mark || g->destroyed) continue;
                    if (!g->greedy) {
                        if (!g->live.empty()) has_non_greedy = true;
                        continue;
                    }
                    auto& raw_live = g->live.gc_raw_vec();
                    size_t write_idx = 0;
                    for (size_t i = 0; i < raw_live.size(); ++i) {
                        SCM item = raw_live[i];
                        if (!is_alive(item)) {
                            try {
                                g->push_zombie(item);
                            } catch (...) {
                                // OOM pushing zombie: keep item in g->live; phase 2 marks all unmarked items.
                                raw_live[write_idx++] = item;
                            }
                            greedy_changed = true;
                        } else {
                            raw_live[write_idx++] = item;
                        }
                    }
                    g->live.shrink_to(write_idx);
                }
                if (greedy_changed) {
                    // Two-phase wave marking: mark newly zombified items AFTER all guardians in this
                    // wave observed pre-wave liveness (fixes multi-registration / multi-guardian same-wave!).
                    for (GuardianObj* g : guardians_) {
                        if (!g->gc_mark || g->destroyed || !g->greedy) continue;
                        for (SCM z : g->zombies()) {
                            if (!is_alive(z)) mark_scm(z, worklist);
                        }
                        for (SCM item : g->live.gc_raw_vec()) {
                            if (!is_alive(item)) mark_scm(item, worklist);
                        }
                    }
                    outer_changed = true;
                    if (!worklist.empty() || mark_overflow_) drain_worklist(worklist);
                }

                // 2b. Non-greedy guardians: do not collect an unmarked item Y if it is
                //     transitively reachable (via strong refs) from another DISTINCT unmarked
                //     object X != Y in any live non-greedy guardian's live list.
                //     Track up to 2 distinct root sources per visited node (O(V+E) total) so a
                //     self-referential object (e.g., a recursive closure via its module) never
                //     shields itself!
                if (has_non_greedy) {
                    try {
                        std::unordered_set<Obj*> root_set;
                        std::vector<Obj*> roots;
                        for (GuardianObj* g : guardians_) {
                            if (!g->gc_mark || g->destroyed || g->greedy) continue;
                            for (SCM item : g->live) {
                                if (!is_alive(item) && item.is_heap()) {
                                    Obj* o = item.to_obj();
                                    if (o && root_set.insert(o).second) {
                                        roots.push_back(o);
                                    }
                                }
                            }
                        }
                        // Build ephemeron adjacency from live weak KeyAlist/ValueAlist tables so
                        // non-greedy shielding respects ephemeron reachability (e.g. object-properties).
                        std::unordered_map<Obj*, std::vector<Obj*>> eph_edges;
                        if (roots.size() > 1) {
                            auto add_eph_buckets = [&](const std::vector<SCM>& bkts, WeakKind kind) {
                                if (kind != WeakKind::KeyAlist && kind != WeakKind::ValueAlist) return;
                                for (SCM bucket : bkts) {
                                    SCM p = bucket, slow = bucket;
                                    bool step = false;
                                    while (is_pair(p)) {
                                        SCM entry = car(p);
                                        if (is_pair(entry)) {
                                            SCM k = car(entry), val = cdr(entry);
                                            if (kind == WeakKind::KeyAlist && k.is_heap() && val.is_heap() &&
                                                !is_alive(k) && !is_alive(val)) {
                                                eph_edges[k.to_obj()].push_back(val.to_obj());
                                            } else if (kind == WeakKind::ValueAlist && val.is_heap() && k.is_heap() &&
                                                       !is_alive(val) && !is_alive(k)) {
                                                eph_edges[val.to_obj()].push_back(k.to_obj());
                                            }
                                        }
                                        p = cdr(p);
                                        if (step) slow = cdr(slow);
                                        step = !step;
                                        if (p == slow) break;
                                    }
                                }
                            };
                            for (Obj* wc : weak_containers_) {
                                if (!wc->gc_mark) continue;
                                if (wc->tag == ObjTag::HashTable) {
                                    auto* ht = static_cast<HashTableObj*>(wc);
                                    add_eph_buckets(ht->buckets.gc_raw_vec(), ht->weak);
                                } else if (wc->tag == ObjTag::WeakVector) {
                                    auto* wv = static_cast<WeakVectorObj*>(wc);
                                    add_eph_buckets(wv->elts.gc_raw_vec(), wv->kind);
                                }
                            }
                        }
                        // Map node -> first root that reached it, or nullptr if reached by 2+ distinct roots.
                        std::unordered_map<Obj*, Obj*> reached_by;
                        if (roots.size() > 1) {
                            std::vector<std::pair<Obj*, Obj*>> bfs;
                            auto push_child = [&](Obj* co, Obj* src) {
                                if (!co || co->gc_mark) return;
                                auto it = reached_by.find(co);
                                if (it == reached_by.end()) {
                                    reached_by.emplace(co, src);
                                    bfs.emplace_back(co, src);
                                } else if (it->second != nullptr && it->second != src) {
                                    it->second = nullptr; // reached by >= 2 distinct roots
                                    bfs.emplace_back(co, nullptr);
                                }
                            };
                            auto visit_node = [&](Obj* node, Obj* src) {
                                for_each_ref<RefVisitMode::MajorStrong>(*this, node, [&](SCM child) {
                                    if (child.is_heap()) push_child(child.to_obj(), src);
                                });
                                auto eit = eph_edges.find(node);
                                if (eit != eph_edges.end()) {
                                    for (Obj* co : eit->second) push_child(co, src);
                                }
                            };
                            for (Obj* r : roots) visit_node(r, r);
                            while (!bfs.empty()) {
                                auto [cur, src] = bfs.back();
                                bfs.pop_back();
                                visit_node(cur, src);
                            }
                        }
                        auto is_shielded = [&](Obj* o) noexcept -> bool {
                            auto it = reached_by.find(o);
                            return it != reached_by.end() && it->second != o;
                        };
                        bool ng_changed = false;
                        bool ng_oom = false;
                        for (GuardianObj* g : guardians_) {
                            if (!g->gc_mark || g->destroyed || g->greedy) continue;
                            auto& raw_live = g->live.gc_raw_vec();
                            size_t write_idx = 0;
                            for (size_t i = 0; i < raw_live.size(); ++i) {
                                SCM item = raw_live[i];
                                if (!is_alive(item) &&
                                    (!item.is_heap() || !is_shielded(item.to_obj()))) {
                                    try {
                                        g->push_zombie(item);
                                    } catch (...) {
                                        raw_live[write_idx++] = item;
                                        ng_oom = true;
                                    }
                                    ng_changed = true;
                                } else {
                                    raw_live[write_idx++] = item;
                                }
                            }
                            g->live.shrink_to(write_idx);
                        }
                        if (ng_changed) {
                            for (GuardianObj* g : guardians_) {
                                if (!g->gc_mark || g->destroyed || g->greedy) continue;
                                for (SCM z : g->zombies()) {
                                    if (!is_alive(z)) mark_scm(z, worklist);
                                }
                                if (ng_oom) {
                                    for (SCM item : g->live.gc_raw_vec()) {
                                        if (!is_alive(item) && (!item.is_heap() || !is_shielded(item.to_obj()))) {
                                            mark_scm(item, worklist);
                                        }
                                    }
                                }
                            }
                            outer_changed = true;
                            if (!worklist.empty() || mark_overflow_) drain_worklist(worklist);
                        } else if (!roots.empty()) {
                            // All remaining unmarked non-greedy guarded items shield one another in
                            // closed reference cycle(s) (or are dominated by a cycle). Build the root
                            // reachability graph and pick a cycle-breaker strictly from a source SCC
                            // (in-degree 0 from other unmarked roots) so dominated leaves are never
                            // zombified ahead of the cycle that references them!
                            Obj* breaker = roots.front();
                            if (roots.size() > 1) {
                                const size_t nr = roots.size();
                                std::unordered_map<Obj*, size_t> root_idx;
                                root_idx.reserve(nr * 2);
                                for (size_t i = 0; i < nr; ++i) root_idx.emplace(roots[i], i);
                                std::vector<std::vector<size_t>> adj(nr);
                                for (size_t i = 0; i < nr; ++i) {
                                    std::unordered_set<Obj*> seen;
                                    std::vector<Obj*> st;
                                    auto push_n = [&](Obj* co) {
                                        if (!co || co->gc_mark) return;
                                        if (seen.insert(co).second) st.push_back(co);
                                    };
                                    auto expand_n = [&](Obj* node) {
                                        for_each_ref<RefVisitMode::MajorStrong>(*this, node, [&](SCM ch) {
                                            if (ch.is_heap()) push_n(ch.to_obj());
                                        });
                                        auto eit = eph_edges.find(node);
                                        if (eit != eph_edges.end()) {
                                            for (Obj* co : eit->second) push_n(co);
                                        }
                                    };
                                    expand_n(roots[i]);
                                    while (!st.empty()) {
                                        Obj* cur = st.back();
                                        st.pop_back();
                                        auto rit = root_idx.find(cur);
                                        if (rit != root_idx.end() && rit->second != i) {
                                            adj[i].push_back(rit->second);
                                        }
                                        expand_n(cur);
                                    }
                                }
                                // Kosaraju's SCC to identify a source SCC (zero incoming edges from other SCCs)
                                std::vector<uint8_t> vis(nr, 0);
                                std::vector<size_t> order;
                                order.reserve(nr);
                                std::vector<std::pair<size_t, size_t>> dfs;
                                for (size_t i = 0; i < nr; ++i) {
                                    if (vis[i]) continue;
                                    vis[i] = 1;
                                    dfs.emplace_back(i, 0);
                                    while (!dfs.empty()) {
                                        auto& top = dfs.back();
                                        if (top.second < adj[top.first].size()) {
                                            size_t nxt = adj[top.first][top.second++];
                                            if (!vis[nxt]) { vis[nxt] = 1; dfs.emplace_back(nxt, 0); }
                                        } else {
                                            order.push_back(top.first);
                                            dfs.pop_back();
                                        }
                                    }
                                }
                                // In Kosaraju, the last node finished in the forward DFS belongs to a source SCC!
                                if (!order.empty()) {
                                    breaker = roots[order.back()];
                                }
                            }
                            bool brk_changed = false;
                            for (GuardianObj* g : guardians_) {
                                if (!g->gc_mark || g->destroyed || g->greedy) continue;
                                auto& raw_live = g->live.gc_raw_vec();
                                size_t write_idx = 0;
                                for (size_t i = 0; i < raw_live.size(); ++i) {
                                    SCM item = raw_live[i];
                                    if (!is_alive(item) && item.is_heap() && item.to_obj() == breaker) {
                                        try {
                                            g->push_zombie(item);
                                        } catch (...) {
                                            raw_live[write_idx++] = item;
                                        }
                                        brk_changed = true;
                                    } else {
                                        raw_live[write_idx++] = item;
                                    }
                                }
                                g->live.shrink_to(write_idx);
                            }
                            if (brk_changed) {
                                mark_scm(SCM::from_obj(breaker), worklist);
                                outer_changed = true;
                                if (!worklist.empty() || mark_overflow_) drain_worklist(worklist);
                            }
                        }
                    } catch (...) {
                        // OOM fallback: two-phase wave rescue of all remaining unmarked non-greedy items
                        for (GuardianObj* g : guardians_) {
                            if (!g->gc_mark || g->destroyed || g->greedy) continue;
                            size_t write_idx = 0;
                            for (size_t i = 0; i < g->live.size(); ++i) {
                                SCM item = g->live[i];
                                if (!is_alive(item)) {
                                    try {
                                        g->push_zombie(item);
                                    } catch (...) {
                                        g->live.gc_raw_vec()[write_idx++] = item;
                                    }
                                    outer_changed = true;
                                } else {
                                    g->live.gc_raw_vec()[write_idx++] = item;
                                }
                            }
                            g->live.shrink_to(write_idx);
                        }
                        for (GuardianObj* g : guardians_) {
                            if (!g->gc_mark || g->destroyed || g->greedy) continue;
                            for (SCM z : g->zombies()) {
                                if (!is_alive(z)) {
                                    mark_scm(z, worklist);
                                    outer_changed = true;
                                }
                            }
                            for (SCM item : g->live.gc_raw_vec()) {
                                if (!is_alive(item)) {
                                    mark_scm(item, worklist);
                                    outer_changed = true;
                                }
                            }
                        }
                        if (!worklist.empty() || mark_overflow_) drain_worklist(worklist);
                    }
                }
            }
        }
        // GuardianSweepInvariant: every item remaining in live guardians' live/zombies lists
        // MUST be marked before sweep(), so sweep() can never free an object still in g->live.
        for (GuardianObj* g : guardians_) {
            if (!g->gc_mark || g->destroyed) continue;
            for (SCM item : g->live) {
                if (!is_alive(item)) {
                    if (gc_verify_) {
                        std::fprintf(stderr, "FATAL GC: unmarked object left in GuardianObj::live before sweep!\n");
                        std::abort();
                    }
                    mark_scm(item, worklist);
                }
            }
            for (SCM item : g->zombies()) {
                if (!is_alive(item)) {
                    if (gc_verify_) {
                        std::fprintf(stderr, "FATAL GC: unmarked object left in GuardianObj::zombies before sweep!\n");
                        std::abort();
                    }
                    mark_scm(item, worklist);
                }
            }
        }
        if (!worklist.empty() || mark_overflow_) drain_worklist(worklist);
    }

    // Mark filename SCM strings for live entries in compact native src_pos_map
    auto& spm = owner_vm().src_pos_map;
    if (!spm.empty()) {
        for (const auto& kv : spm) {
            if (kv.first->gc_mark && kv.second.filename.is_heap()) {
                mark_scm(kv.second.filename, worklist);
            }
        }
        if (!worklist.empty() || mark_overflow_) drain_worklist(worklist);
    }
}

void Heap::recycle_dead_fluids() noexcept {
    // Runs strictly AFTER the Major GC fixed-point loop has converged (including
    // guardian/ephemeron resurrection and JIT cluster marking) so no resurrected
    // FluidObj or DynamicStateObj can ever have its ID recycled or slots cleared!
    // Must ALWAYS compact dyn_states_ even when fluids_ is empty so swept DynamicStateObj*
    // pointers are never left dangling in dyn_states_!
    if (fluids_.empty() && dyn_states_.empty()) return;
    std::vector<size_t> dead_fluid_ids;
    if (!fluids_.empty()) {
        size_t live_f = 0;
        for (size_t i = 0; i < fluids_.size(); ++i) {
            FluidObj* f = fluids_[i];
            if (f->gc_mark) {
                fluids_[live_f++] = f;
            } else {
                try {
                    dead_fluid_ids.push_back(f->id);
                } catch (...) {
                    // Best-effort under OOM: skip recycling this ID, still compact fluids_ & dyn_states_!
                }
            }
        }
        fluids_.resize(live_f);
    }
    size_t live_ds = 0;
    for (size_t i = 0; i < dyn_states_.size(); ++i) {
        DynamicStateObj* ds = dyn_states_[i];
        if (!ds->gc_mark) continue;
        dyn_states_[live_ds++] = ds;
        if (!dead_fluid_ids.empty()) {
            for (size_t fid : dead_fluid_ids) {
                if (fid < ds->values.size()) ds->values.gc_raw_vec()[fid] = SCM_UNDEFINED;
            }
            while (!ds->values.empty() && ds->values.back().is_undefined()) {
                ds->values.pop_back();
            }
        }
    }
    dyn_states_.resize(live_ds);
    if (!dead_fluid_ids.empty()) {
        try {
            auto& ffree = owner_vm().free_fluid_ids;
            ffree.insert(ffree.end(), dead_fluid_ids.begin(), dead_fluid_ids.end());
        } catch (...) {
            // Best-effort under OOM: never abort noexcept GC.
        }
    }
}

void Heap::clear_weak_refs() noexcept {
    // Single-source zero-allocation weak-alist bucket pruner:
    // 1. Breaks any spine cycle deterministically via Floyd's tortoise-and-hare before unlinking
    //    so dead cyclic chains never double-decrement *count_io and never risk OOM early-exit UAF!
    // 2. Returns whether any entry was removed (so weak HashTableObj bumps structural_epoch and
    //    weak module obarrays invalidate module/symbol/JIT epochs).
    auto prune_weak_alist_buckets = [&](std::vector<SCM>& buckets, WeakKind kind,
                                        size_t* count_io, bool is_mod_obarray) -> bool {
        bool any_pruned = false;
        VM* vm_ptr = is_mod_obarray ? &owner_vm() : nullptr;
        for (SCM& bucket : buckets) {
            // Break any spine cycle first with O(1) space (zero allocation)
            if (is_pair(bucket)) {
                SCM slow = bucket;
                SCM fast = bucket;
                bool has_cycle = false;
                while (is_pair(fast) && is_pair(cdr(fast))) {
                    slow = cdr(slow);
                    fast = cdr(cdr(fast));
                    if (slow == fast) { has_cycle = true; break; }
                }
                if (has_cycle) {
                    SCM entry_pt = bucket;
                    while (entry_pt != slow) {
                        entry_pt = cdr(entry_pt);
                        slow = cdr(slow);
                    }
                    SCM tail = entry_pt;
                    while (cdr(tail) != entry_pt) tail = cdr(tail);
                    as_obj<PairObj>(tail)->cdr.set_raw_init(SCM_EOL);
                }
            }
            SCM prev = SCM_EOL;
            SCM p = bucket;
            while (is_pair(p)) {
                SCM entry = car(p);
                bool keep = true;
                if (is_pair(entry)) {
                    bool ka = is_alive(car(entry));
                    bool va = is_alive(cdr(entry));
                    if (kind == WeakKind::KeyAlist && !ka) keep = false;
                    else if (kind == WeakKind::ValueAlist && !va) keep = false;
                    else if (kind == WeakKind::DoublyWeakAlist && (!ka || !va)) keep = false;
                }
                SCM nxt = cdr(p);
                if (!keep) {
                    any_pruned = true;
                    if (vm_ptr && is_pair(entry) && is_symbol(car(entry)) && is_alive(car(entry))) {
                        ++as_obj<SymbolObj>(car(entry))->def_epoch;
                    }
                    if (prev.is_null()) bucket = nxt;
                    else as_obj<PairObj>(prev)->cdr.set_raw_init(nxt);
                    if (count_io && *count_io > 0) --(*count_io);
                } else {
                    mark_obj_only(as_obj<PairObj>(p), live_bytes_, mark_epoch_);
                    if (is_pair(entry)) mark_obj_only(as_obj<PairObj>(entry), live_bytes_, mark_epoch_);
                    prev = p;
                }
                p = nxt;
            }
        }
        return any_pruned;
    };

    bool any_weak_mod_pruned = false;
    for (Obj* cur : weak_containers_) {
        if (!cur->gc_mark) continue;
        if (cur->tag == ObjTag::WeakVector) {
            auto* wv = static_cast<WeakVectorObj*>(cur);
            if (wv->kind == WeakKind::Vector) {
                for (SCM& e : wv->elts.gc_raw_vec()) {
                    if (!is_alive(e)) e = SCM_BOOL_F;
                }
            } else {
                prune_weak_alist_buckets(wv->elts.gc_raw_vec(), wv->kind, nullptr, false);
            }
        } else if (cur->tag == ObjTag::Environment) {
            auto* en = static_cast<EnvironmentObj*>(cur);
            if (!en->weak_observers.empty()) {
                auto& raw = en->weak_observers.gc_raw_vec();
                size_t w = 0;
                for (size_t i = 0; i < raw.size(); ++i) {
                    if (is_alive(raw[i])) raw[w++] = raw[i];
                }
                raw.resize(w);
            }
        } else if (cur->tag == ObjTag::HashTable) {
            auto* ht = static_cast<HashTableObj*>(cur);
            if (ht->weak == WeakKind::None) continue;
            if (prune_weak_alist_buckets(ht->buckets.gc_raw_vec(), ht->weak, &ht->count, ht->is_module_obarray)) {
                ++ht->structural_epoch;
                if (ht->is_module_obarray) any_weak_mod_pruned = true;
            }
        }
    }
    if (any_weak_mod_pruned) {
        owner_vm().invalidate_module_graph();
    }
    auto& links = owner_vm().env_cell_upval_links;
    if (!links.empty()) {
        for (auto it = links.begin(); it != links.end(); ) {
            if (!is_alive(it->first) || !is_alive(it->second.first)) {
                it = links.erase(it);
            } else {
                ++it;
            }
        }
    }
}

void Heap::sweep_bump_arena() noexcept {
    // Combine all active bump blocks (young_blocks_, old_blocks_, recyclable_blocks_) into one sweep list!
    BumpBlock* list = nullptr;
    auto splice = [&](BumpBlock*& head) noexcept {
        while (head) {
            BumpBlock* nxt = head->next;
            head->next = list;
            list = head;
            head = nxt;
        }
    };
    splice(young_blocks_);
    splice(old_blocks_);
    splice(recyclable_blocks_);
    young_block_count_ = 0;
    old_block_count_ = 0;
    recyclable_block_count_ = 0;
    live_bump_objs_ = 0;

    BumpBlock* blk = list;
    while (blk) {
        BumpBlock* nxt = blk->next;
        blk->next = nullptr;
        if (blk->live_objs == 0) {
            // 100% dead block -> O(1) instant recycle!
            blk->reset_for_alloc(BumpBlock::GEN_FREE);
            GUILE_ASAN_POISON(blk->data_start(), BumpBlock::BLOCK_SIZE - sizeof(BumpBlock));
            blk->next = free_blocks_;
            free_blocks_ = blk;
            ++free_block_count_;
        } else {
            uint8_t* p = blk->data_start();
            uint8_t* end = blk->cursor;
            uint8_t* dead_start = nullptr;
            uint8_t* last_live_end = p;
            size_t live_bytes = 0;
            size_t free_hole_bytes = 0;

            const bool blk_has_jit = (blk->has_jit_fast != 0);
            bool still_has_jit_fast = false;
            while (p < end) {
                __builtin_prefetch(p + 256, 0, 1);
                if (is_bump_skip(p)) {
                    size_t ssz = bump_skip_size(p);
                    if (ssz == 0) break;
                    if (!dead_start) dead_start = p;
                    p += ssz;
                    continue;
                }
                auto* o = reinterpret_cast<Obj*>(p);
                size_t osz = (o->tag == ObjTag::Pair) ? sizeof(PairObj) : bump_obj_size(o);
                if (o->gc_mark) {
                    if (dead_start) {
                        size_t dlen = static_cast<size_t>(p - dead_start);
                        write_bump_skip(dead_start, dlen);
                        if (dlen >= BumpBlock::MIN_HOLE_SIZE) free_hole_bytes += dlen;
                        dead_start = nullptr;
                    }
                    o->gc_mark = 0;
                    if (blk_has_jit && o->tag == ObjTag::Closure && (o->flags & OBJ_FLAG_JIT_FAST)) {
                        if (o->gc_next && jit_gc_is_zombie_code_addr(reinterpret_cast<uintptr_t>(o->gc_next))) {
                            o->flags &= ~OBJ_FLAG_JIT_FAST;
                            o->gc_next = nullptr;
                        } else {
                            still_has_jit_fast = true;
                        }
                    }
                    live_bytes += osz;
                    ++live_bump_objs_;
                    p += osz;
                    last_live_end = p;
                } else {
                    if (!dead_start) dead_start = p;
                    p += osz;
                }
            }
            blk->has_jit_fast = still_has_jit_fast ? 1 : 0;
            size_t tail_free = static_cast<size_t>(blk->data_end() - last_live_end);
            if (tail_free >= BumpBlock::MIN_HOLE_SIZE) {
                write_bump_skip(last_live_end, tail_free);
                free_hole_bytes += tail_free;
                blk->cursor = blk->data_end();
            } else {
                blk->cursor = last_live_end;
            }
            blk->gen = BumpBlock::GEN_OLD;
            blk->live_objs = 0;
            blk->live_bytes = static_cast<uint32_t>(live_bytes);
            if (free_hole_bytes >= (BumpBlock::BLOCK_SIZE >> 1)) {
                blk->has_holes = 1;
                blk->next = recyclable_blocks_;
                recyclable_blocks_ = blk;
                ++recyclable_block_count_;
            } else {
                blk->has_holes = 0;
                blk->next = old_blocks_;
                old_blocks_ = blk;
                ++old_block_count_;
            }
        }
        blk = nxt;
    }

    // Release excess free blocks back to OS if > 384 blocks (48 MB) cached (zero-alloc fixed batch!)
    static constexpr size_t MAX_CACHED_FREE_BLOCKS = 384;
    while (free_block_count_ > MAX_CACHED_FREE_BLOCKS && free_blocks_) {
        uintptr_t batch[64];
        size_t bn = 0;
        while (bn < 64 && free_block_count_ > MAX_CACHED_FREE_BLOCKS && free_blocks_) {
            BumpBlock* b = free_blocks_;
            free_blocks_ = b->next;
            --free_block_count_;
            batch[bn++] = reinterpret_cast<uintptr_t>(b);
        }
        std::sort(batch, batch + bn);
        size_t w = 0, fi = 0;
        for (size_t i = 0; i < bump_block_bases_.size(); ++i) {
            uintptr_t base = bump_block_bases_[i];
            while (fi < bn && batch[fi] < base) ++fi;
            if (fi < bn && batch[fi] == base) {
                ++fi;
            } else {
                bump_block_bases_[w++] = base;
            }
        }
        bump_block_bases_.resize(w);
        for (size_t i = 0; i < bn; ++i) {
            auto* fblk = reinterpret_cast<BumpBlock*>(batch[i]);
            (void)fblk;
            GUILE_ASAN_UNPOISON(fblk->data_start(), BumpBlock::BLOCK_SIZE - sizeof(BumpBlock));
            std::free(reinterpret_cast<void*>(batch[i]));
        }
        min_bump_addr_ = bump_block_bases_.empty() ? UINTPTR_MAX : bump_block_bases_.front();
        max_bump_addr_ = bump_block_bases_.empty() ? 0 : (bump_block_bases_.back() + BumpBlock::BLOCK_SIZE);
    }
}

void Heap::sweep() noexcept {
    // Prune dead entries from native src_pos_map BEFORE sweep_bump_arena() clears gc_mark!
    {
        auto& spm = owner_vm().src_pos_map;
        if (!spm.empty()) {
            for (auto it = spm.begin(); it != spm.end(); ) {
                if (!it->first->gc_mark) it = spm.erase(it);
                else ++it;
            }
        }
    }

    sweep_bump_arena();
    owner_vm().goops_cmethod_closures.clear();

    size_t freed = 0;
    freed += closure_pool_.sweep();
    freed += var_pool_.sweep();
    freed += frac_pool_.sweep();
    freed += bignum_pool_.sweep();
    freed += eval_closure_pool_.sweep();
    freed += dynwind_pool_.sweep();
    freed += continuation_pool_.sweep();
    freed += string_pool_.sweep();
    // Compact surviving StringBufs whose backing capacity vastly exceeds their surviving slices' span
    // (or aggressively in GUILE_GC_ZEAL=1 mode to expose unpinned string_view bugs immediately).
    compact_strings(gc_zeal_);
    freed += symbol_pool_.sweep();
    freed += struct_pool_.sweep();
    freed += vector_pool_.sweep();

    // Prune dead weak containers, guardians & ports while gc_mark bits are still intact
    if (!weak_containers_.empty()) {
        size_t w = 0;
        for (size_t i = 0; i < weak_containers_.size(); ++i) {
            if (weak_containers_[i]->gc_mark) weak_containers_[w++] = weak_containers_[i];
        }
        weak_containers_.resize(w);
    }
    freed += hashtable_pool_.sweep();
    if (!guardians_.empty()) {
        size_t w = 0;
        for (size_t i = 0; i < guardians_.size(); ++i) {
            if (guardians_[i]->gc_mark) guardians_[w++] = guardians_[i];
        }
        guardians_.resize(w);
    }
    if (!ports_.empty()) {
        size_t w = 0;
        for (size_t i = 0; i < ports_.size(); ++i) {
            if (ports_[i]->gc_mark) ports_[w++] = ports_[i];
        }
        ports_.resize(w);
    }

    // Two-phase deferred finalization: objects needing finalization (open ports, smobs with free_fn)
    // are kept alive on head_ until finalized outside GC (in run_pending_finalizers), then reclaimed
    // on the following GC cycle. This prevents blocking I/O, allocations, or UAF inside sweep().
    Obj** pp = &head_;
    while (*pp) {
        Obj* cur = *pp;
        if (cur->gc_mark) {
            cur->gc_mark = 0;
            pp = &cur->gc_next;
        } else if (cur->tag == ObjTag::Smob) {
            auto* sm = static_cast<SmobObj*>(cur);
            auto* info = owner_vm().smob_info_opt(sm->smob_type);
            if (info && info->free_fn && !sm->fin_queued && !sm->finalized) {
                // Mark children_swept BEFORE attempting queue push so even on OOM a future
                // conservative match on `sm` will never trace its already-swept children!
                sm->children_swept = true;
                try {
                    pending_finalizers_.push_back(cur);
                    sm->fin_queued = true;
                } catch (...) {
                    // OOM queueing finalizer: keep object on head_ for next GC cycle.
                }
                pp = &cur->gc_next;
            } else {
                *pp = cur->gc_next;
                destroy_obj(cur);
                ++freed;
            }
        } else if (cur->tag == ObjTag::Port) {
            auto* p = static_cast<PortObj*>(cur);
            bool needs_fin = !p->closed && !p->finalized &&
                             (p->kind == PortKind::File && p->fd >= 0 &&
                              ((p->owns_fd && p->revealed == 0) ||
                               (p->is_output && !p->write_buf.empty())));
            if (needs_fin) {
                // Clear already-swept child refs so any nested Major GC never sees stale SCMs
                p->filename_scm.set_raw_init(SCM_BOOL_F);
                p->soft_vec.set_raw_init(SCM_BOOL_F);
                try {
                    pending_finalizers_.push_back(cur);
                    p->finalized = true;
                } catch (...) {
                    // OOM queueing finalizer: keep object on head_ for next GC cycle.
                }
                pp = &cur->gc_next;
            } else {
                *pp = cur->gc_next;
                destroy_obj(cur);
                ++freed;
            }
        } else {
            *pp = cur->gc_next;
            destroy_obj(cur);
            ++freed;
        }
    }
    if (freed <= live_count_) live_count_ -= freed;
    else live_count_ = 0;
}

void Heap::run_pending_finalizers(bool run_smobs) noexcept {
    if (pending_finalizers_.empty() || running_finalizers_ || in_gc_) return;
    struct FinGuard {
        bool& f;
        explicit FinGuard(bool& flag) noexcept : f(flag) { f = true; }
        ~FinGuard() noexcept { f = false; }
    } fg{running_finalizers_};
    if (!run_smobs) {
        // Inside ARM64 JIT bump-refill (jit_frame != nullptr): pure POSIX PortObj finalizers
        // are always safe synchronously, while SMOB free_fn callbacks are deferred to safe
        // async / non-JIT GC boundaries so they can never invalidate the live JIT frame!
        size_t write_idx = 0;
        for (size_t i = 0; i < pending_finalizers_.size(); ++i) {
            Obj* cur = pending_finalizers_[i];
            if (!cur) continue;
            if (cur->tag == ObjTag::Port) {
                try {
                    static_cast<PortObj*>(cur)->finalize_gc();
                } catch (...) {}
            } else {
                pending_finalizers_[write_idx++] = cur;
            }
        }
        pending_finalizers_.resize(write_idx);
        return;
    }
    // Keep remaining unrun finalizable objects inside pending_finalizers_ so if a custom
    // SMOB free_fn allocates or triggers Major GC, collect_major_impl still marks them!
    std::reverse(pending_finalizers_.begin(), pending_finalizers_.end());
    while (!pending_finalizers_.empty()) {
        // Keep `cur` at pending_finalizers_.back() while running its finalizer so any
        // nested Major GC triggered by a SMOB free_fn cannot sweep `cur` while in use!
        Obj* cur = pending_finalizers_.back();
        if (!cur) {
            pending_finalizers_.pop_back();
            continue;
        }
        try {
            if (cur->tag == ObjTag::Port) {
                static_cast<PortObj*>(cur)->finalize_gc();
            } else if (cur->tag == ObjTag::Smob) {
                auto* sm = static_cast<SmobObj*>(cur);
                if (!sm->finalized) {
                    sm->finalized = true;
                    auto& info = owner_vm().smob_info(sm->smob_type);
                    if (info.free_fn) info.free_fn(SCM::from_obj(sm));
                }
            }
        } catch (...) {
            // Finalizer errors must never abort GC or leak running_finalizers_
        }
        // Remove `cur` from pending_finalizers_ (it may no longer be at back() if nested GC pushed more).
        for (size_t i = pending_finalizers_.size(); i > 0; --i) {
            if (pending_finalizers_[i - 1] == cur) {
                pending_finalizers_.erase(pending_finalizers_.begin() + static_cast<ptrdiff_t>(i - 1));
                break;
            }
        }
    }
}

// ============================================================================
// Unified Full Major GC (shared by Bytecode VM, C++ Runtime, & ARM64 JIT!)
// ============================================================================

__attribute__((noinline))
void Heap::collect_major(const JitGcFrame* jit_frame) noexcept {
    if (in_gc_) return;
    // Capture caller registers & real hardware C stack pointer BEFORE touching any GC internals
    // (head_, non_slab_ptrs_, ns_lo/ns_hi, SlabPool bounds, worklist) so NONE of
    // collect_major_impl's locals or callee-saved registers can ever self-pin dead objects!
    // Reading real SP/RSP covers all callee-saved registers spilled in collect_major's prologue
    // while never returning an ASan detect_stack_use_after_return fake-stack address.
    jmp_buf caller_regs;
    std::memset(&caller_regs, 0, sizeof(caller_regs));
    setjmp(caller_regs);
    const uintptr_t* r_lo = reinterpret_cast<const uintptr_t*>(&caller_regs);
    const uintptr_t* r_hi = reinterpret_cast<const uintptr_t*>(&caller_regs + 1);
    const uintptr_t* scan_lo = current_hw_sp();
    collect_major_impl(jit_frame, scan_lo, r_lo, r_hi);
}

__attribute__((noinline))
void Heap::collect_major_impl(const JitGcFrame* jit_frame, const uintptr_t* scan_lo,
                              const uintptr_t* regs_lo, const uintptr_t* regs_hi) noexcept {
    if (in_gc_) return;
    if (no_gc_depth_ != 0) {
        std::fprintf(stderr, "FATAL [DisallowGC]: major GC triggered inside DisallowGC scope (depth=%u)\n",
                     no_gc_depth_);
        std::abort();
    }
    {
        InGcGuard gc_guard{in_gc_};
        ++owner_vm().mod_cache_epoch;
        ++mark_epoch_;
        live_bytes_ = 0;
        jit_gc_begin_major();
        uintptr_t jp_lo = 0, jp_hi = 0;
        jit_code_pool_bounds(jp_lo, jp_hi);
        auto t0 = std::chrono::steady_clock::now();

    // Flush active bump block so every allocated object has exact block cursor / skip sentinels
    flush_cur_block(false);

    std::vector<Obj*> worklist;
    mark_overflow_ = false;
    try { worklist.reserve(2048); } catch (...) {}

    // Build sorted address table for non-slab objects once per GC (with OOM linear-scan fallback).
    // Defense-in-depth: store odd-offset bounds (ns_lo_m1, ns_hi_p1) so even if a bound
    // were ever inspected conservatively, (w & 7) != 0 prevents false pointer matches.
    non_slab_ptrs_.clear();
    bool non_slab_linear = false;
    try {
        for (Obj* cur = head_; cur; cur = cur->gc_next) {
            non_slab_ptrs_.push_back(reinterpret_cast<uintptr_t>(cur));
        }
        std::sort(non_slab_ptrs_.begin(), non_slab_ptrs_.end());
    } catch (...) {
        non_slab_ptrs_.clear();
        non_slab_linear = true;
    }
    const bool has_non_slab = !non_slab_ptrs_.empty();
    uintptr_t ns_lo_m1 = has_non_slab ? (non_slab_ptrs_.front() - 1) : UINTPTR_MAX;
    uintptr_t ns_hi_p1 = has_non_slab ? (non_slab_ptrs_.back() + 1) : 0;

    auto is_valid_heap_ptr = [&](uintptr_t w) noexcept -> bool {
        if (w >= min_bump_addr_ && w < max_bump_addr_) {
            if (BumpBlock* blk = find_bump_block(w)) {
                return blk->gen != BumpBlock::GEN_FREE && blk_contains_exact_obj(blk, w);
            }
        }
        if (closure_pool_.contains_live(w)) return true;
        if (var_pool_.contains_live(w)) return true;
        if (frac_pool_.contains_live(w)) return true;
        if (bignum_pool_.contains_live(w)) return true;
        if (eval_closure_pool_.contains_live(w)) return true;
        if (dynwind_pool_.contains_live(w)) return true;
        if (continuation_pool_.contains_live(w)) return true;
        if (string_pool_.contains_live(w)) return true;
        if (symbol_pool_.contains_live(w)) return true;
        if (struct_pool_.contains_live(w)) return true;
        if (vector_pool_.contains_live(w)) return true;
        if (hashtable_pool_.contains_live(w)) return true;
        if (non_slab_linear) {
            for (Obj* cur = head_; cur; cur = cur->gc_next) {
                if (reinterpret_cast<uintptr_t>(cur) == w) return true;
            }
            return false;
        }
        if (has_non_slab && w > ns_lo_m1 && w < ns_hi_p1) {
            return std::binary_search(non_slab_ptrs_.begin(), non_slab_ptrs_.end(), w);
        }
        return false;
    };

    blk_obj_bitmap_idx_.clear();
    // 0. If invoked from ARM64 JIT, mark exact JIT live registers & return addresses first
    if (jit_frame) {
        for (uint32_t i = 0; i < 23; ++i) {
            if ((jit_frame->live_mask >> i) & 1u) {
                uint64_t w = jit_frame->saved_regs[i];
                if (w != 0 && (w & 7ULL) == 0 && is_valid_heap_ptr(w)) {
                    mark_scm(SCM(w), worklist);
                }
            }
        }
        if (jp_lo < jp_hi) {
            uintptr_t fp = jit_frame->caller_fp;
            uintptr_t ext_fp = jit_frame->ext_fp;
            int guard = 0;
            while (fp != 0 && fp != ext_fp && guard++ < 65536) {
                uintptr_t prev_fp = read_stack_word_nosan(reinterpret_cast<const uintptr_t*>(fp));
                uintptr_t lr = read_stack_word_nosan(reinterpret_cast<const uintptr_t*>(fp + 8));
                if (lr >= jp_lo && lr < jp_hi) jit_gc_mark_code_addr(lr);
                if (prev_fp <= fp || prev_fp > ext_fp) break;
                fp = prev_fp;
            }
        }
    }

    // 1. Conservatively scan caller registers & stack [scan_lo, stack_base_]
    auto is_skipped_stack_addr = [&](uintptr_t addr) noexcept -> bool {
        for (GcSkipStackRange* r = skip_stack_ranges_; r; r = r->next) {
            if (addr >= r->lo && addr < r->hi) return true;
        }
        return false;
    };
    auto scan_range = [&](const uintptr_t* lo, const uintptr_t* hi, bool check_skip = false) {
        if (lo > hi) std::swap(lo, hi);
        for (const uintptr_t* p = lo; p < hi; ++p) {
            if (check_skip && skip_stack_ranges_ && is_skipped_stack_addr(reinterpret_cast<uintptr_t>(p))) {
                continue;
            }
            uintptr_t w = read_stack_word_nosan(p);
            if (jp_lo < jp_hi && w >= jp_lo && w < jp_hi) {
                jit_gc_mark_code_addr(w);
            }
            if (w != 0 && (w & 7ULL) == 0 && is_valid_heap_ptr(w)) {
                mark_scm(SCM(w), worklist);
            }
        }
    };

    // Scan caller register buffer captured before GC internals touched any heap pointers
    if (regs_lo && regs_hi) {
        scan_range(regs_lo, regs_hi, false);
    }

    // Scan caller stack (covers C++ frames, Bytecode frames, and any suspended JIT frames + spilled regs!)
    if (stack_base_ && scan_lo) {
        const uintptr_t* hi = reinterpret_cast<const uintptr_t*>(stack_base_);
        uintptr_t diff = (hi > scan_lo) ? (reinterpret_cast<uintptr_t>(hi) - reinterpret_cast<uintptr_t>(scan_lo))
                                        : (reinterpret_cast<uintptr_t>(scan_lo) - reinterpret_cast<uintptr_t>(hi));
        if (diff < (64ULL << 20)) {
            scan_range(scan_lo, hi, true);
        }
    }

    // 2. Permanent roots, handle stack, and RAII root spans
    for (SCM v : permanent_roots_) {
        mark_scm(v, worklist);
    }
    for (SCM hv : handle_stack_) {
        mark_scm(hv, worklist);
    }
    // Keep queued-but-unrun finalizable shells alive until run_pending_finalizers() completes.
    // Do NOT push onto worklist: their children may already have been swept in the earlier GC.
    for (Obj* fin : pending_finalizers_) {
        if (fin && !fin->gc_mark) {
            mark_obj_only(fin, live_bytes_, mark_epoch_);
        }
    }
    for (GcRootSpan* sp = root_spans_; sp; sp = sp->next) {
        for (size_t i = 0; i < sp->count; ++i) {
            mark_scm(sp->data[i], worklist);
        }
    }

    // 3, 4 & 5. Joint fixed-point over VM internal roots, transitive closure,
    // JIT cluster deopt/member BytecodeObj roots, ephemerons, and guardians so
    // any closure/bytecode resurrected by a guardian or weak-key ephemeron also
    // marks its entire JitCluster's sibling members and DeoptPoint bytecodes!
    if (vm_marker) {
        std::function<void(SCM)> cb = [&](SCM s) { mark_scm(s, worklist); };
        vm_marker(cb);
        do {
            do {
                drain_worklist(worklist);
                jit_gc_mark_cluster_roots(cb);
            } while (!worklist.empty() || mark_overflow_);
            process_guardians(worklist);
            jit_gc_mark_cluster_roots(cb);
        } while (!worklist.empty() || mark_overflow_);
    } else {
        drain_worklist(worklist);
        process_guardians(worklist);
    }

    // 6. Recycle dead fluids & clear weak references (strictly post-fixed-point!)
    recycle_dead_fluids();
    clear_weak_refs();

    // Clear remembered set BEFORE sweep() frees dead remembered objects!
    // (No GEN_YOUNG blocks survive Major GC, so remembered_set_ becomes empty.)
    for (Obj* o : remembered_set_) {
        o->flags &= ~OBJ_FLAG_REMEMBERED;
    }
    remembered_set_.clear();
    remembered_set_overflow_ = false;
    owner_vm().src_pos_has_young = false;

    blk_obj_bitmap_idx_.clear();
    // 7. Sweep unmarked objects (unified BumpArena + SlabPools + head_) and reclaim dead JIT zombie clusters
    sweep();
    jit_gc_sweep_zombies();
    if (gc_verify_) {
        // Post-major-GC heap integrity verification (GUILE_GC_VERIFY=1):
        // Check bump blocks walk cleanly to cursor, gc_mark == 0, live_objs == 0, and has_jit_fast accuracy.
        auto verify_bump_list = [&](BumpBlock* blist, uint8_t expected_gen) noexcept {
            for (BumpBlock* b = blist; b; b = b->next) {
                if (b->gen != expected_gen || b->live_objs != 0) {
                    std::fprintf(stderr, "FATAL [GUILE_GC_VERIFY]: corrupt bump block gen=%u live_objs=%u\n",
                                 static_cast<unsigned>(b->gen), b->live_objs);
                    std::abort();
                }
                uint8_t* p = b->data_start();
                uint8_t* end = b->cursor;
                while (p < end) {
                    if (is_bump_skip(p)) {
                        size_t ssz = bump_skip_size(p);
                        if (ssz == 0 || p + ssz > end) {
                            std::fprintf(stderr, "FATAL [GUILE_GC_VERIFY]: corrupt skip header ssz=%zu\n", ssz);
                            std::abort();
                        }
                        p += ssz;
                    } else {
                        auto* o = reinterpret_cast<Obj*>(p);
                        if (o->gc_mark != 0) {
                            std::fprintf(stderr, "FATAL [GUILE_GC_VERIFY]: stale gc_mark post-major on bump obj %p\n",
                                         static_cast<void*>(o));
                            std::abort();
                        }
                        if (o->tag == ObjTag::Closure && (o->flags & OBJ_FLAG_JIT_FAST) && !b->has_jit_fast) {
                            std::fprintf(stderr, "FATAL [GUILE_GC_VERIFY]: JIT_FAST closure in block with has_jit_fast=0\n");
                            std::abort();
                        }
                        size_t osz = bump_obj_size(o);
                        if (osz == 0 || p + osz > end) {
                            std::fprintf(stderr, "FATAL [GUILE_GC_VERIFY]: corrupt bump obj size=%zu\n", osz);
                            std::abort();
                        }
                        p += osz;
                    }
                }
            }
        };
        verify_bump_list(old_blocks_, BumpBlock::GEN_OLD);
        verify_bump_list(recyclable_blocks_, BumpBlock::GEN_OLD);
        if (young_blocks_ != nullptr || young_block_count_ != 0) {
            std::fprintf(stderr, "FATAL [GUILE_GC_VERIFY]: young blocks survived Major GC!\n");
            std::abort();
        }
    }

    // 8. Adjust thresholds dynamically
    alloc_since_gc_ = 0;
    bytes_since_gc_ = 0;
    bump_bytes_since_gc_ = 0;
    gc_requested_ = false;
    size_t total_live = live_count_ + live_bump_objs_;
    gc_threshold_ = std::max<size_t>(min_gc_threshold_, total_live * 4);
    major_block_threshold_ = std::max<size_t>(1024, (old_block_count_ + recyclable_block_count_) * 4);
    ++gc_times_;

    auto t1 = std::chrono::steady_clock::now();
    gc_time_sec_ += std::chrono::duration<double>(t1 - t0).count();
    } // InGcGuard releases in_gc_

    // Run deferred port/smob finalizers safely outside GC; defer SMOB free_fn callbacks when
    // triggered from inside an active ARM64 JIT frame (drained by after_gc_async / next non-JIT GC).
    run_pending_finalizers(jit_frame == nullptr);

    if (after_gc_callback) {
        try {
            after_gc_callback();
        } catch (...) {
            // Never let after_gc_callback propagate out of noexcept GC.
        }
    }
}

void Heap::collect() noexcept {
    collect_major(nullptr);
}

void Heap::collect_major_from_scan_lo(const uintptr_t* scan_lo) noexcept {
    if (in_gc_) return;
    collect_major_impl(nullptr, scan_lo, nullptr, nullptr);
}

} // namespace guile
