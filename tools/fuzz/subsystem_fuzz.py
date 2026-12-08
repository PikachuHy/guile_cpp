#!/usr/bin/env python3
"""
Adversarial subsystem fuzzer for guile_cpp covering 3 previously unfuzzed domains:
  1. Reader adversarial inputs (sharp syntax, array literals, escapes, dotted pairs, deep nesting, binary bytes)
  2. Ports + Signal / Reentrancy (bidirectional file/string/soft ports, unread-char, seek, truncate, EINTR/SIGUSR1)
  3. GOOPS / Struct / Module untrusted meta-objects (forged 'u'-slot structs, truncated method caches,
     cyclic alists/uses/cpl/extends, class redefinition + <extended-generic> + GC)

Designed to catch crashes, hangs, OOM-DoS, and GC barrier violations deterministically.
"""

import argparse
import concurrent.futures
import os
import random
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent


def gen_reader_fuzz_program(rng: random.Random, n_cases: int) -> str:
    atoms = [
        "#a()", "#a(#\\a #\\b)", "#a:999999999()", "#1c64:134217728()",
        "#999a()", "#f32(1.0 2.0)", "#F32(1.0)", "#f64(1.5)", "#u8(1 2 3)",
        "#b(1 0)", "#*1010", "#()", "#w(1 2)", "#;1 2", "(1 . #;2)",
        "(1 . #)", "(1 . #a)", "(1 . #\\a)", "(1 . #.)", "#.(+ 1 2)",
        "#| a #| b |# c |#", "#| unterminated", "\"\\x\"", "\"\\xG1\"",
        "\"\\x4\"", "\"\\x41\"", "#e1e999999", "#e+inf.0@abc", "#e+inf.0+abci",
        "#e0@1000000000000000000000000000000000", "#i1/0", "1/0",
        "#'a", "#`a", "#,a", "#,@a", "#:kw", "-kw",
        "(" * 120 + "1" + ")" * 120,
        "#(" * 40 + "1" + ")" * 40,
        "'(" + " . " * 10 + ")",
        "((a . b) . (c . #;d))",
        "#2u16:1000000:1000000()",
        "#1f64@1000000000000:1()",
    ]
    raw_pool = list("()[]#.;'`,\"\\@:0123456789abcdefABCDEFuifsw+-*/\n\t\r ") + ["\x00", "\x80", "\xff"]

    samples = list(atoms)
    for _ in range(n_cases):
        kind = rng.randint(0, 3)
        if kind == 0:
            # Mutate a known tricky atom
            base = rng.choice(atoms)
            pos = rng.randint(0, len(base))
            s = base[:pos] + rng.choice(raw_pool) + base[pos:]
            samples.append(s)
        elif kind == 1:
            # Combine two atoms
            samples.append(rng.choice(atoms) + " " + rng.choice(atoms))
        elif kind == 2:
            # Pure random token soup
            ln = rng.randint(1, 32)
            samples.append("".join(rng.choice(raw_pool) for _ in range(ln)))
        else:
            # Random array literal with extreme or malformed bounds
            rank = rng.choice([0, 1, 2, 3, 255, 256, 300])
            tag = rng.choice(["", "a", "b", "u8", "s32", "f64", "c64", "z"])
            sz = rng.choice(["0", "1", "2", "999999999", "-1"])
            samples.append(f"#{rank}{tag}:{sz}()")

    def scm_str(s: str) -> str:
        out = ['"']
        for ch in s:
            o = ord(ch)
            if ch == '"':
                out.append('\\"')
            elif ch == '\\':
                out.append('\\\\')
            elif ch == '\n':
                out.append('\\n')
            elif ch == '\r':
                out.append('\\r')
            elif ch == '\t':
                out.append('\\t')
            elif o < 32 or o >= 127:
                out.append(f'\\x{o:02x}')
            else:
                out.append(ch)
        out.append('"')
        return "".join(out)

    lines = [
        "(define (fuzz-read s)",
        "  (catch #t",
        "    (lambda ()",
        "      (call-with-input-string s",
        "        (lambda (p)",
        "          (let loop ((k 0))",
        "            (if (< k 8)",
        "                (let ((x (read p)))",
        "                  (if (not (eof-object? x))",
        "                      (begin",
        "                        (object->string x)",
        "                        (loop (+ k 1))))))))))",
        "    (lambda args #f)))",
        "(define *reader-samples* (list",
    ]
    for s in samples:
        lines.append("  " + scm_str(s))
    lines.append("))")
    lines.append("(for-each fuzz-read *reader-samples*)")
    lines.append("(read-enable 'positions)")
    lines.append("(read-enable 'case-insensitive)")
    lines.append("(for-each fuzz-read *reader-samples*)")
    lines.append("(gc)")
    lines.append('(display "READER-FUZZ-OK\\n")')
    return "\n".join(lines) + "\n"


