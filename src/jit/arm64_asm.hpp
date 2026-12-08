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
#include <cstdint>
#include <vector>

namespace guile::jit {

enum Reg : uint8_t {
    X0 = 0, X1 = 1, X2 = 2, X3 = 3, X4 = 4, X5 = 5, X6 = 6, X7 = 7,
    X8 = 8, X9 = 9, X10 = 10, X11 = 11, X12 = 12, X13 = 13, X14 = 14, X15 = 15,
    X16 = 16, X17 = 17, X18 = 18,
    X19 = 19, X20 = 20, X21 = 21, X22 = 22, X23 = 23, X24 = 24, X25 = 25,
    X26 = 26, X27 = 27, X28 = 28,
    X29 = 29, X30 = 30, SP = 31, XZR = 31
};

enum DReg : uint8_t {
    D0 = 0, D1 = 1, D2 = 2, D3 = 3, D4 = 4, D5 = 5, D6 = 6, D7 = 7,
    D8 = 8, D9 = 9, D10 = 10, D11 = 11, D12 = 12, D13 = 13, D14 = 14, D15 = 15,
    D16 = 16, D17 = 17, D18 = 18, D19 = 19, D20 = 20, D21 = 21, D22 = 22, D23 = 23,
    D24 = 24, D25 = 25, D26 = 26, D27 = 27, D28 = 28, D29 = 29, D30 = 30, D31 = 31
};

static inline constexpr DReg dreg_from_idx(int8_t d) noexcept {
    return static_cast<DReg>(static_cast<uint8_t>(d) & 31u);
}

enum Cond : uint8_t {
    COND_EQ = 0x0, COND_NE = 0x1,
    COND_CS = 0x2, COND_CC = 0x3, // HS / LO (unsigned >= / <)
    COND_MI = 0x4, COND_PL = 0x5,
    COND_VS = 0x6, COND_VC = 0x7,
    COND_HI = 0x8, COND_LS = 0x9,
    COND_GE = 0xA, COND_LT = 0xB,
    COND_GT = 0xC, COND_LE = 0xD,
};

static inline Cond invert_cond(Cond c) noexcept {
    return static_cast<Cond>(static_cast<uint8_t>(c) ^ 1u);
}

enum class PatchKind : uint8_t {
    Branch26 = 0, // B / BL (imm26)
    Cond19   = 1, // B.cond / CBZ / CBNZ / LDR literal (imm19)
    Tbz14    = 2, // TBZ / TBNZ (imm14)
    Adr21    = 3, // ADR (imm21 byte-off)
};

struct Label {
    int32_t pos = -1;
    struct Patch { uint32_t idx; PatchKind kind; };
    std::vector<Patch> patches;
    void reset() noexcept { pos = -1; patches.clear(); }
};

struct Arm64Asm {
    std::vector<uint32_t> code;
    bool overflow = false;
    bool tbz_overflow = false;
    bool long_tbz = false;

    void emit(uint32_t w) { code.push_back(w); }
    int32_t cur_pos() const noexcept { return static_cast<int32_t>(code.size()); }

    void patch_one(uint32_t idx, PatchKind kind, int32_t target_pos) {
        if (idx >= code.size()) { overflow = true; return; }
        int32_t delta = target_pos - static_cast<int32_t>(idx);
        switch (kind) {
        case PatchKind::Branch26:
            if (delta < -(1 << 25) || delta >= (1 << 25)) { overflow = true; return; }
            code[idx] |= (static_cast<uint32_t>(delta) & 0x03FFFFFFu);
            return;
        case PatchKind::Cond19:
            if (delta < -(1 << 18) || delta >= (1 << 18)) { overflow = true; return; }
            code[idx] |= ((static_cast<uint32_t>(delta) & 0x7FFFFu) << 5);
            return;
        case PatchKind::Tbz14:
            if (delta < -(1 << 13) || delta >= (1 << 13)) { tbz_overflow = true; overflow = true; return; }
            code[idx] |= ((static_cast<uint32_t>(delta) & 0x3FFFu) << 5);
            return;
        case PatchKind::Adr21:
            // ADR Xd, label (byte_delta = delta * 4 -> immlo = 0, immhi = delta)
            if (delta < -(1 << 18) || delta >= (1 << 18)) { overflow = true; return; }
            code[idx] |= ((static_cast<uint32_t>(delta) & 0x7FFFFu) << 5);
            return;
        }
    }

    void bind(Label& l) {
        if (l.pos >= 0) { overflow = true; return; }
        l.pos = cur_pos();
        for (const auto& p : l.patches) patch_one(p.idx, p.kind, l.pos);
        l.patches.clear();
    }

