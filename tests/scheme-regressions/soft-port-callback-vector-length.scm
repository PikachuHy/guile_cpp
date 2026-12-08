(define (try size)
  (catch #t
    (lambda ()
      (let ((port (make-soft-port (make-vector size #f) "w")))
        (close-port port)
        'accepted))
    (lambda (key . args) key)))
(write (map try '(4 5 6 7)))
(newline)
