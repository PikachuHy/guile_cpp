(use-modules (srfi srfi-1))

(let ((input (list 1 2 3)) (seen '()))
  (let ((groups
         (call-with-values
             (lambda ()
               (partition (lambda (n)
                            (set! seen (cons n seen))
                            (if (= n 1) (set-car! input 0))
                            (odd? n))
                          input))
           list)))
    ;; Observe the elements classified by the predicate and the resulting lists.
    (write (list (reverse seen) groups input))
    (newline)))
