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

#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>
#include <deque>
#include <memory>
#include <functional>
#include <unordered_map>
#include <optional>
#include <variant>
#include <regex.h>
#include <dirent.h>
#include "guile_cpp/bigint.hpp"

namespace guile {

struct Obj;

// ============================================================================
// 64-bit Tagged Value Representation (SCM)
// ============================================================================
// Low bits:
//   bits & 7 == 0 (non-zero) : Pointer to 8-byte aligned heap Obj*
//   bits & 3 == 2            : 62-bit signed fixnum (int64_t(bits) >> 2)
//   bits & 0xFF == 0x04      : Immediate special constants (#f, #t, (), eof, undef, unspec)
//   bits & 0xFF == 0x0C      : Character (uint32_t(bits >> 8))
// ============================================================================

struct SCM {
    uint64_t bits = 0;

    constexpr SCM() noexcept = default;
    explicit constexpr SCM(uint64_t b) noexcept : bits(b) {}

    constexpr bool operator==(const SCM& o) const noexcept { return bits == o.bits; }
    constexpr bool operator!=(const SCM& o) const noexcept { return bits != o.bits; }

    static constexpr uint64_t TAG_BOOL_F      = 0x0004ULL;
    static constexpr uint64_t TAG_BOOL_T      = 0x0404ULL;
    static constexpr uint64_t TAG_EOL         = 0x0304ULL;
    static constexpr uint64_t TAG_EOF         = 0x0A04ULL;
    static constexpr uint64_t TAG_UNDEFINED   = 0x0904ULL;
    static constexpr uint64_t TAG_UNSPECIFIED = 0x0804ULL;
    static constexpr uint64_t TAG_UNBOUND     = 0x0B04ULL;
    static constexpr uint64_t TAG_ELISP_NIL   = 0x0104ULL;
    static constexpr uint64_t TAG_CHAR_MASK   = 0x00FFULL;
    static constexpr uint64_t TAG_CHAR_VAL    = 0x000CULL;

    static constexpr int64_t FIXNUM_MIN = -(int64_t{1} << 61);
    static constexpr int64_t FIXNUM_MAX =  (int64_t{1} << 61) - 1;

    static constexpr SCM from_bool(bool b) noexcept {
        return SCM(b ? TAG_BOOL_T : TAG_BOOL_F);
    }
    static constexpr SCM from_fixnum(int64_t v) noexcept {
        return SCM((static_cast<uint64_t>(v) << 2) | 2ULL);
    }
    static constexpr SCM from_char(uint32_t ch) noexcept {
        return SCM((static_cast<uint64_t>(ch) << 8) | TAG_CHAR_VAL);
    }
    static inline SCM from_obj(Obj* p) noexcept {
        return SCM(reinterpret_cast<uint64_t>(p));
    }

    static constexpr bool fits_fixnum(int64_t v) noexcept {
        return v >= FIXNUM_MIN && v <= FIXNUM_MAX;
    }

    constexpr bool is_heap() const noexcept { return bits != 0 && (bits & 7ULL) == 0; }
    constexpr bool is_imp() const noexcept { return !is_heap(); }
    constexpr bool is_fixnum() const noexcept { return (bits & 3ULL) == 2ULL; }
    constexpr bool is_char() const noexcept { return (bits & TAG_CHAR_MASK) == TAG_CHAR_VAL; }
    constexpr bool is_false() const noexcept { return bits == TAG_BOOL_F; }
    constexpr bool is_true() const noexcept { return bits != TAG_BOOL_F; }
    constexpr bool is_bool() const noexcept { return bits == TAG_BOOL_F || bits == TAG_BOOL_T; }
    constexpr bool is_null() const noexcept { return bits == TAG_EOL; }
    constexpr bool is_eof() const noexcept { return bits == TAG_EOF; }
    constexpr bool is_undefined() const noexcept { return bits == TAG_UNDEFINED; }
    constexpr bool is_unspecified() const noexcept { return bits == TAG_UNSPECIFIED; }
    constexpr bool is_unbound() const noexcept { return bits == TAG_UNBOUND; }

    constexpr int64_t to_fixnum() const noexcept {
        return static_cast<int64_t>(bits) >> 2;
    }
    constexpr uint32_t to_char() const noexcept {
        return static_cast<uint32_t>(bits >> 8);
    }
    inline Obj* to_obj() const noexcept {
        return reinterpret_cast<Obj*>(bits);
    }
};

inline constexpr SCM SCM_BOOL_F      = SCM(SCM::TAG_BOOL_F);
inline constexpr SCM SCM_BOOL_T      = SCM(SCM::TAG_BOOL_T);
inline constexpr SCM SCM_EOL         = SCM(SCM::TAG_EOL);
inline constexpr SCM SCM_EOF         = SCM(SCM::TAG_EOF);
inline constexpr SCM SCM_UNDEFINED   = SCM(SCM::TAG_UNDEFINED);
inline constexpr SCM SCM_UNSPECIFIED = SCM(SCM::TAG_UNSPECIFIED);
inline constexpr SCM SCM_UNBOUND     = SCM(SCM::TAG_UNBOUND);
inline constexpr SCM SCM_ELISP_NIL   = SCM(SCM::TAG_ELISP_NIL);

// ============================================================================
// Heap Object Tags
// ============================================================================

enum class ObjTag : uint16_t {
    Pair = 1,
    Symbol,
    Keyword,
    String,
    Vector,
    WeakVector,
    Bignum,
    Fraction,
    Real,
    Complex,
    Subr,
    Closure,
    Macro,
    Variable,
    Port,
    Fluid,
    DynamicState,
    HashTable,
    Struct,
    Continuation,
    ContFrame,
    DynWind,
    Promise,
    Values,
    Hook,
    Guardian,
    Arbiter,
    RandomState,
    Regexp,
    Dir,
    UniformVector,
    BitVector,
    Array,
    CharSet,
    ProcWithSetter,
    EvalClosure,
    Smob,
    Stack,
    Frame,
    Environment,
    Observer,
    Mutex,
    CondVar,
    Thread,
    DynamicLib,
    Async,
    Box,
    Bytecode,
};

inline constexpr uint8_t OBJ_FLAG_BUMP            = 0x01; // Allocated in unified Heap::BumpArena
inline constexpr uint8_t OBJ_FLAG_COMPACT_CLOSURE = 0x02; // Compact ClosureObj (24 + 8*nuv bytes)
// Bits 2..4 (0x1C) on CompactClosure encode arity_req (0..6)
inline constexpr uint8_t OBJ_FLAG_JIT_FAST        = 0x20; // CompactClosure::gc_next holds valid current-epoch jit_code_int
inline constexpr uint8_t OBJ_FLAG_REMEMBERED      = 0x40; // Recorded in Heap::remembered_set_
inline constexpr uint8_t OBJ_FLAG_FREE            = 0x80; // Free slot in SlabPool

struct alignas(8) Obj {
    Obj* gc_next = nullptr;
    ObjTag tag;
    uint8_t gc_mark = 0;
    uint8_t flags = 0;
    uint32_t extra = 0;

