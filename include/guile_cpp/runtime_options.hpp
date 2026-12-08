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

// Runtime option configuration structs (read-options, print-options,
// eval-options, debug-options).

#include "guile_cpp/scm.hpp"
#include <cstddef>

namespace guile {

enum class ReadKeywordStyle : uint8_t {
    Disabled = 0,
    Prefix = 1,
    Postfix = 2,
};

struct ReadOptions {
    bool copy_source = false;
    bool positions = false;
    bool case_insensitive = false;
    ReadKeywordStyle keywords = ReadKeywordStyle::Disabled; // #f, 'prefix, 'postfix
    bool r6rs_hex_escapes = false;
};

enum class QuoteKeywordish : uint8_t {
    Never = 0,
    Reader = 1,
    Always = 2,
};

struct PrintOptions {
    bool closures = false;
    bool source = false;
    bool highlight_objects = false;
    QuoteKeywordish quote_keywordish_symbols = QuoteKeywordish::Reader;
    bool escape_newlines = true;
};

struct EvalOptions {
    int stack_limit = 20000;
};

enum class ShowFileNameMode : uint8_t {
    Never = 0,
    Full = 1,
    Base = 2,
};

struct DebugOptions {
    bool debug = false;
    bool backtrace = false;
    bool backwards = false;
    int depth = 20;
    int maxdepth = 1000;
    int frames = 3;
    int indent = 10;
    int width = 79;
    ShowFileNameMode show_file_name = ShowFileNameMode::Full;
    bool procnames = true;
    bool cheap = true;
    bool trace = false;
    size_t stack = 0; // 0 => default C-stack safety cap (5 MB)
};

struct TrapOptions {
    bool traps = false;
    bool enter_frame = false;
    bool apply_frame = false;
    bool exit_frame = false;
    bool cheap = false;
};

} // namespace guile
