#include "guile_cpp/vm.hpp"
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
    if (is_keyword(obj)) h = as_obj<KeywordObj>(obj)->symbol.bits ^ 0x9e3779b97f4a7c15ULL;
    else if (is_symbol(obj)) h = as_obj<SymbolObj>(obj)->hash;
    h ^= (h >> 33);
    h *= 0xff51afd7ed558ccdULL;
    h ^= (h >> 33);
    return h % n;
}

uint64_t scm_ihashv(SCM obj, uint64_t n) {
    if (n == 0) return 0;
    if (is_real_obj(obj)) {
        double d = as_obj<RealObj>(obj)->val;
        if (d == 0.0) d = 0.0;
        uint64_t bits = 0;
        std::memcpy(&bits, &d, sizeof(bits));
        return (bits ^ (bits >> 32)) % n;
    }
    if (is_bignum(obj)) {
        return mpz_get_ui(as_obj<BignumObj>(obj)->val) % n;
    }
    if (is_fraction(obj)) {
        auto* f = as_obj<FractionObj>(obj);
        return (scm_ihashv(f->num, n) * 31 + scm_ihashv(f->den, n)) % n;
    }
    if (is_complex_obj(obj)) {
        auto* c = as_obj<ComplexObj>(obj);
        if (c->imag == 0.0) {
            double d = (c->real == 0.0) ? 0.0 : c->real;
            uint64_t bits = 0;
            std::memcpy(&bits, &d, sizeof(bits));
            return (bits ^ (bits >> 32)) % n;
        }
        uint64_t b1 = 0, b2 = 0;
        std::memcpy(&b1, &c->real, sizeof(b1));
        std::memcpy(&b2, &c->imag, sizeof(b2));
        return (b1 ^ (b2 * 31)) % n;
    }
    return scm_ihashq(obj, n);
}

static uint64_t hash_equal_rec(SCM obj, int depth) {
    if (depth > 20) return 0x55555555ULL;
    if (is_string(obj)) return scm_hash_string(as_obj<StringObj>(obj)->view());
    if (is_symbol(obj)) return as_obj<SymbolObj>(obj)->hash;
    if (is_pair(obj)) {
        return hash_equal_rec(car(obj), depth + 1) * 31 + hash_equal_rec(cdr(obj), depth + 1) + 7;
    }
    if (is_vector(obj)) {
        auto* v = as_obj<VectorObj>(obj);
        uint64_t h = v->elts.size();
        size_t lim = std::min<size_t>(v->elts.size(), 16);
        for (size_t i = 0; i < lim; ++i) {
            h = h * 31 + hash_equal_rec(v->elts[i], depth + 1);
        }
        return h;
    }
    if (is_weak_vector(obj)) {
        auto* v = as_obj<WeakVectorObj>(obj);
        uint64_t h = v->elts.size();
        size_t lim = std::min<size_t>(v->elts.size(), 16);
        for (size_t i = 0; i < lim; ++i) {
            h = h * 31 + hash_equal_rec(v->elts[i], depth + 1);
        }
        return h;
    }
    if (is_charset(obj)) {
        auto* cs = as_obj<CharSetObj>(obj);
        return scm_hash_string(std::string_view(reinterpret_cast<const char*>(cs->bits), sizeof(cs->bits)));
    }
    if (is_values(obj)) {
        return hash_equal_rec(as_obj<ValuesObj>(obj)->values, depth + 1) ^ 0x12345678ULL;
    }
    if (obj.is_heap()) {
        // Numbers and keywords have value-based scm_ihashv; other heap objects
        // (SMOBs, structs, GOOPS instances, arrays, ports, etc.) may have custom
        // or structural equal?, so never hash by pointer address (matches Guile 1.8.8).
        if (is_number(obj) || is_keyword(obj)) {
            return scm_ihashv(obj, UINT64_MAX);
        }
        return 263ULL;
    }
    return scm_ihashv(obj, UINT64_MAX);
}