    explicit Obj(ObjTag t) noexcept : tag(t) {}
};

template <typename T>
inline bool is_a(SCM x, ObjTag t) noexcept {
    return x.is_heap() && x.to_obj()->tag == t;
}

template <typename T>
inline T* as_obj(SCM x) noexcept {
    return static_cast<T*>(x.to_obj());
}

// ============================================================================
// Core Heap Objects
// ============================================================================

struct PairObj : Obj {
    SCM car;
    SCM cdr;
    PairObj(SCM a, SCM d) noexcept : Obj(ObjTag::Pair), car(a), cdr(d) {}
};

struct SymbolObj : Obj {
    std::string name;
    uint64_t hash = 0;
    uint32_t def_epoch = 0;
    bool interned = true;
    SCM props = SCM_EOL;
    SCM fref = SCM_BOOL_F;
    SCM pref = SCM_EOL;
    SCM keyword = SCM_BOOL_F;
    SymbolObj(std::string n, uint64_t h, bool intern = true)
        : Obj(ObjTag::Symbol), name(std::move(n)), hash(h), interned(intern) {}
};

struct KeywordObj : Obj {
    SCM symbol;
    explicit KeywordObj(SCM sym) noexcept : Obj(ObjTag::Keyword), symbol(sym) {}
};

struct StringBuf {
    std::string data;
    bool read_only = false;
    explicit StringBuf(std::string s, bool ro = false) : data(std::move(s)), read_only(ro) {}
};

struct StringObj : Obj {
    std::shared_ptr<StringBuf> buf;
    size_t start = 0;
    size_t len = 0;
    bool read_only = false;

    explicit StringObj(std::string s, bool ro = false)
        : Obj(ObjTag::String),
          buf(std::make_shared<StringBuf>(std::move(s), ro)),
          start(0),
          len(buf->data.size()),
          read_only(ro) {}

    StringObj(std::shared_ptr<StringBuf> b, size_t st, size_t l, bool ro = false)
        : Obj(ObjTag::String), buf(std::move(b)), start(st), len(l), read_only(ro) {}

    std::string_view view() const noexcept {
        return std::string_view(buf->data.data() + start, len);
    }
    std::string to_std_string() const {
        return std::string(buf->data.data() + start, len);
    }
    char* mutable_data() {
        return buf->data.data() + start;
    }
};

struct VectorObj : Obj {
    std::vector<SCM> elts;
    explicit VectorObj(size_t n, SCM fill = SCM_UNSPECIFIED)
        : Obj(ObjTag::Vector), elts(n, fill) {}
    explicit VectorObj(std::vector<SCM> v)
        : Obj(ObjTag::Vector), elts(std::move(v)) {}
};

enum class WeakKind : uint8_t {
    None = 0,
    Vector = 1,
    KeyAlist = 2,
    ValueAlist = 3,
    DoublyWeakAlist = 4,
};

struct WeakVectorObj : Obj {
    std::vector<SCM> elts;
    WeakKind kind = WeakKind::Vector;
    WeakVectorObj(size_t n, SCM fill, WeakKind k = WeakKind::Vector)
        : Obj(ObjTag::WeakVector), elts(n, fill), kind(k) {}
};

struct BignumObj : Obj {
    BigInt val;
    BignumObj() : Obj(ObjTag::Bignum) {}
    explicit BignumObj(int64_t v) : Obj(ObjTag::Bignum), val(v) {}
    explicit BignumObj(uint64_t v) : Obj(ObjTag::Bignum), val(v) {}
    explicit BignumObj(const BigInt& v) : Obj(ObjTag::Bignum), val(v) {}
    explicit BignumObj(BigInt&& v) noexcept : Obj(ObjTag::Bignum), val(std::move(v)) {}
};

struct FractionObj : Obj {
    SCM num;
    SCM den;
    FractionObj(SCM n, SCM d) noexcept : Obj(ObjTag::Fraction), num(n), den(d) {}
};

struct RealObj : Obj {
    double val;
    explicit RealObj(double v) noexcept : Obj(ObjTag::Real), val(v) {}
};

struct ComplexObj : Obj {
    double real;
    double imag;
    ComplexObj(double r, double i) noexcept : Obj(ObjTag::Complex), real(r), imag(i) {}
};

// C++ primitive procedure
using SubrFn = std::function<SCM(const SCM* args, size_t nargs)>;
using RawSubrFn = SCM(*)(const SCM* args, size_t nargs);

enum class SpecialSubr : uint8_t {
    None = 0,
    Apply,
    CallCC,
    CallWithValues,
    DynamicWind,
    Catch,
    LazyCatch,
    WithThrowHandler,
    WithFluidsStar,
    WithFluidStar,
    WithDynamicState,
    Eval,
    PrimitiveEval,
    LocalEval,
    Force,
    Map,
    ForEach,
    AndMap,
    OrMap,
    CallWithBlockedAsyncs,
    CallWithUnblockedAsyncs,
    WithStackId,
    CallWithOutputString,
    CallWithInputString,
    HashForEach,
    HashFold,
    HashForEachHandle,
    HashMapToList,
    Sort,
    SortX,
    RestrictedVecSortX,
    SortedP,
    Merge,
};

struct SubrObj : Obj {
    std::string name;
    int req = 0;
    int opt = 0;
    bool rst = false;
    bool raw_varargs = false;
    RawSubrFn raw_fn = nullptr;
    SubrFn fn;
    SpecialSubr special = SpecialSubr::None;
    bool generic_capable = false;
    SCM generic = SCM_BOOL_F;
    SCM props = SCM_EOL;

