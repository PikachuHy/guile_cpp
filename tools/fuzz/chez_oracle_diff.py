#!/usr/bin/env python3
"""3-Way External Differential Oracle: guile_cpp (VM) vs guile_cpp (JIT) vs Chez Scheme.

Catches bugs shared identically by BOTH Bytecode VM and ARM64 JIT in guile_cpp by comparing
against an independent production Scheme implementation (Chez Scheme 10.4.1) over:
  1. Curated R5RS numeric/variadic/exactness/control-flow/list/vector/string/closure matrices
  2. Fuel-bounded GrammarGen(--r5rs-only) random AST programs (multi-worker parallel)

Intentional GNU Guile 1.8.8 vs R6RS/Chez spec differences (such as `(abs -0.0) => -0.0`,
`2+0i` inexact normalization, 2+-arg inexact `gcd`/`lcm`, and `(expt 0 0.0)` exactness) are
explicitly excluded from the R5RS shared subset so every reported mismatch is a genuine bug.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Dict, List, Optional, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
ROOT_DIR = SCRIPT_DIR.parent.parent
sys.path.insert(0, str(SCRIPT_DIR))

from grammar_gen import GrammarGen


CHEZ_HARNESS = r"""
(define (%norm x)
  (cond
    ((and (number? x) (real? x) (inexact? x) (not (= x x))) '(inexact nan))
    ((and (number? x) (real? x) (inexact? x) (= x 0.0)) '(inexact zero))
    ((and (number? x) (real? x) (inexact? x) (> (abs x) 1e100)) '(inexact huge))
    ((and (number? x) (real? x) (inexact? x))
     (if (> (abs x) 1e9)
         (list 'inexact-big (inexact->exact (round (/ x (expt 10.0 (- (floor (/ (log (abs x)) (log 10.0))) 5))))))
         (list 'inexact (inexact->exact (round (* x 100000))))))
    ((and (number? x) (not (real? x)))
     (list 'complex (%norm (real-part x)) (%norm (imag-part x))))
    ((and (number? x) (exact? x)) (list 'exact x))
    ((pair? x) (cons (%norm (car x)) (%norm (cdr x))))
    ((vector? x) (list->vector (map %norm (vector->list x))))
    (else x)))

(define (%emit tag val)
  (write (list tag (%norm val)))
  (newline))
"""


def build_r5rs_matrix() -> List[Tuple[str, str]]:
    """Curated pure-R5RS semantic contract suite shared by Guile 1.8.8 and Chez Scheme."""
    return [
        ("r5rs-variadic-arith", """
          (list
            (+) (*) (gcd) (lcm)
            (+ 7) (- 7) (* 7) (/ 2) (/ 2.0)
            (+ 1 2 3 4 5) (+ 1 1/2 1/3 1/6) (+ 1 2.5 3)
            (- 20 3 4 5) (- 10 1/2 3/2) (- 10 2.5 0.5)
            (* 2 3 4 5) (* 0 1.5 3) (* 2 1/3 3/2)
            (/ 120 2 3 4) (/ 1 2 3) (/ 10.0 2 5)
            (min 5) (min 3 1 4 2) (min 3 1.0 4) (max 5) (max 3 7.0 4 2)
            (= 2 2.0 4/2) (= 2 2 3)
            (< 1 2 3 4) (< 1 2 2 4) (<= 1 2 2 3) (> 4 3 2 1) (>= 4 3 3 1)
            (gcd 12 18 30) (gcd 0 0 0) (gcd -12 18 -30)
            (lcm 2 3 4) (lcm 0 3 4) (lcm -6 10 15))
        """),
        ("r5rs-numeric-tower-exactness", """
          (list
            (quotient 13 4) (quotient -13 4) (quotient 13 -4) (quotient -13 -4)
            (remainder 13 4) (remainder -13 4) (remainder 13 -4) (remainder -13 -4)
            (modulo 13 4) (modulo -13 4) (modulo 13 -4) (modulo -13 -4)
            (floor 3.5) (floor -3.5) (floor 7/2) (floor -7/2)
            (ceiling 3.5) (ceiling -3.5) (ceiling 7/2) (ceiling -7/2)
            (truncate 3.5) (truncate -3.5) (truncate 7/2) (truncate -7/2)
            (round 2.5) (round 3.5) (round -2.5) (round -3.5)
            (round 5/2) (round 7/2) (round -5/2) (round -7/2)
            (numerator 6/4) (denominator 6/4) (numerator -6/4) (denominator -6/4)
            (numerator 0) (denominator 0)
            (rationalize 3/10 1/10) (rationalize -3/10 1/10)
            (expt 2 0) (expt 2 10) (expt 2 -3) (expt -2 3) (expt -2 4)
            (expt 2 65) (expt 3/4 3) (expt 3/4 -2)
            (number->string 255 2) (number->string 255 8) (string-ci=? (number->string -255 16) "-ff")
            (string->number "#x1f") (string->number "#b10101") (string->number "#o77")
            (string->number "#e1.5") (string->number "#i3/4") (string->number "3/4"))
        """),
        ("r5rs-bignum-boundaries", """
          (let ((fmax 2305843009213693951)
                (fmin -2305843009213693952)
                (b1 18446744073709551616)
                (b2 340282366920938463463374607431768211456))
            (list
              (+ fmax 1) (- fmin 1) (- fmin) (abs fmin)
              (* fmax fmax) (* fmin fmin) (* fmin -1)
              (quotient fmin -1) (remainder fmin -1) (modulo fmin -1)
              (quotient b2 b1) (remainder b2 (+ b1 7)) (modulo (- b2) (+ b1 7))
              (gcd (+ (* b2 13) (* b1 7)) (+ (* b2 5) (* b1 7)))
              (lcm (+ b1 1) (+ b1 3))
              (< fmin fmax) (= (+ fmax 1) (- fmin))
              (exact? (+ fmax 1)) (integer? (/ (+ b2 1) (+ b2 1)))))
        """),
        ("r5rs-closures-letrec-values-callcc", """
          (let* ((make-ctr (lambda (init)
                             (let ((n init))
                               (cons (lambda () n)
                                     (lambda (d) (set! n (+ n d)) n)))))
                 (c1 (make-ctr 10))
                 (c2 (make-ctr 100)))
            ((cdr c1) 5)
            ((cdr c2) -30)
            (letrec ((even-n (lambda (k) (if (= k 0) #t (odd-n (- k 1)))))
                     (odd-n  (lambda (k) (if (= k 0) #f (even-n (- k 1))))))
              (let ((dw-log '()))
                (define r-cc
                  (call-with-current-continuation
                    (lambda (exit)
                      (dynamic-wind
                        (lambda () (set! dw-log (cons 'in dw-log)))
                        (lambda ()
                          (set! dw-log (cons 'body dw-log))
                          (exit 99))
                        (lambda () (set! dw-log (cons 'out dw-log)))))))
                (define r-val
                  (call-with-values
                    (lambda () (values 10 20 30))
                    (lambda (a b c) (+ (* a b) c))))
                (list ((car c1)) ((car c2)) (even-n 40) (odd-n 41)
                      r-cc (reverse dw-log) r-val))))
        """),
        ("r5rs-lists-vectors-strings-chars", """
          (let* ((xs (list 1 2 3 4 5))
                 (v (vector 'a 'b 'c 'd))
                 (s (string-copy "Hello, World!")))
            (vector-set! v 2 'Z)
            (string-set! s 7 #\\w)
            (list
              (length xs) (reverse xs) (append '(1 2) '(3 4) '(5))
              (list-ref xs 3) (list-tail xs 2)
              (memq 'b '(a b c)) (memv 3 '(1 2 3 4)) (member '(2) '((1) (2) (3)))
              (assq 'b '((a . 1) (b . 2))) (assv 2 '((1 . a) (2 . b)))
              (assoc "k" '(("j" . 1) ("k" . 2)))
              (map (lambda (a b) (+ a (* b 10))) '(1 2 3) '(4 5 6))
              (apply + 1 2 '(3 4 5))
              (vector->list v) (vector-length v) (vector-ref v 2)
              s (string-length s) (substring s 0 5) (string-append "ab" "" "cd")
              (string=? "abc" "abc") (string<? "abc" "abd") (string-ci=? "AbC" "aBc")
              (char->integer #\\A) (integer->char 97)
              (char=? #\\a #\\a) (char<? #\\a #\\b) (char-ci=? #\\a #\\A)
              (char-alphabetic? #\\z) (char-numeric? #\\7) (char-whitespace? #\\space)
              (char-upcase #\\m) (char-downcase #\\M)))
        """),
        ("r5rs-quasiquote-case-cond-do", """
          (let ((x 5) (ys '(10 20 30)))
            (list
              `(a ,x ,@ys b)
              `#(,x ,@ys 99)
              (cond ((assoc 'b '((a . 1) (b . 42))) => cdr) (else 0))
              (case (+ 1 2) ((1 2) 'small) ((3 4) 'mid) (else 'big))
              (do ((i 0 (+ i 1)) (s 0 (+ s (* i i)))) ((= i 10) s))
              (and 1 2 3) (and 1 #f 3) (or #f #f 42 99) (or #f #f)))
        """),
        ("r5rs-exact-inexact-rational-complex", """
          (list
            (exact->inexact 3/4) (inexact->exact 0.75) (inexact->exact -1.25)
            (exact? 3/4) (inexact? 0.75) (rational? 3/4) (integer? 4/2) (integer? 3/2)
            (real? 5) (real? 3+4i) (complex? 3+4i) (complex? 5)
            (real-part (make-rectangular 3.0 4.0)) (imag-part (make-rectangular 3.0 4.0))
            (magnitude (make-rectangular 3.0 4.0)) (angle (make-rectangular 0.0 1.0))
            (sqrt 9.0) (sqrt 2.0) (sqrt -1.0)
            (exp 0.0) (log 1.0) (sin 0.0) (cos 0.0) (tan 0.0) (atan 1.0 1.0)
            (+ 1/3 1/6) (- 5/6 1/3) (* -3/4 8/9) (/ 3/5 -9/10)
            (< 1/3 1/2 2/3) (= 6/9 2/3)
            (floor -1/3) (ceiling -1/3) (truncate -7/3) (round -5/2))
        """),
        ("r5rs-callcc-dynwind-values-force", """
          (let ((log '()) (saved #f) (count 0))
            (define r1
              (dynamic-wind
                (lambda () (set! log (cons 'in log)))
                (lambda ()
                  (call-with-current-continuation
                    (lambda (k)
                      (set! saved k)
                      'first)))
                (lambda () (set! log (cons 'out log)))))
            (set! count (+ count 1))
            (if (< count 3)
                (saved (list 'reentry count))
                (let* ((evals 0)
                       (p (delay (begin (set! evals (+ evals 1)) (* 6 7))))
                       (v1 (force p))
                       (v2 (force p))
                       (mv0 (call-with-values (lambda () (values)) (lambda () 'zero)))
                       (mv1 (call-with-values (lambda () (values 11)) (lambda (a) (* a 2))))
                       (mv4 (call-with-values (lambda () (values 1 2 3 4)) (lambda (a b c d) (+ a b c d)))))
                  (list r1 (reverse log) evals v1 v2 mv0 mv1 mv4))))
        """),
        ("r5rs-string-char-number-roundtrip", """
          (let* ((s (make-string 4 #\\a))
                 (v (make-vector 3 'x))
                 (big 123456789012345678901234567890))
            (string-fill! s #\\z)
            (vector-fill! v 9)
            (list
              s v
              (string->list "hi!") (list->string '(#\\o #\\k))
              (string-ci<? "abc" "ABD") (string-ci=? "GuIlE" "guile")
              (char-ci<? #\\a #\\B) (char-ci=? #\\z #\\Z)
              (string->number (number->string big 10) 10)
              (string->number (number->string (- big) 16) 16)
              (string->number (number->string 987654321 2) 2)
              (string->number (number->string -987654321 8) 8)
              (string->number "123/456")
              (equal? '(1 (2 . 3) #(4 "five")) '(1 (2 . 3) #(4 "five")))
              (equal? '(1 . 2) '(1 . 3))))
        """),
    ]


def is_chez_scheme(path: str) -> bool:
    if not path or not os.path.exists(path):
        return False
    try:
        r = subprocess.run([path, "--version"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=3)
        out = (r.stdout + "\n" + r.stderr).strip()
        # Chez --version prints e.g. "10.4.1" or "9.5.8" (avoid MIT/Gambit/Chicken/Guile)
        return r.returncode == 0 and bool(out) and not any(
            k in out.lower() for k in ("mit/gnu", "gambit", "chicken", "guile", "racket")
        )
    except Exception:
        return False


def find_chez(explicit: Optional[str]) -> Optional[str]:
    if explicit:
        return explicit if os.path.exists(explicit) else None
    for cand in (
        shutil.which("chez"),
        shutil.which("chezscheme"),
        "/opt/homebrew/bin/chez",
        "/usr/local/bin/chez",
        shutil.which("scheme"),
    ):
        if cand and is_chez_scheme(cand):
            return cand
    return None


def run_scheme(cmd: List[str], code: str, env_overrides: Dict[str, str], timeout: float) -> Tuple[int, str, str]:
    with tempfile.NamedTemporaryFile("w", suffix=".scm", delete=False) as tf:
        tf.write(code)
        tmp_path = tf.name
    env = os.environ.copy()
    env.update(env_overrides)
    try:
        p = subprocess.run(
            [*cmd, tmp_path],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            timeout=timeout,
            env=env,
        )
        return p.returncode, p.stdout, p.stderr
    except subprocess.TimeoutExpired:
        return -999, "", "TIMEOUT"
    finally:
        try:
            os.unlink(tmp_path)
        except OSError:
            pass


def check_r5rs_seed(
    guile_bin: str,
    chez_bin: str,
    seed: int,
    timeout: float,
    gc_verify: bool,
) -> Tuple[int, bool, str, Dict[str, Tuple[int, str, str]]]:
    code = GrammarGen(seed, r5rs_only=True, max_depth=4).generate()
    jit_env = {"GUILE_JIT_VERIFY_IR": "1"}
    if gc_verify:
        jit_env["GUILE_GC_VERIFY"] = "1"
    runs = {
        "chez": run_scheme([chez_bin, "--script"], code, {}, timeout),
        "vm":   run_scheme([guile_bin, "--engine=vm", "-q", "-s"], code, {}, timeout),
        "jit":  run_scheme([guile_bin, "--engine=jit", "-q", "-s"], code, {**jit_env, "GUILE_JIT_THRESHOLD": "0"}, timeout),
    }
    sigs = [(r[0], r[1]) for r in runs.values()]
    has_fatal = any("FATAL" in (r[1] + r[2]) for r in runs.values())
    ok = (not has_fatal) and all(r[0] == 0 for r in runs.values()) and len(set(sigs)) == 1
    return seed, ok, code, runs


def main() -> None:
    ap = argparse.ArgumentParser(description="3-Way External Differential Oracle (guile_cpp VM/JIT vs Chez Scheme)")
    ap.add_argument("--binary", default=str(ROOT_DIR / "build" / "guile"))
    ap.add_argument("--chez-oracle", default=None)
    ap.add_argument("--seeds", type=int, default=60)
    ap.add_argument("--start-seed", type=int, default=7000)
    ap.add_argument("--workers", type=int, default=min(8, os.cpu_count() or 4))
    ap.add_argument("--timeout", type=float, default=10.0)
    ap.add_argument("--gc-verify", action="store_true")
    ap.add_argument("--out-dir", default=str(ROOT_DIR / "tests" / "fuzz-found"))
    args = ap.parse_args()

    chez_bin = find_chez(args.chez_oracle)
    if not chez_bin:
        print("[SKIP] Chez Scheme oracle not found (install via brew install chezscheme or pass --chez-oracle)")
        sys.exit(0)

    t0 = time.perf_counter()
    failures = 0

    # 1. Curated R5RS Matrix
    matrix = build_r5rs_matrix()
    matrix_lines = [CHEZ_HARNESS]
    for tag, body in matrix:
        matrix_lines.append(f"(%emit '{tag} {body})")
    matrix_code = "\n".join(matrix_lines) + "\n"
    jit_env = {"GUILE_JIT_VERIFY_IR": "1"}
    if args.gc_verify:
        jit_env["GUILE_GC_VERIFY"] = "1"
    m_chez = run_scheme([chez_bin, "--script"], matrix_code, {}, args.timeout * 2)
    m_vm = run_scheme([args.binary, "--engine=vm", "-q", "-s"], matrix_code, {}, args.timeout * 2)
    m_jit = run_scheme([args.binary, "--engine=jit", "-q", "-s"], matrix_code, {**jit_env, "GUILE_JIT_THRESHOLD": "0"}, args.timeout * 2)
    if not (m_chez[0] == 0 and m_vm[0] == 0 and m_jit[0] == 0 and m_chez[1] == m_vm[1] == m_jit[1]):
        failures += 1
        print("[MATRIX DIVERGENCE vs Chez Scheme]")
        c_lines = m_chez[1].splitlines()
        v_lines = m_vm[1].splitlines()
        j_lines = m_jit[1].splitlines()
        for idx in range(max(len(c_lines), len(v_lines), len(j_lines))):
            cl = c_lines[idx] if idx < len(c_lines) else "<EOF>"
            vl = v_lines[idx] if idx < len(v_lines) else "<EOF>"
            jl = j_lines[idx] if idx < len(j_lines) else "<EOF>"
            if not (cl == vl == jl):
                print(f"  line {idx}:")
                print(f"    chez: {cl[:180]}")
                print(f"    vm  : {vl[:180]}")
                print(f"    jit : {jl[:180]}")
        if m_chez[0] != 0:
            print(f"  chez stderr: {m_chez[2][:300]}")
        if m_vm[0] != 0:
            print(f"  vm   stderr: {m_vm[2][:300]}")
        if m_jit[0] != 0:
            print(f"  jit  stderr: {m_jit[2][:300]}")

    # 2. Grammar-based Random R5RS AST Seeds
    seeds = list(range(args.start_seed, args.start_seed + args.seeds))
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as ex:
        futs = [ex.submit(check_r5rs_seed, args.binary, chez_bin, s, args.timeout, args.gc_verify) for s in seeds]
        for fut in concurrent.futures.as_completed(futs):
            seed, ok, code, runs = fut.result()
            if not ok:
                failures += 1
                print(f"[CHEZ 3-WAY DIVERGENCE] seed={seed}", flush=True)
                for name, (rc, out, err) in runs.items():
                    print(f"  {name:5s}: rc={rc} out={out.strip()[:140]!r} err={err.strip()[:140]!r}", flush=True)
                out_dir = Path(args.out_dir)
                out_dir.mkdir(parents=True, exist_ok=True)
                h = hashlib.sha256(code.encode("utf-8")).hexdigest()[:12]
                scm_path = out_dir / f"chezdiff-{seed}-{h}.scm"
                scm_path.write_text(code, encoding="utf-8")
                print(f"  saved repro -> {scm_path}", flush=True)

    dt = time.perf_counter() - t0
    print(
        f"Chez 3-Way Oracle ({chez_bin}): {len(matrix)} R5RS matrices + {args.seeds} Grammar AST seeds "
        f"in {dt:.1f}s -> {failures} divergences.",
        flush=True,
    )
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
