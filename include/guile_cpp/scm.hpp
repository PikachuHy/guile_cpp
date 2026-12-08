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

#include <cassert>
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <type_traits>
#include <string>
#include <string_view>
#include <vector>
#include <deque>
#include <memory>
#include <functional>
#include <unordered_map>
#include <optional>
#include <source_location>
#include <variant>
#include <sys/types.h>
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
        if (!std::is_constant_evaluated()) {
            assert(fits_fixnum(v));
        }
        return SCM((static_cast<uint64_t>(v) << 2) | 2ULL);
    }
    static constexpr SCM from_char(uint32_t ch) noexcept {
        return SCM((static_cast<uint64_t>(ch) << 8) | TAG_CHAR_VAL);
    }
    static inline SCM from_obj(Obj* p) noexcept {
        assert(p != nullptr && (reinterpret_cast<uintptr_t>(p) & 7ULL) == 0);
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

class Heap;
class DisallowGC;
using NoGcScope = DisallowGC;

// Strongly-typed flags stored in VariableObj::extra
enum class VarFlag : uint32_t {
    None       = 0,
    FastArith  = 1u << 0,
    FastCore   = 1u << 1,
    JitGuard   = 1u << 2,
};

inline constexpr VarFlag operator|(VarFlag a, VarFlag b) noexcept {
    return static_cast<VarFlag>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}
inline constexpr VarFlag operator&(VarFlag a, VarFlag b) noexcept {
    return static_cast<VarFlag>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}
inline constexpr VarFlag operator~(VarFlag a) noexcept {
    return static_cast<VarFlag>(~static_cast<uint32_t>(a));
}

// Flags stored in PairObj::extra for module-graph & obarray mutation tracking
inline constexpr uint32_t PAIR_FLAG_OBARRAY_ENTRY = 1u << 0; // (sym . var) handle inside a module obarray
inline constexpr uint32_t PAIR_FLAG_OBARRAY_SPINE = 1u << 1; // bucket spine cell inside a module obarray
inline constexpr uint32_t PAIR_FLAG_MOD_USES_CELL = 1u << 2; // spine cell of a module's uses list

// Compile-time write-barrier-enforcing SCM slot for mutable heap object fields.
// Implicitly converts to SCM for zero-friction reads, while deleting operator=(SCM)
// so mutations MUST go through GcSlot::set(heap, owner, val) / gc_store(...).
struct alignas(8) GcSlot {
    SCM val_;

    constexpr GcSlot() noexcept : val_(SCM_UNDEFINED) {}
    explicit constexpr GcSlot(SCM init) noexcept : val_(init) {}
    constexpr GcSlot(const GcSlot&) noexcept = default;
    GcSlot& operator=(const GcSlot&) = delete;
    GcSlot& operator=(SCM) = delete;

    constexpr SCM get() const noexcept { return val_; }
    constexpr operator SCM() const noexcept { return val_; }
    constexpr bool operator==(SCM other) const noexcept { return val_ == other; }
    constexpr bool operator!=(SCM other) const noexcept { return val_ != other; }
    constexpr bool operator==(const GcSlot& other) const noexcept { return val_ == other.val_; }
    constexpr bool operator!=(const GcSlot& other) const noexcept { return val_ != other.val_; }

    constexpr bool is_undefined() const noexcept { return val_.is_undefined(); }
    constexpr bool is_unspecified() const noexcept { return val_.is_unspecified(); }
    constexpr bool is_true() const noexcept { return val_.is_true(); }
    constexpr bool is_false() const noexcept { return val_.is_false(); }
    constexpr bool is_null() const noexcept { return val_.is_null(); }
    constexpr bool is_heap() const noexcept { return val_.is_heap(); }
    constexpr bool is_fixnum() const noexcept { return val_.is_fixnum(); }
    constexpr int64_t to_fixnum() const noexcept { return val_.to_fixnum(); }
    Obj* to_obj() const noexcept { return val_.to_obj(); }
    constexpr uint64_t raw_bits() const noexcept { return val_.bits; }

    // Defined in gc_safety.hpp after Heap is complete
    inline void set(Heap& heap, Obj* owner, SCM v) noexcept;

private:
    friend class Heap;
    inline void set_raw_init(SCM v) noexcept { val_ = v; }
};

static_assert(sizeof(GcSlot) == sizeof(SCM) && alignof(GcSlot) == alignof(SCM));
static_assert(std::is_standard_layout_v<GcSlot>);

// Strongly-typed barrier-enforcing container for SCM vectors on heap Obj subclasses.
// Standard-layout-compatible with std::vector<SCM> (same size/align/offset 0 for JIT),
// while rejecting unbarriered element writes (vec[i] = x / vec.push_back(x)) at compile time.
class GcVec {
    std::vector<SCM> v_;
    friend class Heap;
public:
    GcVec() = default;
    explicit GcVec(size_t n, SCM fill = SCM_UNSPECIFIED) : v_(n, fill) {}
    explicit GcVec(std::vector<SCM> v) noexcept : v_(std::move(v)) {}

    size_t size() const noexcept { return v_.size(); }
    size_t capacity() const noexcept { return v_.capacity(); }
    bool empty() const noexcept { return v_.empty(); }
    const SCM* data() const noexcept { return v_.data(); }
    const SCM& operator[](size_t i) const noexcept { return v_[i]; }
    const SCM& at(size_t i) const { return v_.at(i); }
    const SCM& front() const noexcept { return v_.front(); }
    const SCM& back() const noexcept { return v_.back(); }
    std::vector<SCM>::const_iterator begin() const noexcept { return v_.begin(); }
    std::vector<SCM>::const_iterator end() const noexcept { return v_.end(); }

    void reserve(size_t n) { v_.reserve(n); }
    void clear() noexcept { v_.clear(); }
    void pop_back() noexcept { v_.pop_back(); }
    void shrink_to_fit() { v_.shrink_to_fit(); }
    void erase_at(size_t idx) { v_.erase(v_.begin() + static_cast<std::ptrdiff_t>(idx)); }
    template <typename Pred>
    void erase_if(Pred&& pred) {
        v_.erase(std::remove_if(v_.begin(), v_.end(), std::forward<Pred>(pred)), v_.end());
    }
    void shrink_to(size_t n) {
        assert(n <= v_.size());
        v_.resize(n);
    }

    // Barrier-enforced mutators (defined inline in gc_safety.hpp after Heap is complete)
    inline void set(Heap& heap, Obj* owner, size_t idx, SCM val) noexcept;
    inline void push_back(Heap& heap, Obj* owner, SCM val);
    inline void fill(Heap& heap, Obj* owner, SCM val) noexcept;
    inline void resize(Heap& heap, Obj* owner, size_t n, SCM fill = SCM_UNSPECIFIED);
    inline void assign(Heap& heap, Obj* owner, size_t n, SCM val);
    inline void assign_from(Heap& heap, Obj* owner, const SCM* src, size_t n);
    inline void move_from(Heap& heap, Obj* owner, std::vector<SCM>&& src);
    inline void swap_with_barrier(Heap& heap, Obj* owner_a, GcVec& other, Obj* owner_b) noexcept;

private:
    // GC-only raw access (strictly private; accessible ONLY to friend class Heap / gc.cpp)
    std::vector<SCM>& gc_raw_vec() noexcept { return v_; }
};

static_assert(sizeof(GcVec) == sizeof(std::vector<SCM>) && alignof(GcVec) == alignof(std::vector<SCM>));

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
    GcSlot car;
    GcSlot cdr;
    PairObj(SCM a, SCM d) noexcept : Obj(ObjTag::Pair), car(a), cdr(d) {}
};
static_assert(sizeof(PairObj) == 32);

