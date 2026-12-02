(define append (lambda args '(custom-append)))
(define (wrap items) `(start ,@items end))
(write (wrap '(a b))) (newline)
(write (wrap '(a b))) (newline)

