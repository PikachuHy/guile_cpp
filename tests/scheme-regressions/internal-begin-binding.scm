(define (run)
  (define (begin n) (+ n 100))
  (begin (begin 1)))

(write (run)) (newline)
(write (run)) (newline)