struct SymbolObj : Obj {
    std::string name;
    uint64_t hash = 0;
    uint32_t def_epoch = 0;
    bool interned = true;
    GcSlot fref{SCM_BOOL_F};
    GcSlot pref{SCM_EOL};
    GcSlot keyword{SCM_BOOL_F};
    SymbolObj(std::string n, uint64_t h, bool intern = true)
        : Obj(ObjTag::Symbol), name(std::move(n)), hash(h), interned(intern) {}
};

struct KeywordObj : Obj {
    GcSlot symbol;
    explicit KeywordObj(SCM sym) noexcept : Obj(ObjTag::Keyword), symbol(sym) {}
};

struct StringBuf {
    std::string data;
    uint32_t gc_mark_epoch = 0;
    bool read_only = false;
    explicit StringBuf(std::string s, bool ro = false) : data(std::move(s)), read_only(ro) {}
};

struct StringObj : Obj {
    size_t start = 0;
    size_t len = 0;
private:
    friend class Heap;
    friend class PinnedStringView;
    const char* data_ptr = nullptr; // Adjacent to `len` (+8) for ARM64 JIT ldp(len, data_ptr)
    std::shared_ptr<StringBuf> buf;
public:
    bool read_only = false;

    explicit StringObj(std::string s, bool ro = false)
        : Obj(ObjTag::String),
          start(0),
          len(s.size()),
          data_ptr(nullptr),
          buf(std::make_shared<StringBuf>(std::move(s), ro)),
          read_only(ro) {
        data_ptr = buf->data.data();
    }

    StringObj(std::shared_ptr<StringBuf> b, size_t st, size_t l, bool ro = false)
        : Obj(ObjTag::String), start(st), len(l), data_ptr(nullptr),
          buf(std::move(b)), read_only(ro) {
        data_ptr = buf->data.data() + st;
    }

    // Compile-time GC-safe string accessors:
    //   - view(const NoGcScope&): requires an active DisallowGC/NoGcScope witness
    //   - equals / char_at / is_read_only / shares_buffer_with: pure leaf operations
    //   - PinnedStringView (gc_safety.hpp): pins StringBuf across allocating/GC scopes
    std::string_view view(const NoGcScope&) const noexcept {
        return std::string_view(data_ptr, len);
    }
    bool equals(const StringObj& o) const noexcept {
        return len == o.len && (len == 0 || std::memcmp(data_ptr, o.data_ptr, len) == 0);
    }
    char char_at(size_t i) const noexcept {
        return data_ptr[i];
    }
    bool is_read_only() const noexcept {
        return read_only || (buf && buf->read_only);
    }
    bool shares_buffer_with(const StringObj& o) const noexcept {
        return buf == o.buf;
    }
    std::string to_std_string() const {
        return std::string(data_ptr, len);
    }
    char* mutable_data(const NoGcScope&) noexcept {
        assert(!is_read_only());
        return buf->data.data() + start;
    }
    size_t gc_account_buf_bytes(uint32_t epoch) const noexcept {
        if (buf && buf->gc_mark_epoch != epoch) {
            buf->gc_mark_epoch = epoch;
            return buf->data.capacity();
        }
        return 0;
    }
    static uint32_t offset_of_data_ptr() noexcept {
        static const StringObj dummy("abc");
        return static_cast<uint32_t>(
            reinterpret_cast<const char*>(&dummy.data_ptr) - reinterpret_cast<const char*>(&dummy));
    }
    static uint32_t offset_of_len() noexcept {
        static const StringObj dummy("abc");
        return static_cast<uint32_t>(
            reinterpret_cast<const char*>(&dummy.len) - reinterpret_cast<const char*>(&dummy));
    }
};

struct VectorObj : Obj {
    GcVec elts;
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
    GcVec elts;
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
    GcSlot num;
    GcSlot den;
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
    CallWithBlockedAsyncs,
    CallWithUnblockedAsyncs,
    WithStackId,
};

enum class JitLeafGuard : uint8_t {
    None = 0,
    EqualGeneric = 1, // equal?-family (SMOB/GOOPS)
    SoftPortArg1 = 2, // write-char (optional port in arg1)
    SoftPortArg0 = 3, // newline (optional port in arg0)
    EqvGeneric   = 4, // eqv?-family
    AddGeneric   = 5, // 1+ (GOOPS + generic)
    SubGeneric   = 6, // 1- (GOOPS - generic)
    Display      = 7, // display (leaf value + non-soft port)
};

enum class BuiltinSyntax : uint32_t {
    None = 0,
    Quote,
    Quasiquote,
    Lambda,
    If,
    SetX,
    Define,
    Begin,
    Let,
    LetStar,
    Letrec,
    Cond,
    Case,
    Do,
    And,
    Or,
    Delay,
    At,
    AtAt,
    TheEnvironment,
    DefinedP,
    EvalCase,
};

enum class UpvalKind : uint8_t {
    Val = 0,     // immutable value
    Box = 1,     // BoxObj*
    CellCar = 2, // Reified env PairObj* (car)
    CellCdr = 3, // Reified env PairObj* (cdr)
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
    bool jit_leaf = false;         // Pure C++ leaf subr: never invokes Scheme callbacks or call/cc
    bool jit_leaf_mutates = false; // Leaf subr with observable mutation/IO (forces JIT side-effect mode)
    bool jit_leaf_no_gc = false;   // Leaf subr provably performs zero GC allocations (safe to keep guards/RTD across call)
    JitLeafGuard jit_leaf_guard = JitLeafGuard::None;
    GcSlot generic{SCM_BOOL_F};
    GcSlot props{SCM_EOL};
    GcSlot setter{SCM_BOOL_F};
    const char* source_file = nullptr;
    uint32_t source_line = 0;
    uint32_t source_col = 0;

    SubrObj(std::string n, int r, int o, bool rest, SubrFn f,
            SpecialSubr sp = SpecialSubr::None,
            std::source_location loc = std::source_location::current())
        : Obj(ObjTag::Subr), name(std::move(n)), req(r), opt(o), rst(rest), fn(std::move(f)), special(sp),
          source_file(loc.file_name()), source_line(loc.line()), source_col(loc.column()) {}
};

struct BoxObj : Obj {
    GcSlot val;
    explicit BoxObj(SCM v = SCM_UNDEFINED) noexcept : Obj(ObjTag::Box), val(v) {}
};
static_assert(sizeof(Obj) == 16 && sizeof(BoxObj) == 24);

enum class UpvalSrcKind : uint16_t {
    ParentUpval = 0,
    ParentLocal = 1,
    OuterEnv    = 2,
};

struct UpvalDesc {
    uint16_t idx = 0;
    UpvalSrcKind src = UpvalSrcKind::ParentUpval;
};
static_assert(sizeof(UpvalDesc) == sizeof(uint32_t));

