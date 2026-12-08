;; Campaign 2 Audit (I1-I11): Control Flow, Multi-Shot call/cc, dynamic-wind, Throw/Catch, Fluids

(use-modules (oop goops))

;; I1: Nested throw from dynamic-wind after-thunk during catch unwinding reaches outer catch
(define i1-res
  (catch #t
    (lambda ()
      (catch #t
        (lambda ()
          (dynamic-wind
            (lambda () #f)
            (lambda () (throw 'foo 1))
            (lambda () (throw 'bar 2))))
        (lambda (k . a) (list 'inner k a))))
    (lambda (k . a) (list 'outer k a))))

;; I2: call-with-new-thread isolates active_bc_invs, rewinding_k, and ContinuationEscape
(define i2-res
  (let ()
    (define (run-parent)
      (define k-child #f)
      (define th
        (call-with-new-thread
          (lambda ()
            (define a1 (async (lambda () (call/cc (lambda (k) (set! k-child k))) 'CHILD-VAL)))
            (define a2 (async (lambda () (k-child 'go))))
            (async-mark a1)
            (async-mark a2)
            (run-asyncs (list a1 a2)))))
      (list 'PARENT-NORMAL (join-thread th)))
    (run-parent)))

;; I3a: took_over_rewound_k preserves outer_val and outer_post_dw (no extra b1, right return value)
(define i3a-res
  (let ((kb #f) (kbody #f) (log '()) (step 0))
    (define r
      (dynamic-wind
        (lambda ()
          (set! log (cons 'b1 log))
          (if (= step 1)
              (begin
                (set! step 2)
                (catch 'e
                  (lambda ()
                    (dynamic-wind
                      (lambda () (set! log (cons 'b2 log))
                                 (if (= step 3) (begin (set! step 4) (throw 'e))))
                      (lambda () (call/cc (lambda (k) (set! kb k))))
                      (lambda () (set! log (cons 'a2 log)))))
                  (lambda (k . a) 'WRONG-BEFORE-RETVAL)))))
        (lambda () (set! log (cons 'body log)) (call/cc (lambda (k) (set! kbody k))))
        (lambda () (set! log (cons 'a1 log)))))
    (if (= step 0) (begin (set! step 1) (kbody 'EXPECTED-VAL)))
    (if (= step 2) (begin (set! step 3) (kb 'KB-VAL)))
    (list r (reverse log))))

;; I3b: took_over_rewound_k masks aborted Reentry ExecAct on act_top (k-inner does not resurrect kb)
(define i3b-res
  (let ((kb #f) (k-inner #f) (log '()) (step 0))
    (define a11 (async (lambda () (call/cc (lambda (k) (set! k-inner k))) 'done)))
    (catch 'e
      (lambda ()
        (dynamic-wind
          (lambda () (if (= step 1) (begin (set! step 2) (throw 'e))))
          (lambda ()
            (let ((v (call/cc (lambda (k) (set! kb k) 'init))))
              (set! log (cons (list 'kb-body v) log)) v))
          (lambda () #f)))
      (lambda (k . a)
        (set! log (cons 'in-catch log))
        (async-mark a11) (run-asyncs (list a11)) 'from-catch))
    (if (= step 0) (begin (set! step 1) (kb 'SHOULD-BE-ABORTED)))
    (if k-inner (let ((k k-inner)) (set! k-inner #f) (set! log (cons 'invoking-k-inner log)) (k 'V3)))
    (reverse log)))

;; I4: JIT_SIG_BAILOUT after apply trampoline does not corrupt stack on continuation resume
(define i4-res
  (let ((k-sig #f) (hit 0) (out '()) (hk #f))
    (define (hot-alloc3 a b c)
      (if (= a 0) b (hot-alloc3 (- a 1) (cons a b) c)))
    (define (caller2 args) (length (apply hot-alloc3 args)))
    (do ((i 0 (+ i 1))) ((= i 30)) (hot-alloc3 5 '() 0))
    (set! hk (lambda () (set! hit (+ hit 1)) (if (= hit 1) (call/cc (lambda (k) (set! k-sig k))))))
    (add-hook! after-gc-hook hk)
    (set! out (cons (caller2 (list 120000 '() 777)) out))
    (if k-sig (let ((k k-sig)) (set! k-sig #f) (k 'resumed)))
    (remove-hook! after-gc-hook hk)
    out))

;; I5: bc_sym2var_with_act re-executes OP_GLOBAL_REF on continuation resume (no stack underflow)
(define i5-res
  (let ((saved-k #f) (captured #f) (vals '()))
    (define m (make-module 31 (list (resolve-interface '(guile)))))
    (set-module-binder! m
      (lambda (mod sym define?)
        (if (eq? sym 'magic)
            (begin
              (if (not captured)
                  (begin
                    (set! captured #t)
                    (call/cc (lambda (k) (set! saved-k k)))))
              (make-variable 42))
            #f)))
    (set! vals (cons (eval '(let ((f (lambda () (+ 100 magic)))) (f)) m) vals))
    (if (procedure? saved-k) (let ((k saved-k)) (set! saved-k #f) (k 'resume)))
    vals))

;; I6a & I6b: Tail dynamic body & non-tail dynamic set! with call/cc in macro transformer
(define i6a-res
  (let ((k-body #f) (out '()))
    (define my-def
      (procedure->macro
        (lambda (e env)
          (if (not k-body) (call/cc (lambda (k) (set! k-body k))))
          '(define x 10))))
    (define (f) (my-def) (+ x 5))
    (set! out (cons (f) out))
    (if (procedure? k-body) (let ((k k-body)) (set! k-body 'done) (k '(define x 10))))
    out))

(define i6b-target 1)
(define i6b-res
  (let ((k-set #f) (out '()))
    (define set-mac
      (procedure->macro
        (lambda (e env)
          (if (not k-set) (call/cc (lambda (k) (set! k-set k))))
          'i6b-target)))
    (define (do-set) (set! (set-mac) 99) i6b-target)
    (set! out (cons (do-set) out))
    (set! i6b-target 1)
    (if (procedure? k-set) (let ((k k-set)) (set! k-set 'done) (k 'i6b-target)))
    out))

;; I7a & I7b: call/cc in outer with-throw-handler or lazy-catch after-thunk must NOT resume after (throw ...)
(define i7a-res
  (let ((k-th #f) (log '()))
    (define a (async (lambda () (throw 'foo) (set! log (cons 'AFTER-THROW-IMPOSSIBLE log)) 42)))
    (async-mark a)
    (catch 'foo
      (lambda ()
        (with-throw-handler 'foo
          (lambda () (run-asyncs (list a)))
          (lambda (key . args) (if (not k-th) (call/cc (lambda (k) (set! k-th k)))))))
      (lambda (key . args) (set! log (cons 'caught log)) 'caught))
    (if (procedure? k-th) (let ((k k-th)) (set! k-th 'done) (k 'ok)))
    (reverse log)))

(define i7b-res
  (let ((k-lc #f) (log '()))
    (catch 'foo
      (lambda ()
        (lazy-catch 'foo
          (lambda ()
            (dynamic-wind
              (lambda () #f)
              (lambda () (throw 'foo) (set! log (cons 'IMPOSSIBLE-AFTER-THROW log)))
              (lambda () (if (not k-lc) (call/cc (lambda (k) (set! k-lc k)))))))
          (lambda (k . a) (set! log (cons 'lazy log)) 'lazy)))
      (lambda (k . a) (set! log (cons 'outer log)) 'outer))
    (if (procedure? k-lc) (let ((k k-lc)) (set! k-lc 'done) (k 'go)))
    (reverse log)))

;; I8: call/cc escape from lazy-catch after-thunk must clear pending_throw_frames
(define i8-res
  (let ((orig-dbg (debug-options)))
    (debug-enable 'debug)
    (call/cc
      (lambda (esc)
        (lazy-catch 'wrong-type-arg
          (lambda ()
            (dynamic-wind
              (lambda () #f)
              (lambda () (car 1))
              (lambda () (esc 'escaped))))
          (lambda (k . a) 'never))))
    (let* ((st (make-stack #t))
           (p0 (and st (> (stack-length st) 0) (frame-procedure (stack-ref st 0)))))
      (debug-options orig-dbg)
      (not (eq? p0 car)))))

;; I9: Escape-only call/cc respects k_sym shadowing quote/lambda inside dynamic-wind thunks
(define i9-res
  (call/cc (lambda (quote) (dynamic-wind (lambda () (quote 1)) (lambda () 2) (lambda () 3)))))

;; I10: case / OP_PRIM_MEMV with GOOPS eqv? capturing call/cc must continue checking remaining datums
(define-class <i10-box> () (v #:init-keyword #:v #:getter i10-v))
(define i10-b1 (make <i10-box> #:v 1))
(define i10-b2 (make <i10-box> #:v 2))
(define i10-b1b (make <i10-box> #:v 1))
(define i10-k #f)
(define-method (eqv? (a <i10-box>) (b <i10-box>))
  (if (= (i10-v b) 2)
      (if (not i10-k) (call/cc (lambda (k) (set! i10-k k) #f)) #f)
      (= (i10-v a) (i10-v b))))
(define i10-res
  (let ((out '()))
    (define (test-case x)
      (eval `(case ',x ((,i10-b2 ,i10-b1) 'MATCHED) (else 'MISSED)) (current-module)))
    (set! out (cons (test-case i10-b1b) out))
    (if (procedure? i10-k) (let ((k i10-k)) (set! i10-k 'done) (k #f)))
    out))

;; I11: with-fluid* on unbound fluid must not pin default_val forever after fluid is GC'd
(define i11-res
  (let ((g (make-guardian)))
    (define (scrub n) (if (> n 0) (begin (+ n 1) (scrub (- n 1)))))
    (define (run-fluid)
      (let ((v (make-vector 100 'secret)))
        (g v)
        (let ((f (make-fluid v)))
          (with-fluid* f 'tmp (lambda () (fluid-ref f))))))
    (let ((inner (run-fluid)))
      (let loop ((i 0))
        (if (>= i 6)
            #f
            (begin
              (scrub 300)
              (gc)
              (let ((z (g)))
                (if z (list inner (vector? z) (vector-length z)) (loop (+ i 1))))))))))

(write (list i1-res i2-res i3a-res i3b-res i4-res i5-res i6a-res i6b-res i7a-res i7b-res i8-res i9-res i10-res i11-res))
(newline)
