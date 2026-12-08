;; The sign of an already integral zero is observable through its reciprocal.
(define (negative-after-round? n)
  (negative? (/ 1.0 (round n))))
(write (map negative-after-round? (list -0.0 0.0)))
(newline)
