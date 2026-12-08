;; Reproduces: Numeric tower rounding, exactness, radix precision & signed-zero bugs
;;             (src/bigint.cpp:4804-4827; src/numbers.cpp:398, 767, 897, 1028, 1437, 1511, 1802, 1927)

(write
 (list
  ;; 1. BigRat::to_double_exact subnormal double-rounding at 2^-1075 -> 2^-1074
  (= (inexact->exact (exact->inexact (/ (- (* 3 (ash 1 60)) 1) (ash 1 1135))))
     (/ 1 (ash 1 1074)))
  ;; 2. rationalize on exact rationals > DBL_MAX must stay exact (not overflow to +inf.0)
  (exact? (rationalize (/ (ash 1 1030) 3) 1/2))
  ;; 3. (rationalize 5 +inf.0) must preserve exact 5 (Wait: 0.0? No, Guile 1.8 returns 5)
  (rationalize 5 +inf.0)
  ;; 4. Exact 0 * +inf.0 returns exact 0 in Guile 1.8
  (* 0 +inf.0)
  ;; 5. 1-arg (gcd -6.0) accepts inexact integers and returns 6.0
  (catch #t (lambda () (gcd -6.0)) (lambda (k . a) k))
  ;; 6. (string->number "1/0") raises numerical-overflow in Guile 1.8
  (catch #t (lambda () (string->number "1/0")) (lambda (k . a) k))
  ;; 7. (string->number "inf.0") parses as +inf.0 in Guile 1.8
  (let ((x (string->number "inf.0"))) (and (number? x) (inf? x)))
  ;; 8. number->string in radix 3 must preserve full 53-bit IEEE-754 mantissa precision
  (not (string=? (number->string 0.5 3) (number->string (- 0.5 1e-12) 3)))
  ;; 9. (round -0.5) returns +0.0 (not -0.0) in Guile 1.8
  (> (/ 1.0 (round -0.5)) 0)
  ;; 10. (angle -0.0) returns 0.0 (not pi) in Guile 1.8
  (= (angle -0.0) 0.0)))
(newline)
