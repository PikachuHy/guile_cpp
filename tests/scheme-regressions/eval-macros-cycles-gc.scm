;; Review R74: src/eval.cpp cyclic macro-produced @bind / desugar_define /
;; transform_internal_defines infinite loops + copy_tree_preserving_source_props /
;; memoize_macro_in_place / start-stack GC rooting

(define (err-key thunk)
  (catch #t (lambda () (list 'ok (thunk))) (lambda (k . a) (list 'err k))))

(define r74-x 10)

;; 1. Macro returning cyclic @bind bindings -> previously infinite loop / OOM!
(define cyc-bind-mac
  (procedure->macro
   (lambda (exp env)
     (let ((b (list '(r74-x 20))))
       (set-cdr! b b)
       (list '@bind b 'r74-x)))))

;; 2. Macro returning cyclic curried define target inside lambda body -> infinite loop / OOM!
(define cyc-def-mac
  (procedure->macro
   (lambda (exp env)
     (let ((t (list 'f)))
       (set-car! t t)
       (list 'define t 1)))))

;; 3. Macro returning cyclic internal begin inside lambda body -> infinite loop / OOM!
(define cyc-beg-mac
  (procedure->macro
   (lambda (exp env)
     (let ((b (list '(define z 1))))
       (set-cdr! b b)
       (cons 'begin b)))))

(let ((e1 (err-key (lambda () (eval '(cyc-bind-mac) (interaction-environment)))))
      (e2 (err-key (lambda () ((eval '(lambda () (cyc-def-mac) 0) (interaction-environment))))))
      (e3 (err-key (lambda () ((eval '(lambda () (cyc-beg-mac) 0) (interaction-environment)))))))
  (write (list 'cyclic-macro-syntax e1 e2 e3))
  (newline))

;; 4. copy_tree_preserving_source_props (nested vectors & pairs), atomic memoizing macro,
;;    @bind, and start-stack under GC zeal
(define r74-atom-count 0)
(define r74-atom-mac
  (procedure->memoizing-macro
   (lambda (exp env)
     (set! r74-atom-count (+ r74-atom-count 1))
     42)))

(let* ((tree-res (primitive-eval
                  '(list (quote #(1 2 #(3 4 5) (6 7 8)))
                         (+ 1 2 3 4 5 6 7 8 9 10))))
       (f (lambda () (r74-atom-mac 1 2 3)))
       (a1 (f))
       (a2 (f))
       (b-res (@bind ((r74-x 99)) (list r74-x)))
       (s-res (start-stack 'r74-id (stack-id #t))))
  (write (list 'gc-tree-macro tree-res a1 a2 r74-atom-count b-res r74-x s-res))
  (newline))
