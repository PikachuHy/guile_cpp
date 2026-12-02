(define original (string (integer->char 0) #\7))
(define encoded (call-with-output-string (lambda (port) (write original port))))
(define decoded (call-with-input-string encoded read))
(write (map char->integer (string->list decoded)))
(newline)

