;; Review R66: src/goops.cpp %invalidate-method-cache!, clear_method_cache,
;; goops_make_method_cache, and goops_gf_methods safety & GC rooting
;; 1. %invalidate-method-cache! must survive cyclic used-by / extended-by lists
;;    and ignore non-generic entries in used-by (not crash or hang!)
;; 2. Extended generic dispatch + %invalidate-method-cache! + generic-function-methods
;;    under heavy GC (stable data_id visited set & HandleScope rooting)

(use-modules (oop goops))

(define invalidate-cache! (@@ (oop goops) %invalidate-method-cache!))

;; 1. Cyclic used-by and non-generic entry in used-by must not crash or hang
(define-generic g-base)
(define-method (g-base (x <integer>)) (+ x 1))
(define r1 (g-base 10))
(let* ((c (cons 'not-a-generic '())))
  (set-cdr! c c)
  (slot-set! g-base 'used-by c)
  (invalidate-cache! g-base)
  ;; Re-dispatch after invalidation
  (let ((r2 (g-base 20)))
    (write (list 'used-by-cycle r1 r2))
    (newline)))

;; 2. Extended generics + method addition + cache invalidation + generic-function-methods
(define-generic g-a)
(define-method (g-a (x <integer>)) (* x 2))
(define-generic g-b)
(define-method (g-b (x <string>)) (string-length x))
(define g-ext (make <extended-generic> #:name 'g-ext #:extends (list g-a g-b)))
(define-method (g-ext (x <symbol>)) (symbol->string x))

(let* ((m1 (length (generic-function-methods g-ext)))
       (v1 (list (g-ext 5) (g-ext "abcd") (g-ext 'hi))))
  (invalidate-cache! g-a)
  (invalidate-cache! g-ext)
  (let ((v2 (list (g-ext 7) (g-ext "xyz") (g-ext 'ok))))
    (write (list 'ext-gf m1 v1 v2))
    (newline)))
