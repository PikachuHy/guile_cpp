;; R87: L_CHECK_MACRO must preserve the original expression head in `form'
;; passed to lexically-bound / dynamically-evaluated Syntax, Macro, and
;; MemoizingMacro transformers (only replacing car with the MacroObj for
;; BuiltinMacro), memoizing MemoizingMacro call sites in place per Guile 1.8.8,
;; and rooting form/env across BuiltinMacro compilation.

(define syn (procedure->syntax (lambda (form env) (list 'head (car form) (cdr form)))))
(define mac (procedure->macro (lambda (form env) (list 'quote (list (car form) (cadr form))))))
(define mm1 (procedure->memoizing-macro (lambda (form env) (list 'quote (list 'm1 (car form) (cadr form))))))
(define mm2 (procedure->memoizing-macro (lambda (form env) (list 'quote (list 'm2 (car form) (cadr form))))))

(define (call-syn s) (s 10 20))
(define (call-mac m) (m 30))
(define (call-mm m) (m 42))
(define (call-computed-mac) ((if #t mac syn) 99))
(define (call-builtin-quote q) (q (a b c)))
(define (call-tail-syn s) (s 1 2))

(write (list (syn 10 20)
             (call-syn syn)
             (mac 30)
             (call-mac mac)
             (call-mm mm1)
             (call-mm mm2)
             (call-computed-mac)
             (call-builtin-quote quote)
             (call-tail-syn syn)))
(newline)
