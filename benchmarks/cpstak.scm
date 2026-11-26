; cpstak -- Gabriel benchmark: the same call graph written in continuation-passing style.
; Sized like tak: Chez must spend well over its startup here for the ratio to mean anything.
(define (cpstak x y z)
  (letrec ((takl (lambda (x y z k)
                   (if (not (< y x))
                       (k z)
                       (takl (- x 1) y z
                             (lambda (v1)
                               (takl (- y 1) z x
                                     (lambda (v2)
                                       (takl (- z 1) x y
                                             (lambda (v3)
                                               (takl v1 v2 v3 k)))))))))))
    (takl x y z (lambda (v) v))))
(display (cpstak 29 20 10)) (newline)
