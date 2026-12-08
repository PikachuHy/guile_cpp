;; R86: Fast-builtin symbol aliasing & module rebinding invalidation.
;; 1. Aliasing a fast-builtin symbol (e.g. `+') to a different fast-builtin
;;    VariableObj (e.g. `-') via `module-add!' must invalidate compiled fast ops.
;; 2. Aliasing a custom symbol (e.g. `my-plus') to `+'s VariableObj and then
;;    redefining `my-plus' must honor the new definition in compiled closures.

(define-module (r86-m1))
(define (calc1 a b) (+ a b))
(define r1-before (calc1 10 3))
;; Warm up JIT as well.
(do ((i 0 (+ i 1))) ((= i 64)) (calc1 i 1))
(module-add! (current-module) '+ (module-variable (resolve-module '(guile)) '-))
(define r1-after (calc1 10 3))

(define-module (r86-m2))
(module-add! (current-module) 'my-plus (module-variable (resolve-module '(guile)) '+))
(define (calc2 a b) (my-plus a b))
(define r2-before (calc2 10 3))
(do ((i 0 (+ i 1))) ((= i 64)) (calc2 i 1))
(module-add! (current-module) 'my-plus (make-variable *))
(define r2-after (calc2 10 3))

;; 3. Aliasing `+' to `-' BEFORE compiling a function must also honor `-'.
(define-module (r86-m3))
(module-add! (current-module) '+ (module-variable (resolve-module '(guile)) '-))
(define (calc3 a b) (+ a b))
(define r3-before (calc3 10 3))
(module-add! (current-module) '+ (make-variable *))
(define r3-after (calc3 10 3))

(write (list (@@ (r86-m1) r1-before) (@@ (r86-m1) r1-after)
             (@@ (r86-m2) r2-before) (@@ (r86-m2) r2-after)
             (@@ (r86-m3) r3-before) (@@ (r86-m3) r3-after)))
(newline)
