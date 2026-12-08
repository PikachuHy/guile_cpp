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
#include <chrono>
#include <ctime>
#include <sys/time.h>
#include <sys/times.h>
#include <unistd.h>
#include <cerrno>
#include <climits>
#include <cstdlib>

namespace guile {

static int stime_to_int(SCM x, const char* subr, int pos) {
    return scm_to_c_int_checked(vm(), x, subr, pos);
}

static std::string stime_to_cstr(SCM x, const char* subr, int pos) {
    return scm_to_cstr_no_nul(vm(), x, subr, pos);
}

struct ScopedTZ {
    bool changed = false;
    bool had_old = false;
    std::string old_tz;
    ScopedTZ(SCM zone_arg, const char* subr = "localtime") {
        if (!zone_arg.is_undefined() && !zone_arg.is_false()) {
            std::string z = stime_to_cstr(zone_arg, subr, 2);
            const char* cur = std::getenv("TZ");
            if (cur) { had_old = true; old_tz = cur; }
            ::setenv("TZ", z.c_str(), 1);
            ::tzset();
            changed = true;
        }
    }
    ScopedTZ(const ScopedTZ&) = delete;
    ScopedTZ& operator=(const ScopedTZ&) = delete;
    ~ScopedTZ() {
        if (changed) {
            if (had_old) ::setenv("TZ", old_tz.c_str(), 1);
            else ::unsetenv("TZ");
            ::tzset();
        }
    }
};

static SCM tm_to_vector(const struct tm& t, long gmtoff, const char* zone) {
    // Guile 1.8.8 tm vector (11 elements):
    // 0:sec 1:min 2:hour 3:mday 4:mon 5:year 6:wday 7:yday 8:isdst 9:gmtoff 10:zone
    auto& v_vm = vm();
    HandleScope hs(v_vm.heap());
    Handle h_vec = hs.create(v_vm.heap().alloc_scm<VectorObj>(11, SCM_BOOL_F));
    auto set_i = [&](size_t idx, SCM val) {
        auto* vec = as_obj<VectorObj>(h_vec.get());
        gc_store_vec(v_vm.heap(), vec, vec->elts, idx, val);
    };
    set_i(0, v_vm.make_integer(t.tm_sec));
    set_i(1, v_vm.make_integer(t.tm_min));
    set_i(2, v_vm.make_integer(t.tm_hour));
    set_i(3, v_vm.make_integer(t.tm_mday));
    set_i(4, v_vm.make_integer(t.tm_mon));
    set_i(5, v_vm.make_integer(t.tm_year));
    set_i(6, v_vm.make_integer(t.tm_wday));
    set_i(7, v_vm.make_integer(t.tm_yday));
    set_i(8, v_vm.make_integer(t.tm_isdst));
    set_i(9, v_vm.make_integer(-gmtoff)); // Guile 1.8 tm:gmtoff is seconds WEST of UTC!
    set_i(10, zone ? v_vm.make_string(zone) : SCM_BOOL_F);
    return h_vec.get();
}

static struct tm vector_to_tm(SCM vec, const char* subr, int pos, std::string& zone_buf) {
    if (!is_vector(vec) || as_obj<VectorObj>(vec)->elts.size() != 11) {
        vm().wrong_type_arg(subr, pos, vec, "tm vector");
    }
    auto* v = as_obj<VectorObj>(vec);
    struct tm t{};
    t.tm_sec   = stime_to_int(v->elts[0], subr, pos);
    t.tm_min   = stime_to_int(v->elts[1], subr, pos);
    t.tm_hour  = stime_to_int(v->elts[2], subr, pos);
    t.tm_mday  = stime_to_int(v->elts[3], subr, pos);
    t.tm_mon   = stime_to_int(v->elts[4], subr, pos);
    t.tm_year  = stime_to_int(v->elts[5], subr, pos);
    t.tm_wday  = stime_to_int(v->elts[6], subr, pos);
    t.tm_yday  = stime_to_int(v->elts[7], subr, pos);
    t.tm_isdst = stime_to_int(v->elts[8], subr, pos);
    if (!v->elts[9].is_false()) {
        int64_t gm = scm_to_int64(v->elts[9], subr, pos);
        constexpr int64_t kLongMin = static_cast<int64_t>(std::numeric_limits<long>::min());
        constexpr int64_t kLongMax = static_cast<int64_t>(std::numeric_limits<long>::max());
        if (gm <= kLongMin) t.tm_gmtoff = std::numeric_limits<long>::max();
        else if (gm > kLongMax) t.tm_gmtoff = std::numeric_limits<long>::min();
        else t.tm_gmtoff = -static_cast<long>(gm);
    }
    if (!v->elts[10].is_false()) {
        zone_buf = stime_to_cstr(v->elts[10], subr, pos);
        t.tm_zone = const_cast<char*>(zone_buf.c_str());
    }
    return t;
}

static const auto kStartRealTp = std::chrono::steady_clock::now();

void VM::init_stime() {
    long clk_tck = ::sysconf(_SC_CLK_TCK);
    if (clk_tck <= 0) clk_tck = 100;
    define("internal-time-units-per-second", make_integer(clk_tck));

    define_proc("current-time", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        return make_integer(static_cast<int64_t>(std::time(nullptr)));
    });
    define_proc("gettimeofday", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        struct timeval tv{};
        ::gettimeofday(&tv, nullptr);
        HandleScope hs(heap_);
        Handle h_sec = hs.create(make_integer(tv.tv_sec));
        Handle h_usec = hs.create(make_integer(tv.tv_usec));
        return cons(h_sec, h_usec);
    });
    define_proc("get-internal-real-time", 0, 0, false, [this, clk_tck](const SCM*, size_t) -> SCM {
        auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - kStartRealTp).count();
        int64_t ticks = static_cast<int64_t>((static_cast<__int128>(elapsed_us) * clk_tck) / 1000000);
        return make_integer(ticks);
    });
    define_proc("get-internal-run-time", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        struct tms t{};
        errno = 0;
        clock_t real = ::times(&t);
        if (real == static_cast<clock_t>(-1) && errno != 0) syserror("get-internal-run-time", errno);
        return make_integer(static_cast<int64_t>(t.tms_utime) + static_cast<int64_t>(t.tms_stime));
    });
    define_proc("times", 0, 0, false, [this](const SCM*, size_t) -> SCM {
        struct tms t{};
        errno = 0;
        clock_t real = ::times(&t);
        if (real == static_cast<clock_t>(-1) && errno != 0) syserror("times", errno);
        HandleScope hs(heap_);
        Handle h_vec = hs.create(heap_.alloc_scm<VectorObj>(5, SCM::from_fixnum(0)));
        auto set_i = [&](size_t idx, SCM val) {
            auto* vec = as_obj<VectorObj>(h_vec.get());
            gc_store_vec(heap_, vec, vec->elts, idx, val);
        };
        set_i(0, make_integer(real));
        set_i(1, make_integer(t.tms_utime));
        set_i(2, make_integer(t.tms_stime));
        set_i(3, make_integer(t.tms_cutime));
        set_i(4, make_integer(t.tms_cstime));
        return h_vec.get();
    });

    define_proc("localtime", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        time_t t = static_cast<time_t>(scm_to_int64(a[0], "localtime", 1));
        ScopedTZ stz(nargs >= 2 ? a[1] : SCM_UNDEFINED);
        if (!stz.changed) ::tzset();
        struct tm res{};
        errno = 0;
        if (!::localtime_r(&t, &res)) syserror("localtime", errno ? errno : EOVERFLOW);
        return tm_to_vector(res, res.tm_gmtoff, res.tm_zone);
    });
    define_proc("gmtime", 1, 0, false, [this](const SCM* a, size_t) -> SCM {
        time_t t = static_cast<time_t>(scm_to_int64(a[0], "gmtime", 1));
        struct tm res{};
        errno = 0;
        if (!::gmtime_r(&t, &res)) syserror("gmtime", errno ? errno : EOVERFLOW);
        return tm_to_vector(res, 0, "GMT");
    });
    define_proc("mktime", 1, 1, false, [this](const SCM* a, size_t nargs) -> SCM {
        std::string zbuf;
        struct tm t = vector_to_tm(a[0], "mktime", 1, zbuf);
        ScopedTZ stz(nargs >= 2 ? a[1] : SCM_UNDEFINED, "mktime");
        errno = 0;
        t.tm_wday = -1;
        time_t res = ::mktime(&t);
        if (res == static_cast<time_t>(-1) && (errno != 0 || t.tm_wday == -1)) {
            syserror("mktime", errno ? errno : EOVERFLOW);
        }
        HandleScope hs(heap_);
        Handle h_res = hs.create(make_integer(res));
        Handle h_tm = hs.create(tm_to_vector(t, t.tm_gmtoff, t.tm_zone));
        return cons(h_res, h_tm);
    });
    define_proc("strftime", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string fmt = stime_to_cstr(a[0], "strftime", 1);
        std::string zbuf;
        struct tm t = vector_to_tm(a[1], "strftime", 2, zbuf);
        if (!is_valid_strftime_tm(t)) out_of_range("strftime", a[1]);
        if (fmt.empty()) return make_string("");
        // Pre-expand unescaped %z from t.tm_gmtoff (macOS libc ignores t.tm_gmtoff and reads TZ).
        bool has_gmtoff = !as_obj<VectorObj>(a[1])->elts[9].is_false();
        if (has_gmtoff && fmt.find('%') != std::string::npos) {
            std::string expanded;
            expanded.reserve(fmt.size() + 16);
            for (size_t i = 0; i < fmt.size(); ++i) {
                if (fmt[i] == '%' && i + 1 < fmt.size()) {
                    if (fmt[i + 1] == '%') {
                        expanded.append("%%");
                        ++i;
                        continue;
                    }
                    if (fmt[i + 1] == 'z') {
                        if (t.tm_isdst >= 0 && t.tm_gmtoff > -86400L && t.tm_gmtoff < 86400L) {
                            long off = t.tm_gmtoff;
                            char sign = '+';
                            if (off < 0) { sign = '-'; off = -off; }
                            long mins = off / 60;
                            char zstr[16];
                            std::snprintf(zstr, sizeof(zstr), "%c%02ld%02ld", sign, mins / 60, mins % 60);
                            expanded.append(zstr);
                        }
                        ++i;
                        continue;
                    }
                }
                expanded.push_back(fmt[i]);
            }
            fmt.swap(expanded);
            if (fmt.empty()) return make_string("");
        }
        // Prefix with a sentinel byte so 0-length expansions (e.g. %p in 24h locale) return 1, not 0!
        std::string pfmt = "x" + fmt;
        constexpr size_t kHardMaxCap = 16ULL << 20;
        size_t max_cap = std::min<size_t>(kHardMaxCap, std::max<size_t>(65536, pfmt.size() * 256));
        if (pfmt.size() + 1 > max_cap) misc_error("strftime", "formatted string too long");
        size_t cap = std::min<size_t>(max_cap, std::max<size_t>(1024, pfmt.size() + 64));
        while (true) {
            std::vector<char> buf(cap);
            size_t n = std::strftime(buf.data(), buf.size(), pfmt.c_str(), &t);
            if (n > 0) return make_string(std::string(buf.data() + 1, n - 1));
            if (cap >= max_cap) break;
            cap = (cap > max_cap / 2) ? max_cap : cap * 2;
        }
        misc_error("strftime", "formatted string too long");
    });
    define_proc("strptime", 2, 0, false, [this](const SCM* a, size_t) -> SCM {
        std::string fmt = stime_to_cstr(a[0], "strptime", 1);
        std::string str = stime_to_cstr(a[1], "strptime", 2);
        struct tm t{};
        t.tm_isdst = -1;
        ::tzset();
        char* end = ::strptime(str.c_str(), fmt.c_str(), &t);
        if (!end) misc_error("strptime", "failed to parse time string");
        long gmtoff = t.tm_gmtoff;
        const char* zone = t.tm_zone;
        bool has_unescaped_pct_s = false;
        for (size_t i = 0; i + 1 < fmt.size(); ++i) {
            if (fmt[i] == '%') {
                if (fmt[i + 1] == '%') { ++i; continue; }
                if (fmt[i + 1] == 's') { has_unescaped_pct_s = true; break; }
            }
        }
        if (has_unescaped_pct_s && t.tm_zone == nullptr) {
            // Ensure localtime fields & gmtoff reflect current TZ for GNU %s
            struct tm tmp = t;
            errno = 0;
            tmp.tm_wday = -1;
            time_t tt = ::mktime(&tmp);
            if (!(tt == static_cast<time_t>(-1) && (errno != 0 || tmp.tm_wday == -1))) {
                struct tm lt{};
                if (::localtime_r(&tt, &lt)) {
                    t = lt;
                    gmtoff = lt.tm_gmtoff;
                    zone = lt.tm_zone;
                }
            }
        }
        HandleScope hs(heap_);
        Handle h_tm = hs.create(tm_to_vector(t, gmtoff, zone));
        Handle h_idx = hs.create(make_integer(end - str.c_str()));
        return cons(h_tm, h_idx);
    });
    define_proc("tzset", 0, 0, false, [](const SCM*, size_t) -> SCM {
        ::tzset();
        return SCM_UNSPECIFIED;
    });

    // tm:* accessors/mutators (also defined in ice-9/boot-9.scm, safe to have here too)
    const char* fields[] = {"sec", "min", "hour", "mday", "mon", "year", "wday", "yday", "isdst", "gmtoff", "zone"};
    for (int i = 0; i < 11; ++i) {
        std::string gname = std::string("tm:") + fields[i];
        std::string sname = std::string("set-tm:") + fields[i];
        define_proc(gname, 1, 0, false, [this, i, gname](const SCM* a, size_t) -> SCM {
            if (!is_vector(a[0])) wrong_type_arg(gname.c_str(), 1, a[0], "vector");
            auto* vec = as_obj<VectorObj>(a[0]);
            if (vec->elts.size() <= static_cast<size_t>(i)) out_of_range(gname.c_str(), make_integer(i));
            return vec->elts[static_cast<size_t>(i)];
        });
        define_proc(sname, 2, 0, false, [this, i, sname](const SCM* a, size_t) -> SCM {
            if (!is_vector(a[0])) wrong_type_arg(sname.c_str(), 1, a[0], "vector");
            auto* vec = as_obj<VectorObj>(a[0]);
            if (vec->elts.size() <= static_cast<size_t>(i)) out_of_range(sname.c_str(), make_integer(i));
            vec->elts.set(heap_, vec, static_cast<size_t>(i), a[1]);
            return SCM_UNSPECIFIED;
        });
    }
}

} // namespace guile
