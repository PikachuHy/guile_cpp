;; Regression test: On-stack child-closure macro/dynamic-body invalidation + multi-frame OSR deopt
;; (exact regression for jit_invalidate_bytecode vs jit_forget_bytecode SIGSEGV on server.scm!),
;; case multi-datum OP_PRIM_EQ, OP_REVERSE fresh-pair semantics, and recyclable_blocks_ GC reuse.

(define-macro (lazy-inc x)
  `(+ ,x 1))

;; 1. Outer JIT function stays on native stack while inner child closure lazily expands a macro
;;    (propagating memo_dirty -> jit_invalidate_bytecode on outer root_bc), then triggers multi-frame OSR!
(define (outer-on-stack-macro-test trigger-macro trigger-deopt)
  (let ((x1 10) (x2 20) (x3 30) (x4 40) (x5 50)
        (x6 60) (x7 70) (x8 80) (x9 90) (x10 100))
    (define (child-expand a)
      (if trigger-macro
          (lazy-inc (+ a x1 x2 x3 x4 x5 x6 x7 x8 x9 x10))
          (+ a x1)))
    (define (child-deopt b)
      (if trigger-deopt
          (call-with-current-continuation (lambda (k) (k (+ b x2))))
          (+ b x2)))
    (let ((r1 (child-expand 5)))
      (+ r1 (child-deopt 7)))))

;; Warm outer + children into JIT without expanding the macro branch
(do ((i 0 (+ i 1))) ((= i 120))
  (outer-on-stack-macro-test #f #f))

;; Now expand macro inside child WHILE outer is on the native JIT stack,
;; AND immediately trigger multi-frame OSR deopt back through the invalidated outer frame!
(let ((r-both (outer-on-stack-macro-test #t #t))
      (r-after (outer-on-stack-macro-test #t #f)))
  (write (list r-both r-after)) (newline))

;; 2. case multi-datum OP_PRIM_EQ dispatch
(define (classify-sym s)
  (case s
    ((a b c d) 'group1)
    ((e f g) 'group2)
    ((1 2 3) 'nums)
    (else 'other)))

(let ((res '()))
  (do ((i 0 (+ i 1))) ((= i 100))
    (set! res (map classify-sym '(a d f 2 z))))
  (write res) (newline))

;; 3. OP_REVERSE / reverse fresh-pair & improper-list contract
(define (rev-test x) (reverse x))
(let ((orig (list 42))
      (r0 #f) (r1 #f) (r3 #f) (r-err #f))
  (do ((i 0 (+ i 1))) ((= i 100))
    (set! r0 (rev-test '()))
    (set! r1 (rev-test orig))
    (set! r3 (rev-test '(1 2 3))))
  (set! r-err (catch #t (lambda () (rev-test (cons 1 2))) (lambda (k . a) k)))
  (write (list r0 r1 (eq? orig r1) r3 r-err)) (newline))

;; 4. BumpBlock recyclable_blocks_ reuse stability across repeated GC cycles
(define *survivors* '())
(do ((round 0 (+ round 1))) ((= round 12))
  (do ((i 0 (+ i 1))) ((= i 4000))
    (let ((p (cons i (cons (+ i 1) '()))))
      (if (= (modulo i 500) 0)
          (set! *survivors* (cons p *survivors*)))))
  (gc))
(write (list (length *survivors*) (caar *survivors*))) (newline)
