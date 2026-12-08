;; Review R60: asinh, acosh, $asinh, $acosh, $log, $log10, $sqrt on huge exact
;; bignums and tiny exact fractions whose magnitudes overflow/underflow double.

(define (approx=? a b tol)
  (and (real? a) (real? b) (finite? a) (finite? b)
       (<= (abs (- a b)) tol)))

(define big (expt 2 2000))
(define tiny (/ 1 big))
(define big10 (expt 10 400))
(define tiny10 (/ 1 big10))
(define two1000 (exact->inexact (expt 2 1000)))
(define inv-two1000 (/ 1.0 two1000))
(define ln-2big (* 2001.0 (log 2.0)))

;; 1. asinh / $asinh / acosh / $acosh on huge exact bignums
(write (list
  (approx=? (asinh big) ln-2big 1e-11)
  (approx=? (asinh (- big)) (- ln-2big) 1e-11)
  (approx=? ($asinh big) ln-2big 1e-11)
  (approx=? ($asinh (- big)) (- ln-2big) 1e-11)
  (approx=? (acosh big) ln-2big 1e-11)
  (approx=? ($acosh big) ln-2big 1e-11)))
(newline)

;; 2. $log / $log10 / $sqrt on huge bignums & tiny positive fractions
(write (list
  (approx=? ($log big) (* 2000.0 (log 2.0)) 1e-11)
  (approx=? ($log tiny) (* -2000.0 (log 2.0)) 1e-11)
  (approx=? ($log10 big10) 400.0 1e-11)
  (approx=? ($log10 tiny10) -400.0 1e-11)
  (= ($sqrt big) two1000)
  (= ($sqrt tiny) inv-two1000)))
(newline)
