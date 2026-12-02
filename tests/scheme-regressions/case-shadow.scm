(define memv (lambda args #f))
(define (color x) (case x ((red blue) 'matched) (else 'miss)))
(write (color 'red)) (newline)
(write (color 'red)) (newline)
(write (color 'blue)) (newline)

