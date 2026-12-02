;; An exact zero exponent gives the exact multiplicative identity.
(write (map (lambda (base) (exact? (expt base 0)))
            (list 3.0 0.0 1+2i)))
(newline)