    SubrObj(std::string n, int r, int o, bool rest, SubrFn f, SpecialSubr sp = SpecialSubr::None)
        : Obj(ObjTag::Subr), name(std::move(n)), req(r), opt(o), rst(rest), fn(std::move(f)), special(sp) {}
};

struct BoxObj : Obj {
    SCM val;
    explicit BoxObj(SCM v = SCM_UNDEFINED) noexcept : Obj(ObjTag::Box), val(v) {}
};

struct BytecodeObj : Obj {
    uint16_t arity_req = 0;
    bool has_rest = false;
    bool has_loop = false;
    uint16_t max_locals = 0;
    uint16_t num_upvals = 0;
    uint32_t max_stack = 64;
    SCM eval_closure = SCM_BOOL_F;
    SCM cached_env = SCM_EOL;     // pre-consed (eval_closure) or EOL to avoid PairObj alloc per OP_MAKE_CLOSURE
    SCM source_formals = SCM_EOL;
    SCM source_body = SCM_EOL;
    std::vector<uint32_t> code;
    std::vector<SCM> consts;
    std::vector<SCM> globals;     // VariableObj* inline cache (or SCM_BOOL_F)
    std::vector<SCM> global_syms; // SymbolObj*
    std::vector<uint32_t> upval_descs; // (is_local << 16) | slot_index
    std::vector<SCM> upval_syms;  // SymbolObj* for procedure-environment reconstruction
    std::vector<uint8_t> upval_kinds; // 0=Val, 1=Box, 2=CellCar, 3=CellCdr
    std::vector<SCM> upval_known_bc;  // BytecodeObj* for immutable all-lambda letrec boxes, else SCM_BOOL_F
    void* jit_code = nullptr;     // Compiled native ARM64 ext_entry pointer (or nullptr)
    void* jit_code_int = nullptr; // Compiled native ARM64 int_entry pointer (or nullptr)
    uint64_t jit_epoch = 0;       // VM::jit_epoch when compiled
    uint32_t jit_calls = 0;       // Hotness counter (0xFFFFFFFFu = declined)
    uint16_t jit_bailouts = 0;    // Consecutive/total non-exception bailouts (deopt if >= 4)
    bool jit_can_bailout = true;  // True if jit_code_int may return JIT_BAILOUT without pending_exc
    bool jit_has_side_effect = false; // True if jit_code_int may perform observable side effects
    bool jit_has_hints = false;   // True if jit_hint_table() has mutable box/cell checks for this bc
    BytecodeObj() : Obj(ObjTag::Bytecode) {}
};

struct ClosureObj : Obj {
    static constexpr size_t INLINE_UPVAL_CAP = 8;
    // Unified prefix layout for full ClosureObj and bump-allocated CompactClosure:
    //   +0:  Obj::gc_next      (for CompactClosure: current-epoch ARM64 int_entry or nullptr; bit 0 == 0)
    //   +8:  Obj::tag (u16), gc_mark (u8), flags (u8), extra (u32: arity_req | (nuv<<8) | (alloc_size<<16))
    //   +16: bytecode          (SCM::from_obj(BytecodeObj*))
    //   +24: inline_upvals[0..nuv-1]
    SCM bytecode = SCM_BOOL_F; // BytecodeObj*, SCM_BOOL_F = uncompiled, SCM_BOOL_T = CEK fallback
    SCM inline_upvals[INLINE_UPVAL_CAP];
    SCM formals;   // e.g. (a b . rest) or sym or ()
    SCM body;      // list of body expressions (memoized executable form)
    SCM env;       // lexical environment: ((vars . vals) ... . (eval-closure))
    SCM props = SCM_EOL;
    SCM upvals = SCM_BOOL_F;   // VectorObj of captured values/boxes when > INLINE_UPVAL_CAP, else SCM_BOOL_F
    SCM source_body = SCM_UNDEFINED; // clean readable body for procedure-source (no internal MacroObj)
    uint8_t inline_upval_cnt = 0;

    ClosureObj(SCM f, SCM b, SCM e) noexcept
        : Obj(ObjTag::Closure), formals(f), body(b), env(e) {}

    static inline constexpr uint16_t compact_size_for(uint8_t nuv) noexcept {
        return static_cast<uint16_t>(24u + 8u * nuv);
    }
    static inline constexpr uint8_t make_compact_flags(uint8_t arity_req, bool jit_fast) noexcept {
        return static_cast<uint8_t>(OBJ_FLAG_BUMP | OBJ_FLAG_COMPACT_CLOSURE |
                                    (jit_fast ? OBJ_FLAG_JIT_FAST : 0u) |
                                    ((arity_req & 7u) << 2));
    }
    static inline constexpr uint32_t make_compact_extra(uint8_t arity_req, uint8_t nuv) noexcept {
        return static_cast<uint32_t>(arity_req)
             | (static_cast<uint32_t>(nuv) << 8)
             | (static_cast<uint32_t>(compact_size_for(nuv)) << 16);
    }

