(define (extra-argument text)
  (catch #t
    (lambda () (eval-string text (current-module) 'extra))
    (lambda (key . args) key)))

(write (list (procedure-property eval-string 'arity)
             (extra-argument "1")
             (extra-argument 'not-a-string)))
(newline)