struct BytecodeObj : Obj {
    uint16_t arity_req = 0;
    bool has_rest = false;
    bool has_loop = false;
    uint16_t max_locals = 0;
    uint16_t num_upvals = 0;
    uint32_t max_stack = 64;
    uint32_t call_only_arg_mask = 0; // bit i=1 => param i only invoked/forwarded as call-only continuation
    GcSlot eval_closure{SCM_BOOL_F};
    GcSlot cached_env{SCM_EOL};     // pre-consed (eval_closure) or EOL to avoid PairObj alloc per OP_MAKE_CLOSURE
    GcSlot source_formals{SCM_EOL};
    GcSlot source_body{SCM_EOL};
    std::vector<uint32_t> code;
    GcVec consts;
    GcVec globals;     // VariableObj* inline cache (or SCM_BOOL_F)
    GcVec global_syms; // SymbolObj*
    std::vector<uint32_t> global_epochs; // SymbolObj::def_epoch at time globals[i] was cached
    std::vector<uint8_t> compiled_fast_ids; // FastBuiltinId (0 = FB_NONE) compiled for globals[i]
    uint64_t globals_mod_epoch = 0;      // VM::module_epoch at time globals[] were cached
    uint64_t fast_sym_epoch = 0;         // VM::fast_sym_epoch when fast-ops were emitted (0 if none)
    bool has_shadowed_fast_op = false;   // True if a fast-op symbol was shadowed in this bc's module
    bool has_param_call = false;         // True if bc calls a lexical variable with OP_CHECK_MACRO
    bool all_locals_boxed = false;       // True if bc compiled with box_all_locals = true
    std::vector<UpvalDesc> upval_descs; // strongly-typed capture source + index
    GcVec upval_syms;  // SymbolObj* for procedure-environment reconstruction
    std::vector<UpvalKind> upval_kinds; // Val/Box/CellCar/CellCdr
    GcVec upval_known_bc;  // BytecodeObj* for immutable all-lambda letrec boxes, else SCM_BOOL_F
    void* jit_code = nullptr;     // Compiled native ARM64 ext_entry pointer (or nullptr)
    void* jit_code_int = nullptr; // Compiled native ARM64 fast_entry pointer (patchable nop -> int_entry)
    struct JitCluster* jit_cluster = nullptr; // Owning JitCluster (valid iff jit_cluster && valid)
    uint64_t jit_epoch = 0;       // Legacy/debug epoch stamp
    static constexpr uint32_t JIT_DECLINED = 0xFFFFFFFFu;
    uint32_t jit_calls = 0;       // Hotness counter (JIT_DECLINED = declined)
    bool is_jit_declined() const noexcept { return jit_calls == JIT_DECLINED; }
    void mark_jit_declined() noexcept { jit_calls = JIT_DECLINED; }
    uint16_t jit_bailouts = 0;    // Consecutive/total non-exception bailouts (deopt if >= 4)
    bool jit_can_bailout = true;  // True if jit_code_int may return JIT_BAILOUT without pending_exc
    bool jit_has_side_effect = false; // True if jit_code_int may perform observable side effects
    bool jit_may_gc = false;          // True if jit_code_int (or callees) may trigger GC
    bool jit_has_non_tail_call = false; // True if cluster performs non-tail JIT-to-JIT calls
    bool ever_in_jit = false;     // True if bc was ever installed in a JitCluster (O(1) jit_forget_bytecode filter)
    bool is_internal_helper = false; // True for internal VM control helpers (hidden from make-stack)
    bool is_stack_id_barrier = false; // True for start-stack helper (isolates make-stack frames)
    bool is_catch_helper = false; // True for catch/lazy-catch/with-throw-handler helper frame
    bool has_memo_macro = false;  // True if bytecode contains lazy OP_MACRO_EXPAND/DYNAMIC_BODY/SET_DYNAMIC
    bool is_child_closure = false; // True if compiled as an inner lambda (upvals live on ClosureObj, not env)
    bool dyn_body_dirty = false;  // True if OP_EXEC_DYNAMIC_BODY/OP_SET_DYNAMIC memoized (recompile promptly)
    GcSlot root_bc{SCM_BOOL_F};   // Top-level enclosing BytecodeObj* (propagates child memo_dirty!)
    uint64_t compiled_memo_epoch = 0; // VM::macro_memo_epoch when this bc was compiled
    uint32_t memo_dirty = 0;      // Set when THIS bc (or child) actually executed a macro/dynamic expansion
    uint32_t memo_calls = 0;      // Cooldown counter before recompiling large memo-macro functions
    BytecodeObj() : Obj(ObjTag::Bytecode) {}
};

// Single source of truth shared by Bytecode VM and ARM64 JIT for OP_CHECK_MACRO:
// returns true if this call site was already memoized in-place via a memoizing macro.
inline bool bc_check_macro_is_memoized(const BytecodeObj* bc, uint32_t cidx) noexcept {
    if (!bc || !bc->has_memo_macro || cidx >= bc->consts.size()) return false;
    SCM info_scm = bc->consts[cidx];
    if (!info_scm.is_heap() || info_scm.to_obj()->tag != ObjTag::Vector) return false;
    auto* iv = static_cast<const VectorObj*>(info_scm.to_obj());
    if (iv->elts.size() < 5) return false;
    SCM orig_expr = iv->elts[0];
    if (!orig_expr.is_heap() || orig_expr.to_obj()->tag != ObjTag::Pair) return false;
    return static_cast<const PairObj*>(orig_expr.to_obj())->car != iv->elts[4];
}

struct ClosureObj : Obj {
    static constexpr size_t INLINE_UPVAL_CAP = 8;
    static constexpr size_t COMPACT_UPVAL_CAP = 128;
    // Unified prefix layout for full ClosureObj and bump-allocated CompactClosure:
    //   +0:  Obj::gc_next      (for CompactClosure: current-epoch ARM64 int_entry or nullptr; bit 0 == 0)
    //   +8:  Obj::tag (u16), gc_mark (u8), flags (u8), extra (u32: arity_req | (nuv<<8) | (alloc_size<<16))
    //   +16: bytecode          (SCM::from_obj(BytecodeObj*))
    //   +24: inline_upvals_[0..nuv-1]
    GcSlot bytecode{SCM_BOOL_F}; // BytecodeObj*, SCM_BOOL_F = uncompiled

private:
    SCM inline_upvals_[INLINE_UPVAL_CAP];
    // === Full-ClosureObj-only cold fields (NEVER valid when is_compact()) ===
    GcSlot formals_{SCM_EOL};   // e.g. (a b . rest) or sym or ()
    GcSlot body_{SCM_EOL};      // list of body expressions (memoized executable form)
    GcSlot env_{SCM_EOL};       // lexical environment: ((vars . vals) ... . (eval-closure))
    GcSlot props_{SCM_EOL};
    GcSlot upvals_{SCM_BOOL_F};   // VectorObj of captured values/boxes when > INLINE_UPVAL_CAP, else SCM_BOOL_F
    GcSlot source_body_{SCM_UNDEFINED}; // clean readable body for procedure-source (no internal MacroObj)
    uint8_t inline_upval_cnt_ = 0;

public:
    ClosureObj(SCM f, SCM b, SCM e) noexcept
        : Obj(ObjTag::Closure), formals_(f), body_(b), env_(e) {}

    static inline constexpr uint16_t compact_size_for(uint8_t nuv) noexcept {
        return static_cast<uint16_t>(24u + 8u * nuv);
    }
    static inline constexpr uint8_t make_compact_flags(uint8_t arity_req, bool jit_fast) noexcept {
        return static_cast<uint8_t>(OBJ_FLAG_BUMP | OBJ_FLAG_COMPACT_CLOSURE |
                                    (jit_fast ? OBJ_FLAG_JIT_FAST : 0u) |
                                    (((arity_req <= 7u ? arity_req : 7u) & 7u) << 2));
    }
    static inline constexpr uint32_t make_compact_extra(uint8_t arity_req, uint8_t nuv) noexcept {
        return static_cast<uint32_t>(arity_req)
             | (static_cast<uint32_t>(nuv) << 8)
             | (static_cast<uint32_t>(compact_size_for(nuv)) << 16);
    }

