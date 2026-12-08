(define (make-readers value)
  (list (lambda () value) (lambda () value)))

(define (observe readers)
  (let* ((left (car readers))
         (right (cadr readers))
         (first-view (procedure-environment left))
         (second-view (procedure-environment left)))
    (local-eval '(set! value 'edited) first-view)
    (list (left) (right) (local-eval 'value second-view))))

(write (observe (make-readers 'before))) (newline)
(write (observe (make-readers 'before))) (newline)
