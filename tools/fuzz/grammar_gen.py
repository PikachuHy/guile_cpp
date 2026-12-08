#!/usr/bin/env python3
"""True grammar-based random Scheme AST generator with guaranteed fuel-bounded termination.

Supports two modes:
  - guile (default): Full Guile 1.8.8 + JIT adversarial AST grammar (boxed locals, multi-level
    upvals, multiple mutable globals colliding with local/upval indices, loops, CFG diamonds,
    mutations, polymorphic hot->cold bailouts, catch/throw, call/cc, dynamic-wind, SRFI-1/arrays).
  - r5rs: Pure R5RS subset with exactness-tagged normalized output for 3-way differential testing
    against external Scheme implementations (Chez Scheme 10.4.1 / GNU Guile 1.8.8).
"""

from __future__ import annotations

import argparse
import dataclasses
import random
import sys
from typing import List, Optional, Tuple


# Numeric edge values safe in both Guile 1.8.8 and R5RS/Chez
R5RS_SMALL_INTS = ["0", "1", "-1", "2", "-2", "3", "-3", "4", "5", "7", "-7", "10", "-10", "16"]
R5RS_EDGE_NUMS = [
    "0", "1", "-1", "2", "-2", "3", "-3", "7", "-7",
    "0.0", "1.5", "-2.5", "0.5", "-0.5", "4.0", "-4.0",
    "1/2", "-1/2", "1/3", "-2/5", "3/2",
    "2305843009213693951",    # 2^61 - 1 (guile_cpp FIXNUM_MAX)
    "-2305843009213693952",   # -2^61    (guile_cpp FIXNUM_MIN)
    "2305843009213693952",    # 2^61     (bignum boundary)
    "18446744073709551616",   # 2^64
    "-18446744073709551617",  # -2^64 - 1
]

GUILE_EDGE_NUMS = R5RS_EDGE_NUMS + ["-0.0", "2+0i", "1+2i", "0-1i"]
SCALAR_POOL = ["0", "1", "-1", "2.5", "1/3", "#t", "#f", "'()", "'a", "'b", "\"ab\"", "#\\a"]


@dataclasses.dataclass
class Env:
    """Lexical/global variable environment tracked during grammar generation."""
    locals_: List[str]          # immutable or boxed local variables
    boxed: List[str]            # mutable (set!-targeted) local variables
    upvals: List[str]           # variables captured from enclosing lambdas
    globals_: List[str]         # top-level global variables
    mut_globals: List[str]      # top-level mutable globals (candidates for rebinding)
    vecs: List[str]             # known vector variables (length >= 4)
    pairs: List[str]            # known mutable pair variables
    funcs: List[Tuple[str, int, bool]]  # (name, arity, has_rest)
    in_tail: bool = False
    depth: int = 0

    def child(
        self,
        new_locals: Optional[List[str]] = None,
        new_boxed: Optional[List[str]] = None,
        new_vecs: Optional[List[str]] = None,
        new_pairs: Optional[List[str]] = None,
        new_funcs: Optional[List[Tuple[str, int, bool]]] = None,
        enter_lambda: bool = False,
        in_tail: Optional[bool] = None,
    ) -> "Env":
        if enter_lambda:
            next_upvals = list(dict.fromkeys(self.upvals + self.locals_ + self.boxed))
            next_locals = list(new_locals or [])
            next_boxed = list(new_boxed or [])
        else:
            next_upvals = list(self.upvals)
            next_locals = list(self.locals_) + list(new_locals or [])
            next_boxed = list(self.boxed) + list(new_boxed or [])
        return Env(
            locals_=next_locals,
            boxed=next_boxed,
            upvals=next_upvals,
            globals_=list(self.globals_),
            mut_globals=list(self.mut_globals),
            vecs=list(self.vecs) + list(new_vecs or []),
            pairs=list(self.pairs) + list(new_pairs or []),
            funcs=list(self.funcs) + list(new_funcs or []),
            in_tail=self.in_tail if in_tail is None else in_tail,
            depth=self.depth + 1,
        )

    def all_num_vars(self) -> List[str]:
        return self.locals_ + self.boxed + self.upvals + self.globals_