    inline bool is_compact() const noexcept { return (flags & OBJ_FLAG_COMPACT_CLOSURE) != 0; }
    inline uint8_t compact_arity_req() const noexcept { assert(is_compact()); return static_cast<uint8_t>(extra & 0xFFu); }
    inline uint8_t compact_upval_cnt() const noexcept { assert(is_compact()); return static_cast<uint8_t>((extra >> 8) & 0xFFu); }
    inline uint16_t compact_alloc_size() const noexcept { assert(is_compact()); return static_cast<uint16_t>(extra >> 16); }
    inline void* compact_jit_entry() const noexcept {
        assert(is_compact());
        return reinterpret_cast<void*>(gc_next);
    }
    // Defined in gc_safety.hpp so setting a non-null JIT entry ALWAYS marks BumpBlock::has_jit_fast!
    inline void set_compact_jit_entry(Heap& heap, void* entry, uint8_t arity_req) noexcept;
    inline void clear_compact_jit_entry() noexcept {
        assert(is_compact());
        gc_next = nullptr;
        flags = static_cast<uint8_t>(flags & ~OBJ_FLAG_JIT_FAST);
    }

private:
    inline void set_compact_jit_entry_bits(void* entry, uint8_t arity_req) noexcept {
        assert(is_compact());
        gc_next = reinterpret_cast<Obj*>(entry);
        flags = static_cast<uint8_t>(make_compact_flags(arity_req, entry != nullptr) | (flags & OBJ_FLAG_REMEMBERED));
    }

public:

    inline uint8_t get_inline_upval_cnt() const noexcept {
        return is_compact() ? compact_upval_cnt() : inline_upval_cnt_;
    }
    inline const SCM* inline_upvals_ptr() const noexcept {
        return reinterpret_cast<const SCM*>(reinterpret_cast<const uint8_t*>(this) + 24u);
    }
    // Barrier-enforced inline upval setter (defined in gc_safety.hpp)
    inline void set_inline_upval(Heap& heap, size_t idx, SCM val) noexcept;

    // Compact-safe getters (always safe on both CompactClosure and full ClosureObj)
    inline SCM get_formals() const noexcept {
        return is_compact() ? as_obj<BytecodeObj>(bytecode)->source_formals : formals_;
    }
    inline SCM get_body() const noexcept {
        if (is_compact()) return as_obj<BytecodeObj>(bytecode)->source_body;
        return source_body_.is_undefined() ? body_ : source_body_;
    }
    inline SCM get_raw_body() const noexcept {
        return is_compact() ? SCM_EOL : body_.get();
    }
    inline SCM get_source_body() const noexcept {
        return is_compact() ? as_obj<BytecodeObj>(bytecode)->source_body.get() : source_body_.get();
    }
    inline SCM get_env() const noexcept {
        return is_compact() ? as_obj<BytecodeObj>(bytecode)->cached_env : env_;
    }
    inline SCM get_props() const noexcept {
        return is_compact() ? SCM_EOL : props_.get();
    }
    inline SCM get_upvals_vec() const noexcept {
        return is_compact() ? SCM_BOOL_F : upvals_;
    }

    // Full-ClosureObj-only accessors (compile-time distinct & Debug-asserted !is_compact())
    inline GcSlot& full_formals() noexcept { assert(!is_compact()); return formals_; }
    inline const GcSlot& full_formals() const noexcept { assert(!is_compact()); return formals_; }
    inline GcSlot& full_body() noexcept { assert(!is_compact()); return body_; }
    inline const GcSlot& full_body() const noexcept { assert(!is_compact()); return body_; }
    inline GcSlot& full_env() noexcept { assert(!is_compact()); return env_; }
    inline const GcSlot& full_env() const noexcept { assert(!is_compact()); return env_; }
    inline GcSlot& full_props() noexcept { assert(!is_compact()); return props_; }
    inline const GcSlot& full_props() const noexcept { assert(!is_compact()); return props_; }
    inline GcSlot& full_upvals() noexcept { assert(!is_compact()); return upvals_; }
    inline const GcSlot& full_upvals() const noexcept { assert(!is_compact()); return upvals_; }
    inline GcSlot& full_source_body() noexcept { assert(!is_compact()); return source_body_; }
    inline const GcSlot& full_source_body() const noexcept { assert(!is_compact()); return source_body_; }
    inline void set_full_inline_upval_cnt(uint8_t n) noexcept {
        assert(!is_compact() && n <= INLINE_UPVAL_CAP);
        inline_upval_cnt_ = n;
    }
    inline uint8_t full_inline_upval_cnt() const noexcept { assert(!is_compact()); return inline_upval_cnt_; }
};

enum class MacroKind : uint8_t {
    Syntax = 0,
    Macro = 1,
    MemoizingMacro = 2,
    BuiltinMacro = 3,
};

struct MacroObj : Obj {
    MacroKind kind;
    GcSlot transformer;
    GcSlot name{SCM_BOOL_F};

    MacroObj(MacroKind k, SCM t, SCM n = SCM_BOOL_F) noexcept
        : Obj(ObjTag::Macro), kind(k), transformer(t), name(n) {}

    uint32_t builtin_syntax_id() const noexcept { return extra; }
    void set_builtin_syntax_id(uint32_t id) noexcept { extra = id; }
};

struct VariableObj : Obj {
    GcSlot value;
    explicit VariableObj(SCM v = SCM_UNDEFINED) noexcept
        : Obj(ObjTag::Variable), value(v) {}
};
static_assert(sizeof(Obj) == 16 && sizeof(VariableObj) == 24);

enum class PortKind : uint8_t {
    File = 0,
    String = 1,
    Soft = 2,
};

// Lightweight inline-append byte buffer for StringPort (avoids libc++ DYLD-STUB on every display!)
struct FastStrBuf {
    char* data_ = nullptr;
    size_t len_ = 0;
    size_t cap_ = 0;

    FastStrBuf() = default;
    ~FastStrBuf() { std::free(data_); }
    FastStrBuf(const FastStrBuf&) = delete;
    FastStrBuf& operator=(const FastStrBuf&) = delete;

    inline char* data() noexcept { return data_; }
    inline const char* data() const noexcept { return data_; }
    inline size_t size() const noexcept { return len_; }
    inline size_t capacity() const noexcept { return cap_; }
    inline bool empty() const noexcept { return len_ == 0; }
    inline char& operator[](size_t i) noexcept { return data_[i]; }
    inline char operator[](size_t i) const noexcept { return data_[i]; }
    inline std::string_view view() const noexcept { return std::string_view(data_ ? data_ : "", len_); }
    inline std::string to_string() const { return std::string(data_ ? data_ : "", len_); }

    __attribute__((noinline)) void grow(size_t need) {
        size_t nc = cap_ ? cap_ * 2 : 256;
        while (nc < need) nc *= 2;
        char* p = static_cast<char*>(std::realloc(data_, nc));
        if (!p) throw std::bad_alloc();
        data_ = p;
        cap_ = nc;
    }
    inline void push_back(char c) {
        if (len_ == cap_) [[unlikely]] grow(len_ + 1);
        data_[len_++] = c;
    }
    __attribute__((always_inline)) inline void append(const char* s, size_t n) {
        if (n == 0) return;
        if (len_ + n > cap_) [[unlikely]] grow(len_ + n);
        char* dst = data_ + len_;
        if (n <= 16) {
            if (n >= 8) {
                uint64_t a, b;
                std::memcpy(&a, s, 8);
                std::memcpy(&b, s + n - 8, 8);
                std::memcpy(dst, &a, 8);
                std::memcpy(dst + n - 8, &b, 8);
            } else if (n >= 4) {
                uint32_t a, b;
                std::memcpy(&a, s, 4);
                std::memcpy(&b, s + n - 4, 4);
                std::memcpy(dst, &a, 4);
                std::memcpy(dst + n - 4, &b, 4);
            } else if (n == 1) {
                dst[0] = s[0];
            } else {
                dst[0] = s[0];
                dst[1] = s[1];
                if (n == 3) dst[2] = s[2];
            }
        } else {
            std::memcpy(dst, s, n);
        }
        len_ += n;
    }
    inline void append(std::string_view sv) { append(sv.data(), sv.size()); }
    inline void resize(size_t n, char fill = '\0') {
        if (n > cap_) grow(n);
        if (n > len_) std::memset(data_ + len_, static_cast<unsigned char>(fill), n - len_);
        len_ = n;
    }
    inline void assign(std::string_view sv) {
        len_ = 0;
        append(sv.data(), sv.size());
    }
};

