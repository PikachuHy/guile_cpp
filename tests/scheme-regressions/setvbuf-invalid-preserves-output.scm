(define ends (pipe))
(define input (car ends))
(define output (cdr ends))
(setvbuf output _IOFBF)
(display "ab" output)
(write (catch 'out-of-range
         (lambda () (setvbuf output _IOFBF -1) 'accepted)
         (lambda (key . args) key))) (newline)
;; The rejected change must leave the pending output in its original buffer.
(write (pair? (car (select (list input) '() '() 0)))) (newline)
(close-port output)
(close-port input)
