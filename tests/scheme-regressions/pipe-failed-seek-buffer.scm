(define ends (pipe))
(define input (car ends))
(setvbuf input _IOFBF)
(display "ab" (cdr ends))
(close-port (cdr ends))

(write (read-char input)) (newline)
(write (catch 'system-error
         (lambda () (seek input 0 SEEK_SET))
         (lambda (key . args) key))) (newline)
(let ((c (read-char input)))
  (write (if (eof-object? c) 'eof c)) (newline))
(close-port input)