struct PortObj : Obj {
    PortKind kind = PortKind::File;
    bool is_input = false;
    bool is_output = false;
    bool closed = false;
    bool closing = false;
    bool finalized = false;
    bool owns_fd = true;
    int fd = -1;
    pid_t pipe_pid = -1;
    std::string filename;
    GcSlot filename_scm{SCM_BOOL_F};
    std::string mode_str;
    long line = 0;
    long column = 0;
    int revealed = 0;
    // String port buffer
    FastStrBuf str_buf;
    size_t str_pos = 0;
    // Soft port vector #(write-char write-string flush read-char close)
    GcSlot soft_vec{SCM_BOOL_F};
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
    void finalize_gc() noexcept;
    ~PortObj();

    // Single-source write-buffer capacity (shared by ports.cpp).
    size_t effective_write_buf_cap() const noexcept {
        return (write_buf_size > 0) ? write_buf_size : 4096u;
    }
};

struct FluidObj : Obj {
    size_t id = 0;
    GcSlot default_val{SCM_BOOL_F};
    explicit FluidObj(size_t i, SCM def = SCM_BOOL_F) noexcept
        : Obj(ObjTag::Fluid), id(i), default_val(def) {}
};

struct DynamicStateObj : Obj {
    GcVec values;
    DynamicStateObj() : Obj(ObjTag::DynamicState) {}
};

enum class HashMode : uint8_t {
    Equal = 0,
    Eq    = 1,
    Eqv   = 2,
};

struct HashTableObj : Obj {
    GcVec buckets; // each bucket is an alist ((k . v) ...)
    size_t count = 0;
    WeakKind weak = WeakKind::None;
    bool is_module_obarray = false;
    uint64_t structural_epoch = 0;

    inline void record_insert() noexcept {
        ++count;
        ++structural_epoch;
    }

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
constexpr uint32_t CLASSF_OP_METACLASS    = 1u << 9;
constexpr uint32_t CLASSF_GOOPS_OR_VALID  = CLASSF_GOOPS | CLASSF_GOOPS_VALID;
constexpr uint32_t CLASSF_INHERIT         = ~(CLASSF_PURE_GENERIC | CLASSF_SIMPLE_METHOD | CLASSF_ACCESSOR_METHOD | CLASSF_GOOPS_VALID);

struct StructObj;

struct InlineStructSlots {
    static constexpr size_t INLINE_CAP = 8;
private:
    uint32_t count_ = 0;
    uint32_t overflow_cap_ = 0;
    uint64_t* overflow_ = nullptr; // non-null ONLY when count_ > INLINE_CAP
    uint64_t inline_[INLINE_CAP]{};
    friend class Heap;
    friend struct StructObj;

public:
    InlineStructSlots() = default;
    ~InlineStructSlots() { delete[] overflow_; }
    InlineStructSlots(const InlineStructSlots&) = delete;
    InlineStructSlots& operator=(const InlineStructSlots&) = delete;

    size_t size() const noexcept { return count_; }
    size_t capacity() const noexcept { return overflow_ ? overflow_cap_ : INLINE_CAP; }
    size_t overflow_bytes() const noexcept { return overflow_ ? overflow_cap_ * sizeof(uint64_t) : 0; }
    bool empty() const noexcept { return count_ == 0; }
    static uint32_t offset_of_count() noexcept { return static_cast<uint32_t>(offsetof(InlineStructSlots, count_)); }
    static uint32_t offset_of_overflow_cap() noexcept { return static_cast<uint32_t>(offsetof(InlineStructSlots, overflow_cap_)); }
    static uint32_t offset_of_overflow() noexcept { return static_cast<uint32_t>(offsetof(InlineStructSlots, overflow_)); }
    static uint32_t offset_of_inline() noexcept { return static_cast<uint32_t>(offsetof(InlineStructSlots, inline_)); }
    const uint64_t* data() const noexcept { return overflow_ ? overflow_ : inline_; }
    const uint64_t* begin() const noexcept { return data(); }
    const uint64_t* end() const noexcept { return data() + count_; }
    const uint64_t& operator[](size_t i) const noexcept { return data()[i]; }

    // Unboxed uint64_t slot write (ONLY for 'u' unboxed / tail-len raw integer slots; NEVER SCM!)
    inline void set_u64(size_t i, uint64_t raw_unboxed) noexcept {
        raw_data()[i] = raw_unboxed;
    }
    // Barrier-enforced SCM slot write (defined in gc_safety.hpp after Heap is complete)
    inline void set_scm(Heap& heap, StructObj* owner, size_t i, SCM val) noexcept;
    inline void swap_with_barrier(Heap& heap, StructObj* owner_a, InlineStructSlots& other, StructObj* owner_b) noexcept;

    void assign_zero(size_t n) {
        if (n > INLINE_CAP) {
            if (n > overflow_cap_) {
                uint64_t* nb = new uint64_t[n];
                delete[] overflow_;
                overflow_ = nb;
                overflow_cap_ = static_cast<uint32_t>(n);
            }
            for (size_t i = 0; i < n; ++i) overflow_[i] = 0;
        } else {
            if (overflow_) {
                delete[] overflow_;
                overflow_ = nullptr;
                overflow_cap_ = 0;
            }
            for (size_t i = 0; i < n; ++i) inline_[i] = 0;
        }
        count_ = static_cast<uint32_t>(n);
    }

private:
    friend class Heap;
    friend struct StructObj;
    uint64_t* raw_data() noexcept { return overflow_ ? overflow_ : inline_; }
    void swap_raw(InlineStructSlots& o) noexcept {
        std::swap(count_, o.count_);
        std::swap(overflow_cap_, o.overflow_cap_);
        std::swap(overflow_, o.overflow_);
        for (size_t i = 0; i < INLINE_CAP; ++i) std::swap(inline_[i], o.inline_[i]);
    }
};

struct StructObj : Obj {
    // === Compact prefix (shared identically with bump-allocated CompactStruct!) ===
    GcSlot vtable{SCM_BOOL_F};     // +16
    uint16_t reserved_pad_ = 0;    // +24..+25 (keeps slots aligned at +32)
    bool has_tail = false;         // +26
    bool is_entity = false;        // +27
    bool is_operator = false;      // +28
    bool vt_layout_cached = false; // +29 (used only when THIS StructObj is a vtable)
    bool vt_all_p_ref = false;     // +30
    bool vt_all_pw_set = false;    // +31
    InlineStructSlots slots;       // +32: count_(+32), overflow_cap_(+36), overflow_(+40), inline_[8](+48..+112)
    // CompactStruct (flags & OBJ_FLAG_BUMP) occupies ONLY (48 + count_*8) bytes!

private:
    // === Full-StructObj-only cold fields (NEVER valid when is_compact()) ===
    uint16_t vt_nfields_ = 0;
    bool vt_has_tail_ = false;
    size_t tail_len_ = 0;          // length of tail array if layout has tail
    size_t tail_start_ = 0;        // index of tail length word (if any)
    GcSlot entity_proc_{SCM_BOOL_F};
    GcSlot entity_setter_{SCM_BOOL_F};
    uint32_t vtable_flags_ = 0;
    uint32_t visit_stamp_ = 0;
    uint64_t data_id_ = 0;         // identity of the underlying slot block (swapped by %modify-instance)
    // Monomorphic inline cache for GOOPS generic functions (auto-invalidates when entity_proc changes)
    GcSlot gf_cache_tag_{SCM_BOOL_F};
    GcSlot gf_cache_cls0_{SCM_BOOL_F};
    GcSlot gf_cache_cls1_{SCM_UNDEFINED};
    GcSlot gf_cache_clo_{SCM_BOOL_F};

public:
    StructObj() : Obj(ObjTag::Struct) {}
    bool is_compact() const noexcept { return (flags & OBJ_FLAG_BUMP) != 0; }
    static constexpr size_t COMPACT_HDR_SIZE = 48;
    static constexpr size_t compact_size_for(size_t nfields) noexcept {
        return COMPACT_HDR_SIZE + nfields * sizeof(uint64_t);
    }
    size_t compact_alloc_size() const noexcept {
        return compact_size_for(slots.count_);
    }