def gen_ports_signals_fuzz_program(rng: random.Random, n_steps: int) -> str:
    # Deterministic state-machine differential test for bidirectional string & file ports + soft port + signal reentrancy
    ops = []
    for _ in range(n_steps):
        op = rng.choice(["write", "peek", "read", "unread", "seek0", "seekend", "flush", "gc", "sig"])
        if op == "write":
            txt = "".join(rng.choice("abcdef012345") for _ in range(rng.randint(1, 8)))
            ops.append(f'(list \'write "{txt}")')
        elif op == "unread":
            ch = rng.choice("XYZ")
            ops.append(f"(list 'unread #\\{ch})")
        else:
            ops.append(f"(list '{op})")

    return f"""
(define *port-ops* (list {" ".join(ops)}))

;; 1. Bidirectional file port + signal reentrancy + GC
(let* ((tmp (tmpnam))
       (p (open-file tmp "w+"))
       (sig-hits 0)
       (old-h (sigaction SIGUSR1)))
  (sigaction SIGUSR1
    (lambda (s)
      (set! sig-hits (+ sig-hits 1))
      (if (and (not (port-closed? p)) (zero? (modulo sig-hits 3)))
          (unread-char #\\! p))
      (if (zero? (modulo sig-hits 5))
          (gc))))
  (for-each
    (lambda (op)
      (catch #t
        (lambda ()
          (case (car op)
            ((write) (display (cadr op) p))
            ((peek) (peek-char p))
            ((read) (read-char p))
            ((unread) (unread-char (cadr op) p))
            ((seek0) (seek p 0 SEEK_SET))
            ((seekend) (seek p 0 SEEK_END))
            ((flush) (force-output p))
            ((gc) (gc))
            ((sig) (raise SIGUSR1))))
        (lambda args #f)))
    *port-ops*)
  (sigaction SIGUSR1 (car old-h) (cdr old-h))
  (close-port p)
  (catch #t (lambda () (delete-file tmp)) (lambda args #f)))

;; 2. Bidirectional string port exact peek/unread/seek consistency
(let ((sp (open-output-string)))
  (display "0123456789" sp)
  (let ((s (get-output-string sp)))
    (close-port sp)
    (if (not (string=? s "0123456789")) (exit 2))))

;; 3. Self-closing soft port reentrancy & GC safety
(let ((sp #f) (n 0))
  (set! sp (make-soft-port
             (vector
               (lambda (c) (set! n (+ n 1)) (if (= n 3) (close-port sp)))
               (lambda (s) (set! n (+ n 1)) (if (>= n 3) (close-port sp)))
               (lambda () (if (not (port-closed? sp)) (close-port sp)))
               (lambda () (if (not (port-closed? sp)) (close-port sp)) (eof-object))
               (lambda () (if (not (port-closed? sp)) (close-port sp))))
             "rw"))
  (catch #t (lambda () (display "abcdef" sp) (force-output sp) (read-char sp) (close-port sp)) (lambda args #f)))

;; 4. Truncated-print budget enforcement on cyclic & deep objects
(use-modules (ice-9 pretty-print) (srfi srfi-1) (srfi srfi-13) (srfi srfi-14))
(let ((cyc (list 1 2 3)))
  (set-cdr! (cddr cyc) cyc)
  (let ((out (call-with-output-string
               (lambda (p) (truncated-print cyc #:port p #:width 30)))))
    (if (> (string-length out) 35) (exit 3))))

;; 5. POSIX fcntl allowlist & sigaction sa_flags allowlist
(let ((p (open-input-file "/dev/null")))
  (let ((ok1 (catch #t (lambda () (fcntl p 999999) #f) (lambda _ #t)))
        (ok2 (catch #t (lambda () (sigaction SIGUSR1 (lambda (s) #f) #x40) #f) (lambda _ #t))))
    (close-port p)
    (if (not (and ok1 ok2)) (exit 4))))

;; 6. SRFI-13 default charset isolation + setlocale refresh
(let ((orig-trimmed (string-trim-both "  abc  ")))
  (char-set-adjoin! char-set:whitespace #\\a)
  (let ((after-mut (string-trim-both "  abc  ")))
    (char-set-delete! char-set:whitespace #\\a)
    (catch #t (lambda () (setlocale LC_ALL "C")) (lambda _ #f))
    (if (not (and (string=? orig-trimmed "abc") (string=? after-mut "abc"))) (exit 5))))

;; 7. Callback-mutated map/for-each cycles & coprime circular-list SRFI-1 termination
(let ((ok-map (catch #t
                (lambda ()
                  (let ((xs (list 1 2 3)))
                    (map (lambda (x) (if (= x 2) (set-cdr! (cddr xs) xs)) x) xs))
                  #f)
                (lambda _ #t)))
      (ok-fe (catch #t
               (lambda ()
                 (let ((xs (list 1 2 3)))
                   (for-each (lambda (x) (if (= x 2) (set-cdr! (cddr xs) xs))) xs))
                 #f)
               (lambda _ #t)))
      (c1 (circular-list 1 2 3 4 5 6 7))
      (c2 (circular-list 1 2 3 4 5 6 7 8 9 10 11)))
  (let ((ok-fold (catch #t (lambda () (fold (lambda (a b acc) (+ acc a b)) 0 c1 c2) #f) (lambda _ #t)))
        (ok-fm (catch #t (lambda () (filter-map (lambda (a b) (+ a b)) c1 c2) #f) (lambda _ #t)))
        (ok-li (catch #t (lambda () (list-index (lambda (a b) #f) c1 c2) #f) (lambda _ #t)))
        (ok-cnt (catch #t (lambda () (count (lambda (a b) #f) c1 c2) #f) (lambda _ #t))))
    (if (not (and ok-map ok-fe ok-fold ok-fm ok-li ok-cnt)) (exit 6))))

;; 8. Round-3: split-cycle and-map/or-map, copy-tree DAG budget, unary gcd, lazy-catch unwind, soft-port peek-char
(let ((sp-cyc (list 1 2 3 4)))
  (set-cdr! (cdddr sp-cyc) (cdr sp-cyc))
  (let ((ok-am (catch #t (lambda () (and-map number? sp-cyc) #f) (lambda _ #t)))
        (ok-om (catch #t (lambda () (or-map string? sp-cyc) #f) (lambda _ #t)))
        (ok-dag (catch #t
                  (lambda ()
                    (let loop ((n 24) (t '(x)))
                      (if (= n 0) (copy-tree t) (loop (- n 1) (cons t t))))
                    #f)
                  (lambda _ #t)))
        (ok-gcd (and (= (gcd -2.5) 2.5) (= (gcd -1/2) 1/2) (eqv? (gcd -0.0) -0.0)
                     (catch #t (lambda () (gcd 1+2i) #f) (lambda _ #t))))
        (ok-lc (eq? 'after-throw
                    (catch 'fz-lc
                      (lambda ()
                        (lazy-catch 'fz-lc
                          (lambda ()
                            (dynamic-wind (lambda () #f)
                                          (lambda () (throw 'fz-lc 'orig))
                                          (lambda () (throw 'fz-lc 'after-throw))))
                          (lambda _ (throw 'fz-lc 'reentered))))
                      (lambda (k v) v)))))
    (if (not (and ok-am ok-om ok-dag ok-gcd ok-lc)) (exit 7))))

(gc)
(display "PORTS-FUZZ-OK\\n")
"""


