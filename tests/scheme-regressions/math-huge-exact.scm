;; Review R54: log, log10, sqrt, expt, and 2-arg atan on huge exact bignums
;; and tiny exact fractions whose magnitudes overflow/underflow IEEE double.

(define (approx=? a b tol)
  (and (real? a) (real? b) (finite? a) (finite? b)
       (<= (abs (- a b)) tol)))

(define (approx-c=? a b tol)
  (and (approx=? (real-part a) (real-part b) tol)
       (approx=? (imag-part a) (imag-part b) tol)))

(define big (expt 2 2000))
(define tiny (/ 1 big))
(define big10 (expt 10 400))
(define tiny10 (/ 1 big10))
(define pi (acos -1.0))

;; 1. log on huge/tiny positive & negative exact numbers
(write (list
  (approx=? (log big) (* 2000.0 (log 2.0)) 1e-11)
  (approx=? (log tiny) (* -2000.0 (log 2.0)) 1e-11)
  (approx-c=? (log (- big)) (make-rectangular (* 2000.0 (log 2.0)) pi) 1e-11)
  (approx-c=? (log (- tiny)) (make-rectangular (* -2000.0 (log 2.0)) pi) 1e-11)))
(newline)

;; 2. log10 on huge/tiny positive & negative exact numbers
(write (list
  (approx=? (log10 big10) 400.0 1e-11)
  (approx=? (log10 tiny10) -400.0 1e-11)
  (approx-c=? (log10 (- big10)) (make-rectangular 400.0 (/ pi (log 10.0))) 1e-11)
  (approx-c=? (log10 (- tiny10)) (make-rectangular -400.0 (/ pi (log 10.0))) 1e-11)))
(newline)

;; 3. sqrt on huge/tiny positive & negative exact numbers (results fit in normal double!)
(define two1000 (exact->inexact (expt 2 1000)))
(define inv-two1000 (/ 1.0 two1000))
(write (list
  (= (sqrt big) two1000)
  (= (sqrt tiny) inv-two1000)
  (approx-c=? (sqrt (- big)) (make-rectangular 0.0 two1000) (* two1000 1e-14))
  (approx-c=? (sqrt (- tiny)) (make-rectangular 0.0 inv-two1000) (* inv-two1000 1e-14))
  ;; Subnormal input fraction: 1/2^1050 -> sqrt is 2^-525 (exact normal double)
  (= (sqrt (/ 1 (expt 2 1050))) (expt 2.0 -525))
  (= (sqrt (/ 9 big)) (* 3.0 inv-two1000))))
(newline)

;; 4. expt with huge/tiny exact base and inexact exponent
(write (list
  (approx=? (expt big 0.5) two1000 (* two1000 1e-12))
  (approx=? (expt tiny 0.5) inv-two1000 (* inv-two1000 1e-12))
  (approx=? (expt big 0.25) (expt 2.0 500) (* (expt 2.0 500) 1e-12))
  (= (expt big 0.0) 1.0)
  (= (expt tiny 0.0) 1.0)
  (approx-c=? (expt (- big) 0.5) (make-rectangular 0.0 two1000) (* two1000 1e-12))))
(newline)

;; 5. 2-arg atan on huge/tiny exact coordinates
(write (list
  (approx=? (atan big (* 2 big)) (atan 0.5) 1e-14)
  (approx=? (atan (- big) (* 2 big)) (atan -0.5) 1e-14)
  (approx=? (atan tiny (/ tiny 2)) (atan 2.0) 1e-14)
  (approx=? (atan (- tiny) (- (/ tiny 2))) (atan -2.0 -1.0) 1e-14)))
(newline)
