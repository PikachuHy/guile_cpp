(define (view bounds)
  (write (catch #t
           (lambda () (array->list (make-shared-array #(a b c) list bounds)))
           (lambda (key . args) key)))
  (newline))
(view '(0 1))
;; A bad origin and an extent beyond the source have distinct exception keys.
(view '(-1 1))
(view '(0 3))
