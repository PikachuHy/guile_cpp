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

namespace guile::eval_detail {

enum class BindingKind { NotFound, LocalCar, LocalCdr, GlobalVar };

struct BindingLoc {
    BindingKind kind = BindingKind::NotFound;
    SCM cell = SCM_BOOL_F; // PairObj (for LocalCar/LocalCdr) or VariableObj (for GlobalVar)
};

BindingLoc lookup_binding(SCM sym, SCM env, bool definep);
SCM get_binding_value(const BindingLoc& loc, SCM sym);
SCM lookup_env_opt(SCM sym, SCM env);
bool memoize_macro_in_place(SCM orig_pair, SCM expanded);
SCM copy_tree_preserving_source_props(VM& v, SCM x);
bool transform_internal_defines(SCM& body, SCM env, SCM& out_expr,
                                SCM* out_printable = nullptr,
                                SCM* out_memo_expr = nullptr);

} // namespace guile::eval_detail
