;; Trailing dimensions still have well-defined strides in an empty array.
(for-each (lambda (shape)
            (write (shared-array-increments (apply make-array 'x shape)))
            (newline))
          '((2 0 3) (0 3 2) (2 3 0) (2 3 4)))
