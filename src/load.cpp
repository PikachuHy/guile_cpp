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
#include <sys/stat.h>
#include <unistd.h>
#include <cstdlib>
#include <climits>
#include <fcntl.h>
#include <cerrno>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace guile {

static bool file_is_regular_readable(const std::string& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return false;
    if (!S_ISREG(st.st_mode)) return false;
    return ::access(path.c_str(), R_OK) == 0;
}

static std::string current_executable_dir() {
    std::string exe_path;
#ifdef __APPLE__
    uint32_t sz = 0;
    _NSGetExecutablePath(nullptr, &sz);
    if (sz > 0) {
        std::string buf(sz, '\0');
        if (_NSGetExecutablePath(buf.data(), &sz) == 0) {
            char resolved[PATH_MAX];
            if (::realpath(buf.c_str(), resolved)) exe_path = resolved;
            else exe_path = buf.c_str();
        }
    }
#elif defined(__linux__)
    char buf[PATH_MAX];
    ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        buf[n] = '\0';
        exe_path = buf;
    }
#endif
    auto slash = exe_path.rfind('/');
    if (slash == std::string::npos) return {};
    return exe_path.substr(0, slash);
}

struct ResolvedGuileDirs {
    std::string library_dir;
    std::string pkgdata_dir;
    std::string site_dir;
};

static ResolvedGuileDirs resolve_guile_dirs() {
    std::string exe_dir = current_executable_dir();
    if (!exe_dir.empty()) {
        // Relocated install layout (<prefix>/bin/guile -> <prefix>/share/guile/1.8)
        // or in-tree build layout (<repo>/build/guile -> <repo>/share/guile/1.8)
        std::string parent_share = exe_dir + "/../share/guile";
        if (file_is_regular_readable(parent_share + "/1.8/ice-9/boot-9.scm")) {
            char resolved[PATH_MAX];
            std::string base = ::realpath(parent_share.c_str(), resolved) ? std::string(resolved) : parent_share;
            return {base + "/1.8", base, base + "/site"};
        }
        std::string local_share = exe_dir + "/share/guile";
        if (file_is_regular_readable(local_share + "/1.8/ice-9/boot-9.scm")) {
            char resolved[PATH_MAX];
            std::string base = ::realpath(local_share.c_str(), resolved) ? std::string(resolved) : local_share;
            return {base + "/1.8", base, base + "/site"};
        }
    }
    return {GUILE_CPP_LIBRARY_DIR, GUILE_CPP_PKGDATA_DIR, GUILE_CPP_SITE_DIR};
}

SCM VM::search_load_path(const std::string& filename) {
    if (filename.empty()) return SCM_BOOL_F;

    SCM exts = is_variable(load_extensions_var) ? as_obj<VariableObj>(load_extensions_var)->value : SCM_EOL;

    auto try_with_exts = [&](const std::string& base) -> SCM {
        // Check exact filename first if it already matches or try extensions
        if (file_is_regular_readable(base)) return make_string(base);
        SCM cur = exts;
        while (is_pair(cur)) {
            if (is_string(car(cur))) {
                std::string candidate = base + as_obj<StringObj>(car(cur))->to_std_string();
                if (file_is_regular_readable(candidate)) return make_string(candidate);
            }
            cur = cdr(cur);
        }
        return SCM_BOOL_F;
    };

    if (filename[0] == '/') {
        return try_with_exts(filename);
    }

    SCM path_list = is_variable(load_path_var) ? as_obj<VariableObj>(load_path_var)->value : SCM_EOL;
    SCM cur = path_list;
    while (is_pair(cur)) {
        if (is_string(car(cur))) {
            std::string dir = as_obj<StringObj>(car(cur))->to_std_string();
            std::string full = dir.empty() ? filename
                             : (dir.back() == '/' ? (dir + filename) : (dir + "/" + filename));
            SCM found = try_with_exts(full);
            if (found.is_true()) return found;
        }
        cur = cdr(cur);
    }
    return SCM_BOOL_F;
}

SCM VM::primitive_load(const std::string& filename) {
    if (is_variable(load_hook_var)) {
        SCM hook = as_obj<VariableObj>(load_hook_var)->value;
        if (hook.is_true()) {
            if (!is_procedure(hook)) misc_error("primitive-load", "value of %load-hook is neither a procedure nor #f");
            call1(hook, make_string(filename));
        }
    }

    int fd = ::open(filename.c_str(), O_RDONLY);
    if (fd < 0) syserror("primitive-load", errno, filename);
    SCM port = make_file_port(fd, filename, "r", true);
    SCM old_load_port = fluid_ref(cur_loadport_fluid);
    fluid_set(cur_loadport_fluid, port);

    try {
        while (true) {
            SCM reader = fluid_ref(cur_reader_fluid);
            SCM form = reader.is_false() ? read_from_port(port) : call1(reader, port);
            if (form.is_eof()) break;
            primitive_eval(form);
        }
    } catch (...) {
        fluid_set(cur_loadport_fluid, old_load_port);
        port_close(as_obj<PortObj>(port));
        throw;
    }

    fluid_set(cur_loadport_fluid, old_load_port);
    port_close(as_obj<PortObj>(port));
    return SCM_UNSPECIFIED;
}

SCM VM::primitive_load_path(const std::string& filename) {
    SCM full = search_load_path(filename);
    if (full.is_false()) {
        misc_error("primitive-load-path", "Unable to find file ~S in load path", list1(make_string(filename)));
    }
    return primitive_load(as_obj<StringObj>(full)->to_std_string());
}

