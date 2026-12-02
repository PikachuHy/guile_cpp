(define available 0)
(define p (make-soft-port (vector #f #f #f (lambda () #\x) #f
                                  (lambda () available)) "r"))
(write (char-ready? p)) (newline)
(set! available 1)
(write (char-ready? p)) (newline)
(close-port p)

;; A malformed read-hook result should be distinguishable from a real EOF.
(define q (make-soft-port (vector #f #f #f (lambda () 17) #f) "r"))
(write (catch 'wrong-type-arg
         (lambda () (let ((c (read-char q))) (if (eof-object? c) 'eof c)))
         (lambda (key . args) key))) (newline)
(close-port q)
