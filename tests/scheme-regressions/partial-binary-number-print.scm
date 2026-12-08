;; Distinct positive powers of two each need one nonzero significand digit.
(define x (exact->inexact (/ 1 (ash 1 60))))
(define small (number->string x 2))
(define twice-small (number->string (* 2 x) 2))
(write (list (and (memv #\1 (string->list small)) #t)
             (and (memv #\1 (string->list twice-small)) #t)
             (string=? small twice-small)))
(newline)
