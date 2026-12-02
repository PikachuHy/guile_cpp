;; Regression: SLOW_ABS wrong-type-arg subr name must be "abs", not "<".
(define (run-abs v x)
  (vector-set! v 0 1)
  (abs x))
(define v (make-vector 1 0))
(do ((i 0 (+ i 1))) ((= i 25)) (run-abs v 1))
(write (catch #t
         (lambda () (run-abs v 'foo))
         (lambda (k subr . rest) (list k subr))))
(newline)
