(define left (make-leaf-environment))
(define right (make-leaf-environment))
(define fallback (make-leaf-environment))
(environment-define left 'x 'left)
(environment-define right 'x 'right)
(environment-define fallback 'x 'fallback)
(define local (make-import-environment (list left right) (lambda args #f)))
(define outer (make-eval-environment local fallback))

;; The unresolved local binding shadows the same name in the fallback.
(define (result thunk)
  (catch #t
    (lambda ()
      (let ((v (thunk))) (if (unspecified? v) 'unspecified v)))
    (lambda (key . args) key)))

(write (list (environment-bound? outer 'x)
             (result (lambda () (environment-ref outer 'x))))) (newline)
(write (result (lambda () (environment-set! outer 'x 'changed) 'updated))) (newline)
(write (list (environment-ref left 'x) (environment-ref right 'x)
             (environment-ref fallback 'x))) (newline)
