(use-modules (oop goops))
(define-class <sample> ())
(define x (make <sample>))
(define-method (< (a <sample>) (b <sample>)) 'before)
(define-method (= (a <sample>) (b <sample>)) 'equal)

;; A binary comparison exposes the value returned by its method.
;; A chain of comparisons combines those values into a boolean.
(write (list (< x x) (= x x) (< x x x) (= x x x)))
(newline)
