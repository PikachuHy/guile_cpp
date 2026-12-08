;; Round-3 Comprehensive Hardening Regression:
;; Phase 1: OP_BRENT_STEP / OP_PTR_EQ / OP_FAST_CORE_GUARD, memoizing-macro JIT parity,
;;          struct-ref/hashq/string-hash GC-safe leaves
;; Phase 2: Multi-shot call/cc inside nested unwinding catch after-thunks, lazy-catch self-unwind,
;;          pure-Scheme primitive-load + with-throw-handler + call/cc, multi-guardian wave,
;;          hash-create-handle! / hashx-set! rehash safety
;; Phase 3: Brent and-map/or-map, SRFI-1 cyclic/mutated guards, copy-tree DAG budget,
;;          unary gcd real/-0.0 parity, array-contents len-1 stride 0, #{a}\#b}# printing
;; Phase 4: Soft-port peek-char line/col & self-close, restore-signals async delivery

(use-modules (srfi srfi-1))

(define (assert-ok name cond)
  (if (not cond)
      (error "hardening-round3 failed" name)))

(define (throws? thunk)
  (catch #t (lambda () (thunk) #f) (lambda _ #t)))

;; ============================================================================
;; 1. Phase 1: VM/JIT OP_BRENT_STEP, OP_PTR_EQ, OP_FAST_CORE_GUARD & memo-macro
;; ============================================================================

;; 1a. Inlined map over 120-element list (multiple Brent power-of-2 steps) + cyclic trap
(let ()
  (define (hot-map xs)
    (map (lambda (x) (+ x 1)) xs))
  (let ((xs (iota 120)))
    (do ((i 0 (+ i 1))) ((= i 35))
      (let ((r (hot-map xs)))
        (assert-ok 'brent-map-val (and (= (length r) 120) (= (car r) 1) (= (last r) 120))))))
  (let ((cyc (list 1 2 3 4)))
    (set-cdr! (cdddr cyc) (cdr cyc))
    (assert-ok 'brent-map-cycle (throws? (lambda () (hot-map cyc))))))

;; 1b. Rebinding + inside a function that ALSO has an inlined Brent loop must NOT mis-guard
(let ((orig-+ +))
  (define (hot-brent-rebind-add xs flag)
    (let ((ys (map (lambda (x) x) xs)))
      (if flag (+ (car ys) 10) (car ys))))
  (let ((xs '(1 2 3 4 5)))
    (do ((i 0 (+ i 1))) ((= i 35))
      (assert-ok 'brent-add-warm (= (hot-brent-rebind-add xs #t) 11)))
    (dynamic-wind
      (lambda () (set! + (lambda (a b) (- a b))))
      (lambda ()
        (assert-ok 'brent-add-rebound (= (hot-brent-rebind-add xs #t) -9)))
      (lambda () (set! + orig-+)))))

;; 1b2. OP_PTR_EQ must NOT mark core_checked=true (rebounding null? inside for-each must take effect in JIT!)
(let ((orig-null? null?))
  (define (hot-ptr-eq-null lst flag)
    (for-each (lambda (x) (if flag (set! null? (lambda (y) 'REBOUND)))) lst)
    (null? '()))
  (do ((i 0 (+ i 1))) ((= i 35))
    (assert-ok 'ptr-eq-null-warm (eq? (hot-ptr-eq-null '(1 2 3 4) #f) #t)))
  (dynamic-wind
    (lambda () #f)
    (lambda ()
      (assert-ok 'ptr-eq-null-rebound (eq? (hot-ptr-eq-null '(1 2 3 4) #t) 'REBOUND)))
    (lambda () (set! null? orig-null?))))

;; 1c. OP_FAST_CORE_GUARD: rebinding map/for-each/fold to a macro must NOT pre-evaluate args
(let ((orig-map map)
      (orig-fe for-each)
      (orig-fold fold)
      (side-effects 0))
  (define (bump) (set! side-effects (+ side-effects 1)) '(1 2 3))
  (define (call-hof-map) (map (lambda (x) x) (bump)))
  (define (call-hof-fe) (for-each (lambda (x) x) (bump)))
  (define (call-hof-fold) (fold (lambda (x a) (+ x a)) 0 (bump)))
  (do ((i 0 (+ i 1))) ((= i 35))
    (call-hof-map)
    (call-hof-fe)
    (call-hof-fold))
  (set! side-effects 0)
  (dynamic-wind
    (lambda ()
      (set! map (procedure->macro (lambda (expr env) ''mac-map)))
      (set! for-each (procedure->macro (lambda (expr env) ''mac-fe)))
      (set! fold (procedure->macro (lambda (expr env) ''mac-fold))))
    (lambda ()
      (assert-ok 'hof-map-macro (eq? (call-hof-map) 'mac-map))
      (assert-ok 'hof-fe-macro (eq? (call-hof-fe) 'mac-fe))
      (assert-ok 'hof-fold-macro (eq? (call-hof-fold) 'mac-fold))
      (assert-ok 'hof-macro-no-arg-eval (= side-effects 0)))
    (lambda ()
      (set! map orig-map)
      (set! for-each orig-fe)
      (set! fold orig-fold))))

;; 1d. Memoizing macro inside JIT-compiled function preserves memoized result across rebind
(let ()
  (define r3-memo-src 'first)
  (defmacro r3-memo-mac () (list 'quote r3-memo-src))
  (define (hot-memo-user n)
    (let loop ((i 0) (acc #f))
      (if (< i n) (loop (+ i 1) (r3-memo-mac)) acc)))
  (assert-ok 'memo-mac-first (eq? (hot-memo-user 40) 'first))
  (set! r3-memo-src 'second)
  (assert-ok 'memo-mac-cached (eq? (hot-memo-user 40) 'first)))

;; ============================================================================
;; 2. Phase 2: Nested Catch Unwind call/cc, lazy-catch, primitive-load, Guardians, HashTable
;; ============================================================================

;; 2a. Multi-shot call/cc inside 2 nested unwinding catch after-thunks + direct throw from after-thunk
(let ((saved-k #f)
      (reentered #f)
      (outer-hits 0)
      (inner-hits 0)
      (top-hits 0))
  (catch 'inner
    (lambda ()
      (catch 'outer
        (lambda ()
          (catch 'inner
            (lambda ()
              (dynamic-wind
                (lambda () #f)
                (lambda () (throw 'outer 'boom))
                (lambda ()
                  (call/cc (lambda (k) (if (not saved-k) (set! saved-k k))))
                  (if reentered (throw 'inner 'from-reentry)))))
            (lambda (k . args) (set! inner-hits (+ inner-hits 1)))))
        (lambda (k . args) (set! outer-hits (+ outer-hits 1))))
      ;; Re-entering saved-k after unwind completed: throwing 'inner inside after-thunk
      ;; must skip BOTH already-unwound inner & outer catches and reach the live enclosing catch!
      (if (not reentered)
          (begin
            (set! reentered #t)
            (saved-k #f))))
    (lambda (k . args) (set! top-hits (+ top-hits 1))))
  (assert-ok 'nested-unwind-callcc
             (and (= outer-hits 1) (= inner-hits 0) (= top-hits 1))))

;; Direct throw of intermediate catch key during outer catch unwind must not escape enclosing catch #t
(let ((r (catch #t
           (lambda ()
             (catch 'outer
               (lambda ()
                 (catch 'inner
                   (lambda ()
                     (dynamic-wind
                       (lambda () #f)
                       (lambda () (throw 'outer 'boom))
                       (lambda () (throw 'inner 'from-after))))
                   (lambda (k . args) 'inner-dead)))
               (lambda (k . args) 'outer-dead)))
           (lambda (k . args) (list 'top-caught k (car args))))))
  (assert-ok 'nested-unwind-direct-throw (equal? r '(top-caught inner from-after))))

;; 2b. lazy-catch self-unwind: throwing same key from inner dynamic-wind after-thunk
;;     must NOT re-enter the unwinding lazy-catch handler!
(let ((lazy-hits 0))
  (let ((res
          (catch 'lc-key
            (lambda ()
              (lazy-catch 'lc-key
                (lambda ()
                  (dynamic-wind
                    (lambda () #f)
                    (lambda () (throw 'lc-key 'orig))
                    (lambda () (throw 'lc-key 'from-after))))
                (lambda (k . args)
                  (set! lazy-hits (+ lazy-hits 1))
                  (throw 'lc-key 'from-lazy))))
            (lambda (k . args) (car args)))))
    ;; Inner throw inside after-thunk escapes the already-unwinding lazy-catch to outer catch!
    (assert-ok 'lazy-catch-self-unwind (and (<= lazy-hits 1) (eq? res 'from-after)))))

;; 2b2. lazy-catch inner escape: catching an inner throw from after-thunk back inside lazy-catch
;;      must clear DW_FLAG_UNWINDING so a subsequent throw to lazy-catch still fires!
(let ((hits 0))
  (catch 'lc-rec
    (lambda ()
      (lazy-catch 'lc-rec
        (lambda ()
          (catch 'lc-inner
            (lambda ()
              (dynamic-wind
                (lambda () #f)
                (lambda () (throw 'lc-rec))
                (lambda () (throw 'lc-inner))))
            (lambda _ 'recovered))
          (throw 'lc-rec))
        (lambda _ (set! hits (+ hits 1)))))
    (lambda _ 'outer))
  (assert-ok 'lazy-catch-inner-escape-recovery (= hits 1)))

;; 2c. Pure-Scheme primitive-load: with-throw-handler fires ONCE, %load-port restored on throw & call/cc
(define r3-load-escape #f)
(let ((tmp (tmpnam))
      (port-before (current-load-port))
      (wth-hits 0))
  (call-with-output-file tmp
    (lambda (p)
      (display "(dynamic-wind (lambda () #f) (lambda () (throw 'r3-load-err 7)) (lambda () #f))\n" p)))
  (let ((res
          (catch 'r3-load-err
            (lambda ()
              (with-throw-handler 'r3-load-err
                (lambda () (primitive-load tmp))
                (lambda (k . args) (set! wth-hits (+ wth-hits 1)))))
            (lambda (k . args) (car args)))))
    (assert-ok 'prim-load-wth-once (and (= wth-hits 1) (= res 7)))
    (assert-ok 'prim-load-port-restored (eq? (current-load-port) port-before)))
  ;; Also test call/cc escape out of primitive-load restores %load-port
  (call-with-output-file tmp
    (lambda (p)
      (display "(r3-load-escape 'escaped-ok)\n" p)))
  (let ((esc-res
          (call/cc (lambda (k)
                     (set! r3-load-escape k)
                     (primitive-load tmp)
                     'did-not-escape))))
    (assert-ok 'prim-load-callcc-escape (eq? esc-res 'escaped-ok))
    (assert-ok 'prim-load-port-restored-cc (eq? (current-load-port) port-before)))
  (delete-file tmp))

;; 2d. Multi-guardian same-wave collection (two guardians guarding the same objects)
(let ((g1 (make-guardian))
      (g2 (make-guardian)))
  (define (scrub n) (if (> n 0) (begin (+ n 1) (scrub (- n 1)))))
  (let ((make-and-guard (lambda ()
                          (do ((i 0 (+ i 1))) ((= i 32) #t)
                            (let ((obj (cons 'tag i)))
                              (g1 obj)
                              (g2 obj))))))
    (make-and-guard))
  (scrub 300)
  (gc)
  (let ((drain (lambda (g)
                 (let lp ((acc '()))
                   (let ((x (g)))
                     (if x (lp (cons x acc)) acc))))))
    (let ((s1 (drain g1))
          (s2 (drain g2)))
      (assert-ok 'multi-guardian-wave
                 (and (> (length s1) 0)
                      (= (length s1) (length s2))
                      (every (lambda (x) (and (pair? x) (eq? (car x) 'tag) (memq x s2))) s1))))))

;; 2e. hashx-set! / hashx-create-handle! safe across rehash triggered inside custom hash/assoc
(let ((ht (make-hash-table 3))
      (rehashed #f))
  (define (my-hash k sz)
    (if (and (not rehashed) (eq? k 'trigger))
        (begin
          (set! rehashed #t)
          (do ((i 0 (+ i 1))) ((= i 40))
            (hashq-set! ht (cons 'k i) i))))
    (hashq k sz))
  (hashx-set! my-hash assq ht 'trigger 999)
  (assert-ok 'hashx-rehash-set (= (hashx-ref my-hash assq ht 'trigger) 999))
  (let ((h (hashx-create-handle! my-hash assq ht 'trigger2 888)))
    (assert-ok 'hashx-rehash-handle (and (pair? h) (= (cdr h) 888)))))

;; ============================================================================
;; 3. Phase 3: Brent and-map/or-map, SRFI-1, copy-tree DAG, unary gcd, arrays, print
;; ============================================================================

;; 3a. Split-cycle & callback-mutated cycle in and-map / or-map
(let ((split (list 1 2 3 4)))
  (set-cdr! (cdddr split) (cdr split))
  (assert-ok 'and-map-split-cycle (throws? (lambda () (and-map number? split))))
  (assert-ok 'or-map-split-cycle (throws? (lambda () (or-map string? split)))))

(let ((xs (list 1 2 3)))
  (assert-ok 'and-map-mut-cycle
             (throws? (lambda ()
                        (and-map (lambda (x) (if (= x 2) (set-cdr! (cddr xs) xs)) #t) xs)))))

;; 3b. SRFI-1 C++ & Scheme cyclic/mutated guards
(let ((c1 (circular-list 1 2 3))
      (c2 (circular-list 1 2 3 4 5))
      (eq1 (circular-list 1 1 1))
      (eq2 (circular-list 1 1 1 1 1)))
  (assert-ok 'srfi1-zip-cyc (throws? (lambda () (zip c1 c2))))
  (assert-ok 'srfi1-list=-cyc (throws? (lambda () (list= = eq1 eq2))))
  (assert-ok 'srfi1-fold-right-cyc (throws? (lambda () (fold-right cons '() c1))))
  (assert-ok 'srfi1-pair-fold-cyc (throws? (lambda () (pair-fold cons '() c1))))
  (assert-ok 'srfi1-pair-for-each-cyc (throws? (lambda () (pair-for-each (lambda _ #f) c1))))
  (assert-ok 'srfi1-any-coprime-cyc (throws? (lambda () (any (lambda (a b) #f) c1 c2))))
  (assert-ok 'srfi1-every-coprime-cyc (throws? (lambda () (every (lambda (a b) #t) c1 c2))))
  (assert-ok 'srfi1-any-2-improper (throws? (lambda () (any (lambda (a b) #f) '(1 . 2) '(1 2)))))
  (assert-ok 'srfi1-every-2-improper (throws? (lambda () (every (lambda (a b) #t) '(1 . 2) '(1 2)))))
  (assert-ok 'srfi1-alist-delete-bad (throws? (lambda () (alist-delete 'a '(bad (a . 1)))))))

(let ((xs (list 1 2 3)))
  (assert-ok 'srfi1-lset-diff-mut
             (throws? (lambda ()
                        (lset-difference!
                          (lambda (a b) (if (= a 2) (set-cdr! (cddr xs) xs)) #f)
                          xs '(9))))))

(let ((xs (list 1 2 3)))
  (assert-ok 'srfi1-del-dup-mut
             (throws? (lambda ()
                        (delete-duplicates
                          xs
                          (lambda (a b) (if (= b 2) (set-cdr! (cddr xs) xs)) #f))))))

(let ((err-subr
        (catch 'wrong-number-of-args
          (lambda () (delete-duplicates '(1 2) equal? 'extra) #f)
          (lambda (k subr . rest) subr))))
  (assert-ok 'srfi1-del-dup-subr-name (equal? err-subr "delete-duplicates")))

;; 3c. copy-tree DAG explosion budget (2^24 logical nodes -> throws cleanly)
(let ((dag (let loop ((n 24) (t '(leaf)))
             (if (= n 0) t (loop (- n 1) (cons t t))))))
  (assert-ok 'copy-tree-dag-budget (throws? (lambda () (copy-tree dag)))))

;; 3d. Unary gcd GNU Guile 1.8.8 parity (arbitrary real, -0.0 sign, rejects non-real complex)
(assert-ok 'unary-gcd-frac (= (gcd -1/2) 1/2))
(assert-ok 'unary-gcd-float (= (gcd -2.5) 2.5))
(assert-ok 'unary-gcd-inf (= (gcd -inf.0) +inf.0))
(assert-ok 'unary-gcd-neg-zero (eqv? (gcd -0.0) -0.0))
(assert-ok 'unary-gcd-nan (let ((r (gcd +nan.0))) (and (real? r) (not (= r r)))))
(assert-ok 'unary-gcd-complex-err (throws? (lambda () (gcd 1+2i))))

;; 3e. array-contents with length-1 dimension stride 0 (matches GNU Guile 1.8.8)
(let ((s1 (make-shared-array '#(1 2 3) (lambda (i j) (list i)) 3 1))
      (s2 (make-shared-array '#(1 2 3) (lambda (i j) (list j)) 1 3))
      (s3 (make-shared-array '#(1 2 3) (lambda (i j) (list 0)) 2 2))
      (s4 (make-shared-array '#(1 2 3) (lambda (i j) (list i)) 2 2)))
  (assert-ok 'array-contents-len1 (equal? (array-contents s1) '#(1 2 3)))
  (assert-ok 'array-contents-len1-outer (equal? (array-contents s2) '#(1 2 3)))
  (assert-ok 'array-contents-const (equal? (array-contents s3) '#(1 1 1 1)))
  (assert-ok 'array-contents-noncontig (eq? (array-contents s4) #f)))

;; 3f. Extended symbol containing }# escapes # as \# (matches GNU Guile 1.8.8 verbatim)
(let* ((sym (string->symbol "a}#b"))
       (printed (call-with-output-string (lambda (p) (write sym p)))))
  (assert-ok 'ext-sym-escape (string=? printed "#{a}\\#b}#")))

;; ============================================================================
;; 4. Phase 4: Soft-port peek-char line/col & self-close, restore-signals asyncs
;; ============================================================================

;; 4a. Soft-port peek-char callback mutating port line/column must NOT be clobbered
(let ((sp #f))
  (set! sp (make-soft-port
             (vector
               (lambda (c) #f)
               (lambda (s) #f)
               (lambda () #f)
               (lambda ()
                 (set-port-line! sp 42)
                 (set-port-column! sp 7)
                 #\X)
               (lambda () #f))
             "r"))
  (let ((c (peek-char sp)))
    (assert-ok 'soft-peek-line-col
               (and (char=? c #\X) (= (port-line sp) 42) (= (port-column sp) 7))))
  (close-port sp))

;; 4b. Soft-port peek-char callback closing the port must NOT mutate closed port or crash
(let ((sp #f))
  (set! sp (make-soft-port
             (vector
               (lambda (c) #f)
               (lambda (s) #f)
               (lambda () #f)
               (lambda ()
                 (close-port sp)
                 #\Y)
               (lambda () #f))
             "r"))
  (let ((c (peek-char sp)))
    (assert-ok 'soft-peek-self-close (and (char=? c #\Y) (port-closed? sp)))))

;; 4c. restore-signals preserves pending system-async delivery inside a hot loop
(let ((fired 0))
  (restore-signals)
  (system-async-mark (lambda () (set! fired (+ fired 1))))
  (let loop ((i 0))
    (if (and (< i 50000) (= fired 0))
        (loop (+ i 1))))
  (assert-ok 'restore-signals-async-delivery (= fired 1)))

(display "PASS") (newline)
