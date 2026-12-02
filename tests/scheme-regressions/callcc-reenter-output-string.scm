;; Same as callcc-reenter-sort, through call-with-output-string.
(define (run)
  (let ((k #f) (n 0))
    (let ((r (call-with-output-string
               (lambda (p)
                 (display "a" p)
                 (call/cc (lambda (c) (set! k c)))
                 (display "b" p)))))
      (set! n (+ n 1))
      (if (< n 2) (k #f))
      (list n r))))
(write (run)) (newline)
(write 'end) (newline)
