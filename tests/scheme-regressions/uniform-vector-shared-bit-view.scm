;; A strided view still exposes its bits through the array API.
(define bits (bitvector #t #f #t #f))
(define view (make-shared-array bits (lambda (i) (list (* i 2))) 2))

(write (list (array->list view) (uniform-vector? view)
             (catch #t (lambda () (uniform-vector-length view))
                    (lambda (key . args) key))))
(newline)
