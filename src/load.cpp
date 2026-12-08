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
#include "guile_cpp/checked_ops.hpp"
#include "guile_cpp/scoped_resources.hpp"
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
    std::string source_dir;
};

static ResolvedGuileDirs make_dirs_from_pkgdata(const std::string& raw_pkgdata) {
    char resolved[PATH_MAX];
    std::string base = ::realpath(raw_pkgdata.c_str(), resolved) ? std::string(resolved) : raw_pkgdata;
    // Detect in-tree source checkout (<repo>/share/guile -> <repo>/CMakeLists.txt)
    // without leaking build-host source paths into relocated release binaries.
    std::string src_dir;
    std::string maybe_repo = base + "/../..";
    if (file_is_regular_readable(maybe_repo + "/CMakeLists.txt")) {
        char repo_res[PATH_MAX];
        src_dir = ::realpath(maybe_repo.c_str(), repo_res) ? std::string(repo_res) : maybe_repo;
    }
    return {base + "/1.8", base, base + "/site", src_dir};
}

static const ResolvedGuileDirs& resolve_guile_dirs() {
    static const ResolvedGuileDirs cached = []() -> ResolvedGuileDirs {
        std::string exe_dir = current_executable_dir();
        if (!exe_dir.empty()) {
            // 1. Relocated install layout (<prefix>/bin/guile -> <prefix>/share/guile/1.8)
            //    or in-tree build layout (<repo>/build/guile -> <repo>/share/guile/1.8)
            std::string parent_share = exe_dir + "/../share/guile";
            if (file_is_regular_readable(parent_share + "/1.8/ice-9/boot-9.scm")) {
                return make_dirs_from_pkgdata(parent_share);
            }
            std::string local_share = exe_dir + "/share/guile";
            if (file_is_regular_readable(local_share + "/1.8/ice-9/boot-9.scm")) {
                return make_dirs_from_pkgdata(local_share);
            }
        }
        // 2. Build-tree source checkout (ensures out-of-tree / multi-config builds use their checkout,
        //    not a stale /usr/local/share/guile install)
        std::string build_share = GUILE_CPP_PKGDATA_DIR;
        if (!build_share.empty() && file_is_regular_readable(build_share + "/1.8/ice-9/boot-9.scm")) {
            return make_dirs_from_pkgdata(build_share);
        }
        // 3. Installed prefix datadir (enables out-of-tree find_package(guile_cpp) embedders
        //    after the source checkout is deleted or on prebuilt release machines)
        std::string install_share = GUILE_CPP_INSTALL_PKGDATA_DIR;
        if (!install_share.empty() && file_is_regular_readable(install_share + "/1.8/ice-9/boot-9.scm")) {
            return make_dirs_from_pkgdata(install_share);
        }
        return {GUILE_CPP_INSTALL_PKGDATA_DIR "/1.8",
                GUILE_CPP_INSTALL_PKGDATA_DIR,
                GUILE_CPP_INSTALL_PKGDATA_DIR "/site",
                ""};
    }();
    return cached;
}

