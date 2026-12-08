;; Campaign 3 Wave 5 (R81-R100): ARM64 Codegen, Trampolines, Deopt/OSR & Runtime Regressions

(use-modules (srfi srfi-9))

(define (assert-eqv name got expected)
  (if (not (equal? got expected))
      (error (string-append "FAIL " name) got expected)))

;; 1. Dense multi-member cluster with <= 350 bytecode words + large emitted ARM64 size
;;    (exercises tbz_overflow -> long_tbz retry with reset member labels & preserved long_tbz!)
(define (dense-helper a b c d e f g h)
  (+ (+ a b c d e f g h)
     (+ a b c d e f g h)
     (+ a b c d e f g h)
     (+ a b c d e f g h)))

(define (dense-cluster-driver x)
  (let ((f1 (lambda (v) (+ v 1 2 3 4 5 6 7 8 9 10)))
        (f2 (lambda (v) (+ v 2 3 4 5 6 7 8 9 10 11)))
        (f3 (lambda (v) (+ v 3 4 5 6 7 8 9 10 11 12)))
        (f4 (lambda (v) (+ v 4 5 6 7 8 9 10 11 12 13))))
    (let loop ((i 0) (acc 0))
      (if (= i x)
          acc
          (loop (+ i 1)
                (+ acc
                   (dense-helper i 1 2 3 4 5 6 7)
                   (f1 i) (f2 i) (f3 i) (f4 i)
                   (+ i 1 2 3 4 5 6 7 8 9)
                   (+ i 1 2 3 4 5 6 7 8 9)
                   (+ i 1 2 3 4 5 6 7 8 9)
                   (+ i 1 2 3 4 5 6 7 8 9)))))))

(assert-eqv "dense-cluster"
            (dense-cluster-driver 30)
            (+ (* 30 (+ 112 55 65 75 85 180))
               (* (/ (* 29 30) 2) (+ 4 4 4))))

;; 2. SLOW_MAKE_VEC bounds & std::bad_alloc/out-of-range translation inside JIT
(define (jit-make-vec n)
  (let ((v (make-vector n 0)))
    (vector-length v)))

;; Warm up JIT first
(let loop ((i 0))
  (if (< i 200)
      (begin
        (jit-make-vec 4)
        (loop (+ i 1)))))

(assert-eqv "slow-make-vec-neg"
            (catch 'out-of-range (lambda () (jit-make-vec -1)) (lambda args 'ok))
            'ok)
(assert-eqv "slow-make-vec-huge"
            (catch 'out-of-range (lambda () (jit-make-vec (ash 1 28))) (lambda args 'ok))
            'ok)
(assert-eqv "slow-make-vec-bignum"
            (catch 'out-of-range (lambda () (jit-make-vec (ash 1 65))) (lambda args 'ok))
            'ok)

