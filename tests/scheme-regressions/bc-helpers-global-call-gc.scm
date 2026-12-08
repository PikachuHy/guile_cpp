;; Review R77: src/bytecode/bc_helpers.cpp & src/eval.cpp
;; 1. Macro expanding solely to empty (begin) inside lambda body must expand ONCE (not twice!)
;; 2. bc_slow_global_call_with_act ScmRootSpan rooting of a0/a1/a2 across sym2var (module binder)
;; 3. bc_prepare_dynamic_set_with_act / bc_prepare_dynamic_body_with_act /
;;    bc_module_ref_with_act / bc_slow_apply_with_act GC rooting & Syntax macro guard

;; 1. Empty-begin macro inside lambda body: previously expanded TWICE (n = 2)!
(define r77-empty-count 0)
(define r77-empty-beg-mac
  (procedure->macro
   (lambda (exp env)
     (set! r77-empty-count (+ r77-empty-count 1))
     '(begin))))

(let ((f (lambda () (r77-empty-beg-mac))))
  (f)
  (write (list 'empty-begin-once r77-empty-count))
  (newline))

;; 2. Module with a custom binder that allocates heavily (triggering minor GC)
;;    while resolving a 3-arg global call (hits bc_slow_global_call_with_act)
(let* ((m (make-module 7 (list (current-module))))
       (target-fn (lambda (a b c) (list (car a) (cdr a) b c))))
  (set-module-binder!
   m
   (lambda (mod sym definep)
     (if (eq? sym 'r77-binder-fn)
         (let loop ((i 0) (acc '()))
           (if (= i 200)
               (make-variable target-fn)
               (loop (+ i 1) (cons (make-string 32 #\z) acc))))
         #f)))
  (let ((res
         (eval '(let ((run (lambda (n)
                             (list
                              (r77-binder-fn
                               (cons (+ n 1) (+ n 2))
                               (string-append "hi-" (number->string n))
                               (vector n (+ n 10)))))))
                  (car (run 7)))
               m)))
    (write (list 'binder-global-call res))
    (newline)))

;; 3. Dynamic generalized set! with macro target & Syntax macro rejection
(define r77-slot-mac
  (procedure->macro
   (lambda (exp env)
     (list 'car (cadr exp)))))

(define r77-syn-mac
  (procedure->syntax
   (lambda (exp env)
     'r77-empty-count)))

(let ((p (cons 1 2)))
  (set! (r77-slot-mac p) (+ 40 2))
  (let ((syn-err (catch #t
                   (lambda () (eval '(set! (r77-syn-mac) 99) (interaction-environment)))
                   (lambda (k . a) (list 'err k)))))
    (write (list 'dyn-set-macro (car p) (cdr p) syn-err r77-empty-count))
    (newline)))
