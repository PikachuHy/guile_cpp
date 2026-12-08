#!/usr/bin/env python3
"""Type-directed Scheme program generator for differential fuzzing (Bytecode VM vs ARM64 JIT)."""

import argparse
import random
import sys


NUM_POOL = [
    "0", "1", "-1", "2", "-2", "3", "7", "-7", "16", "-16",
    "0.0", "-0.0", "1.5", "-2.5", "1/3", "-2/5", "2+0i",
    "2305843009213693951",   # 2^61 - 1 (max 62-bit signed fixnum)
    "-2305843009213693952",  # -2^61
    "2305843009213693952",   # 2^61 (bignum boundary)
    "18446744073709551616",  # 2^64
    "-18446744073709551617", # -2^64 - 1
]

SMALL_INTS = ["0", "1", "-1", "2", "-2", "3", "4", "5", "-3", "10"]

SCALAR_POOL = NUM_POOL + ["#t", "#f", "'()", "'sym", "\"ab\"", "#\\a"]


class Gen:
    def __init__(self, seed: int):
        self.rng = random.Random(seed)
        self.seed = seed
        self.uid = 0

    def fresh(self, prefix: str = "v") -> str:
        self.uid += 1
        return f"{prefix}{self.uid}"

    def num_expr(self, env, depth: int = 0) -> str:
        if depth >= 3 or (depth >= 1 and self.rng.random() < 0.45):
            if env and self.rng.random() < 0.55:
                return self.rng.choice(env)
            return self.rng.choice(NUM_POOL if self.rng.random() < 0.4 else SMALL_INTS)
        kind = self.rng.choice(["bin", "un", "if", "let", "minmax", "div"])
        if kind == "bin":
            op = self.rng.choice(["+", "-", "*"])
            return f"({op} {self.num_expr(env, depth + 1)} {self.num_expr(env, depth + 1)})"
        if kind == "un":
            op = self.rng.choice(["-", "abs", "1+", "1-"])
            return f"({op} {self.num_expr(env, depth + 1)})"
        if kind == "minmax":
            op = self.rng.choice(["min", "max"])
            return f"({op} {self.num_expr(env, depth + 1)} {self.num_expr(env, depth + 1)})"
        if kind == "div":
            op = self.rng.choice(["/", "quotient", "remainder"])
            denom = self.rng.choice(["1", "2", "-2", "3", "0", "0.0", "-0.0"])
            return f"({op} {self.num_expr(env, depth + 1)} {denom})"
        if kind == "if":
            cmp_op = self.rng.choice(["<", "<=", ">", ">=", "=", "eqv?"])
            cond = f"({cmp_op} {self.num_expr(env, depth + 1)} {self.num_expr(env, depth + 1)})"
            return f"(if {cond} {self.num_expr(env, depth + 1)} {self.num_expr(env, depth + 1)})"
        var = self.fresh("x")
        val = self.num_expr(env, depth + 1)
        body = self.num_expr(env + [var], depth + 1)
        return f"(let (({var} {val})) {body})"

    def gen_hot_bailout_fn(self) -> tuple[str, str]:
        """Hot numeric function called N times with fixnums, then last call changes type (bailout)."""
        fn = self.fresh("hot")
        a, b = self.fresh("a"), self.fresh("b")
        use_side_effect = self.rng.random() < 0.5
        bad_arg = self.rng.choice([
            "-0.0", "1/3", "2305843009213693952", "18446744073709551616",
            "\"oops\"", "#f", "'sym"
        ])
        body_expr = self.num_expr([a, b], 0)
        if use_side_effect:
            vec = self.fresh("v")
            defn = (
                f"(define {vec} (vector 0 0 0))\n"
                f"(define ({fn} {a} {b})\n"
                f"  (vector-set! {vec} 0 (+ (vector-ref {vec} 0) 1))\n"
                f"  (let ((r {body_expr}))\n"
                f"    (vector-set! {vec} 1 r)\n"
                f"    (list r (vector-ref {vec} 0))))"
            )
        else:
            defn = f"(define ({fn} {a} {b}) {body_expr})"
        iters = self.rng.choice([5, 20, 25])
        call = (
            f"(let loop ((i 0) (acc '()))\n"
            f"  (if (< i {iters})\n"
            f"      (loop (+ i 1) (cons (fuzz-try (lambda () ({fn} i (- i 1)))) acc))\n"
            f"      (cons (fuzz-try (lambda () ({fn} {bad_arg} 3))) (list (car acc) (length acc)))))"
        )
        return defn, call

    def gen_loop_and_closure_fn(self) -> tuple[str, str]:
        """Named let / do + mutable captured closure + vector/pair/string ops."""
        fn = self.fresh("clo")
        n = self.rng.choice([4, 8, 12])
        mode = self.rng.choice(["named-let", "do-loop", "letrec-mutual", "closure-mutate"])
        if mode == "named-let":
            defn = (
                f"(define ({fn} k)\n"
                f"  (let ((v (make-vector {n} 0)) (s (string-copy \"abcdef\")))\n"
                f"    (let lp ((i 0) (acc 0))\n"
                f"      (if (= i {n})\n"
                f"          (list acc (vector->list v) s)\n"
                f"          (begin\n"
                f"            (vector-set! v i (+ (* i k) (if (even? i) 1 -1)))\n"
                f"            (string-set! s (remainder i 6) (integer->char (+ 65 (remainder (+ i k) 26))))\n"
                f"            (lp (+ i 1) (+ acc (vector-ref v i))))))))"
            )
            call = f"(list ({fn} 3) ({fn} -2) ({fn} 0))"
        elif mode == "do-loop":
            defn = (
                f"(define ({fn} start)\n"
                f"  (do ((i 0 (+ i 1))\n"
                f"       (acc start (+ acc (if (odd? i) i (- i))))\n"
                f"       (lst '() (cons (cons i acc) lst)))\n"
                f"      ((= i {n}) (list acc (length lst) (car lst)))))"
            )
            call = f"(list ({fn} 1) ({fn} -0.0) ({fn} 2305843009213693950))"
        elif mode == "letrec-mutual":
            defn = (
                f"(define ({fn} x)\n"
                f"  (letrec ((even-f (lambda (m acc) (if (<= m 0) acc (odd-f (- m 1) (+ acc m)))))\n"
                f"           (odd-f  (lambda (m acc) (if (<= m 0) (- acc) (even-f (- m 1) (- acc m))))))\n"
                f"    (even-f x 0)))"
            )
            call = f"(list ({fn} 10) ({fn} 11) ({fn} 0))"
        else:
            defn = (
                f"(define ({fn} init)\n"
                f"  (let ((box init) (log '()))\n"
                f"    (define (bump d)\n"
                f"      (set! box (+ box d))\n"
                f"      (set! log (cons box log))\n"
                f"      box)\n"
                f"    (let lp ((i 0))\n"
                f"      (if (< i 20) (begin (bump (if (even? i) 2 -1)) (lp (+ i 1))) (list box (length log))))))"
            )
            call = f"(list ({fn} 0) ({fn} -0.0) ({fn} 2305843009213693945))"
        return defn, call

    def gen_control_flow_fn(self) -> tuple[str, str]:
        """call/cc escape & re-entry, dynamic-wind, catch/throw, values/call-with-values."""
        fn = self.fresh("ctl")
        mode = self.rng.choice(["callcc-reenter", "dw-throw", "values-tail", "callcc-callback"])
        if mode == "callcc-reenter":
            defn = (
                f"(define ({fn})\n"
                f"  (let ((saved #f) (hits 0) (trace '()))\n"
                f"    (define (step n)\n"
                f"      (dynamic-wind\n"
                f"        (lambda () (set! trace (cons 'in trace)))\n"
                f"        (lambda ()\n"
                f"          (+ 10 (call/cc (lambda (k)\n"
                f"                           (if (not saved) (set! saved k))\n"
                f"                           (* n 2)))))\n"
                f"        (lambda () (set! trace (cons 'out trace)))))\n"
                f"    (let ((r (step 5)))\n"
                f"      (set! hits (+ hits 1))\n"
                f"      (set! trace (cons r trace))\n"
                f"      (if (< hits 3) (saved (+ hits 100)) (reverse trace)))))"
            )
            call = f"({fn})"
        elif mode == "dw-throw":
            defn = (
                f"(define ({fn} do-throw?)\n"
                f"  (let ((log '()))\n"
                f"    (let ((res (catch 'boom\n"
                f"                 (lambda ()\n"
                f"                   (dynamic-wind\n"
                f"                     (lambda () (set! log (cons 'enter log)))\n"
                f"                     (lambda ()\n"
                f"                       (if do-throw? (throw 'boom 42) 99))\n"
                f"                     (lambda () (set! log (cons 'leave log)))))\n"
                f"                 (lambda (k v) (list k v)))))\n"
                f"      (list res (reverse log)))))"
            )
            call = f"(list ({fn} #f) ({fn} #t))"
        elif mode == "values-tail":
            defn = (
                f"(define ({fn} n)\n"
                f"  (let lp ((i n) (a 1) (b 2))\n"
                f"    (if (= i 0)\n"
                f"        (values a b (+ a b))\n"
                f"        (call-with-values\n"
                f"          (lambda () (values (+ a 1) (* b 2)))\n"
                f"          (lambda (na nb) (lp (- i 1) na nb))))))"
            )
            call = f"(call-with-values (lambda () ({fn} 6)) list)"
        else:
            cb_kind = self.rng.choice(["sort", "hash", "output-string"])
            if cb_kind == "sort":
                defn = (
                    f"(define ({fn})\n"
                    f"  (let ((saved #f) (n 0) (out '()))\n"
                    f"    (let ((res (sort (list 4 1 3 2)\n"
                    f"                     (lambda (a b)\n"
                    f"                       (call/cc (lambda (k)\n"
                    f"                                  (if (not saved) (set! saved k))\n"
                    f"                                  (< a b)))))))\n"
                    f"      (set! out (cons res out))\n"
                    f"      (set! n (+ n 1))\n"
                    f"      (if (= n 1) (saved #f) (reverse out)))))"
                )
            elif cb_kind == "hash":
                defn = (
                    f"(define ({fn})\n"
                    f"  (let ((ht (make-hash-table 7)) (saved #f) (n 0) (acc 0))\n"
                    f"    (hash-set! ht 'a 2) (hash-set! ht 'b 2) (hash-set! ht 'c 2)\n"
                    f"    (hash-for-each (lambda (k v)\n"
                    f"                     (set! acc (+ acc v))\n"
                    f"                     (call/cc (lambda (cc) (if (not saved) (set! saved cc)) #t)))\n"
                    f"                   ht)\n"
                    f"    (set! n (+ n 1))\n"
                    f"    (if (= n 1) (saved #t) (list n acc))))"
                )
            else:
                defn = (
                    f"(define ({fn})\n"
                    f"  (let ((saved #f) (n 0) (res '()))\n"
                    f"    (let ((s (call-with-output-string\n"
                    f"               (lambda (p)\n"
                    f"                 (display \"A\" p)\n"
                    f"                 (display (call/cc (lambda (k) (if (not saved) (set! saved k)) \"1\")) p)\n"
                    f"                 (display \"Z\" p)))))\n"
                    f"      (set! res (cons s res))\n"
                    f"      (set! n (+ n 1))\n"
                    f"      (if (= n 1) (saved \"2\") (reverse res)))))"
                )
            call = f"({fn})"
        return defn, call

    def gen_higher_order_fn(self) -> tuple[str, str]:
        """Higher-order callbacks: apply, map, for-each, sort, deterministic hash-for-each."""
        fn = self.fresh("ho")
        defn = (
            f"(define ({fn} xs)\n"
            f"  (let* ((m (map (lambda (x) (+ (* x 3) 1)) xs))\n"
            f"         (s (sort m >))\n"
            f"         (sum 0)\n"
            f"         (ht (make-hash-table 11)))\n"
            f"    (for-each (lambda (x) (set! sum (+ sum x)) (hash-set! ht x (* x x))) s)\n"
            f"    (let ((pairs '()))\n"
            f"      (hash-for-each (lambda (k v) (set! pairs (cons (cons k v) pairs))) ht)\n"
            f"      (list (apply + m) sum (sort pairs (lambda (a b) (< (car a) (car b))))))))"
        )
        call = f"({fn} '(3 1 4 1 5 9))"
        return defn, call

    def gen_global_invalidation_fn(self) -> tuple[str, str]:
        """Mid-loop global redefinition / primitive rebind-restore / macro / docstring."""
        mode = self.rng.choice(["redef-callee", "prim-rebind", "macro-lazy", "docstring-def"])
        if mode == "redef-callee":
            g = self.fresh("g")
            driver = self.fresh("drv")
            defn = (
                f"(define ({g} x) (+ x 1))\n"
                f"(define ({driver} n)\n"
                f"  (let lp ((i 0) (acc 0))\n"
                f"    (if (= i n) acc\n"
                f"        (begin\n"
                f"          (if (= i 18) (set! {g} (lambda (x) (* x 2))))\n"
                f"          (lp (+ i 1) (+ acc ({g} i)))))))"
            )
            call = f"({driver} 25)"
        elif mode == "prim-rebind":
            fn = self.fresh("rebind")
            defn = (
                f"(define ({fn} n)\n"
                f"  (let ((saved-car car))\n"
                f"    (set! car (lambda (p) (+ (saved-car p) 10)))\n"
                f"    (let ((a (let lp ((i 0) (s 0)) (if (= i n) s (lp (+ i 1) (+ s (car (cons i 0))))))))\n"
                f"      (set! car saved-car)\n"
                f"      (let ((b (let lp ((i 0) (s 0)) (if (= i n) s (lp (+ i 1) (+ s (car (cons i 0))))))))\n"
                f"        (list a b)))))"
            )
            call = f"({fn} 20)"
        elif mode == "macro-lazy":
            cnt = self.fresh("mcnt")
            mac = self.fresh("mmac")
            fn = self.fresh("mfn")
            defn = (
                f"(define {cnt} 0)\n"
                f"(define-macro ({mac} x) (set! {cnt} (+ {cnt} 1)) `(+ ,x 7))\n"
                f"(define ({fn} flag x) (if flag ({mac} x) (* x 2)))"
            )
            call = f"(list ({fn} #f 5) ({fn} #f 6) {cnt} ({fn} #t 5) ({fn} #t 6) {cnt})"
        else:
            fn = self.fresh("docf")
            defn = (
                f"(define ({fn} n)\n"
                f"  \"docstring before internal define\"\n"
                f"  (define (inner k acc) (if (= k 0) acc (inner (- k 1) (+ acc k))))\n"
                f"  (inner n 0))"
            )
            call = f"(list ({fn} 5) ({fn} 20) (procedure-documentation {fn}))"
        return defn, call

    def gen_dw_before_after_callcc_fn(self) -> tuple[str, str]:
        """call/cc inside dynamic-wind before/after thunks."""
        fn = self.fresh("dwcc")
        if self.rng.random() < 0.5:
            defn = (
                f"(define ({fn})\n"
                f"  (let ((log '()))\n"
                f"    (let ((r (call/cc (lambda (exit)\n"
                f"               (dynamic-wind\n"
                f"                 (lambda () (set! log (cons 'b1 log)) (exit 'from-before))\n"
                f"                 (lambda () (set! log (cons 't1 log)) 'body)\n"
                f"                 (lambda () (set! log (cons 'a1 log))))))))\n"
                f"      (list r (reverse log)))))"
            )
        else:
            defn = (
                f"(define ({fn})\n"
                f"  (let ((log '()) (saved #f) (n 0))\n"
                f"    (let ((r (dynamic-wind\n"
                f"               (lambda () (set! log (cons 'b log)))\n"
                f"               (lambda () (set! log (cons 't log)) 10)\n"
                f"               (lambda ()\n"
                f"                 (set! log (cons 'a log))\n"
                f"                 (call/cc (lambda (k) (if (not saved) (set! saved k)) 'ok))))))\n"
                f"      (set! n (+ n 1))\n"
                f"      (if (= n 1) (saved 'again) (list r n (reverse log))))))"
            )
        return defn, f"({fn})"

    def gen_cond_srfi61_fn(self) -> tuple[str, str]:
        """SRFI-61 cond (test guard => receiver) with single & multiple values."""
        fn = self.fresh("s61")
        defn = (
            f"(define ({fn} x)\n"
            f"  (cond\n"
            f"    ((values x (+ x 1)) (lambda (a b) (= (+ a b) 5)) => (lambda (a b) (list 'pair a b)))\n"
            f"    ((values x (* x 2)) (lambda (a b) (> b 10)) => (lambda (a b) (+ a b)))\n"
            f"    ((+ x 1) => (lambda (v) (list 'arrow v)))\n"
            f"    (else 'none)))"
        )
        call = f"(list ({fn} 2) ({fn} 6) ({fn} 0) ({fn} 2))"
        return defn, call

    def gen_local_eval_env_fn(self) -> tuple[str, str]:
        """local-eval + procedure-environment mutating captured lexical state."""
        fn = self.fresh("leval")
        defn = (
            f"(define ({fn} init)\n"
            f"  (let ((x init) (y (* init 2)))\n"
            f"    (let ((probe (lambda () (list x y))))\n"
            f"      (let ((e (procedure-environment probe)))\n"
            f"        (local-eval '(set! x (+ x 7)) e)\n"
            f"        (let ((s (local-eval '(+ x y) e)))\n"
            f"          (list s (probe) x))))))"
        )
        call = f"(list ({fn} 3) ({fn} 10))"
        return defn, call

    def gen_module_shadow_fn(self) -> tuple[str, str]:
        """Module-local (define + ...) shadowing without breaking top-level +."""
        fn = self.fresh("mshad")
        defn = (
            f"(define ({fn} n)\n"
            f"  (let ((m (make-module 31 (list (resolve-interface '(guile))))))\n"
            f"    (eval '(define (+ a b) (- a b)) m)\n"
            f"    (eval '(define (calc k) (let lp ((i 0) (s 100)) (if (= i k) s (lp (1+ i) (+ s i))))) m)\n"
            f"    (let ((r1 (eval `(calc ,n) m))\n"
            f"          (r2 (let lp ((i 0) (s 0)) (if (= i n) s (lp (+ i 1) (+ s i))))))\n"
            f"      (list r1 r2))))"
        )
        call = f"({fn} 10)"
        return defn, call

    def gen_after_gc_rebind_fn(self) -> tuple[str, str]:
        """after-gc-hook rebinding a helper mid-loop (with dynamic-wind cleanup)."""
        helper = self.fresh("agch")
        fn = self.fresh("agcf")
        defn = (
            f"(define ({helper} x) (+ x 1))\n"
            f"(define ({fn} n)\n"
            f"  (let ((armed #f) (fired #f) (orig {helper}))\n"
            f"    (let ((hk (lambda ()\n"
            f"                (if (and armed (not fired))\n"
            f"                    (begin (set! fired #t) (set! {helper} (lambda (x) (+ x 10))))))))\n"
            f"      (dynamic-wind\n"
            f"        (lambda () (add-hook! after-gc-hook hk))\n"
            f"        (lambda ()\n"
            f"          (let lp ((i 0) (acc 0))\n"
            f"            (if (= i n) (list acc fired ({helper} 0))\n"
            f"                (begin\n"
            f"                  (if (= i 10) (begin (set! armed #t) (gc)))\n"
            f"                  (lp (+ i 1) (+ acc ({helper} 1)))))))\n"
            f"        (lambda ()\n"
            f"          (remove-hook! after-gc-hook hk)\n"
            f"          (set! {helper} orig))))))"
        )
        call = f"({fn} 20)"
        return defn, call

    def gen_weak_shared_enclosed_array_fn(self) -> tuple[str, str]:
        """Weak vectors, shared arrays, enclosed & transposed arrays inside hot loops + GC."""
        fn = self.fresh("arrf")
        defn = (
            f"(define ({fn} k)\n"
            f"  (let* ((v (vector 1 2 3 4))\n"
            f"         (sh (make-shared-array v (lambda (i) (list (- 3 i))) 4))\n"
            f"         (m (make-array 0 '(1 2) '(10 11)))\n"
            f"         (enc (enclose-array m 0)))\n"
            f"    (array-index-map! m (lambda (i j) (+ (* i 10) j k)))\n"
            f"    (let lp ((i 0) (acc 0))\n"
            f"      (if (= i 16)\n"
            f"          (list acc (vector->list v) (array->list sh) (array->list (transpose-array m 1 0)) (array->list enc))\n"
            f"          (begin\n"
            f"            (vector-set! sh (remainder i 4) (+ (vector-ref sh (remainder i 4)) 1))\n"
            f"            (if (= i 8) (gc))\n"
            f"            (lp (+ i 1) (+ acc (vector-ref v (remainder i 4)))))))))"
        )
        call = f"(list ({fn} 1) ({fn} 5))"
        return defn, call

    def gen_throw_handler_start_stack_fn(self) -> tuple[str, str]:
        """with-throw-handler, catch, start-stack, make-stack, dynamic-wind."""
        fn = self.fresh("wthf")
        defn = (
            f"(define ({fn} n)\n"
            f"  (let ((log '()))\n"
            f"    (define (work k)\n"
            f"      (if (= k 0)\n"
            f"          (throw 'fuzz-boom n)\n"
            f"          (+ 1 (work (- k 1)))))\n"
            f"    (let ((r (catch 'fuzz-boom\n"
            f"               (lambda ()\n"
            f"                 (start-stack 'fuzz-tag\n"
            f"                   (with-throw-handler 'fuzz-boom\n"
            f"                     (lambda ()\n"
            f"                       (dynamic-wind\n"
            f"                         (lambda () (set! log (cons 'in log)))\n"
            f"                         (lambda () (work n))\n"
            f"                         (lambda () (set! log (cons 'out log)))))\n"
            f"                     (lambda (key val)\n"
            f"                       (set! log (cons (list 'wth key val) log))))))\n"
            f"               (lambda (key val) (list 'caught key val)))))\n"
            f"      (list r (reverse log)))))"
        )
        call = f"(list ({fn} 5) ({fn} 20))"
        return defn, call

    def gen_eval_closure_and_local_eval_fn(self) -> tuple[str, str]:
        """local-eval escaping a call-only closure parameter + compact closure upvals."""
        fn = self.fresh("ecle")
        defn = (
            f"(define ({fn} x)\n"
            f"  (let ((cb (lambda (v) (+ v x))))\n"
            f"    (let ((probe (lambda () (cb 10))))\n"
            f"      (let* ((env (procedure-environment probe))\n"
            f"             (r1 (probe)))\n"
            f"        (local-eval '(set! x (+ x 100)) env)\n"
            f"        (let ((r2 (local-eval '(cb 20) env)))\n"
            f"          (list r1 r2 (probe) x))))))"
        )
        call = f"(list ({fn} 3) ({fn} 7) ({fn} 11))"
        return defn, call

    def gen_deopt_rebind_callcc_fn(self) -> tuple[str, str]:
        """Side-effecting hot JIT function with mid-op primitive rebind + call/cc re-entry."""
        fn = self.fresh("dopt")
        defn = (
            f"(define ({fn})\n"
            f"  (let ((orig-+ +) (cnt 0) (saved #f))\n"
            f"    (define (work a b)\n"
            f"      (set! cnt (orig-+ cnt 1))\n"
            f"      (let ((s (+ a b)))\n"
            f"        (list s (orig-+ a b) cnt)))\n"
            f"    (let lp ((i 0)) (if (< i 20) (begin (work i 1) (lp (orig-+ i 1)))))\n"
            f"    (set! cnt 0)\n"
            f"    (dynamic-wind\n"
            f"      (lambda ()\n"
            f"        (set! + (lambda (x y)\n"
            f"                  (call/cc (lambda (k) (if (not saved) (set! saved k)) (orig-+ x y 50))))))\n"
            f"      (lambda ()\n"
            f"        (let ((r (work 3 4)))\n"
            f"          (if (and saved (= (car r) 57))\n"
            f"              (let ((k saved)) (set! saved #f) (k 900))\n"
            f"              r)))\n"
            f"      (lambda () (set! + orig-+)))))"
        )
        call = f"({fn})"
        return defn, call

    def gen_goops_variadic_stack_fn(self) -> tuple[str, str]:
        """GOOPS variadic primitive-generic (+, =, equal?) with deep stack growth & GC inside methods."""
        cls = self.fresh("<fbox") + ">"
        fn = self.fresh("gfbox")
        n = self.rng.randint(2, 6)
        defn = (
            f"(use-modules (oop goops))\n"
            f"(define-class {cls} () (v #:init-keyword #:v #:getter {fn}-v))\n"
            f"(define ({fn}-grow k)\n"
            f"  (let ((a 1) (b 2) (c 3) (d 4) (e 5) (f 6) (g 7) (h 8))\n"
            f"    (if (> k 0) (+ 1 ({fn}-grow (- k 1))) (+ a b c d e f g h))))\n"
            f"(define-method (+ (a {cls}) (b {cls}))\n"
            f"  ({fn}-grow 200) (gc)\n"
            f"  (make {cls} #:v (+ ({fn}-v a) ({fn}-v b))))\n"
            f"(define-method (+ (a {cls}) (b <integer>))\n"
            f"  (make {cls} #:v (+ ({fn}-v a) b)))\n"
            f"(define-method (equal? (a {cls}) (b {cls}))\n"
            f"  (= ({fn}-v a) ({fn}-v b)))\n"
            f"(define ({fn})\n"
            f"  (let ((a (make {cls} #:v {n}))\n"
            f"        (b (make {cls} #:v {n + 1}))\n"
            f"        (c (make {cls} #:v {n + 2})))\n"
            f"    (list ({fn}-v (+ a b c 10))\n"
            f"          (equal? a (make {cls} #:v {n}) (make {cls} #:v {n}))\n"
            f"          (slot-bound? a 'v) (slot-exists? a 'v) (slot-exists? a 'missing))))"
        )
        return defn, f"({fn})"

    def gen_soft_port_and_print_fn(self) -> tuple[str, str]:
        """Soft port mutating a file port's filename during write callback + object->string."""
        fn = self.fresh("spfn")
        defn = (
            f"(define ({fn})\n"
            f"  (let* ((acc '())\n"
            f"         (fp (open-input-file \"/dev/null\"))\n"
            f"         (p (make-soft-port\n"
            f"              (vector (lambda (c) (set! acc (cons (string c) acc)))\n"
            f"                      (lambda (s)\n"
            f"                        (set-port-filename! fp (string-append \"mut-\" (number->string (length acc))))\n"
            f"                        (set! acc (cons s acc)))\n"
            f"                      (lambda () #f) #f #f)\n"
            f"              \"w\")))\n"
            f"    (set-port-filename! fp \"initial-file-port-filename-0123456789abcdef\")\n"
            f"    (display fp p)\n"
            f"    (close-port fp)\n"
            f"    (list (> (length acc) 0) (object->string '(1 2 3) write))))"
        )
        return defn, f"({fn})"

    def gen_srfi14_and_callcc_fn(self) -> tuple[str, str]:
        """SRFI-14 char-set HOFs + core filter/filter! with call/cc re-entry & mutating hashx assoc."""
        fn = self.fresh("s14cc")
        defn = (
            f"(define ({fn})\n"
            f"  (let* ((cs (string->char-set \"abcd\"))\n"
            f"         (saved #f) (res '())\n"
            f"         (r (char-set-fold\n"
            f"              (lambda (ch acc)\n"
            f"                (if (and (char=? ch #\\b) (not saved))\n"
            f"                    (call/cc (lambda (k) (set! saved k) (cons #\\X acc)))\n"
            f"                    (cons ch acc)))\n"
            f"              '() cs)))\n"
            f"    (set! res (cons (length r) res))\n"
            f"    (if saved (let ((k saved)) (set! saved #f) (k (cons #\\Y '()))))\n"
            f"    (let* ((ht (make-hash-table 3))\n"
            f"           (rehashed 0)\n"
            f"           (my-assoc (lambda (k al)\n"
            f"                       (if (< rehashed 2)\n"
            f"                           (begin (set! rehashed (+ rehashed 1))\n"
            f"                                  (do ((i 0 (+ i 1))) ((= i 12)) (hashq-set! ht (cons rehashed i) i))))\n"
            f"                       (assq k al))))\n"
            f"      (hashx-set! hashq my-assoc ht 'a 1)\n"
            f"      (hashx-set! hashq my-assoc ht 'b 2)\n"
            f"      (list (reverse res) (hashx-ref hashq assq ht 'a) (hashx-ref hashq assq ht 'b)\n"
            f"            (filter odd? '(1 2 3 4 5))))))"
        )
        return defn, f"({fn})"

    def gen_unbox_float_and_fixnum_loop_fn(self) -> tuple[str, str]:
        """Unboxed double & fixnum loop chains with -0.0, overflow to bignum, and mid-loop bailout."""
        fn = self.fresh("unbx")
        mode = self.rng.choice(["fp-accum", "fixnum-overflow", "mixed-fp-fixnum"])
        if mode == "fp-accum":
            defn = (
                f"(define ({fn} n x0 y0)\n"
                f"  (let lp ((i 0) (acc 0.0) (x x0) (y y0))\n"
                f"    (if (= i n)\n"
                f"        (list acc x y)\n"
                f"        (let* ((a (+ (* x 1.25) (* y 0.5)))\n"
                f"               (b (- (* y 0.75) (* x 0.25)))\n"
                f"               (acc2 (+ acc (- a b))))\n"
                f"          (lp (+ i 1) acc2 (+ x 0.125) (- y 0.0625))))))"
            )
            call = f"(list ({fn} 25 1.5 -2.5) ({fn} 10 -0.0 0.0) ({fn} 20 1 2))"
        elif mode == "fixnum-overflow":
            defn = (
                f"(define ({fn} n start step)\n"
                f"  (let lp ((i 0) (acc start) (s 0))\n"
                f"    (if (= i n)\n"
                f"        (list acc s)\n"
                f"        (lp (+ i 1) (+ acc step) (+ s (- acc start))))))"
            )
            call = f"(list ({fn} 30 0 3) ({fn} 8 2305843009213693948 2) ({fn} 10 0.5 1.25))"
        else:
            defn = (
                f"(define ({fn} n flag)\n"
                f"  (let lp ((i 0) (a 1) (b 2.0) (c 0.0))\n"
                f"    (if (= i n)\n"
                f"        (list a b c)\n"
                f"        (let ((na (if (and flag (= i 15)) 2305843009213693950 (+ a i)))\n"
                f"              (nb (+ (* b 0.5) 1.5))\n"
                f"              (nc (+ c (* b 0.25))))\n"
                f"          (lp (+ i 1) na nb nc)))))"
            )
            call = f"(list ({fn} 25 #f) ({fn} 25 #t))"
        return defn, call

    def gen_cfg_diamond_type_merge_fn(self) -> tuple[str, str]:
        """CFG diamond & nested branch merges testing Pass 1 type propagation & join soundness."""
        fn = self.fresh("diam")
        defn = (
            f"(define ({fn} n mode)\n"
            f"  (let ((v (vector 10 20 30 40)) (p (cons 7 8)))\n"
            f"    (let lp ((i 0) (acc 0))\n"
            f"      (if (= i n)\n"
            f"          acc\n"
            f"          (let ((x (if (even? i)\n"
            f"                       (if (= mode 0) (+ i 1) p)\n"
            f"                       (if (= mode 0) (+ i 2) v))))\n"
            f"            (let ((delta (cond ((integer? x) (+ x (vector-ref v (remainder i 4))))\n"
            f"                               ((pair? x) (+ (car x) (cdr x)))\n"
            f"                               ((vector? x) (vector-ref x (remainder i 4)))\n"
            f"                               (else 0))))\n"
            f"              (lp (+ i 1) (+ acc delta))))))))"
        )
        call = f"(list ({fn} 30 0) ({fn} 30 1) ({fn} 10 0))"
        return defn, call

    def gen_licm_guard_and_rebind_fn(self) -> tuple[str, str]:
        """Loop-invariant guards/loads with occasional mid-loop primitive rebind or global mutation."""
        gvar = self.fresh("lg")
        fn = self.fresh("licm")
        defn = (
            f"(define {gvar} 7)\n"
            f"(define ({fn} n v trigger?)\n"
            f"  (let ((orig-vr vector-ref))\n"
            f"    (dynamic-wind\n"
            f"      (lambda () #f)\n"
            f"      (lambda ()\n"
            f"        (let lp ((i 0) (acc 0))\n"
            f"          (if (= i n)\n"
            f"              acc\n"
            f"              (begin\n"
            f"                (if (and trigger? (= i 18))\n"
            f"                    (begin\n"
            f"                      (set! {gvar} 100)\n"
            f"                      (set! vector-ref (lambda (vec idx) (+ (orig-vr vec idx) 5)))))\n"
            f"                (let ((x (+ (vector-ref v (remainder i 4)) {gvar})))\n"
            f"                  (lp (+ i 1) (+ acc x)))))))\n"
            f"      (lambda ()\n"
            f"        (set! vector-ref orig-vr)\n"
            f"        (set! {gvar} 7)))))"
        )
        call = f"(let ((v (vector 1 2 3 4))) (list ({fn} 30 v #f) ({fn} 30 v #t) ({fn} 30 v #f)))"
        return defn, call

    def gen_srfi9_custom_printer_callcc_fn(self) -> tuple[str, str]:
        """SRFI-9 inline records + custom struct printer with call/cc + lazy-catch + gensym."""
        vt = self.fresh("rvt")
        fn = self.fresh("recf")
        defn = (
            f"(define {vt}\n"
            f"  (make-vtable \"pwpw\"\n"
            f"               (lambda (obj port)\n"
            f"                 (display \"<\" port)\n"
            f"                 (display (struct-ref obj 0) port)\n"
            f"                 (display \":\" port)\n"
            f"                 (display (struct-ref obj 1) port)\n"
            f"                 (display \">\" port))))\n"
            f"(define ({fn}-make a b) (make-struct {vt} 0 a b))\n"
            f"(define ({fn}-p x) (and (struct? x) (eq? (struct-vtable x) {vt})))\n"
            f"(define ({fn}-a x) (if (eq? (struct-vtable x) {vt}) (struct-ref x 0) (error \"bad\")))\n"
            f"(define ({fn}-b x) (if (eq? (struct-vtable x) {vt}) (struct-ref x 1) (error \"bad\")))\n"
            f"(define ({fn}-set-a! x v) (if (eq? (struct-vtable x) {vt}) (struct-set! x 0 v) (error \"bad\")))\n"
            f"(define ({fn} n)\n"
            f"  (let ((r ({fn}-make 1 2))\n"
            f"        (g1 (gensym \"fz\"))\n"
            f"        (g2 (gensym \"fz\")))\n"
            f"    (let lp ((i 0) (acc 0))\n"
            f"      (if (= i n)\n"
            f"          (let* ((sp (open-output-string))\n"
            f"                 (_ (display r sp))\n"
            f"                 (lz (catch 'lz-err\n"
            f"                       (lambda ()\n"
            f"                         (lazy-catch 'lz-err\n"
            f"                           (lambda () (throw 'lz-err (+ acc 1)))\n"
            f"                           (lambda (k v) (throw 'lz-err (* v 2)))))\n"
            f"                       (lambda (k v) v))))\n"
            f"            (list ({fn}-p r) ({fn}-a r) ({fn}-b r) acc (get-output-string sp) lz (not (eq? g1 g2))))\n"
            f"          (begin\n"
            f"            ({fn}-set-a! r (+ ({fn}-a r) i))\n"
            f"            (lp (+ i 1) (+ acc ({fn}-a r) ({fn}-b r))))))))"
        )
        call = f"(list ({fn} 25) ({fn} 5))"
        return defn, call

    def gen_prim_rebind_matrix_fn(self) -> tuple[str, str]:
        """Rebind & restore +, -, *, car, cdr, cons, make-vector, display, equal? under JIT."""
        fn = self.fresh("prmb")
        prim = self.rng.choice(["+", "-", "*", "cdr", "cons", "make-vector", "equal?"])
        if prim in ("+", "-", "*"):
            defn = (
                f"(define ({fn} n)\n"
                f"  (let ((orig {prim}))\n"
                f"    (define (work k)\n"
                f"      (let lp ((i 0) (s 1))\n"
                f"        (if (= i k) s (lp (1+ i) ({prim} s 2)))))\n"
                f"    (let ((before (work n)))\n"
                f"      (dynamic-wind\n"
                f"        (lambda () (set! {prim} (lambda (a b) (orig a (+ b 1)))))\n"
                f"        (lambda () (let ((during (work 6))) (list before during)))\n"
                f"        (lambda () (set! {prim} orig))))))"
            )
            call = f"({fn} 10)"
        elif prim == "cdr":
            defn = (
                f"(define ({fn} n)\n"
                f"  (let ((orig cdr))\n"
                f"    (define (work k) (let lp ((i 0) (s 0)) (if (= i k) s (lp (+ i 1) (+ s (cdr (cons 0 i)))))))\n"
                f"    (let ((b (work n)))\n"
                f"      (dynamic-wind\n"
                f"        (lambda () (set! cdr (lambda (p) (+ (orig p) 3))))\n"
                f"        (lambda () (list b (work 10)))\n"
                f"        (lambda () (set! cdr orig))))))"
            )
            call = f"({fn} 20)"
        elif prim == "cons":
            defn = (
                f"(define ({fn} n)\n"
                f"  (let ((orig cons))\n"
                f"    (define (work k) (let lp ((i 0) (s 0)) (if (= i k) s (lp (+ i 1) (+ s (car (cons i 0)))))))\n"
                f"    (let ((b (work n)))\n"
                f"      (dynamic-wind\n"
                f"        (lambda () (set! cons (lambda (a d) (orig (+ a 1) d))))\n"
                f"        (lambda () (list b (work 10)))\n"
                f"        (lambda () (set! cons orig))))))"
            )
            call = f"({fn} 20)"
        elif prim == "make-vector":
            defn = (
                f"(define ({fn} n)\n"
                f"  (let ((orig make-vector))\n"
                f"    (define (work k) (let lp ((i 0) (s 0)) (if (= i k) s (lp (+ i 1) (+ s (vector-length (make-vector 3 i)))))))\n"
                f"    (let ((b (work n)))\n"
                f"      (dynamic-wind\n"
                f"        (lambda () (set! make-vector (lambda (len . f) (orig (+ len 1) 0))))\n"
                f"        (lambda () (list b (work 8)))\n"
                f"        (lambda () (set! make-vector orig))))))"
            )
            call = f"({fn} 20)"
        else:
            defn = (
                f"(define ({fn} n)\n"
                f"  (let ((orig equal?))\n"
                f"    (define (work k) (let lp ((i 0) (c 0)) (if (= i k) c (lp (+ i 1) (+ c (if (equal? i i) 1 0))))))\n"
                f"    (let ((b (work n)))\n"
                f"      (dynamic-wind\n"
                f"        (lambda () (set! equal? (lambda (a b) #f)))\n"
                f"        (lambda () (list b (work 10)))\n"
                f"        (lambda () (set! equal? orig))))))"
            )
            call = f"({fn} 20)"
        return defn, call

    def gen_nested_alias_dce_fn(self) -> tuple[str, str]:
        """Copy/alias chains, dead computations, and set! across branches/loops (Pass 3 stress)."""
        fn = self.fresh("adce")
        defn = (
            f"(define ({fn} n x)\n"
            f"  (let lp ((i 0) (a x) (b (+ x 1)) (dead 999))\n"
            f"    (if (= i n)\n"
            f"        (list a b)\n"
            f"        (let* ((c a)\n"
            f"               (d c)\n"
            f"               (unused (+ dead (* i 7)))\n"
            f"               (e (if (even? i) (+ d b) (- d 1))))\n"
            f"          (lp (+ i 1) e c unused)))))"
        )
        call = f"(list ({fn} 25 3) ({fn} 25 1.5) ({fn} 10 -4))"
        return defn, call

    def gen_index_collision_rebind_fn(self) -> tuple[str, str]:
        """P0 #1 killer: local 0 box/upval ref collides with globals[0] + post-compile global rebind."""
        gfn = self.fresh("gcoll")
        drv = self.fresh("icoll")
        defn = (
            f"(define ({gfn} x) (+ x 1))\n"
            f"(define ({drv} n)\n"
            f"  (let ((acc 0))\n"
            f"    (define (step k)\n"
            f"      (set! acc (+ acc k))\n"
            f"      (+ acc ({gfn} k)))\n"
            f"    (let lp ((i 0) (s 0))\n"
            f"      (if (= i n) s\n"
            f"          (begin\n"
            f"            (if (= i 15) (set! {gfn} (lambda (x) (* x 3))))\n"
            f"            (lp (+ i 1) (+ s (step i))))))))"
        )
        call = f"({drv} 25)"
        return defn, call

    def gen_side_effect_mutation_and_srfi1_fn(self) -> tuple[str, str]:
        """P1 #5 / #8 / #16 / #23 / #24 killer: side-effecting mutation + special numbers + SRFI-1 shared char array."""
        fn = self.fresh("semut")
        defn = (
            f"(define ({fn} x)\n"
            f"  (let ((cnt 0) (v (vector 1 2)) (p (cons 10 20)))\n"
            f"    (define (bump! k val)\n"
            f"      (set! cnt (+ cnt 1))\n"
            f"      (vector-set! v k val)\n"
            f"      (set-car! p val)\n"
            f"      (list cnt (vector-ref v 0) (car p)))\n"
            f"    (let ((ok (do ((i 0 (+ i 1)) (r #f (bump! 0 (cons i x)))) ((= i 12) r)))\n"
            f"          (err (fuzz-try (lambda () (bump! 99 1))))\n"
            f"          (zneg (abs -0.0))\n"
            f"          (g (list (gcd -6.0) (gcd 12 18 30) (fuzz-try (lambda () (gcd 2.0 4.0 6.0)))))\n"
            f"          (l (list (lcm -6.0) (lcm 2 3 4) (fuzz-try (lambda () (lcm 2.0 4.0 6.0)))))\n"
            f"          (c0 (list (exact? 2+0i) (inexact? 2+0i) (abs 2+0i))))\n"
            f"      (list ok err cnt (= (/ 1.0 zneg) -inf.0) g l c0))))"
        )
        call = f"({fn} 7)"
        return defn, call

    def gen_srfi1_multilist_reentrant_fn(self) -> tuple[str, str]:
        """SRFI-1 1/2/3/4-list combinators with unequal lengths, mixed/all cycles, GC, throws, and call/cc."""
        fn = self.fresh("srfi1ml")
        n1 = self.rng.randint(2, 6)
        n2 = self.rng.randint(2, 6)
        n3 = self.rng.randint(2, 6)
        l1 = " ".join(str(self.rng.randint(-9, 9)) for _ in range(n1))
        l2 = " ".join(str(self.rng.randint(-9, 9)) for _ in range(n2))
        l3 = " ".join(str(self.rng.randint(-9, 9)) for _ in range(n3))
        l4 = " ".join(str(self.rng.randint(1, 5)) for _ in range(self.rng.randint(2, 5)))
        defn = (
            f"(use-modules (srfi srfi-1))\n"
            f"(define ({fn})\n"
            f"  (let ((a '({l1})) (b '({l2})) (c '({l3})) (d '({l4}))\n"
            f"        (c1 (circular-list 1 2)) (c2 (circular-list 10 20 30)) (c3 (circular-list 100 200))\n"
            f"        (log '()))\n"
            f"    (for-each (lambda (x y z) (set! log (cons (+ x y z) log))) a b c)\n"
            f"    (let ((r-map3 (map + a b c))\n"
            f"          (r-map4 (map + a b c d))\n"
            f"          (r-mio3 (map-in-order (lambda (x y z) (+ x (* 2 y) (* 3 z))) a b c))\n"
            f"          (r-fold3 (fold (lambda (x y z acc) (+ x y z acc)) 0 a b c))\n"
            f"          (r-foldr3 (fold-right (lambda (x y z acc) (cons (+ x y z) acc)) '() a b c))\n"
            f"          (r-fmap3 (filter-map (lambda (x y z) (and (even? (+ x y z)) (+ x y z))) a b c))\n"
            f"          (r-amap3 (append-map (lambda (x y z) (list x (+ y z))) a b c))\n"
            f"          (r-any3 (any (lambda (x y z) (and (> (+ x y z) 5) (+ x y z))) a b c))\n"
            f"          (r-every3 (every (lambda (x y z) (integer? (+ x y z))) a b c))\n"
            f"          (r-lidx3 (list-index (lambda (x y z) (even? (+ x y z))) a b c))\n"
            f"          (r-cnt3 (count (lambda (x y z) (odd? (+ x y z))) a b c))\n"
            f"          (r-mix (map + c1 c2 a))\n"
            f"          (r-cyc-m (fuzz-try (lambda () (map + c1 c2 c3))))\n"
            f"          (r-cyc-fe (fuzz-try (lambda () (for-each + c1 c2 c3))))\n"
            f"          (r-cyc-f (fuzz-try (lambda () (fold (lambda (x y z acc) acc) 0 c1 c2 c3))))\n"
            f"          (r-esc (call/cc (lambda (k)\n"
            f"                            (map (lambda (x y z) (if (= x (car a)) (k (list 'esc x y z)) (+ x y z))) a b c)))))\n"
            f"      (list (reverse log) r-map3 r-map4 r-mio3 r-fold3 r-foldr3 r-fmap3 r-amap3\n"
            f"            r-any3 r-every3 r-lidx3 r-cnt3 r-mix r-cyc-m r-cyc-fe r-cyc-f r-esc))))"
        )
        call = f"({fn})"
        return defn, call

    def gen_srfi13_14_60_mutation_fn(self) -> tuple[str, str]:
        """SRFI-13/14/60 combinators with substring sharing, char-sets, and bignum bit ops."""
        fn = self.fresh("srfi131460")
        s = "".join(self.rng.choices("abCD01 -_xyz", k=self.rng.randint(5, 14)))
        esc = s.replace("\\", "\\\\").replace('"', '\\"')
        k = self.rng.randint(1, len(s) - 1)
        big = self.rng.choice(["0", "-1", "255", "2305843009213693951", "18446744073709551617", "-99999999999999999999"])
        defn = (
            f"(use-modules (srfi srfi-13) (srfi srfi-14)\n"
            f"             ((srfi srfi-60) #:select (bitwise-if copy-bit copy-bit-field\n"
            f"                                       rotate-bit-field reverse-bit-field\n"
            f"                                       integer->list list->integer first-set-bit)))\n"
            f"(define ({fn})\n"
            f"  (let* ((s (string-copy \"{esc}\"))\n"
            f"         (sub (substring/shared s 1 {k + 1 if k < len(s) else len(s)}))\n"
            f"         (cs1 (string->char-set \"ab01\"))\n"
            f"         (cs2 (char-set-union cs1 char-set:upper-case))\n"
            f"         (cs3 (char-set-difference cs2 char-set:digit))\n"
            f"         (m1 (string-map char-upcase s))\n"
            f"         (f1 (string-fold (lambda (c acc) (+ acc (char->integer c))) 0 sub))\n"
            f"         (fr (string-fold-right cons '() sub))\n"
            f"         (tok (string-tokenize s))\n"
            f"         (flt (string-filter cs3 s))\n"
            f"         (del (string-delete cs1 s))\n"
            f"         (rep (string-replace s \"++\" 0 {min(2, len(s))}))\n"
            f"         (b {big})\n"
            f"         (bits (list (bitwise-if 255 b -1) (copy-bit 5 b #t)\n"
            f"                     (copy-bit-field b 0 8 42) (rotate-bit-field b 3 0 16)\n"
            f"                     (reverse-bit-field b 0 12) (first-set-bit b)\n"
            f"                     (list->integer (integer->list 42 8)))))\n"
            f"    (list m1 f1 fr tok flt del rep (char-set-size cs3) bits)))"
        )
        call = f"({fn})"
        return defn, call

    def gen_uniform_array_and_bitvec_fn(self) -> tuple[str, str]:
        """Uniform vectors, shared shifted arrays, bitvectors, and custom sort with GC/throws."""
        fn = self.fresh("uarr")
        n = self.rng.randint(4, 10)
        vals = " ".join(str(self.rng.randint(-50, 50)) for _ in range(n))
        defn = (
            f"(define ({fn})\n"
            f"  (let* ((u8 (u8vector 0 1 127 255))\n"
            f"         (s16 (s16vector -32768 -1 0 32767))\n"
            f"         (f64 (f64vector -0.0 1.5 -2.25 3.75))\n"
            f"         (bv (bitvector #t #f #t #t #f #f #t #f))\n"
            f"         (arr (make-array 0 '(1 3) '(-1 1)))\n"
            f"         (xs (list {vals})))\n"
            f"    (array-index-map! arr (lambda (i j) (+ (* i 10) j)))\n"
            f"    (let* ((sh (make-shared-array arr (lambda (i j) (list (+ i 1) (- 1 j))) 3 3))\n"
            f"           (dst (make-array 0 3 3))\n"
            f"           (log '()))\n"
            f"      (array-copy! sh dst)\n"
            f"      (array-for-each (lambda (x) (set! log (cons x log))) dst)\n"
            f"      (bit-invert! bv)\n"
            f"      (let* ((s1 (sort xs (lambda (a b) (< a b))))\n"
            f"             (cnt 0)\n"
            f"             (s-err (fuzz-try (lambda () (sort (list 5 1 4 2 3)\n"
            f"                                               (lambda (a b)\n"
            f"                                                 (set! cnt (+ cnt 1))\n"
            f"                                                 (if (= cnt 3) (throw 'cmp-abort))\n"
            f"                                                 (< a b))))))\n"
            f"             (oob (fuzz-try (lambda () (u8vector-set! u8 0 300)))))\n"
            f"        (list (u8vector->list u8) (s16vector->list s16) (f64vector->list f64)\n"
            f"              (bitvector->list bv) (bit-count #t bv) (array->list dst)\n"
            f"              (reverse log) s1 s-err oob)))))"
        )
        call = f"({fn})"
        return defn, call

    def gen_letrec_callcc_fluid_dw_fn(self) -> tuple[str, str]:
        """Deep interaction: letrec boxed locals + multi-shot call/cc + dynamic-wind + fluids + catch/lazy-catch."""
        fn = self.fresh("lcfd")
        defn = (
            f"(define ({fn} lim)\n"
            f"  (let ((fl (make-fluid 'root)) (log '()) (saved-k #f) (runs 0))\n"
            f"    (letrec ((rec (lambda (n acc)\n"
            f"                    (if (= n 0)\n"
            f"                        (call/cc (lambda (k)\n"
            f"                                   (if (not saved-k) (set! saved-k k))\n"
            f"                                   (list acc (fluid-ref fl))))\n"
            f"                        (with-fluid* fl n\n"
            f"                          (lambda ()\n"
            f"                            (dynamic-wind\n"
            f"                              (lambda () (set! log (cons (list 'in n (fluid-ref fl)) log)))\n"
            f"                              (lambda () (rec (- n 1) (+ acc n)))\n"
            f"                              (lambda () (set! log (cons (list 'out n (fluid-ref fl)) log))))))))))\n"
            f"      (let ((r1 (rec lim 0)))\n"
            f"        (set! runs (+ runs 1))\n"
            f"        (if (and (= runs 1) saved-k)\n"
            f"            (saved-k (list 'reentered (fluid-ref fl)))\n"
            f"            (let ((lc (catch 'boom\n"
            f"                        (lambda ()\n"
            f"                          (lazy-catch 'boom\n"
            f"                            (lambda () (with-fluid* fl 'inner (lambda () (throw 'boom (fluid-ref fl)))))\n"
            f"                            (lambda (k v) (set! log (cons (list 'lazy v (fluid-ref fl)) log)))))\n"
            f"                        (lambda (k v) (list 'caught v (fluid-ref fl))))))\n"
            f"              (list r1 lc (fluid-ref fl) (length log))))))))"
        )
        call = f"({fn} {self.rng.choice([2, 3, 4])})"
        return defn, call

    def gen_bignum_rat_complex_edge_fn(self) -> tuple[str, str]:
        """Numeric tower edge cases: bignum, fraction, complex, unary/multi gcd/lcm, radix roundtrips."""
        fn = self.fresh("numedge")
        a = self.rng.choice(NUM_POOL)
        b = self.rng.choice(NUM_POOL)
        rad = self.rng.choice([2, 8, 10, 16])
        defn = (
            f"(define ({fn} x y)\n"
            f"  (list (fuzz-try (lambda () (gcd x)))\n"
            f"        (fuzz-try (lambda () (gcd x y)))\n"
            f"        (fuzz-try (lambda () (lcm x)))\n"
            f"        (fuzz-try (lambda () (lcm x y)))\n"
            f"        (fuzz-try (lambda () (quotient x y)))\n"
            f"        (fuzz-try (lambda () (remainder x y)))\n"
            f"        (fuzz-try (lambda () (modulo x y)))\n"
            f"        (fuzz-try (lambda () (rationalize x 1/10)))\n"
            f"        (fuzz-try (lambda () (string->number (number->string x {rad}) {rad})))\n"
            f"        (fuzz-try (lambda () (inexact->exact x)))\n"
            f"        (fuzz-try (lambda () (exact->inexact y)))\n"
            f"        (fuzz-try (lambda () (integer-expt x 3)))))"
        )
        call = f"(list ({fn} {a} {b}) ({fn} -0.0 2.5) ({fn} +inf.0 1/2) ({fn} 1+2i -3))"
        return defn, call

    def gen_jit_fixnum_nan_negzero_boundary_fn(self) -> tuple[str, str]:
        """ARM64 JIT speculative numeric overflow & NaN/-0.0/Inf branch inversion stress."""
        fn = self.fresh("jitnum")
        defn = (
            f"(define ({fn})\n"
            f"  (let ((fmax 2305843009213693951)\n"
            f"        (fmin -2305843009213693952))\n"
            f"    (define (hot-add-sub-mul x y)\n"
            f"      (list (+ x y) (- x y) (* x y) (1+ x) (1- x) (- x) (abs x)))\n"
            f"    (define (hot-cmp-branch x y)\n"
            f"      (list (if (< x y) 'lt 'nlt) (if (<= x y) 'le 'nle)\n"
            f"            (if (> x y) 'gt 'ngt) (if (>= x y) 'ge 'nge)\n"
            f"            (if (= x y) 'eq 'neq)\n"
            f"            (< x y) (<= x y) (> x y) (>= x y) (= x y)\n"
            f"            (zero? x) (positive? x) (negative? x)))\n"
            f"    (let lp ((i 0) (acc 0))\n"
            f"      (if (< i 55)\n"
            f"          (begin (hot-add-sub-mul i 2) (hot-cmp-branch (* i 1.5) 10.0) (lp (+ i 1) (+ acc i)))\n"
            f"          (list acc\n"
            f"                (hot-add-sub-mul fmax 1)\n"
            f"                (hot-add-sub-mul fmin -1)\n"
            f"                (hot-add-sub-mul fmin 2)\n"
            f"                (fuzz-try (lambda () (quotient fmin -1)))\n"
            f"                (fuzz-try (lambda () (remainder fmin -1)))\n"
            f"                (fuzz-try (lambda () (modulo fmin -1)))\n"
            f"                (hot-cmp-branch +nan.0 1.0)\n"
            f"                (hot-cmp-branch 1.0 +nan.0)\n"
            f"                (hot-cmp-branch +nan.0 +nan.0)\n"
            f"                (hot-cmp-branch -0.0 0.0)\n"
            f"                (hot-cmp-branch 0.0 -0.0)\n"
            f"                (hot-cmp-branch +inf.0 -inf.0)\n"
            f"                (hot-cmp-branch fmax (+ fmax 1))\n"
            f"                (hot-cmp-branch 1/3 0.5)\n"
            f"                (fuzz-try (lambda () (hot-cmp-branch 1+2i 1))))))))"
        )
        call = f"({fn})"
        return defn, call

    def gen_jit_polymorphic_callsite_mutation_fn(self) -> tuple[str, str]:
        """ARM64 JIT direct-call / inline cache invalidation across every callable representation."""
        fn = self.fresh("jitpoly")
        g = self.fresh("poly_g")
        cls = self.fresh("<poly>")
        gf = self.fresh("poly_gf")
        defn = (
            f"(use-modules (oop goops))\n"
            f"(define-class {cls} () (v #:init-value 7 #:init-keyword #:v #:getter {cls}-v))\n"
            f"(define-generic {gf})\n"
            f"(define-method ({gf} (x <integer>) (y <integer>)) (+ (* x 3) y))\n"
            f"(define ({g} a b) (+ a b))\n"
            f"(define ({fn})\n"
            f"  (define (caller x y) ({g} x y))\n"
            f"  (let ((warm (let lp ((i 0) (s 0)) (if (< i 55) (lp (+ i 1) (+ s (caller i 1))) s)))\n"
            f"        (box-val 100))\n"
            f"    (set! {g} (lambda (a b) (set! box-val (+ box-val 1)) (+ a b box-val)))\n"
            f"    (let ((r1 (caller 3 4)))\n"
            f"      (set! {g} (lambda (a . rest) (cons a rest)))\n"
            f"      (let ((r2 (caller 5 6)))\n"
            f"        (set! {g} *)\n"
            f"        (let ((r3 (caller 7 8)))\n"
            f"          (set! {g} {gf})\n"
            f"          (let ((r4 (caller 9 10)))\n"
            f"            (set! {g} (lambda (x) x))\n"
            f"            (let ((r5 (fuzz-try (lambda () (caller 1 2)))))\n"
            f"              (set! {g} 42)\n"
            f"              (let ((r6 (fuzz-try (lambda () (caller 1 2)))))\n"
            f"                (let ((r7 (call/cc (lambda (k)\n"
            f"                                     (set! {g} (lambda (a b) (k (list 'cc a b))))\n"
            f"                                     (caller 11 12)))))\n"
            f"                  (set! {g} (lambda (a b) (+ a b)))\n"
            f"                  (list warm r1 r2 r3 r4 r5 r6 r7 (caller 2 3)))))))))))"
        )
        call = f"({fn})"
        return defn, call

    def gen_jit_values_apply_gc_deopt_fn(self) -> tuple[str, str]:
        """ARM64 JIT multi-values, wide apply (0..25 args), dynamic-wind, fluids, and GC deopt."""
        fn = self.fresh("jitva")
        defn = (
            f"(define ({fn})\n"
            f"  (let ((fl (make-fluid 'v0)))\n"
            f"    (define (prod n)\n"
            f"      (cond ((= n 0) (values))\n"
            f"            ((= n 1) (values 42))\n"
            f"            ((= n 3) (values n (+ n 1) (+ n 2)))\n"
            f"            (else (values n (+ n 1) (+ n 2) (+ n 3) (+ n 4) (+ n 5) (+ n 6)))))\n"
            f"    (define (sum-all . xs)\n"
            f"      (let lp ((l xs) (s 0)) (if (null? l) s (lp (cdr l) (+ s (car l))))))\n"
            f"    (define (hot-va k)\n"
            f"      (call-with-values (lambda () (prod k))\n"
            f"        (lambda vals (apply sum-all vals))))\n"
            f"    (let lp ((i 0) (acc 0))\n"
            f"      (if (< i 55)\n"
            f"          (begin\n"
            f"            (if (= i 30) (gc))\n"
            f"            (lp (+ i 1) (+ acc (hot-va (modulo i 4)))))\n"
            f"          (let* ((wide (let mk ((j 0) (out '())) (if (< j 25) (mk (+ j 1) (cons j out)) out)))\n"
            f"                 (r-wide (apply sum-all wide))\n"
            f"                 (r-tail (apply + 1 2 3 wide))\n"
            f"                 (r-zero (apply sum-all '()))\n"
            f"                 (r-fl (with-fluid* fl 'in-va\n"
            f"                         (lambda ()\n"
            f"                           (call-with-values (lambda () (gc) (values (fluid-ref fl) (hot-va 7)))\n"
            f"                             (lambda (a b) (list a b)))))))\n"
            f"            (list acc r-wide r-tail r-zero r-fl (fluid-ref fl)))))))"
        )
        call = f"({fn})"
        return defn, call

    def generate(self) -> str:
        defs = []
        calls = []

        # Always include a diverse mix of patterns
        builders = [
            self.gen_hot_bailout_fn,
            self.gen_loop_and_closure_fn,
            self.gen_control_flow_fn,
            self.gen_higher_order_fn,
            self.gen_global_invalidation_fn,
            self.gen_dw_before_after_callcc_fn,
            self.gen_cond_srfi61_fn,
            self.gen_local_eval_env_fn,
            self.gen_module_shadow_fn,
            self.gen_after_gc_rebind_fn,
            self.gen_weak_shared_enclosed_array_fn,
            self.gen_throw_handler_start_stack_fn,
            self.gen_eval_closure_and_local_eval_fn,
            self.gen_deopt_rebind_callcc_fn,
            self.gen_goops_variadic_stack_fn,
            self.gen_soft_port_and_print_fn,
            self.gen_srfi14_and_callcc_fn,
            self.gen_unbox_float_and_fixnum_loop_fn,
            self.gen_cfg_diamond_type_merge_fn,
            self.gen_licm_guard_and_rebind_fn,
            self.gen_srfi9_custom_printer_callcc_fn,
            self.gen_prim_rebind_matrix_fn,
            self.gen_nested_alias_dce_fn,
            self.gen_index_collision_rebind_fn,
            self.gen_side_effect_mutation_and_srfi1_fn,
            self.gen_srfi1_multilist_reentrant_fn,
            self.gen_srfi13_14_60_mutation_fn,
            self.gen_uniform_array_and_bitvec_fn,
            self.gen_letrec_callcc_fluid_dw_fn,
            self.gen_bignum_rat_complex_edge_fn,
            self.gen_jit_fixnum_nan_negzero_boundary_fn,
            self.gen_jit_polymorphic_callsite_mutation_fn,
            self.gen_jit_values_apply_gc_deopt_fn,
        ]
        # Pick 4..6 scenarios per program
        count = self.rng.randint(4, 6)
        chosen = self.rng.sample(builders, k=count)
        for b in chosen:
            d, c = b()
            defs.append(d)
            calls.append(c)

        # Isolated harness: snapshot write/newline/catch/eqv?/real?/list/pair?/vector? before user code
        lines = [
            f";; Auto-generated differential fuzz seed={self.seed}",
            "(define fuzz-out",
            "  (let ((w write) (nl newline) (c catch) (e? eqv?) (r? real?) (p? pair?) (v? vector?) (l list) (m map) (v->l vector->list) (l->v list->vector))",
            "    (define (norm x)",
            "      (cond ((and (r? x) (e? x -0.0)) 'neg-zero)",
            "            ((and (r? x) (e? x 0.0)) 'pos-zero)",
            "            ((and (r? x) (not (= x x))) 'nan)",
            "            ((p? x) (cons (norm (car x)) (norm (cdr x))))",
            "            ((v? x) (l->v (m norm (v->l x))))",
            "            (else x)))",
            "    (lambda (tag thunk)",
            "      (w (l tag (c #t (lambda () (l 'ok (norm (thunk)))) (lambda (k . _) (l 'error k)))))",
            "      (nl))))",
            "(define (fuzz-try thunk)",
            "  (catch #t thunk (lambda (k . _) (list 'error k))))",
            "",
        ]
        lines.extend(defs)
        lines.append("")
        for idx, c in enumerate(calls):
            lines.append(f"(fuzz-out 'case-{idx} (lambda () {c}))")
        return "\n".join(lines) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("seed", type=int)
    args = ap.parse_args()
    sys.stdout.write(Gen(args.seed).generate())


if __name__ == "__main__":
    main()
