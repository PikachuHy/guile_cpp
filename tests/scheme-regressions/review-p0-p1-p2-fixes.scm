;; Permanent regression test for review.txt P0/P1/P2 + SRFI-1 shared char array audit fixes:
;; - P0 #1: local 0 box/upval ref colliding with globals[0] + post-JIT global rebind
;; - P1 #5: side-effecting mutation stubs never replay side effects on deopt/error
;; - P2 #8: abs(-0.0) preserves -0.0 consistently across VM, JIT, and apply per GNU Guile 1.8.8
;; - P2 #16: GNU Guile 1.8.8 gcd/lcm domain (1-arg accepts inexact integer; 2+/variadic require exact integer)
;; - P2 #23: zero-imaginary complex literals (2+0i -> inexact 2.0, #e2+0i -> exact 2)
;; - P2 #24: SRFI-1 member/assoc with make-shared-array 1-D character array + one-shot %register-srfi1-fast-hofs!

(use-modules (srfi srfi-1))

(define (check tag got exp)
  (if (not (equal? got exp))
      (error "FAIL" tag got exp)))

;; P0 #1: local 0 (OP_BOX_REF & OP_UPVAL_REF) before calling global[0], then set! rebind global[0]
(define (p0-target x) (+ x 1))
(define (make-p0-box-driver)
  (let ((acc 0))
    ;; acc is local 0 (boxed because inner lambda mutates it); p0-target is global 0!
    (lambda (k)
      (set! acc (+ acc 1))
      (+ acc (p0-target k)))))
(define (make-p0-upval-driver base)
  ;; base is upval 0 (OP_UPVAL_REF 0); p0-target is global 0!
  (lambda (k)
    (+ base (p0-target k))))

(let ((d-box (make-p0-box-driver))
      (d-uv (make-p0-upval-driver 100)))
  (do ((i 0 (+ i 1))) ((= i 30))
    (check 'p0-box-pre (d-box 5) (+ i 1 6))
    (check 'p0-uv-pre (d-uv 5) 106))
  ;; Rebind p0-target AFTER both closures are JIT-compiled!
  (set! p0-target (lambda (x) (* x 10)))
  (check 'p0-box-post (d-box 5) (+ 31 50))
  (check 'p0-uv-post (d-uv 5) 150))

;; P1 #5: side-effecting mutation stubs must never replay side effects on error/deopt
(define (test-no-replay)
  (let ((cnt 0) (v (vector 1 2)) (p (cons 1 2)))
    (define (do-muts idx val)
      (set! cnt (+ cnt 1))
      (set-car! p (cons val cnt))
      (vector-set! v idx val)
      cnt)
    (do ((i 0 (+ i 1))) ((= i 25))
      (do-muts 0 i))
    (let ((before cnt)
          (err (catch #t (lambda () (do-muts 99 777)) (lambda (k . _) k))))
      (list before cnt err (car (car p))))))
(check 'p1-no-replay (test-no-replay) '(25 26 out-of-range 777))

;; P2 #8: abs(-0.0) intentionally preserves -0.0 per GNU Guile 1.8.8 across VM, JIT, and apply
(define (hot-abs x) (abs x))
(do ((i 0 (+ i 1))) ((= i 120))
  (check 'abs-neg-zero-jit (/ 1.0 (hot-abs -0.0)) -inf.0))
(check 'abs-neg-zero-direct (/ 1.0 (abs -0.0)) -inf.0)
(check 'abs-neg-zero-apply (/ 1.0 (apply abs '(-0.0))) -inf.0)
(check 'abs-pos-zero (/ 1.0 (abs 0.0)) +inf.0)

;; P2 #16: GNU Guile 1.8.8 gcd/lcm domain (1-arg gcd accepts inexact integer; lcm and 2+/variadic require exact integer)
(check 'gcd-1inex (let ((r (gcd -6.0))) (list (inexact? r) (= r 6.0))) '(#t #t))
(check 'lcm-1inex-err
       (catch 'wrong-type-arg (lambda () (lcm -6.0)) (lambda _ 'caught))
       'caught)
(check 'gcd-3exact (gcd 12 18 30) 6)
(check 'lcm-3exact (lcm 2 3 4) 12)
(check 'gcd-2inex-err
       (catch 'wrong-type-arg (lambda () (gcd 2.0 4.0)) (lambda _ 'caught))
       'caught)
(check 'gcd-3inex-err
       (catch 'wrong-type-arg (lambda () (gcd 2.0 4.0 6.0)) (lambda _ 'caught))
       'caught)
(check 'lcm-2inex-err
       (catch 'wrong-type-arg (lambda () (lcm 2.0 3.0)) (lambda _ 'caught))
       'caught)
(check 'lcm-3inex-err
       (catch 'wrong-type-arg (lambda () (lcm 2.0 4.0 6.0)) (lambda _ 'caught))
       'caught)
(check 'gcd-bad-nonint
       (catch 'wrong-type-arg (lambda () (gcd 2 4 1.5)) (lambda _ 'caught))
       'caught)

;; P2 #23: zero-imaginary complex normalization matches GNU Guile 1.8.8
(check 'complex-zero-imag
       (list (exact? 2+0i) (inexact? 2+0i) (inexact? (abs 2+0i)) (= (abs 2+0i) 2.0)
             (inexact? (numerator 2+0i)) (= (numerator 2+0i) 2.0)
             (exact? #e2+0i) (= #e2+0i 2))
       '(#f #t #t #t #t #t #t #t))

;; P2 #24: SRFI-1 member & assoc with make-shared-array 1-D char array
(let ((sa (make-shared-array "xabcy" (lambda (i) (list (+ i 1))) 3)))
  (define (find-sa xs al)
    (list (and (member "abc" xs) #t)
          (cdr (assoc "abc" al))))
  (do ((i 0 (+ i 1))) ((= i 25))
    (check 'srfi1-shared-char-array
           (find-sa (list "zzz" sa) (list (cons "zzz" 1) (cons sa 42)))
           '(#t 42))))

;; One-shot %register-srfi1-fast-hofs! must be idempotent/no-op if invoked again
(let ((reg (module-ref (resolve-module '(srfi srfi-1)) '%register-srfi1-fast-hofs!)))
  (reg)
  (check 'reg-idempotent (every positive? '(1 2 3)) #t))

(display "OK\n")
