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
#include <cctype>
#include <cstring>
#include <limits>
#include <optional>

namespace guile {

namespace {

bool is_delimiter(int c) {
    return c == EOF ||
           c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f' || c == '\v' ||
           c == '(' || c == ')' ||
           c == '"' || c == ';';
}

[[noreturn]] void read_error(PortObj* p, const char* fmt, SCM args = SCM_EOL) {
    HandleScope hs(vm().heap());
    Handle h_args = hs.create(args);
    Handle h_loc = hs.create(vm().make_string(p->filename.empty() ? "unknown file" : p->filename));
    auto make_pos_plus1 = [](long v) -> SCM {
        if (v == std::numeric_limits<long>::max()) {
            return vm().make_uinteger(static_cast<uint64_t>(v) + 1ULL);
        }
        return vm().make_integer(static_cast<int64_t>(v) + 1);
    };
    Handle h_line = hs.create(make_pos_plus1(p->line));
    Handle h_col = hs.create(make_pos_plus1(p->column));
    Handle h_a3 = hs.create(vm().cons(h_col, h_args));
    Handle h_a2 = hs.create(vm().cons(h_line, h_a3));
    Handle h_all = hs.create(vm().cons(h_loc, h_a2));
    std::string full_fmt = std::string("~A:~A:~A: ") + fmt;
    vm().error(vm().sym_read_error, "scm_lreadr", full_fmt, h_all.get(), SCM_BOOL_F);
}

struct ReadItem {
    enum class Kind : uint8_t { Datum, Eof, CommentSkipped };
    Kind kind;
    SCM val;
    static ReadItem datum(SCM v) noexcept { return {Kind::Datum, v}; }
    static ReadItem eof() noexcept { return {Kind::Eof, SCM_EOF}; }
    static ReadItem skipped() noexcept { return {Kind::CommentSkipped, SCM_UNSPECIFIED}; }
};

std::optional<UniformType> parse_uniform_tag(std::string_view tok) noexcept {
    if (tok == "u8")  return UniformType::U8;
    if (tok == "s8")  return UniformType::S8;
    if (tok == "u16") return UniformType::U16;
    if (tok == "s16") return UniformType::S16;
    if (tok == "u32") return UniformType::U32;
    if (tok == "s32") return UniformType::S32;
    if (tok == "u64") return UniformType::U64;
    if (tok == "s64") return UniformType::S64;
    if (tok == "c32") return UniformType::C32;
    if (tok == "c64") return UniformType::C64;
    return std::nullopt;
}

inline SCM port_filename_scm(PortObj* p) {
    if (p->filename.empty()) return SCM_BOOL_F;
    if (p->filename_scm.is_false()) {
        p->filename_scm.set(vm().heap(), p, vm().make_string(p->filename));
    }
    return p->filename_scm;
}

ReadItem read_expr_once(PortObj* p, SCM port_scm, bool in_quote = false);
SCM read_expr(PortObj* p, SCM port_scm, bool in_quote = false);

// Single-source Floyd-cycle-checked lookup for read-hash-procedures (shared by all 3 sites).
SCM find_read_hash_proc(int ch) {
    SCM rhp = vm().read_hash_procedures;
    SCM slow = rhp;
    bool step = false;
    while (is_pair(rhp)) {
        SCM entry = car(rhp);
        if (is_pair(entry) && car(entry).is_char() && static_cast<int>(car(entry).to_char()) == ch) {
            return cdr(entry);
        }
        rhp = cdr(rhp);
        if (step) {
            slow = cdr(slow);
            if (rhp == slow) break;
        }
        step = !step;
    }
    return SCM_BOOL_F;
}

bool has_read_hash_proc(int ch) {
    return !find_read_hash_proc(ch).is_false();
}

void skip_whitespace_and_comments(PortObj* p, SCM port_scm, bool allow_bang_comment = true) {
    while (true) {
        int c = port_getc_fast(p);
        if (c == EOF) return;
        if (c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f' || c == '\v') continue;
        if (c == ';') {
            while ((c = port_getc_fast(p)) != EOF && c != '\n') {}
            continue;
        }
        if (c == '#') {
            int next = port_peekc(p);
            if (next == '!' && allow_bang_comment) {
                port_getc(p); // consume '!'
                // Guile #! ... !# block comment (takes precedence in flush_ws, matching GNU Guile 1.8.8)
                while (true) {
                    int b = port_getc(p);
                    if (b == EOF) read_error(p, "unterminated `#! ... !#' comment");
                    if (b == '!' && port_peekc(p) == '#') {
                        port_getc(p);
                        break;
                    }
                }
                continue;
            }
            if (next == '|' && !has_read_hash_proc('|')) {
                // R6RS/SRFI-30 nested #| ... |# block comment
                port_getc(p);
                int depth = 1;
                while (depth > 0) {
                    int b = port_getc(p);
                    if (b == EOF) read_error(p, "unterminated `#| ... |#' comment");
                    if (b == '#' && port_peekc(p) == '|') { port_getc(p); ++depth; }
                    else if (b == '|' && port_peekc(p) == '#') { port_getc(p); --depth; }
                }
                continue;
            }
            if (next == ';' && !has_read_hash_proc(';')) {
                // SRFI-62/R6RS #; datum comment: skip the next datum completely
                port_getc(p);
                SCM skipped = read_expr(p, port_scm);
                if (skipped.is_eof()) read_error(p, "end of file after #;");
                continue;
            }
            port_ungetc_fast(p, c);
            return;
        }
        port_ungetc_fast(p, c);
        return;
    }
}

std::string read_token(PortObj* p) {
    std::string tok;
    tok.reserve(24);
    while (true) {
        int c = port_getc_fast(p);
        if (c == EOF) break;
        if (is_delimiter(c)) {
            port_ungetc_fast(p, c);
            break;
        }
        tok.push_back(static_cast<char>(c));
    }
    return tok;
}

SCM read_string(PortObj* p) {
    std::string s;
    s.reserve(32);
    while (true) {
        int c = port_getc_fast(p);
        if (c == EOF) read_error(p, "end of file in string constant");
        if (c == '"') break;
        if (c == '\\') {
            int esc = port_getc_fast(p);
            if (esc == EOF) read_error(p, "end of file in string escape");
            switch (esc) {
            case 'n': s.push_back('\n'); break;
            case 't': s.push_back('\t'); break;
            case 'r': s.push_back('\r'); break;
            case 'f': s.push_back('\f'); break;
            case 'b': s.push_back('\b'); break;
            case 'a': s.push_back('\a'); break;
            case 'v': s.push_back('\v'); break;
            case '\\': s.push_back('\\'); break;
            case '"': s.push_back('"'); break;
            case '\n': break; // line continuation
            case '0': case '1': case '2': case '3':
            case '4': case '5': case '6': case '7': {
                int val = esc - '0';
                for (int k = 0; k < 2; ++k) {
                    int nx = port_peekc(p);
                    if (nx >= '0' && nx <= '7') {
                        port_getc(p);
                        val = (val << 3) | (nx - '0');
                    } else break;
                }
                if (val > 0xFF) read_error(p, "octal character escape out of range");
                s.push_back(static_cast<char>(val));
                break;
            }
            case 'x': {
                auto hex = [](int ch) -> int {
                    if (ch >= '0' && ch <= '9') return ch - '0';
                    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
                    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
                    return -1;
                };
                if (vm().read_opts.r6rs_hex_escapes) {
                    uint32_t val = 0;
                    int digits = 0;
                    while (true) {
                        int ch = port_getc(p);
                        if (ch == EOF) read_error(p, "end of file in string escape");
                        if (ch == ';') {
                            if (digits == 0) read_error(p, "empty \\x escape sequence");
                            break;
                        }
                        int d = hex(ch);
                        if (d < 0) read_error(p, "illegal character in escape sequence: ~S", vm().list1(imm_char(static_cast<uint32_t>(ch))));
                        val = (val << 4) | static_cast<uint32_t>(d);
                        if (val > 0xFF) read_error(p, "hex character escape out of range");
                        ++digits;
                    }
                    s.push_back(static_cast<char>(val));
                    break;
                }
                int h1 = port_getc(p);
                if (h1 == EOF) read_error(p, "end of file in string escape");
                int d1 = hex(h1);
                if (d1 < 0) read_error(p, "illegal character in escape sequence: ~S", vm().list1(imm_char(static_cast<uint32_t>(h1))));
                int h2 = port_getc(p);
                if (h2 == EOF) read_error(p, "end of file in string escape");
                int d2 = hex(h2);
                if (d2 < 0) read_error(p, "illegal character in escape sequence: ~S", vm().list1(imm_char(static_cast<uint32_t>(h2))));
                s.push_back(static_cast<char>((d1 << 4) | d2));
                break;
            }
            default:
                read_error(p, "illegal character in escape sequence: ~S", vm().list1(imm_char(static_cast<uint32_t>(esc))));
            }
        } else {
            s.push_back(static_cast<char>(c));
        }
    }
    if (s.empty()) {
        if (!is_string(vm().nullstr)) {
            vm().nullstr = vm().heap().alloc_scm<StringObj>(std::string(), false);
        }
        return vm().nullstr;
    }
    return vm().make_string(std::move(s));
}

SCM read_list(PortObj* p, SCM port_scm, char close_ch, long start_line, long start_col, bool allow_dot = true) {
    HandleScope hs(vm().heap());
    Handle h_port = hs.create(port_scm);
    skip_whitespace_and_comments(as_obj<PortObj>(h_port.get()), h_port.get());
    p = as_obj<PortObj>(h_port.get());
    int c = port_peekc_fast(p);
    if (c == EOF) read_error(p, "end of file");
    if (c == close_ch) {
        port_getc_fast(p);
        return SCM_EOL;
    }

    Handle h_head = hs.create(SCM_EOL);
    Handle h_tail = hs.create(SCM_EOL);
    Handle h_elem = hs.create(SCM_EOL);
    Handle h_cell = hs.create(SCM_EOL);

    while (true) {
        skip_whitespace_and_comments(as_obj<PortObj>(h_port.get()), h_port.get());
        p = as_obj<PortObj>(h_port.get());
        c = port_peekc_fast(p);
        if (c == EOF) read_error(p, "end of file");
        if (c == close_ch) {
            port_getc_fast(p);
            break;
        }
        // Check for dotted pair '.'
        if (c == '.') {
            port_getc_fast(p);
            int next = port_peekc_fast(p);
            if (is_delimiter(next)) {
                if (!allow_dot) read_error(p, "illegal dot in vector");
                skip_whitespace_and_comments(as_obj<PortObj>(h_port.get()), h_port.get());
                h_elem.set(read_expr(as_obj<PortObj>(h_port.get()), h_port.get()));
                p = as_obj<PortObj>(h_port.get());
                if (h_elem.get().is_eof()) read_error(p, "end of file");
                while (true) {
                    skip_whitespace_and_comments(p, h_port.get());
                    p = as_obj<PortObj>(h_port.get());
                    int endc = port_peekc_fast(p);
                    if (endc == EOF) read_error(p, "end of file");
                    if (endc == close_ch) {
                        port_getc_fast(p);
                        break;
                    }
                    if (endc == '#') {
                        long sl = p->line, sc = p->column;
                        port_getc_fast(p);
                        int next_hash = port_peekc(p);
                        port_ungetc(p, '#');
                        p->line = sl;
                        p->column = sc;
                        if (next_hash == '|' || next_hash == ';' || next_hash == '!') {
                            ReadItem trail = read_expr_once(p, h_port.get());
                            p = as_obj<PortObj>(h_port.get());
                            if (trail.kind == ReadItem::Kind::CommentSkipped) continue;
                        }
                    }
                    read_error(p, "missing close paren after dotted cdr");
                }
                if (h_head.get().is_null()) {
                    // Guile 1.8 extension: (. x) reads as x!
                    return h_elem.get();
                }
                set_cdr(h_tail, h_elem);
                break;
            } else {
                port_ungetc_fast(p, '.');
            }
        }

        ReadItem item = read_expr_once(as_obj<PortObj>(h_port.get()), h_port.get());
        p = as_obj<PortObj>(h_port.get());
        if (item.kind == ReadItem::Kind::CommentSkipped) continue;
        if (item.kind == ReadItem::Kind::Eof) read_error(p, "end of file");
        h_elem.set(item.val);
        h_cell.set(vm().cons(h_elem, SCM_EOL_R));
        if (h_head.get().is_null()) {
            h_head.set(h_cell.get());
            h_tail.set(h_cell.get());
            if (vm().read_opts.positions) {
                SCM fname = port_filename_scm(as_obj<PortObj>(h_port.get()));
                vm().set_source_position(h_head.get(), fname,
                                         static_cast<int64_t>(start_line),
                                         static_cast<int64_t>(start_col));
            }
        } else {
            set_cdr(h_tail, h_cell);
            h_tail.set(h_cell.get());
        }
    }
    return h_head.get();
}

SCM read_char_literal(PortObj* p) {
    int c = port_getc(p);
    if (c == EOF) read_error(p, "end of file in character literal");
    if (is_delimiter(c)) {
        return SCM::from_char(static_cast<uint32_t>(c));
    }
    int next = port_peekc(p);
    if (is_delimiter(next)) {
        return SCM::from_char(static_cast<uint32_t>(c));
    }
    std::string name;
    name.push_back(static_cast<char>(c));
    name += read_token(p);
    int ch = name_to_char(name);
    if (ch < 0) {
        HandleScope hs(vm().heap());
        Handle h_name = hs.create(vm().make_string(name));
        read_error(p, "unknown character name ~A", vm().list1(h_name));
    }
    return SCM::from_char(static_cast<uint32_t>(ch));
}

ReadItem read_sharp_item(PortObj* p, SCM port_scm, long start_line, long start_col) {
    int c = port_getc(p);
    if (c == EOF) read_error(p, "end of file");

    auto attach_sharp_pos = [&](SCM pair_obj) -> SCM {
        if (vm().read_opts.positions && is_pair(pair_obj)) {
            HandleScope hs(vm().heap());
            Handle h_pair = hs.create(pair_obj);
            SCM fname = port_filename_scm(as_obj<PortObj>(port_scm));
            vm().set_source_position(h_pair.get(), fname,
                                     static_cast<int64_t>(start_line),
                                     static_cast<int64_t>(start_col));
            return h_pair.get();
        }
        return pair_obj;
    };

    // Check user-installed read-hash-procedures first!
    // If a hook returns unspecified, decline and fall through to built-in `#` dispatch.
    if (SCM proc = find_read_hash_proc(c); !proc.is_false()) {
        SCM res = vm().call2(proc, SCM::from_char(static_cast<uint32_t>(c)), port_scm);
        if (!res.is_unspecified()) return ReadItem::datum(res);
    }

    switch (c) {
    case '!': {
        // Built-in #! ... !# block comment (reached after quote or declined #! hash hook)
        while (true) {
            int b = port_getc(p);
            if (b == EOF) read_error(p, "unterminated `#! ... !#' comment");
            if (b == '!' && port_peekc(p) == '#') {
                port_getc(p);
                break;
            }
        }
        return ReadItem::skipped();
    }
    case '|': {
        // Built-in nested #| ... |# block comment (fallback when a #\| hash hook declines)
        int depth = 1;
        while (depth > 0) {
            int b = port_getc(p);
            if (b == EOF) read_error(p, "unterminated `#| ... |#' comment");
            if (b == '#' && port_peekc(p) == '|') { port_getc(p); ++depth; }
            else if (b == '|' && port_peekc(p) == '#') { port_getc(p); --depth; }
        }
        return ReadItem::skipped();
    }
    case 't': case 'T': {
        if (is_delimiter(port_peekc(p))) return ReadItem::datum(SCM_BOOL_T);
        std::string rest = read_token(p);
        if (vm().read_opts.case_insensitive) {
            for (char& ch : rest) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        if (rest == "rue") return ReadItem::datum(SCM_BOOL_T);
        read_error(p, "Unknown # object: ~S", vm().list1(imm_char(static_cast<uint32_t>(c))));
    }
    case 'f': case 'F': {
        if (is_delimiter(port_peekc(p))) return ReadItem::datum(SCM_BOOL_F);
        // Could be #f32(...) or #f64(...) SRFI-4 uniform vector!
        std::string rest = read_token(p);
        if (vm().read_opts.case_insensitive) {
            for (char& ch : rest) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        if (rest == "alse") return ReadItem::datum(SCM_BOOL_F);
        if ((c == 'f' || vm().read_opts.case_insensitive) && rest == "32" && port_peekc(p) == '(') {
            long sl = p->line, sc = p->column;
            port_getc(p);
            SCM lst = read_list(p, port_scm, ')', sl, sc, false);
            return ReadItem::datum(read_uniform_vector_body(UniformType::F32, lst));
        }
        if ((c == 'f' || vm().read_opts.case_insensitive) && rest == "64" && port_peekc(p) == '(') {
            long sl = p->line, sc = p->column;
            port_getc(p);
            SCM lst = read_list(p, port_scm, ')', sl, sc, false);
            return ReadItem::datum(read_uniform_vector_body(UniformType::F64, lst));
        }
        read_error(p, "Unknown # object: ~S", vm().list1(imm_char(static_cast<uint32_t>(c))));
    }
    case 'a': case 'A': {
        if ((c == 'a' || vm().read_opts.case_insensitive) && port_peekc(p) == '(') {
            long sl = p->line, sc = p->column;
            port_getc(p);
            HandleScope hs(vm().heap());
            Handle h_lst = hs.create(read_list(p, port_scm, ')', sl, sc, false));
            Handle h_sym = hs.create(vm().make_symbol("a"));
            return ReadItem::datum(list_to_typed_array_impl(h_sym.get(), SCM::from_fixnum(1), h_lst.get()));
        }
        read_error(p, "Unknown # object: ~S", vm().list1(imm_char(static_cast<uint32_t>(c))));
    }
    case '\\':
        return ReadItem::datum(read_char_literal(p));
    case '(': {
        long sl = p->line, sc = p->column;
        SCM lst = read_list(p, port_scm, ')', sl, sc, false);
        ScmRootVec elts(vm().heap());
        while (is_pair(lst)) { elts.push_back(car(lst)); lst = cdr(lst); }
        if (!lst.is_null()) read_error(p, "illegal dot in vector");
        return ReadItem::datum(vm().heap().alloc_vector(elts));
    }
    case ':': {
        // Keyword #:name or #:#{escaped name}#
        if (port_peekc(p) == '#') {
            port_getc(p);
            if (port_peekc(p) == '{') {
                port_getc(p);
                std::string sym;
                while (true) {
                    int ch = port_getc(p);
                    if (ch == EOF) read_error(p, "unterminated #{...}# keyword");
                    if (ch == '}' && port_peekc(p) == '#') {
                        port_getc(p);
                        break;
                    }
                    sym.push_back(static_cast<char>(ch));
                }
                return ReadItem::datum(vm().make_keyword(vm().make_symbol(sym)));
            }
            port_ungetc(p, '#');
        }
        std::string tok = read_token(p);
        if (vm().read_opts.case_insensitive) {
            for (char& ch : tok) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        return ReadItem::datum(vm().make_keyword(vm().make_symbol(tok)));
    }
    case ';': {
        // Datum comment fallback (when a #\; hash hook declines)
        SCM skipped = read_expr(p, port_scm);
        if (skipped.is_eof()) read_error(p, "end of file after #;");
        return ReadItem::skipped();
    }
    case '*': {
        // Bitvector #*010110
        std::string bits = read_token(p);
        auto* bv = vm().heap().alloc<BitVectorObj>(bits.size(), false);
        for (size_t i = 0; i < bits.size(); ++i) {
            if (bits[i] == '1') bv->set(i, true);
            else if (bits[i] != '0') read_error(p, "invalid bitvector digit");
        }
        return ReadItem::datum(SCM::from_obj(bv));
    }
    case '{': {
        // Guile extended symbol syntax #{foo bar}# (preserves ordinary backslashes verbatim)
        std::string sym;
        while (true) {
            int ch = port_getc(p);
            if (ch == EOF) read_error(p, "unterminated #{...}# symbol");
            if (ch == '}' && port_peekc(p) == '#') {
                port_getc(p);
                break;
            }
            sym.push_back(static_cast<char>(ch));
        }
        return ReadItem::datum(vm().make_symbol(sym));
    }
    case '\'': {
        HandleScope hs(vm().heap());
        Handle h_d = hs.create(read_expr(p, port_scm));
        if (h_d.get().is_eof()) read_error(p, "end of file");
        return ReadItem::datum(attach_sharp_pos(vm().list2(RootedScm::from_rooted(vm().sym_syntax), h_d)));
    }
    case '`': {
        HandleScope hs(vm().heap());
        Handle h_d = hs.create(read_expr(p, port_scm));
        if (h_d.get().is_eof()) read_error(p, "end of file");
        return ReadItem::datum(attach_sharp_pos(vm().list2(RootedScm::from_rooted(vm().sym_quasisyntax), h_d)));
    }
    case ',': {
        HandleScope hs(vm().heap());
        if (port_peekc(p) == '@') {
            port_getc(p);
            Handle h_d = hs.create(read_expr(p, port_scm));
            if (h_d.get().is_eof()) read_error(p, "end of file");
            return ReadItem::datum(attach_sharp_pos(vm().list2(RootedScm::from_rooted(vm().sym_unsyntax_splicing), h_d)));
        }
        Handle h_d = hs.create(read_expr(p, port_scm));
        if (h_d.get().is_eof()) read_error(p, "end of file");
        return ReadItem::datum(attach_sharp_pos(vm().list2(RootedScm::from_rooted(vm().sym_unsyntax), h_d)));
    }
    case 'b': case 'B':
    case 'o': case 'O':
    case 'd': case 'D':
    case 'x': case 'X':
    case 'e': case 'E':
    case 'i': case 'I': {
        std::string tok = "#";
        tok.push_back(static_cast<char>(c));
        tok += read_token(p);
        SCM num = scm_string_to_number(tok, 10);
        if (num.is_false()) {
            HandleScope hs(vm().heap());
            Handle h_tok = hs.create(vm().make_string(tok));
            read_error(p, "invalid number: ~A", vm().list1(h_tok));
        }
        return ReadItem::datum(num);
    }
    case 'u': case 's': case 'c':
    case 'U': case 'S': case 'C': {
        // SRFI-4 uniform vector: #u8(...), #s16(...), #c32(...), etc.
        // Validate tag BEFORE consuming '(' or reading any body!
        std::string tok;
        tok.push_back(static_cast<char>(c));
        tok += read_token(p);
        if (vm().read_opts.case_insensitive) {
            for (char& ch : tok) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        auto ut = parse_uniform_tag(tok);
        if (ut.has_value() && port_peekc(p) == '(') {
            long sl = p->line, sc = p->column;
            port_getc(p);
            SCM lst = read_list(p, port_scm, ')', sl, sc, false);
            return ReadItem::datum(read_uniform_vector_body(*ut, lst));
        }
        read_error(p, "Unknown # object: ~S", vm().list1(imm_char(static_cast<uint32_t>(c))));
    }
    case '0': case '1': case '2': case '3': case '4':
    case '5': case '6': case '7': case '8': case '9': {
        // Array syntax #2((1 2) (3 4)) or #2u8(...) or #2u32@2@7((1 2) (3 4)) or #0(x)
        auto parse_i64 = [&](std::string_view sv, const char* err_msg) -> int64_t {
            if (sv.empty()) read_error(p, err_msg);
            size_t k = 0;
            bool neg = false;
            if (sv[0] == '+' || sv[0] == '-') {
                neg = (sv[0] == '-');
                k = 1;
            }
            if (k >= sv.size()) read_error(p, err_msg);
            uint64_t acc = 0;
            uint64_t limit = neg ? (static_cast<uint64_t>(INT64_MAX) + 1ULL) : static_cast<uint64_t>(INT64_MAX);
            for (; k < sv.size(); ++k) {
                if (!std::isdigit(static_cast<unsigned char>(sv[k]))) read_error(p, err_msg);
                uint64_t d = static_cast<uint64_t>(sv[k] - '0');
                if (acc > (limit - d) / 10ULL) read_error(p, err_msg);
                acc = acc * 10ULL + d;
            }
            if (neg) {
                if (acc == static_cast<uint64_t>(INT64_MAX) + 1ULL) return INT64_MIN;
                return -static_cast<int64_t>(acc);
            }
            return static_cast<int64_t>(acc);
        };
        std::string tok;
        tok.push_back(static_cast<char>(c));
        tok += read_token(p);
        size_t pos = 0;
        while (pos < tok.size() && std::isdigit(static_cast<unsigned char>(tok[pos]))) ++pos;
        int64_t rank = parse_i64(std::string_view(tok).substr(0, pos), "invalid array rank");
        if (rank < 0 || rank > 256) read_error(p, "invalid array rank");
        std::string rest = tok.substr(pos);
        // Split optional @lbnd and :len suffixes
        std::vector<int64_t> lbnds;
        std::vector<int64_t> lens;
        bool has_explicit_len = false;
        size_t spec_pos = rest.find_first_of("@:");
        std::string tag = (spec_pos == std::string::npos) ? rest : rest.substr(0, spec_pos);
        if (spec_pos != std::string::npos) {
            size_t i = spec_pos;
            while (i < rest.size()) {
                if (rest[i] != '@' && rest[i] != ':') read_error(p, "invalid array dimension syntax");
                int64_t lb = 0;
                int64_t len = -1;
                if (rest[i] == '@') {
                    ++i;
                    size_t j = i;
                    if (j < rest.size() && (rest[j] == '+' || rest[j] == '-')) ++j;
                    while (j < rest.size() && std::isdigit(static_cast<unsigned char>(rest[j]))) ++j;
                    lb = parse_i64(std::string_view(rest).substr(i, j - i), "invalid array lower bound");
                    i = j;
                }
                if (i < rest.size() && rest[i] == ':') {
                    ++i;
                    size_t j = i;
                    if (j < rest.size() && (rest[j] == '+' || rest[j] == '-')) ++j;
                    while (j < rest.size() && std::isdigit(static_cast<unsigned char>(rest[j]))) ++j;
                    len = parse_i64(std::string_view(rest).substr(i, j - i), "invalid array length");
                    if (len < 0) read_error(p, "array length must be non-negative");
                    has_explicit_len = true;
                    i = j;
                }
                lbnds.push_back(lb);
                lens.push_back(len);
            }
        }
        if (static_cast<int64_t>(lbnds.size()) > rank) {
            read_error(p, "too many array dimensions");
        }
        if (vm().read_opts.case_insensitive) {
            for (char& ch : tag) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        if (!tag.empty() &&
            tag != "a" && tag != "b" &&
            tag != "u8" && tag != "s8" && tag != "u16" && tag != "s16" &&
            tag != "u32" && tag != "s32" && tag != "u64" && tag != "s64" &&
            tag != "f32" && tag != "f64" && tag != "c32" && tag != "c64") {
            HandleScope hs(vm().heap());
            Handle h_tag = hs.create(vm().make_string(tag));
            read_error(p, "unknown array type: ~A", vm().list1(h_tag));
        }
        if (port_peekc(p) != '(') {
            read_error(p, "malformed array body");
        }
        long bsl = p->line, bsc = p->column;
        port_getc(p);
        HandleScope hs(vm().heap());
        Handle h_port = hs.create(port_scm);
        Handle h_body = hs.create(read_list(p, port_scm, ')', bsl, bsc, false));
        p = as_obj<PortObj>(h_port.get());
        Handle h_type_sym = hs.create(tag.empty() ? SCM_BOOL_T : vm().make_symbol(tag));
        // Call C++ array constructor directly (immune to local module shadowing of list->typed-array!)
        if (rank == 0) {
            if (!is_pair(h_body.get()) || !cdr(h_body.get()).is_null()) {
                read_error(p, "rank-0 array expects single element in parentheses");
            }
            return ReadItem::datum(list_to_typed_array_impl(h_type_sym.get(), vm().make_integer(0), car(h_body.get())));
        }
        if (scm_ilength(h_body.get()) < 0) {
            read_error(p, "malformed array body");
        }
        if (!lbnds.empty() || has_explicit_len) {
            Handle h_cur = hs.create(h_body.get());
            bool cur_empty = false;
            Handle h_rev_shape = hs.create(SCM_EOL);
            Handle h_dim_spec = hs.create(SCM_EOL);
            Handle h_lb = hs.create(SCM_EOL);
            Handle h_ub = hs.create(SCM_EOL);
            for (int64_t d = 0; d < rank; ++d) {
                int64_t lb = (static_cast<size_t>(d) < lbnds.size()) ? lbnds[static_cast<size_t>(d)] : 0;
                int64_t len = (static_cast<size_t>(d) < lens.size()) ? lens[static_cast<size_t>(d)] : -1;
                if (len < 0) {
                    if (cur_empty) {
                        len = 0;
                    } else {
                        int64_t bl = scm_ilength(h_cur.get());
                        if (bl < 0) read_error(as_obj<PortObj>(h_port.get()), "malformed array body");
                        len = bl;
                    }
                } else if (!cur_empty) {
                    int64_t bl = scm_ilength(h_cur.get());
                    if (bl < 0) read_error(as_obj<PortObj>(h_port.get()), "malformed array body");
                    if (bl != len) vm().misc_error("list->typed-array", "list has wrong length");
                }
                if (len == 0) cur_empty = true;
                else if (!cur_empty) h_cur.set(is_pair(h_cur.get()) ? car(h_cur.get()) : SCM_EOL);
                __int128 ub128 = static_cast<__int128>(lb) + static_cast<__int128>(len) - 1;
                if (ub128 < std::numeric_limits<int64_t>::min() || ub128 > std::numeric_limits<int64_t>::max()) {
                    read_error(as_obj<PortObj>(h_port.get()), "array dimension out of range");
                }
                h_lb.set(vm().make_integer(lb));
                h_ub.set(vm().make_integer(static_cast<int64_t>(ub128)));
                h_dim_spec.set(vm().list2(h_lb, h_ub));
                h_rev_shape.set(vm().cons(h_dim_spec, h_rev_shape));
            }
            Handle h_shape = hs.create(scm_reverse_x(h_rev_shape.get()));
            return ReadItem::datum(list_to_typed_array_impl(h_type_sym.get(), h_shape.get(), h_body.get()));
        }
        Handle h_rank = hs.create(vm().make_integer(rank));
        return ReadItem::datum(list_to_typed_array_impl(h_type_sym.get(), h_rank.get(), h_body.get()));
    }
    default:
        read_error(p, "Unknown # object: ~S", vm().list1(imm_char(static_cast<uint32_t>(c))));
    }
}

static thread_local int g_read_depth = 0;

ReadItem read_expr_once(PortObj* p, SCM port_scm, bool in_quote) {
    struct ReadDepthGuard {
        ReadDepthGuard() {
            vm().check_c_stack();
            ++g_read_depth;
        }
        ~ReadDepthGuard() noexcept { --g_read_depth; }
        ReadDepthGuard(const ReadDepthGuard&) = delete;
        ReadDepthGuard& operator=(const ReadDepthGuard&) = delete;
    } depth_guard;
    if (g_read_depth > 2048) {
        read_error(p, "nesting too deep");
    }
    skip_whitespace_and_comments(p, port_scm, !in_quote);
    long start_line = p->line;
    long start_col = p->column;
    int c = port_getc_fast(p);
    if (c == EOF) return ReadItem::eof();

    auto attach_pos = [&](SCM pair_obj) -> SCM {
        if (vm().read_opts.positions && is_pair(pair_obj)) {
            HandleScope hs(vm().heap());
            Handle h_pair = hs.create(pair_obj);
            SCM fname = port_filename_scm(as_obj<PortObj>(port_scm));
            vm().set_source_position(h_pair.get(), fname,
                                     static_cast<int64_t>(start_line),
                                     static_cast<int64_t>(start_col));
            return h_pair.get();
        }
        return pair_obj;
    };

    switch (c) {
    case '(':
        return ReadItem::datum(read_list(p, port_scm, ')', start_line, start_col));
    case ')':
        read_error(p, "unexpected \")\"");
    case '"':
        return ReadItem::datum(read_string(p));
    case '\'': {
        HandleScope hs(vm().heap());
        Handle h_d = hs.create(read_expr(p, port_scm, true));
        if (h_d.get().is_eof()) read_error(p, "end of file");
        return ReadItem::datum(attach_pos(vm().list2(RootedScm::from_rooted(vm().sym_quote), h_d)));
    }
    case '`': {
        HandleScope hs(vm().heap());
        Handle h_d = hs.create(read_expr(p, port_scm, true));
        if (h_d.get().is_eof()) read_error(p, "end of file");
        return ReadItem::datum(attach_pos(vm().list2(RootedScm::from_rooted(vm().sym_quasiquote), h_d)));
    }
    case ',': {
        HandleScope hs(vm().heap());
        if (port_peekc(p) == '@') {
            port_getc(p);
            Handle h_d = hs.create(read_expr(p, port_scm, true));
            if (h_d.get().is_eof()) read_error(p, "end of file");
            return ReadItem::datum(attach_pos(vm().list2(RootedScm::from_rooted(vm().sym_unquote_splicing), h_d)));
        }
        Handle h_d = hs.create(read_expr(p, port_scm, true));
        if (h_d.get().is_eof()) read_error(p, "end of file");
        return ReadItem::datum(attach_pos(vm().list2(RootedScm::from_rooted(vm().sym_unquote), h_d)));
    }
    case '#':
        return read_sharp_item(p, port_scm, start_line, start_col);
    default: {
        std::string tok;
        tok.push_back(static_cast<char>(c));
        tok += read_token(p);
        if (tok == ".") {
            read_error(p, "unexpected \".\"");
        }

        // Try parsing as number first (only tokens starting with digit, sign, or dot can be
        // radix-10 numeric literals in `read`; bare `inf.0`/`nan.0` read as symbols in Guile 1.8)
        if ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.') {
            SCM num = scm_string_to_number(tok, 10);
            if (num.is_true()) return ReadItem::datum(num);
        }

        // Check keyword read option ('prefix or 'postfix)
        if (vm().read_opts.keywords == ReadKeywordStyle::Prefix && tok.size() > 1 && tok[0] == ':') {
            std::string kw = tok.substr(1);
            if (vm().read_opts.case_insensitive) {
                for (char& ch : kw) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }
            return ReadItem::datum(vm().make_keyword(vm().make_symbol(kw)));
        }
        if (vm().read_opts.keywords == ReadKeywordStyle::Postfix && tok.size() > 1 && tok.back() == ':') {
            std::string kw = tok.substr(0, tok.size() - 1);
            if (vm().read_opts.case_insensitive) {
                for (char& ch : kw) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }
            return ReadItem::datum(vm().make_keyword(vm().make_symbol(kw)));
        }

        // Symbol
        if (vm().read_opts.case_insensitive) {
            for (char& ch : tok) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        return ReadItem::datum(vm().make_symbol(tok));
    }
    }
}

SCM read_expr(PortObj* p, SCM port_scm, bool in_quote) {
    bool q = in_quote;
    while (true) {
        ReadItem item = read_expr_once(p, port_scm, q);
        if (item.kind != ReadItem::Kind::CommentSkipped) return item.val;
        q = false;
    }
}

} // namespace

SCM VM::read_from_port(SCM port) {
    return guard_cpp_exceptions("read", [&]() -> SCM {
    if (!is_port(port) || !as_obj<PortObj>(port)->is_input || as_obj<PortObj>(port)->closed) {
        wrong_type_arg("read", 1, port, "open input port");
    }
    HandleScope hs(heap_);
    Handle h_port = hs.create(port);
    return read_expr(as_obj<PortObj>(h_port.get()), h_port.get());
    });
}

SCM VM::read_from_string(std::string_view s) {
    return guard_cpp_exceptions("read", [&]() -> SCM {
    HandleScope hs(heap_);
    Handle h_p = hs.create(make_input_string_port(std::string(s)));
    return read_from_port(h_p.get());
    });
}

void VM::init_read() {
    // Enable prefix keywords (:foo) by default? Wait: in Guile 1.8.8, let's check:
    // Actually in Guile 1.8.8, `read-options` default for `keywords` is `#f`, EXCEPT
    // `ice-9/boot-9.scm` uses `#:foo` AND `:use-module`! Wait: does boot-9 enable prefix keywords?
    // Let's check! `test-suite/lib.scm` uses `(define-module (test-suite lib) :use-module ...)`!
    // In Guile 1.8.8, `:use-module` is a SYMBOL in `define-module` unless keywords='prefix is set!
    // boot-9.scm handles BOTH `#:use-module` (keyword) AND `:use-module` (symbol)!
    // So keeping `read_opts.keywords = SCM_BOOL_F` matches Guile 1.8.8's exact default!

    define_proc("read", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        SCM port = (nargs >= 1 && !a[0].is_undefined()) ? a[0] : current_input_port();
        return read_from_port(port);
    });

    define_proc("read-hash-extend", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!a[0].is_char()) wrong_type_arg("read-hash-extend", 1, a[0], "char");
        if (!a[1].is_false() && !is_procedure(a[1])) {
            wrong_type_arg("read-hash-extend", 2, a[1], "procedure or #f");
        }
        // Remove existing entry for char a[0] (cycle- and malformed-alist-safe)
        SCM prev = SCM_EOL;
        for (CheckedListIter it(read_hash_procedures); it.has_next(); it.advance()) {
            SCM entry = it.current();
            if (is_pair(entry) && car(entry) == a[0]) {
                if (prev.is_null()) read_hash_procedures = cdr(it.pair());
                else set_cdr(RootedScm::from_rooted(prev), RootedScm::from_rooted(cdr(it.pair())));
                break;
            }
            prev = it.pair();
        }
        if (a[1].is_true()) {
            HandleScope hs(heap_);
            Handle h_a1 = hs.create(a[1]);
            Handle h_entry = hs.create(cons(imm_scm(a[0]), h_a1));
            read_hash_procedures = cons(h_entry, RootedScm::from_rooted(read_hash_procedures));
        }
        return SCM_UNSPECIFIED;
    });

    define_proc("read-hash-procedure", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!a[0].is_char()) wrong_type_arg("read-hash-procedure", 1, a[0], "char");
        return find_read_hash_proc(static_cast<int>(a[0].to_char()));
    });
}

} // namespace guile
