(define input (open-input-string "abc"))
(write (catch 'wrong-type-arg
         (lambda () (setvbuf input _IOFBF 2) 'accepted)
         (lambda (key . args) key))) (newline)
(close-port input)

(let ((p (open-input-string "abc")))
  (read-char p)
  (write (drain-input p)) (newline)
  (write (eof-object? (read-char p))) (newline)
  (close-port p))
