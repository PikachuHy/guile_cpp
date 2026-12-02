(define ends (pipe))
(close-port (cdr ends))
(define (poll seconds microseconds)
  (write (catch #t
           (lambda () (select (list (car ends)) '() '() seconds microseconds) 'ready)
           (lambda (key . args) key))) (newline))
;; With a separate microsecond field, the seconds field must be an integer.
(poll 0 500)
(poll 0.5 500)
(poll 0 -1)
(close-port (car ends))
