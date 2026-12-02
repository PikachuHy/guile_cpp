;; A reciprocal exposes which sign min and max kept when the values tie.
(define (zero-signs proc)
  (map (lambda (z) (negative? (/ 1.0 (apply proc z))))
       (list (list 0.0 -0.0) (list -0.0 0.0))))
(write (list (zero-signs min) (zero-signs max)))
(newline)
