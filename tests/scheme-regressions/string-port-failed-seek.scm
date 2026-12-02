(define input (open-input-string "ab"))
(write (peek-char input)) (newline)
(write (catch #t
         (lambda () (seek input -1 SEEK_SET))
         (lambda (key . args) key))) (newline)
(write (read-char input)) (newline)
(close-port input)
