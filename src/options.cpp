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
#include <climits>
#include <cstdlib>
#include <variant>
#include <unordered_map>

namespace guile {

void VM::set_program_arguments(int argc, char** argv) {
    HandleScope hs(heap_);
    Handle h_lst = hs.create(SCM_EOL);
    Handle h_s = hs.create(SCM_BOOL_F);
    for (int i = argc - 1; i >= 0; --i) {
        h_s.set(make_string(argv[i] ? argv[i] : ""));
        h_lst.set(cons(h_s, h_lst));
    }
    program_args_ = h_lst.get();
}

void VM::set_program_arguments_list(SCM args) {
    program_args_ = args;
}

namespace {

enum class OptKind : uint8_t {
    BoolFlag,        // Present in list => true; absent => false
    NonNegIntArg,    // Followed by non-negative exact integer [0, INT_MAX]
    SizeArg,         // Followed by non-negative integer
    ScmArg,          // Followed by arbitrary SCM value
    KeywordsArg,     // #f, 'prefix, or 'postfix (read-options keywords)
    ShowFileNameArg, // #t, #f, or 'base (debug-options show-file-name)
    KeywordishArg,   // #f, #t, 'reader, or 'always (print-options quote-keywordish-symbols)
    NoopFlag,        // Valid Guile 1.8 flag accepted without stored state
    IgnoredArg,      // Valid Guile 1.8 value option accepted and discarded
};

using OptTarget = std::variant<
    std::monostate,
    bool*,
    int*,
    size_t*,
    ReadKeywordStyle*,
    ShowFileNameMode*,
    QuoteKeywordish*
>;

struct OptionSpec {
    const char* name;
    OptKind kind;
    const char* doc;        // nullptr => omitted from #t full listing
    OptTarget target = std::monostate{};
};

static SCM read_keywords_to_scm(VM& v, ReadKeywordStyle k) {
    switch (k) {
    case ReadKeywordStyle::Disabled: return SCM_BOOL_F;
    case ReadKeywordStyle::Prefix:   return v.sym_prefix;
    case ReadKeywordStyle::Postfix:  return v.sym_postfix;
    }
    return SCM_BOOL_F;
}

static SCM show_file_name_to_scm(VM& v, ShowFileNameMode m) {
    switch (m) {
    case ShowFileNameMode::Never: return SCM_BOOL_F;
    case ShowFileNameMode::Full:  return SCM_BOOL_T;
    case ShowFileNameMode::Base:  return v.make_symbol("base");
    }
    return SCM_BOOL_T;
}

static SCM quote_keywordish_to_scm(VM& v, QuoteKeywordish q) {
    switch (q) {
    case QuoteKeywordish::Never:  return SCM_BOOL_F;
    case QuoteKeywordish::Reader: return v.make_symbol("reader");
    case QuoteKeywordish::Always: return v.make_symbol("always");
    }
    return SCM_BOOL_F;
}

template <typename StateT, typename MakeSpecsFn>
SCM run_options_table(VM& v, const char* subr, StateT& live_state,
                      const SCM* a, size_t nargs, MakeSpecsFn make_specs) {
    auto render_list = [&](const StateT& st) -> SCM {
        StateT tmp = st;
        auto specs = make_specs(tmp);
        HandleScope hs(v.heap());
        Handle h_r = hs.create(SCM_EOL);
        Handle h_tmp = hs.create(SCM_BOOL_F);
        for (size_t i = specs.size(); i > 0; --i) {
            const auto& sp = specs[i - 1];
            switch (sp.kind) {
            case OptKind::BoolFlag:
                if (*std::get<bool*>(sp.target)) {
                    h_tmp.set(v.make_symbol(sp.name));
                    h_r.set(v.cons(h_tmp, h_r));
                }
                break;
            case OptKind::KeywordishArg:
                h_tmp.set(quote_keywordish_to_scm(v, *std::get<QuoteKeywordish*>(sp.target)));
                h_r.set(v.cons(h_tmp, h_r));
                h_tmp.set(v.make_symbol(sp.name));
                h_r.set(v.cons(h_tmp, h_r));
                break;
            case OptKind::NonNegIntArg:
                h_tmp.set(v.make_integer(*std::get<int*>(sp.target)));
                h_r.set(v.cons(h_tmp, h_r));
                h_tmp.set(v.make_symbol(sp.name));
                h_r.set(v.cons(h_tmp, h_r));
                break;
            case OptKind::SizeArg:
                h_tmp.set(v.make_uinteger(*std::get<size_t*>(sp.target)));
                h_r.set(v.cons(h_tmp, h_r));
                h_tmp.set(v.make_symbol(sp.name));
                h_r.set(v.cons(h_tmp, h_r));
                break;
            case OptKind::KeywordsArg:
                h_tmp.set(read_keywords_to_scm(v, *std::get<ReadKeywordStyle*>(sp.target)));
                h_r.set(v.cons(h_tmp, h_r));
                h_tmp.set(v.make_symbol(sp.name));
                h_r.set(v.cons(h_tmp, h_r));
                break;
            case OptKind::ShowFileNameArg:
                h_tmp.set(show_file_name_to_scm(v, *std::get<ShowFileNameMode*>(sp.target)));
                h_r.set(v.cons(h_tmp, h_r));
                h_tmp.set(v.make_symbol(sp.name));
                h_r.set(v.cons(h_tmp, h_r));
                break;
            case OptKind::ScmArg:
            case OptKind::NoopFlag:
            case OptKind::IgnoredArg:
                break;
            }
        }
        return h_r.get();
    };

    if (nargs == 0 || a[0].is_undefined() || a[0].is_false()) {
        return render_list(live_state);
    }
    if (!is_pair(a[0]) && !a[0].is_null()) {
        StateT tmp = live_state;
        auto specs = make_specs(tmp);
        HandleScope hs(v.heap());
        Handle h_r = hs.create(SCM_EOL);
        Handle h_val = hs.create(SCM_BOOL_F);
        Handle h_sym = hs.create(SCM_BOOL_F);
        Handle h_doc = hs.create(SCM_BOOL_F);
        Handle h_entry = hs.create(SCM_BOOL_F);
        for (size_t i = specs.size(); i > 0; --i) {
            const auto& sp = specs[i - 1];
            if (!sp.doc) continue;
            switch (sp.kind) {
            case OptKind::BoolFlag:
                h_val.set(SCM::from_bool(*std::get<bool*>(sp.target)));
                break;
            case OptKind::KeywordishArg:
                h_val.set(quote_keywordish_to_scm(v, *std::get<QuoteKeywordish*>(sp.target)));
                break;
            case OptKind::NonNegIntArg:
                h_val.set(v.make_integer(*std::get<int*>(sp.target)));
                break;
            case OptKind::SizeArg:
                h_val.set(v.make_uinteger(*std::get<size_t*>(sp.target)));
                break;
            case OptKind::KeywordsArg:
                h_val.set(read_keywords_to_scm(v, *std::get<ReadKeywordStyle*>(sp.target)));
                break;
            case OptKind::ShowFileNameArg:
                h_val.set(show_file_name_to_scm(v, *std::get<ShowFileNameMode*>(sp.target)));
                break;
            case OptKind::ScmArg:
            case OptKind::NoopFlag:
            case OptKind::IgnoredArg:
                continue;
            }
            h_sym.set(v.make_symbol(sp.name));
            h_doc.set(v.make_string(sp.doc));
            h_entry.set(v.list3(h_sym, h_val, h_doc));
            h_r.set(v.cons(h_entry, h_r));
        }
        return h_r.get();
    }
    if (is_pair(a[0]) || a[0].is_null()) {
        if (scm_ilength(a[0]) < 0) {
            v.wrong_type_arg(subr, 1, a[0], "proper list");
        }
        // Atomic validate-then-commit on temporary copy (StateT holds zero GC SCM pointers!)
        // Guile 1.8.8 options.c:clear only boolean flags, preserving non-boolean option values.
        StateT next = live_state;
        auto specs = make_specs(next);
        for (const auto& sp : specs) {
            if (sp.kind == OptKind::BoolFlag) {
                *std::get<bool*>(sp.target) = false;
            }
        }
        HandleScope hs(v.heap());
        Handle h_cur = hs.create(a[0]);
        Handle h_k = hs.create(SCM_BOOL_F);
        Handle h_val = hs.create(SCM_BOOL_F);
        while (is_pair(h_cur.get())) {
            SCM k = car(h_cur.get());
            h_k.set(k);
            h_cur.set(cdr(h_cur.get()));
            const OptionSpec* matched = nullptr;
            if (is_symbol(k) && as_obj<SymbolObj>(k)->interned) {
                const std::string& kname = as_obj<SymbolObj>(k)->name;
                for (const auto& sp : specs) {
                    if (kname == sp.name) { matched = &sp; break; }
                }
            }
            if (!matched) {
                v.misc_error(subr, "Unknown option: ~S", v.list1(h_k));
            }
            switch (matched->kind) {
            case OptKind::BoolFlag:
                *std::get<bool*>(matched->target) = true;
                break;
            case OptKind::NoopFlag:
                break;
            case OptKind::NonNegIntArg: {
                if (!is_pair(h_cur.get())) v.misc_error(subr, "Missing argument for option: ~S", v.list1(h_k));
                SCM arg = car(h_cur.get());
                int64_t ival = scm_to_int64(arg, subr, 1);
                if (ival < 0 || ival > INT_MAX) v.out_of_range(subr, arg);
                *std::get<int*>(matched->target) = static_cast<int>(ival);
                h_cur.set(cdr(h_cur.get()));
                break;
            }
            case OptKind::SizeArg: {
                if (!is_pair(h_cur.get())) v.misc_error(subr, "Missing argument for option: ~S", v.list1(h_k));
                SCM arg = car(h_cur.get());
                int64_t sval = scm_to_int64(arg, subr, 1);
                if (sval < 0) v.out_of_range(subr, arg);
                constexpr size_t MAX_SIZE_OPT = std::numeric_limits<size_t>::max() / (sizeof(void*) * 2);
                *std::get<size_t*>(matched->target) = std::min<size_t>(static_cast<size_t>(sval), MAX_SIZE_OPT);
                h_cur.set(cdr(h_cur.get()));
                break;
            }
            case OptKind::ScmArg:
                if (!is_pair(h_cur.get())) v.misc_error(subr, "Missing argument for option: ~S", v.list1(h_k));
                h_cur.set(cdr(h_cur.get()));
                break;
            case OptKind::KeywordsArg: {
                if (!is_pair(h_cur.get())) v.misc_error(subr, "Missing argument for option: ~S", v.list1(h_k));
                SCM val = car(h_cur.get());
                h_val.set(val);
                if (val == SCM_BOOL_F) {
                    *std::get<ReadKeywordStyle*>(matched->target) = ReadKeywordStyle::Disabled;
                } else if (val == v.sym_prefix) {
                    *std::get<ReadKeywordStyle*>(matched->target) = ReadKeywordStyle::Prefix;
                } else if (val == v.sym_postfix) {
                    *std::get<ReadKeywordStyle*>(matched->target) = ReadKeywordStyle::Postfix;
                } else {
                    v.misc_error(subr, "Invalid argument for option keywords: ~S", v.list1(h_val));
                }
                h_cur.set(cdr(h_cur.get()));
                break;
            }
            case OptKind::ShowFileNameArg: {
                if (!is_pair(h_cur.get())) v.misc_error(subr, "Missing argument for option: ~S", v.list1(h_k));
                SCM val = car(h_cur.get());
                h_val.set(val);
                if (val == SCM_BOOL_T) {
                    *std::get<ShowFileNameMode*>(matched->target) = ShowFileNameMode::Full;
                } else if (val == SCM_BOOL_F) {
                    *std::get<ShowFileNameMode*>(matched->target) = ShowFileNameMode::Never;
                } else if (is_symbol(val) && as_obj<SymbolObj>(val)->interned && as_obj<SymbolObj>(val)->name == "base") {
                    *std::get<ShowFileNameMode*>(matched->target) = ShowFileNameMode::Base;
                } else {
                    v.misc_error(subr, "Invalid argument for option show-file-name: ~S", v.list1(h_val));
                }
                h_cur.set(cdr(h_cur.get()));
                break;
            }
            case OptKind::IgnoredArg:
                if (!is_pair(h_cur.get())) v.misc_error(subr, "Missing argument for option: ~S", v.list1(h_k));
                h_cur.set(cdr(h_cur.get()));
                break;
            case OptKind::KeywordishArg: {
                if (!is_pair(h_cur.get())) v.misc_error(subr, "Missing argument for option: ~S", v.list1(h_k));
                SCM val = car(h_cur.get());
                h_val.set(val);
                if (val.is_false()) {
                    *std::get<QuoteKeywordish*>(matched->target) = QuoteKeywordish::Never;
                } else if (val == SCM_BOOL_T || (is_symbol(val) && as_obj<SymbolObj>(val)->interned && as_obj<SymbolObj>(val)->name == "reader")) {
                    *std::get<QuoteKeywordish*>(matched->target) = QuoteKeywordish::Reader;
                } else if (is_symbol(val) && as_obj<SymbolObj>(val)->interned && as_obj<SymbolObj>(val)->name == "always") {
                    *std::get<QuoteKeywordish*>(matched->target) = QuoteKeywordish::Always;
                } else {
                    v.misc_error(subr, "Invalid argument for option quote-keywordish-symbols: ~S", v.list1(h_val));
                }
                h_cur.set(cdr(h_cur.get()));
                break;
            }
            }
        }
        if (!h_cur.get().is_null()) {
            v.wrong_type_arg(subr, 1, a[0], "proper list");
        }
        live_state = next;
    }
    return render_list(live_state);
}

} // namespace

static SCM options_interface_read(VM& v, const SCM* a, size_t nargs) {
    return run_options_table(v, "read-options", v.read_opts, a, nargs, [](ReadOptions& o) {
        return std::vector<OptionSpec>{
            {"copy", OptKind::BoolFlag, "Copy source code expressions.", &o.copy_source},
            {"positions", OptKind::BoolFlag, "Record positions of source code expressions.", &o.positions},
            {"case-insensitive", OptKind::BoolFlag, "Convert symbols to lower case.", &o.case_insensitive},
            {"keywords", OptKind::KeywordsArg, "Style of keyword recognition: #f, 'prefix or 'postfix.", &o.keywords},
            {"r6rs-hex-escapes", OptKind::BoolFlag, "Use R6RS variable-length character and string hex escapes.", &o.r6rs_hex_escapes},
        };
    });
}

static SCM options_interface_print(VM& v, const SCM* a, size_t nargs) {
    return run_options_table(v, "print-options", v.print_opts, a, nargs, [](PrintOptions& o) {
        return std::vector<OptionSpec>{
            {"closures", OptKind::BoolFlag, "Print closures.", &o.closures},
            {"source", OptKind::BoolFlag, "Print closure source.", &o.source},
            {"highlight-objects", OptKind::BoolFlag, "Highlight objects.", &o.highlight_objects},
            {"quote-keywordish-symbols", OptKind::KeywordishArg, "How to print symbols that have special syntax as keywords.", &o.quote_keywordish_symbols},
            {"escape-newlines", OptKind::BoolFlag, "Render newlines as \\n when printing using `write'.", &o.escape_newlines},
            {"highlight-prefix", OptKind::IgnoredArg, nullptr},
            {"highlight-suffix", OptKind::IgnoredArg, nullptr},
            {"closure-hook", OptKind::IgnoredArg, nullptr},
        };
    });
}

static SCM options_interface_eval(VM& v, const SCM* a, size_t nargs) {
    return run_options_table(v, "eval-options", v.eval_opts, a, nargs, [](EvalOptions& o) {
        return std::vector<OptionSpec>{
            {"stack", OptKind::NonNegIntArg, "Size of stack.", &o.stack_limit},
        };
    });
}

static SCM options_interface_debug(VM& v, const SCM* a, size_t nargs) {
    return run_options_table(v, "debug-options", v.debug_opts, a, nargs, [](DebugOptions& o) {
        return std::vector<OptionSpec>{
            {"debug", OptKind::BoolFlag, "Use the debugging evaluator.", &o.debug},
            {"backtrace", OptKind::BoolFlag, "Show backtrace on error.", &o.backtrace},
            {"backwards", OptKind::BoolFlag, "Display backtrace in anti-chronological order.", &o.backwards},
            {"show-file-name", OptKind::ShowFileNameArg, "Show file names and line numbers instead of backtrace.", &o.show_file_name},
            {"procnames", OptKind::BoolFlag, "Record procedure names at definition.", &o.procnames},
            {"cheap", OptKind::BoolFlag, "Flyweight representation of the stack at traps.", &o.cheap},
            {"trace", OptKind::BoolFlag, "Trace mode.", &o.trace},
            {"traps", OptKind::NoopFlag, nullptr},
            {"enter-frame", OptKind::NoopFlag, nullptr},
            {"apply-frame", OptKind::NoopFlag, nullptr},
            {"exit-frame", OptKind::NoopFlag, nullptr},
            {"depth", OptKind::NonNegIntArg, "Maximal length of printed backtrace.", &o.depth},
            {"maxdepth", OptKind::NonNegIntArg, "Maximal number of stored backtrace frames.", &o.maxdepth},
            {"frames", OptKind::NonNegIntArg, "Maximum number of tail-recursive frames in backtrace.", &o.frames},
            {"indent", OptKind::NonNegIntArg, "Maximal indentation in backtrace.", &o.indent},
            {"width", OptKind::NonNegIntArg, "Maximal width of backtrace.", &o.width},
            {"stack", OptKind::SizeArg, "Size of Lisp stack.", &o.stack},
        };
    });
}

static SCM options_interface_traps(VM& v, const SCM* a, size_t nargs) {
    const char* subr = "evaluator-traps-interface";
    auto render_traps = [&]() -> SCM {
        HandleScope hs(v.heap());
        Handle h_r = hs.create(SCM_EOL);
        Handle h_sym = hs.create(SCM_BOOL_F);
        Handle h_val = hs.create(SCM_BOOL_F);
        auto push_flag = [&](const char* nm, bool on) {
            if (on) {
                h_sym.set(v.make_symbol(nm));
                h_r.set(v.cons(h_sym, h_r));
            }
        };
        auto push_val = [&](const char* nm, SCM val) {
            h_val.set(val);
            h_r.set(v.cons(h_val, h_r));
            h_sym.set(v.make_symbol(nm));
            h_r.set(v.cons(h_sym, h_r));
        };
        push_flag("cheap", v.trap_opts.cheap);
        push_flag("traps", v.trap_opts.traps);
        push_flag("enter-frame", v.trap_opts.enter_frame);
        push_flag("apply-frame", v.trap_opts.apply_frame);
        push_flag("exit-frame", v.trap_opts.exit_frame);
        push_val("enter-frame-handler", v.trap_enter_frame_handler);
        push_val("apply-frame-handler", v.trap_apply_frame_handler);
        push_val("exit-frame-handler", v.trap_exit_frame_handler);
        return h_r.get();
    };
    if (nargs == 0 || a[0].is_undefined() || a[0].is_false()) {
        return render_traps();
    }
    if (!is_pair(a[0]) && !a[0].is_null()) {
        HandleScope hs(v.heap());
        Handle h_r = hs.create(SCM_EOL);
        Handle h_sym = hs.create(SCM_BOOL_F);
        Handle h_val = hs.create(SCM_BOOL_F);
        Handle h_doc = hs.create(SCM_BOOL_F);
        Handle h_entry = hs.create(SCM_BOOL_F);
        auto add_help = [&](const char* nm, SCM val, const char* doc) {
            h_val.set(val);
            h_sym.set(v.make_symbol(nm));
            h_doc.set(v.make_string(doc));
            h_entry.set(v.list3(h_sym, h_val, h_doc));
            h_r.set(v.cons(h_entry, h_r));
        };
        add_help("traps", SCM::from_bool(v.trap_opts.traps), "Enable evaluator traps.");
        add_help("enter-frame", SCM::from_bool(v.trap_opts.enter_frame), "Trap when eval enters new frame.");
        add_help("apply-frame", SCM::from_bool(v.trap_opts.apply_frame), "Trap when entering apply.");
        add_help("exit-frame", SCM::from_bool(v.trap_opts.exit_frame), "Trap when exiting eval or apply.");
        add_help("cheap", SCM::from_bool(v.trap_opts.cheap), "Flyweight representation of the stack at traps.");
        add_help("enter-frame-handler", v.trap_enter_frame_handler, "Handler for enter-frame traps.");
        add_help("apply-frame-handler", v.trap_apply_frame_handler, "Handler for apply-frame traps.");
        add_help("exit-frame-handler", v.trap_exit_frame_handler, "Handler for exit-frame traps.");
        return h_r.get();
    }
    if (scm_ilength(a[0]) < 0) v.wrong_type_arg(subr, 1, a[0], "proper list");
    TrapOptions next{};
    HandleScope hs(v.heap());
    Handle h_cur = hs.create(a[0]);
    Handle h_k = hs.create(SCM_BOOL_F);
    Handle h_enter = hs.create(v.trap_enter_frame_handler);
    Handle h_apply = hs.create(v.trap_apply_frame_handler);
    Handle h_exit = hs.create(v.trap_exit_frame_handler);
    while (is_pair(h_cur.get())) {
        SCM k = car(h_cur.get());
        h_k.set(k);
        h_cur.set(cdr(h_cur.get()));
        if (!is_symbol(k) || !as_obj<SymbolObj>(k)->interned) {
            v.misc_error(subr, "Unknown option: ~S", v.list1(h_k));
        }
        const std::string& nm = as_obj<SymbolObj>(k)->name;
        if (nm == "traps") { next.traps = true; }
        else if (nm == "enter-frame") { next.enter_frame = true; }
        else if (nm == "apply-frame") { next.apply_frame = true; }
        else if (nm == "exit-frame") { next.exit_frame = true; }
        else if (nm == "cheap") { next.cheap = true; }
        else if (nm == "enter-frame-handler" || nm == "apply-frame-handler" || nm == "exit-frame-handler") {
            if (!is_pair(h_cur.get())) v.misc_error(subr, "Missing argument for option: ~S", v.list1(h_k));
            SCM val = car(h_cur.get());
            h_cur.set(cdr(h_cur.get()));
            if (nm == "enter-frame-handler") h_enter.set(val);
            else if (nm == "apply-frame-handler") h_apply.set(val);
            else h_exit.set(val);
        } else {
            v.misc_error(subr, "Unknown option: ~S", v.list1(h_k));
        }
    }
    v.trap_opts = next;
    v.trap_enter_frame_handler = h_enter.get();
    v.trap_apply_frame_handler = h_apply.get();
    v.trap_exit_frame_handler = h_exit.get();
    return render_traps();
}

void VM::init_options() {
    // Version primitives
    define_proc("version", 0, 0, false, [this](const SCM*, size_t) -> SCM { return make_string("1.8.8"); });
    define_proc("major-version", 0, 0, false, [this](const SCM*, size_t) -> SCM { return make_string("1"); });
    define_proc("minor-version", 0, 0, false, [this](const SCM*, size_t) -> SCM { return make_string("8"); });
    define_proc("micro-version", 0, 0, false, [this](const SCM*, size_t) -> SCM { return make_string("8"); });
    define_proc("effective-version", 0, 0, false, [this](const SCM*, size_t) -> SCM { return make_string("1.8"); });

    // Program arguments
    auto prog_args_fn = [this](const SCM*, size_t) -> SCM { return program_args_; };
    define_proc("program-arguments", 0, 0, false, prog_args_fn);
    define_proc("command-line", 0, 0, false, prog_args_fn);
    define_proc("set-program-arguments", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        program_args_ = a[0];
        return SCM_UNSPECIFIED;
    });

