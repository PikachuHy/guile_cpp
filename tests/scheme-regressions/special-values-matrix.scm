;; Special-values Cartesian matrix test (runs across VM, JIT, jit-thresh=0 + GUILE_GC_VERIFY=1)
;; Guards against VM/JIT/C++ fast-path drift on tricky IEEE/Bignum/Complex/Container values.

(use-modules (srfi srfi-1))

(define (try-op thunk)
  (catch #t
    (lambda ()
      (let ((v (thunk)))
        (cond ((and (real? v) (inexact? v) (not (= v v))) 'nan)
              ((and (real? v) (inexact? v) (= v +inf.0)) '+inf)
              ((and (real? v) (inexact? v) (= v -inf.0)) '-inf)
              ((and (real? v) (inexact? v) (= v 0.0))
               (if (< (/ 1.0 v) 0.0) 'neg-zero 'pos-zero))
              (else v))))
    (lambda (k . _) (list 'err k))))

(define special-nums
  (list 0 1 -1 0.0 -0.0 1.5 -2.5 1/2 -3/4
        +inf.0 -inf.0 +nan.0 2+0i #e2+0i 1+2i
        2305843009213693951 -2305843009213693952
        2305843009213693952 18446744073709551616))

;; Hot unary wrapper (triggers JIT compilation on the exact same values!)
(define (run-unary x)
  (list (exact? x) (inexact? x) (real? x) (integer? x)
        (try-op (lambda () (abs x)))
        (try-op (lambda () (- x)))
        (try-op (lambda () (zero? x)))
        (try-op (lambda () (positive? x)))
        (try-op (lambda () (negative? x)))
        (try-op (lambda () (even? x)))
        (try-op (lambda () (odd? x)))))

(define (run-bin a b)
  (list (try-op (lambda () (+ a b)))
        (try-op (lambda () (- a b)))
        (try-op (lambda () (* a b)))
        (try-op (lambda () (= a b)))
        (try-op (lambda () (< a b)))
        (try-op (lambda () (<= a b)))
        (try-op (lambda () (> a b)))
        (try-op (lambda () (>= a b)))
        (try-op (lambda () (quotient a b)))
        (try-op (lambda () (remainder a b)))
        (try-op (lambda () (modulo a b)))
        (try-op (lambda () (gcd a b)))
        (try-op (lambda () (lcm a b)))))

;; Run 3 rounds (cold -> warmup -> hot JIT) and assert all 3 rounds produce identical results!
(define (run-matrix-once)
  (let ((u (map run-unary special-nums))
        (b (let ((small (list 0 -1 0.0 -0.0 2.0 1/2 +inf.0 +nan.0 2+0i
                              -2305843009213693952 2305843009213693952 18446744073709551616)))
             (map (lambda (x) (map (lambda (y) (run-bin x y)) small)) small))))
    (list u b)))

(let* ((r1 (run-matrix-once))
       (r2 (run-matrix-once))
       (r3 (run-matrix-once)))
  (if (not (and (equal? r1 r2) (equal? r2 r3)))
      (error "Special-values matrix cold/hot JIT divergence!")))

;; Spot-check key invariants directly
(if (not (equal? (try-op (lambda () (abs -0.0))) 'neg-zero)) (error "abs -0.0 (Guile 1.8.8)"))
(if (not (equal? (try-op (lambda () (abs 2+0i))) 2.0)) (error "abs 2+0i"))
(if (not (inexact? 2+0i)) (error "2+0i must be inexact"))
(if (not (exact? #e2+0i)) (error "#e2+0i must be exact"))
(if (not (equal? (try-op (lambda () (* 0 1.5))) 0)) (error "(* 0 1.5)"))
(if (not (exact? (* 0 1.5))) (error "exact? (* 0 1.5)"))
(if (not (equal? (try-op (lambda () (quotient -2305843009213693952 -1))) 2305843009213693952))
    (error "FIXNUM_MIN / -1"))
(if (not (equal? (try-op (lambda () (quotient -2305843009213693952 2305843009213693952))) -1))
    (error "FIXNUM_MIN / 2^61"))

(display "OK\n")
