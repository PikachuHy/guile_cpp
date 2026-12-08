(define (one value)
  (catch #t (lambda () (gcd value)) (lambda (key . args) key)))

;; Guile 1.8 preserves the inexactness of a lone integer-valued real.
(write (map one (list -6 6.0 -6.0)))
(newline)