    inline bool is_compact() const noexcept { return (flags & OBJ_FLAG_COMPACT_CLOSURE) != 0; }
    inline uint8_t compact_arity_req() const noexcept { return static_cast<uint8_t>(extra & 0xFFu); }
    inline uint8_t compact_upval_cnt() const noexcept { return static_cast<uint8_t>((extra >> 8) & 0xFFu); }
    inline uint16_t compact_alloc_size() const noexcept { return static_cast<uint16_t>(extra >> 16); }
    inline uint8_t get_inline_upval_cnt() const noexcept {
        return is_compact() ? compact_upval_cnt() : inline_upval_cnt;
    }
    inline SCM get_formals() const noexcept {
        return is_compact() ? as_obj<BytecodeObj>(bytecode)->source_formals : formals;
    }
    inline SCM get_body() const noexcept {
        if (is_compact()) return as_obj<BytecodeObj>(bytecode)->source_body;
        return source_body.is_undefined() ? body : source_body;
    }
    inline SCM get_env() const noexcept {
        return is_compact() ? as_obj<BytecodeObj>(bytecode)->cached_env : env;
    }
    inline SCM get_upvals_vec() const noexcept {
        return is_compact() ? SCM_BOOL_F : upvals;
    }
};

enum class MacroKind : uint8_t {
    Syntax = 0,
    Macro = 1,
    MemoizingMacro = 2,
    BuiltinMacro = 3,
};

struct MacroObj : Obj {
    MacroKind kind;
    SCM transformer;
    SCM name = SCM_BOOL_F;

    MacroObj(MacroKind k, SCM t, SCM n = SCM_BOOL_F) noexcept
        : Obj(ObjTag::Macro), kind(k), transformer(t), name(n) {}
};

struct VariableObj : Obj {
    SCM value;
    explicit VariableObj(SCM v = SCM_UNDEFINED) noexcept
        : Obj(ObjTag::Variable), value(v) {}
};

enum class PortKind : uint8_t {
    File = 0,
    String = 1,
    Soft = 2,
    Pipe = 3,
};

struct PortObj : Obj {
    PortKind kind = PortKind::File;
    bool is_input = false;
    bool is_output = false;
    bool closed = false;
    bool owns_fd = true;
    int fd = -1;
    FILE* pipe_fp = nullptr;
    pid_t pipe_pid = -1;
    std::string filename;
    SCM filename_scm = SCM_BOOL_F;
    std::string mode_str;
    long line = 0;
    long column = 0;
    int revealed = 0;
    // String port buffer
    std::string str_buf;
    size_t str_pos = 0;
    // Soft port vector #(write-char write-string flush read-char close)
    SCM soft_vec = SCM_BOOL_F;
    // Unread buffer (LIFO stack)
    std::string unread_buf;
    // Read buffer for file/pipe ports
    std::string read_buf;
    size_t read_pos = 0;
    // Write buffer for file/pipe ports
    std::string write_buf;
    int buf_mode = _IOFBF; // _IONBF, _IOLBF, _IOFBF
    size_t read_buf_size = 16384;
    size_t write_buf_size = 4096;

    PortObj() : Obj(ObjTag::Port) {}
    ~PortObj();
};

struct FluidObj : Obj {
    size_t id = 0;
    SCM default_val = SCM_BOOL_F;
    explicit FluidObj(size_t i, SCM def = SCM_BOOL_F) noexcept
        : Obj(ObjTag::Fluid), id(i), default_val(def) {}
};

struct DynamicStateObj : Obj {
    std::vector<SCM> values;
    DynamicStateObj() : Obj(ObjTag::DynamicState) {}
};

struct HashTableObj : Obj {
    std::vector<SCM> buckets; // each bucket is an alist ((k . v) ...)
    size_t count = 0;
    WeakKind weak = WeakKind::None;
    bool is_module_obarray = false;

    HashTableObj(size_t nbuckets, WeakKind w = WeakKind::None)
        : Obj(ObjTag::HashTable), buckets(nbuckets ? nbuckets : 31, SCM_EOL), count(0), weak(w) {}
};

// Guile 1.8.8 Structs & Vtables
constexpr int VTABLE_INDEX_LAYOUT  = 0;
constexpr int VTABLE_INDEX_VTABLE  = 1;
constexpr int VTABLE_INDEX_PRINTER = 2;
constexpr int VTABLE_OFFSET_USER   = 3;

// GOOPS / objects.h class flags stored in StructObj::vtable_flags
constexpr uint32_t CLASSF_ENTITY          = 1u << 0;
constexpr uint32_t CLASSF_OPERATOR        = 1u << 1;
constexpr uint32_t CLASSF_SIMPLE_METHOD   = 1u << 2;
constexpr uint32_t CLASSF_ACCESSOR_METHOD = 1u << 3;
constexpr uint32_t CLASSF_PURE_GENERIC    = 1u << 4;
constexpr uint32_t CLASSF_FOREIGN         = 1u << 5;
constexpr uint32_t CLASSF_METACLASS       = 1u << 6;
constexpr uint32_t CLASSF_GOOPS_VALID     = 1u << 7;
constexpr uint32_t CLASSF_GOOPS           = 1u << 8;
constexpr uint32_t CLASSF_GOOPS_OR_VALID  = CLASSF_GOOPS | CLASSF_GOOPS_VALID;
constexpr uint32_t CLASSF_INHERIT         = ~(CLASSF_PURE_GENERIC | CLASSF_SIMPLE_METHOD | CLASSF_ACCESSOR_METHOD);

struct StructObj : Obj {
    SCM vtable = SCM_BOOL_F;      // StructObj* (or self for vtable-vtable)
    std::vector<uint64_t> slots;  // raw words ('p'/'s' store SCM::bits, 'u' stores uint64_t)
    size_t tail_len = 0;          // length of tail array if layout has tail
    size_t tail_start = 0;        // index of tail length word (if any)
    bool has_tail = false;
    bool is_entity = false;
    bool is_operator = false;
    SCM entity_proc = SCM_BOOL_F;
    SCM entity_setter = SCM_BOOL_F;
    uint32_t vtable_flags = 0;
    uint32_t visit_stamp = 0;
    uint64_t data_id = 0;         // identity of the underlying slot block (swapped by %modify-instance)
    // Monomorphic inline cache for GOOPS generic functions (auto-invalidates when entity_proc changes)
    SCM gf_cache_tag  = SCM_BOOL_F;
    SCM gf_cache_cls0 = SCM_BOOL_F;
    SCM gf_cache_cls1 = SCM_UNDEFINED;
    SCM gf_cache_clo  = SCM_BOOL_F;

