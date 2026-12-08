;; The matrices have two rows and one column. Which rows the matrices
;; cover matters when array-copy! matches the dimensions.
(define (copy-rows destination-rows)
  (let ((source (make-array 'source '(2 3) 1))
        (target (make-array 'unchanged destination-rows 1)))
    (let ((status (catch #t
                    (lambda () (array-copy! source target) 'copied)
                    (lambda (key . args) key))))
      (list status (array->list target)))))

(write (copy-rows '(2 3))) (newline)
(write (copy-rows '(7 8))) (newline)
