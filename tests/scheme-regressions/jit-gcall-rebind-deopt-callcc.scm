;; Review R94: Side-effecting JIT OP_CALL / OP_TAIL_CALL on a guarded global callee
;; whose cluster is invalidated during argument evaluation branched to `gcall_stubs`
;; (`SLOW_CALL_VALUE` -> C++ `v.apply`) instead of OSR-deopting at `pc`.
;; Because `SLOW_CALL_VALUE` runs inside `jit_slow_op_c` without materializing native JIT
;; frames onto `eng.stack`, `(make-stack #t)` inside the snapshotted callee misses the
;; JIT caller, and `(call/cc ...)` capture/re-entry skips the remainder of the caller!

(define *saved-k* #f)
(define *seen-stack* #f)
(define *sink* (vector 0))

(define (stack-has-name? st target)
  (let ((n (stack-length st)))
    (let lp ((i 0))
      (if (>= i n)
          #f
          (let* ((fr (stack-ref st i))
                 (pr (frame-procedure fr)))
            (if (and (procedure? pr) (eq? (procedure-name pr) target))
                #t
                (lp (+ i 1))))))))

(define (do-capture-stack)
  (set! *seen-stack* (make-stack #t)))

(define (do-capture-cc v)
  (call-with-current-continuation
   (lambda (k)
     (set! *saved-k* k)
     v)))

;; ExternalJit global callee: warms up in JIT, then gets rebound during caller arg eval!
(define (r94-callee mode x)
  (vector-set! *sink* 0 x)
  (cond
    ((eq? mode 'warm) (+ x 1))
    ((eq? mode 'stack)
     (do-capture-stack)
     (+ x 10))
    ((eq? mode 'cc)
     (do-capture-cc (+ x 100)))))

(define r94-orig-callee r94-callee)
(define (r94-new-callee mode x) 'wrong-new-callee)

;; Caller 1: non-tail OP_CALL to ExternalJit global callee, rebinding it while evaluating arg 2
(define (r94-caller-nontail mode x rebind?)
  (vector-set! *sink* 0 1)
  (let ((v (r94-callee mode (if rebind?
                                (begin (set! r94-callee r94-new-callee) x)
                                x))))
    (list 'after-nontail v)))

;; Caller 2: tail OP_TAIL_CALL to Self global callee, rebinding self while evaluating arg
(define (r94-self-tail mode n rebind?)
  (vector-set! *sink* 0 n)
  (if (= n 0)
      (cond
        ((eq? mode 'warm) 1)
        ((eq? mode 'stack) (do-capture-stack) 42)
        ((eq? mode 'cc) (do-capture-cc 77)))
      (r94-self-tail mode
                     (if rebind?
                         (begin (set! r94-self-tail (lambda args 'wrong-self)) (- n 1))
                         (- n 1))
                     #f)))
(define r94-orig-self-tail r94-self-tail)

;; Warm up JIT for r94-callee, r94-caller-nontail, and r94-self-tail
(let lp ((i 0))
  (if (< i 50)
      (begin
        (r94-callee 'warm i)
        (r94-caller-nontail 'warm i #f)
        (r94-self-tail 'warm 2 #f)
        (lp (+ i 1)))))

;; Test 1: Non-tail OP_CALL rebind + make-stack visibility (must see r94-caller-nontail AND keep old callee!)
(set! *seen-stack* #f)
(define t1-res (r94-caller-nontail 'stack 5 #t))
(define t1-stack (and *seen-stack* (stack-has-name? *seen-stack* 'r94-caller-nontail)))

;; Restore callee & re-warm for Test 2
(set! r94-callee r94-orig-callee)
(let lp ((i 0))
  (if (< i 50)
      (begin
        (r94-caller-nontail 'warm i #f)
        (lp (+ i 1)))))

;; Test 2: Non-tail OP_CALL rebind + call/cc capture & re-entry (must return (after-nontail ...) BOTH times!)
(define t2-results '())
(let ((runs 0))
  (let ((r (r94-caller-nontail 'cc 5 #t)))
    (set! runs (+ runs 1))
    (set! t2-results (cons r t2-results))
    (if (= runs 1)
        (*saved-k* 999))))

;; Test 3: Tail OP_TAIL_CALL Self rebind + call/cc capture & re-entry from outer caller
(define (r94-outer-wrapper)
  (let ((v (r94-self-tail 'cc 1 #t)))
    (list 'outer-got v)))

(define t3-results '())
(let ((runs 0))
  (let ((r (r94-outer-wrapper)))
    (set! runs (+ runs 1))
    (set! t3-results (cons r t3-results))
    (if (= runs 1)
        (*saved-k* 888))))

(write (list t1-res t1-stack t2-results t3-results))
(newline)
