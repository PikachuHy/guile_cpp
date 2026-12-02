(define ends (pipe))
(define input (car ends))
(define output (cdr ends))

(display "ab" output)
(force-output output)
(write (read-char input)) (newline)
(write (char-ready? input)) (newline)
;; Keep the writer open during select so EOF cannot make the descriptor ready.
(write (length (car (select (list input) '() '() 0)))) (newline)
(close-port output)
(write (read-char input)) (newline)
(close-port input)