    // Features
    {
        HandleScope hs_feats(heap_);
        Handle h_feats = hs_feats.create(SCM_EOL);
        Handle h_fsym = hs_feats.create(SCM_BOOL_F);
        for (const char* f : {"guile", "r5rs", "inexact", "complex", "delay", "posix", "regex", "socket", "net-db", "random", "array", "sort", "values", "debug-extensions", "current-time", "srfi-4", "srfi-13", "srfi-14", "srfi-61"}) {
            h_fsym.set(make_symbol(f));
            h_feats.set(cons(h_fsym, h_feats));
        }
        features_var = define("*features*", h_feats.get());
    }
    define_proc("add-feature!", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_symbol(a[0])) wrong_type_arg("add-feature!", 1, a[0], "symbol");
        HandleScope hs(heap_);
        Handle h_feat = hs.create(a[0]);
        Handle h_cur = hs.create(as_obj<VariableObj>(features_var)->value);
        if (scm_memq(h_feat.get(), h_cur.get()).is_false()) {
            SCM next = cons(h_feat, h_cur);
            set_variable_value(as_obj<VariableObj>(features_var), next);
        }
        return SCM_UNSPECIFIED;
    });

    // Options interfaces
    define_proc("read-options-interface", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        return options_interface_read(*this, a, nargs);
    });
    define_proc("print-options-interface", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        return options_interface_print(*this, a, nargs);
    });
    define_proc("eval-options-interface", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        return options_interface_eval(*this, a, nargs);
    });
    define_proc("debug-options-interface", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        return options_interface_debug(*this, a, nargs);
    });
    define_proc("evaluator-traps-interface", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        return options_interface_traps(*this, a, nargs);
    });

    // Deprecation
    define_proc("include-deprecated-features", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return SCM::from_bool(include_deprecated);
    });
    define_proc("issue-deprecation-warning", 0, 0, true, [this](const SCM* a, size_t nargs) -> SCM {
        if (warn_deprecated) {
            HandleScope hs(heap_);
            Handle h_lst = hs.create(nargs > 0 ? a[0] : SCM_EOL);
            Handle h_errp = hs.create(current_error_port());
            if (!is_port(h_errp.get()) || !as_obj<PortObj>(h_errp.get())->is_output || as_obj<PortObj>(h_errp.get())->closed) {
                wrong_type_arg("issue-deprecation-warning", 1, h_errp.get(), "open output port");
            }
            while (is_pair(h_lst.get())) {
                write_to_port(car(h_lst.get()), h_errp.get(), true);
                h_lst.set(cdr(h_lst.get()));
            }
            port_putc(as_obj<PortObj>(h_errp.get()), '\n');
        }
        return SCM_UNSPECIFIED;
    });

    // GC primitives
    subr_gc = define_proc("gc", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        if (!in_before_gc_hook && is_hook(before_gc_hook) && !as_obj<HookObj>(before_gc_hook)->procs.is_null()) {
            in_before_gc_hook = true;
            struct ResetBeforeGc {
                bool& flag;
                ~ResetBeforeGc() { flag = false; }
            } reset_guard{in_before_gc_hook};
            HandleScope hs(heap_);
            Handle h_procs = hs.create(scm_list_copy(as_obj<HookObj>(before_gc_hook)->procs));
            while (is_pair(h_procs.get())) {
                call0(car(h_procs.get()));
                h_procs.set(cdr(h_procs.get()));
            }
        }
        heap_.collect();
        check_pending_signals();
        return SCM_UNSPECIFIED;
    });
    define_proc("gc-stats", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        HandleScope hs(heap_);
        Handle h_r = hs.create(SCM_EOL);
        auto push_stat = [&](const char* key, SCM val) {
            Handle h_v = hs.create(val);
            Handle h_k = hs.create(make_symbol(key));
            Handle h_entry = hs.create(cons(h_k, h_v));
            h_r.set(cons(h_entry, h_r));
        };
        push_stat("gc-time-taken", make_integer(static_cast<int64_t>(heap_.gc_time_sec() * 1000000.0)));
        push_stat("cells-allocated", make_uinteger(heap_.live_count()));
        push_stat("heap-size", make_uinteger(heap_.gc_threshold()));
        push_stat("gc-times", make_uinteger(heap_.gc_times()));
        push_stat("total-cells-allocated", make_uinteger(heap_.total_allocated()));
        push_stat("live-bytes", make_uinteger(heap_.live_bytes()));
        push_stat("heap-bytes", make_uinteger(heap_.heap_bytes()));
        return h_r.get();
    });
    define_proc("gc-live-object-stats", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        std::unordered_map<std::string, size_t> counts;
        for (Obj* cur = heap_.all_objects(); cur; cur = cur->gc_next) {
            const char* nm = "object";
            switch (cur->tag) {
            case ObjTag::Pair: nm = "pair"; break;
            case ObjTag::Symbol: nm = "symbol"; break;
            case ObjTag::String: nm = "string"; break;
            case ObjTag::Vector: nm = "vector"; break;
            case ObjTag::Closure: nm = "closure"; break;
            case ObjTag::Subr: nm = "subr"; break;
            case ObjTag::Struct: nm = "struct"; break;
            case ObjTag::HashTable: nm = "hashtable"; break;
            case ObjTag::Port: nm = "port"; break;
            case ObjTag::Variable: nm = "variable"; break;
            case ObjTag::EvalClosure: nm = "eval-closure"; break;
            default: nm = "other"; break;
            }
            counts[nm]++;
        }
        size_t bp = 0, bc = 0, br = 0, bs = 0, bbx = 0;
        heap_.count_bump_live(bp, bc, br, bs, bbx);
        if (bp > 0) counts["pair"] += bp;
        if (bc + heap_.closure_live() > 0) counts["closure"] += bc + heap_.closure_live();
        if (br > 0) counts["real"] += br;
        if (bs + heap_.struct_live() > 0) counts["struct"] += bs + heap_.struct_live();
        if (heap_.var_live() > 0) counts["variable"] += heap_.var_live();
        if (heap_.eval_closure_live() > 0) counts["eval-closure"] += heap_.eval_closure_live();
        if (heap_.string_live() > 0) counts["string"] += heap_.string_live();
        if (heap_.symbol_live() > 0) counts["symbol"] += heap_.symbol_live();
        if (heap_.vector_live() > 0) counts["vector"] += heap_.vector_live();
        if (heap_.hashtable_live() > 0) counts["hashtable"] += heap_.hashtable_live();
        size_t other_slab = bbx + heap_.bignum_live() +
                            heap_.frac_live() + heap_.dynwind_live() + heap_.continuation_live();
        if (other_slab > 0) counts["other"] += other_slab;
        HandleScope hs(heap_);
        Handle h_r = hs.create(SCM_EOL);
        for (auto& [k, v] : counts) {
            Handle h_k = hs.create(make_string(k));
            Handle h_v = hs.create(make_uinteger(v));
            Handle h_entry = hs.create(cons(h_k, h_v));
            h_r.set(cons(h_entry, h_r));
        }
        return h_r.get();
    });
    define_proc("gc-set-debug-check-freelist!", 1, 0, false, [](const SCM*, size_t) -> SCM {
        return SCM_UNSPECIFIED;
    });

    // Built-in noop / misc
    define_proc("noop", 0, 0, true, [](const SCM* a, size_t nargs) -> SCM {
        SCM lst = nargs > 0 ? a[0] : SCM_EOL;
        return is_pair(lst) ? car(lst) : SCM_BOOL_F;
    });
    define_proc("quit", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        SCM arg = (nargs >= 1 && !a[0].is_undefined()) ? list1(RootedScm::from_rooted(a[0])) : SCM_EOL;
        throw_scm(sym_quit, arg);
    });
    define_proc("exit", 0, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        SCM arg = (nargs >= 1 && !a[0].is_undefined()) ? list1(RootedScm::from_rooted(a[0])) : SCM_EOL;
        throw_scm(sym_quit, arg);
    });
    define_proc("primitive-exit", 0, 1, false, [](const SCM* a, size_t nargs) -> SCM {
        int code = 0;
        if (nargs >= 1 && !a[0].is_undefined()) {
            code = normalize_exit_status(a[0], "primitive-exit");
        }
        flush_all_ports();
        std::_Exit(code);
    });
}

int VM::normalize_exit_status(SCM arg, const char* subr) {
    if (arg.is_false()) return 1;
    if (arg == SCM_BOOL_T) return 0;
    if (is_exact_integer(arg)) {
        int64_t val = scm_to_int64(arg, subr, 1);
        int code = static_cast<int>(val & 0xFF);
        if (val != 0 && code == 0) code = 1;
        return code;
    }
    vm().wrong_type_arg(subr, 1, arg, "integer or boolean");
}

} // namespace guile
