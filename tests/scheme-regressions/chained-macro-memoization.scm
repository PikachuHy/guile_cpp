(define setting 'first)
(defmacro inner () (list 'quote setting))
(defmacro outer () (list 'inner))
(define (read-setting) (outer))

;; The expansion of this call goes through two memoizing transformers.
(write (read-setting)) (newline)
(set! setting 'second)
(write (read-setting)) (newline)
