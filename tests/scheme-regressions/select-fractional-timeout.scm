(define ends (pipe))
(define input (car ends))
(display "x" (cdr ends))
(close-port (cdr ends))
;; The descriptor is already readable, so the result is independent of timing.
(write (catch 'wrong-type-arg
         (lambda () (equal? (select (list input) '() '() 0.125)
                            (list (list input) '() '())))
         (lambda (key . args) key))) (newline)
(close-port input)
