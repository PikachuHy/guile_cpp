;; Regression: inlined outer named-let + non-inlined inner named-let, and letrec shadowing lambda.
(define (outer-inner x)
  (let loop ((i 0))
    (if (= i 1)
        42
        (let inner ((j 0))
          (if (= j 0)
              (+ 1 (inner 1))
              (loop 1))))))
(define r1 (outer-inner (lambda (a) 999)))
(define r2 (outer-inner (lambda (a) 999)))

(define (shadow-lambda b)
  (if b
      (letrec ((lambda (lambda (x) x)))
        (lambda 42))
      0))
(shadow-lambda #f)
(define r3 (catch #t (lambda () (shadow-lambda #t)) (lambda (k . a) 'err)))

(write (list r1 r2 r3)) (newline)
