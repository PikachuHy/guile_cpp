;; Regression: malformed syntax forms and non-top-level define must raise syntax-error
;; rather than segfaulting or leaking global bindings.
(define (err-key thunk)
  (catch #t thunk (lambda (k . a) k)))

(define r-do1 (err-key (lambda () (eval '(do () ()) (interaction-environment)))))
(define r-do2 (err-key (lambda () (eval '(do 1 (#t)) (interaction-environment)))))
(define r-do3 (err-key (lambda () (eval '(do ((x 1) (x 2)) (#t x)) (interaction-environment)))))
(define r-cond1 (err-key (lambda () (eval '(cond (else . 42)) (interaction-environment)))))
(define r-cond2 (err-key (lambda () (eval '(cond (#t . 42)) (interaction-environment)))))
(define r-begin (err-key (lambda () (eval '(begin 1 . 2) (interaction-environment)))))
(define r-and (err-key (lambda () (eval '(and 1 . 2) (interaction-environment)))))
(define r-or (err-key (lambda () (eval '(or #f . 2) (interaction-environment)))))
(define r-lam (err-key (lambda () (eval '((lambda () 1 . 2)) (interaction-environment)))))
(define r-def (err-key (lambda () (eval '(let ((x 1)) (display "") (define leaked-g 999) leaked-g) (interaction-environment)))))

(write (list r-do1 r-do2 r-do3 r-cond1 r-cond2 r-begin r-and r-or r-lam r-def (defined? 'leaked-g)))
(newline)