    // Compact-safe getters (always safe on both CompactStruct and full StructObj)
    inline uint16_t get_vt_nfields() const noexcept { return is_compact() ? 0u : vt_nfields_; }
    inline bool get_vt_has_tail() const noexcept { return is_compact() ? false : vt_has_tail_; }
    inline size_t get_tail_len() const noexcept { return is_compact() ? 0u : tail_len_; }
    inline size_t get_tail_start() const noexcept { return is_compact() ? 0u : tail_start_; }
    inline SCM get_entity_proc() const noexcept { return is_compact() ? SCM_BOOL_F : entity_proc_.get(); }
    inline SCM get_entity_setter() const noexcept { return is_compact() ? SCM_BOOL_F : entity_setter_.get(); }
    inline uint32_t get_vtable_flags() const noexcept { return is_compact() ? 0u : vtable_flags_; }
    inline uint32_t get_visit_stamp() const noexcept { return is_compact() ? 0u : visit_stamp_; }
    inline uint64_t get_data_id() const noexcept { return is_compact() ? 0u : data_id_; }

    // Full-StructObj-only accessors (compile-time distinct & Debug-asserted !is_compact())
    inline uint16_t& full_vt_nfields() noexcept { assert(!is_compact()); return vt_nfields_; }
    inline uint16_t full_vt_nfields() const noexcept { assert(!is_compact()); return vt_nfields_; }
    inline bool& full_vt_has_tail() noexcept { assert(!is_compact()); return vt_has_tail_; }
    inline bool full_vt_has_tail() const noexcept { assert(!is_compact()); return vt_has_tail_; }
    inline size_t& full_tail_len() noexcept { assert(!is_compact()); return tail_len_; }
    inline size_t full_tail_len() const noexcept { assert(!is_compact()); return tail_len_; }
    inline size_t& full_tail_start() noexcept { assert(!is_compact()); return tail_start_; }
    inline size_t full_tail_start() const noexcept { assert(!is_compact()); return tail_start_; }
    inline GcSlot& full_entity_proc() noexcept { assert(!is_compact()); return entity_proc_; }
    inline const GcSlot& full_entity_proc() const noexcept { assert(!is_compact()); return entity_proc_; }
    inline GcSlot& full_entity_setter() noexcept { assert(!is_compact()); return entity_setter_; }
    inline const GcSlot& full_entity_setter() const noexcept { assert(!is_compact()); return entity_setter_; }
    inline uint32_t& full_vtable_flags() noexcept { assert(!is_compact()); return vtable_flags_; }
    inline uint32_t full_vtable_flags() const noexcept { assert(!is_compact()); return vtable_flags_; }
    inline uint32_t& full_visit_stamp() noexcept { assert(!is_compact()); return visit_stamp_; }
    inline uint32_t full_visit_stamp() const noexcept { assert(!is_compact()); return visit_stamp_; }
    inline uint64_t& full_data_id() noexcept { assert(!is_compact()); return data_id_; }
    inline uint64_t full_data_id() const noexcept { assert(!is_compact()); return data_id_; }
    inline GcSlot& full_gf_cache_tag() noexcept { assert(!is_compact()); return gf_cache_tag_; }
    inline const GcSlot& full_gf_cache_tag() const noexcept { assert(!is_compact()); return gf_cache_tag_; }
    inline GcSlot& full_gf_cache_cls0() noexcept { assert(!is_compact()); return gf_cache_cls0_; }
    inline const GcSlot& full_gf_cache_cls0() const noexcept { assert(!is_compact()); return gf_cache_cls0_; }
    inline GcSlot& full_gf_cache_cls1() noexcept { assert(!is_compact()); return gf_cache_cls1_; }
    inline const GcSlot& full_gf_cache_cls1() const noexcept { assert(!is_compact()); return gf_cache_cls1_; }
    inline GcSlot& full_gf_cache_clo() noexcept { assert(!is_compact()); return gf_cache_clo_; }
    inline const GcSlot& full_gf_cache_clo() const noexcept { assert(!is_compact()); return gf_cache_clo_; }

    // Strong-type checked view for full-only StructObj fields: structurally prevents OOB writes on CompactStruct!
    struct FullView {
        StructObj* ptr = nullptr;
        explicit operator bool() const noexcept { return ptr != nullptr; }
        StructObj* raw() const noexcept { return ptr; }
        GcSlot& entity_proc() const noexcept { return ptr->full_entity_proc(); }
        GcSlot& entity_setter() const noexcept { return ptr->full_entity_setter(); }
        uint32_t& vtable_flags() const noexcept { return ptr->full_vtable_flags(); }
        uint32_t& visit_stamp() const noexcept { return ptr->full_visit_stamp(); }
        uint64_t& data_id() const noexcept { return ptr->full_data_id(); }
        GcSlot& gf_cache_tag() const noexcept { return ptr->full_gf_cache_tag(); }
        GcSlot& gf_cache_cls0() const noexcept { return ptr->full_gf_cache_cls0(); }
        GcSlot& gf_cache_cls1() const noexcept { return ptr->full_gf_cache_cls1(); }
        GcSlot& gf_cache_clo() const noexcept { return ptr->full_gf_cache_clo(); }
    };
    inline FullView as_full() noexcept { return is_compact() ? FullView{nullptr} : FullView{this}; }
};

// Single-source-of-truth struct slot layout decoder (shared by struct_ref, struct_set,
// struct_equal, GOOPS validate_goops_scm_slot, and GC for_each_ref — bounds-checked against
// live vtable layout length so mutating a vtable layout can never cause OOB reads).
struct StructSlotDesc {
    char type = 'p';
    char prot = 'r';
    bool is_tail_len = false;
    bool is_tail_elem = false;
};

inline std::optional<StructSlotDesc> decode_struct_slot(
    const StructObj* st, std::string_view desc, size_t idx) noexcept {
    if (!st || idx >= st->slots.size()) return std::nullopt;
    const size_t layout_len = desc.size();
    const size_t tstart = st->get_tail_start();
    const size_t n_base = st->has_tail ? tstart : (layout_len / 2);
    if (idx < n_base) {
        if (idx * 2 + 1 >= layout_len) return std::nullopt;
        return StructSlotDesc{desc[idx * 2], desc[idx * 2 + 1], false, false};
    }
    if (st->has_tail && idx == tstart) {
        if (layout_len < 2) return std::nullopt;
        return StructSlotDesc{'u', desc[layout_len - 1], true, false};
    }
    if (st->has_tail) {
        if (layout_len < 2) return std::nullopt;
        return StructSlotDesc{desc[layout_len - 2], desc[layout_len - 1], false, true};
    }
    return std::nullopt;
}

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

// Typed DynWindObj::extra state bits (avoid overloading missing catch_helper frame as outer activation)
constexpr uint32_t DW_FLAG_PREUNWIND = 1U << 0; // Active ThrowHandler / LazyCatch / pre-unwind handler
constexpr uint32_t DW_FLAG_UNWINDING = 1U << 1; // Regular Catch currently unwinding via catch_unwind_helper

struct DynWindObj : Obj {
    DynWindKind kind;
    GcSlot a{SCM_BOOL_F}; // before / fluid / dynstate / key
    GcSlot b{SCM_BOOL_F}; // after  / saved_val / saved_state / handler
    GcSlot c{SCM_BOOL_F}; // pre_unwind_handler / old_val / new_epoch
    GcSlot d{SCM_BOOL_F}; // extra (for StackId: old_epoch)
    GcSlot parent{SCM_EOL};
    uint64_t id = 0;

