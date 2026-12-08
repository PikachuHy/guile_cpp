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


#include "jit_internal.hpp"
#include "jit_slot_state.hpp"

#if defined(__aarch64__) && defined(__APPLE__)

namespace guile::jit {


void JitTrampolines::ensure_init() {

        if (gc_refill) return;

        // 1. gc_refill_tramp:
        //    In: w17 = live_scm_mask (bits 0..15=x0..x15, 16..22=x19..x25),
        //        x26 = bump_ptr, x28 = JitCtx*, x29 = caller_fp, x30 = ret pc
        //    Preserves D0 (for FP RealObj allocation!) and all general registers.
        {
            Arm64Asm a;
            // Frame = 240 bytes: [x29,x30] at +0, saved[0..22] at +16..+200, D0 at +208
            a.stp_pre(X29, X30, SP, -240);
            a.stp_off(X0, X1, SP, 16);
            a.stp_off(X2, X3, SP, 32);
            a.stp_off(X4, X5, SP, 48);
            a.stp_off(X6, X7, SP, 64);
            a.stp_off(X8, X9, SP, 80);
            a.stp_off(X10, X11, SP, 96);
            a.stp_off(X12, X13, SP, 112);
            a.stp_off(X14, X15, SP, 128);
            a.stp_off(X19, X20, SP, 144);
            a.stp_off(X21, X22, SP, 160);
            a.stp_off(X23, X24, SP, 176);
            a.str_off(X25, SP, 192);
            a.str_d_off(D0, SP, 208);
            // Call jit_bump_refill_c(x0=ctx, x1=saved_regs, x2=live_mask, x3=caller_fp, x4=cur_ptr)
            a.mov(X0, X28);
            a.add_imm(X1, SP, 16);
            a.mov(X2, X17);
            a.mov(X3, X29);
            a.mov_fp_sp();
            a.mov(X4, X26);
            a.mov_imm64(X16, reinterpret_cast<uint64_t>(&jit_bump_refill_c));
            a.blr(X16);
            // Reload updated Heap::bump_.ptr/end directly from ctx->bump_cursor!
            a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, bump_cursor)));
            a.ldp_off(X26, X27, X16, 0);
            a.ldr_d_off(D0, SP, 208);
            a.ldp_off(X0, X1, SP, 16);
            a.ldp_off(X2, X3, SP, 32);
            a.ldp_off(X4, X5, SP, 48);
            a.ldp_off(X6, X7, SP, 64);
            a.ldp_off(X8, X9, SP, 80);
            a.ldp_off(X10, X11, SP, 96);
            a.ldp_off(X12, X13, SP, 112);
            a.ldp_off(X14, X15, SP, 128);
            a.ldp_off(X19, X20, SP, 144);
            a.ldp_off(X21, X22, SP, 160);
            a.ldp_off(X23, X24, SP, 176);
            a.ldr_off(X25, SP, 192);
            a.ldp_post(X29, X30, SP, 240);
            a.ret();
            gc_refill = jit_pool().emit_tramp(a.code.data(), a.code.size());
        }

        // 2. indirect_resolve_tramp:
        //    In:  x0..x5 = args, x6 = callee, w17 = nargs, x28 = JitCtx*, x30 = ret pc
        //    Out: x17 = resolved int_entry ptr (or 0 => bailout); x0..x6, x19..x28 preserved (x26/x27 synced)!
        {
            Arm64Asm a;
            // Frame = 144 bytes: [x29,x30] at +0, x0..x6 at +16..+72, x19..x25 at +72..+128
            emit_tramp_prologue(a, 144);
            a.stp_off(X0, X1, SP, 16);
            a.stp_off(X2, X3, SP, 32);
            a.stp_off(X4, X5, SP, 48);
            a.str_off(X6, SP, 64);
            a.stp_off(X19, X20, SP, 72);
            a.stp_off(X21, X22, SP, 88);
            a.stp_off(X23, X24, SP, 104);
            a.str_off(X25, SP, 120);
            // Sync X26 -> Heap::bump_.ptr before C++ call (may allocate / run GC!)
            a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, bump_cursor)));
            a.str_off(X26, X16, 0);
            // Call jit_resolve_indirect_c(x0=ctx, x1=callee, x2=nargs_flags, x3=saved_args)
            a.mov(X0, X28);
            a.mov(X1, X6);
            a.mov(X2, X17);
            a.add_imm(X3, SP, 16);
            a.mov_imm64(X16, reinterpret_cast<uint64_t>(&jit_resolve_indirect_c));
            a.blr(X16);
            a.mov(X17, X0); // result in x17
            // Reload updated Heap::bump_.ptr/end after C++ call!
            a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, bump_cursor)));
            a.ldp_off(X26, X27, X16, 0);
            a.ldp_off(X0, X1, SP, 16);
            a.ldp_off(X2, X3, SP, 32);
            a.ldp_off(X4, X5, SP, 48);
            a.ldr_off(X6, SP, 64);
            a.ldp_off(X19, X20, SP, 72);
            a.ldp_off(X21, X22, SP, 88);
            a.ldp_off(X23, X24, SP, 104);
            a.ldr_off(X25, SP, 120);
            a.ldp_post(X29, X30, SP, 144);
            a.ret();
            resolve = jit_pool().emit_tramp(a.code.data(), a.code.size());
        }

        // 3. slow_op_tramp:
        //    In:  [sp+16]=a, [sp+24]=b, [sp+32]=c, [sp+40]=kind (pushed by caller stub!)
        //         x28 = JitCtx*, x30 = ret pc
        //    Out: x15 = result SCM (or JIT_BAILOUT if pending_exc); x0..x14, x19..x28 preserved (x26/x27 synced)!
        {
            Arm64Asm a;
            // Save x0..x14 + x19..x25 + x29,x30 (24 regs = 208 bytes; caller frame is at SP + 208!)
            emit_tramp_prologue(a, 208);
            a.stp_off(X0, X1, SP, 16);
            a.stp_off(X2, X3, SP, 32);
            a.stp_off(X4, X5, SP, 48);
            a.stp_off(X6, X7, SP, 64);
            a.stp_off(X8, X9, SP, 80);
            a.stp_off(X10, X11, SP, 96);
            a.stp_off(X12, X13, SP, 112);
            a.str_off(X14, SP, 128);
            a.stp_off(X19, X20, SP, 136);
            a.stp_off(X21, X22, SP, 152);
            a.stp_off(X23, X24, SP, 168);
            a.str_off(X25, SP, 184);
            // Sync X26 -> Heap::bump_.ptr before C++ call (may allocate / run GC!)
            a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, bump_cursor)));
            a.str_off(X26, X16, 0);
            // Call jit_slow_op_c(x0=ctx, x1=kind, x2=a, x3=b, x4=c)
            a.mov(X0, X28);
            a.ldr_off(X1, SP, 208 + 40); // kind
            a.ldr_off(X2, SP, 208 + 16); // a
            a.ldr_off(X3, SP, 208 + 24); // b
            a.ldr_off(X4, SP, 208 + 32); // c
            a.mov_imm64(X16, reinterpret_cast<uint64_t>(&jit_slow_op_c));
            a.blr(X16);
            a.mov(X15, X0); // result in X15!
            // Reload updated Heap::bump_.ptr/end after C++ call!
            a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, bump_cursor)));
            a.ldp_off(X26, X27, X16, 0);
            a.ldp_off(X0, X1, SP, 16);
            a.ldp_off(X2, X3, SP, 32);
            a.ldp_off(X4, X5, SP, 48);
            a.ldp_off(X6, X7, SP, 64);
            a.ldp_off(X8, X9, SP, 80);
            a.ldp_off(X10, X11, SP, 96);
            a.ldp_off(X12, X13, SP, 112);
            a.ldr_off(X14, SP, 128);
            a.ldp_off(X19, X20, SP, 136);
            a.ldp_off(X21, X22, SP, 152);
            a.ldp_off(X23, X24, SP, 168);
            a.ldr_off(X25, SP, 184);
            a.ldp_post(X29, X30, SP, 208);
            a.ret();
            slow_op = jit_pool().emit_tramp(a.code.data(), a.code.size());
        }

        // 4. redispatch_stub:
        //    Patched into invalidated fast_entry slots (via `b redispatch`).
        //    In:  x0..x5 = args, x6 = CompactClosure*, x28 = JitCtx*, x30 = caller ret pc
        //    Lazily clears OBJ_FLAG_JIT_FAST & gc_next on x6, resolves fresh JIT entry via
        //    resolve_tramp, and tail-jumps to it (or returns JIT_BAILOUT if uncompilable).
        {
            Arm64Asm a;
            Label bail_lbl;
            // 1. Validate X6 is a non-null heap pointer to a CompactClosure with OBJ_FLAG_JIT_FAST
            //    (bit 5 = 0x20) before dereferencing or touching gc_next! ExternalJit sites pass X6=0
            //    so invalidated ExternalJit calls immediately bail out safely without arity mismatch.
            a.cbz(X6, bail_lbl);
            a.tst_7(X6);
            a.b_cond(COND_NE, bail_lbl);
            a.ldrb_off(X16, X6, static_cast<uint32_t>(offsetof(Obj, flags)));
            a.tbz(X16, 5, bail_lbl);
            a.movz(X17, static_cast<uint16_t>(~OBJ_FLAG_JIT_FAST & 0xFFu), 0);
            a.and_reg(X16, X16, X17);
            a.strb_off(X16, X6, static_cast<uint32_t>(offsetof(Obj, flags)));
            a.str_off(XZR, X6, static_cast<uint32_t>(offsetof(Obj, gc_next)));
            // 2. Load arity_req (extra & 0xFF) into x17 for resolve_tramp
            a.ldrb_off(X17, X6, static_cast<uint32_t>(offsetof(Obj, extra)));
            // 3. Call resolve_tramp (saving/restoring x29, x30 and linking FP chain)
            emit_tramp_prologue(a, 16);
            a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, resolve_tramp)));
            a.blr(X16);
            a.ldp_post(X29, X30, SP, 16);
            // 4. Tail-jump to resolved entry in x17, or return JIT_BAILOUT (1)
            a.cbz(X17, bail_lbl);
            a.br(X17);
            a.bind(bail_lbl);
            a.movz(X0, static_cast<uint16_t>(JIT_BAILOUT), 0);
            a.ret();
            redispatch = jit_pool().emit_tramp(a.code.data(), a.code.size());
            jit_pool().set_global_redispatch(redispatch);
        }

        // 5. deopt_tramp:
        //    Explicit mid-function side-exit OSR deoptimization trampoline.
        //    In:  x16 = caller_sp, w17 = deopt_id, ctx->call_args[0] = JitCluster*, x28 = JitCtx*, x30 = ret pc
        //    Out: x15 = Scheme return value from Bytecode VM (or JIT_BAILOUT if pending_exc); x26/x27 synced.
        {
            Arm64Asm a;
            // Frame = 224 bytes: [x29,x30] at +0, saved[0..22] (x0..x15, x19..x25) at +16..+192
            emit_tramp_prologue(a, 224);
            a.stp_off(X0, X1, SP, 16);
            a.stp_off(X2, X3, SP, 32);
            a.stp_off(X4, X5, SP, 48);
            a.stp_off(X6, X7, SP, 64);
            a.stp_off(X8, X9, SP, 80);
            a.stp_off(X10, X11, SP, 96);
            a.stp_off(X12, X13, SP, 112);
            a.stp_off(X14, X15, SP, 128);
            a.stp_off(X19, X20, SP, 144);
            a.stp_off(X21, X22, SP, 160);
            a.stp_off(X23, X24, SP, 176);
            a.str_off(X25, SP, 192);
            // Sync X26 -> Heap::bump_.ptr before entering C++ / Bytecode VM
            a.ldr_off(X15, X28, static_cast<uint32_t>(offsetof(JitCtx, bump_cursor)));
            a.str_off(X26, X15, 0);
            // Call jit_deopt_c(x0=ctx, x1=saved_regs, x2=caller_sp, x3=deopt_id)
            a.mov(X0, X28);
            a.add_imm(X1, SP, 16);
            a.mov(X2, X16);
            a.mov(X3, X17);
            a.mov_imm64(X16, reinterpret_cast<uint64_t>(&jit_deopt_c));
            a.blr(X16);
            {
                Label normal_deopt_ret;
                a.ldrb_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, deopt_unwound_to_ext)));
                a.cbz(X16, normal_deopt_ret);
                a.strb_off(XZR, X28, static_cast<uint32_t>(offsetof(JitCtx, deopt_unwound_to_ext)));
                a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, ext_fp)));
                a.mov_sp_reg(X16);
                emit_ext_entry_restore(a);
                a.bind(normal_deopt_ret);
            }
            a.mov(X15, X0); // result in X15
            // Reload updated Heap::bump_.ptr/end
            a.ldr_off(X16, X28, static_cast<uint32_t>(offsetof(JitCtx, bump_cursor)));
            a.ldp_off(X26, X27, X16, 0);
            a.ldp_off(X0, X1, SP, 16);
            a.ldp_off(X2, X3, SP, 32);
            a.ldp_off(X4, X5, SP, 48);
            a.ldp_off(X6, X7, SP, 64);
            a.ldp_off(X8, X9, SP, 80);
            a.ldp_off(X10, X11, SP, 96);
            a.ldp_off(X12, X13, SP, 112);
            a.ldr_off(X14, SP, 128);
            a.ldp_off(X19, X20, SP, 144);
            a.ldp_off(X21, X22, SP, 160);
            a.ldp_off(X23, X24, SP, 176);
            a.ldr_off(X25, SP, 192);
            a.ldp_post(X29, X30, SP, 224);
            a.ret();
            deopt = jit_pool().emit_tramp(a.code.data(), a.code.size());
        }

        // 6. ret_only: single-instruction return trampoline for indirect jit_leaf SubrObj calls
        {
            Arm64Asm a;
            a.ret();
            ret_only = jit_pool().emit_tramp(a.code.data(), a.code.size());
        }
    
}

JitTrampolines& jit_tramps() {
    static JitTrampolines t;
    return t;
}


} // namespace guile::jit

#endif // defined(__aarch64__) && defined(__APPLE__)