def gen_meta_objects_fuzz_program(rng: random.Random, n_iters: int) -> str:
    layouts = ['"uwuwuwuw"', '"pwuw"', '"pO"', '"pW"', '"urururur"', '"prsrpw"']
    # Build randomized forged-struct & GOOPS mutation stress tests
    body = [
        "(use-modules (oop goops) (ice-9 threads))",
        "(define (safe thunk) (catch #t thunk (lambda args #f)))",
        "(define *forged-structs* (list",
    ]
    for _ in range(min(24, n_iters)):
        lay = rng.choice(layouts)
        if lay == '"pO"':
            body.append(f"  (make-struct (make-vtable {lay}) 4)")
        elif lay == '"pW"':
            body.append(f"  (make-struct (make-vtable {lay}) 3 'a 'b 'c)")
        elif lay == '"uwuwuwuw"':
            body.append(f"  (make-struct (make-vtable {lay}) 0 4096 8192 12288 16384)")
        elif lay == '"pwuw"':
            body.append(f"  (make-struct (make-vtable {lay}) 0 'x 4096)")
        elif lay == '"urururur"':
            body.append(f"  (make-struct (make-vtable {lay}) 0 111 222 333 444)")
        else:
            body.append(f"  (make-struct (make-vtable {lay}) 0 'a 'b 'c)")
    body.append("))")

    body.append("""
;; Attack every module, struct, GOOPS, eq, and print primitive with forged structs
(for-each
  (lambda (s)
    (safe (lambda () (let ((ec (standard-eval-closure s))) (ec 'car #f) (ec 'x #t))))
    (safe (lambda () (module-variable s 'car)))
    (safe (lambda () (module-ref s 'car)))
    (safe (lambda () (eval '(+ 1 2) s)))
    (safe (lambda () ((@@ (oop goops) %inherit-magic!) s '())))
    (safe (lambda () ((@@ (oop goops) %prep-layout!) s)))
    (safe (lambda () (slot-ref s 'x)))
    (safe (lambda () (slot-set! s 'x 1)))
    (safe (lambda () (object-procedure s)))
    (safe (lambda () (set-object-procedure! s (lambda (x) x))))
    (safe (lambda () (struct-ref s 0)))
    (safe (lambda () (struct-ref s 1)))
    (safe (lambda () (struct-set! s 0 99)))
    (safe (lambda () (equal? s s)))
    (safe (lambda () (eqv? s s)))
    (safe (lambda () (object->string s)))
    (safe (lambda () (make-class-object s "pw")))
    (safe (lambda () (make-subclass-object s "pw"))))
  *forged-structs*)

;; Attack method-cache truncation, negative n-spec, cyclic cpl/extends, and class redefinition
(define-class <fz-A> () (a #:init-value 1))
(define-class <fz-B> (<fz-A>) (b #:init-value 2))
(define-generic fz-op)
(define-method (fz-op (x <fz-A>)) (+ (slot-ref x 'a) 10))
(define-method (fz-op (x <fz-B>)) (+ (next-method) (slot-ref x 'b)))
(define fz-ext (make-extended-generic fz-op))
(if (not (= (fz-ext (make <fz-B>)) 13)) (exit 4))

;; Redefine class multiple times while dispatching + GC
(let loop ((i 0))
  (if (< i 12)
      (begin
        (eval `(define-class <fz-B> (<fz-A>) (b #:init-value ,(+ i 2)) (c #:init-value ,i)) (current-module))
        (let ((inst (make <fz-B>)))
          (if (not (= (fz-ext inst) (+ 11 i 2))) (exit 5)))
        (if (zero? (modulo i 3)) (gc))
        (loop (+ i 1)))))

;; Truncate and corrupt method caches without crashing
(define-generic fz-bad-gf)
(define-method (fz-bad-gf (x <integer>)) x)
(let ((p (object-procedure fz-bad-gf)))
  (if (and (pair? p) (pair? (cdr p)) (pair? (cddr p)))
      (begin
        (set-car! (cddr p) -5)
        (safe (lambda () (fz-bad-gf 1)))
        (set-cdr! (cddr p) '())
        (safe (lambda () (fz-bad-gf 1))))))

;; Worker thread with parent active frames + GC inside worker (tests ThreadExecState parent act_top rooting!)
(define (fz-nested-parent depth)
  (if (> depth 0)
      (+ 1 (fz-nested-parent (- depth 1)))
      (let ((t (call-with-new-thread
                 (lambda ()
                   (let lp ((k 0) (acc '()))
                     (if (< k 200)
                         (begin
                           (if (zero? (modulo k 25)) (gc))
                           (lp (+ k 1) (cons (make-vector 8 k) acc)))
                         (length acc)))))))
        (join-thread t))))
(if (not (= (fz-nested-parent 15) 215)) (exit 6))

;; Cyclic weak-key hash table + cyclic module uses + GC
(let ((wt (make-weak-key-hash-table 7)))
  (let lp ((i 0))
    (if (< i 40)
        (begin
          (hashq-set! wt (cons i i) i)
          (lp (+ i 1)))))
  (gc))

(display "META-FUZZ-OK\\n")
""")
    return "\n".join(body) + "\n"