void VM::init_load_path() {
    auto dirs = resolve_guile_dirs();
    SCM path = SCM_EOL;
    // Standard directories: site-dir, pkgdata-dir, library-dir
    path = cons(make_string(dirs.site_dir), path);
    path = cons(make_string(dirs.pkgdata_dir), path);
    path = cons(make_string(dirs.library_dir), path);

    const char* env_lp = std::getenv("GUILE_LOAD_PATH");
    if (env_lp && *env_lp) {
        std::string s(env_lp);
        std::vector<std::string> parts;
        size_t pos = 0;
        while (true) {
            auto colon = s.find(':', pos);
            if (colon == std::string::npos) {
                parts.push_back(s.substr(pos));
                break;
            }
            parts.push_back(s.substr(pos, colon - pos));
            pos = colon + 1;
        }
        for (size_t i = parts.size(); i > 0; --i) {
            path = cons(make_string(parts[i - 1]), path);
        }
    }
    set_variable_value(as_obj<VariableObj>(load_path_var), path);
}

void VM::load_startup_files() {
    primitive_load_path("ice-9/boot-9.scm");
}

void VM::init_load() {
    cur_reader_fluid = make_fluid(SCM_BOOL_F);
    define("current-reader", cur_reader_fluid);

    load_path_var = define("%load-path", SCM_EOL);
    load_extensions_var = define("%load-extensions", list2(make_string(""), make_string(".scm")));
    load_hook_var = define("%load-hook", SCM_BOOL_F);
    load_verbosely_var = define("%load-verbosely", SCM_BOOL_F);

    define_proc("%package-data-dir", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return make_string(resolve_guile_dirs().pkgdata_dir);
    });
    define_proc("%library-dir", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return make_string(resolve_guile_dirs().library_dir);
    });
    define_proc("%site-dir", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return make_string(resolve_guile_dirs().site_dir);
    });

    define_proc("parse-path", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        SCM tail = (nargs >= 2 && !a[1].is_undefined()) ? a[1] : SCM_EOL;
        if (a[0].is_false()) return tail;
        if (!is_string(a[0])) wrong_type_arg("parse-path", 1, a[0], "string or #f");
        auto sv = as_obj<StringObj>(a[0])->view();
        SCM res = tail;
        size_t end = sv.size();
        for (size_t i = sv.size(); i > 0; --i) {
            if (sv[i - 1] == ':') {
                res = cons(make_string(sv.substr(i, end - i)), res);
                end = i - 1;
            }
        }
        res = cons(make_string(sv.substr(0, end)), res);
        return res;
    });

    define_proc("search-path", 2, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (!is_string(a[1])) wrong_type_arg("search-path", 2, a[1], "string");
        std::string fn = as_obj<StringObj>(a[1])->to_std_string();
        if (fn.find('\0') != std::string::npos) {
            misc_error("search-path", "string contains #\\nul character: ~S", list1(a[1]));
        }
        if (!fn.empty() && fn[0] == '/') return a[1];
        SCM exts = (nargs >= 3 && !a[2].is_undefined()) ? a[2] : SCM_EOL;
        // If filename already has an extension after last '/', ignore exts
        auto slash = fn.rfind('/');
        auto dot = fn.rfind('.');
        if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
            exts = SCM_EOL;
        }
        SCM cur = a[0];
        while (is_pair(cur)) {
            if (!is_string(car(cur))) wrong_type_arg("search-path", 1, a[0], "list of strings");
            std::string dir = as_obj<StringObj>(car(cur))->to_std_string();
            std::string base = dir.empty() ? fn : (dir.back() == '/' ? (dir + fn) : (dir + "/" + fn));
            if (exts.is_null()) {
                if (file_is_regular_readable(base)) return make_string(base);
            } else {
                SCM e = exts;
                while (is_pair(e)) {
                    if (!is_string(car(e))) wrong_type_arg("search-path", 3, exts, "list of strings");
                    std::string cand = base + as_obj<StringObj>(car(e))->to_std_string();
                    if (file_is_regular_readable(cand)) return make_string(cand);
                    e = cdr(e);
                }
            }
            cur = cdr(cur);
        }
        return SCM_BOOL_F;
    });

    define_proc("%search-load-path", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("%search-load-path", 1, a[0], "string");
        return search_load_path(as_obj<StringObj>(a[0])->to_std_string());
    });

    define_proc("primitive-load", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("primitive-load", 1, a[0], "string");
        return primitive_load(as_obj<StringObj>(a[0])->to_std_string());
    });

    define_proc("primitive-load-path", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        if (!is_string(a[0])) wrong_type_arg("primitive-load-path", 1, a[0], "string");
        return primitive_load_path(as_obj<StringObj>(a[0])->to_std_string());
    });

    // %guile-build-info alist
    SCM bi = SCM_EOL;
    auto add_bi = [&](const char* k, const char* v) {
        bi = cons(cons(make_symbol(k), make_string(v)), bi);
    };
    add_bi("srcdir", GUILE_CPP_SOURCE_DIR);
    add_bi("top_srcdir", GUILE_CPP_SOURCE_DIR);
    add_bi("pkgdatadir", GUILE_CPP_PKGDATA_DIR);
    add_bi("guileversion", "1.8.8");
    add_bi("libguileinterface", "21:0:4");
    define("%guile-build-info", bi);
}

} // namespace guile
