;; Guile preserves the numerical value of an already integral input.
;; Normalize exactness so the comparison checks only the numerical result.
(write (map (lambda (n) (inexact->exact (rationalize n +inf.0)))
            '(0.0 3.0 -3.0)))
(newline)
