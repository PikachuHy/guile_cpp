(define period (ash 1 62))

;; The two exact exponents differ modulo four even after the magnitude overflows.
(define (positive-imaginary? n)
  (positive? (imag-part (expt 0+2i n))))

(write (list (positive-imaginary? (+ period 1))
             (positive-imaginary? (+ period 3))))
(newline)
