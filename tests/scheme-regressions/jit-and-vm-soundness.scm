;; Reproduces:
;; 1. jit_try_compile() Phase 4 self-invalidation -> double-list UAF / SIGABRT (src/jit_arm64.cpp:4280-4320)
;; 2. L_GLOBAL_REF / L_GLOBAL_SET dangling stk across custom eval-closure stack growth (src/bytecode.cpp:2776-2817)
;; 3. ARM64 JIT backward OP_JUMP ignoring primitive rebind from signal / after-gc-hook (src/jit_arm64.cpp:3369-3376)
;; 4. ARM64 JIT indirect tail-call checking caller cluster_valid_ptr instead of callee (src/jit_arm64.cpp:4340-4350)
;; 5. Bytecode call_only_arg_mask soundness when non-self cek_outer binding is mutated (src/bytecode.cpp:2083, 5214)
;; 6. Module-local (define ...) shadowing imported binding not invalidating bc->globals / fast builtins (src/bytecode.cpp:269-279)
;; 7. L_PRIM_APPEND2 skipping proper-list check & copy on empty tail (src/bytecode.cpp:4287-4294)
;; 8. JIT SLOW_VEC_REF / SLOW_VEC_SET throwing wrong-type-arg instead of out-of-range on bignum index (src/jit_arm64.cpp:360, 371)

;; 1. JIT Phase 4 self-invalidation stress (caller references both ext_bc and child_bc from same C_old)
(define jit-phase4-ok
  (let ()
    (define (ext x) (+ x 1))
    (define (child x) (ext x))
    (define (parent x) (+ (ext x) (child x)))
    (let loop ((i 0))
      (if (< i 300)
          (begin (child i) (loop (+ i 1)))))
    (let loop ((i 0) (acc 0))
      (if (= i 300)
          (= acc (+ (* 300 299) 600))
          (loop (+ i 1) (+ acc (parent i)))))))

;; 2. L_GLOBAL_REF dangling stk when custom eval-closure grows VM stack
(define global-ref-reload-stk-ok
  (let ((mod (make-module))
        (v (make-variable 12345)))
    (define (deep n)
      (if (= n 0) 0 (+ 1 (deep (- n 1)))))
    (set-module-eval-closure!
     mod
     (lambda (sym define?)
       (if (eq? sym 'custom-var)
           (begin (deep 4000) v)
           (module-variable (resolve-module '(guile)) sym))))
    (let ((fn (eval '(let ((x 1) (y 2))
                       (lambda (n)
                         (let loop ((i n) (r 0))
                           (if (= i 0) r (loop (- i 1) custom-var)))))
                    mod)))
      (let ((a (fn 3))
            (b (fn 3))
            (c (fn 3)))
        (and (eqv? a 12345) (eqv? b 12345) (eqv? c 12345))))))

;; 3. JIT backward OP_JUMP signal/after-gc-hook rebind of +
(define jit-backedge-rebind-exact-ok
  (let ((saved-+ +)
        (rebound #f))
    (define (hook)
      (if (not rebound)
          (begin
            (set! rebound #t)
            (set! + (lambda (a b) (saved-+ a (saved-+ b 100)))))))
    (define (loop-sum n)
      (let loop ((i 0) (s 0))
        (if (>= i n)
            s
            (begin
              (if (= i 5) (gc))
              (loop (saved-+ i 1) (+ s 1))))))
    (let w ((k 0))
      (if (< k 200) (begin (loop-sum 3) (w (+ k 1)))))
    (add-hook! after-gc-hook hook)
    (let ((res (loop-sum 10)))
      (remove-hook! after-gc-hook hook)
      (set! + saved-+)
      (= res 510))))

;; 4. JIT indirect tail-call checking callee's cluster_valid_ptr
(define jit-indirect-tail-rebind-ok
  (let ()
    (define (helper x) (+ x 1))
    (define (apply-it fn n acc)
      (fn n acc))
    (define (callee-with-gc n acc)
      (if (= n 0)
          acc
          (begin
            (if (= n 3) (gc))
            (callee-with-gc (- n 1) (helper acc)))))
    (let w ((k 0))
      (if (< k 250)
          (begin
            (callee-with-gc 2 0)
            (apply-it (lambda (a b) (+ a b)) 1 2)
            (w (+ k 1)))))
    (let ((hook-ran #f))
      (define (h)
        (if (not hook-ran)
            (begin
              (set! hook-ran #t)
              (set! helper (lambda (x) (+ x 10))))))
      (add-hook! after-gc-hook h)
      (let ((res (apply-it callee-with-gc 5 0)))
        (remove-hook! after-gc-hook h)
        (= res 32)))))

;; 5. Bytecode call_only_arg_mask soundness when non-self cek_outer binding is mutated
(define call-only-outer-mutate-ok
  (letrec ((f (lambda (x) (+ x 1)))
           (g (lambda (k) (k (f 10)))))
    (let ((r1 (g (lambda (v) v)))
          (r2 (g (lambda (v) v))))
      (set! f (lambda (x) (+ x 100)))
      (let ((r3 (g (lambda (v) v))))
        (equal? (list r1 r2 r3) '(11 11 110))))))

;; 6. Module-local (define ...) shadowing imported binding invalidates bc->globals & fast builtins
(define module-local-shadow-ok
  (let ((m (make-module)))
    (module-use! m (resolve-interface '(guile)))
    (eval '(begin
             (define (f x) (+ x 1))
             (define (g) car)
             (define r1 (list (f 5) (procedure? (g))))
             (let loop ((i 0))
               (if (< i 200)
                   (begin (f i) (g) (loop (+ i 1)))))
             (define (+ a b) (* a b))
             (define car 42)
             (define r2 (list (f 5) (g))))
          m)
    (equal? (list (eval 'r1 m) (eval 'r2 m))
            '((6 #t) (5 42)))))

;; 7. L_PRIM_APPEND2 proper-list check & copy on empty tail
(define append2-empty-tail-ok
  (let ()
    (define (splice-bad x y) `(,@x ,@y))
    (define (splice-copy x y) `(,@x ,@y))
    (splice-copy '(1) '(2))
    (splice-copy '(1) '(2))
    (let* ((err (catch #t (lambda () (splice-bad 42 '()) 'no-err) (lambda (k . a) k)))
           (orig (list 1 2 3))
           (res (splice-copy orig '())))
      (and (eq? err 'syntax-error)
           (equal? res '(1 2 3))
           (not (eq? res orig))))))

;; 8. JIT SLOW_VEC_REF / SLOW_VEC_SET out-of-range on bignum index
(define jit-vec-bignum-oob-ok
  (let ()
    (define (vref v i) (vector-ref v i))
    (define (vset! v i x) (vector-set! v i x))
    (let ((v (vector 1 2 3))
          (big (ash 1 100)))
      (let loop ((i 0))
        (if (< i 250)
            (begin (vref v 0) (vset! v 0 1) (loop (+ i 1)))))
      (let ((e1 (catch #t (lambda () (vref v big) 'no-err) (lambda (k . a) k)))
            (e2 (catch #t (lambda () (vset! v big 9) 'no-err) (lambda (k . a) k))))
        (and (eq? e1 'out-of-range)
             (eq? e2 'out-of-range))))))

(write (list jit-phase4-ok
             global-ref-reload-stk-ok
             jit-backedge-rebind-exact-ok
             jit-indirect-tail-rebind-ok
             call-only-outer-mutate-ok
             module-local-shadow-ok
             append2-empty-tail-ok
             jit-vec-bignum-oob-ok))
(newline)
