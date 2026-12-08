;; Review R91: jit_deopt_c multi-frame walk silently drops outer frames above depth 4096.
;; In JIT mode, a side-effecting recursive function (OSR mode) that deopts at depth > 4096
;; (well within the 2 MB JIT stack budget) hits `walk_guard++ < 4096` without clearing
;; `full_unwind_ok`, unwinding straight to ext_fp and discarding all outer frames!

(define *sink* (vector 0))
(define *saved-k* #f)

(define (do-cc base)
  (call-with-current-continuation (lambda (k) (k base))))

(define (do-save-cc)
  (call-with-current-continuation
   (lambda (k)
     (set! *saved-k* k)
     1)))

;; Case 1: Deep recursion (> 4096 frames) triggering OSR deopt via call/cc helper
(define (deep-deopt-sum n base trigger?)
  (if (= n 0)
      (begin
        (vector-set! *sink* 0 base)
        (if trigger? (do-cc base) base))
      (+ 1 (deep-deopt-sum (- n 1) base trigger?))))

(let lp ((i 0))
  (if (< i 40)
      (begin
        (deep-deopt-sum 5 10 #f)
        (lp (+ i 1)))))

(define r1 (deep-deopt-sum 4500 100 #t))

;; Case 2: Deep recursion (> 4096 frames) triggering OSR deopt via bignum arithmetic
(define (deep-deopt-arith n tail)
  (if (= n 0)
      (begin
        (vector-set! *sink* 0 1)
        (+ tail 1))
      (+ 1 (deep-deopt-arith (- n 1) tail))))

(let lp ((i 0))
  (if (< i 40)
      (begin
        (deep-deopt-arith 5 1)
        (lp (+ i 1)))))

(define big (ash 1 70))
(define r2 (- (deep-deopt-arith 4500 big) big))

;; Case 3: Deep recursion (> 4096 frames) capturing & re-invoking a continuation
(define (deep-deopt-reenter n trigger?)
  (if (= n 0)
      (begin
        (vector-set! *sink* 0 2)
        (if trigger? (do-save-cc) 1))
      (+ 1 (deep-deopt-reenter (- n 1) trigger?))))

(let lp ((i 0))
  (if (< i 40)
      (begin
        (deep-deopt-reenter 5 #f)
        (lp (+ i 1)))))

(define r3a 0)
(define r3b 0)
(let ((runs 0))
  (let ((v (deep-deopt-reenter 4300 #t)))
    (set! runs (+ runs 1))
    (if (= runs 1)
        (begin
          (set! r3a v)
          (*saved-k* 20))
        (set! r3b v))))

(write (list r1 r2 r3a r3b))
(newline)
