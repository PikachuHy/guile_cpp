(use-modules (oop goops))
(define (leaf x) (+ x 1))
(define-class <sample> ())
(define-method (+ (x <sample>))
  (set! leaf (lambda (x) (+ x 10)))
  73)

(define (caller cell x)
  (vector-set! cell 0 0)
  (+ x)
  (leaf 2))
(define cell (vector 0))
(do ((i 0 (+ i 1))) ((= i 40))
  (caller cell 0))

;; Both calls to leaf occur after the method changes its binding.
(write (caller cell (make <sample>))) (newline)
(write (leaf 2)) (newline)
