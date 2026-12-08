;; Permanent regression tests for P0/P1 JIT deopt, continuations, stack overflow,
;; GcSkipStackRange rooting, active_bc GC rooting, and bytecode compiler edge cases.

(define (catch-key thunk)
  (catch #t thunk (lambda (k . _) k)))

;; 1. GcSkipStackRange rooting: with-fluid*, with-fluids*, with-dynamic-state, start-stack,
;;    eval old-module preservation, plus multi-value continuation GC safety
(let ((f1 (make-fluid))
      (f2 (make-fluid)))
  (fluid-set! f1 (list 'orig-1 101))
  (fluid-set! f2 (list 'orig-2 202))
  (with-fluid* f1 (list 'inner-1)
    (lambda () (gc) (fluid-ref f1)))
  (with-fluids* (list f1 f2) (list (list 'a) (list 'b))
    (lambda () (gc) (list (fluid-ref f1) (fluid-ref f2))))
  (let ((ds (make-dynamic-state)))
    (with-dynamic-state ds (lambda () (gc) 'ok)))
  (start-stack (list 'stack-tag-a) (lambda () (gc) 'ok))
  (let ((ev-res (eval '(begin (gc) (+ 10 20)) (current-module)))
        (mv (call-with-values
              (lambda ()
                (call/cc (lambda (k)
                           (gc)
                           (k (list 'v1) (list 'v2) (list 'v3)))))
              list)))
    (write (list 'skip-range-rooting (fluid-ref f1) (fluid-ref f2) ev-res mv))
    (newline)))

;; 2. Bytecode non-tail OP_CALL stack-overflow check (fixed-arg AND rest-arg closures!)
(let ((orig-stack (cadr (memq 'stack (debug-options)))))
  (dynamic-wind
    (lambda () (debug-set! stack 16000))
    (lambda ()
      (define (deep-vm n) (+ 1 (deep-vm (+ n 1))))
      (define (deep-rest . args) (+ 1 (deep-rest)))
      (let ((r1 (catch-key (lambda () (deep-vm 0))))
            (r2 (catch-key (lambda () (deep-rest)))))
        (write (list 'stack-overflow-catch r1 r2)) (newline)))
    (lambda () (debug-set! stack orig-stack))))

;; 3. JIT side-effecting non-tail caller + callee OSR deopt with escaping call/cc
(let ((side-v (vector 0))
      (saved-k #f)
      (log '()))
  (define (inner x)
    (vector-set! side-v 0 (+ (vector-ref side-v 0) 1))
    (if (= x 1)
        (call/cc (lambda (k) (set! saved-k k) 10))
        (+ x 1)))
  (define (outer x)
    (vector-set! side-v 0 (+ (vector-ref side-v 0) 10))
    (let ((r (+ 100 (inner x))))
      (set! log (cons r log))
      r))
  (do ((i 0 (+ i 1))) ((= i 25)) (outer 2))
  (set! log '())
  (let ((r1 (outer 1)))
    (if saved-k
        (let ((k saved-k))
          (set! saved-k #f)
          (k 50)))
    (write (list 'jit-nontail-callcc r1 (reverse log))) (newline)))

;; 4. Pure JIT caller sees mid-execution global/builtin rebind triggered by signal in pure JIT callee!
(define p-rebound-inc (lambda (x) x))
(define p-rebound-step (lambda (x) (+ x 1)))
(define p-rebound-fired #f)
(define (pure-inner n)
  (let lp ((i 0))
    (if (>= i n) (p-rebound-step 1) (lp (+ i (p-rebound-inc 1))))))
(define (pure-outer n)
  (+ (pure-inner n) (p-rebound-step 10)))
(do ((k 0 (+ k 1))) ((= k 25)) (pure-outer 2))
(let ((res
        (dynamic-wind
          (lambda ()
            (sigaction SIGALRM
              (lambda (s)
                (set! p-rebound-fired #t)
                (set! p-rebound-inc (lambda (x) 10000000000))
                (set! p-rebound-step (lambda (x) (+ x 1000))))))
          (lambda ()
            (alarm 1)
            (let ((v (pure-outer 5000000000)))
              (list p-rebound-fired v)))
          (lambda ()
            (alarm 0)
            (sigaction SIGALRM #f)
            (set! p-rebound-inc (lambda (x) x))
            (set! p-rebound-step (lambda (x) (+ x 1)))))))
  (write (list 'jit-pure-caller-signal-rebind res)) (newline))

;; 5. Non-vacuous rewinding_k / pending_outer_k test: actually invoke k1 so before-thunk throws during rewind
(let ((k1 #f)
      (reentering #f)
      (first-val #f))
  (let ((unwind-res
          (catch 'boom
            (lambda ()
              (set! first-val
                    (dynamic-wind
                      (lambda () (if reentering (throw 'boom 'from-before)))
                      (lambda () (call/cc (lambda (k) (set! k1 k) 'first)))
                      (lambda () #f)))
              (set! reentering #t)
              (k1 'never-reached))
            (lambda (k v) v)))
        (post-ok (call/cc (lambda (k) (k 'still-clean)))))
    (write (list 'rewinding-k-clean first-val unwind-res post-ok)) (newline)))

;; 6. Active BytecodeObj* (active_bc) survives recompilation + direct (gc) in recursive closure
(let ((orig+ +))
  (let ((m (make-module 31 (list (current-module)))))
    (let ((r (eval '(begin
                      (define my+ +)
                      (define (f n)
                        (if (= n 0) #t
                            (begin
                              (eval '(define + (lambda (a b) (my+ a b))) (current-module))
                              (f (- n 1))
                              (gc)
                              (+ n 1))))
                      (f 1))
                   m)))
      (write (list 'active-bc-recomp-gc r)) (newline))))

;; 7. jit_deopt_c: 0-upval zero_frame young-gen closure + minor GC + OSR deopt (no X6 UAF!)
(define (zf-maker v n)
  (let ((f (lambda (v n)
             (vector-set! v 0 1)
             (let loop ((i 0) (acc '()))
               (if (< i n) (loop (+ i 1) (cons i acc)) (+ i 1.5))))))
    (f v n)))
(let ((v (make-vector 1 0))
      (last #f))
  (do ((k 0 (+ k 1))) ((= k 25))
    (set! last (zf-maker v 400)))
  (write (list 'jit-zf-0upval-deopt (vector-ref v 0) last)) (newline))

;; 8. OP_TAIL_CALL ExternalJit invalidation in zero_frame mode (swapped args & 3-arg clobber!)
(eval '(begin
         (define ext-target-2 (lambda (a b) (+ (* a 10) b)))
         (define ext-target-3 (lambda (a b c) (+ a b c)))
         (define (zf-swap-caller v a)
           (vector-set! v 0 7)
           (ext-target-2 a (vector-ref v 0)))
         (define (zf-3-caller v)
           (vector-set! v 0 8)
           (ext-target-3 (vector-ref v 0) 10 20))
         (do ((i 0 (+ i 1))) ((= i 25))
           (ext-target-2 1 2) (ext-target-3 1 2 3))
         (do ((i 0 (+ i 1))) ((= i 25))
           (zf-swap-caller (vector 0) 3)
           (zf-3-caller (vector 0)))
         (set! ext-target-2 (lambda (a b) (- (* a 100) b)))
         (set! ext-target-3 (lambda (a b c) (* a (+ b c))))
         (write (list 'jit-ext-tail-deopt
                      (zf-swap-caller (vector 0) 3)
                      (zf-3-caller (vector 0))))
         (newline))
      (current-module))

;; 9. call/cc inside SIGALRM handler during BOTH pure JIT and side-effecting JIT loops!
(define sig-cc-limit 5000000000)
(define (test-sig-callcc-jit side-eff?)
  (let ((saved-k #f)
        (seen '())
        (v (vector 0)))
    (define (work-pure)
      (let loop ((i 0))
        (if (< i sig-cc-limit) (loop (+ i 1)) 'loop-done)))
    (define (work-side)
      (let loop ((i 0))
        (if (< i sig-cc-limit) (begin (vector-set! v 0 i) (loop (+ i 1))) 'loop-done)))
    (define (driver)
      (list 'res (if side-eff? (work-side) (work-pure))))
    (set! sig-cc-limit 2)
    (do ((k 0 (+ k 1))) ((= k 25))
      (work-pure) (work-side))
    (set! sig-cc-limit 5000000000)
    (dynamic-wind
      (lambda ()
        (sigaction SIGALRM
          (lambda (s)
            (set! sig-cc-limit 500)
            (if (not saved-k)
                (call/cc (lambda (k) (set! saved-k k) 'from-sig))))))
      (lambda ()
        (let ((r (begin
                   (if (not saved-k) (alarm 1))
                   (driver))))
          (set! seen (cons r seen))
          (if (and saved-k (= (length seen) 1))
              (let ((k saved-k))
                (alarm 0)
                (k 'again))))
        (reverse seen))
      (lambda ()
        (alarm 0)
        (sigaction SIGALRM #f)))))

(write (list 'jit-sig-callcc (test-sig-callcc-jit #f) (test-sig-callcc-jit #t))) (newline)

;; 10. Mutual JIT tail-recursion delivers SIGALRM without starvation
(define (mut-a n) (mut-b (+ n 1)))
(define (mut-b n) (mut-a (+ n 1)))
(let ((r (dynamic-wind
           (lambda () (sigaction SIGALRM (lambda (s) (throw 'mut-done))))
           (lambda ()
             (alarm 1)
             (catch 'mut-done (lambda () (mut-a 0)) (lambda _ 'caught)))
           (lambda ()
             (alarm 0)
             (sigaction SIGALRM #f)))))
  (write (list 'jit-mutual-tail-sig r)) (newline))

;; 11. Bytecode compiler fixes: named-let macro init & recursive step, do macro, letrec quote shadow,
;;     letrec_scope_exposes_binding with inner (let ((quote values)) ...), SRFI-61 cond => in tail
(let ((r-named-mac
        (let loop ((m (procedure->macro (lambda (expr env) `(+ ,(cadr expr) 40))))
                   (n 0))
          (if (= n 1) (m 2) (loop m (+ n 1)))))
      (r-named-step-mac
        (let loop ((i 0) (m #f))
          (if (= i 0)
              (loop 1 (procedure->macro (lambda (e env) 43)))
              (m foo))))
      (r-do-mac
        (do ((m (procedure->macro (lambda (e env) 44)) m))
            (#t (m bar))))
      (r-quote-shadow
        (let ((x 1))
          (letrec ((quote (lambda (v) v))
                   (f (lambda () (quote (set! x 99)) x)))
            (f))))
      (r-letrec-env-escape
        (let ((x 99))
          (letrec ((f (lambda (g) (g 1))))
            (let ((quote values))
              (let ((e (procedure-environment (quote f))))
                (local-eval '(set! f (lambda (g) g)) e)
                (local-eval 'x (procedure-environment (f (lambda (y) (+ y 1))))))))))
      (r-cond-arrow
        ((lambda ()
           (cond ((values 3 4) (lambda (a b) (= (+ a b) 99)) => (lambda (a b) 'wrong))
                 ((values 3 4) (lambda (a b) (= (+ a b) 7)) => (lambda (a b) (* a b)))
                 (else 0))))))
  (write (list 'compiler-fixes r-named-mac r-named-step-mac r-do-mac
               r-quote-shadow r-letrec-env-escape r-cond-arrow))
  (newline))
