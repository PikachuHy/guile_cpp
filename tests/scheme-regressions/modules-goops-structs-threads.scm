(use-modules (oop goops) (ice-9 threads))

(define (assert-eq name got expected)
  (if (not (equal? got expected))
      (begin
        (display "FAIL: ") (display name)
        (display " got=") (write got)
        (display " expected=") (write expected)
        (newline)
        (exit 1))))

(define (assert-err name expected-key thunk)
  (let ((res (catch #t
               (lambda () (cons 'ok (thunk)))
               (lambda (key . args) (cons 'err key)))))
    (if (not (and (eq? (car res) 'err)
                  (or (not expected-key) (eq? (cdr res) expected-key))))
        (begin
          (display "FAIL-ERR: ") (display name)
          (display " got=") (write res)
          (display " expected-key=") (write expected-key)
          (newline)
          (exit 1)))))

;; R161-R165: Modules & Environments
;; 1. Non-module 'u'-slot struct passed to standard-eval-closure must NOT segfault
(let* ((vt (make-vtable "uwuwuwuw"))
       (bad (make-struct vt 0 4096 4096 4096 4096))
       (ec (standard-eval-closure bad)))
  (assert-eq "non-mod-u-struct-ec" (ec 'car #f) #f))

;; 2. export-environment-signature returns a defensive copy
(let* ((leaf (make-leaf-environment))
       (exp (make-export-environment leaf (list 'a 'b))))
  (environment-define leaf 'a 1)
  (environment-define leaf 'b 2)
  (let ((sig (export-environment-signature exp)))
    (set-car! sig 'z)
    (assert-eq "export-sig-defensive-copy" (environment-ref exp 'a) 1)))

;; 3. Cyclic environment-fold matches environment-ref
(let* ((l1 (make-leaf-environment))
       (l2 (make-leaf-environment))
       (imp (make-import-environment (list l1) #f))
       (ev (make-eval-environment imp l2))
       (exp (make-export-environment ev '(x))))
  (environment-define l1 'x 1)
  (environment-define l2 'x 2)
  (import-environment-set-imports! imp (list l1 exp))
  (assert-eq "cyclic-env-ref" (environment-ref exp 'x) 1)
  (assert-eq "cyclic-env-fold"
             (environment-fold exp (lambda (s v acc) (cons (cons s v) acc)) '())
             '((x . 1))))

;; R166-R170: GOOPS
;; 4. %inherit-magic! rejects non-class GOOPS instance (previously corrupted boxed slots -> GC SEGV)
(define-class <w9-big14> () s0 s1 s2 s3 s4 s5 s6 s7 s8 s9 s10 s11 s12 s13)
(let ((inst (make <w9-big14>)))
  (assert-err "inherit-magic-non-class" 'wrong-type-arg
              (lambda () ((@@ (oop goops) %inherit-magic!) inst '())))
  (gc))

;; 5. Truncated method-cache list must not SEGV in mcache_lookup_cmethod
(define-generic w9-trunc-gf)
(define-method (w9-trunc-gf (x <integer>)) (+ x 1))
(let ((p (object-procedure w9-trunc-gf)))
  (if (and (pair? p) (pair? (cdr p)) (pair? (cddr p)))
      (begin
        (set-cdr! (cddr p) '())
        (catch #t (lambda () (w9-trunc-gf 1)) (lambda args #t)))))

;; 6. Upgraded procedure & #:default generic & <extended-generic> dispatch
(define (w9-add a b) (+ a b))
(define-generic w9-add)
(assert-eq "upgraded-proc-generic" (w9-add 3 4) 7)

(define-generic w9-base)
(define-method (w9-base (x <integer>) (y <string>)) (list '2arg x y))
(define-method (w9-base (x <integer>) (y <string>) (z <boolean>)) (list '3arg x y z))
(define w9-ext (make-extended-generic w9-base))
(assert-eq "ext-gf-2arg" (w9-ext 1 "hi") '(2arg 1 "hi"))
(assert-eq "ext-gf-3arg" (w9-ext 1 "hi" #t) '(3arg 1 "hi" #t))

;; 7. Stale method code-table cleared across class redefinition & extended-generic overrides
(define-class <w9-A> ())
(define-class <w9-B> ())
(define-class <w9-C> (<w9-A>))
(define-generic w9-chain)
(define-method (w9-chain (x <w9-A>)) '(A))
(define-method (w9-chain (x <w9-B>)) '(B))
(define-method (w9-chain (x <w9-C>)) (cons 'C (next-method)))
(assert-eq "redef-before" (w9-chain (make <w9-C>)) '(C A))
(define-class <w9-C> (<w9-B>))
(assert-eq "redef-after" (w9-chain (make <w9-C>)) '(C B))

(define-class <w9-P> ())
(define-class <w9-Q> (<w9-P>))
(define-generic w9-eb)
(define-method (w9-eb (x <w9-P>)) '(base-P))
(define-method (w9-eb (x <w9-Q>)) (cons 'base-Q (next-method)))
(define w9-ee (make-extended-generic w9-eb))
(assert-eq "ext-next-before" (w9-ee (make <w9-Q>)) '(base-Q base-P))
(define-method (w9-ee (x <w9-P>)) '(ext-P))
(assert-eq "ext-next-after" (w9-ee (make <w9-Q>)) '(base-Q ext-P))

;; 8. %modify-class preserves custom #:procedure on <generic> subclass
(define-class <w9-my-gf> (<generic>))
(define w9-custom-g (make <w9-my-gf> #:procedure (lambda (self x) (* x 2))))
(assert-eq "custom-gf-before" (w9-custom-g 5) 10)
(define-class <w9-dummy> ())
(define-class <w9-dummy> () x)
(assert-eq "custom-gf-after" (w9-custom-g 5) 10)

;; 9. Metaclass with <self-slot> preserves self-slot on class allocation
(define-class <w9-meta> (<class>) (me #:class <self-slot>))
(define-class <w9-mc-inst> () #:metaclass <w9-meta>)
(assert-eq "metaclass-self-slot" (eq? (slot-ref <w9-mc-inst> 'me) <w9-mc-inst>) #t)

;; R171-R175: Structs
;; 10. set-object-procedure! / object-procedure reject entity classes
(assert-err "set-op-entity-class" 'wrong-type-arg
            (lambda () (set-object-procedure! <entity> (lambda (x) x))))
(assert-err "get-op-generic-class" 'wrong-type-arg
            (lambda () (object-procedure <generic>)))

;; 11. Opaque tail array hides tail-length slot
(let ((s (make-struct (make-vtable "pO") 5)))
  (assert-err "opaque-tail-len" 'misc-error (lambda () (struct-ref s 0))))

;; 12. Operator class via make-class-object (core) & GOOPS #:metaclass <operator-class>
(let* ((op-cls (make-class-object (@@ (guile) <operator-class>) "pw"))
       (fn (lambda (self x) (+ x 10))))
  (set-object-procedure! op-cls fn)
  (let ((inst (make-struct op-cls 0 'val)))
    (assert-eq "op-inst-pred" (operator? inst) #t)
    (assert-eq "op-inst-proc" (eq? (object-procedure inst) fn) #t)
    (assert-eq "op-inst-call" (inst 5) 15)))
(define-class <w9-goops-op> () (val #:init-keyword #:val) #:metaclass <operator-class>)
(let ((fn (lambda (self x) (+ x 20))))
  (set-object-procedure! <w9-goops-op> fn)
  (let ((inst (make <w9-goops-op> #:val 1)))
    (assert-eq "goops-op-pred" (operator? inst) #t)
    (assert-eq "goops-op-proc" (eq? (object-procedure inst) fn) #t)
    (assert-eq "goops-op-call" (inst 5) 25)))

;; 13. make-class-object rejects non-metaclass vtable
(assert-err "make-class-obj-non-meta" 'wrong-type-arg
            (lambda () (make-class-object (make-vtable "pw") "pw")))

;; R176-R180: Threads, Asyncs, CondVars
;; 14. Worker thread stack must NOT leak parent frames
(define (w9-parent-marker)
  (call-with-new-thread
    (lambda ()
      (let ((stk #f))
        (catch 'boom
          (lambda ()
            (lazy-catch 'boom
              (lambda () (throw 'boom))
              (lambda args
                (set! stk (fluid-ref the-last-stack))
                (apply throw args))))
          (lambda args #f))
        (if stk
            (let lp ((i 0) (n (stack-length stk)))
              (cond ((>= i n) #f)
                    ((eq? (frame-procedure (stack-ref stk i)) w9-parent-marker) #t)
                    (else (lp (+ i 1) n))))
            #f)))))
(assert-eq "worker-no-parent-frame-leak" (join-thread (w9-parent-marker)) #f)

;; 15. join-thread rejects active parent thread (deadlock)
(let ((parent (current-thread)))
  (let ((child (call-with-new-thread
                 (lambda ()
                   (catch 'misc-error
                     (lambda () (join-thread parent) 'bad)
                     (lambda args 'caught))))))
    (assert-eq "join-active-parent" (join-thread child) 'caught)))

;; 16. system-async-mark rejects #f as thread argument
(assert-err "sys-async-mark-false" 'wrong-type-arg
            (lambda () (system-async-mark (lambda () #f) #f)))

;; 17. wait-condition-variable wakes on signal-condition-variable from signal handler
(let ((cv (make-condition-variable))
      (mtx (make-mutex))
      (old-h (sigaction SIGALRM)))
  (sigaction SIGALRM (lambda (sig) (signal-condition-variable cv)))
  (lock-mutex mtx)
  (alarm 1)
  (let ((woke (wait-condition-variable cv mtx (+ (current-time) 5))))
    (alarm 0)
    (unlock-mutex mtx)
    (sigaction SIGALRM (car old-h))
    (assert-eq "condvar-woke-on-signal" woke #t)))

(display "PASS\n")
