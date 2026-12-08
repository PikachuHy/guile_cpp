;; Regression test: Multi-frame native ARM64 JIT OSR deopt with call/cc capture,
;; flat ext_fp unwind (zero C++ stack overflow across thousands of tail-loop deopts),
;; native JIT apply (subr, fixed closure, rest closure, >6 args), and force_osr.

;; 1. Multi-frame JIT A -> B -> C -> deopt -> call/cc capture & re-entry
(define *k-saved* #f)
(define (jit-c x flag)
  (let ((c1 (+ x 1))
        (c2 (+ x 2)))
    (if flag
        (call-with-current-continuation
         (lambda (k) (set! *k-saved* k) (+ c1 c2)))
        (+ c1 c2))))

(define (jit-b x flag)
  (let ((b1 (* x 3))
        (b2 (+ x 7)))
    (+ b1 b2 (jit-c (+ x 1) flag))))

(define (jit-a x flag)
  (let ((a1 (+ x 10))
        (a2 (+ x 20))
        (acc 0))
    (do ((i 0 (+ i 1))) ((= i 4))
      (set! acc (+ acc i)))
    (+ a1 a2 acc (jit-b x flag))))

;; Warm up all 3 functions into native ARM64 JIT with hot-slot regalloc
(do ((i 0 (+ i 1))) ((= i 120))
  (jit-a 5 #f))

(let ((results '())
      (reentered #f))
  (let ((v (jit-a 5 #t)))
    (set! results (cons v results))
    (if (not reentered)
        (begin
          (set! reentered #t)
          (*k-saved* 1000))))
  (write (reverse results)) (newline))

;; 2. Repeated tail-recursive loop invoking a deopting helper 6000 times
;;    (must NOT overflow C++ stack — verifies flat ext_fp unwind!)
(define (deopt-helper x)
  ;; exact division triggers OSR deopt on rational result 1/3
  (let ((r (/ 1 3)))
    (+ x (numerator r))))

(define (tail-deopt-loop n acc)
  (if (= n 0)
      acc
      (tail-deopt-loop (- n 1) (+ acc (deopt-helper 1)))))

(write (tail-deopt-loop 6000 0)) (newline)

;; 3. Native JIT apply (SubrObj, fixed JIT closure, has_rest JIT closure, >6 args)
(define (sum8 a b c d e f g h)
  (+ a b c d e f g h))

(define (rest-fn a b . rest)
  (let loop ((xs rest) (s (+ a b)))
    (if (null? xs) s (loop (cdr xs) (+ s (car xs))))))

(define (apply-driver)
  (let ((s1 0) (s2 0) (s3 0) (s4 0))
    (do ((i 0 (+ i 1))) ((= i 120))
      (set! s1 (apply + 1 2 '(3 4 5)))
      (set! s2 (apply sum8 1 2 '(3 4 5 6 7 8)))
      (set! s3 (apply rest-fn 10 20 '(30 40)))
      (set! s4 (apply rest-fn 10 '(20))))
    (list s1 s2 s3 s4)))

(write (apply-driver)) (newline)

;; 4. force_osr: pure closure tail-called from side-effecting closure
(define (pure-leaf x)
  (if (> x 0) (+ x 1) (/ 1 3)))

(define (se-tail-caller x box)
  (vector-set! box 0 x)
  (pure-leaf x))

(let ((bx (make-vector 1 0))
      (ok 0)
      (rat #f))
  (do ((i 1 (+ i 1))) ((> i 100))
    (set! ok (+ ok (se-tail-caller i bx))))
  (set! rat (se-tail-caller 0 bx))
  (write (list ok (vector-ref bx 0) (numerator rat) (denominator rat))) (newline))