    DynWindObj(DynWindKind k, SCM a_, SCM b_, SCM c_, SCM d_, SCM par, uint64_t id_) noexcept
        : Obj(ObjTag::DynWind), kind(k), a(a_), b(b_), c(c_), d(d_), parent(par), id(id_) {}

    bool is_preunwind() const noexcept { return (extra & DW_FLAG_PREUNWIND) != 0; }
    void set_preunwind(bool on) noexcept {
        if (on) extra |= DW_FLAG_PREUNWIND;
        else extra &= ~DW_FLAG_PREUNWIND;
    }
    bool is_unwinding() const noexcept { return (extra & DW_FLAG_UNWINDING) != 0; }
    void set_unwinding(bool on) noexcept {
        if (on) extra |= DW_FLAG_UNWINDING;
        else extra &= ~DW_FLAG_UNWINDING;
    }
    uint32_t flag_reset_mask() const noexcept {
        return b.is_fixnum() ? static_cast<uint32_t>(b.to_fixnum()) : DW_FLAG_PREUNWIND;
    }
    void set_flag_mask(uint32_t mask, bool on) noexcept {
        if (on) extra |= mask;
        else extra &= ~mask;
    }
};

// Strongly-typed continuation resume action (eliminates magic INT32_MIN sentinel on pending_jf_delta).
struct ResumeAction {
    enum class Kind : uint8_t {
        PushValue = 0,
        JumpIfFalse = 1,
        SafepointNoValue = 2,
        PushBool = 3,
    };
    Kind kind = Kind::PushValue;
    int16_t jf_delta = 0;

    static constexpr ResumeAction push_value() noexcept { return {Kind::PushValue, 0}; }
    static constexpr ResumeAction jump_if_false(int16_t d) noexcept { return {Kind::JumpIfFalse, d}; }
    static constexpr ResumeAction safepoint_no_value() noexcept { return {Kind::SafepointNoValue, 0}; }
    static constexpr ResumeAction push_bool() noexcept { return {Kind::PushBool, 0}; }
};

struct VmFrameSnap {
    SCM closure = SCM_BOOL_F;
    SCM bytecode = SCM_BOOL_F;
    uint32_t pc_off = 0;
    uint32_t base_off = 0;
    uint32_t ret_slot = 0;
    ResumeAction resume_action = ResumeAction::push_value();
};

struct ContinuationObj : Obj {
    static constexpr size_t INLINE_STACK_CAP = 8;
    static constexpr size_t INLINE_FRAME_CAP = 4;

    GcSlot dynwind_chain; // saved DynWindObj chain
    GcSlot stack_id{SCM_BOOL_T}; // saved start-stack id at capture time
    GcSlot outer_k{SCM_BOOL_F};  // enclosing ContinuationObj segment across VM activations
    GcSlot outer_val{SCM_UNDEFINED}; // fixed return value for outer_k (when captured in dynamic-wind unwind/rewind)
    GcSlot outer_post_dw{SCM_BOOL_F}; // DynWindObj to push once a before-thunk continuation returns to outer_k
    GcSlot owner_thread{SCM_BOOL_F}; // thread that created this continuation
    int vm_depth = -1;

private:
    uint16_t inline_stack_len_ = 0;
    uint16_t inline_frame_len_ = 0;
    SCM inline_stack_[INLINE_STACK_CAP];
    VmFrameSnap inline_frames_[INLINE_FRAME_CAP];
    std::vector<SCM> vm_stack_snap_;
    std::vector<VmFrameSnap> vm_frames_snap_;

public:
    explicit ContinuationObj(SCM dw) noexcept
        : Obj(ObjTag::Continuation), dynwind_chain(dw) {}

    size_t snap_stack_size() const noexcept {
        return vm_stack_snap_.empty() ? inline_stack_len_ : vm_stack_snap_.size();
    }
    const SCM* snap_stack_data() const noexcept {
        return vm_stack_snap_.empty() ? inline_stack_ : vm_stack_snap_.data();
    }
    size_t snap_frames_size() const noexcept {
        return vm_frames_snap_.empty() ? inline_frame_len_ : vm_frames_snap_.size();
    }
    const VmFrameSnap* snap_frames_data() const noexcept {
        return vm_frames_snap_.empty() ? inline_frames_ : vm_frames_snap_.data();
    }
    void reserve_frames_snap(size_t n) {
        if (n > INLINE_FRAME_CAP) vm_frames_snap_.reserve(n);
    }
    size_t snap_capacity_bytes() const noexcept {
        return vm_stack_snap_.capacity() * sizeof(SCM) +
               vm_frames_snap_.capacity() * sizeof(VmFrameSnap);
    }
    // Barrier-enforced snapshot mutators (defined in gc_safety.hpp after Heap is complete)
    inline void set_stack_snap(Heap& heap, const SCM* src, size_t n);
    inline void push_frame_snap(Heap& heap, const VmFrameSnap& f);
};

struct PromiseObj : Obj {
    bool forced = false;
    GcSlot expr_or_val;
    GcSlot env;
    PromiseObj(SCM e, SCM en) noexcept
        : Obj(ObjTag::Promise), forced(false), expr_or_val(e), env(en) {}
};

struct ValuesObj : Obj {
    GcSlot values; // proper list of values
    explicit ValuesObj(SCM v) noexcept : Obj(ObjTag::Values), values(v) {}
};

struct HookObj : Obj {
    int arity = 0;
    GcSlot procs{SCM_EOL};
    explicit HookObj(int a = 0) noexcept : Obj(ObjTag::Hook), arity(a) {}
};

struct GuardianObj : Obj {
    GcVec live;
    bool greedy = false;
    bool destroyed = false;
    explicit GuardianObj(bool g = false) noexcept : Obj(ObjTag::Guardian), greedy(g) {}

