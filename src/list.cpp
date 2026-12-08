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
#include <functional>
#include <unordered_set>

namespace guile {

SCM VM::cons(RootedScm a, RootedScm d) {
    return heap_.alloc_scm<PairObj>(a.get(), d.get());
}

SCM VM::cons_source(RootedScm a, RootedScm d, RootedScm src) {
    HandleScope hs(heap_);
    Handle h_p = hs.create(cons(a, d));
    if (src.get().is_true()) {
        Handle h_props = hs.create(source_properties(src.get()));
        if (is_pair(h_props.get())) set_source_properties(h_p, h_props);
    }
    return h_p.get();
}

SCM VM::list1(RootedScm a) { return cons(a, SCM_EOL_R); }
SCM VM::list2(RootedScm a, RootedScm b) {
    HandleScope hs(heap_);
    Handle h_t = hs.create(cons(b, SCM_EOL_R));
    return cons(a, h_t);
}
SCM VM::list3(RootedScm a, RootedScm b, RootedScm c) {
    HandleScope hs(heap_);
    Handle h_t = hs.create(cons(c, SCM_EOL_R));
    h_t.set(cons(b, h_t));
    return cons(a, h_t);
}
SCM VM::list4(RootedScm a, RootedScm b, RootedScm c, RootedScm d) {
    HandleScope hs(heap_);
    Handle h_t = hs.create(cons(d, SCM_EOL_R));
    h_t.set(cons(c, h_t));
    h_t.set(cons(b, h_t));
    return cons(a, h_t);
}

SCM VM::list_n(const ScmRootVec& elts) {
    size_t n = elts.size();
    if (n == 0) return SCM_EOL;
    HandleScope hs(heap_);
    Handle h_res = hs.create(SCM_EOL);
    for (size_t i = n; i > 0; --i) {
        h_res.set(cons(elts.rooted(i - 1), h_res));
    }
    return h_res.get();
}

SCM VM::list_n(const ScmRootSpan& elts) {
    size_t n = elts.size();
    if (n == 0) return SCM_EOL;
    HandleScope hs(heap_);
    Handle h_res = hs.create(SCM_EOL);
    for (size_t i = n; i > 0; --i) {
        h_res.set(cons(elts.rooted(i - 1), h_res));
    }
    return h_res.get();
}

SCM VM::list_n_rooted(const SCM* elts, size_t n) {
    if (n == 0) return SCM_EOL;
    // Fast zero-GC path: never touches root_spans_ or allocates off bump arena.
    SCM fast = heap_.try_list_n_fast(elts, n);
    if (!fast.is_undefined()) [[likely]] return fast;
    // Slow path: snapshot caller buffer (may alias growable eng.stack / active_threads_)
    // before any GC-capable cons() can trigger SMOB finalizers that reallocate the caller buffer!
    if (n <= 16) {
        SCM buf[16];
        for (size_t i = 0; i < n; ++i) buf[i] = elts[i];
        ScmRootSpan span(heap_, buf, n);
        return list_n(span);
    }
    ScmRootVec snap(heap_, n);
    snap.assign(elts, elts + n);
    return list_n(snap);
}

int64_t scm_ilength(SCM lst) {
    // Floyd's cycle-finding algorithm
    int64_t n = 0;
    SCM slow = lst;
    SCM fast = lst;
    while (is_pair(fast)) {
        fast = cdr(fast);
        ++n;
        if (!is_pair(fast)) {
            return fast.is_null() ? n : -1;
        }
        fast = cdr(fast);
        ++n;
        slow = cdr(slow);
        if (slow == fast) return -1; // circular
    }
    return fast.is_null() ? n : -1;
}

bool is_proper_list(SCM lst) {
    return scm_ilength(lst) >= 0;
}

SCM scm_reverse(SCM lst) {
    if (lst.is_null()) return SCM_EOL;
    int64_t n = scm_ilength(lst);
    if (n < 0) vm().wrong_type_arg("reverse", 1, lst, "proper list");
    auto& h = vm().heap();
    SCM fast = h.try_reverse_list_fast(lst, static_cast<size_t>(n));
    if (!fast.is_undefined()) [[likely]] return fast;
    HandleScope hs(h);
    Handle h_res = hs.create(SCM_EOL);
    Handle h_cur = hs.create(lst);
    Handle h_car = hs.create(SCM_EOL);
    while (is_pair(h_cur.get())) {
        SCM cur = h_cur.get();
        SCM res = h_res.get();
        if (h.try_reverse_chunk_fast(cur, res)) {
            h_res.set(res);
            h_cur.set(cur);
        } else {
            SCM cur_pair = h_cur.get();
            h_car.set(car(cur_pair));
            h_cur.set(cdr(cur_pair));
            h_res.set(vm().cons(h_car, h_res));
        }
    }
    return h_res.get();
}

SCM scm_reverse_x(SCM lst, SCM newtail, const char* subr) {
    if (scm_ilength(lst) < 0) vm().wrong_type_arg(subr ? subr : "reverse!", 1, lst, "proper list");
    HandleScope hs(vm().heap());
    Handle h_cur = hs.create(lst);
    Handle h_prev = hs.create(newtail);
    while (is_pair(h_cur.get())) {
        SCM nxt = cdr(h_cur.get());
        set_cdr(h_cur, h_prev);
        h_prev.set(h_cur.get());
        h_cur.set(nxt);
    }
    return h_prev.get();
}

SCM scm_append2(SCM a, SCM b) {
    if (a.is_null()) return b;
    int64_t n = scm_ilength(a);
    if (n < 0) vm().wrong_type_arg("append", 1, a, "proper list");
    auto& h = vm().heap();
    SCM fast = h.try_append2_fast(a, static_cast<size_t>(n), b);
    if (!fast.is_undefined()) [[likely]] return fast;
    HandleScope hs(h);
    Handle h_cur = hs.create(cdr(a));
    Handle h_b = hs.create(b);
    Handle h_car = hs.create(car(a));
    Handle h_head = hs.create(vm().cons(h_car, SCM_EOL_R));
    Handle h_tail = hs.create(h_head.get());
    Handle h_n = hs.create(SCM_EOL);
    while (is_pair(h_cur.get())) {
        SCM cur = h_cur.get();
        PairObj* first = nullptr;
        PairObj* prev = nullptr;
        if (h.try_append_chunk_fast(cur, first, prev)) {
            h_n.set(SCM::from_obj(first));
            set_cdr(h_tail, h_n);
            h_tail.set(SCM::from_obj(prev));
            h_cur.set(cur);
        } else {
            SCM cur_pair = h_cur.get();
            h_car.set(car(cur_pair));
            h_cur.set(cdr(cur_pair));
            h_n.set(vm().cons(h_car, SCM_EOL_R));
            set_cdr(h_tail, h_n);
            h_tail.set(h_n.get());
        }
    }
    set_cdr(h_tail, h_b);
    return h_head.get();
}

SCM VM::scm_append_bang(const ScmRootVec& items, const char* subr) {
    if (items.empty()) return SCM_EOL;
    // Validate all non-last lists and reject shared-suffix non-last lists before mutating any cdr.
    ScmRootVec non_last_heads(heap_);
    ScmRootVec non_last_tails(heap_);
    for (size_t i = 0; i + 1 < items.size(); ++i) {
        SCM lst = items[i];
        if (lst.is_null()) continue;
        if (!is_pair(lst) || scm_ilength(lst) < 0) {
            wrong_type_arg(subr, 1, lst, "proper list");
        }
        SCM lp = lst;
        while (is_pair(cdr(lp))) lp = cdr(lp);
        for (size_t j = 0; j < non_last_tails.size(); ++j) {
            if (non_last_tails[j] == lp) {
                wrong_type_arg(subr, 1, lst, "disjoint proper list");
            }
        }
        non_last_heads.push_back(lst);
        non_last_tails.push_back(lp);
    }
    if (non_last_heads.empty()) return items[items.size() - 1];
    for (size_t i = 0; i + 1 < non_last_heads.size(); ++i) {
        set_cdr(non_last_tails.rooted(i), non_last_heads.rooted(i + 1));
    }
    set_cdr(non_last_tails.rooted(non_last_tails.size() - 1), items.rooted(items.size() - 1));
    return non_last_heads[0];
}

SCM scm_qq_append(SCM spliced, SCM tail) {
    if (spliced.is_null()) return tail;
    if (scm_ilength(spliced) < 0) {
        HandleScope hs(vm().heap());
        Handle h_sp = hs.create(spliced);
        vm().error(vm().sym_syntax_error, "quasiquote", "Invalid unquote-splicing value: ~S", vm().list1(h_sp));
    }
    HandleScope hs(vm().heap());
    Handle h_cur = hs.create(cdr(spliced));
    Handle h_tail = hs.create(tail);
    Handle h_car = hs.create(car(spliced));
    Handle h_head = hs.create(vm().cons(h_car, SCM_EOL_R));
    Handle h_end = hs.create(h_head.get());
    Handle h_n = hs.create(SCM_EOL);
    while (is_pair(h_cur.get())) {
        SCM cur_pair = h_cur.get();
        h_car.set(car(cur_pair));
        h_cur.set(cdr(cur_pair));
        h_n.set(vm().cons(h_car, SCM_EOL_R));
        set_cdr(h_end, h_n);
        h_end.set(h_n.get());
    }
    set_cdr(h_end, h_tail);
    return h_head.get();
}

SCM scm_list_copy(SCM lst) {
    if (!is_pair(lst)) {
        if (lst.is_null()) return SCM_EOL;
        vm().wrong_type_arg("list-copy", 1, lst, "list");
    }
    HandleScope hs(vm().heap());
    Handle h_lst = hs.create(lst);
    Handle h_cur = hs.create(cdr(lst));
    Handle h_slow = hs.create(lst);
    Handle h_car = hs.create(car(lst));
    Handle h_head = hs.create(vm().cons(h_car, SCM_EOL_R));
    Handle h_tail = hs.create(h_head.get());
    Handle h_n = hs.create(SCM_EOL);
    size_t step = 0;
    while (is_pair(h_cur.get())) {
        if (++step > 0 && h_cur.get() == h_slow.get()) {
            vm().wrong_type_arg("list-copy", 1, h_lst.get(), "finite list");
        }
        if ((step & 1) == 0) h_slow.set(cdr(h_slow.get()));
        SCM cur_pair = h_cur.get();
        h_car.set(car(cur_pair));
        h_cur.set(cdr(cur_pair));
        h_n.set(vm().cons(h_car, SCM_EOL_R));
        set_cdr(h_tail, h_n);
        h_tail.set(h_n.get());
    }
    set_cdr(h_tail, h_cur); // supports dotted lists too
    return h_head.get();
}

SCM scm_assq(SCM key, SCM alist) {
    SCM cur = alist, slow = alist;
    size_t step = 0;
    while (is_pair(cur)) {
        SCM entry = car(cur);
        if (!is_pair(entry)) vm().wrong_type_arg("assq", 2, alist, "association list");
        if (car(entry) == key) return entry;
        cur = cdr(cur);
        if (++step > 0 && cur == slow) vm().wrong_type_arg("assq", 2, alist, "association list");
        if ((step & 1) == 0) slow = cdr(slow);
    }
    if (!cur.is_null()) vm().wrong_type_arg("assq", 2, alist, "association list");
    return SCM_BOOL_F;
}

SCM scm_assv(SCM key, SCM alist) {
    HandleScope hs(vm().heap());
    Handle h_key = hs.create(key);
    Handle h_alist = hs.create(alist);
    Handle h_cur = hs.create(alist);
    Handle h_slow = hs.create(alist);
    Handle h_entry = hs.create(SCM_BOOL_F);
    size_t step = 0, limit = 1;
    while (is_pair(h_cur.get())) {
        h_entry.set(car(h_cur.get()));
        if (!is_pair(h_entry.get())) vm().wrong_type_arg("assv", 2, h_alist.get(), "association list");
        if (scm_eqv(car(h_entry.get()), h_key.get())) return h_entry.get();
        h_cur.set(cdr(h_cur.get()));
        if (h_cur.get() == h_slow.get()) vm().wrong_type_arg("assv", 2, h_alist.get(), "association list");
        if (++step == limit) {
            h_slow.set(h_cur.get());
            limit <<= 1;
            step = 0;
        }
    }
    if (!h_cur.get().is_null()) vm().wrong_type_arg("assv", 2, h_alist.get(), "association list");
    return SCM_BOOL_F;
}

SCM scm_assoc(SCM key, SCM alist) {
    HandleScope hs(vm().heap());
    Handle h_key = hs.create(key);
    Handle h_alist = hs.create(alist);
    Handle h_cur = hs.create(alist);
    Handle h_slow = hs.create(alist);
    Handle h_entry = hs.create(SCM_BOOL_F);
    size_t step = 0, limit = 1;
    while (is_pair(h_cur.get())) {
        h_entry.set(car(h_cur.get()));
        if (!is_pair(h_entry.get())) vm().wrong_type_arg("assoc", 2, h_alist.get(), "association list");
        if (scm_equal(car(h_entry.get()), h_key.get())) return h_entry.get();
        h_cur.set(cdr(h_cur.get()));
        if (h_cur.get() == h_slow.get()) vm().wrong_type_arg("assoc", 2, h_alist.get(), "association list");
        if (++step == limit) {
            h_slow.set(h_cur.get());
            limit <<= 1;
            step = 0;
        }
    }
    if (!h_cur.get().is_null()) vm().wrong_type_arg("assoc", 2, h_alist.get(), "association list");
    return SCM_BOOL_F;
}

SCM scm_memq(SCM key, SCM lst) {
    if (scm_ilength(lst) < 0) vm().wrong_type_arg("memq", 2, lst, "proper list");
    SCM cur = lst;
    while (is_pair(cur)) {
        if (car(cur) == key) return cur;
        cur = cdr(cur);
    }
    return SCM_BOOL_F;
}

static SCM copy_tree_rec(SCM obj, std::unordered_set<uint64_t>& visiting, int depth, CopyTreeBudget& budget) {
    if (depth > 4096) {
        vm().error(vm().make_symbol("stack-overflow"), "copy-tree", "Stack overflow");
    }
    if (is_pair(obj)) {
        HandleScope hs(vm().heap());
        Handle h_head = hs.create(SCM_EOL);
        Handle h_tail = hs.create(SCM_EOL);
        Handle h_cur = hs.create(obj);
        Handle h_slow = hs.create(obj);
        Handle h_val = hs.create(SCM_EOL);
        Handle h_cell = hs.create(SCM_EOL);
        size_t step = 0;
        std::vector<uint64_t> spine_visited;
        bool track_set = (depth > 32);
        while (is_pair(h_cur.get())) {
            budget.tick(vm(), "copy-tree");
            SCM cur = h_cur.get();
            if (track_set) {
                if (!visiting.insert(cur.bits).second) {
                    for (uint64_t b : spine_visited) visiting.erase(b);
                    vm().error(vm().sym_syntax_error, "copy-tree", "Bad expression: circular list");
                }
                spine_visited.push_back(cur.bits);
            } else {
                if (++step > 1 && cur == h_slow.get()) {
                    vm().error(vm().sym_syntax_error, "copy-tree", "Bad expression: circular list");
                }
                if ((step & 1) == 0 && is_pair(h_slow.get())) h_slow.set(cdr(h_slow.get()));
            }
            h_val.set(copy_tree_rec(car(cur), visiting, depth + 1, budget));
            h_cell.set(vm().cons(h_val, SCM_EOL_R));
            if (h_head.get().is_null()) { h_head.set(h_cell.get()); h_tail.set(h_cell.get()); }
            else { set_cdr(h_tail, h_cell); h_tail.set(h_cell.get()); }
            h_cur.set(cdr(h_cur.get()));
        }
        if (!h_cur.get().is_null()) {
            h_val.set(copy_tree_rec(h_cur.get(), visiting, depth + 1, budget));
            set_cdr(h_tail, h_val);
        }
        for (uint64_t b : spine_visited) visiting.erase(b);
        return h_head.get();
    }
    if (is_vector(obj)) {
        budget.tick(vm(), "copy-tree");
        if (!visiting.insert(obj.bits).second) {
            vm().error(vm().sym_syntax_error, "copy-tree", "Bad expression: circular vector");
        }
        HandleScope hs(vm().heap());
        Handle h_obj = hs.create(obj);
        auto* vec = as_obj<VectorObj>(h_obj.get());
        size_t n = vec->elts.size();
        Handle nv = hs.create(vm().make_vector(n, SCM_UNSPECIFIED));
        auto* nvec = as_obj<VectorObj>(nv.get());
        for (size_t i = 0; i < n; ++i) {
            SCM copied = copy_tree_rec(vec->elts[i], visiting, depth + 1, budget);
            nvec->elts.set(vm().heap(), nvec, i, copied);
        }
        visiting.erase(h_obj.get().bits);
        return nv.get();
    }
    return obj;
}

// Zero-allocation fast path for shallow acyclic lists (99.9% of copy-tree calls!)
static SCM copy_tree_fast(SCM obj, int depth, CopyTreeBudget& budget) {
    if (is_pair(obj)) {
        if (depth > 32) {
            std::unordered_set<uint64_t> visiting;
            return copy_tree_rec(obj, visiting, depth, budget);
        }
        HandleScope hs(vm().heap());
        Handle h_head = hs.create(SCM_EOL);
        Handle h_tail = hs.create(SCM_EOL);
        Handle h_cur = hs.create(obj);
        Handle h_slow = hs.create(obj);
        Handle h_val = hs.create(SCM_EOL);
        Handle h_cell = hs.create(SCM_EOL);
        size_t step = 0;
        while (is_pair(h_cur.get())) {
            budget.tick(vm(), "copy-tree");
            SCM cur = h_cur.get();
            if (++step > 1 && cur == h_slow.get()) {
                vm().error(vm().sym_syntax_error, "copy-tree", "Bad expression: circular list");
            }
            if ((step & 1) == 0 && is_pair(h_slow.get())) h_slow.set(cdr(h_slow.get()));
            SCM ca = car(cur);
            h_val.set(is_pair(ca) ? copy_tree_fast(ca, depth + 1, budget)
                    : is_vector(ca) ? ([&]() { std::unordered_set<uint64_t> v; return copy_tree_rec(ca, v, depth + 1, budget); })()
                    : ca);
            h_cell.set(vm().cons(h_val, SCM_EOL_R));
            if (h_head.get().is_null()) { h_head.set(h_cell.get()); h_tail.set(h_cell.get()); }
            else { set_cdr(h_tail, h_cell); h_tail.set(h_cell.get()); }
            h_cur.set(cdr(h_cur.get()));
        }
        if (!h_cur.get().is_null()) {
            h_val.set(copy_tree_fast(h_cur.get(), depth + 1, budget));
            set_cdr(h_tail, h_val);
        }
        return h_head.get();
    }
    if (is_vector(obj)) {
        std::unordered_set<uint64_t> visiting;
        return copy_tree_rec(obj, visiting, depth, budget);
    }
    return obj;
}

SCM scm_copy_tree(SCM obj) {
    CopyTreeBudget budget;
    return copy_tree_fast(obj, 0, budget);
}

static SCM copy_tree_impl(SCM obj) {
    CopyTreeBudget budget;
    return copy_tree_fast(obj, 0, budget);
}

void VM::init_list() {
    auto set_raw = [](SCM proc, RawSubrFn rf) {
        if (is_subr(proc)) as_obj<SubrObj>(proc)->raw_fn = rf;
    };
    set_raw(define_proc("pair?", 1, 0, false, [](const SCM* args, size_t) -> SCM {
        return SCM::from_bool(is_pair(args[0]));
    }), [](const SCM* args, size_t) -> SCM { return SCM::from_bool(is_pair(args[0])); });
    set_raw(define_proc("null?", 1, 0, false, [](const SCM* args, size_t) -> SCM {
        return SCM::from_bool(args[0].is_null());
    }), [](const SCM* args, size_t) -> SCM { return SCM::from_bool(args[0].is_null()); });
    set_raw(define_proc("cons", 2, 0, false, [this](const SCM* args, size_t) -> SCM {
        return cons(RootedScm::from_rooted(args[0]), RootedScm::from_rooted(args[1]));
    }), [](const SCM* args, size_t) -> SCM {
        return vm().cons(RootedScm::from_rooted(args[0]), RootedScm::from_rooted(args[1]));
    });
    define_proc("cons-source", 3, 0, false, [this](const SCM* args, size_t) -> SCM {
        return cons_source(RootedScm::from_rooted(args[0]), RootedScm::from_rooted(args[1]), RootedScm::from_rooted(args[2]));
    });

    // car/cdr and all 2..4 letter combinations (all 30 with direct raw_fn!)
    auto reg_cxr = [this, set_raw]<char... Ops>() {
        static constexpr char kName[] = {'c', Ops..., 'r', '\0'};
        static constexpr char kOps[] = {Ops...};
        auto raw = [](const SCM* a, size_t) -> SCM {
            SCM cur = a[0];
            for (int i = static_cast<int>(sizeof...(Ops)) - 1; i >= 0; --i) {
                if (!is_pair(cur)) [[unlikely]] vm().wrong_type_arg(kName, 1, a[0], "pair");
                cur = (kOps[i] == 'a') ? car(cur) : cdr(cur);
            }
            return cur;
        };
        SCM proc = define_proc(kName, 1, 0, false, raw);
        set_raw(proc, raw);
    };
    reg_cxr.template operator()<'a'>();
    reg_cxr.template operator()<'d'>();
    reg_cxr.template operator()<'a', 'a'>();
    reg_cxr.template operator()<'a', 'd'>();
    reg_cxr.template operator()<'d', 'a'>();
    reg_cxr.template operator()<'d', 'd'>();
    reg_cxr.template operator()<'a', 'a', 'a'>();
    reg_cxr.template operator()<'a', 'a', 'd'>();
    reg_cxr.template operator()<'a', 'd', 'a'>();
    reg_cxr.template operator()<'a', 'd', 'd'>();
    reg_cxr.template operator()<'d', 'a', 'a'>();
    reg_cxr.template operator()<'d', 'a', 'd'>();
    reg_cxr.template operator()<'d', 'd', 'a'>();
    reg_cxr.template operator()<'d', 'd', 'd'>();
    reg_cxr.template operator()<'a', 'a', 'a', 'a'>();
    reg_cxr.template operator()<'a', 'a', 'a', 'd'>();
    reg_cxr.template operator()<'a', 'a', 'd', 'a'>();
    reg_cxr.template operator()<'a', 'a', 'd', 'd'>();
    reg_cxr.template operator()<'a', 'd', 'a', 'a'>();
    reg_cxr.template operator()<'a', 'd', 'a', 'd'>();
    reg_cxr.template operator()<'a', 'd', 'd', 'a'>();
    reg_cxr.template operator()<'a', 'd', 'd', 'd'>();
    reg_cxr.template operator()<'d', 'a', 'a', 'a'>();
    reg_cxr.template operator()<'d', 'a', 'a', 'd'>();
    reg_cxr.template operator()<'d', 'a', 'd', 'a'>();
    reg_cxr.template operator()<'d', 'a', 'd', 'd'>();
    reg_cxr.template operator()<'d', 'd', 'a', 'a'>();
    reg_cxr.template operator()<'d', 'd', 'a', 'd'>();
    reg_cxr.template operator()<'d', 'd', 'd', 'a'>();
    reg_cxr.template operator()<'d', 'd', 'd', 'd'>();

    define_proc("set-car!", 2, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_pair(args[0])) wrong_type_arg("set-car!", 1, args[0], "pair");
        set_car(RootedScm::from_rooted(args[0]), RootedScm::from_rooted(args[1]));
        return SCM_UNSPECIFIED;
    });
    define_proc("set-cdr!", 2, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_pair(args[0])) wrong_type_arg("set-cdr!", 1, args[0], "pair");
        set_cdr(RootedScm::from_rooted(args[0]), RootedScm::from_rooted(args[1]));
        return SCM_UNSPECIFIED;
    });

    define_proc("list", 0, 0, true, [](const SCM* args, size_t nargs) -> SCM {
        return nargs > 0 ? args[0] : SCM_EOL;
    });

    auto cons_star_fn = [this](const SCM* args, size_t nargs) -> SCM {
        // args[0] = first, args[1] = rest list
        SCM rest = nargs > 1 ? args[1] : SCM_EOL;
        if (rest.is_null()) return args[0];
        HandleScope hs(heap_);
        Handle h_rest = hs.create(rest);
        Handle h_head = hs.create(cons(RootedScm::from_rooted(args[0]), SCM_EOL_R));
        Handle h_tail = hs.create(h_head.get());
        Handle h_car = hs.create(SCM_EOL);
        Handle h_n = hs.create(SCM_EOL);
        while (is_pair(cdr(h_rest.get()))) {
            SCM r = h_rest.get();
            h_car.set(car(r));
            h_rest.set(cdr(r));
            h_n.set(cons(h_car, SCM_EOL_R));
            set_cdr(h_tail, h_n);
            h_tail.set(h_n.get());
        }
        h_car.set(car(h_rest.get()));
        set_cdr(h_tail, h_car);
        return h_head.get();
    };
    define_proc("cons*", 1, 0, true, cons_star_fn);
    define_proc("list*", 1, 0, true, cons_star_fn);

    define_proc("make-list", 1, 1, false, [this](const SCM* args, size_t nargs) -> SCM {
        int64_t n = scm_to_int64(args[0], "make-list", 1);
        if (n < 0 || n > (1LL << 24)) out_of_range("make-list", args[0]);
        HandleScope hs(heap_);
        Handle h_fill = hs.create((nargs >= 2 && !args[1].is_undefined()) ? args[1] : SCM_EOL);
        Handle h_res = hs.create(SCM_EOL);
        for (int64_t i = 0; i < n; ++i) h_res.set(cons(h_fill, h_res));
        return h_res.get();
    });

    define_proc("list?", 1, 0, false, [](const SCM* args, size_t) -> SCM {
        return SCM::from_bool(scm_ilength(args[0]) >= 0);
    });

    define_proc("length", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        int64_t n = scm_ilength(args[0]);
        if (n < 0) wrong_type_arg("length", 1, args[0], "proper list");
        return make_integer(n);
    });

    define_proc("append", 0, 0, true, [this](const SCM* args, size_t nargs) -> SCM {
        SCM lsts = nargs > 0 ? args[0] : SCM_EOL;
        if (lsts.is_null()) return SCM_EOL;
        // Collect into vector to append right-to-left
        ScmRootVec items(heap_);
        while (is_pair(lsts)) {
            items.push_back(car(lsts));
            lsts = cdr(lsts);
        }
        HandleScope hs(heap_);
        Handle h_res = hs.create(items[items.size() - 1]);
        for (size_t i = items.size() - 1; i > 0; --i) {
            h_res.set(scm_append2(items[i - 1], h_res.get()));
        }
        return h_res.get();
    });

    define_proc("append!", 0, 0, true, [this](const SCM* args, size_t nargs) -> SCM {
        SCM lsts = nargs > 0 ? args[0] : SCM_EOL;
        ScmRootVec items(heap_);
        while (is_pair(lsts)) {
            items.push_back(car(lsts));
            lsts = cdr(lsts);
        }
        return scm_append_bang(items, "append!");
    });

    define_proc("last-pair", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_pair(args[0])) wrong_type_arg("last-pair", 1, args[0], "pair");
        SCM slow = args[0], fast = args[0];
        while (is_pair(cdr(fast))) {
            fast = cdr(fast);
            if (is_pair(cdr(fast))) {
                fast = cdr(fast);
                slow = cdr(slow);
                if (slow == fast) wrong_type_arg("last-pair", 1, args[0], "finite list");
            }
        }
        return fast;
    });

    define_proc("reverse", 1, 0, false, [](const SCM* args, size_t) -> SCM {
        return scm_reverse(args[0]);
    });

    define_proc("reverse!", 1, 1, false, [](const SCM* args, size_t nargs) -> SCM {
        SCM newtail = (nargs >= 2 && !args[1].is_undefined()) ? args[1] : SCM_EOL;
        return scm_reverse_x(args[0], newtail);
    });

    auto advance_k_brent = [this](const char* name, SCM lst, SCM k_scm, bool must_be_pair_at_end) -> SCM {
        int64_t k = scm_to_int64(k_scm, name, 2);
        if (k < 0) out_of_range(name, k_scm);
        SCM cur = lst;
        SCM slow = lst;
        int64_t step = 0, limit = 1;
        for (int64_t i = 0; i < k; ++i) {
            if (!is_pair(cur)) {
                if (must_be_pair_at_end && cur.is_null()) out_of_range(name, k_scm);
                wrong_type_arg(name, 1, must_be_pair_at_end ? lst : cur, "pair");
            }
            cur = cdr(cur);
            if (++step > 0 && cur == slow) {
                int64_t rem = (k - i - 1) % step;
                for (int64_t r = 0; r < rem; ++r) cur = cdr(cur);
                break;
            }
            if (step == limit) {
                slow = cur;
                limit <<= 1;
                step = 0;
            }
        }
        if (must_be_pair_at_end && !is_pair(cur)) {
            if (cur.is_null()) out_of_range(name, k_scm);
            wrong_type_arg(name, 1, lst, "pair");
        }
        return cur;
    };

    define_proc("list-tail", 2, 0, false, [advance_k_brent](const SCM* args, size_t) -> SCM {
        return advance_k_brent("list-tail", args[0], args[1], false);
    });

    define_proc("list-cdr-ref", 2, 0, false, [advance_k_brent](const SCM* args, size_t) -> SCM {
        return advance_k_brent("list-cdr-ref", args[0], args[1], false);
    });

    auto walk_list_index = [advance_k_brent](const char* name, SCM lst, SCM k_scm) -> SCM {
        return advance_k_brent(name, lst, k_scm, true);
    };

    define_proc("list-ref", 2, 0, false, [walk_list_index](const SCM* args, size_t) -> SCM {
        return car(walk_list_index("list-ref", args[0], args[1]));
    });

    define_proc("list-set!", 3, 0, false, [this, walk_list_index](const SCM* args, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_cur = hs.create(walk_list_index("list-set!", args[0], args[1]));
        set_car(h_cur, RootedScm::from_rooted(args[2]));
        return args[2];
    });

    define_proc("list-cdr-set!", 3, 0, false, [this, walk_list_index](const SCM* args, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_cur = hs.create(walk_list_index("list-cdr-set!", args[0], args[1]));
        set_cdr(h_cur, RootedScm::from_rooted(args[2]));
        return args[2];
    });

    define_proc("list-head", 2, 0, false, [this](const SCM* args, size_t) -> SCM {
        int64_t k = scm_to_int64(args[1], "list-head", 2);
        if (k < 0 || k > (1LL << 24)) out_of_range("list-head", args[1]);
        if (k == 0) return SCM_EOL;
        HandleScope hs(heap());
        Handle cur = hs.create(args[0]);
        if (!is_pair(cur)) wrong_type_arg("list-head", 1, cur, "pair");
        Handle h_car = hs.create(car(cur));
        Handle head = hs.create(cons(h_car, SCM_EOL_R));
        Handle tail = hs.create(head.get());
        Handle h_n = hs.create(SCM_EOL);
        cur.set(cdr(cur));
        for (int64_t i = 1; i < k; ++i) {
            if (!is_pair(cur)) wrong_type_arg("list-head", 1, cur, "pair");
            h_car.set(car(cur));
            h_n.set(cons(h_car, SCM_EOL_R));
            set_cdr(tail, h_n);
            tail.set(h_n.get());
            cur.set(cdr(cur));
        }
        return head.get();
    });

    define_proc("list-copy", 1, 0, false, [](const SCM* args, size_t) -> SCM {
        return scm_list_copy(args[0]);
    });

    define_proc("copy-tree", 1, 0, false, [](const SCM* args, size_t) -> SCM {
        return copy_tree_impl(args[0]);
    });

    // Membership
    auto make_mem = [this](const char* name, bool sloppy, auto pred) {
        define_proc(name, 2, 0, false, [this, name, sloppy, pred](const SCM* args, size_t) -> SCM {
            HandleScope hs(heap_);
            Handle h_key = hs.create(args[0]);
            Handle h_lst = hs.create(args[1]);
            if (!sloppy && scm_ilength(h_lst.get()) < 0) wrong_type_arg(name, 2, h_lst.get(), "proper list");
            Handle h_cur = hs.create(h_lst.get());
            Handle h_slow = hs.create(h_lst.get());
            size_t step = 0, limit = 1;
            while (is_pair(h_cur.get())) {
                if (pred(car(h_cur.get()), h_key.get())) return h_cur.get();
                h_cur.set(cdr(h_cur.get()));
                if (h_cur.get() == h_slow.get()) {
                    if (!sloppy) wrong_type_arg(name, 2, h_lst.get(), "proper list");
                    return SCM_BOOL_F;
                }
                if (++step == limit) {
                    h_slow.set(h_cur.get());
                    limit <<= 1;
                    step = 0;
                }
            }
            if (!sloppy && !h_cur.get().is_null()) wrong_type_arg(name, 2, h_lst.get(), "proper list");
            return SCM_BOOL_F;
        });
    };
    make_mem("memq", false, [](SCM a, SCM b) { return a == b; });
    make_mem("memv", false, [](SCM a, SCM b) { return scm_eqv(a, b); });
    make_mem("member", false, [](SCM a, SCM b) { return scm_equal(a, b); });
    make_mem("sloppy-memq", true, [](SCM a, SCM b) { return a == b; });
    make_mem("sloppy-memv", true, [](SCM a, SCM b) { return scm_eqv(a, b); });
    make_mem("sloppy-member", true, [](SCM a, SCM b) { return scm_equal(a, b); });

    // Deletion
    auto make_del = [this](const char* name, bool destructive, bool only_one, auto pred) {
        define_proc(name, 2, 0, false, [this, name, destructive, only_one, pred](const SCM* args, size_t) -> SCM {
            HandleScope hs(heap_);
            Handle h_item = hs.create(args[0]);
            Handle h_lst = hs.create(args[1]);
            if (scm_ilength(h_lst.get()) < 0) wrong_type_arg(name, 2, h_lst.get(), "proper list");
            if (!destructive) {
                Handle h_head = hs.create(SCM_EOL);
                Handle h_tail = hs.create(SCM_EOL);
                Handle h_cur = hs.create(h_lst.get());
                Handle h_slow = hs.create(h_lst.get());
                Handle h_car = hs.create(SCM_EOL);
                Handle h_n = hs.create(SCM_EOL);
                size_t step = 0, limit = 1;
                bool deleted = false;
                while (is_pair(h_cur.get())) {
                    h_car.set(car(h_cur.get()));
                    if (!(only_one && deleted) && pred(h_car.get(), h_item.get())) {
                        deleted = true;
                    } else {
                        h_n.set(cons(h_car, SCM_EOL_R));
                        if (h_head.get().is_null()) { h_head.set(h_n.get()); h_tail.set(h_n.get()); }
                        else { set_cdr(h_tail, h_n); h_tail.set(h_n.get()); }
                    }
                    h_cur.set(cdr(h_cur.get()));
                    if (h_cur.get() == h_slow.get()) wrong_type_arg(name, 2, h_lst.get(), "proper list");
                    if (++step == limit) {
                        h_slow.set(h_cur.get());
                        limit <<= 1;
                        step = 0;
                    }
                }
                if (!h_cur.get().is_null()) wrong_type_arg(name, 2, h_lst.get(), "proper list");
                return h_head.get();
            } else {
                Handle h_cur = hs.create(h_lst.get());
                Handle h_slow = hs.create(h_lst.get());
                Handle h_head = hs.create(SCM_EOL);
                Handle h_prev = hs.create(SCM_EOL);
                Handle h_nxt = hs.create(SCM_EOL);
                size_t step = 0, limit = 1;
                bool deleted = false;
                while (is_pair(h_cur.get())) {
                    h_nxt.set(cdr(h_cur.get()));
                    if (!(only_one && deleted) && pred(car(h_cur.get()), h_item.get())) {
                        deleted = true;
                        if (!h_prev.get().is_null()) set_cdr(h_prev, h_nxt);
                        if (only_one) {
                            return h_head.get().is_null() ? h_nxt.get() : h_head.get();
                        }
                    } else {
                        if (h_head.get().is_null()) h_head.set(h_cur.get());
                        h_prev.set(h_cur.get());
                    }
                    h_cur.set(h_nxt.get());
                    if (h_cur.get() == h_slow.get()) wrong_type_arg(name, 2, h_lst.get(), "proper list");
                    if (++step == limit) {
                        h_slow.set(h_cur.get());
                        limit <<= 1;
                        step = 0;
                    }
                }
                if (!h_cur.get().is_null()) wrong_type_arg(name, 2, h_lst.get(), "proper list");
                return h_head.get();
            }
        });
    };
    make_del("delq", false, false, [](SCM a, SCM b) { return a == b; });
    make_del("delv", false, false, [](SCM a, SCM b) { return scm_eqv(a, b); });
    make_del("delete", false, false, [](SCM a, SCM b) { return scm_equal(a, b); });
    make_del("delq!", true, false, [](SCM a, SCM b) { return a == b; });
    make_del("delv!", true, false, [](SCM a, SCM b) { return scm_eqv(a, b); });
    make_del("delete!", true, false, [](SCM a, SCM b) { return scm_equal(a, b); });
    make_del("delq1!", true, true, [](SCM a, SCM b) { return a == b; });
    make_del("delv1!", true, true, [](SCM a, SCM b) { return scm_eqv(a, b); });
    make_del("delete1!", true, true, [](SCM a, SCM b) { return scm_equal(a, b); });

    // Alists
    define_proc("acons", 3, 0, false, [this](const SCM* args, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_tail = hs.create(args[2]);
        Handle h_entry = hs.create(cons(RootedScm::from_rooted(args[0]), RootedScm::from_rooted(args[1])));
        return cons(h_entry, h_tail);
    });

    auto make_ass = [this](const char* name, bool sloppy, auto pred) {
        define_proc(name, 2, 0, false, [this, name, sloppy, pred](const SCM* args, size_t) -> SCM {
            HandleScope hs(heap_);
            Handle h_key = hs.create(args[0]);
            Handle h_alist = hs.create(args[1]);
            Handle h_cur = hs.create(h_alist.get());
            Handle h_slow = hs.create(h_alist.get());
            Handle h_entry = hs.create(SCM_BOOL_F);
            size_t step = 0, limit = 1;
            while (is_pair(h_cur.get())) {
                h_entry.set(car(h_cur.get()));
                if (is_pair(h_entry.get())) {
                    if (pred(car(h_entry.get()), h_key.get())) return h_entry.get();
                } else if (!sloppy) {
                    wrong_type_arg(name, 2, h_alist.get(), "association list");
                }
                h_cur.set(cdr(h_cur.get()));
                if (h_cur.get() == h_slow.get()) {
                    if (!sloppy) wrong_type_arg(name, 2, h_alist.get(), "association list");
                    return SCM_BOOL_F;
                }
                if (++step == limit) {
                    h_slow.set(h_cur.get());
                    limit <<= 1;
                    step = 0;
                }
            }
            if (!sloppy && !h_cur.get().is_null()) wrong_type_arg(name, 2, h_alist.get(), "association list");
            return SCM_BOOL_F;
        });
    };
    make_ass("assq", false, [](SCM a, SCM b) { return a == b; });
    make_ass("assv", false, [](SCM a, SCM b) { return scm_eqv(a, b); });
    make_ass("assoc", false, [](SCM a, SCM b) { return scm_equal(a, b); });
    make_ass("sloppy-assq", true, [](SCM a, SCM b) { return a == b; });
    make_ass("sloppy-assv", true, [](SCM a, SCM b) { return scm_eqv(a, b); });
    make_ass("sloppy-assoc", true, [](SCM a, SCM b) { return scm_equal(a, b); });

    auto make_ass_ops = [this](const std::string& pfx, auto pred) {
        std::string ref_name = pfx + "-ref";
        std::string set_name = pfx + "-set!";
        std::string rem_name = pfx + "-remove!";
        define_proc(ref_name, 2, 0, false, [this, pred, ref_name](const SCM* args, size_t) -> SCM {
            HandleScope hs(heap_);
            Handle h_alist = hs.create(args[0]);
            Handle h_key = hs.create(args[1]);
            Handle h_cur = hs.create(h_alist.get());
            Handle h_slow = hs.create(h_alist.get());
            Handle h_e = hs.create(SCM_BOOL_F);
            size_t step = 0, limit = 1;
            while (is_pair(h_cur.get())) {
                h_e.set(car(h_cur.get()));
                if (is_pair(h_e.get()) && pred(car(h_e.get()), h_key.get())) return cdr(h_e.get());
                h_cur.set(cdr(h_cur.get()));
                if (h_cur.get() == h_slow.get()) wrong_type_arg(ref_name.c_str(), 1, h_alist.get(), "association list");
                if (++step == limit) { h_slow.set(h_cur.get()); limit <<= 1; step = 0; }
            }
            return SCM_BOOL_F;
        });
        define_proc(set_name, 3, 0, false, [this, pred, set_name](const SCM* args, size_t) -> SCM {
            HandleScope hs(heap_);
            Handle h_alist = hs.create(args[0]);
            Handle h_key = hs.create(args[1]);
            Handle h_val = hs.create(args[2]);
            Handle h_cur = hs.create(h_alist.get());
            Handle h_slow = hs.create(h_alist.get());
            Handle h_e = hs.create(SCM_BOOL_F);
            size_t step = 0, limit = 1;
            while (is_pair(h_cur.get())) {
                h_e.set(car(h_cur.get()));
                if (is_pair(h_e.get()) && pred(car(h_e.get()), h_key.get())) {
                    set_cdr(h_e, h_val);
                    return h_alist.get();
                }
                h_cur.set(cdr(h_cur.get()));
                if (h_cur.get() == h_slow.get()) wrong_type_arg(set_name.c_str(), 1, h_alist.get(), "association list");
                if (++step == limit) { h_slow.set(h_cur.get()); limit <<= 1; step = 0; }
            }
            Handle h_entry = hs.create(cons(h_key, h_val));
            return cons(h_entry, h_alist);
        });
        define_proc(rem_name, 2, 0, false, [this, pred, rem_name](const SCM* args, size_t) -> SCM {
            HandleScope hs(heap_);
            Handle h_alist = hs.create(args[0]);
            Handle h_key = hs.create(args[1]);
            Handle h_cur = hs.create(h_alist.get());
            Handle h_prev = hs.create(SCM_EOL);
            Handle h_slow = hs.create(h_alist.get());
            Handle h_e = hs.create(SCM_BOOL_F);
            size_t step = 0, limit = 1;
            while (is_pair(h_cur.get())) {
                h_e.set(car(h_cur.get()));
                if (is_pair(h_e.get()) && pred(car(h_e.get()), h_key.get())) {
                    if (h_prev.get().is_null()) return cdr(h_cur.get());
                    Handle h_next = hs.create(cdr(h_cur.get()));
                    set_cdr(h_prev, h_next);
                    return h_alist.get();
                }
                h_prev.set(h_cur.get());
                h_cur.set(cdr(h_cur.get()));
                if (h_cur.get() == h_slow.get()) wrong_type_arg(rem_name.c_str(), 1, h_alist.get(), "association list");
                if (++step == limit) { h_slow.set(h_cur.get()); limit <<= 1; step = 0; }
            }
            return h_alist.get();
        });
    };
    make_ass_ops("assq", [](SCM a, SCM b) { return a == b; });
    make_ass_ops("assv", [](SCM a, SCM b) { return scm_eqv(a, b); });
    make_ass_ops("assoc", [](SCM a, SCM b) { return scm_equal(a, b); });

    // Core filter / filter! are installed as call/cc-reentrant Scheme procedures in
    // VM::init_core_ho_scheme_prims() using %validate-proper-list below.
    define_proc("%validate-proper-list", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string subr = is_string(a[0]) ? as_obj<StringObj>(a[0])->to_std_string() : std::string("list");
        int pos = static_cast<int>(a[1].is_fixnum() ? a[1].to_fixnum() : 2);
        if (scm_ilength(a[2]) < 0) wrong_type_arg(subr.c_str(), pos, a[2], "proper list");
        return SCM_UNSPECIFIED;
    });
}

} // namespace guile
