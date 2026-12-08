(define (make-reader value unused)
  (lambda (update)
    (if update (set! value update))
    value))

(define (observe reader)
  (let* ((env (procedure-environment reader))
         (outer (catch 'unbound-variable
                  (lambda () (local-eval 'unused env))
                  (lambda args 'missing))))
    (local-eval '(set! value 'updated) env)
    (let ((from-reader (reader #f)))
      (reader 'restored)
      (list outer from-reader (local-eval 'value env)))))

;; The same lexical frame should be visible in cold and compiled closures.
(write (observe (make-reader 'initial 'outer))) (newline)
(write (observe (make-reader 'initial 'outer))) (newline)