SCM VM::search_load_path(const std::string& filename) {
    if (filename.empty()) return SCM_BOOL_F;

    if (filename.find('\0') != std::string::npos) {
        HandleScope hs(heap_);
        Handle h_fn = hs.create(make_string(filename));
        misc_error("%search-load-path", "string contains #\\nul character: ~S", list1(h_fn));
    }
    SCM exts = is_variable(load_extensions_var) ? as_obj<VariableObj>(load_extensions_var)->value : SCM_EOL;
    if (!exts.is_null() && scm_ilength(exts) < 0) {
        wrong_type_arg("%search-load-path", 1, exts, "list of strings");
    }
    bool suppress_exts = false;
    for (SCM e = exts; is_pair(e); e = cdr(e)) {
        if (!is_string(car(e))) wrong_type_arg("%search-load-path", 1, exts, "list of strings");
        std::string ext = scm_to_cstr_no_nul(*this, car(e), "%search-load-path", 1);
        if (!ext.empty() && filename.size() >= ext.size() &&
            filename.compare(filename.size() - ext.size(), ext.size(), ext.data(), ext.size()) == 0) {
            suppress_exts = true;
        }
    }
    if (suppress_exts) exts = SCM_EOL;

    auto try_with_exts = [&](const std::string& base) -> SCM {
        if (!is_pair(exts)) {
            if (file_is_regular_readable(base)) return make_string(base);
            return SCM_BOOL_F;
        }
        for (SCM cur = exts; is_pair(cur); cur = cdr(cur)) {
            std::string ext = as_obj<StringObj>(car(cur))->to_std_string();
            std::string candidate = base + ext;
            if (file_is_regular_readable(candidate)) return make_string(candidate);
        }
        return SCM_BOOL_F;
    };

    if (filename[0] == '/') {
        return try_with_exts(filename);
    }

    SCM path_list = is_variable(load_path_var) ? as_obj<VariableObj>(load_path_var)->value : SCM_EOL;
    if (!path_list.is_null() && scm_ilength(path_list) < 0) {
        wrong_type_arg("%search-load-path", 1, path_list, "list of strings");
    }
    for (SCM p = path_list; is_pair(p); p = cdr(p)) {
        if (!is_string(car(p))) wrong_type_arg("%search-load-path", 1, path_list, "list of strings");
        (void)scm_to_cstr_no_nul(*this, car(p), "%search-load-path", 1);
    }
    for (SCM cur = path_list; is_pair(cur); cur = cdr(cur)) {
        std::string dir = as_obj<StringObj>(car(cur))->to_std_string();
        std::string full = dir.empty() ? filename
                         : (dir.back() == '/' ? (dir + filename) : (dir + "/" + filename));
        SCM found = try_with_exts(full);
        if (found.is_true()) return found;
    }
    return SCM_BOOL_F;
}

SCM VM::primitive_load(const std::string& filename) {
    return guard_cpp_exceptions("primitive-load", [&]() -> SCM {
    if (filename.find('\0') != std::string::npos) {
        HandleScope hs_n(heap_);
        Handle h_fn = hs_n.create(make_string(filename));
        misc_error("primitive-load", "string contains #\\nul character: ~S", list1(h_fn));
    }
    if (is_variable(load_hook_var)) {
        SCM hook = as_obj<VariableObj>(load_hook_var)->value;
        if (hook.is_true()) {
            if (!is_procedure(hook)) {
                misc_error("primitive-load", "value of %load-hook is neither a procedure nor #f");
            }
            HandleScope hs_h(heap_);
            Handle h_hook = hs_h.create(hook);
            Handle h_fn = hs_h.create(make_string(filename));
            call1(h_hook.get(), h_fn.get());
        }
    }
    ScopedFd fd(retry_eintr([&]() { return ::open(filename.c_str(), O_RDONLY); },
                            [&]() { check_pending_signals(); }));
    if (!fd) syserror("primitive-load", errno, filename);
    struct stat st{};
    if (::fstat(fd.get(), &st) == 0 && S_ISDIR(st.st_mode)) {
        syserror("primitive-load", EISDIR, filename);
    }
    HandleScope hs(heap_);
    Handle h_port = hs.create(make_file_port(fd.get(), filename, "r", true));
    fd.release();

    // Push a native DynWindKind::Fluid node for %load-port onto current_dynwind.
    // On normal EOF exit, we explicitly call switch_dynwind_pub(h_saved_dw.get()) (NEVER from a
    // C++ destructor!). On SchemeThrow / ContinuationEscape, any enclosing catch / with-throw-handler /
    // call/cc unwinds this DynWindKind::Fluid node in exact dynamic-wind order — so with-throw-handler
    // fires once with %load-port still bound, throwing after-thunks never std::terminate, and top-level
    // call/cc inside loaded scripts has no enclosing Scheme with-fluid* frame.
    Handle h_saved_dw = hs.create(current_dynwind);
    Handle h_old_port = hs.create(fluid_raw_ref(cur_loadport_fluid));
    Handle h_fluid_dw = hs.create(SCM_BOOL_F);
    {
        OldAllocScope old_scope(heap_);
        h_fluid_dw.set(heap_.alloc_scm<DynWindObj>(
            DynWindKind::Fluid, cur_loadport_fluid, h_port.get(), h_old_port.get(),
            SCM_BOOL_F, h_saved_dw.get(), next_dw_id++));
        fluid_set(cur_loadport_fluid, h_port.get());
        current_dynwind = h_fluid_dw.get();
    }

    Handle h_form = hs.create(SCM_EOL);
    try {
        while (true) {
            SCM reader = fluid_ref(cur_reader_fluid);
            if (reader.is_true()) {
                if (!is_procedure(reader)) wrong_type_arg("primitive-load", 1, reader, "procedure or #f");
                h_form.set(call1(reader, h_port.get()));
            } else {
                h_form.set(read_from_port(h_port.get()));
            }
            if (h_form.get().is_eof()) break;
            (void)primitive_eval(h_form.get());
        }
    } catch (...) {
        // When invoked directly from C++ with no enclosing Scheme VM activation, restore the
        // single non-throwing Fluid node if it is still top of current_dynwind.
        if (active_bc_invs.empty() && current_dynwind == h_fluid_dw.get()) {
            switch_dynwind_pub(h_saved_dw.get());
        }
        throw;
    }
    port_close(as_obj<PortObj>(h_port.get()));
    switch_dynwind_pub(h_saved_dw.get());
    return SCM_UNSPECIFIED;
    });
}

