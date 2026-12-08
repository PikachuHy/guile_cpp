(use-modules (oop goops))
(define calls 0)
(define-method (eqv? (left <number>) (right <number>))
  (set! calls (+ 1 calls))
  #t)

;; GNU Guile decides numeric equality before generic method dispatch.
(write (map (lambda (x y) (eqv? x y))
            '(1 1 2.0 3/2) '(1 1.0 3.0 5/2))) (newline)
(write calls) (newline)
