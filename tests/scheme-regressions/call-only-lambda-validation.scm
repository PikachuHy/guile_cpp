;; R89: Call-only lambda arguments (`call_only_arg_mask` optimization in
;; bc_compiler.cpp) must still validate formals and body via BSyn::Lambda
;; (raising `syntax-error` for duplicate formals, non-symbol formals,
;; improper/missing bodies, and dotted duplicate rest formals).

(define (catch-key thunk)
  (catch #t
    thunk
    (lambda (key . args) key)))

;; 1. Duplicate formal parameter in call-only lambda argument.
(write (catch-key
        (lambda ()
          (eval '(letrec ((f (lambda (g) (g 1 2))))
                   (f (lambda (x x) x)))
                (interaction-environment)))))
(newline)

;; 2. Duplicate dotted rest formal parameter in call-only lambda argument.
(write (catch-key
        (lambda ()
          (eval '(letrec ((f (lambda (g) (g 1 2))))
                   (f (lambda (x . x) x)))
                (interaction-environment)))))
(newline)

;; 3. Non-symbol formal parameter in call-only lambda argument (must be syntax-error, not misc-error).
(write (catch-key
        (lambda ()
          (eval '(letrec ((f (lambda (g) (g 1))))
                   (f (lambda (1) 2)))
                (interaction-environment)))))
(newline)

;; 4. Non-symbol dotted rest formal in call-only lambda argument.
(write (catch-key
        (lambda ()
          (eval '(letrec ((f (lambda (g) (g 1))))
                   (f (lambda (x . 1) x)))
                (interaction-environment)))))
(newline)

;; 5. Improper body list in call-only lambda argument (must fail at lambda eval, even if uncalled).
(write (catch-key
        (lambda ()
          (eval '(letrec ((f (lambda (g) (if #f (g 1) 'no-call))))
                   (f (lambda (x) 1 . 2)))
                (interaction-environment)))))
(newline)

;; 6. Valid call-only lambda still works properly.
(write (letrec ((f (lambda (g) (g 10 20))))
         (f (lambda (a b) (+ a b)))))
(newline)
