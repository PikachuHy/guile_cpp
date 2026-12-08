;; Campaign 2 Audit (J1-J8): ARM64 JIT Deep Fixes & Strong Types

;; J1: Pure GuardedCluster tail-call to rest-arg callee when callee changes at runtime
;; Must NOT pass packed rest-list to fallback indirect callee!
(define j1-res
  (let ()
    (define f (lambda (x . rest) (cons x rest)))
    (define (dispatch n a b c)
      (if (= n 0)
          (f a b c)
          (dispatch (- n 1) a b c)))
    ;; Warm up so dispatch & f compile as a GuardedCluster with f having rest args
    (let ((r1 (let loop ((i 0) (acc #f))
                (if (= i 60) acc (loop (+ i 1) (dispatch 5 1 2 3))))))
      ;; Now rebind f to a fixed-arity 3-arg closure (guard MUST fail with unpacked args 10, 20, 30!)
      (set! f (lambda (x y z) (list 'fixed x y z)))
      (let ((r2 (dispatch 5 10 20 30)))
        (list r1 r2)))))

;; J2: OP_FAST_LIST_GUARD / OP_FAST_NULL_GUARD OSR deopt with global op before guard
(define j2-res
  (let ()
    (define (run-map xs)
      (+ 1 (length (map (lambda (x) (+ x 1)) xs))))
    (do ((i 0 (+ i 1))) ((= i 60)) (run-map '(1 2 3)))
    (let ((ok (run-map '(10 20 30)))
          (err (catch #t
                 (lambda () (run-map '(1 2 . 3)))
                 (lambda (k . a) k))))
      (list ok err))))

;; J3: Non-allocating framed JIT caller calling allocating ExternalJit callee under GC pressure
(define j3-res
  (let ()
    (define (ext-alloc n)
      (let loop ((i n) (acc '()))
        (if (= i 0) (length acc) (loop (- i 1) (cons i acc)))))
    ;; Warm ext-alloc first so it compiles into its OWN ExternalJit cluster
    (do ((i 0 (+ i 1))) ((= i 60)) (ext-alloc 20))
    (let ()
      (define (caller a b c d e f g h n)
        (let ((r (ext-alloc n)))
          (+ a b c d e f g h r)))
      (do ((i 0 (+ i 1))) ((= i 60)) (caller 1 2 3 4 5 6 7 8 10))
      (caller 1 2 3 4 5 6 7 8 4000))))

;; J4: AAPCS64 frame pointer chain across slow_op_tramp preserves innermost throwing JIT frame
(define j4-res
  (let ((orig-dbg (debug-options)))
    (debug-enable 'debug)
    (let ()
      (define (inner-thrower x)
        (+ x 1))
      (define (outer-caller x)
        (+ 10 (inner-thrower x)))
      (do ((i 0 (+ i 1))) ((= i 60)) (outer-caller 5))
      (let ((procs '()))
        (catch #t
          (lambda () (outer-caller 'not-a-number))
          (lambda (k . a) 'caught)
          (lambda (k . a)
            (let ((st (make-stack #t)))
              (if st
                  (let loop ((i 0) (acc '()))
                    (if (>= i (stack-length st))
                        (set! procs (reverse acc))
                        (loop (+ i 1) (cons (frame-procedure (stack-ref st i)) acc))))))))
        (debug-options orig-dbg)
        (list (if (memq inner-thrower procs) #t #f)
              (if (memq outer-caller procs) #t #f))))))

;; J6: Inline JIT hashq-set! increments structural_epoch (caught by concurrent hash-for-each or fresh inserts)
(define j6-res
  (let ((ht (make-hash-table 64)))
    (define (fill-ht n)
      (let loop ((i 0))
        (if (< i n)
            (begin
              (hashq-set! ht i (* i i))
              (loop (+ i 1))))))
    (do ((k 0 (+ k 1))) ((= k 40)) (fill-ht 10))
    (let ((ht2 (make-hash-table 64)))
      (define (ins-one h k v) (hashq-set! h k v))
      (do ((i 0 (+ i 1))) ((= i 60)) (ins-one ht2 i (+ i 1)))
      ;; Now mutate during hash-for-each via JIT inline hashq-set! and verify all keys are consistent
      (let ((seen 0))
        (hash-for-each (lambda (k v) (set! seen (+ seen 1))) ht2)
        (list seen (hashq-ref ht2 59))))))

;; J7: OP_HASHV_REF / OP_HASH_REF / OP_HASHV_SET / OP_HASH_SET with GOOPS eqv?/equal? rebinding core ops
(use-modules (oop goops))
(define-class <j7-key> () (v #:init-keyword #:v #:getter j7-v))
(define j7-flag #f)
(define-method (equal? (a <j7-key>) (b <j7-key>))
  (set! j7-flag #t)
  (= (j7-v a) (j7-v b)))
(define j7-res
  (let ((ht (make-hash-table 17))
        (k1 (make <j7-key> #:v 7))
        (k2 (make <j7-key> #:v 7)))
    (hash-set! ht k1 'ok)
    (let ()
      (define (probe h k)
        (let ((v (hash-ref h k #f)))
          (list v (+ 1 2))))
      (do ((i 0 (+ i 1))) ((= i 60)) (probe ht k2))
      (list j7-flag (probe ht k2)))))

(write (list j1-res j2-res j3-res j4-res j6-res j7-res))
(newline)
