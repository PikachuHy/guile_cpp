#!/usr/bin/env python3
"""Comprehensive combinatorial + randomized GNU Guile 1.8.8 semantic contract oracle."""

import argparse
import os
import random
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Dict, List, Optional, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
ROOT_DIR = SCRIPT_DIR.parent.parent


def detect_ltdl_path(gnu_guile: str) -> str:
    guile_cfg = Path(gnu_guile).with_name("guile-config")
    if guile_cfg.exists():
        try:
            r = subprocess.run(
                [str(guile_cfg), "info", "libdir"],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                timeout=5,
            )
            if r.returncode == 0 and r.stdout.strip():
                return r.stdout.strip()
        except Exception:
            pass
    return ""


HARNESS_HEADER = r"""
(use-modules (srfi srfi-1) (srfi srfi-4) (srfi srfi-13) (srfi srfi-14)
             ((srfi srfi-60) #:select (bitwise-if first-set-bit copy-bit copy-bit-field
                                       rotate-bit-field reverse-bit-field
                                       integer->list list->integer))
             (oop goops) (ice-9 weak-vector) (ice-9 regex) (ice-9 receive)
             (ice-9 rdelim) (ice-9 optargs) (ice-9 syncase)
             ((ice-9 format) #:select ((format . ice9-format))))

(define-class <od-a> ()
  (x #:init-value 1 #:init-keyword #:x #:accessor od-x)
  (cls-slot #:init-value 100 #:allocation #:class #:accessor od-cls))
(define-class <od-b> (<od-a>)
  (y #:init-value 2 #:init-keyword #:y #:accessor od-y))
(define-generic od-sum)
(define-method (od-sum (o <od-a>)) (od-x o))
(define-method (od-sum (o <od-b>)) (+ (next-method) (od-y o)))

(define (%norm x)
  (cond
    ((and (real? x) (inexact? x) (not (= x x))) '(inexact nan))
    ((and (real? x) (inexact? x) (= x +inf.0)) '(inexact +inf))
    ((and (real? x) (inexact? x) (= x -inf.0)) '(inexact -inf))
    ((and (real? x) (inexact? x) (eqv? x -0.0)) '(inexact -0.0))
    ((and (real? x) (inexact? x) (eqv? x 0.0)) '(inexact 0.0))
    ((and (real? x) (inexact? x))
     (if (> (abs x) 1e12)
         (list 'inexact-sci (inexact->exact (round (/ x (expt 10.0 (- (floor (/ (log (abs x)) (log 10.0))) 6))))))
         (list 'inexact-approx (inexact->exact (round (* x 1e7))))))
    ((and (complex? x) (not (real? x)))
     (list 'complex (%norm (real-part x)) (%norm (imag-part x))))
    ((pair? x) (cons (%norm (car x)) (%norm (cdr x))))
    ((vector? x) (list->vector (map %norm (vector->list x))))
    ((and (string? x) (string-index x #\newline))
     (cons 'str-chars (string->list x)))
    (else x)))

(define (%check tag thunk)
  (let ((res (catch #t
               (lambda () (list 'ok (%norm (thunk))))
               (lambda (key . args) (list 'err key)))))
    (write (list tag res))
    (newline)))

(define (%try thunk)
  (catch #t
    (lambda () (list 'ok (%norm (thunk))))
    (lambda (key . args) (list 'err key))))
"""


