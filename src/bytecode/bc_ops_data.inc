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

// Bytecode VM computed-goto opcode slice: Core Hot Arithmetic, Predicates, Pairs & Vectors.
// Included directly inside run_bytecode_loop() to preserve single-function
// hardware register allocation and zero-overhead computed-goto dispatch.
// Every op guard is compile-time locked against bytecode_ops.def via VM_ARITH_GUARD / VM_CORE_GUARD.

        // ================================================================
        // Core Hot Arithmetic & Comparisons (11 ops, GuardKind::Arith)
        // ================================================================
        L_ADD2: {
            SCM b = stk[sp_idx - 1], a = stk[sp_idx - 2];
            if (a.is_fixnum() && b.is_fixnum() && VM_ARITH_GUARD(OP_ADD2)) [[likely]] {
                int64_t r;
                if (!__builtin_add_overflow(a.to_fixnum(), b.to_fixnum(), &r) && SCM::fits_fixnum(r)) [[likely]] {
                    stk[sp_idx - 2] = SCM::from_fixnum(r);
                    --sp_idx;
                    DISPATCH();
                }
            } else if (VM_ARITH_GUARD(OP_ADD2) && (is_real_obj(a) || is_real_obj(b)) &&
                       (is_real_obj(a) || a.is_fixnum()) && (is_real_obj(b) || b.is_fixnum())) {
                double da = is_real_obj(a) ? as_obj<RealObj>(a)->val : static_cast<double>(a.to_fixnum());
                double db = is_real_obj(b) ? as_obj<RealObj>(b)->val : static_cast<double>(b.to_fixnum());
                sync_gc();
                SCM r = v.heap().alloc_scm<RealObj>(da + db);
                RELOAD_STK();
                stk[sp_idx - 2] = r;
                --sp_idx;
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 2, a, b);
            RELOAD_STK();
            stk[sp_idx - 2] = slow_r;
            --sp_idx;
            DISPATCH();
        }

        L_SUB2: {
            SCM b = stk[sp_idx - 1], a = stk[sp_idx - 2];
            if (a.is_fixnum() && b.is_fixnum() && VM_ARITH_GUARD(OP_SUB2)) [[likely]] {
                int64_t r;
                if (!__builtin_sub_overflow(a.to_fixnum(), b.to_fixnum(), &r) && SCM::fits_fixnum(r)) [[likely]] {
                    stk[sp_idx - 2] = SCM::from_fixnum(r);
                    --sp_idx;
                    DISPATCH();
                }
            } else if (VM_ARITH_GUARD(OP_SUB2) && (is_real_obj(a) || is_real_obj(b)) &&
                       (is_real_obj(a) || a.is_fixnum()) && (is_real_obj(b) || b.is_fixnum())) {
                double da = is_real_obj(a) ? as_obj<RealObj>(a)->val : static_cast<double>(a.to_fixnum());
                double db = is_real_obj(b) ? as_obj<RealObj>(b)->val : static_cast<double>(b.to_fixnum());
                sync_gc();
                SCM r = v.heap().alloc_scm<RealObj>(da - db);
                RELOAD_STK();
                stk[sp_idx - 2] = r;
                --sp_idx;
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 2, a, b);
            RELOAD_STK();
            stk[sp_idx - 2] = slow_r;
            --sp_idx;
            DISPATCH();
        }

        L_MUL2: {
            SCM b = stk[sp_idx - 1], a = stk[sp_idx - 2];
            if (VM_ARITH_GUARD(OP_MUL2)) [[likely]] {
                if (a.is_fixnum() && b.is_fixnum()) [[likely]] {
                    int64_t r;
                    if (!__builtin_mul_overflow(a.to_fixnum(), b.to_fixnum(), &r) && SCM::fits_fixnum(r)) [[likely]] {
                        stk[sp_idx - 2] = SCM::from_fixnum(r);
                        --sp_idx;
                        DISPATCH();
                    }
                }
                if ((is_real_obj(a) || is_real_obj(b)) &&
                    (is_real_obj(a) || (a.is_fixnum() && a != SCM::from_fixnum(0))) &&
                    (is_real_obj(b) || (b.is_fixnum() && b != SCM::from_fixnum(0)))) {
                    double da = is_real_obj(a) ? as_obj<RealObj>(a)->val : static_cast<double>(a.to_fixnum());
                    double db = is_real_obj(b) ? as_obj<RealObj>(b)->val : static_cast<double>(b.to_fixnum());
                    sync_gc();
                    SCM r = v.heap().alloc_scm<RealObj>(da * db);
                    RELOAD_STK();
                    stk[sp_idx - 2] = r;
                    --sp_idx;
                    DISPATCH();
                }
                if (is_number(a) && is_number(b)) {
                    sync_gc();
                    SCM prod = scm_num_mul(a, b);
                    RELOAD_STK();
                    stk[sp_idx - 2] = prod;
                    --sp_idx;
                    DISPATCH();
                }
            }
            SCM slow_r = slow_gcall(dec_b(insn), 2, a, b);
            RELOAD_STK();
            stk[sp_idx - 2] = slow_r;
            --sp_idx;
            DISPATCH();
        }

        L_DIV2: {
            SCM b = stk[sp_idx - 1], a = stk[sp_idx - 2];
            if (VM_ARITH_GUARD(OP_DIV2) && (is_real_obj(a) || is_real_obj(b)) &&
                (is_real_obj(a) || a.is_fixnum()) &&
                (is_real_obj(b) || (b.is_fixnum() && b.to_fixnum() != 0))) [[likely]] {
                double da = is_real_obj(a) ? as_obj<RealObj>(a)->val : static_cast<double>(a.to_fixnum());
                double db = is_real_obj(b) ? as_obj<RealObj>(b)->val : static_cast<double>(b.to_fixnum());
                sync_gc();
                SCM r = v.heap().alloc_scm<RealObj>(da / db);
                RELOAD_STK();
                stk[sp_idx - 2] = r;
                --sp_idx;
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 2, a, b);
            RELOAD_STK();
            stk[sp_idx - 2] = slow_r;
            --sp_idx;
            DISPATCH();
        }

        L_ADD1: {
            SCM a = stk[sp_idx - 1];
            if (a.is_fixnum() && VM_ARITH_GUARD(OP_ADD1)) [[likely]] {
                int64_t r = a.to_fixnum() + 1;
                if (SCM::fits_fixnum(r)) [[likely]] { stk[sp_idx - 1] = SCM::from_fixnum(r); DISPATCH(); }
            }
            SCM slow_r = slow_gcall(dec_b(insn), 1, a);
            RELOAD_STK();
            stk[sp_idx - 1] = slow_r;
            DISPATCH();
        }

        L_SUB1: {
            SCM a = stk[sp_idx - 1];
            if (a.is_fixnum() && VM_ARITH_GUARD(OP_SUB1)) [[likely]] {
                int64_t r = a.to_fixnum() - 1;
                if (SCM::fits_fixnum(r)) [[likely]] { stk[sp_idx - 1] = SCM::from_fixnum(r); DISPATCH(); }
            }
            SCM slow_r = slow_gcall(dec_b(insn), 1, a);
            RELOAD_STK();
            stk[sp_idx - 1] = slow_r;
            DISPATCH();
        }

        L_NUMEQ2: {
            SCM b = stk[sp_idx - 1], a = stk[sp_idx - 2];
            if (a.is_fixnum() && b.is_fixnum() && VM_ARITH_GUARD(OP_NUMEQ2)) [[likely]] {
                stk[sp_idx - 2] = SCM::from_bool(a == b);
                --sp_idx;
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 2, a, b);
            RELOAD_STK();
            stk[sp_idx - 2] = slow_r;
            --sp_idx;
            DISPATCH();
        }

        L_LT2: {
            SCM b = stk[sp_idx - 1], a = stk[sp_idx - 2];
            if (a.is_fixnum() && b.is_fixnum() && VM_ARITH_GUARD(OP_LT2)) [[likely]] {
                stk[sp_idx - 2] = SCM::from_bool(a.to_fixnum() < b.to_fixnum());
                --sp_idx;
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 2, a, b);
            RELOAD_STK();
            stk[sp_idx - 2] = slow_r;
            --sp_idx;
            DISPATCH();
        }

        L_LE2: {
            SCM b = stk[sp_idx - 1], a = stk[sp_idx - 2];
            if (a.is_fixnum() && b.is_fixnum() && VM_ARITH_GUARD(OP_LE2)) [[likely]] {
                stk[sp_idx - 2] = SCM::from_bool(a.to_fixnum() <= b.to_fixnum());
                --sp_idx;
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 2, a, b);
            RELOAD_STK();
            stk[sp_idx - 2] = slow_r;
            --sp_idx;
            DISPATCH();
        }

        L_GT2: {
            SCM b = stk[sp_idx - 1], a = stk[sp_idx - 2];
            if (a.is_fixnum() && b.is_fixnum() && VM_ARITH_GUARD(OP_GT2)) [[likely]] {
                stk[sp_idx - 2] = SCM::from_bool(a.to_fixnum() > b.to_fixnum());
                --sp_idx;
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 2, a, b);
            RELOAD_STK();
            stk[sp_idx - 2] = slow_r;
            --sp_idx;
            DISPATCH();
        }

        L_GE2: {
            SCM b = stk[sp_idx - 1], a = stk[sp_idx - 2];
            if (a.is_fixnum() && b.is_fixnum() && VM_ARITH_GUARD(OP_GE2)) [[likely]] {
                stk[sp_idx - 2] = SCM::from_bool(a.to_fixnum() >= b.to_fixnum());
                --sp_idx;
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 2, a, b);
            RELOAD_STK();
            stk[sp_idx - 2] = slow_r;
            --sp_idx;
            DISPATCH();
        }

        // ================================================================
        // Core Hot Data & Predicates (12 ops, GuardKind::Core)
        // ================================================================
        L_EQ: {
            SCM b = stk[sp_idx - 1], a = stk[sp_idx - 2];
            if (VM_CORE_GUARD(OP_EQ)) [[likely]] {
                bool eq = (a == b) || (is_keyword(a) && is_keyword(b) && as_obj<KeywordObj>(a)->symbol == as_obj<KeywordObj>(b)->symbol);
                stk[sp_idx - 2] = SCM::from_bool(eq);
                --sp_idx;
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 2, a, b);
            RELOAD_STK();
            stk[sp_idx - 2] = slow_r;
            --sp_idx;
            DISPATCH();
        }

        L_NULLP: {
            if (VM_CORE_GUARD(OP_NULLP)) [[likely]] {
                stk[sp_idx - 1] = SCM::from_bool(stk[sp_idx - 1].is_null());
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 1, stk[sp_idx - 1]);
            RELOAD_STK();
            stk[sp_idx - 1] = slow_r;
            DISPATCH();
        }

        L_PAIRP: {
            if (VM_CORE_GUARD(OP_PAIRP)) [[likely]] {
                stk[sp_idx - 1] = SCM::from_bool(is_pair(stk[sp_idx - 1]));
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 1, stk[sp_idx - 1]);
            RELOAD_STK();
            stk[sp_idx - 1] = slow_r;
            DISPATCH();
        }

        L_NOT: {
            if (VM_CORE_GUARD(OP_NOT)) [[likely]] {
                stk[sp_idx - 1] = SCM::from_bool(stk[sp_idx - 1].is_false());
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 1, stk[sp_idx - 1]);
            RELOAD_STK();
            stk[sp_idx - 1] = slow_r;
            DISPATCH();
        }

        L_CAR: {
            SCM x = stk[sp_idx - 1];
            if (is_pair(x) && VM_CORE_GUARD(OP_CAR)) [[likely]] {
                stk[sp_idx - 1] = car(x);
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 1, x);
            RELOAD_STK();
            stk[sp_idx - 1] = slow_r;
            DISPATCH();
        }

        L_CDR: {
            SCM x = stk[sp_idx - 1];
            if (is_pair(x) && VM_CORE_GUARD(OP_CDR)) [[likely]] {
                stk[sp_idx - 1] = cdr(x);
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 1, x);
            RELOAD_STK();
            stk[sp_idx - 1] = slow_r;
            DISPATCH();
        }

        L_CONS: {
            if (VM_CORE_GUARD(OP_CONS)) [[likely]] {
                sync_gc();
                SCM b = stk[sp_idx - 1], a = stk[sp_idx - 2];
                SCM p = v.heap().alloc_scm<PairObj>(a, b);
                RELOAD_STK();
                stk[sp_idx - 2] = p;
                --sp_idx;
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 2, stk[sp_idx - 2], stk[sp_idx - 1]);
            RELOAD_STK();
            stk[sp_idx - 2] = slow_r;
            --sp_idx;
            DISPATCH();
        }

        L_SET_CAR: {
            SCM val = stk[sp_idx - 1], p = stk[sp_idx - 2];
            if (is_pair(p) && VM_CORE_GUARD(OP_SET_CAR)) [[likely]] {
                set_car_raw(p, val);
                stk[sp_idx - 2] = SCM_UNSPECIFIED;
                --sp_idx;
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 2, p, val);
            RELOAD_STK();
            stk[sp_idx - 2] = slow_r;
            --sp_idx;
            DISPATCH();
        }

        L_SET_CDR: {
            SCM val = stk[sp_idx - 1], p = stk[sp_idx - 2];
            if (is_pair(p) && VM_CORE_GUARD(OP_SET_CDR)) [[likely]] {
                set_cdr_raw(p, val);
                stk[sp_idx - 2] = SCM_UNSPECIFIED;
                --sp_idx;
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 2, p, val);
            RELOAD_STK();
            stk[sp_idx - 2] = slow_r;
            --sp_idx;
            DISPATCH();
        }

        L_VEC_REF: {
            SCM idx = stk[sp_idx - 1], vec = stk[sp_idx - 2];
            if (is_vector(vec) && idx.is_fixnum() && VM_CORE_GUARD(OP_VEC_REF)) [[likely]] {
                int64_t k = idx.to_fixnum();
                auto* vo = as_obj<VectorObj>(vec);
                if (k >= 0 && static_cast<size_t>(k) < vo->elts.size()) [[likely]] {
                    stk[sp_idx - 2] = vo->elts[static_cast<size_t>(k)];
                    --sp_idx;
                    DISPATCH();
                }
            }
            SCM slow_r = slow_gcall(dec_b(insn), 2, vec, idx);
            RELOAD_STK();
            stk[sp_idx - 2] = slow_r;
            --sp_idx;
            DISPATCH();
        }

        L_VEC_SET: {
            SCM val = stk[sp_idx - 1], idx = stk[sp_idx - 2], vec = stk[sp_idx - 3];
            if (is_vector(vec) && idx.is_fixnum() && VM_CORE_GUARD(OP_VEC_SET)) [[likely]] {
                int64_t k = idx.to_fixnum();
                auto* vo = as_obj<VectorObj>(vec);
                if (k >= 0 && static_cast<size_t>(k) < vo->elts.size()) [[likely]] {
                    vo->elts.set(v.heap(), vo, static_cast<size_t>(k), val);
                    stk[sp_idx - 3] = SCM_UNSPECIFIED;
                    sp_idx -= 2;
                    DISPATCH();
                }
            }
            SCM slow_r = slow_gcall(dec_b(insn), 3, vec, idx, val);
            RELOAD_STK();
            stk[sp_idx - 3] = slow_r;
            sp_idx -= 2;
            DISPATCH();
        }

        L_VEC_LEN: {
            SCM x = stk[sp_idx - 1];
            if (is_vector(x) && VM_CORE_GUARD(OP_VEC_LEN)) [[likely]] {
                stk[sp_idx - 1] = SCM::from_fixnum(static_cast<int64_t>(as_obj<VectorObj>(x)->elts.size()));
                DISPATCH();
            }
            SCM slow_r = slow_gcall(dec_b(insn), 1, x);
            RELOAD_STK();
            stk[sp_idx - 1] = slow_r;
            DISPATCH();
        }
