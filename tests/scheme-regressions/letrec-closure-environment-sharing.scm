(define factory
  (letrec ((make-readers
            (lambda (unused value)
              (list (lambda () value) (lambda () value)))))
    make-readers))

(define (observe readers)
  (let ((left (car readers)) (right (cadr readers)))
    (local-eval '(set! value 'changed) (procedure-environment left))
    (list (left) (right))))

;; Compiling the factory on its second call must preserve the shared binding.
(write (observe (factory #f 'old))) (newline)
(write (observe (factory #f 'old))) (newline)
