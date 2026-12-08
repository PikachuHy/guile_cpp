;; Guile 1.8 permits passing its built-in conditional as a macro value.
(define (select operator)
  (operator #t 'selected unbound-operand))

(write (catch #t
         (lambda () (select if))
         (lambda (key . args) key)))
(newline)
