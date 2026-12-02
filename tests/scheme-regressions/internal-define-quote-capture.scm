(define (read-after-write)
  (let ((x 0))
    ;; This internal definition binds quote throughout the rest of the body.
    (define (quote value) value)
    (let ((read-x (lambda () x)))
      (quote (set! x 1))
      (read-x))))

(write (read-after-write)) (newline)
(write (read-after-write)) (newline)
(write (read-after-write)) (newline)
