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
#include <cstdio>
#include <sstream>
#include <unordered_set>

namespace guile {

namespace {

// GC-rooted O(1) active-object set scoped per (port_bits, display_mode) so printing to
// an unrelated port or delegating GOOPS write -> display never causes false #0# markers.
struct PrintActiveSet {
    ScmRootVec rooted;
    std::unordered_set<uint64_t> set;
    uint64_t port_bits = 0;
    bool display_mode = false;
    int depth = 0;
    bool has_budget = false;
    size_t char_budget = 0;

    PrintActiveSet(Heap& h, uint64_t pbits, bool disp, bool budgeted = false, size_t budget = 0)
        : rooted(h), port_bits(pbits), display_mode(disp), has_budget(budgeted), char_budget(budget) {}
    bool contains(uint64_t bits) const noexcept { return set.count(bits) != 0; }
    bool over_budget(const PortObj* p) const noexcept {
        return has_budget && p->kind == PortKind::String && p->str_buf.size() > char_budget;
    }
    void push(SCM x) {
        if (set.insert(x.bits).second) {
            rooted.push_back(x);
        }
    }
    void pop_to(size_t saved) noexcept {
        while (rooted.size() > saved) {
            set.erase(rooted.back().bits);
            rooted.pop_back();
        }
    }
};

thread_local PrintActiveSet* g_active_print = nullptr;
thread_local int g_reentrant_print_depth = 0;

struct ActiveGuard {
    PrintActiveSet& v;
    size_t saved;
    explicit ActiveGuard(PrintActiveSet& vec) noexcept : v(vec), saved(vec.rooted.size()) {}
    ~ActiveGuard() noexcept { v.pop_to(saved); }
};

static inline void port_put_int64(PortObj* p, int64_t val) {
    char buf[24];
    char* end = buf + sizeof(buf);
    char* cur = end;
    uint64_t u = (val < 0) ? (0ULL - static_cast<uint64_t>(val)) : static_cast<uint64_t>(val);
    do {
        *--cur = static_cast<char>('0' + (u % 10));
        u /= 10;
    } while (u != 0);
    if (val < 0) *--cur = '-';
    port_puts(p, std::string_view(cur, static_cast<size_t>(end - cur)));
}

void print_obj(SCM obj, SCM port_scm, PortObj* p, bool display_mode, int depth, PrintActiveSet& active) {
    if (active.over_budget(p)) return;
    vm().check_c_stack();
    if (depth > 1000) {
        port_puts(p, "...");
        return;
    }
    struct DepthGuard {
        int& cur;
        int prev;
        DepthGuard(int& c, int next) noexcept : cur(c), prev(c) { cur = next; }
        ~DepthGuard() noexcept { cur = prev; }
    } dguard(active.depth, depth);

    if (obj.is_fixnum()) {
        port_put_int64(p, obj.to_fixnum());
        return;
    }
    if (obj == SCM_BOOL_F) { port_puts(p, "#f"); return; }
    if (obj == SCM_BOOL_T) { port_puts(p, "#t"); return; }
    if (obj == SCM_EOL) { port_puts(p, "()"); return; }
    if (obj == SCM_EOF) { port_puts(p, "#<eof>"); return; }
    if (obj == SCM_UNDEFINED) { port_puts(p, "#<undefined>"); return; }
    if (obj == SCM_UNSPECIFIED) { port_puts(p, "#<unspecified>"); return; }
    if (obj.is_char()) {
        uint32_t ch = obj.to_char();
        if (display_mode) {
            port_putc(p, static_cast<char>(ch));
        } else {
            port_puts(p, "#\\");
            const char* nm = char_to_name(ch);
            if (nm) {
                port_puts(p, nm);
            } else if (ch >= 33 && ch < 127) {
                port_putc(p, static_cast<char>(ch));
            } else {
                char buf[16];
                std::snprintf(buf, sizeof(buf), "%03o", ch & 0xFF);
                port_puts(p, buf);
            }
        }
        return;
    }

    if (!obj.is_heap()) {
        port_puts(p, "#<unknown>");
        return;
    }

    // Root `obj` and `port_scm` for the entire duration of printing so soft-port /
    // custom-printer callbacks can never collect leaf objects (Symbol, Keyword, BitVector,
    // Port, Subr, Smob) while print_obj is iterating their fields.
    HandleScope obj_hs(vm().heap());
    Handle h_obj_root = obj_hs.create(obj);
    Handle h_port_root = obj_hs.create(port_scm);
    (void)h_obj_root;
    (void)h_port_root;

    Obj* o = obj.to_obj();
    switch (o->tag) {
    case ObjTag::Pair: {
        if (active.contains(obj.bits)) {
            port_puts(p, "#0#");
            break;
        }
        ActiveGuard guard(active);
        port_putc(p, '(');
        Handle h_cur = obj_hs.create(obj);
        bool first = true;
        bool cyclic = false;
        int len = 0;
        while (is_pair(h_cur.get())) {
            if (active.over_budget(p)) return;
            if (!first && active.contains(h_cur.get().bits)) {
                port_puts(p, " . #0#");
                cyclic = true;
                break;
            }
            active.push(h_cur.get());
            if (!first) port_putc(p, ' ');
            first = false;
            if (++len > 1000000) { port_puts(p, "..."); cyclic = true; break; }
            print_obj(car(h_cur.get()), port_scm, p, display_mode, depth + 1, active);
            if (active.over_budget(p)) return;
            h_cur.set(cdr(h_cur.get()));
        }
        if (!h_cur.get().is_null() && !cyclic) {
            port_puts(p, " . ");
            print_obj(h_cur.get(), port_scm, p, display_mode, depth + 1, active);
        }
        port_putc(p, ')');
        break;
    }
    case ObjTag::Symbol: {
        auto* sym = static_cast<SymbolObj*>(o);
        if (display_mode) {
            port_puts(p, sym->name);
        } else {
            // Check if symbol needs #{...}# escaping
            bool needs_escape = sym->name.empty() || sym->name == "." || sym->name[0] == '#';
            if (!needs_escape) {
                const auto qmode = vm().print_opts.quote_keywordish_symbols;
                if (qmode == QuoteKeywordish::Always) {
                    if (sym->name.size() > 1 && (sym->name[0] == ':' || sym->name.back() == ':')) {
                        needs_escape = true;
                    }
                } else if (qmode == QuoteKeywordish::Reader) {
                    if (vm().read_opts.keywords == ReadKeywordStyle::Prefix && sym->name.size() > 1 && sym->name[0] == ':') {
                        needs_escape = true;
                    } else if (vm().read_opts.keywords == ReadKeywordStyle::Postfix && sym->name.size() > 1 && sym->name.back() == ':') {
                        needs_escape = true;
                    }
                }
            }
            bool ci = vm().read_opts.case_insensitive;
            for (unsigned char c : sym->name) {
                if (c <= 32 || c == '(' || c == ')' || c == '"' || c == ';' || c == '\'' || c == '`' || c == ',' ||
                    c == '#' || (ci && c >= 'A' && c <= 'Z')) {
                    needs_escape = true;
                    break;
                }
            }
            if (!needs_escape && scm_string_to_number(sym->name, 10).is_true()) {
                needs_escape = true;
            }
            if (needs_escape) {
                port_puts(p, "#{");
                for (size_t i = 0; i < sym->name.size(); ++i) {
                    if (sym->name[i] == '#') port_putc(p, '\\');
                    port_putc(p, sym->name[i]);
                }
                port_puts(p, "}#");
            } else {
                port_puts(p, sym->name);
            }
        }
        break;
    }
    case ObjTag::Keyword: {
        auto* kw = static_cast<KeywordObj*>(o);
        const std::string& nm = as_obj<SymbolObj>(kw->symbol)->name;
        port_puts(p, "#:");
        if (display_mode) {
            port_puts(p, nm);
        } else {
            bool needs_escape = nm.empty() || nm[0] == '#';
            bool ci = vm().read_opts.case_insensitive;
            for (unsigned char c : nm) {
                if (c <= 32 || c == '(' || c == ')' || c == '"' || c == ';' || c == '\'' || c == '`' || c == ',' ||
                    c == '#' || (ci && c >= 'A' && c <= 'Z')) {
                    needs_escape = true;
                    break;
                }
            }
            if (needs_escape) {
                port_puts(p, "#{");
                for (size_t i = 0; i < nm.size(); ++i) {
                    if (nm[i] == '#') port_putc(p, '\\');
                    port_putc(p, nm[i]);
                }
                port_puts(p, "}#");
            } else {
                port_puts(p, nm);
            }
        }
        break;
    }
    case ObjTag::String: {
        auto* so = static_cast<StringObj*>(o);
        // Pin shared_ptr<StringBuf> across port callbacks (which may invoke GC + StringBuf compaction)
        PinnedStringView buf_pin(so);
        std::string_view sv = buf_pin.view();
        if (display_mode) {
            if (active.has_budget && sv.size() > active.char_budget) {
                port_puts(p, sv.substr(0, active.char_budget + 1));
            } else {
                port_puts(p, sv);
            }
        } else {
            port_putc(p, '"');
            for (unsigned char c : sv) {
                if (active.over_budget(p)) return;
                if (c == '"' || c == '\\') {
                    port_putc(p, '\\');
                    port_putc(p, static_cast<char>(c));
                } else if (c == '\n' && vm().print_opts.escape_newlines) {
                    port_puts(p, "\\n");
                } else if (c == '\r') {
                    port_puts(p, "\\r");
                } else if (c == '\t') {
                    port_puts(p, "\\t");
                } else if (c == '\0') {
                    port_puts(p, "\\000");
                } else {
                    port_putc(p, static_cast<char>(c));
                }
            }
            port_putc(p, '"');
        }
        break;
    }
    case ObjTag::Vector: {
        if (active.contains(obj.bits)) {
            port_puts(p, "#0#");
            break;
        }
        ActiveGuard guard(active);
        active.push(obj);
        auto* v = static_cast<VectorObj*>(o);
        port_puts(p, "#(");
        for (size_t i = 0; i < v->elts.size(); ++i) {
            if (active.over_budget(p)) break;
            if (i > 0) port_putc(p, ' ');
            print_obj(v->elts[i], port_scm, p, display_mode, depth + 1, active);
        }
        port_putc(p, ')');
        break;
    }
    case ObjTag::WeakVector: {
        if (active.contains(obj.bits)) {
            port_puts(p, "#0#");
            break;
        }
        ActiveGuard guard(active);
        active.push(obj);
        auto* v = static_cast<WeakVectorObj*>(o);
        port_puts(p, "#w(");
        for (size_t i = 0; i < v->elts.size(); ++i) {
            if (active.over_budget(p)) break;
            if (i > 0) port_putc(p, ' ');
            print_obj(v->elts[i], port_scm, p, display_mode, depth + 1, active);
        }
        port_putc(p, ')');
        break;
    }
    case ObjTag::Bignum:
    case ObjTag::Fraction:
    case ObjTag::Real:
    case ObjTag::Complex:
        port_puts(p, scm_number_to_string(obj, 10));
        break;
    case ObjTag::Subr: {
        auto* s = static_cast<SubrObj*>(o);
        port_puts(p, "#<primitive-procedure ");
        port_puts(p, s->name);
        port_putc(p, '>');
        break;
    }
    case ObjTag::Closure: {
        if (active.contains(obj.bits)) {
            port_puts(p, "#0#");
            break;
        }
        ActiveGuard guard(active);
        active.push(obj);
        auto* c = static_cast<ClosureObj*>(o);
        HandleScope hs(vm().heap());
        Handle h_nm = hs.create(vm().procedure_property(obj, vm().sym_name));
        Handle h_formals = hs.create(c->get_formals());
        port_puts(p, "#<procedure ");
        if (h_nm.get().is_true()) {
            print_obj(h_nm.get(), port_scm, p, true, depth + 1, active);
            port_putc(p, ' ');
        }
        print_obj(h_formals.get(), port_scm, p, false, depth + 1, active);
        port_putc(p, '>');
        break;
    }
    case ObjTag::Macro: {
        if (active.contains(obj.bits)) {
            port_puts(p, "#0#");
            break;
        }
        ActiveGuard guard(active);
        active.push(obj);
        auto* m = static_cast<MacroObj*>(o);
        port_puts(p, "#<");
        if (m->kind == MacroKind::Syntax) port_puts(p, "syntax");
        else if (m->kind == MacroKind::Macro) port_puts(p, "macro");
        else if (m->kind == MacroKind::MemoizingMacro) port_puts(p, "macro!");
        else port_puts(p, "builtin-macro!");
        if (m->name.is_true()) {
            port_putc(p, ' ');
            print_obj(m->name, port_scm, p, true, depth + 1, active);
        }
        port_putc(p, '>');
        break;
    }
    case ObjTag::Variable: {
        if (active.contains(obj.bits)) {
            port_puts(p, "#0#");
            break;
        }
        ActiveGuard guard(active);
        active.push(obj);
        auto* v = static_cast<VariableObj*>(o);
        port_puts(p, "#<variable ");
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%lx", static_cast<unsigned long>(obj.bits));
        port_puts(p, buf);
        port_puts(p, " value: ");
        print_obj(v->value, port_scm, p, false, depth + 1, active);
        port_putc(p, '>');
        break;
    }
    case ObjTag::Port: {
        auto* pt = static_cast<PortObj*>(o);
        port_puts(p, "#<");
        if (pt->closed) port_puts(p, "closed: ");
        if (pt->is_input && pt->is_output) port_puts(p, "input-output: ");
        else if (pt->is_input) port_puts(p, "input: ");
        else if (pt->is_output) port_puts(p, "output: ");
        if (pt->kind == PortKind::String) port_puts(p, "string");
        else if (pt->kind == PortKind::Soft) port_puts(p, "soft");
        else {
            std::string fn = pt->filename.empty() ? "file" : pt->filename;
            port_puts(p, fn);
        }
        port_putc(p, '>');
        break;
    }
    case ObjTag::Struct: {
        if (active.contains(obj.bits)) {
            port_puts(p, "#0#");
            break;
        }
        ActiveGuard guard(active);
        active.push(obj);
        auto* st = static_cast<StructObj*>(o);
        if (is_goops_instance(obj)) {
            auto& v = vm();
            SCM ps = display_mode ? v.subr_display : v.subr_write;
            if (is_subr(ps) && as_obj<SubrObj>(ps)->generic.is_true()) {
                SCM args[2] = {obj, port_scm};
                goops_apply_generic(as_obj<SubrObj>(ps)->generic, args, 2);
                return;
            }
        }
        HandleScope hs(vm().heap());
        Handle h_vt = hs.create(st->vtable);
        if (auto vv = VTableView::try_from(vm(), h_vt.get())) {
            SCM printer_scm = vv->printer();
            if (printer_scm.is_true()) {
                Handle h_printer = hs.create(printer_scm);
                if (vm().is_procedure(h_printer.get())) {
                    vm().call2(h_printer.get(), obj, port_scm);
                    return;
                }
            }
            Handle h_name = hs.create(struct_vtable_name(h_vt.get()));
            port_puts(p, "#<");
            if (h_name.get().is_true()) print_obj(h_name.get(), port_scm, p, true, depth + 1, active);
            else port_puts(p, "struct");
            char buf[64];
            std::snprintf(buf, sizeof(buf), " %lx:%lx>", static_cast<unsigned long>(h_vt.get().bits), static_cast<unsigned long>(obj.bits));
            port_puts(p, buf);
            return;
        }
        port_puts(p, "#<struct>");
        break;
    }
    case ObjTag::BitVector: {
        auto* bv = static_cast<BitVectorObj*>(o);
        port_puts(p, "#*");
        for (size_t i = 0; i < bv->length; ++i) {
            if (active.over_budget(p)) break;
            port_putc(p, bv->get(i) ? '1' : '0');
        }
        break;
    }
    case ObjTag::UniformVector: {
        HandleScope hs(vm().heap());
        Handle h_uv = hs.create(obj);
        Handle h_port = hs.create(port_scm);
        Handle h_elt = hs.create(SCM_BOOL_F);
        size_t ulen = static_cast<UniformVectorObj*>(o)->length;
        UniformType ut = static_cast<UniformVectorObj*>(o)->utype;
        port_putc(as_obj<PortObj>(h_port.get()), '#');
        port_puts(as_obj<PortObj>(h_port.get()), uniform_type_tag(ut));
        port_putc(as_obj<PortObj>(h_port.get()), '(');
        for (size_t i = 0; i < ulen; ++i) {
            if (active.over_budget(as_obj<PortObj>(h_port.get()))) break;
            if (i > 0) port_putc(as_obj<PortObj>(h_port.get()), ' ');
            h_elt.set(uniform_vector_ref(as_obj<UniformVectorObj>(h_uv.get()), i));
            print_obj(h_elt.get(), h_port.get(), as_obj<PortObj>(h_port.get()), display_mode, depth + 1, active);
        }
        port_putc(as_obj<PortObj>(h_port.get()), ')');
        break;
    }
    case ObjTag::Array: {
        if (active.contains(obj.bits)) {
            port_puts(p, "#0#");
            break;
        }
        ActiveGuard guard(active);
        active.push(obj);
        auto* ar = static_cast<ArrayObj*>(o);
        std::vector<ArrayDim> dims = ar->dims;
        int64_t off = ar->base_offset;
        HandleScope hs(vm().heap());
        Handle h_base = hs.create(ar->base_vec);
        Handle h_port = hs.create(port_scm);
        Handle h_elt = hs.create(SCM_BOOL_F);
        bool any_non_zero_lbnd = false;
        bool any_empty = false;
        for (const auto& d : dims) {
            if (d.lbnd != 0) any_non_zero_lbnd = true;
            if (d.ubnd < d.lbnd) any_empty = true;
        }
        port_putc(as_obj<PortObj>(h_port.get()), '#');
        // GNU Guile 1.8.8 omits rank "1" on 1-D zero-based non-empty arrays (#a(...), #(...), #u8(...), #b(...)).
        if (dims.size() != 1 || any_non_zero_lbnd || any_empty) {
            port_puts(as_obj<PortObj>(h_port.get()), std::to_string(dims.size()));
        }
        if (is_uniform_vector(h_base.get())) {
            port_puts(as_obj<PortObj>(h_port.get()), uniform_type_tag(as_obj<UniformVectorObj>(h_base.get())->utype));
        } else if (is_bitvector(h_base.get())) {
            port_putc(as_obj<PortObj>(h_port.get()), 'b');
        } else if (is_string(h_base.get())) {
            port_putc(as_obj<PortObj>(h_port.get()), 'a');
        }
        if (any_non_zero_lbnd || any_empty) {
            for (const auto& d : dims) {
                if (any_non_zero_lbnd) {
                    port_putc(as_obj<PortObj>(h_port.get()), '@');
                    port_puts(as_obj<PortObj>(h_port.get()), std::to_string(d.lbnd));
                }
                if (any_empty) {
                    port_putc(as_obj<PortObj>(h_port.get()), ':');
                    if (d.ubnd < d.lbnd) {
                        port_putc(as_obj<PortObj>(h_port.get()), '0');
                    } else {
                        unsigned __int128 len128 = static_cast<unsigned __int128>(
                            static_cast<__int128>(d.ubnd) - static_cast<__int128>(d.lbnd) + 1);
                        char lbuf[48];
                        char* lp = lbuf + sizeof(lbuf);
                        while (len128 > 0) {
                            *--lp = static_cast<char>('0' + (len128 % 10));
                            len128 /= 10;
                        }
                        port_puts(as_obj<PortObj>(h_port.get()),
                                  std::string_view(lp, static_cast<size_t>((lbuf + sizeof(lbuf)) - lp)));
                    }
                }
            }
        }
        if (dims.empty()) {
            port_putc(as_obj<PortObj>(h_port.get()), '(');
            h_elt.set(array_base_vec_ref(h_base.get(), static_cast<size_t>(off)));
            print_obj(h_elt.get(), h_port.get(), as_obj<PortObj>(h_port.get()), display_mode, depth + 1, active);
            port_putc(as_obj<PortObj>(h_port.get()), ')');
        } else {
            size_t emitted = 0;
            constexpr size_t MAX_PRINT_ELEMS = 1000000;
            std::function<void(size_t, int64_t)> emit_dim = [&](size_t d, int64_t pos) {
                vm().check_c_stack();
                if (d == dims.size()) {
                    h_elt.set(array_base_vec_ref(h_base.get(), static_cast<size_t>(pos)));
                    print_obj(h_elt.get(), h_port.get(), as_obj<PortObj>(h_port.get()), display_mode, depth + static_cast<int>(d) + 1, active);
                    return;
                }
                port_putc(as_obj<PortObj>(h_port.get()), '(');
                __int128 lb = dims[d].lbnd, ub = dims[d].ubnd, inc = dims[d].inc;
                for (__int128 i = lb; i <= ub; ++i) {
                    if (active.over_budget(as_obj<PortObj>(h_port.get()))) break;
                    if (i > lb) port_putc(as_obj<PortObj>(h_port.get()), ' ');
                    if (++emitted > MAX_PRINT_ELEMS) {
                        port_puts(as_obj<PortObj>(h_port.get()), "...");
                        break;
                    }
                    int64_t np = static_cast<int64_t>(static_cast<__int128>(pos) + (i - lb) * inc);
                    emit_dim(d + 1, np);
                    if (emitted > MAX_PRINT_ELEMS || active.over_budget(as_obj<PortObj>(h_port.get()))) break;
                }
                port_putc(as_obj<PortObj>(h_port.get()), ')');
            };
            emit_dim(0, off);
        }
        break;
    }
    case ObjTag::Fluid:
        port_puts(p, "#<fluid>");
        break;
    case ObjTag::DynamicState:
        port_puts(p, "#<dynamic-state>");
        break;
    case ObjTag::HashTable: {
        auto* ht = static_cast<HashTableObj*>(o);
        char buf[64];
        std::snprintf(buf, sizeof(buf), "#<hash-table %zu/%zu>", ht->count, ht->buckets.size());
        port_puts(p, buf);
        break;
    }
    case ObjTag::Continuation:
        port_puts(p, "#<continuation>");
        break;
    case ObjTag::Promise:
        port_puts(p, "#<promise>");
        break;
    case ObjTag::Values: {
        if (active.contains(obj.bits)) {
            port_puts(p, "#0#");
            break;
        }
        ActiveGuard guard(active);
        active.push(obj);
        auto* vl = static_cast<ValuesObj*>(o);
        port_puts(p, "#<values ");
        print_obj(vl->values, port_scm, p, false, depth + 1, active);
        port_putc(p, '>');
        break;
    }
    case ObjTag::Hook:
        port_puts(p, "#<hook>");
        break;
    case ObjTag::Guardian:
        port_puts(p, "#<guardian>");
        break;
    case ObjTag::Arbiter:
        port_puts(p, "#<arbiter>");
        break;
    case ObjTag::RandomState:
        port_puts(p, "#<random-state>");
        break;
    case ObjTag::Regexp:
        port_puts(p, "#<regexp>");
        break;
    case ObjTag::Dir:
        port_puts(p, "#<directory>");
        break;
    case ObjTag::CharSet:
        port_puts(p, "#<char-set>");
        break;
    case ObjTag::ProcWithSetter:
        port_puts(p, "#<procedure-with-setter>");
        break;
    case ObjTag::EvalClosure:
        port_puts(p, "#<eval-closure>");
        break;
    case ObjTag::Smob: {
        auto* sm = static_cast<SmobObj*>(o);
        auto& info = vm().smob_info(sm->smob_type);
        auto print_fn = info.print;
        std::string smob_name = info.name;
        if (print_fn) {
            if (active.contains(obj.bits)) {
                port_puts(p, "#0#");
                break;
            }
            ActiveGuard guard(active);
            active.push(obj);
            print_fn(obj, port_scm);
            return;
        }
        port_puts(p, "#<");
        port_puts(p, smob_name);
        port_putc(p, '>');
        break;
    }
    case ObjTag::Stack:
        port_puts(p, "#<stack>");
        break;
    case ObjTag::Frame:
        port_puts(p, "#<frame>");
        break;
    case ObjTag::Environment: {
        auto* en = static_cast<EnvironmentObj*>(o);
        const char* nm = en->env_kind == EnvKind::Leaf ? "#<leaf-environment>"
                       : en->env_kind == EnvKind::Eval ? "#<eval-environment>"
                       : en->env_kind == EnvKind::Import ? "#<import-environment>"
                       : "#<export-environment>";
        port_puts(p, nm);
        break;
    }
    case ObjTag::Observer:
        port_puts(p, "#<observer>");
        break;
    default:
        port_puts(p, "#<object>");
        break;
    }
}

} // namespace

void VM::write_to_port(SCM obj, SCM port, bool display_mode) {
    if (!is_port(port) || !as_obj<PortObj>(port)->is_output || as_obj<PortObj>(port)->closed) {
        wrong_type_arg(display_mode ? "display" : "write", 2, port, "open output port");
    }
    auto* p = as_obj<PortObj>(port);
    // Zero-overhead fast path for immediate leaf values on non-soft ports (never hold heap pointers).
    if (p->kind != PortKind::Soft && (!g_active_print || !g_active_print->has_budget)) [[likely]] {
        if (obj.is_fixnum()) {
            port_put_int64(p, obj.to_fixnum());
            return;
        }
        if (!obj.is_heap()) {
            if (obj.is_char() && display_mode) {
                port_putc(p, static_cast<char>(obj.to_char()));
                return;
            }
            if (obj == SCM_BOOL_F) { port_puts(p, "#f"); return; }
            if (obj == SCM_BOOL_T) { port_puts(p, "#t"); return; }
            if (obj == SCM_EOL) { port_puts(p, "()"); return; }
        }
    }
    HandleScope hs(heap_);
    Handle h_obj = hs.create(obj);
    Handle h_port = hs.create(port);
    if (g_reentrant_print_depth >= 100) {
        port_puts(as_obj<PortObj>(h_port.get()), "...");
        return;
    }
    struct ScopedPrintSession {
        PrintActiveSet* prev = nullptr;
        bool installed = false;
        ScopedPrintSession() noexcept { ++g_reentrant_print_depth; }
        void install(PrintActiveSet& active) noexcept {
            prev = g_active_print;
            g_active_print = &active;
            installed = true;
        }
        ~ScopedPrintSession() noexcept {
            if (installed) g_active_print = prev;
            --g_reentrant_print_depth;
        }
        ScopedPrintSession(const ScopedPrintSession&) = delete;
        ScopedPrintSession& operator=(const ScopedPrintSession&) = delete;
    } session;
    if (g_active_print &&
        g_active_print->port_bits == h_port.get().bits &&
        g_active_print->display_mode == display_mode) {
        print_obj(h_obj.get(), h_port.get(), as_obj<PortObj>(h_port.get()), display_mode, g_active_print->depth + 1, *g_active_print);
        return;
    }
    const bool inherit_budget = g_active_print &&
                                g_active_print->port_bits == h_port.get().bits &&
                                g_active_print->has_budget;
    PrintActiveSet active(heap_, h_port.get().bits, display_mode,
                          inherit_budget, inherit_budget ? g_active_print->char_budget : 0);
    session.install(active);
    print_obj(h_obj.get(), h_port.get(), as_obj<PortObj>(h_port.get()), display_mode, 0, active);
}

std::string VM::write_to_string(SCM obj, bool display_mode) {
    HandleScope hs(heap_);
    Handle h_obj = hs.create(obj);
    Handle h_p = hs.create(make_output_string_port());
    write_to_port(h_obj.get(), h_p.get(), display_mode);
    return as_obj<PortObj>(h_p.get())->str_buf.to_string();
}

void VM::init_print() {
    subr_write = define_proc("write", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        SCM port = (nargs >= 2 && !a[1].is_undefined()) ? a[1] : current_output_port();
        write_to_port(a[0], port, false);
        return SCM_UNSPECIFIED;
    });
    as_obj<SubrObj>(subr_write)->generic_capable = true;

