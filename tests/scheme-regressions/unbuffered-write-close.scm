;; With buffering disabled, the failing write reports EPIPE immediately.
;; Closing the port afterwards should have no byte left to flush.
(sigaction SIGPIPE SIG_IGN)
(define ends (pipe))
(define output (cdr ends))
(setvbuf output _IONBF)
(close-port (car ends))

(write (catch 'system-error
         (lambda () (write-char #\x output) 'written)
         (lambda (key . args) key))) (newline)
(write (catch 'system-error
         (lambda () (close-port output))
         (lambda (key . args) key))) (newline)