    const std::deque<SCM>& zombies() const noexcept { return zombies_; }
    bool has_zombies() const noexcept { return !zombies_.empty(); }
    SCM pop_zombie() noexcept {
        if (zombies_.empty()) return SCM_BOOL_F;
        auto z = zombies_.front();
        zombies_.pop_front();
        return z;
    }
    void clear_zombies() noexcept { zombies_.clear(); }
private:
    friend class Heap;
    void push_zombie(SCM v) { zombies_.push_back(v); }
    std::deque<SCM> zombies_;
};

struct ArbiterObj : Obj {
    GcSlot name;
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
    bool empty_pattern = false;
    std::string pattern;
    int rx_flags = 0;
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
    GcSlot base_vec; // VectorObj, StringObj, BitVectorObj, UniformVectorObj
    int64_t base_offset = 0;
    std::vector<ArrayDim> dims;
    bool contiguous = true;
    bool enclosed = false;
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
    GcSlot getter;
    GcSlot setter;
    ProcWithSetterObj(SCM g, SCM s) noexcept
        : Obj(ObjTag::ProcWithSetter), getter(g), setter(s) {}
};

struct EvalClosureObj : Obj {
    GcSlot module;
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
    bool fin_queued = false;
    bool finalized = false;
    bool children_swept = false;
    SmobObj(size_t st) noexcept : Obj(ObjTag::Smob), smob_type(st) {}
};

struct FrameObj : Obj {
    GcSlot proc{SCM_BOOL_F};
    GcSlot args{SCM_EOL};
    GcSlot source{SCM_BOOL_F};
    GcSlot next{SCM_BOOL_F};
    GcSlot prev{SCM_BOOL_F};
    GcSlot live_env{SCM_BOOL_F};
    bool is_proc = false;
    bool is_real = true;
    FrameObj() : Obj(ObjTag::Frame) {}
};

struct StackObj : Obj {
    GcSlot id{SCM_BOOL_F};
    GcVec frames; // vector of FrameObj
    StackObj() : Obj(ObjTag::Stack) {}
};

enum class EnvKind : uint8_t { Leaf = 0, Eval = 1, Import = 2, Export = 3 };

struct ObserverObj : Obj {
    GcSlot env{SCM_BOOL_F};
    GcSlot proc{SCM_BOOL_F};
    bool weak = false;
    bool active = true;
    ObserverObj(SCM e, SCM p, bool w) noexcept
        : Obj(ObjTag::Observer), env(e), proc(p), weak(w) {}
};

struct EnvironmentObj : Obj {
    EnvKind env_kind = EnvKind::Leaf;
    GcSlot table{SCM_BOOL_F};
    GcSlot local{SCM_BOOL_F};
    GcSlot imported{SCM_BOOL_F};
    GcSlot child_obs_1{SCM_BOOL_F};
    GcSlot child_obs_2{SCM_BOOL_F};
    GcVec strong_observers;
    GcVec weak_observers;
    explicit EnvironmentObj(EnvKind k = EnvKind::Leaf) : Obj(ObjTag::Environment), env_kind(k) {}
};

struct MutexObj : Obj {
    bool locked = false;
    int level = 0;
    bool recursive = false;
    bool allow_external_unlock = false;
    GcSlot owner{SCM_BOOL_F};
    MutexObj(bool rec = false, bool ext = false)
        : Obj(ObjTag::Mutex), recursive(rec), allow_external_unlock(ext) {}
};

struct CondVarObj : Obj {
    uint64_t signal_epoch = 0;
    CondVarObj() : Obj(ObjTag::CondVar) {}
};

struct ThreadObj : Obj {
    bool exited = false;
    GcSlot result{SCM_UNSPECIFIED};
    ThreadObj() : Obj(ObjTag::Thread) {}
};

struct DynamicLibObj : Obj {
    void* handle = nullptr;
    std::string filename;
    DynamicLibObj(void* h, std::string fn) : Obj(ObjTag::DynamicLib), handle(h), filename(std::move(fn)) {}
};

struct AsyncObj : Obj {
    GcSlot thunk;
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
    if (!is_struct(cls)) return 0u;
    return as_obj<StructObj>(cls)->get_vtable_flags();
}
inline uint32_t obj_class_flags(SCM obj) noexcept {
    if (!is_struct(obj)) return 0u;
    SCM vt = as_obj<StructObj>(obj)->vtable;
    if (!is_struct(vt)) return 0u;
    return as_obj<StructObj>(vt)->get_vtable_flags();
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
// set_car / set_cdr with fast generational write barrier are defined in vm.hpp.

struct GcRootSpan {
    const SCM* data = nullptr;
    size_t count = 0;
    GcRootSpan* prev = nullptr;
    GcRootSpan* next = nullptr;
    Heap* owner_heap = nullptr;
};

void gc_register_exc_root(GcRootSpan* sp, Heap* preferred_heap = nullptr) noexcept;
void gc_unlink_exc_root(GcRootSpan* sp) noexcept;

// C++ exception used for Scheme throw & error propagation (auto GC-rooted via GcRootSpan!)
struct SchemeThrow {
    SCM key = SCM_BOOL_F;
    SCM args = SCM_EOL;
private:
    GcRootSpan root_span_{};
    void link_roots(Heap* preferred_heap = nullptr) noexcept {
        assert(&args == &key + 1);
        root_span_.data = &key;
        root_span_.count = 2;
        root_span_.prev = nullptr;
        root_span_.next = nullptr;
        root_span_.owner_heap = nullptr;
        gc_register_exc_root(&root_span_, preferred_heap);
    }
    void relink_if_needed(Heap* target_heap) noexcept {
        if (root_span_.owner_heap != target_heap || root_span_.owner_heap == nullptr) {
            gc_unlink_exc_root(&root_span_);
            link_roots(target_heap);
        }
    }
public:
    SchemeThrow(SCM k, SCM a) noexcept : key(k), args(a) { link_roots(); }
    SchemeThrow(const SchemeThrow& o) noexcept : key(o.key), args(o.args) { link_roots(o.root_span_.owner_heap); }
    SchemeThrow(SchemeThrow&& o) noexcept : key(o.key), args(o.args) { link_roots(o.root_span_.owner_heap); }
    SchemeThrow& operator=(const SchemeThrow& o) noexcept {
        key = o.key;
        args = o.args;
        relink_if_needed(o.root_span_.owner_heap);
        return *this;
    }
    SchemeThrow& operator=(SchemeThrow&& o) noexcept {
        key = o.key;
        args = o.args;
        relink_if_needed(o.root_span_.owner_heap);
        return *this;
    }
    ~SchemeThrow() noexcept { gc_unlink_exc_root(&root_span_); }
};

// C++ exception used when a continuation escapes across a nested C++ trampoline (auto GC-rooted!)
struct ContinuationEscape {
    SCM target_dw = SCM_EOL;
    SCM return_val = SCM_UNSPECIFIED;
    SCM target_k_obj = SCM_BOOL_F;
    int target_vm_depth = -1;
private:
    GcRootSpan root_span_{};
    void link_roots(Heap* preferred_heap = nullptr) noexcept {
        assert(&return_val == &target_dw + 1 && &target_k_obj == &target_dw + 2);
        root_span_.data = &target_dw;
        root_span_.count = 3;
        root_span_.prev = nullptr;
        root_span_.next = nullptr;
        root_span_.owner_heap = nullptr;
        gc_register_exc_root(&root_span_, preferred_heap);
    }
    void relink_if_needed(Heap* target_heap) noexcept {
        if (root_span_.owner_heap != target_heap || root_span_.owner_heap == nullptr) {
            gc_unlink_exc_root(&root_span_);
            link_roots(target_heap);
        }
    }
public:
    ContinuationEscape() noexcept { link_roots(); }
    ContinuationEscape(const ContinuationEscape& o) noexcept
        : target_dw(o.target_dw), return_val(o.return_val),
          target_k_obj(o.target_k_obj), target_vm_depth(o.target_vm_depth) { link_roots(o.root_span_.owner_heap); }
    ContinuationEscape(ContinuationEscape&& o) noexcept
        : target_dw(o.target_dw), return_val(o.return_val),
          target_k_obj(o.target_k_obj), target_vm_depth(o.target_vm_depth) { link_roots(o.root_span_.owner_heap); }
    ContinuationEscape& operator=(const ContinuationEscape& o) noexcept {
        target_dw = o.target_dw;
        return_val = o.return_val;
        target_k_obj = o.target_k_obj;
        target_vm_depth = o.target_vm_depth;
        relink_if_needed(o.root_span_.owner_heap);
        return *this;
    }
    ContinuationEscape& operator=(ContinuationEscape&& o) noexcept {
        target_dw = o.target_dw;
        return_val = o.return_val;
        target_k_obj = o.target_k_obj;
        target_vm_depth = o.target_vm_depth;
        relink_if_needed(o.root_span_.owner_heap);
        return *this;
    }
    ~ContinuationEscape() noexcept { gc_unlink_exc_root(&root_span_); }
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
