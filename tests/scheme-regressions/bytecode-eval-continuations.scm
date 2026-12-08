;; Round 2 Regression Suite: Bytecode VM, Eval, Escape Analysis & Continuations

;; 1. slow_gcall stack-growth UAF: shadowed ops grow eng.stack during fallback
(let ((orig-+ +) (orig-- -) (orig-car car) (orig-null? null?) (orig-< <) (orig-= =))
  (define (deep-grow n)
    (if (orig-= n 0) 0 (orig-+ 1 (deep-grow (orig-- n 1)))))
  (define (f-add a b) (+ a b))
  (define (f-car x) (car x))
  (define (f-null x) (null? x))
  (define (f-lt x) (if (< x 10) 'yes 'no))
  (define (f-eq x) (if (= x 10) 'yes 'no))
  (set! + (lambda (a b) (orig-+ (deep-grow 800) a b)))
  (let ((r1 (f-add 3 4)))
    (set! + orig-+)
    (set! car (lambda (x) (deep-grow 800) (orig-car x)))
    (let ((r2 (f-car '(99 . 1))))
      (set! car orig-car)
      (set! null? (lambda (x) (deep-grow 800) (orig-null? x)))
      (let ((r3 (f-null '())))
        (set! null? orig-null?)
        (set! < (lambda (a b) (deep-grow 800) (orig-< a b)))
        (let ((r4 (f-lt 5)))
          (set! < orig-<)
          (set! = (lambda (a b) (deep-grow 800) (orig-= a b)))
          (let ((r5 (f-eq 10)))
            (set! = orig-=)
            (write (list 'slow-gcall-grow r1 r2 r3 r4 r5))
            (newline)))))))

;; 2. apply:nconc2last validation (improper list / empty / non-list)
(let ()
  (define (expect-err thunk)
    (catch #t (lambda () (thunk) 'no-error) (lambda (k . a) 'err)))
  (write (list 'nconc2last
               (expect-err (lambda () (apply:nconc2last '())))
               (expect-err (lambda () (apply:nconc2last '(1 . 2))))
               (expect-err (lambda () (apply:nconc2last 42)))
               (apply:nconc2last '(1 2 (3 4)))
               (expect-err (lambda () (apply:nconc2last '(1 2 (3 . 4)))))))
  (newline))

;; 3. call/cc inside call-with-blocked-asyncs, call-with-unblocked-asyncs,
;;    catch dynamic-wind unwind, and outer catch handler (ExecAct registration)
(let ((log '()))
  (define (run-async-cc wrapper tag)
    (let ((saved #f) (vals '()))
      (let ((r (wrapper
                (lambda ()
                  (+ 10 (call/cc (lambda (k) (set! saved k) 1)))))))
        (set! vals (cons r vals)))
      (if saved
          (let ((k saved))
            (set! saved #f)
            (k 20)))
      (list tag (reverse vals))))
  (let ((r-blk (run-async-cc call-with-blocked-asyncs 'blocked))
        (r-unblk (call-with-blocked-asyncs
                  (lambda () (run-async-cc call-with-unblocked-asyncs 'unblocked)))))
    ;; call/cc inside catch unwind (dynamic-wind after thunk)
    (let ((saved #f) (count 0) (after-runs 0))
      (let ((res
             (catch 'my-err
               (lambda ()
                 (dynamic-wind
                   (lambda () #f)
                   (lambda () (throw 'my-err 7))
                   (lambda ()
                     (set! after-runs (+ after-runs 1))
                     (if (= after-runs 1)
                         (call/cc (lambda (k) (set! saved k) #f))))))
               (lambda (k v) (+ v 100)))))
        (set! count (+ count 1))
        (set! log (cons (list 'catch-unwind count res) log)))
      (if saved
          (let ((k saved))
            (set! saved #f)
            (k #f))))
    ;; call/cc inside catch handler itself
    (let ((saved #f) (outs '()))
      (let ((r (catch 'my-k
                 (lambda () (throw 'my-k 5))
                 (lambda (k v)
                   (+ v (call/cc (lambda (cc) (set! saved cc) 10)))))))
        (set! outs (cons r outs)))
      (if saved
          (let ((cc saved))
            (set! saved #f)
            (cc 40)))
      (write (list 'exec-act-cc r-blk r-unblk (reverse log) (reverse outs)))
      (newline))))

;; 4. invoke_continuation_chain dynamic-wind after thunk re-entry
(let ((trace '()) (k-outer #f) (k-inner #f) (reentered #f))
  (let ((res
         (call/cc
          (lambda (exit)
            (dynamic-wind
              (lambda () (set! trace (cons 'in-1 trace)))
              (lambda ()
                (call/cc
                 (lambda (k1)
                   (set! k-outer k1)
                   (dynamic-wind
                     (lambda () (set! trace (cons 'in-2 trace)))
                     (lambda ()
                       (call/cc (lambda (k2) (set! k-inner k2) 'first)))
                     (lambda ()
                       (set! trace (cons 'out-2 trace))
                       (if (not reentered)
                           (begin
                             (set! reentered #t)
                             (exit 'diverted))))))))
              (lambda () (set! trace (cons 'out-1 trace))))))))
    (write (list 'dynwind-after-reentry res (reverse trace)))
    (newline)))

;; 5. with-throw-handler preserves inner dynamic-wind; lazy-catch unwinds it (Guile 1.8.8)
(let ((in-dyn #f) (seen-wth #f) (seen-lc #f) (after-called #f))
  (let ((r-wth
         (catch 'boom
           (lambda ()
             (with-throw-handler 'boom
               (lambda ()
                 (dynamic-wind
                   (lambda () (set! in-dyn #t))
                   (lambda () (throw 'boom 'val))
                   (lambda () (set! in-dyn #f) (set! after-called #t))))
               (lambda (k v)
                 (set! seen-wth (list in-dyn after-called v))
                 (throw k 're-thrown))))
           (lambda (k v) (list 'outer v in-dyn after-called)))))
    (set! in-dyn #f)
    (set! after-called #f)
    (let ((r-lc
           (catch 'boom
             (lambda ()
               (lazy-catch 'boom
                 (lambda ()
                   (dynamic-wind
                     (lambda () (set! in-dyn #t))
                     (lambda () (throw 'boom 'val))
                     (lambda () (set! in-dyn #f) (set! after-called #t))))
                 (lambda (k v)
                   (set! seen-lc (list in-dyn after-called v))
                   (throw k 're-thrown))))
             (lambda (k v) (list 'outer v in-dyn after-called)))))
      (write (list 'lazy-catch-dynwind seen-wth r-wth seen-lc r-lc))
      (newline))))

;; 6. L_CALL arity mismatch make-stack does not duplicate caller frame
(let ()
  (define (callee-2 a b) (+ a b))
  (define (unique-caller-marker-r2 x)
    (callee-2 x))
  (let ((frames #f))
    (catch #t
      (lambda () (unique-caller-marker-r2 1))
      (lambda (k . a) #f)
      (lambda (k . a)
        (let* ((st (make-stack #t))
               (len (stack-length st))
               (cnt 0))
          (let loop ((i 0))
            (if (< i len)
                (begin
                  (let ((src (frame-procedure (stack-ref st i))))
                    (if (eq? src unique-caller-marker-r2)
                        (set! cnt (+ cnt 1))))
                  (loop (+ i 1)))))
          (set! frames cnt))))
    (write (list 'arity-stack-dup frames))
    (newline)))

;; 7. L_CALLCC shadowed call/cc & non-tail shadowed +
(let ((m (make-module 31 (list (resolve-interface '(guile))))))
  (eval '(begin
           (define (call/cc f) (list 'fake-cc (procedure? f)))
           (define (test-cc) (call/cc (lambda (k) (k 9)))))
        m)
  (let ((r1 ((eval 'test-cc m)))
        (m2 (make-module 31 (list (resolve-interface '(guile))))))
    (eval '(begin
             (define (+ a b) (list 'm2-plus a b))
             (define (test-nontail) (+ 10 (call/cc (lambda (k) (k 5))))))
          m2)
    (write (list 'shadowed-callcc r1 ((eval 'test-nontail m2))))
    (newline)))

;; 8. Mid-execution and post-return module shadowing of + inside same function
(let ((m (make-module 31 (list (resolve-interface '(guile))))))
  (eval '(begin
           (define (do-shadow! target)
             (module-define! target '+ (lambda (a b) (list 'shadowed a b))))
           (define (run-mid target)
             (let ((before (+ 1 2)))
               (do-shadow! target)
               (list before (+ 3 4)))))
        m)
  (let ((res (eval (list 'run-mid m) m)))
    (write (list 'mid-exec-shadow res))
    (newline)))

;; 9. prescan_body leading (begin (define ...) (set! x ...)) boxes captured x
(let ()
  (define (make-pair-fns x)
    (begin
      (define dummy 1)
      (set! x (+ x 10)))
    (let ((getter (lambda () x)))
      (set! x (+ x 5))
      (list dummy (getter) x)))
  (write (list 'prescan-begin-set (make-pair-fns 7)))
  (newline))

;; 10. Named-let loop with lexical macro, inner (the-environment), and global macro
(define-macro (r2-add1-mac x) `(+ ,x 1))
(let ()
  ;; 10a: lexical procedure->macro in named let
  (let ((mac (procedure->macro (lambda (exp env) (list 'quote (cadr exp))))))
    (let loop ((n 3) (acc '()))
      (if (= n 0)
          (write (list 'named-let-lexmac (reverse acc)))
          (loop (- n 1) (cons (mac hello) acc))))
    (newline))
  ;; 10b: inner lambda calling (the-environment) in named let
  (let loop ((n 3) (getters '()))
    (if (= n 0)
        (write (list 'named-let-env (map (lambda (g) (local-eval 'n (g))) (reverse getters))))
        (loop (- n 1) (cons (lambda () (the-environment)) getters))))
  (newline)
  ;; 10c: inner global macro in named let
  (let loop ((n 3) (sum 0))
    (if (= n 0)
        (write (list 'named-let-gmac sum))
        (loop (- n 1) (r2-add1-mac sum))))
  (newline))

;; 11. letrec escaping sibling/self init & call-only inner escaping lambda
(let ()
  ;; 11a: init captures sibling before sibling initialized, and escapes
  (let ((escaped #f))
    (letrec ((a (begin (set! escaped (lambda () b)) 1))
             (b 42))
      (set! b 99)
      (write (list 'letrec-sibling a (escaped)))
      (newline)))
  ;; 11b: call-only letrec binding whose body creates escaping closure mutating param
  (let ((fns '()))
    (letrec ((step (lambda (n)
                     (set! fns (cons (lambda () n) fns))
                     (if (> n 0) (step (- n 1))))))
      (step 3)
      (write (list 'letrec-callonly-escape (map (lambda (f) (f)) (reverse fns))))
      (newline))))

;; 12. set! on lexical macro and lexical alias to global macro
(let ()
  ;; 12a: lexical alias to global macro
  (let ((alias r2-add1-mac))
    (write (list 'lex-global-mac-alias (alias 41)))
    (newline))
  ;; 12b: set! rebinding a lexical variable initially holding a macro
  (let ((m (procedure->macro (lambda (e env) 10))))
    (let ((v1 (m)))
      (set! m (lambda () 20))
      (write (list 'set-lex-mac v1 (m)))
      (newline))))

;; 13. call-with-values + catch with pending async delivery during L_TAIL_CALL
(let ((async-ran #f))
  (system-async-mark (lambda () (set! async-ran #t)))
  (let ((res (call-with-values
                 (lambda () (values 10 20 30))
               (lambda (a b c) (+ a b c)))))
    (write (list 'cwv-async res async-ran))
    (newline)))
