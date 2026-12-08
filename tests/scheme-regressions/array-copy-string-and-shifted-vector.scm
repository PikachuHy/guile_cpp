(define (copy-into source target)
  (let ((status (catch #t
                  (lambda () (array-copy! source target) 'copied)
                  (lambda (key . args) key))))
    (list status (array->list target))))

;; A string and an ordinary rank-one vector of characters are both
;; generalized vectors here. Copy in both directions.
(write (copy-into "AB" (make-array #\o '(2 3)))) (newline)
(let ((source (make-array #\A '(2 3))))
  (array-set! source #\B 3)
  (write (copy-into source (make-string 2 #\o))) (newline))