    subr_display = define_proc("display", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        SCM port = (nargs >= 2 && !a[1].is_undefined()) ? a[1] : current_output_port();
        write_to_port(a[0], port, true);
        return SCM_UNSPECIFIED;
    });
    as_obj<SubrObj>(subr_display)->generic_capable = true;
    define_proc("newline", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        SCM port = (nargs >= 1 && !a[0].is_undefined()) ? a[0] : current_output_port();
        if (!is_port(port) || !as_obj<PortObj>(port)->is_output || as_obj<PortObj>(port)->closed) {
            wrong_type_arg("newline", 1, port, "open output port");
        }
        port_putc(as_obj<PortObj>(port), '\n');
        return SCM_UNSPECIFIED;
    });
    define_proc("object->string", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        SCM printer = (nargs >= 2 && !a[1].is_undefined()) ? a[1] : SCM_UNDEFINED;
        if (!printer.is_undefined() && !is_procedure(printer)) {
            wrong_type_arg("object->string", 2, printer, "procedure");
        }
        HandleScope hs(heap_);
        Handle h_obj = hs.create(a[0]);
        Handle h_printer = hs.create(printer);
        Handle h_port = hs.create(make_output_string_port());
        if (!h_printer.get().is_undefined()) {
            call2(h_printer.get(), h_obj.get(), h_port.get());
        } else {
            write_to_port(h_obj.get(), h_port.get(), false);
        }
        return make_string(as_obj<PortObj>(h_port.get())->str_buf.view());
    });
    define_proc("truncated-print", 1, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        HandleScope hs(heap_);
        Handle h_obj = hs.create(a[0]);
        Handle h_port = hs.create(current_output_port());
        Handle h_rest = hs.create(nargs > 1 ? a[1] : SCM_EOL);
        int64_t width = 79;
        bool disp = false;
        Handle h_kw_port = hs.create(make_keyword("port"));
        Handle h_kw_width = hs.create(make_keyword("width"));
        Handle h_kw_display = hs.create(make_keyword("display?"));
        while (is_pair(h_rest.get())) {
            if (!is_pair(cdr(h_rest.get()))) {
                misc_error("truncated-print", "Odd length keyword argument list");
            }
            SCM k = car(h_rest.get()), v = car(cdr(h_rest.get()));
            h_rest.set(cdr(cdr(h_rest.get())));
            if (!is_keyword(k)) wrong_type_arg("truncated-print", 2, k, "keyword");
            if (scm_eqv(k, h_kw_port.get())) h_port.set(v);
            else if (scm_eqv(k, h_kw_width.get())) {
                width = scm_to_int64(v, "truncated-print", 2);
                if (width < 0) out_of_range("truncated-print", v);
            }
            else if (scm_eqv(k, h_kw_display.get())) disp = v.is_true();
            else {
                Handle h_k = hs.create(k);
                misc_error("truncated-print", "Unrecognized keyword: ~S", list1(h_k));
            }
        }
        if (!is_port(h_port.get()) || !as_obj<PortObj>(h_port.get())->is_output || as_obj<PortObj>(h_port.get())->closed) {
            wrong_type_arg("truncated-print", 2, h_port.get(), "open output port");
        }
        // Use a budgeted PrintActiveSet on a temporary string port so shared DAGs
        // abort traversal immediately once `width + 1` bytes have been emitted (no OOM/hang),
        // while enforcing g_reentrant_print_depth against custom printer recursion.
        if (g_reentrant_print_depth >= 100) {
            port_puts(as_obj<PortObj>(h_port.get()), "...");
            return SCM_UNSPECIFIED;
        }
        Handle h_tmp_p = hs.create(make_output_string_port());
        {
            struct ScopedTruncSession {
                PrintActiveSet* prev;
                explicit ScopedTruncSession(PrintActiveSet& active) noexcept : prev(g_active_print) {
                    ++g_reentrant_print_depth;
                    g_active_print = &active;
                }
                ~ScopedTruncSession() noexcept {
                    g_active_print = prev;
                    --g_reentrant_print_depth;
                }
                ScopedTruncSession(const ScopedTruncSession&) = delete;
                ScopedTruncSession& operator=(const ScopedTruncSession&) = delete;
            };
            PrintActiveSet active(heap_, h_tmp_p.get().bits, disp, /*budgeted=*/true,
                                  static_cast<size_t>(width) + 1);
            ScopedTruncSession session(active);
            print_obj(h_obj.get(), h_tmp_p.get(), as_obj<PortObj>(h_tmp_p.get()), disp, 0, active);
        }
        std::string s = as_obj<PortObj>(h_tmp_p.get())->str_buf.to_string();
        if (width >= 0 && static_cast<uint64_t>(s.size()) > static_cast<uint64_t>(width)) {
            if (width <= 3) {
                s = std::string(static_cast<size_t>(width), '.');
            } else {
                s = s.substr(0, static_cast<size_t>(width - 3)) + "...";
            }
        }
        port_puts(as_obj<PortObj>(h_port.get()), s);
        return SCM_UNSPECIFIED;
    });
    define_proc("print-state?", 1, 0, false, [](const SCM*, size_t) -> SCM { return SCM_BOOL_F; });
}

} // namespace guile
