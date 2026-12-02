;; Regression: bytecode L_ADDN must preserve -0.0 sign for 3+ arg +.
(define (sum3 x) (+ x x x))
(do ((i 0 (+ i 1))) ((= i 25)) (sum3 -0.0))
(write (negative? (/ 1.0 (sum3 -0.0)))) (newline)
