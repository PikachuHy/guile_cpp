(define even (ash 1 70))
(define odd (+ even 1))

;; The sign of 1.0 / x also distinguishes signed zeros after underflow.
(write (list (negative? (expt -2.0 odd))
             (negative? (expt -2.0 even))
             (negative? (/ 1.0 (expt -2.0 (- odd))))
             (negative? (/ 1.0 (expt -2.0 (- even))))))
(newline)
