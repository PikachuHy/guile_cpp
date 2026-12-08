#pragma once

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
#include <complex>
#include <memory>

namespace guile::num_detail {

std::complex<double> scm_to_complex(SCM x, const char* subr, int pos = 1);
BigRat scm_to_bigrat(SCM x, const char* subr);
SCM scm_num_neg(SCM a);

struct UnaryGenericHolder {
    SubrObj* subr = nullptr;
};

template <typename Body>
inline SCM define_generic_unary(VM& v, const char* name, Body&& body) {
    auto holder = std::make_shared<UnaryGenericHolder>();
    SCM s = v.define_proc(name, 1, 0, false, [holder, fn = std::forward<Body>(body)](const SCM* a, size_t) -> SCM {
        return fn(a[0], holder->subr);
    });
    auto* so = as_obj<SubrObj>(s);
    so->generic_capable = true;
    holder->subr = so;
    return s;
}

} // namespace guile::num_detail