    StructObj() : Obj(ObjTag::Struct) {}
};

// Dynamic-wind / fluid / catch chain node (persistent singly-linked list for O(1) call/cc!)
enum class DynWindKind : uint8_t {
    Wind = 0,       // (before . after) thunks
    Fluid = 1,      // fluid binding save/restore
    DynState = 2,   // whole dynamic state save/restore
    Catch = 3,      // catch handler (key, handler, pre_unwind)
    LazyCatch = 4,  // lazy-catch handler (key, handler)
    ThrowHandler = 5, // with-throw-handler (key, handler)
    FlagReset = 6,  // resets running flag bit on a (DynWindObj) when unwound
    AsyncBlock = 7, // delta (+1 blocked, -1 unblocked) for call-with-(un)blocked-asyncs
    StackId = 8,    // start-stack dynamic stack ID (independent of fluid dynamic-state)
};

struct DynWindObj : Obj {
    DynWindKind kind;
    SCM a = SCM_BOOL_F; // before / fluid / dynstate / key
    SCM b = SCM_BOOL_F; // after  / saved_val / saved_state / handler
    SCM c = SCM_BOOL_F; // pre_unwind_handler / target_cont
    SCM d = SCM_BOOL_F; // extra (for catch: saved cont frame!)
    SCM parent = SCM_EOL;
    uint64_t id = 0;

    DynWindObj(DynWindKind k, SCM a_, SCM b_, SCM c_, SCM d_, SCM par, uint64_t id_) noexcept
        : Obj(ObjTag::DynWind), kind(k), a(a_), b(b_), c(c_), d(d_), parent(par), id(id_) {}
};

// CEK Machine Continuation Frame
enum class ContKind : uint16_t {
    Halt = 0,
    If,              // expr=alt, env, aux=conseq
    Begin,           // expr=rest_forms, env
    SetVar,          // expr=sym, env, aux=var_or_false
    Define,          // expr=sym, env, aux=var_or_false
    AppOp,           // expr=arg_exprs, env, aux=orig_form
    AppArgs,         // expr=rem_arg_exprs, env, aux=proc, vals=evaled_args
    LetInit,         // expr=rem_bindings, env, aux=body, aux2=names_rev, vals=evaled_vals, aux3=loop_name_or_false
    LetStarInit,     // expr=rem_bindings, env, aux=body, aux2=curr_var
    LetrecInit,      // expr=rem_bindings, env, aux=body, aux2=frame_pair, aux3=curr_cell
    And,             // expr=rem_exprs, env
    Or,              // expr=rem_exprs, env
    CondClause,      // expr=curr_clause, env, aux=rem_clauses
    CondArrow,       // expr=test_val, env
    CaseKey,         // expr=clauses, env
    DoInit,          // expr=rem_vars, env, aux=do_spec, vals=evaled_inits
    DoTest,          // expr=do_spec, env
    DoStep,          // expr=rem_step_exprs, env, aux=do_spec, vals=evaled_steps
    Quasiquote,      // expr=rem_qq, env, aux=mode, aux2=depth
    MacroExpand,     // expr=orig_form, env, aux=macro_obj
    CallWithValues,  // expr=consumer, env
    DynWindEnter,    // expr=thunk, aux=after, aux2=before, aux3=dw_node
    DynWindExit,     // expr=after, aux=saved_result
    DynWindRewind,   // vals=rewind_list, aux=target_cont, aux2=target_dw, aux3=return_val
    CatchPop,        // aux=dw_node
    RethrowAfter,    // aux=key, aux2=throw_args
    PreUnwindAfter,  // aux=dw_node, aux2=key, aux3=throw_args
    FluidPop,        // aux=fluid, aux2=old_val
    DynStatePop,     // aux=old_state
    ForceFinish,     // aux=promise
    MapLoop,         // aux=proc, aux2=rem_lists, vals=results_rev, aux3=mode(0=map,1=foreach,2=andmap,3=ormap)
    LoadLoop,        // aux=port, aux2=old_load_port
    OutputStringFinish, // aux=port
    HashIter,        // aux=proc, expr=rem_entries, aux2=acc, aux3=mode(0=foreach,1=fold,2=handle,3=map)
    SortRight,       // aux=less, expr=right_list, aux2=right_len
    SortMergeInit,   // aux=less, expr=left_sorted
    SortMergeStep,   // aux=less, expr=left, aux2=right, aux3=rev_acc
    SortFinish,      // aux=seq, aux2=mode_flags, aux3=start_offset
    SortedStep,      // aux=less, expr=rem_list
};

struct SmallScmVec {
    static constexpr size_t INLINE_CAP = 6;
    SCM inline_buf[INLINE_CAP];
    uint32_t inline_sz = 0;
    std::vector<SCM> heap_buf;

    size_t size() const noexcept { return heap_buf.empty() ? inline_sz : heap_buf.size(); }
    bool empty() const noexcept { return size() == 0; }
    const SCM* data() const noexcept { return heap_buf.empty() ? inline_buf : heap_buf.data(); }
    SCM* data() noexcept { return heap_buf.empty() ? inline_buf : heap_buf.data(); }
    SCM& operator[](size_t i) noexcept { return data()[i]; }
    SCM operator[](size_t i) const noexcept { return data()[i]; }
    const SCM* begin() const noexcept { return data(); }
    const SCM* end() const noexcept { return data() + size(); }

    void push_back(SCM v) {
        if (heap_buf.empty()) {
            if (inline_sz < INLINE_CAP) {
                inline_buf[inline_sz++] = v;
                return;
            }
            heap_buf.reserve(INLINE_CAP * 2);
            heap_buf.insert(heap_buf.end(), inline_buf, inline_buf + inline_sz);
            inline_sz = 0;
        }
        heap_buf.push_back(v);
    }

