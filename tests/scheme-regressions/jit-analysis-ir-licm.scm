;; Campaign 3 Wave 4 (R61-R80) regression suite:
;; JIT analysis, OP_GLOBAL_REF merge overflow, cluster invalidation,
;; predicate refinement + WeakVector safety, LICM 0-trip / header scan, verify_ir.

(use-modules (ice-9 weak-vector))

(define (assert-eq label expected actual)
  (if (not (equal? expected actual))
      (begin
        (display "FAIL ") (display label)
        (display ": expected ") (write expected)
        (display " got ") (write actual) (newline)
        (exit 1))))

;; 1. R61.1: Distinct-producer elided OP_GLOBAL_REF merge across CFG diamond
(define (w4-foo) (+ 1 2 3 4 5))
(define (w4-trigger c a1 a2 a3 a4 a5 a6)
  ((if (= c 0) w4-foo w4-foo)))
(let lp ((i 0))
  (if (< i 30)
      (begin
        (assert-eq 'r61-1-t 15 (w4-trigger 0 1 2 3 4 5 6))
        (assert-eq 'r61-1-f 15 (w4-trigger 1 1 2 3 4 5 6))
        (lp (+ i 1)))))

;; 2. R62.3: Pure framed function with bignum quotient/remainder/modulo & hash-ref
(define (w4-big-div a b c d e f g h)
  (let ((q (quotient a b))
        (r (remainder a b))
        (m (modulo a b)))
    (+ q r m c d e f g h)))
(let ((big1 (expt 10 40))
      (big2 (expt 10 20)))
  (let lp ((i 0))
    (if (< i 30)
        (begin
          (assert-eq 'r62-3-big (+ (expt 10 20) 21) (w4-big-div big1 big2 1 2 3 4 5 6))
          (lp (+ i 1))))))

;; 3. R71.1 & R71.2: Edge-sensitive pair? refinement + WeakVector must NOT crash under vector?
(define (w4-pred-pair x n)
  (let loop ((i 0) (acc 0))
    (if (< i n)
        (loop (+ i 1) (+ acc (if (pair? x) (car x) 1)))
        acc)))
(define (w4-pred-vec x n)
  (let loop ((i 0) (acc 0))
    (if (< i n)
        (loop (+ i 1) (+ acc (if (vector? x) (vector-ref x 0) 1)))
        acc)))
(let ((wv (make-weak-vector 2 7))
      (v (vector 5 6)))
  (assert-eq 'r71-1-pair 50 (w4-pred-pair '(5 . 6) 10))
  (assert-eq 'r71-1-nonpair 10 (w4-pred-pair 99 10))
  (assert-eq 'r71-2-vec 50 (w4-pred-vec v 10))
  (assert-eq 'r71-2-weakvec 70 (w4-pred-vec wv 10)))

;; 4. R72.4: Contradictory constant type narrowing must not fold #f while eliding Pair check
(define (w4-contra flag)
  (let ((x #f))
    (if flag (begin (car x) (car x)) 99)))
(let lp ((i 0))
  (if (< i 30)
      (begin
        (assert-eq 'r72-4-false 99 (w4-contra #f))
        (lp (+ i 1)))))
(assert-eq 'r72-4-true 'wrong-type-arg
           (catch #t (lambda () (w4-contra #t)) (lambda (k . a) k)))

;; 5. R74.7: Undefined global in untaken branch / 0-trip loop must not trap in preheader
(define w4-undef-var (make-undefined-variable))
(module-add! (current-module) 'w4-undef-sym w4-undef-var)
(define w4-logv (vector 0))
(define (w4-undef-loop n flag)
  (vector-set! w4-logv 0 (+ (vector-ref w4-logv 0) 1))
  (let loop ((i 0) (acc 0))
    (if (< i n)
        (loop (+ i 1) (+ acc (if flag w4-undef-sym 2)))
        acc)))
(let lp ((i 0))
  (if (< i 30)
      (begin
        (assert-eq 'r74-7-untaken 20 (w4-undef-loop 10 #f))
        (assert-eq 'r74-7-zero 0 (w4-undef-loop 0 #t))
        (lp (+ i 1)))))
(assert-eq 'r74-7-logv 60 (vector-ref w4-logv 0))

;; 6. R75.9: Header GuardSlotType scan must stop at mutating/trapping ops before (car x)
(define (w4-hdr-stop n x)
  (let loop ((i 0) (acc 0))
    (if (< i n)
        (let ((saved car))
          (set! car (lambda (v) 42))
          (let ((r (car x)))
            (set! car saved)
            (loop (+ i 1) (+ acc r))))
        acc)))
(assert-eq 'r75-9-hdr 420 (w4-hdr-stop 10 999))

;; 7. R68.5: Alias invalidation on comparison peephole before local mutation
(define (w4-alias a b)
  (if (< a b)
      (begin (set! b 0) (+ a b))
      (+ a b)))
(let lp ((i 0))
  (if (< i 30)
      (begin
        (assert-eq 'r68-5-lt 3 (w4-alias 3 10))
        (assert-eq 'r68-5-ge 13 (w4-alias 10 3))
        (lp (+ i 1)))))

;; 8. R63.6: ExternalJit caller surviving callee invalidation + GC
(define (w4-ext-callee x) (+ x 10))
(define (w4-ext-helper do-inv)
  (if do-inv
      (begin
        (set! w4-ext-callee (lambda (x) (+ x 100)))
        (gc)
        (gc)))
  1)
(define (w4-ext-caller do-inv x)
  (let ((a (w4-ext-helper do-inv)))
    (+ a (w4-ext-callee x))))
(let lp ((i 0))
  (if (< i 30)
      (begin
        (assert-eq 'r63-6-pre 16 (w4-ext-caller #f 5))
        (lp (+ i 1)))))
(assert-eq 'r63-6-post 106 (w4-ext-caller #t 5))

(display "PASS\n")