uint64_t scm_ihash(SCM obj, uint64_t n) {
    if (n == 0) return 0;
    return hash_equal_rec(obj, 0) % n;
}

static size_t next_prime_bucket_size(size_t n) {
    static const size_t primes[] = {
        31, 61, 113, 223, 431, 883, 1759, 3517, 7039, 14083,
        28181, 56377, 112757, 225527, 451057, 902119, 1804247, 3608503
    };
    for (size_t p : primes) {
        if (p >= n) return p;
    }
    return n | 1;
}

SCM VM::make_hashtable(size_t nbuckets, WeakKind weak) {
    return heap_.alloc_scm<HashTableObj>(next_prime_bucket_size(nbuckets), weak);
}

static void rehash_table(HashTableObj* ht, int mode) {
    size_t new_n = next_prime_bucket_size(ht->buckets.size() + 1);
    std::vector<SCM> nb(new_n, SCM_EOL);
    for (SCM b : ht->buckets) {
        SCM cur = b;
        while (is_pair(cur)) {
            SCM nxt = cdr(cur);
            SCM entry = car(cur);
            SCM k = car(entry);
            uint64_t idx = (mode == 1) ? scm_ihashq(k, new_n)
                         : (mode == 2) ? scm_ihashv(k, new_n)
                                       : scm_ihash(k, new_n);
            set_cdr(cur, nb[idx]);
            nb[idx] = cur;
            cur = nxt;
        }
    }
    ht->buckets.swap(nb);
}

static bool key_match(SCM a, SCM b, int mode) {
    if (mode == 1) {
        if (a == b) return true;
        if (is_keyword(a) && is_keyword(b)) return as_obj<KeywordObj>(a)->symbol == as_obj<KeywordObj>(b)->symbol;
        return false;
    }
    if (mode == 2) return scm_eqv(a, b);
    return scm_equal(a, b);
}

static uint64_t key_hash(SCM k, size_t n, int mode) {
    if (mode == 1) return scm_ihashq(k, n);
    if (mode == 2) return scm_ihashv(k, n);
    return scm_ihash(k, n);
}

static std::vector<SCM>* get_table_buckets(SCM table, const char* subr) {
    if (is_hashtable(table)) return &as_obj<HashTableObj>(table)->buckets;
    if (is_weak_vector(table)) return &as_obj<WeakVectorObj>(table)->elts;
    if (is_vector(table)) return &as_obj<VectorObj>(table)->elts;
    vm().wrong_type_arg(subr, 1, table, "hash table");
}

SCM hash_get_handle(SCM table, SCM key, int mode) {
    auto* buckets = get_table_buckets(table, "hash-get-handle");
    if (buckets->empty()) return SCM_BOOL_F;
    uint64_t idx = key_hash(key, buckets->size(), mode);
    SCM cur = (*buckets)[idx];
    while (is_pair(cur)) {
        SCM entry = car(cur);
        if (is_pair(entry) && key_match(car(entry), key, mode)) return entry;
        cur = cdr(cur);
    }
    return SCM_BOOL_F;
}

SCM hash_create_handle(SCM table, SCM key, SCM init, int mode) {
    auto* buckets = get_table_buckets(table, "hash-create-handle!");
    if (buckets->empty()) vm().out_of_range("hash-create-handle!", table);
    uint64_t idx = key_hash(key, buckets->size(), mode);
    SCM cur = (*buckets)[idx];
    while (is_pair(cur)) {
        SCM entry = car(cur);
        if (is_pair(entry) && key_match(car(entry), key, mode)) return entry;
        cur = cdr(cur);
    }
    SCM entry = vm().cons(key, init);
    (*buckets)[idx] = vm().cons(entry, (*buckets)[idx]);
    if (is_hashtable(table)) {
        auto* ht = as_obj<HashTableObj>(table);
        ++ht->count;
        if (ht->count > ht->buckets.size() * 9 / 10) {
            rehash_table(ht, mode);
        }
    }
    if (mode == 1) ++vm().module_epoch;
    return entry;
}