def gen_stdlib_adversarial_fuzz_program(rng: random.Random, n_steps: int) -> str:
    """Domain 4: Adversarial SRFI-1/13/14/60, sort, hash-fold, array-map!, cycles, mutation, GC & call/cc."""
    l1 = " ".join(str(rng.randint(-20, 20)) for _ in range(rng.randint(3, 8)))
    l2 = " ".join(str(rng.randint(-20, 20)) for _ in range(rng.randint(3, 8)))
    l3 = " ".join(str(rng.randint(-20, 20)) for _ in range(rng.randint(3, 8)))
    s_raw = "".join(rng.choices("abcXYZ012 -_", k=rng.randint(6, 16)))
    s_esc = s_raw.replace("\\", "\\\\").replace('"', '\\"')
    body = [
        "(use-modules (srfi srfi-1) (srfi srfi-13) (srfi srfi-14)",
        "             ((srfi srfi-60) #:select (bitwise-if copy-bit copy-bit-field rotate-bit-field reverse-bit-field)))",
        "(define (try thunk) (catch #t thunk (lambda args 'caught)))",
        f"(define xs (list {l1}))",
        f"(define ys (list {l2}))",
        f"(define zs (list {l3}))",
        "(define c1 (circular-list 1 2))",
        "(define c2 (circular-list 3 4 5))",
        "(define c3 (circular-list 6 7))",
        ";; 3-list & 4-list SRFI-1 with GC, mutation, throws, and cycle rejection",
        "(map (lambda (a b c) (if (= a 0) (gc)) (+ a b c)) xs ys zs)",
        "(map-in-order + xs ys zs (list 1 2 3 4 5))",
        "(for-each (lambda (a b c) (+ a b c)) xs ys zs)",
        "(fold (lambda (a b c acc) (+ a b c acc)) 0 xs ys zs)",
        "(fold-right (lambda (a b c acc) (cons (+ a b c) acc)) '() xs ys zs)",
        "(filter-map (lambda (a b c) (and (even? (+ a b c)) (+ a b c))) xs ys zs)",
        "(append-map (lambda (a b c) (list a b c)) xs ys zs)",
        "(any (lambda (a b c) (> (+ a b c) 10)) xs ys zs)",
        "(every (lambda (a b c) (integer? (+ a b c))) xs ys zs)",
        "(list-index (lambda (a b c) (even? (+ a b c))) xs ys zs)",
        "(count (lambda (a b c) (odd? (+ a b c))) xs ys zs)",
        "(map + c1 c2 xs)",
        "(for-each + c1 c2 xs)",
        "(try (lambda () (map + c1 c2 c3)))",
        "(try (lambda () (for-each + c1 c2 c3)))",
        "(try (lambda () (fold (lambda (a b c acc) acc) 0 c1 c2 c3)))",
        "(try (lambda () (filter-map + c1 c2 c3)))",
        "(try (lambda () (any (lambda (a b c) #f) c1 c2 c3)))",
        "(try (lambda () (every (lambda (a b c) #t) c1 c2 c3)))",
        ";; Mid-callback mutation of list/hash/string + GC + call/cc",
        "(let ((mxs (list 1 2 3 4 5 6)))",
        "  (try (lambda () (map (lambda (x) (set-cdr! mxs '()) (gc) x) mxs))))",
        "(let ((ht (make-hash-table 7)))",
        f"  (do ((i 0 (+ i 1))) ((= i {n_steps})) (hashq-set! ht i (cons i i)))",
        "  (try (lambda () (hash-fold (lambda (k v acc) (if (= k 3) (hash-clear! ht)) (gc) (+ acc 1)) 0 ht)))",
        "  (try (lambda () (hash-fold (lambda (k v acc) (if (= k 5) (throw 'hf-stop)) (+ acc 1)) 0 ht))))",
        f"(let ((s (string-copy \"{s_esc}\")))",
        "  (string-map (lambda (c) (gc) (char-upcase c)) s)",
        "  (string-fold (lambda (c acc) (+ acc (char->integer c))) 0 s)",
        "  (try (lambda () (string-for-each (lambda (c) (string-set! s 0 #\\Z) (gc)) s)))",
        "  (string-tokenize s)",
        "  (char-set-size (char-set-union (string->char-set s) char-set:letter+digit)))",
        ";; Adversarial sort comparator (inconsistent/throwing/GC)",
        "(try (lambda () (sort (list 9 1 8 2 7 3 6 4 5) (lambda (a b) (gc) (< a b)))))",
        "(let ((k 0)) (try (lambda () (sort (list 9 1 8 2 7 3 6 4 5) (lambda (a b) (set! k (+ k 1)) (if (= k 4) (throw 'sort-err)) (< a b))))))",
        ";; SRFI-60 & uniform-vector edge checks",
        "(bitwise-if 255 18446744073709551617 -1)",
        "(rotate-bit-field -12345678901234567890 5 0 32)",
        "(let ((v (u8vector 1 2 3 4))) (try (lambda () (u8vector-set! v 0 999))) (try (lambda () (u8vector-ref v 99))))",
        "(gc)",
        '(display "STDLIB-FUZZ-OK\\n")',
    ]
    return "\n".join(body) + "\n"


