;; Preserve dimensions which cannot be inferred from the printed elements.
(for-each (lambda (array) (write (object->string array)) (newline))
          (list (make-array 0 0 3)
                (make-array 0 '(1 0) '(4 6))
                (make-array 0 2 0 3)))
