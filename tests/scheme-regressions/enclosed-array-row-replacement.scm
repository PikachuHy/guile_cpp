(write
 (catch #t
   (lambda ()
     (let* ((matrix (list->array 2 '((a b) (c d))))
            (rows (enclose-array matrix 1))
            (first-row (array-ref rows 0)))
       ;; Editing a member of a row changes the matrix.
       (array-set! first-row 'edited 1)
       ;; The enclosing array itself does not permit replacing a row.
       (let ((status (catch #t
                       (lambda () (array-set! rows '(replacement) 0) 'accepted)
                       (lambda (key . args) key))))
         (list (array-ref matrix 0 1) status (array? (array-ref rows 0))))))
   (lambda (key . args) key)))
(newline)
