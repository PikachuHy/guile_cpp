;; Review R92: JIT InlineHelper bugs:
;; 1. RecordPred (`struct?`) and RecordCtor (`make-struct`) do not register the helper
;;    bytecode's `global_syms` into `cluster->guarded_syms`, so shadowing `struct?` or
;;    `make-struct` in the helper's module (without mutating (guile)'s VariableObj)
;;    fails to invalidate JIT callers that inlined the predicate or constructor!
;; 2. RecordRef and RecordSet in match_inline_helper only checked `is_struct(rtd)`
;;    without `!is_compact()` / `is_struct_vtable(rtd)`, causing jit_arm64_emit.cpp to
;;    read cold vtable fields past a 48-byte CompactStruct allocation!

(use-modules (srfi srfi-9))

;; Helper module M1 with a RecordPred and RecordCtor (SRFI-9 style)
(define m1 (make-module 31 (list (resolve-interface '(guile)))))
(define r92-rtd (make-vtable "pwpw"))

(eval
 `(begin
    (define r92-ctor
      (lambda (a b)
        (make-struct ',r92-rtd 0 a b)))
    (define r92-pred
      (let ((rtd ',r92-rtd))
        (lambda (obj)
          (and (struct? obj) (eq? rtd (struct-vtable obj)))))))
 m1)

(define my-ctor (module-ref m1 'r92-ctor))
(define my-pred (module-ref m1 'r92-pred))

;; Callers in current module do NOT mention `struct?` or `make-struct`
(define (call-ctor a b)
  (my-ctor a b))

(define (call-pred x)
  (my-pred x))

;; Warm up JIT compilation of call-ctor and call-pred (inlining RecordCtor & RecordPred!)
(define sample #f)
(let lp ((i 0))
  (if (< i 50)
      (begin
        (set! sample (call-ctor i (+ i 1)))
        (call-pred sample)
        (lp (+ i 1)))))

(define before-ctor (and (struct? sample) (eq? (struct-vtable sample) r92-rtd)))
(define before-pred (call-pred sample))

;; Now shadow `make-struct` and `struct?` ONLY in m1 (new VariableObj in m1's obarray!)
(module-define! m1 'make-struct (lambda args (cons 'shadowed-ctor args)))
(module-define! m1 'struct? (lambda (x) #f))

(define after-ctor (call-ctor 7 8))
(define after-pred (call-pred sample))

;; Case 3: CompactStruct constant in RecordRef / RecordSet pattern
;; (triggers out-of-bounds cold-field read in emit_inline_helper if not guarded!)
(define fake-rtd (make-struct r92-rtd 0 11 22))
(define bogus-ref
  (eval `(lambda (obj)
           (if (eq? (struct-vtable obj) ',fake-rtd)
               (struct-ref obj 0)
               'fallback-ref))
        (current-module)))
(define bogus-set
  (eval `(lambda (obj val)
           (if (eq? (struct-vtable obj) ',fake-rtd)
               (struct-set! obj 0 val)
               'fallback-set))
        (current-module)))

(define (call-bogus-ref x) (bogus-ref x))
(define (call-bogus-set x v) (bogus-set x v))

(define r-bogus-ref #f)
(define r-bogus-set #f)
(let lp ((i 0))
  (if (< i 50)
      (begin
        (set! r-bogus-ref (call-bogus-ref sample))
        (set! r-bogus-set (call-bogus-set sample 99))
        (lp (+ i 1)))))

(write (list before-ctor
             before-pred
             (and (pair? after-ctor) (eq? (car after-ctor) 'shadowed-ctor)
                  (equal? (cdddr after-ctor) '(7 8)))
             after-pred
             r-bogus-ref
             r-bogus-set))
(newline)
