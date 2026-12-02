;; Rebinding a primitive to itself must not permanently disable the fast
;; paths. Currently (set! car car) makes this loop ~17x slower with the JIT
;; and ~2.7x slower with --no-jit.
(define (now) (let ((t (gettimeofday))) (+ (car t) (/ (cdr t) 1000000.))))
(define (work n)
  (let loop ((i 0) (l '(1 2 3)) (s 0))
    (if (= i n) s (loop (+ i 1) l (+ s (car l) (car (cdr l)))))))
(define (timeit) (work 100000) (let ((t0 (now))) (work 3000000) (- (now) t0)))
(define base (timeit))
(define saved car)
(set! car saved)
(define after (timeit))
(write (list (work 10) (< after (* 2 base)))) (newline)
