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
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#include <cstring>
#include <cstdlib>
#include <cctype>
#include <unistd.h>
#include <variant>

using namespace guile;

static void print_usage() {
    std::cout <<
        "Usage: guile [OPTION]... [FILE]...\n"
        "Evaluate Scheme code, interactively or from a script.\n\n"
        "  [-s] FILE      load Scheme source code from FILE, and exit\n"
        "  -c EXPR        evaluate Scheme expression EXPR, and exit\n"
        "  --             stop scanning arguments; run interactively\n"
        "  -l FILE        load Scheme source code from FILE\n"
        "  -e FUNCTION    after reading script, apply FUNCTION to command line arguments\n"
        "  -L DIRECTORY   add DIRECTORY to the front of the module load path\n"
        "  -x EXTENSION   add EXTENSION to the front of %load-extensions\n"
        "  --use-srfi=LS  load SRFI modules (comma-separated numbers)\n"
        "  --debug        start with debugging evaluator and backtraces\n"
        "  --no-debug     start with normal evaluator (disables --debug)\n"
        "  --jit          enable ARM64 native JIT compiler (default; env GUILE_JIT=1)\n"
        "  --no-jit       disable ARM64 native JIT compiler (bytecode VM only; env GUILE_JIT=0)\n"
        "  --engine=MODE  select execution engine: vm or jit\n"
        "  -q             inhibit loading of user init file\n"
        "  -h, --help     display this help and exit\n"
        "  -v, --version  display version information and exit\n";
}

static void print_version() {
#ifndef GUILE_CPP_RELEASE_VERSION
#define GUILE_CPP_RELEASE_VERSION "0.1.0"
#endif
    std::cout << "Guile 1.8.8 (guile_cpp " << GUILE_CPP_RELEASE_VERSION << ")\n";
}

static void run_exit_hook(VM& v) {
    if (v.in_exit_hook || !v.is_initialized()) return;
    struct ExitHookGuard {
        bool& flag;
        explicit ExitHookGuard(bool& f) noexcept : flag(f) { flag = true; }
        ~ExitHookGuard() noexcept { flag = false; }
    } guard(v.in_exit_hook);
    try {
        SCM hook = v.exit_hook;
        SCM var = v.lookup("exit-hook");
        if (is_variable(var) && !as_obj<VariableObj>(var)->value.is_undefined() &&
            is_hook(as_obj<VariableObj>(var)->value)) {
            hook = as_obj<VariableObj>(var)->value;
        }
        if (!is_hook(hook) || as_obj<HookObj>(hook)->procs.is_null()) return;
        HandleScope hs(v.heap());
        Handle h_procs = hs.create(scm_list_copy(as_obj<HookObj>(hook)->procs));
        while (is_pair(h_procs.get())) {
            v.call0(car(h_procs.get()));
            h_procs.set(cdr(h_procs.get()));
        }
    } catch (...) {
        // Do not let an exit-hook lookup or callback throw prevent normal process teardown/flushing.
    }
}

static int handle_top_level_throw(VM& v, const SchemeThrow& ex) {
    HandleScope hs(v.heap());
    Handle h_key = hs.create(ex.key);
    Handle h_args = hs.create(ex.args);
    if (h_key.get() == v.sym_quit) {
        if (is_pair(h_args.get())) {
            SCM arg = car(h_args.get());
            if (arg.is_false() || arg == SCM_BOOL_T || is_exact_integer(arg)) {
                try {
                    return VM::normalize_exit_status(arg, "quit");
                } catch (...) {
                    return 1;
                }
            }
        }
        return 0;
    }
    SCM errp = v.current_error_port();
    if (!is_port(errp) || as_obj<PortObj>(errp)->closed) return 1;
    Handle h_errp = hs.create(errp);
    try {
        port_puts(as_obj<PortObj>(h_errp.get()), "ERROR: ");
        SCM args = h_args.get();
        if (is_pair(args) && is_pair(cdr(args)) && is_pair(cdr(cdr(args))) &&
            (car(args).is_false() || is_string(car(args))) &&
            is_string(car(cdr(args)))) {
            SCM subr = car(args);
            SCM msg = car(cdr(args));
            SCM margs = car(cdr(cdr(args)));
            SCM rest = is_pair(cdr(cdr(cdr(args)))) ? car(cdr(cdr(cdr(args)))) : SCM_BOOL_F;
            display_error_impl(SCM_BOOL_F, h_errp.get(), subr, msg, margs, rest);
        } else {
            port_puts(as_obj<PortObj>(h_errp.get()), "Throw to key `");
            v.write_to_port(h_key.get(), h_errp.get(), true);
            port_puts(as_obj<PortObj>(h_errp.get()), "' with args `");
            v.write_to_port(h_args.get(), h_errp.get(), false);
            port_puts(as_obj<PortObj>(h_errp.get()), "'.\n");
        }
        port_flush(as_obj<PortObj>(h_errp.get()));
    } catch (...) {
        std::cerr << "ERROR: uncaught exception while reporting error\n";
    }
    return 1;
}

