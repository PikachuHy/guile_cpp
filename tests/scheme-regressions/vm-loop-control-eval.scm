;; Campaign 3 Wave 3 (R41-R60) regression suite:
;; VM loop, control flow, call/cc + dynamic-wind + catch, stack-overflow handlers,
;; attach_closure_upvals recompile, eval/ho_prims/error/stack parity.

(define (assert-eq label expected actual)
  (if (not (equal? expected actual))
      (begin
        (display "FAIL ") (display label)
        (display ": expected ") (write expected)
        (display " got ") (write actual) (newline)
        (exit 1))))

;; 1. R57.1: call/cc inside after-thunk during catch OP_DYN_GUARD_POP
(let ((k-after #f) (log '()) (shot 0) (res1 #f) (res2 #f))
  (define (rec x) (set! log (cons x log)))
  (let ((r (catch 'boom
             (lambda ()
               (dynamic-wind
                 (lambda () (rec 'B1))
                 (lambda ()
                   (dynamic-wind
                     (lambda () (rec 'B2))
                     (lambda () (throw 'boom))
                     (lambda ()
                       (rec 'A2)
                       (if (not k-after)
                           (call/cc (lambda (k) (set! k-after k)))))))
                 (lambda () (rec 'A1))))
             (lambda (key) (rec 'H) 'caught))))
    (set! shot (+ shot 1))
    (if (= shot 1)
        (begin
          (set! res1 (list r (reverse log)))
          (set! log '())
          (k-after #f))
        (set! res2 (list r (reverse log)))))
  (assert-eq 'r57-1-shot1 '(caught (B1 B2 A2 A1 H)) res1)
  (assert-eq 'r57-1-shot2 '(caught (B1 A1 H)) res2))

;; 2. R42.1: stack-overflow inside lazy-catch and catch pre-unwind
(let ((saved-debug (debug-options)))
  (debug-set! stack 5000)
  (let ((lc-ran #f))
    (let ((r (catch #t
               (lambda ()
                 (lazy-catch #t
                   (lambda () (let f ((n 0)) (+ 1 (f (+ n 1)))))
                   (lambda (k . a) (set! lc-ran k))))
               (lambda (k . a) k))))
      (assert-eq 'r42-1-lc-key 'stack-overflow r)
      (assert-eq 'r42-1-lc-ran 'stack-overflow lc-ran)))
  (let ((pre-ran #f))
    (let ((r (catch #t
               (lambda () (let f ((n 0)) (+ 1 (f (+ n 1)))))
               (lambda (k . a) k)
               (lambda (k . a) (set! pre-ran k)))))
      (assert-eq 'r42-1-pre-key 'stack-overflow r)
      (assert-eq 'r42-1-pre-ran 'stack-overflow pre-ran)))
  (debug-options saved-debug))

;; 3. R41.3: (eval '(if) mod) pre-unwind sees target module, post-unwind sees caller module
(let ((m (make-module))
      (pre-seen #f)
      (post-seen #f))
  (module-use! m (resolve-interface '(guile)))
  (let ((k (catch #t
             (lambda () (eval '(if) m))
             (lambda (key . a) (set! post-seen (eq? (current-module) m)) key)
             (lambda (key . a) (set! pre-seen (eq? (current-module) m))))))
    (assert-eq 'r41-3-key 'syntax-error k)
    (assert-eq 'r41-3-pre #t pre-seen)
    (assert-eq 'r41-3-post #f post-seen)))

;; 4. R50.1: apply rejects MacroObj (wrong-type-arg), dynamic head call expands macro (Guile 1.8.8 parity),
;;    and call-with-values into MacroObj throws misc-error (Wrong type to apply)
(assert-eq 'r50-1-apply
           'wrong-type-arg
           (catch #t (lambda () (apply and '(#t #f))) (lambda (k . a) k)))
(assert-eq 'r50-1-dyncall
           2
           (let ((id (lambda (x) x)))
             ((id and) 1 2)))
(assert-eq 'r50-1-cwv
           'misc-error
           (catch #t (lambda () (call-with-values (lambda () #t) and)) (lambda (k . a) k)))

;; 5. R56.2: extract_outer_env_bindings skips empty lexical frames ()
(assert-eq 'r56-2-empty-frame
           43
           (local-eval '(+ x 1) '(() ((x) . (42)))))

;; 6. R56.1: attach_closure_upvals recompile growing 1 -> 9 upvalues
(let ((a1 1) (a2 2) (a3 3) (a4 4) (a5 5) (a6 6) (a7 7) (a8 8) (a9 9)
      (first #t))
  (define grow-mac
    (procedure->memoizing-macro
     (lambda (expr env)
       (if first
           (begin (set! first #f) '(+ a1 a2 a3 a4 a5 a6 a7 a8 a9))
           '(+ a1 a2 a3 a4 a5 a6 a7 a8 a9)))))
  (define (f) (list a1 (grow-mac)))
  (assert-eq 'r56-1-call1 '(1 45) (f))
  (assert-eq 'r56-1-call2 '(1 45) (f)))

;; 7. R55.1: L_CHECK_MACRO when memoizing macro head is rebound to a non-macro
(let ((m-var (procedure->memoizing-macro (lambda (e env) '(+ 10 20)))))
  (define (g) (m-var))
  (assert-eq 'r55-1-call1 30 (g))
  (set! m-var (lambda () 999))
  (assert-eq 'r55-1-call2 30 (g)))

;; 8. R42.2 / R54.2: catch pre-unwind + post-unwind across C++ apply boundary
(let ((log '()))
  (let ((r (catch 'err
             (lambda ()
               (eval '(throw 'err 77) (current-module)))
             (lambda (k v) (set! log (cons 'post log)) v)
             (lambda (k v) (set! log (cons 'pre log))))))
    (assert-eq 'r42-2-res 77 r)
    (assert-eq 'r42-2-log '(pre post) (reverse log))))

;; 9. R60.2: display-error with args = #f prints literal string without simple-format
(assert-eq 'r60-2-display-error
           "100~% ~A\n"
           (with-output-to-string
             (lambda () (display-error #f (current-output-port) #f "100~% ~A" #f #f))))

;; 10. R58.1-2: make-stack target validation, bignum cut clamping, frame-* primitives
(assert-eq 'r58-bad-target
           'wrong-type-arg
           (catch #t (lambda () (make-stack #f)) (lambda (k . a) k)))
(assert-eq 'r58-bignum-cut
           #f
           (make-stack #t (expt 2 100)))
(let ((saved-debug (debug-options)))
  (debug-enable 'debug)
  (let ((s ((lambda () (make-stack #t)))))
    (assert-eq 'r58-stack #t (stack? s))
    (let ((f (stack-ref s 0)))
      (assert-eq 'r58-real #t (frame-real? f))
      (assert-eq 'r58-eval-args #f (frame-evaluating-args? f))
      (assert-eq 'r58-overflow #f (frame-overflow? f))
      (assert-eq 'r58-num #t (integer? (frame-number f)))))
  (debug-options saved-debug))

;; 11. R59.2-3: string-unfold / string-unfold-right Guile 1.8.8 base parity & lexical isolation from list
(let* ((base (string-copy "abc"))
       (u1 (string-unfold (lambda (_) #t) values values 0 base))
       (u2 (string-unfold-right (lambda (_) #t) values values 0 base)))
  (assert-eq 'r59-2-eq1 #t (eq? base u1))
  (assert-eq 'r59-2-eq2 #t (eq? base u2))
  (assert-eq 'r59-2-val1 "abc" u1)
  (assert-eq 'r59-2-val2 "abc" u2)
  (assert-eq 'r59-3-arity
             'wrong-number-of-args
             (catch #t
               (lambda () (string-unfold (lambda (_) #t) values values 0 "" values 'extra))
               (lambda (k . a) k))))

;; 12. R59.5: and-map & or-map tail-call final element preserving multiple values
(assert-eq 'r59-5-andmap
           '(2 3)
           (call-with-values (lambda () (and-map (lambda (x) (values x (+ x 1))) '(1 2))) list))
(assert-eq 'r59-5-ormap
           '(2 3)
           (call-with-values (lambda () (or-map (lambda (x) (if (= x 2) (values x (+ x 1)) #f)) '(1 2))) list))

;; 13. R47.1: fast-builtin aliasing (< -> =) after module_epoch bump
(let ((m (make-module)))
  (module-use! m (resolve-interface '(guile)))
  (eval '(define (cmp a b) (< a b)) m)
  (assert-eq 'r47-1-before #t (eval '(cmp 1 2) m))
  (let ((eq-var (module-variable (resolve-module '(guile)) '=)))
    (module-add! m '< eq-var))
  (assert-eq 'r47-1-after-eq #t (eval '(cmp 2 2) m))
  (assert-eq 'r47-1-after-lt #f (eval '(cmp 1 2) m)))

;; 14. R45.1: custom module binder not permanently cached by bc_slow_global_call
(let* ((calls 0)
       (v1 (make-variable (lambda (a b) (+ a b 10))))
       (v2 (make-variable (lambda (a b) (+ a b 100))))
       (m (make-module 31 '() (lambda (mod sym def?)
                                (if (eq? sym '+)
                                    (begin (set! calls (+ calls 1))
                                           (if (= calls 1) v1 v2))
                                    #f)))))
  (module-use! m (resolve-interface '(guile)))
  (eval '(define (add2 a b) (+ a b)) m)
  (assert-eq 'r45-1-call1 13 (eval '(add2 1 2) m))
  (assert-eq 'r45-1-call2 103 (eval '(add2 1 2) m)))

;; 15. R41.1: with-fluid* under GC stress
(let ((fl (make-fluid 1)))
  (define (run n)
    (if (= n 0)
        (fluid-ref fl)
        (with-fluid* fl (+ (fluid-ref fl) 1)
          (lambda ()
            (if (= (modulo n 5) 0) (gc))
            (run (- n 1))))))
  (assert-eq 'r41-1-fluid 21 (run 20)))

(display "PASS\n")
