;; Review R57: string->number edge cases:
;; 1. #e rectangular/polar complex with tiny non-zero exact imag/angle must NOT
;;    silently drop the imaginary part when scm_to_double underflows to 0.0
;; 2. #i-0, -0#, #i-0/5, #i-0+0i must preserve -0.0 sign

(define (neg-zero? x)
  (and (real? x) (inexact? x) (= x 0.0) (< (/ 1.0 x) 0.0)))

(define (try-s2n s)
  (catch #t (lambda () (string->number s)) (lambda (k . a) k)))

;; 1. #e with tiny non-zero exact imaginary part or angle -> wrong-type-arg (not 1!)
(define tiny-frac-imag
  (string-append "#e1+1/" (number->string (expt 10 350)) "i"))

(write (list
  (try-s2n "#e1+1e-400i")
  (try-s2n tiny-frac-imag)
  (try-s2n "#e1@1e-400")
  (equal? (try-s2n "#e0@1") 0)
  (equal? (try-s2n "#e0@1e-400") 0)
  (equal? (try-s2n "#e1+0.0i") 1)
  (equal? (try-s2n "#e1+0e-400i") 1)))
(newline)

;; 2. Negative zero preservation in #i and '#' wildcard integers/fractions
(write (list
  (neg-zero? (string->number "#i-0"))
  (neg-zero? (string->number "-0#"))
  (neg-zero? (string->number "#i-0/5"))
  (neg-zero? (string->number "-0#/5"))
  (neg-zero? (string->number "#i-0+0i"))))
(newline)
