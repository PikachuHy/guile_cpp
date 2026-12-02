(define (increment x)
  (define (add-one y) (+ y 1))
  (add-one x))

;; Inspect the source after the procedure has been called and compiled.
(increment 1)
(increment 1)
(let ((source (procedure-source increment)))
  (write
   (catch 'read-error
     (lambda ()
       (and (pair? source)
            (equal? source
                    (call-with-input-string
                     (call-with-output-string (lambda (port) (write source port)))
                     read))))
     (lambda (key . args) key))))
(newline)
