;; A fallback on unary + must preserve the preceding vector mutation exactly once.
(define (tick! counter x)
  (vector-set! counter 0 (+ (vector-ref counter 0) 1))
  (+ x))

(define counter (vector 0))
(do ((i 0 (+ i 1))) ((= i 40))
  (tick! counter 0))

(write (vector-ref counter 0)) (newline)
(write (tick! counter 1/3)) (newline)
(write (vector-ref counter 0)) (newline)
