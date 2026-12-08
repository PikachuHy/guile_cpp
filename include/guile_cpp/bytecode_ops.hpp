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

namespace guile {

// ============================================================================
// Bytecode Instruction Encoding (100% Fixed-Width 32-bit Single-Word ISA)
//   bits  0..7 : opcode (uint8_t)
//   bits  8..15: arg A  (uint8_t)
//   bits 16..31: arg B  (uint16_t / int16_t)
//   bits  8..31: arg U24 / S24
// ============================================================================

enum Op : uint8_t {
#define DEF_OP(NAME, OPERAND, POP, PUSH, GUARD, EFF, FLOW, JIT) OP_##NAME,
#include "guile_cpp/bytecode_ops.def"
#undef DEF_OP
    OP_NUM_OPS
};

static inline uint32_t enc0(Op op) noexcept { return static_cast<uint32_t>(op); }
static inline uint32_t enc_u24(Op op, uint32_t u) noexcept { return static_cast<uint32_t>(op) | (u << 8); }
static inline uint32_t enc_s24(Op op, int32_t s) noexcept {
    return static_cast<uint32_t>(op) | (static_cast<uint32_t>(s) << 8);
}
static inline uint32_t enc_s16(Op op, int16_t s) noexcept {
    return static_cast<uint32_t>(op) | (static_cast<uint32_t>(static_cast<uint16_t>(s)) << 16);
}
static inline uint32_t enc_ab(Op op, uint8_t a, uint16_t b) noexcept {
    return static_cast<uint32_t>(op) | (static_cast<uint32_t>(a) << 8) | (static_cast<uint32_t>(b) << 16);
}
static inline uint8_t dec_op(uint32_t insn) noexcept { return static_cast<uint8_t>(insn & 0xFFu); }
static inline uint8_t dec_a(uint32_t insn) noexcept { return static_cast<uint8_t>((insn >> 8) & 0xFFu); }
static inline uint16_t dec_b(uint32_t insn) noexcept { return static_cast<uint16_t>(insn >> 16); }
static inline int16_t dec_s16(uint32_t insn) noexcept { return static_cast<int16_t>(insn >> 16); }
static inline uint32_t dec_u24(uint32_t insn) noexcept { return insn >> 8; }
static inline int32_t dec_s24(uint32_t insn) noexcept { return static_cast<int32_t>(insn) >> 8; }

// ============================================================================
// Single-Source-of-Truth Opcode Metadata Table (generated from bytecode_ops.def)
// ============================================================================

enum class OperandKind : uint8_t {
    None = 0,
    LocalIdx,
    UpvalIdx,
    GlobalIdx,
    ConstIdx,
    JumpS24,
    GlobalB,
    FixnumS16,
    CallArgc,
    Other,
};

enum class GuardKind : uint8_t {
    None = 0,
    Arith,
    Core,
};

enum class FlowKind : uint8_t {
    Next = 0,
    Jump,
    CondBranch,
    Return,
};

enum OpEffBits : uint8_t {
    EFF_NONE        = 0,
    EFF_SIDE_EFFECT = 1u << 0,
    EFF_MAY_GC      = 1u << 1,
    EFF_MAY_THROW   = 1u << 2,
};

struct OpMeta {
    const char* name;
    OperandKind operand_kind;
    int8_t pop;          // -1 = variable
    int8_t push;         // -1 = variable
    GuardKind guard;
    uint8_t effects;
    FlowKind flow;
    bool jit_eligible;
};

inline constexpr OpMeta kOpMeta[OP_NUM_OPS] = {
#define DEF_OP(NAME, OPERAND, POP, PUSH, GUARD, EFF, FLOW, JIT) \
    {"OP_" #NAME, OperandKind::OPERAND, static_cast<int8_t>(POP), static_cast<int8_t>(PUSH), \
     GuardKind::GUARD, static_cast<uint8_t>(EFF), FlowKind::FLOW, (JIT)},
#include "guile_cpp/bytecode_ops.def"
#undef DEF_OP
};

inline constexpr OpMeta kInvalidOpMeta = {
    "OP_INVALID", OperandKind::Other, 0, 0, GuardKind::None, EFF_SIDE_EFFECT, FlowKind::Return, false
};

constexpr const OpMeta& get_op_meta(uint8_t op) noexcept {
    return (op < OP_NUM_OPS) ? kOpMeta[op] : kInvalidOpMeta;
}

constexpr const char* op_name(uint8_t op) noexcept { return get_op_meta(op).name; }
constexpr bool op_jit_eligible(uint8_t op) noexcept { return get_op_meta(op).jit_eligible; }
constexpr bool op_has_side_effect(uint8_t op) noexcept {
    return (get_op_meta(op).effects & EFF_SIDE_EFFECT) != 0;
}
constexpr bool op_may_gc(uint8_t op) noexcept {
    return (get_op_meta(op).effects & EFF_MAY_GC) != 0;
}
constexpr bool op_may_throw(uint8_t op) noexcept {
    return (get_op_meta(op).effects & EFF_MAY_THROW) != 0;
}
constexpr GuardKind op_guard_kind(uint8_t op) noexcept { return get_op_meta(op).guard; }
constexpr bool op_uses_arith_guard(uint8_t op) noexcept { return op_guard_kind(op) == GuardKind::Arith; }
constexpr bool op_uses_core_guard(uint8_t op) noexcept { return op_guard_kind(op) == GuardKind::Core; }
constexpr OperandKind op_operand_kind(uint8_t op) noexcept { return get_op_meta(op).operand_kind; }
constexpr FlowKind op_flow_kind(uint8_t op) noexcept { return get_op_meta(op).flow; }
constexpr bool op_is_branch(uint8_t op) noexcept {
    FlowKind f = op_flow_kind(op);
    return f == FlowKind::Jump || f == FlowKind::CondBranch;
}
constexpr int8_t op_stack_pop(uint8_t op) noexcept { return get_op_meta(op).pop; }
constexpr int8_t op_stack_push(uint8_t op) noexcept { return get_op_meta(op).push; }

} // namespace guile