static void run_repl(VM& v) {
    bool interactive = isatty(STDIN_FILENO) != 0;
    while (true) {
        try {
            HandleScope hs(v.heap());
            if (interactive) {
                Handle h_out = hs.create(v.current_output_port());
                if (is_port(h_out.get()) && as_obj<PortObj>(h_out.get())->is_output && !as_obj<PortObj>(h_out.get())->closed) {
                    port_puts(as_obj<PortObj>(h_out.get()), "guile> ");
                    if (!as_obj<PortObj>(h_out.get())->closed) {
                        port_flush(as_obj<PortObj>(h_out.get()));
                    }
                }
            }
            Handle h_in = hs.create(v.current_input_port());
            if (!is_port(h_in.get()) || !as_obj<PortObj>(h_in.get())->is_input ||
                as_obj<PortObj>(h_in.get())->closed) {
                break;
            }
            Handle h_form = hs.create(v.read_from_port(h_in.get()));
            if (h_form.get().is_eof()) {
                Handle h_out = hs.create(v.current_output_port());
                if (interactive && is_port(h_out.get()) && as_obj<PortObj>(h_out.get())->is_output && !as_obj<PortObj>(h_out.get())->closed) {
                    port_putc(as_obj<PortObj>(h_out.get()), '\n');
                }
                break;
            }
            Handle h_res = hs.create(v.primitive_eval(h_form.get()));
            if (h_res.get() != SCM_UNSPECIFIED) {
                Handle h_out = hs.create(v.current_output_port());
                if (is_port(h_out.get()) && as_obj<PortObj>(h_out.get())->is_output && !as_obj<PortObj>(h_out.get())->closed) {
                    v.write_to_port(h_res.get(), h_out.get(), false);
                    if (!as_obj<PortObj>(h_out.get())->closed) {
                        port_putc(as_obj<PortObj>(h_out.get()), '\n');
                    }
                    if (!as_obj<PortObj>(h_out.get())->closed) {
                        port_flush(as_obj<PortObj>(h_out.get()));
                    }
                }
            }
        } catch (const SchemeThrow& ex) {
            // Root & extract exit code BEFORE flush_all_ports() so any GC in a soft-port
            // flush callback cannot collect ex.key / ex.args!
            if (ex.key == v.sym_quit) {
                int code = handle_top_level_throw(v, ex);
                run_exit_hook(v);
                flush_all_ports();
                std::exit(code);
            }
            handle_top_level_throw(v, ex);
        } catch (const ContinuationEscape&) {
            std::cerr << "ERROR: uncaught continuation escape in REPL\n";
        } catch (const std::exception& ex) {
            std::cerr << "ERROR: " << ex.what() << "\n";
        } catch (...) {
            std::cerr << "ERROR: uncaught internal exception in REPL\n";
        }
    }
}

