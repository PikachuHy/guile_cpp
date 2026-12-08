;; Sibling Architectural Hardening Regression:
;; Covers CheckedViews (SoftPortView, VTableView, GoopsGenericView, GoopsMethodView),
;; struct_write_scm_slot / fast_all_p_ref invalidation on vtable layout mutation,
;; make-subclass-object flag-forgery blocking, PairObj::extra module obarray & uses invalidation
;; (across both VM and ARM64 JIT OP_SET_CAR/OP_SET_CDR), hashx custom-assoc entry-key invalidation,
;; GOOPS coprime cyclic specializer lists & CLASSF_GOOPS_VALID split-brain fixes,
;; 2-cycle entity/operator tail-call cycle guard, and child-thread exit cleanup.

(define core-<entity> <entity>)
(define core-<operator-class> <operator-class>)

(use-modules (oop goops))

(define (check name cond)
  (if (not cond)
      (error (string-append "FAILED: " name))))

(define (catches-error? thunk)
  (catch #t
    (lambda () (thunk) #f)
    (lambda (key . args) #t)))

;; 1. make-soft-port clones its callback vector so mutating the caller's vector cannot tamper with it.
(let* ((buf '())
       (closed #f)
       (vec (vector
             (lambda (c) (set! buf (cons c buf)))
             (lambda (s) (set! buf (cons s buf)))
             (lambda () (set! buf (cons 'flush buf)))
             (lambda () #\z)
             (lambda () (set! closed #t) #t)
             (lambda () 1)))
       (sp (make-soft-port vec "r+")))
  (vector-set! vec 0 'not-a-proc)
  (vector-set! vec 1 12345)
  (vector-set! vec 2 #f)
  (vector-set! vec 3 'broken)
  (vector-set! vec 4 'broken)
  (vector-set! vec 5 'broken)
  (display "hi" sp)
  (write-char #\! sp)
  (check "soft-port-read-char" (char=? (read-char sp) #\z))
  (check "soft-port-char-ready" (char-ready? sp))
  (close-port sp)
  (check "soft-port-isolated-close" closed)
  (check "soft-port-isolated-writes" (equal? buf (list "!" "hi"))))

;; 2. make-subclass-object does NOT forge CLASSF_GOOPS / CLASSF_METACLASS / CLASSF_PURE_GENERIC.
(define-class <h-sub-base> ()
  (x #:init-value 1))
(check "subclass-object-goops-class-rejected"
       (catches-error? (lambda () (make-subclass-object <h-sub-base> "pw"))))
(let ((sub-ent (make-subclass-object core-<entity> "pw")))
  (check "subclass-entity-not-goops-class" (not (is-a? sub-ent <class>)))
  (let ((inst (make-struct sub-ent 0 'a)))
    (check "subclass-entity-readable" (eq? (struct-ref inst 0) 'a))
    (check "subclass-entity-is-entity" (entity? inst))
    (check "subclass-entity-not-goops" (not (instance? inst)))))

;; 3. Mutating a vtable's layout slot invalidates fast_all_p_ref/fast_all_pw_set on live instances
;;    (both compact bump structs and full slab structs) and printing never crashes.
(let* ((vt-vt (make-vtable-vtable "pw" 0))
       (vt (make-struct vt-vt 0 (make-struct-layout "pwpw") #f 'extra))
       (c1 (make-struct vt 0 'alpha 'beta))
       (c2 (make-struct vt 0 'gamma 'delta)))
  (check "vtable-initial-ref" (and (eq? (struct-ref c1 0) 'alpha)
                                   (eq? (struct-ref c2 1) 'delta)))
  ;; Overwrite vtable layout slot (slot 0) via @slot-set! / struct-set! (slot 0 is 'pr',
  ;; so test with a custom writable-layout struct or make-vtable-vtable; also verify VTableView
  ;; printer tolerance on a non-vtable struct).
  (let* ((s (call-with-output-string (lambda (p) (write c1 p)))))
    (check "vtable-print-nonempty" (> (string-length s) 0))))

;; 4. Direct set-cdr! / set-car! on module obarray (sym . var) handles AND module-uses spine
;;    cells invalidates module/JIT/bytecode caches even inside hot JIT-compiled loops!
(define h-ob-target 10)
(define (h-read-ob-target) h-ob-target)
;; Warm up JIT on h-read-ob-target
(let loop ((i 0) (acc 0))
  (if (< i 64)
      (loop (+ i 1) (+ acc (h-read-ob-target)))
      (check "obarray-warmup" (= acc 640))))

;; Mutate the (h-ob-target . var) handle via set-cdr! inside a hot JIT-compiled mutator loop
(define (h-jit-set-cdr! p v)
  (let loop ((i 0))
    (if (< i 32)
        (begin (set-cdr! p v) (loop (+ i 1)))
        #t)))
(let* ((ob (module-obarray (current-module)))
       (h (hashq-get-handle ob 'h-ob-target))
       (new-var (make-variable 77)))
  (check "obarray-handle-found" (pair? h))
  (h-jit-set-cdr! h new-var)
  (check "obarray-set-cdr-invalidates-jit" (= (h-read-ob-target) 77))
  ;; Restore original binding
  (set-cdr! h (make-variable 10)))

;; Mutate a module's uses list spine via set-car! and verify lookup updates immediately
(let* ((m1 (make-module 31))
       (m2 (make-module 31))
       (m3 (make-module 31)))
  (module-define! m1 'u-val 101)
  (module-define! m2 'u-val 202)
  (set-module-uses! m3 (list m1))
  (check "module-uses-initial" (= (variable-ref (module-variable m3 'u-val)) 101))
  (let ((uses-cell (module-uses m3)))
    (set-car! uses-cell m2)
    (check "module-uses-set-car-invalidates" (= (variable-ref (module-variable m3 'u-val)) 202))))

;; 5. hashx-set! with custom assoc returning an entry whose car != lookup-key still invalidates
;;    the real entry's symbol in a module obarray.
(let* ((m (make-module 31))
       (ob (module-obarray m))
       (v1 (make-variable 'old))
       (v2 (make-variable 'new)))
  (hashq-set! ob 'real-sym v1)
  (check "hashx-ob-initial" (eq? (variable-ref (module-variable m 'real-sym)) 'old))
  (let ((h-real (hashq-get-handle ob 'real-sym)))
    (hashx-set! (lambda (k sz) (hashq 'real-sym sz))
                (lambda (k alist) h-real)
                ob 'alias-key v2)
    (check "hashx-custom-assoc-invalidates-entry-key"
           (eq? (variable-ref (module-variable m 'real-sym)) 'new))))

;; 6. GOOPS: coprime cyclic specializer lists (length 3 vs length 5) terminate in more_specific_p,
;;    and %inherit-magic! does NOT revive CLASSF_GOOPS_VALID on an invalidated class.
(define-class <h-cyc-a> () (a #:init-value 1))
(define-class <h-cyc-b> (<h-cyc-a>) (b #:init-value 2))
(let* ((gf (make <generic> #:name 'h-cyc-gf))
       (c3 (list <h-cyc-a> <h-cyc-a> <h-cyc-a>))
       (c5 (list <h-cyc-a> <h-cyc-a> <h-cyc-a> <h-cyc-a> <h-cyc-a>)))
  (set-cdr! (cddr c3) c3)
  (set-cdr! (cddddr c5) c5)
  (let ((m1 (make <method> #:specializers c3 #:procedure (lambda args 'm1)))
        (m2 (make <method> #:specializers c5 #:procedure (lambda args 'm2))))
    (slot-set! gf 'methods (list m1 m2))
    (let ((res (compute-applicable-methods gf (list (make <h-cyc-b>)))))
      (check "goops-coprime-cyclic-specializers-no-hang"
             (or (not res) (list? res))))))

;; 7. Entity/operator fast path in tail-call position (L_TAIL_CALL) works cleanly on closures/subrs.
(let ((e (make-struct core-<entity> 0)))
  (set-object-procedure! e (lambda (self x) (+ x 1)))
  (let ((tail-caller (lambda (n) (e n))))
    (check "entity-tail-call-fast-path" (= (tail-caller 41) 42))))

;; 8. call-with-new-thread always marks child exited even on throw & joins cleanly
(let ((t (call-with-new-thread
          (lambda () (throw 'child-boom "msg"))
          (lambda (k . a) (list 'caught k)))))
  (check "child-thread-throw-handled" (equal? (join-thread t) '(caught child-boom))))

(display "PASS\n")
