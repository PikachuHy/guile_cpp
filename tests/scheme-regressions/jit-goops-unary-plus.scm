(use-modules (oop goops))
(define-class <sample> ())
(define-method (+ (x <sample>)) 73)

(define (store-then-add cell x)
  (vector-set! cell 0 0)
  (+ x))
(define cell (vector 0))
(do ((i 0 (+ i 1))) ((= i 40))
  (store-then-add cell 0))

(write (catch 'wrong-type-arg
         (lambda () (store-then-add cell (make <sample>)))
         (lambda (key . args) key)))
(newline)
