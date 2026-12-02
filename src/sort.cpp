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
#include <algorithm>
#include <vector>

namespace guile {

void VM::init_sort() {
    // All sort / merge / sorted? primitives run as CEK SpecialSubrs in eval.cpp so they are
    // 100% GC-safe, 100% non-strict-weak-ordering safe (e.g. <=), spine-mutation safe, and
    // 100% call/cc re-entrant!
    auto noop_sort = [](const SCM*, size_t) -> SCM { return SCM_UNSPECIFIED; };
    define_proc("sort", 2, 0, false, noop_sort, SpecialSubr::Sort);
    define_proc("sort!", 2, 0, false, noop_sort, SpecialSubr::SortX);
    define_proc("stable-sort", 2, 0, false, noop_sort, SpecialSubr::Sort);
    define_proc("stable-sort!", 2, 0, false, noop_sort, SpecialSubr::SortX);
    define_proc("restricted-vector-sort!", 4, 0, false, noop_sort, SpecialSubr::RestrictedVecSortX);
    define_proc("sorted?", 2, 0, false, noop_sort, SpecialSubr::SortedP);
    define_proc("merge", 3, 0, false, noop_sort, SpecialSubr::Merge);
    define_proc("merge!", 3, 0, false, noop_sort, SpecialSubr::Merge);
}

} // namespace guile