SCM hash_ref(SCM table, SCM key, SCM dflt, int mode) {
    SCM h = hash_get_handle(table, key, mode);
    return is_pair(h) ? cdr(h) : dflt;
}

SCM hash_set(SCM table, SCM key, SCM val, int mode) {
    SCM h = hash_create_handle(table, key, val, mode);
    set_cdr(h, val);
    if (mode == 1) ++vm().module_epoch;
    return val;
}

SCM hash_remove(SCM table, SCM key, int mode) {
    auto* buckets = get_table_buckets(table, "hash-remove!");
    if (buckets->empty()) return SCM_BOOL_F;
    uint64_t idx = key_hash(key, buckets->size(), mode);
    SCM prev = SCM_EOL;
    SCM cur = (*buckets)[idx];
    while (is_pair(cur)) {
        SCM entry = car(cur);
        if (is_pair(entry) && key_match(car(entry), key, mode)) {
            if (prev.is_null()) (*buckets)[idx] = cdr(cur);
            else set_cdr(prev, cdr(cur));
            if (is_hashtable(table) && as_obj<HashTableObj>(table)->count > 0) --as_obj<HashTableObj>(table)->count;
            if (mode == 1) ++vm().module_epoch;
            return entry;
        }
        prev = cur;
        cur = cdr(cur);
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

    auto reg_make_ht = [this](const char* name, WeakKind wk) {
        define_proc(name, 0, 1, false, [this, name, wk](const SCM* a, size_t nargs) -> SCM {
            int64_t n = 31;
            if (nargs >= 1 && !a[0].is_undefined()) {
                n = scm_to_int64(a[0], name, 1);
                if (n < 0) out_of_range(name, a[0]);
            }
            return make_hashtable(static_cast<size_t>(n), wk);
        });
    };
    reg_make_ht("make-hash-table", WeakKind::None);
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

    auto reg_ht_ops = [this](const std::string& pfx, int mode) {
        define_proc(pfx + "-get-handle", 2, 0, false, [mode](const SCM* a, size_t) -> SCM {
            return hash_get_handle(a[0], a[1], mode);
        });
        define_proc(pfx + "-create-handle!", 3, 0, false, [mode](const SCM* a, size_t) -> SCM {
            return hash_create_handle(a[0], a[1], a[2], mode);
        });
        define_proc(pfx + "-ref", 2, 1, false, [mode](const SCM* a, size_t nargs) -> SCM {
            SCM dflt = (nargs >= 3 && !a[2].is_undefined()) ? a[2] : SCM_BOOL_F;
            return hash_ref(a[0], a[1], dflt, mode);
        });
        define_proc(pfx + "-set!", 3, 0, false, [mode](const SCM* a, size_t) -> SCM {
            return hash_set(a[0], a[1], a[2], mode);
        });
        define_proc(pfx + "-remove!", 2, 0, false, [mode](const SCM* a, size_t) -> SCM {
            return hash_remove(a[0], a[1], mode);
        });
    };
    reg_ht_ops("hash",  0);
    reg_ht_ops("hashq", 1);
    reg_ht_ops("hashv", 2);

    // Custom hashx-* operations
    define_proc("hashx-get-handle", 4, 0, false, [this](const SCM* a, size_t) -> SCM {
        // (hashx-get-handle hash assoc table key)
        if (!is_hashtable(a[2])) wrong_type_arg("hashx-get-handle", 3, a[2], "hash table");
        auto* ht = as_obj<HashTableObj>(a[2]);
        SCM idx_scm = call2(a[0], a[3], make_uinteger(ht->buckets.size()));
        size_t idx = static_cast<size_t>(scm_to_uint64(idx_scm, "hashx-get-handle", 1) % ht->buckets.size());
        return call2(a[1], a[3], ht->buckets[idx]);
    });
    define_proc("hashx-create-handle!", 5, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_hashtable(a[2])) wrong_type_arg("hashx-create-handle!", 3, a[2], "hash table");
        auto* ht = as_obj<HashTableObj>(a[2]);
        SCM idx_scm = call2(a[0], a[3], make_uinteger(ht->buckets.size()));
        size_t idx = static_cast<size_t>(scm_to_uint64(idx_scm, "hashx-create-handle!", 1) % ht->buckets.size());
        SCM h = call2(a[1], a[3], ht->buckets[idx]);
        if (h.is_true()) return h;
        SCM entry = cons(a[3], a[4]);
        ht->buckets[idx] = cons(entry, ht->buckets[idx]);
        ++ht->count;
        return entry;
    });
    define_proc("hashx-ref", 4, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        SCM dflt = (nargs >= 5 && !a[4].is_undefined()) ? a[4] : SCM_BOOL_F;
        if (!is_hashtable(a[2])) wrong_type_arg("hashx-ref", 3, a[2], "hash table");
        auto* ht = as_obj<HashTableObj>(a[2]);
        SCM idx_scm = call2(a[0], a[3], make_uinteger(ht->buckets.size()));
        size_t idx = static_cast<size_t>(scm_to_uint64(idx_scm, "hashx-ref", 1) % ht->buckets.size());
        SCM h = call2(a[1], a[3], ht->buckets[idx]);
        return is_pair(h) ? cdr(h) : dflt;
    });
    define_proc("hashx-set!", 5, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_hashtable(a[2])) wrong_type_arg("hashx-set!", 3, a[2], "hash table");
        auto* ht = as_obj<HashTableObj>(a[2]);
        SCM idx_scm = call2(a[0], a[3], make_uinteger(ht->buckets.size()));
        size_t idx = static_cast<size_t>(scm_to_uint64(idx_scm, "hashx-set!", 1) % ht->buckets.size());
        SCM h = call2(a[1], a[3], ht->buckets[idx]);
        if (is_pair(h)) { set_cdr(h, a[4]); return a[4]; }
        if (!h.is_false()) wrong_type_arg("hashx-set!", 2, h, "pair or #f");
        SCM entry = cons(a[3], a[4]);
        ht->buckets[idx] = cons(entry, ht->buckets[idx]);
        ++ht->count;
        if (ht->count > ht->buckets.size() * 9 / 10) {
            size_t new_n = next_prime_bucket_size(ht->buckets.size() + 1);
            std::vector<SCM> old_buckets;
            old_buckets.swap(ht->buckets);
            ht->buckets.assign(new_n, SCM_EOL);
            for (SCM b : old_buckets) {
                for (SCM p = b; is_pair(p); p = cdr(p)) {
                    SCM e = car(p);
                    if (!is_pair(e)) continue;
                    SCM ni = call2(a[0], car(e), make_uinteger(new_n));
                    size_t nidx = static_cast<size_t>(scm_to_uint64(ni, "hashx-set!", 1) % new_n);
                    ht->buckets[nidx] = cons(e, ht->buckets[nidx]);
                }
            }
        }
        return a[4];
    });
    define_proc("hashx-remove!", 4, 0, false, [this](const SCM* a, size_t) -> SCM {
        // (hashx-remove! hash assoc table key)
        if (!is_hashtable(a[2])) wrong_type_arg("hashx-remove!", 3, a[2], "hash table");
        auto* ht = as_obj<HashTableObj>(a[2]);
        SCM idx_scm = call2(a[0], a[3], make_uinteger(ht->buckets.size()));
        size_t idx = static_cast<size_t>(scm_to_uint64(idx_scm, "hashx-remove!", 1) % ht->buckets.size());
        SCM h = call2(a[1], a[3], ht->buckets[idx]);
        if (h.is_false()) return SCM_BOOL_F;
        SCM prev = SCM_EOL, cur = ht->buckets[idx];
        while (is_pair(cur)) {
            if (car(cur) == h) {
                if (prev.is_null()) ht->buckets[idx] = cdr(cur);
                else set_cdr(prev, cdr(cur));
                if (ht->count > 0) --ht->count;
                return h;
            }
            prev = cur;
            cur = cdr(cur);
        }
        return SCM_BOOL_F;
    });

    define_proc("hash-fold", 3, 0, false, [this](const SCM* a, size_t) -> SCM {
        // (hash-fold proc init table)
        if (!is_hashtable(a[2])) wrong_type_arg("hash-fold", 3, a[2], "hash table");
        auto* ht = as_obj<HashTableObj>(a[2]);
        SCM acc = a[1];
        // Snapshot entries so mutation during fold doesn't crash
        ScmRootVec entries(heap_);
        for (SCM b : ht->buckets) {
            SCM cur = b;
            while (is_pair(cur)) {
                entries.push_back(car(cur));
                cur = cdr(cur);
            }
        }
        for (size_t i = 0; i < entries.size(); ++i) {
            SCM e = entries[i];
            if (is_pair(e)) acc = call3(a[0], car(e), cdr(e), acc);
        }
        return acc;
    });

    define_proc("hash-for-each", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_hashtable(a[1])) wrong_type_arg("hash-for-each", 2, a[1], "hash table");
        auto* ht = as_obj<HashTableObj>(a[1]);
        ScmRootVec entries(heap_);
        for (SCM b : ht->buckets) {
            SCM cur = b;
            while (is_pair(cur)) { entries.push_back(car(cur)); cur = cdr(cur); }
        }
        for (size_t i = 0; i < entries.size(); ++i) {
            SCM e = entries[i];
            if (is_pair(e)) call2(a[0], car(e), cdr(e));
        }
        return SCM_UNSPECIFIED;
    });

    define_proc("hash-for-each-handle", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_hashtable(a[1])) wrong_type_arg("hash-for-each-handle", 2, a[1], "hash table");
        auto* ht = as_obj<HashTableObj>(a[1]);
        ScmRootVec entries(heap_);
        for (SCM b : ht->buckets) {
            SCM cur = b;
            while (is_pair(cur)) { entries.push_back(car(cur)); cur = cdr(cur); }
        }
        for (size_t i = 0; i < entries.size(); ++i) {
            call1(a[0], entries[i]);
        }
        return SCM_UNSPECIFIED;
    });

    define_proc("hash-map->list", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_hashtable(a[1])) wrong_type_arg("hash-map->list", 2, a[1], "hash table");
        auto* ht = as_obj<HashTableObj>(a[1]);
        ScmRootVec entries(heap_);
        for (SCM b : ht->buckets) {
            SCM cur = b;
            while (is_pair(cur)) { entries.push_back(car(cur)); cur = cdr(cur); }
        }
        SCM res = SCM_EOL;
        for (size_t i = 0; i < entries.size(); ++i) {
            SCM e = entries[i];
            if (is_pair(e)) res = cons(call2(a[0], car(e), cdr(e)), res);
        }
        return res;
    });

    define_proc("hash-clear!", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_hashtable(a[0])) wrong_type_arg("hash-clear!", 1, a[0], "hash table");
        auto* ht = as_obj<HashTableObj>(a[0]);
        for (SCM& b : ht->buckets) b = SCM_EOL;
        ht->count = 0;
        ++module_epoch;
        return SCM_UNSPECIFIED;
    });

    define_proc("hash-count", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        // (hash-count pred table)
        if (!is_hashtable(a[1])) wrong_type_arg("hash-count", 2, a[1], "hash table");
        auto* ht = as_obj<HashTableObj>(a[1]);
        int64_t cnt = 0;
        ScmRootVec entries(heap_);
        for (SCM b : ht->buckets) {
            SCM cur = b;
            while (is_pair(cur)) { entries.push_back(car(cur)); cur = cdr(cur); }
        }
        for (size_t i = 0; i < entries.size(); ++i) {
            SCM e = entries[i];
            if (is_pair(e) && call2(a[0], car(e), cdr(e)).is_true()) ++cnt;
        }
        return make_integer(cnt);
    });
}

} // namespace guile
