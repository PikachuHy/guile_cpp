;; Review R67:
;; 1. enable-primitive-generic! must be idempotent (calling it again must NOT
;;    wipe out already-registered methods on the primitive generic!)
;; 2. (class-of plain-struct) must cache the generated GOOPS class safely under
;;    moving GC so (eq? (class-of s1) (class-of s2)) holds even under GC_ZEAL
;; 3. Generic dispatch on plain structs (triggering allocation in class-of inside
;;    mcache_lookup_cmethod / goops_resolve_generic) under moving GC

(use-modules (oop goops))

;; 1. enable-primitive-generic! idempotency (must preserve existing methods!)
(define-class <pt-r67> ()
  (x #:init-keyword #:x #:accessor pt-x))

(enable-primitive-generic! +)
(define-method (+ (a <pt-r67>) (b <pt-r67>))
  (make <pt-r67> #:x (+ (pt-x a) (pt-x b))))

(define sum-before (pt-x (+ (make <pt-r67> #:x 3) (make <pt-r67> #:x 4))))
;; Re-enabling + must NOT replace the generic or discard the <pt-r67> method!
(enable-primitive-generic! +)
(define sum-after
  (catch #t
    (lambda () (pt-x (+ (make <pt-r67> #:x 10) (make <pt-r67> #:x 20))))
    (lambda (k . a) (list 'err k))))

(write (list 'prim-generic-idempotent sum-before sum-after))
(newline)

;; 2. (class-of plain-struct) caching & generic dispatch on plain structs under GC
(define-generic describe-plain)
(let* ((vt (make-vtable "pw"))
       (s1 (make-struct vt 0 'one))
       (s2 (make-struct vt 0 'two)))
  (set-struct-vtable-name! vt 'plain-r67)
  (let* ((c1 (class-of s1))
         (c2 (class-of s2)))
    (add-method! describe-plain
                 (method ((x c1)) (list 'plain (struct-ref x 0))))
    (write (list 'plain-struct-class
                 (eq? c1 c2)
                 (class-name c1)
                 (describe-plain s1)
                 (describe-plain s2)))
    (newline)))