    void assign_from(const SCM* p, size_t n) {
        heap_buf.clear();
        if (n <= INLINE_CAP) {
            for (size_t i = 0; i < n; ++i) inline_buf[i] = p[i];
            inline_sz = static_cast<uint32_t>(n);
        } else {
            inline_sz = 0;
            heap_buf.assign(p, p + n);
        }
    }
};

struct ContFrameObj : Obj {
    ContKind kind;
    SCM next = SCM_EOL;     // parent ContFrameObj or EOL
    SCM expr = SCM_EOL;
    SCM env = SCM_EOL;
    SCM aux = SCM_BOOL_F;
    SCM aux2 = SCM_BOOL_F;
    SCM aux3 = SCM_BOOL_F;
    SmallScmVec vals;

    explicit ContFrameObj(ContKind k, SCM nxt = SCM_EOL) noexcept
        : Obj(ObjTag::ContFrame), kind(k), next(nxt) {}
};

struct VmFrameSnap {
    SCM closure = SCM_BOOL_F;
    SCM bytecode = SCM_BOOL_F;
    uint32_t pc_off = 0;
    uint32_t base_off = 0;
    uint32_t ret_slot = 0;
};

struct ContinuationObj : Obj {
    static constexpr size_t INLINE_STACK_CAP = 8;
    static constexpr size_t INLINE_FRAME_CAP = 4;

    SCM cont_frame;    // saved ContFrameObj
    SCM dynwind_chain; // saved DynWindObj chain
    SCM stack_id = SCM_BOOL_T; // saved start-stack id at capture time
    int cek_depth = -1;
    int vm_depth = -1;
    bool has_vm_snap = false;
    uint16_t inline_stack_len = 0;
    uint16_t inline_frame_len = 0;
    SCM inline_stack[INLINE_STACK_CAP];
    VmFrameSnap inline_frames[INLINE_FRAME_CAP];
    std::vector<SCM> vm_stack_snap;
    std::vector<VmFrameSnap> vm_frames_snap;

    ContinuationObj(SCM cf, SCM dw, int cd = -1) noexcept
        : Obj(ObjTag::Continuation), cont_frame(cf), dynwind_chain(dw), cek_depth(cd) {}