    void emit_branch(uint32_t base_op, Label& l, PatchKind kind) {
        uint32_t idx = static_cast<uint32_t>(code.size());
        emit(base_op);
        if (l.pos >= 0) patch_one(idx, kind, l.pos);
        else l.patches.push_back({idx, kind});
    }

    // Moves & Immediates
    void mov(Reg d, Reg s) {
        if (d == s) return;
        emit(0xAA0003E0u | (static_cast<uint32_t>(s) << 16) | d);
    }
    void mov_fp_sp() { emit(0x910003FDu); } // ADD X29, SP, #0
    void mov_sp_reg(Reg n) { emit(0x9100001Fu | (static_cast<uint32_t>(n) << 5)); } // ADD SP, Xn, #0
    void movz(Reg d, uint16_t imm16, uint8_t shift = 0) {
        if ((shift & 15u) != 0 || shift >= 64u) { overflow = true; return; }
        emit(0xD2800000u | (static_cast<uint32_t>(shift / 16) << 21) | (static_cast<uint32_t>(imm16) << 5) | d);
    }
    void movn(Reg d, uint16_t imm16, uint8_t shift = 0) {
        if ((shift & 15u) != 0 || shift >= 64u) { overflow = true; return; }
        emit(0x92800000u | (static_cast<uint32_t>(shift / 16) << 21) | (static_cast<uint32_t>(imm16) << 5) | d);
    }
    void movk(Reg d, uint16_t imm16, uint8_t shift) {
        if ((shift & 15u) != 0 || shift >= 64u) { overflow = true; return; }
        emit(0xF2800000u | (static_cast<uint32_t>(shift / 16) << 21) | (static_cast<uint32_t>(imm16) << 5) | d);
    }
    void movz_w(Reg d, uint16_t imm16, uint8_t shift = 0) {
        if (shift != 0u && shift != 16u) { overflow = true; return; }
        emit(0x52800000u | (static_cast<uint32_t>(shift / 16) << 21) | (static_cast<uint32_t>(imm16) << 5) | d);
    }
    void movk_w(Reg d, uint16_t imm16, uint8_t shift) {
        if (shift != 0u && shift != 16u) { overflow = true; return; }
        emit(0x72800000u | (static_cast<uint32_t>(shift / 16) << 21) | (static_cast<uint32_t>(imm16) << 5) | d);
    }
    void mov_imm32(Reg d, uint32_t v) {
        movz_w(d, static_cast<uint16_t>(v & 0xFFFFu), 0);
        if ((v >> 16) != 0) movk_w(d, static_cast<uint16_t>(v >> 16), 16);
    }
    void mov_imm64(Reg d, uint64_t v) {
        uint64_t inv = ~v;
        if ((v >> 16) == 0) { movz(d, static_cast<uint16_t>(v), 0); return; }
        if ((inv >> 16) == 0) { movn(d, static_cast<uint16_t>(inv), 0); return; }
        bool started = false;
        for (uint8_t s = 0; s < 64; s += 16) {
            uint16_t h = static_cast<uint16_t>((v >> s) & 0xFFFFu);
            if (h != 0) {
                if (!started) { movz(d, h, s); started = true; }
                else movk(d, h, s);
            }
        }
        if (!started) movz(d, 0, 0);
    }
    void adr(Reg d, Label& l) { emit_branch(0x10000000u | d, l, PatchKind::Adr21); }
    void ldr_lit(Reg d, Label& l) { emit_branch(0x58000000u | d, l, PatchKind::Cond19); }
    void nop() { emit(0xD503201Fu); }