def build_combinatorial_number_cases() -> List[Tuple[str, str]]:
    """Combinatorial matrix over Guile 1.8.8 numeric tower & bitwise ops."""
    cases: List[Tuple[str, str]] = []

    # 1. Unary predicates and operations over full numeric tower
    vals = [
        "0", "1", "-1", "2", "-2", "3", "-3",
        "0.0", "-0.0", "1.0", "-1.0", "1.5", "-1.5", "2.5", "-2.5", "0.5", "-0.5",
        "1/2", "-1/2", "3/2", "-3/2", "5/2", "-5/2", "1/3", "-7/4",
        "+inf.0", "-inf.0", "+nan.0",
        "1+2i", "1.0+2.0i", "0+1i", "0-1i", "2+0i", "2.0+0.0i",
        "100000000000000000000", "-100000000000000000000",
        "100000000000000000001", "-100000000000000000001",
    ]
    unary_ops = [
        "exact?", "inexact?", "integer?", "rational?", "real?", "complex?",
        "zero?", "positive?", "negative?", "even?", "odd?",
        "abs", "floor", "ceiling", "truncate", "round",
        "numerator", "denominator", "real-part", "imag-part",
        "magnitude", "angle", "exact->inexact", "inexact->exact",
        "1+", "1-", "-", "/", "sqrt", "exp", "log", "sin", "cos", "atan",
    ]
    # Skip verified upstream GNU Guile 1.8.8 bugs on non-finite doubles:
    # - Guile 1.8.8 falsely reports (rational? +nan.0) => #t, (even? +inf.0) => #t AND (odd? +inf.0) => #t
    # - Guile 1.8.8 returns pi for (angle +nan.0), nan+pi*i for (log +nan.0), nan+nan*i for (atan 0-1i)
    nonfinite = {"+inf.0", "-inf.0", "+nan.0"}
    for op in unary_ops:
        filtered = vals
        if op in ("rational?", "even?", "odd?"):
            filtered = [v for v in vals if v not in nonfinite]
        elif op in ("angle", "log"):
            filtered = [v for v in vals if v != "+nan.0"]
        elif op == "atan":
            filtered = [v for v in vals if v not in ("0+1i", "0-1i")]
        body = "(list " + " ".join(f"(%try (lambda () ({op} {v})))" for v in filtered) + ")"
        cases.append((f"num-unary-{op}", body))

    # 2. Binary operations over representative numeric tower cross-product
    bvals = [
        "0", "1", "-1", "2", "-3", "0.0", "-0.0", "1.5", "-2.5",
        "1/2", "-3/4", "+inf.0", "-inf.0", "+nan.0", "1+2i",
        "100000000000000000000", "-100000000000000000000",
    ]
    for op in ["+", "-", "*", "/", "=", "<", "<=", ">", ">=", "eqv?", "equal?", "min", "max"]:
        # Chunk pairs into groups so each check stays concise and easy to localize.
        # Skip verified upstream Guile 1.8.8 bugs:
        # - complex x bignum (segfault/corrupt imag on ARM64 Guile 1.8.8)
        # - (= frac +inf.0) => #t in Guile 1.8.8
        # - (min/max frac +nan.0) => frac in Guile 1.8.8
        # - (<=/ >= +nan.0 complex) => #f instead of wrong-type-arg in Guile 1.8.8
        for i, a in enumerate(bvals):
            exprs = []
            for b in bvals:
                if ("i" in a and len(b) > 12) or ("i" in b and len(a) > 12):
                    continue
                if op == "=" and (("/" in a and b in nonfinite) or ("/" in b and a in nonfinite)):
                    continue
                if op in ("min", "max") and (("/" in a and b == "+nan.0") or ("/" in b and a == "+nan.0")):
                    continue
                if op in ("<=", ">=") and ((a == "+nan.0" and "i" in b) or (b == "+nan.0" and "i" in a)):
                    continue
                exprs.append(f"(%try (lambda () ({op} {a} {b})))")
            cases.append((f"num-bin-{op}-{i}", f"(list {' '.join(exprs)})"))

    # Real x Complex with infinities (guards against std::complex 0.0*inf=NaN)
    cases.append(("num-real-complex-inf", """
      (list (* 0.0 +inf.0+3i) (* 2.0 +inf.0+1i) (* 2.0 1+inf.0i) (* +inf.0 1+2i)
            (/ -0.0 1+2i) (/ -0.0 1-2i) (/ -0.0 -1+2i) (/ -0.0 -1-2i)
            (/ -0.0 0+1i) (/ 0.0 -1+2i) (/ +inf.0+2i 2.0) (/ 2.0+inf.0i 2.0))
    """))

    # Unary gcd parity over full numeric tower (GNU Guile 1.8.8 takes abs of any real, preserves -0.0, rejects non-real complex)
    cases.append(("num-unary-gcd", "(list " + " ".join(
        f"(%try (lambda () (gcd {v})))"
        for v in ["0", "1", "-1", "5", "-5", "0.0", "-0.0", "2.5", "-2.5", "1/2", "-1/2",
                  "+inf.0", "-inf.0", "+nan.0", "1+2i", "2+0i",
                  "100000000000000000000", "-100000000000000000000"]
    ) + ")"))

    # 3. Integer division / gcd / lcm / rationalize / expt / make-rectangular / make-polar
    div_vals = ["0", "1", "-1", "7", "-7", "10", "-10", "3.0", "-3.0", "2.5", "1/2",
                "100000000000000000000", "-100000000000000000000"]
    for op in ["quotient", "remainder", "modulo", "gcd", "lcm"]:
        exprs = []
        for a in div_vals:
            for b in ["0", "1", "-1", "3", "-3", "4.0", "10000000000000000000"]:
                exprs.append(f"(%try (lambda () ({op} {a} {b})))")
        cases.append((f"num-idiv-{op}", "(list " + " ".join(exprs) + ")"))

    # expt matrix (avoiding Homebrew Guile 1.8.8's known ARM64 (expt 2 k>=32) bug
    # and Guile 1.8.8's (expt +nan.0 non-int) => complex nan+nani quirk)
    expt_bases = ["0", "0.0", "-0.0", "1", "-1", "2", "-2", "3", "-3", "1/2", "-1/2",
                  "2.0", "-2.0", "+inf.0", "-inf.0", "0+1i", "1+1i"]
    expt_exps = ["0", "0.0", "-0.0", "1", "-1", "2", "-2", "3", "-3", "0.5", "-0.5",
                 "1.0", "-1.0", "+inf.0", "-inf.0", "+nan.0"]
    for i, a in enumerate(expt_bases):
        exprs = " ".join(f"(%try (lambda () (expt {a} {b})))" for b in expt_exps)
        cases.append((f"num-expt-{i}", f"(list {exprs})"))

    # rationalize matrix (skip y=+nan.0 where Guile 1.8.8 returns 1.0, inexact x with y=0 where
    # Guile 1.8.8 overflows, and x=+/-0.0 where Guile 1.8.8 drops inexactness to exact 0)
    rat_xs = ["0", "3/10", "-3/10", "0.3", "-0.3", "3", "-3", "+inf.0", "+nan.0"]
    rat_ys = ["1/10", "0.1", "0", "0.0", "+inf.0", "-inf.0", "-1/10"]
    cases.append(("num-rationalize", "(list " + " ".join(
        f"(%try (lambda () (rationalize {x} {y})))"
        for x in rat_xs for y in rat_ys
        if not (x in ("0.3", "-0.3") and y in ("0", "0.0"))
    ) + ")"))

    # Bitwise / SRFI-60 matrix
    bit_vals = ["0", "1", "-1", "5", "-5", "255", "-256",
                "100000000000000000000", "-100000000000000000000"]
    cases.append(("num-bitwise-unary", "(list " + " ".join(
        f"(list (lognot {x}) (logcount {x}) (integer-length {x}) (ash {x} 0) (ash {x} 5) (ash {x} -3) (ash {x} -100))"
        for x in bit_vals
    ) + ")"))
    cases.append(("num-bitwise-binary", "(list " + " ".join(
        f"(list (logand {a} {b}) (logior {a} {b}) (logxor {a} {b}) (logtest {a} {b}))"
        for a in bit_vals[:6] for b in bit_vals
    ) + ")"))
    cases.append(("num-bitwise-bits", """
      (list (logbit? 0 1) (logbit? 1 1) (logbit? 0 -1) (logbit? 100 -1) (logbit? 100 1)
            (logbit? 70 (ash 1 70)) (logbit? 69 (ash 1 70))
            (bit-extract 255 2 6) (bit-extract -1 0 8) (bit-extract (ash 1 70) 68 72)
            (bitwise-if #b1010 #b1100 #b0011)
            (first-set-bit 0) (first-set-bit 1) (first-set-bit 8) (first-set-bit -8)
            (copy-bit 0 0 #t) (copy-bit 1 3 #f) (copy-bit-field 0 1 4 5)
            (rotate-bit-field #b0110 1 0 4) (reverse-bit-field #b10100 0 5)
            (integer->list 10 5) (list->integer '(#t #f #t #f)))
    """))

    # String <-> number conversions
    cases.append(("num-str-conv", """
      (list (number->string 0) (number->string -0.0) (number->string 0.0)
            (number->string 255 2) (number->string 255 8) (number->string 255 10) (number->string 255 16)
            (number->string -255 16) (number->string 3/4 2) (number->string -5/8 16)
            (number->string 100000000000000000000 16)
            (string->number "0") (string->number "-0.0") (string->number "3/4")
            (string->number "3/0") (string->number "0/0")
            (string->number "#x1f") (string->number "#b10101") (string->number "#o77")
            (string->number "#e1.5") (string->number "#i3/4") (string->number "#e#x10")
            (string->number "#i#b101") (string->number "1+2i") (string->number "-i")
            (string->number "+i") (string->number "1@0") (string->number "1e2")
            (string->number "1.5s2") (string->number "1.5d2")
            (string->number "ff" 16) (string->number "101" 2)
            (string->number "") (string->number "1/2/3") (string->number "nope")
            (string->number "12" 10) (string->number "10" 8))
    """))
    return cases


