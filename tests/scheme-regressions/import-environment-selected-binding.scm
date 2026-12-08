(define left (make-leaf-environment))
(define right (make-leaf-environment))
(environment-define left 'name 'left-value)
(environment-define right 'name 'right-value)

;; A conflict handler chooses which environment supplies the binding.
(define (choose env)
  (make-import-environment (list left right)
    (lambda (imported name candidates) env)))
(define (binding env)
  (let ((value (environment-ref env 'name)))
    (if (environment? value) 'environment-object value)))

(write (list (binding (choose left)) (binding (choose right)))) (newline)
