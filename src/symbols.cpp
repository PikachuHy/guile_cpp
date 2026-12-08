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
#include <cctype>

namespace guile {

SCM VM::make_symbol(std::string_view name) {
    auto it = symbol_table.find(name);
    if (it != symbol_table.end()) {
        return it->second;
    }
    std::string key(name);
    uint64_t h = scm_hash_string(name);
    SCM sym = heap_.alloc_scm<SymbolObj>(key, h, true);
    // Reentrancy-safe emplace: if a SMOB finalizer triggered during alloc_scm interned the
    // same name, return the canonical tabled symbol instead of an orphaned duplicate!
    auto [ins_it, _] = symbol_table.emplace(std::move(key), sym);
    return ins_it->second;
}

SCM VM::make_uninterned_symbol(std::string_view name) {
    // Mix a monotonic sequence counter into uninterned symbols' hash so N same-named
    // uninterned symbols distribute across hashq buckets instead of colliding O(N^2)!
    uint64_t h = scm_hash_string(name) ^ (++uninterned_sym_seq_ * 0x9e3779b97f4a7c15ULL);
    return heap_.alloc_scm<SymbolObj>(std::string(name), h, false);
}

SCM VM::make_keyword(SCM sym) {
    if (!is_symbol(sym)) wrong_type_arg("symbol->keyword", 1, sym, "symbol");
    auto* so = as_obj<SymbolObj>(sym);
    if (!so->interned) {
        sym = make_symbol(so->name);
        so = as_obj<SymbolObj>(sym);
    }
    if (so->keyword.is_false()) {
        HandleScope hs(heap_);
        Handle h_sym = hs.create(sym);
        SCM kw = heap_.alloc_scm<KeywordObj>(h_sym.get());
        so = as_obj<SymbolObj>(h_sym.get());
        so->keyword.set(heap_, so, kw);
    }
    return so->keyword;
}

SCM VM::make_keyword(std::string_view name) {
    return make_keyword(make_symbol(name));
}

void VM::init_symbols() {
    define_proc("symbol?", 1, 0, false, [](const SCM* args, size_t) -> SCM {
        return SCM::from_bool(is_symbol(args[0]));
    });

    define_proc("symbol-interned?", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_symbol(args[0])) wrong_type_arg("symbol-interned?", 1, args[0], "symbol");
        return SCM::from_bool(as_obj<SymbolObj>(args[0])->interned);
    });

    define_proc("make-symbol", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_string(args[0])) wrong_type_arg("make-symbol", 1, args[0], "string");
        PinnedStringView pinned(args[0]);
        return make_uninterned_symbol(pinned.view());
    });

    auto sym_to_str_raw = [](const SCM* args, size_t) -> SCM {
        if (!is_symbol(args[0])) vm().wrong_type_arg("symbol->string", 1, args[0], "symbol");
        return vm().make_string(as_obj<SymbolObj>(args[0])->name, true);
    };
    if (SCM p = define_proc("symbol->string", 1, 0, false, sym_to_str_raw); is_subr(p)) {
        as_obj<SubrObj>(p)->raw_fn = sym_to_str_raw;
    }

    auto str_to_sym_raw = [](const SCM* args, size_t) -> SCM {
        if (!is_string(args[0])) vm().wrong_type_arg("string->symbol", 1, args[0], "string");
        PinnedStringView pinned(args[0]);
        return vm().make_symbol(pinned.view());
    };
    if (SCM p = define_proc("string->symbol", 1, 0, false, str_to_sym_raw); is_subr(p)) {
        as_obj<SubrObj>(p)->raw_fn = str_to_sym_raw;
    }

    define_proc("string-ci->symbol", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_string(args[0])) wrong_type_arg("string-ci->symbol", 1, args[0], "string");
        std::string s = as_obj<StringObj>(args[0])->to_std_string();
        if (read_opts.case_insensitive) {
            for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return make_symbol(s);
    });

    define_proc("symbol-hash", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_symbol(args[0])) wrong_type_arg("symbol-hash", 1, args[0], "symbol");
        return make_uinteger(as_obj<SymbolObj>(args[0])->hash);
    });

    define_proc("gensym", 0, 1, false, [this](const SCM* args, size_t nargs) -> SCM {
        std::string prefix = " g";
        if (nargs >= 1 && !args[0].is_undefined()) {
            if (!is_string(args[0])) wrong_type_arg("gensym", 1, args[0], "string");
            prefix = as_obj<StringObj>(args[0])->to_std_string();
        }
        std::string name = prefix + std::to_string(++gensym_counter);
        return make_uninterned_symbol(name);
    });

    define_proc("symbol-append", 0, 0, true, [this](const SCM* args, size_t nargs) -> SCM {
        std::string res;
        SCM lst = nargs > 0 ? args[0] : SCM_EOL;
        int pos = 1;
        while (is_pair(lst)) {
            SCM s = car(lst);
            if (!is_symbol(s)) wrong_type_arg("symbol-append", pos, s, "symbol");
            res += as_obj<SymbolObj>(s)->name;
            lst = cdr(lst);
            ++pos;
        }
        return make_symbol(res);
    });

    // Deprecated Guile symbol property slots (used by boot-9!)
    define_proc("symbol-fref", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_symbol(args[0])) wrong_type_arg("symbol-fref", 1, args[0], "symbol");
        return as_obj<SymbolObj>(args[0])->fref;
    });
    define_proc("symbol-pref", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_symbol(args[0])) wrong_type_arg("symbol-pref", 1, args[0], "symbol");
        return as_obj<SymbolObj>(args[0])->pref;
    });
    define_proc("symbol-fset!", 2, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_symbol(args[0])) wrong_type_arg("symbol-fset!", 1, args[0], "symbol");
        auto* s = as_obj<SymbolObj>(args[0]);
        s->fref.set(heap_, s, args[1]);
        return SCM_UNSPECIFIED;
    });
    define_proc("symbol-pset!", 2, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_symbol(args[0])) wrong_type_arg("symbol-pset!", 1, args[0], "symbol");
        auto* s = as_obj<SymbolObj>(args[0]);
        s->pref.set(heap_, s, args[1]);
        return SCM_UNSPECIFIED;
    });

    // Keywords
    define_proc("keyword?", 1, 0, false, [](const SCM* args, size_t) -> SCM {
        return SCM::from_bool(is_keyword(args[0]));
    });
    define_proc("symbol->keyword", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        return make_keyword(args[0]);
    });
    define_proc("keyword->symbol", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_keyword(args[0])) wrong_type_arg("keyword->symbol", 1, args[0], "keyword");
        return as_obj<KeywordObj>(args[0])->symbol;
    });
    define_proc("make-keyword-from-dash-symbol", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_symbol(args[0])) wrong_type_arg("make-keyword-from-dash-symbol", 1, args[0], "symbol");
        const std::string& nm = as_obj<SymbolObj>(args[0])->name;
        if (nm.empty() || nm[0] != '-') {
            wrong_type_arg("make-keyword-from-dash-symbol", 1, args[0], "dash symbol");
        }
        return make_keyword(make_symbol(nm.substr(1)));
    });
    define_proc("keyword-dash-symbol", 1, 0, false, [this](const SCM* args, size_t) -> SCM {
        if (!is_keyword(args[0])) wrong_type_arg("keyword-dash-symbol", 1, args[0], "keyword");
        SCM sym = as_obj<KeywordObj>(args[0])->symbol;
        std::string dash;
        dash.reserve(1 + as_obj<SymbolObj>(sym)->name.size());
        dash.push_back('-');
        dash.append(as_obj<SymbolObj>(sym)->name);
        return make_symbol(dash);
    });
}

} // namespace guile
