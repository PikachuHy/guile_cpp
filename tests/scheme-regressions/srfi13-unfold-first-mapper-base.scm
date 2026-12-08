(use-modules (srfi srfi-13))

(define (build unfold)
  (let ((base (string-copy "A")))
    (unfold zero?
            (lambda (n)
              (string-set! base 0 #\B)
              #\x)
            (lambda (n) (- n 1))
            1 base)))

(write (map build (list string-unfold string-unfold-right)))
(newline)
