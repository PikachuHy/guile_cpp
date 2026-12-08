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

// Minimal C++20 embedding example: boot the VM, expose a native C++ primitive,
// evaluate Scheme code with exact rationals and SRFI-1, and catch Scheme errors.

#include "guile_cpp/vm.hpp"

#include <iostream>
#include <string>

int main() {
    auto& v = guile::vm();
    v.init(__builtin_frame_address(0), /*load_boot=*/true);

    // 1. Register a native C++ primitive callable from Scheme: (host-mul-add a b c) => a*b + c
    v.define_proc("host-mul-add", 3, 0, false, [&v](const guile::SCM* args, size_t) -> guile::SCM {
        int64_t a = guile::scm_to_int64(args[0], "host-mul-add", 1);
        int64_t b = guile::scm_to_int64(args[1], "host-mul-add", 2);
        int64_t c = guile::scm_to_int64(args[2], "host-mul-add", 3);
        return v.make_integer(a * b + c);
    });

    // 2. Call the native primitive and combine with exact rational arithmetic
    guile::SCM r1 = v.eval_string("(+ (host-mul-add 6 7 0) 1/2)");
    std::string s1 = v.write_to_string(r1, false);
    if (s1 != "85/2") {
        std::cerr << "Unexpected result for r1: " << s1 << "\n";
        return 1;
    }

    // 3. Load a standard library module and evaluate a higher-order expression
    guile::SCM r2 = v.eval_string("(begin (use-modules (srfi srfi-1)) (fold + 0 (iota 10 1)))");
    std::string s2 = v.write_to_string(r2, false);
    if (s2 != "55") {
        std::cerr << "Unexpected result for r2: " << s2 << "\n";
        return 1;
    }

    // 4. Catch Scheme exceptions cleanly at the C++ boundary
    bool caught_wrong_type = false;
    try {
        (void)v.eval_string("(host-mul-add \"bad\" 2 3)");
    } catch (const guile::SchemeThrow& ex) {
        caught_wrong_type = (v.write_to_string(ex.key, false) == "wrong-type-arg");
    }
    if (!caught_wrong_type) {
        std::cerr << "Expected wrong-type-arg exception\n";
        return 1;
    }

    std::cout << "guile_cpp embed example OK: r1=" << s1 << ", r2=" << s2 << "\n";
    return 0;
}