;; 3. Direct SubrObj C++ exception translation via VM::call_subr in JIT trampolines
(define (jit-make-str n)
  (string-length (make-string n #\a)))

(let loop ((i 0))
  (if (< i 200)
      (begin
        (jit-make-str 4)
        (loop (+ i 1)))))

(assert-eqv "subr-direct-bad-alloc"
            (catch #t (lambda () (jit-make-str (ash 1 40))) (lambda args 'caught))
            'caught)

;; 4. Zero-frame callee OSR deopt multi-frame unwind with call/cc capturing framed JIT caller!
(define *zf-saved-k* #f)
(define (zf-trigger-deopt x flag)
  (if flag
      (call/cc (lambda (k) (set! *zf-saved-k* k) (+ x 100)))
      (+ x 1)))

(define (framed-caller-of-zf n)
  (let loop ((i 0) (acc 0))
    (if (= i n)
        (+ acc (zf-trigger-deopt 5 #t))
        (loop (+ i 1) (+ acc (zf-trigger-deopt i #f))))))

;; Warm up both framed caller and zero-frame callee
(let loop ((i 0))
  (if (< i 200)
      (begin
        (zf-trigger-deopt i #f)
        (loop (+ i 1)))))

(define zf-results '())
(let ((r (framed-caller-of-zf 10)))
  (set! zf-results (cons r zf-results))
  (if *zf-saved-k*
      (let ((k *zf-saved-k*))
        (set! *zf-saved-k* #f)
        (k 999))))
;; First run: sum_{i=0..9} (i+1) = 55, plus 105 = 160. Second run via k: 55 + 999 = 1054.
(assert-eqv "zf-deopt-callcc" zf-results '(1054 160))

;; 5. SLOW_VEC_SET rebound to Scheme closure using call/cc -> must OSR deopt cleanly!
(define (se-vec-set-fn v idx val)
  (let ((k (+ idx 0)))
    (vector-set! v k val)
    (vector-ref v k)))

(let ((v (make-vector 4 0)))
  (let loop ((i 0))
    (if (< i 200)
        (begin
          (se-vec-set-fn v 1 i)
          (loop (+ i 1))))))

(let ((orig-vset vector-set!)
      (v (vector 10 20 30))
      (calls 0))
  (dynamic-wind
    (lambda ()
      (set! vector-set!
            (lambda (vec i x)
              (set! calls (+ calls 1))
              (call/cc (lambda (k) (orig-vset vec i (+ x 1000)) (k #f))))))
    (lambda ()
      (assert-eqv "rebound-vec-set-osr" (se-vec-set-fn v 2 7) 1007)
      (assert-eqv "rebound-vec-set-calls" calls 1))
    (lambda ()
      (set! vector-set! orig-vset))))

;; 6. RecordPred + JIF peephole + SubrDirect (list ...) inside pure helper & SE tail caller
(define-record-type <w5-pt>
  (make-w5-pt x y)
  w5-pt?
  (x w5-pt-x)
  (y w5-pt-y))

(define (pure-rec-list-helper obj)
  (if (w5-pt? obj)
      (list (w5-pt-x obj) (w5-pt-y obj))
      (list 'not-pt obj)))

(define (se-tail-caller-rec n obj)
  (let ((box (vector 0)))
    (let loop ((i 0))
      (if (= i n)
          (pure-rec-list-helper obj)
          (begin
            (vector-set! box 0 i)
            (loop (+ i 1)))))))

(assert-eqv "rec-pred-subr-direct-1" (se-tail-caller-rec 250 (make-w5-pt 3 4)) '(3 4))
(assert-eqv "rec-pred-subr-direct-2" (se-tail-caller-rec 250 99) '(not-pt 99))

;; 7. OP_LOCAL_SET + OP_JUMP_IF_FALSE alias clearing + OP_REVERSE slot invalidation
(define (alias-rev-test lst flag)
  (let ((a lst)
        (b #f))
    (set! b a)
    (if flag
        (let ((r (reverse b)))
          (list (car a) (car r)))
        (list (car a) (car b)))))

(let loop ((i 0))
  (if (< i 200)
      (begin
        (assert-eqv "alias-rev-t" (alias-rev-test '(1 2 3) #t) '(1 3))
        (assert-eqv "alias-rev-f" (alias-rev-test '(1 2 3) #f) '(1 1))
        (loop (+ i 1)))))

;; 8. Deep JIT recursion throwing exception (exercises jit_capture_frames_for_throw cap & safety)
(define (deep-jit-throw n)
  (if (= n 0)
      (throw 'w5-deep-boom 42)
      (+ 1 (deep-jit-throw (- n 1)))))

(let loop ((i 0))
  (if (< i 200)
      (begin
        (catch 'w5-deep-boom (lambda () (deep-jit-throw 3)) (lambda (k v) v))
        (loop (+ i 1)))))

(assert-eqv "deep-jit-throw-400"
            (catch 'w5-deep-boom
                   (lambda () (deep-jit-throw 400))
                   (lambda (k v) v))
            42)

;; 9. Bignum SLOW_ARITH_BINOP + SLOW_QUOT_REM_MOD + GC refill inside JIT
(define (bignum-jit-loop n)
  (let ((big (ash 1 70)))
    (let loop ((i 0) (acc big))
      (if (= i n)
          (list (quotient acc (ash 1 65)) (modulo acc 97))
          (loop (+ i 1) (+ acc (* i 3) (- i)))))))

(assert-eqv "bignum-jit-loop"
            (bignum-jit-loop 300)
            (let ((exp (+ (ash 1 70) (* 2 (/ (* 299 300) 2)))))
              (list (quotient exp (ash 1 65)) (modulo exp 97))))

;; 10. OP_PRIM_EQ / OP_PRIM_MEMV (case) inside side-effecting JIT
(define (se-case-loop n)
  (let ((v (vector 0)))
    (let loop ((i 0) (acc 0))
      (if (= i n)
          acc
          (begin
            (vector-set! v 0 i)
            (loop (+ i 1)
                  (+ acc
                     (case (modulo i 5)
                       ((0) 10)
                       ((1 2) 20)
                       ((3 4) 30)
                       (else 0)))))))))

(assert-eqv "se-case-loop" (se-case-loop 250) (* 50 (+ 10 20 20 30 30)))

(display "PASS\n")
