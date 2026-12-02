;; Applying a comparison to a singleton list makes no pairwise comparison.
(define (compare-one proc value)
  (catch #t (lambda () (apply proc (list value)))
         (lambda (key . args) key)))

(write (map (lambda (proc) (compare-one proc 'only)) (list = < <= > >=)))
(newline)
