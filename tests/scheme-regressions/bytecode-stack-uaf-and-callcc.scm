;; Regression: bytecode max_stack ensure_stack, L_STRUCT_REF GC rooting,
;; OP_CALLCC proper tail-call, lazy untaken-branch macro expansion,
;; and dynamic-wind / map upfront validation in bytecode fast paths.
(define (err-key thunk) (catch #t thunk (lambda (k . a) k)))

;; 1. Wide expression exceeding hardcoded +64 stack margin
(define (sink . xs) (length xs))
(define r-wide
  (let ()
    (define (make-wide depth width)
      (if (= depth 0)
          1
          (cons 'sink
                (let loop ((i 0) (acc (list (make-wide (- depth 1) width))))
                  (if (< i (- width 1)) (loop (+ i 1) (cons i acc)) acc)))))
    (let ((big-fn (eval `(lambda () ,(make-wide 8 120)) (interaction-environment))))
      (big-fn)
      (big-fn))))

;; 2. L_STRUCT_REF allocating bignum from 'u' field must sync_gc()
(define r-sref-gc
  (let* ((vt (make-vtable-vtable "pr" 0))
         (st-vt (make-struct vt 0 (make-struct-layout "uw")))
         (st (make-struct st-vt 0 (expt 2 62))))
    (define (make-s) (string-copy "ALIVE-STRING-12345"))
    (define (consumer z0 z1 z2 z3 z4 z5 z6 z7 z8 z9 z10 z11 z12 z13 z14 s k)
      (let ((n (struct-ref s 0))) k))
    (define (step2 k s)
      (consumer 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 s k))
    (define (relay s) (step2 (make-s) s))
    (let loop ((i 0))
      (if (< i 20000)
          (let ((r (relay st)))
            (if (not (equal? r "ALIVE-STRING-12345"))
                'uaf
                (loop (+ i 1))))
          'ok))))

;; 3. Tail-recursive call/cc must run in constant stack space (no O(N^2) OOM)
(define r-callcc-tail
  (let ()
    (define (loop n)
      (if (= n 0) 'done (call/cc (lambda (k) (loop (- n 1))))))
    (loop 2)
    (loop 2)
    (loop 15000)))

;; 4. Untaken branch macro must not be eagerly expanded during bytecode compilation
(define lazy-macro-cnt 0)
(define-macro (bump-lazy) (set! lazy-macro-cnt (+ lazy-macro-cnt 1)) 42)
(define r-lazy-macro
  (let ((f (lambda () (if #f (bump-lazy) 99))))
    (f) (f)
    lazy-macro-cnt))

;; 5. dynamic-wind and map upfront validation in bytecode
(define r-dw-map
  (let ((ran #f))
    (define (f-dw)
      (catch #t
        (lambda () (dynamic-wind (lambda () (set! ran #t)) (lambda () 1) 42))
        (lambda (k . a) (list k ran))))
    (define (f-map lst)
      (catch #t
        (lambda () (map (lambda (x) (set! ran #t) x) lst))
        (lambda (k . a) (list k ran))))
    (f-dw) (set! ran #f)
    (let ((dw2 (f-dw)))
      (set! ran #f)
      (f-map '(1 . 2)) (set! ran #f)
      (let* ((m2 (f-map '(1 . 2)))
             (cyc (let ((c (list 1))) (set-cdr! c c) c))
             (m3 (f-map cyc)))
        (list dw2 m2 (car m3))))))

(write (list r-wide r-sref-gc r-callcc-tail r-lazy-macro r-dw-map))
(newline)
