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
#include <cmath>
#include <unordered_set>
#include <cstring>

namespace guile {

uint64_t scm_hash_string(std::string_view s) {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

uint64_t scm_ihashq(SCM obj, uint64_t n) {
    if (n == 0) return 0;
    uint64_t h = obj.bits;
    if (is_keyword(obj)) h = as_obj<KeywordObj>(obj)->symbol.raw_bits() ^ 0x9e3779b97f4a7c15ULL;
    else if (is_symbol(obj)) h = as_obj<SymbolObj>(obj)->hash;
    h ^= (h >> 33);
    h *= 0xff51afd7ed558ccdULL;
    h ^= (h >> 33);
    return fast_mod_bucket(h, n);
}

static inline uint64_t canonical_double_bits(double d) noexcept {
    if (std::isnan(d)) return 0x7ff8000000000000ULL;
    if (d == 0.0) d = 0.0;
    uint64_t bits = 0;
    std::memcpy(&bits, &d, sizeof(bits));
    return bits;
}

uint64_t scm_ihashv(SCM obj, uint64_t n) {
    if (n == 0) return 0;
    if (is_real_obj(obj)) {
        uint64_t bits = canonical_double_bits(as_obj<RealObj>(obj)->val);
        return (bits ^ (bits >> 32)) % n;
    }
    if (is_bignum(obj)) {
        return as_obj<BignumObj>(obj)->val.low_u64() % n;
    }
    if (is_fraction(obj)) {
        auto* f = as_obj<FractionObj>(obj);
        return (scm_ihashv(f->num, n) * 31 + scm_ihashv(f->den, n)) % n;
    }
    if (is_complex_obj(obj)) {
        auto* c = as_obj<ComplexObj>(obj);
        if (c->imag == 0.0) {
            uint64_t bits = canonical_double_bits(c->real);
            return (bits ^ (bits >> 32)) % n;
        }
        uint64_t b1 = canonical_double_bits(c->real);
        uint64_t b2 = canonical_double_bits(c->imag);
        return ((b1 ^ (b1 >> 32)) ^ ((b2 ^ (b2 >> 32)) * 31ULL)) % n;
    }
    if (is_goops_instance(obj)) {
        // GOOPS-extensible eqv? -> constant hash preserves (eqv? a b) => same bucket across rehashes
        return fast_mod_bucket(263ULL, n);
    }
    return scm_ihashq(obj, n);
}

static uint64_t hash_equal_rec(SCM obj, int depth) {
    if (depth > 16) return 0x55555555ULL;
    if (!obj.is_heap()) {
        uint64_t h = obj.bits;
        h ^= (h >> 33);
        h *= 0xff51afd7ed558ccdULL;
        h ^= (h >> 33);
        return h;
    }
    ObjTag t = obj.to_obj()->tag;
    switch (t) {
    case ObjTag::Symbol:
        return as_obj<SymbolObj>(obj)->hash;
    case ObjTag::String: {
        NoGcScope no_gc(vm().heap());
        return scm_hash_string(as_obj<StringObj>(obj)->view(no_gc));
    }
    case ObjTag::Pair: {
        // Iterative cdr walk (bounded to 16 elements) for O(1) stack & fast list hashing
        uint64_t h = 0x9e3779b97f4a7c15ULL;
        SCM cur = obj;
        for (int i = 0; i < 16 && is_pair(cur); ++i) {
            h = h * 31ULL + hash_equal_rec(car(cur), depth + 1) + 7ULL;
            cur = cdr(cur);
        }
        if (!cur.is_null() && !is_pair(cur)) {
            h = h * 31ULL + hash_equal_rec(cur, depth + 1);
        }
        return h;
    }
    case ObjTag::Vector: {
        auto* v = as_obj<VectorObj>(obj);
        uint64_t h = v->elts.size();
        size_t lim = std::min<size_t>(v->elts.size(), 16);
        for (size_t i = 0; i < lim; ++i) {
            h = h * 31ULL + hash_equal_rec(v->elts[i], depth + 1);
        }
        return h;
    }
    case ObjTag::WeakVector: {
        auto* v = as_obj<WeakVectorObj>(obj);
        uint64_t h = v->elts.size();
        size_t lim = std::min<size_t>(v->elts.size(), 16);
        for (size_t i = 0; i < lim; ++i) {
            h = h * 31ULL + hash_equal_rec(v->elts[i], depth + 1);
        }
        return h;
    }
    case ObjTag::CharSet: {
        auto* cs = as_obj<CharSetObj>(obj);
        return scm_hash_string(std::string_view(reinterpret_cast<const char*>(cs->bits), sizeof(cs->bits)));
    }
    case ObjTag::Values:
        return hash_equal_rec(as_obj<ValuesObj>(obj)->values, depth + 1) ^ 0x12345678ULL;
    case ObjTag::Real:
    case ObjTag::Bignum:
    case ObjTag::Fraction:
    case ObjTag::Complex:
    case ObjTag::Keyword:
        return scm_ihashv(obj, UINT64_MAX);
    case ObjTag::Smob: {
        auto* sm = as_obj<SmobObj>(obj);
        auto& info = vm().smob_info(sm->smob_type);
        if (info.hash_fn) return info.hash_fn(obj);
        return 263ULL;
    }
    case ObjTag::Array: {
        auto* ar = as_obj<ArrayObj>(obj);
        if (ar->dims.size() == 1 && ar->dims[0].lbnd == 0) {
            __int128 len128 = (ar->dims[0].ubnd >= 0)
                ? (static_cast<__int128>(ar->dims[0].ubnd) + 1) : 0;
            uint64_t len = static_cast<uint64_t>(len128);
            if (is_vector(ar->base_vec) || is_weak_vector(ar->base_vec)) {
                uint64_t h = len;
                uint64_t lim = std::min<uint64_t>(len, 16);
                for (uint64_t i = 0; i < lim; ++i) {
                    size_t pos = static_cast<size_t>(
                        static_cast<__int128>(ar->base_offset) +
                        static_cast<__int128>(i) * static_cast<__int128>(ar->dims[0].inc));
                    SCM elt = is_vector(ar->base_vec)
                        ? as_obj<VectorObj>(ar->base_vec)->elts[pos]
                        : as_obj<WeakVectorObj>(ar->base_vec)->elts[pos];
                    h = h * 31ULL + hash_equal_rec(elt, depth + 1);
                }
                return h;
            }
            if (is_string(ar->base_vec)) {
                NoGcScope no_gc(vm().heap());
                auto sv = as_obj<StringObj>(ar->base_vec)->view(no_gc);
                uint64_t h = 14695981039346656037ULL;
                // Cap only huge 0-stride shared string arrays (> 1<<27, which exceed max StringObj len)
                // so every StringObj and equal 1D string-backed ArrayObj always hash identically!
                constexpr uint64_t MAX_STR_HASH_LEN = (1ULL << 27);
                uint64_t lim = (len > MAX_STR_HASH_LEN) ? 16ULL : len;
                if (len > MAX_STR_HASH_LEN) h ^= len;
                for (uint64_t i = 0; i < lim; ++i) {
                    size_t pos = static_cast<size_t>(
                        static_cast<__int128>(ar->base_offset) +
                        static_cast<__int128>(i) * static_cast<__int128>(ar->dims[0].inc));
                    h ^= static_cast<unsigned char>(sv[pos]);
                    h *= 1099511628211ULL;
                }
                return h;
            }
        }
        return 263ULL;
    }
    case ObjTag::Struct:
    case ObjTag::BitVector:
    case ObjTag::UniformVector:
        // Structural or GOOPS-extensible equal? -> constant hash preserves (equal? a b) => same bucket
        return 263ULL;
    default:
        // Closure, Subr, Macro, Variable, Port, Fluid, DynamicState, HashTable, Promise, etc.:
        // equal? is strictly pointer identity (a == b), so hash by pointer!
        return scm_ihashq(obj, UINT64_MAX);
    }
}

uint64_t scm_ihash(SCM obj, uint64_t n) {
    if (n == 0) return 0;
    uint64_t h = hash_equal_rec(obj, 0);
    h ^= (h >> 33);
    h *= 0xff51afd7ed558ccdULL;
    h ^= (h >> 33);
    return fast_mod_bucket(h, n);
}

static size_t next_prime_bucket_size(size_t n) {
    static const size_t primes[] = {
        31, 61, 113, 223, 431, 883, 1759, 3517, 7039, 14083,
        28181, 56377, 112757, 225527, 451057, 902119, 1804247, 3608503,
        7217009, 14434021, 28868047, 57736097, 115472197, 230944397
    };
    for (size_t p : primes) {
        if (p >= n) return p;
    }
    return n | 1;
}

SCM VM::make_hashtable(size_t nbuckets, WeakKind weak) {
    return heap_.alloc_scm<HashTableObj>(next_prime_bucket_size(nbuckets), weak);
}

static size_t next_rehash_bucket_size(size_t cur_n) {
    // Advance one step in the Guile 1.8.8 prime table (31 -> 61 -> 113 -> 223 -> ...),
    // and double geometrically once past the largest tabulated prime (prevents O(N^2) cliff).
    static constexpr size_t kMaxTabPrime = 230944397ULL;
    if (cur_n < kMaxTabPrime) return next_prime_bucket_size(cur_n + 1);
    size_t target = (cur_n < (std::numeric_limits<size_t>::max() / 2)) ? (cur_n * 2 + 1) : (cur_n + 1);
    return target | 1;
}

static inline void tag_obarray_pairs(HashTableObj* ht, SCM spine_cell, SCM entry_pair) noexcept {
    if (!ht->is_module_obarray) return;
    if (is_pair(spine_cell)) as_obj<PairObj>(spine_cell)->extra |= PAIR_FLAG_OBARRAY_SPINE;
    if (is_pair(entry_pair)) as_obj<PairObj>(entry_pair)->extra |= PAIR_FLAG_OBARRAY_ENTRY;
}

static inline void notify_obarray_entry_change(VM& v, SCM entry_key, SCM lookup_key, SCM old_val = SCM_BOOL_F) noexcept {
    v.notify_module_sym_change(entry_key, old_val);
    if (lookup_key != entry_key) {
        v.notify_module_sym_change(lookup_key, old_val);
    }
}

static void rehash_table(HashTableObj* ht, HashMode mode) {
    size_t new_n = next_rehash_bucket_size(ht->buckets.size());
    HandleScope hs(vm().heap());
    Handle h_ht = hs.create(SCM::from_obj(ht));
    ScmRootVec nb(vm().heap());
    nb.reserve(new_n);
    for (size_t i = 0; i < new_n; ++i) nb.push_back(SCM_EOL);
    const bool may_throw_hash = (mode == HashMode::Equal && vm().has_smob_types());
    if (may_throw_hash) {
        // Compute all new bucket indices BEFORE mutating any live spine links so a throwing
        // SMOB hash_fn leaves ht->buckets completely intact! Also guard against reentrant
        // table mutations/rehashes inside SMOB hash_fn via structural_epoch (matching hashx_rehash).
        uint64_t start_ep = ht->structural_epoch;
        ScmRootVec nodes(vm().heap());
        std::vector<uint64_t> indices;
        std::unordered_set<uint64_t> seen_nodes;
        size_t old_n = ht->buckets.size();
        Handle h_scan = hs.create(SCM_EOL);
        for (size_t bi = 0; bi < old_n; ++bi) {
            auto* cur_ht = as_obj<HashTableObj>(h_ht.get());
            if (cur_ht->structural_epoch != start_ep || bi >= cur_ht->buckets.size()) return;
            h_scan.set(cur_ht->buckets[bi]);
            while (is_pair(h_scan.get())) {
                if (!seen_nodes.insert(h_scan.get().bits).second) break;
                SCM entry = car(h_scan.get());
                if (is_pair(entry)) {
                    nodes.push_back(h_scan.get());
                    indices.push_back(scm_ihash(car(entry), new_n));
                    if (as_obj<HashTableObj>(h_ht.get())->structural_epoch != start_ep) return;
                }
                h_scan.set(cdr(h_scan.get()));
            }
        }
        if (as_obj<HashTableObj>(h_ht.get())->structural_epoch != start_ep) return;
        Handle h_cur = hs.create(SCM_EOL);
        Handle h_bkt = hs.create(SCM_EOL);
        for (size_t i = 0; i < nodes.size(); ++i) {
            uint64_t idx = indices[i];
            h_cur.set(nodes[i]);
            h_bkt.set(nb[idx]);
            vm().heap().rehash_pair_cdr(as_obj<PairObj>(h_cur.get()), h_bkt.get());
            nb[idx] = h_cur.get();
        }
    } else {
        Handle h_cur = hs.create(SCM_EOL);
        Handle h_nxt = hs.create(SCM_EOL);
        Handle h_bkt = hs.create(SCM_EOL);
        std::unordered_set<uint64_t> seen_nodes;
        size_t old_n = ht->buckets.size();
        for (size_t bi = 0; bi < old_n; ++bi) {
            SCM cur = as_obj<HashTableObj>(h_ht.get())->buckets[bi];
            while (is_pair(cur)) {
                if (!seen_nodes.insert(cur.bits).second) break;
                h_nxt.set(cdr(cur));
                SCM entry = car(cur);
                if (!is_pair(entry)) { cur = h_nxt.get(); continue; }
                SCM k = car(entry);
                h_cur.set(cur);
                uint64_t idx = (mode == HashMode::Eq)  ? scm_ihashq(k, new_n)
                             : (mode == HashMode::Eqv) ? scm_ihashv(k, new_n)
                                                       : scm_ihash(k, new_n);
                h_bkt.set(nb[idx]);
                vm().heap().rehash_pair_cdr(as_obj<PairObj>(h_cur.get()), h_bkt.get());
                nb[idx] = h_cur.get();
                cur = h_nxt.get();
            }
        }
    }
    ht = as_obj<HashTableObj>(h_ht.get());
    ht->buckets.move_from(vm().heap(), ht, nb.take_out());
    ++ht->structural_epoch;
}

static inline bool key_match(SCM a, SCM b, HashMode mode) {
    if (a == b) return true;
    if (mode == HashMode::Eq) {
        if (is_keyword(a) && is_keyword(b)) return as_obj<KeywordObj>(a)->symbol == as_obj<KeywordObj>(b)->symbol;
        return false;
    }
    if (mode == HashMode::Eqv) return scm_eqv(a, b);
    // Fast-path for HashMode::Equal: symbols & immediates only equal themselves unless GOOPS equal? is active!
    if ((!b.is_heap() || is_symbol(b)) &&
        (!is_subr(vm().subr_equal_p) || as_obj<SubrObj>(vm().subr_equal_p)->generic.is_false())) {
        return false;
    }
    if (is_string(b) && is_string(a)) {
        return as_obj<StringObj>(a)->equals(*as_obj<StringObj>(b));
    }
    return scm_equal(a, b);
}

static uint64_t key_hash(SCM k, size_t n, HashMode mode) {
    if (mode == HashMode::Eq) return scm_ihashq(k, n);
    if (mode == HashMode::Eqv) return scm_ihashv(k, n);
    return scm_ihash(k, n);
}

static GcVec* get_table_buckets(SCM table, const char* subr, int pos = 1) {
    if (is_hashtable(table)) return &as_obj<HashTableObj>(table)->buckets;
    if (is_weak_vector(table)) return &as_obj<WeakVectorObj>(table)->elts;
    if (is_vector(table)) return &as_obj<VectorObj>(table)->elts;
    vm().wrong_type_arg(subr, pos, table, "hash table");
}

static inline bool is_non_alloc_equal_key(SCM k) noexcept {
    if (!k.is_heap()) return true;
    ObjTag t = k.to_obj()->tag;
    return t == ObjTag::Symbol || t == ObjTag::String || t == ObjTag::Keyword ||
           t == ObjTag::Bignum || t == ObjTag::Real || t == ObjTag::Complex || t == ObjTag::Fraction;
}

static inline bool key_match_may_gc(HashMode mode, SCM key) noexcept {
    if (mode == HashMode::Eq) return false;
    auto& v = vm();
    if (mode == HashMode::Eqv) return is_subr(v.subr_eqv_p) && as_obj<SubrObj>(v.subr_eqv_p)->generic.is_true();
    if ((is_subr(v.subr_equal_p) && as_obj<SubrObj>(v.subr_equal_p)->generic.is_true()) ||
        v.has_smob_types()) {
        return true;
    }
    // Arrays, uniform vectors, pairs/vectors/structs containing them can allocate inside scm_equal!
    return !is_non_alloc_equal_key(key);
}

SCM hash_get_handle(SCM table, SCM key, HashMode mode) {
    auto* buckets = get_table_buckets(table, "hash-get-handle");
    if (buckets->empty()) return SCM_BOOL_F;
    if (!key_match_may_gc(mode, key)) [[likely]] {
        NoGcScope no_gc(vm().heap());
        uint64_t idx = key_hash(key, buckets->size(), mode);
        SCM cur = (*buckets)[idx], slow = cur;
        size_t step = 0;
        while (is_pair(cur)) {
            SCM entry = car(cur);
            if (is_pair(entry) && key_match(car(entry), key, mode)) return entry;
            cur = cdr(cur);
            if (++step > 0 && cur == slow) return SCM_BOOL_F;
            if ((step & 1) == 0 && is_pair(slow)) slow = cdr(slow);
        }
        return SCM_BOOL_F;
    }
    HandleScope hs(vm().heap());
    Handle h_key = hs.create(key);
    uint64_t idx = key_hash(h_key.get(), buckets->size(), mode);
    Handle h_entry = hs.create(SCM_EOL);
    for (RootedListIter it(hs, (*buckets)[idx]); it.has_next(); it.advance()) {
        h_entry.set(it.current());
        if (is_pair(h_entry.get()) && key_match(car(h_entry.get()), h_key.get(), mode)) {
            return h_entry.get();
        }
    }
    return SCM_BOOL_F;
}

SCM hash_create_handle(SCM table, SCM key, SCM init, HashMode mode) {
    auto* buckets = get_table_buckets(table, "hash-create-handle!");
    if (buckets->empty()) vm().out_of_range("hash-create-handle!", table);
    HandleScope hs(vm().heap());
    Handle h_table = hs.create(table);
    Handle h_key = hs.create(key);
    Handle h_init = hs.create(init);
    uint64_t idx = 0;
    if (!key_match_may_gc(mode, h_key.get())) [[likely]] {
        NoGcScope no_gc(vm().heap());
        size_t sz = buckets->size();
        idx = key_hash(h_key.get(), sz, mode);
        SCM cur = (*buckets)[idx], slow = cur;
        size_t step = 0;
        while (is_pair(cur)) {
            SCM entry = car(cur);
            if (is_pair(entry) && key_match(car(entry), h_key.get(), mode)) return entry;
            cur = cdr(cur);
            if (++step > 0 && cur == slow) break;
            if ((step & 1) == 0 && is_pair(slow)) slow = cdr(slow);
        }
    } else {
        Handle h_head = hs.create(SCM_EOL);
        Handle h_cur = hs.create(SCM_EOL);
        Handle h_slow = hs.create(SCM_EOL);
        Handle h_entry = hs.create(SCM_EOL);
        for (int attempt = 0; ; ++attempt) {
            buckets = get_table_buckets(h_table.get(), "hash-create-handle!");
            size_t sz = buckets->size();
            if (sz == 0) vm().out_of_range("hash-create-handle!", h_table.get());
            idx = key_hash(h_key.get(), sz, mode);
            h_head.set((*buckets)[idx]);
            h_cur.set(h_head.get());
            h_slow.set(h_head.get());
            size_t step = 0;
            bool mutated = false;
            while (is_pair(h_cur.get())) {
                h_entry.set(car(h_cur.get()));
                if (is_pair(h_entry.get()) && key_match(car(h_entry.get()), h_key.get(), mode)) {
                    return h_entry.get();
                }
                buckets = get_table_buckets(h_table.get(), "hash-create-handle!");
                if (buckets->size() != sz || (*buckets)[idx] != h_head.get()) {
                    mutated = true;
                    break;
                }
                h_cur.set(cdr(h_cur.get()));
                if (++step > 0 && h_cur.get() == h_slow.get()) break;
                if ((step & 1) == 0 && is_pair(h_slow.get())) h_slow.set(cdr(h_slow.get()));
            }
            if (!mutated || attempt >= 8) {
                buckets = get_table_buckets(h_table.get(), "hash-create-handle!");
                if (buckets->empty()) vm().out_of_range("hash-create-handle!", h_table.get());
                if (buckets->size() != sz) idx = key_hash(h_key.get(), buckets->size(), mode);
                break;
            }
        }
    }
    size_t idx_sz = buckets->size();
    Handle h_entry = hs.create(vm().cons(h_key, h_init));
    Handle h_bkt = hs.create(SCM_EOL);
    for (;;) {
        buckets = get_table_buckets(h_table.get(), "hash-create-handle!");
        if (buckets->empty()) vm().out_of_range("hash-create-handle!", h_table.get());
        if (buckets->size() != idx_sz || idx >= buckets->size()) {
            idx_sz = buckets->size();
            idx = key_hash(h_key.get(), idx_sz, mode);
            buckets = get_table_buckets(h_table.get(), "hash-create-handle!");
            if (buckets->empty()) vm().out_of_range("hash-create-handle!", h_table.get());
            if (buckets->size() != idx_sz || idx >= buckets->size()) continue;
        }
        uint64_t ep0 = is_hashtable(h_table.get()) ? as_obj<HashTableObj>(h_table.get())->structural_epoch : 0;
        h_bkt.set((*buckets)[idx]);
        SCM node = vm().cons(h_entry, h_bkt);
        buckets = get_table_buckets(h_table.get(), "hash-create-handle!");
        if (buckets->empty()) vm().out_of_range("hash-create-handle!", h_table.get());
        if (buckets->size() == idx_sz && idx < buckets->size() &&
            (!is_hashtable(h_table.get()) || as_obj<HashTableObj>(h_table.get())->structural_epoch == ep0) &&
            (*buckets)[idx] == h_bkt.get()) {
            buckets->set(vm().heap(), h_table.get().to_obj(), idx, node);
            if (is_hashtable(h_table.get())) {
                auto* ht = as_obj<HashTableObj>(h_table.get());
                tag_obarray_pairs(ht, node, h_entry.get());
                ht->record_insert();
                if (ht->is_module_obarray) {
                    vm().notify_module_sym_change(h_key.get());
                }
                if (ht->count > ht->buckets.size() * 9 / 10) {
                    rehash_table(ht, mode);
                }
            }
            return h_entry.get();
        }
        // Table was structurally modified during cons (e.g. by SMOB finalizer): force recompute on retry.
        idx_sz = 0;
    }
}

SCM hash_ref(SCM table, SCM key, SCM dflt, HashMode mode) {
    if (is_hashtable(table)) [[likely]] {
        auto* ht = as_obj<HashTableObj>(table);
        size_t sz = ht->buckets.size();
        if (sz > 0 && !key_match_may_gc(mode, key)) [[likely]] {
            NoGcScope no_gc(vm().heap());
            uint64_t idx = key_hash(key, sz, mode);
            SCM cur = ht->buckets[idx], slow = cur;
            size_t step = 0;
            while (is_pair(cur)) {
                SCM entry = car(cur);
                if (is_pair(entry) && key_match(car(entry), key, mode)) return cdr(entry);
                cur = cdr(cur);
                if (++step > 0 && cur == slow) break;
                if ((step & 1) == 0 && is_pair(slow)) slow = cdr(slow);
            }
            return dflt;
        }
    }
    SCM h = hash_get_handle(table, key, mode);
    return is_pair(h) ? cdr(h) : dflt;
}

SCM hash_set(SCM table, SCM key, SCM val, HashMode mode) {
    if (is_hashtable(table)) [[likely]] {
        auto* ht = as_obj<HashTableObj>(table);
        size_t sz = ht->buckets.size();
        if (sz > 0 && ht->weak == WeakKind::None && !key_match_may_gc(mode, key)) [[likely]] {
            uint64_t idx = key_hash(key, sz, mode);
            {
                NoGcScope no_gc(vm().heap());
                SCM cur = ht->buckets[idx], slow = cur;
                size_t step = 0;
                while (is_pair(cur)) {
                    SCM entry = car(cur);
                    if (is_pair(entry) && key_match(car(entry), key, mode)) {
                        if (cdr(entry) != val) {
                            SCM old_v = cdr(entry);
                            as_obj<PairObj>(entry)->cdr.set(vm().heap(), entry.to_obj(), val);
                            if (ht->is_module_obarray) notify_obarray_entry_change(vm(), car(entry), key, old_v);
                        }
                        return val;
                    }
                    cur = cdr(cur);
                    if (++step > 0 && cur == slow) break;
                    if ((step & 1) == 0 && is_pair(slow)) slow = cdr(slow);
                }
            }
            if (ht->count + 1 <= sz * 9 / 10) [[likely]] {
                uint64_t ep0 = ht->structural_epoch;
                HandleScope hs(vm().heap());
                Handle h_ht = hs.create(table);
                Handle h_key = hs.create(key);
                Handle h_val = hs.create(val);
                Handle h_ent = hs.create(vm().cons(h_key, h_val));
                ht = as_obj<HashTableObj>(h_ht.get());
                if (ht->structural_epoch == ep0 && idx < ht->buckets.size()) [[likely]] {
                    Handle h_bkt = hs.create(ht->buckets[idx]);
                    SCM node = vm().cons(h_ent, h_bkt);
                    ht = as_obj<HashTableObj>(h_ht.get());
                    if (ht->structural_epoch == ep0 && idx < ht->buckets.size()) [[likely]] {
                        ht->buckets.set(vm().heap(), ht, idx, node);
                        tag_obarray_pairs(ht, node, h_ent.get());
                        ht->record_insert();
                        if (ht->is_module_obarray) vm().notify_module_sym_change(h_key.get());
                        return h_val.get();
                    }
                }
            }
        }
    }
    HandleScope hs(vm().heap());
    Handle h_table = hs.create(table);
    Handle h_key = hs.create(key);
    Handle h_val = hs.create(val);
    Handle h_h = hs.create(hash_create_handle(h_table.get(), h_key.get(), h_val.get(), mode));
    if (cdr(h_h.get()) != h_val.get()) {
        SCM old_v = cdr(h_h.get());
        set_cdr(h_h, h_val);
        if (is_hashtable(h_table.get()) && as_obj<HashTableObj>(h_table.get())->is_module_obarray) {
            notify_obarray_entry_change(vm(), car(h_h.get()), h_key.get(), old_v);
        }
    }
    return h_val.get();
}

SCM hash_remove(SCM table, SCM key, HashMode mode) {
    auto* buckets = get_table_buckets(table, "hash-remove!");
    if (buckets->empty()) return SCM_BOOL_F;
    if (!key_match_may_gc(mode, key)) [[likely]] {
        uint64_t idx = key_hash(key, buckets->size(), mode);
        SCM prev = SCM_EOL, cur = (*buckets)[idx], slow = cur;
        size_t step = 0;
        while (is_pair(cur)) {
            SCM entry = car(cur);
            if (is_pair(entry) && key_match(car(entry), key, mode)) {
                if (prev.is_null()) {
                    buckets->set(vm().heap(), table.to_obj(), idx, cdr(cur));
                } else {
                    HandleScope hs(vm().heap());
                    Handle h_prev = hs.create(prev);
                    Handle h_nxt = hs.create(cdr(cur));
                    set_cdr(h_prev, h_nxt);
                }
                if (is_hashtable(table)) {
                    auto* ht = as_obj<HashTableObj>(table);
                    if (ht->count > 0) --ht->count;
                    ++ht->structural_epoch;
                    if (ht->is_module_obarray) {
                        notify_obarray_entry_change(vm(), car(entry), key, cdr(entry));
                    }
                }
                return entry;
            }
            prev = cur;
            cur = cdr(cur);
            if (++step > 0 && cur == slow) break;
            if ((step & 1) == 0 && is_pair(slow)) slow = cdr(slow);
        }
        return SCM_BOOL_F;
    }
    HandleScope hs(vm().heap());
    Handle h_table = hs.create(table);
    Handle h_key = hs.create(key);
    Handle h_head = hs.create(SCM_EOL);
    Handle h_prev = hs.create(SCM_EOL);
    Handle h_cur = hs.create(SCM_EOL);
    Handle h_slow = hs.create(SCM_EOL);
    Handle h_entry = hs.create(SCM_EOL);
    for (int attempt = 0; attempt < 8; ++attempt) {
        buckets = get_table_buckets(h_table.get(), "hash-remove!");
        size_t sz = buckets->size();
        if (sz == 0) return SCM_BOOL_F;
        uint64_t idx = key_hash(h_key.get(), sz, mode);
        h_head.set((*buckets)[idx]);
        h_prev.set(SCM_EOL);
        h_cur.set(h_head.get());
        h_slow.set(h_head.get());
        size_t step = 0;
        bool mutated = false;
        while (is_pair(h_cur.get())) {
            h_entry.set(car(h_cur.get()));
            bool matched = is_pair(h_entry.get()) && key_match(car(h_entry.get()), h_key.get(), mode);
            buckets = get_table_buckets(h_table.get(), "hash-remove!");
            if (buckets->size() != sz || (*buckets)[idx] != h_head.get() ||
                (!h_prev.get().is_null() && cdr(h_prev.get()) != h_cur.get())) {
                // Reentrant equal?/eqv? mutated or rehashed the table!
                if (matched && !buckets->empty()) {
                    uint64_t new_idx = key_hash(h_key.get(), buckets->size(), mode);
                    SCM np = SCM_EOL, nc = (*buckets)[new_idx], nslow = nc;
                    size_t nstep = 0;
                    while (is_pair(nc)) {
                        if (car(nc) == h_entry.get()) {
                            if (np.is_null()) {
                                buckets->set(vm().heap(), h_table.get().to_obj(), new_idx, cdr(nc));
                            } else {
                                Handle h_np = hs.create(np);
                                Handle h_nxt = hs.create(cdr(nc));
                                set_cdr(h_np, h_nxt);
                            }
                            if (is_hashtable(h_table.get())) {
                                auto* ht = as_obj<HashTableObj>(h_table.get());
                                if (ht->count > 0) --ht->count;
                                ++ht->structural_epoch;
                                if (ht->is_module_obarray) {
                                    notify_obarray_entry_change(vm(), car(h_entry.get()), h_key.get(), cdr(h_entry.get()));
                                }
                            }
                            return h_entry.get();
                        }
                        np = nc;
                        nc = cdr(nc);
                        if (++nstep > 0 && nc == nslow) break;
                        if ((nstep & 1) == 0 && is_pair(nslow)) nslow = cdr(nslow);
                    }
                }
                mutated = true;
                break;
            }
            if (matched) {
                if (h_prev.get().is_null()) {
                    buckets->set(vm().heap(), h_table.get().to_obj(), idx, cdr(h_cur.get()));
                } else {
                    Handle h_nxt = hs.create(cdr(h_cur.get()));
                    set_cdr(h_prev, h_nxt);
                }
                if (is_hashtable(h_table.get())) {
                    auto* ht = as_obj<HashTableObj>(h_table.get());
                    if (ht->count > 0) --ht->count;
                    ++ht->structural_epoch;
                    if (ht->is_module_obarray) {
                        notify_obarray_entry_change(vm(), car(h_entry.get()), h_key.get(), cdr(h_entry.get()));
                    }
                }
                return h_entry.get();
            }
            h_prev.set(h_cur.get());
            h_cur.set(cdr(h_cur.get()));
            if (++step > 0 && h_cur.get() == h_slow.get()) break;
            if ((step & 1) == 0 && is_pair(h_slow.get())) h_slow.set(cdr(h_slow.get()));
        }
        if (!mutated) return SCM_BOOL_F;
    }
    return SCM_BOOL_F;
}

void VM::init_hashtab() {
    define_proc("hash", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        int64_t sz = scm_to_int64(a[1], "hash", 2);
        if (sz <= 0) out_of_range("hash", a[1]);
        return make_uinteger(scm_ihash(a[0], static_cast<uint64_t>(sz)));
    });
    define_proc("hashq", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        int64_t sz = scm_to_int64(a[1], "hashq", 2);
        if (sz <= 0) out_of_range("hashq", a[1]);
        return make_uinteger(scm_ihashq(a[0], static_cast<uint64_t>(sz)));
    });
    define_proc("hashv", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        int64_t sz = scm_to_int64(a[1], "hashv", 2);
        if (sz <= 0) out_of_range("hashv", a[1]);
        return make_uinteger(scm_ihashv(a[0], static_cast<uint64_t>(sz)));
    });

    auto reg_make_ht = [this](const char* name, WeakKind wk) -> SCM {
        return define_proc(name, 0, 1, false, [this, name, wk](const SCM* a, size_t nargs) -> SCM {
            int64_t n = 31;
            if (nargs >= 1 && !a[0].is_undefined()) {
                n = a[0].is_fixnum() ? a[0].to_fixnum() : scm_to_int64(a[0], name, 1);
                if (n < 0 || n > (1LL << 26)) out_of_range(name, a[0]);
            }
            try {
                return make_hashtable(static_cast<size_t>(n), wk);
            } catch (const std::bad_alloc&) {
                out_of_range(name, nargs >= 1 ? a[0] : SCM::from_fixnum(n));
            }
        });
    };
    if (SCM p = reg_make_ht("make-hash-table", WeakKind::None); is_subr(p)) {
        as_obj<SubrObj>(p)->raw_fn = [](const SCM* a, size_t nargs) -> SCM {
            int64_t n = 31;
            if (nargs >= 1 && !a[0].is_undefined()) {
                n = a[0].is_fixnum() ? a[0].to_fixnum() : scm_to_int64(a[0], "make-hash-table", 1);
                if (n < 0 || n > (1LL << 26)) vm().out_of_range("make-hash-table", a[0]);
            }
            try {
                return vm().make_hashtable(static_cast<size_t>(n), WeakKind::None);
            } catch (const std::bad_alloc&) {
                vm().out_of_range("make-hash-table", nargs >= 1 ? a[0] : SCM::from_fixnum(n));
            }
        };
    }
    reg_make_ht("make-weak-key-hash-table", WeakKind::KeyAlist);
    reg_make_ht("make-weak-value-hash-table", WeakKind::ValueAlist);
    reg_make_ht("make-doubly-weak-hash-table", WeakKind::DoublyWeakAlist);

    define_proc("hash-table?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_hashtable(a[0]));
    });
    define_proc("weak-key-hash-table?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_hashtable(a[0]) && as_obj<HashTableObj>(a[0])->weak == WeakKind::KeyAlist);
    });
    define_proc("weak-value-hash-table?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_hashtable(a[0]) && as_obj<HashTableObj>(a[0])->weak == WeakKind::ValueAlist);
    });
    define_proc("doubly-weak-hash-table?", 1, 0, false, [](const SCM* a, size_t) -> SCM {
        return SCM::from_bool(is_hashtable(a[0]) && as_obj<HashTableObj>(a[0])->weak == WeakKind::DoublyWeakAlist);
    });

    auto reg_ht_ops = [this](const std::string& pfx, HashMode mode) {
        auto check_tbl = [this](SCM tbl, const char* subr) {
            if (!is_hashtable(tbl) && !is_weak_vector(tbl) && !is_vector(tbl)) {
                wrong_type_arg(subr, 1, tbl, "hash table");
            }
        };
        std::string n_gh = pfx + "-get-handle";
        std::string n_ch = pfx + "-create-handle!";
        std::string n_rf = pfx + "-ref";
        std::string n_st = pfx + "-set!";
        std::string n_rm = pfx + "-remove!";
        define_proc(n_gh, 2, 0, false, [check_tbl, mode, n_gh](const SCM* a, size_t) -> SCM {
            check_tbl(a[0], n_gh.c_str());
            return hash_get_handle(a[0], a[1], mode);
        });
        define_proc(n_ch, 3, 0, false, [check_tbl, mode, n_ch](const SCM* a, size_t) -> SCM {
            check_tbl(a[0], n_ch.c_str());
            return hash_create_handle(a[0], a[1], a[2], mode);
        });
        define_proc(n_rf, 2, 1, false, [check_tbl, mode, n_rf](const SCM* a, size_t nargs) -> SCM {
            check_tbl(a[0], n_rf.c_str());
            SCM dflt = (nargs >= 3 && !a[2].is_undefined()) ? a[2] : SCM_BOOL_F;
            return hash_ref(a[0], a[1], dflt, mode);
        });
        define_proc(n_st, 3, 0, false, [check_tbl, mode, n_st](const SCM* a, size_t) -> SCM {
            check_tbl(a[0], n_st.c_str());
            return hash_set(a[0], a[1], a[2], mode);
        });
        define_proc(n_rm, 2, 0, false, [check_tbl, mode, n_rm](const SCM* a, size_t) -> SCM {
            check_tbl(a[0], n_rm.c_str());
            return hash_remove(a[0], a[1], mode);
        });
    };
    reg_ht_ops("hash",  HashMode::Equal);
    reg_ht_ops("hashq", HashMode::Eq);
    reg_ht_ops("hashv", HashMode::Eqv);

    // Custom hashx-* operations (HandleScope-rooted + recompute bucket index if callbacks rehash table;
    // supports HashTableObj as well as Guile 1.8 legacy vector / weak-vector hash tables)
    auto hashx_buckets = [](SCM tbl, const char* subr) -> GcVec* {
        return get_table_buckets(tbl, subr, 3);
    };
    auto hashx_validate = [this, hashx_buckets](const SCM* a, const char* subr) -> GcVec* {
        if (!is_procedure(a[0])) wrong_type_arg(subr, 1, a[0], "procedure");
        if (!is_procedure(a[1])) wrong_type_arg(subr, 2, a[1], "procedure");
        return hashx_buckets(a[2], subr);
    };
    auto hashx_rehash = [this](Handle& h_tbl, Handle& h_hash, const char* subr) {
        if (!is_hashtable(h_tbl.get())) return;
        auto* ht = as_obj<HashTableObj>(h_tbl.get());
        if (ht->count <= ht->buckets.size() * 9 / 10) return;
        uint64_t start_ep = ht->structural_epoch;
        size_t new_n = next_rehash_bucket_size(ht->buckets.size());
        ScmRootVec entries(heap_);
        for (SCM b : ht->buckets) {
            SCM p = b, slow = b;
            size_t step = 0;
            while (is_pair(p)) {
                SCM e = car(p);
                if (is_pair(e)) entries.push_back(e);
                p = cdr(p);
                if (++step > 0 && p == slow) break;
                if ((step & 1) == 0 && is_pair(slow)) slow = cdr(slow);
            }
        }
        ScmRootVec new_buckets(heap_);
        for (size_t bi = 0; bi < new_n; ++bi) new_buckets.push_back(SCM_EOL);
        HandleScope hs(heap_);
        Handle h_newn = hs.create(make_uinteger(new_n));
        for (size_t i = 0; i < entries.size(); ++i) {
            SCM ni = call2(h_hash.get(), car(entries[i]), h_newn.get());
            uint64_t raw_idx = scm_to_uint64(ni, subr, 1);
            if (raw_idx >= new_n) out_of_range(subr, ni);
            size_t nidx = static_cast<size_t>(raw_idx);
            SCM spine = cons(entries.rooted(i), new_buckets.rooted(nidx));
            tag_obarray_pairs(as_obj<HashTableObj>(h_tbl.get()), spine, entries[i]);
            new_buckets[nidx] = spine;
        }
        ht = as_obj<HashTableObj>(h_tbl.get());
        // If reentrant callback mutated or rehashed the table, never overwrite newer buckets!
        if (ht->structural_epoch != start_ep) return;
        ht->buckets.assign_from(heap_, ht, new_buckets.data(), new_n);
        ++ht->structural_epoch;
    };
    auto hashx_index = [this, hashx_buckets](SCM hash_fn, SCM key, SCM tbl, const char* subr) -> size_t {
        HandleScope hs(heap_);
        Handle h_fn = hs.create(hash_fn);
        Handle h_key = hs.create(key);
        Handle h_tbl = hs.create(tbl);
        auto* bkts = hashx_buckets(h_tbl.get(), subr);
        size_t sz = bkts->size();
        if (sz == 0) out_of_range(subr, h_tbl.get());
        Handle h_sz = hs.create(make_uinteger(sz));
        SCM idx_scm = call2(h_fn.get(), h_key.get(), h_sz.get());
        bkts = hashx_buckets(h_tbl.get(), subr);
        size_t cur_sz = bkts->size();
        if (cur_sz == 0) out_of_range(subr, h_tbl.get());
        if (cur_sz != sz) {
            h_sz.set(make_uinteger(cur_sz));
            idx_scm = call2(h_fn.get(), h_key.get(), h_sz.get());
            bkts = hashx_buckets(h_tbl.get(), subr);
            cur_sz = bkts->size();
            if (cur_sz == 0) out_of_range(subr, h_tbl.get());
        }
        uint64_t raw_idx = scm_to_uint64(idx_scm, subr, 1);
        if (raw_idx >= cur_sz) out_of_range(subr, idx_scm);
        return static_cast<size_t>(raw_idx);
    };
    define_proc("hashx-get-handle", 4, 0, false, [this, hashx_buckets, hashx_validate, hashx_index](const SCM* a, size_t) -> SCM {
        // (hashx-get-handle hash assoc table key)
        if (hashx_validate(a, "hashx-get-handle")->empty()) return SCM_BOOL_F;
        HandleScope hs(heap_);
        Handle h_hash = hs.create(a[0]);
        Handle h_assoc = hs.create(a[1]);
        Handle h_tbl = hs.create(a[2]);
        Handle h_key = hs.create(a[3]);
        size_t idx = hashx_index(h_hash.get(), h_key.get(), h_tbl.get(), "hashx-get-handle");
        auto* bkts = hashx_buckets(h_tbl.get(), "hashx-get-handle");
        return call2(h_assoc.get(), h_key.get(), (*bkts)[idx]);
    });
    define_proc("hashx-create-handle!", 5, 0, false, [this, hashx_buckets, hashx_validate, hashx_rehash, hashx_index](const SCM* a, size_t) -> SCM {
        hashx_validate(a, "hashx-create-handle!");
        HandleScope hs(heap_);
        Handle h_hash = hs.create(a[0]);
        Handle h_assoc = hs.create(a[1]);
        Handle h_tbl = hs.create(a[2]);
        Handle h_key = hs.create(a[3]);
        Handle h_init = hs.create(a[4]);
        size_t idx = hashx_index(h_hash.get(), h_key.get(), h_tbl.get(), "hashx-create-handle!");
        auto* bkts = hashx_buckets(h_tbl.get(), "hashx-create-handle!");
        size_t sz = bkts->size();
        Handle h_head = hs.create((*bkts)[idx]);
        SCM h = call2(h_assoc.get(), h_key.get(), h_head.get());
        if (is_pair(h)) return h;
        if (!h.is_false()) wrong_type_arg("hashx-create-handle!", 2, h, "pair or #f");
        bkts = hashx_buckets(h_tbl.get(), "hashx-create-handle!");
        if (bkts->size() != sz || (*bkts)[idx] != h_head.get()) {
            size_t sz2 = bkts->size();
            idx = hashx_index(h_hash.get(), h_key.get(), h_tbl.get(), "hashx-create-handle!");
            bkts = hashx_buckets(h_tbl.get(), "hashx-create-handle!");
            SCM h2 = call2(h_assoc.get(), h_key.get(), (*bkts)[idx]);
            if (is_pair(h2)) return h2;
            if (!h2.is_false()) wrong_type_arg("hashx-create-handle!", 2, h2, "pair or #f");
            bkts = hashx_buckets(h_tbl.get(), "hashx-create-handle!");
            if (bkts->size() != sz2 || idx >= bkts->size()) {
                idx = hashx_index(h_hash.get(), h_key.get(), h_tbl.get(), "hashx-create-handle!");
                bkts = hashx_buckets(h_tbl.get(), "hashx-create-handle!");
            }
        }
        size_t idx_sz = bkts->size();
        Handle h_entry = hs.create(cons(h_key, h_init));
        Handle h_bkt = hs.create(SCM_EOL);
        for (;;) {
            bkts = hashx_buckets(h_tbl.get(), "hashx-create-handle!");
            if (bkts->empty()) out_of_range("hashx-create-handle!", h_tbl.get());
            if (bkts->size() != idx_sz || idx >= bkts->size()) {
                idx_sz = bkts->size();
                idx = hashx_index(h_hash.get(), h_key.get(), h_tbl.get(), "hashx-create-handle!");
                bkts = hashx_buckets(h_tbl.get(), "hashx-create-handle!");
                if (bkts->empty()) out_of_range("hashx-create-handle!", h_tbl.get());
                if (bkts->size() != idx_sz || idx >= bkts->size()) continue;
            }
            uint64_t ep0 = is_hashtable(h_tbl.get()) ? as_obj<HashTableObj>(h_tbl.get())->structural_epoch : 0;
            h_bkt.set((*bkts)[idx]);
            SCM cell = cons(h_entry, h_bkt);
            bkts = hashx_buckets(h_tbl.get(), "hashx-create-handle!");
            if (bkts->size() == idx_sz && idx < bkts->size() &&
                (!is_hashtable(h_tbl.get()) || as_obj<HashTableObj>(h_tbl.get())->structural_epoch == ep0) &&
                (*bkts)[idx] == h_bkt.get()) {
                gc_store_vec(heap_, h_tbl.get().to_obj(), *bkts, idx, cell);
                if (is_hashtable(h_tbl.get())) {
                    auto* ht = as_obj<HashTableObj>(h_tbl.get());
                    tag_obarray_pairs(ht, cell, h_entry.get());
                    ht->record_insert();
                    if (ht->is_module_obarray) notify_module_sym_change(h_key.get());
                    hashx_rehash(h_tbl, h_hash, "hashx-create-handle!");
                }
                return h_entry.get();
            }
            idx_sz = 0;
        }
    });
    define_proc("hashx-ref", 4, 1, false, [this, hashx_buckets, hashx_validate, hashx_index](const SCM* a, size_t nargs) -> SCM {
        SCM dflt_in = (nargs >= 5 && !a[4].is_undefined()) ? a[4] : SCM_BOOL_F;
        if (hashx_validate(a, "hashx-ref")->empty()) return dflt_in;
        HandleScope hs(heap_);
        Handle h_hash = hs.create(a[0]);
        Handle h_assoc = hs.create(a[1]);
        Handle h_tbl = hs.create(a[2]);
        Handle h_key = hs.create(a[3]);
        Handle h_dflt = hs.create(dflt_in);
        size_t idx = hashx_index(h_hash.get(), h_key.get(), h_tbl.get(), "hashx-ref");
        auto* bkts = hashx_buckets(h_tbl.get(), "hashx-ref");
        SCM h = call2(h_assoc.get(), h_key.get(), (*bkts)[idx]);
        return is_pair(h) ? cdr(h) : h_dflt.get();
    });
    define_proc("hashx-set!", 5, 0, false, [this, hashx_buckets, hashx_validate, hashx_rehash, hashx_index](const SCM* a, size_t) -> SCM {
        hashx_validate(a, "hashx-set!");
        HandleScope hs(heap_);
        Handle h_hash = hs.create(a[0]);
        Handle h_assoc = hs.create(a[1]);
        Handle h_tbl = hs.create(a[2]);
        Handle h_key = hs.create(a[3]);
        Handle h_val = hs.create(a[4]);
        size_t idx = hashx_index(h_hash.get(), h_key.get(), h_tbl.get(), "hashx-set!");
        auto* bkts = hashx_buckets(h_tbl.get(), "hashx-set!");
        size_t sz = bkts->size();
        Handle h_head = hs.create((*bkts)[idx]);
        SCM h = call2(h_assoc.get(), h_key.get(), h_head.get());
        if (is_pair(h)) {
            Handle h_pair = hs.create(h);
            SCM old_v = cdr(h_pair.get());
            set_cdr(h_pair, h_val);
            if (is_hashtable(h_tbl.get()) && as_obj<HashTableObj>(h_tbl.get())->is_module_obarray) {
                notify_obarray_entry_change(*this, car(h_pair.get()), h_key.get(), old_v);
            }
            return h_val.get();
        }
        if (!h.is_false()) wrong_type_arg("hashx-set!", 2, h, "pair or #f");
        bkts = hashx_buckets(h_tbl.get(), "hashx-set!");
        if (bkts->size() != sz || (*bkts)[idx] != h_head.get()) {
            size_t sz2 = bkts->size();
            idx = hashx_index(h_hash.get(), h_key.get(), h_tbl.get(), "hashx-set!");
            bkts = hashx_buckets(h_tbl.get(), "hashx-set!");
            SCM h2 = call2(h_assoc.get(), h_key.get(), (*bkts)[idx]);
            if (is_pair(h2)) {
                Handle h_pair2 = hs.create(h2);
                SCM old_v = cdr(h_pair2.get());
                set_cdr(h_pair2, h_val);
                if (is_hashtable(h_tbl.get()) && as_obj<HashTableObj>(h_tbl.get())->is_module_obarray) {
                    notify_obarray_entry_change(*this, car(h_pair2.get()), h_key.get(), old_v);
                }
                return h_val.get();
            }
            if (!h2.is_false()) wrong_type_arg("hashx-set!", 2, h2, "pair or #f");
            bkts = hashx_buckets(h_tbl.get(), "hashx-set!");
            if (bkts->size() != sz2 || idx >= bkts->size()) {
                idx = hashx_index(h_hash.get(), h_key.get(), h_tbl.get(), "hashx-set!");
                bkts = hashx_buckets(h_tbl.get(), "hashx-set!");
            }
        }
        size_t idx_sz = bkts->size();
        Handle h_entry = hs.create(cons(h_key, h_val));
        Handle h_bkt = hs.create(SCM_EOL);
        for (;;) {
            bkts = hashx_buckets(h_tbl.get(), "hashx-set!");
            if (bkts->empty()) out_of_range("hashx-set!", h_tbl.get());
            if (bkts->size() != idx_sz || idx >= bkts->size()) {
                idx_sz = bkts->size();
                idx = hashx_index(h_hash.get(), h_key.get(), h_tbl.get(), "hashx-set!");
                bkts = hashx_buckets(h_tbl.get(), "hashx-set!");
                if (bkts->empty()) out_of_range("hashx-set!", h_tbl.get());
                if (bkts->size() != idx_sz || idx >= bkts->size()) continue;
            }
            uint64_t ep0 = is_hashtable(h_tbl.get()) ? as_obj<HashTableObj>(h_tbl.get())->structural_epoch : 0;
            h_bkt.set((*bkts)[idx]);
            SCM cell = cons(h_entry, h_bkt);
            bkts = hashx_buckets(h_tbl.get(), "hashx-set!");
            if (bkts->size() == idx_sz && idx < bkts->size() &&
                (!is_hashtable(h_tbl.get()) || as_obj<HashTableObj>(h_tbl.get())->structural_epoch == ep0) &&
                (*bkts)[idx] == h_bkt.get()) {
                gc_store_vec(heap_, h_tbl.get().to_obj(), *bkts, idx, cell);
                if (is_hashtable(h_tbl.get())) {
                    auto* ht = as_obj<HashTableObj>(h_tbl.get());
                    tag_obarray_pairs(ht, cell, h_entry.get());
                    ht->record_insert();
                    if (ht->is_module_obarray) notify_module_sym_change(h_key.get());
                    hashx_rehash(h_tbl, h_hash, "hashx-set!");
                }
                return h_val.get();
            }
            idx_sz = 0;
        }
    });
    define_proc("hashx-remove!", 4, 0, false, [this, hashx_buckets, hashx_validate, hashx_index](const SCM* a, size_t) -> SCM {
        // (hashx-remove! hash assoc table key)
        if (hashx_validate(a, "hashx-remove!")->empty()) return SCM_BOOL_F;
        HandleScope hs(heap_);
        Handle h_hash = hs.create(a[0]);
        Handle h_assoc = hs.create(a[1]);
        Handle h_tbl = hs.create(a[2]);
        Handle h_key = hs.create(a[3]);
        size_t idx = hashx_index(h_hash.get(), h_key.get(), h_tbl.get(), "hashx-remove!");
        auto* bkts = hashx_buckets(h_tbl.get(), "hashx-remove!");
        size_t sz = bkts->size();
        SCM h = call2(h_assoc.get(), h_key.get(), (*bkts)[idx]);
        if (h.is_false()) return SCM_BOOL_F;
        Handle h_found = hs.create(h);
        bkts = hashx_buckets(h_tbl.get(), "hashx-remove!");
        if (bkts->size() != sz) {
            idx = hashx_index(h_hash.get(), h_key.get(), h_tbl.get(), "hashx-remove!");
            bkts = hashx_buckets(h_tbl.get(), "hashx-remove!");
        }
        SCM prev = SCM_EOL, cur = (*bkts)[idx], slow = cur;
        size_t step = 0;
        while (is_pair(cur)) {
            if (car(cur) == h_found.get()) {
                if (prev.is_null()) {
                    gc_store_vec(heap_, h_tbl.get().to_obj(), *bkts, idx, cdr(cur));
                } else {
                    Handle h_prev = hs.create(prev);
                    Handle h_nxt = hs.create(cdr(cur));
                    set_cdr(h_prev, h_nxt);
                }
                if (is_hashtable(h_tbl.get())) {
                    auto* ht = as_obj<HashTableObj>(h_tbl.get());
                    if (ht->count > 0) --ht->count;
                    ++ht->structural_epoch;
                    if (ht->is_module_obarray) {
                        SCM entry_key = is_pair(h_found.get()) ? car(h_found.get()) : h_key.get();
                        SCM old_val = is_pair(h_found.get()) ? cdr(h_found.get()) : SCM_BOOL_F;
                        notify_obarray_entry_change(*this, entry_key, h_key.get(), old_val);
                    }
                }
                return h_found.get();
            }
            prev = cur;
            cur = cdr(cur);
            if (++step > 0 && cur == slow) break;
            if ((step & 1) == 0 && is_pair(slow)) slow = cdr(slow);
        }
        return SCM_BOOL_F;
    });

    // Pure C++ leaf helper for call/cc-reentrant Scheme hash-for-each / hash-fold /
    // hash-for-each-handle / hash-map->list / hash-count (installed in init_core_ho_scheme_prims).
    define_proc("%hash-snapshot-handles", 4, 0, false, [this](const SCM* a, size_t) -> SCM {
        // (%hash-snapshot-handles fn table subr-str include-non-pair?)
        std::string sname = is_string(a[2]) ? as_obj<StringObj>(a[2])->to_std_string() : std::string("hash");
        int tbl_pos = (sname == "hash-fold") ? 3 : 2;
        if (!is_procedure(a[0])) wrong_type_arg(sname.c_str(), 1, a[0], "procedure");
        auto get_bkts = [&](SCM t) -> GcVec* {
            return get_table_buckets(t, sname.c_str(), tbl_pos);
        };
        get_bkts(a[1]);
        bool include_non_pair = a[3].is_true();
        HandleScope hs(heap_);
        Handle h_tbl = hs.create(a[1]);
        Handle head = hs.create(SCM_EOL);
        Handle tail = hs.create(SCM_EOL);
        Handle cur = hs.create(SCM_EOL);
        Handle slow = hs.create(SCM_EOL);
        Handle h_e = hs.create(SCM_EOL);
        Handle h_cell = hs.create(SCM_EOL);
        for (size_t bi = 0; ; ++bi) {
            auto* bkts = get_bkts(h_tbl.get());
            if (bi >= bkts->size()) break;
            cur.set((*bkts)[bi]);
            slow.set(cur.get());
            size_t step = 0;
            while (is_pair(cur.get())) {
                h_e.set(car(cur.get()));
                if (include_non_pair || is_pair(h_e.get())) {
                    h_cell.set(cons(h_e, SCM_EOL_R));
                    if (head.get().is_null()) { head.set(h_cell.get()); tail.set(h_cell.get()); }
                    else { set_cdr(tail, h_cell); tail.set(h_cell.get()); }
                }
                cur.set(cdr(cur.get()));
                if (++step > 0 && cur.get() == slow.get()) break;
                if ((step & 1) == 0 && is_pair(slow.get())) slow.set(cdr(slow.get()));
            }
        }
        return head.get();
    });

    auto hash_clear_raw = [](const SCM* a, size_t) -> SCM {
        if (is_hashtable(a[0])) [[likely]] {
            auto* ht = as_obj<HashTableObj>(a[0]);
            if (ht->count != 0) {
                ht->buckets.fill(vm().heap(), ht, SCM_EOL);
                ht->count = 0;
                ++ht->structural_epoch;
                if (ht->is_module_obarray) {
                    auto& v = vm();
                    bool is_root_ob = false;
                    if (v.module_system_booted && is_variable(v.the_root_module_var)) {
                        SCM rm = as_obj<VariableObj>(v.the_root_module_var)->value;
                        if (auto rmv = ModuleView::try_from(v, rm); rmv && rmv->obarray() == a[0]) {
                            is_root_ob = true;
                        }
                    }
                    v.invalidate_module_graph(is_root_ob);
                }
            }
            return SCM_UNSPECIFIED;
        }
        if (is_vector(a[0])) {
            auto* vo = as_obj<VectorObj>(a[0]);
            vo->elts.fill(vm().heap(), vo, SCM_EOL);
            return SCM_UNSPECIFIED;
        }
        if (is_weak_vector(a[0])) {
            auto* wv = as_obj<WeakVectorObj>(a[0]);
            wv->elts.fill(vm().heap(), wv, SCM_EOL);
            return SCM_UNSPECIFIED;
        }
        vm().wrong_type_arg("hash-clear!", 1, a[0], "hash table");
    };
    if (SCM p = define_proc("hash-clear!", 1, 0, false, hash_clear_raw); is_subr(p)) {
        as_obj<SubrObj>(p)->raw_fn = hash_clear_raw;
    }
}

} // namespace guile
