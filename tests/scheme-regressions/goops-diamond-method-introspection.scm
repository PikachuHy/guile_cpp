(use-modules (oop goops))

(define-generic origin)
(define left (make-extended-generic origin 'left))
(define right (make-extended-generic origin 'right))
(define joined (make-extended-generic (list left right) 'joined))
(define-method (joined (x <integer>)) 'leaf)

(write (map (lambda (gf) (length (generic-function-methods gf)))
            (list origin left right joined)))
(newline)
