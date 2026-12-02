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
#include <iostream>
#include <string>
#include <vector>
#include <cstring>
#include <cstdlib>
#include <unistd.h>

using namespace guile;

static void print_usage() {
    std::cout <<
        "Usage: guile [OPTION]... [FILE]...\n"
        "Evaluate Scheme code, interactively or from a script.\n\n"
        "  [-s] FILE      load Scheme source code from FILE, and exit\n"
        "  -c EXPR        evalute Scheme expression EXPR, and exit\n"
        "  --             stop scanning arguments; run interactively\n"
        "  -l FILE        load Scheme source code from FILE\n"
        "  -e FUNCTION    after reading script, apply FUNCTION to command line arguments\n"
        "  -L DIRECTORY   add DIRECTORY to the front of the module load path\n"
        "  --use-srfi=LS  load SRFI modules (comma-separated numbers)\n"
        "  --debug        start with debugging evaluator and backtraces\n"
        "  --jit          enable ARM64 native JIT compiler (default; env GUILE_JIT=1)\n"
        "  --no-jit       disable ARM64 native JIT compiler (bytecode VM only; env GUILE_JIT=0)\n"
        "  -q             inhibit loading of user init file\n"
        "  -h, --help     display this help and exit\n"
        "  -v, --version  display version information and exit\n";
}

static void print_version() {
    std::cout << "Guile 1.8.8 (C++20 rewrite)\n";
}

static int handle_top_level_throw(VM& v, const SchemeThrow& ex) {
    if (ex.key == v.sym_quit) {
        if (is_pair(ex.args)) {
            SCM arg = car(ex.args);
            if (arg.is_false()) return 1;
            if (arg == SCM_BOOL_T) return 0;
            if (is_exact_integer(arg)) return static_cast<int>(scm_to_int64(arg, "quit", 1));
        }
        return 0;
    }
    SCM errp = v.current_error_port();
    if (!is_port(errp) || as_obj<PortObj>(errp)->closed) return 1;
    try {
        port_puts(as_obj<PortObj>(errp), "ERROR: ");
        if (is_pair(ex.args) && is_pair(cdr(ex.args)) && is_pair(cdr(cdr(ex.args))) &&
            (car(ex.args).is_false() || is_string(car(ex.args))) &&
            is_string(car(cdr(ex.args)))) {
            SCM subr = car(ex.args);
            SCM msg = car(cdr(ex.args));
            SCM margs = car(cdr(cdr(ex.args)));
            SCM rest = is_pair(cdr(cdr(cdr(ex.args)))) ? car(cdr(cdr(cdr(ex.args)))) : SCM_BOOL_F;
            display_error_impl(SCM_BOOL_F, errp, subr, msg, margs, rest);
        } else {
            port_puts(as_obj<PortObj>(errp), "Throw to key `");
            v.write_to_port(ex.key, errp, true);
            port_puts(as_obj<PortObj>(errp), "' with args `");
            v.write_to_port(ex.args, errp, false);
            port_puts(as_obj<PortObj>(errp), "'.\n");
        }
        port_flush(as_obj<PortObj>(errp));
    } catch (...) {
        std::cerr << "ERROR: uncaught exception while reporting error\n";
    }
    return 1;
}

static void run_repl(VM& v) {
    SCM in = v.current_input_port();
    SCM out = v.current_output_port();
    bool interactive = isatty(STDIN_FILENO) != 0;
    while (true) {
        if (interactive) {
            port_puts(as_obj<PortObj>(out), "guile> ");
            port_flush(as_obj<PortObj>(out));
        }
        try {
            SCM form = v.read_from_port(in);
            if (form.is_eof()) {
                if (interactive) port_putc(as_obj<PortObj>(out), '\n');
                break;
            }
            SCM res = v.primitive_eval(form);
            if (res != SCM_UNSPECIFIED) {
                v.write_to_port(res, out, false);
                port_putc(as_obj<PortObj>(out), '\n');
                port_flush(as_obj<PortObj>(out));
            }
        } catch (const SchemeThrow& ex) {
            if (ex.key == v.sym_quit) {
                flush_all_ports();
                std::exit(handle_top_level_throw(v, ex));
            }
            handle_top_level_throw(v, ex);
        }
    }
}

