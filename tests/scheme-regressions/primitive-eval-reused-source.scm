(define setting 10)
(defmacro configured () setting)
(define template (list 'lambda '() (list 'configured)))

;; Each evaluation of the template creates an independent procedure.
(define first (primitive-eval template))
(write (first)) (newline)
(set! setting 20)
(define second (primitive-eval template))
(write (second)) (newline)
(write (equal? template '(lambda () (configured)))) (newline)