    // ALU (uint32_t imm prevents silent uint16_t truncation before >0xFFF check)
    void add_imm(Reg d, Reg n, uint32_t imm12) {
        if (imm12 > 0xFFFu) { overflow = true; return; }
        emit(0x91000000u | (imm12 << 10) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void adds_imm(Reg d, Reg n, uint32_t imm12) {
        if (imm12 > 0xFFFu) { overflow = true; return; }
        emit(0xB1000000u | (imm12 << 10) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void sub_imm(Reg d, Reg n, uint32_t imm12) {
        if (imm12 > 0xFFFu) { overflow = true; return; }
        emit(0xD1000000u | (imm12 << 10) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void subs_imm(Reg d, Reg n, uint32_t imm12) {
        if (imm12 > 0xFFFu) { overflow = true; return; }
        emit(0xF1000000u | (imm12 << 10) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void cmp_imm(Reg n, uint32_t imm12) {
        if (imm12 > 0xFFFu) { overflow = true; return; }
        emit(0xF100001Fu | (imm12 << 10) | (static_cast<uint32_t>(n) << 5));
    }
    void adds_reg(Reg d, Reg n, Reg m) {
        emit(0xAB000000u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void subs_reg(Reg d, Reg n, Reg m) {
        emit(0xEB000000u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void cmp_reg(Reg n, Reg m) {
        emit(0xEB00001Fu | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5));
    }
    void cmp_w_reg(Reg n, Reg m) {
        emit(0x6B00001Fu | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5));
    }
    void cmp_reg_lsr3(Reg n, Reg m) {
        emit(0xEB400C1Fu | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5));
    }
    void cmp_sp_reg(Reg m) {
        emit(0xEB2063FFu | (static_cast<uint32_t>(m) << 16));
    }
    void and_reg(Reg d, Reg n, Reg m) {
        emit(0x8A000000u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void orr_reg(Reg d, Reg n, Reg m) {
        emit(0xAA000000u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void eor_reg(Reg d, Reg n, Reg m) {
        emit(0xCA000000u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void mvn_reg(Reg d, Reg m) {
        emit(0xAA2003E0u | (static_cast<uint32_t>(m) << 16) | d);
    }
    void add_reg(Reg d, Reg n, Reg m) {
        emit(0x8B000000u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void sub_reg(Reg d, Reg n, Reg m) {
        emit(0xCB000000u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void tst_7(Reg n) {
        emit(0xF240081Fu | (static_cast<uint32_t>(n) << 5));
    }
    void and_imm_ff(Reg d, Reg n) {
        emit(0x92401C00u | (static_cast<uint32_t>(n) << 5) | d);
    }
    void orr_imm_2(Reg d, Reg n) {
        emit(0xB27F0000u | (static_cast<uint32_t>(n) << 5) | d);
    }
    void orr_imm_0c(Reg d, Reg n) {
        emit(0xB27E0400u | (static_cast<uint32_t>(n) << 5) | d);
    }
    void eor_imm_3(Reg d, Reg n) {
        emit(0xD2400400u | (static_cast<uint32_t>(n) << 5) | d);
    }
    void and_mask_block(Reg d, Reg n) {
        // AND Xd, Xn, #0xFFFFFFFFFFFE0000 (N=1, immr=47, imms=46 -> BumpBlock::BLOCK_MASK = 128 KB)
        static_assert(BumpBlock::BLOCK_SIZE == 131072);
        emit(0x926FB800u | (static_cast<uint32_t>(n) << 5) | d);
    }
    void asr_imm(Reg d, Reg n, uint8_t shift) {
        if (shift >= 64u) { overflow = true; return; }
        emit(0x9340FC00u | (static_cast<uint32_t>(shift) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void lsr_imm(Reg d, Reg n, uint8_t shift) {
        if (shift >= 64u) { overflow = true; return; }
        emit(0xD340FC00u | (static_cast<uint32_t>(shift) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void lsl_imm(Reg d, Reg n, uint8_t shift) {
        if (shift >= 64u) { overflow = true; return; }
        uint32_t immr = (64u - shift) & 63u;
        uint32_t imms = 63u - shift;
        emit(0xD3400000u | (immr << 16) | (imms << 10) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void lsl_reg(Reg d, Reg n, Reg m) {
        emit(0x9AC02000u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void asr_reg(Reg d, Reg n, Reg m) {
        emit(0x9AC02800u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void mul_reg(Reg d, Reg n, Reg m) {
        emit(0x9B007C00u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void smulh_reg(Reg d, Reg n, Reg m) {
        emit(0x9B407C00u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void sdiv_reg(Reg d, Reg n, Reg m) {
        emit(0x9AC00C00u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void udiv_reg(Reg d, Reg n, Reg m) {
        emit(0x9AC00800u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void msub_reg(Reg d, Reg n, Reg m, Reg a) {
        emit(0x9B008000u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(a) << 10) | (static_cast<uint32_t>(n) << 5) | d);
    }
    void csel(Reg d, Reg n, Reg m, Cond c) {
        emit(0x9A800000u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(c) << 12) | (static_cast<uint32_t>(n) << 5) | d);
    }

    // Branches
    void b(Label& l) { emit_branch(0x14000000u, l, PatchKind::Branch26); }
    void bl(Label& l) { emit_branch(0x94000000u, l, PatchKind::Branch26); }
    void br(Reg n) { emit(0xD61F0000u | (static_cast<uint32_t>(n) << 5)); }
    void blr(Reg n) { emit(0xD63F0000u | (static_cast<uint32_t>(n) << 5)); }
    void b_cond(Cond c, Label& l) { emit_branch(0x54000000u | static_cast<uint32_t>(c), l, PatchKind::Cond19); }
    void cbz(Reg t, Label& l) { emit_branch(0xB4000000u | t, l, PatchKind::Cond19); }
    void cbnz(Reg t, Label& l) { emit_branch(0xB5000000u | t, l, PatchKind::Cond19); }
    void tbz(Reg t, uint8_t bit, Label& l) {
        if (bit >= 64u) { overflow = true; return; }
        uint32_t b5 = (bit >> 5) & 1u, b40 = bit & 31u;
        if (long_tbz) {
            emit(0x37000000u | (b5 << 31) | (b40 << 19) | (2u << 5) | t); // tbnz t, #bit, +8
            b(l);
            return;
        }
        emit_branch(0x36000000u | (b5 << 31) | (b40 << 19) | t, l, PatchKind::Tbz14);
    }
    void tbnz(Reg t, uint8_t bit, Label& l) {
        if (bit >= 64u) { overflow = true; return; }
        uint32_t b5 = (bit >> 5) & 1u, b40 = bit & 31u;
        if (long_tbz) {
            emit(0x36000000u | (b5 << 31) | (b40 << 19) | (2u << 5) | t); // tbz t, #bit, +8
            b(l);
            return;
        }
        emit_branch(0x37000000u | (b5 << 31) | (b40 << 19) | t, l, PatchKind::Tbz14);
    }
    void ret() { emit(0xD65F03C0u); }

    // Memory
    void stp_pre(Reg t1, Reg t2, Reg n, int32_t bytes_off) {
        int32_t imm7 = bytes_off / 8;
        if ((bytes_off & 7) != 0 || imm7 < -64 || imm7 > 63) { overflow = true; return; }
        emit(0xA9800000u | ((static_cast<uint32_t>(imm7) & 0x7Fu) << 15) |
             (static_cast<uint32_t>(t2) << 10) | (static_cast<uint32_t>(n) << 5) | t1);
    }
    void stp_off(Reg t1, Reg t2, Reg n, int32_t bytes_off) {
        int32_t imm7 = bytes_off / 8;
        if ((bytes_off & 7) != 0 || imm7 < -64 || imm7 > 63) { overflow = true; return; }
        emit(0xA9000000u | ((static_cast<uint32_t>(imm7) & 0x7Fu) << 15) |
             (static_cast<uint32_t>(t2) << 10) | (static_cast<uint32_t>(n) << 5) | t1);
    }
    void ldp_post(Reg t1, Reg t2, Reg n, int32_t bytes_off) {
        int32_t imm7 = bytes_off / 8;
        if ((bytes_off & 7) != 0 || imm7 < -64 || imm7 > 63) { overflow = true; return; }
        emit(0xA8C00000u | ((static_cast<uint32_t>(imm7) & 0x7Fu) << 15) |
             (static_cast<uint32_t>(t2) << 10) | (static_cast<uint32_t>(n) << 5) | t1);
    }
    void ldp_off(Reg t1, Reg t2, Reg n, int32_t bytes_off) {
        int32_t imm7 = bytes_off / 8;
        if ((bytes_off & 7) != 0 || imm7 < -64 || imm7 > 63) { overflow = true; return; }
        emit(0xA9400000u | ((static_cast<uint32_t>(imm7) & 0x7Fu) << 15) |
             (static_cast<uint32_t>(t2) << 10) | (static_cast<uint32_t>(n) << 5) | t1);
    }
    void str_off(Reg t, Reg n, uint32_t bytes_off) {
        uint32_t uimm = bytes_off / 8;
        if ((bytes_off & 7u) != 0 || uimm > 0xFFFu) { overflow = true; return; }
        emit(0xF9000000u | ((uimm & 0xFFFu) << 10) | (static_cast<uint32_t>(n) << 5) | t);
    }
    void ldr_off(Reg t, Reg n, uint32_t bytes_off) {
        uint32_t uimm = bytes_off / 8;
        if ((bytes_off & 7u) != 0 || uimm > 0xFFFu) { overflow = true; return; }
        emit(0xF9400000u | ((uimm & 0xFFFu) << 10) | (static_cast<uint32_t>(n) << 5) | t);
    }
    void ldr_w_off(Reg t, Reg n, uint32_t bytes_off) {
        uint32_t uimm = bytes_off / 4;
        if ((bytes_off & 3u) != 0 || uimm > 0xFFFu) { overflow = true; return; }
        emit(0xB9400000u | (uimm << 10) | (static_cast<uint32_t>(n) << 5) | t);
    }
    void ldrh_off(Reg t, Reg n, uint32_t bytes_off) {
        uint32_t uimm = bytes_off / 2;
        if ((bytes_off & 1u) != 0 || uimm > 0xFFFu) { overflow = true; return; }
        emit(0x79400000u | (uimm << 10) | (static_cast<uint32_t>(n) << 5) | t);
    }
    void ldrb_off(Reg t, Reg n, uint32_t bytes_off) {
        if (bytes_off > 0xFFFu) { overflow = true; return; }
        emit(0x39400000u | (bytes_off << 10) | (static_cast<uint32_t>(n) << 5) | t);
    }
    void strb_off(Reg t, Reg n, uint32_t bytes_off) {
        if (bytes_off > 0xFFFu) { overflow = true; return; }
        emit(0x39000000u | (bytes_off << 10) | (static_cast<uint32_t>(n) << 5) | t);
    }
    void ldrb_reg(Reg t, Reg n, Reg m) {
        emit(0x38606800u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | t);
    }
    void ldr_reg_lsl3(Reg t, Reg n, Reg m) {
        emit(0xF8607800u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | t);
    }
    void str_reg_lsl3(Reg t, Reg n, Reg m) {
        emit(0xF8207800u | (static_cast<uint32_t>(m) << 16) | (static_cast<uint32_t>(n) << 5) | t);
    }

    // Floating-point (IEEE 754 double, strongly-typed DReg)
    void ldr_d_off(DReg dt, Reg n, uint32_t bytes_off) {
        uint32_t uimm = bytes_off / 8;
        if ((bytes_off & 7u) != 0 || uimm > 0xFFFu) { overflow = true; return; }
        emit(0xFD400000u | (uimm << 10) | (static_cast<uint32_t>(n) << 5) | (static_cast<uint32_t>(dt) & 31u));
    }
    void str_d_off(DReg dt, Reg n, uint32_t bytes_off) {
        uint32_t uimm = bytes_off / 8;
        if ((bytes_off & 7u) != 0 || uimm > 0xFFFu) { overflow = true; return; }
        emit(0xFD000000u | (uimm << 10) | (static_cast<uint32_t>(n) << 5) | (static_cast<uint32_t>(dt) & 31u));
    }
    void scvtf_d_x(DReg dd, Reg n) {
        emit(0x9E620000u | (static_cast<uint32_t>(n) << 5) | (static_cast<uint32_t>(dd) & 31u));
    }
    void fadd_d(DReg dd, DReg dn, DReg dm) {
        emit(0x1E602800u | ((static_cast<uint32_t>(dm) & 31u) << 16) | ((static_cast<uint32_t>(dn) & 31u) << 5) | (static_cast<uint32_t>(dd) & 31u));
    }
    void fsub_d(DReg dd, DReg dn, DReg dm) {
        emit(0x1E603800u | ((static_cast<uint32_t>(dm) & 31u) << 16) | ((static_cast<uint32_t>(dn) & 31u) << 5) | (static_cast<uint32_t>(dd) & 31u));
    }
    void fmul_d(DReg dd, DReg dn, DReg dm) {
        emit(0x1E600800u | ((static_cast<uint32_t>(dm) & 31u) << 16) | ((static_cast<uint32_t>(dn) & 31u) << 5) | (static_cast<uint32_t>(dd) & 31u));
    }
    void fdiv_d(DReg dd, DReg dn, DReg dm) {
        emit(0x1E601800u | ((static_cast<uint32_t>(dm) & 31u) << 16) | ((static_cast<uint32_t>(dn) & 31u) << 5) | (static_cast<uint32_t>(dd) & 31u));
    }
    void fabs_d(DReg dd, DReg dn) {
        emit(0x1E60C000u | ((static_cast<uint32_t>(dn) & 31u) << 5) | (static_cast<uint32_t>(dd) & 31u));
    }
    void fcmp_d(DReg dn, DReg dm) {
        emit(0x1E602000u | ((static_cast<uint32_t>(dm) & 31u) << 16) | ((static_cast<uint32_t>(dn) & 31u) << 5));
    }
    void fcmp_d_zero(DReg dn) {
        emit(0x1E602008u | ((static_cast<uint32_t>(dn) & 31u) << 5));
    }
};

} // namespace guile::jit
