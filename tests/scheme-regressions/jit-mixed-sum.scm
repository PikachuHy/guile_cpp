;; The first two exact integers sum to 1 before the inexact operand is added.
(define (sum3 a b c) (+ a b c))
(do ((i 0 (+ i 1))) ((= i 40))
  (sum3 1 2 3))

(write (sum3 9007199254740993 -9007199254740992 0.5)) (newline)