int main(int argc, char** argv) {
    auto& v = vm();

    bool do_boot = true;
    std::vector<std::string> load_paths;
    std::vector<std::string> load_extensions;
    std::vector<std::string> preload_files;
    std::vector<std::string> srfis;
    struct ReplMode {};
    struct EvalMode { std::string expr; };
    struct ScriptMode { std::string file; };
    std::variant<ReplMode, EvalMode, ScriptMode> exec_mode = ReplMode{};
    const char* prog_name = (argc > 0 && argv && argv[0]) ? argv[0] : "guile";
    std::string entry_point;
    bool has_entry_point = false;
    bool debug_mode = false;
    bool jit_enabled = true;
    if (const char* env_jit = std::getenv("GUILE_JIT")) {
        if (std::strcmp(env_jit, "0") == 0 || std::strcmp(env_jit, "off") == 0 ||
            std::strcmp(env_jit, "false") == 0 || std::strcmp(env_jit, "no") == 0) {
            jit_enabled = false;
        } else if (std::strcmp(env_jit, "1") == 0 || std::strcmp(env_jit, "on") == 0 ||
                   std::strcmp(env_jit, "true") == 0 || std::strcmp(env_jit, "yes") == 0) {
            jit_enabled = true;
        }
    }
    if (const char* env_eng = std::getenv("GUILE_ENGINE")) {
        if (std::strcmp(env_eng, "vm") == 0) jit_enabled = false;
        else if (std::strcmp(env_eng, "jit") == 0) jit_enabled = true;
    }
    std::vector<std::string> script_args;
    std::vector<std::string> cli_args;
    for (int i = 1; i < argc; ++i) cli_args.emplace_back(argv[i]);

    auto read_meta_args = [](const std::string& path, std::vector<std::string>& out, std::string& err) -> bool {
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            err = "guile: cannot open meta-switch script `" + path + "'";
            return false;
        }
        // Skip first line (#!... \) with a 64 KiB total meta-header cap to prevent OOM on special files
        constexpr size_t MAX_META_BYTES = 64 * 1024;
        constexpr size_t MAX_META_TOKENS = 1024;
        size_t bytes_read = 0;
        int c;
        while ((c = in.get()) != EOF) {
            if (++bytes_read > MAX_META_BYTES) {
                err = "guile: meta-switch header too large in `" + path + "'";
                return false;
            }
            if (c == '\n') break;
        }
        // Tokenize Guile 1.8.8 meta-arguments up to `!#'
        std::string tok;
        bool in_tok = false;
        char quote = 0;
        while ((c = in.get()) != EOF) {
            if (++bytes_read > MAX_META_BYTES) {
                err = "guile: meta-switch header too large in `" + path + "'";
                return false;
            }
            char ch = static_cast<char>(c);
            if (quote) {
                if (ch == quote) {
                    quote = 0;
                } else if (quote == '"' && ch == '\\') {
                    int nxt = in.get();
                    if (nxt == EOF) break;
                    if (++bytes_read > MAX_META_BYTES) {
                        err = "guile: meta-switch header too large in `" + path + "'";
                        return false;
                    }
                    tok.push_back(static_cast<char>(nxt));
                } else {
                    tok.push_back(ch);
                }
                continue;
            }
            if (ch == '\'' || ch == '"') {
                quote = ch;
                in_tok = true;
                continue;
            }
            if (ch == '\\') {
                int nxt = in.get();
                if (nxt == EOF) break;
                if (++bytes_read > MAX_META_BYTES) {
                    err = "guile: meta-switch header too large in `" + path + "'";
                    return false;
                }
                if (nxt != '\n') {
                    tok.push_back(static_cast<char>(nxt));
                    in_tok = true;
                }
                continue;
            }
            if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f') {
                if (in_tok) {
                    if (tok == "!#") return true;
                    if (out.size() >= MAX_META_TOKENS) {
                        err = "guile: too many meta-switch arguments in `" + path + "'";
                        return false;
                    }
                    out.push_back(tok);
                    tok.clear();
                    in_tok = false;
                }
                continue;
            }
            tok.push_back(ch);
            in_tok = true;
        }
        if (in_tok && tok == "!#") return true;
        err = "guile: unterminated `!#' meta-switch header in `" + path + "'";
        return false;
    };

    int meta_depth = 0;
    for (size_t i = 0; i < cli_args.size(); ++i) {
        std::string arg = cli_args[i];
        if (arg == "\\") {
            if (i + 1 >= cli_args.size()) {
                std::cerr << "guile: missing argument to `\\' switch\n";
                return 1;
            }
            if (++meta_depth > 16) {
                std::cerr << "guile: meta-switch nesting limit exceeded\n";
                return 1;
            }
            std::vector<std::string> meta;
            std::string merr;
            if (!read_meta_args(cli_args[i + 1], meta, merr)) {
                std::cerr << merr << "\n";
                return 1;
            }
            cli_args.insert(cli_args.begin() + static_cast<std::ptrdiff_t>(i + 1), meta.begin(), meta.end());
            continue;
        }
        if (arg == "-h" || arg == "--help") { print_usage(); return 0; }
        if (arg == "-v" || arg == "--version") { print_version(); return 0; }
        if (arg == "-q" || arg == "-ds") continue;
        if (arg == "--no-boot") { do_boot = false; continue; }
        if (arg == "--debug") { debug_mode = true; continue; }
        if (arg == "--no-debug") { debug_mode = false; continue; }
        if (arg == "--no-jit") { jit_enabled = false; continue; }
        if (arg == "--jit") { jit_enabled = true; continue; }
        if (arg.rfind("--engine=", 0) == 0) {
            std::string m = arg.substr(9);
            if (m == "vm") jit_enabled = false;
            else if (m == "jit") jit_enabled = true;
            else {
                std::cerr << "Unknown engine mode: " << m << " (expected vm or jit)\n";
                return 1;
            }
            continue;
        }
        if (arg == "-L") {
            if (i + 1 >= cli_args.size()) { std::cerr << "guile: missing argument to `-L' switch\n"; return 1; }
            load_paths.push_back(cli_args[++i]);
            continue;
        }
        if (arg == "-x") {
            if (i + 1 >= cli_args.size()) { std::cerr << "guile: missing argument to `-x' switch\n"; return 1; }
            load_extensions.push_back(cli_args[++i]);
            continue;
        }
        if (arg == "-l") {
            if (i + 1 >= cli_args.size()) { std::cerr << "guile: missing argument to `-l' switch\n"; return 1; }
            preload_files.push_back(cli_args[++i]);
            continue;
        }
        if (arg == "-e") {
            if (i + 1 >= cli_args.size()) { std::cerr << "guile: missing argument to `-e' switch\n"; return 1; }
            entry_point = cli_args[++i];
            has_entry_point = true;
            continue;
        }
        if (arg == "-c") {
            if (i + 1 >= cli_args.size()) { std::cerr << "guile: missing argument to `-c' switch\n"; return 1; }
            exec_mode = EvalMode{cli_args[++i]};
            script_args.push_back(prog_name);
            for (size_t j = i + 1; j < cli_args.size(); ++j) script_args.push_back(cli_args[j]);
            break;
        }
        if (arg == "-s") {
            if (i + 1 >= cli_args.size()) { std::cerr << "guile: missing argument to `-s' switch\n"; return 1; }
            std::string sf = cli_args[++i];
            exec_mode = ScriptMode{sf};
            script_args.push_back(sf);
            for (size_t j = i + 1; j < cli_args.size(); ++j) script_args.push_back(cli_args[j]);
            break;
        }
        if (arg == "--") {
            script_args.push_back(prog_name);
            for (size_t j = i + 1; j < cli_args.size(); ++j) script_args.push_back(cli_args[j]);
            break;
        }
        if (arg.rfind("--use-srfi=", 0) == 0) {
            std::string list = arg.substr(11);
            if (list.empty()) {
                std::cerr << "guile: missing argument to `--use-srfi' switch\n";
                return 1;
            }
            size_t pos = 0;
            while (true) {
                auto comma = list.find(',', pos);
                if (comma == std::string::npos) {
                    srfis.push_back(list.substr(pos));
                    break;
                }
                srfis.push_back(list.substr(pos, comma - pos));
                pos = comma + 1;
            }
            continue;
        }
        if (!arg.empty() && arg[0] != '-') {
            exec_mode = ScriptMode{arg};
            script_args.push_back(arg);
            for (size_t j = i + 1; j < cli_args.size(); ++j) script_args.push_back(cli_args[j]);
            break;
        }
        std::cerr << "guile: Unrecognized switch `" << arg << "'\n";
        return 1;
    }

    if (script_args.empty()) {
        script_args.push_back(prog_name);
    }

    try {
        v.jit_enabled = jit_enabled;
        v.init(__builtin_frame_address(0), do_boot);

        // Set program arguments
        {
            HandleScope hs(v.heap());
            Handle h_pa = hs.create(SCM_EOL);
            Handle h_s = hs.create(SCM_BOOL_F);
            for (size_t i = script_args.size(); i > 0; --i) {
                h_s.set(v.make_string(script_args[i - 1]));
                h_pa.set(v.cons(h_s, h_pa));
            }
            v.set_program_arguments_list(h_pa.get());
        }

        if (debug_mode) {
            v.debug_opts.debug = true;
            v.debug_opts.backtrace = true;
        }

        // Prepend -L load paths
        if (!load_paths.empty()) {
            HandleScope hs(v.heap());
            Handle h_lp = hs.create(as_obj<VariableObj>(v.load_path_var)->value);
            Handle h_s = hs.create(SCM_BOOL_F);
            for (size_t i = load_paths.size(); i > 0; --i) {
                h_s.set(v.make_string(load_paths[i - 1]));
                h_lp.set(v.cons(h_s, h_lp));
            }
            v.set_variable_value(as_obj<VariableObj>(v.load_path_var), h_lp.get());
        }

        // Prepend -x load extensions
        if (!load_extensions.empty() && is_variable(v.load_extensions_var)) {
            HandleScope hs(v.heap());
            Handle h_le = hs.create(as_obj<VariableObj>(v.load_extensions_var)->value);
            Handle h_s = hs.create(SCM_BOOL_F);
            for (size_t i = load_extensions.size(); i > 0; --i) {
                h_s.set(v.make_string(load_extensions[i - 1]));
                h_le.set(v.cons(h_s, h_le));
            }
            v.set_variable_value(as_obj<VariableObj>(v.load_extensions_var), h_le.get());
        }

        // Load requested SRFIs (validate numeric SRFI identifiers to prevent code injection!)
        for (const auto& s : srfis) {
            bool valid_num = !s.empty();
            for (unsigned char ch : s) {
                if (!std::isdigit(ch)) { valid_num = false; break; }
            }
            if (!valid_num) {
                std::cerr << "guile: invalid SRFI number `" << s << "' in --use-srfi\n";
                return 1;
            }
            v.eval_string("(use-modules (srfi srfi-" + s + "))");
        }

        // Preload -l files
        for (const auto& f : preload_files) {
            v.primitive_load(f);
        }

        if (const auto* em = std::get_if<EvalMode>(&exec_mode)) {
            v.eval_string(em->expr);
        }

        if (const auto* sm = std::get_if<ScriptMode>(&exec_mode)) {
            v.primitive_load(sm->file);
        }

        if (has_entry_point) {
            HandleScope hs(v.heap());
            Handle h_expr = hs.create(v.read_from_string(entry_point));
            if (h_expr.get().is_eof()) {
                std::cerr << "guile: empty argument to `-e' switch\n";
                flush_all_ports();
                return 1;
            }
            // GNU Guile 1.8: -e "(mod1 mod2)" specifies calling `main` inside module `(mod1 mod2)`,
            // whereas -e "(@ (mod) fn)", "(@@ (mod) fn)", "(lambda ...)", or a symbol evaluates directly.
            if (is_pair(h_expr.get())) {
                SCM head = car(h_expr.get());
                bool is_mod_name = false;
                if (is_symbol(head)) {
                    const std::string& hname = as_obj<SymbolObj>(head)->name;
                    is_mod_name = (hname != "@" && hname != "@@" &&
                                   hname != "lambda" && hname != "case-lambda");
                }
                if (is_mod_name) {
                    SCM cur = cdr(h_expr.get());
                    while (is_pair(cur)) {
                        if (!is_symbol(car(cur))) { is_mod_name = false; break; }
                        cur = cdr(cur);
                    }
                    if (!cur.is_null()) is_mod_name = false;
                }
                if (is_mod_name) {
                    Handle h_atat = hs.create(v.make_symbol("@@"));
                    Handle h_main = hs.create(v.make_symbol("main"));
                    h_expr.set(v.list3(h_atat, h_expr, h_main));
                }
            }
            Handle h_fn = hs.create(v.primitive_eval(h_expr.get()));
            Handle h_args = hs.create(v.program_arguments());
            v.call1(h_fn.get(), h_args.get());
            run_exit_hook(v);
            flush_all_ports();
            return 0;
        }

        if (std::holds_alternative<EvalMode>(exec_mode) ||
            std::holds_alternative<ScriptMode>(exec_mode)) {
            run_exit_hook(v);
            flush_all_ports();
            return 0;
        }

        run_repl(v);
        run_exit_hook(v);
        flush_all_ports();
        return 0;
    } catch (const SchemeThrow& ex) {
        bool is_quit = (ex.key == v.sym_quit);
        int rc = handle_top_level_throw(v, ex);
        if (is_quit) run_exit_hook(v);
        flush_all_ports();
        return rc;
    } catch (const ContinuationEscape&) {
        std::cerr << "ERROR: uncaught continuation escape\n";
        flush_all_ports();
        return 1;
    } catch (const std::exception& ex) {
        std::cerr << "ERROR: " << ex.what() << "\n";
        flush_all_ports();
        return 1;
    } catch (...) {
        std::cerr << "ERROR: uncaught internal exception\n";
        flush_all_ports();
        return 1;
    }
}
