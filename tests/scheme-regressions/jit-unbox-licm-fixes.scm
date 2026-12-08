;; Regression test for Rounds 8-15 (ARM64 JIT D1-D12):
;; - D1: Live unboxed float across OP_DIV2 / FpBinopStub / FpAddnStub
;; - D2: Unboxed float comparison against exact 2^53+1 integer (must not round RHS to double)
;; - D6: set-car! / set-cdr! invalidating BB type guards
;; - D9: Constant vector-ref / vector-set! with index >= 4096
;; - D12: Struct loop with call inside loop & hashv-set! inside loop

(define (test-d1-live-unboxed-across-div n)
  (let loop ((i 0) (acc 0.0))
    (if (= i n)
        acc
        (let* ((x (+ i 0.5))
               (y (+ x 2.0))
               (q (/ (+ i 3.0) 2.0))
               (r (+ y q 1.25)))
          (loop (+ i 1) (+ acc r))))))

(define (test-d2-float-vs-bignum-cmp n)
  (let ((big 9007199254740993)    ; 2^53 + 1 (not exactly representable as double)
        (flt 9007199254740992.0)) ; 2^53 as double
    (let loop ((i 0) (eq-hits 0) (lt-hits 0) (gt-hits 0))
      (if (= i n)
          (list eq-hits lt-hits gt-hits)
          (let ((x (+ flt 0.0)))
            (loop (+ i 1)
                  (+ eq-hits (if (= x big) 1 0))
                  (+ lt-hits (if (< x big) 1 0))
                  (+ gt-hits (if (> x big) 1 0))))))))

(define (test-d6-set-car-guard-invalidation n)
  (let ((p (cons 10 20)))
    (let loop ((i 0) (acc 0))
      (if (= i n)
          acc
          (begin
            (set-car! p 10)
            (let ((a (+ (car p) 1)))
              (set-car! p 1.5)
              (let ((b (+ (car p) 2.5)))
                (loop (+ i 1) (+ acc a b)))))))))

(define (test-d9-large-const-vector-index n)
  (let ((v (make-vector 5100 0)))
    (vector-set! v 5000 7)
    (let loop ((i 0) (acc 0))
      (if (= i n)
          (list acc (vector-ref v 5000))
          (begin
            (vector-set! v 5000 (+ (vector-ref v 5000) 1))
            (loop (+ i 1) (+ acc (vector-ref v 5000))))))))

(define (test-d12-hashv-set-in-loop n)
  (let ((ht (make-hash-table 16)))
    (let loop ((i 0))
      (if (= i n)
          (list (hashv-ref ht 0) (hashv-ref ht (- n 1)))
          (begin
            (hashv-set! ht i (* i 3))
            (loop (+ i 1)))))))

;; Trigger JIT compilation (>= 100 iterations)
(let ((r1 (test-d1-live-unboxed-across-div 120))
      (r2 (test-d2-float-vs-bignum-cmp 120))
      (r6 (test-d6-set-car-guard-invalidation 120))
      (r9 (test-d9-large-const-vector-index 120))
      (r12 (test-d12-hashv-set-in-loop 120)))
  (display (list (= (inexact->exact (round r1)) 11340)
                 r2
                 (= (inexact->exact (round r6)) 1800)
                 r9
                 r12))
  (newline))
