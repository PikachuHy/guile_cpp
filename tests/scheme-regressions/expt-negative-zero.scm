;; An odd integer power of -0.0 retains its sign. For a negative
;; exponent the sign is directly observable on the resulting infinity.
(write (negative? (/ 1.0 (expt -0.0 3)))) (newline)
(write (negative? (expt -0.0 -3))) (newline)
(write (negative? (/ 1.0 (expt -0.0 2)))) (newline)
