;; Regression test for Rounds 26-31 (Bytecode Compiler, Escape Analysis & Runtime):
;; - B3.1: OP_CHECK_MACRO captures unreferenced enclosing parent bindings
;; - B3.2: Dynamic OP_CHECK_MACRO returning a closure that mutates sibling local
;; - B3.3: Function-style internal (define (helper) x) boxes enclosing locals
;; - B3.4: Non-inlined named let boxes enclosing locals
;; - B3.5: is_param_call_only with formal shadowing `quote` & dynamic macro param
;; - B3.6: Reified outer_env mutable binding does not poison call_only_arg_mask
;; - B3.7: Escape-only call/cc eliding dynamic-wind detects module-local shadowing
;; - B3.8: HOF cold fallback closure & do result clauses with internal define
;; - B3.9: Inlined named let with inner lambda preserves loop binding in procedure-environment

;; B3.1
(define b31-grab-x (procedure->macro (lambda (exp env) 'x)))
(define (b31-outer x) (lambda (m) (m)))
(define b31-res ((b31-outer 42) b31-grab-x))

;; B3.2
(define b32-make-setter (procedure->macro (lambda (exp env) '(lambda () (set! y 99)))))
(define (b32-f mac)
  (let ((y 10))
    (let ((setter (mac)))
      (setter)
      y)))
(define b32-res (b32-f b32-make-setter))

;; B3.3
(define (b33-test)
  (let ((x 10))
    (define (helper) x)
    (local-eval '(set! x 99) (procedure-environment helper))
    (list x (helper))))
(define b33-res (b33-test))

;; B3.4
(define (b34-make-f)
  (let ((x 10))
    (let loop ((n 0))
      (if (= n 0) loop (loop (- n 1))))))
(define b34-res
  (let ((f (b34-make-f)))
    (local-eval '(set! x 99) (procedure-environment f))
    (local-eval 'x (procedure-environment f))))

;; B3.5 (1: formal shadowing quote; 2: dynamic macro param)
(define b35-res1
  (let ((x 42))
    (letrec ((f (lambda (quote k)
                  (if #f (k) (quote k)))))
      (let ((leaked (f (lambda (v) v) (lambda () 0))))
        (local-eval 'x (procedure-environment leaked))))))

(define b35-grab-k (procedure->macro (lambda (e env) 'k)))
(define b35-res2
  (let ((x 42))
    (letrec ((f (lambda (m k) (if #f (k) (m)))))
      (let ((leaked (f b35-grab-k (lambda () 0))))
        (local-eval 'x (procedure-environment leaked))))))

;; B3.6: Mutable outer_env binding
(define b36-res
  (let ((env (let ((x 10))
               (letrec ((f (lambda (k) (if #f (f k) (k)))))
                 (the-environment)))))
    (local-eval '(f (lambda () 0)) env)
    (let ((g (local-eval '(lambda () (f (lambda () 42))) env)))
      (local-eval '(set! f (lambda (k) k)) env)
      (local-eval 'x (procedure-environment (g))))))

;; B3.7: Module-local shadowing of dynamic-wind inside escape-only call/cc
(define b37-res
  (let ((m (make-module 31 (list (current-module)))))
    (eval '(define (f)
             (call/cc (lambda (k)
                        (dynamic-wind (lambda () 'a)
                                      (lambda () (k 42))
                                      (lambda () 'b)))))
          m)
    (let ((r1 (eval '(f) m)))
      (eval '(define (dynamic-wind b t a) 'shadowed) m)
      (list r1 (eval '(f) m)))))

;; B3.8: HOF cold fallback closure
(define (b38-test y)
  (let ((x 10))
    (for-each (lambda (e) (+ x e)) y)
    x))
(define b38-res
  (let ((orig for-each))
    (set! for-each (lambda (fn lst)
                     (local-eval '(set! x 99) (procedure-environment fn))))
    (let ((res (b38-test '(1))))
      (set! for-each orig)
      res)))

;; B3.9: Named let with inner lambda preserves loop binding
(define b39-res
  (let loop ((n 0))
    (if (= n 0)
        (let ((f (lambda () n)))
          (local-eval '(procedure? loop) (procedure-environment f)))
        (loop (- n 1)))))

(write (list b31-res b32-res b33-res b34-res b35-res1 b35-res2 b36-res b37-res b38-res b39-res))
(newline)
