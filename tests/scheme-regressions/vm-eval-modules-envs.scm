;; Regression test for Rounds 32-38 (Subagent C Findings C1-C12):
;; - C1: Calling (<generic> 1) raises misc-error (Wrong type to apply), not goops-error
;; - C2: Stale bc_fast_ok after L_STRUCT_SET, same-depth call/cc resume, L_ADDN slow path, GOOPS generic
;; - C3: Custom Scheme eval-closure and dynamic module binder are never bypassed/cached
;; - C4: Custom binder on 'autoload module with `bindings` upvalue is NOT skipped
;; - C5: invoke_continuation_chain preserves outer_val and outer_post_dw across nested before-thunk call/cc
;; - C6: GOOPS eqv? method capturing continuation inside `case` preserves enclosing frames
;; - C7: environments.cpp GC rooting across export predicate callback
;; - C8: (vector? (make-weak-vector 3)) returns #t in both compiled and apply paths
;; - C9: Leaf environment lookup uses eq? (cannot be hijacked by GOOPS equal? on <symbol>)
;; - C10: Aborted continuation rewind inside environment observer does not pin rewinding_k
;; - C11: environment-set! rejects ephemeral import conflict-resolver binding; environment-cell handles ambiguity
;; - C12: @bind is hygienic against lexically shadowed let/lambda/set!/dynamic-wind

(use-modules (oop goops))