class GrammarGen:
    def __init__(self, seed: int, r5rs_only: bool = False, max_depth: int = 5):
        self.rng = random.Random(seed)
        self.seed = seed
        self.r5rs_only = r5rs_only
        self.max_depth = max_depth
        self.uid = 0
        self.fuel_var = "__fuzz_fuel"

    def fresh(self, prefix: str = "x") -> str:
        self.uid += 1
        return f"{prefix}{self.uid}"

    def pick_num_lit(self, exact_only: bool = False) -> str:
        if exact_only:
            return self.rng.choice(R5RS_SMALL_INTS)
        pool = R5RS_EDGE_NUMS if self.r5rs_only else GUILE_EDGE_NUMS
        if self.rng.random() < 0.65:
            return self.rng.choice(R5RS_SMALL_INTS)
        return self.rng.choice(pool)

    def pick_num_var(self, env: Env) -> Optional[str]:
        # Bias toward locals, boxed locals, upvals, and globals to force index overlap
        buckets = []
        if env.locals_:
            buckets.append((env.locals_, 3))
        if env.boxed:
            buckets.append((env.boxed, 3))
        if env.upvals:
            buckets.append((env.upvals, 3))
        if env.globals_:
            buckets.append((env.globals_, 3))
        if not buckets:
            return None
        choices = []
        for b, w in buckets:
            choices.extend([b] * w)
        return self.rng.choice(self.rng.choice(choices))

    def wrap_safe_int(self, expr: str) -> str:
        """Clamp arbitrary numeric result to small exact integer index in [0, 3]."""
        return f"(if (and (integer? {expr}) (exact? {expr})) (modulo (abs {expr}) 4) 0)"

    def gen_pred(self, env: Env, depth: int) -> str:
        if depth >= self.max_depth:
            a = self.pick_num_var(env) or self.pick_num_lit(exact_only=True)
            b = self.pick_num_lit(exact_only=True)
            op = self.rng.choice(["<", "<=", ">", ">=", "=", "eqv?", "equal?"])
            if self.r5rs_only and op in ("<", "<=", ">", ">=", "="):
                g = "number?" if op == "=" else "real?"
                return f"(and ({g} {a}) ({op} {a} {b}))"
            return f"({op} {a} {b})"

        kind = self.rng.choices(
            ["cmp", "unary_pred", "and_or", "not", "eq"],
            weights=[4, 2, 2, 1, 2],
            k=1,
        )[0]
        if kind == "cmp":
            op = self.rng.choice(["<", "<=", ">", ">=", "="])
            e1 = self.gen_expr(env, depth + 1, want_num=True)
            e2 = self.gen_expr(env, depth + 1, want_num=True)
            if self.r5rs_only:
                # Guard against complex numbers in ordering predicates; use let* for strict L->R eval order
                t1, t2 = self.fresh("p"), self.fresh("q")
                if op != "=":
                    return f"(let* (({t1} {e1}) ({t2} {e2})) (and (real? {t1}) (real? {t2}) ({op} {t1} {t2})))"
                return f"(let* (({t1} {e1}) ({t2} {e2})) (and (number? {t1}) (number? {t2}) ({op} {t1} {t2})))"
            return f"({op} {e1} {e2})"
        if kind == "unary_pred":
            op = self.rng.choice(["zero?", "positive?", "negative?", "integer?", "real?", "exact?", "inexact?", "pair?", "vector?", "boolean?", "null?"])
            e = self.gen_expr(env, depth + 1, want_num=op in ("zero?", "positive?", "negative?", "exact?", "inexact?"))
            if self.r5rs_only and op in ("zero?", "positive?", "negative?", "exact?", "inexact?"):
                t = self.fresh("u")
                guard = "real?" if op in ("positive?", "negative?") else "number?"
                return f"(let (({t} {e})) (and ({guard} {t}) ({op} {t})))"
            return f"({op} {e})"
        if kind == "and_or":
            op = self.rng.choice(["and", "or"])
            return f"({op} {self.gen_pred(env, depth + 1)} {self.gen_pred(env, depth + 1)})"
        if kind == "not":
            return f"(not {self.gen_pred(env, depth + 1)})"
        op = self.rng.choice(["eqv?", "equal?"])
        e1 = self.gen_expr(env, depth + 1, want_num=True)
        e2 = self.gen_expr(env, depth + 1, want_num=True)
        if self.r5rs_only:
            t1, t2 = self.fresh("e"), self.fresh("f")
            return f"(let* (({t1} {e1}) ({t2} {e2})) ({op} {t1} {t2}))"
        return f"({op} {e1} {e2})"

    def gen_leaf(self, env: Env, want_num: bool) -> str:
        r = self.rng.random()
        if r < 0.55:
            v = self.pick_num_var(env)
            if v is not None:
                return v
        if r < 0.72 and env.vecs:
            vec = self.rng.choice(env.vecs)
            idx = self.rng.randint(0, 3)
            return f"(vector-ref {vec} {idx})"
        if r < 0.84 and env.pairs:
            pr = self.rng.choice(env.pairs)
            acc = self.rng.choice(["car", "cdr"])
            return f"({acc} {pr})"
        if want_num or self.r5rs_only:
            return self.pick_num_lit()
        return self.rng.choice(SCALAR_POOL)

    def gen_expr(self, env: Env, depth: int = 0, want_num: bool = True) -> str:
        if depth >= self.max_depth or (depth >= 2 and self.rng.random() < 0.35):
            return self.gen_leaf(env, want_num)

        choices = [
            "arith_bin", "arith_un", "arith_var", "div_mod",
            "if", "cond", "case", "let", "let_star", "let_mut",
            "named_let", "do_loop", "lambda_app", "letrec_local",
            "begin_mut", "vec_op", "pair_op", "call_known", "values_op",
            "delay_force", "dynwind_callcc", "gcd_lcm_expt", "string_ops",
        ]
        weights = [
            8, 4, 4, 3,
            6, 3, 2, 5, 3, 5,
            4, 3, 4, 3,
            5, 4, 4, 5, 2,
            2, 2, 3, 2,
        ]
        if not self.r5rs_only:
            choices.extend(["catch_throw", "rebind_global", "callcc_escape", "bitwise_op", "hash_op", "fluid_op", "gc_stress"])
            weights.extend([2, 3, 2, 3, 2, 2, 1])

        kind = self.rng.choices(choices, weights=weights, k=1)[0]

        if kind == "arith_bin":
            op = self.rng.choice(["+", "-", "*", "min", "max"])
            e1 = self.gen_expr(env, depth + 1, want_num=True)
            # Avoid exponential bignum squaring (x * x)^k inside loops
            e2 = self.pick_num_lit(exact_only=True) if op == "*" else self.gen_expr(env, depth + 1, want_num=True)
            if self.r5rs_only:
                t1, t2 = self.fresh("a"), self.fresh("b")
                g = "real?" if op in ("min", "max") else "number?"
                return f"(let* (({t1} {e1}) ({t2} {e2})) (if (and ({g} {t1}) ({g} {t2})) ({op} {t1} {t2}) 0))"
            return f"({op} {e1} {e2})"

        if kind == "arith_var":
            op = self.rng.choice(["+", "-", "min", "max"])
            arity = self.rng.choice([1, 3, 4])
            args = [self.gen_expr(env, depth + 1, want_num=True) for _ in range(arity)]
            if self.r5rs_only:
                temps = [self.fresh("m") for _ in range(arity)]
                g = "real?" if op in ("min", "max") else "number?"
                binds = " ".join(f"({t} {a})" for t, a in zip(temps, args))
                checks = " ".join(f"({g} {t})" for t in temps)
                return f"(let* ({binds}) (if (and {checks}) ({op} {' '.join(temps)}) 0))"
            return f"({op} {' '.join(args)})"

        if kind == "arith_un":
            if self.r5rs_only:
                op = self.rng.choice(["-", "abs", "floor", "ceiling", "truncate", "round"])
                e = self.gen_expr(env, depth + 1, want_num=True)
                t = self.fresh("u")
                # In R5RS mode avoid (abs -0.0) since Guile 1.8.8 preserves -0.0 while Chez returns +0.0
                if op == "abs":
                    return f"(let (({t} {e})) (if (and (real? {t}) (not (= {t} 0))) (abs {t}) 0))"
                g = "number?" if op == "-" else "real?"
                return f"(let (({t} {e})) (if ({g} {t}) ({op} {t}) 0))"
            op = self.rng.choice(["-", "abs", "1+", "1-"])
            return f"({op} {self.gen_expr(env, depth + 1, want_num=True)})"

        if kind == "div_mod":
            op = self.rng.choice(["quotient", "remainder", "modulo", "/"])
            e1 = self.gen_expr(env, depth + 1, want_num=True)
            denom = self.rng.choice(["1", "2", "-2", "3", "-3", "5", "7"] + ([] if self.r5rs_only else ["0", "0.0"]))
            if self.r5rs_only:
                t = self.fresh("d")
                if op == "/":
                    return f"(let (({t} {e1})) (if (number? {t}) (/ {t} {denom}) 0))"
                return f"(let (({t} {e1})) (if (and (integer? {t}) (exact? {t})) ({op} {t} {denom}) 0))"
            return f"({op} {e1} {denom})"

        if kind == "if":
            c = self.gen_pred(env, depth + 1)
            th = self.gen_expr(env, depth + 1, want_num=want_num)
            el = self.gen_expr(env, depth + 1, want_num=want_num)
            return f"(if {c} {th} {el})"

        if kind == "cond":
            c1 = self.gen_pred(env, depth + 1)
            e1 = self.gen_expr(env, depth + 1, want_num=want_num)
            c2 = self.gen_pred(env, depth + 1)
            e2 = self.gen_expr(env, depth + 1, want_num=want_num)
            el = self.gen_expr(env, depth + 1, want_num=want_num)
            return f"(cond ({c1} {e1}) ({c2} {e2}) (else {el}))"

        if kind == "case":
            key_e = self.gen_expr(env, depth + 1, want_num=True)
            e1 = self.gen_expr(env, depth + 1, want_num=want_num)
            e2 = self.gen_expr(env, depth + 1, want_num=want_num)
            el = self.gen_expr(env, depth + 1, want_num=want_num)
            return f"(case {key_e} ((0 1 2) {e1}) ((-1 -2 3) {e2}) (else {el}))"

        if kind == "let":
            k = self.rng.randint(1, 3)
            names = [self.fresh("l") for _ in range(k)]
            vals = [self.gen_expr(env, depth + 1, want_num=True) for _ in range(k)]
            cenv = env.child(new_locals=names)
            body = self.gen_expr(cenv, depth + 1, want_num=want_num)
            if self.r5rs_only:
                # Strict L->R evaluation via temp let* so R5RS eval order is 100% deterministic
                tmps = [self.fresh("lt") for _ in range(k)]
                tbinds = " ".join(f"({t} {v})" for t, v in zip(tmps, vals))
                nbinds = " ".join(f"({n} {t})" for n, t in zip(names, tmps))
                return f"(let* ({tbinds}) (let ({nbinds}) {body}))"
            binds = " ".join(f"({n} {v})" for n, v in zip(names, vals))
            return f"(let ({binds}) {body})"

        if kind == "let_star":
            k = self.rng.randint(2, 3)
            binds = []
            cenv = env
            for _ in range(k):
                n = self.fresh("ls")
                v = self.gen_expr(cenv, depth + 1, want_num=True)
                binds.append(f"({n} {v})")
                cenv = cenv.child(new_locals=[n])
            body = self.gen_expr(cenv, depth + 1, want_num=want_num)
            return f"(let* ({' '.join(binds)}) {body})"

        if kind == "let_mut":
            # Mutable boxed local variable + optional inner closure capturing it!
            n1 = self.fresh("bx")
            n2 = self.fresh("lv")
            v1 = self.gen_expr(env, depth + 1, want_num=True)
            v2 = self.gen_expr(env, depth + 1, want_num=True)
            cenv = env.child(new_locals=[n2], new_boxed=[n1])
            upd = self.gen_expr(cenv, depth + 2, want_num=True)
            if self.rng.random() < 0.55:
                # Capture boxed local in a closure and invoke it!
                cl = self.fresh("cf")
                arg = self.fresh("ca")
                cl_env = cenv.child(new_locals=[arg], enter_lambda=True)
                cl_upd = self.gen_expr(cl_env, depth + 2, want_num=True)
                tail = self.gen_expr(cenv, depth + 1, want_num=want_num)
                let_kw = "let*" if self.r5rs_only else "let"
                return (
                    f"({let_kw} (({n1} {v1}) ({n2} {v2}))\n"
                    f"  (let (({cl} (lambda ({arg}) (set! {n1} {cl_upd}) {n1})))\n"
                    f"    (set! {n1} {upd})\n"
                    f"    ({cl} {n2})\n"
                    f"    {tail}))"
                )
            tail = self.gen_expr(cenv, depth + 1, want_num=want_num)
            let_kw = "let*" if self.r5rs_only else "let"
            return f"({let_kw} (({n1} {v1}) ({n2} {v2})) (set! {n1} {upd}) {tail})"

        if kind == "named_let":
            lp = self.fresh("lp")
            iv = self.fresh("i")
            acc = self.fresh("acc")
            limit = self.rng.choice([3, 6, 12, 22])
            init_acc = self.gen_expr(env, depth + 2, want_num=True)
            cenv = env.child(new_locals=[iv, acc])
            step_val = self.gen_expr(cenv, depth + 2, want_num=True)
            # Optional global read/mutation inside loop body to stress LICM & guard elision
            extra = ""
            if env.vecs and self.rng.random() < 0.4:
                vec = self.rng.choice(env.vecs)
                extra = f"(vector-set! {vec} (modulo {iv} 4) {acc}) "
            return (
                f"(let {lp} (({iv} 0) ({acc} {init_acc}))\n"
                f"  (if (or (>= {iv} {limit}) (<= {self.fuel_var} 0))\n"
                f"      {acc}\n"
                f"      (begin (set! {self.fuel_var} (- {self.fuel_var} 1)) {extra}({lp} (+ {iv} 1) {step_val}))))"
            )

        if kind == "do_loop":
            iv = self.fresh("di")
            acc = self.fresh("da")
            limit = self.rng.choice([3, 8, 16])
            init_acc = self.gen_expr(env, depth + 2, want_num=True)
            cenv = env.child(new_locals=[iv, acc])
            next_acc = self.gen_expr(cenv, depth + 2, want_num=True)
            return (
                f"(do (({iv} 0 (+ {iv} 1)) ({acc} {init_acc} {next_acc}))\n"
                f"    ((or (>= {iv} {limit}) (<= {self.fuel_var} 0)) {acc})\n"
                f"  (set! {self.fuel_var} (- {self.fuel_var} 1)))"
            )

        if kind == "lambda_app":
            arity = self.rng.randint(1, 3)
            has_rest = self.rng.random() < 0.25
            params = [self.fresh("p") for _ in range(arity)]
            rest_p = self.fresh("r") if has_rest else None
            lam_locals = params  # keep rest_p out of numeric locals so R5RS mode stays well-typed
            lam_env = env.child(new_locals=lam_locals, enter_lambda=True)
            body = self.gen_expr(lam_env, depth + 1, want_num=want_num)
            if rest_p:
                body = f"(let ((__rlen (length {rest_p}))) (if (number? {body}) (+ {body} __rlen) __rlen))" if self.r5rs_only else f"(begin (length {rest_p}) {body})"
                formals = f"({' '.join(params)} . {rest_p})"
                n_call = arity + self.rng.randint(0, 2)
            else:
                formals = f"({' '.join(params)})"
                n_call = arity
            call_args = [self.gen_expr(env, depth + 2, want_num=True) for _ in range(n_call)]
            if self.r5rs_only:
                tmps = [self.fresh("la") for _ in range(n_call)]
                tbinds = " ".join(f"({t} {a})" for t, a in zip(tmps, call_args))
                if self.rng.random() < 0.25:
                    return f"(let* ({tbinds}) (apply (lambda {formals} {body}) (list {' '.join(tmps)})))"
                return f"(let* ({tbinds}) ((lambda {formals} {body}) {' '.join(tmps)}))"
            if self.rng.random() < 0.25:
                return f"(apply (lambda {formals} {body}) (list {' '.join(call_args)}))"
            return f"((lambda {formals} {body}) {' '.join(call_args)})"

        if kind == "letrec_local":
            f1 = self.fresh("rf")
            f2 = self.fresh("rg")
            a1 = self.fresh("ra")
            a2 = self.fresh("rb")
            env1 = env.child(new_locals=[a1], enter_lambda=True)
            env2 = env.child(new_locals=[a2], enter_lambda=True)
            base1 = self.gen_expr(env1, depth + 2, want_num=True)
            base2 = self.gen_expr(env2, depth + 2, want_num=True)
            n0 = self.rng.randint(2, 6)
            return (
                f"(letrec (({f1} (lambda ({a1})\n"
                f"                 (if (or (<= {a1} 0) (<= {self.fuel_var} 0))\n"
                f"                     {base1}\n"
                f"                     (begin (set! {self.fuel_var} (- {self.fuel_var} 1)) ({f2} (- {a1} 1))))))\n"
                f"         ({f2} (lambda ({a2})\n"
                f"                 (if (or (<= {a2} 0) (<= {self.fuel_var} 0))\n"
                f"                     {base2}\n"
                f"                     (begin (set! {self.fuel_var} (- {self.fuel_var} 1)) ({f1} (- {a2} 1)))))))\n"
                f"  ({f1} {n0}))"
            )

        if kind == "begin_mut":
            stmts = []
            if env.boxed and self.rng.random() < 0.6:
                bx = self.rng.choice(env.boxed)
                stmts.append(f"(set! {bx} {self.gen_expr(env, depth + 2, want_num=True)})")
            if env.mut_globals and self.rng.random() < 0.5:
                mg = self.rng.choice(env.mut_globals)
                stmts.append(f"(set! {mg} {self.gen_expr(env, depth + 2, want_num=True)})")
            if env.vecs and self.rng.random() < 0.5:
                vec = self.rng.choice(env.vecs)
                idx = self.rng.randint(0, 3)
                stmts.append(f"(vector-set! {vec} {idx} {self.gen_expr(env, depth + 2, want_num=True)})")
            if env.pairs and self.rng.random() < 0.5:
                pr = self.rng.choice(env.pairs)
                mut = self.rng.choice(["set-car!", "set-cdr!"])
                stmts.append(f"({mut} {pr} {self.gen_expr(env, depth + 2, want_num=True)})")
            stmts.append(self.gen_expr(env, depth + 1, want_num=want_num))
            return f"(begin {' '.join(stmts)})"

        if kind == "vec_op":
            v = self.fresh("v")
            e0 = self.gen_expr(env, depth + 2, want_num=True)
            e1 = self.gen_expr(env, depth + 2, want_num=True)
            cenv = env.child(new_vecs=[v])
            idx = self.rng.randint(0, 3)
            body = self.gen_expr(cenv, depth + 1, want_num=want_num)
            if self.r5rs_only:
                t0, t1 = self.fresh("ve"), self.fresh("vf")
                return f"(let* (({t0} {e0}) ({t1} {e1}) ({v} (vector {t0} {t1} 2 3))) (vector-set! {v} {idx} {t0}) {body})"
            return f"(let (({v} (vector {e0} {e1} 2 3))) (vector-set! {v} {idx} {e0}) {body})"

        if kind == "pair_op":
            p = self.fresh("pr")
            e0 = self.gen_expr(env, depth + 2, want_num=True)
            e1 = self.gen_expr(env, depth + 2, want_num=True)
            cenv = env.child(new_pairs=[p])
            body = self.gen_expr(cenv, depth + 1, want_num=want_num)
            if self.r5rs_only:
                t0, t1 = self.fresh("pe"), self.fresh("pf")
                return f"(let* (({t0} {e0}) ({t1} {e1}) ({p} (cons {t0} {t1}))) (set-car! {p} {t1}) {body})"
            return f"(let (({p} (cons {e0} {e1}))) (set-car! {p} {e1}) {body})"

        if kind == "call_known" and env.funcs:
            fname, farity, frest = self.rng.choice(env.funcs)
            n_args = farity + (self.rng.randint(0, 2) if frest else 0)
            args = [self.gen_expr(env, depth + 2, want_num=True) for _ in range(n_args)]
            if self.r5rs_only:
                tmps = [self.fresh("ca") for _ in range(n_args)]
                tbinds = " ".join(f"({t} {a})" for t, a in zip(tmps, args))
                return f"(if (> {self.fuel_var} 0) (begin (set! {self.fuel_var} (- {self.fuel_var} 1)) (let* ({tbinds}) ({fname} {' '.join(tmps)}))) 0)"
            return f"(if (> {self.fuel_var} 0) (begin (set! {self.fuel_var} (- {self.fuel_var} 1)) ({fname} {' '.join(args)})) 0)"

        if kind == "values_op":
            v1 = self.gen_expr(env, depth + 2, want_num=True)
            v2 = self.gen_expr(env, depth + 2, want_num=True)
            a, b = self.fresh("va"), self.fresh("vb")
            cenv = env.child(new_locals=[a, b], enter_lambda=True)
            body = self.gen_expr(cenv, depth + 2, want_num=want_num)
            if self.r5rs_only:
                t1, t2 = self.fresh("vt"), self.fresh("vu")
                return f"(call-with-values (lambda () (let* (({t1} {v1}) ({t2} {v2})) (values {t1} {t2}))) (lambda ({a} {b}) {body}))"
            return f"(call-with-values (lambda () (values {v1} {v2})) (lambda ({a} {b}) {body}))"

        if kind == "delay_force":
            p = self.fresh("pr")
            r1 = self.fresh("f1")
            r2 = self.fresh("f2")
            e1 = self.gen_expr(env, depth + 2, want_num=True)
            return (
                f"(let (({p} (delay {e1}))) "
                f"(let* (({r1} (force {p})) ({r2} (force {p}))) "
                f"(if (and (number? {r1}) (number? {r2})) (+ {r1} {r2}) 0)))"
            )

        if kind == "dynwind_callcc":
            k = self.fresh("dk")
            cnt = self.fresh("dc")
            saved = self.fresh("sk")
            res = self.fresh("dr")
            v1 = self.gen_expr(env, depth + 2, want_num=True)
            # Multi-shot (2-shot) call/cc + dynamic-wind inside a fuel guard
            if self.rng.random() < 0.45:
                return (
                    f"(let (({cnt} 0) ({saved} #f)) "
                    f"(let (({res} (dynamic-wind "
                    f"(lambda () (set! {cnt} (+ {cnt} 1))) "
                    f"(lambda () (call-with-current-continuation (lambda ({k}) (set! {saved} {k}) {v1}))) "
                    f"(lambda () (set! {cnt} (+ {cnt} 10)))))) "
                    f"(if (and {saved} (< {cnt} 15) (> {self.fuel_var} 0)) "
                    f"(begin (set! {self.fuel_var} (- {self.fuel_var} 1)) ({saved} {cnt})) "
                    f"(if (number? {res}) (+ {res} {cnt}) {cnt}))))"
                )
            c = self.gen_pred(env, depth + 2)
            v2 = self.gen_expr(env, depth + 2, want_num=True)
            return (
                f"(let (({cnt} 0)) "
                f"(let (({res} (call-with-current-continuation (lambda ({k}) "
                f"(dynamic-wind "
                f"(lambda () (set! {cnt} (+ {cnt} 3))) "
                f"(lambda () (if {c} ({k} {v1}) {v2})) "
                f"(lambda () (set! {cnt} (+ {cnt} 7)))))))) "
                f"(if (number? {res}) (+ {res} {cnt}) {cnt})))"
            )

        if kind == "gcd_lcm_expt":
            sub = self.rng.choice(["gcd", "lcm", "expt", "num_den", "ex_inex"])
            e1 = self.gen_expr(env, depth + 2, want_num=True)
            t1 = self.fresh("nt")
            if sub in ("gcd", "lcm"):
                e2 = self.pick_num_lit(exact_only=True)
                # Use exact integers only so Guile 1.8.8 & Chez agree identically
                return (
                    f"(let (({t1} {e1})) "
                    f"(if (and (integer? {t1}) (exact? {t1}) (< (abs {t1}) 1000000000)) "
                    f"({sub} {t1} {e2}) 1))"
                )
            if sub == "expt":
                exp_v = self.rng.choice(["-2", "-1", "0", "1", "2", "3", "4"])
                return (
                    f"(let (({t1} {e1})) "
                    f"(if (and (integer? {t1}) (exact? {t1}) (not (= {t1} 0)) (< (abs {t1}) 1000)) "
                    f"(expt {t1} {exp_v}) 1))"
                )
            if sub == "num_den":
                return (
                    f"(let (({t1} {e1})) "
                    f"(if (and (rational? {t1}) (exact? {t1})) "
                    f"(+ (numerator {t1}) (denominator {t1})) 1))"
                )
            return (
                f"(let (({t1} {e1})) "
                f"(if (and (real? {t1}) (exact? {t1})) "
                f"(inexact->exact (exact->inexact {t1})) 0))"
            )

        if kind == "string_ops":
            s = self.fresh("st")
            t = self.fresh("sc")
            e1 = self.gen_expr(env, depth + 2, want_num=True)
            return (
                f"(let* (({s} (string-copy \"abcde\")) ({t} {e1})) "
                f"(string-set! {s} 2 #\\Z) "
                f"(let ((__sub (string-append (substring {s} 1 4) \"xy\"))) "
                f"(+ (string-length __sub) (char->integer (string-ref __sub 1)) "
                f"(if (and (integer? {t}) (exact? {t})) (modulo {t} 7) 0))))"
            )

        if kind == "catch_throw" and not self.r5rs_only:
            tag = self.rng.choice(["'g-err", "'g-esc"])
            v1 = self.gen_expr(env, depth + 2, want_num=True)
            v2 = self.gen_expr(env, depth + 2, want_num=True)
            c = self.gen_pred(env, depth + 2)
            return f"(catch {tag} (lambda () (if {c} (throw {tag} {v1}) {v2})) (lambda (k x) x))"

        if kind == "rebind_global" and not self.r5rs_only and env.mut_globals:
            # Classic optimizer hazard: read local/upval + global, rebind global, read again!
            mg = self.rng.choice(env.mut_globals)
            v_new = self.gen_expr(env, depth + 2, want_num=True)
            v_after = self.gen_expr(env, depth + 2, want_num=True)
            t = self.fresh("gb")
            return f"(let (({t} {mg})) (set! {mg} {v_new}) (let ((__r {v_after})) (if (and (number? {t}) (number? __r)) (+ {t} __r) __r)))"

        if kind == "callcc_escape" and not self.r5rs_only:
            k = self.fresh("k")
            v1 = self.gen_expr(env, depth + 2, want_num=True)
            v2 = self.gen_expr(env, depth + 2, want_num=True)
            c = self.gen_pred(env, depth + 2)
            return f"(call-with-current-continuation (lambda ({k}) (if {c} ({k} {v1}) {v2})))"

        if kind == "bitwise_op" and not self.r5rs_only:
            t1 = self.fresh("bw")
            e1 = self.gen_expr(env, depth + 2, want_num=True)
            op = self.rng.choice(["logand", "logior", "logxor", "lognot", "ash", "integer-length", "logcount"])
            if op in ("lognot", "integer-length", "logcount"):
                return f"(let (({t1} {e1})) (if (and (integer? {t1}) (exact? {t1})) ({op} {t1}) 0))"
            if op == "ash":
                sh = self.rng.choice(["-8", "-1", "0", "1", "5", "17", "32"])
                return f"(let (({t1} {e1})) (if (and (integer? {t1}) (exact? {t1}) (< (abs {t1}) 1000000000000)) (ash {t1} {sh}) 0))"
            mask = self.pick_num_lit(exact_only=True)
            return f"(let (({t1} {e1})) (if (and (integer? {t1}) (exact? {t1})) ({op} {t1} {mask}) 0))"

        if kind == "hash_op" and not self.r5rs_only:
            ht = self.fresh("ht")
            v1 = self.gen_expr(env, depth + 2, want_num=True)
            v2 = self.gen_expr(env, depth + 2, want_num=True)
            return (
                f"(let (({ht} (make-hash-table 7))) "
                f"(hashq-set! {ht} 'k1 {v1}) "
                f"(hashv-set! {ht} 42 {v2}) "
                f"(let ((__a (hashq-ref {ht} 'k1 0)) (__b (hashv-ref {ht} 42 0))) "
                f"(hashq-remove! {ht} 'k1) "
                f"(if (and (number? __a) (number? __b)) (+ __a __b) 0)))"
            )

        if kind == "fluid_op" and not self.r5rs_only:
            fl = self.fresh("fl")
            v1 = self.gen_expr(env, depth + 2, want_num=True)
            v2 = self.gen_expr(env, depth + 2, want_num=True)
            return (
                f"(let (({fl} (make-fluid))) "
                f"(fluid-set! {fl} {v1}) "
                f"(with-fluid* {fl} {v2} (lambda () (fluid-ref {fl}))))"
            )

        if kind == "gc_stress" and not self.r5rs_only:
            e1 = self.gen_expr(env, depth + 2, want_num=True)
            e2 = self.gen_expr(env, depth + 2, want_num=True)
            t1 = self.fresh("gc")
            return (
                f"(let (({t1} {e1})) "
                f"(if (> __fuzz_gc 0) (begin (set! __fuzz_gc (- __fuzz_gc 1)) (gc))) "
                f"(let ((__r {e2})) (if (and (number? {t1}) (number? __r)) (+ {t1} __r) {t1})))"
            )

        return self.gen_leaf(env, want_num)

    def generate(self) -> str:
        # 1. Declare multiple top-level globals (including mutable globals & vectors/pairs)
        n_globals = self.rng.randint(3, 5)
        mut_globals = [f"g{i}" for i in range(n_globals)]
        top_vecs = ["gv0", "gv1"]
        top_pairs = ["gp0"]

        defs: List[str] = []
        defs.append(f"(define {self.fuel_var} 400)")
        if not self.r5rs_only:
            defs.append("(define __fuzz_gc 4)")
        for i, g in enumerate(mut_globals):
            defs.append(f"(define {g} {self.pick_num_lit(exact_only=True)})")
        defs.append("(define gv0 (vector 1 2 3 4))")
        defs.append("(define gv1 (vector -1 0 5 7))")
        defs.append("(define gp0 (cons 10 20))")

        # 2. Generate 4..6 mutually-referable functions with varied arity, boxed locals, upvals, loops
        n_fns = self.rng.randint(4, 6)
        fn_sigs: List[Tuple[str, int, bool]] = []
        for i in range(n_fns):
            arity = self.rng.randint(1, 3)
            has_rest = (i == n_fns - 1) and (self.rng.random() < 0.5)
            fn_sigs.append((f"fn{i}", arity, has_rest))

        base_env = Env(
            locals_=[],
            boxed=[],
            upvals=[],
            globals_=list(mut_globals),
            mut_globals=list(mut_globals),
            vecs=list(top_vecs),
            pairs=list(top_pairs),
            funcs=list(fn_sigs),
        )

        for fname, arity, has_rest in fn_sigs:
            params = [self.fresh("a") for _ in range(arity)]
            rest_p = self.fresh("rest") if has_rest else None
            # Deliberately include 1..2 boxed local variables at index 0..1 to allow
            # natural index overlap with globals[0..1] and upvals[0..1]!
            n_box = self.rng.randint(1, 2)
            box_vars = [self.fresh("mb") for _ in range(n_box)]
            fenv = base_env.child(
                new_locals=params,
                new_boxed=box_vars,
                enter_lambda=True,
            )
            body = self.gen_expr(fenv, depth=0, want_num=True)
            box_binds = " ".join(f"({bv} {self.pick_num_lit(exact_only=True)})" for bv in box_vars)
            formals = f"({' '.join(params)} . {rest_p})" if rest_p else f"({' '.join(params)})"
            defs.append(
                f"(define ({fname} . __args_ign) 0)"  # placeholder overwritten below for mutual recursion
            )
            defs.pop()
            if has_rest:
                defs.append(
                    f"(define {fname}\n"
                    f"  (lambda {formals}\n"
                    f"    (let ({box_binds})\n"
                    f"      {body})))"
                )
            else:
                defs.append(
                    f"(define ({fname} {' '.join(params)})\n"
                    f"  (let ({box_binds})\n"
                    f"    {body}))"
                )

        # 3. Generate hot-loop + post-warmup mutation/type-change driver calls for every function
        calls: List[str] = []
        for idx, (fname, arity, has_rest) in enumerate(fn_sigs):
            warm_iters = self.rng.choice([12, 22, 30])
            warm_args = " ".join(f"(+ i {k})" for k in range(arity))
            if has_rest:
                warm_args += " 1 2"
            cold_args_list = [self.pick_num_lit() for _ in range(arity)]
            if has_rest:
                cold_args_list.append(self.pick_num_lit())
            cold_args = " ".join(cold_args_list)
            # Rebind a global mid-driver to catch stale global cache / elided epoch guards!
            rebind_g = mut_globals[idx % len(mut_globals)]
            rebind_v = self.pick_num_lit(exact_only=True)
            gc_reset = "  (set! __fuzz_gc 4)\n" if not self.r5rs_only else ""
            call = (
                f"(begin\n"
                f"  (set! {self.fuel_var} 400)\n"
                f"{gc_reset}"
                f"  (let loop ((i 0) (acc 0))\n"
                f"    (if (= i {warm_iters})\n"
                f"        (begin\n"
                f"          (set! {rebind_g} {rebind_v})\n"
                f"          (let ((r-after ({fname} {cold_args})))\n"
                f"            (list acc r-after {rebind_g} (vector->list gv0) (car gp0) (cdr gp0))))\n"
                f"        (let ((r ({fname} {warm_args})))\n"
                f"          (loop (+ i 1) (if (and (number? r) (number? acc)) (+ acc (if (real? r) (if (= r r) r 0) 1)) acc))))))"
            )
            calls.append(call)

        return self._wrap_harness(defs, calls)

    def _wrap_harness(self, defs: List[str], calls: List[str]) -> str:
        if self.r5rs_only:
            # Strict R5RS harness compatible with BOTH guile_cpp and Chez Scheme 10.4.1!
            lines = [
                f";; Auto-generated R5RS Grammar AST seed={self.seed}",
                "(define (fuzz-norm x)",
                "  (cond",
                "    ((and (number? x) (real? x) (inexact? x) (not (= x x))) '(inexact nan))",
                "    ((and (number? x) (real? x) (inexact? x) (= x 0.0)) '(inexact zero))",
                "    ((and (number? x) (real? x) (inexact? x) (> (abs x) 1e100)) '(inexact huge))",
                "    ((and (number? x) (real? x) (inexact? x))",
                "     (if (> (abs x) 1e9)",
                "         (list 'inexact-big (inexact->exact (round (/ x (expt 10.0 (- (floor (/ (log (abs x)) (log 10.0))) 5))))))",
                "         (list 'inexact (inexact->exact (round (* x 100000))))))",
                "    ((and (number? x) (not (real? x)))",
                "     (list 'complex (fuzz-norm (real-part x)) (fuzz-norm (imag-part x))))",
                "    ((and (number? x) (exact? x)) (list 'exact x))",
                "    ((pair? x) (cons (fuzz-norm (car x)) (fuzz-norm (cdr x))))",
                "    ((vector? x) (list->vector (map fuzz-norm (vector->list x))))",
                "    (else x)))",
                "(define (fuzz-emit tag val)",
                "  (write (list tag (fuzz-norm val)))",
                "  (newline))",
                "",
            ]
            lines.extend(defs)
            lines.append("")
            for i, c in enumerate(calls):
                lines.append(f"(fuzz-emit 'gcase-{i} {c})")
            return "\n".join(lines) + "\n"

        # Full Guile harness (catches exceptions + preserves -0.0/exactness distinctions)
        lines = [
            f";; Auto-generated Guile Grammar AST seed={self.seed}",
            "(define fuzz-out",
            "  (let ((w write) (nl newline) (c catch) (e? eqv?) (r? real?) (n? number?)"
            "        (ex? exact?) (inex? inexact?) (p? pair?) (v? vector?) (l list)"
            "        (m map) (v->l vector->list) (l->v list->vector))",
            "    (define (norm x)",
            "      (cond ((and (r? x) (inex? x) (e? x -0.0)) '(inexact neg-zero))",
            "            ((and (r? x) (inex? x) (e? x 0.0)) '(inexact pos-zero))",
            "            ((and (r? x) (inex? x) (not (= x x))) '(inexact nan))",
            "            ((and (n? x) (ex? x)) (l 'exact x))",
            "            ((and (n? x) (inex? x)) (l 'inexact x))",
            "            ((p? x) (cons (norm (car x)) (norm (cdr x))))",
            "            ((v? x) (l->v (m norm (v->l x))))",
            "            (else x)))",
            "    (lambda (tag thunk)",
            "      (w (l tag (c #t (lambda () (l 'ok (norm (thunk)))) (lambda (k . _) (l 'error k)))))",
            "      (nl))))",
            "",
        ]
        lines.extend(defs)
        lines.append("")
        for i, c in enumerate(calls):
            lines.append(f"(fuzz-out 'gcase-{i} (lambda () {c}))")
        return "\n".join(lines) + "\n"


def main() -> None:
    ap = argparse.ArgumentParser(description="Fuel-bounded grammar-based random Scheme AST generator")
    ap.add_argument("seed", type=int)
    ap.add_argument("--r5rs-only", action="store_true", help="Emit strict R5RS subset for external Scheme oracles")
    ap.add_argument("--max-depth", type=int, default=5)
    args = ap.parse_args()
    sys.stdout.write(GrammarGen(args.seed, r5rs_only=args.r5rs_only, max_depth=args.max_depth).generate())


if __name__ == "__main__":
    main()
