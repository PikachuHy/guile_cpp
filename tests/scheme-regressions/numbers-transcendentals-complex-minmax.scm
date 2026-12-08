;; Campaign 2 Audit (H1-H9): Numbers, Transcendentals, Complex Expt, String->Number, Min/Max

(use-modules (oop goops))

(define (catch-key thunk)
  (catch #t
    (lambda () (list 'ok (thunk)))
    (lambda (k . args) (list 'err k))))

;; H1: Variadic =, <, <=, >, >= validate ALL trailing arguments even when GOOPS generic is attached
(define-class <h1-box> () (v #:init-keyword #:v #:accessor h1-v))
(define-method (= (a <h1-box>) (b <h1-box>)) (= (h1-v a) (h1-v b)))
(define-method (< (a <h1-box>) (b <h1-box>)) (< (h1-v a) (h1-v b)))
(define h1-res
  (list
    (car (catch-key (lambda () (= 1 2 'bad))))
    (car (catch-key (lambda () (< 2 1 'bad))))
    (car (catch-key (lambda () (= (make <h1-box> #:v 1) (make <h1-box> #:v 2) 'bad))))
    (= (make <h1-box> #:v 5) (make <h1-box> #:v 5))
    (< (make <h1-box> #:v 1) (make <h1-box> #:v 2) (make <h1-box> #:v 3))))

;; H2: log, log10, atan on subnormal exact fractions preserve full 53-bit precision
(define h2-res
  (let* ((f1 (/ 3 (ash 1 1075)))
         (f2 (/ 1 (ash 1 1074)))
         (l1 (log f1))
         (l10 (log10 f1))
         (at (atan f1 f2)))
    (list
      (< (abs (- l1 (- (log 3.0) (* 1075.0 (log 2.0))))) 1e-11)
      (< (abs (- l10 (- (log10 3.0) (* 1075.0 (log10 2.0))))) 1e-11)
      (< (abs (- at (atan 1.5 1.0))) 1e-12))))

;; H4: exp on complex real-infinities with finite imag (avoids +inf*sin(0)=NaN) while honoring Guile 1.8.8 0^(1+1i)=+nan.0+nan.0i
(define h4-res
  (list
    (= (exp (make-rectangular +inf.0 0.0)) +inf.0)
    (= (exp (make-rectangular -inf.0 1.0)) 0.0)))

;; H5: integer-expt on pure-imaginary overflow and diagonal bignum exponents
(define h5-res
  (let ((z1 (integer-expt 0+2i 1025))
        (z2 (integer-expt 0+2i 1027))
        (z3 (integer-expt 1+1i (ash 1 62))))
    (list
      (and (= (real-part z1) 0.0) (= (imag-part z1) +inf.0))
      (and (= (real-part z2) 0.0) (= (imag-part z2) -inf.0))
      (and (real? z3) (= z3 +inf.0)))))

;; H6: string->number overflowing decimal exponent honors GNU Guile 1.8.8 out-of-range spec lock
(define h6-res
  (list
    (catch 'out-of-range (lambda () (string->number "1e400")) (lambda (k . a) #t))
    (catch 'out-of-range (lambda () (string->number "-1e400")) (lambda (k . a) #t))
    (catch 'out-of-range (lambda () (string->number "12.13e141414")) (lambda (k . a) #t))))

;; H7: min and max signed-zero tie-breaking matches GNU Guile 1.8.8 spec lock
(define h7-res
  (list
    (number->string (min 0.0 -0.0))
    (number->string (min -0.0 0.0))
    (number->string (max 0.0 -0.0))
    (number->string (max -0.0 0.0))))

;; H8: string->number on "-0+0i", "-0+1i", "-0@0" honors GNU Guile 1.8.8 spec lock (+0.0)
(define h8-res
  (list
    (number->string (string->number "-0+0i"))
    (number->string (real-part (string->number "-0+1i")))
    (number->string (string->number "-0@0"))))

;; H9: (make-polar 0 <huge-exact-bignum>) returns exact 0 (not NaN)
(define h9-res
  (let ((r (make-polar 0 (ash 1 2000))))
    (list (exact? r) (= r 0))))

(write (list h1-res h2-res h4-res h5-res h6-res h7-res h8-res h9-res))
(newline)
