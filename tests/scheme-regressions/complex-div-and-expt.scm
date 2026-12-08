;; Review R55: Real/Complex division overflow/infinity/pure-imag bugs and
;; complex negative integer-expt intermediate overflow/NaN.

(define (approx=? a b tol)
  (and (real? a) (real? b) (finite? a) (finite? b)
       (<= (abs (- a b)) tol)))

(define (approx-c=? a b tol)
  (and (approx=? (real-part a) (real-part b) tol)
       (approx=? (imag-part a) (imag-part b) tol)))

;; 1. Finite real / infinite complex -> zero (C99 G.5.1, no inf/inf = NaN)
(write (list
  (= (/ 1.0 +inf.0+inf.0i) 0.0)
  (= (/ 1.0 -inf.0+inf.0i) 0.0)
  (= (/ 1.0 +inf.0-inf.0i) 0.0)
  (= (/ 1.0 -inf.0-inf.0i) 0.0)
  (= (/ 1.0 +inf.0+nan.0i) 0.0)
  (= (/ 1.0 +nan.0+inf.0i) 0.0)))
(newline)

;; 2. Infinite real / pure-imaginary complex -> no spurious (+inf * 0.0 = NaN)
(let ((z1 (/ +inf.0 0+1i))
      (z2 (/ -inf.0 0+1i))
      (z3 (/ +inf.0 0-2i)))
  (write (list
    (= (real-part z1) 0.0)
    (and (inf? (imag-part z1)) (< (imag-part z1) 0.0))
    (= (real-part z2) 0.0)
    (and (inf? (imag-part z2)) (> (imag-part z2) 0.0))
    (= (real-part z3) 0.0)
    (and (inf? (imag-part z3)) (> (imag-part z3) 0.0)))))
(newline)

;; 3. Smith denominator overflow near DBL_MAX: br + bi*r > DBL_MAX
(write (list
  (approx-c=? (/ 1e308 1e308+1e308i) 0.5-0.5i 1e-15)
  (approx-c=? (/ -1e308 1e308-1e308i) -0.5-0.5i 1e-15)
  (let ((z (/ 1.0 1e308+1e308i)))
    (and (> (real-part z) 0.0) (< (imag-part z) 0.0)
         (approx=? (* (real-part z) 1e308) 0.5 1e-12)))))
(newline)

;; 4. Complex negative integer-expt: avoid intermediate overflow to inf/NaN
(let ((z2050 (integer-expt 1+1i -2050))
      (z2051 (integer-expt 1+1i -2051))
      (zi3   (integer-expt 0+1i -3)))
  (write (list
    ;; (1+i)^(-2050) = (2i)^(-1025) = -i * 2^(-1025) (IEEE subnormal, non-zero)
    (= (real-part z2050) 0.0)
    (and (< (imag-part z2050) 0.0) (finite? (imag-part z2050))
         (approx=? (* (imag-part z2050) (expt 2.0 1020)) -0.03125 1e-12))
    ;; (1+i)^(-2051) = (-1 - i) * 2^(-1026) (IEEE subnormal, non-NaN)
    (and (finite? (real-part z2051)) (< (real-part z2051) 0.0))
    (and (finite? (imag-part z2051)) (< (imag-part z2051) 0.0))
    ;; (0+i)^(-3) = 0+1i exact
    (= (real-part zi3) 0.0)
    (= (imag-part zi3) 1.0))))
(newline)
