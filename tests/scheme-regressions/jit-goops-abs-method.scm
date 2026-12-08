(use-modules (oop goops))
(define-class <distance> ())
(define-method (abs (x <distance>)) 'distance)
(define sample (make <distance>))

(define (measured-abs counter x)
  (vector-set! counter 0 (+ 1 (vector-ref counter 0)))
  (abs x))

(define counter (vector 0))
(write (abs sample)) (newline)
(do ((i 0 (+ i 1))) ((= i 40)) (measured-abs counter -2))
(write (catch #t
         (lambda () (measured-abs counter sample))
         (lambda (key . args) key))) (newline)
(write (vector-ref counter 0)) (newline)
