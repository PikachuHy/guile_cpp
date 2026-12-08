;; Review R69: src/goops.cpp %compute-slots, %inherit-magic!, %method-more-specific?,
;; and compute_applicable_methods_impl crash, cycle, and GC rooting safety
;; 1. %compute-slots on empty/malformed cpl must throw misc-error (not SIGSEGV!)
;; 2. %inherit-magic! on cyclic dsupers must throw wrong-type-arg (not hang!)
;; 3. %method-more-specific? on cyclic specializers must terminate (not hang!)
;; 4. compute-applicable-methods on plain structs (allocating inside class-of) under GC

(use-modules (oop goops))

(define compute-slots (@@ (oop goops) %compute-slots))
(define inherit-magic! (@@ (oop goops) %inherit-magic!))
(define method-more-specific? (@@ (oop goops) %method-more-specific?))

(define (err-key thunk)
  (catch #t (lambda () (thunk) 'ok) (lambda (k . a) k)))

;; 1. %compute-slots on class with empty cpl (SIGSEGV before fix!)
(define-class <c-r69> () (x #:init-value 1))
(let ((orig-cpl (slot-ref <c-r69> 'cpl)))
  (slot-set! <c-r69> 'cpl '())
  (let ((r1 (err-key (lambda () (compute-slots <c-r69>)))))
    (slot-set! <c-r69> 'cpl (list <c-r69> 'not-a-class))
    (let ((r2 (err-key (lambda () (compute-slots <c-r69>)))))
      (slot-set! <c-r69> 'cpl orig-cpl)
      (write (list 'compute-slots r1 r2))
      (newline))))

;; 2. %inherit-magic! on cyclic dsupers (infinite loop before fix!)
(let ((cyc (list <object>)))
  (set-cdr! cyc cyc)
  (write (list 'inherit-magic-cycle
               (err-key (lambda () (inherit-magic! <c-r69> cyc)))))
  (newline))

;; 3. %method-more-specific? with cyclic specializers (infinite loop before fix!)
(define-generic g-r69)
(define-method (g-r69 (a <integer>)) a)
(define-method (g-r69 (a <real>)) a)
(let* ((ms (generic-function-methods g-r69))
       (m1 (car ms))
       (m2 (cadr ms))
       (orig1 (slot-ref m1 'specializers))
       (orig2 (slot-ref m2 'specializers))
       (cyc (list <integer>)))
  (set-cdr! cyc cyc)
  (slot-set! m1 'specializers cyc)
  (slot-set! m2 'specializers cyc)
  (let ((r (err-key (lambda () (method-more-specific? m1 m2 (list <integer>))))))
    (slot-set! m1 'specializers orig1)
    (slot-set! m2 'specializers orig2)
    (write (list 'mms-cycle r))
    (newline)))

;; 4. compute-applicable-methods with fresh plain structs (class-of allocates) under GC
(define-generic g-plain-r69)
(define-method (g-plain-r69 (x <top>)) 'top)
(let* ((vt (make-vtable "pw"))
       (s (make-struct vt 0 'val)))
  (set-struct-vtable-name! vt 'cam-plain-r69)
  (let ((ms (compute-applicable-methods g-plain-r69 (list s))))
    (write (list 'cam-plain (length ms) (g-plain-r69 s)))
    (newline)))
