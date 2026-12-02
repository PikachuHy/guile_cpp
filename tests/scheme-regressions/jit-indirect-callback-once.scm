;; Warm the mutating callback before defining its caller.
(define (tick! counter)
  (vector-set! counter 0 (+ (vector-ref counter 0) 1)))
(define counter (vector 0))
(do ((i 0 (+ i 1))) ((= i 40))
  (tick! counter))

(define (call-then-add callback counter x)
  (callback counter)
  (+ x))
(do ((i 0 (+ i 1))) ((= i 40))
  (call-then-add tick! counter 0))

(write (vector-ref counter 0)) (newline)
(write (call-then-add tick! counter 1/3)) (newline)
(write (vector-ref counter 0)) (newline)
