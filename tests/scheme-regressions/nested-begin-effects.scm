(define visited '())
(define (visit n)
  (set! visited (cons n visited))
  n)

(define (run)
  (begin
    (begin (visit 1))
    (visit 2)))

(write (run)) (newline)
(write (run)) (newline)
(write (reverse visited)) (newline)
