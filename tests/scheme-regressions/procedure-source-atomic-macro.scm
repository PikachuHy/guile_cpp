(defmacro literal () 42)
(define (run) (literal))
(write (run)) (newline)
(let ((source (procedure-source run)))
  (write (catch 'read-error
           (lambda ()
             (equal? source
                     (call-with-input-string (object->string source) read)))
           (lambda (key . args) key)))
  (newline))
