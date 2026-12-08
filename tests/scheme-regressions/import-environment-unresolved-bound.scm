;; Both imports still bind name when the conflict handler declines to choose.
(define left (make-leaf-environment))
(define right (make-leaf-environment))
(environment-define left 'name 'left-value)
(environment-define right 'name 'right-value)
(environment-define left 'unique 'only-value)
(define imports
  (make-import-environment (list left right)
    (lambda (env symbol candidates) #f)))

(write (map (lambda (key) (environment-bound? imports key))
            '(unique name missing)))
(newline)
