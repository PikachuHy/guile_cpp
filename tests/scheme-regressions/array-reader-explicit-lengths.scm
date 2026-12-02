(define (shape text)
  (write (catch #t
           (lambda () (array-dimensions (call-with-input-string text read)))
           (lambda (key . args) key)))
  (newline))
(shape "#1:2(a b)")
(shape "#1:2(a)")
;; An empty first dimension prevents the body from encoding the second size.
(shape "#2:0:3()")
(shape "#2@1:0@4:3()")
