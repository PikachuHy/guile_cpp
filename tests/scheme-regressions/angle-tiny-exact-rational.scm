;; The two exact rational numbers have opposite signs even though converting
;; either magnitude to a double rounds it to zero.
(define tiny (/ 1 (ash 1 1076)))
(write (list (= (angle tiny) (angle 1))
             (= (angle (- tiny)) (angle -1))))
(newline)