SCM VM::primitive_load_path(const std::string& filename) {
    return guard_cpp_exceptions("primitive-load-path", [&]() -> SCM {
    SCM full = search_load_path(filename);
    if (full.is_false()) {
        HandleScope hs(heap_);
        Handle h_fn = hs.create(make_string(filename));
        misc_error("primitive-load-path", "Unable to find file ~S in load path", list1(h_fn));
    }
    return primitive_load(as_obj<StringObj>(full)->to_std_string());
    });
}

void VM::init_load_path() {
    auto dirs = resolve_guile_dirs();
    HandleScope hs(heap_);
    Handle h_path = hs.create(SCM_EOL);
    Handle h_s = hs.create(SCM_BOOL_F);
    // Standard directories: site-dir, pkgdata-dir, library-dir
    h_s.set(make_string(dirs.site_dir));
    h_path.set(cons(h_s, h_path));
    h_s.set(make_string(dirs.pkgdata_dir));
    h_path.set(cons(h_s, h_path));
    h_s.set(make_string(dirs.library_dir));
    h_path.set(cons(h_s, h_path));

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
            h_s.set(make_string(parts[i - 1]));
            h_path.set(cons(h_s, h_path));
        }
    }
    set_variable_value(as_obj<VariableObj>(load_path_var), h_path.get());
}

void VM::load_startup_files() {
    primitive_load_path("ice-9/boot-9.scm");
}

