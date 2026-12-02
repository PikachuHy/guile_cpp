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
