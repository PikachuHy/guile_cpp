;; tak_deopt.scm -- Benchmark demonstrating ARM64 JIT invalidation, OSR deopt,
;; boxed-letrec fallback, and automatic JIT recovery on the classic tak workload.
;;
;; All 5 scenarios compute the exact same problem (tak 26 17 8) => 17:
;;   1. hot-jit        : Top-level define, steady-state ARM64 Cluster JIT
;;   2. letrec-box     : Local letrec recursion (UPVAL_BOX_REF indirect calls)
;;   3. thrash-redef   : Periodic (set! tak-r ...) invalidating the JIT cluster
;;   4. rebind-arith   : Rebinding `-` (fast_arith_ok=#f -> OSR deopt to VM)
;;   5. recovered-jit  : Restoring `-` -> fast_arith_ok recovers -> JIT re-engages

(define (now-ms)
  (let ((t (gettimeofday)))
    (+ (* (car t) 1000.0) (/ (cdr t) 1000.0))))

(define (measure label thunk expected)
  (let* ((t0 (now-ms))
         (res (thunk))
         (dt (- (now-ms) t0)))
    (if (not (equal? res expected))
        (error "wrong result" label res expected))
    (display label)
    (display " : ")
    (display (/ (round (* dt 10.0)) 10.0))
    (display " ms (result=")
    (display res)
    (display ")")
    (newline)
    dt))

;; Scenario 1 & 4 & 5: standard top-level define
(define (tak x y z)
  (if (not (< y x))
      z
      (tak (tak (- x 1) y z)
           (tak (- y 1) z x)
           (tak (- z 1) x y))))

;; Warm up JIT cluster once
(tak 18 12 6)
(define t-hot (measure "1. hot-jit       (steady ARM64 cluster)" (lambda () (tak 26 17 8)) 17))

;; Scenario 2: local letrec boxed recursion (no direct CallKind::Self through box)
(define (run-letrec-tak)
  (letrec ((tak-l (lambda (x y z)
                    (if (not (< y x))
                        z
                        (tak-l (tak-l (- x 1) y z)
                               (tak-l (- y 1) z x)
                               (tak-l (- z 1) x y))))))
    (tak-l 26 17 8)))
(measure "2. letrec-box    (UPVAL_BOX_REF calls) " run-letrec-tak 17)

;; Scenario 3: thrashing cluster invalidation via periodic (set! tak-r ...)
;; Re-assigns tak-r to a fresh identical closure every 4096 calls, forcing
;; repeated JIT cluster invalidation and bailout/recompilation.
(define *redef-ticks* 0)
(define *redef-count* 0)
(define tak-r #f)
(define (make-tak-r)
  (lambda (x y z)
    (set! *redef-ticks* (+ *redef-ticks* 1))
    (if (= (remainder *redef-ticks* 4096) 0)
        (begin
          (set! *redef-count* (+ *redef-count* 1))
          (set! tak-r (make-tak-r))))
    (if (not (< y x))
        z
        (tak-r (tak-r (- x 1) y z)
               (tak-r (- y 1) z x)
               (tak-r (- z 1) x y)))))
(set! tak-r (make-tak-r))
(measure "3. thrash-redef  (set! every 4096 calls)" (lambda () (tak-r 26 17 8)) 17)
(display "   (cluster invalidations triggered: ")
(display *redef-count*)
(display ")")
(newline)

;; Scenario 4: rebinding arithmetic primitive `-` -> global fast_arith_ok=#f -> OSR deopt to VM
(define orig- -)
(define *sub-calls* 0)
(set! - (lambda (a b)
          (set! *sub-calls* (+ *sub-calls* 1))
          (orig- a b)))
(measure "4. rebind-arith  (rebound `-` -> VM)   " (lambda () (tak 26 17 8)) 17)
(display "   (custom `-` invocations observed: ")
(display *sub-calls*)
(display ")")
(newline)

;; Scenario 5: restore `-` -> fast_arith_ok recovers -> JIT re-engages cleanly
(set! - orig-)
(tak 18 12 6)
(measure "5. recovered-jit (restored `-` -> JIT) " (lambda () (tak 26 17 8)) 17)