(define (err-key thunk)
  (catch #t thunk (lambda (k . a) k)))

;; C1: (<generic> 1)
(define c1-res (list (procedure? <generic>) (err-key (lambda () (<generic> 1)))))

;; C2a: L_STRUCT_SET bumping fast_sym_epoch
(define c2a-res
  (let* ((m1 (make-module 31 (list (current-module))))
         (m2 (make-module 31 (list (current-module)))))
    (module-define! m2 '+ (lambda (a b) 999))
    (let ((fn (eval '(lambda (mod new-uses) (struct-set! mod 1 new-uses) (+ 1 2)) m1)))
      (fn m1 (list m2)))))

;; C2b: Same-depth call/cc resume after module-define!
(define c2b-res
  (let ((m (make-module 31 (list (current-module)))))
    (eval '(let ((saved #f) (first #t))
             (define (inner)
               (let ((x (call/cc (lambda (k) (set! saved k) 10))))
                 (+ x 1)))
             (let ((r (inner)))
               (if first
                   (begin (set! first #f)
                          (module-define! (current-module) '+ (lambda (a b) 999))
                          (saved 20))
                   r)))
          m)))

;; C2c: L_ADDN slow path + C2d: L_CALL GOOPS generic
(define c2c-res
  (let ((m (make-module 31 (list (current-module)))))
    (eval '(begin
             (use-modules (oop goops))
             (define-class <c2-trig> ())
             (define-method (+ (a <integer>) (b <c2-trig>))
               (module-define! (current-module) '* (lambda (x y) 999)) 10)
             (define (test-fn t) (let ((s (+ 1 2 t))) (* s 2)))
             (test-fn (make <c2-trig>)))
          m)))

(define c2d-res
  (let ((m (make-module 31 (list (current-module)))))
    (eval '(begin
             (use-modules (oop goops))
             (define-generic my-c2-gf)
             (define-method (no-applicable-method (gf <generic>) args)
               (module-define! (current-module) '+ (lambda (x y) 999)) 0)
             (define (test-gf) (my-c2-gf 42) (+ 1 2))
             (test-gf))
          m)))

;; C3a: Custom eval-closure not bypassed
(define c3a-res
  (let* ((override #f)
         (alt-add (make-variable (lambda (a b) 999)))
         (orig-add (module-variable (current-module) '+))
         (custom-ec (lambda (sym def?)
                      (if (and override (eq? sym '+))
                          alt-add
                          (if (eq? sym '+) orig-add (module-variable (current-module) sym)))))
         (fn (eval '(lambda (a b) (+ a b)) (list custom-ec))))
    (let ((r1 (fn 1 2)))
      (set! override #t)
      (list r1 (fn 1 2)))))

;; C3b: Dynamic module binder not permanently cached
(define c3b-res
  (let* ((flag #t)
         (v1 (make-variable 111))
         (v2 (make-variable 222))
         (m (make-module 31 (list (current-module))
                         (lambda (mod sym def?)
                           (if (eq? sym 'dyn-x) (if flag v1 v2) #f))))
         (fn (eval '(lambda () dyn-x) m)))
    (let ((r1 (fn)))
      (set! flag #f)
      (list r1 (fn)))))

;; C4: Custom binder on 'autoload module not skipped
(define c4-res
  (let* ((custom-add (make-variable (lambda (a b) 777)))
         (m (make-module 31 (list (current-module))
                         (let ((bindings '(unrelated)))
                           (lambda (mod sym def?)
                             (if (eq? sym '+) custom-add #f))))))
    (set-module-kind! m 'autoload)
    (let ((fn (eval '(lambda (a b) (+ a b)) m)))
      (list (fn 1 2) ((variable-ref (module-variable m '+)) 1 2)))))

;; C5: invoke_continuation_chain preserves outer_val and outer_post_dw
(define c5-res
  (let ((k0 #f) (k1 #f) (k2 #f) (stage 0) (log '()))
    (let ((r (dynamic-wind
               (lambda ()
                 (set! log (cons (list 'before stage) log))
                 (if (= stage 1)
                     (begin
                       (set! stage 2)
                       (let ((v1 (call/cc (lambda (k) (set! k1 k) 'first-k1))))
                         (if (eq? v1 'resumed-k1)
                             (let ((v2 (call/cc (lambda (k) (set! k2 k) 'first-k2))))
                               'BEFORE-RETURN-VAL)
                             #f)))
                     #f))
               (lambda ()
                 (if (= stage 0)
                     (call/cc (lambda (k) (set! k0 k) (set! stage 1) 'first-body))
                     'second-body))
               (lambda ()
                 (set! log (cons (list 'after stage) log))))))
      (set! log (cons (list 'result r) log))
      (cond
        ((and k0 (= stage 1)) (let ((k k0)) (set! k0 #f) (k 'K0-VAL)))
        ((and k1 (= stage 2)) (set! stage 3) (let ((k k1)) (set! k1 #f) (k 'resumed-k1)))
        ((and k2 (= stage 3)) (set! stage 4) (let ((k k2)) (set! k2 #f) (k 'resumed-k2)))
        (else (list (memq 'BEFORE-RETURN-VAL (map cadr log))
                    (car log)
                    (length (filter (lambda (e) (equal? e '(before 4))) log))))))))

;; C6: GOOPS eqv? call/cc inside case
(define-class <c6-box> () (v #:init-keyword #:v))
(define c6-saved-k #f)
(define-method (eqv? (a <c6-box>) (b <symbol>))
  (if (eq? b 'c6-target)
      (call/cc (lambda (k) (set! c6-saved-k k) #t))
      #f))
(define c6-res
  (let ((log '()) (b (make <c6-box> #:v 1)))
    (let ((r (case b ((c6-target) 'matched) (else 'missed))))
      (set! log (cons r log))
      (if (and c6-saved-k (= (length log) 1))
          (let ((k c6-saved-k)) (set! c6-saved-k #f) (k #f))))
    log))

;; C7: environments.cpp GC rooting during export callback
(define c7-res
  (let* ((l1 (make-leaf-environment))
         (l2 (make-leaf-environment))
         (imp #f)
         (e1 (make-export-environment
               l1 (lambda (sym)
                    (import-environment-set-imports! imp '())
                    (gc)
                    #t))))
    (environment-define l1 'a 1)
    (environment-define l2 'b 2)
    (set! imp (make-import-environment (list e1 l2) #f))
    (length (environment-fold imp (lambda (s v acc) (cons (cons s v) acc)) '()))))

;; C8: WeakVectorObj vector? in bytecode & apply
(%init-weaks-builtins)
(define c8-res
  (let ((wv (make-weak-vector 3)))
    (list (vector? wv) (apply vector? (list wv)))))

;; C9: Leaf environment immune to GOOPS equal? on <symbol>
(define c9-res
  (let ((env (make-leaf-environment)))
    (environment-define env 'c9-alpha 42)
    (let ((m (make-module 31 (list (current-module)))))
      (eval '(begin
               (use-modules (oop goops))
               (define-method (equal? (a <symbol>) (b <symbol>)) #t))
            m))
    (let loop ((i 0))
      (if (= i 30) #t
          (let ((s (string->symbol (string-append "c9-probe-" (number->string i)))))
            (if (environment-bound? env s) #f (loop (+ i 1))))))))

;; C10: Aborted continuation rewind inside observer does not leave rewinding_k stuck
;; (if rewinding_k leaked into obs2, eval.cpp:749 clears pending_throw_frames -> make-stack #t fails/empty!)
(define c10-res
  (let ((leaf (make-leaf-environment))
        (k1 #f) (stage 0) (obs2-stack-ok #f))
    (catch 'abort-rw
      (lambda ()
        (sort (list 1 2)
              (lambda (a b)
                (dynamic-wind
                  (lambda () (if (= stage 1) (throw 'abort-rw 'boom) #f))
                  (lambda () (call/cc (lambda (k) (set! k1 k) (< a b))))
                  (lambda () #f))))
        (environment-observe leaf (lambda (e) (set! stage 1) (let ((k k1)) (set! k1 #f) (k #t))))
        (environment-observe leaf
          (lambda (e)
            (catch 'obs2-err
              (lambda () (throw 'obs2-err 'ping))
              (lambda args #f)
              (lambda args
                (let ((st (make-stack #t)))
                  (set! obs2-stack-ok (and (stack? st) (> (stack-length st) 0))))))))
        (environment-define leaf 'x 1))
      (lambda args #f))
    obs2-stack-ok))

;; C11: environment-set! rejects ephemeral import conflict-resolver binding; environment-cell handles ambiguity
(define c11-res
  (let* ((l1 (make-leaf-environment))
         (l2 (make-leaf-environment))
         (imp (make-import-environment (list l1 l2) (lambda (e s cs) 'resolved)))
         (imp-amb (make-import-environment (list l1 l2) #f)))
    (environment-define l1 'x 1)
    (environment-define l2 'x 2)
    (list (err-key (lambda () (environment-set! imp 'x 99)))
          (environment-ref imp 'x)
          (environment-cell imp-amb 'x #f)
          (err-key (lambda () (environment-cell imp-amb 'x #t))))))

;; C12: @bind hygiene
(define c12-dyn 1)
(define c12-res
  (let ((dynamic-wind (lambda (a b c) 'hijacked))
        (let 'bad-let)
        (lambda 'bad-lam)
        (set! 'bad-set))
    (@bind ((c12-dyn 2)) c12-dyn)))

(write (list c1-res c2a-res c2b-res c2c-res c2d-res c3a-res c3b-res c4-res c5-res c6-res c7-res c8-res c9-res c10-res c11-res c12-res))
(newline)