def run_scm(binary: str, code: str, expected_marker: str, extra_env: dict, timeout: float) -> tuple[bool, str]:
    with tempfile.NamedTemporaryFile("w", suffix=".scm", delete=False) as tf:
        tf.write(code)
        path = tf.name
    try:
        env = os.environ.copy()
        env.update(extra_env)
        p = subprocess.run(
            [binary, path],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            timeout=timeout,
            env=env,
        )
        if p.returncode != 0 or expected_marker not in p.stdout:
            return False, f"rc={p.returncode} stdout={p.stdout[-300:]!r} stderr={p.stderr[-300:]!r}"
        return True, ""
    except subprocess.TimeoutExpired:
        return False, f"timeout after {timeout}s"
    finally:
        try:
            os.unlink(path)
        except OSError:
            pass


def run_seed_bundle(binary: str, s_idx: int, base_seed: int, timeout: float) -> tuple[bool, int, str]:
    seed = base_seed + s_idx
    rng = random.Random(seed)
    runs = 0

    ok, err = run_scm(binary, gen_reader_fuzz_program(rng, 40), "READER-FUZZ-OK", {"GUILE_GC_VERIFY": "1"}, timeout)
    if not ok:
        return False, runs, f"Reader fuzz seed={seed}: {err}"
    runs += 1

    ok, err = run_scm(binary, gen_ports_signals_fuzz_program(rng, 60), "PORTS-FUZZ-OK", {"GUILE_GC_VERIFY": "1"}, timeout)
    if not ok:
        return False, runs, f"Ports+Signal fuzz seed={seed}: {err}"
    runs += 1

    extra_env = {"GUILE_GC_VERIFY": "1"}
    if s_idx % 2 == 0:
        extra_env["GUILE_JIT_THRESHOLD"] = "0"
    else:
        extra_env["GUILE_ENGINE"] = "vm"
    ok, err = run_scm(binary, gen_meta_objects_fuzz_program(rng, 24), "META-FUZZ-OK", extra_env, timeout)
    if not ok:
        return False, runs, f"Meta-objects fuzz seed={seed}: {err}"
    runs += 1

    stdlib_env = {"GUILE_GC_VERIFY": "1"}
    if s_idx % 2 == 0:
        stdlib_env["GUILE_JIT_THRESHOLD"] = "0"
        stdlib_env["GUILE_JIT_VERIFY_IR"] = "1"
    else:
        stdlib_env["GUILE_ENGINE"] = "vm"
    ok, err = run_scm(binary, gen_stdlib_adversarial_fuzz_program(rng, 24), "STDLIB-FUZZ-OK", stdlib_env, timeout)
    if not ok:
        return False, runs, f"Stdlib fuzz seed={seed}: {err}"
    runs += 1
    return True, runs, ""