def build_curated_suite() -> List[Tuple[str, str]]:
    """Comprehensive curated contract suite across all Guile 1.8.8 subsystems."""
    return [
        # --- 1. Arrays, Shared Arrays, Enclosed Arrays, UVecs, Bitvectors ---
        ("arr-0d-1d-2d-shifted", """
          (let* ((a0 (make-array 'z))
                 (a1 (make-array 0 '(2 5)))
                 (v1 (vector 10 20 30 40))
                 (m1 (make-array 0 '(1 2) '(10 12)))
                 (m2 (make-array 0 '(0 3) '(9 13)))
                 (empty (make-array 0 '(5 4) '(0 2))))
            (array-copy! v1 a1)
            (array-index-map! m1 (lambda (i j) (+ (* i 100) j)))
            (array-copy! m1 m2)
            (let ((tr (transpose-array m1 1 0))
                  (sh (make-shared-array m2 (lambda (i j) (list (+ i 1) (+ j 10))) 2 3))
                  (rev (make-shared-array v1 (lambda (i) (list (- 3 i))) 4)))
              (list (array-ref a0) (array-dimensions a0) (array-rank a0)
                    (array->list a1) (array-dimensions a1) (array-shape a1)
                    (array-ref m2 1 10) (array-ref m2 2 12) (array-ref m2 0 9)
                    (array->list tr) (array->list sh) (array->list rev)
                    (array-dimensions empty) (array-rank empty) (array->list empty)
                    (array-in-bounds? m1 1 10) (array-in-bounds? m1 0 10)
                    (array-in-bounds? empty 5 0)
                    (shared-array-offset sh) (shared-array-increments sh)
                    (equal? (make-array 1 '(1 2)) (make-array 1 '(1 2)))
                    (equal? (make-array 1 '(1 2)) (make-array 1 '(0 1))))))
        """),
        ("arr-enclosed-and-mutable", """
          (let* ((m (list->array 2 '((1 2 3) (4 5 6))))
                 (enc (enclose-array m 0))
                 (row0 (array-ref enc 0)))
            (array-set! row0 99 1)
            (let* ((r-after-mut (array->list m))
                   (enc2 (enclose-array (list->array 2 '((10 20) (30 40))) 0)))
              (array-set! enc2 #(77 88) 1)
              (let ((r-after-row-replace (array->list enc2))
                    (err-oob (%try (lambda () (array-ref m 5 0))))
                    (err-bad-row (%try (lambda () (array-set! enc2 #(1 2 3) 0)))))
                (list r-after-mut r-after-row-replace err-oob err-bad-row))))
        """),
        ("arr-uvec-and-bitvec", """
          (let ((u8 (u8vector 0 1 255))
                (s8 (s8vector -128 0 127))
                (u16 (u16vector 0 65535))
                (s16 (s16vector -32768 0 32767))
                (u32 (u32vector 0 4294967295))
                (s32 (s32vector -2147483648 2147483647))
                (f32 (f32vector 1.5 -2.25))
                (f64 (f64vector 3.5 -4.75))
                (bv (bitvector #t #f #t #t #f #t)))
            (bit-invert! bv)
            (let ((inv (bitvector->list bv))
                  (cnt (bit-count #t bv))
                  (pos (bit-position #t bv 0))
                  (pos2 (bit-position #f bv 1)))
              (bitvector-fill! bv #t)
              (list (u8vector->list u8) (s8vector->list s8)
                    (u16vector->list u16) (s16vector->list s16)
                    (u32vector->list u32) (s32vector->list s32)
                    (f32vector->list f32) (f64vector->list f64)
                    inv cnt pos pos2 (bitvector->list bv)
                    (array-type u8) (array-type s16) (array-type f64) (array-type bv)
                    (%try (lambda () (u8vector-set! u8 0 256)))
                    (%try (lambda () (s8vector-set! s8 0 128)))
                    (%try (lambda () (u8vector-ref u8 9))))))
        """),
        ("arr-typed-char-and-map", """
          (let ((dst (make-typed-array 'a #\\x '(0 2)))
                (dst2 (make-typed-array 'a #\\z '(2 4)))
                (src "abc")
                (log '()))
            (array-map! dst char-upcase src)
            (array-copy! dst dst2)
            (array-for-each (lambda (c) (set! log (cons c log))) dst)
            (let ((sh (make-shared-array dst (lambda (i) (list (- 2 i))) 3)))
              (list (array->list dst) (array->list dst2) (array->list sh)
                    (reverse log) (array-type dst) (string? dst))))
        """),
        ("arr-weak-vector-and-shared", """
          (let* ((wv (make-weak-vector 4 'init))
                 (sh (make-shared-array wv (lambda (i) (list (- 3 i))) 4)))
            (vector-set! wv 1 'alpha)
            (vector-set! sh 0 'beta)
            (list (vector-length wv) (vector-ref wv 1) (vector-ref wv 3)
                  (vector-ref sh 2) (vector-ref sh 0) (weak-vector? wv)))
        """),
        ("arr-contents-len1-stride0", """
          (let ((s1 (make-shared-array '#(1 2 3) (lambda (i j) (list i)) 3 1))
                (s2 (make-shared-array '#(1 2 3) (lambda (i j) (list j)) 1 3))
                (s3 (make-shared-array '#(1 2 3) (lambda (i j) (list 0)) 2 2)))
            (list (array-contents s1) (array-contents s2) (array-contents s3)))
        """),

        # --- 2. SRFI-1 Full Contract ---
        ("srfi1-constructors-selectors", """
          (list (xcons 1 2) (cons* 1 2 3) (make-list 3 'a)
                (list-tabulate 4 (lambda (i) (* i i)))
                (iota 5) (iota 4 10 2)
                (proper-list? '(1 2 3)) (proper-list? '(1 . 2)) (proper-list? '())
                (dotted-list? '(1 . 2)) (dotted-list? 5) (dotted-list? '(1 2))
                (null-list? '()) (null-list? '(1))
                (first '(a b c d e)) (second '(a b c d e)) (third '(a b c d e))
                (fourth '(a b c d e)) (fifth '(a b c d e))
                (take '(a b c d) 2) (drop '(a b c d) 2)
                (take-right '(a b c d) 2) (drop-right '(a b c d) 2)
                (call-with-values (lambda () (split-at '(a b c d e) 2)) list)
                (last '(a b c)) (last-pair '(a b c))
                (concatenate '((1 2) () (3 4 5)))
                (zip '(1 2 3) '(a b c))
                (call-with-values (lambda () (unzip2 '((1 a) (2 b) (3 c)))) list))
        """),
        ("srfi1-ho-fold-filter-search", """
          (list (fold + 0 '(1 2 3 4))
                (fold cons '() '(a b c))
                (fold-right cons '() '(a b c))
                (reduce + 0 '(1 2 3 4)) (reduce + 99 '())
                (reduce-right cons '() '(1 2 3))
                (unfold (lambda (x) (> x 4)) (lambda (x) (* x x)) 1+ 1)
                (unfold-right (lambda (x) (> x 4)) (lambda (x) (* x x)) 1+ 1)
                (filter even? '(1 2 3 4 5 6))
                (remove even? '(1 2 3 4 5 6))
                (filter-map (lambda (x) (and (even? x) (* x 10))) '(1 2 3 4 5 6))
                (call-with-values (lambda () (partition odd? '(1 2 3 4 5))) list)
                (find even? '(1 3 5 6 8)) (find even? '(1 3 5))
                (find-tail even? '(1 3 5 6 8))
                (take-while odd? '(1 3 5 6 7)) (drop-while odd? '(1 3 5 6 7))
                (call-with-values (lambda () (span odd? '(1 3 5 6 7))) list)
                (call-with-values (lambda () (break even? '(1 3 5 6 7))) list)
                (any even? '(1 3 4 5)) (any even? '(1 3 5))
                (every odd? '(1 3 5)) (every odd? '(1 2 5))
                (list-index even? '(1 3 6 8)) (list-index even? '(1 3 5))
                (delete 2 '(1 2 3 2 4)) (delete-duplicates '(1 2 1 3 2 4))
                (append-map (lambda (x) (list x (* x 10))) '(1 2 3))
                (count even? '(1 2 3 4 5 6)))
        """),
        ("srfi1-sets-and-errors", """
          (list (lset<= eq? '(a) '(a b) '(a b c))
                (lset= eq? '(b a) '(a b))
                (lset-adjoin eq? '(a b) 'b 'c)
                (lset-union eq? '(a b) '(b c))
                (lset-intersection eq? '(a b c) '(b c d))
                (lset-difference eq? '(a b c) '(b d))
                (lset-xor eq? '(a b) '(b c))
                (alist-cons 'a 1 '((b . 2)))
                (alist-delete 'b '((a . 1) (b . 2) (c . 3)))
                (%try (lambda () (take '(1 2) 5)))
                (%try (lambda () (drop '(1 2) -1)))
                (%try (lambda () (filter even? '(1 . 2))))
                (%try (lambda () (fold + 0 '(1 . 2))))
                (%try (lambda () (remove even? '(1 . 2)))))
        """),

        # --- 3. SRFI-13 & SRFI-14 Full Contract ---
        ("srfi13-pred-trim-pad-take", """
          (list (string-null? "") (string-null? "a")
                (string-any char-numeric? "ab3c") (string-any char-numeric? "abc")
                (string-every char-alphabetic? "abc") (string-every char-alphabetic? "ab3")
                (string-tabulate (lambda (i) (integer->char (+ 65 i))) 4)
                (string-take "abcdef" 3) (string-drop "abcdef" 3)
                (string-take-right "abcdef" 2) (string-drop-right "abcdef" 2)
                (string-pad "ab" 5 #\\0) (string-pad "abcdef" 3 #\\0)
                (string-pad-right "ab" 5 #\\0) (string-pad-right "abcdef" 3 #\\0)
                (string-trim "  hi  ") (string-trim-right "  hi  ") (string-trim-both "  hi  ")
                (string-trim "aaab" #\\a) (string-trim-right "baaa" #\\a)
                (string-trim-both "12abc34" char-numeric?))
        """),
        ("srfi13-search-case-fold-join", """
          (list (string-index "hello" #\\l) (string-index-right "hello" #\\l)
                (string-index "hello" #\\l 3) (string-index-right "hello" #\\l 0 3)
                (string-skip "aaab" #\\a) (string-skip-right "baaa" #\\a)
                (string-count "banana" #\\a)
                (string-count "banana" (lambda (c) (char=? c #\\n)))
                (string-contains "foobarbaz" "bar") (string-contains "foobarbaz" "qux")
                (string-contains-ci "FooBarBaz" "BAR")
                (string-prefix-length "abcdef" "abcxyz")
                (string-suffix-length "xyzdef" "abcdef")
                (string-prefix? "abc" "abcdef") (string-suffix? "def" "abcdef")
                (string-upcase "aBc-1") (string-downcase "aBc-1")
                (string-titlecase "hello world-foo")
                (string-reverse "abcdef") (string-reverse "abcdef" 1 4)
                (string-concatenate '("a" "" "bc" "d"))
                (string-concatenate-reverse '("a" "b" "c"))
                (string-map char-upcase "abc")
                (string-fold cons '() "abc") (string-fold-right cons '() "abc")
                (string-unfold (lambda (n) (= n 4)) (lambda (n) (integer->char (+ 97 n))) 1+ 0)
                (string-unfold-right (lambda (n) (= n 4)) (lambda (n) (integer->char (+ 97 n))) 1+ 0)
                (string-replace "abcdef" "XY" 2 4)
                (xsubstring "abc" 1 7) (xsubstring "abc" -2 4)
                (string-tokenize "  foo   bar\\tbaz ")
                (string-filter char-alphabetic? "a1b2c3")
                (string-delete char-numeric? "a1b2c3")
                (string-join '("a" "b" "c") "-" 'infix)
                (string-join '() "-" 'infix)
                (string-join '("a" "b") "/" 'prefix)
                (string-join '("a" "b") "/" 'suffix)
                (%try (lambda () (string-join '() "-" 'strict-infix)))
                (%try (lambda () (string-index "abc" #\\a 5)))
                (%try (lambda () (string-take "abc" 5))))
        """),
        ("srfi14-char-sets", """
          (let ((cs1 (string->char-set "abc"))
                (cs2 (string->char-set "bcd")))
            (list (char-set? cs1) (char-set-size cs1)
                  (char-set-contains? cs1 #\\b) (char-set-contains? cs1 #\\z)
                  (char-set= cs1 (char-set #\\c #\\a #\\b))
                  (char-set<= (char-set #\\a #\\b) cs1)
                  (char-set-size (char-set-union cs1 cs2))
                  (char-set-size (char-set-intersection cs1 cs2))
                  (char-set-size (char-set-difference cs1 cs2))
                  (char-set-size (char-set-xor cs1 cs2))
                  (char-set-contains? (char-set-complement cs1) #\\a)
                  (char-set-contains? (char-set-complement cs1) #\\z)
                  (char-set-count char-lower-case? (string->char-set "aBcD12"))
                  (char-set-contains? char-set:digit #\\7)
                  (char-set-contains? char-set:hex-digit #\\f)
                  (char-set-contains? char-set:whitespace #\\tab)))
        """),

        # --- 4. Lists, Alists, Hash Tables, Sort, Cycles ---
        ("list-hash-sort-assoc", """
          (let ((ht (make-hash-table 11)))
            (hash-set! ht "k1" 10)
            (hash-set! ht "k2" 20)
            (hash-set! ht "k3" 30)
            (hash-remove! ht "k2")
            (list (hash-ref ht "k1") (hash-ref ht "k2" 'gone)
                  (hash-fold (lambda (k v acc) (+ acc v)) 0 ht)
                  (assoc "b" '(("a" . 1) ("b" . 2)))
                  (assv 2 '((1 . a) (2 . b)))
                  (assq 'b '((a . 1) (b . 2)))
                  (member "b" '("a" "b" "c"))
                  (memv 2 '(1 2 3))
                  (memq 'b '(a b c))
                  (sort '(5 1 4 2 8 3) <)
                  (stable-sort '((2 . a) (1 . b) (2 . c) (1 . d)) (lambda (x y) (< (car x) (car y))))
                  (merge '(1 4 7) '(2 3 8) <)
                  (sorted? '(1 2 2 5) <=)
                  (sorted? '(1 3 2) <)
                  (list-copy '(1 2 3))
                  (append '(1 2) '() '(3 4) 5)))
        """),

        # --- 5. Reader, Printer, Format, Keywords, Symbols ---
        ("read-print-format-keywords", """
          (list (simple-format #f "~a=~s~~%" 'k "hi")
                (simple-format #f "~a ~s ~a" 1 "two" #t)
                (%try (lambda () (simple-format #f "bad~")))
                (%try (lambda () (simple-format #f "~a ~a" 1)))
                (call-with-input-string "#! block comment !# 42" read)
                (call-with-input-string "#:foo" read)
                (keyword? #:foo) (keyword? 'foo)
                (keyword->symbol #:bar)
                (symbol->keyword 'baz)
                (eq? #:foo (symbol->keyword 'foo))
                (call-with-output-string (lambda (p) (write '(#\\space #\\newline #\\tab #\\a) p)))
                (string->list (call-with-input-string (call-with-output-string (lambda (p) (write "a\\"b\\nc\\td" p))) read))
                (call-with-input-string "(1 . (2 3))" read)
                (call-with-input-string "#(1 2 3)" read)
                (symbol->string (call-with-input-string "#{foo bar}#" read))
                (symbol->string (call-with-input-string "#{a\\\\b}#" read))
                (call-with-output-string (lambda (p) (write (string->symbol "a}#b") p)))
                (eq? (call-with-input-string (call-with-output-string (lambda (p) (write (string->symbol "a}#b") p))) read)
                     (string->symbol "a}#b"))
                (symbol-append 'foo '- 'bar))
        """),

        # --- 6. Control, Quasiquote, Macros, Fluids, Hooks, Structs, GOOPS, Modules ---
        ("ctrl-qq-cond-case-values", """
          (let ((x 2) (xs '(10 20)))
            (list `(1 ,x ,@xs 3)
                  `#(,x ,@xs)
                  `(a . ,x)
                  `(a ,@(list 1 2) . 3)
                  (let ((y 3)) `(outer `(inner ,y ,,x)))
                  (case (+ 1 1) ((1 3) 'odd) ((2 4) 'even) (else 'other))
                  (cond ((values 1 2) (lambda (a b) (= (+ a b) 3)) => (lambda (a b) (* a b)))
                        (else 'bad))
                  (cond ((values 1 2) (lambda (a b) #f) => (lambda (a b) 'bad))
                        (else 'ok))
                  (receive (a b . rest) (values 1 2 3 4) (list a b rest))
                  (%try (lambda () (eval '`(1 ,@42 2) (interaction-environment))))))
        """),
        ("ctrl-dw-catch-throw-handler", """
          (let ((trace '()))
            (let ((r1 (call/cc (lambda (exit)
                        (dynamic-wind
                          (lambda () (set! trace (cons 'b trace)))
                          (lambda () (set! trace (cons 't trace)) (exit 'escaped))
                          (lambda () (set! trace (cons 'a trace)))))))
                  (r2 (catch 'boom
                        (lambda ()
                          (with-throw-handler 'boom
                            (lambda ()
                              (dynamic-wind
                                (lambda () (set! trace (cons 'wb trace)))
                                (lambda () (throw 'boom 99))
                                (lambda () (set! trace (cons 'wa trace)))))
                            (lambda (k v) (set! trace (cons (list 'wth k v) trace)))))
                        (lambda (k v) (list 'caught k v)))))
              (list r1 r2 (reverse trace))))
        """),
        ("ctrl-fluids-hooks-structs", """
          (let* ((f1 (make-fluid))
                 (f2 (make-fluid))
                 (h (make-hook 1))
                 (log '())
                 (vt (make-vtable-vtable "pw" 0))
                 (st (make-struct vt 0 'init)))
            (fluid-set! f1 'outer1)
            (fluid-set! f2 'outer2)
            (let ((fl-res (with-fluids* (list f1 f2) '(in1 in2)
                            (lambda ()
                              (let ((a (fluid-ref f1)))
                                (fluid-set! f1 'mutated)
                                (list a (fluid-ref f1) (fluid-ref f2)))))))
              (add-hook! h (lambda (x) (set! log (cons (list 'h1 x) log))))
              (add-hook! h (lambda (x) (set! log (cons (list 'h2 x) log))) #t)
              (run-hook h 7)
              (struct-set! st 0 'updated)
              (list fl-res (fluid-ref f1) (fluid-ref f2)
                    (reverse log) (struct? st) (struct-ref st 0))))
        """),
        ("ctrl-localeval-and-modules", """
          (let ((x 10) (y 20))
            (let ((f (lambda () (list x y))))
              (local-eval '(set! x (+ x 5)) (procedure-environment f))
              (let ((m (make-module 31 (list (resolve-interface '(guile))))))
                (eval '(define a 42) m)
                (eval '(define (inc z) (+ z a)) m)
                (list x (f) (eval '(inc 8) m)))))
        """),
        ("goops-inheritance-and-slots", """
          (let ((a (make <od-a> #:x 10))
                (b (make <od-b> #:x 10 #:y 25)))
            (set! (od-cls a) 200)
            (list (is-a? b <od-a>) (is-a? a <od-b>)
                  (od-sum a) (od-sum b)
                  (od-cls a) (od-cls b)
                  (slot-bound? a 'x) (slot-exists? b 'y) (slot-exists? a 'y)))
        """),

        # --- 7. Ports, Soft Ports, Regex, Path, Options, Time ---
        ("ports-string-and-soft", """
          (let* ((pout (call-with-output-string
                         (lambda (p)
                           (display "abcde" p)
                           (seek p 1 SEEK_SET)
                           (display "XY" p)
                           (seek p 0 SEEK_END)
                           (display "!" p))))
                 (pin (call-with-input-string "hello\\nworld"
                        (lambda (p)
                          (let* ((c1 (read-char p))
                                 (_ (unread-char #\\Z p))
                                 (pk (peek-char p))
                                 (c2 (read-char p))
                                 (l1 (read-line p))
                                 (ln (port-line p))
                                 (l2 (read-line p)))
                            (list c1 pk c2 l1 ln l2)))))
                 (soft-log '())
                 (sp (make-soft-port
                       (vector (lambda (c) (set! soft-log (cons c soft-log)))
                               (lambda (s) (set! soft-log (cons s soft-log)))
                               (lambda () (set! soft-log (cons 'flush soft-log)))
                               #f
                               (lambda () (set! soft-log (cons 'close soft-log))))
                       "w")))
            (display "hi" sp)
            (write-char #\\! sp)
            (force-output sp)
            (close-port sp)
            (list pout pin (reverse soft-log)))
        """),
        ("posix-path-regex-options", """
          (let ((orig (read-options))
                (rx (make-regexp "([a-z]+)-([0-9]+)")))
            (let ((err (%try (lambda () (read-options '(copy bogus-opt)))))
                  (m (regexp-exec rx "pre foo-123 post")))
              (list err
                    (equal? orig (read-options))
                    (basename "/a/b/foo.scm" ".scm")
                    (basename "/a/b/foo.scm" ".txt")
                    (basename "/" "/")
                    (basename "" "")
                    (dirname "/a/b/c")
                    (dirname "foo")
                    (dirname "/")
                    (match:substring m 0)
                    (match:substring m 1)
                    (match:substring m 2)
                    (regexp-substitute #f m 'pre "[" 2 ":" 1 "]" 'post))))
        """),
        ("num-variadic-arity", """
          (list
            (+) (*) (gcd) (lcm)
            (+ 5) (+ 2.5) (- 5) (- 2.5) (* 5) (/ 2) (/ 2.0)
            (gcd -6) (gcd -6.0) (lcm -6) (%try (lambda () (lcm -6.0)))
            (+ 1 2 3 4) (+ 1 2.5 3 1/2)
            (- 10 3 2 1) (- 10 2.5 1/2)
            (* 2 3 4 5) (* 0 1.5 3) (* 2 1/3 3)
            (/ 24 2 3 2) (/ 1 2 3)
            (min 5) (min 3 1 4 1.0) (max 5) (max 3 7.0 4 2)
            (= 2 2.0 4/2) (= 2 2 3)
            (< 1 2 3 4) (< 1 2 2 4) (<= 1 2 2 3) (> 4 3 2 1) (>= 4 3 3 1)
            (gcd 12 18 30) (gcd 0 0 0) (gcd 6 0 9)
            (lcm 2 3 4) (lcm 0 3 4) (lcm 6 10 15)
            (%try (lambda () (gcd 2.0 4.0 6.0)))
            (%try (lambda () (lcm 2.0 4.0 6.0)))
            (%try (lambda () (gcd 2 4 1.5)))
            (string-append) (string-append "a") (string-append "a" "b" "c" "d")
            (append) (append '(1 2)) (append '(1) '(2 3) '(4) 5)
            (char=? #\\a #\\a #\\a) (char<? #\\a #\\b #\\c) (char-ci=? #\\a #\\A #\\a))
        """),
        ("cross-repr-equiv-srfi1-hash", """
          (let* ((base (string-copy "xy_foo_zw"))
                 (sh-foo (make-shared-array base (lambda (i) (list (+ i 3))) 3))
                 (sub-foo (substring base 3 6))
                 (vbase (vector 0 10 20 30 0))
                 (sh-v (make-shared-array vbase (lambda (i) (list (+ i 1))) 3))
                 (ht (make-hash-table 11)))
            (hash-set! ht "foo" 'hit-str)
            (hash-set! ht #(10 20 30) 'hit-vec)
            (list
              (equal? "foo" sh-foo) (equal? sh-foo "foo") (equal? sub-foo sh-foo)
              (equal? #(10 20 30) sh-v) (equal? sh-v #(10 20 30))
              (pair? (member sh-foo (list "bar" "foo" "baz")))
              (pair? (member "foo" (list "bar" sh-foo "baz")))
              (assoc sh-foo (list (cons "bar" 1) (cons "foo" 2)))
              (assoc "foo" (list (cons "bar" 1) (cons sh-foo 3)))
              (pair? (member sh-foo (list "bar" "foo" "baz") equal?))
              (pair? (member "foo" (list "bar" sh-foo "baz") equal?))
              (assoc sh-foo (list (cons "bar" 1) (cons "foo" 4)) equal?)
              (assoc "foo" (list (cons "bar" 1) (cons sh-foo 5)) equal?)
              (delete sh-foo (list "a" "foo" "b"))))
        """),
        ("num-str-complex-cartesian", """
          (map (lambda (s)
                 (let ((r (%try (lambda () (string->number s)))))
                   (if (and (pair? r) (eq? (car r) 'ok) (number? (cadr r)))
                       (list s (exact? (cadr r)) (cadr r))
                       (list s r))))
               '("2+0i" "3+0i" "3/2+0i" "2.0+0i" "2+0.0i" "2.0+0.0i"
                 "#e2+0i" "#e3/2+0i" "#e0.5+0i" "#i2+0i" "#i3+0i"
                 "2@0" "#e2@0" "#i2@0" "0+0i" "-0+0i" "0-0i"
                 "#e#x10" "#i#x10" "#x#e10" "#x#i10" "#b#e101" "#o#i77"
                 "#e+inf.0+0i" "#e1+2i" "+inf.0+0i" "0+inf.0i"))
        """),
    ]


