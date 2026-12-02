(define expansions 0)
(defmacro define-serial (name)
  (set! expansions (+ expansions 1))
  (list 'define name expansions))

(define (serial)
  (define-serial id)
  id)

(let* ((first (serial)) (second (serial)) (third (serial)))
  (write (list first second third)) (newline))