    size_t snap_stack_size() const noexcept {
        return vm_stack_snap.empty() ? inline_stack_len : vm_stack_snap.size();
    }
    const SCM* snap_stack_data() const noexcept {
        return vm_stack_snap.empty() ? inline_stack : vm_stack_snap.data();
    }
    size_t snap_frames_size() const noexcept {
        return vm_frames_snap.empty() ? inline_frame_len : vm_frames_snap.size();
    }
    const VmFrameSnap* snap_frames_data() const noexcept {
        return vm_frames_snap.empty() ? inline_frames : vm_frames_snap.data();
    }
    void set_stack_snap(const SCM* src, size_t n) {
        if (n <= INLINE_STACK_CAP) {
            for (size_t i = 0; i < n; ++i) inline_stack[i] = src[i];
            inline_stack_len = static_cast<uint16_t>(n);
        } else {
            inline_stack_len = 0;
            vm_stack_snap.assign(src, src + n);
        }
    }
    void reserve_frames_snap(size_t n) {
        if (n > INLINE_FRAME_CAP) vm_frames_snap.reserve(n);
    }
    void push_frame_snap(const VmFrameSnap& f) {
        if (vm_frames_snap.empty()) {
            if (inline_frame_len < INLINE_FRAME_CAP) {
                inline_frames[inline_frame_len++] = f;
                return;
            }
            vm_frames_snap.reserve(INLINE_FRAME_CAP * 2);
            vm_frames_snap.insert(vm_frames_snap.end(), inline_frames, inline_frames + inline_frame_len);
            inline_frame_len = 0;
        }
        vm_frames_snap.push_back(f);
    }
};

struct PromiseObj : Obj {
    bool forced = false;
    SCM expr_or_val;
    SCM env;
    PromiseObj(SCM e, SCM en) noexcept
        : Obj(ObjTag::Promise), forced(false), expr_or_val(e), env(en) {}
};

struct ValuesObj : Obj {
    SCM values; // proper list of values
    explicit ValuesObj(SCM v) noexcept : Obj(ObjTag::Values), values(v) {}
};

struct HookObj : Obj {
    int arity = 0;
    SCM procs = SCM_EOL;
    explicit HookObj(int a = 0) noexcept : Obj(ObjTag::Hook), arity(a) {}
};

struct GuardianObj : Obj {
    std::vector<SCM> live;
    std::deque<SCM> zombies;
    bool greedy = false;
    bool destroyed = false;
    explicit GuardianObj(bool g = false) noexcept : Obj(ObjTag::Guardian), greedy(g) {}
};

struct ArbiterObj : Obj {
    SCM name;
    bool locked = false;
    explicit ArbiterObj(SCM n) noexcept : Obj(ObjTag::Arbiter), name(n) {}
};

struct RandomStateObj : Obj {
    uint64_t s[4] = {0, 0, 0, 0}; // xoshiro256** state
    bool has_normal = false;
    double cached_normal = 0.0;
    RandomStateObj() : Obj(ObjTag::RandomState) {}
};

struct RegexpObj : Obj {
    regex_t rx{};
    bool compiled = false;
    std::string pattern;
    int flags = 0;
    RegexpObj() : Obj(ObjTag::Regexp) {}
    ~RegexpObj() {
        if (compiled) regfree(&rx);
    }
};

struct DirObj : Obj {
    DIR* dir = nullptr;
    bool closed = false;
    DirObj(DIR* d) noexcept : Obj(ObjTag::Dir), dir(d) {}
    ~DirObj() {
        if (dir && !closed) closedir(dir);
    }
};

enum class UniformType : uint8_t {
    U8, S8, U16, S16, U32, S32, U64, S64, F32, F64, C32, C64
};

struct UniformVectorObj : Obj {
    UniformType utype;
    std::vector<uint8_t> bytes;
    size_t length = 0;
    UniformVectorObj(UniformType ut, size_t n);
    size_t elem_size() const noexcept;
};

struct BitVectorObj : Obj {
    std::vector<uint64_t> words;
    size_t length = 0;
    BitVectorObj(size_t n, bool fill = false);
    bool get(size_t i) const noexcept;
    void set(size_t i, bool v) noexcept;
};

struct ArrayDim {
    int64_t lbnd = 0;
    int64_t ubnd = -1;
    int64_t inc = 1;
};

struct ArrayObj : Obj {
    SCM base_vec; // VectorObj, StringObj, BitVectorObj, UniformVectorObj
    int64_t base_offset = 0;
    std::vector<ArrayDim> dims;
    bool contiguous = true;
    ArrayObj() : Obj(ObjTag::Array) {}
};

struct CharSetObj : Obj {
    uint64_t bits[4] = {0, 0, 0, 0}; // 256 bits for 8-bit chars
    CharSetObj() : Obj(ObjTag::CharSet) {}
    bool contains(uint8_t c) const noexcept { return (bits[c >> 6] >> (c & 63)) & 1ULL; }
    void add(uint8_t c) noexcept { bits[c >> 6] |= (1ULL << (c & 63)); }
    void remove(uint8_t c) noexcept { bits[c >> 6] &= ~(1ULL << (c & 63)); }
};

struct ProcWithSetterObj : Obj {
    SCM getter;
    SCM setter;
    ProcWithSetterObj(SCM g, SCM s) noexcept
        : Obj(ObjTag::ProcWithSetter), getter(g), setter(s) {}
};

struct EvalClosureObj : Obj {
    SCM module;
    bool is_interface = false;
    EvalClosureObj(SCM m, bool iface = false) noexcept
        : Obj(ObjTag::EvalClosure), module(m), is_interface(iface) {}
};

struct SmobTypeInfo {
    std::string name;
    std::function<void(SCM, std::function<void(SCM)>&)> mark;
    std::function<void(SCM)> free_fn;
    std::function<void(SCM, SCM)> print;
    std::function<SCM(SCM, SCM)> equalp;
    SubrFn apply;
    uint64_t (*hash_fn)(SCM) = nullptr;
};

struct SmobObj : Obj {
    size_t smob_type = 0;
    uint64_t word1 = 0;
    uint64_t word2 = 0;
    uint64_t word3 = 0;
    void* user_data = nullptr;
    SmobObj(size_t st) noexcept : Obj(ObjTag::Smob), smob_type(st) {}
};

struct FrameObj : Obj {
    SCM proc = SCM_BOOL_F;
    SCM args = SCM_EOL;
    SCM source = SCM_BOOL_F;
    SCM next = SCM_BOOL_F;
    SCM prev = SCM_BOOL_F;
    bool is_proc = false;
    bool is_real = true;
    FrameObj() : Obj(ObjTag::Frame) {}
};

struct StackObj : Obj {
    SCM id = SCM_BOOL_F;
    std::vector<SCM> frames; // vector of FrameObj
    StackObj() : Obj(ObjTag::Stack) {}
};

enum class EnvKind : uint8_t { Leaf = 0, Eval = 1, Import = 2, Export = 3 };

struct ObserverObj : Obj {
    SCM env = SCM_BOOL_F;
    SCM proc = SCM_BOOL_F;
    bool weak = false;
    bool active = true;
    ObserverObj(SCM e, SCM p, bool w) noexcept
        : Obj(ObjTag::Observer), env(e), proc(p), weak(w) {}
};

struct EnvironmentObj : Obj {
    EnvKind env_kind = EnvKind::Leaf;
    SCM table = SCM_BOOL_F;
    SCM local = SCM_BOOL_F;
    SCM imported = SCM_BOOL_F;
    SCM child_obs_1 = SCM_BOOL_F;
    SCM child_obs_2 = SCM_BOOL_F;
    std::vector<SCM> strong_observers;
    std::vector<SCM> weak_observers;
    explicit EnvironmentObj(EnvKind k = EnvKind::Leaf) : Obj(ObjTag::Environment), env_kind(k) {}
};

struct MutexObj : Obj {
    bool locked = false;
    int level = 0;
    bool recursive = false;
    SCM owner = SCM_BOOL_F;
    MutexObj(bool rec = false) : Obj(ObjTag::Mutex), recursive(rec) {}
};

struct CondVarObj : Obj {
    CondVarObj() : Obj(ObjTag::CondVar) {}
};

struct ThreadObj : Obj {
    bool exited = false;
    SCM result = SCM_UNSPECIFIED;
    ThreadObj() : Obj(ObjTag::Thread) {}
};

struct DynamicLibObj : Obj {
    void* handle = nullptr;
    std::string filename;
    DynamicLibObj(void* h, std::string fn) : Obj(ObjTag::DynamicLib), handle(h), filename(std::move(fn)) {}
};

struct AsyncObj : Obj {
    SCM thunk;
    bool marked = false;
    explicit AsyncObj(SCM t) noexcept : Obj(ObjTag::Async), thunk(t) {}
};

// ============================================================================
// Inline Predicates & Accessors
// ============================================================================

inline bool is_pair(SCM x) noexcept { return is_a<PairObj>(x, ObjTag::Pair); }
inline bool is_symbol(SCM x) noexcept { return is_a<SymbolObj>(x, ObjTag::Symbol); }
inline bool is_keyword(SCM x) noexcept { return is_a<KeywordObj>(x, ObjTag::Keyword); }
inline bool is_string(SCM x) noexcept { return is_a<StringObj>(x, ObjTag::String); }
inline bool is_vector(SCM x) noexcept { return is_a<VectorObj>(x, ObjTag::Vector); }
inline bool is_weak_vector(SCM x) noexcept { return is_a<WeakVectorObj>(x, ObjTag::WeakVector); }
inline bool is_bignum(SCM x) noexcept { return is_a<BignumObj>(x, ObjTag::Bignum); }
inline bool is_fraction(SCM x) noexcept { return is_a<FractionObj>(x, ObjTag::Fraction); }
inline bool is_real_obj(SCM x) noexcept { return is_a<RealObj>(x, ObjTag::Real); }
inline bool is_complex_obj(SCM x) noexcept { return is_a<ComplexObj>(x, ObjTag::Complex); }
inline bool is_subr(SCM x) noexcept { return is_a<SubrObj>(x, ObjTag::Subr); }
inline bool is_closure(SCM x) noexcept { return is_a<ClosureObj>(x, ObjTag::Closure); }
inline bool is_macro(SCM x) noexcept { return is_a<MacroObj>(x, ObjTag::Macro); }
inline bool is_variable(SCM x) noexcept { return is_a<VariableObj>(x, ObjTag::Variable); }
inline bool is_port(SCM x) noexcept { return is_a<PortObj>(x, ObjTag::Port); }
inline bool is_fluid(SCM x) noexcept { return is_a<FluidObj>(x, ObjTag::Fluid); }
inline bool is_dynamic_state(SCM x) noexcept { return is_a<DynamicStateObj>(x, ObjTag::DynamicState); }
inline bool is_hashtable(SCM x) noexcept { return is_a<HashTableObj>(x, ObjTag::HashTable); }
inline bool is_struct(SCM x) noexcept { return is_a<StructObj>(x, ObjTag::Struct); }
inline uint32_t struct_class_flags(SCM cls) noexcept {
    return is_struct(cls) ? as_obj<StructObj>(cls)->vtable_flags : 0u;
}
inline uint32_t obj_class_flags(SCM obj) noexcept {
    if (!is_struct(obj)) return 0u;
    SCM vt = as_obj<StructObj>(obj)->vtable;
    return is_struct(vt) ? as_obj<StructObj>(vt)->vtable_flags : 0u;
}
inline bool is_goops_instance(SCM x) noexcept {
    return is_struct(x) && ((obj_class_flags(x) & CLASSF_GOOPS) != 0);
}
inline bool is_goops_class(SCM x) noexcept {
    return is_struct(x) && ((obj_class_flags(x) & CLASSF_METACLASS) != 0);
}
inline bool is_continuation(SCM x) noexcept { return is_a<ContinuationObj>(x, ObjTag::Continuation); }
inline bool is_promise(SCM x) noexcept { return is_a<PromiseObj>(x, ObjTag::Promise); }
inline bool is_values(SCM x) noexcept { return is_a<ValuesObj>(x, ObjTag::Values); }
inline bool is_hook(SCM x) noexcept { return is_a<HookObj>(x, ObjTag::Hook); }
inline bool is_guardian(SCM x) noexcept { return is_a<GuardianObj>(x, ObjTag::Guardian); }
inline bool is_arbiter(SCM x) noexcept { return is_a<ArbiterObj>(x, ObjTag::Arbiter); }
inline bool is_random_state(SCM x) noexcept { return is_a<RandomStateObj>(x, ObjTag::RandomState); }
inline bool is_regexp(SCM x) noexcept { return is_a<RegexpObj>(x, ObjTag::Regexp); }
inline bool is_dir(SCM x) noexcept { return is_a<DirObj>(x, ObjTag::Dir); }
inline bool is_uniform_vector(SCM x) noexcept { return is_a<UniformVectorObj>(x, ObjTag::UniformVector); }
inline bool is_bitvector(SCM x) noexcept { return is_a<BitVectorObj>(x, ObjTag::BitVector); }
inline bool is_array(SCM x) noexcept { return is_a<ArrayObj>(x, ObjTag::Array); }
inline bool is_charset(SCM x) noexcept { return is_a<CharSetObj>(x, ObjTag::CharSet); }
inline bool is_proc_with_setter(SCM x) noexcept { return is_a<ProcWithSetterObj>(x, ObjTag::ProcWithSetter); }
inline bool is_eval_closure(SCM x) noexcept { return is_a<EvalClosureObj>(x, ObjTag::EvalClosure); }
inline bool is_smob(SCM x) noexcept { return is_a<SmobObj>(x, ObjTag::Smob); }
inline bool is_stack(SCM x) noexcept { return is_a<StackObj>(x, ObjTag::Stack); }
inline bool is_frame(SCM x) noexcept { return is_a<FrameObj>(x, ObjTag::Frame); }
inline bool is_environment(SCM x) noexcept { return is_a<EnvironmentObj>(x, ObjTag::Environment); }
inline bool is_observer(SCM x) noexcept { return is_a<ObserverObj>(x, ObjTag::Observer); }
inline bool is_box(SCM x) noexcept { return is_a<BoxObj>(x, ObjTag::Box); }
inline bool is_bytecode(SCM x) noexcept { return is_a<BytecodeObj>(x, ObjTag::Bytecode); }

inline bool is_exact_integer(SCM x) noexcept { return x.is_fixnum() || is_bignum(x); }
inline bool is_number(SCM x) noexcept {
    return x.is_fixnum() || is_bignum(x) || is_fraction(x) || is_real_obj(x) || is_complex_obj(x);
}

inline SCM car(SCM x) noexcept { return as_obj<PairObj>(x)->car; }
inline SCM cdr(SCM x) noexcept { return as_obj<PairObj>(x)->cdr; }
inline void set_car(SCM x, SCM v) noexcept { as_obj<PairObj>(x)->car = v; }
inline void set_cdr(SCM x, SCM v) noexcept { as_obj<PairObj>(x)->cdr = v; }

// C++ exception used for Scheme throw & error propagation
struct SchemeThrow {
    SCM key;
    SCM args;
    SchemeThrow(SCM k, SCM a) noexcept : key(k), args(a) {}
};

// C++ exception used when a continuation escapes across a nested C++ trampoline
struct ContinuationEscape {
    SCM target_cont;
    SCM target_dw;
    SCM return_val;
    int target_depth;
    int target_vm_depth = -1;
    SCM target_k_obj = SCM_BOOL_F;
};

} // namespace guile

namespace std {
template <>
struct hash<guile::SCM> {
    size_t operator()(guile::SCM x) const noexcept {
        return std::hash<uint64_t>{}(x.bits);
    }
};
} // namespace std