def build_random_cases(seed: int, count: int) -> List[Tuple[str, str]]:
    """Randomized contract generator across numbers, arrays, strings, SRFI-1, bitwise, and quasiquote."""
    rng = random.Random(seed)
    cases: List[Tuple[str, str]] = []
    # Keep exact integers <= 10^8 in random mixed arithmetic because upstream Guile 1.8.8
    # compiled with modern Clang overflows (* 10^12 10^12) mod 2^64 and GMP mpz_get_d truncates >2^53.
    nums = [
        "0", "1", "-1", "2", "-3", "7", "0.0", "-0.0", "1.5", "-2.5",
        "1/3", "-3/4", "100000000", "-100000000",
    ]

    def rand_num(depth: int = 0) -> str:
        if depth >= 2 or rng.random() < 0.4:
            return rng.choice(nums)
        op = rng.choice(["+", "-", "*", "min", "max"])
        return f"({op} {rand_num(depth + 1)} {rand_num(depth + 1)})"

    for i in range(count):
        kind = i % 20
        if kind == 0:
            expr = (
                f"(let ((a {rand_num()}) (b {rand_num()}))"
                f"  (list a b (exact? a) (= a b) (< a b) (eqv? a b)"
                f"        (%try (lambda () (floor a))) (%try (lambda () (round b)))))"
            )
        elif kind == 1:
            n = rng.choice([1, 2, 3, 5])
            a = rng.randint(-10, 10)
            b = a + n - 1
            m = rng.choice([1, 2, 3])
            c = rng.randint(-5, 5)
            d = c + m - 1
            expr = (
                f"(let* ((arr (make-array 0 '({a} {b}) '({c} {d})))"
                f"       (_ (array-index-map! arr (lambda (i j) (+ (* i 10) j))))"
                f"       (tr (transpose-array arr 1 0)))"
                f"  (list (array-dimensions arr) (array->list arr) (array->list tr)))"
            )
        elif kind == 2:
            s = "".join(rng.choices("abAB01 -_", k=rng.randint(0, 12)))
            esc = s.replace("\\", "\\\\").replace('"', '\\"')
            ch = rng.choice(["#\\a", "#\\0", "#\\space", "#\\-"])
            k = rng.randint(0, max(0, len(s)))
            expr = (
                f"(let ((s \"{esc}\")) "
                f"  (list (string-trim-both s) (string-index s {ch}) "
                f"        (string-index-right s {ch}) (string-count s {ch}) "
                f"        (string-take s {k}) (string-drop s {k}) "
                f"        (string-reverse s) (string-tokenize s)))"
            )
        elif kind == 3:
            xs = " ".join(str(rng.randint(-9, 9)) for _ in range(rng.randint(0, 8)))
            expr = (
                f"(let ((xs '({xs}))) "
                f"  (list (fold + 0 xs) (fold-right cons '() xs) "
                f"        (filter positive? xs) (remove zero? xs) "
                f"        (call-with-values (lambda () (partition even? xs)) list) "
                f"        (any negative? xs) (every integer? xs) "
                f"        (delete-duplicates xs) (sort xs <)))"
            )
        elif kind == 4:
            a = rng.choice(["0", "1", "-1", "42", "-42", "255", "100000000000000000000", "-100000000000000000000"])
            b = rng.choice(["0", "1", "-1", "15", "-16", "1023", "100000000000000000000"])
            sh = rng.randint(-12, 12)
            expr = (
                f"(list (logand {a} {b}) (logior {a} {b}) (logxor {a} {b}) "
                f"      (lognot {a}) (logcount {a}) (integer-length {a}) (ash {a} {sh}))"
            )
        elif kind == 5:
            x = rng.randint(-5, 5)
            ys = " ".join(str(rng.randint(0, 9)) for _ in range(rng.randint(0, 4)))
            expr = (
                f"(let ((x {x}) (ys '({ys}))) "
                f"  (list `(a ,x ,@ys b) `#(,x ,@ys) (length `(,@ys ,@ys))))"
            )
        elif kind == 6:
            # 3-list & 4-list SRFI-1 combinators with unequal lengths
            l1 = " ".join(str(rng.randint(-9, 9)) for _ in range(rng.randint(1, 6)))
            l2 = " ".join(str(rng.randint(-9, 9)) for _ in range(rng.randint(1, 6)))
            l3 = " ".join(str(rng.randint(-9, 9)) for _ in range(rng.randint(1, 6)))
            l4 = " ".join(str(rng.randint(1, 5)) for _ in range(rng.randint(1, 5)))
            expr = (
                f"(let ((a '({l1})) (b '({l2})) (c '({l3})) (d '({l4})) (log '())) "
                f"  (for-each (lambda (x y z) (set! log (cons (+ x y z) log))) a b c) "
                f"  (list (map + a b c) (map + a b c d) (map-in-order + a b c) (reverse log) "
                f"        (fold (lambda (x y z acc) (+ x y z acc)) 0 a b c) "
                f"        (fold-right (lambda (x y z acc) (cons (+ x y z) acc)) '() a b c) "
                f"        (filter-map (lambda (x y z) (and (even? (+ x y z)) (+ x y z))) a b c) "
                f"        (append-map (lambda (x y z) (list x (+ y z))) a b c) "
                f"        (any (lambda (x y z) (> (+ x y z) 4)) a b c) "
                f"        (every (lambda (x y z) (integer? (+ x y z))) a b c) "
                f"        (list-index (lambda (x y z) (even? (+ x y z))) a b c) "
                f"        (count (lambda (x y z) (odd? (+ x y z))) a b c) "
                f"        (list= = a a b) (lset-union = a b) (lset-intersection = a b) "
                f"        (lset-difference = a b) (lset-xor = a b)))"
            )
        elif kind == 7:
            # SRFI-13 + SRFI-14 combinators
            s1 = "".join(rng.choices("abCD01 -_", k=rng.randint(0, 10)))
            s2 = "".join(rng.choices("abCD01", k=rng.randint(0, 4)))
            e1 = s1.replace("\\", "\\\\").replace('"', '\\"')
            e2 = s2.replace("\\", "\\\\").replace('"', '\\"')
            lo = rng.randint(0, len(s1))
            hi = rng.randint(lo, len(s1))
            expr = (
                f"(let ((s \"{e1}\") (t \"{e2}\") (cs (string->char-set \"ab01\"))) "
                f"  (list (string-map char-upcase s) "
                f"        (string-fold (lambda (c acc) (+ acc (char->integer c))) 0 s) "
                f"        (string-fold-right cons '() s) "
                f"        (string-filter s cs) (string-delete s cs) "
                f"        (string-replace s t {lo} {hi}) "
                f"        (string-prefix? t s) (string-suffix? t s) "
                f"        (string-contains s t) "
                f"        (char-set-size (char-set-xor cs (string->char-set s)))))"
            )
        elif kind == 8:
            # SRFI-60 + unary/multi gcd/lcm + quotient/remainder/modulo
            x = rng.choice(["0", "1", "-1", "6", "-6", "-0.0", "2.5", "1/2", "-3/4", "+inf.0", "-inf.0", "+nan.0", "1+2i", "100000000000000000000"])
            y = rng.choice(["0", "1", "-1", "4", "-4", "6", "0.0", "1/3", "100000000000000000000"])
            bi = rng.choice(["0", "-1", "42", "-42", "65535", "100000000000000000000"])
            expr = (
                f"(list (%try (lambda () (gcd {x}))) (%try (lambda () (gcd {x} {y}))) "
                f"      (%try (lambda () (lcm {x}))) (%try (lambda () (lcm {x} {y}))) "
                f"      (%try (lambda () (quotient {x} {y}))) (%try (lambda () (remainder {x} {y}))) "
                f"      (%try (lambda () (modulo {x} {y}))) "
                f"      (bitwise-if 255 {bi} -1) (copy-bit 3 {bi} #t) "
                f"      (copy-bit-field {bi} 1 5 9) (rotate-bit-field {bi} 2 0 8) "
                f"      (reverse-bit-field {bi} 0 8) (first-set-bit {bi}))"
            )
        elif kind == 9:
            # Control flow: letrec + call/cc + dynamic-wind + fluids + catch/lazy-catch
            v0 = rng.randint(1, 5)
            expr = (
                f"(let ((fl (make-fluid)) (log '())) "
                f"  (fluid-set! fl 'init) "
                f"  (let ((r (call/cc (lambda (k) "
                f"             (with-fluid* fl {v0} (lambda () "
                f"               (dynamic-wind "
                f"                 (lambda () (set! log (cons (list 'in (fluid-ref fl)) log))) "
                f"                 (lambda () (if (> {v0} 2) (k (list 'esc (fluid-ref fl))) (list 'ok (fluid-ref fl)))) "
                f"                 (lambda () (set! log (cons (list 'out (fluid-ref fl)) log)))))))))) "
                f"    (list r (fluid-ref fl) (reverse log))))"
            )
        elif kind == 10:
            # SRFI-1 extended combinators: unfold, pair-fold, reduce, split-at, take/drop-right, span, break, zip/unzip, lset
            n = rng.randint(1, 6)
            xs = " ".join(str(rng.randint(-8, 8)) for _ in range(rng.randint(1, 7)))
            ys = " ".join(str(rng.randint(-8, 8)) for _ in range(rng.randint(1, 7)))
            k = rng.randint(0, 3)
            expr = (
                f"(let ((xs '({xs})) (ys '({ys}))) "
                f"  (let ((kk (min {k} (length xs)))) "
                f"    (list (unfold (lambda (x) (> x {n})) (lambda (x) (* x x)) (lambda (x) (+ x 1)) 1) "
                f"          (unfold-right (lambda (x) (> x {n})) (lambda (x) (* x 2)) (lambda (x) (+ x 1)) 1) "
                f"          (reduce + 0 xs) (reduce-right - 0 xs) "
                f"          (pair-fold (lambda (p acc) (+ (car p) acc)) 0 xs) "
                f"          (pair-fold-right (lambda (p acc) (cons (length p) acc)) '() xs) "
                f"          (call-with-values (lambda () (split-at xs kk)) list) "
                f"          (take-right xs kk) (drop-right xs kk) "
                f"          (call-with-values (lambda () (span positive? xs)) list) "
                f"          (call-with-values (lambda () (break negative? xs)) list) "
                f"          (take-while integer? xs) (drop-while positive? xs) "
                f"          (find-tail even? xs) "
                f"          (zip xs ys) (call-with-values (lambda () (unzip2 (zip xs ys))) list) "
                f"          (lset<= = xs ys) (lset= = xs xs) (lset-adjoin = xs 99) "
                f"          (call-with-values (lambda () (lset-diff+intersection = xs ys)) list) "
                f"          (concatenate (list xs ys)) (append-reverse xs ys))))"
            )
        elif kind == 11:
            # SRFI-13 extended + Regex
            s = "".join(rng.choices("abAB01 -_:,", k=rng.randint(0, 14)))
            t = "".join(rng.choices("abAB01", k=rng.randint(0, 4)))
            es = s.replace("\\", "\\\\").replace('"', '\\"')
            et = t.replace("\\", "\\\\").replace('"', '\\"')
            padn = rng.randint(0, 16)
            mode = rng.choice(["'infix", "'suffix", "'prefix"])
            expr = (
                f"(let ((s \"{es}\") (t \"{et}\")) "
                f"  (list (string-pad s {padn} #\\_) (string-pad-right s {padn} #\\.) "
                f"        (string-trim s) (string-trim-right s) "
                f"        (string-compare s t (lambda (i) (list 'lt i)) (lambda (i) (list 'eq i)) (lambda (i) (list 'gt i))) "
                f"        (string-compare-ci s t (lambda (i) i) (lambda (i) i) (lambda (i) i)) "
                f"        (string-prefix-length s t) (string-suffix-length s t) "
                f"        (string-skip s char-alphabetic?) (string-skip-right s char-numeric?) "
                f"        (string-contains-ci s t) (string-titlecase s) "
                f"        (string-join (string-tokenize s) \",\" {mode}) "
                f"        (string-split s #\\-) "
                f"        (regexp-substitute/global #f \"[0-9]+\" s 'pre \"#\" 'post) "
                f"        (let ((m (string-match \"([a-zA-Z]+)([0-9]*)\" s))) "
                f"          (if m (list (match:substring m 0) (match:start m 0) (match:end m 0)) #f))))"
            )
        elif kind == 12:
            # Numeric tower: rationalize, numerator/denominator, rounding half-integers, expt, radix roundtrips
            x = rng.choice(["0", "1", "-1", "1/2", "-1/2", "3/2", "-3/2", "5/2", "-5/2", "7/3", "-7/3",
                            "0.5", "-0.5", "1.5", "-1.5", "2.5", "-2.5", "0.0", "-0.0",
                            "100000000000000000000", "-100000000000000000000"])
            eps = rng.choice(["1/10", "1/3", "0.25", "1"])
            rad = rng.choice([2, 8, 10, 16])
            p = rng.choice([-2, -1, 0, 1, 2, 3])
            expr = (
                f"(let ((x {x})) "
                f"  (list (floor x) (ceiling x) (truncate x) (round x) "
                f"        (%try (lambda () (numerator x))) (%try (lambda () (denominator x))) "
                f"        (%try (lambda () (rationalize x {eps}))) "
                f"        (%try (lambda () (integer-expt x {p}))) "
                f"        (%try (lambda () (expt x {p}))) "
                f"        (%try (lambda () (string->number (number->string x {rad}) {rad}))) "
                f"        (max x 0.0) (min x 0.0) (max x 1/2) (min x -1/2)))"
            )
        elif kind == 13:
            # Uniform vectors, bitvectors, shared/enclosed/transposed arrays
            u8s = " ".join(str(rng.randint(0, 255)) for _ in range(rng.randint(2, 6)))
            s16s = " ".join(str(rng.randint(-30000, 30000)) for _ in range(rng.randint(2, 5)))
            bvs = " ".join(rng.choice(["#t", "#f"]) for _ in range(rng.randint(3, 8)))
            expr = (
                f"(let* ((u8 (u8vector {u8s})) "
                f"       (s16 (s16vector {s16s})) "
                f"       (bv (bitvector {bvs})) "
                f"       (arr (list->array 2 '((1 2 3) (4 5 6)))) "
                f"       (sh (make-shared-array arr (lambda (i j) (list j i)) 3 2)) "
                f"       (enc (enclose-array arr 0))) "
                f"  (let ((bv2 (list->bitvector (bitvector->list bv)))) "
                f"    (bit-invert! bv2) "
                f"    (list (u8vector->list u8) (s16vector->list s16) "
                f"          (bitvector->list bv) (bitvector->list bv2) "
                f"          (bit-count #t bv) (bit-position #t bv 0) "
                f"          (array->list sh) (array-dimensions sh) "
                f"          (array-in-bounds? sh 2 1) (array-in-bounds? sh 2 2) "
                f"          (map array->list (array->list enc)))))"
            )
        elif kind == 14:
            # Hash tables (hashq/hashv/hash), sort/stable-sort/merge, alists
            xs = [rng.randint(-5, 5) for _ in range(rng.randint(2, 7))]
            ys = [rng.randint(-5, 5) for _ in range(rng.randint(2, 6))]
            xsl = " ".join(str(v) for v in xs)
            ysl = " ".join(str(v) for v in ys)
            expr = (
                f"(let ((ht (make-hash-table 7)) (xs '({xsl})) (ys '({ysl})) (al '((a . 1) (b . 2) (c . 3)))) "
                f"  (for-each (lambda (x) (hash-set! ht (list 'k x) (* x x))) xs) "
                f"  (hash-remove! ht (list 'k (car xs))) "
                f"  (list (sort (hash-map->list (lambda (k v) (+ (cadr k) v)) ht) <) "
                f"        (hash-fold (lambda (k v acc) (+ v acc)) 0 ht) "
                f"        (stable-sort (map (lambda (x) (cons (modulo x 3) x)) xs) (lambda (a b) (< (car a) (car b)))) "
                f"        (merge (sort xs <) (sort ys <) <) "
                f"        (sorted? (sort xs <) <) "
                f"        (assoc-ref (assoc-set! (assoc-remove! al 'b) 'd 9) 'd) "
                f"        (assq 'a al) (assv 'c al) (acons 'z 0 al)))"
            )
        elif kind == 15:
            # Ports, read/write/display, read-line modes, simple-format + (ice-9 format)
            n = rng.randint(-99, 99)
            w = rng.randint(2, 8)
            line_txt = "alpha\\nbeta\\ngamma"
            expr = (
                f"(let ((n {n})) "
                f"  (list (simple-format #f \"~A|~S|~~\" 'sym \"hi\") "
                f"        (ice9-format #f \"~{w}d|~x|~o|~b|~:[no~;yes~]|~r\" n (abs n) (abs n) (abs n) (> n 0) (modulo (abs n) 25)) "
                f"        (ice9-format #f \"~{{~a~^,~}}\" '(1 2 3)) "
                f"        (call-with-input-string \"{line_txt}\" "
                f"          (lambda (p) (list (read-line p 'trim) (read-line p 'concat) (read-line p 'split)))) "
                f"        (call-with-input-string \"(1 #(2 3) \\\"ab\\\" #\\\\x)\" read)))"
            )
        elif kind == 16:
            # (ice-9 optargs) define*/lambda*, syntax-rules, values/receive
            a = rng.randint(-10, 10)
            b = rng.randint(-10, 10)
            c = rng.randint(-10, 10)
            expr = (
                f"(let () "
                f"  (define* (optf x #:optional (y 10) #:key (k 100) (m 200) #:allow-other-keys) "
                f"    (list x y k m)) "
                f"  (define-syntax my-swap-pair "
                f"    (syntax-rules () ((_ u v) (cons v u)))) "
                f"  (list (optf {a}) (optf {a} {b}) (optf {a} {b} #:k {c} #:extra 999) "
                f"        (my-swap-pair {a} {b}) "
                f"        (receive (p q r) (values {a} {b} {c}) (list (+ p q) (* q r)))))"
            )
        elif kind == 17:
            # Shared/read-only substrings, chars, symbols/keywords, equal?
            s = "".join(rng.choices("aAbBcC0123 ", k=rng.randint(4, 12)))
            lo = rng.randint(0, len(s) // 2)
            hi = rng.randint(lo, len(s))
            expr = (
                f"(let* ((s (string-copy \"{s}\")) "
                f"       (sh (substring/shared s {lo} {hi})) "
                f"       (ro (substring/read-only s {lo} {hi})) "
                f"       (cp (substring s {lo} {hi}))) "
                f"  (list (equal? sh cp) (equal? ro cp) (string=? sh ro) "
                f"        (string-ci=? (string-upcase cp) (string-downcase cp)) "
                f"        (string-ci<? \"abc\" \"ABD\") "
                f"        (keyword->symbol (symbol->keyword 'foo-bar)) "
                f"        (char-ci=? #\\a #\\A) (char-alphabetic? #\\Z) "
                f"        (char-numeric? #\\7) (char-whitespace? #\\space) "
                f"        (%try (lambda () (if (> (string-length ro) 0) (string-set! ro 0 #\\!) 'empty)))))"
            )
        elif kind == 18:
            # Structs / Records (make-record-type) + GOOPS
            xv = rng.randint(-20, 20)
            yv = rng.randint(-20, 20)
            expr = (
                f"(let* ((rt (make-record-type 'pt '(x y))) "
                f"       (mk (record-constructor rt '(x y))) "
                f"       (px (record-accessor rt 'x)) "
                f"       (sy (record-modifier rt 'y)) "
                f"       (p (mk {xv} {yv})) "
                f"       (o1 (make <od-a> #:x {xv})) "
                f"       (o2 (make <od-b> #:x {xv} #:y {yv}))) "
                f"  (sy p (+ {yv} 1)) "
                f"  (list (record? p) ((record-predicate rt) p) (px p) ((record-accessor rt 'y) p) "
                f"        (od-sum o1) (od-sum o2) (is-a? o2 <od-a>) (is-a? o1 <od-b>)))"
            )
        else:
            # call/cc inside map, dynamic-state snapshot/restore, eval
            n = rng.randint(2, 6)
            expr = (
                f"(let ((f (make-fluid)) (ds #f) (out '())) "
                f"  (fluid-set! f 10) "
                f"  (set! ds (make-dynamic-state)) "
                f"  (fluid-set! f 99) "
                f"  (let ((in-ds (with-dynamic-state ds (lambda () (fluid-ref f)))) "
                f"        (ev (eval '(+ 1 2 {n}) (interaction-environment))) "
                f"        (cc (call/cc (lambda (k) "
                f"                       (map (lambda (x) (if (= x {n}) (k (list 'hit x)) (* x x))) '(1 2 3 4 5 6)))))) "
                f"    (list in-ds (fluid-ref f) ev cc)))"
            )
        cases.append((f"rand-{seed}-{i}", expr))
    return cases


def run_scheme(binary: str, extra_args: List[str], code: str, env: Dict[str, str], timeout: float) -> Tuple[int, str, str]:
    with tempfile.NamedTemporaryFile("w", suffix=".scm", delete=False) as tf:
        tf.write(code)
        tmp_path = tf.name
    try:
        p = subprocess.run(
            [binary, *extra_args, "-q", "-s", tmp_path],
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


def is_gnu_guile_18(path: str) -> bool:
    if not path or not os.path.exists(path):
        return False
    try:
        r = subprocess.run([path, "--version"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=3)
        out = r.stdout + "\n" + r.stderr
        return r.returncode == 0 and ("Guile 1.8" in out) and ("guile_cpp" not in out)
    except Exception:
        return False


def find_default_gnu_oracle() -> str:
    for cand in ("/opt/homebrew/bin/guile", shutil.which("guile1.8"), shutil.which("guile")):
        if cand and is_gnu_guile_18(cand):
            return cand
    return ""


def main() -> None:
    ap = argparse.ArgumentParser(description="GNU Guile 1.8.8 semantic differential oracle")
    ap.add_argument("--binary", default=str(ROOT_DIR / "build" / "guile"))
    ap.add_argument("--gnu-oracle", default=find_default_gnu_oracle())
    ap.add_argument("--seed", type=int, default=42)
    ap.add_argument("--random-cases", type=int, default=150)
    ap.add_argument("--timeout", type=float, default=30.0)
    ap.add_argument("--gc-verify", action="store_true")
    ap.add_argument("--gc-zeal", action="store_true")
    args = ap.parse_args()

    if not args.gnu_oracle or not is_gnu_guile_18(args.gnu_oracle):
        print(f"[SKIP] GNU Guile 1.8.8 oracle not found (got {args.gnu_oracle!r})")
        sys.exit(0)

    cases = build_combinatorial_number_cases() + build_curated_suite() + build_random_cases(args.seed, args.random_cases)
    lines = [HARNESS_HEADER]
    for tag, body in cases:
        lines.append(f'(%check \'{tag} (lambda () {body}))')
    program = "\n".join(lines) + "\n"

    gnu_env = os.environ.copy()
    ltdl = detect_ltdl_path(args.gnu_oracle)
    if ltdl:
        gnu_env["LTDL_LIBRARY_PATH"] = ltdl

    cpp_env = os.environ.copy()
    if args.gc_verify:
        cpp_env["GUILE_GC_VERIFY"] = "1"
    if args.gc_zeal:
        cpp_env["GUILE_GC_ZEAL"] = "1"

    runs: Dict[str, Tuple[int, str, str]] = {
        "gnu18": run_scheme(args.gnu_oracle, [], program, gnu_env, args.timeout),
        "vm": run_scheme(args.binary, ["--engine=vm"], program, cpp_env, args.timeout),
        "jit": run_scheme(args.binary, ["--engine=jit"], program, {**cpp_env, "GUILE_JIT_THRESHOLD": "0"}, args.timeout),
    }

    gnu_rc, gnu_out, gnu_err = runs["gnu18"]
    if gnu_rc != 0:
        print(f"ERROR: GNU Guile 1.8.8 oracle failed (rc={gnu_rc}): {gnu_err}")
        sys.exit(2)

    gnu_lines = gnu_out.strip().splitlines()
    divergences = 0
    for eng in ("vm", "jit"):
        rc, out, err = runs[eng]
        if rc != 0:
            divergences += 1
            print(f"[FAIL] {eng} exited rc={rc}: {err.strip()[:300]}")
            continue
        eng_lines = out.strip().splitlines()
        if len(eng_lines) != len(gnu_lines):
            divergences += 1
            print(f"[FAIL] {eng} produced {len(eng_lines)} lines vs gnu18 {len(gnu_lines)} lines")
            continue
        for idx, (gl, el) in enumerate(zip(gnu_lines, eng_lines)):
            if gl != el:
                divergences += 1
                if divergences <= 30:
                    print(f"[DIVERGENCE] engine={eng} case#{idx} ({cases[idx][0]}):")
                    print(f"  gnu18: {gl[:300]}")
                    print(f"  {eng:5s}: {el[:300]}")

    print(f"Oracle diff summary: {len(cases)} cases x 2 engines (VM/JIT) vs GNU Guile 1.8.8 -> {divergences} divergences.")
    sys.exit(1 if divergences else 0)


if __name__ == "__main__":
    main()