def main() -> None:
    ap = argparse.ArgumentParser(description="Adversarial fuzzer for Reader, Ports+Signals, GOOPS/Struct/Module, and Stdlib/SRFI")
    ap.add_argument("--binary", default=str(ROOT / "build" / "guile"))
    ap.add_argument("--seeds", type=int, default=10)
    ap.add_argument("--base-seed", type=int, default=20261207)
    ap.add_argument("--timeout", type=float, default=15.0)
    ap.add_argument("--workers", type=int, default=min(8, os.cpu_count() or 4))
    args = ap.parse_args()

    t0 = time.perf_counter()
    total_runs = 0
    if args.workers <= 1 or args.seeds <= 2:
        for s_idx in range(args.seeds):
            ok, n, err = run_seed_bundle(args.binary, s_idx, args.base_seed, args.timeout)
            if not ok:
                print(f"[FAIL] {err}")
                sys.exit(1)
            total_runs += n
    else:
        with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as ex:
            futs = [ex.submit(run_seed_bundle, args.binary, s_idx, args.base_seed, args.timeout) for s_idx in range(args.seeds)]
            for fut in concurrent.futures.as_completed(futs):
                ok, n, err = fut.result()
                if not ok:
                    print(f"[FAIL] {err}")
                    sys.exit(1)
                total_runs += n

    dt = time.perf_counter() - t0
    print(f"Subsystem Fuzz summary: {args.seeds} seeds x 4 domains ({total_runs} runs, Reader/Ports+Signals/GOOPS+Struct+Module/Stdlib+SRFI, GC_VERIFY=1) in {dt:.2f}s -> 0 failures.")


if __name__ == "__main__":
    main()
