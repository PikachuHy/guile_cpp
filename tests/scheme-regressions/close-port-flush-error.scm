;; This test has its own process. Ignore SIGPIPE so close can report EPIPE.
(sigaction SIGPIPE SIG_IGN)
(define ends (pipe))
(define output (cdr ends))
(setvbuf output _IOFBF)
(close-port (car ends))

;; The short write should succeed in the buffer. Closing must report the
;; error when it tries to flush to the pipe with no reader.
(display "ab" output)
(write 'buffered) (newline)
(write (catch 'system-error
         (lambda () (close-port output))
         (lambda (key . args) key)))
(newline)