void VM::init_load() {
    cur_reader_fluid = make_fluid(SCM_BOOL_F);
    define("current-reader", cur_reader_fluid);

    load_path_var = define("%load-path", SCM_EOL);
    {
        HandleScope hs_ext(heap_);
        Handle h_e1 = hs_ext.create(make_string(""));
        Handle h_e2 = hs_ext.create(make_string(".scm"));
        load_extensions_var = define("%load-extensions", list2(h_e1, h_e2));
    }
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
        PinnedStringView pin(a[0]);
        std::string_view sv = pin.view();
        if (sv.empty()) return tail;
        HandleScope hs(heap_);
        Handle h_res = hs.create(tail);
        Handle h_part = hs.create(SCM_BOOL_F);
        size_t end = sv.size();
        for (size_t i = sv.size(); i > 0; --i) {
            if (sv[i - 1] == ':') {
                h_part.set(make_string(sv.substr(i, end - i)));
                h_res.set(cons(h_part, h_res));
                end = i - 1;
            }
        }
        h_part.set(make_string(sv.substr(0, end)));
        h_res.set(cons(h_part, h_res));
        return h_res.get();
    });

    define_proc("search-path", 2, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        if (scm_ilength(a[0]) < 0) wrong_type_arg("search-path", 1, a[0], "list of strings");
        if (!is_string(a[1])) wrong_type_arg("search-path", 2, a[1], "string");
        for (SCM p = a[0]; is_pair(p); p = cdr(p)) {
            if (!is_string(car(p))) wrong_type_arg("search-path", 1, a[0], "list of strings");
            (void)scm_to_cstr_no_nul(*this, car(p), "search-path", 1);
        }
        SCM exts = (nargs >= 3 && !a[2].is_undefined()) ? a[2] : SCM_EOL;
        if (!exts.is_null() && scm_ilength(exts) < 0) wrong_type_arg("search-path", 3, exts, "list of strings");
        for (SCM e = exts; is_pair(e); e = cdr(e)) {
            if (!is_string(car(e))) wrong_type_arg("search-path", 3, exts, "list of strings");
            (void)scm_to_cstr_no_nul(*this, car(e), "search-path", 3);
        }
        std::string fn = scm_to_cstr_no_nul(*this, a[1], "search-path", 2);
        if (!fn.empty() && fn[0] == '/') {
            return a[1];
        }
        // GNU Guile 1.8.8 scm_search_path: suppress `exts` ONLY when `fn` already ends with
        // one of the non-empty extensions in `exts` (so dotted stems like "v1.2" still try ".scm",
        // while "ugly.scm" / "ugly.ss" do not get ".ss"/".scm" appended!).
        {
            NoGcScope no_gc(heap_);
            for (SCM e = exts; is_pair(e); e = cdr(e)) {
                std::string_view ext_sv = as_obj<StringObj>(car(e))->view(no_gc);
                if (!ext_sv.empty() && fn.size() >= ext_sv.size() &&
                    fn.compare(fn.size() - ext_sv.size(), ext_sv.size(), ext_sv.data(), ext_sv.size()) == 0) {
                    exts = SCM_EOL;
                    break;
                }
            }
        }
        SCM cur = a[0];
        while (is_pair(cur)) {
            if (!is_string(car(cur))) wrong_type_arg("search-path", 1, a[0], "list of strings");
            std::string dir = scm_to_cstr_no_nul(*this, car(cur), "search-path", 1);
            std::string base = dir.empty() ? fn : (dir.back() == '/' ? (dir + fn) : (dir + "/" + fn));
            if (exts.is_null()) {
                if (file_is_regular_readable(base)) return make_string(base);
            } else {
                SCM e = exts;
                while (is_pair(e)) {
                    std::string ext_s = as_obj<StringObj>(car(e))->to_std_string();
                    std::string cand = base + ext_s;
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
    HandleScope hs_bi(heap_);
    Handle h_bi = hs_bi.create(SCM_EOL);
    auto add_bi = [&](const char* k, const char* v) {
        Handle h_k = hs_bi.create(make_symbol(k));
        Handle h_v = hs_bi.create(make_string(v));
        Handle h_entry = hs_bi.create(cons(h_k, h_v));
        h_bi.set(cons(h_entry, h_bi));
    };
    const auto& dirs = resolve_guile_dirs();
    add_bi("srcdir", dirs.source_dir.c_str());
    add_bi("top_srcdir", dirs.source_dir.c_str());
    add_bi("pkgdatadir", dirs.pkgdata_dir.c_str());
    add_bi("guileversion", "1.8.8");
    add_bi("libguileinterface", "21:0:4");
    define("%guile-build-info", h_bi.get());
}

} // namespace guile
