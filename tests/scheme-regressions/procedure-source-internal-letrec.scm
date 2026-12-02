(define (add-one x)
  (define (step y) (+ y 1))
  (step x))

(add-one 1)
(let ((source (procedure-source add-one)))
  (write (equal? source
                 '(lambda (x) (letrec ((step (lambda (y) (+ y 1)))) (step x)))))
  (newline))
