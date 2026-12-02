(defmacro adjust (x) 100)
(defmacro define-local (name)
  (list 'define (list name 'x) '(+ x 1)))

(define (run x)
  (define-local adjust)
  (adjust x))

(write (run 4)) (newline)
(write (run 4)) (newline)