int main(int argc, char** argv) {
    volatile int stack_anchor = 0;
    auto& v = vm();

    bool do_boot = true;
    std::vector<std::string> load_paths;
    std::vector<std::string> preload_files;
    std::vector<std::string> srfis;
    std::string eval_expr;
    bool has_eval_expr = false;
    std::string script_file;
    std::string entry_point;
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
    std::vector<std::string> script_args;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") { print_usage(); return 0; }
        if (arg == "-v" || arg == "--version") { print_version(); return 0; }
        if (arg == "-q") continue;
        if (arg == "--no-boot") { do_boot = false; continue; }
        if (arg == "--debug") { debug_mode = true; continue; }
        if (arg == "--no-jit") { jit_enabled = false; continue; }
        if (arg == "--jit") { jit_enabled = true; continue; }
        if (arg == "-L" && i + 1 < argc) { load_paths.push_back(argv[++i]); continue; }
        if (arg == "-l" && i + 1 < argc) { preload_files.push_back(argv[++i]); continue; }
        if (arg == "-e" && i + 1 < argc) { entry_point = argv[++i]; continue; }
        if (arg == "-c" && i + 1 < argc) {
            eval_expr = argv[++i];
            has_eval_expr = true;
            script_args.push_back(argv[0]);
            for (int j = i + 1; j < argc; ++j) script_args.push_back(argv[j]);
            break;
        }
        if (arg == "-s" && i + 1 < argc) {
            script_file = argv[++i];
            script_args.push_back(script_file);
            for (int j = i + 1; j < argc; ++j) script_args.push_back(argv[j]);
            break;
        }
        if (arg == "--") {
            script_args.push_back(argv[0]);
            for (int j = i + 1; j < argc; ++j) script_args.push_back(argv[j]);
            break;
        }
        if (arg.rfind("--use-srfi=", 0) == 0) {
            std::string list = arg.substr(11);
            size_t pos = 0;
            while (pos < list.size()) {
                auto comma = list.find(',', pos);
                if (comma == std::string::npos) { srfis.push_back(list.substr(pos)); break; }
                srfis.push_back(list.substr(pos, comma - pos));
                pos = comma + 1;
            }
            continue;
        }
        if (!arg.empty() && arg[0] != '-') {
            script_file = arg;
            script_args.push_back(script_file);
            for (int j = i + 1; j < argc; ++j) script_args.push_back(argv[j]);
            break;
        }
    }

    if (script_args.empty()) {
        script_args.push_back(argv[0]);
    }

    try {
        v.jit_enabled = jit_enabled;
        v.init(const_cast<int*>(&stack_anchor), do_boot);

        // Set program arguments
        SCM pa = SCM_EOL;
        for (size_t i = script_args.size(); i > 0; --i) {
            pa = v.cons(v.make_string(script_args[i - 1]), pa);
        }
        v.set_program_arguments_list(pa);

        if (debug_mode) {
            v.debug_opts.debug = true;
            v.debug_opts.backtrace = true;
        }

        // Prepend -L load paths
        if (!load_paths.empty()) {
            SCM lp = as_obj<VariableObj>(v.load_path_var)->value;
            for (size_t i = load_paths.size(); i > 0; --i) {
                lp = v.cons(v.make_string(load_paths[i - 1]), lp);
            }
            v.set_variable_value(as_obj<VariableObj>(v.load_path_var), lp);
        }

        // Load requested SRFIs
        for (const auto& s : srfis) {
            v.eval_string("(use-modules (srfi srfi-" + s + "))");
        }

        // Preload -l files
        for (const auto& f : preload_files) {
            v.primitive_load(f);
        }

        if (has_eval_expr) {
            v.eval_string(eval_expr);
            flush_all_ports();
            return 0;
        }

        if (!script_file.empty()) {
            v.primitive_load(script_file);
            if (!entry_point.empty()) {
                SCM fn_expr = v.read_from_string(entry_point);
                SCM fn = SCM_BOOL_F;
                if (is_symbol(fn_expr)) {
                    fn = v.primitive_eval(fn_expr);
                } else {
                    fn = v.primitive_eval(fn_expr);
                }
                v.call1(fn, v.program_arguments());
            }
            flush_all_ports();
            return 0;
        }

        run_repl(v);
        flush_all_ports();
        return 0;
    } catch (const SchemeThrow& ex) {
        int rc = handle_top_level_throw(v, ex);
        flush_all_ports();
        return rc;
    }
}
