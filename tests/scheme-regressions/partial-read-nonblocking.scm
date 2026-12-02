(use-modules (ice-9 rw))
(define ends (pipe))
(define input (car ends))
(define output (cdr ends))
(define buf (make-string 3 #\_))
(fcntl input F_SETFL (logior (fcntl input F_GETFL) O_NONBLOCK))
(display "a" output)
(force-output output)

;; The writer stays open. A partial read can return the one available byte.
(write (catch 'system-error
         (lambda () (read-string!/partial buf input))
         (lambda (key . args) key))) (newline)
(write buf) (newline)
(close-port output)
(let ((n (read-string!/partial buf input)))
  (write (if (eof-object? n) 'eof-object n)) (newline))
(close-port input)
