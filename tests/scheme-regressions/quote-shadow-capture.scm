;; The local quote is a procedure, so its argument mutates the captured x.
(define (read-after-write)
  (let ((x 0) (quote (lambda (value) value)))
    (let ((get-x (lambda () x)))
      (quote (set! x 1))
      (get-x))))

;; Separate calls make the cold and warm results observable in order.
(write (read-after-write)) (newline)
(write (read-after-write)) (newline)
(write (read-after-write)) (newline)
